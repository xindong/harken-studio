#pragma once

#include "../playback/ServiceLifetime.h"

#include "../PlayableRuntime.h"
#include "../TopologySlotPlan.h"
#include "../playback/InstanceStorage.h"
#include "../playback/ServiceStorage.h"
#include "harken/core/CurrentSelection.h"
#include "harken/core/DecisionTable.h"
#include "harken/core/ImmediateActionLane.h"
#include "harken/core/KnownCompletion.h"
#include "harken/core/MusicPlaybackTimeline.h"
#include "harken/core/OriginalImmediateLaneConditionalProjection.h"
#include "harken/core/PlayableInstanceTable.h"
#include "harken/core/QueueRuntime.h"
#include "harken/core/RuntimeWorkIndex.h"
#include "harken/core/ScheduledTransactionPool.h"
#include "harken/core/TimelineArmTable.h"
#include "harken/core/TransitionInstancePool.h"
#include "harken/core/VariableControlRuntime.h"
#include "harken/param/VariableService.h"
#include "harken/render/BusTree.h"
#include "harken/render/OriginalSourceSubmission.h"
#include "harken/render/VoicePool.h"

namespace harken {
struct EngineMusicLeaf;
struct EngineMusicTree;
struct EngineMusicSession;

struct EngineNaturalClipDeadline {
    OccurrenceToken occurrence{};
    std::uint64_t occurrenceEpoch = 0;
    std::uint64_t arrangingEpoch = 0;
    std::uint64_t frame = UINT64_MAX;
    bool Empty() const noexcept {
        return occurrence.slot == 0 && occurrence.generation == 0 &&
            occurrenceEpoch == 0 && arrangingEpoch == 0 && frame == UINT64_MAX;
    }
};

enum class NaturalClipStartStatus : std::uint8_t { Unbounded, WithinClip, Ended, Invalid };

struct EngineScheduleChildPropertyContext {
    PlayableRefV1 propertyRoot{};
    std::vector<std::uint32_t> ordinals;
    std::vector<VnObjectId> trackIds;
    std::vector<SelectionPathNodeV1> typedPrefix;
};

struct EngineSourceExit {
    struct Voice {
        FrontierSourceExitVoice binding{};
        VoiceReleaseObserver release{};
        bool initial = false;
    };
    FrontierSourceExit control{};
    QueuePageConditionalReceiver queueReceiver;
    EngineQueueChainFuture queueChain;
    std::unique_ptr<EngineOwnedQueueFutureFiling> queueFollowingFiling;
    ScheduleGroupSliceIdentity targetAdmission{};
    DecisionFuturePin sourceAdmissionLifetime{};
    ScheduleGroupReaderPin sourceAdmissionReader{};
    DecisionFuturePin lifetime{};
    ScheduleGroupReaderPin reader{};
    bool cancellationAccepted = false;
    std::vector<std::unique_ptr<Voice>> voices;
    std::vector<FrontierSourceExitVoice*> initialVoices;
};

struct EngineScheduleTargetFade {
    CurveLUT curve{};
    TimelineEventPayload payload{};
};

struct EngineScheduleAggregateState;
struct EngineScheduleSourceCohort;
struct EngineScheduleCohortSource {
    std::uint16_t memberIndex = UINT16_MAX;
    OriginalSourceLifetimePin source;
    VoicePool::OriginalSourceBodyLifetimePin body;
    TimelineArmToken arm{};
    VoiceReleaseObserver release{};
    std::uint64_t sourceIdentity = 0;
    std::unique_ptr<EngineScheduleSourceRetention> retention;
};

struct EngineScheduleAggregateChild {
    // Owned by the tree. Records and leaf identities outlive voice retirement.
    EngineMusicLeaf* musicLeaf = nullptr;
    PlayableRefV1 content{};
    std::uint64_t startOffsetFrames = 0;
    std::uint64_t endOffsetFrames = UINT64_MAX;
    std::uint32_t stableLeafOrdinal = 0;
    std::uint32_t loopIteration = 0;
    std::uint64_t queueSelectionVersion = 0;
    OccurrenceToken queueRetiringOccurrence{};
    CompositeCompletionOwnerToken queueCompletionOwner{};
    OccurrenceToken queueCompletionLeaf{};
    KnownCompletionPredicateV1 queueLeafCompletion{};
    VnVoiceHandle queueCompletionRender = 0;
    bool QueueCompletionReleased() const noexcept {
        return queueRetiringOccurrence.generation == 0 && !queueCompletionOwner.Valid() &&
            queueCompletionLeaf.generation == 0;
    }
    std::uint64_t sourceOffsetFrames = 0;
    ScheduleTimeKindV1 scheduleTimeKind = ScheduleTimeKindV1::AbsoluteNanoseconds;
    std::int64_t scheduleMicrosPerQuarter = 0;
    std::int64_t scheduleEntryPosition = 0;
    std::optional<MusicPlaybackTimeline> scheduleMusicWindow;
    std::uint64_t scheduleMusicIteration = 0;
    std::uint64_t scheduleMusicSourceOffset = 0;
    EnginePlayableServiceReference service{};
    std::optional<VariableControlSide> variableControlSide;
    EngineScheduleChildPropertyContext properties;
    EngineNaturalClipDeadline naturalClipDeadline{};
    std::vector<std::unique_ptr<EngineSourceExit>> sourceExits;
    std::unique_ptr<EngineScheduleTargetFade> targetFade;
    PlayableTerminalOutcome outcome{};
    PlayableControlReason reason = PlayableControlReason::None;
    bool logicalComplete = false;
    bool resourcesReleased = false;
    bool replacedBeforeOnset = false;
    bool lifecycleOwned = false;
    bool pendingEntry = false;
    bool musicFromEntry = false;
    EngineScheduleSourceCohort* sourceCohort = nullptr;
    EnginePlayableServiceReference sourceCohortFailureOwner{};
    std::uint32_t sourceCohortSide = UINT32_MAX;
    std::uint16_t sourceCohortMember = UINT16_MAX;
    std::unique_ptr<EngineScheduleAggregateState> preparedOrdinary;
};

// Keep the borrowed pending entry stable. Published children live in the parent's
// schedule records and advance in playback order, even if several finish in one block.
struct EngineOrdinaryChildHandoff {
    std::uint64_t callerSeed = 0;
    std::uint64_t acceptedPostOrdinal = 0;
    EngineScheduleAggregateChild entry;
    SelectionDeltaRefV1 selection{};
    PlayableInstanceHandle predecessor = 0;
    std::uint64_t predecessorEpoch = 0;
    std::vector<EnginePlayableServiceReference> published;
    std::size_t withdrawFrom = SIZE_MAX;
};

struct EngineMusicScheduleBatch {
    // These records never move after a preparation owner borrows one.
    std::vector<EngineScheduleAggregateChild> children;
    std::uint64_t iteration = 0;
};

struct EngineMusicTreeState {
    std::shared_ptr<EngineMusicTree> tree;
    // Stable storage for later entries, including overlapping instances.
    std::vector<std::unique_ptr<EngineMusicScheduleBatch>> batches;
};

struct EngineMusicQueuePosition {
    VnObjectId container{};
    std::uint64_t fingerprint = 0;
    EngineScheduleChildPropertyContext path;
    std::vector<std::uint64_t> ancestry;
    QueueCheckpointKey checkpoint{};
    EffectiveQueueState initial{};
    EffectiveQueueState resetInitial{};
    RandomQueueSeedContext seed{};
    TransitionFadeV1 incomingFade{};
    std::uint64_t sourceOffsetFrames = 0;
    bool musicFromEntry = false;
    bool checkpointLoaded = false;
    bool exhausted = false;
};

struct EngineMusicScheduleState {
    MusicPlaybackTimeline timeline{};
    std::vector<EngineMusicQueuePosition> queueBaselines;
    TempoSegment tempo{};
    ClockKernel clock;
    MarkerIndex markers;
    EngineScheduleChildPropertyContext prefix;
    std::vector<std::unique_ptr<EngineMusicScheduleBatch>> batches;
    std::uint64_t sourceOffsetFrames = 0;
    std::uint64_t nextIteration = 1;
    std::uint64_t nextPassOffsetFrames = 0;
    std::uint64_t finalEndOffsetFrames = UINT64_MAX;
    std::uint64_t inheritedEndOffsetFrames = UINT64_MAX;
    bool finalPassMaterialized = false;
};

struct EngineTrackRepeatState {
    EngineScheduleChildPropertyContext prefix;
    std::vector<std::unique_ptr<EngineMusicScheduleBatch>> batches;
    ScheduleTimeKindV1 timeKind = ScheduleTimeKindV1::AbsoluteNanoseconds;
    std::int64_t microsPerQuarter = 0;
    std::int64_t entryPosition = 0;
    std::uint64_t sourceOffsetFrames = 0;
    std::uint64_t nextIteration = 1;
    std::uint64_t nextPassOffsetFrames = 0;
    std::uint64_t finalEndOffsetFrames = 0;
    std::uint64_t inheritedEndOffsetFrames = UINT64_MAX;
    std::uint32_t playCount = 1;
    bool finalPassMaterialized = false;
};

struct EngineOrdinaryScheduleState {
    bool selectAtSoundOnset = false;
    std::uint32_t replacementIteration = UINT32_MAX;
    std::uint64_t replacementOffset = 0;
    EngineScheduleChildPropertyContext prefix;
    std::vector<std::unique_ptr<EngineMusicScheduleBatch>> batches;
    std::uint64_t callerSeed = 0;
    std::uint64_t acceptedPostOrdinal = 0;
    std::uint64_t nextOffsetFrames = 0;
    std::uint64_t inheritedEndOffsetFrames = UINT64_MAX;
    std::uint32_t loopLimit = 1;
    std::uint32_t plannedSelections = 0;
    std::uint8_t mode = 0;
    EngineScheduleAggregateChild* tail = nullptr;
    EngineScheduleAggregateChild* unpublished = nullptr;
    std::uint64_t candidateNextOffsetFrames = 0;
    std::uint32_t candidatePlannedSelections = 0;
    bool candidateAwaitingChildEnd = false;
    bool candidateExhausted = false;
    bool awaitingChildEnd = false;
    bool exhausted = false;
};

struct EngineScheduleSourceSide {
    std::uint32_t memberCount = 0;
    PreparedDecisionReservation prepared;
    OriginalDecisionLifetimePin original;
    DecisionToken decision{};
    ArmGroupToken arms{};
    CommittedScheduleGroupSlice page;
    ScheduleGroupSliceIdentity identity{};
    std::vector<EngineScheduleAggregateChild*> children;
    std::vector<EngineScheduleCohortSource> sources;
    std::vector<TimelineArmToken> members;
    std::vector<DecisionParticipantRef> participants;
};

struct EngineFrontierAttemptToken {
    std::uint32_t slot = UINT32_MAX;
    std::uint64_t generation = 0;
    bool Valid() const noexcept { return slot != UINT32_MAX && generation != 0; }
};

struct EngineScheduleSourceMember {
    EngineScheduleAggregateChild* child = nullptr;
    EnginePlayableServiceReference parent{};
    std::unique_ptr<EngineScheduleSourceRetention> retention;
};

enum class EngineScheduleSourceServicePhase : std::uint8_t { Idle, Collecting, Settling, Publishing };

struct EngineScheduleSourceServiceWork {
    EnginePlayableServiceReference service{};
    std::size_t depth = 0;
};

struct EngineScheduleSourceCohort {
    EnginePlayableServiceReference owner{};
    EnginePlayablePartitionToken partition{};
    TransportEpoch transport = kInvalidTransportEpoch;
    LogicCommitSequence sequence = 0;
    std::uint64_t onsetOffset = 0;
    std::uint64_t onset = 0;
    PreparedDecisionReservation prepared;
    OriginalDecisionLifetimePin original;
    DecisionToken decision{};
    ArmGroupToken arms{};
    CommittedScheduleGroupSlice page;
    FrontierActivationDescriptor descriptor{};
    std::vector<EngineScheduleSourceMember> children;
    std::vector<std::unique_ptr<EngineScheduleSourceSide>> sides;
    std::vector<EngineFrontierAttemptToken> nativeAttempts;
    std::unique_ptr<EngineScheduleSourceRetention> retention;
    PlayableControlReason failure = PlayableControlReason::None;
    bool sealed = false;
    bool published = false;
    bool cancelling = false;
    bool retired = false;
    bool bindingsReleased = false;
};

struct EngineScheduleAggregateState {
    // Prepared to the real clip count; membership is immutable after publication.
    std::vector<EngineScheduleAggregateChild> children;
    std::vector<std::unique_ptr<EngineScheduleSourceCohort>> sourceCohorts;
    std::unique_ptr<EngineMusicTreeState> musicTree;
    std::unique_ptr<EngineMusicScheduleState> music;
    std::unique_ptr<EngineTrackRepeatState> trackRepeat;
    std::unique_ptr<EngineOrdinaryScheduleState> ordinary;
    std::uint64_t zeroWorkCompletionOffsetFrames = 0;
    bool hasZeroWorkCompletion = false;
    std::uint64_t completionOrdinal = 0;
    PlayableControlReason failureReason = PlayableControlReason::None;
    bool committed = false;
    bool parentNotified = false;
    bool cancellationRequested = false;
    bool sourceScopeMayAppend = false;

