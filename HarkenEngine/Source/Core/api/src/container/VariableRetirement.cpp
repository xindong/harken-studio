#include "../Engine.h"

namespace harken {
bool Engine::BorrowOriginalPendingVariableProducer(OriginalPendingVariableProducerRetention& original,
    EngineActionPlayStorage& storage, const EnginePlayableServiceRow& row,
    OriginalPendingVariableProducerRetention::Pin* out) noexcept {
    if (out == nullptr || out->original_ != nullptr || out->marker_ != 0 ||
        original.engine_ != this || original.storage_ != &storage ||
        &storage.originalPendingVariableProducer != &original ||
        original.storageGeneration_ != storage.generation || original.marker_ == 0 ||
        original.service_ != &row || original.invocation_ != row.invocation ||
        original.reference_.token != row.identity || original.reference_.owner != row.ownerInstance ||
        original.reference_.epoch != row.ownerEpoch ||
        original.reference_.invocationGeneration != row.invocationGeneration ||
        !MatchesOriginalPlayableServiceStorage(row) || original.loanCount_ == UINT32_MAX) return false;
    ++original.loanCount_;
    out->original_ = &original;
    out->marker_ = original.marker_;
    return true;
}

bool Engine::StagePendingVariableLeafSource(const CommandRecord& header,
    const TimelineArmTable::PreparedCommitProof& arm,
    const VoicePool::PreparedCommitProof& voice,
    OriginalSourceLifetimePin&& source, VoicePool::OriginalSourceBodyLifetimePin&& body,
    ProgramGeneration program, PlayableInstanceHandle parent, std::uint64_t startFrame,
    VoiceReleaseObserver release) noexcept {
    const auto token = arm.OriginalPreparedToken();
    VoiceReleaseObserver actualRelease{};
    if (arm.Owner() != &timelineArms || voice.Owner() != &voices ||
        !token.Valid() || token.slot >= pendingVariableLeafSources.size() ||
        !pendingVariableLeafSources[token.slot].Empty() || !release.Valid() ||
        voice.OriginalPreparedHandle() != OriginalSourceSubmissionRegistry::RenderOf(token) ||
        !voices.CaptureReleaseObserver(voice.OriginalPreparedHandle(), &actualRelease) ||
        release.slot != actualRelease.slot || release.targetSequence != actualRelease.targetSequence ||
        header.opcode != kOpcodePlay ||
        !OriginalSourceSubmissionRegistry::SameToken(OriginalSourceSubmissionRegistry::TokenOf(header), token) ||
        !originalSourceSubmissions.IsOriginalSourceLifetimePinFor(source, token) ||
        !voices.IsOriginalSourceBodyLifetimePinFor(body, token, header.payload.play.sourceIdentity)) return false;
    auto& holder = pendingVariableLeafSources[token.slot];
    holder.source = std::move(source);
    holder.body = std::move(body);
    holder.arm = token;
    holder.sourceIdentity = header.payload.play.sourceIdentity;
    holder.programGeneration = program;
    holder.parent = parent;
    holder.preparedStartFrame = startFrame;
    holder.physicalRelease = release;
    ++pendingVariableLeafSourceCount;
    return true;
}

bool Engine::MatchesPendingVariableGroupLeaf(const OriginalPendingVariableGroupHolder& group,
    std::uint32_t index) const noexcept {
    if (group.engine != this || index >= group.leafCount || index >= group.leafArms.size() ||
        !group.leafRetained[index]) return false;
    const auto arm = group.leafArms[index];
    if (!arm.Valid() || arm.slot >= pendingVariableLeafSources.size()) return false;
    const auto& holder = pendingVariableLeafSources[arm.slot];
    return holder.group == &group && holder.leafIndex == index && holder.cut == group.cut &&
        holder.domain == OriginalPendingVariableLeafSource::Domain::Current &&
        OriginalSourceSubmissionRegistry::SameToken(holder.arm, arm) &&
        originalSourceSubmissions.IsOriginalSourceLifetimePinFor(holder.source, arm) &&
        voices.IsOriginalSourceBodyLifetimePinFor(holder.body, arm, holder.sourceIdentity);
}

bool Engine::MatchesPendingVariableGroupFutureSource(const OriginalPendingVariableFutureSource& original) const noexcept {
    if (original.group == nullptr || original.group->engine != this || !original.retained ||
        original.ordinal >= original.group->futureSourceCount || !original.service.Valid() ||
        !original.partition.Valid() || !original.queue.Valid() || !original.parentGroup.Valid() ||
        !original.arm.Valid() || original.arm.slot >= pendingVariableLeafSources.size()) return false;
    const auto& holder = pendingVariableLeafSources[original.arm.slot];
    return holder.domain == OriginalPendingVariableLeafSource::Domain::QueueFuture &&
        holder.group == original.group && holder.cut == original.group->cut &&
        holder.leafIndex < pendingVariableFutureSources.size() &&
        &pendingVariableFutureSources[holder.leafIndex] == &original &&
        OriginalSourceSubmissionRegistry::SameToken(holder.arm, original.arm) &&
        holder.sourceIdentity == original.sourceIdentity && holder.programGeneration == original.programGeneration &&
        holder.parent == original.parent && holder.preparedStartFrame == original.preparedStartFrame &&
        holder.physicalRelease.slot == original.release.slot &&
        holder.physicalRelease.targetSequence == original.release.targetSequence &&
        originalSourceSubmissions.IsOriginalSourceLifetimePinFor(holder.source, original.arm) &&
        voices.IsOriginalSourceBodyLifetimePinFor(holder.body, original.arm, original.sourceIdentity);
}

bool Engine::MatchesPendingVariableGroupRetirementFutureCensus(
    const OriginalPendingVariableGroupHolder& group) const noexcept {
    if (group.engine != this || group.futureSourceCount > pendingVariableFutureSources.size() ||
        !MatchesPendingVariableQueueNativeOrigins(group)) return false;
    std::uint32_t count = 0;
    for (const auto& original : pendingVariableFutureSources) {
        if (original.group != &group) continue;
        if (++count > group.futureSourceCount || original.ordinal >= group.futureSourceCount ||
            !original.arm.Valid() || !original.service.Valid() || !original.partition.Valid() ||
            !original.queue.Valid() || !original.parentGroup.Valid() || original.memberIndex == UINT16_MAX ||
            original.sourceIdentity == 0 || original.programGeneration == 0 || original.parent == 0 ||
            original.epoch == 0 || (original.retained && !MatchesPendingVariableGroupFutureSource(original)) ||
            (!original.retained && !original.retirement.Valid()) ||
            (original.retirement.Valid() && !originalSourceSubmissions.MatchesPendingInstalledSourceRetirementReceipt(
                original.retirement, original.arm))) return false;
        for (const auto& other : pendingVariableFutureSources)
            if (&other != &original && other.group == &group &&
                (other.ordinal == original.ordinal || other.arm.slot == original.arm.slot ||
                 (other.parentGroup.decision.slot == original.parentGroup.decision.slot &&
                  other.parentGroup.decision.generation == original.parentGroup.decision.generation &&
                  other.memberIndex == original.memberIndex))) return false;
        for (std::uint32_t leaf = 0; leaf < group.leafCount; ++leaf)
            if (group.leafArms[leaf].slot == original.arm.slot) return false;
        bool nativeMember = false;
        for (const auto& origin : pendingVariableQueueNativeOrigins) {
            if (origin.group != &group || origin.role != OriginalPendingVariableQueueNativeOrigin::Role::Successor ||
                origin.service.token != original.service.token || origin.service.owner != original.service.owner ||
                origin.service.epoch != original.service.epoch ||
                origin.service.invocationGeneration != original.service.invocationGeneration ||
                origin.partition.slot != original.partition.slot || origin.partition.generation != original.partition.generation ||
                origin.queue.slot != original.queue.slot || origin.queue.generation != original.queue.generation ||
                origin.scope.input.decision.slot != original.parentGroup.decision.slot ||
                origin.scope.input.decision.generation != original.parentGroup.decision.generation ||
                original.memberIndex >= origin.scope.input.memberCount) continue;
            nativeMember |= OriginalSourceSubmissionRegistry::SameToken(
                origin.scope.input.members[original.memberIndex], original.arm);
        }
        if (!nativeMember) return false;
    }
    return count == group.futureSourceCount;
}

bool Engine::CanMovePendingVariableGroupSources(const OriginalPendingVariableGroupHolder& group) const noexcept {
    if (group.engine != this || group.leafCount > group.leafArms.size() ||
        group.futureSourceCount > pendingVariableFutureSources.size() ||
        !MatchesPendingVariableQueueNativeOrigins(group) ||
        !MatchesPendingVariableGroupFutureNodes(group, true)) return false;
    for (const auto& slot : group.nativeReplacementSlots) {
        if (slot.capacity > kMaxKnownScheduleLeaves ||
            (slot.borrower.Valid() ? !slot.side.Empty() :
                slot.side.size() != slot.capacity || slot.side.Shape() != 0)) return false;
        if (slot.borrower.Valid()) {
            if (!actionPlayScratch.IsConstructed(slot.borrower.slot)) return false;
            const auto& child = actionPlayScratch[slot.borrower.slot];
            const auto& side = slot.producerOrdinal == UINT32_MAX
                ? child.queueSuccessorVoiceStarts : child.voiceStarts;
            if (child.storage.generation != slot.borrower.generation || side.size() != slot.capacity ||
                !(slot.producerOrdinal == UINT32_MAX ? child.successorNativeBorrowed : child.currentNativeBorrowed))
                return false;
        }
    }
    for (const auto& slot : group.queueRoleReservations) {
        if (slot.state == QueueRoleReservationSlot::State::Available) {
            if (slot.borrower.Valid() || slot.directory.size() != slot.capacity) return false;
        } else if (slot.state == QueueRoleReservationSlot::State::Consumed) {
            if (slot.borrower.Valid() || !slot.directory.Empty()) return false;
        } else if (slot.state == QueueRoleReservationSlot::State::Borrowed) {
            if (!slot.borrower.Valid() || !actionPlayScratch.IsConstructed(slot.borrower.slot) ||
                !slot.directory.Empty()) return false;
            const auto& child = actionPlayScratch[slot.borrower.slot];
            if (child.storage.generation != slot.borrower.generation || !child.queueRolesBorrowed ||
                child.storage.frontierQueues.size() != slot.capacity ||
                child.frontierQueueCount > slot.capacity) return false;
        } else return false;
    }
    for (std::uint32_t index = 0; index < group.leafCount; ++index)
        if (group.leafRetained[index] && !MatchesPendingVariableGroupLeaf(group, index)) return false;
    std::uint32_t futures = 0;
    for (const auto& original : pendingVariableFutureSources) {
        if (original.group != &group) continue;
        if (++futures > group.futureSourceCount || original.ordinal >= group.futureSourceCount ||
            !original.service.Valid() || !original.partition.Valid() || !original.queue.Valid() ||
            !original.arm.Valid() || !original.parentGroup.Valid() || original.memberIndex == UINT16_MAX ||
            (original.retained && !MatchesPendingVariableGroupFutureSource(original))) return false;
        for (const auto& other : pendingVariableFutureSources)
            if (&original != &other && other.group == &group && other.ordinal == original.ordinal) return false;
    }
    if (futures != group.futureSourceCount) return false;
    for (const auto& holder : pendingVariableLeafSources)
        if (holder.group == &group && !MatchesPendingVariableSourceAssociation(holder)) return false;
    return true;
}

void Engine::RebindMovedPendingVariableGroupSources(OriginalPendingVariableGroupHolder& old,
    OriginalPendingVariableGroupHolder& moved) noexcept {
    const auto rebindHead = [&](auto& holder) noexcept {
        if (holder.reprepare_.cohortHead == &old) holder.reprepare_.cohortHead = &moved;
    };
    rebindHead(moved);
    for (auto& holder : preparedPendingVariableGroups) rebindHead(holder);
    for (auto& holder : acceptedPendingVariableGroups) rebindHead(holder);
    for (std::uint32_t index = 0; index < moved.leafCount; ++index)
        if (moved.leafRetained[index]) pendingVariableLeafSources[moved.leafArms[index].slot].group = &moved;
    for (auto& original : pendingVariableFutureSources) {
        if (original.group != &old) continue;
        original.group = &moved;
        // A returned episode may share its old slot with a different Arm generation.
        if (original.retained) pendingVariableLeafSources[original.arm.slot].group = &moved;
    }
    for (auto& original : pendingVariableQueueNativeOrigins)
        if (original.group == &old) original.group = &moved;
    for (auto& original : pendingVariableFutureNodes)
        if (original.group == &old) original.group = &moved;
}

void Engine::ReturnPendingVariableLeafSource(OriginalPendingVariableLeafSource& holder) noexcept {
    const bool retained = !holder.Empty();
    if (holder.group != nullptr) {
        assert(MatchesPendingVariableSourceAssociation(holder));
        if (holder.domain == OriginalPendingVariableLeafSource::Domain::Current)
            holder.group->leafRetained[holder.leafIndex] = false;
        else pendingVariableFutureSources[holder.leafIndex].retained = false;
    }
    // Physical release is observed separately. These loans only retain storage.
    holder.body.Release();
    holder.source.Release();
    holder = {};
    if (retained) {
        assert(pendingVariableLeafSourceCount != 0);
        --pendingVariableLeafSourceCount;
    }
}

void Engine::ServicePendingVariableLeafSources() noexcept {
    if (pendingVariableLeafSourceCount == 0) return;
    for (auto& holder : pendingVariableLeafSources)
        if (!holder.Empty()) (void)ReturnPendingVariableLeafSourceAfterPhysicalRelease(holder.arm);
}

bool Engine::ReturnPendingVariableLeafSourceAfterPhysicalRelease(TimelineArmToken arm) noexcept {
    if (!arm.Valid() || arm.slot >= pendingVariableLeafSources.size()) return true;
    auto& holder = pendingVariableLeafSources[arm.slot];
    if (holder.Empty() || !OriginalSourceSubmissionRegistry::SameToken(holder.arm, arm)) return true;
    if (!voices.ReleaseObserved(holder.physicalRelease) ||
        !MatchesPendingVariableSourceAssociation(holder))
        return false;
    if (holder.group == nullptr &&
        !originalSourceSubmissions.CanReturnUnpublishedOriginalSourcePairStorage(holder.source, holder.body) &&
        !originalSourceSubmissions.CanReturnPublishedOriginalSourcePairStorage(
            holder.source, holder.body, holder.physicalRelease))
        return false;
    ReturnPendingVariableLeafSource(holder);
    return true;
}

bool Engine::ReturnPendingVariableGroupLeafSources(OriginalPendingVariableGroupHolder& group) noexcept {
    if (group.engine != this || group.leafCount > group.leafArms.size() ||
        !MatchesPendingVariableQueueNativeOrigins(group)) return false;
    std::uint32_t futures = 0;
    for (const auto& original : pendingVariableFutureSources) {
        if (original.group != &group) continue;
        if (++futures > group.futureSourceCount || original.ordinal >= group.futureSourceCount ||
            (original.retained && !MatchesPendingVariableGroupFutureSource(original))) return false;
    }
    if (futures != group.futureSourceCount) return false;
    for (std::uint32_t index = 0; index < group.leafCount; ++index)
        if (group.leafRetained[index] && !MatchesPendingVariableGroupLeaf(group, index)) return false;
    for (std::uint32_t index = 0; index < group.leafCount; ++index)
        if (group.leafRetained[index]) ReturnPendingVariableLeafSource(pendingVariableLeafSources[group.leafArms[index].slot]);
    for (auto& original : pendingVariableFutureSources) {
        if (original.group != &group) continue;
        if (original.retained) ReturnPendingVariableLeafSource(pendingVariableLeafSources[original.arm.slot]);
        original.retirement.Release();
        original = {};
    }
    group.futureSourceCount = 0;
    for (auto& receipt : group.leafRetirementReceipts) receipt.Release();
    group.leafRetirement = OriginalPendingVariableGroupHolder::LeafRetirement::None;
    std::vector<TimelineArmToken>().swap(group.leafArms);
    std::vector<std::uint8_t>().swap(group.leafRetained);
    decltype(group.leafRetirementReceipts)().swap(group.leafRetirementReceipts);
    group.leafCount = 0;
    return true;
}

auto Engine::RequestPendingVariableGroupLeafRetirement(
    EngineActionPlayScratch& scratch, const EngineImmediateEntryAttempt& attempt,
    const PrivateImmediateLanePlacementProof& placement) noexcept -> PendingVariableGroupLeafRetirementResult {
    using Result = PendingVariableGroupLeafRetirementResult;
    using Phase = OriginalPendingVariableGroupHolder::LeafRetirement;
    auto* group = OriginalPendingVariableGroupForPlacement(scratch, attempt, placement);
    if (group == nullptr ||
        group->leafCount > group->leafArms.size() || group->leafCount != scratch.voiceStartCount ||
        group->leafCount != scratch.row->scheduleLeafCount ||
        !MatchesPendingVariableGroupRetirementFutureCensus(*group)) return Result::Refused;
    if (group->leafRetirement == Phase::Failed) return Result::Refused;
    if (group->leafRetirement != Phase::None && group->reprepare_.reserveForReplacement) {
        bool waiting = false;
        if (!EnsurePendingVariableNativeBacking(scratch, attempt, &waiting)) return Result::Refused;
    }
    if (group->leafRetirement == Phase::None) {
        if (!variables.CanReleaseReadCut(group->cut) &&
            !variables.OriginalPendingVariableGroupUsesMatch(*this, scratch, attempt, placement))
            return Result::Refused;
        const auto pendingSource = [&](const OriginalPendingVariableLeafSource& holder) noexcept {
            const auto* arm = timelineArms.Resolve(holder.arm);
            const auto state = arm == nullptr ? ArmState::Free : arm->state.load(std::memory_order_acquire);
            return arm != nullptr && arm->pendingImmediateStart && !arm->startBound &&
                arm->startFrame == 0 && arm->armDeadline == 0 && arm->programGeneration == holder.programGeneration &&
                (state == ArmState::Armed || state == ArmState::CancelRequested) &&
                arm->startedBlockSequence.load(std::memory_order_acquire) == 0 &&
                arm->logicalCompletionSequence.load(std::memory_order_acquire) == 0 &&
                arm->frontierReaderPins.load(std::memory_order_acquire) == 0 &&
                arm->frontierLastReadSequence.load(std::memory_order_acquire) == 0 &&
                !arm->frontierOperation.Valid() && arm->frontierAdmission == nullptr &&
                arm->frontierAdmissionLease == nullptr &&
                arm->frontierActiveLease.load(std::memory_order_acquire) == nullptr &&
                arm->authoredControl.operation == nullptr &&
                arm->authoredControl.stage == TimelineArmTable::AuthoredControlStage::None &&
                !arm->finalSourcePublicationIssued && !arm->finalSourcePublicationConsumed &&
                originalSourceSubmissions.IsOriginalInstalledSourceCurrent(holder.source, holder.sourceIdentity) &&
                voices.IsOriginalSourceBodyCurrent(holder.body);
        };
        // Authenticate current and future Sources before requesting the first retirement.
        for (std::uint32_t index = 0; index < group->leafCount; ++index) {
            if (group->leafRetirementReceipts[index].Valid() || !MatchesPendingVariableGroupLeaf(*group, index))
                return Result::Refused;
            const auto& holder = pendingVariableLeafSources[group->leafArms[index].slot];
            if (!pendingSource(holder)) return Result::Refused;
        }
        for (const auto& original : pendingVariableFutureSources) {
            if (original.group != group) continue;
            if (original.retirement.Valid() || !MatchesPendingVariableGroupFutureSource(original)) return Result::Refused;
            const auto& holder = pendingVariableLeafSources[original.arm.slot];
            const auto* arm = timelineArms.Resolve(original.arm);
            const auto* owner = ResolvePlayableService(original.service);
            const auto* baseline = ResolveOriginalPlayableBaseline(this, playableInstances, original.programGeneration);
            const auto leaf = playableInstances.Classify(original.programGeneration);
            if (owner == nullptr || owner->partition.slot != original.partition.slot ||
                owner->partition.generation != original.partition.generation ||
                !playablePartitions.Owns(original.partition, owner->identity) ||
                owner->queueInstance.slot != original.queue.slot || owner->queueInstance.generation != original.queue.generation ||
                owner->invocation != scratch.row->invocation || owner->invocationGeneration != scratch.row->invocationGeneration ||
                owner->PendingImmediateCohortRoot() != attempt.root || baseline == nullptr ||
                !playableInstances.IsOriginalLifetimeCurrent(*baseline) || baseline->OriginalParent() != original.parent ||
                baseline->OriginalScheduleEpoch() != original.epoch || !leaf.live || leaf.kind != PlayableKind::Sound ||
                leaf.parent != original.parent || leaf.scheduleEpoch != original.epoch ||
                !pendingSource(holder) || arm->parentGroup.decision.slot != original.parentGroup.decision.slot ||
                arm->parentGroup.decision.generation != original.parentGroup.decision.generation ||
                arm->memberIndex != original.memberIndex) return Result::Refused;
        }
        if (group->reprepare_.reserveForReplacement) {
            bool waiting = false;
            if (!EnsurePendingVariableNativeBacking(scratch, attempt, &waiting))
                return waiting ? Result::Waiting : Result::Refused;
        }
        group->leafRetirement = Phase::Requesting;
    }
    bool settled = true;
    for (std::uint32_t index = 0; index < group->leafCount; ++index) {
        auto& receipt = group->leafRetirementReceipts[index];
        if (!receipt.Valid()) {
            if (!MatchesPendingVariableGroupLeaf(*group, index)) {
                group->leafRetirement = Phase::Failed;
                return Result::Refused;
            }
            auto& holder = pendingVariableLeafSources[group->leafArms[index].slot];
            const auto requested = originalSourceSubmissions.RequestPendingInstalledSourceRetirementWithReceipt(
                holder.source, holder.body, &receipt);
            if (requested == OriginalSourceSubmissionRegistry::InstalledSourceRetirementRequest::Deferred) {
                settled = false;
                continue;
            }
            if (requested != OriginalSourceSubmissionRegistry::InstalledSourceRetirementRequest::Requested) {
                group->leafRetirement = Phase::Failed;
                return Result::Refused;
            }
        }
        if (!originalSourceSubmissions.PendingInstalledSourceRetirementSettled(receipt, group->leafArms[index]))
            settled = false;
    }
    for (auto& original : pendingVariableFutureSources) {
        if (original.group != group) continue;
        if (!original.retirement.Valid()) {
            if (!MatchesPendingVariableGroupFutureSource(original)) {
                group->leafRetirement = Phase::Failed;
                return Result::Refused;
            }
            auto& holder = pendingVariableLeafSources[original.arm.slot];
            const auto requested = originalSourceSubmissions.RequestPendingInstalledSourceRetirementWithReceipt(
                holder.source, holder.body, &original.retirement);
            if (requested == OriginalSourceSubmissionRegistry::InstalledSourceRetirementRequest::Deferred) {
                settled = false;
                continue;
            }
            if (requested != OriginalSourceSubmissionRegistry::InstalledSourceRetirementRequest::Requested) {
                group->leafRetirement = Phase::Failed;
                return Result::Refused;
            }
        }
        if (!originalSourceSubmissions.PendingInstalledSourceRetirementSettled(original.retirement, original.arm))
            settled = false;
    }
    if (!settled || !variables.CanReleaseReadCut(group->cut)) return Result::Waiting;
    group->leafRetirement = Phase::Settled;
    return Result::Settled;
}

bool Engine::PendingVariableGroupSourcesSettled(const OriginalPendingVariableGroupHolder& group) const noexcept {
    if (group.engine != this || group.leafRetirement != OriginalPendingVariableGroupHolder::LeafRetirement::Settled ||
        group.leafCount > group.leafArms.size() ||
        !MatchesPendingVariableGroupRetirementFutureCensus(group)) return false;
    for (std::uint32_t index = 0; index < group.leafCount; ++index) {
        if (!originalSourceSubmissions.PendingInstalledSourceRetirementSettled(
                group.leafRetirementReceipts[index], group.leafArms[index])) return false;
        for (std::uint32_t prior = 0; prior < index; ++prior)
            if (group.leafArms[prior].slot == group.leafArms[index].slot) return false;
    }
    for (const auto& original : pendingVariableFutureSources)
        if (original.group == &group && !originalSourceSubmissions.PendingInstalledSourceRetirementSettled(
                original.retirement, original.arm)) return false;
    return true;
}

bool Engine::PendingVariableGroupHasRetiredArm(const OriginalPendingVariableGroupHolder& group,
    TimelineArmToken arm) const noexcept {
    for (std::uint32_t index = 0; index < group.leafCount; ++index)
        if (OriginalSourceSubmissionRegistry::SameToken(group.leafArms[index], arm))
            return originalSourceSubmissions.PendingInstalledSourceRetirementSettled(group.leafRetirementReceipts[index], arm);
    for (const auto& source : pendingVariableFutureSources)
        if (source.group == &group && OriginalSourceSubmissionRegistry::SameToken(source.arm, arm))
            return originalSourceSubmissions.PendingInstalledSourceRetirementSettled(source.retirement, arm);
    return false;
}

bool Engine::ReturnPendingVariableGroupRetiredLeafStorage(OriginalPendingVariableGroupHolder& originalGroup) noexcept {
    auto* group = &originalGroup;
    if (!PendingVariableGroupSourcesSettled(*group)) return false;
    for (std::uint32_t index = 0; index < group->leafCount; ++index)
        if (!originalSourceSubmissions.PendingInstalledSourceRetirementSettled(
                group->leafRetirementReceipts[index], group->leafArms[index]) ||
            (group->leafRetained[index] && !MatchesPendingVariableGroupLeaf(*group, index))) return false;
    for (const auto& original : pendingVariableFutureSources)
        if (original.group == group && !originalSourceSubmissions.PendingInstalledSourceRetirementSettled(
                original.retirement, original.arm)) return false;
    for (std::uint32_t index = 0; index < group->leafCount; ++index) {
        if (!originalSourceSubmissions.ReturnPendingInstalledSourceRetirementStorage(
                group->leafRetirementReceipts[index], group->leafArms[index])) return false;
        if (group->leafRetained[index])
            ReturnPendingVariableLeafSource(pendingVariableLeafSources[group->leafArms[index].slot]);
    }
    for (auto& original : pendingVariableFutureSources) {
        if (original.group != group) continue;
        if (!originalSourceSubmissions.ReturnPendingInstalledSourceRetirementStorage(original.retirement, original.arm))
            return false;
        if (original.retained) ReturnPendingVariableLeafSource(pendingVariableLeafSources[original.arm.slot]);
    }
    return true;
}

bool Engine::PendingVariableRetiredSourceMatches(const EnginePreparedTimelineVoiceStart& start,
    bool requireTerminalReturn) const noexcept {
    if (!start.arm.Valid() || start.renderHandle != OriginalSourceSubmissionRegistry::RenderOf(start.arm) ||
        start.commandCount == 0 || start.commands[0].opcode != kOpcodePlay ||
        start.commands[0].payload.play.handle != start.renderHandle) return false;
    const auto matches = [&](const auto& receipt) noexcept {
        return originalSourceSubmissions.MatchesPendingInstalledSourceRetirementIdentity(receipt, start.arm,
            start.commands[0].payload.play.sourceIdentity, start.releaseObserver, start.sourceTerminal) &&
            (!requireTerminalReturn || originalSourceSubmissions.PendingInstalledSourceTerminalReturned(receipt, start.arm));
    };
    for (const auto& group : acceptedPendingVariableGroups) {
        if (group.engine != this || !group.accepted || !group.producer.Valid() ||
            group.leafCount > group.leafArms.size() ||
            group.leafRetirement != OriginalPendingVariableGroupHolder::LeafRetirement::Settled) continue;
        for (std::uint32_t index = 0; index < group.leafCount; ++index)
            if (OriginalSourceSubmissionRegistry::SameToken(group.leafArms[index], start.arm))
                return matches(group.leafRetirementReceipts[index]);
        for (const auto& source : pendingVariableFutureSources)
            if (source.group == &group && OriginalSourceSubmissionRegistry::SameToken(source.arm, start.arm))
                return matches(source.retirement);
    }
    return false;
}

void Engine::ObservePendingVariableSourceTerminalReturn(SourceTerminalToken token,
    const SourceTerminalRecord& source) noexcept {
    for (auto& group : acceptedPendingVariableGroups) {
        if (group.engine != this || group.leafCount > group.leafArms.size()) continue;
        for (std::uint32_t index = 0; index < group.leafCount; ++index)
            originalSourceSubmissions.ObservePendingInstalledSourceTerminalReturn(
                group.leafRetirementReceipts[index], group.leafArms[index], token, source);
    }
    for (auto& future : pendingVariableFutureSources)
        if (future.group != nullptr)
            originalSourceSubmissions.ObservePendingInstalledSourceTerminalReturn(future.retirement, future.arm, token, source);
}

bool Engine::BindPendingVariableGroupInitialLeafSources(EngineActionPlayScratch& scratch,
    const PlayableInstanceTable::PreparedParentLinksProof& links) noexcept {
    auto* group = PreparedPendingVariableGroupFor(scratch.storage);
    if (group == nullptr || group->engine != this || !group->cut.Valid() ||
        !group->producer.Valid() || group->accepted || group->leafCount != 0 ||
        scratch.row == nullptr || scratch.voiceStartCount != scratch.row->scheduleLeafCount ||
        scratch.voiceStartCount != scratch.frontierCurrentVoiceOwnerCount ||
        scratch.voiceStartCount > group->leafArms.size()) return false;
    const auto rootHandle = group->root.OriginalHandle();
    // Authenticate the complete current-leaf census before attaching any loan.
    for (std::uint32_t index = 0; index < scratch.voiceStartCount; ++index) {
        const auto& start = scratch.voiceStarts[index];
        const auto& owner = scratch.voiceStarts.Owners()[index];
        if (!start.prepared || owner.token != &start || owner.engine != this ||
            !start.armPreparation.pendingImmediateStart || !start.armPreparation.parentGroup.Valid() ||
            start.arm.slot >= pendingVariableLeafSources.size() || start.commandCount == 0 ||
            start.commandCount > start.commands.size()) return false;
        const auto& holder = pendingVariableLeafSources[start.arm.slot];
        if (holder.group != nullptr || holder.cut.Valid() ||
            !OriginalSourceSubmissionRegistry::SameToken(holder.arm, start.arm) ||
            holder.programGeneration != start.armPreparation.programGeneration ||
            holder.parent != start.ledgerPreparation.parent.internalToken ||
            holder.physicalRelease.slot != start.releaseObserver.slot ||
            holder.physicalRelease.targetSequence != start.releaseObserver.targetSequence ||
            holder.physicalRelease.slot != start.voicePreparation.originalRelease.slot ||
            holder.physicalRelease.targetSequence != start.voicePreparation.originalRelease.targetSequence ||
            holder.preparedStartFrame < scratch.row->startFrame ||
            !playableInstances.MatchesPreparedOriginalAncestry(links, holder.programGeneration, rootHandle) ||
            !playableInstances.MatchesPreparedOriginalAncestry(links, holder.parent, rootHandle) ||
            !originalSourceSubmissions.MatchesPreparedInitialGroupSourcePair(holder.source, holder.body,
                owner.armCommitProof, owner.voiceCommitProof, start.voicePreparation,
                preparedVoiceCommandBatchProof, start.arm, holder.sourceIdentity)) return false;
        if (start.initialVariableReadUse.Valid()) {
            const auto nativeUse = voices.TimelineVariableSourceRead(start.arm.renderSlot, start.arm.renderGeneration);
            if (nativeUse.slot != start.initialVariableReadUse.slot ||
                nativeUse.generation != start.initialVariableReadUse.generation ||
                !variables.MatchesPreparedTimelineReadUse(start.initialVariableReadUse, group->cut,
                    start.renderHandle, owner.armCommitProof, originalSourceSubmissions,
                    holder.preparedStartFrame - scratch.row->startFrame)) return false;
        }
        for (std::uint32_t prior = 0; prior < index; ++prior) {
            const auto& previous = scratch.voiceStarts[prior];
            if (previous.arm.slot == start.arm.slot || previous.renderHandle == start.renderHandle ||
                (previous.armPreparation.parentGroup.decision.slot == start.armPreparation.parentGroup.decision.slot &&
                 previous.armPreparation.parentGroup.decision.generation == start.armPreparation.parentGroup.decision.generation &&
                 previous.armPreparation.memberIndex == start.armPreparation.memberIndex)) return false;
        }
    }
    group->leafCount = scratch.voiceStartCount;
    for (std::uint32_t index = 0; index < group->leafCount; ++index) {
        const auto arm = scratch.voiceStarts[index].arm;
        auto& holder = pendingVariableLeafSources[arm.slot];
        group->leafArms[index] = arm;
        group->leafRetained[index] = true;
        holder.group = group;
        holder.cut = group->cut;
        holder.leafIndex = index;
        holder.domain = OriginalPendingVariableLeafSource::Domain::Current;
    }
    return true;
}

bool Engine::PreparePendingVariableGroupRetentions(EngineActionPlayScratch& scratch,
    const PlayableInstanceTable::PreparedParentLinksProof& links,
    OriginalPendingVariableGroupHolder* prepared) noexcept {
    auto* holder = PreparedPendingVariableGroupFor(scratch.storage);
    if (prepared == nullptr || !prepared->Empty() || holder == nullptr || !holder->Empty() ||
        scratch.row == nullptr || !scratch.row->InvocationValid() ||
        scratch.storage.phase != EngineFrontierAttemptPhase::Preparing) return false;
    auto& row = *scratch.row;
    if (!acceptedPendingVariableGroups.ConstructThrough(row.identity.slot + 1u) ||
        !acceptedPendingVariableGroups[row.identity.slot].Empty()) return false;
    if (scratch.variableControlNestedVariableControlCount > scratch.variableControlNestedServices.size()) return false;
    std::uint32_t nestedSideCount = 0;
    for (std::uint32_t index = 0; index < scratch.variableControlNestedVariableControlCount; ++index) {
        const auto* nested = ResolvePlayableService(scratch.variableControlNestedServices[index]);
        if (nested == nullptr || &nested->Invocation() != &row.Invocation() ||
            !playableInstances.MatchesPreparedOriginalAncestry(links, nested->ownerInstance, row.ownerInstance))
            return false;
        nestedSideCount += static_cast<std::uint32_t>(nested->variableControlDiscreteDecision.Valid()) +
            static_cast<std::uint32_t>(nested->variableControlContinuousDecision.Valid());
    }
    if (nestedSideCount > EngineActionPlayScratch::kPendingVariableReplacementControlCapacity - 2u) return false;
    if (scratch.voiceStartCount > kMaxKnownScheduleLeaves) return false;
    std::vector<OriginalPendingVariableGroupHolder::NestedInitialSide> nestedSides;
    try {
        const auto allocateColumn = [&](auto& column, std::size_t count) {
            if (count == 0) return true;
            if (!AllowNativeBackingAllocation()) return false;
            column.resize(count);
            return true;
        };
        if (!allocateColumn(nestedSides, nestedSideCount) ||
            !allocateColumn(prepared->leafArms, scratch.voiceStartCount) ||
            !allocateColumn(prepared->leafRetained, scratch.voiceStartCount) ||
            !allocateColumn(prepared->leafRetirementReceipts, scratch.voiceStartCount) ||
            !allocateColumn(prepared->reprepare_.members, scratch.voiceStartCount) ||
            !allocateColumn(prepared->reprepare_.decisions, 2u + nestedSideCount) ||
            !allocateColumn(prepared->reprepare_.armGroups, 2u + nestedSideCount) ||
            !allocateColumn(prepared->reprepare_.armGroupsReturned, 2u + nestedSideCount) ||
            !allocateColumn(prepared->reprepare_.nativeGroups, 3u + nestedSideCount) ||
            !allocateColumn(prepared->reprepare_.children, row.variableControlChildCount) ||
            !allocateColumn(prepared->reprepare_.childEpochs, row.variableControlChildCount) ||
            !allocateColumn(prepared->reprepare_.childrenReturned, row.variableControlChildCount)) return false;
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return false;
    } catch (const std::length_error&) {
        return false;
    }
    const auto rootHandle = row.Invocation().variableControlOuterRootInstance != 0
        ? row.Invocation().variableControlOuterRootInstance : row.rootInstance;
    auto* originalRoot = ResolveOriginalPlayableBaseline(this, playableInstances, rootHandle);
    if (originalRoot == nullptr ||
        !playableInstances.MatchesPreparedOriginalAncestry(links, row.ownerInstance, rootHandle) ||
        row.identity.slot >= originalPlayableServiceLifetimeHolders.size()) return false;
    if (!originalRoot->Borrow(&prepared->root) ||
        !originalPlayableServiceLifetimeHolders[row.identity.slot].Borrow(&prepared->service) ||
        !BorrowOriginalPendingVariableProducer(scratch.storage.originalPendingVariableProducer,
            scratch.storage, row, &prepared->producer)) return false;
    if ((row.variableControlDiscreteBank.Valid() &&
            !variableControlInstances.IssueOriginalInitialSideReceipt(scratch.variableControlInstance,
                VariableControlSide::Discrete, &prepared->initialSides[0])) ||
        (row.variableControlContinuousBank.Valid() &&
            !variableControlInstances.IssueOriginalInitialSideReceipt(scratch.variableControlInstance,
                VariableControlSide::Continuous, &prepared->initialSides[1]))) return false;
    for (std::uint32_t side = 0; side < 2; ++side) {
        const auto token = side == 0 ? row.variableControlDiscreteDecision : row.variableControlContinuousDecision;
        if (!token.Valid()) {
            const auto bank = side == 0 ? row.variableControlDiscreteBank : row.variableControlContinuousBank;
            if (!bank.Valid()) continue;
            if (!variableControlInstances.MatchesOriginalInitialSideReceipt(prepared->initialSides[side],
                    row.variableControlInstance, side == 0 ? VariableControlSide::Discrete : VariableControlSide::Continuous,
                    token, bank) || scratch.continuationTransportEpoch != timelinePool.Epoch()) return false;
            auto& input = prepared->initialDecisionInputs[side];
            input.world = row.Invocation().worldGeneration;
            input.transport = scratch.continuationTransportEpoch;
            input.expectedContinuationGeneration = scratch.instance.ScheduleEpoch();
            input.sliceCount = 1;
            continue;
        }
        const auto& reservation = side == 0 ? scratch.variableControlDiscreteDecision : scratch.variableControlContinuousDecision;
        const auto* baseline = OriginalSingleDecisionPreparation(reservation);
        if (baseline == nullptr || reservation.Token().slot != token.slot ||
            reservation.Token().generation != token.generation) return false;
        prepared->initialDecisionInputs[side] = reservation.OriginalRequest();
    }
    for (std::uint32_t index = 0; index < scratch.variableControlNestedVariableControlCount; ++index) {
        auto* nested = ResolvePlayableService(scratch.variableControlNestedServices[index]);
        if (nested == nullptr || &nested->Invocation() != &row.Invocation() ||
            !playableInstances.MatchesPreparedOriginalAncestry(links, nested->ownerInstance, row.ownerInstance))
            return false;
        for (std::uint32_t side = 0; side < 2; ++side) {
            const auto decision = side == 0 ? nested->variableControlDiscreteDecision : nested->variableControlContinuousDecision;
            const auto bank = side == 0 ? nested->variableControlDiscreteBank : nested->variableControlContinuousBank;
            if (!decision.Valid()) continue;
            if (!bank.Valid() || prepared->nestedInitialSideCount == nestedSides.size()) return false;
            const auto& reservation = scratch.variableControlNestedDecisionContinuous[index] == (side == 1u)
                ? scratch.variableControlNestedDecisions[index] : scratch.storage.nestedContinuousDecisions[index];
            auto& captured = nestedSides[prepared->nestedInitialSideCount++];
            captured.service = scratch.variableControlNestedServices[index];
            captured.instance = nested->variableControlInstance;
            captured.side = side == 0 ? VariableControlSide::Discrete : VariableControlSide::Continuous;
            captured.decision = decision;
            captured.input = reservation.OriginalRequest();
            captured.bank = bank;
            captured.armGroup = side == 0 ? nested->variableControlDiscreteArmGroup : nested->variableControlContinuousArmGroup;
            captured.group = side == 0 ? nested->InitialLaneDiscreteGroup() : nested->InitialLaneContinuousGroup();
            captured.memberCount = side == 0 ? nested->variableControlInitialDiscreteMemberCount
                : nested->variableControlInitialContinuousMemberCount;
            if (reservation.Token().slot != decision.slot || reservation.Token().generation != decision.generation ||
                OriginalSingleDecisionPreparation(reservation) == nullptr ||
                !variableControlInstances.IssueOriginalInitialSideReceipt(scratch.variableControlNestedVariableControls[index],
                    captured.side, &captured.original)) return false;
        }
    }
    prepared->nestedInitialSides = std::move(nestedSides);
    prepared->engine = this;
    prepared->reference = prepared->service.FactoryReference();
    return CapturePendingVariableGroupTopology(scratch, links, *prepared);
}

bool Engine::AcceptPendingVariableGroup(EngineActionPlayScratch& scratch) noexcept {
    auto* prepared = PreparedPendingVariableGroupFor(scratch.storage);
    if (prepared == nullptr) return false;
    if (prepared->Empty()) return true;
    if (scratch.row == nullptr || prepared->engine != this || !prepared->cut.Valid() ||
        !prepared->producer.Valid() || !prepared->service.Valid() ||
        !prepared->root.Valid() || scratch.row->actionPrepared ||
        prepared->reference.token != scratch.row->identity ||
        prepared->reference.owner != scratch.row->ownerInstance ||
        prepared->reference.epoch != scratch.row->ownerEpoch ||
        prepared->reference.invocationGeneration != scratch.row->invocationGeneration ||
        (scratch.row->identity.slot >= acceptedPendingVariableGroups.size())) return false;
    auto& accepted = acceptedPendingVariableGroups[scratch.row->identity.slot];
    if (!accepted.Empty() || prepared->initialSelectionBatch.ReplacementPending() ||
        !CanMovePendingVariableGroupSources(*prepared)) return false;
    if (!scratch.storage.initialSelectionBatch.Empty() &&
        (!scratch.storage.initialSelectionBatch.MatchesOwner(&selectionMemory, scratch.storage.initialSelection.identity) ||
         !scratch.storage.initialSelectionBatch.Accepted() ||
         !prepared->initialSelectionBatch.Empty())) return false;
    for (std::uint32_t index = 0; index < prepared->leafCount; ++index)
        if (!prepared->leafRetained[index] || !MatchesPendingVariableGroupLeaf(*prepared, index)) return false;
    std::uint32_t futures = 0;
    for (const auto& original : pendingVariableFutureSources) {
        if (original.group != prepared) continue;
        if (++futures > prepared->futureSourceCount || !MatchesPendingVariableGroupFutureSource(original)) return false;
    }
    if (futures != prepared->futureSourceCount) return false;
    if (!scratch.storage.initialSelectionBatch.MoveTo(prepared->initialSelectionBatch)) return false;
    const bool moved = prepared->MoveTo(accepted);
    assert(moved);
    if (!moved) return false;
    accepted.accepted = true;
    return true;
}

void Engine::ServicePublishedPendingVariableGroups() noexcept {
    for (auto& storage : actionPlayStorage) {
        if (storage.phase == EngineFrontierAttemptPhase::PublishedGroupReclaim &&
            ClosePendingVariableGroupsForAttempt(storage))
            storage.phase = EngineFrontierAttemptPhase::Free;
    }
}

bool Engine::ClosePendingVariableGroupsForAttempt(EngineActionPlayStorage& storage) noexcept {
    auto* ordinary = PendingOrdinarySelectionFor(storage);
    if (ordinary == nullptr || !ClosePendingOrdinarySelection(*ordinary)) return false;
    auto* prepared = PreparedPendingVariableGroupFor(storage);
    if (prepared == nullptr || !prepared->Close(*this)) return false;
    for (auto& accepted : acceptedPendingVariableGroups)
        if (accepted.engine == this && accepted.producer.original_ == &storage.originalPendingVariableProducer &&
            !accepted.Close(*this)) return false;
    return storage.initialSelectionBatch.Cancel() && storage.originalPendingVariableProducer.ReclaimReady();
}

bool Engine::ClosePendingVariableGroupForService(const EnginePlayableServiceRow& row) noexcept {
    for (auto& ordinary : pendingOrdinarySelections) {
        if (ordinary.reference.token != row.identity) continue;
        if (ordinary.storage == nullptr || !MatchesPendingOrdinarySelection(ordinary, *ordinary.storage, row) ||
            !ClosePendingOrdinarySelection(ordinary)) return false;
    }
    if (row.identity.slot >= playableServices.size()) return false;
    if ((row.identity.slot >= acceptedPendingVariableGroups.size())) return true;
    auto& holder = acceptedPendingVariableGroups[row.identity.slot];
    if (holder.Empty()) return true;
    return holder.reference.token == row.identity && holder.reference.owner == row.ownerInstance &&
        holder.reference.epoch == row.ownerEpoch &&
        holder.reference.invocationGeneration == row.invocationGeneration && holder.Close(*this);
}

bool Engine::CancelInitialSelectionBatchesForEmitter(VnEmitterHandle emitter) noexcept {
    const auto slot = static_cast<std::uint32_t>(emitter);
    const auto generation = static_cast<std::uint32_t>(emitter >> 32);
    const auto cancel = [&](EnginePendingSelectionBatch& batch) noexcept {
        return !batch.MatchesEmitter(slot, generation) || batch.Cancel();
    };
    for (auto& storage : actionPlayStorage)
        if (!cancel(storage.initialSelectionBatch)) return false;
    for (auto& group : preparedPendingVariableGroups)
        if (!cancel(group.initialSelectionBatch)) return false;
    for (auto& group : acceptedPendingVariableGroups)
        if (!cancel(group.initialSelectionBatch)) return false;
    return true;
}

auto Engine::OriginalPendingVariableGroupForPreparing(
    EngineActionPlayScratch& scratch, const EngineImmediateEntryAttempt& attempt,
    bool publicationPreflight, bool retirementAbort) noexcept -> OriginalPendingVariableGroupHolder* {
    const bool capturedCohort = MatchesRegisteredPendingVariableCohortReprepare(scratch, attempt);
    if (!OwnsImmediateEntryAttemptStorage(attempt) || !attempt.active || attempt.generation == 0 ||
        (attempt.privateVcProducerCount != 0
            ? !(capturedCohort ||
                IsRegisteredPrivateVcProducerFor(scratch, attempt, !publicationPreflight))
            : !actionPlayScratch.IsConstructed(attempt.producerSlot) ||
              &actionPlayScratch[attempt.producerSlot] != &scratch ||
              scratch.storage.generation != attempt.producerGeneration) ||
        scratch.storage.phase != EngineFrontierAttemptPhase::PrivateCommitted ||
        !scratch.variableControlCommitted || scratch.row == nullptr ||
        attempt.gate.Observe(attempt.generation) != ImmediateEntryAttemptState::Preparing ||
        (attempt.producerAbortPending && !capturedCohort && !retirementAbort) ||
        (attempt.producerAbortFullyPrivate && !publicationPreflight && !retirementAbort) ||
        attempt.producerAbortPartialArmPublished)
        return nullptr;
    const auto& row = *scratch.row;
    if (!MatchesOriginalPlayableServiceStorage(row) || !row.InvocationValid() ||
        (attempt.privateVcProducerCount == 0 &&
            (row.identity != attempt.initialService || row.invocationGeneration != attempt.initialInvocationGeneration)) ||
        row.Invocation().actionFiring != attempt.root || row.PendingImmediateCohortRoot() != attempt.root ||
        (row.phase != EnginePlayableStartPhase::PendingImmediateEntry &&
         !(retirementAbort && row.phase == EnginePlayableStartPhase::Cancelling)) ||
        (!row.pendingImmediateEntry && !retirementAbort) ||
        row.actionPrepared || row.partitionRetiring || (row.pendingCancellationIntent && !capturedCohort && !retirementAbort) ||
        row.controlLifecycle != PlayableControlLifecycle::Preparing ||
        row.pendingImmediateTimeDomain != ImmediateLaneTimeDomain::RelativeToAnchor ||
        (row.Invocation().actionTerminalReason != ActionTerminalReason::None && !retirementAbort) ||
        (row.identity.slot >= acceptedPendingVariableGroups.size())) return nullptr;
    auto& group = acceptedPendingVariableGroups[row.identity.slot];
    const auto& original = scratch.storage.originalPendingVariableProducer;
    const auto service = group.service.FactoryReference();
    const auto root = row.Invocation().variableControlOuterRootInstance != 0
        ? row.Invocation().variableControlOuterRootInstance : row.rootInstance;
    if (group.engine != this || !group.accepted || !group.cut.Valid() || !group.producer.Valid() ||
        group.producer.original_ != &original || group.producer.marker_ != original.marker_ ||
        original.engine_ != this || original.storage_ != &scratch.storage ||
        original.storageGeneration_ != scratch.storage.generation || original.service_ != &row ||
        original.invocation_ != row.invocation || original.reference_.token != row.identity ||
        original.reference_.owner != row.ownerInstance || original.reference_.epoch != row.ownerEpoch ||
        original.reference_.invocationGeneration != row.invocationGeneration ||
        group.reference.token != row.identity || group.reference.owner != row.ownerInstance ||
        group.reference.epoch != row.ownerEpoch ||
        group.reference.invocationGeneration != row.invocationGeneration ||
        !MatchesOriginalPlayableServiceLifetime(group.service) || service.token != row.identity ||
        service.owner != row.ownerInstance || service.epoch != row.ownerEpoch ||
        service.invocationGeneration != row.invocationGeneration ||
        !playableInstances.IsOriginalLifetimePinFor(group.root, root) ||
        !playableInstances.IsOriginalLifetimeCurrent(group.root)) return nullptr;
    return &group;
}

auto Engine::OriginalPendingVariableGroupForPlacement(
    EngineActionPlayScratch& scratch, const EngineImmediateEntryAttempt& attempt,
    const PrivateImmediateLanePlacementProof& placement) noexcept -> OriginalPendingVariableGroupHolder* {
    if (attempt.originalLaneFactoryRoot != attempt.root ||
        attempt.originalLaneFactoryAttemptGeneration != attempt.generation ||
        !immediateActionLane.IsOriginalAttemptLifetimePinFor(
            attempt.originalLaneLifetime, attempt.lane, attempt.root) ||
        !immediateActionLane.IsPrivatePlacementProofFor(placement, attempt.lane, attempt.root)) return nullptr;
    return OriginalPendingVariableGroupForProducer(scratch, attempt);
}

bool Engine::CanBeginPendingVariableGroupReprepare(EngineActionPlayScratch& scratch,
    const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement,
    bool settled, std::array<TimelineArmObservation, kMaxKnownScheduleLeaves>* outObservations) noexcept {
    auto* group = OriginalPendingVariableGroupForPlacement(scratch, attempt, placement);
    const bool registered = attempt.privateVcProducerCount != 0;
    if (group == nullptr || (group->RepreparePending() &&
            (!registered || group->reprepare_.phase != OriginalPendingVariableGroupHolder::InitialReprepare::Phase::CohortCaptured)) ||
        group->leafRetirement != (settled ? OriginalPendingVariableGroupHolder::LeafRetirement::Settled
            : OriginalPendingVariableGroupHolder::LeafRetirement::None) ||
        (settled || !registered ? !variables.CanReleaseReadCut(group->cut)
            : !variables.OriginalPendingVariableGroupUsesMatch(*this, scratch, attempt, placement)) ||
        scratch.row == nullptr) return false;
    auto& row = *scratch.row;
    // Only the factory-certified deterministic subtree domain is eligible.
    const bool queueDomain = group->queueNativeOriginCount != 0;
    if ((!queueDomain && ((!registered && (attempt.queueContinuationCount != 0 || attempt.queueFutureCount != 0)) ||
        attempt.QueueCoordinators().initialQueueCoordinator.Valid() || row.Invocation().variableControlOuterRootInstance != 0 ||
        scratch.frontierQueueCount != 0 ||
        scratch.queueFutureAttemptCount != 0)) ||
        !MatchesPendingVariableGroupTopology(*group, row, settled) ||
        group->leafCount > group->leafArms.size() || row.variableControlChildCount > kMaxKnownScheduleLeaves ||
        row.variableControlChildCount > group->reprepare_.children.size() ||
        decisions.ResolveFrontierActivation(scratch.frontierCoordinator) != nullptr ||
        decisions.HasFrontierDecisionBinding(scratch.frontierCoordinator)) return false;
    for (const auto& candidate : playableServices) {
        if (&candidate == &row || candidate.PendingImmediateCohortRoot() != attempt.root ||
            candidate.phase == EnginePlayableStartPhase::Free) continue;
        bool participant = false;
        if (registered) {
            auto token = attempt.privateVcProducerHead;
            for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
                if (!actionPlayScratch.IsConstructed(token.slot)) return false;
                const auto& producer = actionPlayScratch[token.slot];
                if (producer.storage.generation != token.generation) return false;
                const bool registeredProducer = MatchesRegisteredPendingVariableCohortReprepare(producer, attempt) ||
                    IsRegisteredPrivateVcProducerFor(producer, attempt);
                participant |= registeredProducer && (producer.row == &candidate ||
                    std::any_of(producer.variableControlNestedServices.begin(),
                        producer.variableControlNestedServices.begin() + producer.variableControlNestedVariableControlCount,
                        [&](const auto& reference) { return ResolvePlayableService(reference) == &candidate; }) ||
                    std::any_of(producer.storage.frontierServices.begin(),
                        producer.storage.frontierServices.begin() + producer.frontierServiceCount,
                        [&](const auto& owner) { return ResolvePlayableService(owner.service) == &candidate; }));
                token = producer.privateInitialVcPageCohort.rootProducerNext;
            }
        }
        participant |= std::any_of(scratch.variableControlNestedServices.begin(),
            scratch.variableControlNestedServices.begin() + scratch.variableControlNestedVariableControlCount,
            [&](const auto& reference) { return ResolvePlayableService(reference) == &candidate; }) ||
            std::any_of(scratch.storage.frontierServices.begin(),
                scratch.storage.frontierServices.begin() + scratch.frontierServiceCount,
                [&](const auto& owner) { return ResolvePlayableService(owner.service) == &candidate; });
        if (!participant) return false;
    }
    const auto root = playableInstances.Classify(row.ownerInstance);
    if (!root.live || root.lifecycle != PlayableLifecycle::Active || root.scheduleEpoch != row.ownerEpoch)
        return false;
    const bool capturedRetirement = registered && settled;
    if (capturedRetirement && (!group->reprepare_.membersCaptured ||
        group->reprepare_.childCount != row.variableControlChildCount)) return false;
    std::uint32_t actualChildren = 0;
    for (auto child = root.firstChild; child != 0; child = playableInstances.NextSibling(child)) {
        if (++actualChildren > row.variableControlChildCount) return false;
        std::uint32_t matches = 0;
        for (std::uint32_t index = 0; index < row.variableControlChildCount; ++index)
            matches += row.variableControlChildInstances[index] == child;
        if (matches != 1) return false;
    }
    if (!capturedRetirement && actualChildren != row.variableControlChildCount) return false;
    if (queueDomain && !CanBeginPendingVariableQueueReprepare(scratch, attempt, *group, settled)) return false;
    ArmGroupSnapshot coordinator{};
    DecisionReserveRequest coordinatorInput{};
    coordinatorInput.ticket.sequence = row.ticket;
    coordinatorInput.world = row.Invocation().worldGeneration;
    coordinatorInput.transport = timelinePool.Epoch();
    coordinatorInput.expectedContinuationGeneration = scratch.storage.generation;
    coordinatorInput.sliceCount = 1;
    if (!scratch.frontierDescriptor.primary.Exact() ||
        !decisions.MatchesOpenReservation(scratch.frontierCoordinator, coordinatorInput) ||
        !armGroups.Capture(scratch.frontierCoordinatorGroup, &coordinator) || coordinator.memberCount != 0 ||
        coordinator.parent.slot != scratch.frontierCoordinator.slot ||
        coordinator.parent.generation != scratch.frontierCoordinator.generation) return false;
    std::array<DecisionToken, EngineActionPlayScratch::kPendingVariableReplacementControlCapacity>
        sideDecisions{row.variableControlDiscreteDecision, row.variableControlContinuousDecision};
    std::array<ArmGroupToken, EngineActionPlayScratch::kPendingVariableReplacementControlCapacity>
        sideGroups{row.variableControlDiscreteArmGroup, row.variableControlContinuousArmGroup};
    auto& nativeGroups = group->reprepare_.nativeGroups;
    const auto groupSpan = std::size_t{3} + group->nestedInitialSideCount + group->queueNativeOriginCount;
    if (groupSpan > EngineActionPlayScratch::kPendingVariableReplacementGroupCapacity ||
        groupSpan > nativeGroups.size()) return false;
    std::fill(nativeGroups.begin(), nativeGroups.end(), ScheduleGroupSliceIdentity{});
    nativeGroups[0] = scratch.frontierDescriptor.primary;
    nativeGroups[1] = row.InitialLaneDiscreteGroup();
    nativeGroups[2] = row.InitialLaneContinuousGroup();
    std::array<std::uint32_t, EngineActionPlayScratch::kPendingVariableReplacementControlCapacity>
        nativeCounts{row.variableControlInitialDiscreteMemberCount, row.variableControlInitialContinuousMemberCount};
    std::uint32_t nativeCount = 1;
    for (std::uint32_t side = 0; side < 2; ++side) {
        const auto bank = side == 0 ? row.variableControlDiscreteBank : row.variableControlContinuousBank;
        if (!bank.Valid()) {
            if (sideDecisions[side].Valid() || sideGroups[side].Valid() || nativeGroups[side + 1].Valid()) return false;
            continue;
        }
        if (!variableControlInstances.MatchesOriginalInitialSideReceipt(group->initialSides[side],
                row.variableControlInstance, side == 0 ? VariableControlSide::Discrete : VariableControlSide::Continuous,
                sideDecisions[side], bank)) return false;
        if (!sideDecisions[side].Valid()) {
            if (sideGroups[side].Valid() || nativeGroups[side + 1].Valid()) return false;
            continue;
        }
        auto current = group->initialDecisionInputs[side];
        current.ticket.sequence = row.ticket;
        auto* baseline = ResolveOriginalSingleDecisionBaseline(this, decisions, sideDecisions[side]);
        ArmGroupSnapshot arms{};
        const auto expectedCount = side == 0 ? row.variableControlInitialDiscreteMemberCount
            : row.variableControlInitialContinuousMemberCount;
        if (baseline == nullptr || !decisions.MatchesOriginalDecisionFactory(*baseline, group->initialDecisionInputs[side]) ||
            !decisions.MatchesOpenReservation(sideDecisions[side], current) ||
            decisions.ResolveFrontierActivation(sideDecisions[side]) != nullptr ||
            decisions.HasFrontierDecisionBinding(sideDecisions[side]) ||
            !nativeGroups[side + 1].Exact() || !armGroups.Capture(sideGroups[side], &arms) ||
            arms.parent.slot != sideDecisions[side].slot || arms.parent.generation != sideDecisions[side].generation ||
            arms.memberCount != expectedCount) return false;
        ++nativeCount;
    }
    if (group->nestedInitialSideCount > group->nestedInitialSides.size()) return false;
    for (std::uint32_t index = 0; index < group->nestedInitialSideCount; ++index) {
        const auto& captured = group->nestedInitialSides[index];
        const auto* service = ResolvePlayableService(captured.service);
        const auto side = index + 2u;
        const bool discrete = captured.side == VariableControlSide::Discrete;
        VariableControlInstanceSnapshot instance{};
        ArmGroupSnapshot arms{};
        auto current = captured.input;
        current.ticket.sequence = row.ticket;
        const auto* baseline = ResolveOriginalSingleDecisionBaseline(this, decisions, captured.decision);
        if (service == nullptr || &service->Invocation() != &row.Invocation() ||
            service->variableControlInstance.slot != captured.instance.slot ||
            service->variableControlInstance.generation != captured.instance.generation ||
            service->ownerInstance == row.ownerInstance ||
            !variableControlInstances.Capture(captured.instance, &instance) ||
            instance.rootInstance != service->ownerInstance || instance.world != row.Invocation().worldGeneration ||
            instance.containerStableId != service->root.stableId ||
            instance.programSemanticFingerprint != service->root.expectedProgramSemanticFingerprint ||
            !variableControlInstances.MatchesOriginalInitialSideReceipt(captured.original, captured.instance,
                captured.side, captured.decision, captured.bank) ||
            baseline == nullptr || !decisions.MatchesOriginalDecisionFactory(*baseline, captured.input) ||
            !decisions.MatchesOpenReservation(captured.decision, current) ||
            decisions.ResolveFrontierActivation(captured.decision) != nullptr ||
            decisions.HasFrontierDecisionBinding(captured.decision) ||
            !captured.group.Exact() || !armGroups.Capture(captured.armGroup, &arms) ||
            arms.parent.slot != captured.decision.slot || arms.parent.generation != captured.decision.generation ||
            arms.memberCount != captured.memberCount ||
            (discrete ? service->variableControlDiscreteDecision.slot : service->variableControlContinuousDecision.slot) != captured.decision.slot ||
            (discrete ? service->variableControlDiscreteDecision.generation : service->variableControlContinuousDecision.generation) != captured.decision.generation ||
            (discrete ? service->InitialLaneDiscreteGroup() : service->InitialLaneContinuousGroup()) != captured.group)
            return false;
        sideDecisions[side] = captured.decision;
        sideGroups[side] = captured.armGroup;
        nativeGroups[side + 1u] = captured.group;
        nativeCounts[side] = captured.memberCount;
        ++nativeCount;
    }
    std::uint32_t queueNative = 3u + group->nestedInitialSideCount;
    for (const auto& origin : pendingVariableQueueNativeOrigins) {
        if (origin.group != group) continue;
        if (queueNative >= nativeGroups.size()) return false;
        nativeGroups[queueNative++] = origin.identity;
        ++nativeCount;
    }
    std::array<TimelineArmObservation, kMaxKnownScheduleLeaves> observations{};
    for (std::uint32_t leaf = 0; leaf < group->leafCount; ++leaf) {
        auto& observation = observations[leaf];
        if (!timelineArms.Observe(group->leafArms[leaf], &observation) ||
            observation.startedBlockSequence != 0 || !observation.parentGroup.Valid()) return false;
        if (capturedRetirement &&
            !MatchesPendingVariableGroupRetiredMemberStorage(*group, row, leaf)) return false;
        if (settled) {
            if (!originalSourceSubmissions.PendingInstalledSourceRetirementSettled(
                    group->leafRetirementReceipts[leaf], group->leafArms[leaf]) ||
                group->leafRetirementReceipts[leaf].StorageReturned() ||
                observation.state != ArmState::Tombstoned || observation.tombstoneAudioSequence == 0) return false;
        } else if (!MatchesPendingVariableGroupLeaf(*group, leaf) ||
            (observation.state != ArmState::PendingApply && observation.state != ArmState::Armed &&
             observation.state != ArmState::Published)) return false;
        std::uint32_t side = UINT32_MAX;
        for (std::uint32_t index = 0; index < sideDecisions.size(); ++index)
            if (sideDecisions[index].Valid() && observation.parentGroup.decision.slot == sideDecisions[index].slot &&
                observation.parentGroup.decision.generation == sideDecisions[index].generation) {
                if (side != UINT32_MAX) return false;
                side = index;
            }
        ArmGroupMemberSnapshot member{};
        if (side == UINT32_MAX || observation.parentGroup.decision.slot != sideDecisions[side].slot ||
            observation.parentGroup.decision.generation != sideDecisions[side].generation ||
            !armGroups.CaptureMember(sideGroups[side], observation.memberIndex, &member) ||
            !OriginalSourceSubmissionRegistry::SameToken(member.token, group->leafArms[leaf])) return false;
    }
    auto& captures = initialQueueLaneGroupsScratch;
    const auto count = timelinePool.CaptureLiveImmediateLaneCohortGroups(attempt.root, captures.data(), captures.size());
    if (count > captures.size() || (!registered && count != nativeCount) ||
        (registered && count != attempt.originalLaneDemand.groups)) return false;
    std::uint32_t nativeMembers = 0;
    for (std::size_t index = 0; index < count; ++index) {
        const auto& identity = captures[index].identity;
        if (registered && std::count(nativeGroups.begin(), nativeGroups.end(), identity) == 0) continue;
        SchedulePageGroupView native{};
        if (std::count(nativeGroups.begin(), nativeGroups.end(), identity) != 1 ||
            identity.committedRow >= originalQueueGroupHolders.size() ||
            !timelinePool.IsOriginalQueueFutureGroupRegistrationFor(
                originalQueueGroupHolders[identity.committedRow], identity, attempt.root) ||
            !timelinePool.PrivateScheduleGroupBindable(identity) ||
            !timelinePool.ResolveScheduleGroupSliceProducer(identity, &native) || native.frontier != nullptr ||
            native.lease == nullptr || native.lease->Capture().state != AudioSliceState::Ready) return false;
        const auto& owner = timelinePool.immediateLaneGroups_[identity.committedRow];
        const bool unbound = owner.laneOwner == nullptr && owner.laneSlot == UINT32_MAX && owner.laneGeneration == 0;
        const bool bound = owner.laneOwner == &immediateActionLane && owner.laneSlot == attempt.lane.slot &&
            owner.laneGeneration == attempt.lane.generation;
        if (!unbound && !bound) return false;
        const auto queueOrigin = std::find_if(pendingVariableQueueNativeOrigins.begin(), pendingVariableQueueNativeOrigins.end(),
            [&](const auto& origin) { return origin.group == group && origin.identity == identity; });
        if (queueOrigin != pendingVariableQueueNativeOrigins.end()) {
            if (queueOrigin->disposed || native.memberCount != queueOrigin->scope.input.memberCount ||
                native.sourceControlCount != queueOrigin->scope.input.sourceControlCount) return false;
            continue;
        }
        if (identity.sliceIndex != 0 || native.sourceControlCount != 0) return false;
        const auto role = static_cast<std::uint32_t>(std::find(nativeGroups.begin(), nativeGroups.end(), identity) - nativeGroups.begin());
        const auto decision = role == 0 ? scratch.frontierCoordinator : sideDecisions[role - 1];
        const auto memberCount = role == 0 ? 0u : nativeCounts[role - 1u];
        if (identity.decision.slot != decision.slot || identity.decision.generation != decision.generation ||
            native.memberCount != memberCount || (memberCount != 0 && native.members == nullptr)) return false;
        for (std::uint32_t member = 0; member < memberCount; ++member) {
            std::uint32_t matches = 0;
            for (std::uint32_t leaf = 0; leaf < group->leafCount; ++leaf) {
                const auto& observation = observations[leaf];
                if (observation.parentGroup.decision.slot == decision.slot &&
                    observation.parentGroup.decision.generation == decision.generation &&
                    observation.memberIndex == member &&
                    OriginalSourceSubmissionRegistry::SameToken(native.members[member], group->leafArms[leaf])) ++matches;
            }
            if (matches != 1) return false;
        }
        nativeMembers += memberCount;
    }
    if (nativeMembers != group->leafCount) return false;
    if (outObservations != nullptr) *outObservations = observations;
    return true;
}

