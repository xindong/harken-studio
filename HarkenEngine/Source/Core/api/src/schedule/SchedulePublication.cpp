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

#include "../container/OrdinarySuccessor.h"
#include "../container/QueueContinuation.h"
#include "../container/TrackPlayback.h"
#include "../playback/CompletionRecords.h"
#include "../playback/PlaybackCoordinator.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/PlaybackTypes.h"
#include "../playback/SharedStart.h"
#include "../playback/VoicePublication.h"
#include "SchedulePublication.h"
#include "TimelineWorker.h"

namespace harken_api {

// Leave most of the writable timeline available for other events. Measure
// from audio time, not the published cutoff: several looping voices must
// never advance one another's lookahead on successive control updates.
std::uint64_t HandoffPreparationLimit(const harken::Engine& engine, std::uint64_t start) noexcept {
    const auto block = static_cast<std::uint64_t>(engine.config.blockFrames);
    const auto rendered = engine.mixer.BlocksRendered();
    if (!block || rendered > UINT64_MAX / block) return 0;
    const auto clock = rendered * block;
    // A short selection must retain its normal opportunity for Stop or Reset.
    const auto runway = harken::detail::HandoffReserve(engine);
    if (clock <= start || clock - start < 2u * runway) return 0;
    const auto* worker = harken::detail::TimelineWorkerFor(engine);
    // During burst pulls, prepare successors before the ordinary publication
    // interval. Reserve a control turn for the arm acknowledgement.
    const auto preparation = worker && worker->Burst()
        ? engine.config.scheduleHorizonFrames * 7 / 8 : runway;
    const auto lead = harken::detail::HandoffArmLead(engine) + preparation;
    return std::min(engine.timelinePool.WindowEndFrame(), clock + std::min(UINT64_MAX - clock, lead));
}

bool ScheduleSourcePreparationHorizon(harken::Engine& engine, std::uint64_t* horizon) noexcept {
    const auto block = static_cast<std::uint64_t>(engine.config.blockFrames);
    const auto rate = static_cast<std::uint64_t>(engine.config.mixRate.SampleRate());
    const auto milliseconds = static_cast<std::uint64_t>(engine.config.prebufferMs);
    if (horizon == nullptr || block == 0 || rate == 0 || milliseconds > (UINT64_MAX - 999u) / rate)
        return false;
    const auto lead = (milliseconds * rate + 999u) / 1000u;
    const auto floor = QueueEarliestContinuationFrame(engine);
    if (lead > UINT64_MAX - floor || floor + lead > UINT64_MAX - (block - 1u)) return false;
    *horizon = ((floor + lead + block - 1u) / block) * block;
    return true;
}

// Answers each new resync serial with one replacement ring prepared at the
// source frame the voice's timeline reaches at the first preparable boundary.
// A boundary past the clip end leaves the voice silent until it ends.
void ServiceStreamResyncs(harken::Engine& engine) noexcept {
    harken::detail::LogicAllocCallScope backgroundAllocation;
    constexpr std::uint64_t kResyncTicketBit = UINT64_C(1) << 63;
    // Keep the preallocated storage but scan only through the last registered owner.
    std::uint32_t nextScanEnd = 0;
    for (std::uint32_t index = 0; index < engine.streamResyncScanEnd; ++index) {
        auto& row = engine.streamResyncs[index];
        if (row.handle == 0) continue;
        harken::VoicePool::StreamResyncView view;
        if (!engine.voices.ReadStreamResync(row.handle, &view)) {
            if (row.token != 0) (void)engine.streamSeekHandoffs.Abandon(row.token);
            if (row.ticket != 0) engine.streamSeekHandoffs.ReleaseTicket(row.ticket);
            row = {};
            continue;
        }
        nextScanEnd = index + 1u;
        if (row.ticket != 0 && (!view.latched || view.serial != row.servedSerial)) {
            engine.streamSeekHandoffs.ReleaseTicket(row.ticket);
            row.ticket = 0;
            row.token = 0;
        }
        if (!view.latched || view.serial == row.servedSerial) continue;
        std::uint64_t frame = 0;
        if (!view.mappable || !ScheduleSourcePreparationHorizon(engine, &frame) ||
            frame < view.timelineAnchor || frame >= view.endFrame) {
            row.servedSerial = view.serial;
            continue;
        }
        const auto target = view.sourceAnchor + static_cast<std::uint64_t>(
            std::llround(static_cast<double>(frame - view.timelineAnchor) * view.ratio));
        std::uint64_t oldRingToken = 0;
        if (target >= row.frameCount) {
            row.servedSerial = view.serial;
            continue;
        }
        if (!engine.voices.CaptureStreamRingToken(row.handle, &oldRingToken) ||
            engine.streams.FreeSlotCount() <= engine.pendingStreamReservations) continue;
        harken::StreamManager::StreamFacts facts{};
        if (!engine.streams.FactsForFileIndex(row.fileIndex, &facts) ||
            facts.contentRevision != row.contentRevision) continue;
        harken::StreamManager::ReplacementRequest request{};
        request.fileIndex = row.fileIndex;
        request.sourceGeneration = facts.sourceGeneration;
        request.contentRevision = row.contentRevision;
        request.targetFrame = target;
        request.loopEndFrame = row.frameCount;
        request.prebufferTargetFrames = row.prebufferFrames;
        request.pendingSlotReservations = engine.pendingStreamReservations;
        harken::StreamManager::PreparedToken preparation;
        if (engine.streams.BeginReplacement(request, &preparation) != VN_OK) continue;
        harken::StreamManager::PreparedStream replacement;
        if (engine.streams.TransferReplacement(preparation, &replacement) != VN_OK) {
            (void)engine.streams.CancelReplacement(preparation);
            continue;
        }
        // Render checks this candidate at its exact scheduled frame and
        // requests a fresh target if preparation misses that boundary.
        auto* ring = replacement.ring;
        const auto ringToken = replacement.ringToken;
        const std::uint64_t ticket = kResyncTicketBit | ++engine.streamResyncTickets;
        std::uint64_t token = 0;
        if (!engine.streamSeekHandoffs.Prepare(ticket, row.handle, oldRingToken, ring, ringToken,
                row.fileIndex, row.contentRevision, target, row.frameCount, row.sampleRate,
                std::min(row.prebufferFrames, ring->capacity), &token)) {
            (void)engine.streams.RetirePreparedSlot(ring, ringToken);
            continue;
        }
        if (!engine.voices.PostStreamResync(row.handle, view.serial, ticket, token, frame)) {
            (void)engine.streamSeekHandoffs.Abandon(token);
            engine.streamSeekHandoffs.ReleaseTicket(ticket);
            continue;
        }
        ring->observationRender.store(row.handle, std::memory_order_release);
        row.servedSerial = view.serial;
        row.scheduledFrame = frame;
        row.ticket = ticket;
        row.token = token;
    }
    engine.streamResyncScanEnd = nextScanEnd;
}

bool ServicePendingScheduleChild(harken::Engine& engine,
    harken::EnginePlayableServiceRow& parent, harken::EngineScheduleAggregateChild& child,
    std::uint64_t* blockingFrame) noexcept {
    if (!child.pendingEntry) return true;
    if (child.service.Valid() || child.lifecycleOwned || child.logicalComplete ||
        child.resourcesReleased || !child.naturalClipDeadline.Empty() || !child.sourceExits.empty()) return false;
    std::uint64_t start = 0, end = UINT64_MAX;
    if (!ResolveScheduleAggregateChildFrames(child, parent.startFrame, &start, &end)) return false;
    for (auto& attempt : engine.actionPlayScratch) {
        if (attempt.pendingScheduleChild != &child) continue;
        if (attempt.storage.phase != harken::EngineFrontierAttemptPhase::CancelPending ||
            FindFrontierAttempt(engine, attempt.continuationScheduleAttempt) != &attempt ||
            !MatchesPendingScheduleEntryParent(engine, attempt, parent)) return false;
        if (parent.scheduleAggregate != nullptr && parent.scheduleAggregate->ordinary != nullptr &&
            parent.scheduleAggregate->ordinary->unpublished == &child) {
            // ServiceCancelledFrontierAttempts owns this rollback for the current update.
            if (blockingFrame != nullptr) *blockingFrame = std::min(*blockingFrame, start);
            return true;
        }
        attempt.pendingScheduleOccurrenceOwnerContext.observedCompletionBlockSequence = engine.mixer.BlocksRendered();
        if (!ReleaseImmediateActionPlay(engine, &attempt, nullptr)) {
            const bool reset = attempt.storage.phase == harken::EngineFrontierAttemptPhase::Free &&
                attempt.storage.ownerLedger.Empty() && attempt.row == nullptr &&
                attempt.pendingScheduleChild == nullptr && attempt.pendingScheduleOccurrence.generation == 0;
            if (!reset) {
                if (engine.runtimeRecreateRequired ||
                    attempt.storage.phase != harken::EngineFrontierAttemptPhase::CancelPending) return false;
                if (blockingFrame != nullptr) *blockingFrame = std::min(*blockingFrame, start);
                return true;
            }
        }
    }
    const bool cancelling = parent.phase == harken::EnginePlayableStartPhase::Cancelling;
    if (!cancelling && child.reason == harken::PlayableControlReason::None &&
        parent.scheduleSourceSyncOwner.Valid() &&
        engine.scheduleSourceServicePhase != harken::EngineScheduleSourceServicePhase::Publishing) {
        if (blockingFrame != nullptr) *blockingFrame = std::min(*blockingFrame, start);
        return true;
    }
    const auto status = cancelling || child.reason != harken::PlayableControlReason::None
        ? PendingScheduleEntryStatus::Failed
        : PreparePendingScheduleVariableEntry(engine, parent, child);
    if (status == PendingScheduleEntryStatus::Published) return !child.pendingEntry;
    if (status == PendingScheduleEntryStatus::Waiting) {
        if (blockingFrame != nullptr) *blockingFrame = std::min(*blockingFrame, start);
        return true;
    }
    harken::PlayableTerminalOutcome outcome{};
    const auto reason = cancelling ? parent.controlReason : harken::PlayableControlReason::StartRefused;
    outcome.kind = reason == harken::PlayableControlReason::StopRequested
        ? harken::PlayableTerminalKind::RequestedStop
        : reason == harken::PlayableControlReason::ContentRevision
            ? harken::PlayableTerminalKind::ReplacementReset : harken::PlayableTerminalKind::Failure;
    outcome.resultCode = cancelling ? VN_OK : VN_BACKPRESSURE;
    outcome.reasonCode = static_cast<std::uint32_t>(reason);
    if (!RecordScheduleAggregateOutcome(child, outcome, reason)) return false;
    child.pendingEntry = false;
    child.resourcesReleased = true;
    (void)ReleaseUnusedNativeEntrySeed(parent, engine.mixer.BlocksRendered());
    return !engine.runtimeRecreateRequired;
}

void YieldSpeculativeLoopSelections(harken::Engine& engine,
                                     const harken::PendingSelectionBatchCommitV1* inputs,
                                     std::uint32_t count, std::uint64_t anchor) noexcept {
    auto* worker = harken::detail::TimelineWorkerFor(engine);
    if (!worker || !worker->Burst()) return;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto* batch = inputs[i].batch;
        if (!batch) continue;
        const auto members = engine.selectionMemory.ReadPendingBatch(*batch).memberCount;
        for (std::uint32_t j = 0; j < members; ++j) {
            const auto target = engine.selectionMemory.ReadPendingBatchMember(*batch, j).delta;
            if (!target.live || target.head) continue;
            if (YieldFutureSelection(engine, target.key, anchor)) return;
        }
    }
}