    template<class Visitor>
    bool VisitChildren(Visitor&& visitor) {
        for (auto& child : children) if (!visitor(child)) return false;
        if (musicTree != nullptr)
            for (auto& batch : musicTree->batches)
                for (auto& child : batch->children) if (!visitor(child)) return false;
        if (music != nullptr)
            for (auto& batch : music->batches)
                for (auto& child : batch->children) if (!visitor(child)) return false;
        if (trackRepeat != nullptr)
            for (auto& batch : trackRepeat->batches)
                for (auto& child : batch->children) if (!visitor(child)) return false;
        if (ordinary != nullptr)
            for (auto& batch : ordinary->batches)
                for (auto& child : batch->children) if (!visitor(child)) return false;
        return true;
    }

    template<class Visitor>
    bool VisitChildren(Visitor&& visitor) const {
        for (const auto& child : children) if (!visitor(child)) return false;
        if (musicTree != nullptr)
            for (const auto& batch : musicTree->batches)
                for (const auto& child : batch->children) if (!visitor(child)) return false;
        if (music != nullptr)
            for (const auto& batch : music->batches)
                for (const auto& child : batch->children) if (!visitor(child)) return false;
        if (trackRepeat != nullptr)
            for (const auto& batch : trackRepeat->batches)
                for (const auto& child : batch->children) if (!visitor(child)) return false;
        if (ordinary != nullptr)
            for (const auto& batch : ordinary->batches)
                for (const auto& child : batch->children) if (!visitor(child)) return false;
        return true;
    }

