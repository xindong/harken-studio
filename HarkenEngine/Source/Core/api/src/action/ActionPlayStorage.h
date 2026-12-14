#pragma once

#include "../BusEffectSettings.h"
#include "../BusFilterSettings.h"
#include "../EngineFrontierOwnerLedger.h"
#include "../EnginePendingSelectionBatch.h"
#include "../playback/FrontierState.h"
#include "../playback/InstanceStorage.h"
#include "../playback/ServiceStorage.h"
#include "../schedule/ScheduleState.h"
#include "ActionState.h"
#include "EntryState.h"
#include "harken/core/ActionCooldownTable.h"
#include "harken/core/ActionDeferredRecordTable.h"
#include "harken/core/ActionFiringTable.h"
#include "harken/core/ActionSeekTable.h"
#include "harken/core/ArmGroupTable.h"
#include "harken/core/AuthoredStopFence.h"
#include "harken/core/CommandQueue.h"
#include "harken/core/CompositeCompletionOwnerPool.h"
#include "harken/core/ContainerPlaybackTable.h"
#include "harken/core/CurrentSelection.h"
#include "harken/core/DecisionTable.h"
#include "harken/core/DeferredIntentPool.h"
#include "harken/core/EngineConfig.h"
#include "harken/core/ImmediateActionLane.h"
#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/OccurrenceStatePool.h"
#include "harken/core/OriginalImmediateLaneConditionalProjection.h"
#include "harken/core/PackComposition.h"
#include "harken/core/PlayableInstanceTable.h"
#include "harken/core/QueueRuntime.h"
#include "harken/core/ScheduledTransactionPool.h"
#include "harken/core/SourceCursorMirror.h"
#include "harken/core/StableSlotStorage.h"
#include "harken/core/StreamSeekHandoffTable.h"
#include "harken/core/TimelineArmTable.h"
#include "harken/core/TransitionInstancePool.h"
#include "harken/core/VariableControlRuntime.h"
#include "harken/core/VariableSliceTable.h"
#include "harken/core/VoiceLedger.h"
#include "harken/media/StreamManager.h"
#include "harken/param/VariableService.h"
#include "harken/render/BuiltinEffects.h"
#include "harken/render/BusTree.h"
#include "harken/render/EffectPool.h"
#include "harken/render/MixerLoop.h"
#include "harken/render/OriginalSourceSubmission.h"
#include "harken/render/VoicePool.h"
#include "harken/render/VoiceTimelineSink.h"

namespace harken {
struct EngineActionPlayStorage {
    struct InitialSelectionContext {
        SelectionPendingBatchIdentityV1 identity{};
        EngineSelectionPreparation preparation{};
        std::uint64_t attemptGeneration = 0;
        std::uint64_t executeFrame = 0;
        std::array<std::uint32_t, kSelectionPathNodeCapacity> materializedOrdinals{};
        std::array<SelectionPathNodeV1, kSelectionPathNodeCapacity> prefix{};
        std::uint32_t prefixCount = 0;
        bool prefixSealed = false;

