#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"

namespace harken_api {

// --- bus topology: cycle check, feeds-first sort, plan publish ---

// Runs the combined tree+send graph's feeds-first topological sort (Kahn with
// highest-index-ready selection, so a pure tree yields exactly descending index
// — bit-identical to the pre-plan fold). An optional prospective edge (extraFrom
// -> extraTo, both valid) is included so a connect can be cycle-checked before
// its edge is committed, and an optional prospective tree-edge override
// (treeChild's parent read as treeNewParent, both valid) so a reparent can be
// cycle-checked the same way — both are pure read-only preflights. Writes the
// order into `order` (busCount entries) when non-null. Returns true if acyclic
// (every bus emitted), false if a cycle remains. Logic thread only (its
// scratch is logic-side heap).
using ProspectiveTopologyView = harken::ProspectiveTopologyView;

// Own the existing plan slot and queue proof through preparation. All fallible
// work precedes logical edits; publication consumes the already frozen batch.
class PreparedTopologyPublication {
public:
    PreparedTopologyPublication(harken::Engine& engine, std::uint32_t index,
        std::uint32_t ownedDynamicPlan = harken::kInvalidDynamicRoutePlanIndex)
        : engine_(engine), index_(index), ownedDynamicPlan_(ownedDynamicPlan) {}
    ~PreparedTopologyPublication() {
        proof_.Release();
        engine_.buses.DrainActivities();
        engine_.commands.CancelReservedBatch(&reservation_);
        if (index_ != harken::kInvalidTopologyPlanIndex) engine_.topologyPlans.Recycle(index_);
        if (ownedDynamicPlan_ != harken::kInvalidDynamicRoutePlanIndex)
            engine_.dynamicRoutes.AbandonPlan(ownedDynamicPlan_);
    }
    bool Prepare(std::span<const harken::CommandRecord> following = {},
                 std::uint32_t dynamicPlan = harken::kInvalidDynamicRoutePlanIndex) {
        if (following.size() >= UINT32_MAX || engine_.acceptedBusTopologyRevision == UINT64_MAX) return false;
        std::vector<harken::CommandRecord> commands(1);
        auto& command = commands.front();
        command.opcode = harken::kOpcodeSetBusTopologyPlan;
        command.payload.setBusTopologyPlan.planIndex = index_;
        command.payload.setBusTopologyPlan.dynamicRoutePlanIndex = dynamicPlan;
        command.payload.setBusTopologyPlan.connectFrom = harken::kInvalidBusIndex;
        command.payload.setBusTopologyPlan.connectTo = harken::kInvalidBusIndex;
        revision_ = engine_.acceptedBusTopologyRevision + 1;
        command.payload.setBusTopologyPlan.acceptedGraphRevision = revision_;
        count_ = static_cast<std::uint32_t>(following.size() + 1);
        command.payload.setBusTopologyPlan.batchCommandCount = count_;
        commands.insert(commands.end(), following.begin(), following.end());
        return engine_.commands.ReserveBatch(count_, &reservation_) &&
            harken::PrepareTopologyActivity(engine_, engine_.topologyPlans.View(index_), reservation_, commands, proof_);
    }
    bool PrepareEmbedded(const harken::CommandRecord& command) noexcept {
        const auto index = command.opcode == harken::kOpcodeSetBusEffect
            ? command.payload.setBusEffect.topologyPlanIndex
            : command.opcode == harken::kOpcodeClearBusEffect
                ? command.payload.clearBusEffect.topologyPlanIndex : harken::kInvalidTopologyPlanIndex;
        if (index == harken::kInvalidTopologyPlanIndex || index != index_ || proof_.Valid()) return false;
        count_ = 1;
        return engine_.commands.ReserveBatch(count_, &reservation_) &&
            harken::PrepareTopologyActivity(engine_, engine_.topologyPlans.View(index_),
                reservation_, {&command, 1}, proof_);
    }
    void Publish() noexcept {
        assert(proof_.Valid() && (revision_ == 0 || revision_ == engine_.acceptedBusTopologyRevision + 1));
        if (revision_ != 0) engine_.acceptedBusTopologyRevision = revision_;
        const auto published = engine_.commands.ConsumePreparedBatch(std::move(proof_));
        assert(published.Count() == count_);
        (void)published;
        ++engine_.topologyPlanCount;
        index_ = harken::kInvalidTopologyPlanIndex;
        ownedDynamicPlan_ = harken::kInvalidDynamicRoutePlanIndex;
    }
private:
    harken::Engine& engine_;
    std::uint32_t index_, count_ = 0;
    std::uint32_t ownedDynamicPlan_;
    std::uint64_t revision_ = 0;
    harken::CommandQueue::BatchReservation reservation_{};
    harken::CommandQueue::PreparedBatchProof proof_;
};

} // namespace harken_api
