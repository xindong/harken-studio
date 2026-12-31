// Internal engine object behind the C API. This header is not installed; the
// test harness and the future host include it directly to reach the null
// backend's pump (the public API stays narrow — spec section 16 drives blocks
// with a test clock, not with public entry points).
#ifndef HARKEN_API_ENGINE_H
#define HARKEN_API_ENGINE_H

#include <source_location>

#include "BusEffectSettings.h"
#include "BusFilterSettings.h"
#include <harken/ObjectId.h>
#include "DeviceBackend.h"
#include "GameOutputStartup.h"
#include "HostBackend.h"
#include "EngineFrontierOwnerLedger.h"
#include "EnginePendingSelectionBatch.h"
#include "EngineNativeVoiceSide.h"
#include "EngineQueueScheduleStorage.h"
#include "PlayableRuntime.h"
#include "TopologySlotPlan.h"
#include "TraceSeam.h"
#include "PackLogicStore.h"
#include "MonitorEmitterRegistry.h"
#include "harken/render/OriginalSourceSubmission.h"
#include "PreparedSingleCurrentOriginBundle.h"

#include "harken/core/ChannelLayout.h"
#include "harken/core/ActionFiringTable.h"
#include "harken/core/ActionSeekTable.h"
#include "harken/core/StreamSeekHandoffTable.h"
#include "harken/core/ActionDeferredRecordTable.h"
#include "harken/core/ActionCooldownTable.h"
#include "harken/core/CapturedTimelineVoiceInstall.h"
#include "harken/core/AuthoredStopFence.h"
#include "harken/core/CommandQueue.h"
#include "harken/core/CpuClock.h"
#include "harken/core/CurrentSelection.h"
#include "harken/core/EngineConfig.h"
#include "harken/core/MeterBlockRing.h"
#include "harken/core/NotificationQueue.h"
#include "harken/core/LogRing.h"
#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/KnownCompletion.h"
#include "harken/core/MusicPlaybackTimeline.h"
#include "harken/core/Random.h"
#include "harken/core/SnapshotBuffer.h"
#include "harken/core/SourceCursorMirror.h"
#include "harken/core/DeferredIntentPool.h"
#include "harken/core/OccurrenceStatePool.h"
#include "harken/core/PackComposition.h"
#include "harken/core/CompositeCompletionOwnerPool.h"
#include "harken/core/PlayableInstanceTable.h"
#include "harken/core/ContainerPlaybackTable.h"
#include "harken/core/QueueRuntime.h"
#include "harken/core/VariableControlRuntime.h"
#include "harken/core/VariableControlGrid.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/core/ProgramGenerationRegistry.h"
#include "harken/core/ScheduledTransactionPool.h"
#include "harken/core/StableSlotStorage.h"
#include "harken/core/RuntimeWorkIndex.h"
#include "harken/core/DecisionTable.h"
#include "harken/core/ArmGroupTable.h"
#include "harken/core/TimelineArmTable.h"
#include "harken/core/TimelineExecutor.h"
#include "harken/core/ImmediateActionLane.h"
#include "harken/core/OriginalImmediateLaneConditionalProjection.h"
#include "harken/core/PrivateSelectedQueueFutureCalendar.h"
#include "harken/core/QueueContinuationLane.h"
#include "harken/core/PrivateOriginalQueueGroupClockProof.h"
#include "harken/core/TimelinePlanner.h"
#include "harken/core/TransitionInstancePool.h"
#include "harken/core/TransportEpochOwner.h"
#include "harken/core/VariableSliceTable.h"
#include "harken/core/VoiceLedger.h"
#include "harken/core/VoiceManager.h"
#include "harken/media/PcmRegistry.h"
#include "harken/media/PackTable.h"
#include "harken/media/StreamManager.h"
#include "harken/param/BindingTable.h"
#include "harken/param/BusTargetStore.h"
#include "harken/param/EffectParamTargetStore.h"
#include "harken/param/EmitterTable.h"
#include "harken/param/MeterProbe.h"
#include "harken/param/ParamSystem.h"
#include "harken/param/ParamTargetTable.h"
#include "harken/param/PropertyPublisher.h"
#include "harken/param/Spatializer.h"
#include "harken/param/VariableService.h"
#include "harken/render/BuiltinEffects.h"
#include "harken/render/BusTree.h"
#include "harken/render/DynamicRoute.h"
#include "harken/render/EffectPool.h"
#include "harken/render/MixerLoop.h"
#include "harken/render/NullBackend.h"
#include "harken/render/TopologyPlan.h"
#include "harken/render/VoicePool.h"
#include "harken/media/VorbisDecoder.h"
#include "harken/render/VoiceTimelineSink.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <set>
#include <vector>

#include "harken/core/MonitorRequest.h"

#include "playback/ExecutionAuthority.h"
#include "control/VoiceState.h"
#include "playback/InstanceStorage.h"
#include "playback/ServiceStorage.h"
#include "schedule/ScheduleState.h"
#include "playback/PlayableServiceRow.h"
#include "action/EntryState.h"
#include "schedule/TimelineService.h"
#include "action/ActionState.h"
#include "playback/FrontierState.h"
#include "action/ActionPlayStorage.h"
#include "action/ActionPlayScratch.h"
#include "container/RetargetStorage.h"

namespace harken {
struct Engine;

struct ProjectGenerationReservationDomainV1 {
    Engine* liveEngine = nullptr;
    std::uint64_t epoch = 1;
    bool live = true;
};


struct EngineHandleGenerationFloors {
    std::uint32_t voice = 0;
    std::uint32_t emitter = 0;
    std::uint32_t pack = 0;
    std::uint32_t playable = 0;
};

struct Engine {
    // Outlives every preparation that holds physical relation backing.
    GrowingRowStorage<EnginePlayableMemberRelation> memberRelations;
    // The logic owner keeps mixer workspace for delayed sounds until their
    // firing retires. Ordinary starts prepare any extra workspace before play.
    std::uint64_t heldRenderScratch = 0;
    std::uint32_t borrowedRenderScratch = 0;
    std::uint32_t freeMemberRelation = UINT32_MAX;
    std::uint32_t occupiedMemberRelations = 0;
    using OriginalPlayableServicePackDuty = harken::OriginalPlayableServicePackDuty;
    using OriginalPlayableServiceLifetimePin = harken::OriginalPlayableServiceLifetimePin;
    using OriginalPlayableServiceLifetimeHolder = harken::OriginalPlayableServiceLifetimeHolder;
    struct OriginalPendingOrdinarySelectionHolder {
        Engine* engine = nullptr;
        EngineActionPlayStorage* storage = nullptr;
        std::uint64_t generation = 0;
        EnginePlayableServiceReference reference{};
        OriginalPendingVariableProducerRetention::Pin producer;
        OriginalPlayableServiceLifetimePin service;
        OriginalPlayableServiceLifetimePin resource;
        EnginePlayableServiceReference resourceReference{};
        PlayableInstanceTable::OriginalLifetimePin root;
        OriginalSourceLifetimePin source;
        VoicePool::OriginalSourceBodyLifetimePin body;
        TimelineArmToken arm{};
        VoiceReleaseObserver release{};
        OriginalSourceSubmissionRegistry::PendingInstalledSourceRetirementReceipt retirement;
        EngineActionPlayScratch::NativeVoiceSide nativeReplacement;
        CapturedTimelineVoiceInstall replacementVoice;
        ParamSystem::BackingPreparation nativeBindingBacking;
        StableStoragePreparation nativeVoiceBacking;
        VoiceLedger::BackingPreparation nativeLedgerBacking;
        HARKEN_MONITOR_FIELD VoiceLedger::MonitorSelectionBacking nativeMonitorBacking;
        StableSlotStorage<EngineActionPlayScratch>::Preparation nativePlayBacking;
        StableStoragePreparation nativeMemberBacking;
        StableStoragePreparation nativeRelationBacking;
        StableStoragePreparation nativeProgramBacking;
        EngineQueueScheduleStorage::Preparation nativeScheduleBacking;
        EngineFrontierAttemptToken replacement{};
        std::array<EnginePlayableServiceReference, kSelectionPathNodeCapacity> retiredServices{};
        std::uint32_t retiredServiceCount = 0;
        PlayableInstanceHandle retiredChild = 0;
        std::uint64_t retiredChildEpoch = 0;
        bool sourceRetired = false;
        bool accepted = false;

        bool Empty() const noexcept {
            return engine == nullptr && storage == nullptr && generation == 0 && !reference.Valid() &&
                !producer.Valid() && !service.Valid() && !resource.Valid() && !resourceReference.Valid() &&
                !root.Valid() && !source.Valid() &&
                !body.Valid() && !arm.Valid() && !release.Valid() && !retirement.Valid() &&
                nativeReplacement.Empty() && !replacementVoice.HasStorage() && !nativeBindingBacking.Valid() &&
                !nativeVoiceBacking.Valid() && nativeLedgerBacking.Empty() &&
#if HARKEN_ENGINE_DEV
                // In the release edition the no-op monitor backing is always valid.
                !nativeMonitorBacking.Valid() &&
#endif
                !nativePlayBacking.Valid() &&
                !nativeMemberBacking.Valid() && !nativeRelationBacking.Valid() &&
                !nativeProgramBacking.Valid() && !nativeScheduleBacking.Valid() &&
                !replacement.Valid() && retiredServiceCount == 0 && retiredChild == 0 &&
                retiredChildEpoch == 0 && !sourceRetired && !accepted;
        }
    };

    struct NativeReplacementSlot {
        EngineActionPlayScratch::NativeVoiceSide side;
        EngineFrontierAttemptToken borrower{};
        std::uint32_t producerOrdinal = UINT32_MAX;
        std::uint32_t capacity = 0;
    };

    struct QueueRoleReservationSlot {
        enum class State : std::uint32_t { Available, Borrowed, Consumed };
        EngineQueueRoleDirectory directory;
        std::vector<EngineActionPlayScratch::PendingVariableReplacementControl> controls;
        std::vector<ScheduleGroupSliceIdentity> groups;
        std::vector<EngineActionPlayScratch::PendingVariableReplacementQueueLane> lanes;
        QueueCheckpointTable::BackingPreparation checkpoints;
        EngineFrontierAttemptToken borrower{};
        std::uint32_t capacity = 0;
        std::uint32_t controlCapacity = 0;
        State state = State::Available;
        std::size_t LaneCapacity() const noexcept {
            return std::min<std::size_t>(capacity, EngineActionPlayScratch::kPendingVariableReplacementQueueCapacity);
        }
        std::size_t GroupCapacity() const noexcept { return controlCapacity + 1u + 4u * LaneCapacity(); }
        bool ReplacementStorageEmpty() const noexcept {
            return controls.empty() && groups.empty() && lanes.empty() && !checkpoints.Valid();
        }
        bool ReplacementStorageComplete() const noexcept {
            return controlCapacity >= 2u &&
                controlCapacity <= EngineActionPlayScratch::kPendingVariableReplacementControlCapacity &&
                controls.size() == controlCapacity && groups.size() == GroupCapacity() && lanes.size() == LaneCapacity() &&
                checkpoints.Valid();
        }
    };

    struct OriginalPendingVariableGroupHolder;
    struct PendingVariableSelectionSnapshot {
        std::array<ContinuousGridWeight, 64> weights{};
        DiscreteGridSelection discrete{};
        std::uint32_t weightCount = 0;
        bool discreteMatched = false;
    };
    struct PendingVariableGroupChild {
        CapturedTimelineVoiceInstall capture;
        TimelineVoiceInstallDesc voice{};
        PlayableRefV1 leaf{};
        std::uint32_t frontierPolicyIndex = UINT32_MAX;
        std::uint32_t authoredChildOrdinal = 0;
        WeightSegmentV1 weight{};
        std::uint64_t authoredOffset = 0;
        VariableControlSide side = VariableControlSide::Discrete;
        std::uint32_t topIndex = UINT32_MAX;
    };
    using DeferredTreeWidths = std::multiset<std::uint32_t>;
    struct PreparedTreeWidth {
        DeferredTreeWidths* widths = nullptr;
        DeferredTreeWidths::iterator widthEntry;
        std::uint32_t width = 0;
        ~PreparedTreeWidth() {
            if (widths != nullptr) widths->erase(widthEntry);
        }
    };
    struct NativeRuntimeBacking : PreparedTreeWidth {
        struct RootInitialArms {
            EnginePlayableServiceToken service{};
            EngineVariableInitialArms arms;
        };
        struct RootMemberWeights {
            EnginePlayableServiceToken service{};
            EngineVariableMemberWeights weights;
        };
        std::vector<RootMemberWeights> rootMemberWeights;
        std::vector<EngineVariableMemberWeights> memberWeights;
        std::vector<RootInitialArms> rootInitialArms;
        std::vector<EngineVariableInitialArms> initialArms;
        std::vector<EngineActionPlayScratch*> reprepareProducers;
        // Producers are reselected serially. Retain one prepared workspace so
        // captured playback paths never multiply on nested service stacks.
        std::vector<PendingVariableGroupChild> reprepareLeaves;
        std::vector<PendingVariableSelectionSnapshot> selections;
        std::vector<EngineActionPlayScratch*> publicationProducers;
        std::vector<EngineActionPlayScratch*> publicationChildren;
        std::vector<OriginalPendingVariableGroupHolder*> publicationOwners;
        DecisionTable::BackingPreparation decisions;
        CompositeCompletionOwnerPool::BackingPreparation completions;
        StableStoragePreparation voices;
        VoiceLedger::BackingPreparation ledger;
        HARKEN_MONITOR_FIELD VoiceLedger::MonitorSelectionBacking monitor;
        SelectionMemoryTableV1::BackingPreparation selectionHistory;
        StableStoragePreparation arms;
        ArmGroupTable::BackingPreparation groups;
        ScheduledTransactionPool::ImmediateLaneBackingPreparation laneGroups;
        StableStoragePreparation laneEntries;
        StableStoragePreparation laneAttempts;
        StableStoragePreparation instances;
        StableStoragePreparation services;
        StableSlotStorage<EngineActionPlayScratch>::Preparation actionPlays;
        StableStoragePreparation memberPrograms;
        StableStoragePreparation members;
        StableStoragePreparation relations;
        StableStoragePreparation queueFutures;
        StableStoragePreparation transitions;
        StableStoragePreparation queueBanks;
        EngineQueueScheduleStorage::Preparation queueSchedules;
        QueueInstanceTable::BackingPreparation queues;
        QueueCheckpointTable::BackingPreparation checkpoints;
        VariableServiceV1::ReadCutBackingPreparation readCuts;
        StableStoragePreparation queueOrigins;
        EffectPoolBank::BackingPreparation effects;
        ParamSystem::BackingPreparation bindings;
    };
    NativeRuntimeBacking* nativeRuntimeBackingInUse = nullptr;
    struct NativeRuntimeBackingUse {
        std::array<StableStoragePreparedUse, 8> columns;
        CompositeCompletionOwnerPool::PreparedUse composites;
        VoiceLedger::BackingUse ledger;
        HARKEN_MONITOR_FIELD VoiceLedger::MonitorSelectionUse monitor;
        SelectionMemoryTableV1::BackingUse selectionHistory;
        ArmGroupTable::PreparedUse groups;
        ScheduledTransactionPool::ImmediateLaneBackingUse laneGroups;
        StableSlotStorage<EngineActionPlayScratch>::PreparedUse actionPlays;
        StableStoragePreparedUse memberPrograms;
        StableStoragePreparedUse members;
        StableStoragePreparedUse relations;
        StableStoragePreparedUse queueFutures;
        StableStoragePreparedUse transitions;
        StableStoragePreparedUse queueBanks;
        EngineQueueScheduleStorage::PreparedUse queueSchedules;
        QueueInstanceTable::BackingUse queues;
        QueueCheckpointTable::BackingUse checkpoints;
        VariableServiceV1::ReadCutBackingUse readCuts;
        EffectPoolBank::BackingUse effects;
        ParamSystem::PreparedUse bindings;
        Engine& owner;
        NativeRuntimeBacking* previous;
        NativeRuntimeBackingUse(Engine& engine, NativeRuntimeBacking* backing) noexcept
            : columns{backing == nullptr ? StableStoragePreparedUse{} : backing->decisions.Use(), Use(backing, 7), Use(backing, 8),
                      Use(backing, 9), Use(backing, 10), Use(backing, 11), Use(backing, 12), Use(backing, 13)},
              composites(engine.compositeCompletionOwners, backing == nullptr ? nullptr : &backing->completions),
              ledger(backing == nullptr ? VoiceLedger::BackingUse{} : backing->ledger.Use()),
              monitor(backing == nullptr ? VoiceLedger::MonitorSelectionUse{} : backing->monitor.Use()),
              selectionHistory(backing == nullptr ? SelectionMemoryTableV1::BackingUse{} : backing->selectionHistory.Use()),
              groups(engine.armGroups, backing == nullptr ? nullptr : &backing->groups),
              laneGroups(engine.timelinePool, backing == nullptr ? nullptr : &backing->laneGroups),
              actionPlays(backing == nullptr ? StableSlotStorage<EngineActionPlayScratch>::PreparedUse{}
                  : backing->actionPlays.Use()),
              memberPrograms(backing == nullptr ? StableStoragePreparedUse{}
                  : backing->memberPrograms.Use()),
              members(backing == nullptr ? StableStoragePreparedUse{}
                  : backing->members.Use()),
              relations(backing == nullptr ? StableStoragePreparedUse{} : backing->relations.Use()),
              queueFutures(backing == nullptr ? StableStoragePreparedUse{} : backing->queueFutures.Use()),
              transitions(backing == nullptr ? StableStoragePreparedUse{} : backing->transitions.Use()),
              queueBanks(backing == nullptr ? StableStoragePreparedUse{}
                  : backing->queueBanks.Use()),
              queueSchedules(backing == nullptr ? EngineQueueScheduleStorage::PreparedUse{}
                  : backing->queueSchedules.Use()),
              queues(backing == nullptr ? nullptr : &backing->queues),
              checkpoints(backing == nullptr ? QueueCheckpointTable::BackingUse{} : backing->checkpoints.Use()),
              readCuts(backing == nullptr ? VariableServiceV1::ReadCutBackingUse{}
                  : backing->readCuts.Use()),
              effects(EffectPoolBank::UseBacking(backing == nullptr ? nullptr : &backing->effects)),
              bindings(engine.params, backing == nullptr ? nullptr : &backing->bindings),
              owner(engine), previous(std::exchange(engine.nativeRuntimeBackingInUse, backing)) {}
        ~NativeRuntimeBackingUse() { owner.nativeRuntimeBackingInUse = previous; }
    private:
        static StableStoragePreparedUse Use(NativeRuntimeBacking* backing, std::uint32_t index) noexcept {
            if (backing == nullptr) return {};
            if (index == 7u) return backing->voices.Use();
            if (index == 8u) return backing->queueOrigins.Use();
            if (index == 9u) return backing->laneEntries.Use();
            if (index == 10u) return backing->laneAttempts.Use();
            if (index == 12u) return backing->services.Use();
            if (index == 13u) return backing->instances.Use();
            return backing->arms.Use();
        }
    };
    struct OriginalPendingVariableLeafSource {
        enum class Domain : std::uint8_t { Unbound, Current, QueueFuture };
        OriginalSourceLifetimePin source;
        VoicePool::OriginalSourceBodyLifetimePin body;
        TimelineArmToken arm{};
        VnVoiceHandle sourceIdentity = 0;
        ProgramGeneration programGeneration = 0;
        PlayableInstanceHandle parent = 0;
        std::uint64_t preparedStartFrame = 0;
        VoiceReleaseObserver physicalRelease{};
        OriginalPendingVariableGroupHolder* group = nullptr;
        VariableReadCutRef cut{};
        std::uint32_t leafIndex = UINT32_MAX;
        Domain domain = Domain::Unbound;
        bool Empty() const noexcept { return !source.Valid() && !body.Valid() && group == nullptr; }
    };
    struct OriginalPendingVariableFutureSource {
        OriginalPendingVariableGroupHolder* group = nullptr;
        EnginePlayableServiceReference service{};
        EnginePlayablePartitionToken partition{};
        QueueInstanceToken queue{};
        TimelineArmToken arm{};
        ParentAudioGroupRef parentGroup{};
        std::uint16_t memberIndex = UINT16_MAX;
        std::uint32_t ordinal = UINT32_MAX;
        VnVoiceHandle sourceIdentity = 0;
        ProgramGeneration programGeneration = 0;
        PlayableInstanceHandle parent = 0;
        std::uint64_t epoch = 0;
        std::uint64_t preparedStartFrame = 0;
        VoiceReleaseObserver release{};
        OriginalSourceSubmissionRegistry::PendingInstalledSourceRetirementReceipt retirement;
        bool retained = false;
        bool Empty() const noexcept { return group == nullptr && !retirement.Valid() && !retained; }
    };
    struct OriginalPendingVariableQueueNativeOrigin {
        enum class RecordKind : std::uint8_t { None, Continuation, Future, Singleton };
        enum class Role : std::uint8_t { Primary, Current, Successor };
        OriginalPendingVariableGroupHolder* group = nullptr;
        EnginePlayableServiceReference service{};
        EnginePlayablePartitionToken partition{};
        QueueInstanceToken queue{};
        ScheduleGroupSliceIdentity identity{};
        OriginalQueueFutureGroupScope scope{};
        std::uint64_t attemptGeneration = 0;
        std::uint64_t recordGeneration = 0;
        std::uint32_t recordSlot = UINT32_MAX;
        std::uint32_t recordNext = UINT32_MAX;
        std::uint32_t ordinal = UINT32_MAX;
        std::size_t memberOffset = SIZE_MAX;
        RecordKind recordKind = RecordKind::None;
        Role role = Role::Primary;
        ScheduleGroupSliceIdentity prerequisite{};
        EnginePlayableServiceReference prerequisiteService{};
        FrontierEntryReceiptRef prerequisiteEntry{};
        bool disposed = false;
        bool Empty() const noexcept { return group == nullptr && !identity.Valid(); }
    };
    struct OriginalPendingVariableFutureNode {
        OriginalPendingVariableGroupHolder* group = nullptr;
        EnginePlayableServiceReference service{};
        EnginePlayablePartitionToken partition{};
        QueueInstanceToken queue{};
        EngineFrontierAttemptToken preparation{};
        PlayableInstanceHandle handle = 0;
        PlayableInstanceHandle parent = 0;
        PlayableInstanceHandle futureRoot = 0;
        std::uint64_t epoch = 0;
        PlayableKind kind = PlayableKind::Sound;
        std::uint32_t ordinal = UINT32_MAX;
        bool disposed = false;
        bool Empty() const noexcept { return group == nullptr && handle == 0; }
    };
    struct OriginalPendingVariableGroupHolder {
        OriginalPendingVariableGroupHolder() noexcept = default;
        OriginalPendingVariableGroupHolder(const OriginalPendingVariableGroupHolder&) = delete;
        OriginalPendingVariableGroupHolder& operator=(const OriginalPendingVariableGroupHolder&) = delete;
        OriginalPendingVariableGroupHolder(OriginalPendingVariableGroupHolder&& other) noexcept {
            *this = std::move(other);
        }
        OriginalPendingVariableGroupHolder& operator=(OriginalPendingVariableGroupHolder&& other) noexcept {
            if (this != &other) {
                const bool moved = other.MoveTo(*this);
                assert(moved);
                (void)moved;
            }
            return *this;
        }
        bool MoveTo(OriginalPendingVariableGroupHolder& receiver) noexcept {
            if (&receiver == this || !receiver.Empty() || initialSelectionBatch.ReplacementPending() ||
                (engine == nullptr ? !Empty() : !engine->CanMovePendingVariableGroupSources(*this))) return false;
            // Transfer the only fallible owner before moving any group identity or loan.
            if (!initialSelectionBatch.MoveTo(receiver.initialSelectionBatch)) return false;
            receiver.MoveGroupStateFrom(*this);
            if (receiver.engine != nullptr) receiver.engine->RebindMovedPendingVariableGroupSources(*this, receiver);
            return true;
        }
    private:
        void MoveGroupStateFrom(OriginalPendingVariableGroupHolder& other) noexcept {
            engine = std::exchange(other.engine, nullptr);
            cut = std::exchange(other.cut, VariableReadCutRef{});
            producer = std::move(other.producer);
            service = std::move(other.service);
            root = std::move(other.root);
            reference = std::exchange(other.reference, EnginePlayableServiceReference{});
            accepted = std::exchange(other.accepted, false);
            leafArms.swap(other.leafArms);
            leafRetained.swap(other.leafRetained);
            leafCount = std::exchange(other.leafCount, 0u);
            futureSourceCount = std::exchange(other.futureSourceCount, 0u);
            futureNodeCount = std::exchange(other.futureNodeCount, 0u);
            queueNativeOriginCount = std::exchange(other.queueNativeOriginCount, 0u);
            queueNativeMembers.swap(other.queueNativeMembers);
            leafRetirement = std::exchange(other.leafRetirement, LeafRetirement::None);
            reselectionRequested = std::exchange(other.reselectionRequested, false);
            nextSelectionFrame = std::exchange(other.nextSelectionFrame, 0);
            selectionReservations = std::move(other.selectionReservations);
            nativeReplacementSlots = std::move(other.nativeReplacementSlots);
            queueRoleReservations = std::move(other.queueRoleReservations);
            nativeRuntimeBacking = std::move(other.nativeRuntimeBacking);
            replacementControls = std::move(other.replacementControls);
            leafRetirementReceipts.swap(other.leafRetirementReceipts);
            initialSides = std::move(other.initialSides);
            initialDecisionInputs = std::exchange(other.initialDecisionInputs, {});
            nestedInitialSides.swap(other.nestedInitialSides);
            nestedInitialSideCount = std::exchange(other.nestedInitialSideCount, 0u);
            topology_ = std::exchange(other.topology_, {});
            retiredDecisions = std::exchange(other.retiredDecisions, {});
            reprepare_ = std::exchange(other.reprepare_, {});
            boundAbort = std::exchange(other.boundAbort, {});
        }
    public:
        bool Empty() const noexcept {
            return engine == nullptr && !cut.Valid() && !producer.Valid() &&
                !service.Valid() && !root.Valid() && leafCount == 0 && futureSourceCount == 0 && futureNodeCount == 0 && queueNativeOriginCount == 0 &&
                leafRetirement == LeafRetirement::None &&
                std::none_of(leafRetirementReceipts.begin(), leafRetirementReceipts.end(),
                    [](const auto& receipt) { return receipt.Valid(); }) &&
                !retiredDecisions[0].token.Valid() && !retiredDecisions[1].token.Valid() &&
                !initialSides[0].Valid() && !initialSides[1].Valid() && reprepare_.engine == nullptr &&
                !reprepare_.replacementCommandsReserved && reprepare_.replacementCommandCount == 0 &&
                !reprepare_.replacementLane.Valid() && reprepare_.replacementDemand.events == 0 &&
                !selectionReservations[0].Valid() && !selectionReservations[1].Valid() && !topology_.sealed &&
                nativeReplacementSlots.empty() && queueRoleReservations.empty() && !nativeRuntimeBacking && !replacementControls.Valid() &&
                leafArms.capacity() == 0 && leafRetained.capacity() == 0 &&
                leafRetirementReceipts.capacity() == 0 && reprepare_.StorageBytes() == 0 &&
                boundAbort.queues.capacity() == 0 &&
                topology_.nodes.capacity() == 0 && topology_.topNodes.capacity() == 0 &&
                topology_.leafNodes.capacity() == 0 && topology_.leafTops.capacity() == 0 &&
                queueNativeMembers.capacity() == 0 &&
                nestedInitialSideCount == 0 && nestedInitialSides.capacity() == 0 &&
                initialSelectionBatch.Empty() && !boundAbort.captured;
        }
        bool Close(Engine& receiver) noexcept {
            if (Empty()) return true;
            if (engine != &receiver || !cut.Valid() || !producer.Valid() ||
                !receiver.CanClosePendingVariableCohortGroup(*this) ||
                !receiver.CancelPendingVariableGroupChildren(*this) ||
                !receiver.variables.CanReleaseReadCut(cut) ||
                !receiver.ReclaimPendingVariableGroupDecisions(*this) ||
                !receiver.ReturnPendingVariableGroupLeafSources(*this) ||
                !receiver.ReturnDisposedPendingVariableQueueNativeOrigins(*this)) return false;
            receiver.ReturnPendingVariableGroupFutureNodes(*this);
            for (auto& reservation : selectionReservations)
                if (reservation.Valid() && !receiver.decisions.CancelPreparedReservation(&reservation)) return false;
            if (!initialSelectionBatch.Cancel()) return false;
            if (!receiver.ReturnPendingSelectionCensusProducer(producer, reference)) return false;
            if (!receiver.ReleasePendingVariableNativeBacking(*this)) return false;
            if (!receiver.variables.ReleaseReadCut(cut)) return false;
            cut = {};
            for (auto& side : initialSides) side.Release();
            for (auto& side : nestedInitialSides) side.original.Release();
            std::vector<NestedInitialSide>().swap(nestedInitialSides);
            nestedInitialSideCount = 0;
            producer.Return();
            service.Return();
            root.Release();
            reference = {};
            initialDecisionInputs = {};
            topology_ = {};
            accepted = false;
            reselectionRequested = false;
            nextSelectionFrame = 0;
            reprepare_ = {};
            boundAbort = {};
            engine = nullptr;
            return true;
        }
        Engine* engine = nullptr;
        VariableReadCutRef cut{};
        OriginalPendingVariableProducerRetention::Pin producer;
        OriginalPlayableServiceLifetimePin service;
        PlayableInstanceTable::OriginalLifetimePin root;
        EnginePlayableServiceReference reference{};
        bool accepted = false;
        std::vector<TimelineArmToken> leafArms;
        std::vector<std::uint8_t> leafRetained;
        std::uint32_t leafCount = 0;
        std::uint32_t futureSourceCount = 0;
        std::uint32_t futureNodeCount = 0;
        std::uint32_t queueNativeOriginCount = 0;
        std::vector<TimelineArmToken> queueNativeMembers;
        enum class LeafRetirement : std::uint8_t { None, Requesting, Settled, Failed };
        LeafRetirement leafRetirement = LeafRetirement::None;
        bool reselectionRequested = false;
        std::uint64_t nextSelectionFrame = 0;
        EnginePendingSelectionBatch initialSelectionBatch;
        std::array<PreparedDecisionReservation, 2> selectionReservations;
        std::vector<NativeReplacementSlot> nativeReplacementSlots;
        std::vector<QueueRoleReservationSlot> queueRoleReservations;
        std::unique_ptr<NativeRuntimeBacking> nativeRuntimeBacking;
        StableStoragePreparation replacementControls;
        std::vector<OriginalSourceSubmissionRegistry::PendingInstalledSourceRetirementReceipt>
            leafRetirementReceipts;
        std::array<VariableControlInstanceTable::OriginalInitialSideReceipt, 2> initialSides{};
        std::array<DecisionReserveRequest, 2> initialDecisionInputs{};
        struct NestedInitialSide {
            EnginePlayableServiceReference service{};
            VariableControlInstanceToken instance{};
            VariableControlSide side = VariableControlSide::Discrete;
            DecisionToken decision{};
            DecisionReserveRequest input{};
            BankVersionToken bank{};
            ArmGroupToken armGroup{};
            ScheduleGroupSliceIdentity group{};
            std::uint32_t memberCount = 0;
            VariableControlInstanceTable::OriginalInitialSideReceipt original;
            bool sideReturned = false;
            bool decisionReturned = false;
        };
        std::vector<NestedInitialSide> nestedInitialSides;
        std::uint32_t nestedInitialSideCount = 0;
        struct RetiredDecision {
            DecisionToken token{};
            DecisionReserveRequest input{};
            LogicCommitSequence sequence = 0;
        };
        std::array<RetiredDecision, 2> retiredDecisions{};
        bool RepreparePending() const noexcept { return reprepare_.engine != nullptr; }
        bool ReprepareReady() const noexcept { return reprepare_.phase == InitialReprepare::Phase::MembersReturned; }
        struct QueueRetirement {
            EnginePlayableServiceReference service{};
            std::uint32_t recordSlot = UINT32_MAX;
            std::uint32_t recordNext = UINT32_MAX;
            std::uint64_t recordGeneration = 0;
            bool continuation = true;
            bool controlReturned = false;
            DecisionToken initialDecision{};
            ArmGroupToken initialGroup{};
            bool canonicalInitial = false;
            bool initialCommitted = false;
            bool initialTransferred = false;
            bool readersReturned = false;
            bool recordReturned = false;
            bool physicalReturned = false;
            bool decisionsReturned = false;
            bool factoriesReturned = false;
        };
        struct BoundAbort {
            const EngineImmediateEntryAttempt* attempt = nullptr;
            EngineActionPlayStorage* storage = nullptr;
            std::uint64_t attemptGeneration = 0;
            std::uint64_t storageGeneration = 0;
            bool captured = false;
            std::vector<QueueRetirement> queues;
            std::uint32_t queueCount = 0;
        } boundAbort;
    private:
        friend struct Engine;
        struct InitialTopology {
            struct Node {
                PlayableInstanceHandle handle = 0;
                PlayableInstanceHandle parent = 0;
                std::uint64_t epoch = 0;
                PlayableKind kind = PlayableKind::Sound;
                PlayableInstanceTable::OriginalLifetimePin loan;
                bool nativeDisposition = false;
            };
            std::vector<Node> nodes;
            std::vector<std::uint32_t> topNodes;
            std::vector<std::uint32_t> leafNodes;
            std::vector<std::uint32_t> leafTops;
            std::uint32_t nodeCount = 0, structuralCount = 0, topCount = 0, leafCount = 0;
            bool sealed = false;
        } topology_;
        struct InitialReprepare {
            enum class Phase : std::uint8_t {
                None, CohortCaptured, Issued, LaneReturned, GroupsReturned, ChildrenReturned, MemberStorageReturned, MembersReturned
            };
            enum class CohortPhase : std::uint8_t { None, Captured, LaneCancelRequested, LaneReturned, GroupsReturned, Closing };
            Engine* engine = nullptr;
            EngineActionPlayStorage* storage = nullptr;
            const EngineImmediateEntryAttempt* attempt = nullptr;
            std::uint64_t storageGeneration = 0;
            std::uint64_t attemptGeneration = 0;
            std::uint64_t producerMarker = 0;
            VariableReadCutRef cut{};
            OriginalPendingVariableGroupHolder* cohortHead = nullptr;
            EngineActionPlayStorage* cohortNextStorage = nullptr;
            EngineFrontierAttemptToken cohortNext{};
            std::uint32_t cohortOrdinal = UINT32_MAX;
            std::uint32_t cohortCount = 0;
            CohortPhase cohortPhase = CohortPhase::None;
            ImmediateLaneHandle lane{};
            ImmediateLaneDemand demand{};
            DecisionToken coordinator{};
            DecisionReserveRequest coordinatorInput{};
            ArmGroupToken coordinatorGroup{};
            std::vector<DecisionToken> decisions;
            std::vector<ArmGroupToken> armGroups;
            std::vector<ScheduleGroupSliceIdentity> nativeGroups;
            std::vector<PlayableInstanceHandle> children;
            std::vector<std::uint64_t> childEpochs;
            std::uint32_t nativeGroupCount = 0;
            std::uint32_t childCount = 0;
            std::vector<std::uint8_t> armGroupsReturned;
            bool coordinatorGroupReturned = false;
            bool coordinatorReturned = false;
            std::vector<QueueRetirement> queues;
            std::uint32_t queueCount = 0;
            std::vector<std::uint8_t> childrenReturned;
            struct MemberStorage {
                EnginePlayableMemberReference reference{};
                EngineMemberProgramToken program{};
                std::size_t logicalSlot = SIZE_MAX;
                std::size_t physicalSlot = SIZE_MAX;
                TimelineArmToken arm{};
                VnVoiceHandle render = 0;
                VoiceReleaseObserver release{};
                SourceTerminalToken source{};
            };
            std::vector<MemberStorage> members;
            bool membersCaptured = false;
            EngineFrontierAttemptToken replacementChildren{};
            CommandQueue::BatchReservation replacementCommandReservation{};
            std::uint32_t replacementCommandCount = 0;
            bool replacementCommandsReserved = false;
            bool reserveForReplacement = true;
            ImmediateLaneHandle replacementLane{};
            ImmediateLaneDemand replacementDemand{};
            Phase phase = Phase::None;
            std::size_t StorageBytes() const noexcept {
                return decisions.capacity() * sizeof(DecisionToken) +
                    armGroups.capacity() * sizeof(ArmGroupToken) +
                    nativeGroups.capacity() * sizeof(ScheduleGroupSliceIdentity) +
                    children.capacity() * sizeof(PlayableInstanceHandle) +
                    childEpochs.capacity() * sizeof(std::uint64_t) +
                    armGroupsReturned.capacity() * sizeof(std::uint8_t) +
                    queues.capacity() * sizeof(QueueRetirement) +
                    childrenReturned.capacity() * sizeof(std::uint8_t) +
                    members.capacity() * sizeof(MemberStorage);
            }
        } reprepare_;
    };
    using PendingVariableGroupTop = EngineActionPlayScratch::PendingVariableReplacementTop;