        static bool EventBegin(std::uint32_t executionOrdinal, std::uint32_t* out) noexcept {
            constexpr auto capacity = kSelectionPathNodeCapacity;
            if (out == nullptr || executionOrdinal > (UINT32_MAX - (capacity - 1u)) / capacity)
                return false;
            *out = executionOrdinal * capacity;
            return true;
        }
        bool BoundFor(std::uint64_t generation) const noexcept {
            return generation != 0 && attemptGeneration == generation && identity.ticket != 0;
        }
        bool SealPrefix(std::uint64_t generation, const SelectionPathNodeV1* path,
            std::uint32_t count) noexcept {
            if (!BoundFor(generation) || prefixSealed || count > prefix.size() ||
                (count != 0 && path == nullptr)) return false;
            if (count != 0) std::copy_n(path, count, prefix.begin());
            prefixCount = count;
            prefixSealed = true;
            return true;
        }
        SelectionMemoryStatusV1 IssueBatch(SelectionMemoryTableV1& table,
            EnginePendingSelectionBatch& owner, std::uint64_t generation,
            PreparedSelectionPlayV1* const* prepared, std::uint32_t count) const noexcept {
            if (!BoundFor(generation) || preparation.mode != EngineSelectionPreparationMode::PendingInitial ||
                preparation.replacementOwner != nullptr || count > materializedOrdinals.size())
                return SelectionMemoryStatusV1::InvalidInput;
            return owner.Issue(table, identity, prepared, count, executeFrame, materializedOrdinals.data());
        }
    } initialSelection;
    EngineFrontierAttemptToken selectionProducer{};
    // A cropped music path can consume more selections than its tree depth.
    // These tokens remain private until one pending producer takes ownership.
    struct MusicSelectionOperations {
        std::vector<PreparedSelectionPlayV1> prepared;
        std::vector<std::uint32_t> ordinals;
        std::vector<std::uint64_t> frames;
        std::vector<PreparedSelectionPlayV1*> members;
        std::uint32_t count = 0;
        bool enabled = false;