// VC membership is only checked when a Sound first becomes eligible to sleep.
#if defined(_MSC_VER)
__declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
bool IsCurrentVariableScheduleChild(harken::Engine& engine,
    harken::EnginePlayableServiceRow& parent,
    const harken::EnginePlayableServiceRow& pathChild) noexcept {
    const auto owner = engine.playableInstances.Classify(parent.ownerInstance);
    const auto child = engine.playableInstances.Classify(pathChild.ownerInstance);
    harken::ContainerPlaybackRow playback{};
    harken::VariableControlInstanceSnapshot control{};
    if (parent.root.kind != harken::PlayableKindV1::Container ||
        !parent.InvocationValid() || !parent.HasFeatureArrays() ||
        parent.ownerInstance != parent.rootInstance || !owner.live ||
        owner.kind != harken::PlayableKind::Container || owner.scheduleEpoch != parent.ownerEpoch ||
        !engine.containerPlayback.Capture(parent.ownerInstance, &playback) ||
        playback.expectedScheduleEpoch != parent.ownerEpoch ||
        playback.mode != static_cast<std::uint8_t>(harken::ContainerModeV1::VariableControl) ||
        playback.phase != harken::ContainerPlaybackPhase::Active ||
        !engine.variableControlInstances.Capture(parent.variableControlInstance, &control) ||
        control.rootInstance != parent.rootInstance || control.world != parent.Invocation().worldGeneration ||
        parent.variableControlAcceptedEpoch == 0 ||
        parent.variableControlAcceptedEpoch != owner.scheduleEpoch ||
        control.containerStableId != parent.root.stableId || control.programSemanticFingerprint == 0 ||
        (parent.root.expectedProgramSemanticFingerprint != 0 &&
         parent.root.expectedProgramSemanticFingerprint != control.programSemanticFingerprint) ||
        !child.live || child.scheduleEpoch != pathChild.ownerEpoch || child.parent != parent.ownerInstance ||
        parent.variableControlChildCount > parent.variableControlChildInstances.size() ||
        parent.variableControlChildCount > parent.variableControlChildEpochs.size() ||
        parent.variableControlChildCount > parent.variableControlChildKinds.size()) return false;
    std::uint32_t matches = 0;
    for (std::uint32_t index = 0; index < parent.variableControlChildCount; ++index) {
        if (parent.variableControlChildInstances[index] != pathChild.ownerInstance ||
            parent.variableControlChildEpochs[index] != pathChild.ownerEpoch) continue;
        if (parent.variableControlChildKinds[index] != child.kind) return false;
        ++matches;
    }
    const auto* current = FindDirectScheduleAggregateChild(parent,
        pathChild.ownerInstance, pathChild.ownerEpoch);
    if (matches != 1 || current == nullptr || !current->lifecycleOwned ||
        current->logicalComplete || current->resourcesReleased || current->pendingEntry ||
        !harken::Engine::SameSelectionServiceReference(current->service, PlayableServiceReference(pathChild)))
        return false;
    return true;
}

