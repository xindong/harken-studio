#pragma once

#include "../TopologySlotPlan.h"
#include "../action/ActionPlayScratch.h"
#include "../action/ActionState.h"
#include "../action/EntryState.h"
#include "../playback/FrontierState.h"
#include "../playback/InstanceStorage.h"
#include "../playback/PlayableServiceRow.h"
#include "../playback/ServiceStorage.h"
#include "harken/core/ActionCooldownTable.h"
#include "harken/core/ActionFiringTable.h"
#include "harken/core/CapturedTimelineVoiceInstall.h"
#include "harken/core/CommandQueue.h"
#include "harken/core/CompositeCompletionOwnerPool.h"
#include "harken/core/ContainerPlaybackTable.h"
#include "harken/core/CurrentSelection.h"
#include "harken/core/DecisionTable.h"
#include "harken/core/EngineConfig.h"
#include "harken/core/ImmediateActionLane.h"
#include "harken/core/KnownCompletion.h"
#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/MonitorRequest.h"
#include "harken/core/OccurrenceStatePool.h"
#include "harken/core/OriginalImmediateLaneConditionalProjection.h"
#include "harken/core/PlayableInstanceTable.h"
#include "harken/core/QueueContinuationLane.h"
#include "harken/core/QueueRuntime.h"
#include "harken/core/ScheduledTransactionPool.h"
#include "harken/core/TimelineArmTable.h"
#include "harken/core/TimelinePlanner.h"
#include "harken/core/TransitionInstancePool.h"
#include "harken/core/VariableControlRuntime.h"
#include "harken/core/VoiceLedger.h"
#include "harken/media/StreamManager.h"
#include "harken/param/VariableService.h"
#include "harken/render/BuiltinEffects.h"
#include "harken/render/EffectPool.h"
#include "harken/render/MixerLoop.h"
#include "harken/render/OriginalSourceSubmission.h"
#include "harken/render/VoicePool.h"
#include "harken/render/VoiceTimelineSink.h"

namespace harken {
// Logic-thread retarget frontier storage. Buffers are sized once during
// Engine construction and reset in place so retarget preparation never grows
// or places a configured playable-capacity tree on the stack.
struct VariableControlRetargetTreeScratch {
    struct PolicyStorage {
        std::vector<EngineFrontierWorkItem> frontierPolicies;
        explicit PolicyStorage(std::size_t capacity) : frontierPolicies(capacity) {}
    } storage;
    std::uint32_t frontierPolicyCount = 0;
    bool frontierSelectedQueue = false;
    std::vector<PreparedSelectionPlayV1> selectionPlays;
    std::uint32_t selectionPlayCount = 0;
    std::array<SelectionPathNodeV1, kSelectionPathNodeCapacity>
        selectionPath{};
    std::array<std::uint32_t, kSelectionPathNodeCapacity>
        selectedOrdinals{};
    std::uint32_t selectionCount = 0;
    std::vector<PreparedPlayableInstance> nestedInstances;
    std::vector<PlayableInstanceHandle> nestedParents;
    std::vector<std::uint32_t> nestedOrdinals;
    std::vector<PlayableKind> nestedKinds;
    std::array<PreparedVariableControlInstance,
               kMaxKnownScheduleLeaves + 64u>
        nestedVariableControlInstances{};
    std::array<PreparedDecisionReservation,
               kMaxKnownScheduleLeaves + 64u>
        nestedVariableControlDecisions{};
    std::array<PreparedDecisionReservation, kMaxKnownScheduleLeaves + 64u>
        nestedContinuousDecisions{};
    std::array<DecisionToken, kMaxKnownScheduleLeaves + 64u>
        committedNestedContinuousDecisions{};
    std::array<bool, kMaxKnownScheduleLeaves + 64u>
        nestedVariableControlDecisionContinuous{};
    std::array<std::uint32_t, kMaxKnownScheduleLeaves + 64u>
        nestedVariableControlSelectedChildOrdinals{};
    std::array<std::uint32_t, kMaxKnownScheduleLeaves + 64u>
        nestedVariableControlContinuationOrdinals{};
    std::array<VariableControlInstanceToken,
               kMaxKnownScheduleLeaves + 64u>
        committedNestedVariableControls{};
    std::array<EnginePlayableServiceReference, kMaxKnownScheduleLeaves + 64u>
        nestedServices{};
    std::array<DecisionToken, kMaxKnownScheduleLeaves + 64u>
        committedNestedVariableControlDecisions{};
    std::array<BankVersionToken, kMaxKnownScheduleLeaves + 64u>
        nestedVariableControlBanks{};
    std::uint32_t nestedVariableControlCount = 0;
    std::vector<PreparedContainerPlaybackRow> containerRows;
    std::vector<PlayableInstanceHandle> containerInstances;
    std::vector<const ContainerProgramViewV3*> containerPrograms;
    std::vector<PlayableInstanceHandle> containerActiveChildren;
    std::vector<EnginePlayableServiceReference> containerServices;
    std::vector<EngineRetargetQueueOwnerContext> containerQueues;
    PreparedPlayableInstance queueSuccessor{};
    PlayableInstanceHandle queueSuccessorOwner = 0;
    std::uint64_t queueSuccessorOwnerEpoch = 0;
    const ContainerProgramViewV3* queueProgram = nullptr;
    std::uint32_t queueOwnerContainerIndex = UINT32_MAX;
    std::uint32_t queueSuccessorOrdinal = 0;
    LogicCommitSequence selectionTicket = 0;
    std::uint32_t nestedCount = 0;
    std::uint32_t containerCount = 0;
    std::uint32_t committedNestedCount = 0;
    std::uint32_t committedContainerCount = 0;

