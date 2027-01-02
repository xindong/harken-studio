#include "../Engine.h"

namespace harken {
VnResult Engine::ReleaseOriginalPackIdentityLease(OriginalPackIdentityLease& original) noexcept {
    if (original.receiver_ != this || !packComposition.MatchesOriginalLease(original.native_))
        return VN_STALE_HANDLE;
    const auto row = original.native_.index_;
    // Only the last service can end the invocation, after returning its
    // storage and clearing the last holder of this exact lease episode.
    const bool invocationEnded = packComposition.originalLeaseRecords_[row].originalInvocationEnded;
    const auto token = original.native_.token_;
    const auto incarnation = original.native_.incarnation_;
    const auto result = ReleaseOriginalPackEpisode(original.native_);
    if (result != VN_OK) return result;
    if (!invocationEnded) {
        // Record only this actual owner's successful native disposal.
        for (auto& service : originalPlayableServiceLifetimeHolders) {
            if (service.engine_ != this || service.packDutyOwner_ != &original ||
                service.packDutyNativeRow_ != row || service.packDutyNativeToken_ != token ||
                service.packDutyNativeIncarnation_ != incarnation) continue;
            service.packDuty_ = OriginalPlayableServicePackDuty::Released;
            service.packDutyOwner_ = nullptr;
        }
    }
    original.receiver_ = nullptr;
    return VN_OK;
}

VnResult Engine::ReleaseOriginalPackEpisode(PackComposition::OriginalLeaseEpisode& original) noexcept {
    if (!packComposition.MatchesOriginalLease(original)) return VN_STALE_HANDLE;
    auto& record = packComposition.originalLeaseRecords_[original.index_];
    if (record.resourceReceiver != &packs || record.phase == PackComposition::OriginalLeasePhase::Faulted)
        return VN_RUNTIME_RECREATE_REQUIRED;
    if (record.originalInvocation != nullptr && !record.originalInvocationEnded &&
        !record.originalInvocationQuiesced) return VN_IN_USE;
    if (!record.resourceReturned) {
        record.resourceResult = packs.ReleaseResourceClosure(record.acquiredResource);
        if (record.resourceResult == VN_OK) record.resourceReturned = true;
        else record.phase = PackComposition::OriginalLeasePhase::Faulted;
    }
    if (!record.definitionEnded) (void)packComposition.EndOriginalDefinition(original.index_);
    if (record.phase == PackComposition::OriginalLeasePhase::Faulted) {
        RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return VN_RUNTIME_RECREATE_REQUIRED;
    }
    return packComposition.DischargeOriginalLease(original);
}

VnResult Engine::AcquireOriginalPackIdentityLease(VnObjectId stableId, PackLeaseSlice slice,
    PackIdentityLookup* out, OriginalPackIdentityLease& original,
    std::uint64_t ownerPackStableId, const PackPartitionLease* caller) noexcept {
    if (out == nullptr) return VN_INVALID_ARG;
    if (original.receiver_ != nullptr || original.native_.owner_ != nullptr) return VN_IN_USE;
    *out = {};
    PackIdentityLookup prepared;
    PackComposition::OriginalLeaseEpisode native;
    auto result = packComposition.PrepareLookup(stableId, slice, &prepared, &native, ownerPackStableId, caller);
    if (result != VN_OK) { *out = prepared; return result; }
    const auto abortBeforeResource = [&](VnResult failure) noexcept {
        const auto returned = packComposition.AbortOriginalPreparedLease(native);
        if (returned != VN_OK) RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        prepared.result = returned == VN_OK ? failure : VN_RUNTIME_RECREATE_REQUIRED;
        prepared.lease = {}; prepared.action = nullptr; prepared.playableRow = nullptr;
        *out = prepared;
        return prepared.result;
    };
    std::shared_ptr<const std::vector<PackResourceRevisionToken>> resourceTokens;
    result = packComposition.PreparedResourceClosureBacking(prepared.lease, &resourceTokens);
    if (result != VN_OK) return abortBeforeResource(result);
    PackResourceClosureToken closure = 0;
    result = packs.AcquirePreparedResourceClosure(resourceTokens, &closure);
    if (result != VN_OK) return abortBeforeResource(result);
    const bool bound = packComposition.BindOriginalResources(native, &packs, closure);
    assert(bound);
    (void)bound;
#if defined(HARKEN_TEST_PACK_RESOURCE_OBSERVATION)
    if (originalPackResourceAcquiredHookForTest != nullptr)
        originalPackResourceAcquiredHookForTest(*this, native.OriginalLease(), closure,
            originalPackResourceAcquiredContextForTest);
#endif
    result = packComposition.CommitPreparedLease(&prepared.lease, closure, &native);
    if (result != VN_OK) {
        const auto returned = ReleaseOriginalPackEpisode(native);
        prepared.result = returned == VN_OK ? result : VN_RUNTIME_RECREATE_REQUIRED;
        prepared.lease = {}; prepared.action = nullptr; prepared.playableRow = nullptr;
        *out = prepared;
        return prepared.result;
    }
    original.receiver_ = this; original.native_ = std::move(native);
    prepared.result = VN_OK; *out = prepared;
    return VN_OK;
}

void Engine::ShutdownOriginalPackIdentityLeasesAfterQuiescence() noexcept {
    packComposition.originalLeasesQuiesced_ = true;
    for (std::size_t index = 0; index < packComposition.originalLeaseRecords_.size(); ++index) {
        auto& record = packComposition.originalLeaseRecords_[index];
        if (!record.active) continue;
        // Actual joined native storage Return authorizes only quiescent exit.
        record.originalInvocationQuiesced = true;
        if (record.phase != PackComposition::OriginalLeasePhase::Faulted && record.handle != nullptr &&
            record.resourceReceiver == &packs) (void)ReleaseOriginalPackEpisode(*record.handle);
        if (record.active) packComposition.QuiesceOriginalLease(index);
    }
}

VnResult Engine::AcquirePackIdentityLease(
    VnObjectId stableId, PackLeaseSlice slice,
    PackIdentityLookup* out, OriginalPackIdentityLease* original,
    std::uint64_t ownerPackStableId, const PackPartitionLease* caller) noexcept {
    if (original != nullptr) return AcquireOriginalPackIdentityLease(stableId, slice, out, *original, ownerPackStableId, caller);
    if (out == nullptr) {
        return VN_INVALID_ARG;
    }
    *out = {};
    PackIdentityLookup prepared;
    VnResult result =
        packComposition.PrepareLookup(stableId, slice, &prepared, nullptr, ownerPackStableId, caller);
    if (result != VN_OK) {
        *out = prepared;
        return result;
    }
    std::shared_ptr<const std::vector<PackResourceRevisionToken>> resourceTokens;
    result = packComposition.PreparedResourceClosureBacking(prepared.lease, &resourceTokens);
    if (result != VN_OK) {
        packComposition.AbandonPreparedLease(prepared.lease);
        prepared.result = result;
        prepared.lease = {};
        prepared.action = nullptr;
        prepared.playableRow = nullptr;
        *out = prepared;
        return result;
    }
    PackResourceClosureToken closureToken = 0;
    result = packs.AcquirePreparedResourceClosure(resourceTokens, &closureToken);
    if (result != VN_OK) {
        packComposition.AbandonPreparedLease(prepared.lease);
        prepared.result = result;
        prepared.lease = {};
        prepared.action = nullptr;
        prepared.playableRow = nullptr;
        *out = prepared;
        return result;
    }
    result = packComposition.CommitPreparedLease(&prepared.lease,
                                                 closureToken);
    if (result != VN_OK) {
        const VnResult released =
            packs.ReleaseResourceClosure(closureToken);
        packComposition.AbandonPreparedLease(prepared.lease);
        prepared.result = released == VN_OK
                              ? result
                              : VN_RUNTIME_RECREATE_REQUIRED;
        prepared.lease = {};
        prepared.action = nullptr;
        prepared.playableRow = nullptr;
        *out = prepared;
        return prepared.result;
    }
    prepared.result = VN_OK;
    *out = prepared;
    return VN_OK;
}

VnResult Engine::ReleasePackIdentityLease(
    const PackPartitionLease& lease) noexcept {
    if (packComposition.HasOriginalLeaseEpisode(lease)) return VN_IN_USE;
    if (packComposition.ValidateLease(lease) != VN_OK ||
        packs.ValidateResourceClosure(lease.resourceClosureToken) !=
            VN_OK) {
        return VN_STALE_HANDLE;
    }
    const VnResult releasedResources =
        packs.ReleaseResourceClosure(lease.resourceClosureToken);
    const VnResult releasedDefinition =
        packComposition.ReleaseLease(lease);
    return releasedResources == VN_OK && releasedDefinition == VN_OK
               ? VN_OK
               : VN_RUNTIME_RECREATE_REQUIRED;
}

auto Engine::CapturedTimelineStreamStartStatus(
    const EngineTimelineVoiceInstallIdentity& installed) noexcept -> VariableReadCutStatus {
    if (installed.renderHandle == 0 || !installed.startArm.Valid() ||
        installed.renderHandle != ((static_cast<std::uint64_t>(installed.startArm.renderGeneration) << 32u) |
            installed.startArm.renderSlot)) return VariableReadCutStatus::Failed;
    if (!installed.streamed) return installed.stream.ring == nullptr && installed.stream.ringToken == 0
        ? VariableReadCutStatus::Applied : VariableReadCutStatus::Failed;
    if (!installed.stream.ring && !installed.stream.ringToken &&
        voices.DynamicStatus(installed.renderHandle) != VoicePool::DynamicState::Off)
        return VariableReadCutStatus::Applied;
    const auto state = streams.PromoteTransferredStream(installed.stream);
    return state == StreamManager::PreparationState::Ready ? VariableReadCutStatus::Applied :
        state == StreamManager::PreparationState::Preparing ? VariableReadCutStatus::Waiting :
            VariableReadCutStatus::Failed;
}

bool Engine::PrepareActionFiringOwners(std::uint32_t count) noexcept {
    const auto issued = actionFirings.ConstructedRowCount();
    try {
        if (actionFiringOwnerReleaseScratch.size() < issued)
            actionFiringOwnerReleaseScratch.resize(issued);
    } catch (const std::bad_alloc&) {
        detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::EngineStorage);
        return false;
    }
    std::uint32_t free = 0;
    for (const auto& holder : originalActionFiringPackHolders)
        if (holder.firing_ == 0 && !holder.original_.Valid()) ++free;
    if (free >= count) return true;
    const auto existing = originalActionFiringPackHolders.size();
    return count - free <= UINT32_MAX - existing &&
        originalActionFiringPackHolders.ConstructThrough(existing + (count - free));
}