bool Engine::BeginPendingVariableGroupReprepare(EngineActionPlayScratch& scratch,
    const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement) noexcept {
    std::array<TimelineArmObservation, kMaxKnownScheduleLeaves> observations{};
    if (!CanBeginPendingVariableGroupReprepare(scratch, attempt, placement, true, &observations)) return false;
    auto* group = OriginalPendingVariableGroupForPlacement(scratch, attempt, placement);
    if (group == nullptr || scratch.row == nullptr) return false;
    auto& row = *scratch.row;
    std::array<DecisionToken, EngineActionPlayScratch::kPendingVariableReplacementControlCapacity>
        sideDecisions{row.variableControlDiscreteDecision, row.variableControlContinuousDecision};
    std::array<ArmGroupToken, EngineActionPlayScratch::kPendingVariableReplacementControlCapacity>
        sideGroups{row.variableControlDiscreteArmGroup, row.variableControlContinuousArmGroup};
    auto& nativeGroups = group->reprepare_.nativeGroups;
    for (std::uint32_t index = 0; index < group->nestedInitialSideCount; ++index) {
        const auto& captured = group->nestedInitialSides[index];
        sideDecisions[index + 2u] = captured.decision;
        sideGroups[index + 2u] = captured.armGroup;
        nativeGroups[index + 3u] = captured.group;
    }
    std::uint32_t queueNative = 3u + group->nestedInitialSideCount;
    for (const auto& origin : pendingVariableQueueNativeOrigins) {
        if (origin.group != group) continue;
        if (queueNative == nativeGroups.size()) return false;
        nativeGroups[queueNative++] = origin.identity;
    }
    const auto nativeCount = static_cast<std::uint32_t>(std::count_if(nativeGroups.begin(), nativeGroups.end(),
        [](const auto& identity) { return identity.Valid(); }));
    DecisionReserveRequest coordinatorInput{};
    coordinatorInput.ticket.sequence = row.ticket;
    coordinatorInput.world = row.Invocation().worldGeneration;
    coordinatorInput.transport = timelinePool.Epoch();
    coordinatorInput.expectedContinuationGeneration = scratch.storage.generation;
    coordinatorInput.sliceCount = 1;
    if (attempt.privateVcProducerCount == 0 &&
        !CapturePendingVariableGroupRetiredMemberStorage(*group, row)) return false;
    if (group->queueNativeOriginCount != 0 && !BeginPendingVariableQueueReprepare(scratch, attempt, *group))
        return false;
    // Record the real audio sequence while the original Arm rows still exist.
    for (std::uint32_t leaf = 0; leaf < group->leafCount; ++leaf) {
        const auto& observation = observations[leaf];
        std::uint32_t side = UINT32_MAX;
        for (std::uint32_t index = 0; index < sideDecisions.size(); ++index)
            if (sideDecisions[index].Valid() && observation.parentGroup.decision.slot == sideDecisions[index].slot &&
                observation.parentGroup.decision.generation == sideDecisions[index].generation) side = index;
        if (side == UINT32_MAX) return false;
        ArmGroupSnapshot arms{};
        ArmGroupMemberSnapshot member{};
        if (!armGroups.Capture(sideGroups[side], &arms) ||
            (arms.state != ArmGroupState::Retiring && !armGroups.BeginRetire(sideGroups[side])) ||
            !armGroups.CaptureMember(sideGroups[side], observation.memberIndex, &member) ||
            !OriginalSourceSubmissionRegistry::SameToken(member.token, group->leafArms[leaf]) ||
            (!member.tombstoned && !armGroups.Tombstone(
                sideGroups[side], group->leafArms[leaf], observation.tombstoneAudioSequence))) return false;
    }
    for (const auto sideGroup : sideGroups) {
        if (!sideGroup.Valid()) continue;
        ArmGroupSnapshot arms{};
        if (!armGroups.Capture(sideGroup, &arms) ||
            (arms.state != ArmGroupState::Retiring && !armGroups.BeginRetire(sideGroup)) ||
            arms.tombstonedCount != arms.memberCount) return false;
        for (std::uint16_t member = 0; member < arms.memberCount; ++member) {
            ArmGroupMemberSnapshot actual{};
            if (!armGroups.CaptureMember(sideGroup, member, &actual) || !actual.tombstoned) return false;
        }
    }
    auto& issued = group->reprepare_;
    issued.engine = this;
    issued.storage = &scratch.storage;
    issued.attempt = &attempt;
    issued.storageGeneration = scratch.storage.generation;
    issued.attemptGeneration = attempt.generation;
    issued.producerMarker = scratch.storage.originalPendingVariableProducer.marker_;
    issued.cut = group->cut;
    issued.lane = attempt.lane;
    issued.demand = attempt.originalLaneDemand;
    issued.coordinator = scratch.frontierCoordinator;
    issued.coordinatorInput = coordinatorInput;
    issued.coordinatorGroup = scratch.frontierCoordinatorGroup;
    std::copy_n(sideDecisions.begin(), 2u + group->nestedInitialSideCount, issued.decisions.begin());
    std::copy_n(sideGroups.begin(), 2u + group->nestedInitialSideCount, issued.armGroups.begin());
    issued.nativeGroupCount = nativeCount;
    issued.phase = OriginalPendingVariableGroupHolder::InitialReprepare::Phase::Issued;
    return true;
}

