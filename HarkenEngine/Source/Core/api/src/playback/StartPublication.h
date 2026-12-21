#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../container/PendingSelectionProof.h"
#include "../container/TraversalPlan.h"
#include "../playback/ChildHandoff.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializedSchedule.h"
#include "VoiceInstallPlan.h"

namespace harken_api {

bool RegisterScheduleSourcePublicationWork(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, bool anchor = false) noexcept;

harken::EnginePlayableServiceRow* PrepareNestedPlayableService(
    harken::Engine& engine, harken::EnginePlayableServiceRow& parent,
    harken::PlayableInstanceHandle owner, std::uint64_t epoch,
    const harken::ContainerProgramViewV3& program) noexcept;

bool PrepareQueueInstanceOwner(harken::Engine& engine, harken::EngineQueueInstanceOwnerContext& context,
    harken::EnginePlayableServiceRow& service, const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& initial, const harken::EffectiveQueueState& resetInitial,
    const harken::RandomQueueSeedContext& seed, bool hasSuccessor,
    harken::EngineActionPlayScratch* checkpointOwner = nullptr,
    QueueActionInitialization action = {}) noexcept;

harken::EnginePlayableServiceRow* NextPendingImmediateEntryService(
    harken::Engine& engine, std::uint32_t* cursor) noexcept;

void TransferFrontierLeafResource(harken::Engine& engine,
                                  harken::EnginePlayableServiceRow& parent,
                                  harken::EnginePlayableServiceRow& child) noexcept;

harken::EnginePlayableServiceRow* ResolvePlainInitialForwardedResource(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& root,
    bool requirePending, bool allowRetiredRetry = false, std::uint64_t stoppedRootEpoch = 0) noexcept;

bool ForwardPlainInitialQueuePending(
    harken::Engine& engine, harken::EnginePlayableServiceRow& parent,
    harken::EnginePlayableServiceRow& resource) noexcept;

void ReplacePlayableMemberReferences(harken::Engine& engine,
    const harken::EnginePlayableMemberReference& old,
    const harken::EnginePlayableMemberReference& next,
    const harken::EnginePlayableServiceRow* aliasOwner = nullptr) noexcept;

harken::ProgramView* ResolveInitialMemberProgram(
    harken::Engine& engine, std::size_t logicalMemberSlot) noexcept;

bool TimelineArmHasStorageReaders(harken::Engine& engine,
    harken::TimelineArmToken arm) noexcept;

bool PlayableMemberStorageHasReaders(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row) noexcept;

bool OrdinaryStartIsUnpublished(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row) noexcept;

bool CaptureOrdinaryUnpublishedStartProof(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept;

bool ServiceOrdinaryUnpublishedStartExit(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept;

const harken::TimelineEventPayload* FindInheritedScheduleTargetFade(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    const harken::EngineActionPlayScratch* privateOwner = nullptr) noexcept;

harken::ProgramView* FreezeQueueProgramWithTargetFade(harken::Engine& engine,
    harken::EngineQueueProgramBank& bank, harken::ProgramView& schedule,
    const harken::TimelineEventPayload* targetFade) noexcept;

bool FreezeInitialOrdinaryProgram(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::EnginePlayableServiceRow& resource, const TimelineVoiceInstallResult& installed,
    harken::PlayableInstanceHandle leaf, std::uint64_t epoch,
    const harken::TimelineEventPayload* targetFade = nullptr) noexcept;

bool BindSinglePlayableProgram(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::EngineQueueProgramBank& bank, std::uint32_t index) noexcept;

const harken::ProgramView& FrozenInitialQueueProgram(
    const harken::EnginePlayableServiceRow& row, std::uint32_t index,
    const harken::ProgramView& mirror) noexcept;

void PublishInitialQueuePrograms(harken::EnginePlayableServiceRow& row) noexcept;

bool ObserveActiveArrivalMembers(
    harken::Engine& engine, const harken::EngineDecisionRetirement& record,
    harken::ArmGroupSnapshot* snapshot) noexcept;

#if HARKEN_ENGINE_DEV
void CapturePlayablePlaybackEnd(harken::Engine& engine, std::uint32_t ledgerSlot,
    std::uint64_t observedAudioSequence = UINT64_MAX) noexcept;
#endif

void ObservePlayablePlayback(harken::Engine& engine, std::uint64_t observedAudioSequence = UINT64_MAX) noexcept;

bool PlayableMemberArmOnsetUnchanged(const harken::Engine& engine,
    const harken::EnginePlayableMemberRecord& record) noexcept;

void ObservePlayableMemberArm(harken::Engine& engine,
    harken::EnginePlayableMemberRecord& record) noexcept;

std::unique_ptr<PreparedScheduleLeaves> AllocatePreparedScheduleLeaves(
    const harken::Engine& engine) noexcept;

bool BindVariableControlRetargetFrontierLeaf(harken::Engine& engine,
    harken::EnginePlayableServiceRow& control, harken::EnginePlayableServiceRow& owner,
    const MaterializedScheduleLeaf& source, const TimelineVoiceInstallResult& installed,
    const harken::ProgramView& schedule, std::size_t logicalSlot) noexcept;

bool ObserveRetargetNestedControllerEntry(harken::Engine& engine,
    const harken::EngineVariableTreeStorage::Controller* controllers, std::uint32_t count,
    const harken::DecisionCommittedSnapshot& decision, std::uint64_t onset,
    std::uint64_t observedAudioSequence, harken::PlayableInstanceHandle enteringRoot) noexcept;

void SnapshotVoiceBindingCatalog(harken::Engine& engine,
    const harken::ResolvedPlayablePropertyCutViewV1& cut) noexcept;

void ServiceInitialVariableControlSideArms(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, harken::VariableControlSide side,
    std::uint64_t observedAudioSequence, bool sourceWaiting,
    const harken::FrontierEntryReceiptRef& entry, bool commitGroup, bool publishArms,
    bool& ready, bool& failed) noexcept;

DirectPendingStartResult PreparePrivateInitialNativePlacement(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept;

bool FilePublishedInitialVariableControlServices(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept;

bool PublishPrivateInitialNativePlacement(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, bool transferOwnership = true) noexcept;

bool IsScheduleSourceAnchorWrapper(const harken::EnginePlayableServiceRow& row) noexcept;

harken::EngineActionPlayScratch* FindPendingPrivateInitialNativeRoot(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept;

harken::EngineActionPlayScratch* FindPendingScheduleAnchorAttempt(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept;

bool HasPendingScheduleAnchorAncestor(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept;

bool RetirePendingScheduleAnchorSources(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept;

bool CancelSourceStartLaneMembers(harken::Engine& engine, harken::EnginePlayableServiceRow& root,
    std::uint64_t onset) noexcept;

void ServiceSourceStartLanes(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    bool cancel = false) noexcept;

DirectPendingStartResult BindAcknowledgedDirectStart(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept;

} // namespace harken_api