    struct NativeBackingReturnPlan {
        EngineActionPlayScratch::NativeVoiceSide* current = nullptr;
        EngineFrontierAttemptToken* currentBorrower = nullptr;
        std::uint32_t* currentCapacity = nullptr;
        EngineActionPlayScratch::NativeVoiceSide* successor = nullptr;
        EngineFrontierAttemptToken* successorBorrower = nullptr;
        std::uint32_t* successorCapacity = nullptr;
        QueueRoleReservationSlot* queue = nullptr;
    };
    bool AllowNativeBackingAllocation() noexcept;
    template <typename Values>
    bool PrepareVariableControlWeightColumn(EnginePlayableServiceRow& row, std::uint32_t count,
        std::shared_ptr<Values> EngineVariableMemberWeights::*column) noexcept {
        if (count == 0 && !row.HasFeatureArrays()) return true;
        auto& storage = row.VariablePayload().variableControlMemberWeights.*column;
        if (count <= (storage ? storage->size() : 0)) return true;
        if (memguard::IsAudioTagged()) return false;
        if (nativeRuntimeBackingInUse != nullptr) {
            std::shared_ptr<Values>* selected = nullptr;
            for (auto& root : nativeRuntimeBackingInUse->rootMemberWeights) {
                if (root.service != row.identity) continue;
                auto& candidate = root.weights.*column;
                if (!candidate || candidate->size() < count) return false;
                selected = &candidate;
                break;
            }
            if (selected == nullptr) {
                for (auto& weights : nativeRuntimeBackingInUse->memberWeights) {
                    auto& candidate = weights.*column;
                    if (candidate.use_count() != 1 || candidate->size() < count) continue;
                    if (selected == nullptr || candidate->size() < (*selected)->size()) selected = &candidate;
                }
            }
            if (selected == nullptr) return false;
            std::fill((*selected)->begin(), (*selected)->end(), typename Values::value_type{});
            if (storage) std::copy(storage->begin(), storage->end(), (*selected)->begin());
            storage = *selected;
            return true;
        }
        try {
            if (!storage) {
                if (!AllowNativeBackingAllocation()) return false;
                storage = std::make_shared<Values>(count);
            } else {
                if (count > storage->capacity() && !AllowNativeBackingAllocation()) return false;
                storage->resize(count);
            }
        }
        catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
        return true;
    }
    bool PrepareVariableControlOwners(EnginePlayableServiceRow& row,
        std::uint32_t controllers, std::uint32_t containers) noexcept;
    bool PrepareVariableControlMemberWeights(EnginePlayableServiceRow& row, std::uint32_t count) noexcept {
        return count <= config.maxVariableControlLiveRows &&
            PrepareVariableControlWeightColumn(row, count, &EngineVariableMemberWeights::storage);
    }
    bool PrepareVariableControlChildWeights(EnginePlayableServiceRow& row, std::uint32_t count) noexcept {
        return count <= kMaxKnownScheduleLeaves &&
            PrepareVariableControlWeightColumn(row, count, &EngineVariableMemberWeights::childStorage);
    }
    bool PrepareVariableControlInitialArms(EnginePlayableServiceRow& row, std::uint32_t count) noexcept;
    EngineFrontierAttemptToken NativeBackingTokenFor(const EngineActionPlayScratch& scratch) const noexcept;
    EngineActionPlayScratch* NativeBackingParentFor(const EngineActionPlayScratch& future) noexcept;
    OriginalPendingVariableGroupHolder* NativeBackingGroupFor(const EngineActionPlayScratch& child) noexcept;
    OriginalPendingVariableGroupHolder* NativeBackingOwnerFor(
        OriginalPendingVariableGroupHolder& group, std::uint32_t* ordinal) noexcept;
    bool PrepareNativeVoiceSide(EngineActionPlayScratch& scratch, bool successor, std::uint32_t shape) noexcept;
    void RecycleOrdinaryVoiceBackingAfterSafeReset(EngineActionPlayScratch& scratch) noexcept;
    bool AdoptPendingVariableQueueRoles(EngineActionPlayScratch& scratch) noexcept;
    bool PrepareNativeBackingReturn(const EngineActionPlayScratch& scratch, NativeBackingReturnPlan* plan) noexcept;
    void CommitNativeBackingReturn(EngineActionPlayScratch& scratch, const NativeBackingReturnPlan& plan) noexcept;
    void CommitNativeBackingTransferEnd(EngineActionPlayScratch& scratch, const NativeBackingReturnPlan& plan) noexcept;
    bool ReleasePendingVariableNativeBacking(OriginalPendingVariableGroupHolder& group) noexcept;
    bool EnsurePendingVariableNativeBacking(EngineActionPlayScratch& producer,
        const EngineImmediateEntryAttempt& attempt, bool* waiting) noexcept;
    bool ReserveRegisteredPendingVariableNativeBacking(EngineImmediateEntryAttempt& attempt, bool* waiting) noexcept;
    OriginalPendingVariableGroupHolder* PreparedPendingVariableNativeBackingGroup(
        EngineActionPlayScratch& producer, const EngineImmediateEntryAttempt& attempt) noexcept;
    bool PregrantPendingVariableCohortNativeBacking(const EngineImmediateEntryAttempt& attempt,
        std::span<const EngineFrontierAttemptToken> producers) noexcept;
    bool BuildPendingVariableNativeBacking(const EngineImmediateEntryAttempt& attempt,
        EngineActionPlayScratch* single, std::vector<NativeReplacementSlot>* slots,
        std::vector<QueueRoleReservationSlot>* queueSlots,
        std::unique_ptr<NativeRuntimeBacking>* runtimeBacking, bool* waiting,
        std::span<const EngineFrontierAttemptToken> preparedProducers = {}) noexcept;
    bool MatchesPendingVariableNativeBacking(OriginalPendingVariableGroupHolder& owner,
        std::uint32_t producerCount) noexcept;
private:
    class PendingVariableGroupReplacementScope {
        friend struct Engine;
        PendingVariableGroupReplacementScope(OriginalPendingVariableGroupHolder& holder,
            EngineActionPlayScratch& producer, const EngineImmediateEntryAttempt& attempt,
            const std::array<bool, 2>& sides, const std::array<DecisionToken, 2>& next,
            const std::array<DecisionTable::PreparedTicketCommitProof, 2>& proofs,
            const std::array<VariableControlInstanceTable::InitialSideReplacement, 2>& held) noexcept
            : group_(&holder), producer_(&producer), attempt_(&attempt),
              producerGeneration_(producer.storage.generation), attemptGeneration_(attempt.generation),
              cut_(holder.cut), sides_(sides), next_(next), proofs_(&proofs), held_(&held) {}
        PendingVariableGroupReplacementScope(const PendingVariableGroupReplacementScope&) = delete;
        PendingVariableGroupReplacementScope& operator=(const PendingVariableGroupReplacementScope&) = delete;
        OriginalPendingVariableGroupHolder* group_;
        EngineActionPlayScratch* producer_;
        const EngineImmediateEntryAttempt* attempt_;
        const std::uint64_t producerGeneration_, attemptGeneration_;
        const VariableReadCutRef cut_;
        const std::array<bool, 2> sides_;
        const std::array<DecisionToken, 2> next_;
        const std::array<DecisionTable::PreparedTicketCommitProof, 2>* proofs_;
        const std::array<VariableControlInstanceTable::InitialSideReplacement, 2>* held_;
    };
    const PendingVariableGroupReplacementScope* activePendingVariableGroupReplacement_ = nullptr;
    bool CapturePendingVariableGroupRetiredMemberStorage(OriginalPendingVariableGroupHolder& group,
        EnginePlayableServiceRow& row) noexcept;
    bool MatchesPendingVariableGroupRetiredMemberStorage(const OriginalPendingVariableGroupHolder& group,
        EnginePlayableServiceRow& row, std::uint32_t index) noexcept;
    bool CapturePendingVariableGroupTopology(EngineActionPlayScratch& scratch,
        const PlayableInstanceTable::PreparedParentLinksProof& links,
        OriginalPendingVariableGroupHolder& group) noexcept;
    bool CapturePendingVariableGroupFutureNodes(EngineActionPlayScratch& scratch,
        const PlayableInstanceTable::PreparedParentLinksProof& links,
        OriginalPendingVariableGroupHolder& group) noexcept;
    bool MatchesPendingVariableGroupFutureNodes(const OriginalPendingVariableGroupHolder& group,
        bool retiredSources = false) const noexcept;
    void ReturnPendingVariableGroupFutureNodes(OriginalPendingVariableGroupHolder& group) noexcept {
        for (auto& node : pendingVariableFutureNodes)
            if (node.group == &group) node = {};
        group.futureNodeCount = 0;
    }
    bool CapturePendingVariableReplacementTopology(EngineActionPlayScratch& child,
        std::span<const PendingVariableGroupChild> leaves) noexcept;
    bool MatchesPendingVariableReplacementTopology(const EngineActionPlayScratch& child,
        bool committed) noexcept;
    bool CapturePendingVariableReplacementFutureTopology(EngineActionPlayScratch& child) noexcept;
    bool MatchesPendingVariableReplacementFutureTopology(const EngineActionPlayScratch& child,
        bool committed) noexcept;
    bool MatchesPendingVariableReplacementLeafOrigin(const EngineActionPlayScratch& child,
        std::uint32_t index) noexcept;
    bool MatchesPendingVariableReplacementControl(const EngineActionPlayScratch& child,
        const OriginalPendingVariableGroupHolder& group, std::uint32_t index) noexcept;
    bool CapturePendingVariableReplacementControlOwner(const EngineActionPlayScratch& child,
        std::uint32_t index, FrontierOwnerIdentity* out) noexcept;
    bool MatchesPendingVariableReplacementBoundSide(const EngineActionPlayScratch& child,
        const OriginalPendingVariableGroupHolder& group, std::uint32_t index,
        const FrontierGroupBinding& binding) noexcept;
public:
    bool MatchesPendingVariableGroupTopology(const OriginalPendingVariableGroupHolder& group,
        const EnginePlayableServiceRow& row, bool retiredSources = false) noexcept;
    EngineActionPlayScratch* PreparePendingVariableGroupFactory(EngineActionPlayScratch& producer,
        const EngineImmediateEntryAttempt& attempt, std::uint64_t anchor, bool replaceSelection) noexcept;
    bool PreparePendingVariableGroupChildren(EngineActionPlayScratch& producer,
        const EngineImmediateEntryAttempt& attempt, std::uint64_t anchor,
        std::span<const PendingVariableGroupChild> leaves) noexcept;
    bool PreparePendingVariableGroupChildren(EngineActionPlayScratch& producer,
        const EngineImmediateEntryAttempt& attempt, std::uint64_t anchor,
        std::span<const PendingVariableGroupChild> leaves,
        std::span<const PendingVariableGroupTop> tops) noexcept;
    bool MatchesPendingVariableReplacementProducer(const EngineActionPlayScratch& child,
        const EngineActionPlayScratch& producer, const EngineImmediateEntryAttempt& attempt) noexcept;
    bool MatchesPendingVariableReplacementQueueIssuer(EngineActionPlayScratch& child,
        const EngineFrontierQueueOwnerContext& queue, ActionFiringHandle root,
        std::uint64_t attemptGeneration) noexcept;
    bool PreparePendingVariableReplacementQueueFutures(EngineActionPlayScratch& producer,
        const EngineImmediateEntryAttempt& attempt, EngineActionPlayScratch& child,
        VnResult& result, bool& programCapacityRefused) noexcept;
    const EngineActionPlayScratch* OriginalStagedPendingVariableCohortChildren(EngineActionPlayScratch& producer,
        const EngineImmediateEntryAttempt& attempt) noexcept;
    bool PrepareRegisteredPendingVariableCohortCommandBatch(EngineImmediateEntryAttempt& attempt) noexcept;
    bool MatchesPendingVariableReplacementBatch(const EngineActionPlayScratch& child,
        const EngineActionPlayScratch& producer, const EngineImmediateEntryAttempt& attempt) noexcept;
    bool MatchesPendingVariableReplacementLane(const EngineActionPlayScratch& child,
        const EngineActionPlayScratch& producer, const EngineImmediateEntryAttempt& attempt) noexcept;
    bool CancelRegisteredPendingVariableCohortCommandBatch(const EngineImmediateEntryAttempt& attempt) noexcept;
    bool PrepareRegisteredPendingVariableCohortLane(EngineImmediateEntryAttempt& attempt,
        PrivateImmediateLanePlacementProof* placement) noexcept;
    bool CancelRegisteredPendingVariableCohortLane(EngineImmediateEntryAttempt& attempt) noexcept;
    bool PreparePendingVariableGroupLaneEvents(EngineActionPlayScratch& producer,
        EngineImmediateEntryAttempt& attempt, std::uint32_t firstEvent) noexcept;
    bool PreparePendingVariableReplacementQueueLaneGroups(EngineActionPlayScratch& child,
        EngineActionPlayScratch& producer, EngineImmediateEntryAttempt& attempt) noexcept;
    bool CapturePendingVariableReplacementQueueOwner(const EngineActionPlayScratch& child,
        const EnginePlayableServiceRow& service, FrontierOwnerIdentity* out) noexcept;
    bool ReturnPendingVariableReplacementQueueLaneReaders(EngineActionPlayScratch& child,
        EngineImmediateEntryAttempt& attempt) noexcept;
    bool CancelPendingVariableReplacementQueueLaneRecords(EngineActionPlayScratch& child,
        EngineImmediateEntryAttempt& attempt) noexcept;
    bool DeclarePendingVariableGroupLane(EngineActionPlayScratch& child,
        EngineImmediateEntryAttempt& attempt, std::uint32_t placedEventCount) noexcept;
    bool CanClosePendingVariableCohortGroup(const OriginalPendingVariableGroupHolder& group) noexcept;
    bool MatchesFinishedPendingVariableCohortSides(const EngineActionPlayScratch& child,
        EngineActionPlayScratch& producer, const EngineImmediateEntryAttempt& attempt,
        bool requireOpen = true) noexcept;
    bool MatchesPendingVariableReplacementMemberStorage(const EngineActionPlayScratch& child,
        std::uint32_t index) noexcept;
    bool PreparePendingVariableGroupLane(EngineActionPlayScratch& producer,
        EngineImmediateEntryAttempt& attempt, PrivateImmediateLanePlacementProof* placement) noexcept;
    const EngineActionPlayScratch* OriginalPreparedPendingVariableGroupChildren(EngineActionPlayScratch& producer,
        const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement) noexcept;
    const EngineActionPlayScratch* OriginalCancelledPendingVariableGroupChildren(EngineActionPlayScratch& producer,
        const EngineImmediateEntryAttempt& attempt) noexcept;
    bool FreezePreparedPendingVariableGroupChildren(EngineActionPlayScratch& producer,
        const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement,
        bool* outWaiting = nullptr) noexcept;
    bool StagePreparedPendingVariableGroupChildren(EngineActionPlayScratch& producer,
        const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement) noexcept;
    bool CommitPrivatePendingVariableGroupSources(EngineActionPlayScratch& producer,
        const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement) noexcept;
    const EngineActionPlayScratch* OriginalPrivateCommittedPendingVariableGroupChildren(EngineActionPlayScratch& producer,
        const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement) noexcept;
    bool CanCancelPendingVariableReplacementVoiceOwner(
        const EngineActionPlayScratch::PreparedTimelineVoiceOwnerContext& owner) noexcept;
    bool OwnsPrivatePendingVariableReplacementSourceTerminal(
        SourceTerminalToken token, const SourceTerminalRecord& source) noexcept;
    bool BindPrivatePendingVariableGroupEntry(EngineActionPlayScratch& producer,
        const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement) noexcept;
    bool BindPrivatePendingVariableQueueEntries(EngineActionPlayScratch& child,
        const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement) noexcept;
    bool CancelPrivatePendingVariableQueueEntries(EngineActionPlayScratch& child) noexcept;
    bool MatchesPrivatePendingVariableQueueEntries(const EngineActionPlayScratch& child,
        const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement,
        std::uint32_t* eventCount, std::uint32_t* memberCount) noexcept;
    const EngineActionPlayScratch* OriginalEntryBoundPendingVariableGroupChildren(EngineActionPlayScratch& producer,
        const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement) noexcept;
    bool PreparePendingVariableGroupInstallationPublication(EngineActionPlayScratch& producer,
        const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement) noexcept;
    bool PublishPendingVariableGroupReplacement(EngineActionPlayScratch& producer,
        EngineImmediateEntryAttempt& attempt, PrivateImmediateLanePlacementProof& placement) noexcept;
    bool PublishRegisteredPendingVariableCohortReplacement(EngineImmediateEntryAttempt& attempt,
        PrivateImmediateLanePlacementProof& placement) noexcept;
private:
    bool TransferPendingVariableGroupReplacementPublication(EngineActionPlayScratch& producer,
        EngineActionPlayScratch& child, OriginalPendingVariableGroupHolder& group,
        const EngineImmediateEntryAttempt& attempt,
        const DecisionTable::FrontierPublicationProof& activation,
        const PrivateImmediateLaneGroupsPublicationProof& groups) noexcept;
public:
    bool CancelPrivatePendingVariableGroupEntry(OriginalPendingVariableGroupHolder& group,
        EngineActionPlayScratch& child) noexcept;
    bool CancelPendingVariableGroupChildren(OriginalPendingVariableGroupHolder& group,
        const MonitorControlCause* cause = nullptr) noexcept;
    class OriginalQueueFactoryLifetimePin {
    public:
        OriginalQueueFactoryLifetimePin() noexcept = default;
        OriginalQueueFactoryLifetimePin(const OriginalQueueFactoryLifetimePin&) = delete;
        OriginalQueueFactoryLifetimePin& operator=(const OriginalQueueFactoryLifetimePin&) = delete;
        OriginalQueueFactoryLifetimePin(OriginalQueueFactoryLifetimePin&& other) noexcept { *this = std::move(other); }
        OriginalQueueFactoryLifetimePin& operator=(OriginalQueueFactoryLifetimePin&& other) noexcept {
            if (this != &other) {
                Release();
                engine_ = std::exchange(other.engine_, nullptr);
                create_ = std::exchange(other.create_, QueueInstanceCreateRequest{});
                queue_ = std::move(other.queue_);
                service_ = std::move(other.service_);
                root_ = std::move(other.root_);
            }
            return *this;
        }
        bool Valid() const noexcept;
        bool Borrow(OriginalQueueFactoryLifetimePin* out) const noexcept;
        QueueInstanceToken FactoryQueue() const noexcept { return queue_.Token(); }
        QueueInstanceCreateRequest FactoryCreate() const noexcept { return create_; }
        EnginePlayableServiceReference FactoryService() const noexcept { return service_.FactoryReference(); }
        void Release() noexcept {
            root_.Release();
            queue_.Release();
            service_.Return();
            engine_ = nullptr;
            create_ = {};
        }
    private:
        friend struct Engine;
        Engine* engine_ = nullptr;
        QueueInstanceCreateRequest create_{};
        QueueInstanceTable::OriginalLifetimePin queue_;
        OriginalPlayableServiceLifetimePin service_;
        PlayableInstanceTable::OriginalLifetimePin root_;
    };
    class OriginalQueueFactoryLifetimeHolder {
    public:
        OriginalQueueFactoryLifetimeHolder() noexcept = default;
        bool Borrow(OriginalQueueFactoryLifetimePin* out) const noexcept;
        QueueInstanceToken FactoryQueue() const noexcept { return queue_; }
        QueueInstanceCreateRequest FactoryCreate() const noexcept { return create_; }
    private:
        friend struct Engine;
        enum class State : std::uint8_t { Empty, Acquired, Joined, Closing };
        Engine* engine_ = nullptr;
        const PreparedQueueInstanceV1* preparation_ = nullptr;
        const OriginalPlayableServiceLifetimeHolder* service_ = nullptr;
        QueueInstanceToken queue_{};
        QueueInstanceCreateRequest create_{};
        QueueCheckpointTable::BackingPreparation checkpointBacking_;
        EngineFrontierAttemptToken checkpointBorrower_{};
        State state_ = State::Empty;
    };
    struct OriginalQueueBankHolder {
        EngineQueueProgramBank::OriginalReservation reservation;
        EngineQueueProgramBank::OriginalLifetimePin baseline;
    };

    explicit Engine(const EngineConfig& resolved, std::uint64_t packGenerationFloor = 0,
                    std::uint32_t originalConditionalCapacity = 0,
                    const EngineHandleGenerationFloors& handleFloors = {},
                    GameOutputResources* openingOutput = nullptr)
        : config(resolved),
          playableStorage(resolved),
          vorbis(resolved.renderWorkerCount,
                 resolved.maxPackResourceBytes != 0 ||
                 resolved.maxPackDecodeStagingBytes < EngineConfig::kDefaultPackDecodeStagingBytes),
          registry(vorbis),
          packComposition(packGenerationFloor),
          packs(handleFloors.pack),
          streams(resolved, &vorbis),
          effectBank(resolved),
          decisions(UINT32_MAX,
                    resolved.maxParticipantsPerDecision),
          armGroups(UINT32_MAX,
                    resolved.maxArmsPerGroup),
          timelineArms(TimelineArmCapacity(resolved), true),
          initialRootArmPublicationRows(TimelineArmCapacity(resolved), nullptr),
          queueInstances(UINT32_MAX, originalConditionalCapacity),
          compositeCompletionOwners(UINT32_MAX, resolved.maxKnownScheduleLeaves),
          topologyPlans(resolved.topologyPlanPoolCapacity, resolved.maxBuses,
                        resolved.busSendSlotsPerBus),
          preparedTopologyPlans(resolved.topologyPlanPoolCapacity,
                                resolved.maxBuses,
                                resolved.busSendSlotsPerBus),
          preparedOwnerClaims(resolved.maxBusTopologyOwners,
                              PreparedOwnerClaimV1{}),
          preparedPreviewOwnerSlots(resolved.maxBusTopologyOwners, UINT32_MAX),
          projectGenerationInstallAckSideTable(
              resolved.topologyPlanPoolCapacity,
              ProjectGenerationInstallAckIdentityV1{}),
          projectGenerationInstallAckRing(resolved.topologyPlanPoolCapacity),
          dynamicRoutes(resolved),
#if HARKEN_ENGINE_DEV
          dynamicRouteCaptureScratch(
              resolved.dynamicRouteCapacity == 0
                  ? 1u
                  : resolved.dynamicRouteCapacity),
#endif
          influenceVisited(resolved.maxBuses, 0),
          influenceStack(resolved.maxBuses, 0),
          voices(resolved, &tables, nullptr, &biquadTrig, effectBank,
                 dynamicRoutes, &timelineArms),
          buses(resolved, topologyPlans, effectBank, dynamicRoutes,
                &biquadTrig),
          actionCommitBundle(16),
          playableInstances(resolved.maxPlayableInstances, handleFloors.playable),
          params(resolved, 0),
          variables(resolved.maxEmitters + 1u, resolved.emitterVariableSlots,
                     resolved.maxPropertiesPerCurrentSlice,
                     resolved.maxActions, logicCommits, transportEpochOwner,
                     variableSlices, *this,
                     static_cast<std::uint64_t>(std::max(resolved.maxPlayableInstances, resolved.InitialRenderVoices() + resolved.voiceCapacity.Virtual())) +
                         resolved.InitialRenderVoices() + resolved.voiceCapacity.Virtual() +
                         resolved.maxDeferredIntents,
                     voices.Capacity(), resolved.maxVariableSliceTargetsTotal),
          actionFiringPlanScratch(1),
          actionStepPlanScratch(1),
          actionVariableWriteScratch(1),
          actionSelectionResetScratch(1),
          actionFixedSelectionCommitInputs(1),
          actionQueueResetScratch(1),
           actionQueueCheckpointResetScratch(1),
          // A bounded diagnostic budget, independent of playback admission.
          ledger(resolved.voiceCapacity.Logical(),
                 resolved.voiceCapacity.Logical(),
                 2 * (static_cast<std::size_t>(TimelineArmCapacity(resolved)) +
                      resolved.voiceCapacity.Logical()),
                 [](void* context, std::uint32_t slot) noexcept {
                     auto& engine = *static_cast<Engine*>(context);
                     return engine.pendingStarts.Emplace(slot) && engine.parkRecords.Emplace(slot);
                 }, this, handleFloors.voice, resolved.InitialRenderVoices()),
           playablePartitions(playableStorage.memberStride),
          actionPlayAttemptTokens(1),
           initialPendingVariableOwnerScratch(1),
          actionPlayFrameScratch(resolved.commandQueueDepth),
          initialLaneDemandEventQuantaScratch(std::max(
              resolved.maxTransactionEvents,
              resolved.maxKnownScheduleLeaves * 4u)),
          initialLaneDemandGroupQuantaScratch(std::max(
              resolved.maxTransactionEvents,
              resolved.maxKnownScheduleLeaves * 4u)),
          queueSelectionChildScratch(resolved.maxQueueChildren),
          queueRemainingScratch(resolved.maxQueueChildren),
          queuePermutationScratch(resolved.maxQueueChildren),
          bindings(resolved.maxBindings, resolved.maxBindingAttachments,
                   resolved.maxBuses, params.BindingCapacity()),
          busTargets(resolved.maxBuses,
                     resolved.maxVariableSliceTargetsTotal),
          effectParamTargets(
              resolved.mixRate.SampleRate(),
              // Stable records are constructed only for actual parameters.
              // Admission is bounded by record identity representation, not Bus count.
              UINT32_MAX - resolved.maxVariableSliceTargetsTotal,
              resolved.maxVariableSliceTargetsTotal),
          meterDetectors(resolved.maxBuses, resolved.blockFrames,
                         resolved.mixRate.SampleRate()),
          meterProbes(resolved.maxBindingAttachments,
                      resolved.maxPropertiesPerCurrentSlice),
          meterRing(resolved.meterRingBlocks, resolved.maxBuses, false),
          spatial(resolved, 0),
          emitters(resolved, handleFloors.emitter),
          monitorEmitters(emitters, resolved.maxEmitters, monitorRequests.EngineInstance()),
          rng(resolved.randomSeed == 0 ? harken::SplitMix64::kDefaultSeed
                                       : resolved.randomSeed),
          commands(resolved.commandQueueDepth, &timelineArms),
          originalSourceSubmissions(timelineArms, voices, commands, effectBank),
          commandScratchStorage(std::make_unique_for_overwrite<CommandRecord[]>(
              static_cast<std::size_t>(commands.Capacity()) * 3u)),
          actionPlayCommandScratch(commandScratchStorage.get(), commands.Capacity()),
          actionSeekCommandScratch(actionPlayCommandScratch.data() + commands.Capacity(), commands.Capacity()),
          playLedBatchScratch(actionSeekCommandScratch.data() + commands.Capacity(), commands.Capacity()),
          propertyPublisher(commands.Capacity()),
          notifications(resolved.notificationQueueDepth),
          voiceManager(resolved.voiceCapacity.Render(), resolved.voiceCapacity.Logical(),
                       resolved.InitialRenderVoices()),
          logicNotifications(resolved.InitialRenderVoices() + resolved.voiceCapacity.Virtual()),
          sourceCursors(resolved.voiceCapacity.Logical()),
          timelinePrograms(2),
           timelineSink(voices, timelineArms),
           mixer(resolved, vorbis, voices, buses, dynamicRoutes, commands, actionSeeks,
                streamSeekHandoffs,
                notifications, logRing, sourceCursors, meterRing,
                &timelineArms, &timelineExecutor, &timelineSink,
                &timelinePool, &variableSlices,
                projectGenerationInstallAckSideTable.data(),
                static_cast<std::uint32_t>(
                    projectGenerationInstallAckSideTable.size()),
                &projectGenerationInstallAckRing, &originalSourceSubmissions),
           nullBackend(mixer, resolved),
           hostBackend(mixer, resolved),
           device((openingOutput ? *openingOutput : localOutput).device),
           gameOutputStartup((openingOutput ? *openingOutput : localOutput).startup) {
        actionSeekPreparationScratch.reserve(commands.Capacity());
        queueProjectionScratch.reserve(static_cast<std::size_t>(resolved.maxQueueChildren) + 1u);
        playableInstances.SetStoragePreparation(this, [](void* context, std::uint32_t count) noexcept {
            auto& engine = *static_cast<Engine*>(context);
#if HARKEN_ENGINE_DEV
            try {
                const auto needed = static_cast<std::size_t>(engine.timelineArms.Capacity()) + count;
                if (needed > engine.monitorPlaybackEvents.capacity()) {
                    engine.monitorPlaybackEvents.reserve(std::max(needed,
                        engine.monitorPlaybackEvents.capacity() + engine.monitorPlaybackEvents.capacity() / 2));
                }
            } catch (const std::bad_alloc&) {
                detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::MonitorStorage);
                return false;
            }
#endif
            return engine.sourceTerminals.PrepareStorage(count) &&
                engine.sourcePlayableMembers.ConstructThrough(count) &&
                engine.actionStopScratch.ConstructThrough(count) &&
                engine.authoredStopRoots.ConstructThrough(count) &&
                engine.ordinaryRetiringSources.ConstructThrough(count) &&
                engine.ordinaryRetiringLeaves.ConstructThrough(count) &&
                (!engine.playableInstances.HasPreparedBacking() ||
                    (engine.containerPlayback.PrepareStorage(count) &&
                     engine.PrepareOriginalSingleCurrentStorage(count))) &&
                engine.originalPlayableLifetimeHolders.ConstructThrough(count);
        });
#if HARKEN_ENGINE_DEV
        monitorPlaybackEvents.reserve(timelineArms.Capacity());
#endif
        voices.AttachTimelineVariableStartAuthority({&variables,
            [](void* context, VariableTimelineReadUseRef use, std::uint64_t nativeHandle) noexcept {
                return static_cast<VariableServiceV1*>(context)->TimelineReadUseStartStatus(use, nativeHandle);
            },
            [](void* context, VariableTimelineReadUseRef use, std::uint64_t nativeHandle,
                const TimelineArmTable::PlainAudioProof& proof, VariableTimelineInitializerProof* out) noexcept {
                return static_cast<VariableServiceV1*>(context)->ProveTimelineReadUseInitializer(use, nativeHandle, proof, out);
            },
            [](void* context, VariableTimelineReadUseRef use, std::uint64_t nativeHandle,
                const TimelineArmTable::LaneAudioProof& proof, VariableTimelineInitializerProof* out) noexcept {
                return static_cast<VariableServiceV1*>(context)->ProveTimelineReadUseInitializer(use, nativeHandle, proof, out);
            }, &VariableServiceV1::ApplyTimelineReadUseInitializer,
            [](void* context, VariableTimelineReadUseRef use, std::uint64_t nativeHandle,
                const TimelineArmTable::BoundAudioProof& proof, VariableTimelineInitializerProof* out) noexcept {
                return static_cast<VariableServiceV1*>(context)->ProveTimelineReadUseInitializer(use, nativeHandle, proof, out);
            },
            [](void* context, VariableTimelineReadUseRef use, std::uint64_t nativeHandle,
                const TimelineArmTable::AudioOperationClaim& proof, VariableTimelineInitializerProof* out) noexcept {
                return static_cast<VariableServiceV1*>(context)->ProveTimelineReadUseInitializer(use, nativeHandle, proof, out);
            },
            [](void* context, const FrontierActivationDescriptor& descriptor) noexcept {
                return static_cast<VariableServiceV1*>(context)->FrontierEntrySourcesStatus(descriptor);
            },
            [](void* context, VariableTimelineReadUseRef use, std::uint64_t nativeHandle,
                TimelineArmToken arm) noexcept {
                return static_cast<VariableServiceV1*>(context)->PendingTimelineReadUseMatchesArm(use, nativeHandle, arm);
            }});
        voices.AttachNativeVariableStartAuthority({&variables,
            [](void* context, const VariableNativeStartIdentity& identity) noexcept {
                return static_cast<VariableServiceV1*>(context)->MarkNativeReadCutInstalled(identity);
            },
            [](void* context, const VariableNativeStartIdentity& identity) noexcept {
                auto& service = *static_cast<VariableServiceV1*>(context);
                const auto receipt = service.NativeReadCutStatus(identity);
                if (receipt == VariableNativeStartReceipt::Pending) return VariableReadCutStatus::Waiting;
                if (receipt != VariableNativeStartReceipt::Installed) return VariableReadCutStatus::Failed;
                const auto sources = service.NativeReadCutSourcesStatus(identity);
                if (sources == VariableReadCutStatus::Failed) return sources;
                return service.NativeReadCutCalendarConsumed(identity) ? sources : VariableReadCutStatus::Waiting;
            },
            [](void* context, const VariableNativeStartIdentity& identity, bool activated) noexcept {
                return static_cast<VariableServiceV1*>(context)->FinishNativeReadCut(identity, activated);
            }});
        mixer.SetNativeStartCalendarConsumer(&variables,
            [](void* context, const ConsumedCurrentSlice& consumed) noexcept {
                return static_cast<VariableServiceV1*>(context)->ConsumeNativeReadCutCalendar(consumed);
            });
        if (!authoredStopResources.Reserve(resolved.maxScheduledTransactions) ||
            !queueContinuationRecords.Reserve(static_cast<std::uint32_t>(QueueContinuationRecordCapacity(resolved))) ||
            !timelineStartScratch.starts.Reserve(kMaxKnownScheduleLeaves) ||
            !timelineStartScratch.transactions.Reserve(2u * kMaxKnownScheduleLeaves + 2u) ||
            !timelineStartScratch.extraCommands.Reserve(kMaxKnownScheduleLeaves) ||
            !timelineStartScratch.queueEvents.Reserve(EngineQueueProgramBank::kEventCapacity)) throw harken::detail::LogicPreparationFailure{};
        const auto playSlotCapacity = ActionPreparationSlotCapacity(resolved);
        const auto privateLaneMetadataCapacity = std::max(resolved.maxTransactionEvents,
            resolved.maxKnownScheduleLeaves * 4u);
        if (playSlotCapacity > UINT32_MAX ||
            !actionPlayStorage.Reserve(static_cast<std::uint32_t>(playSlotCapacity)) ||
            !pendingOrdinarySelections.Reserve(static_cast<std::uint32_t>(playSlotCapacity)) ||
            !preparedPendingVariableGroups.Reserve(static_cast<std::uint32_t>(playSlotCapacity)) ||
            !actionPlayScratch.Reserve(static_cast<std::uint32_t>(playSlotCapacity))) throw harken::detail::LogicPreparationFailure{};
        if (!variableControlRetargetPrograms.Reserve(resolved.maxScheduledTransactions))
            throw harken::detail::LogicPreparationFailure{};
        if (!timelineArms.AttachRowStoragePreparation(this,
            [](void* context, std::uint32_t count, bool fullSourceCommandBacking) noexcept {
                return static_cast<Engine*>(context)->PrepareOriginalSourceRowBacking(count, fullSourceCommandBacking);
            })) throw harken::detail::LogicPreparationFailure{};
        const bool originalPlayableResolver = playableInstances.RegisterOriginalLifetimeBaselineResolver(
            this, &ResolveOriginalPlayableBaseline, &DisposeOriginalPlayableAssociation);
        assert(originalPlayableResolver);
        (void)originalPlayableResolver;
        const bool originalDecisionResolver = decisions.RegisterOriginalLifetimeBaselineResolver(
            this, &ResolveOriginalSingleDecisionBaseline);
        decisions.SetRowPreparation(this, [](void* context, std::uint32_t required) noexcept {
            auto& engine = *static_cast<Engine*>(context);
            return engine.decisionRetirements.ConstructThrough(required) &&
                engine.originalSingleDecisionBaselines.ConstructThrough(required) &&
                engine.initialRootActivationPublicationProofs.ConstructThrough(required) &&
                engine.timelinePool.PrepareImmediateLaneDecisionGates(required);
        });
        timelineOccurrences.SetRowPreparation(this, [](void* context, std::uint32_t required) noexcept {
            auto& engine = *static_cast<Engine*>(context);
            return engine.originalSingleOccurrenceBaselines.ConstructThrough(required) &&
                engine.originalSingleOccurrenceCommitProofs.ConstructThrough(required) &&
                engine.originalOccurrencePreparations.ConstructThrough(required);
        });
        actionDeferredRecords.SetRowPreparation(this, [](void* context, std::uint32_t required) noexcept {
            auto& engine = *static_cast<Engine*>(context);
            return engine.originalDeferredPackHolders.ConstructThrough(required) &&
                engine.deferredStopScratch.ConstructThrough(required);
        });
        const bool originalOccurrenceResolvers = timelineOccurrences.RegisterOriginalSingleOwnerResolvers(
            this, &ResolveOriginalSingleOccurrenceBaseline, &ResolveOriginalSingleOccurrenceCommit);
        const bool originalOccurrenceStorageResolver = timelineOccurrences.RegisterOriginalStorageBaselineResolver(
            this, &ResolveOriginalOccurrenceStorageBaseline);
        const bool originalCompositeCommitResolver = timelineOccurrences.RegisterOriginalCompositePreparedCommitResolver(
            this, &ResolveOriginalCompositeOccurrenceCommit);
        assert(originalCompositeCommitResolver);
        (void)originalCompositeCommitResolver;
        assert(originalOccurrenceStorageResolver);
        (void)originalOccurrenceStorageResolver;
        assert(originalDecisionResolver && originalOccurrenceResolvers);
        (void)originalDecisionResolver;
        (void)originalOccurrenceResolvers;
        compositeCompletionOwners.SetRowPreparation(this, [](void* context, std::uint32_t required) noexcept {
            return static_cast<Engine*>(context)->originalCompositeCompletionPreparations.ConstructThrough(required);
        });
        const bool originalCompositeResolver = compositeCompletionOwners.RegisterOriginalLifetimeBaselineResolver(
            this, &ResolveOriginalCompositeBaseline);
        assert(originalCompositeResolver);
        (void)originalCompositeResolver;
        // Polyphase tables are shared read-only across voices; building them
        // here keeps every transcendental off the audio thread.
        tables.Init();
        ScheduledTransactionPool::Config timelinePoolConfig{};
        timelinePoolConfig.quantumFrames = resolved.blockFrames;
        timelinePoolConfig.scheduleHorizonFrames =
            resolved.scheduleHorizonFrames;
        timelinePoolConfig.publishLeadQuanta = resolved.publishLeadQuanta;
        // Every transaction must own at least one event in the scheduling window.
        timelinePoolConfig.maxScheduledTransactions = static_cast<std::uint32_t>(std::min<std::uint64_t>(
            UINT32_MAX, (resolved.scheduleHorizonFrames / resolved.blockFrames) *
                static_cast<std::uint64_t>(resolved.maxEventsPerQuantum)));
        timelinePoolConfig.maxTransactionSpanFrames =
            resolved.maxTransactionSpanFrames;
        timelinePoolConfig.maxIngressTransactionsPerQuantum =
            resolved.maxIngressTransactionsPerQuantum;
        timelinePoolConfig.maxFrameBatchesPerQuantum =
            resolved.maxFrameBatchesPerQuantum;
        timelinePoolConfig.maxEventsPerQuantum = resolved.maxEventsPerQuantum;
        timelinePoolConfig.maxTransactionEvents =
            resolved.maxTransactionEvents;
        timelinePoolConfig.maxCurrentSlicesPerQuantum =
            resolved.maxEventsPerQuantum;
        timelinePoolConfig.maxNativeStartCalendarsPerQuantum = variables.NativeStartBudgetPerQuantum();
        timelinePoolConfig.maxScheduleGroupHeadersPerPage =
            resolved.maxScheduleGroupHeadersPerPage;
        timelinePoolConfig.maxArmsPerGroup = resolved.maxArmsPerGroup;
        const auto laneHorizonQuanta =
            resolved.scheduleHorizonFrames / resolved.blockFrames;
        const auto laneGroupLimit =
            static_cast<std::uint64_t>(std::numeric_limits<std::uint32_t>::max());
        const auto groupsPerBucket = resolved.maxScheduleGroupHeadersPerPage;
        if (groupsPerBucket != 0 &&
            (laneHorizonQuanta > laneGroupLimit / groupsPerBucket ||
             resolved.maxDeferredIntents >
                 laneGroupLimit / groupsPerBucket - laneHorizonQuanta))
            throw harken::detail::LogicPreparationFailure{};
        timelinePoolConfig.maxImmediateLaneGroupRows =
            static_cast<std::uint32_t>(
                (laneHorizonQuanta + resolved.maxDeferredIntents) *
                groupsPerBucket);
        if (!decisions.Valid() || !transitionInstances.Valid() ||
            !armGroups.Valid() ||
            !timelinePool.Reset(timelinePoolConfig, 0,
                                transportEpochOwner.Current()) ||
            !immediateActionLane.Reset({
                1u,
                privateLaneMetadataCapacity,
                resolved.maxEventsPerQuantum,
                resolved.blockFrames, true,
                resolved.maxScheduleGroupHeadersPerPage, true}) ||
            !timelineSink.AttachImmediateLane(immediateActionLane, resolved.blockFrames) ||
            !timelineSink.AttachScheduleScratchAuthority(decisions,
                                                       timelinePool) ||
            !timelineSink.AttachTransitionAuthority(
                transitionInstances) ||
            !timelineSink.AttachQueueAuthority(
                queueInstances, armGroups, timelineOccurrences,
                compositeCompletionOwners) ||
            !timelineSink.AttachVariableControlAuthority(
                variableControlInstances) ||
            !variableSlices.Reset(variables.CompletionCapacity(),
                                  resolved.maxPropertiesPerCurrentSlice,
                                  resolved.maxVariableSliceTargetsTotal,
                                  variables.ApplyPayloadCapacity())) {
            throw harken::detail::LogicPreparationFailure{};
        }
        if (!params.AttachBindingDependencies(&bindings.Dependencies())) throw harken::detail::LogicPreparationFailure{};
        effectParamTargets.AttachBindingDependencies(&bindings.Dependencies());
        buses.AttachEffectRevisionReader(this, ReadBusEffectRevision);
        buses.AttachDormantEffects({this,
            [](void* context, std::span<const BusDormantCapture* const> captures, std::uint64_t publication) noexcept {
                auto& engine = *static_cast<Engine*>(context);
                return engine.busEffects.CommitDormant(captures, publication, context, ReadBusEffectRevision);
            },
            [](const void* context, BusTree::Bus& bus) noexcept {
                return static_cast<const Engine*>(context)->busEffects.RestoreDormant(bus, context, ReadBusEffectRevision);
            },
            [](const void* context, BusSlotRef bus) noexcept {
                return static_cast<const Engine*>(context)->busEffects.DormantReceipt(bus, context, ReadBusEffectRevision);
            },
            [](void* context, BusSlotRef bus) noexcept {
                static_cast<Engine*>(context)->busEffects.ConsumeDormant(bus.index);
            }});
        variables.AttachWriteClock(*this);
        variables.AttachTargetRetirementStorage(this, [](void* context) noexcept {
            auto& engine = *static_cast<Engine*>(context);
            return engine.params.PrepareRetiringTargetStorage() && engine.busTargets.PrepareRetiringTargetStorage();
        });
        emitters.SetVariableChangeObserver(this,
            [](void* context, VnEmitterHandle emitter, VnVariableId variable) noexcept {
                static_cast<Engine*>(context)->params.NoteVariableWrite(variable, emitter);
            });
        mixer.InitializeVariableSliceConsumptionStorage();
        if (queueInstances.SupportsOriginalConditionals()) {
            originalQueueReplacementSpans =
                std::make_unique<PrivateSelectedQueueFutureSpanPool>(UINT32_MAX);
            originalQueueReplacementBatch =
                std::make_unique<OriginalConditionalReplacementBatch>(queueInstances.originalConditionalCapacity_);
            const bool registered = queueInstances.RegisterOriginalConditionalOwner(this,
                &ResolveOriginalQueueConditionalBaseline, &EndOriginalQueueConditionalAssociation);
            assert(registered);
            (void)registered;
        }
        if (!queueInstances.AttachRowStoragePreparation(this,
                [](void* context, std::uint32_t count) noexcept {
                    return static_cast<Engine*>(context)->PrepareQueueInstanceHolders(count);
                })) throw harken::detail::LogicPreparationFailure{};
        originalQueueGroupCapacity = timelinePoolConfig.maxImmediateLaneGroupRows;
        if (!originalQueueGroupHolders.Reserve(timelinePoolConfig.maxImmediateLaneGroupRows))
            throw harken::detail::LogicPreparationFailure{};
        if (timelinePool.MaxArmsPerGroup() == 0)
            throw harken::detail::LogicPreparationFailure{};
        if (!pendingVariableQueueNativeOrigins.Reserve(originalQueueGroupCapacity)) throw harken::detail::LogicPreparationFailure{};
        timelinePool.SetImmediateLaneGroupDisposalObserver(this, &ObservePendingVariableQueueNativeDisposal);
        const auto pageGroupRows = static_cast<std::uint64_t>(timelinePool.PageCount()) *
            resolved.maxScheduleGroupHeadersPerPage;
        if (pageGroupRows >
            std::numeric_limits<std::size_t>::max() /
                sizeof(ScheduleGroupSliceInput))
            throw harken::detail::LogicPreparationFailure{};
        const auto groupScratchCount = pageGroupRows +
            timelinePoolConfig.maxImmediateLaneGroupRows;
        if (groupScratchCount > UINT32_MAX ||
            groupScratchCount > std::numeric_limits<std::size_t>::max() / sizeof(SchedulePageGroupView))
            throw harken::detail::LogicPreparationFailure{};
        if (!timelineGroupCaptureScratch.Reserve(static_cast<std::uint32_t>(groupScratchCount)))
            throw harken::detail::LogicPreparationFailure{};
        if (!PrepareTimelineGroupCaptureStorage(
                timelinePool.CapturePendingEventStorageDemand().nativeGroups, 0))
            throw harken::detail::LogicPreparationFailure{};
        timelinePool.AttachPendingEventStorage(timelineGroupCapturePreparation, this,
            [](void* context, ScheduledTransactionPool::PendingEventStorageDemand demand) noexcept {
                return static_cast<Engine*>(context)->PrepareTimelineGroupCaptureStorage(demand.nativeGroups, 0);
            });
        publishedFrontierProgramRefsScratch.resize(
            static_cast<std::size_t>(playableStorage.initialProgramStride) + 1u);
        const auto queueEventCapacity =
            static_cast<std::uint64_t>(timelinePool.PageCount()) *
            resolved.maxEventsPerQuantum;
        if (queueEventCapacity > UINT32_MAX || queueEventCapacity >
            std::numeric_limits<std::size_t>::max() /
                sizeof(EngineInitialQueueTimingEvent))
            throw harken::detail::LogicPreparationFailure{};
        if (!initialQueueTimingProgramsScratch.Reserve(resolved.maxScheduledTransactions) ||
            !initialQueueTimingEventsScratch.Reserve(static_cast<std::uint32_t>(queueEventCapacity)) ||
            !initialQueueTimingGroupsScratch.Reserve(static_cast<std::uint32_t>(pageGroupRows)))
            throw harken::detail::LogicPreparationFailure{};
        static_assert(std::numeric_limits<std::uint32_t>::max() <=
            std::numeric_limits<std::size_t>::max() /
                sizeof(ImmediateLaneEvent));
        static_assert(std::numeric_limits<std::uint32_t>::max() <=
            std::numeric_limits<std::size_t>::max() /
                sizeof(ScheduleImmediateLaneGroupDescriptor));
        if (!initialQueueLaneGroupsScratch.Reserve(timelinePoolConfig.maxImmediateLaneGroupRows))
            throw harken::detail::LogicPreparationFailure{};
        if (!timelinePool.AttachImmediateLaneRowStoragePreparation(this,
                [](void* context, std::uint32_t required) noexcept {
                    auto& engine = *static_cast<Engine*>(context);
                    return engine.PrepareTimelineGroupCaptureStorage(0, required) &&
                        engine.initialQueueLaneGroupsScratch.ConstructThrough(required) &&
                        engine.originalQueueGroupHolders.ConstructThrough(required);
                })) throw harken::detail::LogicPreparationFailure{};
        const std::uint64_t frontierNodes = resolved.maxPlayableInstances;
        const auto boundedFrontierCount = [](std::uint64_t proposed, std::uint32_t limit) {
            return static_cast<std::uint32_t>(std::min<std::uint64_t>(proposed, limit));
        };
        const EngineFrontierOwnerLedger::Limits frontierOwnerLimits{
            boundedFrontierCount(frontierNodes, resolved.maxPendingSelectionDeltasTotal),
            boundedFrontierCount(2u * frontierNodes + 1u, UINT32_MAX),
            boundedFrontierCount(2u * frontierNodes, UINT32_MAX),
            boundedFrontierCount(frontierNodes, UINT32_MAX),
            // Frontier owners identify private source attempts. Even with
            // one physical seat, a Queue may already own its successor.
            boundedFrontierCount(frontierNodes, resolved.voiceCapacity.Logical()),
            resolved.maxPlayableInstances, resolved.maxPlayableInstances,
            resolved.maxScheduledTransactions,
            EngineActionPlayScratch::kFrontierExposureOwnerCapacity,
            boundedFrontierCount(frontierNodes, UINT32_MAX)};
        actionPlayOwnerLimits = frontierOwnerLimits;
        SelectionMemoryConfigV1 selectionConfig{};
        selectionConfig.maxChildren = kHardContainerChildCapacity;
        selectionConfig.maxAvoidLastN = kHardSelectionAvoidCapacity;
        selectionConfig.maxEmitters = resolved.maxEmitters + 1u;
        selectionConfig.emitterGenerationFloor = handleFloors.emitter;
        selectionConfig.maxPendingDeltasTotal =
            resolved.maxPendingSelectionDeltasTotal;
        selectionConfig.maxPendingGlobalPerRow =
            resolved.maxPendingSelectionDeltasGlobalPerRow;
        selectionConfig.maxPendingEmitterPerRow =
            resolved.maxPendingSelectionDeltasEmitterPerRow;
        ResolvedPlayablePropertyCutConfigV1 cutConfig{};
        cutConfig.maxEffectNodes = std::max(1u, resolved.fxSlotsPerVoice);
        cutConfig.maxEffectParams =
            cutConfig.maxEffectNodes * kMaxEffectParamCount;
        cutConfig.maxEffectEdges = cutConfig.maxEffectNodes;
        if (resolved.maxKnownScheduleLeaves == 0 ||
            resolved.maxKnownScheduleLeaves > kMaxKnownScheduleLeaves ||
            resolved.maxVariableControlActiveRows == 0 ||
            resolved.maxVariableControlActiveRows > 64 ||
            resolved.maxVariableControlLiveRows <
                resolved.maxVariableControlActiveRows ||
            resolved.maxVariableControlLiveRows > 64 ||
            resolved.maxContainerInstances == 0 ||
            resolved.maxContainerInstances > kMaxContainerInstances ||
            resolved.maxQueueChildren == 0 ||
            resolved.maxQueueChildren > kMaxQueueChildren ||
            !queueInstances.Valid() ||
            !actionFirings.Reset() ||
            !actionSeeks.Reset() ||
            !streamSeekHandoffs.Reset(resolved.maxStreams) ||
            !actionDeferredRecords.Reset() ||
            !selectionMemory.Reset(selectionConfig) ||
            !variables.NoteEmitterCreated(emitters.DefaultState()) ||
            !playablePropertyCutScratch.Reset(cutConfig)) {
            throw harken::detail::LogicPreparationFailure{};
        }
        voices.AttachStreamSeekHandoffs(&streamSeekHandoffs);

