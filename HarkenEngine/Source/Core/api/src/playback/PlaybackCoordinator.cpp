#include "PlaybackCoordinator.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../container/MusicPlayback.h"
#include "../container/QueueSettlement.h"
#include "../container/VariableControlSettlement.h"
#include "../playback/ChildHandoff.h"
#include "../schedule/NativeTransition.h"
#include "ChildService.h"
#include "FrontierOwnership.h"
#include "MemberObservation.h"
#include "PlaybackLifecycle.h"
#include "PlaybackPhase.h"
#include "PlaybackVisit.h"
#include "ServicePreparation.h"
#include "SharedStart.h"

#include <algorithm>
#include <cstddef>
#include <new>
#include <utility>

namespace harken_api {

void ServiceDirtyPlayableStarts(harken::Engine& engine,
                           std::uint64_t observedAudioSequence,
                           std::uint64_t* blockingFrame,
                           std::uint64_t* requiredPublicationFrame) noexcept {
    const std::uint64_t blockFrames = engine.config.blockFrames;
    engine.scheduleSourceSettlementWork.clear();
    engine.scheduleSourcePublicationWork.clear();
    engine.scheduleSourceObservedAudioSequence = observedAudioSequence;
    engine.scheduleSourceServicePhase = harken::EngineScheduleSourceServicePhase::Collecting;
    harken::EnginePlayableServiceReference repeatedService{}, previousService{};
    std::uint32_t queueSettlementPasses = 0, serviceCursor = 0;
    std::size_t settlementCursor = 0;
    bool collectionComplete = false;
    const auto nextService = [&]() -> harken::EnginePlayableServiceRow* {
        if (repeatedService.Valid()) {
            const auto reference = std::exchange(repeatedService, {});
            if (auto* row = engine.ResolvePlayableService(reference)) return row;
        }
        if (!collectionComplete) {
            while (auto* row = engine.NextPlayableServiceWork(&serviceCursor)) {
                if (!HasSharedScheduleSourceSettlement(engine, *row)) return row;
                const auto reference = PlayableServiceReference(*row);
                // A factory already queued this new generation for publication.
                // It has no old audio completion to settle in this invocation.
                if (std::any_of(engine.scheduleSourcePublicationWork.begin(), engine.scheduleSourcePublicationWork.end(),
                        [&](const auto& existing) { return harken::Engine::SameSelectionServiceReference(existing, reference); }))
                    continue;
                std::size_t depth = 0;
                for (auto parent = row->parentService; parent.Valid() && depth < engine.playableServices.size(); ++depth) {
                    const auto* actual = engine.ResolvePlayableService(parent);
                    if (actual == nullptr) break;
                    parent = actual->parentService;
                }
                try {
                    engine.scheduleSourceSettlementWork.push_back({reference, depth});
                    engine.scheduleSourcePublicationWork.push_back(reference);
                } catch (const std::bad_alloc&) {
                    if (blockingFrame != nullptr) *blockingFrame = std::min(*blockingFrame, row->startFrame);
                    return nullptr;
                }
            }
            collectionComplete = true;
            std::sort(engine.scheduleSourceSettlementWork.begin(), engine.scheduleSourceSettlementWork.end(),
                [](const auto& left, const auto& right) { return left.depth > right.depth; });
            engine.scheduleSourceServicePhase = harken::EngineScheduleSourceServicePhase::Settling;
        }
        while (settlementCursor < engine.scheduleSourceSettlementWork.size()) {
            const auto reference = engine.scheduleSourceSettlementWork[settlementCursor++].service;
            if (auto* row = engine.ResolvePlayableService(reference)) return row;
        }
        return nullptr;
    };
    for (auto* service = nextService(); service != nullptr; service = nextService()) {
        auto& row = *service;
        const auto currentService = PlayableServiceReference(row);
        PlaybackVisit visit{engine, row, observedAudioSequence, blockingFrame,
                            requiredPublicationFrame, blockFrames, repeatedService,
                            previousService, queueSettlementPasses, currentService};
        if (ReconcilePlaybackLifecycle(visit) == RowStep::Next) continue;
        visit.startedRootSound = IsStartedRootSound(row);
        if (ServiceStartedRootSound(engine, row)) continue;
        visit.storageBases = StorageBasesForRow(engine, row);
        if (ReconcileSupersededBanks(visit) == RowStep::Next) continue;
        const PlayableChildObservationRefreshGuard observationRefresh{
            engine, row, row.variableControlInstance.Valid()};
        ReclaimVariableSides(visit);
        const auto retired = RetireVariableRetargets(visit);
        if (retired == RowStep::Abort) return;
        if (retired == RowStep::Next) continue;
        if (ServiceActiveFrontier(visit) == RowStep::Next) continue;
        if (ServiceDiscreteRetarget(visit) == RowStep::Next) continue;
        if (ReconcileRetargetMembership(visit) == RowStep::Next) continue;
        if (ServiceContinuousRetarget(visit) == RowStep::Next) continue;
        if (ReconcileQueueArrival(visit) == RowStep::Next) continue;
        if (SettleTerminalAndAbortedSources(visit) == RowStep::Next) continue;
        if (ServiceQueueContinuation(visit) == RowStep::Next) continue;
        if (PromoteCommittedQueueDecision(visit) == RowStep::Next) continue;
        if (ObservePlaybackMembers(visit) == RowStep::Next) continue;
        (void)ServicePlaybackPhase(visit);
    }
    if (collectionComplete && !engine.runtimeRecreateRequired) {
        engine.scheduleSourceServicePhase = harken::EngineScheduleSourceServicePhase::Publishing;
        PublishSharedScheduleSources(engine, blockingFrame);
    }
    engine.scheduleSourceServicePhase = harken::EngineScheduleSourceServicePhase::Idle;
    engine.scheduleSourceSettlementWork.clear();
    engine.scheduleSourcePublicationWork.clear();
}

} // namespace harken_api