    explicit VariableControlRetargetTreeScratch(std::size_t capacity = 0)
        : storage(capacity), selectionPlays(kSelectionPathNodeCapacity),
          nestedInstances(capacity),
          nestedParents(capacity),
          nestedOrdinals(capacity),
          nestedKinds(capacity),
          containerRows(capacity),
          containerInstances(capacity),
          containerPrograms(capacity),
          containerActiveChildren(capacity),
          containerServices(capacity),
          containerQueues(capacity) {}

    bool PrepareRows(std::uint32_t rows) noexcept {
        if (nestedCount || containerCount || memguard::IsAudioTagged()) return false;
        try {
            // All columns are idle here. A failed allocation leaves existing cells reusable.
            const auto prepare = [rows](auto& column) {
                if (column.size() >= rows) return;
                detail::LogicAllocCheckpoint(detail::LogicAllocSite::VariableControlRetargetStorage);
                std::remove_reference_t<decltype(column)>(rows).swap(column);
            };
            prepare(nestedInstances);
            prepare(nestedParents);
            prepare(nestedOrdinals);
            prepare(nestedKinds);
            prepare(containerRows);
            prepare(containerInstances);
            prepare(containerPrograms);
            prepare(containerActiveChildren);
            prepare(containerServices);
            prepare(containerQueues);
            return true;
        } catch (...) {
            detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::VariableControlRetargetStorage);
            return false;
        }
    }

    VariableControlRetargetTreeScratch(
        const VariableControlRetargetTreeScratch&) = delete;
    VariableControlRetargetTreeScratch& operator=(
        const VariableControlRetargetTreeScratch&) = delete;
    VariableControlRetargetTreeScratch(
        VariableControlRetargetTreeScratch&&) noexcept = default;
    VariableControlRetargetTreeScratch& operator=(
        VariableControlRetargetTreeScratch&&) noexcept = default;