        for (std::uint32_t bus = 0; bus < buses.BusCount(); ++bus) {
            if (buses.AliveAt(bus)) {
                busTargets.InitializeBusGeneration(
                    bus, buses.GenerationAt(bus));
            }
        }
        TimelinePlanner::Config timelinePlannerConfig{};
        if (!timelinePlanner.Reset(timelinePlannerConfig, &timelinePool,
                                   &timelineDeferred, &playableInstances,
                                   &timelineOccurrences, &timelineArms) ||
            !timelineExecutor.Reset(resolved.blockFrames,
                                    resolved.maxEventsPerQuantum,
                                    &timelinePool, &timelineArms,
                                    &timelineSink, &decisions)) {
            throw harken::detail::LogicPreparationFailure{};
        }
        timelineService = std::make_unique<TimelineServiceCoordinator>(*this);
        // Section-10.4 capacity contract: binding-instance growth consults
        // the publication worst-case bound from the first bind on;
        // refusals log through the logic-side ring.
        params.AttachPublicationCapacity(&propertyPublisher, &logicLogRing);
        // Config observability: when every voice's spatially drivable
        // targets plus every bus target row exceed the command queue's
        // capacity, one simultaneous full-load tick cannot publish whole
        // and will chunk. One INFO with both numbers at init; nothing is
        // refused and nothing changes behavior.
        const std::uint64_t worstCaseEstimate =
            static_cast<std::uint64_t>(resolved.VoiceSourceCapacity()) *
                kSpatialDrivenTargetsPerVoice +
            static_cast<std::uint64_t>(resolved.maxBuses) * kBusTargetCount;
        if (worstCaseEstimate > commands.Capacity()) {
            LogRecord estimate{};
            estimate.level = VN_LOG_INFO;
            estimate.code = kLogCodePropertyCapacityEstimate;
            estimate.arg0 = worstCaseEstimate;
            estimate.arg1 = commands.Capacity();
            logicLogRing.Push(estimate);
        }
        // One staging record per Logical Voice entry, indexed by ledger slot;
        // only deferred starts are active.
        if (!pendingStarts.Reserve(resolved.voiceCapacity.Logical())) throw harken::detail::LogicPreparationFailure{};
        bindings.AttachVoiceCatalogStorage(this, [](void* context) noexcept {
            return static_cast<Engine*>(context)->PrepareVoiceBindingCatalogStorage();
        });
        const auto renderCapacity = resolved.voiceCapacity.Logical();
        if (resolved.audibilityParkEnabled != 0 &&
            !audibilityCursorRows.Reserve(renderCapacity)) throw harken::detail::LogicPreparationFailure{};
        if (!streamResyncs.Reserve(renderCapacity) || !toneSectionCommandsPublished.Reserve(renderCapacity) ||
            !spatialPropertyGroupIndices.Reserve(renderCapacity) || !toneSectionPublishedRampMs.Reserve(4u * renderCapacity) ||
            !voiceOriginPlayable.Reserve(renderCapacity) ||
            !voicePlayFacts.Reserve(renderCapacity) || !playbackPaths.Reserve(renderCapacity) ||
            !timelineVoiceInstallIdentities.Reserve(renderCapacity) ||
            !effectSlotTypes.Reserve(renderCapacity) || !voiceEffectInstanceRefs.Reserve(renderCapacity) ||
            !effectSlotConfig.Reserve(renderCapacity) || !voiceSendConfig.Reserve(renderCapacity) ||
            !voices.AttachSlotStoragePreparation(logicVoiceStorageRegistration, this,
                [](void* context, std::uint32_t count) noexcept {
                    return static_cast<Engine*>(context)->PrepareLogicVoiceStorage(count);
                })) throw harken::detail::LogicPreparationFailure{};
        // One park record per Logical Voice entry, indexed by ledger slot; only
        // Virtual Voices are active.
        if (!parkRecords.Reserve(resolved.voiceCapacity.Logical())) throw harken::detail::LogicPreparationFailure{};
        if (resolved.dynamicVoiceScheduling) {
            detail::CheckedGrow(dynamicCandidates, resolved.voiceCapacity.Logical(),
                                detail::LogicAllocSite::AudibilityParked);
            dynamicCandidates.reserve(resolved.voiceCapacity.Logical());
        }
        if (resolved.audibilityParkEnabled != 0) {
            detail::CheckedGrow(audibilityParkedSlots, resolved.voiceCapacity.Virtual(),
                                detail::LogicAllocSite::AudibilityParked);
            audibilityParkedSlots.reserve(resolved.voiceCapacity.Virtual());
            detail::CheckedGrow(audibilityParkedHandles, resolved.voiceCapacity.Virtual(),
                                detail::LogicAllocSite::AudibilityParked);
            audibilityParkedHandles.reserve(resolved.voiceCapacity.Virtual());
        }
        spatial.AttachRetainedProfileStorage(this, [](void* context, std::size_t live, std::size_t retained) noexcept {
            return static_cast<Engine*>(context)->PrepareRetainedProfileKeyStorage(live, retained);
        });
        busOwnerCookies.assign(resolved.maxBuses, 0);
        busTopologyOwnerIds.assign(resolved.maxBuses, 0);
        busTopologyOwners.assign(resolved.maxBusTopologyOwners,
                                 BusTopologyOwnerRecord{});
        previewMasterHolders.assign(resolved.maxBusTopologyOwners, PreviewMasterHolderV1{});
        currentWorldBusAdmission.assign(resolved.maxBusTopologyOwners,
                                        CurrentWorldBusAdmissionRowV1{});
        // Logic-side mirror of the effect type installed in each bus slot, used
        // to validate Vn_SetBusEffectParam against the correct type (the voice
        // effectSlotTypes analogue). Only installed slots own effect settings.
        busVolumePublished.assign(resolved.maxBuses, 0);
        busEffectSlotBypass.assign(resolved.maxBuses, 0);
        busFaderAfterSlots.assign(resolved.maxBuses, resolved.fxSlotsPerBus);
        // Per-bus mute/solo audibility state: every bus starts unmuted and
        // unsoloed (fully audible).
        busMuted.assign(resolved.maxBuses, 0);
        busSoloed.assign(resolved.maxBuses, 0);
        busSoloActiveCount = 0;
        busOutputLayout.assign(resolved.maxBuses, resolved.mixChannelLayout);
        busOutputLayout[0] = resolved.deviceChannelLayout;
        // QPC rate cached here, on the logic thread, for the Vn_Update
        // self-measurement conversions.
        cpuTicksPerSecond = CpuClockTicksPerSecond();
    }

    VnObjectId CurrentProjectId() const noexcept {
        if (packComposition.Authority() == PackAuthorityMode::Pack) {
            const auto* published = packComposition.Published();
            return published ? published->projectId : VnObjectId{};
        }
        const auto* identity = variables.CurrentWorldIdentity();
        return identity ? identity->projectId : VnObjectId{};
    }

    using OriginalPackIdentityLease = EngineOriginalPackIdentityLease;
#if defined(HARKEN_TEST_PACK_RESOURCE_OBSERVATION)
    void (*originalPackResourceAcquiredHookForTest)(Engine&, const PackPartitionLease&,
        PackResourceClosureToken, void*) = nullptr;
    void* originalPackResourceAcquiredContextForTest = nullptr;
#endif
    VnResult ReleaseOriginalPackIdentityLease(OriginalPackIdentityLease& original) noexcept;
    VnResult RetagOriginalPackIdentityLease(OriginalPackIdentityLease& original,
        PackLeaseSlice to) noexcept {
        if (original.receiver_ != this || !original.native_.Valid()) return VN_STALE_HANDLE;
        return packComposition.RetagLiveLease(original.OriginalLease(), to, &original.native_);
    }
private:
    VnResult ReleaseOriginalPackEpisode(PackComposition::OriginalLeaseEpisode& original) noexcept;
    VnResult AcquireOriginalPackIdentityLease(VnObjectId stableId, PackLeaseSlice slice,
        PackIdentityLookup* out, OriginalPackIdentityLease& original,
        std::uint64_t ownerPackStableId, const PackPartitionLease* caller) noexcept;
    void ShutdownOriginalPackIdentityLeasesAfterQuiescence() noexcept;
public:
    VnResult AcquirePackIdentityLease(
        VnObjectId stableId, PackIdentityLookup* out) noexcept {
        return AcquirePackIdentityLease(
            stableId, PackLeaseSlice::SharedActionAndDeferred, out);
    }

    VnResult AcquirePackIdentityLease(
        VnObjectId stableId, PackLeaseSlice slice,
        PackIdentityLookup* out, OriginalPackIdentityLease* original = nullptr,
        std::uint64_t ownerPackStableId = 0, const PackPartitionLease* caller = nullptr) noexcept;

    VnResult ReleasePackIdentityLease(
        const PackPartitionLease& lease) noexcept;

    bool CaptureTimelineVoiceInstallIdentity(
        VnVoiceHandle render, EngineTimelineVoiceInstallIdentity* out) const noexcept {
        const auto slot = static_cast<std::uint32_t>(render);
        if (out == nullptr || render == 0 || slot >= timelineVoiceInstallIdentities.size() ||
            timelineVoiceInstallIdentities[slot].renderHandle != render) return false;
        *out = timelineVoiceInstallIdentities[slot];
        return true;
    }

    VariableReadCutStatus CapturedTimelineStreamStartStatus(
        const EngineTimelineVoiceInstallIdentity& installed) noexcept;

    bool ClearTimelineVoiceInstallIdentity(VnVoiceHandle render) noexcept {
        const auto slot = static_cast<std::uint32_t>(render);
        if (render == 0 || slot >= timelineVoiceInstallIdentities.size() ||
            timelineVoiceInstallIdentities[slot].renderHandle != render) return false;
        timelineVoiceInstallIdentities[slot] = {};
        return true;
    }

    bool ClearOriginalTimelineVoiceInstallIdentity(VnVoiceHandle render,
        VoiceReleaseObserver originalRelease, TimelineArmToken originalArm) noexcept {
        EngineTimelineVoiceInstallIdentity actual{};
        if (!CaptureTimelineVoiceInstallIdentity(render, &actual) ||
            actual.releaseObserver.slot != originalRelease.slot ||
            actual.releaseObserver.targetSequence != originalRelease.targetSequence ||
            !OriginalSourceSubmissionRegistry::SameToken(actual.startArm, originalArm)) return false;
        return ClearTimelineVoiceInstallIdentity(render);
    }

    void InvalidateProjectGenerationReservations() noexcept {
        if (projectGenerationReservationDomain != nullptr &&
            projectGenerationReservationDomain->live) {
            projectGenerationReservationDomain->live = false;
            projectGenerationReservationDomain->liveEngine = nullptr;
            projectGenerationReservationDomain->epoch = 2;
        }
    }

    const OriginalPackIdentityLease* OriginalActionFiringPackLease(ActionFiringHandle firing) const noexcept {
        ActionFiringSnapshot actual{};
        if (!actionFirings.Capture(firing, &actual)) return nullptr;
        const auto* holder = originalActionFiringPackHolders.TryAt(actual.originalPackSlot);
        return holder && holder->firing_ == firing ? &holder->original_ : nullptr;
    }

    struct OriginalActionPackRange {
        ActionFiringHandle root;
        std::uint32_t first;
        std::uint32_t end;
    };

    // Capture before releasing the firing. Its pack holder stays bound until
    // the original lease is returned and the terminal tree has been released.
    OriginalActionPackRange OriginalPacksForRelease(ActionFiringHandle root) const noexcept {
        ActionFiringSnapshot actual{};
        if (actionFirings.Capture(root, &actual) && !actual.parent && !actual.childFiringCount) {
            const auto slot = actual.originalPackSlot;
            const auto* holder = originalActionFiringPackHolders.TryAt(slot);
            if (holder && holder->firing_ == root && holder->root_ == root)
                return {root, slot, slot + 1u};
        }
        return {root, 0, originalActionFiringPackHolders.ConstructedCount()};
    }

    bool OriginalActionFiringOwnsLease(OriginalActionPackRange packs,
        const PackPartitionLease& lease) const noexcept {
        for (auto slot = packs.first; slot < packs.end; ++slot) {
            const auto& holder = originalActionFiringPackHolders[slot];
            if (holder.firing_ != 0 && holder.root_ == packs.root &&
                packComposition.SameFullOriginalLease(holder.owner_.pack, lease)) return true;
        }
        return false;
    }

    bool PrepareActionFiringOwners(std::uint32_t count) noexcept;

    bool AdoptOriginalActionFiringPack(ActionFiringHandle firing,
        OriginalPackIdentityLease& original, const ActionFiringOwnerStamp& owner) noexcept;

    bool TransferOriginalDeferredPostActionPack(ActionDeferredRecordToken token,
        ActionFiringHandle firing, const ActionFiringOwnerStamp& owner) noexcept;

    bool OriginalDeferredPostActionTransferred(ActionDeferredRecordToken token,
        ActionFiringHandle firing) const noexcept;

    VnResult ReleaseOriginalActionFiringTree(OriginalActionPackRange packs) noexcept;

    void ForgetReleasedOriginalActionFiringTree(OriginalActionPackRange packs) noexcept {
        for (auto slot = packs.first; slot < packs.end; ++slot) {
            auto& holder = originalActionFiringPackHolders[slot];
            if (holder.firing_ == 0 || holder.root_ != packs.root) continue;
            if (!holder.returned_ || holder.original_.Valid()) {
                RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); continue;
            }
            holder.firing_ = 0; holder.root_ = 0; holder.owner_ = {}; holder.returned_ = false;
        }
    }

    bool MatchesOriginalDeferredPackRecord(ActionDeferredRecordToken token) const noexcept {
        if (!token.Valid() || token.slot >= originalDeferredPackHolders.size()) return false;
        const auto& original = originalDeferredPackHolders[token.slot];
        return original.record_.slot == token.slot && original.record_.generation == token.generation;
    }

    const OriginalPackIdentityLease* OriginalDeferredPackLease(ActionDeferredRecordToken token) const noexcept {
        if (!MatchesOriginalDeferredPackRecord(token)) return nullptr;
        const auto& original = originalDeferredPackHolders[token.slot];
        return original.original_.Valid() ? &original.original_ : nullptr;
    }

    bool OriginalDeferredPackFinalizationReady(ActionDeferredRecordToken token) const noexcept {
        if (!MatchesOriginalDeferredPackRecord(token)) return true;
        const auto& original = originalDeferredPackHolders[token.slot];
        return !original.original_.Valid() && (original.returned_ || original.transferred_);
    }

    void ForgetFinalizedOriginalDeferredPack(ActionDeferredRecordToken token) noexcept;

    VnResult ReleaseOriginalDeferredPack(ActionDeferredRecordToken token,
        const PackPartitionLease& lease) noexcept;

    VnResult RetagOriginalDeferredPack(ActionDeferredRecordToken token,
        const PackPartitionLease& lease) noexcept;

    bool SameOriginalPackLease(const PackPartitionLease& left,
        const PackPartitionLease& right) const noexcept {
        return packComposition.SameFullOriginalLease(left, right);
    }

    bool OriginalPackIdentityLeaseMatches(const OriginalPackIdentityLease& original,
        const PackPartitionLease& lease) const noexcept {
        return original.receiver_ == this && packComposition.MatchesOriginalLease(original.native_) &&
            packComposition.SameFullOriginalLease(original.OriginalLease(), lease);
    }

    bool OriginalDeferredClaimRetained(ActionDeferredRecordToken token,
        DeferredIntentToken pool, const PackPartitionLease& lease) const noexcept;

    bool PrepareOriginalDeferredPackCommit(const EngineActionDeferredScratch& scratch) const noexcept;

    void ConsumeOriginalDeferredPackPreparation(EngineActionDeferredScratch& scratch) noexcept;

    bool BindOriginalDeferredPlayAttempt(EngineActionPlayStorage& storage,
        ActionDeferredRecordToken token, const PackPartitionLease& lease) noexcept;

    void MarkOriginalDeferredHeldCancellation(ActionDeferredRecordToken token) noexcept {
        if (MatchesOriginalDeferredPackRecord(token))
            originalDeferredPackHolders[token.slot].heldCancellationOwned_ = true;
    }

    bool OriginalDeferredHeldCancellationPending(ActionDeferredRecordToken token) const noexcept {
        return MatchesOriginalDeferredPackRecord(token) &&
            originalDeferredPackHolders[token.slot].heldCancellationOwned_;
    }

    bool OriginalDeferredClaimFinalizationPending(ActionDeferredRecordToken token) const noexcept {
        return MatchesOriginalDeferredPackRecord(token) &&
            originalDeferredPackHolders[token.slot].claimFinalizationPending_;
    }

private:
    OriginalPackIdentityLease* OriginalPreparingPackOwner(EngineActionPlayStorage& storage) noexcept {
        if (storage.originalPackLease.Valid()) return &storage.originalPackLease;
        const auto token = storage.originalDeferredPackRecord;
        if (!MatchesOriginalDeferredPackRecord(token)) return nullptr;
        auto& original = originalDeferredPackHolders[token.slot];
        return original.original_.Valid() ? &original.original_ : nullptr;
    }