void ServicePlayableStarts(harken::Engine& engine,
                           std::uint64_t observedAudioSequence,
                           std::uint64_t* blockingFrame,
                           std::uint64_t* requiredPublicationFrame) noexcept {
    // Use the measured control cadence, capped at two publication windows.
    // A single long suspension must not freeze choices far into the future.
    const auto prior = engine.scheduleSourceObservedAudioSequence;
    if (observedAudioSequence > prior) {
        const auto lead = static_cast<std::uint64_t>(engine.timelinePool.PublishLeadQuanta());
        const auto elapsed = observedAudioSequence - prior;
        engine.controlUpdateQuanta = elapsed > 2 * lead ? 0 : elapsed;
    }
    if (engine.scheduleAggregateDue.PreparedCount() != 0) {
        const auto earliest = QueueEarliestContinuationFrame(engine);
        const auto block = static_cast<std::uint64_t>(engine.config.blockFrames);
        const auto through = earliest > UINT64_MAX - block ? UINT64_MAX : earliest + block;
        engine.scheduleAggregateDue.VisitDue({through}, [&](auto identity) noexcept {
            if (identity == engine.CapturePlayableServiceWorkIdentity(identity.slot))
                engine.SetPlayableServiceNeedsWork(engine.playableServices[identity.slot], true);
            else engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }, true);
        if (requiredPublicationFrame != nullptr)
            *requiredPublicationFrame = std::max(*requiredPublicationFrame,
                RollingPlayablePublicationFrame(engine, observedAudioSequence, UINT64_MAX));
    }
    ServiceDueMusicSourceExits(engine, observedAudioSequence);
    if (engine.ordinaryRetiringSourceCount != 0) ServiceOrdinaryRetiringSources(engine);
    if (engine.sourceTerminals.OccupiedCount() != 0)
        ObserveVariableControlMemberCompletion(engine, observedAudioSequence);
    WakeRetiringRootSounds(engine);
    if (!engine.playableServiceWork.Any(harken::RuntimeActivitySet::Dirty)) {
        engine.scheduleSourceObservedAudioSequence = observedAudioSequence;
        return;
    }
    ServiceDirtyPlayableStarts(engine, observedAudioSequence, blockingFrame, requiredPublicationFrame);
}

