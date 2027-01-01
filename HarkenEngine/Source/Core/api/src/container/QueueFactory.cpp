#include "../Engine.h"

namespace harken {
bool Engine::PrepareOriginalInitialSingleQueueOriginFromFactoryOutputs(
    EngineImmediateEntryAttempt& attempt, EngineActionPlayScratch& scratch,
    const EnginePreparedTimelineVoiceStart& voice, OriginalSingleCurrentHolder& current,
    const PlayableInstanceTable::PreparedParentLinksProof& links,
    const PreparedDecisionReservation& decisionPreparation,
    const TimelineArmTable::PreparedCommitProof& armPreparation,
    const VoicePool::PreparedCommitProof& voicePreparation,
    const CommandQueue::PreparedBatchProof& batch,
    const LogicCommitCoordinator::PreparedIssue& actualIssue,
    const DecisionTable::PreparedTicketCommitProof& actualCurrentTicket) noexcept {
    const auto sequence = actualIssue.Sequence();
    if (attempt.originalC0Factory == nullptr) return false;
    auto& record = *attempt.originalC0Factory;
    if (!OriginalInitialC0FactoryRequested(attempt) ||
        record.phase_ != OriginalInitialC0FactoryRecord::Phase::Staging || record.marker_ != 0 ||
        nextOriginalInitialC0FactoryMarker == UINT64_MAX ||
        !logicCommits.IsOriginalPreparedIssueFor(actualIssue) || sequence == 0 ||
        !actualCurrentTicket.Associated(&decisions, &decisionPreparation) ||
        actualCurrentTicket.Sequence() != sequence ||
        actualCurrentTicket.Token().slot != current.originalCurrentSingleDecision.slot ||
        actualCurrentTicket.Token().generation != current.originalCurrentSingleDecision.generation ||
        attempt.gate.Observe(attempt.generation) != ImmediateEntryAttemptState::Preparing ||
        !scratch.prepared || scratch.row == nullptr || scratch.variableControl || scratch.voiceStartCount != 1 ||
        &scratch.voiceStarts[0] != &voice || scratch.initialOriginalConditional == nullptr ||
        !scratch.initialOriginalConditionalVersion.Valid() || !scratch.queueConditional.Valid() ||
        !voice.prepared || !voice.armPreparation.pendingImmediateStart ||
        voice.armPreparation.parentGroup.Valid() || voice.armPreparation.memberIndex != UINT16_MAX ||
        current.state != OriginalSingleCurrentHolder::State::Prepared ||
        current.originalTable != &playableInstances || !current.bundle.HasOriginalPlayableRetention() ||
        !SameOriginalSingleArm(current.originalCurrentSourceArm, voice.arm)) return false;
    bool actualScratch = false;
    for (const auto& original : actionPlayScratch) actualScratch |= &original == &scratch;
    const auto currentSlot = static_cast<std::uint32_t>(current.originalArranging);
    if (!actualScratch || currentSlot >= originalSingleCurrentHolders.size() ||
        &originalSingleCurrentHolders[currentSlot] != &current) return false;
    const auto& row = *scratch.row;
    if (!row.queueFirstContinuationLane || !row.queueTimingPending || !row.pendingImmediateEntry ||
        !row.actionPrepared || !row.InvocationValid() || row.Invocation().actionFiring != attempt.root ||
        row.PendingImmediateCohortRoot() != attempt.root || row.ownerInstance != scratch.instance.Handle() ||
        row.ownerEpoch != scratch.instance.ScheduleEpoch() || row.rootInstance != scratch.instance.Handle() ||
        ResolvePlayableService(row.identity, row.ownerInstance, row.ownerEpoch) != &row ||
        !playablePartitions.Owns(row.partition, row.identity) || row.QueuePayload().queueUnplacedGroupCount != 2 ||
        !MatchesOriginalInitialSingleQueueCurrentGeometry(scratch) || row.QueuePayload().queueInitialCurrentDelayedCount != 0 ||
        row.QueuePayload().queueCurrentProgramBank == nullptr || row.QueuePayload().queueCurrentProgramBank->programCount != 1 ||
        row.queueInstance.slot >= queueInstances.Capacity() ||
        current.originalRoot != scratch.instance.Handle() ||
        !SameCompletionOwner(current.originalCurrentCompletionOwner, voice.ledgerPreparation.completionMutation.owner) ||
        current.originalCurrentOccurrence.slot != row.QueuePayload().queueCurrentOccurrence.slot ||
        current.originalCurrentOccurrence.generation != row.QueuePayload().queueCurrentOccurrence.generation ||
        !timelinePool.Epoch()) return false;
    const bool mixed = HasInitialSoundQueueCohort(attempt);
    if (mixed ? !MatchesInitialSoundQueueParticipant(attempt, row, true) :
        (attempt.initialService != row.identity || attempt.initialInvocationGeneration != row.invocationGeneration)) return false;
    const auto occurrence = voice.progressOccurrence;
    auto* preparation = OriginalSinglePreparationForArm(voice.arm);
    if (preparation == nullptr || occurrence.generation == 0 ||
        occurrence.slot >= originalSingleOccurrenceCommitProofs.size() ||
        !current.bundle.MatchesPrepared(links, decisionPreparation,
            originalSingleOccurrenceCommitProofs[occurrence.slot], preparation->ledgerCommit_,
            armPreparation, voicePreparation, voice.voicePreparation, batch)) return false;
    if (!decisions.OwnsOpenPreparedReservation(attempt.QueueCoordinators().initialQueueCoordinatorReservation) ||
        !decisions.OwnsOpenPreparedReservation(attempt.QueueCoordinators().queueContinuationCoordinatorReservation)) return false;
    const auto& c0 = attempt.QueueCoordinators().initialQueueCoordinatorReservation.OriginalRequest();
    const auto& c1 = attempt.QueueCoordinators().queueContinuationCoordinatorReservation.OriginalRequest();
    if (c0.world != row.Invocation().worldGeneration || c1.world != c0.world ||
        c0.transport != timelinePool.Epoch() || c1.transport != c0.transport ||
        c0.expectedContinuationGeneration != attempt.generation || c1.expectedContinuationGeneration != attempt.generation ||
        c0.sliceCount != 1 || c1.sliceCount != 1 || sequence == 0) return false;
    for (std::uint32_t role = 0; role < 4; ++role) {
        auto* original = record.originals_[role];
        if (original == nullptr || !timelinePool.IsOrdinaryOriginalQueueFutureGroupRegistrationFor(*original, record.groups_[role], attempt.root) ||
            !original->MatchesOriginalScope(attempt.root, record.provisionalAnchor_, record.reservedInputs_[role], timelineArms)) return false;
    }
    for (std::uint32_t role = 1; role < 4; ++role)
        if (!timelinePool.IsOriginalQueueFutureGroupFamily(*record.originals_[0], *record.originals_[role])) return false;
    if (!(record.groups_[0] == attempt.QueueCoordinators().initialQueuePrimaryGroup) ||
        !(record.groups_[2] == attempt.QueueCoordinators().queueContinuationPrimaryGroup) ||
        record.reservedInputs_[0].memberCount != 0 || record.reservedInputs_[0].sourceControlCount != 0 ||
        record.reservedInputs_[1].memberCount != 0 || record.reservedInputs_[1].sourceControlCount != 0 ||
        record.reservedInputs_[2].memberCount != 0 || record.reservedInputs_[2].sourceControlCount != 0 ||
        (record.groups_[0].decision.slot != attempt.QueueCoordinators().initialQueueCoordinatorReservation.Token().slot || record.groups_[0].decision.generation != attempt.QueueCoordinators().initialQueueCoordinatorReservation.Token().generation) ||
        (record.groups_[2].decision.slot != attempt.QueueCoordinators().queueContinuationCoordinatorReservation.Token().slot || record.groups_[2].decision.generation != attempt.QueueCoordinators().queueContinuationCoordinatorReservation.Token().generation) ||
        (record.groups_[1].decision.slot != row.initialQueueEntryDecision.slot || record.groups_[1].decision.generation != row.initialQueueEntryDecision.generation) ||
        (record.groups_[3].decision.slot != current.originalCurrentSingleDecision.slot || record.groups_[3].decision.generation != current.originalCurrentSingleDecision.generation)) return false;
    const auto queue = row.queueInstance;
    const auto& parent = originalQueueLifetimeHolders[queue.slot];
    FrontierQueueInitialIdentity initial{};
    FrontierQueueConditionalIdentity conditional{};
    WorldGeneration world = 0;
    PlayableInstanceHandle root = 0;
    KnownCompletionPredicateV1 predicate{};
    CompletionOwnerRef owner{};
    if (ResolveOriginalQueueConditionalBaseline(this, queueInstances, queue) != scratch.initialOriginalConditional ||
        !queueInstances.IsOriginalConditionalFutureReservationFor(*scratch.initialOriginalConditional,
            parent, queue, scratch.initialOriginalConditionalVersion, current.originalCurrentSingleDecision,
            current.originalCurrentOccurrence) ||
        !queueInstances.CapturePreparedOriginalConditionalFamily(*scratch.initialOriginalConditional, parent,
            scratch.queueConditional, &initial, &conditional, &world, &root) ||
        !queueInstances.CapturePreparedOriginalConditionalCurrent(*scratch.initialOriginalConditional, parent,
            scratch.queueConditional, &predicate, &owner) || root != current.originalRoot || world != c0.world ||
        !SameCompletionOwner(owner, current.originalCurrentCompletionOwner) ||
        predicate.renderGeneration != voice.arm.renderGeneration ||
        !SameCompletionOwner(predicate.owner, owner)) return false;
    auto& bank = *row.QueuePayload().queueCurrentProgramBank;
    auto* bankOriginal = OriginalQueueBankHolderFor(&bank);
    const auto& program = bank.schedules[0];
    if (bankOriginal == nullptr || !bankOriginal->baseline.Valid() ||
        bankOriginal->baseline.Generation() != bank.Generation() ||
        !SameOriginalSingleArm(program.armToken, voice.arm) || program.events == nullptr || program.eventCount != 1 ||
        program.events[0].frameOffsetFromEntry < 0 || program.runtimeProgram.programGeneration == 0 ||
        program.runtimeProgram.program == nullptr ||
        row.pendingImmediateTimeDomain != ImmediateLaneTimeDomain::RelativeToAnchor ||
        row.pendingImmediateFixedEntryFrame != 0) return false;
    // Commit exactly once after every fallible native authentication.
    record.marker_ = ++nextOriginalInitialC0FactoryMarker;
    record.queue_ = queue; record.initial_ = initial; record.conditional_ = conditional; record.issueSequence_ = sequence;
    record.world_ = world; record.transport_ = c0.transport; record.queueRoot_ = root;
    record.service_ = row.identity; record.partition_ = row.partition;
    record.invocationGeneration_ = row.invocationGeneration;
    record.queueOwner_ = mixed ? attempt.soundQueueCohort.queue_.owner : FrontierOwnerIdentity{
        row.ownerInstance, row.ownerEpoch, 0, 0, row.ownerInstance, row.ownerEpoch, row.identity.slot, row.identity.generation};
    record.admissionOwner_ = mixed ? attempt.soundQueueCohort.sound_.owner : record.queueOwner_;
    record.current_ = &current.bundle; record.bank_ = &bank; record.bankGeneration_ = bank.Generation();
    record.sourceArm_ = voice.arm; record.sourceIdentity_ = current.originalCurrentSourceIdentity;
    record.currentDecision_ = current.originalCurrentSingleDecision;
    record.currentOccurrence_ = current.originalCurrentOccurrence; record.completionOwner_ = owner;
    record.predicate_ = predicate; record.sourceRuntimeProgram_ = program.runtimeProgram;
    // The true aggregate program and physical Arm program have independent
    // generations. Each remains authenticated by its own original issuer.
    record.sourceProgramGeneration_ = voice.armPreparation.programGeneration;
    record.sourceTarget_ = voice.armPreparation.target; record.sourceDomain_ = row.pendingImmediateTimeDomain;
    record.sourceOffset_ = static_cast<std::uint64_t>(program.events[0].frameOffsetFromEntry);
    record.sourceFixedBase_ = row.pendingImmediateFixedEntryFrame;
    // Do not retain mutable scratch member-array pointers after issuance.
    record.reservedInputs_ = {};
    record.phase_ = OriginalInitialC0FactoryRecord::Phase::Prepared;
    return true;
}

bool Engine::BorrowOriginalPreparedInitialSingleQueueOrigin(const EngineImmediateEntryAttempt& attempt,
    OriginalPreparedInitialSingleQueueOrigin* out) noexcept {
    if (attempt.originalC0Factory == nullptr) return false;
    const auto& record = *attempt.originalC0Factory;
    if (out == nullptr || out->record_ != nullptr || !OriginalInitialC0FactoryRequested(attempt) ||
        (record.phase_ != OriginalInitialC0FactoryRecord::Phase::Prepared &&
         record.phase_ != OriginalInitialC0FactoryRecord::Phase::Bound) || record.marker_ == 0 || record.current_ == nullptr ||
        !record.current_->Valid() || !record.current_->HasOriginalPlayableRetention() ||
        record.bank_ == nullptr || record.bank_->Generation() != record.bankGeneration_) return false;
    OriginalSingleCurrentHolder* current = nullptr;
    for (auto& original : originalSingleCurrentHolders)
        if (&original.bundle == record.current_) current = &original;
    auto* bank = OriginalQueueBankHolderFor(record.bank_);
    if (current == nullptr || current->state != OriginalSingleCurrentHolder::State::Prepared ||
        current->originalRoot != record.queueRoot_ ||
        !SameOriginalSingleArm(current->originalCurrentSourceArm, record.sourceArm_) ||
        current->originalCurrentSourceIdentity != record.sourceIdentity_ || bank == nullptr ||
        !bank->baseline.Valid() || bank->baseline.Generation() != record.bankGeneration_) return false;
    for (std::uint32_t role = 0; role < 2; ++role)
        if (record.originals_[role] == nullptr ||
            !timelinePool.IsOrdinaryOriginalQueueFutureGroupRegistrationFor(*record.originals_[role], record.groups_[role], record.root_)) return false;
    OriginalPreparedInitialSingleQueueOrigin loan;
    if (!BorrowOriginalImmediateEntryLane(attempt, &loan.lane_) ||
        !record.originals_[0]->BorrowLifetime(&loan.groups_[0]) ||
        !record.originals_[1]->BorrowLifetime(&loan.groups_[1]) ||
        !originalQueueLifetimeHolders[record.queue_.slot].Borrow(&loan.parent_) ||
        !bank->baseline.Borrow(&loan.bank_) || !BorrowOriginalSingleCurrent(*current, &loan.current_)) return false;
    loan.record_ = &record; loan.receiver_ = this; loan.marker_ = record.marker_;
    loan.root_ = record.root_; loan.generation_ = record.attemptGeneration_; loan.laneIdentity_ = record.lane_;
    loan.laneReceiver_ = &immediateActionLane; loan.pool_ = &timelinePool; loan.queueReceiver_ = &queueInstances;
    *out = std::move(loan);
    return true;
}

bool Engine::BindOriginalInitialC0SourceOnce(EngineImmediateEntryAttempt& attempt,
    PrivateOriginalQueueGroupClockProof& proof) noexcept {
    if (attempt.originalC0Factory == nullptr) return false;
    auto& record = *attempt.originalC0Factory;
    if (!OriginalInitialC0FactoryRequested(attempt) || record.marker_ == 0 || record.current_ == nullptr ||
        record.phase_ != OriginalInitialC0FactoryRecord::Phase::Prepared ||
        record.originals_[0] == nullptr || record.originals_[1] == nullptr ||
        !record.current_->Valid() || !record.current_->HasOriginalPlayableRetention() ||
        record.current_->sources_ != &originalSourceSubmissions || record.current_->voices_ != &voices ||
        record.current_->arms_ != &timelineArms || record.current_->decisions_ != &decisions ||
        record.current_->occurrences_ != &timelineOccurrences || record.current_->logicalVoices_ != &ledger ||
        record.current_->instances_ != &playableInstances ||
        !SameOriginalSingleArm(record.current_->arm_, record.sourceArm_) ||
        record.current_->sourceIdentity_ != record.sourceIdentity_ ||
        record.current_->OriginalCurrentSingleDecision().slot != record.currentDecision_.slot ||
        record.current_->OriginalCurrentSingleDecision().generation != record.currentDecision_.generation ||
        record.current_->OriginalCurrentOccurrence().slot != record.currentOccurrence_.slot ||
        record.current_->OriginalCurrentOccurrence().generation != record.currentOccurrence_.generation ||
        !SameCompletionOwner(record.current_->OriginalCurrentCompletionOwner(), record.completionOwner_) ||
        !record.current_->ObserveInstalled() ||
        record.bank_ == nullptr || record.bank_->Generation() != record.bankGeneration_ ||
        !timelinePool.IsPrivateOriginalQueueGroupClockProofFor(proof, *record.originals_[0], *record.originals_[1])) return false;
    OriginalQueueFutureGroupLifetimePin primary, initial;
    std::array<std::uint64_t, 3> frames{};
    const FrontierGroupBinding* primaryBinding = nullptr;
    const FrontierGroupBinding* initialBinding = nullptr;
    TimelineArmObservation source{};
    if (!record.originals_[0]->BorrowLifetime(&primary) || !record.originals_[1]->BorrowLifetime(&initial) ||
        !timelinePool.CapturePrivateOriginalQueueC0Source(proof, primary, initial, timelineArms, decisions,
            record.sourceArm_, &frames, &primaryBinding, &initialBinding) ||
        primaryBinding == nullptr || initialBinding == nullptr ||
        !(primaryBinding->operation.owner == record.admissionOwner_) ||
        !(initialBinding->operation.owner == record.queueOwner_) || !(initialBinding->queueInitial == record.initial_) ||
        primaryBinding->operation.world != record.world_ || primaryBinding->operation.transport != record.transport_ ||
        !timelineArms.Observe(record.sourceArm_, &source) || source.armedCompletionSequence == 0 ||
        frames[0] > UINT64_MAX - record.sourceOffset_ || frames[2] != frames[0] + record.sourceOffset_) return false;
    if (record.bank_->programCount != 1) return false;
    const auto& sourceProgram = record.bank_->schedules[0];
    if (!SameOriginalSingleArm(sourceProgram.armToken, record.sourceArm_) ||
        sourceProgram.runtimeProgram.program != record.sourceRuntimeProgram_.program ||
        sourceProgram.runtimeProgram.programGeneration != record.sourceRuntimeProgram_.programGeneration ||
        sourceProgram.events == nullptr || sourceProgram.eventCount != 1 ||
        sourceProgram.events[0].frameOffsetFromEntry < 0 ||
        static_cast<std::uint64_t>(sourceProgram.events[0].frameOffsetFromEntry) != record.sourceOffset_)
        return false;
    const auto* originalArm = timelineArms.RowAt(record.sourceArm_.slot);
    if (originalArm == nullptr || originalArm->generation != record.sourceArm_.generation ||
        originalArm->renderSlot != record.sourceArm_.renderSlot ||
        originalArm->renderGeneration != record.sourceArm_.renderGeneration ||
        originalArm->programGeneration != record.sourceProgramGeneration_ ||
        !(originalArm->target == record.sourceTarget_) || originalArm->parentGroup.Valid() ||
        originalArm->memberIndex != UINT16_MAX || !originalArm->pendingImmediateStart ||
        !originalArm->startBound || originalArm->startFrame != frames[2] ||
        originalArm->frontierAdmission != primaryBinding ||
        primaryBinding->entry.attempt != record.attemptGeneration_ ||
        primaryBinding->operation.order.logicCommitSequence != record.issueSequence_ ||
        initialBinding->operation.order.logicCommitSequence != record.issueSequence_ ||
        record.sourceDomain_ != ImmediateLaneTimeDomain::RelativeToAnchor || record.sourceFixedBase_ != 0)
        return false;
    record.binding_.entry = primaryBinding->entry;
    record.binding_.anchor = frames[0]; record.binding_.initial = frames[1];
    record.binding_.source = frames[2]; record.binding_.ack = source.armedCompletionSequence;
    record.phase_ = OriginalInitialC0FactoryRecord::Phase::Bound;
    return true;
}

bool Engine::BindOriginalInitialC0SourceFromActualPlacement(EngineImmediateEntryAttempt& attempt,
    PrivateImmediateLanePlacementProof* placement) noexcept {
    if (attempt.originalC0Factory == nullptr) return false;
    auto& record = *attempt.originalC0Factory;
    if (placement == nullptr || !OriginalInitialC0FactoryRequested(attempt) ||
        record.phase_ != OriginalInitialC0FactoryRecord::Phase::Prepared ||
        record.originals_[0] == nullptr || record.originals_[1] == nullptr ||
        !immediateActionLane.IsPrivatePlacementProofFor(*placement, attempt.lane, attempt.root))
        return false;
    PrivateOriginalQueueGroupClockProof clock;
    if (!timelinePool.ProvePrivateOriginalQueueGroupClock(*record.originals_[0],
            *record.originals_[1], placement, &clock)) return false;
    const bool bound = BindOriginalInitialC0SourceOnce(attempt, clock);
    // Hand the same native placement back before releasing its private gate.
    // A successful once-binding is retained even if a later factory refuses.
    const bool returned = clock.ReturnPlacement(placement);
    assert(returned);
    return bound && returned;
}

bool Engine::PrepareQueueProgramBankBacking(std::uint32_t count,
    StableStoragePreparation* out) noexcept {
    std::uint32_t occupied = 0;
    if (count != 0) {
        for (const auto& bank : queueProgramBanks)
            occupied += !QueueProgramBankReusable(bank);
    }
    return queueProgramBanks.PrepareBacking(count, occupied, out, [this](std::uint32_t rows) noexcept {
        return originalQueueBankHolders.ConstructThrough(rows);
    });
}

bool Engine::PrepareQueueInstanceHolders(std::uint32_t count) noexcept {
    return queueResetSelectionWords.ConstructThrough(count / 64u + (count % 64u != 0)) &&
        initialQueueTimingMembersScratch.ConstructThrough(count) &&
        initialQueueTransitionTimingProofsScratch.ConstructThrough(count) &&
        initialQueueConditionalTimingProofsScratch.ConstructThrough(count) &&
        initialQueueCurrentCompositeProofsScratch.ConstructThrough(count) &&
        initialQueueSuccessorCompositeProofsScratch.ConstructThrough(count) &&
        actionQueueReplacementScratch.ConstructThrough(count) &&
        originalQueueLifetimeHolders.ConstructThrough(count) &&
        originalQueueFactoryLifetimeHolders.ConstructThrough(count) &&
        (!queueInstances.SupportsOriginalConditionals() ||
            (originalQueueConditionalHolders.ConstructThrough(count) &&
             originalQueueReplacementHolders.ConstructThrough(count)));
}

auto Engine::ReserveOriginalQueueBank() noexcept -> EngineQueueProgramBank* {
    const auto index = queueProgramBanks.FindFreeSlot(UINT32_MAX, QueueProgramBankReusable,
        [this](std::uint32_t count) noexcept {
            return queueProgramBanks.ConstructThrough(count, [this](std::uint32_t rows) noexcept {
                return originalQueueBankHolders.ConstructThrough(rows);
            });
        });
    if (index == UINT32_MAX) return nullptr;
    auto& bank = queueProgramBanks[index];
    auto& original = originalQueueBankHolders[index];
    if (!bank.TryReserve(&original.reservation)) return nullptr;
    if (bank.IssueLifetimePin(original.reservation, &original.baseline)) return &bank;
    original.reservation.Release();
    const bool reset = bank.TryResetStorage();
    assert(reset);
    (void)reset;
    return nullptr;
}

bool Engine::ResetOriginalQueueBank(EngineQueueProgramBank& bank) noexcept {
    if (bank.chain.retiringPredecessor.generation != 0 ||
        (bank.supersededRoot != 0 && playableInstances.Classify(bank.supersededRoot).live))
        return false;
    auto* original = OriginalQueueBankHolderFor(&bank);
    if (original == nullptr || bank.HasOriginalOwnersOtherThan(original->reservation, original->baseline))
        return false;
    return ReleaseQueueProgramMembers(bank) &&
        bank.TryResetOriginalStorage(original->reservation, original->baseline);
}

bool Engine::CancelOriginalQueueBank(EngineQueueProgramBank*& alias) noexcept {
    if (alias == nullptr) return true;
    if (OriginalQueueBankHolderFor(alias) == nullptr) return false;
    // A published bank retains its baseline until the real bank service fence.
    if (!alias->published) {
        if (alias->chain.sourceReader.Valid()) alias->chain.privateCleanupPending = true;
        else if (!ResetOriginalQueueBank(*alias)) return false;
    }
    alias = nullptr;
    return true;
}

bool Engine::BeginOriginalQueueReplacement(EngineActionQueueReplacementScratch& scratch,
    EnginePlayableServiceRow& row, const PreparedQueueReplacementOrder& order) noexcept {
    if (scratch.nativeReplacement.Valid() || !order.Valid() ||
        row.queueInstance.slot >= originalQueueReplacementHolders.size() || originalQueueReplacementSpans == nullptr)
        return false;
    const auto* original = OriginalQueueConditionalForService(row);
    if (original == nullptr || !original->projection.Valid() ||
        original->initialGroup == nullptr || original->conditionalGroup == nullptr ||
        !queueInstances.IsCurrentOriginalConditionalFutureReservation(original->baseline)) return false;
    bool actualScratch = false;
    for (const auto& candidate : actionQueueReplacementScratch) actualScratch |= &candidate == &scratch;
    if (!actualScratch) return false;
    auto& holder = originalQueueReplacementHolders[row.queueInstance.slot];
    if (holder.phase != OriginalQueueReplacementHolder::Phase::Empty) return false;
    const EngineImmediateEntryAttempt* originalAttempt = nullptr;
    for (std::uint32_t i = 0; i < immediateEntryAttempts.size(); ++i)
        if (OriginalQueueConditionalForAttempt(immediateEntryAttempts[i]) == original) {
            originalAttempt = &immediateEntryAttempts[i]; break;
        }
    OriginalImmediateLaneAttemptLifetimePin lane;
    if (originalAttempt == nullptr || !BorrowOriginalImmediateEntryLane(*originalAttempt, &lane)) return false;
    holder.phase = OriginalQueueReplacementHolder::Phase::Preparing;
    ++originalQueueReplacementCount;
    holder.preparation = &scratch;
    holder.service = original->service;
    holder.queue = row.queueInstance;
    holder.sequence = order.Sequence();
    scratch.nativeReplacement = row.queueInstance;
    scratch.row = &row;
    std::array<std::uint64_t, 2> relative{};
    if (!BorrowOriginalSingleCurrent(*original->current, &holder.current) ||
        !BorrowOriginalSingleCurrentService(*original->current, &holder.serviceRetention) ||
        !original->clock.Borrow(&holder.clock) ||
        !timelinePool.CaptureOriginalQueueGroupRelativeFrames(*original->initialGroup,
            *original->conditionalGroup, &relative) ||
        !timelinePool.PreparePrivateSelectedQueueFutureDomain(*original->initialGroup,
            *original->conditionalGroup, lane, order, immediateActionLane, &holder.domain)) return false;
    holder.relativeFrame = relative[1];
    holder.oldFuture = original->initialFuture;
    holder.oldSourceDecision = row.queueSuccessorDecision;
    holder.oldSourceOccurrence = original->initialFuture.queueSuccessorOccurrence;
    holder.originalAttempt = originalAttempt;
    holder.originalAttemptGeneration = originalAttempt->generation;
    if (original->initialFutureBank.Valid() &&
        !original->initialFutureBank.Borrow(&holder.oldBankRetention)) return false;
    return true;
}

bool Engine::FreezeOriginalQueueReplacement(EngineActionQueueReplacementScratch& scratch,
    const QueueInstanceTable::PreparedCatalogResetScope& matched,
    const PreparedQueueReplacementOrder& order,
    const ResolvedQueueResetProjection* projection) noexcept {
    auto* held = OriginalQueueReplacementFor(scratch);
    if (held == nullptr || held->phase != OriginalQueueReplacementHolder::Phase::Preparing ||
        !held->domain.Valid() || !order.Valid() || held->sequence != order.Sequence() ||
        scratch.row == nullptr || scratch.sourceControlCount != 0 ||
        (!scratch.sameProgramKey && scratch.successorLeafCount != 1)) return false;
    auto& holder = *held;
    const auto* original = OriginalQueueConditionalForService(*scratch.row);
    if (original == nullptr || original->current == nullptr) return false;
    const auto& current = *original->current;
    const auto* currentDecision = ResolveOriginalSingleDecisionBaseline(this,
        decisions, current.originalCurrentSingleDecision);
    const auto* currentOccurrence = ResolveOriginalSingleOccurrenceBaseline(this,
        timelineOccurrences, current.originalCurrentOccurrence);
    const auto* member = OriginalSingleDecisionPreparation(scratch.decision);
    if (currentDecision == nullptr || currentOccurrence == nullptr || member == nullptr ||
        !decisions.ProvePreparedReservationCommit(scratch.decision,
            scratch.decision.OriginalRequest(), order.Sequence(), &holder.memberTicket) ||
        !PrepareOriginalQueueDecisionReservation(scratch.decision.OriginalRequest(), &holder.coordinator) ||
        !decisions.ProvePreparedReservationCommit(holder.coordinator,
            holder.coordinator.OriginalRequest(), order.Sequence(), &holder.coordinatorTicket)) return false;
    const auto* coordinator = OriginalSingleDecisionPreparation(holder.coordinator);
    if (coordinator == nullptr) return false;
    holder.decisions = {holder.coordinator.Token(), scratch.decision.Token()};
    const OriginalDecisionLifetimePin* sourceDecision = nullptr;
    const OccurrenceStatePool::OriginalSingleCompletionOwnerPin* successor = nullptr;
    const OccurrenceStatePool::PreparedSingleCompletionCommitProof* successorProof = nullptr;
    if (!scratch.sameProgramKey) {
        sourceDecision = OriginalSingleDecisionPreparation(scratch.successorDecision);
        successor = ResolveOriginalSingleOccurrenceBaseline(this, timelineOccurrences, scratch.successorOccurrence);
        successorProof = ResolveOriginalSingleOccurrenceCommit(this, timelineOccurrences, scratch.successorOccurrence);
        if (sourceDecision == nullptr || successor == nullptr || successorProof == nullptr ||
            !decisions.ProvePreparedReservationCommit(scratch.successorDecision,
                scratch.successorDecision.OriginalRequest(), order.Sequence(), &holder.sourceTicket)) return false;
    }
    for (std::uint32_t i = 0; i < holder.groups.size(); ++i) {
        ScheduleGroupSliceInput input{};
        input.decision = holder.decisions[i];
        input.executeFrame = holder.relativeFrame;
        if (i == 1 && !scratch.sameProgramKey) {
            input.members = &scratch.successorStarts[0].arm;
            input.memberCount = 1;
        }
        PreparedPrivateImmediateLaneGroup issued;
        PrivateImmediateLaneGroupTransferProof transfer;
        if (!holder.domain.ReserveGroup(0, input, timelineArms, &holder.groups[i], &issued)) return false;
        if (timelinePool.ProvePrivateImmediateLaneGroupTransfer(issued,
                holder.domain.RootObservation(), 0, input, timelineArms, &transfer) &&
            ConsumeOriginalQueueLaneGroup(std::move(transfer)) == holder.groups[i]) continue;
        transfer.Release();
        if (!timelinePool.CancelPrivateImmediateLaneGroup(&issued, &holder.groups[i]))
            RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    const auto& parent = originalQueueLifetimeHolders[holder.queue.slot];
    const auto& primaryGroup = originalQueueGroupHolders[holder.groups[0].committedRow];
    const auto& memberGroup = originalQueueGroupHolders[holder.groups[1].committedRow];
    bool prepared = false;
    if (scratch.sameProgramKey) {
        prepared = originalQueueReplacementSpans->PrepareRetainedCurrent(queueInstances, matched,
            parent, original->baseline, holder.clock, order, *currentDecision, *currentOccurrence,
            decisions, scratch.decision, *member, holder.memberTicket, holder.coordinator, *coordinator,
            holder.coordinatorTicket, timelineOccurrences, timelinePool, primaryGroup, memberGroup,
            &holder.selected, &holder.domain, projection);
    } else {
        const PrivateSelectedQueueFutureSpanPool::SourceCompletionFactory source{
            scratch.successorDecision, *sourceDecision, holder.sourceTicket};
        prepared = originalQueueReplacementSpans->Prepare(queueInstances, matched, parent,
            original->baseline, holder.clock, order, *currentDecision, *currentOccurrence, decisions,
            scratch.decision, *member, holder.memberTicket, holder.coordinator, *coordinator,
            holder.coordinatorTicket, timelineOccurrences, *successor, *successorProof, timelinePool,
            primaryGroup, memberGroup, &holder.selected, &holder.domain, &source, projection);
    }
    if (!prepared || !originalQueueReplacementSpans->FreezeUnbound(holder.selected) ||
        !holder.selected.BorrowNativeConditional(&holder.conditionalReader)) return false;
    holder.phase = OriginalQueueReplacementHolder::Phase::Frozen;
    return true;
}

bool Engine::PrepareOriginalQueueReplacementExecution(EngineActionQueueReplacementScratch& scratch) noexcept {
    auto* held = OriginalQueueReplacementFor(scratch);
    if (held == nullptr || held->phase != OriginalQueueReplacementHolder::Phase::Frozen ||
        held->ticketsConsumed || held->executionPrepared || !scratch.armGroup.Valid() ||
        !held->coordinatorTicket.Valid() || !held->memberTicket.Valid()) return false;
    auto& holder = *held;
    auto* service = ResolvePlayableService(holder.service);
    if (service != scratch.row || service == nullptr || !holder.current.Valid()) return false;
    const auto child = playableInstances.Classify(service->ownerInstance);
    const auto root = playableInstances.Classify(service->rootInstance);
    const auto parent = playableInstances.Classify(child.parent);
    if (!child.live || child.scheduleEpoch != service->ownerEpoch || !root.live ||
        (child.parent != 0 && !parent.live)) return false;
    const FrontierOwnerIdentity identity{service->ownerInstance, service->ownerEpoch,
        child.parent, child.parent == 0 ? 0 : parent.scheduleEpoch, service->rootInstance,
        root.scheduleEpoch, service->identity.slot, service->identity.generation};
    if (!identity.Valid() || !armGroups.Reserve(holder.decisions[0], nullptr, 0, &holder.coordinatorArms))
        return false;
    scratch.nativeMemberDecision = holder.decisions[1];
    scratch.nativeSourceDecision = scratch.successorDecision.Token();
    DecisionTable::ConsumePreparedReservationCommit(std::move(holder.memberTicket));
    DecisionTable::ConsumePreparedReservationCommit(std::move(holder.coordinatorTicket));
    if (holder.sourceTicket.Valid())
        DecisionTable::ConsumePreparedReservationCommit(std::move(holder.sourceTicket));
    holder.ticketsConsumed = true;
    const auto* controller = decisions.PrepareFrontierControlProgram(holder.decisions[0],
        holder.domain.RootObservation());
    if (controller == nullptr) return false;
    holder.entry = {holder.decisions[0], holder.domain.RootObservation(), identity};
    std::array<ImmediateLaneEvent, 2> events{};
    auto& entry = events[0];
    entry.relativeFrame = holder.relativeFrame;
    entry.event.program = {controller->generation, controller};
    entry.event.subeventPhase = 10;
    entry.event.logicCommitSequence = holder.sequence;
    entry.event.ownerInstanceHandle = identity.child;
    entry.event.ownerInstanceScheduleEpoch = identity.childEpoch;
    entry.event.frontier.kind = FrontierOperationKind::Entry;
    entry.event.frontier.entry = holder.entry;
    entry.event.frontier.owner = identity;
    entry.event.frontier.group = holder.groups[0];
    entry.event.frontier.world = service->Invocation().worldGeneration;
    entry.event.frontier.transport = timelinePool.Epoch();
    entry.event.frontier.operationEventCount = 1;
    entry.event.frontier.entryEventOrdinal = 0;
    ImmediateLaneMemberManifest member{};
    if (!scratch.sameProgramKey) {
        if (scratch.successorLeafCount != 1 || scratch.programBank == nullptr ||
            scratch.programBank->programCount != 1 || scratch.programBank->eventCount != 1 ||
            !HasOriginalSingleLedgerCommit(scratch.successorStarts[0])) return false;
        const auto& source = scratch.programBank->schedules[0];
        if (source.runtimeProgram.program == nullptr || source.runtimeProgram.program->payloadCount != 1 ||
            source.runtimeProgram.program->payloads == nullptr || source.eventCount != 1 ||
            source.events == nullptr || source.events[0].payload != 0 ||
            source.runtimeProgram.program->payloads[0].kind != TimelineEventKind::Start ||
            !SameOriginalSingleArm(source.armToken, scratch.successorStarts[0].arm)) return false;
        auto& start = events[1];
        start = entry;
        start.futureGroupedStart = true;
        start.armProgramGeneration = source.runtimeProgram.programGeneration;
        start.event.program = source.runtimeProgram;
        start.event.armToken = scratch.successorStarts[0].arm;
        start.event.subeventPhase = 20;
        start.event.frontier.kind = FrontierOperationKind::Dependent;
        start.event.frontier.group = holder.groups[1];
        start.event.frontier.entryEventOrdinal = UINT32_MAX;
        member.group = holder.groups[1];
        member.arm = start.event.armToken;
        member.eventOrdinal = 1;
        member.memberIndex = 0;
        member.future = true;
        member.relativeFrame = holder.relativeFrame;
        member.programGeneration = source.runtimeProgram.programGeneration;
        member.target = source.runtimeProgram.program->payloads[0].target;
        member.ownerInstance = identity.child;
        member.ownerEpoch = identity.childEpoch;
    }
    if (!holder.calendar.Prepare(*originalQueueReplacementSpans, holder.selected, holder.domain,
            events.data(), scratch.sameProgramKey ? 1u : 2u,
            scratch.sameProgramKey ? nullptr : &member, timelineArms)) return false;
    for (std::size_t i = 0; i < holder.decisions.size(); ++i) {
        DecisionParticipantRef participant{};
        participant.kind = i == 0 ? DecisionParticipantKind::Subdecision : DecisionParticipantKind::QueueInstance;
        participant.slot = i == 0 ? holder.decisions[1].slot : holder.queue.slot;
        participant.generation = i == 0 ? holder.decisions[1].generation : holder.queue.generation;
        DecisionCommitPayload payload{};
        payload.pages = {static_cast<std::uint32_t>(holder.groups[i].committedRow),
            holder.groups[i].rowClaimGeneration};
        payload.armGroup = i == 0 ? holder.coordinatorArms : scratch.armGroup;
        payload.participants = &participant;
        payload.participantCount = 1;
        if (!decisions.Commit(holder.decisions[i], payload)) return false;
    }
    holder.executionPrepared = true;
    return true;
}

bool Engine::SealOriginalQueueReplacementSource(EngineActionQueueReplacementScratch& scratch) noexcept {
    auto* held = OriginalQueueReplacementFor(scratch);
    if (held == nullptr || held->phase != OriginalQueueReplacementHolder::Phase::Frozen ||
        !held->executionPrepared || held->physicalPrepared) return false;
    auto& holder = *held;
    if (scratch.sameProgramKey) {
        holder.physicalPrepared = true;
        return true;
    }
    if (scratch.successorLeafCount != 1 || scratch.programBank == nullptr) return false;
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (forceTimelineVoiceCommitRollbackForTest) {
        forceTimelineVoiceCommitRollbackForTest = false;
        return false;
    }
#endif
    auto& source = scratch.successorStarts[0];
    auto* bank = OriginalQueueBankHolderFor(scratch.programBank);
    if (!source.prepared || !HasOriginalSingleLedgerCommit(source) ||
        ResolveOriginalSingleOccurrenceCommit(this, timelineOccurrences, scratch.successorOccurrence) == nullptr ||
        source.effectCount > holder.sourceEffectCommits.size() || bank == nullptr ||
        !bank->baseline.Borrow(&holder.bankRetention) ||
        !voices.ProvePreparedCommit(source.voicePreparation, &holder.sourceVoiceCommit) ||
        !timelineArms.ProvePreparedCommit(source.armPreparation, &holder.sourceArmCommit)) return false;
    for (std::uint32_t i = 0; i < source.effectCount; ++i)
        if (!source.effectOwnershipHeld[i] ||
            !effectBank.ProvePreparedCommit(source.effects[i], source.effectIdentities[i],
                &holder.sourceEffectCommits[i])) return false;
    holder.physicalPrepared = true;
    return true;
}

bool Engine::AttachOriginalQueueReplacementBatch(std::uint32_t count) noexcept {
    if (originalQueueReplacementBatch == nullptr || count > actionQueueReplacementScratch.size()) return false;
    std::uint32_t nativeCount = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        auto& scratch = actionQueueReplacementScratch[i];
        if (!scratch.nativeReplacement.Valid()) continue;
        auto* holder = OriginalQueueReplacementFor(scratch);
        auto* original = OriginalQueueConditionalForService(*scratch.row);
        if (holder == nullptr || original == nullptr ||
            holder->phase != OriginalQueueReplacementHolder::Phase::Frozen ||
            !holder->physicalPrepared || !holder->executionPrepared ||
            !originalQueueReplacementBatch->Attach(original->projection,
                *originalQueueReplacementSpans, holder->selected)) return false;
        ++nativeCount;
    }
    if (nativeCount == 0 || nativeCount != originalQueueReplacementBatch->Scope().MatchedCount()) return false;
    for (std::uint32_t i = 0; i < count; ++i) {
        auto& scratch = actionQueueReplacementScratch[i];
        if (!scratch.nativeReplacement.Valid()) continue;
        auto* original = OriginalQueueConditionalForService(*scratch.row);
        if (original == nullptr || !originalQueueReplacementBatch->PrepareQueueSelection(
                original->projection, scratch.resetExecuteFrame, scratch.resetExecutionOrdinal)) return false;
    }
    return true;
}

bool Engine::BindOriginalQueueReplacementCalendar(OriginalQueueReplacementHolder& holder) noexcept {
    if (holder.phase != OriginalQueueReplacementHolder::Phase::Selected ||
        !holder.executionPrepared || !holder.selected.Valid()) return false;
    auto* row = ResolvePlayableService(holder.service);
    const auto* original = row == nullptr ? nullptr : OriginalQueueConditionalForService(*row);
    PrivateSelectedQueueFutureSpanPool::ConditionalBacking selected{};
    QueueInstanceTable::OriginalConditionalInitialClockBinding clock{};
    SchedulePageGroupView prerequisite{};
    TimelineTransactionProgramRef controller{};
    QueueInstanceSnapshot queue{};
    if (original == nullptr || original->initialGroup == nullptr ||
        !holder.clock.CaptureInitialBinding(&clock) ||
        !holder.conditionalReader.Capture(&selected) ||
        !queueInstances.Capture(holder.queue, &queue) ||
        queue.pendingVersion != selected.version.version ||
        !timelinePool.ResolveScheduleGroupSliceProducer(original->initialGroup->Identity(), &prerequisite) ||
        prerequisite.frontier == nullptr || !prerequisite.frontier->Valid() ||
        prerequisite.frontier->role != FrontierGroupRole::EntryMember ||
        !decisions.CaptureFrontierControlProgram(holder.decisions[0], &controller) ||
        controller.program == nullptr || clock.anchorFrame > UINT64_MAX - holder.relativeFrame)
        return false;
    const auto executeFrame = clock.anchorFrame + holder.relativeFrame;
    if (!holder.spanClockBound) {
        if (!originalQueueReplacementSpans->BindOriginalFirstS(holder.selected, holder.clock)) return false;
        holder.spanClockBound = true;
    }
    if (!holder.clockBound) {
        // Placement may retry after capacity returns; the span's once-binding remains valid.
        if (!holder.calendar.BindOriginalFirstS(holder.clock)) return false;
        holder.clockBound = true;
    }
    for (std::uint32_t i = holder.frontierBoundCount; i < 2; ++i) {
        FrontierGroupBinding binding{};
        binding.role = i == 0 ? FrontierGroupRole::Coordinator : FrontierGroupRole::EntryMember;
        binding.entry = holder.entry;
        binding.operation.kind = i == 0 ? FrontierOperationKind::Entry : FrontierOperationKind::Dependent;
        binding.operation.owner = holder.entry.owner;
        binding.operation.order.executeFrame = executeFrame;
        binding.operation.order.logicCommitSequence = holder.sequence;
        binding.operation.order.subeventPhase = 10;
        binding.operation.group = holder.groups[i];
        binding.operation.transport = timelinePool.Epoch();
        binding.operation.world = row->Invocation().worldGeneration;
        binding.primary = holder.groups[0];
        if (i == 0) {
            binding.prerequisite = prerequisite.frontier->entry;
            binding.prerequisiteMember = original->initialGroup->Identity();
            FrontierActivationDescriptor descriptor{};
            descriptor.entry = binding.entry;
            descriptor.primary = binding.primary;
            descriptor.order = binding.operation.order;
            descriptor.worldGeneration = binding.operation.world;
            descriptor.worldSemanticFingerprint = queue.programSemanticFingerprint;
            descriptor.expectedMemberCount = descriptor.expectedEntryEventCount = 1;
            descriptor.programGeneration = controller.programGeneration;
            if (!decisions.PrepareFrontierActivation(holder.decisions[0], descriptor, timelinePool)) return false;
        } else {
            binding.queueConditional = {holder.queue.slot, holder.queue.generation,
                queue.logicMirror.version, selected.version.version, selected.current, selected.successor};
        }
        if (!timelinePool.BindScheduleGroupFrontier(holder.groups[i], binding)) return false;
        ++holder.frontierBoundCount;
    }
    if (!holder.conditionalBound) {
        SchedulePageGroupView member{};
        if (!timelinePool.ResolveScheduleGroupSliceProducer(holder.groups[1], &member) || member.frontier == nullptr ||
            !queueInstances.BindFrontierConditional(holder.queue, *member.frontier, timelinePool) ||
            !decisions.BindFrontierDecision(holder.decisions[1], *member.frontier, timelinePool)) return false;
        holder.conditionalBound = true;
    }
    return true;
}

bool Engine::RetireOriginalQueueReplacementCalendar(OriginalQueueReplacementHolder& holder,
    std::uint64_t completed) noexcept {
    if (holder.phase < OriginalQueueReplacementHolder::Phase::Selected) return false;
    if (holder.phase != OriginalQueueReplacementHolder::Phase::Retiring) {
        QueueInstanceTable::OriginalConditionalLaneClockState state{};
        if (!holder.clock.CaptureState(&state) || state != QueueInstanceTable::OriginalConditionalLaneClockState::Retired ||
            !holder.conditionalReader.Release()) return false;
        const bool returned = holder.phase == OriginalQueueReplacementHolder::Phase::Selected
            ? holder.calendar.Abort(completed) : holder.calendar.RetireSelected(completed);
        if (!returned) return false;
        if (holder.phase == OriginalQueueReplacementHolder::Phase::Selected) {
            const auto* activation = decisions.ResolveFrontierActivation(holder.decisions[0]);
            if (activation != nullptr && activation->State() == FrontierReceiptState::Prepared &&
                !decisions.CancelPreparedFrontierActivation(holder.decisions[0])) return false;
        }
        holder.phase = OriginalQueueReplacementHolder::Phase::Retiring;
    }
    while (holder.frontierBoundCount != 0) {
        if (!timelinePool.DetachScheduleGroupFrontier(holder.groups[holder.frontierBoundCount - 1], completed))
            return false;
        --holder.frontierBoundCount;
    }
    if (holder.conditionalBound) {
        if (!decisions.ReleaseFrontierDecisionBinding(holder.decisions[1])) return false;
        holder.conditionalBound = false;
    }
    holder.selected.Release();
    if (holder.domain.Valid() && (!holder.domain.CancelGroups(completed,
            originalQueueGroupHolders.data(), originalQueueGroupHolders.size()) || !holder.domain.Return())) return false;
    if (holder.decisions[0].Valid()) {
        (void)decisions.Invalidate(holder.decisions[0]);
        if (!decisions.Retire(holder.decisions[0], completed) || !decisions.ReclaimRetired(holder.decisions[0]))
            return false;
        holder.decisions[0] = {};
    }
    if (holder.coordinatorArms.Valid()) {
        if (!armGroups.BeginRetire(holder.coordinatorArms) || !armGroups.Reclaim(holder.coordinatorArms, completed))
            return false;
        holder.coordinatorArms = {};
    }
    // The selected calendar and its readers are gone. Return the original
    // clock/group and Current loans before awaiting their native disposal.
    holder.clock.Release();
    holder.current.Release();
    if (!holder.oldSourceAborted || holder.oldSourceDecision.Valid() ||
        holder.oldSourceOccurrence.generation != 0) return false;
    ArmGroupSnapshot oldSourceGroup{};
    if (holder.oldFuture.queueArmGroup.Valid() &&
        armGroups.Capture(holder.oldFuture.queueArmGroup, &oldSourceGroup)) return false;
    holder.serviceRetention.Return();
    holder.bankRetention.Release();
    holder.oldBankRetention.Release();
    holder.preparation = nullptr;
    holder.phase = OriginalQueueReplacementHolder::Phase::Empty;
    assert(originalQueueReplacementCount != 0);
    --originalQueueReplacementCount;
    holder.service = {};
    holder.queue = {};
    holder.decisions = {};
    holder.groups = {};
    holder.entry = {};
    holder.oldFuture = EngineOwnedQueueFutureFiling{};
    holder.oldSourceDecision = {};
    holder.oldSourceOccurrence = {};
    holder.relativeFrame = holder.sequence = 0;
    holder.ticketsConsumed = holder.executionPrepared = holder.physicalPrepared = false;
    holder.spanClockBound = holder.clockBound = holder.oldSourceAborted = false;
    holder.oldLedgerCleared = holder.oldOccurrenceCleared = false;
    holder.sourceClockBound = holder.sourceArmPublished = holder.calendarPinned = false;
    holder.originalAttempt = nullptr;
    holder.originalAttemptGeneration = 0;
    return true;
}

bool Engine::CancelOriginalQueueReplacementBody(EngineActionQueueReplacementScratch& scratch) noexcept {
    if (!scratch.nativeReplacement.Valid()) return true;
    auto* held = OriginalQueueReplacementFor(scratch);
    if (held == nullptr || (held->phase != OriginalQueueReplacementHolder::Phase::Preparing &&
            held->phase != OriginalQueueReplacementHolder::Phase::Frozen)) return false;
    auto& holder = *held;
    holder.sourceArmCommit.Release();
    holder.sourceVoiceCommit.Release();
    for (auto& proof : holder.sourceEffectCommits) proof.Release();
    holder.physicalPrepared = false;
    if (holder.ticketsConsumed && holder.selected.Valid() &&
        !originalQueueReplacementSpans->RollbackUnselectedDecisionCommits(holder.selected, holder.domain))
        return false;
    if (!holder.calendar.Abort(mixer.BlocksRendered()) || !holder.conditionalReader.Release()) return false;
    holder.selected.Release();
    holder.sourceTicket.Release();
    holder.memberTicket.Release();
    holder.coordinatorTicket.Release();
    if (holder.domain.Valid() && (!holder.domain.CancelGroups(mixer.BlocksRendered(),
            originalQueueGroupHolders.data(), originalQueueGroupHolders.size()) || !holder.domain.Return())) return false;
    if (holder.coordinator.Valid() && !decisions.CancelPreparedReservation(&holder.coordinator)) return false;
    if (holder.ticketsConsumed && holder.decisions[0].Valid()) {
        if (!decisions.ReclaimCancelled(holder.decisions[0]) &&
            (!decisions.Cancel(holder.decisions[0]) ||
                !decisions.ReclaimCancelled(holder.decisions[0]))) return false;
        holder.decisions[0] = {};
    }
    if (holder.coordinatorArms.Valid() && !armGroups.CancelBeforePublication(holder.coordinatorArms)) return false;
    holder.coordinatorArms = {};
    holder.entry = {};
    holder.ticketsConsumed = holder.executionPrepared = false;
    holder.clock.Release();
    holder.bankRetention.Release();
    holder.oldBankRetention.Release();
    holder.oldFuture = EngineOwnedQueueFutureFiling{};
    holder.oldSourceDecision = {};
    holder.oldSourceOccurrence = {};
    holder.originalAttempt = nullptr;
    holder.originalAttemptGeneration = 0;
    holder.current.Release();
    holder.serviceRetention.Return();
    holder.preparation = nullptr;
    holder.service = {};
    holder.queue = {};
    holder.decisions = {};
    holder.groups = {};
    holder.relativeFrame = holder.sequence = 0;
    holder.phase = OriginalQueueReplacementHolder::Phase::Empty;
    assert(originalQueueReplacementCount != 0);
    --originalQueueReplacementCount;
    scratch.nativeReplacement = {};
    return true;
}
} // namespace harken