bool Engine::AdoptOriginalActionFiringPack(ActionFiringHandle firing,
    OriginalPackIdentityLease& original, const ActionFiringOwnerStamp& owner) noexcept {
    ActionFiringSnapshot actual{};
    if (!OriginalPackIdentityLeaseMatches(original, owner.pack) ||
        original.Phase() != PackComposition::OriginalLeasePhase::Live ||
        owner.kind != ActionFiringOwnerKind::Pack ||
        !actionFirings.Capture(firing, &actual) || actual.owner != owner ||
        actual.acceptedLogicSequence == 0) return false;
    const auto action = packComposition.FindActionAtLease(owner.pack, actual.actionId);
    if (action == nullptr || action->programSemanticFingerprint != actual.programSemanticFingerprint)
        return false;
    ActionFiringHandle root = firing;
    for (std::size_t depth = 0; actual.parent != 0; ++depth) {
        if (depth >= actionFirings.ConstructedRowCount()) return false;
        root = actual.parent;
        if (!actionFirings.Capture(root, &actual)) return false;
    }
    for (std::uint32_t slot = 0; slot < originalActionFiringPackHolders.size(); ++slot) {
        auto& holder = originalActionFiringPackHolders[slot];
        if (holder.firing_ != 0 || holder.original_.Valid()) continue;
        if (!actionFirings.BindOriginalPackSlot(firing, slot)) return false;
        holder.original_ = std::move(original);
        holder.firing_ = firing; holder.root_ = root; holder.owner_ = owner;
        holder.returned_ = false;
        return true;
    }
    return false;
}