public:
    bool InvocationBorrowsOriginalDeferredPack(const EnginePlayableStartRow& invocation) const noexcept {
        const auto* storage = invocation.preparingStorage;
        return storage != nullptr && storage->generation == invocation.preparingStorageGeneration &&
            storage->originalDeferredPackRecord.Valid() &&
            OriginalDeferredPackLease(storage->originalDeferredPackRecord) != nullptr;
    }

    bool ActionPlanWorkspaceFits(std::uint32_t steps, std::uint32_t firings) const noexcept {
        const auto plays = std::min<std::size_t>(steps, actionPlayScratch.size());
        return firings <= actionFiringPlanScratch.size() && steps <= actionStepPlanScratch.size() &&
            steps <= actionVariableWriteScratch.size() && steps <= actionSelectionResetScratch.size() &&
            steps <= actionFixedSelectionCommitInputs.size() && steps <= actionQueueResetScratch.size() &&
            steps <= actionQueueCheckpointResetScratch.size() && plays <= actionPlayAttemptTokens.size() &&
            plays <= initialPendingVariableOwnerScratch.size();
    }
    bool PrepareActionPlanWorkspace(std::uint32_t steps, std::uint32_t firings) noexcept;
    bool PrepareImmediateEntryStorage(EngineImmediateEntryAttempt& attempt,
                                     EngineImmediateEntryStorageDemand demand) noexcept;
    bool EnsureImmediateEntryAttempt(std::uint32_t slot) noexcept {
        if (slot < immediateEntryAttempts.size()) return true;
        if (slot != immediateEntryAttempts.size() || slot == UINT32_MAX || memguard::IsAudioTagged()) return false;
        if (immediateEntryAttempts.ConstructThrough(slot + 1u)) return true;
        detail::RecordLogicAllocFailure(detail::LogicAllocSite::EngineStorage);
        return false;
    }
    std::size_t ImmediateEntryAttemptStorageBytes() const noexcept;

    DeferredTreeWidths deferredTreeWidths;
    std::uint32_t borrowedTreeWidth = 0;
    ActionFiringHandle preparingDeferredTreeOwner = 0;
    struct DeferredTreeBacking final : ActionTreeBacking, PreparedTreeWidth {
        std::uint32_t renderScratch = 0;
        std::uint64_t* heldRenderScratch = nullptr;
        ~DeferredTreeBacking() override {
            if (heldRenderScratch != nullptr) *heldRenderScratch -= renderScratch;
        }
        bool AddRenderScratch(std::uint64_t count) noexcept {
            if (count > UINT32_MAX - renderScratch) return false;
            renderScratch += static_cast<std::uint32_t>(count);
            return true;
        }
        StableStoragePreparation arms;
        std::uint32_t armCount = 0;
        bool AddArms(std::uint64_t count) noexcept {
            if (count > UINT32_MAX - armCount) return false;
            armCount += static_cast<std::uint32_t>(count);
            return true;
        }
        StableSlotStorage<EngineActionPlayScratch>::Preparation attempts;
        StableStoragePreparation variableControls;
        std::uint32_t controlCount = 0;
        QueueInstanceTable::BackingPreparation queues;
        std::uint32_t queueCount = 0;
        std::uint32_t conditionalCount = 0;
        StableStoragePreparation banks;
        EngineQueueScheduleStorage::Preparation schedules;
        QueueScheduleShape scheduleShape{};
        std::uint32_t bankCount = 0;
        bool AddQueueBanks(std::uint32_t queues, std::uint32_t continuations, QueueScheduleShape shape) noexcept {
            const auto count = static_cast<std::uint64_t>(queues) + continuations;
            if (count > UINT32_MAX - bankCount) return false;
            bankCount += static_cast<std::uint32_t>(count);
            scheduleShape = QueueScheduleShape::Maximum(scheduleShape, shape);
            return true;
        }
        DecisionTable::BackingPreparation decisions;
        ArmGroupTable::BackingPreparation groups;
        std::uint32_t groupCount = 0;
        std::uint32_t groupMembers = 0;
        std::vector<std::uint32_t> completionWidths;
        CompositeCompletionOwnerPool::BackingPreparation completions;
        std::uint32_t count = 0;
        bool Include(std::uint32_t additional, std::uint32_t rows, std::uint32_t controls,
                     std::uint32_t queueRows, std::uint32_t conditionalRows,
                     std::uint64_t groupsNeeded, std::uint64_t membersNeeded) noexcept {
            if (additional > UINT32_MAX - count || controls > UINT32_MAX - controlCount ||
                queueRows > UINT32_MAX - queueCount || conditionalRows > UINT32_MAX - conditionalCount) return false;
            if (groupsNeeded > UINT32_MAX - groupCount || membersNeeded > UINT32_MAX - groupMembers) return false;
            groupCount += static_cast<std::uint32_t>(groupsNeeded);
            groupMembers += static_cast<std::uint32_t>(membersNeeded);
            queueCount += queueRows;
            conditionalCount += conditionalRows;
            controlCount += controls;
            count += additional;
            width = std::max(width, rows);
            return true;
        }
    };
    std::uint32_t RequiredDeferredTreeWidth() const noexcept {
        return deferredTreeWidths.empty() ? 0 : *deferredTreeWidths.rbegin();
    }
    bool FitsDeferredTree(const EngineActionPlayStorage& storage, std::uint32_t width) const noexcept {
        return storage.containerStoragePrepared && storage.frontierPolicies.size() >= width &&
            storage.queueRoleCapacity >= width && storage.FitsControlTree(width) &&
            storage.ownerLedger.DomainCapacity(FrontierOwnerKind::Voice) >= std::min(width, voices.Capacity());
    }
    bool CanPrepareIdleTree(const EngineActionPlayScratch& scratch, std::uint32_t width) const noexcept {
        return ActionPlaySlotReusable(scratch) && (width == 0 || FitsDeferredTree(scratch.storage, width) ||
            scratch.playableTreeExecutor.CanGrowReservations());
    }
    bool PrepareIdleTree(std::uint32_t slot, std::uint32_t width) noexcept;
    bool PrepareDeferredMixerScratch(std::uint32_t slots, std::uint64_t future) noexcept {
        const auto count = slots + std::min<std::uint64_t>(voices.Capacity() - slots, future);
        return mixer.PrepareVoiceBacking(static_cast<std::uint32_t>(count));
    }
    bool PrepareDeferredTrees(DeferredTreeBacking& backing) noexcept;
    struct BorrowedTree {
        std::uint32_t& active;
        const std::uint32_t previous;
        StableSlotStorage<EngineActionPlayScratch>::PreparedUse use;
        ActionFiringHandle& controlOwner;
        const ActionFiringHandle previousOwner;
        std::uint32_t& borrowedScratch;
        const std::uint32_t previousScratch;
        std::optional<CompositeCompletionOwnerPool::PreparedUse> composites;
        std::optional<ArmGroupTable::PreparedUse> groups;
        std::optional<StableStoragePreparedUse> decisions;
        std::optional<StableStoragePreparedUse> arms;
        std::optional<StableStoragePreparedUse> banks;
        std::optional<EngineQueueScheduleStorage::PreparedUse> schedules;
        BorrowedTree(Engine& engine, const DeferredTreeBacking* held, ActionFiringHandle owner, bool stopping) noexcept
            : active(engine.borrowedTreeWidth), previous(active), use(held ? held->attempts.Use() : decltype(use){}),
              controlOwner(engine.preparingDeferredTreeOwner), previousOwner(controlOwner),
              borrowedScratch(engine.borrowedRenderScratch), previousScratch(borrowedScratch) {
            if (held != nullptr) borrowedScratch = held->renderScratch;
            if (held) {
                if (owner && held->bankCount && !engine.nativeRuntimeBackingInUse) {
                    banks.emplace(held->banks.Use());
                    schedules.emplace(held->schedules.Use());
                }
                if ((owner || stopping) && held->arms.Valid() && !engine.nativeRuntimeBackingInUse)
                    arms.emplace(held->arms.Use());
                active = held->width;
                controlOwner = held->controlCount != 0 || held->queueCount != 0 || held->groupCount != 0 ? owner : 0;
                if (owner && !held->completionWidths.empty() && !engine.nativeRuntimeBackingInUse)
                    composites.emplace(engine.compositeCompletionOwners, &held->completions);
                if (owner && held->groups.Valid() && !engine.nativeRuntimeBackingInUse) {
                    groups.emplace(engine.armGroups, &held->groups);
                    decisions.emplace(held->decisions.Use());
                }
            }
        }
        BorrowedTree(const BorrowedTree&) = delete;
        ~BorrowedTree() {
            borrowedScratch = previousScratch;
            active = previous;
            controlOwner = previousOwner;
        }
    };
    BorrowedTree UseDeferredTrees(ActionFiringHandle firing, ActionFiringHandle controlOwner, bool stopping = false) noexcept {
        return {*this, static_cast<const DeferredTreeBacking*>(actionFirings.TreeBackingFor(firing)), controlOwner, stopping};
    }
    const DeferredTreeBacking* DeferredBackingFor(const EnginePlayableServiceRow* service) const noexcept {
        const auto owner = service && service->InvocationValid() ? service->Invocation().deferredTreeOwner : 0;
        return owner ? static_cast<const DeferredTreeBacking*>(actionFirings.TreeBackingFor(owner)) : nullptr;
    }
    QueueInstanceTable::BackingUse UseDeferredQueueRows(const EnginePlayableServiceRow* service) const noexcept {
        const auto* backing = DeferredBackingFor(service);
        return QueueInstanceTable::BackingUse(backing ? &backing->queues : nullptr);
    }
    VariableControlInstanceStatus PrepareVariableControlInstance(const EnginePlayableServiceRow& service,
        const VariableControlInstanceCreateRequest& request, PreparedVariableControlInstance* result) noexcept {
        const auto* backing = DeferredBackingFor(&service);
        auto use = backing ? backing->variableControls.Use() : StableStoragePreparedUse{};
        return variableControlInstances.PrepareAcquire(request, result);
    }
    bool EnsureActionPlaySlot(std::uint32_t slot, bool needsContainerState = true) noexcept;
    bool PreparePrivateInitialVcLaneStorage(EngineActionPlayScratch& scratch) noexcept;
    static bool ActionPlaySlotReusable(const EngineActionPlayScratch& scratch) noexcept {
        return scratch.storage.phase == EngineFrontierAttemptPhase::Free && scratch.storage.generation != UINT64_MAX;
    }
    bool PrepareActionPlayBacking(std::uint32_t low, std::uint32_t high,
        StableSlotStorage<EngineActionPlayScratch>::Preparation* out, PreparedTreeWidth* tree = nullptr) noexcept;
    bool ProtectActionPlayBackingForAcquire(std::uint32_t slot) noexcept {
        const auto width = RequiredDeferredTreeWidth();
        return actionPlayScratch.ProtectBackingForAcquire(slot,
            [this, width](const auto& scratch) noexcept { return CanPrepareIdleTree(scratch, width); },
            [this, width](std::uint32_t next) noexcept { return PrepareIdleTree(next, width); }, width != 0);
    }
    std::size_t ActionPlayStorageBytes() const noexcept {
        return actionPlayStorage.RequestedBytes() + actionPlayScratch.RequestedBytes();
    }
    std::size_t ActionPlayDirectoryBytes() const noexcept {
        return actionPlayStorage.DirectoryBytes() + actionPlayScratch.DirectoryBytes();
    }
    std::size_t ActionPlayCommittedBytes() const noexcept {
        return actionPlayStorage.CommittedBytes() + actionPlayScratch.CommittedBytes();
    }
    std::size_t ActionPlayReservedBytes() const noexcept {
        return actionPlayStorage.ReservedBytes() + actionPlayScratch.ReservedBytes();
    }
    // Disjoint owned allocations; row requests, committed pages and VA remain separate measures.
    std::size_t ActionPlayDynamicBytes() const noexcept;
    std::size_t PrivateImmediateEntryResultStorageBytes() const noexcept {
        std::size_t bytes = 0;
        for (const auto& service : playableServices)
            bytes += service.privateImmediateEntry.results.capacity() * sizeof(ImmediateLanePrivateEntryResultCell);
        return bytes;
    }
    std::size_t PendingSelectionStorageBytes() const noexcept;
    std::size_t CapturedVoiceStorageBytes() const noexcept;
    mutable std::uint64_t capturedVoiceAccountingEpoch = 0;
    std::size_t PreparationStorageBytes() const noexcept;

    bool RecordOriginalWorldNoPackPreparation(EngineActionPlayScratch& scratch,
        const ActionObjectRefV1& target) noexcept {
        return RecordOriginalWorldNoPackPreparation(scratch, target, variables.CurrentPlayableWorld());
    }
    bool RecordOriginalWorldNoPackPreparation(EngineActionPlayScratch& scratch,
        const ActionObjectRefV1& target, const PlayableWorldViewV1& world) noexcept;
    bool HasOriginalWorldNoPackPreparation(const EngineActionPlayStorage& storage) const noexcept {
        const auto& original = storage.originalWorldNoPackPreparation;
        return original.receiver_ == this && original.storage_ == &storage && storage.generation != 0 &&
            original.storageGeneration_ == storage.generation && original.worldGeneration_ != 0 &&
            !storage.originalPackLease.Valid() && !storage.originalDeferredPackRecord.Valid();
    }
    bool PrepareOriginalPlayableServiceStorage(EnginePlayableServiceRow& row,
        PlayableInstanceHandle owner, std::uint64_t epoch, EnginePlayableStartRow& invocation,
        bool rootService, EngineActionPlayScratch::PreparedVariableControlOwnerContext* context,
        EngineActionPlayStorage* preparingStorage = nullptr,
        const EnginePlayableServiceRow* preparingParent = nullptr) noexcept;

    bool MatchesOriginalPlayableServiceStorage(const EnginePlayableServiceRow& row) const noexcept {
        if (row.identity.slot >= originalPlayableServiceLifetimeHolders.size()) return false;
        const auto& original = originalPlayableServiceLifetimeHolders[row.identity.slot];
        return original.engine_ == this && original.service_ == &row &&
            original.invocation_ == row.invocation && original.reference_.token == row.identity &&
            original.reference_.owner == row.ownerInstance && original.reference_.epoch == row.ownerEpoch &&
            original.reference_.invocationGeneration == row.invocationGeneration && row.InvocationValid() &&
            playablePartitions.OriginalStorageMatches(original.baseline_, row.partition, row.identity);
    }

    bool MatchesOriginalPlayableServicePackDuty(
        const OriginalPlayableServiceLifetimeHolder& original) const noexcept;

    bool BorrowOriginalPlayableServiceLifetime(const OriginalPlayableServiceLifetimeHolder& original,
        OriginalPlayableServiceLifetimePin* out) noexcept;

    bool MatchesOriginalPlayableServiceLifetime(const OriginalPlayableServiceLifetimePin& loan) const noexcept;

    bool CanReclaimOriginalPlayableServiceStorage(const EnginePlayableServiceRow& row) const noexcept {
        return MatchesOriginalPlayableServiceStorage(row) && playablePartitions.OriginalStorageReclaimReady(
            originalPlayableServiceLifetimeHolders[row.identity.slot].baseline_);
    }

    OriginalPendingVariableGroupHolder* PreparedPendingVariableGroupFor(
        const EngineActionPlayStorage& storage) noexcept {
        const auto slot = actionPlayStorage.IndexOf(storage);
        return preparedPendingVariableGroups.IsConstructed(slot) ? &preparedPendingVariableGroups[slot] : nullptr;
    }

    OriginalPendingOrdinarySelectionHolder* PendingOrdinarySelectionFor(
        const EngineActionPlayStorage& storage) noexcept {
        const auto slot = actionPlayStorage.IndexOf(storage);
        return pendingOrdinarySelections.IsConstructed(slot) ? &pendingOrdinarySelections[slot] : nullptr;
    }

    static bool SameSelectionServiceReference(const EnginePlayableServiceReference& left,
        const EnginePlayableServiceReference& right) noexcept {
        return left.token == right.token && left.owner == right.owner && left.epoch == right.epoch &&
            left.invocationGeneration == right.invocationGeneration;
    }

    static bool SameSelectionProducerIdentity(const SelectionPendingBatchIdentityV1& left,
        const SelectionPendingBatchIdentityV1& right) noexcept {
        return left.world == right.world && left.worldSemanticFingerprint == right.worldSemanticFingerprint &&
            left.rootStableId == right.rootStableId && left.callerSeed == right.callerSeed &&
            left.acceptedPostOrdinal == right.acceptedPostOrdinal && left.ticket == right.ticket &&
            left.emitterSlot == right.emitterSlot && left.emitterGeneration == right.emitterGeneration &&
            left.eventBegin == right.eventBegin && left.eventCount == right.eventCount && left.operationIndexed == right.operationIndexed && left.perOperationFrames == right.perOperationFrames;
    }

    EnginePendingSelectionBatch* ResolvePendingSelectionCensusProducer(
        const EngineInitialSelectionProducer& cell) noexcept;

    bool MatchesPendingSelectionCensus(EngineImmediateEntryAttempt& attempt) noexcept;

    bool PreparePendingSelectionCensusCommitInputs(EngineImmediateEntryAttempt& attempt,
        std::uint32_t* count) noexcept;

    bool ReturnPendingSelectionCensusProducer(const OriginalPendingVariableProducerRetention::Pin& producer,
        const EnginePlayableServiceReference& reference) noexcept;

    bool MatchesPendingOrdinarySelection(const OriginalPendingOrdinarySelectionHolder& holder,
        const EngineActionPlayStorage& storage, const EnginePlayableServiceRow& row) const noexcept;

    bool PreparePendingOrdinarySelection(EngineActionPlayScratch& scratch,
        const PlayableInstanceTable::PreparedParentLinksProof& links) noexcept;

    bool AcceptPendingOrdinarySelection(EngineActionPlayScratch& scratch) noexcept;

    bool CancelPendingOrdinarySelectionCandidate(OriginalPendingOrdinarySelectionHolder& holder) noexcept;
    bool HasPendingOrdinarySelection(const EngineImmediateEntryAttempt& attempt) const noexcept;
    enum class PendingOrdinarySelectionResult : std::uint8_t { Ready, Waiting, Refused, Rejected };
    PendingOrdinarySelectionResult ServicePendingOrdinarySelections(
        EngineImmediateEntryAttempt& attempt, std::uint64_t anchor,
        VnRuntimeFaultCategory* failureCategory = nullptr) noexcept;

    bool ClosePendingOrdinarySelection(OriginalPendingOrdinarySelectionHolder& holder) noexcept;

    bool BorrowOriginalPendingVariableProducer(OriginalPendingVariableProducerRetention& original,
        EngineActionPlayStorage& storage, const EnginePlayableServiceRow& row,
        OriginalPendingVariableProducerRetention::Pin* out) noexcept;

    bool StagePendingVariableLeafSource(const CommandRecord& header,
        const TimelineArmTable::PreparedCommitProof& arm,
        const VoicePool::PreparedCommitProof& voice,
        OriginalSourceLifetimePin&& source, VoicePool::OriginalSourceBodyLifetimePin&& body,
        ProgramGeneration program, PlayableInstanceHandle parent, std::uint64_t startFrame,
        VoiceReleaseObserver release) noexcept;

    bool MatchesPendingVariableGroupLeaf(const OriginalPendingVariableGroupHolder& group,
        std::uint32_t index) const noexcept;

    bool MatchesPendingVariableGroupFutureSource(const OriginalPendingVariableFutureSource& original) const noexcept;

    bool MatchesPendingVariableSourceAssociation(const OriginalPendingVariableLeafSource& holder) const noexcept {
        if (holder.group == nullptr) return holder.domain == OriginalPendingVariableLeafSource::Domain::Unbound;
        if (holder.domain == OriginalPendingVariableLeafSource::Domain::Current)
            return MatchesPendingVariableGroupLeaf(*holder.group, holder.leafIndex);
        return holder.domain == OriginalPendingVariableLeafSource::Domain::QueueFuture &&
            holder.leafIndex < pendingVariableFutureSources.size() &&
            MatchesPendingVariableGroupFutureSource(pendingVariableFutureSources[holder.leafIndex]);
    }

    bool MatchesPendingVariableGroupRetirementFutureCensus(
        const OriginalPendingVariableGroupHolder& group) const noexcept;

    bool CanMovePendingVariableGroupSources(const OriginalPendingVariableGroupHolder& group) const noexcept;

    void RebindMovedPendingVariableGroupSources(OriginalPendingVariableGroupHolder& old,
        OriginalPendingVariableGroupHolder& moved) noexcept;

    bool ReturnScheduleCohortSourceAfterPhysicalRelease(TimelineArmToken arm) noexcept;
    void ReturnScheduleCohortSourceLoansAfterQuiescence() noexcept;

    void ReturnPendingVariableLeafSource(OriginalPendingVariableLeafSource& holder) noexcept;

    bool ReturnPendingVariableLeafSourceAfterPhysicalRelease(TimelineArmToken arm) noexcept;

    void ServicePendingVariableLeafSources() noexcept;

    bool ReturnPendingVariableGroupLeafSources(OriginalPendingVariableGroupHolder& group) noexcept;

    enum class PendingVariableGroupLeafRetirementResult : std::uint8_t { Waiting, Settled, Refused };

    PendingVariableGroupLeafRetirementResult RequestPendingVariableGroupLeafRetirement(
        EngineActionPlayScratch& scratch, const EngineImmediateEntryAttempt& attempt,
        const PrivateImmediateLanePlacementProof& placement) noexcept;

    bool ReturnPendingVariableGroupRetiredLeafStorage(EngineActionPlayScratch& scratch,
        const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement) noexcept {
        auto* group = OriginalPendingVariableGroupForPlacement(scratch, attempt, placement);
        return group != nullptr && ReturnPendingVariableGroupRetiredLeafStorage(*group);
    }

    bool PendingVariableGroupSourcesSettled(const OriginalPendingVariableGroupHolder& group) const noexcept;

    bool PendingVariableGroupHasRetiredArm(const OriginalPendingVariableGroupHolder& group,
        TimelineArmToken arm) const noexcept;

    bool CapturePendingVariableRetiredFutureTerminal(const OriginalPendingVariableFutureSource& original,
        SourceTerminalToken* out) const noexcept {
        if (original.group == nullptr || original.group->engine != this || !original.group->accepted ||
            !std::any_of(pendingVariableFutureSources.begin(), pendingVariableFutureSources.end(),
                [&](const auto& member) { return &member == &original; })) return false;
        return originalSourceSubmissions.CapturePendingInstalledSourceRetirementTerminal(
            original.retirement, original.arm, original.sourceIdentity, original.release, out);
    }

    bool ReturnPendingVariableGroupRetiredLeafStorage(OriginalPendingVariableGroupHolder& originalGroup) noexcept;

    bool PendingVariableRetiredSourceMatches(const EnginePreparedTimelineVoiceStart& start,
        bool requireTerminalReturn = false) const noexcept;

    void ObservePendingVariableSourceTerminalReturn(SourceTerminalToken token,
        const SourceTerminalRecord& source) noexcept;

    bool BindPendingVariableGroupInitialLeafSources(EngineActionPlayScratch& scratch,
        const PlayableInstanceTable::PreparedParentLinksProof& links) noexcept;

    bool BindPendingVariableGroupQueueFutureSources(EngineActionPlayScratch& scratch,
        const PlayableInstanceTable::PreparedParentLinksProof& links) noexcept;
    bool CapturePendingVariableQueueNativeOrigins(EngineActionPlayScratch& scratch,
        const PlayableInstanceTable::PreparedParentLinksProof& links) noexcept;
    bool MatchesPendingVariableQueueRecordChains(const EngineImmediateEntryAttempt& attempt) const noexcept;
    bool MatchesPendingVariableQueueNativeOrigins(const OriginalPendingVariableGroupHolder& group) const noexcept;
    bool CanTransferPendingVariableQueueNativeOrigins(EngineActionPlayScratch& scratch,
        const EngineImmediateEntryAttempt& attempt) noexcept;
    void TransferPendingVariableQueueNativeOrigins(OriginalPendingVariableGroupHolder& group) noexcept;
    bool ReturnDisposedPendingVariableQueueNativeOrigins(OriginalPendingVariableGroupHolder& group) noexcept;
    static void ObservePendingVariableQueueNativeDisposal(void* context,
        ScheduleGroupSliceIdentity identity, std::uint64_t root, std::uint64_t domain) noexcept;

    bool PreparePendingVariableGroupRetentions(EngineActionPlayScratch& scratch,
        const PlayableInstanceTable::PreparedParentLinksProof& links,
        OriginalPendingVariableGroupHolder* prepared) noexcept;

    bool SealPendingVariableGroupInitialSideNativeGroup(EngineActionPlayScratch& scratch,
        EnginePlayableServiceRow& service, bool discrete, const ScheduleGroupSliceIdentity& identity,
        const ScheduleGroupSliceInput& input) noexcept;

    bool AcceptPendingVariableGroup(EngineActionPlayScratch& scratch) noexcept;

    bool ClosePendingVariableGroupsForAttempt(EngineActionPlayStorage& storage) noexcept;

    void ServicePublishedPendingVariableGroups() noexcept;

    bool ClosePendingVariableGroupForService(const EnginePlayableServiceRow& row) noexcept;

    bool CancelInitialSelectionBatchesForEmitter(VnEmitterHandle emitter) noexcept;

    bool IsRegisteredPrivateVcProducerFor(const EngineActionPlayScratch& scratch,
        const EngineImmediateEntryAttempt& attempt, bool requirePreparedLeaves = true) noexcept;

    OriginalPendingVariableGroupHolder* OriginalPendingVariableGroupForProducer(
        EngineActionPlayScratch& scratch, const EngineImmediateEntryAttempt& attempt) noexcept {
        return OriginalPendingVariableGroupForPreparing(scratch, attempt, false);
    }

    OriginalPendingVariableGroupHolder* OriginalPendingVariableGroupForPublication(
        EngineActionPlayScratch& scratch, const EngineImmediateEntryAttempt& attempt) noexcept {
        return OriginalPendingVariableGroupForPreparing(scratch, attempt, true);
    }

    OriginalPendingVariableGroupHolder* OriginalPendingVariableGroupForRetirementAbort(
        EngineActionPlayScratch& scratch, const EngineImmediateEntryAttempt& attempt) noexcept {
        if (!attempt.producerAbortPending || !attempt.producerAbortRetiredSources ||
            !attempt.producerAbortPendingVariableStop || attempt.privateVcProducerCount != 0) return nullptr;
        auto* group = OriginalPendingVariableGroupForPreparing(scratch, attempt, false, true);
        return group != nullptr && PendingVariableGroupSourcesSettled(*group) ? group : nullptr;
    }

    bool MatchesPendingVariableRetiredInitialSide(const OriginalPendingVariableGroupHolder& group,
        const EnginePlayableServiceRow& service,
        const VariableControlInstanceTable::OriginalInitialSideReceipt& receipt,
        VariableControlSide side) noexcept;

    bool MatchesPendingVariableRetiredNativeScope(const OriginalPendingVariableGroupHolder& group,
        const ScheduleGroupSliceIdentity& identity, std::uint64_t root, std::uint64_t anchor,
        const ScheduleGroupSliceInput& input) noexcept;

    OriginalPendingVariableGroupHolder* OriginalPendingVariableGroupForPreparing(
        EngineActionPlayScratch& scratch, const EngineImmediateEntryAttempt& attempt,
        bool publicationPreflight, bool retirementAbort = false) noexcept;

    OriginalPendingVariableGroupHolder* OriginalPendingVariableGroupForPlacement(
        EngineActionPlayScratch& scratch, const EngineImmediateEntryAttempt& attempt,
        const PrivateImmediateLanePlacementProof& placement) noexcept;

    bool CanBeginPendingVariableGroupReprepare(EngineActionPlayScratch& scratch,
        const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement,
        bool settled, std::array<TimelineArmObservation, kMaxKnownScheduleLeaves>* outObservations = nullptr) noexcept;

    bool BeginPendingVariableGroupReprepare(EngineActionPlayScratch& scratch,
        const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement) noexcept;

    OriginalPendingVariableGroupHolder* OriginalPendingVariableGroupForReprepare(
        EngineActionPlayScratch& scratch, const EngineImmediateEntryAttempt& attempt) noexcept;

    bool ServicePendingVariableGroupReprepare(EngineActionPlayScratch& scratch,
        EngineImmediateEntryAttempt& attempt) noexcept;
    bool CanBeginPendingVariableQueueReprepare(EngineActionPlayScratch& scratch,
        const EngineImmediateEntryAttempt& attempt, const OriginalPendingVariableGroupHolder& group,
        bool settled, std::array<TimelineArmObservation, kMaxKnownScheduleLeaves>* observations = nullptr) noexcept;
    bool BeginPendingVariableQueueReprepare(EngineActionPlayScratch& scratch,
        const EngineImmediateEntryAttempt& attempt, OriginalPendingVariableGroupHolder& group) noexcept;
    bool ReturnPendingVariableQueueReprepareReaders(EngineActionPlayScratch& scratch,
        EngineImmediateEntryAttempt& attempt, OriginalPendingVariableGroupHolder& group) noexcept;
    bool ReturnPendingVariableQueueReprepareRecords(EngineImmediateEntryAttempt& attempt) noexcept;
    bool ServicePendingVariableQueueReprepare(EngineActionPlayScratch& scratch,
        EngineImmediateEntryAttempt& attempt, OriginalPendingVariableGroupHolder& group) noexcept;

    bool BeginRegisteredPendingVariableCohortReprepare(EngineImmediateEntryAttempt& attempt,
        const PrivateImmediateLanePlacementProof& placement, bool reserveForReplacement = true,
        bool* waiting = nullptr) noexcept;
    bool RegisteredPendingVariableCohortRepreparePending(const EngineImmediateEntryAttempt& attempt) noexcept;
    bool MatchesRegisteredPendingVariableCohortReprepare(const EngineActionPlayScratch& producer,
        const EngineImmediateEntryAttempt& attempt) noexcept;
    bool ServiceRegisteredPendingVariableCohortReprepare(EngineImmediateEntryAttempt& attempt) noexcept;
    bool CancelRegisteredPendingVariableCohortReprepare(EngineImmediateEntryAttempt& attempt) noexcept;

    // A feature view includes fields embedded in other rows; do not add it to owned totals.
    std::size_t PendingVariableGroupStorageBytes() const noexcept;

    bool ReclaimPendingVariableGroupDecisions(OriginalPendingVariableGroupHolder& group) noexcept;

    // Acquire every requested side before preparing any shared-cut leaf use.
    // The synchronous closure cannot publish, call Update or reenter another producer.
    template <typename PrepareChildren>
    bool WithPendingVariableGroupInitialSidesReplacement(EngineActionPlayScratch& scratch,
        const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement,
        const std::array<bool, 2> sides,
        const std::array<PreparedDecisionReservation*, 2>& replacements,
        PrepareChildren&& prepareChildren) noexcept {
        if (pendingVariableGroupReplacementActive || attempt.producerAbortPending || (!sides[0] && !sides[1]) ||
            (!sides[0] && replacements[0] != nullptr) || (!sides[1] && replacements[1] != nullptr)) return false;
        auto* group = placement.Valid() ? OriginalPendingVariableGroupForPlacement(scratch, attempt, placement)
            : OriginalPendingVariableGroupForReprepare(scratch, attempt);
        if (group == nullptr || !variables.CanReleaseReadCut(group->cut) ||
            (!placement.Valid() && (!group->ReprepareReady() || attempt.lane.Valid())) ||
            !ReclaimPendingVariableGroupDecisions(*group)) return false;
        if (group->leafRetirement == OriginalPendingVariableGroupHolder::LeafRetirement::Requesting ||
            group->leafRetirement == OriginalPendingVariableGroupHolder::LeafRetirement::Failed) return false;
        auto& row = *scratch.row;
        const auto controller = playableInstances.Classify(row.ownerInstance);
        VariableControlInstanceSnapshot control{};
        if (!controller.live || controller.kind != PlayableKind::Container ||
            controller.lifecycle != PlayableLifecycle::Active || controller.scheduleEpoch != row.ownerEpoch ||
            row.variableControlAcceptedEpoch != row.ownerEpoch || row.ticket == 0 ||
            scratch.continuationTransportEpoch != timelinePool.Epoch() ||
            !variableControlInstances.Capture(row.variableControlInstance, &control) ||
            control.rootInstance != row.ownerInstance || control.world != row.Invocation().worldGeneration ||
            control.containerStableId != row.root.stableId ||
            control.programSemanticFingerprint != row.root.expectedProgramSemanticFingerprint) return false;
        const std::array<DecisionToken, 2> old{row.variableControlDiscreteDecision, row.variableControlContinuousDecision};
        const std::array<BankVersionToken, 2> banks{row.variableControlDiscreteBank, row.variableControlContinuousBank};
        const std::array<LogicCommitSequence, 2> tickets{row.variableControlDiscreteTicket, row.variableControlContinuousTicket};
        for (std::uint32_t slot = 0; slot < sides.size(); ++slot) {
            if (!sides[slot]) continue;
            const auto side = slot == 0 ? VariableControlSide::Discrete : VariableControlSide::Continuous;
            if (!variableControlInstances.MatchesOriginalInitialSideReceipt(group->initialSides[slot],
                    row.variableControlInstance, side, old[slot], banks[slot])) return false;
            if (!old[slot].Valid()) {
                if (tickets[slot] != 0) return false;
                continue;
            }
            const auto* baseline = ResolveOriginalSingleDecisionBaseline(this, decisions, old[slot]);
            const auto& input = group->initialDecisionInputs[slot];
            auto current = input;
            current.ticket.sequence = tickets[slot];
            if (baseline == nullptr || tickets[slot] != row.ticket ||
                input.world != control.world || input.transport != timelinePool.Epoch() ||
                input.expectedContinuationGeneration != row.ownerEpoch || input.ticket.Valid() ||
                !decisions.MatchesOriginalDecisionFactory(*baseline, input) ||
                !decisions.MatchesOpenReservation(old[slot], current) ||
                decisions.ResolveFrontierActivation(old[slot]) != nullptr || decisions.HasFrontierDecisionBinding(old[slot])) return false;
        }
        for (std::uint32_t leaf = 0; leaf < group->leafCount; ++leaf) {
            if (group->leafRetirement != OriginalPendingVariableGroupHolder::LeafRetirement::None) {
                if (group->leafRetirement != OriginalPendingVariableGroupHolder::LeafRetirement::Settled ||
                    !originalSourceSubmissions.PendingInstalledSourceRetirementSettled(
                        group->leafRetirementReceipts[leaf], group->leafArms[leaf])) return false;
                continue;
            }
            if (!MatchesPendingVariableGroupLeaf(*group, leaf)) return false;
            const auto* arm = timelineArms.Resolve(group->leafArms[leaf]);
            if (arm == nullptr || !arm->pendingImmediateStart || arm->startBound ||
                arm->startedBlockSequence.load(std::memory_order_acquire) != 0 ||
                arm->frontierOperation.Valid() || arm->frontierAdmission != nullptr ||
                arm->frontierAdmissionLease != nullptr ||
                arm->frontierActiveLease.load(std::memory_order_acquire) != nullptr) return false;
        }
        std::array<DecisionToken, 2> next = old;
        std::array<DecisionReserveRequest, 2> nextInputs{};
        std::array<DecisionTable::PreparedTicketCommitProof, 2> nextProofs;
        for (std::uint32_t slot = 0; slot < sides.size(); ++slot) {
            if (!sides[slot]) continue;
            next[slot] = {};
            auto* replacement = replacements[slot];
            if (replacement == nullptr) continue;
            const auto* original = OriginalSingleDecisionPreparation(*replacement);
            auto& input = nextInputs[slot];
            input = replacement->OriginalRequest();
            if (original == nullptr || !decisions.OwnsOpenPreparedReservation(*replacement) ||
                input.ticket.Valid() || input.world != control.world ||
                input.transport != timelinePool.Epoch() || input.expectedContinuationGeneration != row.ownerEpoch ||
                input.sliceCount != 1 || input.transitionGate.Valid() ||
                decisions.PrepareFrontierControlProgram(replacement->Token(), scratch.storage.generation) == nullptr ||
                !decisions.ProvePreparedReservationCommit(*replacement, input, row.ticket, &nextProofs[slot])) return false;
            next[slot] = nextProofs[slot].Token();
        }
        if (next[0].Valid() && next[0].slot == next[1].slot && next[0].generation == next[1].generation) return false;
        std::array<VariableControlInstanceTable::InitialSideReplacement, 2> held;
        for (std::uint32_t slot = 0; slot < sides.size(); ++slot)
            if (sides[slot] && variableControlInstances.BeginInitialSideReplacement(group->initialSides[slot],
                    next[slot], &held[slot]) != VariableControlInstanceStatus::Ok) return false;
        PendingVariableGroupReplacementScope scope(*group, scratch, attempt, sides, next, nextProofs, held);
        struct Guard {
            bool& active;
            const PendingVariableGroupReplacementScope*& current;
            Guard(bool& value, const PendingVariableGroupReplacementScope*& currentScope,
                const PendingVariableGroupReplacementScope& scope) : active(value), current(currentScope) {
                active = true;
                current = &scope;
            }
            ~Guard() { current = nullptr; active = false; }
        } guard(pendingVariableGroupReplacementActive, activePendingVariableGroupReplacement_, scope);
        if (!prepareChildren(std::as_const(next))) return false;
        for (std::uint32_t slot = 0; slot < sides.size(); ++slot) {
            if (!sides[slot]) continue;
            if (next[slot].Valid()) DecisionTable::ConsumePreparedReservationCommit(std::move(nextProofs[slot]));
            group->retiredDecisions[slot] = {old[slot], group->initialDecisionInputs[slot], tickets[slot]};
            const bool finished = variableControlInstances.FinishInitialSideReplacement(held[slot], true);
            assert(finished);
            if (!finished) { RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return false; }
            if (slot == 0) { row.variableControlDiscreteDecision = next[slot]; row.variableControlDiscreteTicket = next[slot].Valid() ? row.ticket : 0; }
            else { row.variableControlContinuousDecision = next[slot]; row.variableControlContinuousTicket = next[slot].Valid() ? row.ticket : 0; }
            group->initialDecisionInputs[slot] = nextInputs[slot];
        }
        return true;
    }

    template <typename PrepareChildren>
    bool WithPendingVariableGroupInitialSideReplacement(EngineActionPlayScratch& scratch,
        const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement,
        VariableControlSide side, PreparedDecisionReservation* replacement,
        PrepareChildren&& prepareChildren) noexcept {
        if (side != VariableControlSide::Discrete && side != VariableControlSide::Continuous) return false;
        const auto slot = side == VariableControlSide::Discrete ? 0u : 1u;
        std::array<bool, 2> sides{};
        std::array<PreparedDecisionReservation*, 2> replacements{};
        sides[slot] = true;
        replacements[slot] = replacement;
        return WithPendingVariableGroupInitialSidesReplacement(scratch, attempt, placement, sides, replacements,
            [&](const std::array<DecisionToken, 2>&) noexcept { return prepareChildren(); });
    }

    bool OriginalPreparingInvocationStorageReady(const EngineActionPlayStorage& storage) const noexcept;

    bool OriginalPreparingStorageBelongsToInvocation(const EngineActionPlayStorage& storage,
        const EnginePlayableStartRow& invocation) const noexcept {
        const auto& original = storage.originalInvocationStorage;
        return original.engine_ == this && original.attempt_ == &storage &&
            original.attemptGeneration_ == storage.generation && !original.ended_ &&
            original.invocation_ == &invocation && original.invocationGeneration_ == invocation.generation;
    }

    void ObserveOriginalPreparingStorageWait(const EnginePlayableServiceRow& row) noexcept;

    bool HasObservedOriginalPreparingStorageWait(const EngineActionPlayStorage& storage) const noexcept;

    void TransferOriginalPreparingInvocationStorage(EngineActionPlayStorage& storage,
        EnginePlayableStartRow& invocation) noexcept;

    void EndOriginalPreparingInvocationStorage(EnginePlayableStartRow& invocation) noexcept;

    bool ReclaimOriginalPlayableServiceStorage(EnginePlayableServiceRow& row,
        std::uint64_t completedSequence, bool published) noexcept;

    void ReturnOriginalPlayableServiceStorageAfterQuiescence() noexcept {
        for (auto& original : originalPlayableServiceLifetimeHolders) {
            if (!original.Valid()) continue;
            assert(playablePartitions.OriginalStorageReclaimReady(original.baseline_));
            original.ClearIdentity();
            original.baseline_.Return();
        }
    }

    void ReturnPreparedActionDeferredLoansAfterQuiescence() noexcept {
        // Return only this Engine's held preparation loans. Original resource
        // owners retain their backing until rollback or receiver destruction.
        for (auto& scratch : actionDeferredScratch) scratch.pairCommitProof.Release();
    }

    bool PrepareQueueSelectionStorage(const ContainerWorldInstallViewV1& world) noexcept;

    ~Engine() {
        timelineGroupCapturePreparation.Detach();
        timelinePool.DetachImmediateLaneRowStoragePreparation();
        timelinePool.SetImmediateLaneGroupDisposalObserver(nullptr, nullptr);
        InvalidateProjectGenerationReservations();
        // The scheduling-domain transaction spans two members, so declaration
        // order alone cannot make teardown safe. Keep this as an idempotent
        // final guard for constructor rollback and direct internal deletion;
        // normal API teardown performs the same sequence before trace cleanup.
        gameOutputStartup.Stop();
        device.RevokeRenderAdmission();
        voices.DisableRenderWorkers();
        (void)device.StopCallback();
        (void)voices.UnbindRealtimeWorkerDomain();
        device.ReleasePrepared();
        for (auto& row : playableServices) {
            for (auto& held : row.sourceStartLanes) {
                held->original.Return();
                const bool returned = !held->sourceArm.Valid() || ReturnSourceStartLane(held->sourceArm, held->source);
                assert(returned);
                (void)returned;
            }
            row.sourceStartLanes.clear();
        }
        for (auto& revision : logicPacks.pending) revision.dynamicBusTapBacking.Release();
        // Private readers are unread loans, distinct from completed audio fences.
        for (std::uint32_t index = 0; index < immediateEntryAttempts.size(); ++index) {
            auto& attempt = immediateEntryAttempts[index];
            attempt.plainLayout = {};
            // This is the Engine's own original structural output. Real joined
            // teardown does not fabricate a capture/ACK or clear foreign loans.
            attempt.originalLaneLifetime.Return();
            attempt.originalLaneFactoryRoot = 0;
            attempt.originalLaneFactoryAttemptGeneration = 0;
            // Owner teardown is joined and foreign caps must already be returned.
            // This clears only the certificate, never a native count or receipt.
            if (attempt.originalC0Factory != nullptr)
                attempt.originalC0Factory->ClearCertificateAfterNativeDisposition();
            for (auto& source : attempt.plainSources) {
                if (!source.bindingReader.Valid()) continue;
                const bool released = source.bindingReader.Release(0);
                assert(released);
                (void)released;
            }
        }
        // Original caps and tables are still alive after callback quiescence.
        ReturnPreparedActionDeferredLoansAfterQuiescence();
        // Child cancellation needs the original unpublished command reservation.
        for (auto& group : acceptedPendingVariableGroups) {
            const bool returned = CancelPendingVariableGroupChildren(group);
            assert(returned);
            (void)returned;
        }
        for (auto& scratch : actionPlayScratch) {
            scratch.privateInitialVcPageCohort.ReleasePageTransferProofs();
            scratch.privateInitialVcPageCohort.ReleaseLaneTransferProofs();
            scratch.variableControlOwnerContext.serviceCommitProof.Release();
            scratch.playableTreeExecutor.ReleaseCommitProofs();
            for (const auto side : scratch.VoiceOwnerContextSides())
                for (auto& owner : side) owner.ReleaseCommitProofs();
            scratch.variableControlDiscreteDecisionOwnerContext.ticketCommitProof.Release();
            scratch.variableControlContinuousDecisionOwnerContext.ticketCommitProof.Release();
            scratch.variableControlOwnerContext.commitProof.Release();
        }
        preparedVoiceCommandBatchProof.Release();
        if (originalQueueReplacementBatch != nullptr) {
            const bool closed = originalQueueReplacementBatch->Close();
            assert(closed);
            (void)closed;
        }
        for (auto& replacement : actionQueueReplacementScratch) {
            if (!replacement.nativeReplacement.Valid()) continue;
            const auto* holder = OriginalQueueReplacementFor(replacement);
            if (holder != nullptr && holder->phase >= OriginalQueueReplacementHolder::Phase::Selected) continue;
            const bool returned = CancelOriginalQueueReplacementBody(replacement);
            assert(returned);
            (void)returned;
        }
        for (auto& resource : authoredStopResources) {
            resource.nativeControlCommit.Release();
            resource.nativeStopLaneOwner.Return();
        }
        originalSourceSubmissions.ReturnContinuationPublicationsAfterQuiescence();
        queueInstances.EndOriginalConditionalAssociationsAfterQuiescence();
        for (auto& bank : queueProgramBanks) {
            bank.continuationLane.ReturnAfterQuiescence();
            bank.chain.original.Release();
            const bool sourceReturned = bank.chain.sourceReader.Release(UINT64_MAX);
            assert(sourceReturned);
            (void)sourceReturned;
            bank.chain.following = nullptr;
        }
        if (originalQueueReplacementHolders.size() != 0)
            for (std::uint32_t i = 0; i < originalQueueReplacementHolders.size(); ++i) {
                auto& holder = originalQueueReplacementHolders[i];
                if (holder.phase == OriginalQueueReplacementHolder::Phase::Empty) continue;
                holder.sourceArmCommit.Release();
                holder.sourceVoiceCommit.Release();
                for (auto& proof : holder.sourceEffectCommits) proof.Release();
                holder.calendar.ReturnOwnStorageAfterQuiescence();
                const bool returned = holder.conditionalReader.Release();
                assert(returned);
                (void)returned;
                holder.selected.Release();
                holder.domain.ReturnOwnStorageAfterQuiescence();
                holder.clock.Release();
                holder.current.Release();
                holder.serviceRetention.Return();
                holder.bankRetention.Release();
                holder.oldBankRetention.Release();
            }
        // Joined shutdown withdraws Engine associations before their native
        // baselines. Every foreign borrower must return before Engine death.
        for (auto& current : originalSingleCurrentHolders) {
            current.Dispose();
            current.retirementHold.Release();
        }
        // Callback and workers are joined. Voices still playing keep timeline and
        // entry uses on the group cuts; drop them so each group can close its cut.
        variables.ReleaseReadCutUsesAfterQuiescence();
        // Joined owner teardown ends this observer ledger without claiming native disposal.
        for (auto& original : pendingVariableQueueNativeOrigins) original = {};
        for (auto& original : pendingVariableFutureNodes) original = {};
        for (auto& group : preparedPendingVariableGroups) group.futureNodeCount = 0;
        for (auto& group : acceptedPendingVariableGroups) group.futureNodeCount = 0;
        for (auto& group : preparedPendingVariableGroups) group.queueNativeOriginCount = 0;
        for (auto& group : acceptedPendingVariableGroups) group.queueNativeOriginCount = 0;
        for (auto& group : preparedPendingVariableGroups) {
            const bool closed = group.Close(*this);
            assert(closed);
            (void)closed;
        }
        for (auto& group : acceptedPendingVariableGroups) {
            const bool closed = group.Close(*this);
            assert(closed);
            (void)closed;
        }
        for (auto& source : pendingVariableLeafSources) {
            assert(source.group == nullptr);
            ReturnPendingVariableLeafSource(source);
        }
        for (auto& storage : actionPlayStorage) {
            const bool cancelled = storage.initialSelectionBatch.Cancel();
            assert(cancelled);
            (void)cancelled;
        }
        for (auto& ordinary : pendingOrdinarySelections) {
            const bool closed = ClosePendingOrdinarySelection(ordinary);
            assert(closed);
            (void)closed;
        }
        for (auto& original : originalPlayableLifetimeHolders) original.Release();
        // Actual callback/worker join has completed. Return structural own
        // factory outputs before their Source/Body receivers are shut down.
        for (auto& proof : originalSingleOccurrenceCommitProofs) proof.Release();
        compositeCompletionOwners.ReleaseOriginalPreparedLeafCommitProofsForQuiescentOwnerTeardown();
        originalQueueSourcePreparationHolders.ForEachConstructed([](auto& original) { original.ReturnAfterJoinedTerm(); });
        originalSinglePreparationHolders.ForEachConstructed([](auto& original) { original.ReturnAfterJoinedTerm(); });
        for (auto& original : originalSingleOccurrenceBaselines) original.Release();
        for (auto& original : originalSingleDecisionBaselines) original.Release();
        // Actual callback/worker join permits own structural Return, never a
        // fabricated leaf completion or a forced foreign Return.
        for (auto& original : originalCompositeCompletionPreparations) original.original_.Release();
        for (auto& original : originalOccurrencePreparations) original.original_.Release();
        // Pool backing outlives the genuine conditional group-loan returns.
        queueInstances.EndOriginalConditionalsForQuiescentOwnerTeardown();
        if (originalQueueConditionalHolders.size() != 0)
            for (std::uint32_t index = 0; index < originalQueueConditionalHolders.size(); ++index)
                assert(queueInstances.OriginalConditionalOwnerEmpty(
                    originalQueueConditionalHolders[index].baseline,
                    originalQueueConditionalHolders[index].clock));
        // These are storage baselines, not fabricated audio completion fences.
        // Every external loan must have returned before the owning Engine dies.
        for (std::size_t index = 0; index < originalQueueGroupHolders.size(); ++index)
            originalQueueGroupHolders[index].Release();
        for (auto& holder : originalQueueLifetimeHolders) holder.Release();
        for (auto& holder : originalQueueBankHolders) {
            holder.baseline.Release();
            holder.reservation.Release();
        }
        // Join every offline/real-time worker before Source registry destruction.
        // Disposed Source records can still have a physical installed Slot loan.
        voices.ShutdownOriginalSourceBodiesAfterQuiescence();
        variables.ShutdownReadCutsAfterQuiescence();
        originalSourceSubmissions.ShutdownAfterQuiescence();
        ReturnScheduleCohortSourceLoansAfterQuiescence();
        mixer.FinishControlHeaderAckAfterQuiescence();
        for (auto& resource : authoredStopResources) {
            auto& range = resource.originalControlHeader;
            if (range.State() == CommandQueue::OriginalRangeState::Published) {
                const bool completed = commands.CompleteOriginalControlHeaderRange(
                    range, CommandQueue::OriginalControlDisposition::QuiescedDiscard);
                assert(completed);
                (void)completed;
            }
            // Workers and deferred native ACK have already joined/returned.
            // External origins must return before their owning Engine dies.
            const bool released = resource.ReturnOriginalControlHeaderAfterDisposition();
            assert(released);
            (void)released;
        }
        // Joined Source/Body/control exit precedes our service storage Return.
        for (auto& bank : queueProgramBanks) {
            const bool returned = ReleaseQueueProgramMembers(bank);
            assert(returned);
            (void)returned;
            bank.scheduleStorageLoan.Reset();
        }
        ReturnOriginalPlayableServiceStorageAfterQuiescence();
        ShutdownOriginalPackIdentityLeasesAfterQuiescence();
        // Executors borrow scratch tokens, whose sparse backing is destroyed first.
        for (auto& storage : actionPlayStorage) storage.playableTreeExecutor.reset();
    }


    static OriginalDecisionLifetimePin* ResolveOriginalSingleDecisionBaseline(
        void* context, DecisionTable& table, DecisionToken token) noexcept {
        auto* engine = static_cast<Engine*>(context);
        if (engine == nullptr || &table != &engine->decisions || !token.Valid() ||
            token.slot >= engine->originalSingleDecisionBaselines.size()) return nullptr;
        auto& actual = engine->originalSingleDecisionBaselines[token.slot];
        return table.IsOriginalDecisionLifetimePinFor(actual, token) ? &actual : nullptr;
    }
    static OccurrenceStatePool::OriginalSingleCompletionOwnerPin* ResolveOriginalSingleOccurrenceBaseline(
        void* context, OccurrenceStatePool& pool, const OccurrenceToken& token) noexcept {
        auto* engine = static_cast<Engine*>(context);
        if (engine == nullptr || &pool != &engine->timelineOccurrences || token.generation == 0 ||
            token.slot >= engine->originalSingleOccurrenceBaselines.size()) return nullptr;
        auto& actual = engine->originalSingleOccurrenceBaselines[token.slot];
        return pool.IsOriginalSingleCompletionOwnerPinFor(actual, token) ? &actual : nullptr;
    }
    static OccurrenceStatePool::PreparedCompositeCompletionCommitProof* ResolveOriginalCompositeOccurrenceCommit(
        void* context, OccurrenceStatePool& pool, const OccurrenceToken& token) noexcept {
        auto* engine = static_cast<Engine*>(context);
        if (engine == nullptr || &pool != &engine->timelineOccurrences) return nullptr;
        return engine->compositeCompletionOwners.ResolveOriginalPreparedLeafCommit(pool, token);
    }
    static OccurrenceStatePool::PreparedSingleCompletionCommitProof* ResolveOriginalSingleOccurrenceCommit(
        void* context, OccurrenceStatePool& pool, const OccurrenceToken& token) noexcept {
        auto* engine = static_cast<Engine*>(context);
        if (engine == nullptr || &pool != &engine->timelineOccurrences || token.generation == 0 ||
            token.slot >= engine->originalSingleOccurrenceCommitProofs.size()) return nullptr;
        auto& actual = engine->originalSingleOccurrenceCommitProofs[token.slot];
        return pool.IsPreparedSingleCompletionCommitFor(actual, token) ? &actual : nullptr;
    }
    bool PrepareOriginalDecisionReservation(const DecisionReserveRequest& request,
        PreparedDecisionReservation* prepared) noexcept;
    bool PrepareOriginalQueueDecisionReservation(const DecisionReserveRequest& request,
        PreparedDecisionReservation* prepared) noexcept {
        if (!PrepareOriginalDecisionReservation(request, prepared)) return false;
        if (originalQueueDecisionPreparationHookForTest != nullptr)
            originalQueueDecisionPreparationHookForTest(*this, *prepared,
                originalSingleDecisionBaselines[prepared->Token().slot], originalQueueDecisionPreparationContextForTest);
        return true;
    }
    bool PinOriginalSingleCompletionOwner(const OccurrenceToken& token,
        const CompletionOwnerRef& owner) noexcept {
        if (token.generation == 0 || token.slot >= originalSingleOccurrenceBaselines.size()) return false;
        auto& actual = originalSingleOccurrenceBaselines[token.slot];
        if (actual.Valid()) return false;
        return timelineOccurrences.TryPinCompletionOwner(token, owner, &actual);
    }

    class OriginalSinglePreparationHolder {
    public:
        OriginalSinglePreparationHolder() noexcept = default;
        OriginalSinglePreparationHolder(const OriginalSinglePreparationHolder&) = delete;
        OriginalSinglePreparationHolder& operator=(const OriginalSinglePreparationHolder&) = delete;
        OriginalSinglePreparationHolder(OriginalSinglePreparationHolder&&) = delete;
        OriginalSinglePreparationHolder& operator=(OriginalSinglePreparationHolder&&) = delete;
        const PreparedSingleCurrentOriginBundle::SourcePin& OriginalSource() const noexcept { return source_; }
        const PreparedSingleCurrentOriginBundle::BodyPin& OriginalBody() const noexcept { return body_; }
        const PreparedSingleCurrentOriginBundle::LedgerPin& OriginalLedger() const noexcept { return ledgerOriginal_; }
        const PreparedSingleCurrentOriginBundle::LedgerProof& OriginalLedgerPreparation() const noexcept { return ledgerCommit_; }
        TimelineArmToken OriginalArm() const noexcept { return arm_; }
        VnVoiceHandle OriginalSourceIdentity() const noexcept { return sourceIdentity_; }
    private:
        friend struct Engine;
        Engine* receiver_ = nullptr;
        TimelineArmToken arm_{};
        VnVoiceHandle sourceIdentity_ = 0;
        VoiceReleaseObserver physicalRelease_{};
        OriginalSourceSubmissionRegistry::PendingInstalledSourceRetirementReceipt retirement_;
        OriginalSourceSubmissionRegistry::PrivateBoundSourceRetirementReceipt privateBoundRetirement_;
        PreparedSingleCurrentOriginBundle::SourcePin source_;
        PreparedSingleCurrentOriginBundle::BodyPin body_;
        PreparedSingleCurrentOriginBundle::LedgerPin ledgerOriginal_;
        PreparedSingleCurrentOriginBundle::LedgerProof ledgerCommit_;
        OccurrenceToken originalOccurrence_{};
        CompletionMutationBinding originalMutation_{};
        VoiceLedger::PreparedCommitInput originalLedgerInput_{};
        bool singleIssued_ = false;
        bool sourceStartLaneBorrowed_ = false;
        bool returned_ = false;
        void ReturnAfterJoinedTerm() noexcept {
            privateBoundRetirement_.Release();
            Return();
        }
        void Return() noexcept {
            ledgerCommit_.Release();
            ledgerOriginal_.Release();
            body_.Release();
            source_.Release();
            returned_ = true;
        }
    };
    static bool SameOriginalSingleArm(TimelineArmToken a, TimelineArmToken b) noexcept {
        return a.Valid() && a.slot == b.slot && a.generation == b.generation &&
            a.renderSlot == b.renderSlot && a.renderGeneration == b.renderGeneration;
    }
    bool PrepareOriginalSourceRowBacking(std::uint32_t count, bool fullSourceCommandBacking) noexcept;
    OriginalSinglePreparationHolder* OriginalSinglePreparationForArm(TimelineArmToken arm) noexcept {
        if (!arm.Valid() || !originalSinglePreparationHolders.IsConstructed(arm.slot)) return nullptr;
        auto& holder = originalSinglePreparationHolders[arm.slot];
        return holder.receiver_ == this && !holder.returned_ && SameOriginalSingleArm(holder.arm_, arm) &&
            originalSourceSubmissions.IsOriginalSourceLifetimePinFor(holder.source_, arm) &&
            voices.IsOriginalSourceBodyLifetimePinFor(holder.body_, arm, holder.sourceIdentity_)
                ? &holder : nullptr;
    }
    bool BorrowSourceStartLane(TimelineArmToken arm, OriginalSourceLifetimePin* out) noexcept {
        auto* holder = OriginalSinglePreparationForArm(arm);
        if (holder == nullptr || holder->sourceStartLaneBorrowed_ || !holder->source_.Borrow(out)) return false;
        holder->sourceStartLaneBorrowed_ = true;
        return true;
    }
    bool ReturnSourceStartLane(TimelineArmToken arm, OriginalSourceLifetimePin& source) noexcept {
        if (!arm.Valid() || !originalSinglePreparationHolders.IsConstructed(arm.slot)) return false;
        auto& holder = originalSinglePreparationHolders[arm.slot];
        if (!holder.sourceStartLaneBorrowed_ || !SameOriginalSingleArm(holder.arm_, arm) ||
            !originalSourceSubmissions.IsOriginalSourceLifetimePinFor(source, arm)) return false;
        holder.sourceStartLaneBorrowed_ = false;
        source.Release();
        return true;
    }
    // Invoked by the actual original Capture factory, before any published head.
    // This method never issues an origin from a token or a later Source lookup.
    bool CaptureOriginalSingleSourcePreparation(const CommandRecord& originalHeader,
        const TimelineArmTable::PreparedCommitProof& originalArm,
        const VoicePool::PreparedCommitProof& originalVoice,
        std::span<const EffectPoolBank::PreparedCommitProof> originalEffects) noexcept;
    bool BindPrivateInitialNativePageSourceStart(EnginePreparedTimelineVoiceStart& start,
        const TimelineArmReaderPin& reader, const FrontierGroupBinding& binding, AudioSliceLease& lease,
        const PreparedTransactionBatch& events, std::uint32_t requestIndex, std::uint32_t eventOrdinal,
        ArmGroupToken group) noexcept;
    bool BorrowOriginalSingleSourcePreparation(const OriginalSinglePreparationHolder& original,
        PreparedSingleCurrentOriginBundle::SourcePin* source,
        PreparedSingleCurrentOriginBundle::BodyPin* body) noexcept;
    using OriginalQueueSourcePreparationHolder = EngineOriginalQueueSourcePreparation;
    OriginalQueueSourcePreparationHolder* OriginalQueueSourcePreparationForArm(TimelineArmToken arm) noexcept {
        if (!arm.Valid() || !originalQueueSourcePreparationHolders.IsConstructed(arm.slot)) return nullptr;
        auto& holder = originalQueueSourcePreparationHolders[arm.slot];
        return holder.receiver_ == this && !holder.returned_ && SameOriginalSingleArm(holder.arm_, arm) &&
            originalSourceSubmissions.IsOriginalSourceLifetimePinFor(holder.source_, arm) &&
            voices.IsOriginalSourceBodyLifetimePinFor(holder.body_, arm, holder.sourceIdentity_)
                ? &holder : nullptr;
    }
    // Queue Source staging is independent of Single completion authority.
    // The only issuer is the same actual original Source capture factory.
    bool CaptureOriginalQueueSourcePreparation(const CommandRecord& originalHeader,
        const TimelineArmTable::PreparedCommitProof& originalArm,
        const VoicePool::PreparedCommitProof& originalVoice,
        std::span<const EffectPoolBank::PreparedCommitProof> originalEffects,
        bool retainOriginalSingle, EngineOriginalQueueSourcePreparation** issued = nullptr) noexcept;
    bool ReturnOriginalQueueSourcePreparationAfterPhysicalRelease(TimelineArmToken arm) noexcept;
    void ServiceOriginalQueueSourcePreparations() noexcept {
        if (!originalQueueSourcePreparationSeen) return;
        originalQueueSourcePreparationHolders.ForEachConstructed([&](auto& holder) {
            if (holder.receiver_ == this && !holder.returned_)
                (void)ReturnOriginalQueueSourcePreparationAfterPhysicalRelease(holder.arm_);
            if (holder.receiver_ == this && holder.compositeLedgerOriginal_.Valid())
                (void)ReturnOriginalCompositeLedgerAfterNativeEnd(&holder);
        });
    }
    bool MatchesOriginalCompositeLedgerPreparation(const EnginePreparedTimelineVoiceStart& voice) const noexcept;
    bool HasOriginalCompositeLedgerCommit(const EnginePreparedTimelineVoiceStart& voice) const noexcept {
        return MatchesOriginalCompositeLedgerPreparation(voice) &&
            ledger.MatchesPreparedPlayableCommit(voice.originalQueueSource->compositeLedgerCommit_, voice.ledgerPreparation);
    }
    bool BindOriginalCompositeLedgerPreparation(EnginePreparedTimelineVoiceStart& voice,
        const EngineOriginalCompositeCompletionPreparation* composite, std::uint32_t leafIndex) noexcept;
    bool PrepareOriginalCompositeLeafCompletionCommits(
        const EngineOriginalCompositeCompletionPreparation* original) noexcept;
    bool ReleaseOriginalCompositeLeafPreparationProofs(CompositeCompletionOwnerToken token) noexcept;
    bool ConsumeOriginalCompositeLedgerCommit(const EnginePreparedTimelineVoiceStart& voice) noexcept {
        if (!HasOriginalCompositeLedgerCommit(voice)) return false;
        VoiceLedger::ConsumePreparedPlayableCommit(std::move(voice.originalQueueSource->compositeLedgerCommit_));
        return true;
    }
    bool ReleaseOriginalQueuePreparationProofs(const EnginePreparedTimelineVoiceStart& voice) noexcept;
    bool HasOriginalQueueLedgerCommit(const EnginePreparedTimelineVoiceStart& voice) noexcept {
        return HasOriginalSingleLedgerCommit(voice) || HasOriginalCompositeLedgerCommit(voice);
    }
    bool ReturnOriginalCompositeLedgerAfterNativeEnd(EngineOriginalQueueSourcePreparation* holder) noexcept;
    const OriginalDecisionLifetimePin* OriginalSingleDecisionPreparation(
        const PreparedDecisionReservation& original) const noexcept {
        const auto token = original.Token();
        if (!token.Valid() || token.slot >= originalSingleDecisionBaselines.size()) return nullptr;
        const auto& actual = originalSingleDecisionBaselines[token.slot];
        return decisions.MatchesOriginalPreparedDecision(actual, original) ? &actual : nullptr;
    }
    bool ProveOriginalSingleCompletionPreparation(const EnginePreparedTimelineVoiceStart& voice) noexcept;
    bool MatchesOriginalSingleLedgerPreparation(const OriginalSinglePreparationHolder& holder,
        const EnginePreparedTimelineVoiceStart& voice) const noexcept;
    bool HasOriginalSinglePreparationAssociation(const EnginePreparedTimelineVoiceStart& voice) noexcept {
        auto* holder = OriginalSinglePreparationForArm(voice.arm);
        return holder != nullptr && MatchesOriginalSingleLedgerPreparation(*holder, voice);
    }
    bool HasOriginalSingleLedgerCommit(const EnginePreparedTimelineVoiceStart& voice) noexcept {
        auto* holder = OriginalSinglePreparationForArm(voice.arm);
        return holder != nullptr && MatchesOriginalSingleLedgerPreparation(*holder, voice) &&
            ledger.MatchesPreparedSingleCompletionCommit(holder->ledgerCommit_);
    }
    bool ConsumeOriginalSingleLedgerCommit(const EnginePreparedTimelineVoiceStart& voice) noexcept {
        auto* holder = OriginalSinglePreparationForArm(voice.arm);
        if (holder == nullptr || !MatchesOriginalSingleLedgerPreparation(*holder, voice) ||
            !ledger.MatchesPreparedSingleCompletionCommit(holder->ledgerCommit_)) return false;
        VoiceLedger::ConsumePreparedSingleCompletionCommit(std::move(holder->ledgerCommit_));
        return true;
    }
    bool ReleaseOriginalSinglePreparationProofs(const EnginePreparedTimelineVoiceStart& voice) noexcept;
    bool OwnsImmediateEntryAttemptStorage(const EngineImmediateEntryAttempt& attempt) const noexcept {
        for (std::uint32_t i = 0; i < immediateEntryAttempts.size(); ++i)
            if (&immediateEntryAttempts[i] == &attempt) return true;
        return false;
    }
    bool ReserveOriginalImmediateEntryLane(EngineImmediateEntryAttempt& attempt,
        ImmediateLaneDemand demand, bool issueOriginal = false) noexcept;
    bool ReserveOriginalImmediateEntryLane(EngineImmediateEntryAttempt& attempt,
        std::uint32_t eventCredit, bool issueOriginal = false) noexcept {
        return ReserveOriginalImmediateEntryLane(attempt,
            {eventCredit, eventCredit, eventCredit, eventCredit}, issueOriginal);
    }
    bool BorrowOriginalImmediateEntryLane(const EngineImmediateEntryAttempt& attempt,
        OriginalImmediateLaneAttemptLifetimePin* out) const noexcept;
    bool RetireOriginalImmediateEntryLane(EngineImmediateEntryAttempt& attempt,
        std::uint64_t completedAudioSequence) noexcept;
    bool HasInitialSoundQueueCohort(const EngineImmediateEntryAttempt& attempt) const noexcept;
    bool MatchesInitialSoundQueueParticipant(const EngineImmediateEntryAttempt& attempt,
        const EnginePlayableServiceRow& row, bool queueOnly = false) const noexcept;
    bool MatchesInitialSoundQueueFrontierOwner(const EngineImmediateEntryAttempt& attempt,
        const FrontierOwnerIdentity& owner, bool queueOwner) const noexcept {
        return HasInitialSoundQueueCohort(attempt) && owner ==
            (queueOwner ? attempt.soundQueueCohort.queue_.owner : attempt.soundQueueCohort.sound_.owner);
    }
    EnginePlayableServiceRow* ResolveInitialSoundQueueParticipant(
        const EngineImmediateEntryAttempt& attempt) noexcept {
        if (!HasInitialSoundQueueCohort(attempt)) return nullptr;
        const auto& original = attempt.soundQueueCohort.queue_;
        auto* row = ResolvePlayableService(original.service, original.owner.child, original.owner.childEpoch);
        return row != nullptr && MatchesInitialSoundQueueParticipant(attempt, *row, true) ? row : nullptr;
    }
    bool ResetInitialSoundQueueCohort(EngineImmediateEntryAttempt& attempt) noexcept;
    bool RecordInitialSoundQueueCohortFromPreparedFactories(EngineImmediateEntryAttempt& attempt,
        EngineActionPlayScratch& sound, EngineActionPlayScratch& queue) noexcept;
    bool ReserveInitialSoundQueueCompanionPrimary(EngineImmediateEntryAttempt& attempt,
        bool continuation, std::uint64_t anchor, const ScheduleGroupSliceInput& input,
        ScheduleGroupSliceIdentity* out) noexcept;
    bool DeclareInitialSoundQueueCompanionFromFactoryOutputs(EngineImmediateEntryAttempt& attempt,
        EngineActionPlayScratch& queueScratch, const OriginalQueueFutureGroupRegistration& initialMember,
        const OriginalQueueFutureGroupRegistration& conditionalMember) noexcept;
    struct OriginalSingleCurrentHolder;
    static OccurrenceStatePool::OriginalStoragePin* ResolveOriginalOccurrenceStorageBaseline(
        void* context, OccurrenceStatePool& pool, const OccurrenceToken& token) noexcept {
        auto* engine = static_cast<Engine*>(context);
        if (engine == nullptr || &pool != &engine->timelineOccurrences || token.generation == 0 ||
            token.slot >= engine->originalOccurrencePreparations.size()) return nullptr;
        auto& actual = engine->originalOccurrencePreparations[token.slot];
        return actual.receiver_ == engine && pool.IsOriginalStoragePinFor(actual.original_, token)
            ? &actual.original_ : nullptr;
    }
    bool PrepareOriginalOccurrence(const OccurrenceKey& key, OccurrenceToken* out,
        EngineOriginalOccurrencePreparation** issued = nullptr) noexcept;
    static CompositeCompletionOwnerPool::OriginalLifetimePin* ResolveOriginalCompositeBaseline(
        void* context, CompositeCompletionOwnerPool& pool, CompositeCompletionOwnerToken token) noexcept {
        auto* engine = static_cast<Engine*>(context);
        if (engine == nullptr || &pool != &engine->compositeCompletionOwners ||
            !token.Valid() || token.slot >= engine->originalCompositeCompletionPreparations.size()) return nullptr;
        auto& original = engine->originalCompositeCompletionPreparations[token.slot];
        return original.receiver_ == engine && pool.IsOriginalLifetimePinFor(original.original_, token)
            ? &original.original_ : nullptr;
    }
    CompositeCompletionAcquireStatus PrepareOriginalCompositeCompletion(
        OccurrenceToken composed, std::uint64_t revision, const KnownScheduleLeafV1* leaves,
        std::uint32_t count, OccurrenceStatePool& occurrences, CompositeCompletionOwnerToken* out,
        EngineOriginalCompositeCompletionPreparation** issued = nullptr) noexcept;

    bool PrepareOriginalSingleCurrentFromFactoryOutputs(
        const EnginePreparedTimelineVoiceStart& voice,
        const OriginalPlayableServiceLifetimeHolder& originalService,
        const PlayableInstanceTable::PreparedParentLinksProof& playablePreparation,
        const PreparedDecisionReservation& decisionPreparation,
        const TimelineArmTable::PreparedCommitProof& armPreparation,
        const VoicePool::PreparedCommitProof& voicePreparation,
        const CommandQueue::PreparedBatchProof& batch,
        OriginalSingleCurrentHolder** outOriginal = nullptr) noexcept;
    bool MatchesPrivateInitialNativeSourceOwner(const EngineActionPlayScratch& scratch,
        const EnginePreparedTimelineVoiceStart& start) const noexcept;
    bool DetachPrivateInitialNativeSource(EngineActionPlayScratch& scratch,
        EnginePreparedTimelineVoiceStart& start) noexcept;
    bool RetirePrivateInitialNativeSource(EngineActionPlayScratch& scratch,
        EnginePreparedTimelineVoiceStart& start) noexcept;
    bool RetireOriginalSinglePendingSource(const EnginePreparedTimelineVoiceStart& start) noexcept;
    bool PendingOriginalSingleSourceRetirementMatches(const EnginePreparedTimelineVoiceStart& start) const noexcept;
    bool OwnsPendingOriginalSingleSourceTerminal(SourceTerminalToken terminal, const SourceTerminalRecord& source) const noexcept;

    bool ReturnOriginalSingleSourcePreparationAfterPhysicalRelease(TimelineArmToken arm) noexcept;
    void ServiceOriginalSingleSourcePreparations() noexcept;

    struct OriginalSingleCurrentHolder {
        enum class State : std::uint8_t { Empty, Prepared, Closing, Ending };
        PreparedSingleCurrentOriginBundle bundle;
        OriginalPlayableServiceLifetimePin serviceRetention;
        PlayableInstanceTable::OriginalLifetimeRetirementHold retirementHold;
        State state = State::Empty;
        PlayableInstanceTable* originalTable = nullptr;
        PlayableInstanceHandle originalRoot = 0;
        PlayableInstanceHandle originalArranging = 0;
        // These identities come from the genuine joined issuer and are never
        // refreshed from a Queue row after it selects a new future Decision.
        DecisionToken originalCurrentSingleDecision{};
        OccurrenceToken originalCurrentOccurrence{};
        CompletionOwnerRef originalCurrentCompletionOwner{};
        TimelineArmToken originalCurrentSourceArm{};
        VnVoiceHandle originalCurrentSourceIdentity = 0;
        VoiceReleaseObserver originalCurrentPhysicalRelease{};
        void Dispose() noexcept {
            if (state == State::Empty || state == State::Ending) return;
            state = State::Ending;
            bundle.Release();
            serviceRetention.Return();
        }
        bool ClearInstallAfterNativeRetirement(Engine& engine) noexcept {
            const auto slot = static_cast<std::uint32_t>(originalArranging);
            if (state != State::Ending || bundle.Valid() || retirementHold.Valid() || originalTable != &engine.playableInstances ||
                originalArranging == 0 || slot >= engine.originalPlayableLifetimeHolders.size() ||
                engine.playableInstances.IsOriginalLifetimePinFor(
                    engine.originalPlayableLifetimeHolders[slot], originalArranging) ||
                engine.playableInstances.Classify(originalArranging).live) return false;
            // The original factory receipt and the real native retirement have
            // completed. Clear only this exact old installation, never a reused
            // render slot or a successor that belongs to another Source.
            if (!originalCurrentPhysicalRelease.Valid() ||
                !engine.voices.ReleaseObserved(originalCurrentPhysicalRelease)) return false;
            (void)engine.ClearOriginalTimelineVoiceInstallIdentity(originalCurrentSourceIdentity,
                originalCurrentPhysicalRelease, originalCurrentSourceArm);
            return true;
        }
        bool ResetAfterNativeRetirement(Engine& engine) noexcept {
            if (!ClearInstallAfterNativeRetirement(engine)) return false;
            assert(engine.originalSingleCurrentCount != 0);
            --engine.originalSingleCurrentCount;
            state = State::Empty;
            originalTable = nullptr; originalRoot = 0; originalArranging = 0;
            originalCurrentSingleDecision = {}; originalCurrentOccurrence = {};
            originalCurrentCompletionOwner = {}; originalCurrentSourceArm = {};
            originalCurrentSourceIdentity = 0; originalCurrentPhysicalRelease = {};
            return true;
        }
    };
    static PlayableInstanceTable::OriginalLifetimePin* ResolveOriginalPlayableBaseline(
        void* opaque, PlayableInstanceTable& table, PlayableInstanceHandle handle) noexcept {
        auto* engine = static_cast<Engine*>(opaque);
        if (engine == nullptr || &engine->playableInstances != &table || handle == 0) return nullptr;
        const auto slot = static_cast<std::uint32_t>(handle);
        if (slot >= engine->originalPlayableLifetimeHolders.size()) return nullptr;
        auto& cap = engine->originalPlayableLifetimeHolders[slot];
        return table.IsOriginalLifetimePinFor(cap, handle) ? &cap : nullptr;
    }
    static void DisposeOriginalPlayableAssociation(void* opaque, PlayableInstanceTable& table,
        PlayableInstanceHandle handle) noexcept {
        auto* engine = static_cast<Engine*>(opaque);
        if (engine == nullptr || &engine->playableInstances != &table ||
            ResolveOriginalPlayableBaseline(opaque, table, handle) == nullptr) return;
        if (engine->originalSingleCurrentCount != 0) {
            for (auto& current : engine->originalSingleCurrentHolders)
                if ((current.state == OriginalSingleCurrentHolder::State::Prepared ||
                     current.state == OriginalSingleCurrentHolder::State::Closing) &&
                    current.bundle.MatchesOriginalPlayable(table, handle)) current.Dispose();
        }
        for (auto& ordinary : engine->pendingOrdinarySelections)
            if (ordinary.engine == engine && ordinary.root.OriginalHandle() == handle)
                (void)engine->ClosePendingOrdinarySelection(ordinary);
        for (auto& node : engine->pendingVariableFutureNodes)
            if (node.group != nullptr && node.handle == handle) node.disposed = true;
        for (auto& group : engine->acceptedPendingVariableGroups) {
            if (!group.accepted || group.engine != engine) continue;
            for (std::uint32_t index = 0; index < group.topology_.nodeCount; ++index) {
                auto& node = group.topology_.nodes[index];
                if (node.handle != handle) continue;
                node.nativeDisposition = true;
                node.loan.Release();
            }
            if (group.root.OriginalHandle() == handle)
                (void)group.Close(*engine);
        }
    }
    bool IssueOriginalPlayableLifetimes(
        const PlayableInstanceTable::PreparedParentLinksProof& original,
        bool needsCurrentHolders = true) noexcept {
        return originalPlayableLifetimeHolders.ConstructThrough(playableInstances.ConstructedEntryCount()) &&
            (!needsCurrentHolders || PrepareOriginalSingleCurrentStorage()) &&
            playableInstances.IssueOriginalPreparedLifetimeBaselines(original,
                originalPlayableLifetimeHolders);
    }
    bool IssueOriginalPlayableTreeLifetimes(PlayableTreeExecutor& tree,
        bool needsCurrentHolders = true) noexcept {
        const auto* original = tree.OriginalPreparedParentLinks(playableInstances);
        if (original == nullptr || !IssueOriginalPlayableLifetimes(*original, needsCurrentHolders)) return false;
        if (originalPlayableTreePreparationHookForTest != nullptr)
            originalPlayableTreePreparationHookForTest(*this, tree, originalPlayableTreePreparationContextForTest);
        return true;
    }

    // The original producer passes the actual native held preparations.
    // No later row/Queue token lookup issues Current authority.
    bool PrepareOriginalSingleCurrent(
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
        std::uint64_t scheduleEpoch, OriginalSingleCurrentHolder** outOriginal = nullptr) noexcept;
    void ServiceOriginalSingleCurrentEndings() noexcept;
    void ReleaseOriginalSingleRetirementHold(PlayableInstanceHandle actualEnding) noexcept {
        for (auto& current : originalSingleCurrentHolders)
            if (current.state == OriginalSingleCurrentHolder::State::Ending &&
                current.originalTable == &playableInstances &&
                playableInstances.IsOriginalLifetimeRetirementHoldFor(current.retirementHold, actualEnding))
                current.retirementHold.Release();
    }
    void ServiceOriginalSingleRetiredInstallations() noexcept {
        if (originalSingleCurrentCount == 0) return;
        for (auto& current : originalSingleCurrentHolders)
            if (current.state == OriginalSingleCurrentHolder::State::Ending)
                (void)current.ClearInstallAfterNativeRetirement(*this);
    }
    void ServiceOriginalPlayableLifetimes() noexcept;
    bool BorrowOriginalSingleCurrent(const OriginalSingleCurrentHolder& original,
        PreparedSingleCurrentOriginBundle* out) const noexcept {
        if (original.state != OriginalSingleCurrentHolder::State::Prepared ||
            original.originalTable != &playableInstances || original.originalArranging == 0) return false;
        const auto slot = static_cast<std::uint32_t>(original.originalArranging);
        return slot < originalSingleCurrentHolders.size() && &originalSingleCurrentHolders[slot] == &original &&
            original.bundle.HasOriginalPlayableRetention() && original.bundle.Borrow(out);
    }

    bool BorrowOriginalSingleCurrentService(const OriginalSingleCurrentHolder& original,
        OriginalPlayableServiceLifetimePin* out) const noexcept {
        if (original.state != OriginalSingleCurrentHolder::State::Prepared ||
            original.originalTable != &playableInstances || !original.bundle.Valid() ||
            !original.bundle.HasOriginalPlayableRetention() || original.originalArranging == 0) return false;
        const auto slot = static_cast<std::uint32_t>(original.originalArranging);
        return slot < originalSingleCurrentHolders.size() && &originalSingleCurrentHolders[slot] == &original &&
            original.serviceRetention.Borrow(out);
    }

    // Explicit disabled producer routing; no capacity is added or bypassed.
    bool originalInitialSingleQueueOriginProducerEnabled = false;
    std::uint64_t nextOriginalInitialC0FactoryMarker = 0;
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE) && !defined(HARKEN_RT_QUALIFICATION)
    void (*originalInitialC0PreparedHookForTest)(Engine&, EngineImmediateEntryAttempt&, void*) noexcept = nullptr;
    void* originalInitialC0PreparedContextForTest = nullptr;
