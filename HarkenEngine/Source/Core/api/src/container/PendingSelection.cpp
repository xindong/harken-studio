#include "../Engine.h"

namespace harken {
bool Engine::MatchesPendingSelectionCensus(EngineImmediateEntryAttempt& attempt) noexcept {
    if (attempt.selectionProducerCount == 0 || attempt.selectionCensusRoot == 0 ||
        attempt.selectionCensusGeneration != attempt.generation ||
        (attempt.active && attempt.root != attempt.selectionCensusRoot) ||
        attempt.selectionProducerCount > attempt.selectionProducers.size()) return false;
    for (std::uint32_t index = 0; index < attempt.selectionProducerCount; ++index) {
        const auto& cell = attempt.selectionProducers[index];
        if (!cell.returned && ResolvePendingSelectionCensusProducer(cell) == nullptr) return false;
        if (!cell.returned) {
            const auto& association = actionPlayStorage[cell.token.slot].initialSelectionCensus;
            if (association.attempt != &attempt || association.root != attempt.selectionCensusRoot ||
                association.generation != attempt.generation || association.index != index) return false;
        }
        if (index != 0) {
            const auto& previous = attempt.selectionProducers[index - 1u];
            if (cell.executionOrdinal <= previous.executionOrdinal ||
                cell.identity.ticket != previous.identity.ticket ||
                cell.executeFrame < previous.executeFrame ||
                (cell.executeFrame == previous.executeFrame &&
                 cell.identity.eventBegin <= previous.identity.eventBegin)) return false;
        }
        for (std::uint32_t previous = 0; previous < index; ++previous)
            if (attempt.selectionProducers[previous].token.slot == cell.token.slot) return false;
    }
    return true;
}

bool Engine::PreparePendingSelectionCensusCommitInputs(EngineImmediateEntryAttempt& attempt,
    std::uint32_t* count) noexcept {
    if (count == nullptr || !MatchesPendingSelectionCensus(attempt) ||
        attempt.selectionProducerCount > attempt.selectionCommitInputs.size()) return false;
    std::uint32_t prepared = 0;
    for (std::uint32_t index = 0; index < attempt.selectionProducerCount; ++index) {
        const auto& cell = attempt.selectionProducers[index];
        if (cell.returned) continue;
        auto* batch = ResolvePendingSelectionCensusProducer(cell);
        if (batch == nullptr || !batch->Accepted()) return false;
        const auto input = batch->CommitInput();
        if (input.batch == nullptr) return false;
        attempt.selectionCommitInputs[prepared++] = input;
    }
    *count = prepared;
    return true;
}

bool Engine::ReturnPendingSelectionCensusProducer(const OriginalPendingVariableProducerRetention::Pin& producer,
    const EnginePlayableServiceReference& reference) noexcept {
    if (!producer.Valid() || producer.original_ == nullptr) return false;
    auto* storage = producer.original_->storage_;
    if (storage == nullptr || producer.original_->engine_ != this ||
        producer.original_->storageGeneration_ != storage->generation ||
        !SameSelectionServiceReference(producer.original_->reference_, reference)) return false;
    const auto association = storage->initialSelectionCensus;
    if (association.Empty()) return true;
    bool originalAttempt = false;
    for (std::uint32_t slot = 0; slot < immediateEntryAttempts.size(); ++slot)
        originalAttempt = originalAttempt || association.attempt == &immediateEntryAttempts[slot];
    if (!originalAttempt) return false;
    auto* found = association.attempt;
    if (association.generation != found->generation || found->selectionCensusGeneration != found->generation ||
        association.root != found->selectionCensusRoot || found->selectionCensusRoot == 0 ||
        found->selectionProducerCount > found->selectionProducers.size() ||
        association.index >= found->selectionProducerCount) return false;
    auto* cell = &found->selectionProducers[association.index];
    if (cell->returned || !actionPlayStorage.IsConstructed(cell->token.slot) ||
        &actionPlayStorage[cell->token.slot] != storage || cell->token.generation != storage->generation ||
        !SameSelectionServiceReference(cell->service, reference) ||
        !SameSelectionProducerIdentity(cell->identity, storage->initialSelection.identity)) return false;
    // A prepared VC still has its batch in storage; Close owns its cancellation.
    if (!storage->initialSelectionBatch.Empty() &&
        (!storage->initialSelectionBatch.MatchesOwner(&selectionMemory, cell->identity) ||
         !storage->initialSelectionBatch.Cancel())) return false;
    cell->returned = true;
    storage->initialSelectionCensus = {};
    if (std::all_of(found->selectionProducers.begin(),
            found->selectionProducers.begin() + found->selectionProducerCount,
            [](const auto& item) { return item.returned; })) {
        for (std::uint32_t index = 0; index < found->selectionProducerCount; ++index) {
            found->selectionProducers[index] = {};
            found->selectionCommitInputs[index] = {};
        }
        found->selectionProducerCount = 0;
        found->selectionCensusRoot = 0;
        found->selectionCensusGeneration = 0;
    }
    return true;
}

bool Engine::MatchesPendingOrdinarySelection(const OriginalPendingOrdinarySelectionHolder& holder,
    const EngineActionPlayStorage& storage, const EnginePlayableServiceRow& row) const noexcept {
    const auto reference = holder.service.FactoryReference();
    return holder.engine == this && holder.storage == &storage && holder.generation == storage.generation &&
        storage.initialSelection.BoundFor(holder.generation) && holder.producer.Valid() &&
        holder.producer.original_ == &storage.originalPendingVariableProducer && holder.service.Valid() &&
        playableInstances.IsOriginalLifetimePinFor(holder.root, row.rootInstance) &&
        holder.reference.token == row.identity && holder.reference.owner == row.ownerInstance &&
        holder.reference.epoch == row.ownerEpoch &&
        holder.reference.invocationGeneration == row.invocationGeneration &&
        reference.token == holder.reference.token && reference.owner == holder.reference.owner &&
        reference.epoch == holder.reference.epoch &&
        reference.invocationGeneration == holder.reference.invocationGeneration;
}

bool Engine::PreparePendingOrdinarySelection(EngineActionPlayScratch& scratch,
    const PlayableInstanceTable::PreparedParentLinksProof& links) noexcept {
    auto* holder = PendingOrdinarySelectionFor(scratch.storage);
    if (holder == nullptr || !holder->Empty() || scratch.row == nullptr || scratch.variableControl ||
        scratch.row->queueMode || !scratch.row->InvocationValid() || !scratch.row->pendingImmediateEntry ||
        scratch.storage.phase != EngineFrontierAttemptPhase::Preparing ||
        !scratch.storage.initialSelection.BoundFor(scratch.storage.generation) ||
        !scratch.storage.initialSelectionBatch.MatchesOwner(&selectionMemory, scratch.storage.initialSelection.identity) ||
        !playableInstances.MatchesPreparedOriginalAncestry(links, scratch.row->ownerInstance, scratch.row->rootInstance) ||
        scratch.row->identity.slot >= originalPlayableServiceLifetimeHolders.size()) return false;
    auto* originalRoot = ResolveOriginalPlayableBaseline(this, playableInstances, scratch.row->rootInstance);
    OriginalPendingVariableProducerRetention::Pin producer;
    OriginalPlayableServiceLifetimePin service;
    PlayableInstanceTable::OriginalLifetimePin root;
    if (originalRoot == nullptr || !originalRoot->Borrow(&root) ||
        !originalPlayableServiceLifetimeHolders[scratch.row->identity.slot].Borrow(&service) ||
        !BorrowOriginalPendingVariableProducer(scratch.storage.originalPendingVariableProducer,
            scratch.storage, *scratch.row, &producer)) return false;
    if (scratch.voiceStartCount != 1 || scratch.voiceStarts[0].commandCount == 0 ||
        scratch.voiceStarts[0].commandCount > scratch.voiceStarts[0].commands.size()) return false;
    auto* originalSource = OriginalSinglePreparationForArm(scratch.voiceStarts[0].arm);
    OriginalSourceLifetimePin source;
    VoicePool::OriginalSourceBodyLifetimePin body;
    if (scratch.storage.initialSelection.preparation.mode == EngineSelectionPreparationMode::PendingInitial &&
        (originalSource == nullptr || !BorrowOriginalSingleSourcePreparation(*originalSource, &source, &body)))
        return false;
    auto* resourceRow = scratch.frontierResourceService.Valid()
        ? ResolvePlayableService(scratch.frontierResourceService) : scratch.row;
    OriginalPlayableServiceLifetimePin resource;
    if (resourceRow == nullptr || !resourceRow->InvocationValid() ||
        resourceRow->invocation != scratch.row->invocation ||
        resourceRow->invocationGeneration != scratch.row->invocationGeneration ||
        resourceRow->identity.slot >= originalPlayableServiceLifetimeHolders.size() ||
        !originalPlayableServiceLifetimeHolders[resourceRow->identity.slot].Borrow(&resource)) return false;
    VoiceLedger::BackingPreparation ledgerBacking;
    VoiceLedger::MonitorSelectionBacking monitorBacking;
    if (!ledger.PrepareBacking(1, &ledgerBacking) ||
        !ledger.PrepareMonitorSelectionBacking(1, &monitorBacking)) return false;
    holder->nativeLedgerBacking = std::move(ledgerBacking);
    holder->nativeMonitorBacking = std::move(monitorBacking);
    holder->engine = this;
    holder->storage = &scratch.storage;
    holder->generation = scratch.storage.generation;
    holder->reference = service.FactoryReference();
    holder->producer = std::move(producer);
    holder->service = std::move(service);
    holder->resource = std::move(resource);
    holder->resourceReference = {resourceRow->identity, resourceRow->ownerInstance, resourceRow->ownerEpoch,
        resourceRow->invocationGeneration};
    holder->root = std::move(root);
    holder->source = std::move(source);
    holder->body = std::move(body);
    holder->arm = scratch.voiceStarts[0].arm;
    holder->release = scratch.voiceStarts[0].releaseObserver;
    return true;
}

bool Engine::AcceptPendingOrdinarySelection(EngineActionPlayScratch& scratch) noexcept {
    auto* holder = PendingOrdinarySelectionFor(scratch.storage);
    if (holder == nullptr || holder->accepted || !holder->nativeLedgerBacking.Valid() ||
        !holder->nativeMonitorBacking.Valid() ||
        scratch.row == nullptr || scratch.variableControlCommitted ||
        scratch.row->actionPrepared || !scratch.row->pendingImmediateEntry ||
        scratch.storage.phase != EngineFrontierAttemptPhase::Published ||
        !scratch.storage.ownerLedger.Empty() ||
        !MatchesPendingOrdinarySelection(*holder, scratch.storage, *scratch.row) ||
        !scratch.storage.initialSelectionBatch.MatchesOwner(&selectionMemory, scratch.storage.initialSelection.identity) ||
        !scratch.storage.initialSelectionBatch.Accepted()) return false;
    holder->accepted = true;
    return true;
}

bool Engine::HasPendingOrdinarySelection(const EngineImmediateEntryAttempt& attempt) const noexcept {
    if (attempt.selectionProducerCount > attempt.selectionProducers.size()) return false;
    for (std::uint32_t index = 0; index < attempt.selectionProducerCount; ++index) {
        const auto& cell = attempt.selectionProducers[index];
        if (cell.returned || cell.variableControl || !cell.token.Valid() ||
            !actionPlayStorage.IsConstructed(cell.token.slot)) continue;
        const auto& storage = actionPlayStorage[cell.token.slot];
        if (storage.generation == cell.token.generation && storage.initialSelection.BoundFor(cell.token.generation) &&
            storage.initialSelection.preparation.mode == EngineSelectionPreparationMode::PendingInitial) return true;
    }
    return false;
}

bool Engine::ClosePendingOrdinarySelection(OriginalPendingOrdinarySelectionHolder& holder) noexcept {
    if (holder.Empty()) return true;
    auto* storage = holder.storage;
    const auto* row = ResolvePlayableService(holder.reference);
    if (storage == nullptr || PendingOrdinarySelectionFor(*storage) != &holder || row == nullptr ||
        !MatchesPendingOrdinarySelection(holder, *storage, *row) ||
        (!storage->initialSelectionBatch.Empty() &&
         !storage->initialSelectionBatch.MatchesOwner(&selectionMemory, storage->initialSelection.identity)) ||
        !CancelPendingOrdinarySelectionCandidate(holder) ||
        !storage->initialSelectionBatch.Cancel()) return false;
    if ((storage->initialVariableService != nullptr) != storage->initialVariableCut.Valid() ||
        (storage->initialVariableCut.Valid() &&
         (storage->initialVariableService != &variables ||
          !variables.CanReleaseReadCut(storage->initialVariableCut)))) return false;
    if (!ReturnPendingSelectionCensusProducer(holder.producer, holder.reference)) return false;
    if (holder.source.Valid() &&
        !originalSourceSubmissions.CanReturnUnpublishedOriginalSourcePairStorage(holder.source, holder.body) &&
        !originalSourceSubmissions.CanReturnPublishedOriginalSourcePairStorage(holder.source, holder.body, holder.release))
        return false;
    if (storage->initialVariableCut.Valid()) {
        if (!variables.ReleaseReadCut(storage->initialVariableCut)) return false;
        storage->initialVariableCut = {};
        storage->initialVariableService = nullptr;
    }
    holder.body.Release();
    holder.source.Release();
    holder.resource.Return();
    holder.resourceReference = {};
    holder.arm = {};
    holder.release = {};
    holder.retirement.Release();
    holder.sourceRetired = false;
    holder.retiredServices = {};
    holder.retiredServiceCount = 0;
    holder.retiredChild = 0;
    holder.retiredChildEpoch = 0;
    holder.nativeReplacement = {};
    holder.replacementVoice = {};
    holder.nativeBindingBacking.Release();
    holder.nativeVoiceBacking.Release();
    holder.nativeLedgerBacking.Release();
    holder.nativeMonitorBacking.Release();
    holder.nativePlayBacking.Release();
    holder.nativeMemberBacking.Release();
    holder.nativeRelationBacking.Release();
    holder.nativeProgramBacking.Release();
    holder.nativeScheduleBacking.Release();
    // Disposition may already be ending the root; its original loan still identifies it.
    holder.producer.Return();
    holder.service.Return();
    holder.root.Release();
    const bool accepted = holder.accepted;
    holder.engine = nullptr;
    holder.storage = nullptr;
    holder.generation = 0;
    holder.reference = {};
    holder.accepted = false;
    if (accepted && storage->phase == EngineFrontierAttemptPhase::PrivateCommitted && storage->ownerLedger.Empty())
        storage->phase = storage->originalPendingVariableProducer.ReclaimReady()
            ? EngineFrontierAttemptPhase::Free : EngineFrontierAttemptPhase::PublishedGroupReclaim;
    return true;
}
} // namespace harken