        bool PrepareNext() noexcept {
            if (!enabled || count == UINT32_MAX || memguard::IsAudioTagged()) return false;
            const auto size = count + 1u;
            try {
                detail::CheckedGrow(prepared, size, detail::LogicAllocSite::ActionPlayContainerStorage);
                detail::CheckedGrow(ordinals, size, detail::LogicAllocSite::ActionPlayContainerStorage);
                prepared.resize(size);
                ordinals.resize(size);
                detail::CheckedGrow(frames, size, detail::LogicAllocSite::ActionPlayContainerStorage);
                frames.resize(size);
            } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
            return !prepared[count].Valid();
        }
        bool PrepareMembers() noexcept {
            if (!enabled || count != prepared.size() || count != ordinals.size() || count != frames.size() ||
                memguard::IsAudioTagged()) return false;
            try {
                detail::CheckedGrow(members, count, detail::LogicAllocSite::ActionPlayContainerStorage);
                members.resize(count);
            } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
            for (std::uint32_t index = 0; index < count; ++index) {
                if (!prepared[index].Valid()) return false;
                members[index] = &prepared[index];
            }
            return true;
        }
        bool HasPreparedTokens() const noexcept {
            return std::any_of(prepared.begin(), prepared.end(),
                [](const auto& token) { return token.Valid(); });
        }
        bool CancelPrepared(SelectionMemoryTableV1& table) noexcept {
            for (auto it = prepared.rbegin(); it != prepared.rend(); ++it)
                if (it->Valid() && table.CancelPreparedPlay(&*it) != SelectionMemoryStatusV1::Ok) return false;
            return true;
        }
        void Reset() noexcept {
            assert(!HasPreparedTokens());
            prepared.clear();
            ordinals.clear();
            frames.clear();
            members.clear();
            count = 0;
            enabled = false;
        }
    } musicSelection;
    std::vector<EngineMusicQueuePosition> musicQueuePositions;
    EnginePendingSelectionBatch initialSelectionBatch;
    std::vector<EnginePendingSelectionBatch*> musicPublicationOwners;
    std::vector<PendingSelectionBatchCommitV1> musicPublicationCommits;
    struct InitialSelectionCensusAssociation {
        EngineImmediateEntryAttempt* attempt = nullptr;
        ActionFiringHandle root = 0;
        std::uint64_t generation = 0;
        std::uint32_t index = UINT32_MAX;
        bool Empty() const noexcept { return attempt == nullptr && root == 0 && generation == 0 && index == UINT32_MAX; }
    } initialSelectionCensus;
    std::uint32_t containerNodeCapacity = 0;
    std::uint32_t containerMemberCapacity = 0;
    std::uint32_t containerChildCapacity = 0;
    std::vector<EnginePendingVariableReplacementTop> pendingVariableReplacementTops;
    std::vector<EnginePendingVariableReplacementLeaf> pendingVariableReplacementLeaves;
    std::vector<EnginePendingVariableReplacementTopologyNode> pendingVariableReplacementNodes;
    std::vector<std::uint32_t> pendingVariableReplacementLeafNodes;
    std::vector<std::uint32_t> pendingVariableReplacementLeafTops;
    std::vector<PreparedPlayableInstance> variableControlOuterPathChildren;
    std::vector<PreparedContainerPlaybackRow> variableControlOuterPathContainerRows;
    std::vector<std::uint32_t> variableControlNestedPrefixOrdinals;
    std::vector<SelectionPathNodeV1> variableControlNestedPrefixPath;
    std::vector<PreparedVariableControlInstance> variableControlNestedVariableControls;
    std::vector<EnginePlayableServiceReference> variableControlNestedServices;
    std::vector<PreparedDecisionReservation> variableControlNestedDecisions;
    std::vector<std::uint32_t> variableControlNestedSelectedChildOrdinals;
    std::vector<std::uint32_t> variableControlNestedContinuationOrdinals;
    std::vector<PlayableInstanceHandle> variableControlLeafHandles;
    std::vector<std::uint64_t> variableControlLeafEpochs;
    std::vector<EnginePreparedDecisionOwnerContext> variableControlNestedDecisionOwnerContexts;
    std::vector<EnginePreparedVariableControlOwnerContext> variableControlNestedOwnerContexts;
    bool containerStoragePrepared = false;
    explicit EngineActionPlayStorage(std::uint32_t nodeCapacity =
        kMaxKnownScheduleLeaves + 64u + kSelectionPathNodeCapacity + 1u,
        std::uint32_t memberCapacity = 0,
        std::uint32_t laneMetadataCapacity = kMaxKnownScheduleLeaves,
        const EngineFrontierOwnerLedger::Limits* ownerLimits = nullptr,
        bool needsContainerState = true)
          : containerNodeCapacity(nodeCapacity), containerMemberCapacity(memberCapacity),
            containerChildCapacity(ownerLimits != nullptr ? nodeCapacity : 0u),
            privateInitialVcLaneCapacity(laneMetadataCapacity),
            queueRoleCapacity(nodeCapacity),
            playableTreeExecutor(std::in_place, nodeCapacity, false) {
        if (ownerLimits != nullptr) ownerLedger.Initialize(*ownerLimits, 2u);
        if (needsContainerState && !PrepareContainerStorage()) throw harken::detail::LogicPreparationFailure{};
    }
    bool FitsControlTree(std::uint32_t rows) const noexcept {
        return rows <= containerChildCapacity && rows <= playableTreeExecutor->ReservationCapacity() &&
            rows <= ownerLedger.DomainCapacity(FrontierOwnerKind::Mode);
    }
    bool PrepareControlChildren(std::uint32_t count) noexcept {
        if (count <= containerChildCapacity) return true;
        if (memguard::IsAudioTagged()) return false;
        try {
            const auto prepare = [count](auto& column) {
                detail::CheckedGrow(column, count, detail::LogicAllocSite::ActionPlayContainerStorage);
                column.resize(count);
            };
            prepare(variableControlChildren);
            prepare(variableControlScheduleOwned);
            prepare(variableControlChildKinds);
            prepare(variableControlLeafChildren);
            prepare(variableControlContainerRows);
            prepare(variableControlNestedParentIndices);
            prepare(variableControlNestedPathOrdinals);
            prepare(variableControlNestedModes);
            containerChildCapacity = count;
            return true;
        } catch (...) {
            detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::ActionPlayContainerStorage);
            return false;
        }
    }
    bool PrepareQueueLinks(std::uint32_t count) noexcept {
        if (count <= queueRoleCapacity && queueFutureAttempts.size() >= count && queueFutureOwners.size() >= count)
            return true;
        if (phase != EngineFrontierAttemptPhase::Free || memguard::IsAudioTagged()) return false;
        try {
            const auto grow = [count](auto& column) {
                if (column.size() >= count) return;
                detail::CheckedGrow(column, count, detail::LogicAllocSite::ActionPlayContainerStorage);
                column.resize(count);
            };
            // Only idle storage can move. Active owners keep their callback addresses until reset.
            grow(queueFutureAttempts);
            grow(queueFutureOwners);
            queueRoleCapacity = std::max(queueRoleCapacity, count);
            return true;
        } catch (...) {
            detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::ActionPlayContainerStorage);
            return false;
        }
    }
    bool PrepareContainerStorage() noexcept {
        if (containerStoragePrepared) return true;
        if (memguard::IsAudioTagged()) return false;
        try {
            const auto grow = [](auto& column, std::uint32_t count) {
                if (column.size() >= count) return;
                detail::CheckedGrow(column, count, detail::LogicAllocSite::ActionPlayContainerStorage);
                column.resize(count);
            };
            grow(variableControlRollbackEdges, containerMemberCapacity);
            grow(pendingInitialVcRetirement, containerMemberCapacity);
            grow(pendingInitialVcRows, containerMemberCapacity);
            grow(retiredInitialVcArms, containerMemberCapacity);
            grow(queueFutureAttempts, containerNodeCapacity);
            grow(queueFutureOwners, containerNodeCapacity);
            grow(frontierPolicies, containerNodeCapacity);
            grow(initialControlSlices, 2u * containerNodeCapacity);
            grow(initialFrontierSides, 2u * containerNodeCapacity);
            grow(initialFrontierParticipants, 2u * containerNodeCapacity);
            grow(nestedContinuousDecisions, containerNodeCapacity);
            grow(nestedContinuousDecisionOwners, containerNodeCapacity);
            grow(variableControlChildren, containerChildCapacity);
            grow(variableControlScheduleOwned, containerChildCapacity);
            grow(variableControlChildKinds, containerChildCapacity);
            grow(variableControlLeafChildren, containerChildCapacity);
            grow(variableControlContainerRows, containerChildCapacity);
            grow(variableControlNestedParentIndices, containerChildCapacity);
            grow(variableControlNestedPathOrdinals, containerChildCapacity);
            grow(variableControlNestedModes, containerChildCapacity);
            // Independent Sound roots use the service row, not nested service contexts.
            // This column grows once from empty; retained context addresses never move.
            grow(frontierServices, containerNodeCapacity);
            grow(pendingVariableReplacementTops, kMaxKnownScheduleLeaves);
            grow(pendingVariableReplacementLeaves, kMaxKnownScheduleLeaves);
            grow(pendingVariableReplacementNodes, 2u * kMaxKnownScheduleLeaves + 1u);
            grow(pendingVariableReplacementLeafNodes, kMaxKnownScheduleLeaves);
            grow(pendingVariableReplacementLeafTops, kMaxKnownScheduleLeaves);
            grow(variableControlOuterPathChildren, kSelectionPathNodeCapacity);
            grow(variableControlOuterPathContainerRows, kSelectionPathNodeCapacity);
            grow(variableControlNestedPrefixOrdinals, kSelectionPathNodeCapacity);
            grow(variableControlNestedPrefixPath, kSelectionPathNodeCapacity);
            grow(variableControlNestedVariableControls, kMaxKnownScheduleLeaves + 64u);
            grow(variableControlNestedServices, kMaxKnownScheduleLeaves + 64u);
            grow(variableControlNestedDecisions, kMaxKnownScheduleLeaves + 64u);
            grow(variableControlNestedSelectedChildOrdinals, kMaxKnownScheduleLeaves + 64u);
            grow(variableControlNestedContinuationOrdinals, kMaxKnownScheduleLeaves + 64u);
            grow(variableControlLeafHandles, kMaxKnownScheduleLeaves);
            grow(variableControlLeafEpochs, kMaxKnownScheduleLeaves);
            grow(variableControlNestedDecisionOwnerContexts, kMaxActionVariableControlOwnerTokens);
            grow(variableControlNestedOwnerContexts, kMaxActionVariableControlOwnerTokens);
            if (!playableTreeExecutor->PrepareStorage() ||
                !ownerLedger.PrepareStorage(ownerLedger.Capacity())) return false;
            // No container consumer borrows these columns before full preparation.
            // Retain completed columns across refusal; ready backing never moves.
            containerStoragePrepared = true;
            return true;
        } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
    }
    enum class VariableControlRollbackStage : std::uint8_t {
        None,
        Captured,
        ParentReleased,
    };
    struct VariableControlRollbackEdge {
        std::size_t logicalSlot = 0;
        EnginePlayableMemberReference reference{};
        EnginePlayablePartitionToken childPartition{};
        bool detached = false;
    };
    struct OrdinaryDeferredRollbackOwner {
        DeferredIntentToken poolToken{};
        ActionDeferredRecordToken recordToken{};
        ActionFiringHandle firing = 0;
        PackPartitionLease targetLease{};
        EnginePlayableServiceToken service{};
        EnginePlayablePartitionToken partition{};
        std::uint64_t invocationGeneration = 0;
        std::uint64_t startFrame = 0;
        bool active = false;
        bool allowFinalization = false;
        bool rowReleased = false;
        bool recordOwnsLease = false;
        bool leaseReleased = false;
        bool poolReleased = false;
        bool recordFinalized = false;
        bool firingCountDischarged = false;
        bool fault = false;
    } ordinaryDeferredRollback{};
    struct DeferredContainerOwner {
        enum class LeaseDisposition : std::uint8_t {
            RecordOwns,
            RowOwns,
            Released,
        };
        DeferredIntentToken poolToken{};
        ActionDeferredRecordToken recordToken{};
        ActionFiringHandle firing = 0;
        std::uint32_t stepIndex = 0;
        PackPartitionLease targetLease{};
        EnginePlayableServiceToken service{};
        EnginePlayablePartitionToken partition{};
        std::uint64_t invocationGeneration = 0;
        std::uint64_t attemptGeneration = 0;
        std::uint64_t earliestFrame = 0;
        std::uint64_t stoppingBlockerFrame = 0;
        FrontierEntryReceiptRef stoppingEntry{};
        ScheduleGroupSliceIdentity stoppingMember{};
        ScheduleGroupSliceIdentity stoppingPrimary{};
        ScheduleUnpublishedRetirementToken unpublishedRetirement{};
        LeaseDisposition lease = LeaseDisposition::RecordOwns;
        bool active = false;
        bool fault = false;
        bool rollbackRequested = false;
        bool retryRequested = false;
        bool retryApplied = false;
        bool allowFinalization = false;
        bool resourcesReleased = false;
        bool leaseReleased = false;
        bool poolReleased = false;
        bool recordFinalized = false;
        bool firingCountDischarged = false;
        bool unpublishedWitnessed = false;
        bool unpublishedBindingsReleased = false;
        bool unpublishedActivationReconciled = false;
        bool unpublishedGroupsRetired = false;
        bool unpublishedFrontierEventRemoved = false;
        bool unpublishedDecisionTransferred = false;
        bool publishedTreeTransferred = false;
        bool publishedLedgerTransferred = false;
        bool stoppingBlockerHeld = false;
    } deferredContainerOwner{};
    // Authored metadata only until moved into the real aggregate service.
    std::unique_ptr<EngineScheduleAggregateState> scheduleAggregatePlan;
    std::unique_ptr<EngineScheduleAttemptChildren> scheduleChildren;
    PreparedPlayableInstance* schedulePreparedRoot = nullptr;
    OriginalPreparingInvocationStorage originalInvocationStorage;
    OriginalPendingVariableProducerRetention originalPendingVariableProducer;
    OriginalWorldNoPackPreparation originalWorldNoPackPreparation;
    EngineOriginalPackIdentityLease originalPackLease;
    std::uint64_t originalPackLeaseGeneration = 0;
    ActionDeferredRecordToken originalDeferredPackRecord{};
    EngineFrontierAttemptPhase phase = EngineFrontierAttemptPhase::Free;
    std::uint64_t generation = 0;
    VariableServiceV1* initialVariableService = nullptr;
    VariableReadCutRef initialVariableCut{};
    EngineFrontierAttemptToken rollbackSuccessor{};
    VariableControlRollbackStage variableControlRollbackStage = VariableControlRollbackStage::None;
    bool variableControlRollbackSnapshotCaptured = false;
    std::uint32_t variableControlRollbackEdgeCount = 0;
    EnginePlayableServiceReference variableControlRollbackParent{};
    EnginePlayablePartitionToken variableControlRollbackParentPartition{};
    std::vector<VariableControlRollbackEdge> variableControlRollbackEdges;
    std::vector<TimelineArmTable::PendingImmediateRetirementInput>
        pendingInitialVcRetirement;
    std::vector<TimelineArmTable::Row*> pendingInitialVcRows;
    TimelineArmTable::UnpublishedPendingRetirementProof initialVcRetirementProof{};
    FrontierEntryReceiptRef initialVcRetirementEntry{};
    ScheduleGroupSliceIdentity initialVcRetirementPrimary{};
    bool initialVcRetirementDecisionsOpen = false;
    bool initialVcUnboundRetirementConsumed = false;
    std::vector<TimelineArmToken> retiredInitialVcArms;
    std::uint32_t privateInitialVcLaneCapacity = 0;
    std::vector<ImmediateLaneMemberManifest> privateInitialVcLaneMembers;
    std::vector<ImmediateLaneAcceptedPrivateGroup> privateInitialVcLaneGroups;
    struct PrivateInitialVcArmPreparation {
        TimelineArmTable::PreparedCommitInput input{};
        EnginePlayableServiceReference queue{};
        EnginePlayablePartitionToken partition{};
        std::uint64_t rootGeneration = 0;
        std::uint32_t logicalOrdinal = UINT32_MAX;
    };
    std::vector<PrivateInitialVcArmPreparation> privateInitialVcArmPreparations;
    std::uint32_t retiredInitialVcArmCount = 0;
    std::uint64_t retiredInitialVcAttemptGeneration = 0;
    std::uint64_t initialVcExactCommandAttemptGeneration = 0;
    std::uint32_t initialVcExactCommandCount = 0;
    EngineFrontierOwnerLedger ownerLedger;
    EngineFrontierOwnerBatch ownerBatch;
    std::vector<EngineFrontierServiceOwnerContext> frontierServices;
    std::uint32_t queueRoleCapacity = 0;
    EngineQueueRoleDirectory frontierQueues;
    std::vector<EngineFrontierAttemptToken> queueFutureAttempts;
    std::vector<EngineQueueFutureAttemptOwnerContext> queueFutureOwners;
    std::vector<EngineFrontierWorkItem> frontierPolicies;
    std::vector<CommittedScheduleGroupSlice> initialControlSlices;
    std::vector<EngineInitialFrontierSide> initialFrontierSides;
    std::vector<DecisionParticipantRef> initialFrontierParticipants;
    std::vector<PreparedDecisionReservation> nestedContinuousDecisions;
    std::vector<EnginePreparedDecisionOwnerContext> nestedContinuousDecisionOwners;
    std::vector<PreparedPlayableInstance> variableControlChildren;
    std::vector<std::uint8_t> variableControlScheduleOwned;
    std::vector<PlayableKind> variableControlChildKinds;
    std::vector<PreparedPlayableInstance> variableControlLeafChildren;
    std::vector<PreparedContainerPlaybackRow> variableControlContainerRows;
    std::vector<std::uint16_t> variableControlNestedParentIndices;
    std::vector<std::uint32_t> variableControlNestedPathOrdinals;
    std::vector<std::uint8_t> variableControlNestedModes;
    // Destroy the executor before the cap vectors it borrows.
    std::optional<PlayableTreeExecutor> playableTreeExecutor;
};
} // namespace harken
