#include "../Engine.h"

namespace harken {
auto Engine::ResolvePlayableService(
    EnginePlayableServiceToken token, PlayableInstanceHandle owner,
    std::uint64_t epoch) noexcept -> EnginePlayableServiceRow* {
    if (!token.Valid() || token.slot >= playableServices.size()) return nullptr;
    auto& row = playableServices[token.slot];
    if (row.identity != token || row.quarantined || !row.InvocationValid() ||
        row.ownerInstance != owner || row.ownerEpoch != epoch ||
        !playablePartitions.Owns(row.partition, token)) return nullptr;
    return &row;
}

bool Engine::CapturePendingQueueSourceIdentity(const EnginePlayableServiceRow& member,
    const SourceTerminalRecord& source, EngineTimelineVoiceInstallIdentity* out) noexcept {
    if (out == nullptr || !member.queueTimingPending || !member.InvocationValid() ||
        member.PendingImmediateCohortRoot() == 0 ||
        !actionFirings.BelongsToTree(member.PendingImmediateCohortRoot(), member.Invocation().actionFiring) ||
        !source.occupied || source.controller != member.rootInstance ||
        sourceTerminals.At(playableInstances.SourceRetirementSlot(source.leaf)) != &source ||
        ResolveSourceResourceOwner(source.resourceOwner) != &member ||
        playableInstances.Classify(source.leaf).scheduleEpoch != source.acceptedEpoch) return false;
    EngineTimelineVoiceInstallIdentity install{};
    if (!CaptureTimelineVoiceInstallIdentity(source.render, &install) ||
        install.releaseObserver.slot != source.release.slot ||
        install.releaseObserver.targetSequence != source.release.targetSequence ||
        install.startArm.renderSlot != static_cast<std::uint32_t>(source.render) ||
        install.startArm.renderGeneration != static_cast<std::uint32_t>(source.render >> 32)) return false;
    *out = install;
    return true;
}

bool Engine::ResolvePlayableMember(const EnginePlayableMemberReference& reference,
    EnginePlayableServiceRow** outOwner,
    std::size_t* outSlot) noexcept {
    if (outOwner == nullptr || outSlot == nullptr) return false;
    auto* row = ResolvePlayableService(reference.service);
    if (row == nullptr || row->partition.generation != reference.partitionGeneration ||
        reference.memberOffset >= playableStorage.memberStride ||
        reference.leaf == 0 || reference.leafEpoch == 0) return false;
    const auto slot = playableStorage.MemberBase(row->partition.slot) + reference.memberOffset;
    const auto& member = ReadPlayableMember(slot).completion;
    if (member.leafInstance != reference.leaf || member.leafEpoch != reference.leafEpoch)
        return false;
    *outOwner = row;
    *outSlot = slot;
    return true;
}

bool Engine::ResolvePlayableMemberSlot(std::size_t logicalSlot, std::size_t* physicalSlot) noexcept {
    if (physicalSlot == nullptr || logicalSlot >= PlayableMemberCount()) return false;
    const auto& reference = ReadPlayableMemberReference(logicalSlot);
    if (!reference.service.token.Valid()) {
        *physicalSlot = logicalSlot;
        return true;
    }
    EnginePlayableServiceRow* owner = nullptr;
    return ResolvePlayableMember(reference, &owner, physicalSlot);
}

auto Engine::ResolvePlayableServiceVoice(
    const EnginePlayableServiceRow& row, std::uint32_t index) const noexcept -> const CapturedTimelineVoiceInstall* {
    if (row.usesCapturedScheduleVoices) {
        if (row.usesCapturedVoice || row.capturedScheduleVoices.size() != row.scheduleLeafCount ||
            index >= row.capturedScheduleVoices.size()) return nullptr;
        const auto& voice = row.capturedScheduleVoices[index];
        return voice.Valid() ? &voice : nullptr;
    }
    if (row.usesCapturedVoice)
        return index == 0 && row.capturedVoice.Valid() ? &row.capturedVoice : nullptr;
    if (row.HasFeatureArrays() && index < row.QueuePayload().queueCurrentPrograms.count) {
        const auto* member = const_cast<Engine*>(this)->FindQueueProgramMember(
            row.QueuePayload().queueCurrentProgramBank, row.QueuePayload().queueCurrentPrograms.first + index);
        if (member != nullptr && member->voice.Valid() &&
            (row.scheduleLeafCount > 1 || SameOriginalSingleArm(member->arm, row.arm)))
            return &member->voice;
    }
    if (row.queueMode && index == 0) {
        const auto* member = const_cast<Engine*>(this)->FindPlayableMember(row, 0);
        if (member != nullptr && member->voice.Valid() && SameOriginalSingleArm(member->arm, row.arm))
            return &member->voice;
    }
    if (index >= row.scheduleLeafCount) return nullptr;
    std::size_t offset = index;
    if (row.variableControlIndependentFrontier && index >= row.variableControlDiscreteMemberCount) {
        offset = static_cast<std::size_t>(row.variableControlContinuousMemberOffset) +
            index - row.variableControlDiscreteMemberCount;
    }
    if (offset > (std::numeric_limits<std::size_t>::max)() - row.scheduleStorageBase) return nullptr;
    std::size_t slot = 0;
    if (!ResolvePlayableMemberSlot(row.scheduleStorageBase + offset, &slot) ||
        slot >= PlayableMemberCount() || !ReadPlayableMember(slot).voice.Valid()) return nullptr;
    return &ReadPlayableMember(slot).voice;
}

bool Engine::CapturePlayableMemberReference(EnginePlayableServiceRow& service,
    std::size_t logicalSlot,
    EnginePlayableMemberReference* output) noexcept {
    if (output == nullptr || !playablePartitions.Owns(service.partition, service.identity) ||
        logicalSlot >= PlayableMemberCount()) return false;
    if (ReadPlayableMemberReference(logicalSlot).service.token.Valid()) {
        EnginePlayableServiceRow* owner = nullptr;
        std::size_t physicalSlot = 0;
        if (!ResolvePlayableMember(ReadPlayableMemberReference(logicalSlot), &owner, &physicalSlot))
            return false;
        *output = ReadPlayableMemberReference(logicalSlot);
        return true;
    }
    const auto base = playableStorage.MemberBase(service.partition.slot);
    if (logicalSlot < base || logicalSlot - base >= playableStorage.memberStride) return false;
    const auto& member = ReadPlayableMember(logicalSlot).completion;
    if (member.leafInstance == 0 || member.leafEpoch == 0) return false;
    *output = {{service.identity, service.ownerInstance, service.ownerEpoch, service.invocationGeneration},
        service.partition.generation, static_cast<std::uint32_t>(logicalSlot - base),
        member.leafInstance, member.leafEpoch};
    return true;
}

bool Engine::PrepareTimelineGroupCaptureStorage(std::uint64_t pageGroups, std::uint64_t laneGroups) noexcept {
    pageGroups = std::max<std::uint64_t>(pageGroups, preparedPageGroupCaptures);
    laneGroups = std::max<std::uint64_t>(laneGroups, preparedLaneGroupCaptures);
    const auto capacity = timelineGroupCaptureScratch.Capacity();
    if (pageGroups > capacity || laneGroups > capacity - pageGroups ||
        !timelineGroupCaptureScratch.ConstructThrough(static_cast<std::uint32_t>(pageGroups + laneGroups)))
        return false;
    preparedPageGroupCaptures = static_cast<std::uint32_t>(pageGroups);
    preparedLaneGroupCaptures = static_cast<std::uint32_t>(laneGroups);
    return true;
}

auto Engine::FindPlayableMemberOnset(std::uint32_t recordSlot) noexcept -> EnginePlayableMemberRecord* {
    if (recordSlot >= playableMemberRecords.size()) return nullptr;
    auto& record = playableMemberRecords[recordSlot];
    if (!record.occupied || !record.primaryOwned || !record.service.Valid() ||
        record.service.slot >= playableServices.size() ||
        record.physicalSlot >= PlayableMemberCount()) return nullptr;
    auto& row = playableServices[record.service.slot];
    const auto base = playableStorage.MemberBase(row.partition.slot);
    if (record.physicalSlot < base) return nullptr;
    const auto offset = record.physicalSlot - base;
    if (offset >= playableStorage.memberStride) return nullptr;
    return FindPlayableMember(row, static_cast<std::uint32_t>(offset)) == &record ? &record : nullptr;
}

void Engine::RefreshPlayableMemberOnset(std::size_t slot) noexcept {
    const auto* record = FindPlayableMember(slot);
    if (record == nullptr) return;
    const auto recordSlot = playableMemberRecords.IndexOf(record);
    const auto identity = PlayableMemberOnsetIdentity(recordSlot, *record);
    if (!identity.Valid()) return;
    const auto& member = record->completion;
    const bool pending = (member.source.Valid() || member.resourcesRetired) &&
        member.sourceArmTombstoneSequence == 0;
    const bool recorded = memberOnsets.SetMembership(identity, RuntimeActivitySet::Active,
        pending, [&](MemberOnsetIdentity current) noexcept {
            return current == PlayableMemberOnsetIdentity(current.slot);
        });
    assert(recorded);
    if (!recorded) RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
}

void Engine::RemovePlayableMemberOnset(std::size_t slot) noexcept {
    const auto* record = FindPlayableMember(slot);
    if (record == nullptr) return;
    const auto previous = PlayableMemberOnsetIdentity(playableMemberRecords.IndexOf(record), *record);
    if (previous.Valid()) {
        const bool removed = memberOnsets.SetMembership(previous, RuntimeActivitySet::Active,
            false, [&](MemberOnsetIdentity current) noexcept {
                return current == PlayableMemberOnsetIdentity(current.slot);
            });
        assert(removed);
        if (!removed) RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    }
}

void Engine::SetPlayableMemberCompletion(std::size_t slot, VariableControlMemberCompletion value) noexcept {
    RemovePlayableMemberOnset(slot);
    auto* record = FindPlayableMember(slot);
    if (record == nullptr) {
        assert(value.leafInstance == 0);
        if (value.leafInstance != 0) RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return;
    }
    SetPlayableMemberCompletion(*record, value);
    record->monitorSelection = {};
    RefreshPlayableMemberOnset(slot);
}

auto Engine::AcquireVariableControlRetargetProgram(EnginePlayableServiceToken service) noexcept -> EngineControlProgramRecord* {
    if (!service.Valid()) return nullptr;
    for (auto& record : variableControlRetargetPrograms) {
        if (VariableControlRetargetProgramHasReaders(record)) continue;
        record = {};
        record.service = service;
        record.reserved = true;
        return &record;
    }
    if (!variableControlRetargetPrograms.EmplaceBack()) return nullptr;
    auto& record = variableControlRetargetPrograms[variableControlRetargetPrograms.size() - 1u];
    record.service = service;
    record.reserved = true;
    return &record;
}
} // namespace harken