bool Engine::TransferOriginalDeferredPostActionPack(ActionDeferredRecordToken token,
    ActionFiringHandle firing, const ActionFiringOwnerStamp& owner) noexcept {
    if (!MatchesOriginalDeferredPackRecord(token) ||
        actionDeferredRecords.State(token) != ActionDeferredRecordState::Claimed) return false;
    auto& holder = originalDeferredPackHolders[token.slot];
    ActionDeferredPairState pair{};
    ActionDeferredRecord record{};
    ActionFiringSnapshot child{};
    if (!actionDeferredRecords.InspectPair(timelineDeferred, holder.pool_, token, &pair) ||
        pair.recordState != ActionDeferredRecordState::Claimed ||
        pair.poolState != DeferredIntentEntryState::Claimed ||
        !actionDeferredRecords.Capture(token, &record) ||
        record.step.opcode != ActionOpcodeV1::PostAction ||
        !actionFirings.Capture(firing, &child) || child.parent != record.firing ||
        child.actionId != record.step.target.stableId ||
        child.programSemanticFingerprint != record.step.target.expectedProgramSemanticFingerprint)
        return false;
    if (holder.transferred_ || holder.returned_ ||
        !packComposition.SameFullOriginalLease(holder.lease_, owner.pack) ||
        !AdoptOriginalActionFiringPack(firing, holder.original_, owner)) return false;
    holder.transferred_ = true; holder.transferredActionFiring_ = firing;
    return true;
}

