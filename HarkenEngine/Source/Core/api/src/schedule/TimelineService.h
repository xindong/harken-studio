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
namespace detail { class ActionTimelineWorker; }

class TimelineServiceCoordinator {
public:
#if defined(HARKEN_TEST_CORE_INJECTION)
    using AfterFreshPrepareHook = void (*)(void*);
#endif

    explicit TimelineServiceCoordinator(Engine& engine) : engine_(engine) {}

    void Service();
    void InvalidatePublication() noexcept;
    void ResetPublication() noexcept;
    void RequestPublication(std::uint64_t through) noexcept;
    void PublishRequestedPages(std::uint64_t through = 0) noexcept;
#if defined(HARKEN_TEST_CORE_INJECTION)
    void SetAfterFreshPrepareHookForTests(AfterFreshPrepareHook hook,
                                          void* context) {
        afterFreshPrepareHook_.store(hook, std::memory_order_release);
        afterFreshPrepareHookContext_.store(context, std::memory_order_release);
    }
#endif
    std::uint32_t MaterializationHighWater() const {
        return materializationHighWater_;
    }
    std::uint64_t MaterializationsPacedByBudget() const {
        return materializationsPacedByBudget_;
    }
#if defined(HARKEN_TEST_CORE_INJECTION)
    void SetDeferredMaterializationBudgetForTests(std::uint32_t budget) {
        deferredMaterializationBudgetForTests_ = budget;
    }
#endif

private:
    friend class detail::ActionTimelineWorker;
    bool PublicationCurrent() const noexcept;
    void PublishPrefix() noexcept;
    void PublishOffer(std::uint64_t through) noexcept;

    Engine& engine_;
    // A request survives a blocked pass. Only the control operation that
    // collected the owners' blockers can extend its checked prefix.
    struct PublicationPass {
        TransportEpoch epoch = 0;
        std::uint64_t window = 0;
        std::uint64_t observed = 0;
        std::uint64_t blocker = UINT64_MAX;
        std::uint64_t desired = 0;
    } pass_;
    std::uint64_t publicationRevision_ = 0;
    std::uint64_t requestedThrough_ = 0;
    bool needsService_ = false;
#if defined(HARKEN_TEST_CORE_INJECTION)
    std::atomic<AfterFreshPrepareHook> afterFreshPrepareHook_{nullptr};
    std::atomic<void*> afterFreshPrepareHookContext_{nullptr};
#endif
    std::uint64_t budgetQuantumStamp_ = UINT64_MAX;
    std::uint64_t fixedPlayQuotaQuantum_ = UINT64_MAX;
    bool fixedPlayBeforeDeadlineUsed_ = false;
    std::uint32_t expiredActionsUsed_ = 0;
#if defined(HARKEN_TEST_CORE_INJECTION)
    std::uint32_t deferredMaterializationBudgetForTests_ = 0;
#endif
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
