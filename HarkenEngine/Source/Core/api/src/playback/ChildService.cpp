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

#include "../action/ActionStop.h"
#include "../container/OrdinarySuccessor.h"
#include "../container/QueueContinuation.h"
#include "ChildService.h"
#include "CompletionRecords.h"
#include "PlaybackCancellation.h"
#include "PlaybackCompletion.h"
#include "PlaybackRetirement.h"
#include "PlaybackTypes.h"

namespace harken_api {

RowStep ServiceActiveFrontier(PlaybackVisit& visit) noexcept {
    auto& engine = visit.engine;
    auto& row = visit.row;
    auto& observedAudioSequence = visit.observedAudioSequence;
    auto& startedRootSound = visit.startedRootSound;

    // A fixed multi-clip source can finish long after its final Start
    // page. Keep the consumer in range for the next loop admission.
    if (engine.controlUpdateQuanta > 1 && IsOrdinaryContainerStart(row))
        visit.requireRollingPublication(UINT64_MAX);
    if (!startedRootSound && row.queueMode &&
        row.queueSignalOnlyNoOverlap &&
        (row.phase == harken::EnginePlayableStartPhase::Filed ||
         row.phase == harken::EnginePlayableStartPhase::Started)) {
        // Signal-only sources have no finite completion boundary to publish.
        // Keep the consumer current while the live source defers selection.
        visit.requireRollingPublication(UINT64_MAX);
    }
    if (!startedRootSound && IsOrdinaryContainerStart(row) && row.activeLeafInstance == 0 &&
        !row.frontierChildService.Valid() &&
        row.controlLifecycle == harken::PlayableControlLifecycle::LogicalComplete) {
        ReleaseAdmissionOccupancyAndRetire(engine, row, observedAudioSequence);
        return RowStep::Next;
    }
    if (!startedRootSound && row.parentService.Valid() && IsOrdinaryContainerStart(row) &&
        row.controlLifecycle == harken::PlayableControlLifecycle::Active) {
        const auto leaf = engine.playableInstances.Classify(row.activeLeafInstance);
        if (leaf.live && (leaf.terminalOutcome.kind == harken::PlayableTerminalKind::RequestedStop ||
            leaf.terminalOutcome.kind == harken::PlayableTerminalKind::ParentCancellation ||
            leaf.terminalOutcome.kind == harken::PlayableTerminalKind::ReplacementReset)) {
            row.controlLifecycle = harken::PlayableControlLifecycle::Cancelling;
            row.controlReason = harken::PlayableControlReason::StopRequested;
            row.phase = harken::EnginePlayableStartPhase::Cancelling;
        }
    }
    if (!startedRootSound && row.frontierChildService.Valid()) {
        auto* child = engine.ResolvePlayableService(row.frontierChildService);
        visit.requireRollingPublication(UINT64_MAX);
        harken::ContainerPlaybackRow playback{};
        const auto frontierParent = IsOrdinaryContainerStart(row)
            ? ResolveOrdinaryChildParent(engine.playableInstances, engine.containerPlayback, row, row.frontierChildService.owner, row.frontierChildService.epoch) : row.ownerInstance;
        const bool completed = engine.containerPlayback.Capture(frontierParent, &playback) &&
            playback.lastConsumedChild == row.frontierChildService.owner &&
            playback.lastConsumedChildEpoch == row.frontierChildService.epoch &&
            playback.lastConsumedOutcomeOrdinal != 0 && playback.activeChild == 0;
        bool childSourcesReleased = row.queueMode;
        if (child != nullptr && completed && row.queueMode) {
            const auto installationCount = std::min<std::size_t>(
                engine.timelineVoiceInstallIdentities.size(), engine.voices.ConstructedSlotCount());
            for (std::size_t index = 0; index < installationCount; ++index) {
                const auto& installation = engine.timelineVoiceInstallIdentities[index];
                if (installation.renderHandle == 0 || engine.voices.ReleaseObserved(installation.releaseObserver)) continue;
                for (std::uint32_t descendantCursor = 0;
                     const auto* descendant = engine.NextOccupiedPlayableService(&descendantCursor);) {
                    if (descendant->rootInstance == installation.rootInstance &&
                        IsPlayableServiceDescendant(engine, *descendant, *child)) childSourcesReleased = false;
                }
            }
        }
        const bool childCompleted = child != nullptr && completed &&
            (IsOrdinaryContainerStart(row) || childSourcesReleased) &&
            child->controlLifecycle >= harken::PlayableControlLifecycle::LogicalComplete &&
            child->controlReason == harken::PlayableControlReason::Natural;
        if (child != nullptr && child->partitionRetiring &&
            row.controlLifecycle == harken::PlayableControlLifecycle::Cancelling) {
            if (row.queueMode && row.queueNaturalEnd && !row.queueFinalSourceTombstoned &&
                !StageFinalQueueOccurrence(visit)) return RowStep::Next;
            row.frontierChildService = {};
            ReleaseAdmissionOccupancyAndRetire(engine, row, observedAudioSequence);
            return RowStep::Next;
        }
        // A one-block child can already be complete at the first observation.
        if (child != nullptr && child->lastAppliedBlockSequence != 0 && IsOrdinaryContainerStart(row) &&
            row.selectionDeltaCount && !row.selectionCommitted && !CommitPlayableSelections(engine, row))
            return RowStep::Next;
        if (child != nullptr && child->lastAppliedBlockSequence != 0 &&
            row.controlLifecycle == harken::PlayableControlLifecycle::Preparing) {
            row.lastAppliedBlockSequence = child->lastAppliedBlockSequence;
            row.controlLifecycle = harken::PlayableControlLifecycle::Active;
            row.phase = harken::EnginePlayableStartPhase::Started;
        }
        if (child != nullptr && !childCompleted) {
            if (child->controlReason != harken::PlayableControlReason::None &&
                child->controlReason != harken::PlayableControlReason::Natural &&
                (row.controlLifecycle == harken::PlayableControlLifecycle::Preparing ||
                 row.controlLifecycle == harken::PlayableControlLifecycle::Active)) {
                row.controlReason = child->controlReason;
                row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
                row.phase = harken::EnginePlayableStartPhase::Cancelling;
            }
            return RowStep::Next;
        }
        if (row.controlLifecycle != harken::PlayableControlLifecycle::Active || !completed) {
            if (!completed && row.controlLifecycle == harken::PlayableControlLifecycle::Active) {
                row.controlReason = harken::PlayableControlReason::StartRefused;
                row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
            }
            row.phase = harken::EnginePlayableStartPhase::Cancelling;
            if (row.queueMode && row.queueNaturalEnd && !row.queueFinalSourceTombstoned &&
                !StageFinalQueueOccurrence(visit)) return RowStep::Next;
            row.frontierChildService = {};
            ReleaseAdmissionOccupancyAndRetire(engine, row, observedAudioSequence);
            return RowStep::Next;
        }
        if (IsOrdinaryContainerStart(row)) {
            if (ContinueContainerLoopIfNeeded(engine, row)) return RowStep::Next;
            row.frontierChildService = {};
            row.controlLifecycle = harken::PlayableControlLifecycle::LogicalComplete;
            row.controlReason = harken::PlayableControlReason::Natural;
            row.pendingFutureCount = 0;
            ReleaseAdmissionOccupancyAndRetire(engine, row, observedAudioSequence);
            return RowStep::Next;
        }
        if (row.HasFeatureArrays() && !TryReleaseOccurrenceAfterFence(engine, row.QueuePayload().queueCurrentOccurrence, observedAudioSequence)) return RowStep::Next;
        if (row.queueNaturalEnd) {
            if (!row.queueFinalSourceTombstoned && !StageFinalQueueOccurrence(visit)) return RowStep::Next;
            if (!PublishNaturalPlayableCompletion(engine, row.ownerInstance, playback.lastConsumedOutcomeOrdinal) ||
                !engine.containerPlayback.MarkLogicalComplete(row.ownerInstance) ||
                (engine.playableInstances.Classify(row.ownerInstance).parent != 0 &&
                 !ConsumeNaturalContainerChild(engine,
                     engine.playableInstances.Classify(row.ownerInstance).parent, row.ownerInstance))) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return RowStep::Next;
            }
            const bool deferRetirementForTest =
                engine.queueNaturalEndRetirementHookForTest != nullptr &&
                engine.queueNaturalEndRetirementHookForTest(engine, row);
            row.frontierChildService = {};
            row.phase = harken::EnginePlayableStartPhase::Started;
            row.controlLifecycle = harken::PlayableControlLifecycle::LogicalComplete;
            row.controlReason = harken::PlayableControlReason::Natural;
            row.pendingFutureCount = 0;
            if (!deferRetirementForTest) {
                ReleaseAdmissionOccupancyAndRetire(
                    engine, row, observedAudioSequence);
            }
            return RowStep::Next;
        }
        if (row.scheduleTerminalChild != nullptr) {
            const auto& record = *row.scheduleTerminalChild;
            if (!record.logicalComplete || !record.resourcesReleased || !record.naturalClipDeadline.Empty() ||
                !record.sourceExits.empty())
                return RowStep::Next;
            if (!harken::Engine::SameSelectionServiceReference(record.service, row.frontierChildService) ||
                record.outcome.kind != harken::PlayableTerminalKind::NaturalCompletion) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return RowStep::Next;
            }
        }
        harken::PlayableWorldViewV1 world{};
        const harken::ContainerProgramViewV3* program = nullptr;
        const auto resolved = ResolveQueueProgram(engine, row, &world, &program);
        const auto status = resolved == QueueProgramResolveStatus::Ok && program != nullptr
            ? StartSignalOnlyNoOverlapSuccessor(engine, world, *program, row)
            : QueueContinuationPrepareStatus::Failed;
        if (status == QueueContinuationPrepareStatus::Prepared || status == QueueContinuationPrepareStatus::Deferred)
            return RowStep::Next;
        if (status == QueueContinuationPrepareStatus::NaturalEnd) {
            row.queueNaturalEnd = true;
            row.pendingFutureCount = 0;
            return RowStep::Next;
        }
        row.frontierChildService = {};
                row.controlReason = harken::PlayableControlReason::StartRefused;
        row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
        row.phase = harken::EnginePlayableStartPhase::Cancelling;
        ReleaseAdmissionOccupancyAndRetire(engine, row, observedAudioSequence);
        return RowStep::Next;
    }
    return RowStep::Proceed;
}

} // namespace harken_api