bool Engine::OriginalDeferredPostActionTransferred(ActionDeferredRecordToken token,
    ActionFiringHandle firing) const noexcept {
    if (!MatchesOriginalDeferredPackRecord(token)) return false;
    const auto& holder = originalDeferredPackHolders[token.slot];
    if (!holder.transferred_ || holder.transferredActionFiring_ != firing ||
        holder.original_.Valid()) return false;
    for (const auto& native : originalActionFiringPackHolders)
        if (native.firing_ == firing && native.original_.Valid() &&
            packComposition.SameFullOriginalLease(native.owner_.pack, holder.lease_)) return true;
    return false;
}

VnResult Engine::ReleaseOriginalActionFiringTree(OriginalActionPackRange packs) noexcept {
    const auto root = packs.root;
    for (auto slot = packs.first; slot < packs.end; ++slot) {
        auto& holder = originalActionFiringPackHolders[slot];
        if (holder.firing_ == 0 || holder.root_ != root) continue;
        ActionFiringSnapshot actual{};
        if (!actionFirings.BelongsToTree(root, holder.firing_) ||
            !actionFirings.Capture(holder.firing_, &actual) || actual.owner != holder.owner_ ||
            actual.state != ActionFiringState::TerminalRetained ||
            actual.ownedDeferredCount != 0 || actual.livePlayableCount != 0) {
            RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return VN_RUNTIME_RECREATE_REQUIRED;
        }
        if (holder.returned_) continue;
        if (!OriginalPackIdentityLeaseMatches(holder.original_, holder.owner_.pack)) {
            RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return VN_RUNTIME_RECREATE_REQUIRED;
        }
        const auto result = ReleaseOriginalPackIdentityLease(holder.original_);
        if (result != VN_OK) {
            if (result != VN_IN_USE) RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return result;
        }
        holder.returned_ = true;
    }
    return VN_OK;
}