auto Engine::OriginalPendingVariableGroupForReprepare(
    EngineActionPlayScratch& scratch, const EngineImmediateEntryAttempt& attempt) noexcept -> OriginalPendingVariableGroupHolder* {
    auto* group = OriginalPendingVariableGroupForProducer(scratch, attempt);
    if (group == nullptr) return nullptr;
    const auto& issued = group->reprepare_;
    if (issued.engine != this || issued.storage != &scratch.storage || issued.attempt != &attempt ||
        issued.storageGeneration != scratch.storage.generation || issued.attemptGeneration != attempt.generation ||
        issued.producerMarker != scratch.storage.originalPendingVariableProducer.marker_ || issued.cut != group->cut ||
        issued.phase == OriginalPendingVariableGroupHolder::InitialReprepare::Phase::None ||
        group->leafRetirement != OriginalPendingVariableGroupHolder::LeafRetirement::Settled) return nullptr;
    for (std::uint32_t leaf = 0; leaf < group->leafCount; ++leaf)
        if (!originalSourceSubmissions.PendingInstalledSourceRetirementSettled(
                group->leafRetirementReceipts[leaf], group->leafArms[leaf])) return nullptr;
    return group;
}

std::size_t Engine::PendingVariableGroupStorageBytes() const noexcept {
    std::size_t censusBytes = 0;
    const auto replacementBytes = [](const auto& controls, const auto& groups, const auto& lanes) noexcept {
        return controls.capacity() * sizeof(EngineActionPlayScratch::PendingVariableReplacementControl) +
            groups.capacity() * sizeof(ScheduleGroupSliceIdentity) +
            lanes.capacity() * sizeof(EngineActionPlayScratch::PendingVariableReplacementQueueLane);
    };
    for (const auto& scratch : actionPlayScratch)
        censusBytes += replacementBytes(scratch.pendingVariableReplacementControls,
            scratch.pendingVariableReplacementGroups, scratch.pendingVariableReplacementQueueLanes);
    const auto addGroupBacking = [&](const auto& groups) noexcept {
        const auto columnBytes = [](const auto& column) noexcept {
            return column.capacity() * sizeof(typename std::decay_t<decltype(column)>::value_type);
        };
        for (const auto& group : groups) {
            censusBytes += group.nestedInitialSides.capacity() *
                sizeof(OriginalPendingVariableGroupHolder::NestedInitialSide);
            censusBytes += columnBytes(group.leafArms) + columnBytes(group.leafRetained) +
                columnBytes(group.leafRetirementReceipts) + group.reprepare_.StorageBytes() +
                columnBytes(group.boundAbort.queues) +
                columnBytes(group.queueNativeMembers) +
                columnBytes(group.topology_.nodes) + columnBytes(group.topology_.topNodes) +
                columnBytes(group.topology_.leafNodes) + columnBytes(group.topology_.leafTops);
            for (const auto& slot : group.queueRoleReservations)
                censusBytes += replacementBytes(slot.controls, slot.groups, slot.lanes);
        }
    };
    addGroupBacking(preparedPendingVariableGroups);
    addGroupBacking(acceptedPendingVariableGroups);
    for (const auto& storage : actionPlayStorage) {
        censusBytes += storage.privateInitialVcLaneMembers.capacity() * sizeof(ImmediateLaneMemberManifest) +
            storage.privateInitialVcLaneGroups.capacity() * sizeof(ImmediateLaneAcceptedPrivateGroup) +
            storage.privateInitialVcArmPreparations.capacity() * sizeof(EngineActionPlayStorage::PrivateInitialVcArmPreparation) +
            storage.pendingVariableReplacementTops.capacity() * sizeof(EnginePendingVariableReplacementTop) +
            storage.pendingVariableReplacementLeaves.capacity() * sizeof(EnginePendingVariableReplacementLeaf) +
            storage.pendingVariableReplacementNodes.capacity() * sizeof(EnginePendingVariableReplacementTopologyNode) +
            storage.pendingVariableReplacementLeafNodes.capacity() * sizeof(std::uint32_t) +
            storage.pendingVariableReplacementLeafTops.capacity() * sizeof(std::uint32_t);
    }
    for (std::uint32_t index = 0; index < immediateEntryAttempts.size(); ++index) {
        const auto& attempt = immediateEntryAttempts[index];
        censusBytes += attempt.selectionProducers.capacity() * sizeof(EngineInitialSelectionProducer) +
            attempt.selectionCommitInputs.capacity() * sizeof(PendingSelectionBatchCommitV1);
    }
    return preparedPendingVariableGroups.RequestedBytes() +
        acceptedPendingVariableGroups.RequestedBytes() +
        pendingOrdinarySelections.RequestedBytes() +
        pendingVariableLeafSources.RequestedBytes() +
        pendingVariableFutureSources.RequestedBytes() +
        pendingVariableFutureNodes.RequestedBytes() +
        pendingVariableQueueNativeOrigins.RequestedBytes() +
        actionPlayStorage.ConstructedCount() * sizeof(OriginalPendingVariableProducerRetention) +
        actionPlayScratch.ConstructedCount() * (sizeof(ImmediateLaneHandle) + sizeof(ImmediateLaneDemand) +
            sizeof(PreparedDecisionReservation) +
            2u * sizeof(OriginalDecisionLifetimePin)) +
        actionPlayScratch.ConstructedCount() * sizeof(EngineActionPlayScratch::PrivateInitialVcPageCohort) +
        playableServices.size() * sizeof(EnginePlayableServiceRow::PrivateImmediateEntryReceiver) +
        PrivateImmediateEntryResultStorageBytes() +
        immediateActionLane.PrivateEntryStorageBytes() + censusBytes;
}

bool Engine::ReclaimPendingVariableGroupDecisions(OriginalPendingVariableGroupHolder& group) noexcept {
    if (group.engine != this) return false;
    for (auto& retired : group.retiredDecisions) {
        if (!retired.token.Valid()) continue;
        auto* baseline = ResolveOriginalSingleDecisionBaseline(this, decisions, retired.token);
        if (baseline == nullptr || !decisions.MatchesOriginalDecisionFactory(*baseline, retired.input)) return false;
        auto current = retired.input;
        current.ticket.sequence = retired.sequence;
        if (decisions.MatchesOpenReservation(retired.token, current) && !decisions.Cancel(retired.token)) return false;
        if (!decisions.MatchesCancelledReservation(retired.token, current)) return false;
        if (!decisions.ReclaimCancelled(retired.token, baseline) && decisions.Contains(retired.token)) return false;
        retired = {};
    }
    return true;
}
} // namespace harken