    bool ChildrenReleased() const noexcept {
        return VisitChildren([](const auto& child) noexcept {
            return child.resourcesReleased && child.naturalClipDeadline.Empty() && child.sourceExits.empty() &&
                child.QueueCompletionReleased();
        });
    }
};

struct EngineNativeEntryDependency {
    FrontierEntryPrerequisiteKind kind = FrontierEntryPrerequisiteKind::QueueSignal;
    EnginePlayableServiceReference parentService{};
    EnginePlayablePartitionToken parentPartition{};
    std::uint64_t invocationGeneration = 0;
    FrontierEntryReceiptRef entry{};
    ScheduleGroupSliceIdentity primary{};
    ScheduleGroupSliceIdentity member{};
    DecisionFuturePin coordinatorPin{};
    ScheduleGroupReaderPin primaryPin{};
    ScheduleGroupReaderPin memberPin{};
    std::unique_ptr<FrontierAppliedSignalDependency> appliedSignal;
    bool entryBound = false;
};

struct EngineSourceStartLane {
    ImmediateLaneHandle lane{};
    OriginalImmediateLaneAttemptLifetimePin original;
    OriginalSourceLifetimePin source;
    TimelineArmToken sourceArm{};
    std::uint64_t onset = 0;
};
} // namespace harken