    void Reset() noexcept {
        for (std::uint32_t index = 0;
             index < selectionPlayCount && index < selectionPlays.size();
             ++index) {
            selectionPlays[index] = {};
        }
        for (std::uint32_t index = 0;
             index < nestedCount && index < nestedInstances.size(); ++index) {
            nestedInstances[index] = {};
        }
        for (std::uint32_t index = 0;
             index < nestedVariableControlCount; ++index) {
            nestedVariableControlInstances[index] = {};
            committedNestedVariableControls[index] = {};
            nestedServices[index] = {};
            committedNestedVariableControlDecisions[index] = {};
            nestedVariableControlDecisions[index] = {};
            nestedContinuousDecisions[index] = {};
            committedNestedContinuousDecisions[index] = {};
            nestedVariableControlDecisionContinuous[index] = false;
            nestedVariableControlSelectedChildOrdinals[index] = 0;
            nestedVariableControlContinuationOrdinals[index] = 0;
            nestedVariableControlBanks[index] = {};
        }
        for (std::uint32_t index = 0;
             index < containerCount && index < containerRows.size(); ++index) {
            containerRows[index] = {};
            containerServices[index] = {};
            containerQueues[index] = {};
        }
        frontierPolicyCount = 0;
        frontierSelectedQueue = false;
        queueSuccessor = {};
        selectionPlayCount = 0;
        queueSuccessorOwner = 0;
        queueSuccessorOwnerEpoch = 0;
        queueProgram = nullptr;
        queueOwnerContainerIndex = UINT32_MAX;
        queueSuccessorOrdinal = 0;
        selectionTicket = 0;
        selectionCount = 0;
        selectionPath = {};
        selectedOrdinals = {};
        nestedCount = 0;
        nestedVariableControlCount = 0;
        containerCount = 0;
        committedNestedCount = 0;
        committedContainerCount = 0;
    }
};

struct EngineActionStopScratch {
    PlayableInstanceHandle publicInstance = 0;
    EnginePlayableServiceRow* row = nullptr;
    PreparedPlayableCancellation cancellation{};
    EnginePreparedAuthoredStop authoredStop{};
    HARKEN_MONITOR_FIELD MonitorControlCause controlCause{};
    PlayableRetirementObserver retirementObserver{};
    std::uint64_t fadeStartFrame = 0;
    std::uint64_t silenceFrame = 0;
    std::uint32_t plannedStepIndex = UINT32_MAX;
    std::uint32_t commandBase = 0;
    std::uint32_t commandCount = 0;
    bool scheduledControl = false;
    bool treeCancellation = false;
    bool treeCancellationRequired = false;
    bool treeObserver = false;
    bool prepared = false;
};

struct EngineNativeQueueMusicCandidate;
struct EngineNativeQueueMusicCandidateDeleter {
    void operator()(EngineNativeQueueMusicCandidate* candidate) const noexcept;
};

