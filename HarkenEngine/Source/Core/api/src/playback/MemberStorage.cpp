#include "../Engine.h"

namespace harken {
void Engine::SetImmediateEntryAttemptActive(EngineImmediateEntryAttempt& attempt,
    bool active) noexcept {
    if (attempt.active == active) return;
    if (active) {
        ++activeImmediateEntryAttemptCount;
    } else {
        assert(activeImmediateEntryAttemptCount != 0);
        --activeImmediateEntryAttemptCount;
    }
    attempt.active = active;
}

auto Engine::ExpandMemberRelation(const EnginePlayableMemberRelation& node) const noexcept -> EnginePlayableMemberReference {
    EnginePlayableMemberReference reference{};
    reference.service.token = node.service;
    reference.memberOffset = node.memberOffset;
    reference.leaf = node.leaf;
    reference.leafEpoch = node.leafEpoch;
    reference.authoredChildOrdinal = node.authoredChildOrdinal;
    // A relation remains a reader even after its leaf stops resolving.
    if (node.service.slot < playableServices.size()) {
        const auto& target = playableServices[node.service.slot];
        if (target.identity == node.service) {
            reference.service.owner = target.ownerInstance;
            reference.service.epoch = target.ownerEpoch;
            reference.service.invocationGeneration = target.invocationGeneration;
            reference.partitionGeneration = target.partition.generation;
        }
    }
    return reference;
}

bool Engine::PrepareMemberRelationBacking(std::uint32_t count, StableStoragePreparation* out) noexcept {
    const auto previous = memberRelations.ConstructedCount();
    const bool prepared = memberRelations.PrepareBacking(
        count, occupiedMemberRelations, out,
        [&](std::uint32_t required) noexcept {
            return required <= previous || AllowNativeBackingAllocation();
        });
    InitializeMemberRelations(previous);
    return prepared;
}

void Engine::RemoveMemberRelation(EnginePlayableServiceRow& row, std::uint32_t* link) noexcept {
    const auto index = *link;
    auto& node = memberRelations[index];
    *link = node.next;
    node = {};
    node.next = freeMemberRelation;
    freeMemberRelation = index;
    --row.memberRelationCount;
    --occupiedMemberRelations;
}

void Engine::ClearPlayableMemberReferences(std::size_t base, std::size_t count) noexcept {
    if (count == 0 || base >= PlayableMemberCount()) return;
    const auto end = base + std::min(count, PlayableMemberCount() - base);
    while (base < end) {
        const auto partitionBase = base - base % playableStorage.memberStride;
        const auto limit = std::min(end, partitionBase + playableStorage.memberStride);
        if (auto* row = MemberRelationOwner(base)) {
            auto* link = MemberRelationLink(*row, static_cast<std::uint32_t>(base - partitionBase));
            while (*link != UINT32_MAX && memberRelations[*link].logicalOffset < limit - partitionBase)
                RemoveMemberRelation(*row, link);
        }
        base = limit;
    }
}

bool Engine::SetPlayableMemberReference(std::size_t logicalSlot,
    const EnginePlayableMemberReference& reference) noexcept {
    auto* row = MemberRelationOwner(logicalSlot);
    if (row == nullptr) return !reference.service.token.Valid();
    const auto offset = static_cast<std::uint32_t>(logicalSlot % playableStorage.memberStride);
    auto* link = MemberRelationLink(*row, offset);
    const bool existing = *link != UINT32_MAX && memberRelations[*link].logicalOffset == offset;
    if (!reference.service.token.Valid()) {
        if (existing) RemoveMemberRelation(*row, link);
        return true;
    }
    if (reference.service.token.slot >= playableServices.size()) return false;
    const auto& target = playableServices[reference.service.token.slot];
    if (target.identity != reference.service.token || target.ownerInstance != reference.service.owner ||
        target.ownerEpoch != reference.service.epoch || target.invocationGeneration != reference.service.invocationGeneration ||
        target.partition.generation != reference.partitionGeneration) return false;
    if (!existing) {
        if (occupiedMemberRelations == UINT32_MAX) return false;
        const auto previous = memberRelations.ConstructedCount();
        if (!memberRelations.ConstructThrough(occupiedMemberRelations + 1u,
                [&](std::uint32_t required) noexcept {
                    return required <= previous || AllowNativeBackingAllocation();
                })) return false;
        InitializeMemberRelations(previous);
        if (freeMemberRelation == UINT32_MAX) return false;
        const auto index = freeMemberRelation;
        freeMemberRelation = memberRelations[index].next;
        memberRelations[index].next = *link;
        memberRelations[index].logicalOffset = offset;
        *link = index;
        ++row->memberRelationCount;
        ++occupiedMemberRelations;
    }
    auto& node = memberRelations[*link];
    node.service = reference.service.token;
    node.leaf = reference.leaf;
    node.leafEpoch = reference.leafEpoch;
    node.memberOffset = reference.memberOffset;
    node.authoredChildOrdinal = reference.authoredChildOrdinal;
    return true;
}

void Engine::MovePlayableMemberReference(std::size_t from, std::size_t to) noexcept {
    if (from == to) return;
    auto* source = MemberRelationOwner(from);
    auto* target = MemberRelationOwner(to);
    assert(source != nullptr && target != nullptr);
    if (source == nullptr || target == nullptr) { RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return; }
    ClearPlayableMemberReferences(to, 1);
    const auto sourceOffset = static_cast<std::uint32_t>(from % playableStorage.memberStride);
    auto* sourceLink = MemberRelationLink(*source, sourceOffset);
    if (*sourceLink == UINT32_MAX || memberRelations[*sourceLink].logicalOffset != sourceOffset) return;
    const auto index = *sourceLink;
    auto& node = memberRelations[index];
    *sourceLink = node.next;
    --source->memberRelationCount;
    node.logicalOffset = static_cast<std::uint32_t>(to % playableStorage.memberStride);
    auto* targetLink = MemberRelationLink(*target, node.logicalOffset);
    node.next = *targetLink;
    *targetLink = index;
    ++target->memberRelationCount;
}

auto Engine::FindSourcePlayableMember(SourceTerminalToken token,
    const SourceTerminalRecord& source) noexcept -> EnginePlayableMemberRecord* {
    if (!token.Valid() || token.slot >= sourcePlayableMembers.size()) return nullptr;
    auto* record = FindPlayableMember(sourcePlayableMembers[token.slot]);
    if (record == nullptr) return nullptr;
    const auto& member = record->completion;
    return member.source.slot == token.slot && member.source.generation == token.generation &&
        member.leafInstance == source.leaf && member.leafEpoch == source.acceptedEpoch &&
        record->render == source.render ? record : nullptr;
}

bool Engine::SetPlayableMemberSource(EnginePlayableMemberRecord& record, SourceTerminalToken source) noexcept {
    const EnginePlayableMemberToken token{playableMemberRecords.IndexOf(&record), record.generation};
    if (FindPlayableMember(token) != &record ||
        (source.Valid() && source.slot >= sourcePlayableMembers.size())) {
        RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    if (source.Valid()) {
        const auto* existing = FindPlayableMember(sourcePlayableMembers[source.slot]);
        if (existing != nullptr && existing != &record &&
            existing->completion.source.slot == source.slot &&
            existing->completion.source.generation == source.generation) {
            RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
    }
    const auto previous = record.completion.source;
    if (previous.Valid() && previous.slot < sourcePlayableMembers.size() &&
        sourcePlayableMembers[previous.slot] == token)
        sourcePlayableMembers[previous.slot] = {};
    record.completion.source = source;
    if (source.Valid()) sourcePlayableMembers[source.slot] = token;
    return true;
}

auto Engine::FindPlayableMember(const EnginePlayableServiceRow& row,
    std::uint32_t offset) noexcept -> EnginePlayableMemberRecord* {
    if (offset >= row.members.size() || !row.InvocationValid() || row.quarantined ||
        !playablePartitions.Owns(row.partition, row.identity)) return nullptr;
    const auto token = row.members[offset];
    auto* record = FindPlayableMember(token);
    return record != nullptr && record->primaryOwned && record->service == row.identity &&
        record->partitionGeneration == row.partition.generation &&
        record->physicalSlot == playableStorage.MemberBase(row.partition.slot) + offset ? record : nullptr;
}

bool Engine::PreparePlayableMemberBinding(EnginePlayableServiceRow& row, std::uint32_t offset,
    EnginePlayableMemberToken token) noexcept {
    if (offset >= playableStorage.memberStride || !row.InvocationValid() || row.quarantined ||
        !playablePartitions.Owns(row.partition, row.identity)) return false;
    auto* record = FindPlayableMember(token);
    if (record == nullptr || !PreparePlayableMemberDirectory(row)) return false;
    if (row.members[offset] == token) return FindPlayableMember(row, offset) == record;
    if (record->primaryOwned) return false;
    if (row.members[offset].Valid() && FindPlayableMember(row, offset) == nullptr) return false;
    return offset >= row.memberPrograms.size() || !row.memberPrograms[offset].Valid() ||
        FindMemberProgram(row, offset) != nullptr;
}

bool Engine::BindPlayableMember(EnginePlayableServiceRow& row, std::uint32_t offset,
    EnginePlayableMemberToken token) noexcept {
    if (!PreparePlayableMemberBinding(row, offset, token)) return false;
    if (row.members[offset] == token) return true;
    if (offset < row.memberPrograms.size() && row.memberPrograms[offset].Valid()) {
        auto* program = FindMemberProgram(row, offset);
        program->directoryOwned = false;
        ++retiredMemberProgramCount;
        row.memberPrograms[offset] = {};
    }
    if (!ReleasePlayableMember(row, offset)) return false;
    auto* record = FindPlayableMember(token);
    record->service = row.identity;
    record->partitionGeneration = row.partition.generation;
    record->physicalSlot = static_cast<std::uint32_t>(playableStorage.MemberBase(row.partition.slot) + offset);
    record->primaryOwned = true;
    row.members[offset] = token;
    RefreshPlayableMemberOnset(record->physicalSlot);
    return true;
}

auto Engine::AcquirePlayableMember(EnginePlayableServiceRow& row,
    std::uint32_t offset) noexcept -> EnginePlayableMemberRecord* {
    if (offset >= playableStorage.memberStride || !row.InvocationValid() || row.quarantined ||
        !playablePartitions.Owns(row.partition, row.identity) ||
        !PreparePlayableMemberDirectory(row)) return nullptr;
    if (row.members[offset].Valid()) return FindPlayableMember(row, offset);
    const auto token = AcquirePlayableMemberRecord();
    auto* record = FindPlayableMember(token);
    if (record == nullptr) return nullptr;
    if (BindPlayableMember(row, offset, token)) return record;
    RecyclePlayableMember(*record);
    return nullptr;
}

bool Engine::ReleasePlayableMember(EnginePlayableServiceRow& row, std::uint32_t offset) noexcept {
    if (offset >= row.members.size()) return false;
    if (!row.members[offset].Valid()) return true;
    if (offset < row.memberPrograms.size() && row.memberPrograms[offset].Valid()) return false;
    auto* record = FindPlayableMember(row, offset);
    if (record == nullptr) return false;
    const auto reference = ReadPlayableMemberReference(record->physicalSlot);
    if (reference.service.token == row.identity &&
        reference.service.owner == row.ownerInstance && reference.service.epoch == row.ownerEpoch &&
        reference.service.invocationGeneration == row.invocationGeneration &&
        reference.partitionGeneration == row.partition.generation && reference.memberOffset == offset &&
        reference.leaf == record->completion.leafInstance &&
        reference.leafEpoch == record->completion.leafEpoch)
        ClearPlayableMemberReferences(record->physicalSlot, 1);
    RemovePlayableMemberOnset(record->physicalSlot);
    record->primaryOwned = false;
    record->physicalSlot = UINT32_MAX;
    row.members[offset] = {};
    RecyclePlayableMember(*record);
    return true;
}

bool Engine::RetainQueueProgramMember(EngineQueueProgramBank& bank, std::uint32_t index,
    EnginePlayableMemberToken token) noexcept {
    if (!bank.occupied || bank.published || index >= bank.members.size()) return false;
    auto* record = FindPlayableMember(token);
    if (record == nullptr) return false;
    if (bank.members[index].Valid()) return bank.members[index] == token;
    if (record->programOwners == UINT32_MAX) return false;
    ++record->programOwners;
    bank.members[index] = token;
    return true;
}

auto Engine::AcquireQueueProgramMember(EngineQueueProgramBank& bank,
    std::uint32_t index) noexcept -> EnginePlayableMemberRecord* {
    if (!bank.occupied || bank.published || index >= bank.members.size()) return nullptr;
    if (bank.members[index].Valid()) return FindQueueProgramMember(&bank, index);
    const auto token = AcquirePlayableMemberRecord();
    auto* record = FindPlayableMember(token);
    if (record == nullptr) return nullptr;
    if (RetainQueueProgramMember(bank, index, token)) return record;
    RecyclePlayableMember(*record);
    return nullptr;
}

bool Engine::ReleaseQueueProgramMembers(EngineQueueProgramBank& bank) noexcept {
    for (const auto token : bank.members) {
        if (!token.Valid()) continue;
        const auto* record = FindPlayableMember(token);
        if (record == nullptr || record->programOwners == 0) return false;
    }
    for (auto& token : bank.members) {
        if (!token.Valid()) continue;
        auto* record = FindPlayableMember(token);
        --record->programOwners;
        token = {};
        RecyclePlayableMember(*record);
    }
    return true;
}

auto Engine::FindMemberProgram(const EnginePlayableServiceRow& row,
    std::uint32_t offset) noexcept -> EngineMemberProgramRecord* {
    if (offset >= row.memberPrograms.size()) return nullptr;
    const auto token = row.memberPrograms[offset];
    if (!token.Valid() || token.slot >= memberProgramRecords.size()) return nullptr;
    auto& record = memberProgramRecords[token.slot];
    const auto& reference = record.member;
    return record.occupied && record.directoryOwned && record.generation == token.generation &&
        offset < row.members.size() && record.memberToken == row.members[offset] &&
        reference.service.token == row.identity && reference.service.owner == row.ownerInstance &&
        reference.service.epoch == row.ownerEpoch &&
        reference.service.invocationGeneration == row.invocationGeneration &&
        reference.partitionGeneration == row.partition.generation && reference.memberOffset == offset
        ? &record : nullptr;
}

auto Engine::AcquireMemberProgram(EnginePlayableServiceRow& row,
    const EnginePlayableMemberReference& reference) noexcept -> EngineMemberProgramRecord* {
    EnginePlayableServiceRow* owner = nullptr;
    std::size_t physicalSlot = 0;
    if (!ResolvePlayableMember(reference, &owner, &physicalSlot) || owner != &row ||
        reference.memberOffset >= playableStorage.initialProgramStride ||
        !PrepareMemberProgramDirectory(row)) return nullptr;
    auto& token = row.memberPrograms[reference.memberOffset];
    if (token.Valid()) {
        auto* record = FindMemberProgram(row, reference.memberOffset);
        return record != nullptr && record->member.leaf == reference.leaf &&
            record->member.leafEpoch == reference.leafEpoch ? record : nullptr;
    }
    auto* member = FindPlayableMember(row, reference.memberOffset);
    if (member == nullptr || member->programOwners == UINT32_MAX) return nullptr;
    auto* record = AcquireReusableRow(memberProgramRecords, MemberProgramReusable,
        [](std::uint32_t) noexcept { return true; });
    if (record == nullptr) return nullptr;
    record->member = reference;
    record->memberToken = row.members[reference.memberOffset];
    ++member->programOwners;
    record->directoryOwned = true;
    record->occupied = true;
    ++record->generation;
    token = {memberProgramRecords.IndexOf(record), record->generation};
    return record;
}

bool Engine::RecycleMemberProgram(EngineMemberProgramRecord& record) noexcept {
    auto* member = FindPlayableMember(record.memberToken);
    if (member == nullptr || member->programOwners == 0) return false;
    if (!record.directoryOwned) {
        if (retiredMemberProgramCount == 0) return false;
        --retiredMemberProgramCount;
    }
    record.payloads = {};
    record.events = {};
    record.runtime = {};
    record.schedule = {};
    record.member = {};
    record.memberToken = {};
    record.readFence.ResetAfterSafeRetirement();
    record.directoryOwned = false;
    record.occupied = false;
    --member->programOwners;
    RecyclePlayableMember(*member);
    return true;
}

void Engine::ServiceRetiredMemberPrograms() noexcept {
    if (retiredMemberProgramCount == 0) return;
    for (auto& record : memberProgramRecords) {
        if (!record.occupied || record.directoryOwned || MemberProgramHasReaders(record)) continue;
        const auto* member = FindPlayableMember(record.memberToken);
        if (member == nullptr) {
            RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            continue;
        }
        if (member->release.Valid() && !voices.ReleaseObserved(member->release)) continue;
        if (!RecycleMemberProgram(record)) RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    }
}

bool Engine::RetiredMemberProgramsHoldService(const EnginePlayableServiceRow& row) noexcept {
    if (retiredMemberProgramCount == 0) return false;
    for (const auto& record : memberProgramRecords) {
        if (!record.occupied || record.directoryOwned) continue;
        auto* owner = ResolvePlayableService(record.member.service);
        for (std::size_t depth = 0;; ++depth) {
            if (owner == nullptr || depth == playableServices.size()) {
                RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return true;
            }
            if (owner == &row) return true;
            if (!owner->parentService.Valid()) break;
            owner = ResolvePlayableService(owner->parentService);
        }
    }
    return false;
}

bool Engine::PrepareVariableControlRetargetStorage() noexcept {
    if (variableControlRetargetScratch != nullptr) return true;
    if (memguard::IsAudioTagged() || playableServices.PreparedUseActive()) return false;
    try {
        detail::LogicAllocCheckpoint(detail::LogicAllocSite::VariableControlRetargetStorage);
        variableControlRetargetScratch =
            std::make_unique<VariableControlRetargetTreeScratch>(config.maxPlayableInstances);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
    return true;
}

bool Engine::PrepareTimelineStartStorage(bool complete, std::uint32_t independentRoots) noexcept {
    auto& scratch = timelineStartScratch;
    const auto starts = complete ? scratch.starts.Capacity() : independentRoots;
    if (starts > scratch.starts.Capacity()) return false;
    if (scratch.starts.size() >= starts && (!complete ||
        (scratch.transactions.size() == scratch.transactions.Capacity() &&
         scratch.extraCommands.size() == scratch.extraCommands.Capacity() &&
         scratch.queueEvents.size() == scratch.queueEvents.Capacity()))) return true;
    if (memguard::IsAudioTagged() || playableServices.PreparedUseActive()) return false;
    return scratch.starts.ConstructThrough(starts) && (!complete ||
        (scratch.transactions.ConstructThrough(scratch.transactions.Capacity()) &&
         scratch.extraCommands.ConstructThrough(scratch.extraCommands.Capacity()) &&
         scratch.queueEvents.ConstructThrough(scratch.queueEvents.Capacity())));
}

bool Engine::PreparePlayablePublicationStorage(bool needsContainerState,
    std::uint32_t independentRoots) noexcept {
    const auto arms = timelineArms.Capacity();
    const auto events = needsContainerState ? immediateActionLane.EventsPerAttempt() : independentRoots;
    if (events > immediateActionLane.EventsPerAttempt()) return false;
    if ((!needsContainerState ||
         (initialFrontierArmPins.size() == arms && initialRootArmPublicationInputs.size() == arms)) &&
        pendingImmediateLaneEventsScratch.size() >= events) return true;
    if (memguard::IsAudioTagged() || playableServices.PreparedUseActive()) return false;
    try {
        if (needsContainerState) {
            initialFrontierArmPins.resize(arms);
            initialRootArmPublicationInputs.resize(arms);
        }
        if (pendingImmediateLaneEventsScratch.size() < events) pendingImmediateLaneEventsScratch.resize(events);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
    return true;
}

bool Engine::PrepareVoiceBindingResolutionStorage(std::uint64_t count) noexcept {
    if (count <= voiceBindingResolutionScratch.size()) return true;
    if (count > UINT32_MAX || memguard::IsAudioTagged() || !AllowNativeBackingAllocation()) return false;
    try {
        if (count > voiceBindingResolutionScratch.size())
            voiceBindingResolutionScratch.resize(static_cast<std::size_t>(count));
        voiceBindingAdmissionScratch.reserve(static_cast<std::size_t>(count));
        voiceBindingPreparationScratch.reserve(static_cast<std::size_t>(count));
    }
    catch (...) { detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::BindingStorage); return false; }
    return true;
}

bool Engine::PrepareInitialFrontierStorage(std::uint32_t count, bool assembling) noexcept {
    if (count <= initialFrontierEvents.size() && count <= initialFrontierRequests.size()) return true;
    if (memguard::IsAudioTagged() || actionPlayScratch.PreparedUseActive() ||
        (initialFrontierWorkspaceOccupied && !assembling)) return false;
    try {
        const auto grow = [count](auto& rows, detail::LogicAllocSite site) {
            if (rows.size() >= count) return;
            detail::CheckedGrow(rows, count, site);
            rows.resize(count);
        };
        grow(initialFrontierEvents, detail::LogicAllocSite::InitialFrontierEvents);
        grow(initialFrontierRequests, detail::LogicAllocSite::InitialFrontierRequests);
        return true;
    } catch (...) {
        detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::EngineStorage);
        return false;
    }
}

bool Engine::PreparePlayableStateStorage(bool needsContainerState,
    std::uint32_t independentRoots, bool needsCurrentHolders) noexcept {
    return PrepareTimelineStartStorage(needsContainerState, independentRoots) &&
        PrepareOriginalPlayableStorage(needsContainerState, independentRoots) &&
        (!needsContainerState || !needsCurrentHolders || PrepareOriginalSingleCurrentStorage()) &&
        (!needsContainerState ||
            (PrepareInitialFrontierStorage(1) &&
             pendingVariableLeafSources.ConstructThrough(timelineArms.Capacity()) &&
             pendingVariableFutureSources.ConstructThrough(timelineArms.Capacity()))) &&
        (!needsContainerState || spatial.PrepareVoiceStorage(std::max(config.InitialRenderVoices(), voices.ConstructedSlotCount()))) &&
        PreparePlayablePublicationStorage(needsContainerState, independentRoots);
}

bool Engine::PreparePlayableServiceDependencies(std::uint32_t required,
    bool requireQueueTiming) noexcept {
    const auto previousStarts = playableStarts.size();
    if (!playableStarts.ConstructThrough(required)) return false;
    for (auto slot = previousStarts; slot < required; ++slot) playableStarts[slot].slot = slot;
    if (!originalPlayableServiceLifetimeHolders.ConstructThrough(required) ||
        !playablePartitions.PrepareStorage(required) ||
        !timelinePool.PrepareImmediateLaneOwnerGates(required) ||
        !initialQueueEntryDecisionOwnersScratch.ConstructThrough(required)) return false;
    if (initialQueueCoordinatorParticipantsScratch.size() < required) {
        if (memguard::IsAudioTagged() || playableServices.PreparedUseActive()) return false;
        try {
            initialQueueCoordinatorParticipantsScratch.resize(required);
        } catch (...) {
            detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::EngineStorage);
            return false;
        }
    }
    if (!requireQueueTiming) return true;
    // One service contributes one selected future. Its source and successor
    // programs contain at most Start/Envelope or Envelope/Stop events.
    const auto programs = std::min<std::uint64_t>(initialQueueTimingProgramsScratch.Capacity(),
        static_cast<std::uint64_t>(required) * EngineQueueProgramBankBody::kProgramCapacity);
    const auto events = std::min<std::uint64_t>(initialQueueTimingEventsScratch.Capacity(),
        programs * EngineQueueProgramBankBody::kEventsPerProgram);
    const auto groups = std::min<std::uint64_t>(initialQueueTimingGroupsScratch.Capacity(),
        static_cast<std::uint64_t>(required) *
            std::tuple_size_v<decltype(EngineQueueServicePayload::queueUnplacedGroupFrames)>);
    return initialQueueTimingProgramsScratch.ConstructThrough(static_cast<std::uint32_t>(programs)) &&
        initialQueueTimingEventsScratch.ConstructThrough(static_cast<std::uint32_t>(events)) &&
        initialQueueTimingGroupsScratch.ConstructThrough(static_cast<std::uint32_t>(groups));
}

auto Engine::PrepareFreePlayableService(bool requireQueueTiming) noexcept -> EnginePlayableServiceRow* {
    const auto free = std::find_if(playableServices.begin(), playableServices.end(), PlayableServiceReusable);
    const auto slot = free == playableServices.end() ? playableServices.size() : free->identity.slot;
    if (slot == UINT32_MAX) return nullptr;
    const auto previous = playableServices.size();
    if (!playableServices.ConstructThrough(slot + 1u,
            [this, requireQueueTiming](std::uint32_t required) noexcept {
                return PreparePlayableServiceDependencies(required,
                    requireQueueTiming || playableServices.HasPreparedBacking());
            })) return nullptr;
    if (!InitializePlayableServiceRows(previous)) return nullptr;
    return &playableServices[slot];
}

bool Engine::PreparePlayableServiceBacking(std::uint32_t count, StableStoragePreparation* out) noexcept {
    std::uint32_t occupiedPrefix = 0;
    for (const auto& row : playableServices)
        if (!PlayableServiceReusable(row)) occupiedPrefix = row.identity.slot + 1u;
    const auto previous = playableServices.size();
    if (!playableServices.PrepareBacking(count, occupiedPrefix, out,
            [this](std::uint32_t required) noexcept {
                return PreparePlayableServiceDependencies(required);
            })) return false;
    if (!InitializePlayableServiceRows(previous) || !PreparePlayableFeatureBacking()) {
        out->Release();
        return false;
    }
    for (auto& row : playableServices) {
        if (!PrepareMemberProgramDirectory(row) || !PreparePlayableMemberDirectory(row)) {
            out->Release();
            return false;
        }
    }
    return true;
}
} // namespace harken
