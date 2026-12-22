#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../container/TraversalPlan.h"
#include "ChildHandoff.h"
#include "FrontierOwnership.h"

namespace harken_api {

struct PlayableStorageBases {
    std::size_t member = 0;
    std::size_t paired = 0;
    std::size_t currentEvent = 0;
    std::size_t initialProgram = 0;
    std::size_t endpoint = 0;
    std::size_t continuous = 0;
};

bool PreparePlayableServiceRow(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::PlayableInstanceHandle owner, std::uint64_t epoch,
    harken::EnginePlayableStartRow* invocationOwner = nullptr,
    harken::EngineActionPlayScratch::PreparedVariableControlOwnerContext* originalContext = nullptr,
    harken::EngineActionPlayStorage* preparingStorage = nullptr,
    const harken::EnginePlayableServiceRow* preparingParent = nullptr,
    bool requireFeatureArrays = true) noexcept;

harken::PlayableRootMetadata PreparedServiceMetadata(harken::PlayableRootMetadata metadata,
    const harken::EnginePlayableServiceRow* parent) noexcept;

harken::EnginePlayableServiceReference PlayableServiceReference(
    const harken::EnginePlayableServiceRow& row) noexcept;

harken::EnginePlayableServiceRow* PrepareFrontierPathService(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& parent, harken::PlayableInstanceHandle owner,
    std::uint64_t epoch, const harken::ContainerProgramViewV3& program) noexcept;

void SetPendingImmediateEntryWork(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, bool pending) noexcept;

void SetQueueTimingPending(harken::Engine& engine, harken::EnginePlayableServiceRow& row, bool pending) noexcept;

bool PrepareFrontierQueueMode(harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& service, const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& initial, const harken::EffectiveQueueState& resetInitial,
    const harken::EffectiveQueueState& next,
    const harken::RandomQueueSeedContext& seed, bool hasSuccessor,
    QueueActionInitialization action = {}) noexcept;

template <typename... PreparedRanges>
harken::EnginePlayableServiceRow* ResolvePreparedResourceService(
    harken::Engine& engine, harken::EnginePlayableServiceRow& parent,
    harken::PlayableInstanceHandle leaf, const PreparedRanges&... preparedRanges) noexcept {
    for (std::uint32_t depth = 0; leaf != 0 && depth < engine.playableInstances.Capacity(); ++depth) {
        const auto live = engine.playableInstances.Classify(leaf);
        auto epoch = live.scheduleEpoch;
        auto next = live.parent;
        const auto findPrepared = [&](const auto& prepared) {
            const auto found = std::find_if(prepared.begin(), prepared.end(), [leaf](const auto& candidate) {
                return candidate.Valid() && candidate.Handle() == leaf;
            });
            if (found != prepared.end()) {
                next = found->Parent();
                epoch = found->ScheduleEpoch();
            }
        };
        (findPrepared(preparedRanges), ...);
        const auto service = std::find_if(engine.playableServices.begin(), engine.playableServices.end(),
            [leaf](const auto& candidate) {
                return candidate.ownerInstance == leaf && candidate.partition.Valid();
            });
        if (service != engine.playableServices.end()) {
            auto* resolved = engine.ResolvePlayableService(service->identity, leaf, epoch);
            return resolved != nullptr && &resolved->Invocation() == &parent.Invocation() ? resolved : nullptr;
        }
        leaf = next;
    }
    return nullptr;
}

bool PreparePlayableMemberStorage(
    harken::Engine& engine, harken::EnginePlayableServiceRow& owner,
    std::size_t logicalSlot, harken::PlayableInstanceHandle leaf,
    std::uint64_t epoch, std::size_t* physicalSlot,
    harken::EnginePlayableMemberReference* privateReference = nullptr,
    bool memberOnly = false) noexcept;

PlayableStorageBases StorageBasesForRow(
    const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept;

bool FreezeInitialQueuePrograms(harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept;

struct QueueSignalEntryPublication {
    const harken::FrontierActivation* activation = nullptr;
    harken::SchedulePageGroupView group{};
    harken::DecisionCommittedSnapshot decision{};
    harken::ArmGroupSnapshot arms{};
};

enum class PlayableStartResetResult : std::uint8_t {
    Released,
    Deferred,
    Fault,
};

PlayableStartResetResult ResetPlayableStartRow(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    const harken::EngineActionPlayScratch* privateVariableControlOwner = nullptr) noexcept;

PlayableStartResetResult ResetPlayableStartRow(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::EngineActionPlayScratch* privateVariableControlOwner) noexcept;

struct QueueStopRetirementIdentity {
    harken::DecisionToken initialDecision{};
    harken::ArmGroupToken initialGroup{};
    bool canonicalInitial = false;
    bool initialCommitted = false;
    bool initialTransferred = false;
};

void ReleaseOrdinaryTicketStorage(harken::Engine& engine,
                                  std::uint32_t slot) noexcept;

struct OrdinaryRetirementReservation {
    harken::Engine& engine;
    std::uint32_t slot = UINT32_MAX;
    bool transfersCurrent = true;

    ~OrdinaryRetirementReservation() {
        if (slot != UINT32_MAX) ReleaseOrdinaryTicketStorage(engine, slot);
    }

    bool Prepare(const harken::EnginePlayableServiceRow& row,
                 harken::PlayableInstanceHandle subtree,
                 harken::PlayableTerminalKind terminalKind =
                     harken::PlayableTerminalKind::NaturalCompletion,
                 const harken::EnginePlayableMemberRecord* preparedSound = nullptr) noexcept {
        transfersCurrent = preparedSound == nullptr;
        if (subtree == 0) return false;
        for (std::uint32_t index = 0;
             index < engine.ordinaryRetiringSources.size(); ++index) {
            if (engine.ordinaryRetiringSources[index].root == 0) {
                slot = index;
                break;
            }
        }
        if (slot == UINT32_MAX) {
            const auto next = engine.ordinaryRetiringSources.size();
            if (next == UINT32_MAX || !engine.ordinaryRetiringSources.ConstructThrough(next + 1u)) return false;
            slot = next;
        }
        auto& source = engine.ordinaryRetiringSources[slot];
        source.root = row.rootInstance;
        source.subtree = subtree;
        source.terminalKind = terminalKind;
        if (transfersCurrent) {
            source.parentOccurrence = row.containerLoopOccurrence;
            source.compositeOwner = row.containerLoopCompositeOwner;
            source.ownsScheduleResources = row.containerLoopOwnsScheduleResources;
        }
        const bool logicalOnly = row.scheduleLeafCount == 0 &&
            row.renderHandle == 0 && !row.arm.Valid() &&
            !row.releaseObserver.Valid();
        if (transfersCurrent && logicalOnly) return true;
        const auto bases = StorageBasesForRow(engine, row);
        const auto count = transfersCurrent ? std::max(1u, row.scheduleLeafCount) : 1u;
        const bool members = transfersCurrent && row.scheduleLeafCount != 0;
        if (members &&
            (row.scheduleStorageBase + count >
                 engine.PlayableMemberCount() ||
             bases.endpoint + count > engine.PlayableEndpointCount() ||
             bases.paired + count > engine.PlayablePairedCount())) {
            return false;
        }
        std::uint32_t previous = UINT32_MAX;
        for (std::uint32_t index = 0; index < count; ++index) {
            std::uint32_t resource = 0;
            for (; resource < engine.ordinaryRetiringLeaves.size(); ++resource) {
                if (!engine.ordinaryRetiringLeaves[resource].occupied) break;
            }
            if (resource == UINT32_MAX || !engine.ordinaryRetiringLeaves.ConstructThrough(resource + 1u)) return false;
            auto& leaf = engine.ordinaryRetiringLeaves[resource];
            leaf.occupied = true;
            if (previous == UINT32_MAX) source.firstLeafResource = resource;
            else engine.ordinaryRetiringLeaves[previous].nextResource = resource;
            previous = resource;
            ++source.leafCount;
            const auto member = row.scheduleStorageBase + index;
            const auto* record = members ? &engine.ReadPlayableMember(member) : preparedSound;
            leaf.arm = record != nullptr ? record->arm : row.arm;
            leaf.render = record != nullptr ? record->render : row.renderHandle;
            leaf.releaseObserver = record != nullptr ? record->release : row.releaseObserver;
            if (!leaf.releaseObserver.Valid()) return false;
            if (source.ownsScheduleResources) {
                leaf.occurrence = engine.ReadLogicalPlayableMember(member).occurrence;
                leaf.completion = engine.ReadLogicalPlayableMember(member).nativeCompletion;
            }
        }
        return true;
    }

    void Commit(harken::EnginePlayableServiceRow& row) noexcept {
        auto& source = engine.ordinaryRetiringSources[slot];
        source.committed = true;
        ++engine.ordinaryRetiringSourceCount;
        // The actual tree retains every old tail, including earlier tickets
        // beneath an exhausted inner Container. No second tree is introduced.
        auto node = source.subtree;
        for (std::uint32_t step = 0;
             node != 0 && step < engine.playableInstances.Capacity(); ++step) {
            (void)engine.playableInstances.SetTerminalOutcome(
                node, {source.terminalKind, VN_OK, 0});
            (void)engine.playableInstances.AdvanceLifecycle(
                node, harken::PlayableLifecycle::LogicalComplete);
            (void)engine.playableInstances.AdvanceLifecycle(
                node, harken::PlayableLifecycle::AudibleRetiring);
            const auto child = engine.playableInstances.FirstChild(node);
            if (child != 0) { node = child; continue; }
            while (node != source.subtree &&
                   engine.playableInstances.NextSibling(node) == 0) {
                node = engine.playableInstances.Classify(node).parent;
            }
            if (node == source.subtree) break;
            node = engine.playableInstances.NextSibling(node);
        }
        if (transfersCurrent) {
            row.containerLoopOwnsScheduleResources = false;
            row.containerLoopOccurrence = {};
            row.containerLoopCompositeOwner = {};
        }
        slot = UINT32_MAX;
    }
};

} // namespace harken_api