struct EngineActionQueueReplacementScratch {
    std::unique_ptr<EngineNativeQueueMusicCandidate, EngineNativeQueueMusicCandidateDeleter> musicCandidate;
    QueuePageConditionalReceiver* oldPageReceiver = nullptr;
    HARKEN_MONITOR_FIELD MonitorControlCause resetCause{};
    EnginePlayableServiceRow* row = nullptr;
    QueueInstanceToken nativeReplacement{};
    DecisionToken nativeMemberDecision{}, nativeSourceDecision{};
    std::uint64_t resetExecuteFrame = 0;
    std::uint32_t resetExecutionOrdinal = 0;
    EngineQueueProgramBank* programBank = nullptr;
    QueueContinuationLane* oldContinuation = nullptr;
    EngineActionPlayScratch* successorTree = nullptr;
    std::vector<EnginePlayableMemberReference> successorMembers;
    StableStoragePreparation successorRelationBacking;
    PreparedTransactionBatch transactions{};
    PreparedDecisionReservation decision{};
    PreparedDecisionReservation successorDecision{};
    EnginePreparedAuthoredStop inheritedStop{};
    PreparedQueueConditionalReplacementV1 conditional{};
    std::array<PreparedScheduleGroupSliceReplacement, 2> groupSlices{};
    ArmGroupToken armGroup{};
    EffectiveQueueState next{};
    KnownCompletionPredicateV1 replacementCompletion{};
    std::vector<CapturedTimelineVoiceInstall> successorVoices;
    std::vector<PlayableRefV1> successorLeaves;
    std::vector<EnginePreparedTimelineVoiceStart> successorStarts;
    OccurrenceToken successorOccurrence{};
    std::vector<OccurrenceToken> successorLeafOccurrences;
    KnownCompletionPredicateV1 successorCompletion{};
    std::vector<KnownCompletionPredicateV1> successorLeafCompletions;
    CompletionOwnerRef successorOwner{};
    CompositeCompletionOwnerToken successorCompositeOwner{};
    EngineOriginalCompositeCompletionPreparation* successorOriginalComposite = nullptr;
    std::vector<std::uint64_t> successorStartFrames;
    std::vector<std::uint32_t> successorLeafEventCounts;
    std::span<TimelineEventPayload> successorPayloads;
    std::span<EventTemplate> successorEvents;
    std::span<TimelineProgramView> successorRuntimes;
    std::span<ProgramView> successorSchedules;
    std::vector<VnVoiceHandle> sourceRenderHandles;
    std::vector<TimelineSemanticTarget> sourceTargets;
    std::vector<TimelineArmToken> sourceArms;
    std::vector<CommandRecord> sourceCommands;
    std::span<TimelineEventPayload> sourcePayloads;
    std::span<EventTemplate> sourceEvents;
    std::vector<std::uint32_t> sourceLeafEventCounts;
    std::span<TimelineProgramView> sourceRuntimes;
    std::span<ProgramView> sourceSchedules;
    std::vector<TimelineArmToken> replacementGroupArms;
    TransitionInstanceToken transition{};
    CompletionOwnerRef oldCompletionOwner{};
    CompletionOwnerRef replacementCompletionOwner{};
    VoiceReleaseObserver retainedCurrentRelease{};
    bool retainsOriginalCurrent = false;
    std::uint32_t currentLedgerSlot = UINT32_MAX;
    std::uint32_t successorEventCount = 1;
    std::uint32_t successorLeafCount = 0;
    std::uint32_t sourceControlCount = 0;
    std::uint32_t sourceEventCount = 0;
    std::uint64_t sourcePhaseFrame = 0;
    std::uint64_t sourceStopFrame = 0;
    std::uint64_t successorZeroWorkCompletionFrame = 0;
    bool naturalEnd = false;
    std::uint16_t groupSliceCount = 0;
    std::uint8_t successorProgramPlane = 0;
    std::uint64_t transitionEndFrame = 0;
    bool sameProgramKey = true;
    bool successorHasZeroWorkCompletion = false;
    bool successorOccurrencePrepared = false;
    bool successorHasContinuation = false;
    bool terminalSound = false;
    bool oldDecisionCommitted = false;
    bool prepared = false;
};

inline std::size_t ActionPreparationSlotCapacity(
    const EngineConfig& config) noexcept {
    return static_cast<std::size_t>(kMaxActionSteps) *
           config.maxTriggerDepth;
}

inline std::size_t QueueContinuationRecordCapacity(
    const EngineConfig& config) {
    if (config.maxScheduledTransactions == 0 ||
        static_cast<std::size_t>(config.maxScheduledTransactions) >
            std::vector<EngineQueueContinuationRecord>{}.max_size()) {
        throw std::length_error("Queue continuation record capacity overflow");
    }
    return config.maxScheduledTransactions;
}

inline std::uint32_t TimelineArmCapacity(const EngineConfig& config) {
    const std::uint64_t total = static_cast<std::uint64_t>(config.InitialRenderVoices()) +
        config.maxScheduledTransactions;
    if (total > UINT32_MAX) {
        throw std::length_error("timeline arm capacity overflow");
    }
    return static_cast<std::uint32_t>(total);
}
} // namespace harken