void Engine::ForgetFinalizedOriginalDeferredPack(ActionDeferredRecordToken token) noexcept {
    if (!MatchesOriginalDeferredPackRecord(token)) return;
    assert(OriginalDeferredPackFinalizationReady(token));
    if (!OriginalDeferredPackFinalizationReady(token)) { RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return; }
    auto& original = originalDeferredPackHolders[token.slot];
    original.record_ = {}; original.pool_ = {}; original.lease_ = {};
    original.transferred_ = false; original.transferredActionFiring_ = 0; original.returned_ = false;
    original.heldCancellationOwned_ = false;
    original.claimFinalizationPending_ = false;
}

VnResult Engine::ReleaseOriginalDeferredPack(ActionDeferredRecordToken token,
    const PackPartitionLease& lease) noexcept {
    if (!MatchesOriginalDeferredPackRecord(token)) return ReleasePackIdentityLease(lease);
    auto& original = originalDeferredPackHolders[token.slot];
    if (!packComposition.SameFullOriginalLease(original.lease_, lease)) {
        RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return VN_RUNTIME_RECREATE_REQUIRED;
    }
    if (original.returned_) return VN_OK;
    if (original.transferred_ || !original.original_.Valid() ||
        !packComposition.SameFullOriginalLease(original.original_.OriginalLease(), lease))
        { RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return VN_RUNTIME_RECREATE_REQUIRED; }
    const auto result = ReleaseOriginalPackIdentityLease(original.original_);
    if (result == VN_OK) original.returned_ = true;
    else if (result == VN_IN_USE) {
        const auto state = actionDeferredRecords.State(token);
        if (state == ActionDeferredRecordState::Claimed || state == ActionDeferredRecordState::CancelRequested)
            original.claimFinalizationPending_ = true;
    } else RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    return result;
}

VnResult Engine::RetagOriginalDeferredPack(ActionDeferredRecordToken token,
    const PackPartitionLease& lease) noexcept {
    if (!MatchesOriginalDeferredPackRecord(token))
        return packComposition.RetagLiveLease(lease, PackLeaseSlice::Playable);
    auto& original = originalDeferredPackHolders[token.slot];
    if (!original.original_.Valid() || original.transferred_ || original.returned_ ||
        !packComposition.SameFullOriginalLease(original.original_.OriginalLease(), lease)) {
        RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return VN_RUNTIME_RECREATE_REQUIRED;
    }
    return RetagOriginalPackIdentityLease(original.original_, PackLeaseSlice::Playable);
}

bool Engine::OriginalDeferredClaimRetained(ActionDeferredRecordToken token,
    DeferredIntentToken pool, const PackPartitionLease& lease) const noexcept {
    if (!MatchesOriginalDeferredPackRecord(token)) return false;
    const auto& original = originalDeferredPackHolders[token.slot];
    if (!original.claimFinalizationPending_ || original.returned_ || original.transferred_ ||
        !OriginalPackIdentityLeaseMatches(original.original_, lease) ||
        original.original_.Phase() != PackComposition::OriginalLeasePhase::Live ||
        original.pool_.slot != pool.slot || original.pool_.generation != pool.generation) return false;
    ActionDeferredPairState pair{};
    return actionDeferredRecords.InspectPair(timelineDeferred, pool, token, &pair) &&
        pair.recordToken.slot == token.slot && pair.recordToken.generation == token.generation &&
        pair.poolToken.slot == pool.slot && pair.poolToken.generation == pool.generation &&
        (pair.recordState == ActionDeferredRecordState::Claimed ||
         pair.recordState == ActionDeferredRecordState::CancelRequested) &&
        pair.poolState == DeferredIntentEntryState::Claimed;
}

