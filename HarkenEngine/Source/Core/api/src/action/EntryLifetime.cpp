#include "../Engine.h"

namespace harken {
bool Engine::MatchesOriginalCompositeLedgerPreparation(const EnginePreparedTimelineVoiceStart& voice) const noexcept {
    const auto* holder = voice.originalQueueSource;
    if (holder == nullptr || !voice.arm.Valid() || !originalQueueSourcePreparationHolders.IsConstructed(voice.arm.slot) ||
        holder != &originalQueueSourcePreparationHolders[voice.arm.slot] || holder->receiver_ != this ||
        !SameOriginalSingleArm(holder->arm_, voice.arm) || holder->sourceIdentity_ != voice.renderHandle) return false;
    const auto& original = holder->compositeLedgerInput_;
    return voice.ledgerSlot == original.identity.slot && voice.renderHandle == original.renderHandle &&
        voice.ledgerPreparation.identity.slot == original.identity.slot &&
        voice.ledgerPreparation.identity.generation == original.identity.generation &&
        voice.ledgerPreparation.parent.previewHandle == original.parent.previewHandle &&
        voice.ledgerPreparation.parent.internalToken == original.parent.internalToken &&
        voice.ledgerPreparation.renderHandle == original.renderHandle &&
        voice.ledgerPreparation.priority == original.priority &&
        SameCompletionMutationBinding(voice.ledgerPreparation.completionMutation, original.completionMutation) &&
        ledger.IsOriginalCompositeCompletionMutationOwnerFor(holder->compositeLedgerOriginal_, original.identity,
            original.parent, original.renderHandle, original.completionMutation);
}

bool Engine::BindOriginalCompositeLedgerPreparation(EnginePreparedTimelineVoiceStart& voice,
    const EngineOriginalCompositeCompletionPreparation* composite, std::uint32_t leafIndex) noexcept {
    if (composite == nullptr || composite->receiver_ != this ||
        !compositeCompletionOwners.IsOriginalLifetimePinFor(composite->original_, composite->token_)) return false;
    KnownScheduleLeafV1 leaf{};
    if (!compositeCompletionOwners.CapturePreparedLeaf(composite->token_, leafIndex, &leaf)) return false;
    const CompletionMutationBinding mutation{leaf.occurrence, leaf.predicate.owner};
    if (voice.originalQueueSource == nullptr)
        return ledger.BindPreparedCompositeCompletionMutation(&voice.ledgerPreparation, mutation);
    auto* holder = voice.originalQueueSource;
    if (OriginalQueueSourcePreparationForArm(voice.arm) != holder || !voice.prepared ||
        holder->sourceIdentity_ != voice.renderHandle || holder->compositeLedgerCommit_.Valid() ||
        holder->compositeLedgerOriginal_.Valid() || !voice.completionProgressBound ||
        voice.progressOccurrence.slot != leaf.occurrence.slot ||
        voice.progressOccurrence.generation != leaf.occurrence.generation ||
        voice.voicePreparation.completionProgress != timelineOccurrences.CompletionProgressOf(leaf.occurrence) ||
        voice.voicePreparation.completionRenderGeneration != leaf.renderGeneration ||
        voice.ledgerPreparation.identity.slot != voice.ledgerSlot ||
        voice.ledgerPreparation.renderHandle != voice.renderHandle) return false;
    if (!ledger.BindPreparedCompositeCompletionMutation(&voice.ledgerPreparation, mutation)) return false;
    VoiceLedger::PreparedCommitProof commit;
    VoiceLedger::OriginalCompositeCompletionMutationOwner original;
    if (!ledger.ProvePreparedPlayableCommit(voice.ledgerPreparation, &commit) ||
        !ledger.IssueOriginalCompositeCompletionMutationOwner(commit, &original)) {
        commit.Release();
        const bool cleared = ledger.ClearCompletionMutationExact(voice.ledgerSlot, mutation);
        assert(cleared);
        if (!cleared) RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        else voice.ledgerPreparation.completionMutation = {};
        return false;
    }
    holder->compositeLedgerInput_ = voice.ledgerPreparation;
    holder->compositeLedgerCommit_ = std::move(commit);
    holder->compositeLedgerOriginal_ = std::move(original);
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (originalCompositeLedgerPreparationHookForTest != nullptr)
        originalCompositeLedgerPreparationHookForTest(*this, *holder, originalCompositeLedgerPreparationContextForTest);
#endif
    return true;
}

bool Engine::PrepareOriginalCompositeLeafCompletionCommits(
    const EngineOriginalCompositeCompletionPreparation* original) noexcept {
    if (original == nullptr || original->receiver_ != this || !original->token_.Valid() ||
        original->token_.slot >= originalCompositeCompletionPreparations.size() ||
        original != &originalCompositeCompletionPreparations[original->token_.slot]) return false;
    if (!compositeCompletionOwners.PrepareOriginalLeafCompletionCommits(original->original_, timelineOccurrences))
        return false;
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (originalCompositeLeafPreparationHookForTest != nullptr)
        originalCompositeLeafPreparationHookForTest(*this, *original, originalCompositeLeafPreparationContextForTest);
#endif
    return true;
}

bool Engine::ReleaseOriginalCompositeLeafPreparationProofs(CompositeCompletionOwnerToken token) noexcept {
    if (!token.Valid()) return true;
    auto* original = ResolveOriginalCompositeBaseline(this, compositeCompletionOwners, token);
    if (original == nullptr) return false;
    CompositeCompletionOwnerInfo actual{};
    if (!compositeCompletionOwners.CapturePrepared(token, &actual))
        return compositeCompletionOwners.IsOriginalLifetimePinned(*original);
    if (actual.leafCount > kMaxKnownScheduleLeaves) return false;
    std::array<OccurrenceStatePool::PreparedCompositeCompletionCommitProof*, kMaxKnownScheduleLeaves> held{};
    for (std::uint32_t index = 0; index < actual.leafCount; ++index) {
        KnownScheduleLeafV1 leaf{};
        if (!compositeCompletionOwners.CaptureOriginalLeaf(*original, index, &leaf)) return false;
        held[index] = compositeCompletionOwners.ResolveOriginalPreparedLeafCommit(timelineOccurrences, leaf.occurrence);
        if (held[index] == nullptr) continue;
        CompletionOwnerRef owner{};
        if (!timelineOccurrences.IsPreparedCompositeCompletionCommitFor(*held[index], leaf.occurrence) ||
            !timelineOccurrences.CaptureCompletionOwner(leaf.occurrence, &owner) ||
            !SameCompletionOwner(owner, leaf.predicate.owner)) return false;
    }
    // Native cancellation returns only its short gates before Source unbind.
    // Exact owner rollback and storage retirement still require native End.
    for (auto* proof : held) if (proof != nullptr) proof->Release();
    return true;
}

bool Engine::ReleaseOriginalQueuePreparationProofs(const EnginePreparedTimelineVoiceStart& voice) noexcept {
    if (voice.originalQueueSource != nullptr) {
        if (!voice.arm.Valid() || !originalQueueSourcePreparationHolders.IsConstructed(voice.arm.slot) ||
            voice.originalQueueSource != &originalQueueSourcePreparationHolders[voice.arm.slot] ||
            voice.originalQueueSource->receiver_ != this ||
            !SameOriginalSingleArm(voice.originalQueueSource->arm_, voice.arm)) return false;
        if (voice.originalQueueSource->compositeLedgerCommit_.Valid()) {
            if (!HasOriginalCompositeLedgerCommit(voice)) return false;
            voice.originalQueueSource->compositeLedgerCommit_.Release();
        }
    }
    return ReleaseOriginalSinglePreparationProofs(voice);
}

bool Engine::ReturnOriginalCompositeLedgerAfterNativeEnd(EngineOriginalQueueSourcePreparation* holder) noexcept {
    if (holder == nullptr) return true;
    if (!holder->arm_.Valid() || !originalQueueSourcePreparationHolders.IsConstructed(holder->arm_.slot) ||
        holder != &originalQueueSourcePreparationHolders[holder->arm_.slot] || holder->receiver_ != this) return false;
    if (!holder->compositeLedgerOriginal_.Valid()) return true;
    if (holder->compositeLedgerCommit_.Valid() ||
        !ledger.HasOriginalCompositeCompletionNativeEnd(holder->compositeLedgerOriginal_)) return false;
    holder->compositeLedgerOriginal_.Release();
    return true;
}

bool Engine::ProveOriginalSingleCompletionPreparation(const EnginePreparedTimelineVoiceStart& voice) noexcept {
    auto* holder = OriginalSinglePreparationForArm(voice.arm);
    const auto token = voice.progressOccurrence;
    const auto& mutation = voice.ledgerPreparation.completionMutation;
    if (holder == nullptr || holder->singleIssued_ || holder->ledgerCommit_.Valid() ||
        holder->ledgerOriginal_.Valid() || !voice.prepared || !voice.completionProgressBound ||
        token.generation == 0 || token.slot >= originalSingleOccurrenceBaselines.size() ||
        token.slot >= originalSingleOccurrenceCommitProofs.size() ||
        originalSingleOccurrenceCommitProofs[token.slot].Valid() ||
        mutation.owner.kind != CompletionOwnerKind::SingleQueue || !mutation.owner.singleDecision.Valid() ||
        mutation.owner.composite.Valid() || mutation.occurrence.slot != token.slot ||
        mutation.occurrence.generation != token.generation ||
        voice.ledgerPreparation.identity.slot != voice.ledgerSlot ||
        voice.ledgerPreparation.renderHandle != voice.renderHandle ||
        voice.voicePreparation.renderHandle != voice.renderHandle ||
        voice.renderHandle != ((static_cast<std::uint64_t>(voice.arm.renderGeneration) << 32) | voice.arm.renderSlot)) return false;
    const auto* source = originalSourceSubmissions.Find(voice.arm);
    if (source == nullptr || (source->State() != OriginalSourceSubmissionRegistry::Phase::Preparing &&
        source->State() != OriginalSourceSubmissionRegistry::Phase::QueuePrepared)) return false;
    const auto& originalOccurrence = originalSingleOccurrenceBaselines[token.slot];
    const auto decisionToken = mutation.owner.singleDecision;
    if (decisionToken.slot >= originalSingleDecisionBaselines.size() ||
        !decisions.IsOriginalDecisionLifetimePinFor(originalSingleDecisionBaselines[decisionToken.slot], decisionToken) ||
        !timelineOccurrences.IsOriginalSingleCompletionOwnerPinFor(originalOccurrence, token)) return false;
    const auto epoch = timelineOccurrences.ScheduleEpochOf(token);
    PreparedSingleCurrentOriginBundle::OccurrenceProof occurrenceProof;
    PreparedSingleCurrentOriginBundle::LedgerProof ledgerProof;
    PreparedSingleCurrentOriginBundle::LedgerPin ledgerOriginal;
    if (!timelineOccurrences.ProvePreparedSingleCompletionCommit(originalOccurrence, mutation.owner,
            voice.voicePreparation.completionProgress, voice.voicePreparation.completionRenderGeneration,
            epoch, &occurrenceProof) ||
        !ledger.ProvePreparedSingleCompletionCommit(voice.ledgerPreparation, &ledgerProof) ||
        !ledger.IssueOriginalCompletionMutationOwner(ledgerProof, &ledgerOriginal)) return false;
    // All fallible factories finished. Each output moves to fixed owned
    // storage before any Source command head can become visible.
    holder->originalOccurrence_ = token;
    holder->originalMutation_ = ledgerProof.OriginalInput().completionMutation;
    holder->originalLedgerInput_ = ledgerProof.OriginalInput();
    originalSingleOccurrenceCommitProofs[token.slot] = std::move(occurrenceProof);
    holder->ledgerCommit_ = std::move(ledgerProof);
    holder->ledgerOriginal_ = std::move(ledgerOriginal);
    holder->singleIssued_ = true;
    return true;
}

bool Engine::MatchesOriginalSingleLedgerPreparation(const OriginalSinglePreparationHolder& holder,
    const EnginePreparedTimelineVoiceStart& voice) const noexcept {
    const auto& logical = holder.originalLedgerInput_;
    return holder.receiver_ == this && !holder.returned_ && holder.singleIssued_ &&
        SameOriginalSingleArm(holder.arm_, voice.arm) &&
        voice.ledgerPreparation.identity.slot == logical.identity.slot &&
        voice.ledgerPreparation.identity.generation == logical.identity.generation &&
        voice.ledgerSlot == logical.identity.slot && voice.renderHandle == logical.renderHandle &&
        voice.ledgerPreparation.renderHandle == logical.renderHandle &&
        voice.ledgerPreparation.parent.previewHandle == logical.parent.previewHandle &&
        voice.ledgerPreparation.parent.internalToken == logical.parent.internalToken &&
        voice.ledgerPreparation.priority == logical.priority &&
        SameCompletionMutationBinding(voice.ledgerPreparation.completionMutation, logical.completionMutation) &&
        ledger.IsOriginalCompletionMutationOwnerFor(holder.ledgerOriginal_, logical.identity, logical.parent,
            logical.renderHandle, logical.completionMutation);
}

bool Engine::ReleaseOriginalSinglePreparationProofs(const EnginePreparedTimelineVoiceStart& voice) noexcept {
    if (!voice.arm.Valid() || !originalSinglePreparationHolders.IsConstructed(voice.arm.slot)) return true;
    auto& holder = originalSinglePreparationHolders[voice.arm.slot];
    if (holder.receiver_ == nullptr || !SameOriginalSingleArm(holder.arm_, voice.arm)) return true;
    if (holder.receiver_ != this) return false;
    if (holder.returned_ || !holder.singleIssued_) return true;
    if (!MatchesOriginalSingleLedgerPreparation(holder, voice)) return false;
    const auto token = holder.originalOccurrence_;
    if (token.generation == 0 || token.slot >= originalSingleOccurrenceCommitProofs.size()) return false;
    auto& originalProof = originalSingleOccurrenceCommitProofs[token.slot];
    if (originalProof.Valid() && !timelineOccurrences.IsPreparedSingleCompletionCommitFor(originalProof, token)) return false;
    originalProof.Release();
    holder.ledgerCommit_.Release();
    return true;
}

bool Engine::ReserveOriginalImmediateEntryLane(EngineImmediateEntryAttempt& attempt,
    ImmediateLaneDemand demand, bool issueOriginal) noexcept {
    if (attempt.originalLaneLifetime.HandleObservation().Valid() ||
        attempt.originalLaneFactoryRoot != 0 || attempt.originalLaneFactoryAttemptGeneration != 0 ||
        (attempt.originalC0Factory != nullptr &&
         attempt.originalC0Factory->phase_ != OriginalInitialC0FactoryRecord::Phase::Empty)) return false;
    // Preserve every legacy no-output native precondition and result.
    if (!issueOriginal) return immediateActionLane.Reserve(attempt.root, demand, &attempt.lane);
    if (!OwnsImmediateEntryAttemptStorage(attempt) || !attempt.active ||
        attempt.root == 0 || attempt.generation == 0 || attempt.lane.Valid() ||
        attempt.gate.Observe(attempt.generation) != ImmediateEntryAttemptState::Preparing) return false;
    if (!immediateActionLane.Reserve(attempt.root, demand, &attempt.lane,
            &attempt.originalLaneLifetime)) return false;
    // These immutable receipts are installed only by successful same-call
    // issuance, before the attempt can be exposed or its owner can change.
    attempt.originalLaneFactoryRoot = attempt.root;
    attempt.originalLaneFactoryAttemptGeneration = attempt.generation;
    return true;
}

bool Engine::BorrowOriginalImmediateEntryLane(const EngineImmediateEntryAttempt& attempt,
    OriginalImmediateLaneAttemptLifetimePin* out) const noexcept {
    if (!OwnsImmediateEntryAttemptStorage(attempt) || !attempt.active ||
        attempt.root == 0 || attempt.generation == 0 ||
        attempt.originalLaneFactoryRoot != attempt.root ||
        attempt.originalLaneFactoryAttemptGeneration != attempt.generation ||
        !immediateActionLane.IsOriginalAttemptLifetimePinFor(
            attempt.originalLaneLifetime, attempt.lane, attempt.root)) return false;
    return attempt.originalLaneLifetime.Borrow(out);
}

bool Engine::RetireOriginalImmediateEntryLane(EngineImmediateEntryAttempt& attempt,
    std::uint64_t completedAudioSequence) noexcept {
    if (!attempt.originalLaneLifetime.HandleObservation().Valid()) {
        if (attempt.originalLaneFactoryRoot != 0 || attempt.originalLaneFactoryAttemptGeneration != 0 ||
            (attempt.originalC0Factory != nullptr &&
             attempt.originalC0Factory->phase_ != OriginalInitialC0FactoryRecord::Phase::Empty)) return false;
        return immediateActionLane.Retire(attempt.lane, completedAudioSequence);
    }
    if (!OwnsImmediateEntryAttemptStorage(attempt) || !attempt.active ||
        attempt.root == 0 || attempt.generation == 0 || !attempt.lane.Valid() ||
        attempt.originalLaneFactoryRoot != attempt.root ||
        attempt.originalLaneFactoryAttemptGeneration != attempt.generation) return false;
    // Never downgrade a stale or foreign original to the legacy no-output
    // path. Native Retire preserves this baseline on every false return.
    if (!immediateActionLane.IsOriginalAttemptLifetimePinFor(
            attempt.originalLaneLifetime, attempt.lane, attempt.root)) return false;
    // A consumed C1 no longer needs this producer's replacement association.
    // Return it before Lane retirement, which in turn lets Queue service end
    // the original conditional. External readers retain their own loans.
    if (auto* original = OriginalQueueConditionalForAttempt(attempt))
        (void)original->projection.ReturnAfterApplied(
            immediateActionLane, attempt.lane, decisions, completedAudioSequence);
    if (!immediateActionLane.Retire(attempt.lane, completedAudioSequence,
            &attempt.originalLaneLifetime)) return false;
    attempt.originalLaneFactoryRoot = 0;
    attempt.originalLaneFactoryAttemptGeneration = 0;
    if (attempt.originalC0Factory != nullptr)
        attempt.originalC0Factory->ClearCertificateAfterNativeDisposition();
    return true;
}

bool Engine::HasInitialSoundQueueCohort(const EngineImmediateEntryAttempt& attempt) const noexcept {
    const auto& receipt = attempt.soundQueueCohort;
    if (receipt.receiver_ != this || !attempt.active || attempt.root == 0 ||
        receipt.root_ != attempt.root || receipt.generation_ != attempt.generation ||
        attempt.initialService != receipt.sound_.service ||
        attempt.initialInvocationGeneration != receipt.sound_.invocationGeneration) return false;
    for (std::uint32_t i = 0; i < immediateEntryAttempts.size(); ++i)
        if (&immediateEntryAttempts[i] == &attempt) return true;
    return false;
}

bool Engine::MatchesInitialSoundQueueParticipant(const EngineImmediateEntryAttempt& attempt,
    const EnginePlayableServiceRow& row, bool queueOnly) const noexcept {
    if (!HasInitialSoundQueueCohort(attempt) || !row.InvocationValid() ||
        row.PendingImmediateCohortRoot() != attempt.root ||
        row.Invocation().actionFiring != attempt.root) return false;
    const auto matches = [&](const InitialSoundQueueCohortReceipt::Participant& original) noexcept {
        return row.identity == original.service &&
            row.invocationGeneration == original.invocationGeneration &&
            row.ownerInstance == original.owner.child && row.ownerEpoch == original.owner.childEpoch &&
            row.rootInstance == original.owner.child &&
            row.partition.slot == original.partition.slot &&
            row.partition.generation == original.partition.generation &&
            playablePartitions.Owns(row.partition, row.identity);
    };
    return matches(attempt.soundQueueCohort.queue_) ||
        (!queueOnly && matches(attempt.soundQueueCohort.sound_));
}

bool Engine::ResetInitialSoundQueueCohort(EngineImmediateEntryAttempt& attempt) noexcept {
    if (attempt.active) return false;
    for (std::uint32_t i = 0; i < immediateEntryAttempts.size(); ++i) {
        if (&immediateEntryAttempts[i] != &attempt) continue;
        attempt.soundQueueCohort.primaries_ = {};
        attempt.soundQueueCohort.sound_ = {};
        attempt.soundQueueCohort.queue_ = {};
        attempt.soundQueueCohort.receiver_ = nullptr;
        attempt.soundQueueCohort.root_ = 0;
        attempt.soundQueueCohort.generation_ = 0;
        return true;
    }
    return false;
}

bool Engine::RecordInitialSoundQueueCohortFromPreparedFactories(EngineImmediateEntryAttempt& attempt,
    EngineActionPlayScratch& sound, EngineActionPlayScratch& queue) noexcept {
    if (!queueInstances.SupportsOriginalConditionals() || attempt.soundQueueCohort.receiver_ != nullptr ||
        !attempt.active || !attempt.lane.Valid() || attempt.root == 0 ||
        attempt.gate.Observe(attempt.generation) != ImmediateEntryAttemptState::Preparing ||
        !sound.prepared || !queue.prepared || !sound.instance.Valid() || !queue.instance.Valid() ||
        sound.instance.Parent() != 0 || queue.instance.Parent() != 0 ||
        sound.instance.Handle() == queue.instance.Handle() || sound.row == nullptr || queue.row == nullptr ||
        sound.variableControl || queue.variableControl || sound.packLeaseOwned || queue.packLeaseOwned ||
        sound.voiceStartCount != 1 || queue.voiceStartCount != 1 || queue.queueSuccessorVoiceStartCount != 1 ||
        sound.row->queueMode || !queue.row->queueMode || !queue.row->queueFirstContinuationLane ||
        !queue.row->queueTimingPending || queue.row->QueuePayload().queueUnplacedGroupCount != 2 ||
        !queue.initialOriginalConditionalVersion.Valid() || queue.initialOriginalConditional == nullptr ||
        sound.row->root.kind != PlayableKindV1::Sound || queue.row->root.kind != PlayableKindV1::Container ||
        attempt.initialService != sound.row->identity ||
        attempt.initialInvocationGeneration != sound.row->invocationGeneration) return false;
    bool ownAttempt = false, ownSound = false, ownQueue = false;
    for (std::uint32_t i = 0; i < immediateEntryAttempts.size(); ++i)
        ownAttempt |= &immediateEntryAttempts[i] == &attempt;
    for (auto& actual : actionPlayScratch) {
        ownSound |= &actual == &sound;
        ownQueue |= &actual == &queue;
    }
    if (!ownAttempt || !ownSound || !ownQueue) return false;
    const auto preparedRowMatches = [&](const EngineActionPlayScratch& actual) noexcept {
        const auto& row = *actual.row;
        return row.actionPrepared && row.pendingImmediateEntry && row.InvocationValid() &&
            row.Invocation().actionFiring == attempt.root && row.PendingImmediateCohortRoot() == attempt.root &&
            row.ownerInstance == actual.instance.Handle() && row.ownerEpoch == actual.instance.ScheduleEpoch() &&
            row.rootInstance == actual.instance.Handle() && playablePartitions.Owns(row.partition, row.identity) &&
            ResolvePlayableService(row.identity, row.ownerInstance, row.ownerEpoch) == &row;
    };
    if (!preparedRowMatches(sound) || !preparedRowMatches(queue) ||
        sound.row->Invocation().worldGeneration != queue.row->Invocation().worldGeneration) return false;
    // The native table verifies the actual original preparation inputs and receiver.
    PlayableInstanceTable::PreparedCommitProof soundProof, queueProof;
    if (!playableInstances.ProvePreparedCommit(sound.instance, &soundProof) ||
        !playableInstances.ProvePreparedCommit(queue.instance, &queueProof)) return false;
    auto& receipt = attempt.soundQueueCohort;
    const auto save = [&](InitialSoundQueueCohortReceipt::Participant& out,
        const EngineActionPlayScratch& actual) noexcept {
        const auto& row = *actual.row;
        out.service = row.identity;
        out.partition = row.partition;
        out.invocationGeneration = row.invocationGeneration;
        // Invocation belongs to the actual first producer; child/service remain distinct.
        out.owner = {actual.instance.Handle(), actual.instance.ScheduleEpoch(), 0, 0,
            sound.instance.Handle(), sound.instance.ScheduleEpoch(), row.identity.slot, row.identity.generation};
    };
    save(receipt.sound_, sound);
    save(receipt.queue_, queue);
    receipt.root_ = attempt.root;
    receipt.generation_ = attempt.generation;
    receipt.receiver_ = this;
    return true;
}

bool Engine::ReserveInitialSoundQueueCompanionPrimary(EngineImmediateEntryAttempt& attempt,
    bool continuation, std::uint64_t anchor, const ScheduleGroupSliceInput& input,
    ScheduleGroupSliceIdentity* out) noexcept {
    const bool originalC0 = OriginalInitialC0FactoryRequested(attempt);
    if (!HasInitialSoundQueueCohort(attempt) && !originalC0)
        return ReserveOriginalQueueLaneGroup(attempt.root, anchor, input, timelineArms, out);
    auto& receipt = attempt.soundQueueCohort;
    const auto index = continuation ? 1u : 0u;
    const auto& coordinators = attempt.QueueCoordinators();
    const auto& reservation = continuation ? coordinators.queueContinuationCoordinatorReservation :
        coordinators.initialQueueCoordinatorReservation;
    const auto* expectedOutput = continuation ? &coordinators.queueContinuationPrimaryGroup :
        &coordinators.initialQueuePrimaryGroup;
    const auto& request = reservation.OriginalRequest();
    if (out != expectedOutput || receipt.primaries_[index] != nullptr ||
        attempt.gate.Observe(attempt.generation) != ImmediateEntryAttemptState::Preparing ||
        !decisions.OwnsOpenPreparedReservation(reservation) ||
        input.decision.slot != reservation.Token().slot || input.decision.generation != reservation.Token().generation ||
        request.transport != timelinePool.Epoch() || request.expectedContinuationGeneration != attempt.generation ||
        request.sliceCount != 1u || input.sliceIndex != 0u || input.memberCount != 0u || input.sourceControlCount != 0u)
        return false;
    OriginalQueueFutureGroupRegistration* issued = nullptr;
    if (!ReserveOriginalQueueLaneGroup(attempt.root, anchor, input, timelineArms, out, nullptr, &issued)) return false;
    if (HasInitialSoundQueueCohort(attempt)) receipt.primaries_[index] = issued;
    return !originalC0 || (issued != nullptr && RecordOriginalInitialC0GroupFactoryOutput(
        attempt, continuation ? 2u : 0u, anchor, input, *issued));
}

bool Engine::DeclareInitialSoundQueueCompanionFromFactoryOutputs(EngineImmediateEntryAttempt& attempt,
    EngineActionPlayScratch& queueScratch, const OriginalQueueFutureGroupRegistration& initialMember,
    const OriginalQueueFutureGroupRegistration& conditionalMember) noexcept {
    if (!HasInitialSoundQueueCohort(attempt) || !attempt.lane.Valid() ||
        attempt.gate.Observe(attempt.generation) != ImmediateEntryAttemptState::Preparing ||
        !queueScratch.prepared || queueScratch.row == nullptr || queueScratch.initialOriginalConditional == nullptr ||
        !MatchesInitialSoundQueueParticipant(attempt, *queueScratch.row, true) ||
        !decisions.OwnsOpenPreparedReservation(attempt.QueueCoordinators().initialQueueCoordinatorReservation) ||
        !decisions.OwnsOpenPreparedReservation(attempt.QueueCoordinators().queueContinuationCoordinatorReservation)) return false;
    bool actualScratch = false;
    for (const auto& original : actionPlayScratch) actualScratch |= &original == &queueScratch;
    if (!actualScratch) return false;
    const auto& receipt = attempt.soundQueueCohort;
    const std::array<const OriginalQueueFutureGroupRegistration*, 4> originals{
        receipt.primaries_[0], &initialMember, receipt.primaries_[1], &conditionalMember};
    for (const auto* original : originals) {
        if (original == nullptr || !original->Valid()) return false;
        const auto identity = original->Identity();
        if (identity.committedRow >= originalQueueGroupHolders.size() ||
            &originalQueueGroupHolders[identity.committedRow] != original ||
            !timelinePool.IsOriginalQueueFutureGroupRegistrationFor(*original, identity, attempt.root)) return false;
    }
    const auto& row = *queueScratch.row;
    if (!(originals[0]->Identity() == attempt.QueueCoordinators().initialQueuePrimaryGroup) ||
        !(originals[2]->Identity() == attempt.QueueCoordinators().queueContinuationPrimaryGroup) ||
        initialMember.Identity().decision.slot != row.initialQueueEntryDecision.slot ||
        initialMember.Identity().decision.generation != row.initialQueueEntryDecision.generation ||
        conditionalMember.Identity().decision.slot != row.QueueFiling().queueDecision.slot ||
        conditionalMember.Identity().decision.generation != row.QueueFiling().queueDecision.generation) return false;
    const auto queue = row.queueInstance;
    const auto version = queueScratch.initialOriginalConditionalVersion;
    if (!queue.Valid() || queue.slot >= queueInstances.Capacity() ||
        ResolveOriginalQueueConditionalBaseline(this, queueInstances, queue) != queueScratch.initialOriginalConditional ||
        !queueInstances.IsOriginalConditionalFutureReservationFor(*queueScratch.initialOriginalConditional,
            originalQueueLifetimeHolders[queue.slot], queue, version, row.QueueFiling().queueDecision, row.QueuePayload().queueCurrentOccurrence))
        return false;
    FrontierQueueInitialIdentity initial{};
    FrontierQueueConditionalIdentity conditional{};
    WorldGeneration world = 0;
    PlayableInstanceHandle queueRoot = 0;
    if (!queueInstances.CapturePreparedOriginalConditionalFamily(*queueScratch.initialOriginalConditional,
            originalQueueLifetimeHolders[queue.slot], queueScratch.queueConditional,
            &initial, &conditional, &world, &queueRoot) ||
        world != row.Invocation().worldGeneration || queueRoot != receipt.queue_.owner.child ||
        attempt.QueueCoordinators().initialQueueCoordinatorReservation.OriginalRequest().world != world ||
        attempt.QueueCoordinators().queueContinuationCoordinatorReservation.OriginalRequest().world != world) return false;
    return timelinePool.DeclareInitialSoundQueueCompanion(originals, immediateActionLane,
        attempt.lane.slot, attempt.lane.generation, attempt.root, attempt.generation, world,
        receipt.sound_.owner, receipt.queue_.owner, initial, conditional);
}

bool Engine::PrepareOriginalOccurrence(const OccurrenceKey& key, OccurrenceToken* out,
    EngineOriginalOccurrencePreparation** issued) noexcept {
    if (out == nullptr || (issued != nullptr && *issued != nullptr)) return false;
    OccurrenceToken token{};
    OccurrenceStatePool::OriginalStoragePin actual;
    if (!timelineOccurrences.PrepareAcquire(key, &token, &actual)) return false;
    assert(token.slot < originalOccurrencePreparations.size());
    auto& holder = originalOccurrencePreparations[token.slot];
    // Native storage is unavailable while any original loan remains.
    if (holder.original_.Valid()) {
        (void)timelineOccurrences.CancelPreparedAcquire(token, nullptr, &actual);
        RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    holder.receiver_ = this;
    holder.token_ = token;
    holder.original_ = std::move(actual);
    *out = token;
    if (issued != nullptr) *issued = &holder;
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (originalOccurrencePreparationHookForTest != nullptr)
        originalOccurrencePreparationHookForTest(*this, holder, originalOccurrencePreparationContextForTest);
#endif
    return true;
}

auto Engine::PrepareOriginalCompositeCompletion(
    OccurrenceToken composed, std::uint64_t revision, const KnownScheduleLeafV1* leaves,
    std::uint32_t count, OccurrenceStatePool& occurrences, CompositeCompletionOwnerToken* out,
    EngineOriginalCompositeCompletionPreparation** issued) noexcept -> CompositeCompletionAcquireStatus {
    if (&occurrences != &timelineOccurrences || (issued != nullptr && *issued != nullptr))
        return CompositeCompletionAcquireStatus::Invalid;
    CompositeCompletionOwnerPool::OriginalLifetimePin actual;
    const auto status = compositeCompletionOwners.PrepareAcquire(
        composed, revision, leaves, count, occurrences, out, &actual);
    if (status != CompositeCompletionAcquireStatus::Ok) return status;
    assert(out != nullptr && out->slot < originalCompositeCompletionPreparations.size());
    auto& holder = originalCompositeCompletionPreparations[out->slot];
    if (holder.original_.Valid()) {
        // A Free native row cannot have an outstanding same-slot loan.
        (void)compositeCompletionOwners.CancelPrepared(*out);
        RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return CompositeCompletionAcquireStatus::Invalid;
    }
    holder.receiver_ = this;
    holder.token_ = *out;
    holder.original_ = std::move(actual);
    if (issued != nullptr) *issued = &holder;
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (originalCompositePreparationHookForTest != nullptr)
        originalCompositePreparationHookForTest(*this, holder, originalCompositePreparationContextForTest);
#endif
    return CompositeCompletionAcquireStatus::Ok;
}

bool Engine::PrepareOriginalSingleCurrentFromFactoryOutputs(
    const EnginePreparedTimelineVoiceStart& voice,
    const OriginalPlayableServiceLifetimeHolder& originalService,
    const PlayableInstanceTable::PreparedParentLinksProof& playablePreparation,
    const PreparedDecisionReservation& decisionPreparation,
    const TimelineArmTable::PreparedCommitProof& armPreparation,
    const VoicePool::PreparedCommitProof& voicePreparation,
    const CommandQueue::PreparedBatchProof& batch,
    OriginalSingleCurrentHolder** outOriginal) noexcept {
    auto* holder = OriginalSinglePreparationForArm(voice.arm);
    const auto* originalDecision = OriginalSingleDecisionPreparation(decisionPreparation);
    const auto token = voice.progressOccurrence;
    if ((outOriginal != nullptr && *outOriginal != nullptr) || holder == nullptr || originalDecision == nullptr ||
        !HasOriginalSingleLedgerCommit(voice) || token.generation == 0 ||
        token.slot >= originalSingleOccurrenceBaselines.size() || token.slot >= originalSingleOccurrenceCommitProofs.size() ||
        originalService.engine_ != this || originalService.service_ == nullptr ||
        !originalService.service_->actionPrepared ||
        playablePartitions.Published(originalService.service_->partition, originalService.service_->identity)) return false;
    const auto& originalOccurrence = originalSingleOccurrenceCommitProofs[token.slot];
    if (!playableInstances.MatchesPreparedOriginalAncestry(playablePreparation,
            originalOccurrence.OriginalArrangingInstance(), originalService.reference_.owner) ||
        !playableInstances.MatchesPreparedOriginalAncestry(playablePreparation,
            originalService.reference_.owner, holder->ledgerCommit_.OriginalInput().parent.internalToken)) return false;
    OriginalPlayableServiceLifetimePin service;
    if (!originalService.Borrow(&service)) return false;
    OriginalSingleCurrentHolder* current = nullptr;
    if (!PrepareOriginalSingleCurrent(playablePreparation, holder->source_, holder->body_,
        *originalDecision, decisionPreparation, originalSingleOccurrenceBaselines[token.slot],
        originalSingleOccurrenceCommitProofs[token.slot], holder->ledgerOriginal_, holder->ledgerCommit_,
        armPreparation, voicePreparation, voice.voicePreparation, batch, voice.arm,
        holder->sourceIdentity_, timelineOccurrences.ScheduleEpochOf(token), &current)) return false;
    current->serviceRetention = std::move(service);
    if (outOriginal != nullptr) *outOriginal = current;
    return true;
}

bool Engine::MatchesPrivateInitialNativeSourceOwner(const EngineActionPlayScratch& scratch,
    const EnginePreparedTimelineVoiceStart& start) const noexcept {
    const auto token = scratch.initialNativeForestOwner;
    const auto slot = actionPlayStorage.IndexOf(scratch.storage);
    if (!token.Valid() || !actionPlayScratch.IsConstructed(token.slot) ||
        !actionPlayScratch.IsConstructed(slot) || &actionPlayScratch[slot] != &scratch ||
        scratch.row == nullptr || !scratch.row->InvocationValid() ||
        scratch.voiceStartCount > scratch.voiceStarts.size() ||
        std::none_of(scratch.voiceStarts.begin(), scratch.voiceStarts.begin() + scratch.voiceStartCount,
            [&](const auto& voice) noexcept { return &voice == &start; })) return false;
    const auto& root = actionPlayScratch[token.slot];
    return root.storage.generation == token.generation && root.initialNativePlacementPending &&
        root.initialForestPublication && root.initialForestCancellationSealed &&
        root.initialNativeForestOwner.slot == token.slot && root.initialNativeForestOwner.generation == token.generation &&
        root.row != nullptr && root.row->InvocationValid() &&
        root.row->invocation == scratch.row->invocation &&
        root.row->invocationGeneration == scratch.row->invocationGeneration &&
        (root.storage.phase == EngineFrontierAttemptPhase::PrivateCommitted ||
         root.storage.phase == EngineFrontierAttemptPhase::CancelPending);
}

bool Engine::DetachPrivateInitialNativeSource(EngineActionPlayScratch& scratch,
    EnginePreparedTimelineVoiceStart& start) noexcept {
    if (!MatchesPrivateInitialNativeSourceOwner(scratch, start) ||
        !originalSinglePreparationHolders.IsConstructed(start.arm.slot)) return false;
    auto* holder = &originalSinglePreparationHolders[start.arm.slot];
    if (holder->receiver_ != this || !SameOriginalSingleArm(holder->arm_, start.arm) ||
        start.prepared || start.arm.slot >= initialFrontierArmPins.size() ||
        start.commandCount == 0 || start.commands[0].opcode != kOpcodePlay ||
        holder->sourceIdentity_ != start.commands[0].payload.play.sourceIdentity) return false;
    if (holder->privateBoundRetirement_.Valid() || holder->retirement_.Valid()) return true;
    const auto* arm = timelineArms.Resolve(start.arm);
    if (arm == nullptr || OriginalSinglePreparationForArm(start.arm) != holder ||
        !originalSourceSubmissions.IsOriginalInstalledSourceCurrent(holder->source_, holder->sourceIdentity_))
        return false;
    // An unbound installed Source has no Page admission to detach. Its
    // existing pending receipt is issued only after every Page has exited.
    if (!arm->startBound) return arm->pendingImmediateStart && arm->frontierAdmission == nullptr &&
        arm->frontierAdmissionLease == nullptr;
    auto& owned = initialFrontierArmPins[start.arm.slot];
    if (owned.pin.Valid() && !SameOriginalSingleArm(owned.arm, start.arm)) return false;
    if (!originalSourceSubmissions.DetachPrivateInstalledPageSource(holder->source_, holder->body_,
            &owned.pin, timelinePool, decisions, &holder->privateBoundRetirement_)) return false;
    owned.arm = {};
    owned.entry = {};
    return true;
}

bool Engine::RetirePrivateInitialNativeSource(EngineActionPlayScratch& scratch,
    EnginePreparedTimelineVoiceStart& start) noexcept {
    if (!MatchesPrivateInitialNativeSourceOwner(scratch, start) ||
        !start.arm.Valid() || !originalSinglePreparationHolders.IsConstructed(start.arm.slot)) return false;
    auto& holder = originalSinglePreparationHolders[start.arm.slot];
    if (holder.receiver_ != this || !SameOriginalSingleArm(holder.arm_, start.arm)) return false;
    return holder.privateBoundRetirement_.Valid()
        ? originalSourceSubmissions.RetirePrivateBoundSource(holder.privateBoundRetirement_, mixer.BlocksRendered())
        : RetireOriginalSinglePendingSource(start);
}

bool Engine::RetireOriginalSinglePendingSource(const EnginePreparedTimelineVoiceStart& start) noexcept {
    if (!start.arm.Valid() || !originalSinglePreparationHolders.IsConstructed(start.arm.slot)) return false;
    auto& holder = originalSinglePreparationHolders[start.arm.slot];
    if (holder.receiver_ != this || !SameOriginalSingleArm(holder.arm_, start.arm) ||
        start.commandCount == 0 || holder.sourceIdentity_ != start.commands[0].payload.play.sourceIdentity ||
        holder.physicalRelease_.slot != start.releaseObserver.slot ||
        holder.physicalRelease_.targetSequence != start.releaseObserver.targetSequence) return false;
    if (!holder.retirement_.Valid()) {
        if (!originalSourceSubmissions.IsOriginalInstalledSourceCurrent(holder.source_, holder.sourceIdentity_)) return false;
        const auto requested = originalSourceSubmissions.RequestPendingInstalledSourceRetirementWithReceipt(
            holder.source_, holder.body_, &holder.retirement_);
        if (requested != OriginalSourceSubmissionRegistry::InstalledSourceRetirementRequest::Requested) return false;
    }
    return originalSourceSubmissions.PendingInstalledSourceRetirementSettled(holder.retirement_, start.arm) &&
        originalSourceSubmissions.ReturnPendingInstalledSourceRetirementStorage(holder.retirement_, start.arm);
}

bool Engine::PendingOriginalSingleSourceRetirementMatches(const EnginePreparedTimelineVoiceStart& start) const noexcept {
    if (!start.arm.Valid() || !originalSinglePreparationHolders.IsConstructed(start.arm.slot) ||
        start.commandCount == 0 || start.commands[0].opcode != kOpcodePlay) return false;
    const auto& holder = originalSinglePreparationHolders[start.arm.slot];
    return holder.receiver_ == this && SameOriginalSingleArm(holder.arm_, start.arm) &&
        ((holder.retirement_.StorageReturned() && originalSourceSubmissions.MatchesPendingInstalledSourceRetirementIdentity(
            holder.retirement_, start.arm, start.commands[0].payload.play.sourceIdentity,
            start.releaseObserver, start.voicePreparation.sourceTerminalToken)) ||
         originalSourceSubmissions.MatchesPrivateBoundSourceRetirement(holder.privateBoundRetirement_, start.arm,
            start.commands[0].payload.play.sourceIdentity, start.releaseObserver, start.voicePreparation.sourceTerminalToken));
}

bool Engine::OwnsPendingOriginalSingleSourceTerminal(SourceTerminalToken terminal, const SourceTerminalRecord& source) const noexcept {
    const auto slot = static_cast<std::uint32_t>(source.render);
    if (slot >= timelineVoiceInstallIdentities.size()) return false;
    const auto& install = timelineVoiceInstallIdentities[slot];
    if (install.renderHandle != source.render || !install.startArm.Valid() ||
        !originalSinglePreparationHolders.IsConstructed(install.startArm.slot)) return false;
    const auto& holder = originalSinglePreparationHolders[install.startArm.slot];
    return holder.receiver_ == this && SameOriginalSingleArm(holder.arm_, install.startArm) &&
        (originalSourceSubmissions.OwnsPendingInstalledSourceRetirementTerminal(
            holder.retirement_, install.startArm, terminal, source) ||
         originalSourceSubmissions.OwnsPrivateBoundSourceRetirementTerminal(holder.privateBoundRetirement_, terminal, source));
}

bool Engine::ReturnOriginalSingleSourcePreparationAfterPhysicalRelease(TimelineArmToken arm) noexcept {
    if (!arm.Valid() || !originalSinglePreparationHolders.IsConstructed(arm.slot)) return true;
    auto& holder = originalSinglePreparationHolders[arm.slot];
    if (holder.receiver_ == nullptr || !SameOriginalSingleArm(holder.arm_, arm)) return true;
    if (holder.receiver_ != this) return false;
    if (holder.returned_) return true;
    if (holder.privateBoundRetirement_.Valid() && !holder.privateBoundRetirement_.Settled()) return false;
    if (!holder.physicalRelease_.Valid() || !voices.ReleaseObserved(holder.physicalRelease_) ||
        OriginalSinglePreparationForArm(arm) != &holder) return false;
    // This returns only the actual Engine-owned structural factory outputs.
    // Independent loans and the real native Arm/audio fences remain intact.
    if (holder.singleIssued_) {
        const auto token = holder.originalOccurrence_;
        if (token.generation == 0 || token.slot >= originalSingleOccurrenceCommitProofs.size()) return false;
        auto& proof = originalSingleOccurrenceCommitProofs[token.slot];
        if (proof.Valid() && !timelineOccurrences.IsPreparedSingleCompletionCommitFor(proof, token)) return false;
        proof.Release();
        holder.ledgerCommit_.Release();
    }
    for (auto& current : originalSingleCurrentHolders) {
        if ((current.state != OriginalSingleCurrentHolder::State::Prepared &&
             current.state != OriginalSingleCurrentHolder::State::Closing) ||
            !SameOriginalSingleArm(current.originalCurrentSourceArm, arm) ||
            current.originalCurrentSourceIdentity != holder.sourceIdentity_) continue;
        if (!current.bundle.CloseOriginalComponentsAfterPhysicalRelease(voices, arm)) return false;
        current.state = OriginalSingleCurrentHolder::State::Closing;
        current.serviceRetention.Return();
    }
    holder.Return();
    return true;
}

void Engine::ServiceOriginalSingleSourcePreparations() noexcept {
    if (!originalSingleSourcePreparationSeen) return;
    bool retained = false;
    originalSinglePreparationHolders.ForEachConstructed([&](auto& holder) {
        if (holder.receiver_ == this && !holder.returned_) {
            (void)ReturnOriginalSingleSourcePreparationAfterPhysicalRelease(holder.arm_);
            retained = retained || !holder.returned_;
        }
    });
    originalSingleSourcePreparationSeen = retained;
}

bool Engine::PrepareOriginalSingleCurrent(
    const PlayableInstanceTable::PreparedParentLinksProof& playablePreparation,
    const PreparedSingleCurrentOriginBundle::SourcePin& source,
    const PreparedSingleCurrentOriginBundle::BodyPin& body,
    const OriginalDecisionLifetimePin& decision, const PreparedDecisionReservation& decisionPreparation,
    const PreparedSingleCurrentOriginBundle::OccurrencePin& occurrence,
    const PreparedSingleCurrentOriginBundle::OccurrenceProof& occurrencePreparation,
    const PreparedSingleCurrentOriginBundle::LedgerPin& logicalVoice,
    const PreparedSingleCurrentOriginBundle::LedgerProof& ledgerPreparation,
    const TimelineArmTable::PreparedCommitProof& armPreparation,
    const VoicePool::PreparedCommitProof& voicePreparation, const VoicePool::PreparedCommitInput& physical,
    const CommandQueue::PreparedBatchProof& batch, TimelineArmToken arm, VnVoiceHandle sourceIdentity,
    std::uint64_t scheduleEpoch, OriginalSingleCurrentHolder** outOriginal) noexcept {
    if ((outOriginal != nullptr && *outOriginal != nullptr) ||
        !ledger.MatchesPreparedSingleCompletionCommit(ledgerPreparation)) return false;
    const auto root = ledgerPreparation.OriginalInput().parent.internalToken;
    const auto arranging = occurrencePreparation.OriginalArrangingInstance();
    auto* rootOriginal = ResolveOriginalPlayableBaseline(this, playableInstances, root);
    auto* arrangingOriginal = ResolveOriginalPlayableBaseline(this, playableInstances, arranging);
    const auto slot = static_cast<std::uint32_t>(arranging);
    if (rootOriginal == nullptr || arrangingOriginal == nullptr ||
        !PrepareOriginalSingleCurrentStorage(slot + 1u)) return false;
    auto& holder = originalSingleCurrentHolders[slot];
    if (holder.state == OriginalSingleCurrentHolder::State::Ending && !holder.ResetAfterNativeRetirement(*this)) return false;
    if (holder.state != OriginalSingleCurrentHolder::State::Empty || holder.bundle.Valid()) return false;
    PreparedSingleCurrentOriginBundle prepared;
    if (!PreparedSingleCurrentOriginBundle::PrepareWithOriginalPlayableLifetimes(
            originalSourceSubmissions, voices, timelineArms, decisions, timelineOccurrences, ledger,
            playableInstances, playablePreparation, *rootOriginal, *arrangingOriginal,
            source, body, decision, decisionPreparation, occurrence, occurrencePreparation,
            logicalVoice, ledgerPreparation, armPreparation, voicePreparation, physical, batch,
            arm, sourceIdentity, scheduleEpoch, &prepared)) return false;
    holder.bundle = std::move(prepared);
    holder.originalTable = &playableInstances;
    holder.originalRoot = root;
    holder.originalArranging = arranging;
    holder.originalCurrentSingleDecision = holder.bundle.OriginalCurrentSingleDecision();
    holder.originalCurrentOccurrence = holder.bundle.OriginalCurrentOccurrence();
    holder.originalCurrentCompletionOwner = holder.bundle.OriginalCurrentCompletionOwner();
    holder.originalCurrentSourceArm = holder.bundle.OriginalCurrentSourceArm();
    holder.originalCurrentSourceIdentity = holder.bundle.OriginalCurrentSourceIdentity();
    holder.originalCurrentPhysicalRelease = physical.originalRelease;
    holder.state = OriginalSingleCurrentHolder::State::Prepared;
    ++originalSingleCurrentCount;
    if (outOriginal != nullptr) *outOriginal = &holder;
    return true;
}

void Engine::ServiceOriginalSingleCurrentEndings() noexcept {
    if (originalSingleCurrentCount == 0) return;
    for (auto& current : originalSingleCurrentHolders) {
        if ((current.state != OriginalSingleCurrentHolder::State::Prepared &&
             current.state != OriginalSingleCurrentHolder::State::Closing) ||
            current.originalTable != &playableInstances || current.retirementHold.Valid() ||
            !current.bundle.OriginalPhysicalReleaseObserved() || !current.bundle.HasOriginalPlayableRetention()) continue;
        auto* actual = ResolveOriginalPlayableBaseline(this, playableInstances, current.originalArranging);
        if (actual != nullptr)
            (void)playableInstances.BeginOriginalLifetimeRetirement(*actual, &current.retirementHold);
    }
}

void Engine::ServiceOriginalPlayableLifetimes() noexcept {
    // Retained original requests survive callers that release their API
    // bookkeeping. Every retry still traverses the true native end path.
    bool progress = playableInstances.HasRequestedOriginalLifetimeDispositions();
    while (progress) {
        progress = false;
        for (auto& original : originalPlayableLifetimeHolders)
            if (playableInstances.HasRequestedOriginalLifetimeDisposition(original) &&
                playableInstances.TryFinishOriginalLifetimeDisposition(original)) progress = true;
    }
    ServiceOriginalSingleRetiredInstallations();
}

bool Engine::BeginOriginalInitialC0Factory(EngineImmediateEntryAttempt& attempt) noexcept {
    if (!OwnsImmediateEntryAttemptStorage(attempt) || !attempt.active ||
        (attempt.originalC0Factory != nullptr &&
         attempt.originalC0Factory->phase_ != OriginalInitialC0FactoryRecord::Phase::Empty) ||
        attempt.gate.Observe(attempt.generation) != ImmediateEntryAttemptState::Preparing ||
        attempt.originalLaneFactoryRoot != attempt.root ||
        attempt.originalLaneFactoryAttemptGeneration != attempt.generation ||
        !immediateActionLane.IsOriginalAttemptLifetimePinFor(attempt.originalLaneLifetime, attempt.lane, attempt.root)) return false;
    if (attempt.originalC0Factory == nullptr) {
        if (memguard::IsAudioTagged()) return false;
        try {
            detail::LogicAllocCheckpoint(detail::LogicAllocSite::ImmediateEntryStorage);
            attempt.originalC0Factory = std::make_unique<OriginalInitialC0FactoryRecord>();
        } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
    }
    auto& record = *attempt.originalC0Factory;
    record.receiver_ = this; record.root_ = attempt.root; record.attemptGeneration_ = attempt.generation;
    record.lane_ = attempt.lane; record.phase_ = OriginalInitialC0FactoryRecord::Phase::Staging;
    return true;
}

bool Engine::OriginalInitialC0FactoryRequested(const EngineImmediateEntryAttempt& attempt) const noexcept {
    if (attempt.originalC0Factory == nullptr) return false;
    const auto& record = *attempt.originalC0Factory;
    return OwnsImmediateEntryAttemptStorage(attempt) && attempt.active && record.receiver_ == this &&
        record.root_ == attempt.root && record.attemptGeneration_ == attempt.generation &&
        record.lane_.slot == attempt.lane.slot && record.lane_.generation == attempt.lane.generation &&
        record.phase_ != OriginalInitialC0FactoryRecord::Phase::Empty &&
        attempt.originalLaneFactoryRoot == attempt.root &&
        attempt.originalLaneFactoryAttemptGeneration == attempt.generation &&
        immediateActionLane.IsOriginalAttemptLifetimePinFor(attempt.originalLaneLifetime, attempt.lane, attempt.root);
}

bool Engine::RecordOriginalInitialC0GroupFactoryOutput(EngineImmediateEntryAttempt& attempt,
    std::uint32_t role, std::uint64_t anchor, const ScheduleGroupSliceInput& input,
    OriginalQueueFutureGroupRegistration& actual) noexcept {
    if (attempt.originalC0Factory == nullptr) return false;
    auto& record = *attempt.originalC0Factory;
    if (role >= 4 || !OriginalInitialC0FactoryRequested(attempt) ||
        record.phase_ != OriginalInitialC0FactoryRecord::Phase::Staging || record.originals_[role] != nullptr ||
        attempt.gate.Observe(attempt.generation) != ImmediateEntryAttemptState::Preparing ||
        !timelinePool.IsOrdinaryOriginalQueueFutureGroupRegistrationFor(actual, actual.Identity(), attempt.root) ||
        !actual.MatchesOriginalScope(attempt.root, anchor, input, timelineArms)) return false;
    const auto identity = actual.Identity();
    if (identity.committedRow >= originalQueueGroupHolders.size() ||
        &originalQueueGroupHolders[identity.committedRow] != &actual) return false;
    for (const auto& old : record.groups_) if (old.Exact() && old == identity) return false;
    if (role != 0 && anchor != record.provisionalAnchor_) return false;
    record.originals_[role] = &actual; record.groups_[role] = identity;
    record.reservedInputs_[role] = input;
    if (role == 0) record.provisionalAnchor_ = anchor;
    return true;
}

bool Engine::ReserveOriginalInitialC0MemberGroup(EngineImmediateEntryAttempt& attempt,
    bool conditional, std::uint64_t anchor, const ScheduleGroupSliceInput& input,
    ScheduleGroupSliceIdentity* out, OriginalQueueFutureGroupRegistration** issued) noexcept {
    const auto role = conditional ? 3u : 1u;
    if (attempt.originalC0Factory == nullptr) return false;
    auto& record = *attempt.originalC0Factory;
    if (out == nullptr || (issued != nullptr && *issued != nullptr) ||
        !OriginalInitialC0FactoryRequested(attempt) ||
        record.phase_ != OriginalInitialC0FactoryRecord::Phase::Staging ||
        record.originals_[role] != nullptr || record.originals_[0] == nullptr ||
        anchor != record.provisionalAnchor_ ||
        attempt.gate.Observe(attempt.generation) != ImmediateEntryAttemptState::Preparing) return false;
    OriginalQueueFutureGroupRegistration* actual = nullptr;
    if (!ReserveOriginalQueueLaneGroup(attempt.root, anchor, input, timelineArms, out, nullptr, &actual)) return false;
    // A failure retains the actual native Engine baseline and full output.
    // The caller still cancels the same original cohort before native Retire.
    if (actual == nullptr || !RecordOriginalInitialC0GroupFactoryOutput(attempt, role, anchor, input, *actual)) return false;
    if (issued != nullptr) *issued = actual;
    return true;
}

bool Engine::MatchesOriginalInitialSingleQueueCurrentGeometry(
    const EngineActionPlayScratch& scratch) noexcept {
    if (!scratch.prepared || scratch.row == nullptr || scratch.voiceStartCount != 1 ||
        !HasOriginalSingleLedgerCommit(scratch.voiceStarts[0])) return false;
    const auto& row = *scratch.row;
    if (row.QueuePayload().queueCurrentScheduleLeafCount == 1) return true;
    const auto& voice = scratch.voiceStarts[0];
    if (row.QueuePayload().queueCurrentScheduleLeafCount != 0 || row.scheduleLeafCount != 0 ||
        row.zeroWorkMarker || row.hasZeroWorkCompletion || !voice.prepared || !voice.arm.Valid() ||
        voice.renderHandle == 0 || row.renderHandle != voice.renderHandle ||
        !SameOriginalSingleArm(row.arm, voice.arm) ||
        !SameOriginalSingleArm(row.schedule.armToken, voice.arm) ||
        !row.schedule.occurrence.present ||
        row.schedule.occurrence.token.slot != voice.progressOccurrence.slot ||
        row.schedule.occurrence.token.generation != voice.progressOccurrence.generation ||
        row.QueuePayload().queueCurrentProgramBank == nullptr || row.QueuePayload().queueCurrentProgramBank->programCount != 1)
        return false;
    const auto& frozen = row.QueuePayload().queueCurrentProgramBank->schedules[0];
    return SameOriginalSingleArm(frozen.armToken, voice.arm) &&
        frozen.eventCount == 1 && frozen.events != nullptr &&
        SameOriginalSingleArm(frozen.events[0].armToken, voice.arm);
}
} // namespace harken
