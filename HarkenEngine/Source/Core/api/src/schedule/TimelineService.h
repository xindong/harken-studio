#pragma once

#include "../BusEffectSettings.h"
#include "../PackLogicStore.h"
#include "../PlayableRuntime.h"
#include "../PreparedSingleCurrentOriginBundle.h"
#include "../TopologySlotPlan.h"
#include "../action/EntryState.h"
#include "../playback/PlayableServiceRow.h"
#include "../playback/ServiceStorage.h"
#include "harken/core/CommandQueue.h"
#include "harken/core/OriginalImmediateLaneConditionalProjection.h"
#include "harken/core/PackComposition.h"
#include "harken/core/PrivateSelectedQueueFutureCalendar.h"
#include "harken/core/QueueRuntime.h"
#include "harken/core/ScheduledTransactionPool.h"
#include "harken/core/VariableControlRuntime.h"
#include "harken/param/BindingTable.h"
#include "harken/param/EffectParamTargetStore.h"
#include "harken/param/MeterProbe.h"
#include "harken/param/ParamSystem.h"
#include "harken/param/VariableService.h"
#include "harken/render/OriginalSourceSubmission.h"

namespace harken {
class TimelineServiceCoordinator {
public:
    using AfterFreshPrepareHook = void (*)(void*);

    explicit TimelineServiceCoordinator(Engine& engine) : engine_(engine) {}

    void Service();
    void SetAfterFreshPrepareHookForTests(AfterFreshPrepareHook hook,
                                          void* context) {
        afterFreshPrepareHook_.store(hook, std::memory_order_release);
        afterFreshPrepareHookContext_.store(context, std::memory_order_release);
    }
    std::uint32_t MaterializationHighWater() const {
        return materializationHighWater_;
    }
    std::uint64_t MaterializationsPacedByBudget() const {
        return materializationsPacedByBudget_;
    }
    void SetDeferredMaterializationBudgetForTests(std::uint32_t budget) {
        deferredMaterializationBudgetForTests_ = budget;
    }

private:
    Engine& engine_;
    std::atomic<AfterFreshPrepareHook> afterFreshPrepareHook_{nullptr};
    std::atomic<void*> afterFreshPrepareHookContext_{nullptr};
    std::uint64_t budgetQuantumStamp_ = UINT64_MAX;
    std::uint64_t fixedPlayQuotaQuantum_ = UINT64_MAX;
    bool fixedPlayBeforeDeadlineUsed_ = false;
    std::uint32_t expiredActionsUsed_ = 0;
    std::uint32_t deferredMaterializationBudgetForTests_ = 0;
    std::uint32_t materializationsUsed_ = 0;
    std::uint32_t materializationHighWater_ = 0;
    std::uint64_t materializationsPacedByBudget_ = 0;
    bool budgetPacedForStamp_ = false;
};

struct Engine;

// Logic-side target admission; output targets share the existing per-slot facts
// lifecycle and are seeded before the first parameter publication.
bool VoiceVolumeTargetConvertible(const Engine& engine, VnVoiceHandle render,
                                  float voiceDb) noexcept;
bool MakeVariableParamCommand(const Engine& engine,
                              const ParamCommit& commit,
                              CommandRecord* out);
bool MakeVariableEffectParamCommand(
    const Engine& engine, EffectParamTargetStore::Scope scope,
    std::uint64_t objectId, std::uint32_t slot,
    std::uint32_t paramIndex, float value, std::uint32_t effectType,
    CommandRecord* out, std::uint32_t transitionMs = 0,
    VariableToneBandValues* outToneBand = nullptr);
float VariableBusWireValue(const Engine& engine, std::uint32_t busIndex,
                           float resolvedDb, std::uint32_t targetId);
} // namespace harken