bool Engine::PrepareOriginalDeferredPackCommit(const EngineActionDeferredScratch& scratch) const noexcept {
    if (!scratch.pairCommitProof.Covers(actionDeferredRecords, scratch.recordToken,
                                       timelineDeferred, scratch.poolToken)) return false;
    if (!scratch.originalPackLease.Valid()) return true;
    if (!scratch.recordToken.Valid() || scratch.recordToken.slot >= originalDeferredPackHolders.size() ||
        !scratch.poolToken.Valid() || !scratch.pairCommitProof.Valid() ||
        actionDeferredRecords.State(scratch.recordToken) != ActionDeferredRecordState::Prepared ||
        scratch.originalPackLease.receiver_ != this ||
        !packComposition.MatchesOriginalLease(scratch.originalPackLease.native_) ||
        !packComposition.SameFullOriginalLease(scratch.originalPackLease.OriginalLease(), scratch.targetPackLease))
        return false;
    const auto& original = originalDeferredPackHolders[scratch.recordToken.slot];
    return !original.record_.Valid() && !original.original_.Valid();
}

void Engine::ConsumeOriginalDeferredPackPreparation(EngineActionDeferredScratch& scratch) noexcept {
    const bool ready = PrepareOriginalDeferredPackCommit(scratch);
    assert(ready);
    if (!ready) { RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return; }
    const auto token = scratch.recordToken;
    const auto pool = scratch.poolToken;
    actionDeferredRecords.ConsumePreparedPair(std::move(scratch.pairCommitProof));
    if (scratch.originalPackLease.Valid()) {
        auto& original = originalDeferredPackHolders[token.slot];
        original.lease_ = scratch.originalPackLease.OriginalLease();
        original.original_ = std::move(scratch.originalPackLease);
        original.record_ = token; original.pool_ = pool;
    }
}

bool Engine::BindOriginalDeferredPlayAttempt(EngineActionPlayStorage& storage,
    ActionDeferredRecordToken token, const PackPartitionLease& lease) noexcept {
    if (!MatchesOriginalDeferredPackRecord(token)) return false;
    auto& original = originalDeferredPackHolders[token.slot];
    if (!original.original_.Valid() || original.transferred_ || original.returned_ ||
        actionDeferredRecords.State(token) != ActionDeferredRecordState::Claimed ||
        !packComposition.SameFullOriginalLease(original.original_.OriginalLease(), lease) ||
        storage.originalPackLease.Valid() || storage.originalDeferredPackRecord.Valid()) return false;
    storage.originalDeferredPackRecord = token;
    return true;
}