harken::PlayableStartStatus BuildTimelineVoiceInstallFromCutForExport(
    harken::Engine& engine,
    const harken::ResolvedPlayablePropertyCutViewV1& cut,
    harken::TimelineVoiceInstallDesc* out,
    const harken::PackPartitionLease* leaseOrNull) noexcept {
    return BuildTimelineVoiceInstallFromCut(engine, cut, out, leaseOrNull);
}

harken::PlayableStartStatus CaptureTimelineVoiceInstallFromCutForExport(
    harken::Engine& engine, const harken::ResolvedPlayablePropertyCutViewV1& cut,
    harken::TimelineSemanticTarget finalTarget, harken::CapturedTimelineVoiceInstall* out,
    const harken::PackPartitionLease* leaseOrNull) noexcept {
    return CaptureTimelineVoiceInstallFromCut(engine, cut, leaseOrNull, true, finalTarget, out);
}

VnResult PreflightTimelineVoiceStartForExport(
    const harken::Engine& engine,
    const harken::TimelineVoiceInstallDesc& install) noexcept {
    return PreflightTimelineVoiceStart(engine, install);
}

VnResult PreflightTimelineVoiceStartForExport(
    const harken::Engine& engine,
    const harken::TimelineVoiceInstallInput& input) noexcept {
    return PreflightTimelineVoiceStart(engine, input);
}