#endif

    bool BeginOriginalInitialC0Factory(EngineImmediateEntryAttempt& attempt) noexcept;
    bool OriginalInitialC0FactoryRequested(const EngineImmediateEntryAttempt& attempt) const noexcept;
private:
    bool RecordOriginalInitialC0GroupFactoryOutput(EngineImmediateEntryAttempt& attempt,
        std::uint32_t role, std::uint64_t anchor, const ScheduleGroupSliceInput& input,
        OriginalQueueFutureGroupRegistration& actual) noexcept;

public:
    bool ReserveOriginalInitialC0MemberGroup(EngineImmediateEntryAttempt& attempt,
        bool conditional, std::uint64_t anchor, const ScheduleGroupSliceInput& input,
        ScheduleGroupSliceIdentity* out, OriginalQueueFutureGroupRegistration** issued) noexcept;

    // All inputs still belong to the actual held preparation before Head.
    // Freezing this record borrows no old conditional/clock and no redundant B.
    // This is only the producer's storage-shape predicate. Native issuance still
    // requires the complete held Source, Single, Queue, bank and group proofs.
    bool MatchesOriginalInitialSingleQueueCurrentGeometry(
        const EngineActionPlayScratch& scratch) noexcept;

    bool PrepareOriginalInitialSingleQueueOriginFromFactoryOutputs(
        EngineImmediateEntryAttempt& attempt, EngineActionPlayScratch& scratch,
        const EnginePreparedTimelineVoiceStart& voice, OriginalSingleCurrentHolder& current,
        const PlayableInstanceTable::PreparedParentLinksProof& links,
        const PreparedDecisionReservation& decisionPreparation,
        const TimelineArmTable::PreparedCommitProof& armPreparation,
        const VoicePool::PreparedCommitProof& voicePreparation,
        const CommandQueue::PreparedBatchProof& batch,
        const LogicCommitCoordinator::PreparedIssue& actualIssue,
        const DecisionTable::PreparedTicketCommitProof& actualCurrentTicket) noexcept;

    bool BorrowOriginalPreparedInitialSingleQueueOrigin(const EngineImmediateEntryAttempt& attempt,
        OriginalPreparedInitialSingleQueueOrigin* out) noexcept;

    // The original producer alone once-binds its enduring certificate. A
    // structural borrower cannot call this using a captured Entry/anchor DTO.
    bool BindOriginalInitialC0SourceOnce(EngineImmediateEntryAttempt& attempt,
        PrivateOriginalQueueGroupClockProof& proof) noexcept;

    bool BindOriginalInitialC0SourceFromActualPlacement(EngineImmediateEntryAttempt& attempt,
        PrivateImmediateLanePlacementProof* placement) noexcept;

    OriginalQueueBankHolder* OriginalQueueBankHolderFor(
        const EngineQueueProgramBank* bank) noexcept {
        if (bank == nullptr ||
            queueProgramBanks.size() == 0) return nullptr;
        const auto index = queueProgramBanks.IndexOf(bank);
        if (index == UINT32_MAX || index >= originalQueueBankHolders.size() ||
            &queueProgramBanks[index] != bank) return nullptr;
        return &originalQueueBankHolders[index];
    }

    static bool QueueProgramBankReusable(const EngineQueueProgramBank& bank) noexcept {
        return !bank.occupied && !bank.HasOriginalLifetimeOwners() && bank.Generation() != UINT64_MAX;
    }

    bool PrepareQueueProgramBankBacking(std::uint32_t count,
        StableStoragePreparation* out) noexcept;

    bool PrepareQueueInstanceHolders(std::uint32_t count) noexcept;

    EngineQueueProgramBank* ReserveOriginalQueueBank() noexcept;

    bool OriginalQueueBankHasExternalOwners(const EngineQueueProgramBank& bank) noexcept {
        auto* original = OriginalQueueBankHolderFor(&bank);
        return original == nullptr ||
            bank.HasOriginalOwnersOtherThan(original->reservation, original->baseline);
    }

    bool ResetOriginalQueueBank(EngineQueueProgramBank& bank) noexcept;

    bool CancelOriginalQueueBank(EngineQueueProgramBank*& alias) noexcept;

    struct OriginalQueueConditionalHolder {
        QueueInstanceTable::OriginalConditionalFutureReservation baseline;
        QueueInstanceTable::OriginalConditionalLaneClock clock;
        OriginalImmediateLaneConditionalProjection projection;
        EngineOwnedQueueFutureFiling initialFuture{};
        EngineQueueProgramBank::OriginalLifetimePin initialFutureBank;
        bool initialFutureCaptured = false;
        // Same-factory associations; the clock retains both native group rows.
        const OriginalQueueFutureGroupRegistration* initialGroup = nullptr;
        const OriginalQueueFutureGroupRegistration* conditionalGroup = nullptr;
        const OriginalSingleCurrentHolder* current = nullptr;
        EnginePlayableServiceReference service{};
        std::uint64_t invocationGeneration = 0;
    };

    // Stable storage survives Action scratch reuse and retains the real Current
    // until the selected Queue future and its native readers have finished.
    struct OriginalQueueReplacementHolder {
        enum class Phase : std::uint8_t { Empty, Preparing, Frozen, Selected, Published, Retiring };
        Phase phase = Phase::Empty;
        HARKEN_MONITOR_FIELD MonitorControlCause resetCause{};
        EngineActionQueueReplacementScratch* preparation = nullptr;
        EnginePlayableServiceReference service{};
        QueueInstanceToken queue{};
        PreparedSingleCurrentOriginBundle current;
        OriginalPlayableServiceLifetimePin serviceRetention;
        QueueInstanceTable::OriginalConditionalLaneClock clock;
        PrivateSelectedQueueFutureDomain domain;
        PrivateSelectedQueueFutureCalendar calendar;
        PrivateSelectedQueueFutureSpanPool::Owner selected;
        PrivateSelectedQueueFutureSpanPool::NativeConditionalRead conditionalReader;
        PreparedDecisionReservation coordinator;
        DecisionTable::PreparedTicketCommitProof coordinatorTicket, memberTicket, sourceTicket;
        std::array<DecisionToken, 2> decisions{};
        std::array<ScheduleGroupSliceIdentity, 2> groups{};
        ArmGroupToken coordinatorArms{};
        FrontierEntryReceiptRef entry{};
        std::uint64_t relativeFrame = 0;
        std::uint64_t sequence = 0;
        bool ticketsConsumed = false;
        bool executionPrepared = false;
        TimelineArmTable::PreparedCommitProof sourceArmCommit;
        VoicePool::PreparedCommitProof sourceVoiceCommit;
        std::array<EffectPoolBank::PreparedCommitProof, kTimelineMaxVoiceEffects> sourceEffectCommits;
        EngineQueueProgramBank::OriginalLifetimePin bankRetention;
        EngineQueueProgramBank::OriginalLifetimePin oldBankRetention;
        EngineOwnedQueueFutureFiling oldFuture{};
        DecisionToken oldSourceDecision{};
        OccurrenceToken oldSourceOccurrence{};
        const EngineImmediateEntryAttempt* originalAttempt = nullptr;
        std::uint64_t originalAttemptGeneration = 0;
        bool spanClockBound = false, clockBound = false, conditionalBound = false, oldSourceAborted = false;
        bool oldLedgerCleared = false, oldOccurrenceCleared = false;
        bool sourceClockBound = false, sourceArmPublished = false, calendarPinned = false;
        std::uint32_t frontierBoundCount = 0;
        bool physicalPrepared = false;
    };

    OriginalQueueReplacementHolder* OriginalQueueReplacementFor(
        const EngineActionQueueReplacementScratch& scratch) noexcept {
        const auto queue = scratch.nativeReplacement;
        if (!queue.Valid() || queue.slot >= originalQueueReplacementHolders.size()) return nullptr;
        auto& holder = originalQueueReplacementHolders[queue.slot];
        return holder.phase != OriginalQueueReplacementHolder::Phase::Empty &&
            holder.preparation == &scratch && holder.queue.slot == queue.slot &&
            holder.queue.generation == queue.generation ? &holder : nullptr;
    }

    bool BeginOriginalQueueReplacement(EngineActionQueueReplacementScratch& scratch,
        EnginePlayableServiceRow& row, const PreparedQueueReplacementOrder& order) noexcept;

    bool FreezeOriginalQueueReplacement(EngineActionQueueReplacementScratch& scratch,
        const QueueInstanceTable::PreparedCatalogResetScope& matched,
        const PreparedQueueReplacementOrder& order,
        const ResolvedQueueResetProjection* projection = nullptr) noexcept;

    bool PrepareOriginalQueueReplacementExecution(EngineActionQueueReplacementScratch& scratch) noexcept;

    bool SealOriginalQueueReplacementSource(EngineActionQueueReplacementScratch& scratch) noexcept;

    bool AttachOriginalQueueReplacementBatch(std::uint32_t count) noexcept;

    bool BindOriginalQueueReplacementCalendar(OriginalQueueReplacementHolder& holder) noexcept;

    bool RetireOriginalQueueReplacementCalendar(OriginalQueueReplacementHolder& holder,
        std::uint64_t completed) noexcept;

    bool HasSelectedOriginalQueueReplacement(const EngineImmediateEntryAttempt& attempt) const noexcept {
        const auto queue = attempt.queueContinuationQueue;
        if (!OwnsImmediateEntryAttemptStorage(attempt) || !attempt.active || !queue.Valid() ||
            queue.slot >= originalQueueReplacementHolders.size()) return false;
        const auto& holder = originalQueueReplacementHolders[queue.slot];
        return holder.phase >= OriginalQueueReplacementHolder::Phase::Selected &&
            holder.queue.generation == queue.generation && holder.originalAttempt == &attempt &&
            holder.originalAttemptGeneration == attempt.generation && holder.service.token == attempt.initialService;
    }

    bool CancelOriginalQueueReplacementBody(EngineActionQueueReplacementScratch& scratch) noexcept;

    const OriginalQueueConditionalHolder* OriginalQueueConditionalForAttempt(
        const EngineImmediateEntryAttempt& attempt) const noexcept;
    OriginalQueueConditionalHolder* OriginalQueueConditionalForAttempt(
        const EngineImmediateEntryAttempt& attempt) noexcept {
        return const_cast<OriginalQueueConditionalHolder*>(
            static_cast<const Engine&>(*this).OriginalQueueConditionalForAttempt(attempt));
    }

    static QueueInstanceTable::OriginalConditionalFutureReservation*
    ResolveOriginalQueueConditionalBaseline(void* opaque, QueueInstanceTable& table,
        QueueInstanceToken queue) noexcept {
        auto* engine = static_cast<Engine*>(opaque);
        if (engine == nullptr || &engine->queueInstances != &table || !queue.Valid() ||
            queue.slot >= engine->originalQueueConditionalHolders.size())
            return nullptr;
        auto& cap = engine->originalQueueConditionalHolders[queue.slot].baseline;
        const auto token = cap.Token();
        return token.slot == queue.slot && token.generation == queue.generation ? &cap : nullptr;
    }

    static void EndOriginalQueueConditionalAssociation(void* opaque, QueueInstanceTable& table,
        QueueInstanceTable::OriginalConditionalFutureReservation& actual) noexcept {
        auto* engine = static_cast<Engine*>(opaque);
        if (engine == nullptr || &engine->queueInstances != &table) return;
        if (!table.IsEndedOriginalConditional(actual)) return;
        const auto queue = actual.Token();
        if (ResolveOriginalQueueConditionalBaseline(opaque, table, queue) != &actual) return;
        auto& holder = engine->originalQueueConditionalHolders[queue.slot];
        const auto& parent = engine->originalQueueLifetimeHolders[queue.slot];
        if (!table.IsOriginalLifetimePinFor(parent, queue)) return;
        // Native End authenticated the full original family after clearing its
        // pending alias. Only this Engine's baseline and clock are returned.
        if (!table.IsOriginalConditionalClockEmpty(holder.clock) &&
            !table.IsOriginalConditionalLaneClockFor(holder.clock, actual, parent)) {
            assert(false);
            return;
        }
        holder.projection.Return();
        holder.initialFutureBank.Release();
        holder.initialFuture = EngineOwnedQueueFutureFiling{};
        holder.initialFutureCaptured = false;
        holder.clock.Release();
        holder.baseline.Release();
        holder.initialGroup = nullptr;
        holder.conditionalGroup = nullptr;
        holder.current = nullptr;
        holder.service = {};
        holder.invocationGeneration = 0;
    }

    bool QueueConditionalEnded(const QueueInstanceTable::OriginalConditionalFutureReservation& original) const noexcept {
        return queueInstances.IsEndedOriginalConditional(original);
    }

    bool PrepareOriginalQueueConditional(QueueInstanceToken queue,
        const ConditionalQueuePrepareRequest& request, PreparedQueueConditionalV1* out,
        QueueInstanceTable::OriginalConditionalFutureReservation** issued = nullptr) noexcept;

    bool PrepareIssuedOriginalQueueConditionalClock(
        QueueInstanceTable::OriginalConditionalFutureReservation& issued,
        const OriginalQueueFutureGroupRegistration& originalC0,
        const OriginalQueueFutureGroupRegistration& originalC1) noexcept;

    bool AssociateOriginalQueueCurrentFromFactoryOutputs(const EngineActionPlayScratch& scratch,
        const OriginalSingleCurrentHolder& current, EngineImmediateEntryAttempt& attempt) noexcept;

    const OriginalQueueConditionalHolder* OriginalQueueConditionalForService(
        const EnginePlayableServiceRow& row) const noexcept;

    const OriginalQueueConditionalHolder* OriginalQueueInitialFilingFor(
        const EnginePlayableServiceRow& row) const noexcept {
        return row.queueTimingPending ? OriginalQueueConditionalForService(row) : nullptr;
    }

    const EngineQueueFutureFilingLayout& InitialQueueFilingFuture(
        const EnginePlayableServiceRow& row) const noexcept {
        const auto* holder = OriginalQueueInitialFilingFor(row);
        return holder == nullptr ? row.QueueFiling()
                                 : holder->initialFuture;
    }
    EngineQueueFutureFilingLayout& InitialQueueFilingFuture(EnginePlayableServiceRow& row) noexcept {
        return const_cast<EngineQueueFutureFilingLayout&>(
            static_cast<const Engine&>(*this).InitialQueueFilingFuture(row));
    }

    bool BindInitialQueueFilingConditional(const EnginePlayableServiceRow& row,
        const FrontierGroupBinding& binding) noexcept {
        const auto* original = OriginalQueueInitialFilingFor(row);
        return original == nullptr
            ? queueInstances.BindFrontierConditional(row.queueInstance, binding, timelinePool)
            : queueInstances.BindRetainedOriginalFrontierConditional(original->baseline,
                originalQueueLifetimeHolders[row.queueInstance.slot], binding, timelinePool);
    }

    bool BindInitialOriginalQueueConditional(
        const QueueInstanceTable::OriginalConditionalFutureReservation& original,
        const QueueInstanceTable::OriginalLifetimePin& parent,
        const FrontierGroupBinding& binding) noexcept {
        return queueInstances.BindRetainedOriginalFrontierConditional(original, parent, binding, timelinePool);
    }

    bool IsOriginalQueueFilingSelected(const EnginePlayableServiceRow& row) const noexcept {
        const auto* holder = OriginalQueueInitialFilingFor(row);
        if (holder == nullptr) return true;
        const auto& original = holder->initialFuture;
        return row.QueueFiling().queueDecision.slot == original.queueDecision.slot &&
            row.QueueFiling().queueDecision.generation == original.queueDecision.generation &&
            row.QueueFiling().queueConditional.version == original.queueConditional.version &&
            row.QueueFiling().queueSuccessorProgramBank == original.queueSuccessorProgramBank;
    }

    // Reflect original filing into the public alias only while it still selects
    // that same original family. A selected replacement keeps its own data.
    void ReflectOriginalQueueFiling(EnginePlayableServiceRow& row) noexcept;

    bool OriginalQueueOwnsUnpublishedGroup(const EngineImmediateEntryAttempt& attempt,
        const ScheduleGroupSliceIdentity& group) const noexcept {
        const auto* holder = OriginalQueueConditionalForAttempt(attempt);
        return holder != nullptr &&
            holder->projection.OwnsUnpublishedGroup(immediateActionLane, attempt.lane, group);
    }

    bool HasOriginalQueueClockPlacement(const EngineImmediateEntryAttempt& attempt) noexcept {
        const auto* holder = OriginalQueueConditionalForAttempt(attempt);
        if (holder == nullptr || holder->current == nullptr) return false;
        const auto* row = ResolvePlayableService(holder->service);
        return row != nullptr && row->InvocationValid() &&
            row->invocationGeneration == holder->invocationGeneration &&
            row->PendingImmediateCohortRoot() == attempt.root && row->queueTimingPending;
    }

    bool BindOriginalQueueClocksFromActualPlacement(EngineImmediateEntryAttempt& attempt,
        PrivateImmediateLanePlacementProof* placement) noexcept;

    bool AbortIssuedOriginalQueueConditional(PreparedQueueConditionalV1& prepared,
        PreparedQueueInstanceV1* acquired,
        QueueInstanceTable::OriginalConditionalFutureReservation*& issued,
        QueueInstanceToken originalQueue, ConditionalQueueVersionToken issuedVersion, DecisionToken decision,
        OccurrenceToken current) noexcept;

    bool PrepareOriginalQueueConditionalClock(QueueInstanceToken queue,
        const OriginalQueueFutureGroupRegistration& originalC0,
        const OriginalQueueFutureGroupRegistration& originalC1) noexcept {
        auto* baseline = ResolveOriginalQueueConditionalBaseline(this, queueInstances, queue);
        if (baseline == nullptr || !queueInstances.IsAssociatedOriginalConditional(*baseline)) return false;
        auto& holder = originalQueueConditionalHolders[queue.slot];
        return queueInstances.PrepareOriginalConditionalLaneClock(*baseline,
            originalQueueLifetimeHolders[queue.slot], timelinePool, originalC0, originalC1, &holder.clock);
    }

    bool BorrowOriginalQueueConditional(QueueInstanceToken queue,
        QueueInstanceTable::OriginalConditionalFutureReservation* out) noexcept {
        auto* cap = ResolveOriginalQueueConditionalBaseline(this, queueInstances, queue);
        return cap != nullptr && queueInstances.IsAssociatedOriginalConditional(*cap) && cap->Borrow(out);
    }

    bool BorrowOriginalQueueConditionalClock(QueueInstanceToken queue,
        QueueInstanceTable::OriginalConditionalLaneClock* out) noexcept {
        auto* cap = ResolveOriginalQueueConditionalBaseline(this, queueInstances, queue);
        return cap != nullptr && queueInstances.IsAssociatedOriginalConditional(*cap) &&
            originalQueueConditionalHolders[queue.slot].clock.Borrow(out);
    }

    MonitorLifecycleFacts CaptureMonitorOwner(PlayableInstanceHandle owner) const noexcept;

    bool PrepareOriginalQueueAcquire(const QueueInstanceCreateRequest& create,
        PreparedQueueInstanceV1* prepared,
        const OriginalPlayableServiceLifetimeHolder* service = nullptr,
        EngineActionPlayScratch* checkpointOwner = nullptr) noexcept;

    bool PrepareOriginalQueueCheckpointReturn(const OriginalQueueFactoryLifetimeHolder& factory,
        QueueCheckpointTable::BackingPreparation** destination) noexcept;
    bool FinishOriginalQueueCheckpointReturn(OriginalQueueFactoryLifetimeHolder& factory,
        QueueCheckpointTable::BackingPreparation* destination) noexcept;

    bool StoreOriginalQueueCheckpoint(QueueInstanceToken token, const QueueCheckpointKey& key,
        const QueueCheckpointImage& image) noexcept;

    bool JoinOriginalQueueFactoryLifetime(const PreparedQueueInstanceV1& preparation,
        const PlayableInstanceTable::PreparedParentLinksProof& links) noexcept;

    bool BorrowOriginalQueueFactoryLifetime(const OriginalQueueFactoryLifetimeHolder& factory,
        OriginalQueueFactoryLifetimePin* out) noexcept;

    bool CloneOriginalQueueFactoryLifetime(const OriginalQueueFactoryLifetimePin& original,
        OriginalQueueFactoryLifetimePin* out) noexcept;

    void CloseOriginalQueueFactoryLifetime(QueueInstanceToken token) noexcept {
        if (!token.Valid() || token.slot >= originalQueueFactoryLifetimeHolders.size()) return;
        auto& factory = originalQueueFactoryLifetimeHolders[token.slot];
        if (factory.engine_ == this && factory.queue_.slot == token.slot &&
                factory.queue_.generation == token.generation)
            factory.state_ = OriginalQueueFactoryLifetimeHolder::State::Closing;
    }

    bool CancelOriginalQueueAcquire(PreparedQueueInstanceV1* prepared) noexcept;

    bool ReleaseOriginalQueue(QueueInstanceToken token) noexcept;

    // Bind private initial Single geometry from the original factory outputs.
    // Diagnostic C0 output selection does not supply the Current or its clock.
    bool BindInitialOriginalSingleQueueClock(
        const QueueInstanceTable::OriginalConditionalFutureReservation& original,
        const QueueInstanceTable::OriginalLifetimePin& parentOriginal,
        const QueueInstanceTable::OriginalConditionalLaneClock& clock,
        const PrivateOriginalQueueGroupClockProof& privateClock,
        const PreparedSingleCurrentOriginBundle& current) noexcept;

    bool BorrowOriginalQueueLifetime(const EnginePlayableServiceReference& service,
        QueueInstanceTable::OriginalLifetimePin* out) noexcept;

    bool BorrowOriginalQueueCurrentBank(const EnginePlayableServiceReference& service,
        EngineQueueProgramBank::OriginalLifetimePin* out) noexcept {
        auto* row = ResolvePlayableService(service);
        if (row == nullptr || !row->InvocationValid() || !row->HasFeatureArrays() ||
            !playablePartitions.Owns(row->partition, row->identity)) return false;
        auto* original = OriginalQueueBankHolderFor(row->QueuePayload().queueCurrentProgramBank);
        return original != nullptr && original->baseline.Borrow(out);
    }

    bool BorrowOriginalQueueSuccessorBank(const EnginePlayableServiceReference& service,
        EngineQueueProgramBank::OriginalLifetimePin* out) noexcept {
        auto* row = ResolvePlayableService(service);
        if (row == nullptr || !row->InvocationValid() || !row->HasFeatureArrays() ||
            !playablePartitions.Owns(row->partition, row->identity)) return false;
        auto* original = OriginalQueueBankHolderFor(row->QueueFiling().queueSuccessorProgramBank);
        return original != nullptr && original->baseline.Borrow(out);
    }

    ScheduleGroupSliceIdentity ConsumeOriginalQueueLaneGroup(
        PrivateImmediateLaneGroupTransferProof&& proof,
        OriginalQueueFutureGroupRegistration** issued = nullptr) noexcept;

    bool ReserveOriginalQueueLaneGroup(std::uint64_t cohortRoot,
        std::uint64_t anchor, const ScheduleGroupSliceInput& input,
        const TimelineArmTable& arms, ScheduleGroupSliceIdentity* out,
        PreparedPrivateImmediateLaneGroup* callerOriginal = nullptr,
        OriginalQueueFutureGroupRegistration** issued = nullptr) noexcept;

    bool CancelOriginalQueueLaneGroup(std::uint64_t cohortRoot,
        const ScheduleGroupSliceIdentity& identity) noexcept {
        if (identity.committedRow >= originalQueueGroupHolders.size()) return false;
        auto& original = originalQueueGroupHolders[identity.committedRow];
        return timelinePool.CancelPrivateImmediateLaneGroup(cohortRoot, identity,
            original.Valid() ? &original : nullptr);
    }

    bool CancelOriginalQueueLaneGroups(std::uint64_t cohortRoot,
        std::uint64_t completedAudioSequence) noexcept {
        return timelinePool.CancelImmediateLaneGroups(cohortRoot, completedAudioSequence,
            originalQueueGroupHolders.data(), originalQueueGroupHolders.size());
    }

    bool BorrowOriginalQueueFutureGroup(const EnginePlayableServiceReference& service,
        const ScheduleGroupSliceIdentity& identity,
        OriginalQueueFutureGroupLifetimePin* out) noexcept;

    const EngineConfig config;
    // Logic-only storage readiness, independent of the legacy ABI hints.
    std::uint32_t BusCapacity() const noexcept { return busDefinitionCapacity; }
    bool PrepareBusDefinitionCapacity(std::uint64_t required) noexcept;
    bool PrepareBusOwnerCapacity(std::uint64_t required) noexcept;
    // Prepared and retiring slots retain their old identities while backing grows.
    bool PrepareAdditionalBusDefinitions(std::uint64_t additions) noexcept {
        const auto reusable = buses.FreeBusSlotCount();
        return additions <= reusable || PrepareBusDefinitionCapacity(
            static_cast<std::uint64_t>(BusCapacity()) + additions - reusable);
    }
    std::uint32_t busDefinitionCapacity = config.maxBuses;

    MonitorRequestSource monitorRequests{AllocateMonitorEngineInstance()};
    struct MonitorPlaybackEvent {
#if HARKEN_ENGINE_DEV
        std::uint64_t instance = 0;
        std::uint64_t audioBlock = 0;
        std::uint64_t frame = 0;
        bool finished = false;
#endif
    };
