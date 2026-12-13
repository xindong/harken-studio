#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../Engine.h"
#include "../playback/ChildHandoff.h"
#include "../container/RandomSequencePlayback.h"
#include "../BusBindingSourceStamp.h"
#include "../CallbackByteSource.h"
#include "../EngineNativeBackingEnvelope.h"
#include <map>
#include <optional>
#include "../RealDeviceInitStage.h"
#include "../ActionAdmission.h"
#include "../PackVariablePublication.h"
#include "../MonitorSeam.h"
#include "../MonitorRequestObservation.h"
#include "../RemoteSeam.h"
#include "../PlayableRuntime.h"
#include "../TopologySlotPlan.h"
#include "../HarkenApiInternal.h"
#include "../TimelineCapacityOverrideForTest.h"
#include "../PrivateVcPageCohortFaultForTest.h"
#include "harken/core/ClockKernel.h"
#include "harken/core/CurrentWorldArtifact.h"
#include "harken/core/CurrentWorldCodec.h"
#include "harken/core/detail/CurrentWorldValidation.h"
#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/AllocGuard.h"
#include "harken/core/MediaContentRevision.h"
#include "harken/core/PcmRegistration.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/core/TimelineRuntimeInstall.h"
#include "harken/core/VariableControlGrid.h"
#include "harken/abi/TimelineStopContract.h"
#include "harken/core/MonitorLifecycleSink.h"
#include "harken/core/Utf8Path.h"
#include "harken/core/MonitorLifecycleSink.h"
#include "harken/media/PackFormat.h"
#include "harken/media/PackLogicImage.h"
#include "harken/media/ExternalMediaRoot.h"
#include "../ResidentPackDirectory.h"
#include "../TraceRuntimeMediaSource.h"
#include "harken/media/CanonicalAttenuationFingerprint.h"
#include "harken/core/PackComposition.h"
#include "harken/core/PlayablePropertyRuntime.h"
#include "harken/BusDefinitionFingerprintValue.h"
#include "harken/render/DynamicRoute.h"
#include "harken/render/BusActivityPlan.h"
#include "harken/core/ResamplerAdvance.h"
#include "harken/core/PackReadinessContract.h"
#include "harken/render/BuiltinEffects.h"
#include "harken/render/EffectRegistry.h"
#include "harken/dsp/GainRamp.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include "harken/core/StreamServiceWake.h"
#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>
#include <map>

#include "../container/MusicPlayback.h"
#include "../container/QueueSettlement.h"
#include "../container/VariableControlSettlement.h"
#include "ChildService.h"
#include "MemberObservation.h"
#include "PlaybackCoordinator.h"
#include "PlaybackLifecycle.h"
#include "PlaybackOperations.h"
#include "PlaybackPhase.h"
#include "PlaybackTypes.h"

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