TimelineVoiceInstallResult InstallTimelineVoiceStartForExport(
    harken::Engine& engine, const harken::TimelineVoiceInstallDesc& install,
    harken::ProgramGeneration programGeneration, harken::PlayableInstanceHandle parentInstance,
    harken::PlayableInstanceHandle playableRoot) {
    return InstallTimelineVoiceStart(engine, install, programGeneration, 0, parentInstance, playableRoot, nullptr,
                                     nullptr);
}

TimelineVoiceInstallResult InstallTimelineVoiceStartForExport(
    harken::Engine& engine, const harken::TimelineVoiceInstallInput& input,
    harken::ProgramGeneration programGeneration, harken::PlayableInstanceHandle parentInstance,
    harken::PlayableInstanceHandle playableRoot, bool publishOnInstallation, std::uint64_t startFrame) {
    return InstallTimelineVoiceStart(engine, input, programGeneration, startFrame,
        parentInstance, playableRoot, nullptr, nullptr, {}, UINT16_MAX, nullptr,
        nullptr, nullptr, nullptr, nullptr, false, false, false, false, nullptr, {}, false, 0,
        nullptr, publishOnInstallation ? TimelineVoiceInstallPublication::OnInstallation
                                      : TimelineVoiceInstallPublication::Default);
}

} // namespace harken_api