bool Engine::PrepareActionPlanWorkspace(std::uint32_t steps, std::uint32_t firings) noexcept {
    if (steps > kHardActionExpandedWorkCapacity || firings > kHardActionExpandedWorkCapacity ||
        memguard::IsAudioTagged()) return false;
    const auto grow = [](auto& column, std::size_t count) {
        if (column.size() < count) column.resize(count);
    };
    try {
        grow(actionFiringPlanScratch, firings);
        grow(actionStepPlanScratch, steps);
        grow(actionVariableWriteScratch, steps);
        grow(actionSelectionResetScratch, steps);
        grow(actionFixedSelectionCommitInputs, steps);
        grow(actionQueueResetScratch, steps);
        grow(actionQueueCheckpointResetScratch, steps);
        grow(actionPlayAttemptTokens, std::min<std::size_t>(steps, actionPlayScratch.size()));
        grow(initialPendingVariableOwnerScratch, std::min<std::size_t>(steps, actionPlayScratch.size()));
        return true;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
}

bool Engine::PrepareImmediateEntryStorage(EngineImmediateEntryAttempt& attempt,
    EngineImmediateEntryStorageDemand demand) noexcept {
    if (attempt.active || attempt.selectionProducerCount != 0 || attempt.selectionCensusRoot != 0 ||
        attempt.selectionCensusGeneration != 0 || memguard::IsAudioTagged()) return false;
    for (std::uint32_t source = 0; source < attempt.plainSourceCount; ++source)
        if (attempt.plainSources[source].bindingReader.Valid()) return false;
    try {
        if (demand.queueCoordinators && !attempt.HasQueueCoordinators()) {
            detail::LogicAllocCheckpoint(detail::LogicAllocSite::ImmediateEntryStorage);
            attempt.queueCoordinators_ = std::make_unique<EngineImmediateQueueCoordinators>();
        }
        const auto grow = [](auto& column, std::uint32_t count) {
            if (column.size() >= count) return;
            detail::CheckedGrow(column, count, detail::LogicAllocSite::ImmediateEntryStorage);
            column.resize(count);
        };
        grow(attempt.plainSources, demand.plainSources);
        grow(attempt.plainStops, demand.plainStops);
        grow(attempt.privateVoices, demand.privateVoices);
        const auto count = demand.selectionProducers;
        if (attempt.selectionProducers.size() < count) attempt.selectionProducers.resize(count);
        if (attempt.selectionCommitInputs.size() < count) attempt.selectionCommitInputs.resize(count);
        if (attempt.selectionPublicationCells.size() < count) attempt.selectionPublicationCells.resize(count);
        return true;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
}

std::size_t Engine::ImmediateEntryAttemptStorageBytes() const noexcept {
    auto bytes = immediateEntryAttempts.RequestedBytes();
    const auto column = []<class T>(const std::vector<T>& values) noexcept {
        return values.capacity() * sizeof(T);
    };
    for (const auto& attempt : immediateEntryAttempts)
        bytes += column(attempt.selectionProducers) + column(attempt.selectionCommitInputs) +
            column(attempt.selectionPublicationCells) +
            column(attempt.plainSources) + column(attempt.plainStops) + column(attempt.privateVoices) +
            (attempt.originalC0Factory == nullptr ? 0u : sizeof(OriginalInitialC0FactoryRecord)) +
            (attempt.HasQueueCoordinators() ? sizeof(EngineImmediateQueueCoordinators) : 0u);
    return bytes;
}

bool Engine::PrepareIdleTree(std::uint32_t slot, std::uint32_t width) noexcept {
    if (!EnsureActionPlaySlot(slot)) return false;
    auto& storage = actionPlayStorage[slot];
    if (width == 0) return true;
    if (storage.phase != EngineFrontierAttemptPhase::Free) return false;
    if (storage.frontierPolicies.size() < width) {
        try {
            detail::CheckedGrow(storage.frontierPolicies, width, detail::LogicAllocSite::ActionPlayContainerStorage);
            storage.frontierPolicies.resize(width);
        } catch (...) {
            detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::ActionPlayContainerStorage);
            return false;
        }
    }
    return storage.PrepareQueueLinks(width) && storage.PrepareControlChildren(width) &&
        storage.playableTreeExecutor->PrepareReservationCount(width) &&
        storage.ownerLedger.PrepareDomain(FrontierOwnerKind::Mode, width) &&
        storage.ownerLedger.PrepareDomain(FrontierOwnerKind::Voice, std::min(width, voices.Capacity()));
}

bool Engine::HoldTreeWidth(PreparedTreeWidth& tree) noexcept {
    if (tree.widths) return false;
    try {
        tree.widthEntry = deferredTreeWidths.insert(tree.width);
        tree.widths = &deferredTreeWidths;
        return true;
    } catch (...) {
        detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::ActionPlayContainerStorage);
        return false;
    }
}

Engine::SuspendedDeferredMusicSlots::SuspendedDeferredMusicSlots(Engine& e) noexcept
    : engine(e), suspended(e.actionPlayScratch), width(std::exchange(e.borrowedTreeWidth, 0u)),
      owner(std::exchange(e.preparingDeferredTreeOwner, 0)) {}

Engine::SuspendedDeferredMusicSlots::~SuspendedDeferredMusicSlots() {
    engine.preparingDeferredTreeOwner = owner;
    engine.borrowedTreeWidth = width;
}

Engine::DeferredQueueDecisions::DeferredQueueDecisions(Engine& engine, const DeferredTreeBacking* tree) noexcept
    : hold(tree) {
    if (tree && tree->groups.Valid()) {
        groups.emplace(engine.armGroups, &tree->groups);
        decisions.emplace(tree->decisions.Use());
    }
}

