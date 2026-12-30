#include "../Engine.h"

namespace harken {
auto Engine::OriginalQueueConditionalForAttempt(
    const EngineImmediateEntryAttempt& attempt) const noexcept -> const OriginalQueueConditionalHolder* {
    const auto queue = attempt.queueContinuationQueue;
    if (!OwnsImmediateEntryAttemptStorage(attempt) || !attempt.active ||
        !queue.Valid() || queue.slot >= originalQueueConditionalHolders.size()) return nullptr;
    const auto& holder = originalQueueConditionalHolders[queue.slot];
    const auto original = holder.baseline.Token();
    return original.slot == queue.slot && original.generation == queue.generation &&
        holder.service.token == attempt.initialService ? &holder : nullptr;
}

bool Engine::PrepareOriginalQueueConditional(QueueInstanceToken queue,
    const ConditionalQueuePrepareRequest& request, PreparedQueueConditionalV1* out,
    QueueInstanceTable::OriginalConditionalFutureReservation** issued) noexcept {
    if (out == nullptr || (issued != nullptr && *issued != nullptr) ||
        !queue.Valid() || queue.slot >= originalQueueConditionalHolders.size() ||
        queue.slot >= originalQueueLifetimeHolders.size())
        return false;
    auto& holder = originalQueueConditionalHolders[queue.slot];
    const auto& parent = originalQueueLifetimeHolders[queue.slot];
    if (!queueInstances.OriginalConditionalOwnerEmpty(holder.baseline, holder.clock) ||
        !queueInstances.IsOriginalLifetimePinFor(parent, queue)) return false;
    // No post-prepare fallible tail: the real factory writes the stable cap.
    const auto* service = originalQueueFactoryLifetimeHolders[queue.slot].service_;
    auto queueUse = UseDeferredQueueRows(service ? service->service_ : nullptr);
    if (!queueInstances.PrepareConditional(queue, request, out, parent, &holder.baseline)) return false;
    if (issued != nullptr) *issued = &holder.baseline;
    return true;
}

bool Engine::PrepareIssuedOriginalQueueConditionalClock(
    QueueInstanceTable::OriginalConditionalFutureReservation& issued,
    const OriginalQueueFutureGroupRegistration& originalC0,
    const OriginalQueueFutureGroupRegistration& originalC1) noexcept {
    const auto queue = issued.Token();
    if (ResolveOriginalQueueConditionalBaseline(this, queueInstances, queue) != &issued ||
        !queueInstances.IsAssociatedOriginalConditional(issued)) return false;
    auto& holder = originalQueueConditionalHolders[queue.slot];
    if (!queueInstances.PrepareOriginalConditionalLaneClock(issued,
        originalQueueLifetimeHolders[queue.slot], timelinePool, originalC0, originalC1,
        &holder.clock)) return false;
    holder.initialGroup = &originalC0;
    holder.conditionalGroup = &originalC1;
    return true;
}

bool Engine::AssociateOriginalQueueCurrentFromFactoryOutputs(const EngineActionPlayScratch& scratch,
    const OriginalSingleCurrentHolder& current, EngineImmediateEntryAttempt& attempt) noexcept {
    if (scratch.row == nullptr || scratch.initialOriginalConditional == nullptr ||
        !scratch.prepared || scratch.voiceStartCount != 1 || scratch.variableControl ||
        !scratch.row->queueFirstContinuationLane || !scratch.row->queueTimingPending ||
        current.state != OriginalSingleCurrentHolder::State::Prepared ||
        current.originalTable != &playableInstances || !current.bundle.Valid()) return false;
    const auto& row = *scratch.row;
    const auto queue = scratch.initialOriginalConditional->Token();
    if (!queue.Valid() || queue.slot >= queueInstances.Capacity() ||
        ResolveOriginalQueueConditionalBaseline(this, queueInstances, queue) !=
            scratch.initialOriginalConditional || !row.InvocationValid() ||
        !SameOriginalSingleArm(current.originalCurrentSourceArm, scratch.voiceStarts[0].arm) ||
        current.originalCurrentSourceIdentity != scratch.voiceStarts[0].renderHandle ||
        current.originalRoot != row.rootInstance ||
        !queueInstances.IsOriginalConditionalFutureReservationFor(
            *scratch.initialOriginalConditional, originalQueueLifetimeHolders[queue.slot], queue,
            scratch.initialOriginalConditionalVersion, current.originalCurrentSingleDecision,
            current.originalCurrentOccurrence)) return false;
    bool actualScratch = false;
    for (const auto& prepared : actionPlayScratch) actualScratch |= &prepared == &scratch;
    const auto slot = static_cast<std::uint32_t>(current.originalArranging);
    if (!actualScratch || slot >= originalSingleCurrentHolders.size() ||
        &originalSingleCurrentHolders[slot] != &current) return false;
    auto& holder = originalQueueConditionalHolders[queue.slot];
    if (holder.current != nullptr || holder.initialGroup == nullptr ||
        holder.conditionalGroup == nullptr || !holder.clock.Valid()) return false;
    if (row.identity == attempt.initialService && row.QueueFiling().queueTransitionGroupArmCount <= 1u &&
        row.QueueFiling().queueSourceControlArmCount == 0u && !row.QueueFiling().queueTransition.Valid()) {
        if (!OwnsImmediateEntryAttemptStorage(attempt) || !attempt.active ||
            attempt.root != scratch.initialOriginalGroupRoot ||
            attempt.generation != scratch.initialOriginalGroupAttemptGeneration ||
            attempt.queueContinuationService != row.identity ||
            !attempt.QueueCoordinators().queueContinuationPrimaryGroup.Exact() ||
            attempt.QueueCoordinators().queueContinuationPrimaryGroup.committedRow >= originalQueueGroupHolders.size())
            return false;
        const auto& primary = originalQueueGroupHolders[
            attempt.QueueCoordinators().queueContinuationPrimaryGroup.committedRow];
        OriginalImmediateLaneAttemptLifetimePin lane;
        if (!timelinePool.IsOriginalQueueFutureGroupRegistrationFor(primary,
                attempt.QueueCoordinators().queueContinuationPrimaryGroup) ||
            !BorrowOriginalImmediateEntryLane(attempt, &lane) ||
            !timelinePool.BindImmediateLaneGroupOwner(primary.Identity(), immediateActionLane,
                attempt.root, attempt.lane.slot, attempt.lane.generation) ||
            !timelinePool.BindImmediateLaneGroupOwner(holder.conditionalGroup->Identity(),
                immediateActionLane, attempt.root, attempt.lane.slot, attempt.lane.generation) ||
            !OriginalImmediateLaneConditionalProjection::PrepareUnbound(queueInstances,
                originalQueueLifetimeHolders[queue.slot], holder.baseline, holder.clock,
                timelinePool, primary, *holder.conditionalGroup, lane, &holder.projection))
            return false;
    }
    if (holder.projection.Valid()) {
        auto* bank = OriginalQueueBankHolderFor(row.QueueFiling().queueSuccessorProgramBank);
        if (holder.initialFutureCaptured || holder.initialFutureBank.Valid() ||
            (row.QueueFiling().queueSuccessorProgramBank != nullptr &&
             (bank == nullptr || !bank->baseline.Borrow(&holder.initialFutureBank))))
            return false;
        // This copy is issued beside the genuine Current, conditional and
        // group factories. Reset cannot reconstruct it from selected aliases.
        holder.initialFuture = row.QueueFiling();
        holder.initialFuture.queueConditional = scratch.initialOriginalConditionalVersion;
        holder.initialFutureCaptured = true;
    }
    holder.current = &current;
    holder.service = {row.identity, row.ownerInstance, row.ownerEpoch, row.invocationGeneration};
    holder.invocationGeneration = row.invocationGeneration;
    return true;
}

auto Engine::OriginalQueueConditionalForService(
    const EnginePlayableServiceRow& row) const noexcept -> const OriginalQueueConditionalHolder* {
    const auto queue = row.queueInstance;
    if (!row.InvocationValid() || !queue.Valid() ||
        queue.slot >= originalQueueConditionalHolders.size())
        return nullptr;
    const auto& holder = originalQueueConditionalHolders[queue.slot];
    const auto original = holder.baseline.Token();
    if (!holder.initialFutureCaptured || holder.current == nullptr || !holder.baseline.Valid() ||
        original.slot != queue.slot || original.generation != queue.generation ||
        holder.service.token != row.identity || holder.service.owner != row.ownerInstance ||
        holder.service.epoch != row.ownerEpoch ||
        holder.invocationGeneration != row.invocationGeneration ||
        holder.service.invocationGeneration != row.invocationGeneration || row.quarantined ||
        row.identity.slot >= playableServices.size() || &playableServices[row.identity.slot] != &row ||
        !playablePartitions.Owns(row.partition, row.identity)) return nullptr;
    const auto* bank = holder.initialFuture.queueSuccessorProgramBank;
    if (bank != nullptr && (!holder.initialFutureBank.Valid() ||
            holder.initialFutureBank.Generation() != bank->Generation())) return nullptr;
    return &holder;
}

void Engine::ReflectOriginalQueueFiling(EnginePlayableServiceRow& row) noexcept {
    const auto* holder = OriginalQueueInitialFilingFor(row);
    if (holder == nullptr) return;
    const auto& original = holder->initialFuture;
    if (row.QueueFiling().queueDecision.slot == original.queueDecision.slot &&
        row.QueueFiling().queueDecision.generation == original.queueDecision.generation &&
        row.QueueFiling().queueConditional.version == original.queueConditional.version &&
        row.QueueFiling().queueSuccessorProgramBank == original.queueSuccessorProgramBank)
        row.QueueFiling() = original;
}

bool Engine::BindOriginalQueueClocksFromActualPlacement(EngineImmediateEntryAttempt& attempt,
    PrivateImmediateLanePlacementProof* placement) noexcept {
    if (placement == nullptr || !immediateActionLane.IsPrivatePlacementProofFor(
            *placement, attempt.lane, attempt.root)) return false;
    auto* original = OriginalQueueConditionalForAttempt(attempt);
    if (original != nullptr && original->current != nullptr) {
        auto& holder = *original;
        const auto* row = ResolvePlayableService(holder.service);
        if (row == nullptr || !row->InvocationValid() ||
            row->invocationGeneration != holder.invocationGeneration ||
            row->PendingImmediateCohortRoot() != attempt.root || !row->queueTimingPending) return true;
        if (holder.initialGroup == nullptr || holder.conditionalGroup == nullptr ||
            holder.current->state != OriginalSingleCurrentHolder::State::Prepared ||
            !holder.current->bundle.Valid()) return false;
        PrivateOriginalQueueGroupClockProof proof;
        if (!timelinePool.ProvePrivateOriginalQueueGroupClock(*holder.initialGroup,
                *holder.conditionalGroup, placement, &proof)) return false;
        const bool bound = BindInitialOriginalSingleQueueClock(holder.baseline,
            originalQueueLifetimeHolders[attempt.queueContinuationQueue.slot], holder.clock,
            proof, holder.current->bundle);
        const bool returned = proof.ReturnPlacement(placement);
        if (!bound || !returned ||
            (holder.projection.Valid() && !holder.projection.BindPrepared())) return false;
    }
    return true;
}

bool Engine::AbortIssuedOriginalQueueConditional(PreparedQueueConditionalV1& prepared,
    PreparedQueueInstanceV1* acquired,
    QueueInstanceTable::OriginalConditionalFutureReservation*& issued,
    QueueInstanceToken originalQueue, ConditionalQueueVersionToken issuedVersion, DecisionToken decision,
    OccurrenceToken current) noexcept {
    if (issued == nullptr) return true;
    if (!originalQueue.Valid() || originalQueue.slot >= originalQueueConditionalHolders.size() ||
        &originalQueueConditionalHolders[originalQueue.slot].baseline != issued) return false;
    // Native End may already have returned this Engine's own cap. An alias
    // to a new episode is rejected by the original full version check.
    if (!issued->Valid()) { issued = nullptr; return true; }
    const auto queue = issued->Token();
    if (queue.slot != originalQueue.slot || queue.generation != originalQueue.generation ||
        ResolveOriginalQueueConditionalBaseline(this, queueInstances, queue) != issued ||
        issued->Version().version != issuedVersion.version ||
        !queueInstances.IsOriginalConditionalFutureReservationFor(*issued,
            originalQueueLifetimeHolders[queue.slot], queue, issuedVersion, decision, current))
        return false;
    bool ended = false;
    if (prepared.Valid()) {
        if (prepared.Version().version != issuedVersion.version) return false;
        ended = queueInstances.CancelPreparedConditional(&prepared);
    } else if (acquired != nullptr && acquired->Valid()) {
        ended = queueInstances.RollbackInitializingConditional(*acquired,
            queue, issuedVersion, decision);
    } else {
        ended = queueInstances.RetireConditionalForAbort(queue, issuedVersion, decision);
    }
    if (!ended) return false;
    // The authentic native End callback, not this alias, returned own loans.
    issued = nullptr;
    return true;
}

auto Engine::CaptureMonitorOwner(PlayableInstanceHandle owner) const noexcept -> MonitorLifecycleFacts {
    MonitorLifecycleFacts facts{};
#if HARKEN_ENGINE_DEV
    if (!playableInstances.CaptureMonitorFacts(owner, &facts)) {
        facts.identityObservationIncomplete = owner != 0;
        return facts;
    }
    facts.parentPlayable = owner;
    facts.resourceOwner = owner;
#endif
    return facts;
}

bool Engine::PrepareOriginalQueueAcquire(const QueueInstanceCreateRequest& create,
    PreparedQueueInstanceV1* prepared,
    const OriginalPlayableServiceLifetimeHolder* service,
    EngineActionPlayScratch* checkpointOwner) noexcept {
    if (service != nullptr && (service->engine_ != this || service->service_ == nullptr ||
            !service->service_->actionPrepared || !MatchesOriginalPlayableServicePackDuty(*service) ||
            playablePartitions.Published(service->service_->partition, service->service_->identity) ||
            create.world != service->invocation_->worldGeneration ||
            create.projectId != service->invocation_->projectId)) return false;
    QueueCheckpointTable::BackingPreparation checkpoint;
    EngineFrontierAttemptToken borrower{};
    if (create.resumePosition) {
        if (checkpointOwner != nullptr) {
            borrower = NativeBackingTokenFor(*checkpointOwner);
            if (!borrower.Valid() || !checkpointOwner->queueRolesBorrowed ||
                !checkpointOwner->queueCheckpointBacking.Split(1, &checkpoint)) return false;
        } else if (!queueCheckpoints.PrepareBacking(1, &checkpoint)) return false;
    }
    const auto returnCheckpoint = [&]() noexcept {
        if (!borrower.Valid()) return;
        const bool returned = checkpoint.ReturnTo(&checkpointOwner->queueCheckpointBacking);
        assert(returned);
        (void)returned;
    };
    QueueInstanceTable::OriginalLifetimePin original;
    auto observedCreate = create;
    observedCreate.monitorIdentity = CaptureMonitorOwner(create.rootInstance);
    auto queueUse = UseDeferredQueueRows(service == nullptr ? nullptr : service->service_);
    if (!queueInstances.PrepareAcquire(observedCreate, prepared, &original)) {
        returnCheckpoint();
        return false;
    }
    const auto token = original.Token();
    if (token.slot >= originalQueueLifetimeHolders.size() ||
        originalQueueLifetimeHolders[token.slot].Valid()) {
        const bool cancelled = queueInstances.CancelPreparedAcquire(prepared, &original);
        assert(cancelled);
        returnCheckpoint();
        RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    originalQueueLifetimeHolders[token.slot] = std::move(original);
    auto& factory = originalQueueFactoryLifetimeHolders[token.slot];
    factory.engine_ = this;
    factory.preparation_ = prepared;
    factory.service_ = service;
    factory.queue_ = token;
    factory.create_ = create;
    factory.checkpointBacking_ = std::move(checkpoint);
    factory.checkpointBorrower_ = borrower;
    factory.state_ = OriginalQueueFactoryLifetimeHolder::State::Acquired;
    return true;
}

bool Engine::StoreOriginalQueueCheckpoint(QueueInstanceToken token, const QueueCheckpointKey& key,
    const QueueCheckpointImage& image) noexcept {
    if (!token.Valid() || token.slot >= originalQueueFactoryLifetimeHolders.size() ||
        token.slot >= originalQueueLifetimeHolders.size()) return false;
    auto& factory = originalQueueFactoryLifetimeHolders[token.slot];
    const auto& create = factory.create_;
    if (factory.engine_ != this || factory.queue_.slot != token.slot ||
        factory.queue_.generation != token.generation || !factory.checkpointBacking_.Valid() ||
        !queueInstances.IsOriginalLifetimePinFor(originalQueueLifetimeHolders[token.slot], token) ||
        key.world != create.world || key.containerStableId != create.containerStableId ||
        key.programSemanticFingerprint != create.programSemanticFingerprint || key.resetEpoch != create.resetEpoch ||
        key.emitterSlot != create.emitterSlot || key.emitterGeneration != create.emitterGeneration) return false;
    // An emitter can disappear while its last queued sound is still finishing.
    if (key.emitterSlot != UINT32_MAX && !emitters.IsLive(
            (static_cast<std::uint64_t>(key.emitterGeneration) << 32) | key.emitterSlot)) return true;
    const auto use = factory.checkpointBacking_.Use();
    return queueCheckpoints.Store(key, image);
}

bool Engine::JoinOriginalQueueFactoryLifetime(const PreparedQueueInstanceV1& preparation,
    const PlayableInstanceTable::PreparedParentLinksProof& links) noexcept {
    const auto token = preparation.Token();
    if (!token.Valid() || token.slot >= originalQueueFactoryLifetimeHolders.size()) return false;
    auto& factory = originalQueueFactoryLifetimeHolders[token.slot];
    const auto* service = factory.service_;
    if (factory.engine_ != this || factory.preparation_ != &preparation ||
            factory.state_ != OriginalQueueFactoryLifetimeHolder::State::Acquired ||
            factory.queue_.slot != token.slot || factory.queue_.generation != token.generation ||
            service == nullptr || service->service_ == nullptr || !service->service_->actionPrepared ||
            !MatchesOriginalPlayableServicePackDuty(*service) ||
            playablePartitions.Published(service->service_->partition, service->service_->identity) ||
            !queueInstances.IsOriginalLifetimePinFor(originalQueueLifetimeHolders[token.slot], token))
        return false;
    const auto queueRoot = factory.create_.rootInstance;
    if ((!playableInstances.MatchesPreparedOriginalAncestry(links, queueRoot, service->reference_.owner) &&
            !playableInstances.MatchesPreparedOriginalAncestry(links, service->reference_.owner, queueRoot)) ||
            ResolveOriginalPlayableBaseline(this, playableInstances, queueRoot) == nullptr) return false;
    factory.state_ = OriginalQueueFactoryLifetimeHolder::State::Joined;
    if (originalQueueFactoryLifetimeHookForTest != nullptr)
        originalQueueFactoryLifetimeHookForTest(*this, factory, originalQueueFactoryLifetimeContextForTest);
    return true;
}

bool Engine::BorrowOriginalQueueFactoryLifetime(const OriginalQueueFactoryLifetimeHolder& factory,
    OriginalQueueFactoryLifetimePin* out) noexcept {
    const auto token = factory.queue_;
    if (out == nullptr || out->engine_ != nullptr || factory.engine_ != this ||
            factory.state_ != OriginalQueueFactoryLifetimeHolder::State::Joined || !token.Valid() ||
            token.slot >= originalQueueFactoryLifetimeHolders.size() ||
            &originalQueueFactoryLifetimeHolders[token.slot] != &factory || factory.service_ == nullptr ||
            !queueInstances.IsOriginalLifetimePinFor(originalQueueLifetimeHolders[token.slot], token))
        return false;
    const auto* root = ResolveOriginalPlayableBaseline(this, playableInstances, factory.create_.rootInstance);
    OriginalQueueFactoryLifetimePin loan;
    if (root == nullptr || !originalQueueLifetimeHolders[token.slot].Borrow(&loan.queue_) ||
            !factory.service_->Borrow(&loan.service_) || !root->Borrow(&loan.root_)) return false;
    loan.engine_ = this;
    loan.create_ = factory.create_;
    *out = std::move(loan);
    return true;
}

bool Engine::CloneOriginalQueueFactoryLifetime(const OriginalQueueFactoryLifetimePin& original,
    OriginalQueueFactoryLifetimePin* out) noexcept {
    if (out == nullptr || out->engine_ != nullptr || original.engine_ != this || !original.Valid()) return false;
    OriginalQueueFactoryLifetimePin loan;
    if (!original.queue_.Borrow(&loan.queue_) || !original.service_.Borrow(&loan.service_) ||
            !original.root_.Borrow(&loan.root_)) return false;
    loan.engine_ = this;
    loan.create_ = original.create_;
    *out = std::move(loan);
    return true;
}

bool Engine::CancelOriginalQueueAcquire(PreparedQueueInstanceV1* prepared) noexcept {
    if (prepared == nullptr) return false;
    const auto token = prepared->Token();
    if (!token.Valid() || token.slot >= originalQueueLifetimeHolders.size()) return false;
    auto& original = originalQueueLifetimeHolders[token.slot];
    auto& factory = originalQueueFactoryLifetimeHolders[token.slot];
    QueueCheckpointTable::BackingPreparation* destination = nullptr;
    if (!PrepareOriginalQueueCheckpointReturn(factory, &destination)) return false;
    CloseOriginalQueueFactoryLifetime(token);
    if (!queueInstances.CancelPreparedAcquire(prepared, original.Valid() ? &original : nullptr)) return false;
    return FinishOriginalQueueCheckpointReturn(factory, destination);
}

bool Engine::ReleaseOriginalQueue(QueueInstanceToken token) noexcept {
    if (!token.Valid() || token.slot >= originalQueueLifetimeHolders.size()) return false;
    auto& original = originalQueueLifetimeHolders[token.slot];
    auto& factory = originalQueueFactoryLifetimeHolders[token.slot];
    QueueCheckpointTable::BackingPreparation* destination = nullptr;
    if (!PrepareOriginalQueueCheckpointReturn(factory, &destination)) return false;
    CloseOriginalQueueFactoryLifetime(token);
    if (!queueInstances.Release(token, original.Valid() ? &original : nullptr)) return false;
    return FinishOriginalQueueCheckpointReturn(factory, destination);
}

bool Engine::BindInitialOriginalSingleQueueClock(
    const QueueInstanceTable::OriginalConditionalFutureReservation& original,
    const QueueInstanceTable::OriginalLifetimePin& parentOriginal,
    const QueueInstanceTable::OriginalConditionalLaneClock& clock,
    const PrivateOriginalQueueGroupClockProof& privateClock,
    const PreparedSingleCurrentOriginBundle& current) noexcept {
    if (current.sources_ != &originalSourceSubmissions || current.voices_ != &voices ||
        current.arms_ != &timelineArms || current.decisions_ != &decisions ||
        current.occurrences_ != &timelineOccurrences || current.logicalVoices_ != &ledger ||
        current.instances_ != &playableInstances || !current.ObserveInstalled() ||
        !queueInstances.IsOriginalConditionalLaneClockFor(clock, original, parentOriginal)) return false;
    const auto root = current.logical_.parent.internalToken;
    const auto parent = playableInstances.Classify(root);
    const auto arranging = playableInstances.Classify(current.arrangingInstance_);
    if (!parent.live || parent.lifecycle != PlayableLifecycle::Active || parent.scheduleEpoch == 0 ||
        !arranging.live || arranging.lifecycle != PlayableLifecycle::Active) return false;
    // The genuine Bundle authenticated the prepared ancestry. Recheck the
    // same receiver's live full-generation chain before binding its Current.
    auto child = current.arrangingInstance_;
    bool sameRoot = child == root;
    for (std::uint32_t depth = 0; !sameRoot && depth < playableInstances.Capacity(); ++depth) {
        const auto node = playableInstances.Classify(child);
        if (!node.live || node.lifecycle != PlayableLifecycle::Active || node.parent == 0) return false;
        child = node.parent;
        sameRoot = child == root;
    }
    if (!sameRoot) return false;
    TimelineArmObservation installed{};
    if (!timelineArms.Observe(current.arm_, &installed) || installed.armedCompletionSequence == 0 ||
        installed.startedBlockSequence != 0 || installed.logicalCompletionSequence != 0 ||
        installed.tombstoneAudioSequence != 0 ||
        (installed.state != ArmState::Armed && installed.state != ArmState::Published)) return false;
    return queueInstances.BindPrivateInitialOriginalConditionalClock(original, parentOriginal, clock,
        timelinePool, privateClock, timelineArms, decisions, current.arm_, root, parent.scheduleEpoch,
        current.logical_.completionMutation.occurrence, current.logical_.completionMutation.owner,
        installed.armedCompletionSequence);
}

bool Engine::BorrowOriginalQueueLifetime(const EnginePlayableServiceReference& service,
    QueueInstanceTable::OriginalLifetimePin* out) noexcept {
    auto* row = ResolvePlayableService(service);
    if (row == nullptr || !row->InvocationValid() ||
        !playablePartitions.Owns(row->partition, row->identity) ||
        !row->queueInstance.Valid() || row->queueInstance.slot >= queueInstances.Capacity())
        return false;
    const auto& original = originalQueueLifetimeHolders[row->queueInstance.slot];
    return queueInstances.IsOriginalLifetimePinFor(original, row->queueInstance) &&
        original.Borrow(out);
}

auto Engine::ConsumeOriginalQueueLaneGroup(
    PrivateImmediateLaneGroupTransferProof&& proof,
    OriginalQueueFutureGroupRegistration** issued) noexcept -> ScheduleGroupSliceIdentity {
    const auto identity = proof.Identity();
    if ((issued != nullptr && *issued != nullptr) || !identity.Exact() || identity.committedRow >= originalQueueGroupHolders.size() ||
        originalQueueGroupHolders.data() == nullptr) return {};
    auto& original = originalQueueGroupHolders[identity.committedRow];
    if (!timelinePool.ConsumePrivateImmediateLaneGroupTransfer(std::move(proof), &original))
        return {};
    assert(timelinePool.IsOriginalQueueFutureGroupRegistrationFor(original, identity));
    if (issued != nullptr) *issued = &original;
    return identity;
}

bool Engine::ReserveOriginalQueueLaneGroup(std::uint64_t cohortRoot,
    std::uint64_t anchor, const ScheduleGroupSliceInput& input,
    const TimelineArmTable& arms, ScheduleGroupSliceIdentity* out,
    PreparedPrivateImmediateLaneGroup* callerOriginal,
    OriginalQueueFutureGroupRegistration** issued) noexcept {
    if (issued != nullptr && (*issued != nullptr || callerOriginal != nullptr)) return false;
    if (callerOriginal != nullptr)
        return timelinePool.ReserveImmediateLaneGroup(cohortRoot, anchor, input, arms,
            out, callerOriginal);
    if (out == nullptr || out->Valid()) return false;
    ScheduleGroupSliceIdentity identity{};
    PreparedPrivateImmediateLaneGroup original;
    if (!timelinePool.ReserveImmediateLaneGroup(cohortRoot, anchor, input, arms,
            &identity, &original)) return false;
    PrivateImmediateLaneGroupTransferProof proof;
    if (timelinePool.ProvePrivateImmediateLaneGroupTransfer(original, cohortRoot,
            anchor, input, arms, &proof)) {
        const auto consumed = ConsumeOriginalQueueLaneGroup(std::move(proof), issued);
        if (consumed.Exact()) { *out = consumed; return true; }
    }
    proof.Release();
    const bool cancelled = timelinePool.CancelPrivateImmediateLaneGroup(&original, &identity);
    assert(cancelled);
    if (!cancelled) RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    return false;
}

bool Engine::BorrowOriginalQueueFutureGroup(const EnginePlayableServiceReference& service,
    const ScheduleGroupSliceIdentity& identity,
    OriginalQueueFutureGroupLifetimePin* out) noexcept {
    auto* row = ResolvePlayableService(service);
    if (row == nullptr || !row->InvocationValid() ||
        !playablePartitions.Owns(row->partition, row->identity) ||
        identity.committedRow >= originalQueueGroupHolders.size()) return false;
    const auto sameDecision = [](DecisionToken left, DecisionToken right) noexcept {
        return left.Valid() && right.Valid() && left.slot == right.slot &&
            left.generation == right.generation;
    };
    if (!sameDecision(identity.decision, row->initialQueueEntryDecision) &&
        (!row->HasFeatureArrays() || !sameDecision(identity.decision, row->QueueFiling().queueDecision)) &&
        !sameDecision(identity.decision, row->queueArrivalDecision)) return false;
    const auto& original = originalQueueGroupHolders[identity.committedRow];
    return timelinePool.IsOriginalQueueFutureGroupRegistrationFor(original, identity,
            row->PendingImmediateCohortRoot()) && original.BorrowLifetime(out);
}

bool Engine::PrepareBusDefinitionCapacity(std::uint64_t required) noexcept {
    if (required <= BusCapacity()) return true;
    if (required >= UINT32_MAX) return false;
    const auto count = static_cast<std::uint32_t>(required);
    try {
        detail::LogicAllocCheckpoint(detail::LogicAllocSite::BusDefinitionStorage);
        const auto grow = [count](auto& rows, auto value) {
            rows.reserve(count); rows.resize(count, value);
        };
        grow(influenceVisited, 0); grow(influenceStack, 0);
        grow(busOwnerCookies, 0); grow(busTopologyOwnerIds, 0);
        grow(busVolumePublished, 0); grow(busEffectSlotBypass, 0);
        grow(busFaderAfterSlots, config.fxSlotsPerBus);
        grow(busMuted, 0); grow(busSoloed, 0); grow(busOutputLayout, config.mixChannelLayout);
        if (!busTargets.PrepareBusCapacity(count) ||
            !topologyPlans.PrepareBusCapacity(count) || !preparedTopologyPlans.PrepareBusCapacity(count) ||
            !buses.PrepareDefinitionCapacity(count)) return false;
        busDefinitionCapacity = count;
        return true;
    } catch (...) { detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::BusDefinitionStorage); return false; }
}

bool Engine::PrepareBusOwnerCapacity(std::uint64_t required) noexcept {
    if (required >= UINT32_MAX) return false;
    const auto count = static_cast<std::size_t>(required);
    try {
        // Publish matching lengths only after every allocation succeeds.
        const auto reserve = [count](auto& rows) {
            using Row = typename std::decay_t<decltype(rows)>::value_type;
            static_assert(std::is_nothrow_default_constructible_v<Row>);
            detail::CheckedGrow(rows, count, detail::LogicAllocSite::BusOwnerStorage);
            rows.reserve(count);
        };
        reserve(busTopologyOwners); reserve(previewMasterHolders);
        reserve(currentWorldBusAdmission); reserve(preparedOwnerClaims);
        reserve(preparedPreviewOwnerSlots);
        const auto grow = [count](auto& rows) { if (rows.size() < count) rows.resize(count); };
        grow(busTopologyOwners); grow(previewMasterHolders); grow(currentWorldBusAdmission);
        grow(preparedOwnerClaims);
        if (preparedPreviewOwnerSlots.size() < count) preparedPreviewOwnerSlots.resize(count, UINT32_MAX);
        return true;
    } catch (...) { detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::BusOwnerStorage); return false; }
}
} // namespace harken