#if HARKEN_ENGINE_DEV
    std::vector<MonitorPlaybackEvent> monitorPlaybackEvents;
#endif
    const PlayableStorageLayout playableStorage;
    std::size_t PlayableMemberCount() const noexcept {
        return playableStorage.MemberBase(playablePartitions.Capacity());
    }
    std::size_t PlayablePairedCount() const noexcept {
        return playableStorage.PairedBase(playablePartitions.Capacity());
    }
    std::size_t PlayableEndpointCount() const noexcept {
        return playableStorage.EndpointBase(playablePartitions.Capacity());
    }
    ResampleTables tables;
    BiquadTrigTable biquadTrig;
    VorbisCodec vorbis;
    PCMRegistry registry;
    // Logic-pack ledger (section 19): applied entries + dependency edges
    // per loaded v2 pack, keyed by the pack handle. Declared before
    // packs only for grouping; construction is independent. Logic thread
    // only.
    PackLogicStore logicPacks;
    PackComposition packComposition;
    std::shared_ptr<class ExternalMediaRoot> mediaRoot;
    std::shared_ptr<ExternalMediaRoot> activeMediaRoot;
    PackTable packs; // registry entries of loaded packs reference the
                          // pack buffers; both live for the engine's life,
                          // and teardown never dereferences sample data
    StreamManager streams; // owns the stream rings voices point into, and
                           // the streaming thread; declared before voices
                           // so it outlives every context holding a ring
                           // pointer, and its thread joins only after the
                           // device callback (declared last) has stopped
    EffectPoolBank effectBank; // declared before voices: the pool the voice
                               // apply path resolves instances from
    DecisionTable decisions;
    TransitionInstancePool transitionInstances;
    ArmGroupTable armGroups;
    TimelineArmTable timelineArms;
    std::vector<EngineInitialFrontierArmPin> initialFrontierArmPins;
    std::vector<TimelineArmTable::BoundArmPublicationInput> initialRootArmPublicationInputs;
    std::vector<TimelineArmTable::Row*> initialRootArmPublicationRows;
    GrowingRowStorage<DecisionTable::FrontierPublicationProof> initialRootActivationPublicationProofs;
    // Original bank storage outlives every genuine Engine-held loan.
    EngineQueueScheduleStorage queueScheduleStorage;
    GrowingRowStorage<EngineQueueProgramBank> queueProgramBanks;
    // Original Queue storage outlives every genuine Engine-held loan.
    QueueInstanceTable queueInstances;
    // Bus-topology plan pool: logic constructs plans, the audio thread consumes
    // and never frees them (retired through the pool's own queue). Declared
    // before buses because the bus tree installs plans from it and retires
    // superseded ones into it.
    TopologyPlanPool topologyPlans;
    TopologyPlanPool preparedTopologyPlans;
    // Logic acceptance may lead audio consumption by several queued plans.
    std::shared_ptr<SignalRenderPlan> acceptedSignalPlan;
    std::uint64_t acceptedSignalRevision = 0;
    std::shared_ptr<ProjectGenerationReservationDomainV1>
        projectGenerationReservationDomain =
            std::make_shared<ProjectGenerationReservationDomainV1>(
                ProjectGenerationReservationDomainV1{this, 1, true});
    std::vector<PreparedOwnerClaimV1> preparedOwnerClaims;
    std::vector<std::uint32_t> preparedPreviewOwnerSlots;
    std::vector<ProjectGenerationInstallAckIdentityV1>
        projectGenerationInstallAckSideTable;
    ProjectGenerationInstallAckRingV1 projectGenerationInstallAckRing;
    DynamicRouteSystem dynamicRoutes;
#if HARKEN_ENGINE_DEV
    // Logic-side caller-buffer capture scratch. Sized once at Init so route
    // capture can preserve its canonical public ordering without allocating.
    std::vector<VnEffectDynamicRouteInfo> dynamicRouteCaptureScratch;