Engine::DeferredQueueSchedule::DeferredQueueSchedule(const DeferredTreeBacking* tree) noexcept
    : hold(tree), banks(tree ? tree->banks.Use() : StableStoragePreparedUse{}),
      schedules(tree ? tree->schedules.Use() : EngineQueueScheduleStorage::PreparedUse{}) {}

Engine::BorrowedTree::BorrowedTree(Engine& engine, const DeferredTreeBacking* held, ActionFiringHandle owner, bool stopping) noexcept
    : hold(held), active(engine.borrowedTreeWidth), previous(active), use(held ? held->attempts.Use() : decltype(use){}),
      controlOwner(engine.preparingDeferredTreeOwner), previousOwner(controlOwner),
      borrowedScratch(engine.borrowedRenderScratch), previousScratch(borrowedScratch) {
    if (held) {
        const bool native = engine.CurrentNativeBacking() != nullptr;
        borrowedScratch = held->renderScratch;
        if (owner && held->bankCount && !native) {
            banks.emplace(held->banks.Use());
            schedules.emplace(held->schedules.Use());
        }
        if ((owner || stopping) && held->arms.Valid() && !native)
            arms.emplace(held->arms.Use());
        active = held->width;
        controlOwner = held->controlCount != 0 || held->queueCount != 0 || held->groupCount != 0 ? owner : 0;
        if (owner && !held->completionWidths.empty() && !native)
            composites.emplace(engine.compositeCompletionOwners, &held->completions);
        if (owner && held->groups.Valid() && !native) {
            groups.emplace(engine.armGroups, &held->groups);
            decisions.emplace(held->decisions.Use());
        }
    }
}

Engine::BorrowedTree::~BorrowedTree() {
    borrowedScratch = previousScratch;
    active = previous;
    controlOwner = previousOwner;
}

bool Engine::PrepareDeferredTrees(DeferredTreeBacking& backing) noexcept {
    if (backing.heldRenderScratch || backing.renderScratch > UINT64_MAX - heldRenderScratch) return false;
    if (backing.renderScratch &&
        !PrepareDeferredMixerScratch(voices.ConstructedSlotCount(), heldRenderScratch + backing.renderScratch))
        return false;
    if (backing.armCount && !timelineArms.PrepareBacking(backing.armCount, &backing.arms)) return false;
    if (backing.bankCount && (!PrepareQueueProgramBankBacking(backing.bankCount, &backing.banks) ||
        !queueScheduleStorage.Prepare(backing.scheduleShape, backing.bankCount, &backing.schedules,
            [this]() noexcept { return AllowNativeBackingAllocation(); }))) return false;
    // Commit the scratch charge only after every fallible preparation.
    const auto commit = [&]() noexcept {
        heldRenderScratch += backing.renderScratch;
        backing.heldRenderScratch = &heldRenderScratch;
        return true;
    };
    if (backing.count == 0) return commit();
    if (!backing.completionWidths.empty() &&
        !compositeCompletionOwners.PrepareBacking(backing.completionWidths, &backing.completions)) return false;
    if (backing.groupCount != 0 &&
        (!decisions.PrepareBacking(backing.groupCount, &backing.decisions) ||
         !armGroups.PrepareBacking(backing.groupCount, backing.groupMembers, &backing.groups))) return false;
    if (backing.queueCount != 0 && !queueInstances.PrepareBacking(backing.queueCount,
            backing.conditionalCount, &backing.queues)) return false;
    if (backing.controlCount != 0 && !variableControlInstances.PrepareBacking(
            backing.controlCount, &backing.variableControls)) return false;
    const auto width = std::max(RequiredDeferredTreeWidth(), backing.width);
    if (!actionPlayScratch.PrepareBacking(backing.count, backing.count,
            [this, width](const auto& scratch) noexcept { return CanPrepareIdleTree(scratch, width); },
            [this, width](std::uint32_t slot) noexcept { return PrepareIdleTree(slot, width); },
            &backing.attempts, true)) return false;
    return HoldTreeWidth(backing) && commit();
}
} // namespace harken
