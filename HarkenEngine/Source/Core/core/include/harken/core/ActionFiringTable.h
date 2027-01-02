#ifndef HARKEN_CORE_ACTION_FIRING_TABLE_H
#define HARKEN_CORE_ACTION_FIRING_TABLE_H

#include <harken/ObjectId.h>
#include "harken/core/CurrentWorld.h"
#include "harken/core/MonitorLifecycleSink.h"
#include "harken/core/MonitorRequest.h"
#include "harken/core/PackReadinessContract.h"
#include "harken/core/GrowingRowStorage.h"

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace harken {

inline constexpr std::uint32_t kMaxActionFiringsHard = 4096;
inline constexpr std::uint32_t kActionFiringSlotBits = 12;
inline constexpr std::uint64_t kMaxActionFiringGeneration =
    UINT64_MAX >> kActionFiringSlotBits;

using ActionFiringHandle = std::uint64_t;

enum class ActionFiringOwnerKind : std::uint8_t {
    DirectWorld = 1,
    Pack = 2,
};

struct ActionFiringOwnerStamp {
    ActionFiringOwnerKind kind = ActionFiringOwnerKind::DirectWorld;
    std::uint64_t worldGeneration = 0;
    PackPartitionLease pack{};
    VnObjectId projectId{};

    static ActionFiringOwnerStamp DirectWorld(
        std::uint64_t generation, VnObjectId projectId = {}) noexcept {
        ActionFiringOwnerStamp owner;
        owner.kind = ActionFiringOwnerKind::DirectWorld;
        owner.worldGeneration = generation;
        owner.projectId = projectId;
        return owner;
    }

    static ActionFiringOwnerStamp Pack(
        const PackPartitionLease& lease, VnObjectId projectId = {}) noexcept {
        ActionFiringOwnerStamp owner;
        owner.kind = ActionFiringOwnerKind::Pack;
        owner.pack = lease;
        owner.projectId = projectId;
        return owner;
    }

    bool Valid() const noexcept;
};

bool operator==(const ActionFiringOwnerStamp& left,
                const ActionFiringOwnerStamp& right) noexcept;

enum class ActionFiringState : std::uint8_t {
    Active = 0,
    Stopping = 1,
    TerminalRetained = 2,
};

enum class ActionFiringOutcome : std::uint8_t {
    Pending = 0,
    Succeeded = 1,
    SucceededWithStepFailure = 2,
    Failed = 3,
    Cancelled = 4,
};

enum class ActionStepState : std::uint8_t {
    Pending = 0,
    Active = 1,
    Succeeded = 2,
    NoOp = 3,
    Suppressed = 4,
    Failed = 5,
    Cancelled = 6,
    AwaitingMaterialization = 7,
};

enum class ActionTerminalReason : std::uint8_t {
    None = 0,
    Natural = 1,
    StopRequested = 2,
    WorldReplaced = 3,
    TransportReset = 4,
    TargetGone = 5,
    Capacity = 6,
    Deadline = 7,
    GenerationExhausted = 8,
    MediaNotReady = 9,
    CapabilityUnavailable = 10,
    RuntimeError = 11,
};

struct ActionFiringStepResult {
#if HARKEN_ENGINE_DEV
    bool monitorExecutionOnCommit = false;
#endif
    ActionStepState state = ActionStepState::Pending;
    std::int32_t result = 0;
    ActionTerminalReason terminalReason = ActionTerminalReason::None;
    std::uint32_t opcode = 0;
    VnObjectId ownerActionId{};
    VnObjectId targetStableId{};
    std::uint64_t logicCommitSequence = 0;
    ActionFiringHandle childFiring = 0;
    std::uint64_t producedPlayableInstance = 0;
    std::uint32_t authoredEventIndex = 0;
    std::uint32_t executionOrdinal = 0;
    std::uint32_t depth = 0;
    std::uint32_t targetKind = 0;
    std::uint32_t capturedPlayableCount = 0;
    std::uint32_t remainingPlayableCount = 0;
    // Lookup hint only. The service must still belong to the full instance
    // and firing identities when a control operation consumes the result.
    std::uint32_t producedServiceSlot = UINT32_MAX;
};

struct ActionFiringSnapshot {
    HARKEN_MONITOR_FIELD MonitorRequestContext playbackRequest{};
    HARKEN_MONITOR_FIELD MonitorEmitterOrigin emitterOrigin{};
    HARKEN_MONITOR_FIELD MonitorControlCause controlCause{};
    ActionFiringState state = ActionFiringState::Active;
    ActionFiringOutcome outcome = ActionFiringOutcome::Pending;
    ActionTerminalReason terminalReason = ActionTerminalReason::None;
    VnObjectId actionId{};
    std::uint64_t programSemanticFingerprint = 0;
    std::uint64_t worldGeneration = 0;
    ActionFiringOwnerStamp owner{};
    std::uint64_t cancellationEpoch = 0;
    std::uint32_t ownedDeferredCount = 0;
    std::uint64_t acceptedLogicSequence = 0;
    ActionFiringHandle parent = 0;
    ActionFiringHandle root = 0;
    std::uint32_t directStepCount = 0;
    std::uint32_t directStepTerminalCount = 0;
    std::uint32_t childFiringCount = 0;
    std::uint32_t livePlayableCount = 0;
    std::uint32_t originalPackSlot = UINT32_MAX;
};

// The root owns the preparation. Settlement can run inside a borrow, so
// detach the root immediately but keep its storage through the last use.
class ActionTreeBacking {
public:
    class Borrow {
        friend class ActionTreeBacking;
        const ActionTreeBacking* backing_;
        Borrow* next_ = nullptr;
        std::unique_ptr<ActionTreeBacking> retired_;
    public:
        explicit Borrow(const ActionTreeBacking* backing) noexcept;
        ~Borrow();
        Borrow(const Borrow&) = delete;
        Borrow& operator=(const Borrow&) = delete;
    };
    ActionTreeBacking() = default;
    ActionTreeBacking(const ActionTreeBacking&) = delete;
    ActionTreeBacking& operator=(const ActionTreeBacking&) = delete;
    virtual ~ActionTreeBacking() = default;
private:
    friend class ActionFiringTable;
    static void Retire(std::unique_ptr<ActionTreeBacking>& owner) noexcept;
    mutable Borrow* borrowers_ = nullptr;
};

struct ActionVariableResultBacking {
    StableStoragePreparation outcomes;
    StableStoragePreparation queries;
    StableStoragePreparation expired;
};

class ActionFiringTable;

class PreparedActionFiring {
public:
    bool Valid() const noexcept;
    ActionFiringHandle Handle() const noexcept { return handle_; }
    // Only a still-prepared child of its live, uncancelled original parent
    // carries an inherited accepted order. Roots cannot mint such an order.
    std::uint64_t InheritedSequence() const noexcept;

private:
    friend class ActionFiringTable;
    ActionFiringTable* owner_ = nullptr;
    ActionFiringHandle handle_ = 0;
    bool prepared_ = false;
};

class ActionFiringTable {
public:
    class PreparedChildIdentity {
    public:
        bool HasPreparation() const noexcept { return owner_ != nullptr; }
        std::uint64_t Sequence() const noexcept { return sequence_; }
        ActionFiringHandle Child() const noexcept { return child_; }
        ActionFiringHandle Parent() const noexcept { return parent_; }
        bool SamePreparation(const PreparedChildIdentity& other) const noexcept {
            return owner_ != nullptr && owner_ == other.owner_ && child_ == other.child_ &&
                parent_ == other.parent_ && root_ == other.root_ && epoch_ == other.epoch_ &&
                rootEpoch_ == other.rootEpoch_ && sequence_ == other.sequence_;
        }
    private:
        friend class ActionFiringTable;
        const ActionFiringTable* owner_ = nullptr;
        ActionFiringHandle child_ = 0;
        ActionFiringHandle parent_ = 0;
        ActionFiringHandle root_ = 0;
        std::uint64_t epoch_ = 0;
        std::uint64_t rootEpoch_ = 0;
        std::uint64_t sequence_ = 0;
    };

    class ChildActivationReceipt {
    public:
        ChildActivationReceipt() = default;
        ChildActivationReceipt(const ChildActivationReceipt&) = delete;
        ChildActivationReceipt& operator=(const ChildActivationReceipt&) = delete;
        ChildActivationReceipt(ChildActivationReceipt&& other) noexcept { *this = std::move(other); }
        ChildActivationReceipt& operator=(ChildActivationReceipt&& other) noexcept {
            if (this != &other) identity_ = std::exchange(other.identity_, PreparedChildIdentity{});
            return *this;
        }
        std::uint64_t Sequence() const noexcept { return identity_.Sequence(); }
        bool MatchesOriginalPreparation(const PreparedChildIdentity& identity) const noexcept {
            return identity_.SamePreparation(identity);
        }
    private:
        friend class ActionFiringTable;
        PreparedChildIdentity identity_{};
    };

    bool Reset();
    bool PrepareRoot(VnObjectId actionId,
                     const ActionFiringOwnerStamp& owner,
                     std::uint32_t directStepCount,
                     PreparedActionFiring* out,
                     const MonitorRequestContext& request = {},
                     const MonitorEmitterOrigin& emitterOrigin = {}) noexcept;
    bool PrepareRoot(VnObjectId actionId, std::uint64_t worldGeneration,
                     std::uint32_t directStepCount,
                     PreparedActionFiring* out,
                     const MonitorRequestContext& request = {},
                     const MonitorEmitterOrigin& emitterOrigin = {}) noexcept;
    bool PrepareChild(const PreparedActionFiring& parent,
                      VnObjectId actionId,
                      const ActionFiringOwnerStamp& owner,
                      std::uint32_t directStepCount,
                      PreparedActionFiring* out) noexcept;
    bool PrepareChild(const PreparedActionFiring& parent,
                      VnObjectId actionId,
                      std::uint64_t worldGeneration,
                      std::uint32_t directStepCount,
                      PreparedActionFiring* out) noexcept;
    bool PrepareChild(ActionFiringHandle parent,
                      VnObjectId actionId,
                      const ActionFiringOwnerStamp& owner,
                      std::uint32_t directStepCount,
                      PreparedActionFiring* out) noexcept;
    bool CapturePreparedChildIdentity(const PreparedActionFiring& prepared,
        std::uint64_t originalCancellationEpoch, PreparedChildIdentity* out) const noexcept;
    bool IsPreparedChildActive(const PreparedChildIdentity& identity) const noexcept;
    bool IsChildActivationCurrent(const ChildActivationReceipt& receipt) const noexcept;
    bool CommitPreparedChild(PreparedActionFiring* prepared,
        ChildActivationReceipt* out = nullptr) noexcept;
    bool SetPreparedProgramFingerprint(const PreparedActionFiring& prepared,
                                        std::uint64_t fingerprint) noexcept;
    bool AdoptPreparedPlayableBacking(const PreparedActionFiring& prepared,
        StableStoragePreparation&& backing, std::unique_ptr<ActionTreeBacking> trees = {}) noexcept;
    const ActionTreeBacking* TreeBackingFor(ActionFiringHandle firing) const noexcept;
    StableStoragePreparedUse UsePlayableBacking(ActionFiringHandle firing) const noexcept;
    bool AdoptPreparedVariableResultBacking(const PreparedActionFiring& prepared,
        std::unique_ptr<ActionVariableResultBacking> backing) noexcept;
    const ActionVariableResultBacking* VariableResultBackingFor(
        ActionFiringHandle handle) const noexcept;
    bool SetPreparedStep(const PreparedActionFiring& prepared,
                         std::uint32_t index,
                         const ActionFiringStepResult& result) noexcept;
    bool UpdateStep(ActionFiringHandle handle, std::uint32_t index,
                    const ActionFiringStepResult& result) noexcept;
    bool TransitionStep(ActionFiringHandle handle, std::uint32_t index,
                        ActionStepState expected,
                        const ActionFiringStepResult& result) noexcept;
    bool SetPreparedDeferredStopCount(
        const PreparedActionFiring& prepared, std::uint32_t index,
        std::uint32_t capturedCount) noexcept;
    bool SettleDeferredStopLeaf(ActionFiringHandle handle,
                                std::uint32_t index, bool stopped,
                                std::int32_t result,
                                ActionTerminalReason reason) noexcept;
    bool SetLivePlayableCount(ActionFiringHandle handle,
                              std::uint32_t count) noexcept;
    bool AddLivePlayableCount(ActionFiringHandle handle,
                              std::uint32_t count) noexcept;
    bool AcquireDeferred(ActionFiringHandle handle) noexcept;
    bool ReleaseDeferred(ActionFiringHandle handle) noexcept;
    std::uint32_t OwnedDeferredCount(
        ActionFiringHandle handle) const noexcept;
    std::uint64_t CancellationEpoch(
        ActionFiringHandle handle) const noexcept;
    bool BumpCancellationEpoch(ActionFiringHandle handle,
                                std::uint64_t* outEpoch = nullptr) noexcept;
    bool CompletePlayable(ActionFiringHandle handle,
                          std::uint32_t executionOrdinal,
                          std::int32_t result,
                          ActionTerminalReason reason) noexcept;
    bool CompleteAuthoredStop(ActionFiringHandle handle,
                              std::uint32_t executionOrdinal) noexcept;
    bool Commit(PreparedActionFiring* prepared,
                std::uint64_t acceptedLogicSequence) noexcept;
    bool CommitTree(PreparedActionFiring* root,
                    std::uint64_t acceptedLogicSequence) noexcept;
    bool Abandon(PreparedActionFiring* prepared) noexcept;
    bool MarkStopping(ActionFiringHandle handle,
                      ActionTerminalReason reason,
                      const MonitorControlCause& cause = {}) noexcept;
    bool MarkTreeStopping(ActionFiringHandle member,
                          ActionTerminalReason reason,
                          const MonitorControlCause& cause = {}) noexcept;
    bool MarkTerminal(
        ActionFiringHandle handle,
        ActionFiringOutcome outcome = ActionFiringOutcome::Succeeded,
        ActionTerminalReason reason = ActionTerminalReason::Natural) noexcept;
    bool BindOriginalPackSlot(ActionFiringHandle handle, std::uint32_t slot) noexcept;
    bool ReleaseRoot(ActionFiringHandle handle) noexcept;
    bool Capture(ActionFiringHandle handle,
                 ActionFiringSnapshot* out) const noexcept;
    ActionFiringHandle ActiveRootAt(std::uint32_t slot) const noexcept;
    // Includes child and terminal-retained rows until native reclamation.
    ActionFiringHandle CaptureMonitorIdentityAt(std::uint32_t slot,
        ActionFiringSnapshot* out) const noexcept;
    bool CaptureTerminalTreeOwners(
        ActionFiringHandle root, ActionFiringOwnerStamp* outOwners,
        std::uint32_t ownerCapacity,
        std::uint32_t* outOwnerCount) const noexcept;
    bool BelongsToTree(ActionFiringHandle root,
                       ActionFiringHandle member) const noexcept;
    bool TreeLivePlayableCount(ActionFiringHandle root,
                               std::uint32_t* out) const noexcept;
    bool TreeOwnedDeferredCount(ActionFiringHandle root,
                                std::uint32_t* out) const noexcept;
    bool CaptureStep(ActionFiringHandle handle, std::uint32_t index,
                     ActionFiringStepResult* out) const noexcept;
    void ObserveStepExecution(ActionFiringHandle handle, std::uint32_t index) noexcept;

    std::uint32_t Capacity() const noexcept {
        return rows_.ConstructedCount();
    }
    std::uint32_t LiveCount() const noexcept { return liveCount_; }
    std::uint32_t ConstructedRowCount() const noexcept { return rows_.ConstructedCount(); }
    std::uint64_t RowStorageBytes() const noexcept { return rows_.RequestedBytes(); }
    std::uint64_t RowCommittedBytes() const noexcept { return rows_.CommittedBytes(); }
    std::uint64_t RowReservedBytes() const noexcept { return rows_.ReservedBytes(); }
    void SetRowCommitPageLimitForTests(std::size_t pages) noexcept {
        rows_.SetCommitPageLimitForTests(pages);
    }
    // Result payload requests, including hidden preparations and retained terminals.
    std::uint64_t ResultStorageBytes() const noexcept;
#if defined(HARKEN_TEST_CORE_INJECTION)
    void SetResultAllocationFailureForTests(bool fail) noexcept {
        failResultAllocationForTests_ = fail;
    }
#endif
    std::uint32_t HighWater() const noexcept { return highWater_; }
    std::uint32_t FreeCount() const noexcept;
    std::uint32_t QuarantinedCount() const noexcept {
        return quarantinedCount_;
    }
    std::uint64_t RefusalCount() const noexcept { return refusalCount_; }
    bool SetFreeGenerationForTests(std::uint32_t slot,
                                   std::uint64_t generation) noexcept;
    bool IsPrepared(ActionFiringHandle handle) const noexcept;

private:
    friend class PreparedActionFiring;
    std::uint64_t InheritedSequence(const PreparedActionFiring& child) const noexcept;
    enum class SlotState : std::uint8_t {
        Free = 0,
        Prepared = 1,
        Active = 2,
        Stopping = 3,
        TerminalRetained = 4,
        Quarantined = 5,
    };

    struct Row {
        HARKEN_MONITOR_FIELD MonitorRequestContext playbackRequest{};
        HARKEN_MONITOR_FIELD MonitorEmitterOrigin emitterOrigin{};
        HARKEN_MONITOR_FIELD MonitorControlCause controlCause{};
        SlotState state = SlotState::Free;
        std::uint32_t originalPackSlot = UINT32_MAX;
        std::uint64_t generation = 0;
        VnObjectId actionId{};
        std::uint64_t programSemanticFingerprint = 0;
        std::uint64_t worldGeneration = 0;
        ActionFiringOwnerStamp owner{};
        std::uint64_t cancellationEpoch = 0;
        std::uint64_t rootCancellationEpoch = 0;
        std::uint64_t acceptedLogicSequence = 0;
        ActionFiringOutcome outcome = ActionFiringOutcome::Pending;
        ActionTerminalReason terminalReason = ActionTerminalReason::None;
        std::int32_t terminalResult = 0;
#if HARKEN_ENGINE_DEV
        bool monitorTerminalPublished = false;
#endif
        std::vector<std::uint64_t> monitorExecutedSteps;
        ActionFiringHandle parent = 0;
        ActionFiringHandle root = 0;
        ActionFiringHandle firstChild = 0;
        ActionFiringHandle nextSibling = 0;
        std::uint32_t directStepCount = 0;
        std::uint32_t directStepTerminalCount = 0;
        std::uint32_t childFiringCount = 0;
        std::uint32_t livePlayableCount = 0;
        std::uint32_t ownedDeferredCount = 0;
        // The serialized control owner constructs this before publishing the row.
        std::vector<ActionFiringStepResult> results;
        StableStoragePreparation playableBacking;
        std::unique_ptr<ActionTreeBacking> treeBacking;
        std::unique_ptr<ActionVariableResultBacking> variableResultBacking;
    };

    static ActionFiringHandle MakeHandle(std::uint32_t slot,
                                         std::uint64_t generation) noexcept;
    Row* AcquireFreeRow(std::uint32_t& slot) noexcept;
    std::uint32_t ResolveSlot(ActionFiringHandle handle) const noexcept;
    static std::uint64_t GenerationOf(ActionFiringHandle handle) noexcept;
    Row* Resolve(ActionFiringHandle handle) noexcept;
    const Row* Resolve(ActionFiringHandle handle) const noexcept;
    bool MatchesChildIdentity(const PreparedChildIdentity& identity, bool prepared) const noexcept;
    Row* ResolvePrepared(const PreparedActionFiring& prepared) noexcept;
    bool Recycle(std::uint32_t slot, Row& row) noexcept;
    bool UnlinkChild(Row& parent, ActionFiringHandle child) noexcept;
    bool ActivatePreparedSubtree(ActionFiringHandle handle,
                                 std::uint64_t acceptedLogicSequence,
                                 std::uint32_t* committed) noexcept;
    bool AbandonPreparedSubtree(ActionFiringHandle handle) noexcept;
    bool MarkStoppingSubtree(ActionFiringHandle handle,
                             ActionTerminalReason reason,
                             const MonitorControlCause& cause) noexcept;
    bool ReleaseTerminalSubtree(ActionFiringHandle handle) noexcept;
    bool PropagateTerminal(Row& row) noexcept;
    bool TryFinalizeSubtree(ActionFiringHandle handle) noexcept;
    bool TryFinalize(Row& row) noexcept;
    bool PrepareResults(Row& row, std::uint32_t count) noexcept;
    MonitorLifecycleFacts CaptureMonitorFacts(const Row& row) const noexcept;
    void ObserveCommittedSubtree(ActionFiringHandle handle) noexcept;
    void ObserveActionTerminal(Row& row) noexcept;

    template<class Visit>
    bool VisitPublishedTree(const Row& row, const Visit& visit) const noexcept;

    GrowingRowStorage<Row> rows_;
    std::uint32_t firstFree_ = 0;
    std::uint32_t liveCount_ = 0;
    std::uint32_t highWater_ = 0;
    std::uint32_t quarantinedCount_ = 0;
    std::uint64_t refusalCount_ = 0;
#if defined(HARKEN_TEST_CORE_INJECTION)
    bool failResultAllocationForTests_ = false;
#endif
};

} // namespace harken

#endif // HARKEN_CORE_ACTION_FIRING_TABLE_H