#endif
    // Logic-side fixed scratch for the combined signal/control influence DAG.
    // Wiring and route preflights reuse it; no public mutation allocates a walk.
    std::vector<std::uint8_t> influenceVisited;
    std::vector<std::uint32_t> influenceStack;
    SourceTerminalRecords sourceTerminals;
    GrowingRowStorage<EnginePlayableMemberToken> sourcePlayableMembers;
    OccurrenceStatePool timelineOccurrences;
    CompositeCompletionOwnerPool compositeCompletionOwners;
    // Music callbacks stop before the last operation and its binding storage retire.
    std::shared_ptr<EngineMusicSession> musicSession;
    VoicePool voices;
    StableRowStorage<EngineTimelineVoiceInstallIdentity> timelineVoiceInstallIdentities;
    BusTree buses;
    LogicCommitCoordinator logicCommits;
    ActionCommitBundle actionCommitBundle;
    TransportEpochOwner transportEpochOwner;
    ScheduledTransactionPool timelinePool;
    QueueCheckpointTable queueCheckpoints;
    // Fixed, producer-only storage. Copy/reset of service or scratch rows cannot
    // move these native loans. Destruction precedes Pool, Queue table, and banks.
    GrowingRowStorage<OriginalQueueBankHolder> originalQueueBankHolders;
    GrowingRowStorage<QueueInstanceTable::OriginalLifetimePin> originalQueueLifetimeHolders;
    GrowingRowStorage<OriginalQueueFactoryLifetimeHolder> originalQueueFactoryLifetimeHolders;
    void (*originalQueueFactoryLifetimeHookForTest)(Engine&,
        const OriginalQueueFactoryLifetimeHolder&, void*) = nullptr;
    void* originalQueueFactoryLifetimeContextForTest = nullptr;
    GrowingRowStorage<OriginalQueueConditionalHolder> originalQueueConditionalHolders;
    std::unique_ptr<PrivateSelectedQueueFutureSpanPool> originalQueueReplacementSpans;
    GrowingRowStorage<OriginalQueueReplacementHolder> originalQueueReplacementHolders;
    std::unique_ptr<OriginalConditionalReplacementBatch> originalQueueReplacementBatch;
    std::uint32_t originalQueueReplacementAbandonCount = 0;
    std::uint32_t originalQueueReplacementCount = 0;
    StableRowStorage<OriginalQueueFutureGroupRegistration> originalQueueGroupHolders;
    std::size_t originalQueueGroupCapacity = 0;
    // Stop cancellation holders must return before their native table dies.
    PlayableInstanceTable playableInstances;
    // Lane fence references must be destroyed before their original backing.
    GrowingRowStorage<EngineAuthoredStopRoot> authoredStopRoots;
    std::uint32_t authoredStopRootPrefixCount = 0;
    StableRowStorage<EngineAuthoredStopResource> authoredStopResources;
    ImmediateActionLane immediateActionLane;
    VariableSliceTable variableSlices;
    ParamSystem params;
    VariableServiceV1 variables;
    std::vector<EngineActionFiringPlanRow> actionFiringPlanScratch;
    std::vector<ActionFiringOwnerStamp> actionFiringOwnerReleaseScratch;
    OriginalPackIdentityLease originalActionFiringPreparation;
    GrowingRowStorage<EngineOriginalActionFiringPackHolder> originalActionFiringPackHolders;
    std::vector<EngineActionStepPlanRow> actionStepPlanScratch;
    std::vector<PreparedVariableWriteToken> actionVariableWriteScratch;
    std::vector<PreparedSelectionResetV1> actionSelectionResetScratch;
    std::vector<PendingSelectionBatchCommitV1> actionFixedSelectionCommitInputs;
    std::vector<PreparedQueueResetSetV1> actionQueueResetScratch;
    std::vector<PreparedQueueCheckpointResetV1>
        actionQueueCheckpointResetScratch;
    // The first Stop/Reset lease waits here until actual root capture allocates its record.
    // A failed native Return retains the same cap until joined shutdown.
    EngineOriginalPackIdentityLease originalDeferredTargetPreparation;
    GrowingRowStorage<EngineActionDeferredScratch> actionDeferredScratch;
    GrowingRowStorage<EngineOriginalDeferredPackHolder> originalDeferredPackHolders;
    // Stable backing. Native tables outlive every genuine cap and bundle.
    GrowingRowStorage<PlayableInstanceTable::OriginalLifetimePin> originalPlayableLifetimeHolders;
    GrowingRowStorage<OriginalSingleCurrentHolder> originalSingleCurrentHolders;
    std::uint32_t originalSingleCurrentCount = 0;
    void (*originalPlayableTreePreparationHookForTest)(Engine&, PlayableTreeExecutor&, void*) = nullptr;
    void* originalPlayableTreePreparationContextForTest = nullptr;
    ContainerPlaybackTable containerPlayback;
    VariableControlInstanceTable variableControlInstances;
    // Logic-side identity layer; prepared owner proofs borrow its actual rows.
    VoiceLedger ledger;
    EnginePlayablePartitionPool playablePartitions;
    EngineFrontierOwnerLedger::Limits actionPlayOwnerLimits{};
    StableSlotStorage<EngineActionPlayStorage> actionPlayStorage;
    StableSlotStorage<EngineActionPlayScratch> actionPlayScratch;
    // One default-state allocation only; never a native reservation or owner.
    EngineActionPlayScratch::NativeVoiceSide ordinarySingleVoiceBacking;
    std::vector<EngineFrontierAttemptToken> actionPlayAttemptTokens;
    std::vector<OriginalPendingVariableGroupHolder*> initialPendingVariableOwnerScratch;
    GrowingRowStorage<EngineInitialQueueEntryDecisionOwner> initialQueueEntryDecisionOwnersScratch;
    std::vector<DecisionParticipantRef>
        initialQueueCoordinatorParticipantsScratch;
    std::uint32_t initialQueueEntryDecisionOwnerCount = 0;
    std::unique_ptr<VariableControlRetargetTreeScratch> variableControlRetargetScratch;
    // Serial logic-side service preparation, separate from Action start scratch.
    bool servicePreparedScheduleLeavesInUse = false;
    GrowingRowStorage<EngineActionStopScratch> actionStopScratch;
    std::vector<std::uint64_t> actionPlayFrameScratch;
    std::vector<ImmediateLaneEvent> pendingImmediateLaneEventsScratch;
    std::vector<EngineImmediateLaneDemandQuantum> initialLaneDemandEventQuantaScratch;
    std::vector<EngineImmediateLaneDemandQuantum> initialLaneDemandGroupQuantaScratch;
    GrowingRowStorage<std::uint64_t> queueResetSelectionWords;
    GrowingRowStorage<EngineInitialQueueTimingMember>
        initialQueueTimingMembersScratch;
    GrowingRowStorage<TransitionInstancePool::PrivateTimingProof>
        initialQueueTransitionTimingProofsScratch;
    GrowingRowStorage<QueueInstanceTable::PrivateConditionalTimingProof>
        initialQueueConditionalTimingProofsScratch;
    GrowingRowStorage<CompositeCompletionOwnerPool::PrivateReanchorProof>
        initialQueueCurrentCompositeProofsScratch;
    GrowingRowStorage<CompositeCompletionOwnerPool::PrivateReanchorProof>
        initialQueueSuccessorCompositeProofsScratch;
    StableRowStorage<EngineInitialQueueTimingProgram>
        initialQueueTimingProgramsScratch;
    StableRowStorage<EngineInitialQueueTimingEvent>
        initialQueueTimingEventsScratch;
    StableRowStorage<ScheduleGroupSliceInput>
        initialQueueTimingGroupsScratch;
    StableRowStorage<ScheduleImmediateLaneGroupDescriptor>
        initialQueueLaneGroupsScratch;
    GrowingRowStorage<EngineImmediateEntryAttempt> immediateEntryAttempts;
    std::uint32_t activeImmediateEntryAttemptCount = 0;
    void SetImmediateEntryAttemptActive(EngineImmediateEntryAttempt& attempt,
                                        bool active) noexcept;
    StableRowStorage<EngineQueueContinuationRecord> queueContinuationRecords;
    GrowingRowStorage<EngineQueueFutureRecord> queueFutureRecords;
    static bool QueueFutureReusable(const EngineQueueFutureRecord& record) noexcept {
        return !record.occupied && record.generation != UINT64_MAX &&
            !record.coordinatorReservation.Valid() && !record.coordinator.Valid() &&
            !record.coordinatorArmGroup.Valid() && !record.primaryGroup.Exact() &&
            !record.prerequisiteMemberPin.Valid() && !record.parentPin.Valid() &&
            !record.sourceTransitionBinding.Valid() && !record.bindingArmPinEntry.Valid();
    }
    bool PrepareQueueFutureBacking(std::uint32_t count, StableStoragePreparation* out) noexcept {
        return queueFutureRecords.PrepareBacking(count, UnavailableRows(queueFutureRecords, QueueFutureReusable), out);
    }
    void (*voiceCommandBatchPublishHookForTest)(Engine&, void*) = nullptr;
    void* voiceCommandBatchPublishHookContextForTest = nullptr;
    void (*immediateEntryAfterPublishHookForTest)(Engine&, void*) = nullptr;
    void* immediateEntryAfterPublishContextForTest = nullptr;
    GrowingRowStorage<EngineActionQueueReplacementScratch>
        actionQueueReplacementScratch;
    // Tokens and descriptor pins must be destroyed before their owning tables.
    GrowingRowStorage<EngineDecisionRetirement> decisionRetirements;
    GrowingRowStorage<EnginePlayableStartRow> playableStarts;
    GrowingRowStorage<EnginePlayableServiceRow> playableServices;
    std::vector<EngineScheduleSourceServiceWork> scheduleSourceSettlementWork;
    std::vector<EnginePlayableServiceReference> scheduleSourcePublicationWork;
    EngineScheduleSourceServicePhase scheduleSourceServicePhase = EngineScheduleSourceServicePhase::Idle;
    bool callerOwnsTimeline = false;
    std::uint64_t scheduleSourceObservedAudioSequence = 0;
    std::uint64_t controlUpdateQuanta = 0;
    GrowingRowStorage<EngineMemberProgramRecord> memberProgramRecords;
    std::uint32_t retiredMemberProgramCount = 0;
    GrowingRowStorage<EnginePlayableMemberRecord> playableMemberRecords;

    EnginePlayableServiceRow* MemberRelationOwner(std::size_t logicalSlot) noexcept {
        if (logicalSlot >= PlayableMemberCount() || playableStorage.memberStride == 0) return nullptr;
        const auto partition = static_cast<std::uint32_t>(logicalSlot / playableStorage.memberStride);
        const auto token = playablePartitions.CaptureOwner(partition);
        if (!token.Valid() || token.slot >= playableServices.size()) return nullptr;
        auto& row = playableServices[token.slot];
        return row.identity == token && row.partition.slot == partition ? &row : nullptr;
    }
    std::uint32_t* MemberRelationLink(EnginePlayableServiceRow& row, std::uint32_t offset) noexcept {
        auto* link = &row.memberRelationHead;
        while (*link != UINT32_MAX && memberRelations[*link].logicalOffset < offset)
            link = &memberRelations[*link].next;
        return link;
    }
    EnginePlayableMemberReference ReadPlayableMemberReference(std::size_t logicalSlot) const noexcept {
        auto& engine = *const_cast<Engine*>(this);
        auto* row = engine.MemberRelationOwner(logicalSlot);
        if (row == nullptr) return {};
        const auto offset = static_cast<std::uint32_t>(logicalSlot % playableStorage.memberStride);
        const auto link = *engine.MemberRelationLink(*row, offset);
        if (link == UINT32_MAX || memberRelations[link].logicalOffset != offset) return {};
        return ExpandMemberRelation(memberRelations[link]);
    }
    EnginePlayableMemberReference ExpandMemberRelation(const EnginePlayableMemberRelation& node) const noexcept;
    void InitializeMemberRelations(std::uint32_t previous) noexcept {
        for (auto index = previous; index < memberRelations.ConstructedCount(); ++index) {
            memberRelations[index].next = freeMemberRelation;
            freeMemberRelation = index;
        }
    }
    bool PrepareMemberRelationBacking(std::uint32_t count, StableStoragePreparation* out) noexcept;
    bool PrepareMemberRelationWrite(std::uint32_t count, StableStoragePreparation* out) noexcept {
        // An enclosing native preparation already covers its publication writes.
        return memberRelations.PreparedUseActive() || PrepareMemberRelationBacking(count, out);
    }
    void RemoveMemberRelation(EnginePlayableServiceRow& row, std::uint32_t* link) noexcept;
    void ClearPlayableMemberRelations(EnginePlayableServiceRow& row) noexcept {
        while (row.memberRelationHead != UINT32_MAX) RemoveMemberRelation(row, &row.memberRelationHead);
    }
    void ClearPlayableMemberReferences(std::size_t base, std::size_t count) noexcept;
    bool SetPlayableMemberReference(std::size_t logicalSlot,
        const EnginePlayableMemberReference& reference) noexcept;
    void SetPlayableMemberOrdinal(std::size_t logicalSlot, std::uint32_t ordinal) noexcept {
        auto* row = MemberRelationOwner(logicalSlot);
        if (row == nullptr) return;
        const auto offset = static_cast<std::uint32_t>(logicalSlot % playableStorage.memberStride);
        const auto link = *MemberRelationLink(*row, offset);
        if (link != UINT32_MAX && memberRelations[link].logicalOffset == offset)
            memberRelations[link].authoredChildOrdinal = ordinal;
    }
    void MovePlayableMemberReference(std::size_t from, std::size_t to) noexcept;
    template<class Visitor>
    void VisitPlayableMemberReferences(EnginePlayableServiceRow& row, Visitor&& visitor) noexcept {
        const auto base = playableStorage.MemberBase(row.partition.slot);
        auto index = row.memberRelationHead;
        while (index != UINT32_MAX) {
            const auto& node = memberRelations[index];
            const auto slot = base + node.logicalOffset;
            index = node.next;
            visitor(slot, ExpandMemberRelation(node));
        }
    }

    bool PreparePlayableMemberDirectory(EnginePlayableServiceRow& row) noexcept {
        if (row.members.size() == playableStorage.memberStride) return true;
        if (memguard::IsAudioTagged() || playableMemberRecords.PreparedUseActive()) return false;
        try { row.members.resize(playableStorage.memberStride); }
        catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
        return true;
    }
    static bool PlayableMemberReusable(const EnginePlayableMemberRecord& record) noexcept {
        return !record.occupied && record.generation != UINT64_MAX;
    }
    bool PrepareMemberOnsets(std::uint32_t required) noexcept {
        for (auto slot = playableMemberRecords.size(); slot < required; ++slot)
            if (!memberOnsets.Prepare({1, slot, 0})) return false;
        return true;
    }
    bool PreparePlayableMemberBacking(std::uint32_t count, StableStoragePreparation* out) noexcept {
        return playableMemberRecords.PrepareBacking(count, UnavailableRows(playableMemberRecords, PlayableMemberReusable),
            out, [this](std::uint32_t required) noexcept { return PrepareMemberOnsets(required); });
    }
    EnginePlayableMemberRecord* FindPlayableMember(EnginePlayableMemberToken token) noexcept {
        if (!token.Valid() || token.slot >= playableMemberRecords.size()) return nullptr;
        auto& record = playableMemberRecords[token.slot];
        return record.occupied && record.generation == token.generation ? &record : nullptr;
    }
    EnginePlayableMemberRecord* FindSourcePlayableMember(SourceTerminalToken token,
        const SourceTerminalRecord& source) noexcept;
    bool SetPlayableMemberSource(EnginePlayableMemberRecord& record, SourceTerminalToken source) noexcept;
    void SetPlayableMemberCompletion(EnginePlayableMemberRecord& record,
        VariableControlMemberCompletion value) noexcept {
        if (SetPlayableMemberSource(record, value.source)) record.completion = value;
    }
    EnginePlayableMemberRecord* FindPlayableMember(const EnginePlayableServiceRow& row,
        std::uint32_t offset) noexcept;
    EnginePlayableMemberRecord* FindPlayableMember(std::size_t physicalSlot) noexcept {
        if (physicalSlot >= PlayableMemberCount() || playableStorage.memberStride == 0) return nullptr;
        const auto partition = static_cast<std::uint32_t>(physicalSlot / playableStorage.memberStride);
        const auto owner = playablePartitions.CaptureOwner(partition);
        if (!owner.Valid() || owner.slot >= playableServices.size()) return nullptr;
        auto& row = playableServices[owner.slot];
        if (row.identity != owner || row.partition.slot != partition) return nullptr;
        return FindPlayableMember(row, static_cast<std::uint32_t>(physicalSlot % playableStorage.memberStride));
    }
    const EnginePlayableMemberRecord& ReadPlayableMember(std::size_t physicalSlot) const noexcept {
        const auto* record = const_cast<Engine*>(this)->FindPlayableMember(physicalSlot);
        static const EnginePlayableMemberRecord empty{};
        return record == nullptr ? empty : *record;
    }
    EnginePlayableMemberRecord& MutablePlayableMember(std::size_t physicalSlot) noexcept {
        auto* record = FindPlayableMember(physicalSlot);
        assert(record != nullptr);
        return *record;
    }
    template<class Rows, class Reusable>
    static std::uint32_t UnavailableRows(const Rows& rows, Reusable reusable) noexcept {
        return static_cast<std::uint32_t>(rows.size() - std::count_if(rows.begin(), rows.end(), reusable));
    }
    template<class T, class Reusable, class Prepare>
    static T* AcquireReusableRow(GrowingRowStorage<T>& rows, Reusable reusable, Prepare prepare) noexcept {
        const auto available = std::find_if(rows.begin(), rows.end(), reusable);
        const auto slot = static_cast<std::uint32_t>(available - rows.begin());
        // Other accepted work must keep its promised free rows, even when this
        // acquisition reuses a hole below the last occupied row.
        const auto needed = rows.HeldRows() != 0 && !rows.PreparedUseActive()
            ? UnavailableRows(rows, reusable) : slot;
        if (needed == UINT32_MAX || !rows.ConstructThrough(needed + 1u, prepare)) return nullptr;
        return rows.TryAt(slot);
    }
    EnginePlayableMemberToken AcquirePlayableMemberRecord() noexcept {
        auto* record = AcquireReusableRow(playableMemberRecords, PlayableMemberReusable,
            [this](std::uint32_t required) noexcept { return PrepareMemberOnsets(required); });
        if (record == nullptr) return {};
        record->occupied = true;
        ++record->generation;
        return {playableMemberRecords.IndexOf(record), record->generation};
    }
    static void RecyclePlayableMember(EnginePlayableMemberRecord& record) noexcept {
        if (record.primaryOwned || record.programOwners != 0) return;
        const auto generation = record.generation;
        record = {};
        record.generation = generation;
    }
    bool PreparePlayableMemberBinding(EnginePlayableServiceRow& row, std::uint32_t offset,
        EnginePlayableMemberToken token) noexcept;
    bool BindPlayableMember(EnginePlayableServiceRow& row, std::uint32_t offset,
        EnginePlayableMemberToken token) noexcept;
    EnginePlayableMemberRecord* AcquirePlayableMember(EnginePlayableServiceRow& row,
        std::uint32_t offset) noexcept;
    bool ReleasePlayableMember(EnginePlayableServiceRow& row, std::uint32_t offset) noexcept;

    EnginePlayableMemberRecord* FindQueueProgramMember(const EngineQueueProgramBank* bank,
        std::uint32_t index) noexcept {
        return bank != nullptr && bank->occupied && index < bank->members.size()
            ? FindPlayableMember(bank->members[index]) : nullptr;
    }
    EnginePlayableMemberRecord* FindQueueSuccessorMember(const EngineQueueFutureFilingLayout& future,
        std::uint32_t offset) noexcept {
        return offset < future.queueSuccessorPrograms.count
            ? FindQueueProgramMember(future.queueSuccessorProgramBank, future.queueSuccessorPrograms.first + offset)
            : nullptr;
    }
    EnginePlayableMemberRecord* FindQueueSuccessorMember(const EnginePlayableServiceRow& row,
        std::uint32_t offset) noexcept {
        return row.HasFeatureArrays() ? FindQueueSuccessorMember(row.QueueFiling(), offset) : nullptr;
    }
    bool RetainQueueProgramMember(EngineQueueProgramBank& bank, std::uint32_t index,
        EnginePlayableMemberToken token) noexcept;
    EnginePlayableMemberRecord* AcquireQueueProgramMember(EngineQueueProgramBank& bank,
        std::uint32_t index) noexcept;
    bool ReleaseQueueProgramMembers(EngineQueueProgramBank& bank) noexcept;

    bool PrepareMemberProgramDirectory(EnginePlayableServiceRow& row) noexcept {
        if (row.memberPrograms.size() == playableStorage.initialProgramStride) return true;
        if (memguard::IsAudioTagged() || memberProgramRecords.PreparedUseActive()) return false;
        try { row.memberPrograms.resize(playableStorage.initialProgramStride); }
        catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
        return true;
    }
    static bool MemberProgramReusable(const EngineMemberProgramRecord& record) noexcept {
        return !record.occupied && record.generation != UINT64_MAX;
    }
    bool PrepareMemberProgramBacking(std::uint32_t count,
        StableStoragePreparation* out) noexcept {
        return memberProgramRecords.PrepareBacking(count, UnavailableRows(memberProgramRecords, MemberProgramReusable), out);
    }
    EngineMemberProgramRecord* FindMemberProgram(const EnginePlayableServiceRow& row,
        std::uint32_t offset) noexcept;
    EngineMemberProgramRecord* AcquireMemberProgram(EnginePlayableServiceRow& row,
        const EnginePlayableMemberReference& reference) noexcept;
    EngineMemberProgramRecord* ResolveMemberProgram(const EnginePlayableMemberReference& reference) noexcept {
        EnginePlayableServiceRow* owner = nullptr;
        std::size_t physicalSlot = 0;
        if (!ResolvePlayableMember(reference, &owner, &physicalSlot)) return nullptr;
        auto* record = FindMemberProgram(*owner, reference.memberOffset);
        return record != nullptr && record->member.leaf == reference.leaf &&
            record->member.leafEpoch == reference.leafEpoch ? record : nullptr;
    }
    const EngineMemberProgramRecord* ResolveMemberProgram(const EnginePlayableMemberReference& reference) const noexcept {
        return const_cast<Engine*>(this)->ResolveMemberProgram(reference);
    }
    bool MemberProgramHasReaders(const EngineMemberProgramRecord& record) const noexcept {
        return !record.readFence.ReadCompleted(mixer.BlocksRendered()) ||
            timelinePool.HasProgramReference(record.schedule.runtimeProgram) ||
            immediateActionLane.HasProgramReference(record.schedule.runtimeProgram) ||
            timelinePlanner.HasProgramReference(record.schedule.runtimeProgram);
    }
    bool RecycleMemberProgram(EngineMemberProgramRecord& record) noexcept;
    void ServiceRetiredMemberPrograms() noexcept;
    bool RetiredMemberProgramsHoldService(const EnginePlayableServiceRow& row) noexcept;
    bool ReleaseMemberProgram(EnginePlayableServiceRow& row, std::uint32_t offset) noexcept {
        if (offset >= row.memberPrograms.size()) return false;
        if (!row.memberPrograms[offset].Valid()) return true;
        auto* record = FindMemberProgram(row, offset);
        if (record == nullptr || MemberProgramHasReaders(*record) || !RecycleMemberProgram(*record)) return false;
        row.memberPrograms[offset] = {};
        return true;
    }
    static bool PlayableServiceReusable(const EnginePlayableServiceRow& row) noexcept {
        return row.phase == EnginePlayableStartPhase::Free && !row.actionPrepared &&
            !row.partition.Valid() && !row.quarantined;
    }
    bool InitializePlayableServiceRows(std::uint32_t previous) noexcept {
        for (auto slot = previous; slot < playableServices.size(); ++slot) {
            auto& row = playableServices[slot];
            row.identity = {slot, 1};
            row.invocation = &playableStarts[slot];
            row.invocationGeneration = playableStarts[slot].generation;
        }
        return !playableServices.HasPreparedBacking() || PreparePlayableFeatureBacking();
    }
    bool PrepareVariableControlRetargetStorage() noexcept;
    VariableControlRetargetTreeScratch& VariableControlRetargetScratch() noexcept {
        assert(variableControlRetargetScratch != nullptr);
        return *variableControlRetargetScratch;
    }
    bool PrepareTimelineStartStorage(bool complete = true, std::uint32_t independentRoots = 1u) noexcept;
    bool PrepareOriginalSingleCurrentStorage(std::size_t count) noexcept {
        if (count > UINT32_MAX) return false;
        if (originalSingleCurrentHolders.size() >= count) return true;
        if (memguard::IsAudioTagged() || playableServices.PreparedUseActive()) return false;
        return originalSingleCurrentHolders.ConstructThrough(count);
    }
    bool PrepareOriginalSingleCurrentStorage() noexcept {
        return PrepareOriginalSingleCurrentStorage(playableInstances.ConstructedEntryCount());
    }
    bool PreparePlayableFeatureBacking() noexcept {
        if (!PrepareOriginalSingleCurrentStorage() || !PreparePlayablePublicationStorage() ||
            !PrepareTimelineStartStorage() || !PrepareVariableControlRetargetStorage()) return false;
        for (auto& row : playableServices) {
            if (row.HasFeatureArrays()) continue;
            if (playableServices.PreparedUseActive() || !row.PrepareFeatureArrays()) return false;
        }
        return true;
    }
    bool PrepareOriginalPlayableStorage(bool needsCompleteInstanceStorage = true,
        std::uint32_t independentRoots = 1u) noexcept {
        return playableInstances.PrepareStorageForAcquire(independentRoots) &&
            originalPlayableLifetimeHolders.ConstructThrough(playableInstances.ConstructedEntryCount());
    }
    bool PreparePlayablePublicationStorage(bool needsContainerState = true,
        std::uint32_t independentRoots = 1u) noexcept;
    VnResult PrepareNativeBindingGrowth(
        std::span<const std::pair<VnObjectId, std::uint32_t>> prospectiveBindings) noexcept;
    bool PrepareVoiceBindingResolutionStorage(std::uint64_t count) noexcept;
    bool PrepareVoiceBindingCatalogStorage() noexcept {
        if (!PrepareVoiceBindingResolutionStorage(bindings.AttachmentCapacity())) return false;
        if (voiceBindingCatalogScratch.capacity() >= bindings.AttachmentCapacity()) return true;
        if (memguard::IsAudioTagged()) return false;
        try { voiceBindingCatalogScratch.reserve(bindings.AttachmentCapacity()); }
        catch (...) { detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::BindingStorage); return false; }
        return true;
    }
    bool PrepareInitialFrontierStorage(std::uint32_t count, bool assembling = false) noexcept;
    bool PreparePlayableStateStorage(bool needsContainerState = true,
        std::uint32_t independentRoots = 1u, bool needsCurrentHolders = true) noexcept;
    bool PreparePlayableServiceDependencies(std::uint32_t required,
                                            bool requireQueueTiming = true) noexcept;
    EnginePlayableServiceRow* PrepareFreePlayableService(bool requireQueueTiming = true) noexcept;
    bool PreparePlayableServiceBacking(std::uint32_t count, StableStoragePreparation* out) noexcept;
    struct PlayableServiceWorkFamily {};
    using PlayableServiceWorkIdentity = RuntimeIndexIdentity<PlayableServiceWorkFamily>;
    RuntimeActivityIndex<PlayableServiceWorkFamily> playableServiceWork;
    RuntimeDueIndex<PlayableServiceWorkFamily, RuntimeFrameClock> scheduleAggregateDue;

    void ForgetScheduleAggregateDue(EnginePlayableServiceRow& row) noexcept {
        const auto identity = CapturePlayableServiceWorkIdentity(row.identity.slot);
        if (!scheduleAggregateDue.Prepared(identity)) return;
        if (scheduleAggregateDue.Contains(identity)) (void)scheduleAggregateDue.Erase(identity);
        (void)scheduleAggregateDue.ReleaseOwner(identity);
    }

    PlayableServiceWorkIdentity CapturePlayableServiceWorkIdentity(std::uint32_t slot) const noexcept {
        if (slot >= playableServices.size()) return {};
        const auto& row = playableServices[slot];
        return row.partition.Valid()
            ? PlayableServiceWorkIdentity{row.identity.generation, slot, 0}
            : PlayableServiceWorkIdentity{};
    }
    void SetPlayableServiceOccupied(EnginePlayableServiceRow& row, bool occupied) noexcept;
    EnginePlayableServiceRow* NextOccupiedPlayableService(std::uint32_t* cursor) noexcept {
        const auto identity = playableServiceWork.Next(RuntimeActivitySet::Active, cursor,
            [&](std::uint32_t slot) noexcept { return CapturePlayableServiceWorkIdentity(slot); });
        return identity.Valid() ? &playableServices[identity.slot] : nullptr;
    }
    void SetRootArmRetirementWatch(EnginePlayableServiceRow& row, bool enabled) noexcept {
        const auto id = CapturePlayableServiceWorkIdentity(row.identity.slot);
        if (!playableServiceWork.SetMembership(id, RuntimeActivitySet::Retiring, enabled,
                [&](PlayableServiceWorkIdentity current) noexcept {
                    return current == CapturePlayableServiceWorkIdentity(current.slot);
                }))
            RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    }
    void SetPlayableServiceNeedsWork(EnginePlayableServiceRow& row, bool pending) noexcept;
    EnginePlayableServiceRow* NextPlayableServiceWork(std::uint32_t* cursor) noexcept {
        const auto identity = playableServiceWork.Next(RuntimeActivitySet::Dirty, cursor,
            [&](std::uint32_t slot) noexcept { return CapturePlayableServiceWorkIdentity(slot); });
        return identity.Valid() ? &playableServices[identity.slot] : nullptr;
    }
    void SetPlayableServiceSourceExits(EnginePlayableServiceRow& row, bool present) noexcept;
    EnginePlayableServiceRow* NextPlayableServiceSourceExit(std::uint32_t* cursor) noexcept {
        const auto identity = playableServiceWork.Next(RuntimeActivitySet::NextBlock, cursor,
            [&](std::uint32_t slot) noexcept { return CapturePlayableServiceWorkIdentity(slot); });
        return identity.Valid() ? &playableServices[identity.slot] : nullptr;
    }
    void SetPlayableServiceCohortRoot(EnginePlayableServiceRow& row,
        ActionFiringHandle root) noexcept;
    struct PlayableCohortCursor {
        std::uint32_t nextSlot = 0;
        EnginePlayableServiceToken previous{};
    };
    EnginePlayableServiceRow* NextOccupiedPlayableCohortService(
        ActionFiringHandle root, PlayableCohortCursor* cursor) noexcept;
private:
    static constexpr std::size_t kPlayableCohortBucketCount = 256u;
    static std::size_t PlayableCohortBucket(ActionFiringHandle root) noexcept {
        return static_cast<std::uint32_t>(root) & (kPlayableCohortBucketCount - 1u);
    }
    struct PlayableCohortBucketLinks {
        std::uint32_t head = UINT32_MAX;
        std::uint32_t tail = UINT32_MAX;
    };
    std::array<PlayableCohortBucketLinks, kPlayableCohortBucketCount> playableCohortBuckets_{};
    void LinkPlayableServiceCohort(EnginePlayableServiceRow& row) noexcept;
    void UnlinkPlayableServiceCohort(EnginePlayableServiceRow& row) noexcept;
public:
    // Production Current borrowing remains closed while this seed is collecting.
    GrowingRowStorage<OriginalPlayableServiceLifetimeHolder> originalPlayableServiceLifetimeHolders;
    StableRowStorage<OriginalPendingVariableQueueNativeOrigin> pendingVariableQueueNativeOrigins;
    StableSlotStorage<OriginalPendingOrdinarySelectionHolder> pendingOrdinarySelections;
    StableSlotStorage<OriginalPendingVariableGroupHolder> preparedPendingVariableGroups;
    GrowingRowStorage<OriginalPendingVariableGroupHolder> acceptedPendingVariableGroups;
    bool pendingVariableGroupReplacementActive = false;
    bool deferRegisteredPendingVariableSelectionReplacementForTest = false;
    bool deferPendingImmediateEntriesForTest = false;
    GrowingRowStorage<OriginalPendingVariableLeafSource> pendingVariableLeafSources;
    std::uint32_t pendingVariableLeafSourceCount = 0;
    GrowingRowStorage<OriginalPendingVariableFutureSource> pendingVariableFutureSources;
    bool PreparePendingVariableQueueOriginBacking(std::uint32_t count,
        StableStoragePreparation* out) noexcept {
        auto occupied = pendingVariableQueueNativeOrigins.ConstructedCount();
        while (occupied != 0 && pendingVariableQueueNativeOrigins[occupied - 1u].Empty()) --occupied;
        return pendingVariableQueueNativeOrigins.PrepareBacking(
            std::min(count, pendingVariableQueueNativeOrigins.Capacity()), occupied, out);
    }
    GrowingRowStorage<OriginalPendingVariableFutureNode> pendingVariableFutureNodes;
    void (*pendingVariableGroupPlacementHookForTest)(Engine&, EngineActionPlayScratch&,
        EngineImmediateEntryAttempt&, const PrivateImmediateLanePlacementProof&,
        VariableReadCutReader, void*) noexcept = nullptr;
    void* pendingVariableGroupPlacementContextForTest = nullptr;
    void (*pendingVariableGroupPoliciesPreparedHookForTest)(Engine&, EngineActionPlayScratch&, void*) noexcept = nullptr;
    void (*pendingVariableGroupVoicesPreparedHookForTest)(Engine&, EngineActionPlayScratch&, void*) noexcept = nullptr;
    void* pendingVariableGroupVoicesPreparedContextForTest = nullptr;
    void* pendingVariableGroupPoliciesPreparedContextForTest = nullptr;
    std::uint64_t nextOriginalPendingVariableProducerMarker = 0;
    void (*originalPlayableServiceReservedHookForTest)(Engine&,
        const OriginalPlayableServiceLifetimeHolder&, void*) = nullptr;
    void* originalPlayableServiceReservedContextForTest = nullptr;
    EngineFrontierExpansionScratch frontierExpansion;

    EnginePlayableServiceRow* ResolvePlayableService(
        EnginePlayableServiceToken token, PlayableInstanceHandle owner,
        std::uint64_t epoch) noexcept;

    EnginePlayableServiceRow* ResolveSourceResourceOwner(
        const SourceTerminalResourceOwner& owner) noexcept {
        auto* row = ResolvePlayableService({owner.serviceSlot, owner.serviceGeneration},
            owner.instance, owner.epoch);
        if (row == nullptr || row->Invocation().slot != owner.invocationSlot ||
            row->invocationGeneration != owner.invocationGeneration) return nullptr;
        return row;
    }

    bool CapturePendingQueueSourceIdentity(const EnginePlayableServiceRow& member,
        const SourceTerminalRecord& source, EngineTimelineVoiceInstallIdentity* out) noexcept;

    EnginePlayableServiceRow* ResolvePlayableService(
        const EnginePlayableServiceReference& reference) noexcept {
        if (!reference.Valid()) return nullptr;
        auto* row = ResolvePlayableService(reference.token, reference.owner, reference.epoch);
        return row != nullptr && row->invocationGeneration == reference.invocationGeneration
            ? row : nullptr;
    }

    bool ResolvePlayableMember(const EnginePlayableMemberReference& reference,
                               EnginePlayableServiceRow** outOwner,
                               std::size_t* outSlot) noexcept;

    bool ResolvePlayableMemberSlot(std::size_t logicalSlot, std::size_t* physicalSlot) noexcept;

    bool ResolvePlayableMemberSlot(std::size_t logicalSlot, std::size_t* physicalSlot) const noexcept {
        return const_cast<Engine*>(this)->ResolvePlayableMemberSlot(logicalSlot, physicalSlot);
    }

    EnginePlayableMemberRecord* FindLogicalPlayableMember(std::size_t logicalSlot) noexcept {
        std::size_t physicalSlot = 0;
        return ResolvePlayableMemberSlot(logicalSlot, &physicalSlot) ? FindPlayableMember(physicalSlot) : nullptr;
    }

    const EnginePlayableMemberRecord& ReadLogicalPlayableMember(std::size_t logicalSlot) const noexcept {
        const auto* record = const_cast<Engine*>(this)->FindLogicalPlayableMember(logicalSlot);
        static const EnginePlayableMemberRecord empty{};
        return record == nullptr ? empty : *record;
    }

    EnginePlayableMemberRecord& MutableLogicalPlayableMember(std::size_t logicalSlot) noexcept {
        auto* record = FindLogicalPlayableMember(logicalSlot);
        assert(record != nullptr);
        if (record == nullptr) std::terminate();
        return *record;
    }

    const CapturedTimelineVoiceInstall* ResolvePlayableServiceVoice(
        const EnginePlayableServiceRow& row, std::uint32_t index = 0) const noexcept;

    template <std::size_t Capacity>
    bool ResolvePlayableMemberSlots(std::size_t logicalBase, std::size_t count,
                                   std::array<std::size_t, Capacity>& physicalSlots) noexcept {
        if (count > Capacity || logicalBase > PlayableMemberCount() ||
            count > PlayableMemberCount() - logicalBase) return false;
        for (std::size_t index = 0; index < count; ++index) {
            if (!ResolvePlayableMemberSlot(logicalBase + index, &physicalSlots[index])) return false;
        }
        return true;
    }

    bool CapturePlayableMemberReference(EnginePlayableServiceRow& service,
                                       std::size_t logicalSlot,
                                       EnginePlayableMemberReference* output) noexcept;
    StableRowStorage<SchedulePageGroupView> timelineGroupCaptureScratch;
    ScheduledTransactionPool::PendingEventStorageRegistration timelineGroupCapturePreparation;
    std::uint32_t preparedPageGroupCaptures = 0;
    std::uint32_t preparedLaneGroupCaptures = 0;
    bool PrepareTimelineGroupCaptureStorage(std::uint64_t pageGroups, std::uint64_t laneGroups) noexcept;
    std::vector<TimelineTransactionProgramRef> publishedFrontierProgramRefsScratch;
    std::vector<ScheduledEventInput> initialFrontierEvents;
    std::vector<TransactionRequest> initialFrontierRequests;
    bool initialFrontierWorkspaceOccupied = false;
    // Serial producer leaves delegate before acquiring this exclusive scratch.
    EngineTimelineStartScratch timelineStartScratch{};
    GrowingRowStorage<EngineOrdinaryRetiringSource> ordinaryRetiringSources;
    std::uint32_t ordinaryRetiringSourceCount = 0;
    GrowingRowStorage<EngineOrdinaryRetiringLeaf> ordinaryRetiringLeaves;
    struct MemberOnsetFamily {};
    using MemberOnsetIdentity = RuntimeIndexIdentity<MemberOnsetFamily>;
    RuntimeActivityIndex<MemberOnsetFamily> memberOnsets;

    EnginePlayableMemberRecord* FindPlayableMemberOnset(std::uint32_t recordSlot) noexcept;
    static MemberOnsetIdentity PlayableMemberOnsetIdentity(std::uint32_t recordSlot,
        const EnginePlayableMemberRecord& record) noexcept {
        const auto& member = record.completion;
        return member.leafInstance != 0 && member.leafEpoch != 0
            ? MemberOnsetIdentity{record.generation, recordSlot, member.source.generation}
            : MemberOnsetIdentity{};
    }
    MemberOnsetIdentity PlayableMemberOnsetIdentity(std::uint32_t recordSlot) noexcept {
        const auto* record = FindPlayableMemberOnset(recordSlot);
        return record != nullptr ? PlayableMemberOnsetIdentity(recordSlot, *record) : MemberOnsetIdentity{};
    }
    void RefreshPlayableMemberOnset(std::size_t slot) noexcept;
    void RemovePlayableMemberOnset(std::size_t slot) noexcept;
    void SetPlayableMemberCompletion(std::size_t slot, VariableControlMemberCompletion value) noexcept;
    StableRowStorage<EngineControlProgramRecord> variableControlRetargetPrograms;
    bool VariableControlRetargetProgramHasReaders(const EngineControlProgramRecord& record) const noexcept {
        const auto program = record.schedule.runtimeProgram;
        return record.reserved || timelinePool.HasProgramReference(program) || timelinePlanner.HasProgramReference(program);
    }
    bool VariableControlRetargetProgramsHaveReaders(EnginePlayableServiceToken service) const noexcept {
        for (const auto& record : variableControlRetargetPrograms)
            if (record.service == service && VariableControlRetargetProgramHasReaders(record)) return true;
        return false;
    }
    EngineControlProgramRecord* AcquireVariableControlRetargetProgram(EnginePlayableServiceToken service) noexcept;
    std::vector<SelectionChildV1> queueSelectionChildScratch;
    std::vector<std::uint32_t> queueRemainingScratch;
    std::vector<std::uint32_t> queuePermutationScratch;
    std::vector<EffectiveQueueState> queueProjectionScratch;
    std::uint32_t queueProjectionCount = 0;
    bool queueProjectionInUse = false;
    SelectionMemoryTableV1 selectionMemory;
    ResolvedPlayablePropertyCutStorageV1 playablePropertyCutScratch;
    // Public binding system: definition registry + attachment pool.
    // Declared after params — the
    // instance layer lives there and evaluates through views into this
    // table's fixed storage. Logic thread only; the audio thread never
    // learns bindings exist.
    BindingTable bindings;
    std::vector<PackVoiceBinding> voiceBindingCatalogScratch;
    std::vector<const PackVoiceBinding*> voiceBindingResolutionScratch;
    std::vector<PendingStartRecord::PinnedBinding> voiceBindingAdmissionScratch;
    std::vector<ParamSystem::PreparedBindingToken> voiceBindingPreparationScratch;
    // Bus-scope combine storage (section 8), LIVE from M6 S5 on: pack
    // apply writes the authored slot, BUS attachments evaluate into the
    // Variable slot each update, the tick's bus flush publishes changed
    // reductions through kOpcodeSetBusVolume inside the section-10
    // transaction, and Vn_SetBusVolume retargets the API-direct slot
    // (publishing the reduced value in the same call — with no other
    // slots that reduction IS the caller's value, so the no-binding path
    // stays bit-identical to M5). Logic thread only.
    BusTargetStore busTargets;
    // Effect-parameter binding resolution store (VN_TARGET_SCOPE_*_EFFECT_PARAM):
    // per installed (object, fx slot, parameter) base tracking and per-domain
    // combine, keyed by the packed locator. Seeded from the values an effect
    // install applies, retargeted by a direct Vn_Set*EffectParam, folded from
    // binding contributions each update, and cleared on clear / voice-end. A
    // parameter with no binding never enters the emit path, so the direct-set
    // behavior stays byte-identical. Logic thread only.
    EffectParamTargetStore effectParamTargets;
    // Probe detector rows and ballistics: the single owner of the meter
    // ring drain protocol. Probe binding rows live in the shared
    // BindingTable pools; meterProbes is the stateless orchestration
    // over both owners.
    MeterSystem meterDetectors;
    MeterProbeSystem meterProbes;
    // Meter block ring (section 11.2): the declared audio->logic peak
    // transport. Declared before mixer (the mixer holds a reference and
    // appends one record per rendered block while armed).
    MeterBlockRing meterRing;
    Spatializer spatial;
    // Update reclaim scratch. Collect can insert one published binding
    // (64), one pending, one park and one mutually exclusive ledger voice
    // per Logical voice. Each published retain slot then adds at most one
    // lease-named key. The ring is plans * 64, not one map per lease.
    std::vector<Spatializer::RetainedProfileKey> retainedProfileKeyScratch;
    // Logic-side emitter objects: shared position/orientation and per-emitter
    // local Variable overrides. Attached voices follow an emitter's pose and
    // resolve Variable reads at emitter scope; the audio thread never sees it.
    EmitterTable emitters;
    HARKEN_MONITOR_FIELD MonitorEmitterRegistry monitorEmitters;
    ActionFiringTable actionFirings;
    ActionSeekTable actionSeeks;
    StreamSeekHandoffTable streamSeekHandoffs;
    // Logic-side owner of timeline resync per voice slot: the stream facts a
    // replacement ring needs and the one request outstanding for the voice.
    struct StreamResyncRow {
        VnVoiceHandle handle = 0;
        std::uint32_t fileIndex = 0;
        std::uint32_t sampleRate = 0;
        std::uint32_t prebufferFrames = 0;
        std::uint64_t contentRevision = 0;
        std::uint64_t frameCount = 0;
        std::uint64_t servedSerial = 0;
        std::uint64_t scheduledFrame = UINT64_MAX;
        std::uint64_t ticket = 0;
        std::uint64_t token = 0;
    };
    StableRowStorage<StreamResyncRow> streamResyncs;
    std::uint32_t streamResyncScanEnd = 0;
    std::uint64_t streamResyncTickets = 0;
    struct DeferredStopTarget {
        ActionFiringHandle root = 0;
        ActionDeferredRecordToken token{};
    };
    GrowingRowStorage<DeferredStopTarget> deferredStopScratch;
    ActionDeferredRecordTable actionDeferredRecords;
    ActionDeferredPairState lastDeferredPairFault{};
    VnResult lastDeferredPairFaultLeaseResult = VN_OK;
    bool hasDeferredPairFault = false;
    ActionCooldownTable actionCooldowns;
    // The engine's single deterministic PRNG stream. Container weighted draws
    // and Action probability/jitter draws consume it in execution order; a
    // failed container resolution restores its state so it advances only on a
    // successful pick. Seeded from config.randomSeed (0 selects the documented
    // default constant).
    SplitMix64 rng;
    CommandQueue commands;
    void AcceptSourceCommandPublications() noexcept {
        if (!runtimeRecreateRequired) commands.AcceptSourcePublications();
    }
    OriginalSourceSubmissionRegistry originalSourceSubmissions;
    // Fixed actual Arm factory slots; every Source/Body receiver outlives them.
    SparseRowStorage<OriginalSinglePreparationHolder, StableSlotStorage<OriginalSinglePreparationHolder>> originalSinglePreparationHolders;
    SparseRowStorage<OriginalQueueSourcePreparationHolder, StableSlotStorage<OriginalQueueSourcePreparationHolder>> originalQueueSourcePreparationHolders;
    bool originalSingleSourcePreparationSeen = false;
    bool originalQueueSourcePreparationSeen = false;
    std::uint32_t originalSourceBackingPrefix = 0;
    void (*originalQueueSourcePreparationHookForTest)(Engine&, const OriginalQueueSourcePreparationHolder&, void*) = nullptr;
    void* originalQueueSourcePreparationContextForTest = nullptr;
    void (*originalCompositeLedgerPreparationHookForTest)(Engine&, const OriginalQueueSourcePreparationHolder&, void*) = nullptr;
    void* originalCompositeLedgerPreparationContextForTest = nullptr;
    bool forceTimelineInheritedStopPreparationRefusalForTest = false;
    // Each late native fence keeps its own table slot, independent of Arm reuse.
    // Native Decision lifetime outputs cover actual Queue Current and Future
    // reservations. Completion-kind and ordinary Single equality stay strict.
    GrowingRowStorage<OriginalDecisionLifetimePin> originalSingleDecisionBaselines;
    void (*originalQueueDecisionPreparationHookForTest)(Engine&, const PreparedDecisionReservation&,
        const OriginalDecisionLifetimePin&, void*) = nullptr;
    void* originalQueueDecisionPreparationContextForTest = nullptr;
    GrowingRowStorage<OccurrenceStatePool::OriginalSingleCompletionOwnerPin> originalSingleOccurrenceBaselines;
    GrowingRowStorage<OccurrenceStatePool::PreparedSingleCompletionCommitProof> originalSingleOccurrenceCommitProofs;
    // Must outlive the proof, whose cancellation releases all prepared seeds.
    std::vector<EffectParamTargetStore::PreparedSeedToken> preparedVoiceEffectSeeds;
    CommandQueue::PreparedBatchProof preparedVoiceCommandBatchProof;
    // Each producer fills its own records before publication. These ranges can be live together.
    std::unique_ptr<CommandRecord[]> commandScratchStorage;
    std::span<CommandRecord> actionPlayCommandScratch;
    std::span<CommandRecord> actionSeekCommandScratch;
    std::vector<EngineActionSeekPreparation> actionSeekPreparationScratch;
    std::span<CommandRecord> playLedBatchScratch;
    // Transactional property publication: one tick's resolved property
    // changes cross to the audio thread
    // whole or not at all, and a deferred batch reserves its admission
    // against every other command producer until it lands. Batch capacity
    // is the command queue's (rounded) capacity: HasRoom(N) can never
    // admit a batch larger than the queue, and the section-10.4 capacity
    // contract refuses wirings whose worst-case tick exceeds it, so no
    // legal publication can outgrow this buffer. Declared after commands
    // (construction reads the rounded capacity). The deferral counter
    // lives inside as DeferredCount(): engine-internal until the
    // section-12 snapshot append (paramPublicationDeferredCount) surfaces
    // it. Logic thread only.
    PropertyPublisher propertyPublisher;
    StableRowStorage<std::uint32_t> spatialPropertyGroupIndices;
    StableRowStorage<std::uint8_t> toneSectionCommandsPublished;
    CommandQueue::BatchReservation timelineBatchReservation{};
    StableRowStorage<std::uint32_t> toneSectionPublishedRampMs;
    // Alternates scope priority when one fixed batch cannot serve both.
    bool propertyBusFirst = false;
    NotificationQueue notifications;
    // Logic-thread authority for Render admission and exact victim-generation
    // claims. It has no audio-thread or render-context contact surface.
    VoiceManager voiceManager;
    // Logic-originated notifications (parking/return/virtual completions),
    // delivered after the translated audio-origin notifications each Vn_Update
    // so the caller observes one merged, deterministically ordered stream. Sized to
    // the ledger capacity; drop-oldest with a counter, mirroring the audio
    // notification queue. No feature emits into it in this engine version.
    NotificationQueue logicNotifications;
    LogRing logRing; // declared before mixer: the mixer holds a reference
    // Logic-originated log records (container resolution outcomes), kept
    // separate from the audio-produced logRing so the audio thread stays the
    // sole producer of that ring. Produced and drained on the externally
    // synchronized logic thread (raw voice start/Vn_Update), then formatted through the
    // same FormatLogRecord path and delivered after the audio records.
    LogRing logicLogRing;
    // Per-slot source-cursor mirror: the audio thread publishes each rendering
    // voice's source read cursor here every block so the logic thread has a
    // coherent timeline for audibility parking. Declared before mixer (the
    // mixer holds a reference and publishes into it). One row per configured
    // voice slot.
    SourceCursorMirror sourceCursors;
    // Same native capacity; receiver outlives all own factory output holders.
    GrowingRowStorage<EngineOriginalCompositeCompletionPreparation> originalCompositeCompletionPreparations;
    void (*originalCompositePreparationHookForTest)(Engine&, const EngineOriginalCompositeCompletionPreparation&, void*) = nullptr;
    void* originalCompositePreparationContextForTest = nullptr;
    void (*originalCompositeLeafPreparationHookForTest)(Engine&, const EngineOriginalCompositeCompletionPreparation&, void*) = nullptr;
    void* originalCompositeLeafPreparationContextForTest = nullptr;
    // Prepared before the corresponding occurrence row becomes visible.
    GrowingRowStorage<EngineOriginalOccurrencePreparation> originalOccurrencePreparations;
    void (*originalOccurrencePreparationHookForTest)(Engine&, const EngineOriginalOccurrencePreparation&, void*) = nullptr;
    void* originalOccurrencePreparationContextForTest = nullptr;
    DeferredIntentPool timelineDeferred;
    ProgramGenerationRegistry timelinePrograms;
    std::array<std::unique_ptr<EngineTimelineProgramSet>, 2>
        timelineProgramSets;
    TimelinePlanner timelinePlanner;
    VoiceTimelineSink timelineSink;
    TimelineExecutor timelineExecutor;
    MixerLoop mixer;
    NullBackend nullBackend;
    HostBackend hostBackend;
    std::unique_ptr<TimelineServiceCoordinator> timelineService;
    // Logic-thread lifecycle state. The Engine and all render/content state
    // remain intact while the real device is absent and can be rebuilt.
    bool suspended = false;
    // Declared last on purpose: destruction runs in reverse order, so the
    // device callback stops before any render state it drives is torn
    // down. Idle in null mode; Vn_Init starts it for VN_DEVICE_REAL.
    GameOutputResources localOutput;
    DeviceBackend& device;
    GameOutputStartup& gameOutputStartup;

    // Resolved parameter commits consumed as non-finite at the wire
    // boundary (poisoned math never retries). Logic thread only.
    std::uint64_t paramDropCount = 0;

    // Gather commits refused by a full publication batch buffer: one
    // tick's dirty set exceeded the command queue's capacity (reachable
    // through spatializer-owned contributions, which sit outside the
    // binding-instance bound). Publication degrades to capacity-sized
    // chunks across ticks and converges; this counts the refused stages.
    // Logic thread only.
    std::uint64_t paramBatchOverflowCount = 0;

    // Voices ended by steal policy. Counted when the steal commits the victim
    // to stopping, so it stays exact even if the advisory STOLEN notification is
    // dropped. Logic thread only.
    std::uint64_t voiceStolenCount = 0;
    std::uint64_t nextStreamParkRequestSequence = 1;
    bool currentWorldReplacementAdmissionClosed = false;
    bool runtimeTransportResetActive = false;
    std::uint64_t runtimeTransportResetFrame = 0;
    // Logic-thread state, independent of the lossy advisory queues.
    VnRuntimeFaultInfoV1 runtimeFault{};
    bool runtimeFaultNotificationDelivered = false;
    bool runtimeFaultLogDelivered = false;
    bool runtimeRecreateRequired = false;

    void RequireRecreation(VnRuntimeFaultCategory category,
        std::source_location location = std::source_location::current()) noexcept {
        runtimeRecreateRequired = true;
        if (runtimeFault.category == VN_RUNTIME_FAULT_NONE) {
            runtimeFault.structSize = sizeof(runtimeFault);
            runtimeFault.category = category;
            runtimeFault.line = location.line();
            runtimeFault.file = location.file_name();
            runtimeFault.function = location.function_name();
        } else if (runtimeFault.repeatCount != UINT64_MAX) {
            ++runtimeFault.repeatCount;
        }
    }
    bool forceActionPlayCommitFailureForTest = false;
    bool forceImmediateLaneReservationFailureForTest = false;
    std::uint32_t forceImmediateLaneBindLeafFailureForTest = UINT32_MAX;
    std::uint32_t forceImmediateQueueArmPublishFailureAtForTest = UINT32_MAX;
    std::uint32_t forceImmediateQueuePostC0PublishFailureForTest = 0;
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
    std::uint32_t forcePrivateVcRootPublicationFailureAtForTest = UINT32_MAX;
    bool forcePrivateVcRootSideInvalidationRetryForTest = false;
