#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../playback/ChildHandoff.h"
#include "../playback/PreparedTimelineStarts.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/NativeTransition.h"
#include "NestedVariableFrontier.h"

namespace harken_api {

bool SetNestedVariableControlPropertyPath(harken::EnginePlayableServiceRow& service,
    const harken::EnginePlayableServiceRow& parent,
    const std::vector<harken::EngineFrontierWorkItem>& policies,
    std::uint32_t policyCount, std::uint32_t policyIndex,
    bool includeSelectedChild = false) noexcept;

bool CancelVariableControlRetargetSubtree(
    harken::Engine& engine, VariableControlRetargetTreeScratch* tree,
    std::array<harken::PreparedPlayableInstance,
               harken::kMaxKnownScheduleLeaves>& leafPrepared) noexcept;

bool CommitVariableControlRetargetSubtree(
    harken::Engine& engine, VariableControlRetargetTreeScratch* tree,
    std::array<harken::PreparedPlayableInstance,
               harken::kMaxKnownScheduleLeaves>& leafPrepared,
    harken::LogicCommitSequence sequence, PreparedTimelineStarts& starts) noexcept;

bool PrepareRetargetNestedDecisions(PreparedTimelineStarts& starts,
    harken::PlayableInstanceHandle root, std::uint64_t onset,
    const VariableControlRetargetTreeScratch& tree) noexcept;

bool PublishInitialVariableControlFrontier(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch,
    harken::DecisionTable::FrontierPublicationProof* publication = nullptr) noexcept;

InitialFrontierPrepareStatus PrepareInitialVariableControlFrontier(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::LogicCommitSequence sequence) noexcept;

bool PublishInitialVariableControlFrontier(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch,
    harken::DecisionTable::FrontierPublicationProof* publication) noexcept;

bool DefersOrdinarySelection(const harken::EnginePlayableServiceRow* row) noexcept;

bool CollectMusicSelectionPublication(harken::Engine& engine, harken::EngineActionPlayScratch& root,
    std::vector<harken::EnginePendingSelectionBatch*>& owners,
    std::vector<harken::PendingSelectionBatchCommitV1>& inputs) noexcept;

bool PrepareMusicSelectionPublication(harken::Engine& engine, harken::EngineActionPlayScratch& root) noexcept;

bool CommitMusicSelectionPublication(harken::Engine& engine, harken::EngineActionPlayScratch& root) noexcept;

bool CanPublishInitialScheduleFrontiers(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, bool individualSelectionCohort = true) noexcept;

bool PublishInitialScheduleFrontiers(harken::Engine& engine,
    harken::EngineActionPlayScratch& root,
    std::size_t publicationCount = 0) noexcept;

bool CompletePrivateInitialNativePages(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept;

bool InitializeNestedVariableControl(
    harken::EnginePlayableServiceRow& service,
    const harken::ContainerProgramViewV3& program, std::uint64_t startFrame) noexcept;

bool ReleaseAncestorVariableMembers(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& retiredChild) noexcept;

bool ServiceScheduleVariableChildren(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept;

void UpdateDiscreteMemberCount(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint32_t count) noexcept;

bool PromoteVariableControlDiscreteRetargetSubtree(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept;

VariableRetargetPrepareStatus PrepareVariableControlRetarget(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& program,
    std::uint64_t observedAudioSequence) noexcept;

bool HasPlayableMemberSource(const harken::Engine& engine,
    const harken::EnginePlayableMemberRecord& record) noexcept;

bool HasPlayableMemberSource(const harken::Engine& engine, std::size_t slot) noexcept;

std::uint64_t PlayableMemberStartSequence(const harken::Engine& engine,
    const harken::EnginePlayableMemberRecord& record) noexcept;

std::uint64_t PlayableMemberStartSequence(const harken::Engine& engine, std::size_t slot) noexcept;

bool CaptureRetiredQueueSourceProof(const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, harken::RetiredQueueSourceProof* proof) noexcept;

bool ObservePlayableSourceLifecycle(const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, harken::TimelineArmObservation* observation,
    const harken::EnginePlayableMemberRecord* resolvedMember = nullptr) noexcept;

void ReanchorOrdinarySoundSuccessor(harken::Engine& engine, harken::EnginePlayableServiceRow& sound,
    const harken::TimelineArmObservation& started) noexcept;

void ReanchorQueueCurrentCompletionFromStart(
    harken::EnginePlayableServiceRow& row,
    const harken::TimelineArmObservation& started) noexcept;

bool CancelVariableScheduleChildren(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

} // namespace harken_api
