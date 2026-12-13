#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "ChildHandoff.h"

namespace harken_api {

VnRuntimeFaultCategory RuntimeFaultForReserveRefusal(harken::ReserveRefusal refusal) noexcept;

struct ImmediateActionPlan;

bool PrepareSharedPlayablePath(
    harken::Engine& engine, harken::PlayableTreeExecutor& executor,
    harken::PlayableInstanceHandle rootInstance,
    std::uint64_t rootScheduleEpoch,
    const std::array<harken::PlayableRefV1,
                     harken::kSelectionPathNodeCapacity>& containers,
    const std::array<const harken::ContainerProgramViewV3*,
                     harken::kSelectionPathNodeCapacity>& programs,
    const std::array<harken::PlayableKind,
                     harken::kSelectionPathNodeCapacity>& childKinds,
    const std::array<std::uint32_t,
                     harken::kSelectionPathNodeCapacity>& loopLimits,
    std::uint32_t containerCount,
    const std::array<harken::MonitorContentIdentity,
                     harken::kSelectionPathNodeCapacity>& childIdentities) noexcept;

harken::SelectionMemoryStatusV1 PrepareSharedSelectionPlay(
    harken::Engine& engine, const harken::SelectionMemoryKeyV1& key,
    const harken::ContainerProgramViewV3* program,
    std::uint64_t worldSemanticFingerprint, VnObjectId rootStableId,
    std::uint64_t callerSeed, std::uint64_t acceptedPostOrdinal,
    std::uint32_t pathCount, const harken::SelectionPathNodeV1* path,
    std::uint32_t occurrenceOrdinal, std::uint64_t ticket,
    std::uint32_t eventIndex, std::uint64_t executeFrame,
    harken::PreparedSelectionPlayV1* prepared,
    std::uint32_t* selectedChildOrdinal,
    std::uint32_t loopIteration = 0,
    const harken::EngineSelectionPreparation& preparation = {},
    std::uint32_t operationIndex = 0) noexcept;

template <typename AuthorityView>
bool ResolveSharedContainerProgram(
    const harken::PlayableExecutionAuthority& authority,
    const AuthorityView& view, const harken::PlayableRefV1& parent,
    const harken::ContainerProgramViewV3** programOut,
    harken::PlayableRefV1* canonicalParent = nullptr) noexcept;

template <typename AuthorityView>
bool ResolveSharedContainerChild(
    const harken::PlayableExecutionAuthority& authority,
    const AuthorityView& view, const harken::PlayableRefV1& parent,
    std::uint32_t childOrdinal,
    const harken::ContainerProgramViewV3** programOut,
    const harken::ContainerChildProgramViewV2** childOut,
    harken::PlayableRefV1* canonicalParent = nullptr,
    harken::PlayableRefV1* canonicalChild = nullptr) noexcept;

const harken::ContainerChildProgramViewV2* FindQueueChild(
    const harken::ContainerProgramViewV3& program,
    std::uint32_t stableChildOrdinal) noexcept;

using harken::PackedMonitorEffectHandle;

bool AbortTimelineArm(harken::Engine& engine, harken::TimelineArmToken token,
    const harken::MonitorControlCause* cause = nullptr);

bool CancelPreparedTimelineVoiceStart(
    harken::Engine& engine,
    harken::EnginePreparedTimelineVoiceStart* prepared,
    const harken::UnpublishedGroupArmCancellationProof* jointCancellation = nullptr) noexcept;

bool CommitPreparedTimelineVoiceStart(
    harken::Engine& engine,
    harken::EnginePreparedTimelineVoiceStart* prepared,
    harken::LogicCommitSequence sequence,
    harken::TimelineArmTable::PreparedCommitProof* armProof = nullptr,
    bool ownerCancelsOnFailure = false,
    harken::VoiceLedger::PreparedCommitProof* ledgerProof = nullptr,
    harken::VoicePool::PreparedCommitProof* voiceProof = nullptr,
    std::array<harken::EffectPoolBank::PreparedCommitProof, harken::kTimelineMaxVoiceEffects>* effectProofs = nullptr) noexcept;

bool CaptureInheritedNaturalClipDeadline(
    harken::Engine& engine, const harken::EnginePlayableServiceRow* service,
    harken::PlayableInstanceHandle instance, harken::EngineNaturalClipDeadline* out,
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr) noexcept;

bool CancelPreparedAuthoredStop(
    harken::Engine& engine, harken::EnginePreparedAuthoredStop& prepared) noexcept;

bool CommitPreparedAuthoredStop(
    harken::Engine& engine, harken::EnginePreparedAuthoredStop& prepared,
    harken::LogicCommitSequence sequence) noexcept;

bool RollbackCommittedTimelineVoiceStart(
    harken::Engine& engine,
    harken::EnginePreparedTimelineVoiceStart* prepared,
    const harken::UnpublishedGroupArmCancellationProof* jointCancellation = nullptr) noexcept;

bool ValidatePreparedSelectionOwner(void* opaque) noexcept;

bool CommitPreparedSelectionOwner(void* opaque,
                                  std::uint64_t ticket) noexcept;

bool CancelPreparedSelectionOwner(void* opaque) noexcept;

harken::MonitorContentIdentity MonitorContentFor(
    const harken::PlayableWorldViewV1& view, const harken::PlayableRefV1& content) noexcept;

harken::MonitorContentIdentity MonitorContentFor(
    const harken::PackPlaybackView& view, const harken::PlayableRefV1& content) noexcept;

void ObservePreparedContent(harken::Engine& engine,
    harken::PlayableTreeExecutor& tree, harken::PlayableInstanceHandle instance,
    const harken::MonitorContentIdentity& identity) noexcept;

void ObservePreparedContent(harken::Engine& engine,
    const harken::PreparedPlayableInstance& instance,
    const harken::MonitorContentIdentity& identity) noexcept;

template <typename AuthorityView, typename LoopLimitFn>
bool PrepareSharedPlayableFrontier(
    harken::Engine& engine, harken::PlayableTreeExecutor& executor,
    const harken::PlayableExecutionAuthority& authority,
    const AuthorityView& view, harken::PlayableRefV1 root,
    const std::uint32_t* selectedOrdinals, std::uint32_t selectedCount,
    harken::PlayableInstanceHandle rootInstance,
    std::uint64_t rootScheduleEpoch, LoopLimitFn&& loopLimitFor,
    std::uint32_t* outContainerCount = nullptr,
    harken::PlayableKind* outLastChildKind = nullptr) noexcept {
    if (rootInstance == 0 || rootScheduleEpoch == 0 ||
        selectedCount > harken::kSelectionPathNodeCapacity ||
        (selectedCount != 0 && selectedOrdinals == nullptr)) {
        return false;
    }
    std::array<harken::PlayableRefV1,
               harken::kSelectionPathNodeCapacity> containers{};
    std::array<const harken::ContainerProgramViewV3*,
               harken::kSelectionPathNodeCapacity> programs{};
    std::array<harken::PlayableKind,
               harken::kSelectionPathNodeCapacity> childKinds{};
    std::array<std::uint32_t,
               harken::kSelectionPathNodeCapacity> loopLimits{};
    std::array<harken::MonitorContentIdentity, harken::kSelectionPathNodeCapacity> childIdentities{};
    std::uint32_t containerCount = 0;
    harken::PlayableRefV1 current = root;
    for (std::uint32_t index = 0;
         index < selectedCount &&
         current.kind == harken::PlayableKindV1::Container; ++index) {
        if (containerCount >= containers.size()) return false;
        const harken::ContainerProgramViewV3* program = nullptr;
        const harken::ContainerChildProgramViewV2* child = nullptr;
        harken::PlayableRefV1 canonicalParent{};
        harken::PlayableRefV1 canonicalChild{};
        if (!ResolveSharedContainerChild(
                authority, view, current, selectedOrdinals[index], &program,
                &child, &canonicalParent, &canonicalChild) ||
            program == nullptr || child == nullptr) {
            return false;
        }
        if (child->playable.kind != harken::PlayableKindV1::Container &&
            child->playable.kind != harken::PlayableKindV1::Track &&
            child->playable.kind != harken::PlayableKindV1::Segment &&
            child->playable.kind != harken::PlayableKindV1::Sound) {
            return false;
        }
        containers[containerCount] = canonicalParent;
        childIdentities[containerCount] = MonitorContentFor(view, canonicalChild);
        programs[containerCount] = program;
        childKinds[containerCount] =
            child->playable.kind == harken::PlayableKindV1::Container
                ? harken::PlayableKind::Container
                : child->playable.kind == harken::PlayableKindV1::Track
                    ? harken::PlayableKind::Track
                    : child->playable.kind == harken::PlayableKindV1::Segment
                        ? harken::PlayableKind::Segment
                        : harken::PlayableKind::Sound;
        loopLimits[containerCount] =
            static_cast<std::uint32_t>(loopLimitFor(canonicalParent.stableId));
        if (outLastChildKind != nullptr) {
            *outLastChildKind = childKinds[containerCount];
        }
        ++containerCount;
        current = canonicalChild;
    }
    if (outContainerCount != nullptr) *outContainerCount = containerCount;
    ObservePreparedContent(engine, executor, rootInstance, MonitorContentFor(view, root));
    if (containerCount == 0) return true;
    return PrepareSharedPlayablePath(
        engine, executor, rootInstance, rootScheduleEpoch, containers,
        programs, childKinds, loopLimits, containerCount, childIdentities);
}

} // namespace harken_api