#endif
    void (*immediateQueuePostC0PublishHookForTest)(
        Engine&, EngineImmediateEntryAttempt&, void*) = nullptr;
    void* immediateQueuePostC0PublishContextForTest = nullptr;
    std::uint32_t forceImmediateLaneFutureEventFaultForTest = 0;
    std::uint32_t forceInitialQueuePrivateRootReaderYieldAfterForTest = UINT32_MAX;
    std::uint64_t forceInitialQueuePrivateRootReaderYieldSequenceForTest = 0;
    std::uint32_t forceInitialQueuePrivateStopPushFailureAtForTest = UINT32_MAX;
    std::uint64_t forceInitialQueuePrivateStopRetrySequenceForTest = 0;
    void (*initialQueuePartialPublishAbortHookForTest)(
        Engine&, EngineImmediateEntryAttempt&, void*) = nullptr;
    void* initialQueuePartialPublishAbortContextForTest = nullptr;
    void (*immediateLaneReservedHookForTest)(Engine&, void*) = nullptr;
    void* immediateLaneReservedContextForTest = nullptr;
    bool forceActionPlayPostTransferCommitFailureForTest = false;
    bool forceOrdinaryStartPostRemoveVerificationFailureForTest = false;
    bool holdOrdinaryDeferredPageCancellationForTest = false;
    bool forceRetainedPagePublicationPressureForTest = false;
    std::uint32_t forceInitialQueueEntryTransferFailureAfterForTest = 0;
    bool forceActionTimelineVoiceOwnerCommitFailureForTest = false;
    bool forceActionTimelineVoiceOwnerRollbackFailureForTest = false;
    void (*timelineVoicePreparedHookForTest)(Engine&, const EnginePreparedTimelineVoiceStart&, void*) = nullptr;
    void (*servicePartitionProvedHookForTest)(Engine&, EngineActionPlayScratch&, void*) = nullptr;
    void* servicePartitionProvedContextForTest = nullptr;
    void (*privateInitialVcLaneTransferHookForTest)(Engine&, EngineActionPlayScratch&,
        std::uint32_t, void*) = nullptr;
    void* privateInitialVcLaneTransferContextForTest = nullptr;
    void (*privateInitialVcPageTransferHookForTest)(Engine&, EngineActionPlayScratch&,
        std::uint32_t, void*) = nullptr;
    void* privateInitialVcPageTransferContextForTest = nullptr;
    void (*privateInitialVcPageBatchHookForTest)(Engine&, EngineActionPlayScratch&,
        std::uint32_t, void*) = nullptr;
    void* privateInitialVcPageBatchContextForTest = nullptr;
    void* timelineVoicePreparedContextForTest = nullptr;
    bool forceTimelineVoiceCommitRollbackForTest = false;
    bool forceTimelineVoiceCommitRollbackUnbindFailureForTest = false;
    bool forceActionFinalOwnerCommitFailureForTest = false;
    bool forceActionVariableControlBeforeMemberFailureForTest = false;
    bool forceActionVariableControlPostLeaseTransferFailureForTest = false;
    bool forceDeferredFrontierPostHelperFailureForTest = false;
    bool forceDeferredFrontierChildPublishFailureForTest = false;
    bool forcePublishedDeferredEntryPostcheckFailureOnceForTest = false;
    EnginePlayableServiceToken deferredFrontierRejectedChildForTest{};
    void (*publishedDeferredSettlementHookForTest)(
        Engine&, std::uint32_t, bool, std::uint32_t, std::uint32_t,
        void*) = nullptr;
    void* publishedDeferredSettlementContextForTest = nullptr;
    bool forceActionVariableControlDeferredCleanupPendingOnceForTest = false;
    bool forceActionVariableControlDeferredRetryResetFailureOnceForTest = false;
    std::uint32_t actionFinalOwnerCommitFailureSkipForTest = 0;
    std::uint32_t actionTimelineVoiceOwnerRollbackAttemptsForTest = 0;
    std::uint32_t actionQueueInstanceOwnerCancelAttemptsForTest = 0;
    bool forceDirectPlayablePostFailureForTest = false;
    bool forcePreparedScheduleAllocationFailureForTest = false;
    std::int32_t nativeBackingAllocationFailureCountdownForTest = -1;
    std::uint64_t nativeBackingAllocationCountForTest = 0;
    bool forceContainerLoopPostFailureForTest = false;
    bool forceMissedMusicStartForTest = false;
    void (*queueArrivalCancelObservationHookForTest)(Engine&, TimelineArmToken) = nullptr;
    void (*armGroupTombstoneObservationHookForTest)(
        Engine&, DecisionToken, ArmGroupToken, TimelineArmToken,
        std::uint16_t, std::uint64_t, void*) = nullptr;
    void* armGroupTombstoneObservationContextForTest = nullptr;
    void (*queueContinuationFinalOnsetHookForTest)(Engine&, PlayableInstanceHandle) = nullptr;
    bool (*queueNaturalEndRetirementHookForTest)(Engine&, EnginePlayableServiceRow&) = nullptr;
    void (*cancellationPrescanHookForTest)(Engine&, void*) = nullptr;
    void* cancellationPrescanContextForTest = nullptr;
    void (*actionAdmissionRecheckHookForTest)(Engine&, void*) = nullptr;
    void* actionAdmissionRecheckContextForTest = nullptr;
    void (*selectionInputHookForTest)(Engine&, const SelectionPlayRequestV1&, void*) = nullptr;
    void (*playableRetirementHookForTest)(const EnginePlayableServiceRow&, PlayableInstanceHandle,
        PlayableTerminalKind, void*) = nullptr;
    void* playableRetirementContextForTest = nullptr;
    void (*queueInputHookForTest)(const ContainerProgramViewV3&, const RandomQueueSeedContext&,
                                  const EffectiveQueueState&, void*) = nullptr;
    void* selectionInputContextForTest = nullptr;
    TimelinePhysicalAdmissionFault timelinePhysicalAdmissionFault =
        TimelinePhysicalAdmissionFault::None;

    // Instance binds that failed at a voice-birth site (onset, immediate
    // start, or parked return) AFTER acceptance reserved their capacity
    // and slots. Structurally unreachable — acceptance refuses everything
    // the bind could refuse — so a nonzero count marks a bookkeeping bug;
    // each hit also logs the instance-pool exhaustion record. Logic
    // thread only.
    std::uint64_t bindingInstanceOnsetFailCount = 0;

    // Instance-pool refusals (the snapshot's bindingInstanceRefusedCount):
    // incremented exactly where the instance-pool exhaustion record is
    // logged — the per-voice apply verb's ceiling/table refusals, a play
    // refused at acceptance for an over-ceiling matched attachment set,
    // and the defensive onset-bind failure above — so counter and log
    // records stay 1:1. Logic thread only.
    std::uint64_t bindingInstanceRefusedCount = 0;

    // Attribution capture truncations (section 12): capture calls whose
    // caller buffer was smaller than the row set. Each also logs
    // kLogCodeCaptureTruncated; requiredCount reported the full need, so
    // the call itself still succeeded. Logic thread only.
    std::uint64_t captureTruncationCount = 0;

    // Stream slots promised to steal-deferred stream starts that have not yet
    // claimed one. A pending stream voice holds no physical stream slot, so
    // without a logic-side reservation two steals could both observe the same
    // free slot and overbook it — the first pending start would take it and the
    // second would spin unbounded. Both the steal preflight and the normal
    // stream-admission path treat a stream slot as available only when the free
    // count exceeds this reservation, so promised capacity is never handed out
    // twice. Incremented when a stream steal is admitted, decremented when the
    // deferred start claims a slot or the pending start is cancelled. Logic
    // thread only.
    std::uint32_t pendingStreamReservations = 0;

    // Emitter creations refused because every emitter slot was live. Surfaces
    // in the snapshot as noEmitterCount. Logic thread only.
    std::uint64_t noEmitterCount = 0;

    // Per-render-slot origin playable id (0 = none): the id the play named
    // as a registered Sound. Written at play, reset on slot reuse. Logic
    // thread only.
    StableRowStorage<VnSoundId> voiceOriginPlayable;

    // Per-render-slot Play facts retained for audibility parking (see
    // VoicePlayFacts), written at play. The output target is seeded for every
    // live voice, including timeline voices without parking facts. Logic thread only.
    StableRowStorage<VoicePlayFacts> voicePlayFacts;
    StableRowStorage<EnginePlaybackPathStorage> playbackPaths;

    // Audibility-parking state (all logic thread only). Each per-ledger-slot
    // record owns its replay state and virtual clock, so voices parked in
    // different updates do not share an entry-time assumption. Counters surface
    // in the snapshot; parkedVoiceCount is the live ledger.ParkedCount().
    StableSlotStorage<ParkRecord> parkRecords;
    // Bounded scratch for one logic-side audibility pass; cursors are captured
    // anew and parked identities are rebuilt on every pass.
    StableRowStorage<SourceCursorMirror::ParkingRow> audibilityCursorRows;
    struct DynamicCandidate {
        VnVoiceHandle source;
        std::uint64_t order;
        double score;
        VoicePool::DynamicState state;
        bool eligible;
        bool reserved;
        bool preparing;
        std::uint32_t windowFrames = 0;
        bool selected = false;
    };
    std::vector<DynamicCandidate> dynamicCandidates;
    std::uint64_t dynamicPreparationBlock = UINT64_MAX;
    std::uint32_t dynamicPreparations = 0;
    std::uint32_t initialResidentPreparations = 0;
    std::vector<std::uint32_t> audibilityParkedSlots;
    std::vector<VnVoiceHandle> audibilityParkedHandles;
    // Include staged handoffs before the next update observes them. A
    // detached direct voice may still be physically fading in its old seat.
    bool HasVirtualCapacity(VnVoiceHandle provisional = 0) const noexcept {
        return config.audibilityParkEnabled && ledger.DetachedParkedCount() +
            voices.ReservedVirtualCount(provisional) < config.voiceCapacity.Virtual();
    }
    std::uint64_t parkedHighWater = 0;
    std::uint64_t voiceParkedCount = 0;    // cumulative park transitions
    std::uint64_t voiceReturnedCount = 0;  // cumulative return transitions
    std::uint64_t returnRefusedCount = 0;  // returns refused by capacity/steal
    std::uint64_t parkDeferredCount = 0;   // parks deferred by a stale cursor

    // Logic-side audio frame clock refreshed from the published snapshot.
    std::uint64_t serviceFrameClock = 0;
    // The public snapshot retains the legacy meter counters at zero; private
    // MeterProbe observability lives on MeterProbeSystem.
    // Probe slots stay generation-pinned while neutral publication, command
    // settlement, and the authored ramp's audio fence are outstanding.
    std::uint64_t meterProbeWithdrawalCount = 0;

    // Hot-reload observability (logic thread only). Counts are cumulative;
    // the live pinned-generation total is derived at capture time from the
    // three generation owners (PCM registry, pack table, stream manager),
    // while the high water is maintained at each successful replace — the
    // only moment the total can rise.
    std::uint64_t hotReloadCount = 0;
    std::uint64_t hotReloadRefusedCount = 0;
    std::uint64_t pinnedGenerationHighWater = 0;

    // Per-ledger-slot staging for steal-deferred starts (see
    // PendingStartRecord). Logic thread only.
    StableSlotStorage<PendingStartRecord> pendingStarts;

    // Session-trace state (all logic thread only; the audio thread has no
    // structural connection to any of it). `trace` is the live recorder or
    // null. A pre-start stateful call is accepted as origin only while every
    // such call belongs to the current-world/private-probe image; all other
    // mutation closes the gate. traceFailedSticky is the snapshot flag set by
    // a mid-session write failure
    // and cleared by the next accepted Vn_TraceStart. traceOrigin keeps the
    // caller vocabulary and the resolved device format as semantic values;
    // process-local callback pointers are nulled before it is stored.
    TraceRecorderOwner trace;
    void CompleteVariableOperation() noexcept;
    void* variableOutcomeSinkContext = nullptr;
    void (*variableOutcomeSink)(void*, const VariableOutcomeRecord&) noexcept = nullptr;
    std::uint32_t variableOperationDepth = 0;
    std::uint64_t traceSessionEpoch = 0;
    bool statefulCallSeen = false;
    bool traceOriginWorldProbeOnly = true;
    bool traceFailedSticky = false;
    RuntimeProjectGenerationTokenV1 lastPairedProjectGenerationToken{};
    std::uint64_t lastPairedPublishedBusFingerprint = 0;
    std::uint64_t lastPairedCompileTargetProfileFingerprint = 0;
    std::uint32_t lastPairedPublicationVintage = 0;
    BusAdmissionVerdict lastPreviewBusAdmission = BusAdmissionVerdict::NotAuthored;
    // A user callback exception poisons the session; the host must call
    // Vn_Term explicitly before any further stateful operation.
    bool callbackFatalSticky = false;
    // Logic thread only. The fatal state refuses every entry except Vn_Term,
    // so host render admission ends here too; Revoke waits for a pull that is
    // already inside the mixer.
    void MarkCallbackFatal() noexcept {
        callbackFatalSticky = true;
        hostBackend.Revoke();
    }
    std::uint32_t callbackDispatchDepth = 0;
    TraceSessionOrigin traceOrigin{};

    // Vn_Update self-measurement (logic thread only): whole-call CPU in
    // microseconds for the last pump and the peak since init, merged into
    // snapshots at capture time. cpuTicksPerSecond is the cached QPC rate
    // the conversions divide by.
    std::uint32_t updateCpuLastUs = 0;
    std::uint32_t updateCpuPeakUs = 0;
    std::uint64_t cpuTicksPerSecond = 0;

    // The last coherent audio-published payload: Vn_CaptureSnapshot falls
    // back to it when every bounded capture attempt collides with the
    // writer. Logic thread only.
    SnapshotPayload lastSnapshotPayload;

    // Logic-side mirror of the effect type installed in each voice slot,
    // indexed [voice slot index][chain slot]. Reset for a slot at raw voice start,
    // written at Vn_SetVoiceEffect / cleared at Vn_ClearVoiceEffect, and read
    // at Vn_SetVoiceEffectParam so the value range is validated against the
    // installed type. A stale voice handle is gated by generation before this
    // is consulted, and reuse resets the entry, so no generational field is
    // needed here. Logic thread only.
    StableRowStorage<std::array<std::uint32_t, kMaxFxSlotsPerVoice>>
        effectSlotTypes;
    StableRowStorage<std::array<EffectInstanceRef, kMaxFxSlotsPerVoice>>
        voiceEffectInstanceRefs;

    // One voice slot's committed effect parameters and bypass. The installed
    // type lives in effectSlotTypes; the values here complete the picture so
    // audibility parking can reconstruct a voice's effect chain on return.
    struct VoiceEffectSlotConfig {
        bool bypass = false;
        std::array<float, kMaxEffectParamCount> params{};
    };
    // Logic-side mirror of each voice slot's effect parameters/bypass, indexed
    // [voice slot index][chain slot]. Reset for a slot at each start, written at
    // Vn_SetVoiceEffect / Vn_SetVoiceEffectParam / Vn_SetVoiceEffectBypass, and
    // captured at park. Logic thread only.
    StableRowStorage<std::array<VoiceEffectSlotConfig, kMaxFxSlotsPerVoice>>
        effectSlotConfig;

    // Logic-side mirror of each render slot's voice sends, indexed [voice slot
    // index][send slot]. Reset for a slot at each start, written at
    // Vn_SetVoiceSend / Vn_ClearVoiceSend / Vn_SetVoiceSendLevel, captured at
    // park, and staged for a pending start. Logic thread only.
    StableRowStorage<VoiceSendConfigs>
        voiceSendConfig;
    VoicePool::SlotStorageRegistration logicVoiceStorageRegistration;

    bool PrepareRetainedProfileKeyStorage(std::size_t live, std::size_t retained) noexcept {
        if (live > SIZE_MAX - retained ||
            live + retained > SIZE_MAX - 3ull * config.voiceCapacity.Logical()) return false;
        const std::uint64_t count = live + retained + 3ull * config.voiceCapacity.Logical();
        if (count > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) return false;
        try { retainedProfileKeyScratch.reserve(static_cast<std::size_t>(count)); }
        catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
        return true;
    }
    bool PrepareLogicVoiceStorage(std::uint32_t count) noexcept {
        if (heldRenderScratch > borrowedRenderScratch &&
            !PrepareDeferredMixerScratch(count, heldRenderScratch - borrowedRenderScratch)) return false;
        if ((config.automaticRenderVoices && !logicNotifications.GrowOnLogicThread(count + config.voiceCapacity.Virtual() + 1u)) ||
            !ledger.PrepareRenderOwners(count) || !voiceManager.PrepareRenderSlots(count) ||
            !streamResyncs.ConstructThrough(count) || !spatialPropertyGroupIndices.ConstructThrough(count) ||
            !toneSectionCommandsPublished.ConstructThrough(count) || !toneSectionPublishedRampMs.ConstructThrough(4u * count) ||
            !sourceCursors.Prepare(count) ||
            (config.audibilityParkEnabled != 0 && !audibilityCursorRows.ConstructThrough(count)) ||
            !params.PrepareVoiceStorage(count) || !spatial.PrepareVoiceStorage(count) ||
            !voiceOriginPlayable.ConstructThrough(count) || !voicePlayFacts.ConstructThrough(count) ||
            !playbackPaths.ConstructThrough(count) || !timelineVoiceInstallIdentities.ConstructThrough(count) ||
            !voiceEffectInstanceRefs.ConstructThrough(count) || !effectSlotConfig.ConstructThrough(count) ||
            !voiceSendConfig.ConstructThrough(count)) return false;
        const auto previous = effectSlotTypes.size();
        if (!effectSlotTypes.ConstructThrough(count)) return false;
        for (auto index = previous; index < effectSlotTypes.size(); ++index)
            effectSlotTypes[index].fill(kEffectTypeNone);
        return true;
    }

    // Logic-owned Send records. Topology publication copies membership;
    // audio state never reads or mutates this storage.
    BusSendTable busSends;
    std::uint64_t nextBusSendGeneration = 1;
    std::uint64_t NewBusSendGeneration() {
        if (nextBusSendGeneration == UINT64_MAX)
            throw std::length_error("Bus Send generation exhausted");
        return nextBusSendGeneration++;
    }
    std::vector<VnPackHandle> busOwnerCookies;
    struct TopologyRetirementV1 {
        std::uint32_t index = UINT32_MAX;
        std::uint32_t generation = 0;
        std::uint64_t revision = 0;
        std::uint64_t ownerId = 0;
        VnPackHandle cookie = 0;
    };
    std::vector<TopologyRetirementV1> busRetirements;
    bool PrepareBusRetirements(std::size_t additions) noexcept {
        if (additions > busRetirements.max_size() - busRetirements.size()) return false;
        try { busRetirements.reserve(busRetirements.size() + additions); return true; }
        catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
    }
    const TopologyRetirementV1* BusRetirement(std::uint32_t bus) const noexcept {
        const auto it = std::find_if(busRetirements.begin(), busRetirements.end(),
            [bus](const auto& row) { return row.index == bus; });
        return it == busRetirements.end() ? nullptr : &*it;
    }
    std::vector<std::uint64_t> busTopologyOwnerIds;
    std::vector<BusTopologyOwnerRecord> busTopologyOwners;
    std::vector<PreviewMasterHolderV1> previewMasterHolders;

    struct CurrentWorldBusAdmissionRowV1 {
        WorldGeneration generation = 0;
        BusAdmissionClaimKeyV1 key{};
        BusAdmissionClaimState state = BusAdmissionClaimState::Closed;
        bool occupied = false;
    };
    std::vector<CurrentWorldBusAdmissionRowV1> currentWorldBusAdmission;

    struct MasterClaimStateV1 {
        std::uint64_t fingerprint = 0;
        std::uint8_t packHeld = 0;
        std::uint8_t previewHeld = 0;
        std::uint8_t directHeld = 0;
    };
    MasterClaimStateV1 masterClaim{};
    bool canonicalPackSetBusy = false;
    struct CanonicalPackSetTombstoneV1 {
        bool hasTombstone = false;
        std::uint64_t setRevision = 0;
        std::uint64_t unloadRevision = 0;
        std::uint64_t semanticKey = 0;
        std::uint64_t activationGeneration = 0;
        VnPackHandle initHandle = 0;
        std::uint64_t busContentGeneration = 0;
        std::uint64_t publishedBusFingerprint = 0;
        std::uint64_t compileTargetProfileFingerprint = 0;
    };
    CanonicalPackSetTombstoneV1 packSetTombstone{};

    // Immutable custom tables are shared with published plans. Defaults own
    // no matrix; only working rows keep a resolved runtime coefficient cache.
    std::vector<std::uint32_t> busOutputLayout;
    std::map<std::uint32_t, BusCustomDownmix> busCustomDownmix;
    const BusCustomDownmix& CustomDownmix(std::uint32_t bus) const noexcept {
        const auto it = busCustomDownmix.find(bus);
        static const BusCustomDownmix empty;
        return it != busCustomDownmix.end() ? it->second : empty;
    }
    void CopyBusDownmix(std::uint32_t bus, float* destination) const noexcept {
        if (const auto& custom = CustomDownmix(bus))
            std::copy_n(custom->data(), 64, destination);
        else
            DefaultDownmixMatrix(config.mixChannelLayout, busOutputLayout[bus], destination);
    }

    // Logic-owned settings survive sleep. Effect parameters remain in the
    // target store; bypass bits also survive an empty slot for later installs.
    BusFilterSettings busFilterSettings;
    static std::uint32_t ReadBusEffectRevision(const void* context, BusSlotRef bus,
        std::uint32_t slot, std::uint32_t type) noexcept {
        return static_cast<const Engine*>(context)->effectParamTargets.InstalledSlotRevision(
            EffectParamTargetStore::Scope::Bus, bus.index, bus.generation, slot, type);
    }
    BusEffectSettings busEffects;
    std::vector<std::uint8_t> busVolumePublished;

    // Prepares an unpublished cold row. The caller must cancel or transfer
    // every prepared effect reference; no installed audio state is inspected.
    VnResult PrepareBusWorkState(std::uint32_t busIndex, BusTree::Bus& row) noexcept;
    void CancelBusWorkState(BusTree::Bus& row) noexcept;

    void NoteBusSettingCommand(const CommandRecord& command) noexcept;
    bool PublishBusSettingCommand(const CommandRecord& command) noexcept;

    const BusTree::LogicEffectReferences& BusEffectRefs(std::uint32_t bus) const noexcept {
        return buses.LogicEffects(buses.RefAt(bus));
    }
    void SetBusEffectRefs(std::uint32_t bus, const BusTree::LogicEffectReferences& refs) noexcept {
        buses.SetLogicEffects(buses.RefAt(bus), refs);
    }
    void SetBusEffectRef(std::uint32_t bus, std::uint32_t slot, EffectInstanceRef ref) noexcept {
        auto refs = BusEffectRefs(bus);
        refs[slot] = ref;
        SetBusEffectRefs(bus, refs);
    }
    std::vector<std::uint8_t> busEffectSlotBypass;
    bool BusEffectBypass(std::uint32_t bus, std::uint32_t slot) const noexcept {
        return (busEffectSlotBypass[bus] & (1u << slot)) != 0;
    }
    void SetBusEffectBypass(std::uint32_t bus, std::uint32_t slot, bool value) noexcept {
        const auto mask = static_cast<std::uint8_t>(1u << slot);
        busEffectSlotBypass[bus] = value ? busEffectSlotBypass[bus] | mask : busEffectSlotBypass[bus] & ~mask;
    }
    std::vector<std::uint32_t> busFaderAfterSlots;

    // Per-bus mute/solo state, indexed by dense bus index. Both are logic-side
    // audibility state composed at the bus-volume publish point (the wire value
    // interpose): they never touch the BusTargetStore combine slots, so the
    // authored volume base and Variable contributions survive a mute/solo
    // round trip untouched. busSoloActiveCount caches the soloed-bus total so
    // the no-solo fast path costs one integer compare. Logic thread only.
    std::vector<std::uint8_t> busMuted;
    std::vector<std::uint8_t> busSoloed;
    std::uint32_t busSoloActiveCount = 0;

    // Bus-graph observability + refusal counters (logic thread only).
    // topologyPlanCount counts plan publishes (a level change publishes
    // nothing, so it stays static across send-level ramps — §9.7 pins this).
    // topologyRefusedCount counts structural changes refused by a full plan
    // pool or command admission. noSendCount counts send connections refused by
    // a full per-bus/per-voice slot table. sendSlotHighWater is the most send
    // slots (bus edges + voice sends) tracked live at once.
    std::uint64_t topologyPlanCount = 0;
    std::uint64_t topologyRefusedCount = 0;
    std::uint64_t noSendCount = 0;
    std::uint64_t busSendActive = 0;   // active bus->bus edges
    std::uint64_t nextVoiceSendIncarnation = 1;
    std::uint64_t voiceSendActive = 0; // active voice->bus send slots
    std::uint64_t sendSlotHighWater = 0;
    std::uint64_t acceptedBusTopologyRevision = 0;
    VnResult lastTopologyRefusalResult = VN_OK;
    std::uint32_t lastTopologyRefusalCategory = 0;
    std::uint64_t lastTopologyRefusalOwner = 0;
    VnBusId lastTopologyRefusalBusId{};
    VnBusId lastTopologyRefusalRelatedBusId{};
};

inline bool Engine::OriginalPlayableServiceLifetimeHolder::Borrow(
    OriginalPlayableServiceLifetimePin* out) const noexcept {
    return engine_ != nullptr && engine_->BorrowOriginalPlayableServiceLifetime(*this, out);
}

inline bool Engine::OriginalQueueFactoryLifetimePin::Valid() const noexcept {
    return engine_ != nullptr && service_.Valid() && queue_.Valid() &&
        engine_->playableInstances.IsOriginalLifetimePinFor(root_, create_.rootInstance);
}
inline bool Engine::OriginalQueueFactoryLifetimePin::Borrow(OriginalQueueFactoryLifetimePin* out) const noexcept {
    return engine_ != nullptr && engine_->CloneOriginalQueueFactoryLifetime(*this, out);
}
inline bool Engine::OriginalQueueFactoryLifetimeHolder::Borrow(OriginalQueueFactoryLifetimePin* out) const noexcept {
    return engine_ != nullptr && engine_->BorrowOriginalQueueFactoryLifetime(*this, out);
}

inline bool Engine::OriginalPlayableServiceLifetimePin::Valid() const noexcept {
    return engine_ != nullptr && engine_->MatchesOriginalPlayableServiceLifetime(*this);
}

inline bool Engine::OriginalPlayableServiceLifetimePin::Borrow(OriginalPlayableServiceLifetimePin* out) const noexcept {
    return out != this && Valid() && engine_->BorrowOriginalPlayableServiceLifetime(*original_, out);
}

namespace detail {

inline bool ActionConsumerCanReachImmediateQuantum(
    std::uint64_t target, std::uint64_t frontier, std::uint64_t rendered,
    std::uint32_t pageCount, std::size_t effectiveCapacity,
    std::uint32_t maxSlicesPerPage, std::size_t preparedSliceRows) noexcept {
    if (target < frontier || target < rendered) return false;
    if (frontier >= rendered) return true;
    const auto lag = rendered - frontier;
    return lag <= pageCount && lag < target - rendered &&
        (effectiveCapacity / 2 >= maxSlicesPerPage || effectiveCapacity >= preparedSliceRows);
}

// An unrestricted borrow transfers timeline ownership to the caller until Term.
Engine* ActiveEngine();
// Only for operations already synchronized with the engine. Do not retain the pointer.
Engine* EngineForCurrentOperation() noexcept;
bool ResetPlayableServiceDeferredForTests(Engine& engine, EnginePlayableServiceRow& row) noexcept;
bool CanResetActionPlayScratchForTests(EngineActionPlayScratch& scratch) noexcept;
bool ProvePrivateInitialVcLaneTransferForTests(Engine&, EngineActionPlayScratch&) noexcept;
bool ProvePrivateInitialVcPageTransferForTests(Engine&, EngineActionPlayScratch&) noexcept;
bool ProvePrivateInitialVcPageBatchTransferForTests(Engine&, EngineActionPlayScratch&) noexcept;
bool CommitPreparedVariableControlOwnerForTests(
    EngineActionPlayScratch::PreparedVariableControlOwnerContext* context) noexcept;
#if !defined(HARKEN_RT_QUALIFICATION)
// Internal construction-only limits; zero restores the resolved default.
// Tests can reduce either bound before Init without mutating a live config.
void SetPlayableCapacitiesForTests(std::uint32_t playable, std::uint32_t modes) noexcept;
#endif
bool CancelPreparedQueueInstanceOwnerForTests(
    EngineActionPlayScratch::PreparedQueueInstanceOwnerContext* context)
    noexcept;
bool CancelPreparedTimelineVoiceOwnerForTests(
    EngineActionPlayScratch::PreparedTimelineVoiceOwnerContext* context)
    noexcept;
bool CancelPreparedOccurrenceOwnerForTests(
    EngineActionPlayScratch::PreparedOccurrenceOwnerContext* context) noexcept;

} // namespace detail

class VariableOperationScope {
public:
    explicit VariableOperationScope(Engine* engine, bool hold = true) noexcept
        : engine_(engine), activeEngine_(engine != nullptr && detail::EngineForCurrentOperation() == engine), hold_(hold) {
        if (engine_ != nullptr && hold_) ++engine_->variableOperationDepth;
    }
    ~VariableOperationScope() noexcept;
    VariableOperationScope(const VariableOperationScope&) = delete;
    VariableOperationScope& operator=(const VariableOperationScope&) = delete;
private:
    Engine* engine_;
    bool activeEngine_;
    bool hold_;
};



inline void Engine::ReturnScheduleCohortSourceLoansAfterQuiescence() noexcept {
    // Audio and render workers are joined; return our structural loans while their receivers still exist.
    for (auto& row : playableServices) {
        if (row.scheduleAggregate == nullptr) continue;
        for (auto& cohort : row.scheduleAggregate->sourceCohorts) {
            for (auto& member : cohort->children)
                if (member.retention != nullptr) member.retention->service.Return();
            for (auto& side : cohort->sides) for (auto& source : side->sources) {
                source.body.Release();
                source.source.Release();
                if (source.retention != nullptr) source.retention->service.Return();
            }
            if (cohort->retention != nullptr) cohort->retention->service.Return();
        }
    }
}

inline bool Engine::ReturnScheduleCohortSourceAfterPhysicalRelease(TimelineArmToken arm) noexcept {
        EngineScheduleCohortSource* source = nullptr;
        for (std::uint32_t cursor = 0; auto* row = NextOccupiedPlayableService(&cursor);) {
            auto* candidate = row->scheduleCohortSource;
            if (candidate == nullptr || !OriginalSourceSubmissionRegistry::SameToken(candidate->arm, arm)) continue;
            if (source != nullptr && source != candidate) return false;
            source = candidate;
        }
        if (source == nullptr || !source->source.Valid()) return source == nullptr || !source->body.Valid();
        if (!voices.ReleaseObserved(source->release) ||
            !originalSourceSubmissions.IsOriginalSourceLifetimePinFor(source->source, arm) ||
            !(originalSourceSubmissions.CanReturnPublishedOriginalSourcePairStorage(
                  source->source, source->body, source->release) ||
              originalSourceSubmissions.CanReturnUnpublishedOriginalSourcePairStorage(source->source, source->body)))
            return false;
        source->body.Release();
        source->source.Release();
        if (source->retention != nullptr) source->retention->service.Return();
        return true;
    }


} // namespace harken

#endif // HARKEN_API_ENGINE_H
