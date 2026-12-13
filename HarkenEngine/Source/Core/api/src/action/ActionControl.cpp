#include "ActionControl.h"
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

#include "ActionAdmissionPlan.h"
#include "ActionStop.h"
#include "DeferredClaims.h"
#include "StopControl.h"
#include "../control/DiagnosticsSupport.h"
#include "../control/VoiceAdmission.h"
#include "../playback/PlaybackControl.h"
#include "../playback/PlaybackTypes.h"

namespace harken_api {}
using namespace harken_api;
using harken::detail::TraceQuery;
#include "../schedule/TimelineWorker.h"

namespace harken_api::ActionControl {

/* Action surface: designer-authored Step lists fired from game code. All
 * logic thread only; the audio thread never sees an Action. */

static VnResult PostActionObserved(const VnPostActionDesc* desc,
                       VnActionFiringHandle* outFiring,
                       const harken::MonitorRequestContext& request,
                       harken::monitor::RequestObservation* observation,
                       harken::detail::ActionAdmissionValidator validator, const void* context, std::uint64_t ownerPackStableId) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    return harken::detail::PostActionWithValidation(
        desc, outFiring, validator, context, true, request, observation, ownerPackStableId);
}

static VnResult StopActionObserved(VnActionFiringHandle firing,
                             uint32_t fadeMs, const harken::MonitorControlCause& cause) {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
        harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr || engine->callbackFatalSticky) {
            return VN_NOT_INITIALIZED;
        }
        harken::VariableOperationScope variableOperation(engine);
        harken::TraceCallScribe trace =
            TraceStateful(engine, harken::kTraceCallStopActionFiring);
        trace.U32(1).U64(firing).U32(fadeMs);

        VnResult result = VN_DEVICE_ERROR;
        try {
            result = [&]() -> VnResult {
                harken::ActionFiringSnapshot snapshot{};
                if (!engine->actionFirings.Capture(firing, &snapshot)) {
                    return VN_STALE_HANDLE;
                }
                if (snapshot.parent != 0) {
                    return VN_IN_USE;
                }
                if (snapshot.state ==
                        harken::ActionFiringState::TerminalRetained ||
                    snapshot.state == harken::ActionFiringState::Stopping) {
                    return VN_OK;
                }

                std::uint32_t scratchCount = 0;
                std::uint32_t treePlayableCount = 0;
                for (harken::EnginePlayableServiceRow& row :
                     engine->playableServices) {
                    if (row.phase == harken::EnginePlayableStartPhase::Free) {
                        continue;
                    }

                    const bool treeCancellation =
                        !row.parentService.Valid() && !row.partitionRetiring &&
                        engine->actionFirings.BelongsToTree(
                            firing, row.Invocation().actionFiring);
                    harken::PlayableRetirementObserver observer{};
                    if (!row.parentService.Valid()) observer = row.Invocation().pendingStopRetirement;
                    const bool treeObserver =
                        (observer.actionFiring != 0 ||
                         engine->playableInstances.CaptureRetirementObserver(
                            row.rootInstance, &observer)) &&
                        engine->actionFirings.BelongsToTree(
                            firing, observer.actionFiring);
                    if (!treeCancellation && !treeObserver) {
                        continue;
                    }
                    if (scratchCount >=
                        engine->actionStopScratch.size()) {
                        return VN_DEVICE_ERROR;
                    }
                    harken::EngineActionStopScratch& scratch =
                        engine->actionStopScratch[scratchCount++];
                    scratch = {};
                    scratch.row = &row;
                    scratch.retirementObserver = observer;
                    scratch.treeCancellation = treeCancellation;
                    scratch.treeObserver = treeObserver;
                    treePlayableCount += treeCancellation ? 1u : 0u;
                }

                std::uint32_t reportedTreePlayableCount = 0;
                if (!engine->actionFirings.TreeLivePlayableCount(
                        firing, &reportedTreePlayableCount) ||
                    reportedTreePlayableCount != treePlayableCount) {
                    return VN_DEVICE_ERROR;
                }

                std::uint32_t requiredCancellationCount = 0;
                std::uint32_t totalCommandCount = 0;
                for (std::uint32_t index = 0; index < scratchCount;
                     ++index) {
                    harken::EngineActionStopScratch& scratch =
                        engine->actionStopScratch[index];
                    if (!scratch.treeCancellation ||
                        scratch.row == nullptr) {
                        continue;
                    }
                    std::uint32_t commandCount = 0;
                    bool cancellationRequired = false;
                    const harken::PlayableControlStatus status =
                        harken::BeginPlayableCancellation(
                            *engine, scratch.row->rootInstance, fadeMs,
                            harken::PlayableCancellationIntent::Stop, true,
                            &commandCount, true,
                            &cancellationRequired);
                    if (status ==
                        harken::PlayableControlStatus::Backpressure) {
                        return VN_BACKPRESSURE;
                    }
                    if (status != harken::PlayableControlStatus::Ok ||
                        totalCommandCount > UINT32_MAX - commandCount) {
                        return VN_DEVICE_ERROR;
                    }
                    scratch.commandCount = commandCount;
                    scratch.treeCancellationRequired =
                        cancellationRequired;
                    totalCommandCount += commandCount;
                    requiredCancellationCount +=
                        cancellationRequired ? 1u : 0u;
                }
                if (!engine->playableInstances.CanBumpScheduleEpochs(
                        requiredCancellationCount) ||
                    !AdmitCommandBatch(*engine, totalCommandCount)) {
                    engine->commands.NoteBackpressure();
                    return VN_BACKPRESSURE;
                }

                bool invariantFailed = false;
                for (auto& operation : engine->authoredStopRoots) {
                    if (operation.committed && operation.operation &&
                        engine->actionFirings.BelongsToTree(
                            firing, operation.operation->Identity().actionFiring)) {
                        CancelAuthoredStopOperation(*engine, operation);
                    }
                }
                for (std::uint32_t index = 0; index < scratchCount;
                     ++index) {
                    harken::EngineActionStopScratch& scratch =
                        engine->actionStopScratch[index];
                    if (scratch.treeObserver) {
                        auto& pending = scratch.row->Invocation().pendingStopRetirement;
                        if (!scratch.row->parentService.Valid() &&
                            pending.actionFiring == scratch.retirementObserver.actionFiring &&
                            pending.actionExecutionOrdinal == scratch.retirementObserver.actionExecutionOrdinal) {
                            pending = {};
                        } else if (!engine->playableInstances.DetachRetirementObserver(
                            scratch.row->rootInstance,
                            scratch.retirementObserver)) {
                            invariantFailed = true;
                        }
                    }
                }
                for (auto& operation : engine->authoredStopRoots) {
                    if (operation.committed && operation.operation && operation.cancellation.Valid() &&
                        engine->actionFirings.BelongsToTree(
                            firing, operation.operation->Identity().actionFiring)) {
                        (void)engine->playableInstances.CancelDelayedCancellation(&operation.cancellation);
                    }
                }
                for (std::uint32_t index = 0; index < scratchCount;
                     ++index) {
                    harken::EngineActionStopScratch& scratch =
                        engine->actionStopScratch[index];
                    if (!scratch.treeCancellation ||
                        !scratch.treeCancellationRequired) {
                        continue;
                    }
                    const harken::PlayableControlStatus status =
                        harken::BeginPlayableCancellation(
                            *engine, scratch.row->rootInstance, fadeMs,
                            harken::PlayableCancellationIntent::Stop, false,
                            nullptr, true, nullptr, false, false, cause);
                    if (status != harken::PlayableControlStatus::Ok) {
                        invariantFailed = true;
                    }
                }
                if (!engine->actionFirings.MarkTreeStopping(
                        firing,
                        harken::ActionTerminalReason::StopRequested, cause)) {
                    invariantFailed = true;
                }
                if (!harken::CancelActionDeferredTree(*engine, firing)) {
                    invariantFailed = true;
                }
                if (invariantFailed) {
                    engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    return VN_RUNTIME_RECREATE_REQUIRED;
                }
                return VN_OK;
            }();
        } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
            result = VN_DEVICE_ERROR;
        }
        trace.U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result)));
        return result;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }
}

static VnResult StopAllObserved(uint32_t fadeMs, const harken::MonitorControlCause& cause) {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
        harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr || engine->callbackFatalSticky) {
            return VN_NOT_INITIALIZED;
        }
        harken::VariableOperationScope variableOperation(engine);
        TraceStateful(engine, harken::kTraceCallStopAll).U32(fadeMs);
        return StopAllCore(*engine, fadeMs, cause);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }
}

VnResult QueryActionFiring(VnActionFiringHandle firing,
                              VnActionFiringInfo* outInfo) {
        if (outInfo == nullptr ||
            outInfo->structSize != sizeof(VnActionFiringInfo)) {
            return VN_INVALID_ARG;
        }
        ResetActionFiringInfo(outInfo);
        harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr || engine->callbackFatalSticky) {
            return VN_NOT_INITIALIZED;
        }
        harken::TraceCallScribe trace =
            TraceQuery(engine, harken::kTraceCallQueryActionFiring);
        trace.U32(1).U64(firing).U32(sizeof(VnActionFiringInfo));

        VnResult result = VN_DEVICE_ERROR;
        try {
            result = [&]() -> VnResult {
                harken::ActionFiringSnapshot snapshot{};
                if (!engine->actionFirings.Capture(firing, &snapshot)) {
                    return VN_STALE_HANDLE;
                }
                outInfo->state =
                    static_cast<std::uint32_t>(snapshot.state);
                outInfo->outcome =
                    static_cast<std::uint32_t>(snapshot.outcome);
                outInfo->terminalReason =
                    static_cast<std::uint32_t>(snapshot.terminalReason);
                outInfo->actionId = snapshot.actionId;
                outInfo->worldGeneration = snapshot.worldGeneration;
                outInfo->acceptedLogicSequence =
                    snapshot.acceptedLogicSequence;
                outInfo->parentFiring = snapshot.parent;
                outInfo->directStepCount = snapshot.directStepCount;
                outInfo->directStepTerminalCount =
                    snapshot.directStepTerminalCount;
                outInfo->childFiringCount = snapshot.childFiringCount;
                outInfo->livePlayableCount = snapshot.livePlayableCount;
                return VN_OK;
            }();
        } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
            ResetActionFiringInfo(outInfo);
            result = VN_DEVICE_ERROR;
        }
        trace.U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result)))
            .U32(outInfo->structSize)
            .U32(outInfo->state)
            .U32(outInfo->outcome)
            .U32(outInfo->terminalReason)
            .ObjectId(outInfo->actionId)
            .U64(outInfo->worldGeneration)
            .U64(outInfo->acceptedLogicSequence)
            .U64(outInfo->parentFiring)
            .U32(outInfo->directStepCount)
            .U32(outInfo->directStepTerminalCount)
            .U32(outInfo->childFiringCount)
            .U32(outInfo->livePlayableCount);
        return result;
}

VnResult SeekActionFiring(const VnActionSeekDescV1* desc,
                             VnActionSeekTicket* outTicket) {
        if (outTicket != nullptr) {
            *outTicket = 0;
        }
        if (desc == nullptr || outTicket == nullptr ||
            desc->structSize != sizeof(VnActionSeekDescV1) ||
            desc->flags != 0 || desc->reserved0 != 0 || desc->firing == 0 ||
            !std::isfinite(desc->positionMs) ||
            (desc->mode != VN_ACTION_SEEK_ABSOLUTE &&
             desc->mode != VN_ACTION_SEEK_RELATIVE)) {
            return VN_INVALID_ARG;
        }
        if (desc->mode == VN_ACTION_SEEK_ABSOLUTE &&
            desc->positionMs < 0.0) {
            return VN_INVALID_ARG;
        }
        if (harken::detail::CanonicalSetMutationBlocked()) return VN_IN_USE;
        harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr || engine->callbackFatalSticky) {
            return VN_NOT_INITIALIZED;
        }
        harken::VariableOperationScope variableOperation(engine);
        harken::TraceCallScribe trace =
            TraceStateful(engine, harken::kTraceCallSeekActionFiring);
        trace.U32(1)
            .U32(desc->structSize)
            .U32(desc->flags)
            .U64(desc->firing)
            .F64(desc->positionMs)
            .U32(desc->mode)
            .U32(desc->reserved0);

        VnResult result = VN_DEVICE_ERROR;
        try {
            result = [&]() -> VnResult {
        harken::ActionFiringSnapshot firing{};
        if (!engine->actionFirings.Capture(desc->firing, &firing)) {
            return VN_STALE_HANDLE;
        }
        if (firing.parent != 0) return VN_IN_USE;
        if (firing.state != harken::ActionFiringState::Active) {
            return VN_STALE_HANDLE;
        }
        std::uint32_t deferredCount = 0;
        if (!engine->actionFirings.TreeOwnedDeferredCount(
                desc->firing, &deferredCount)) {
            return VN_STALE_HANDLE;
        }
        if (deferredCount != 0) return VN_CAPABILITY_UNAVAILABLE;
        if (engine->actionSeeks.HasOutstanding(desc->firing)) {
            return VN_IN_USE;
        }

        std::uint32_t targetCount = 0;
        for (const harken::EnginePlayableServiceRow& row :
             engine->playableServices) {
            if (row.phase == harken::EnginePlayableStartPhase::Free ||
                !row.InvocationValid() ||
                !engine->actionFirings.BelongsToTree(
                    desc->firing, row.Invocation().actionFiring)) {
                continue;
            }
            if (row.parentService.Valid() ||
                row.root.kind != harken::PlayableKindV1::Sound ||
                row.selectionCount != 0 || row.queueMode ||
                row.phase != harken::EnginePlayableStartPhase::Started ||
                row.controlLifecycle !=
                    harken::PlayableControlLifecycle::Active ||
                row.renderHandle == 0) {
                return VN_CAPABILITY_UNAVAILABLE;
            }
            if (!engine->voices.IsAlive(row.renderHandle)) {
                return VN_STALE_HANDLE;
            }
            if (targetCount >= engine->actionSeekCommandScratch.size()) {
                return VN_DEVICE_ERROR;
            }
            if (engine->actionSeekPreparationScratch.size() == targetCount)
                engine->actionSeekPreparationScratch.emplace_back();
            harken::EngineActionSeekPreparation& preparation =
                engine->actionSeekPreparationScratch[targetCount];
            preparation = {};
            std::uint32_t sourceSampleRate = 0;
            std::uint64_t sourceFrameCount = 0;
            const RetainedTimelineVoiceInstallBorrow install{*engine, row};
            if (install.Status() != VN_OK) return install.Status();
            const auto& voice = *install.Input().facts;
            if (voice.streamed) {
                if (desc->mode != VN_ACTION_SEEK_ABSOLUTE ||
                    voice.loopCount != 1u) {
                    return VN_CAPABILITY_UNAVAILABLE;
                }
                harken::StreamManager::StreamFacts facts{};
                std::uint64_t oldRingToken = 0;
                if (!engine->streams.FactsForFileIndex(
                        voice.streamFileIndex, &facts) ||
                    facts.contentRevision !=
                        voice.streamContentRevision ||
                    facts.sampleRate != voice.streamSampleRate ||
                    facts.channelCount != voice.streamChannelCount ||
                    facts.frameCount != voice.streamFrameCount ||
                    !engine->voices.CaptureStreamRingToken(
                        row.renderHandle, &oldRingToken)) {
                    return VN_STALE_HANDLE;
                }
                preparation.streamed = true;
                preparation.streamFileIndex = facts.fileIndex;
                preparation.streamContentRevision = facts.contentRevision;
                preparation.expectedOldRingToken = oldRingToken;
                preparation.sourceFrameCount = facts.frameCount;
                preparation.sourceSampleRate = facts.sampleRate;
                sourceSampleRate = facts.sampleRate;
                sourceFrameCount = facts.frameCount;
            } else {
                harken::PCMView media = voice.capturedMedia;
                if (!media.Valid() &&
                    row.Invocation().packLease.leaseToken != 0) {
                    if (engine->packs.LookupExactClosure(
                            row.Invocation().packLease.resourceClosureToken,
                            row.leaf.stableId, engine->registry, &media) !=
                        VN_OK) {
                        return VN_STALE_HANDLE;
                    }
                } else if (!media.Valid()) {
                    media = engine->registry.Lookup(row.leaf.stableId);
                }
                if (!media.Valid() ||
                    media.contentRevision != (voice.capturedMedia.Valid() ?
                        voice.capturedMedia.contentRevision : row.leaf.contentRevision)) {
                    return VN_STALE_HANDLE;
                }
                sourceSampleRate = media.sampleRate;
                sourceFrameCount = media.frames;
            }
            if (sourceSampleRate == 0 || sourceFrameCount == 0) {
                return VN_DEVICE_ERROR;
            }

            const long double framesExact =
                static_cast<long double>(desc->positionMs) *
                static_cast<long double>(sourceSampleRate) / 1000.0L;
            const long double roundedMagnitude =
                std::floor(std::fabs(framesExact) + 0.5L);
            // INT64_MAX can round to 2^63 in floating point; use the exact bound.
            if (!std::isfinite(roundedMagnitude) ||
                roundedMagnitude >= std::ldexp(1.0L, 63)) {
                return VN_INVALID_ARG;
            }
            if (desc->mode == VN_ACTION_SEEK_ABSOLUTE) {
                const long double durationMs =
                    static_cast<long double>(sourceFrameCount) * 1000.0L /
                    static_cast<long double>(sourceSampleRate);
                if (static_cast<long double>(desc->positionMs) > durationMs) {
                    return VN_INVALID_ARG;
                }
            }
            const auto rounded = static_cast<std::int64_t>(roundedMagnitude);
            const std::int64_t frameValue =
                desc->positionMs < 0.0 ? -rounded : rounded;

            harken::CommandRecord& command =
                engine->actionSeekCommandScratch[targetCount];
            command = {};
            command.opcode = harken::kOpcodeSeekVoice;
            command.payload.seekVoice.handle = row.renderHandle;
            command.payload.seekVoice.frameValue = frameValue;
            command.payload.seekVoice.mode = desc->mode;
            command.payload.seekVoice.batchOrdinal = targetCount;
            command.payload.seekVoice.streamHandoffToken = 0;
            ++targetCount;
        }
        if (targetCount == 0) return VN_NO_VOICE;
        if (targetCount > engine->mixer.MaxCommandsPerQuantum()) {
            return VN_CAPABILITY_UNAVAILABLE;
        }
        if (!AdmitCommandBatch(*engine, targetCount)) {
            engine->commands.NoteBackpressure();
            return VN_BACKPRESSURE;
        }

        harken::CommandQueue::BatchReservation reservation{};
        if (!engine->commands.ReserveBatch(targetCount, &reservation)) {
            return VN_BACKPRESSURE;
        }
        harken::LogicCommitSequence sequence = 0;
        if (engine->logicCommits.TryIssue(&sequence) !=
            harken::LogicCommitCoordinator::IssueStatus::Issued) {
            engine->commands.CancelReservedBatch(&reservation);
            return VN_RUNTIME_RECREATE_REQUIRED;
        }
        VnActionSeekTicket ticket = 0;
        if (!engine->actionSeeks.Prepare(desc->firing, targetCount, sequence,
                                         &ticket)) {
            engine->commands.CancelReservedBatch(&reservation);
            return VN_NO_VOICE;
        }
        const auto rollbackHandoffs = [&]() noexcept {
            for (std::uint32_t index = 0; index < targetCount; ++index) {
                const std::uint64_t token = engine->actionSeekCommandScratch[
                    index].payload.seekVoice.streamHandoffToken;
                if (token != 0) {
                    (void)engine->streamSeekHandoffs.Abandon(token);
                    engine->actionSeekCommandScratch[index]
                        .payload.seekVoice.streamHandoffToken = 0;
                }
            }
        };
        for (std::uint32_t index = 0; index < targetCount; ++index) {
            auto& seek =
                engine->actionSeekCommandScratch[index].payload.seekVoice;
            seek.ticket = ticket;
            seek.batchCommandCount = targetCount;
            const harken::EngineActionSeekPreparation& preparation =
                engine->actionSeekPreparationScratch[index];
            if (!preparation.streamed) continue;

            const std::uint64_t prebufferFrames64 =
                (static_cast<std::uint64_t>(engine->config.prebufferMs) *
                     preparation.sourceSampleRate +
                 999u) /
                1000u;
            const std::uint32_t prebufferFrames =
                static_cast<std::uint32_t>(std::min<std::uint64_t>(
                    prebufferFrames64,
                    (std::numeric_limits<std::uint32_t>::max)()));
            std::uint32_t streamSlot = UINT32_MAX;
            harken::StreamRing* replacementRing = nullptr;
            std::uint64_t replacementRingToken = 0;
            const VnResult prepared =
                engine->streams.FreeSlotCount() <=
                        engine->pendingStreamReservations
                    ? VN_BACKPRESSURE
                    : engine->streams.PrepareSeekSlot(
                          preparation.streamFileIndex,
                          preparation.streamContentRevision,
                          static_cast<std::uint64_t>(seek.frameValue),
                          prebufferFrames, &streamSlot, &replacementRing,
                          &replacementRingToken);
            if (prepared != VN_OK) {
                rollbackHandoffs();
                engine->commands.CancelReservedBatch(&reservation);
                (void)engine->actionSeeks.Abandon(ticket);
                if (prepared == VN_BACKPRESSURE) {
                    engine->commands.NoteBackpressure();
                }
                return prepared;
            }
            std::uint64_t handoffToken = 0;
            if (!engine->streamSeekHandoffs.Prepare(
                    ticket, seek.handle,
                    preparation.expectedOldRingToken, replacementRing,
                    replacementRingToken, preparation.streamFileIndex,
                    preparation.streamContentRevision,
                    static_cast<std::uint64_t>(seek.frameValue),
                    preparation.sourceFrameCount,
                    preparation.sourceSampleRate,
                    std::min(prebufferFrames, replacementRing->capacity),
                    &handoffToken)) {
                (void)engine->streams.RetirePreparedSlot(
                    replacementRing, replacementRingToken);
                rollbackHandoffs();
                engine->commands.CancelReservedBatch(&reservation);
                (void)engine->actionSeeks.Abandon(ticket);
                return VN_BACKPRESSURE;
            }
            seek.streamHandoffToken = handoffToken;
        }
        if (!engine->actionSeeks.Commit(ticket)) {
            rollbackHandoffs();
            engine->commands.CancelReservedBatch(&reservation);
            (void)engine->actionSeeks.Abandon(ticket);
            return VN_DEVICE_ERROR;
        }
        engine->commands.CommitPreparedBatch(
            &reservation, engine->actionSeekCommandScratch.data());
        *outTicket = ticket;
        return VN_OK;
            }();
        } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
            result = VN_DEVICE_ERROR;
        }
        trace.U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result))).U64(*outTicket);
        return result;
}

VnResult QueryActionSeek(VnActionSeekTicket ticket,
                            VnActionSeekInfoV1* outInfo) {
    try {
        if (outInfo == nullptr ||
            outInfo->structSize != sizeof(VnActionSeekInfoV1)) {
            return VN_INVALID_ARG;
        }
        VnActionSeekInfoV1 empty{};
        empty.structSize = sizeof(empty);
        *outInfo = empty;
        harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr || engine->callbackFatalSticky) {
            return VN_NOT_INITIALIZED;
        }
        harken::TraceCallScribe trace =
            TraceQuery(engine, harken::kTraceCallQueryActionSeek);
        trace.U32(1).U64(ticket).U32(sizeof(VnActionSeekInfoV1));
        const VnResult result = engine->actionSeeks.Query(ticket, outInfo);
        trace.U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result)))
            .U32(outInfo->structSize)
            .U32(outInfo->state)
            .U32(static_cast<std::uint32_t>(outInfo->result))
            .U32(outInfo->reserved0)
            .U64(outInfo->firing)
            .U32(outInfo->targetCount)
            .U32(outInfo->appliedCount)
            .U32(outInfo->cancelledCount)
            .U32(outInfo->reserved1)
            .U64(outInfo->acceptedLogicSequence)
            .U64(outInfo->appliedAudioBlockSequence)
            .U64(outInfo->minimumAppliedSourceFrame)
            .U64(outInfo->maximumAppliedSourceFrame);
        return result;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return VN_DEVICE_ERROR;
    }
}

VnResult ReleaseActionSeek(VnActionSeekTicket ticket) {
    try {
        if (harken::detail::CanonicalSetMutationBlocked()) return VN_IN_USE;
        harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr || engine->callbackFatalSticky) {
            return VN_NOT_INITIALIZED;
        }
        harken::TraceCallScribe trace =
            TraceStateful(engine, harken::kTraceCallReleaseActionSeek);
        trace.U32(1).U64(ticket);
        VnActionSeekInfoV1 info{};
        info.structSize = sizeof(info);
        const VnResult queried = engine->actionSeeks.Query(ticket, &info);
        VnResult result = queried;
        if (queried == VN_OK) {
            if (info.state == VN_ACTION_SEEK_ACCEPTED) {
                result = VN_IN_USE;
            } else {
                engine->streamSeekHandoffs.ReleaseTicket(ticket);
                result = engine->actionSeeks.Release(ticket);
            }
        }
        trace.U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result)));
        return result;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return VN_DEVICE_ERROR;
    }
}

VnResult QueryActionStep(VnActionFiringHandle firing,
                            uint32_t authoredEventIndex,
                            VnActionStepResult* outResult) {
        if (outResult == nullptr ||
            outResult->structSize != sizeof(VnActionStepResult)) {
            return VN_INVALID_ARG;
        }
        ResetActionStepResult(outResult);
        harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr || engine->callbackFatalSticky) {
            return VN_NOT_INITIALIZED;
        }
        harken::TraceCallScribe trace =
            TraceQuery(engine, harken::kTraceCallQueryActionStep);
        trace.U32(1)
            .U64(firing)
            .U32(authoredEventIndex)
            .U32(sizeof(VnActionStepResult));

        VnResult callResult = VN_DEVICE_ERROR;
        try {
            callResult = [&]() -> VnResult {
                harken::ActionFiringSnapshot snapshot{};
                if (!engine->actionFirings.Capture(firing, &snapshot)) {
                    return VN_STALE_HANDLE;
                }
                if (authoredEventIndex >= snapshot.directStepCount) {
                    return VN_INVALID_ARG;
                }
                harken::ActionFiringStepResult result{};
                if (!engine->actionFirings.CaptureStep(
                        firing, authoredEventIndex, &result)) {
                    return VN_STALE_HANDLE;
                }
                outResult->state =
                    static_cast<std::uint32_t>(result.state);
                outResult->result = result.result;
                outResult->opcode = result.opcode;
                outResult->ownerActionId = result.ownerActionId;
                outResult->targetStableId = result.targetStableId;
                outResult->logicCommitSequence =
                    result.logicCommitSequence;
                outResult->childFiring = result.childFiring;
                outResult->producedPlayableInstance =
                    result.producedPlayableInstance;
                outResult->authoredEventIndex =
                    result.authoredEventIndex;
                outResult->executionOrdinal = result.executionOrdinal;
                outResult->depth = result.depth;
                outResult->targetKind = result.targetKind;
                outResult->capturedPlayableCount =
                    result.capturedPlayableCount;
                outResult->remainingPlayableCount =
                    result.remainingPlayableCount;
                return VN_OK;
            }();
        } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
            ResetActionStepResult(outResult);
            callResult = VN_DEVICE_ERROR;
        }
        trace.U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(callResult)))
            .U32(outResult->structSize)
            .U32(outResult->state)
            .U32(static_cast<std::uint32_t>(outResult->result))
            .U32(outResult->opcode)
            .ObjectId(outResult->ownerActionId)
            .ObjectId(outResult->targetStableId)
            .U64(outResult->logicCommitSequence)
            .U64(outResult->childFiring)
            .U64(outResult->producedPlayableInstance)
            .U32(outResult->authoredEventIndex)
            .U32(outResult->executionOrdinal)
            .U32(outResult->depth)
            .U32(outResult->targetKind)
            .U32(outResult->capturedPlayableCount)
            .U32(outResult->remainingPlayableCount);
        return callResult;
}

VnResult ReleaseActionFiring(VnActionFiringHandle firing) {
    harken::monitor::IdentityMutationScope identityMutation;
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
        harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr || engine->callbackFatalSticky) {
            return VN_NOT_INITIALIZED;
        }
        harken::VariableOperationScope variableOperation(engine);
        harken::TraceCallScribe trace =
            TraceStateful(engine, harken::kTraceCallReleaseActionFiring);
        trace.U32(1).U64(firing);

        VnResult result = VN_DEVICE_ERROR;
        try {
            result = [&]() -> VnResult {
                harken::ActionFiringSnapshot snapshot{};
                if (!engine->actionFirings.Capture(firing, &snapshot)) {
                    return VN_STALE_HANDLE;
                }
                if (snapshot.parent != 0 ||
                    snapshot.state !=
                        harken::ActionFiringState::TerminalRetained) {
                    return VN_IN_USE;
                }
                std::uint32_t ownerCount = 0;
                if (!engine->actionFirings.CaptureTerminalTreeOwners(
                        firing,
                        engine->actionFiringOwnerReleaseScratch.data(),
                        static_cast<std::uint32_t>(
                            engine->actionFiringOwnerReleaseScratch.size()),
                        &ownerCount)) {
                    return VN_DEVICE_ERROR;
                }
                const auto nativeReturned = engine->ReleaseOriginalActionFiringTree(firing);
                if (nativeReturned != VN_OK) return nativeReturned;
                for (std::uint32_t index = 0; index < ownerCount; ++index) {
                    const auto& owner =
                        engine->actionFiringOwnerReleaseScratch[index];
                    if (owner.kind != harken::ActionFiringOwnerKind::Pack) {
                        continue;
                    }
                    if (engine->OriginalActionFiringOwnsLease(firing, owner.pack)) continue;
                    if (engine->packComposition.ValidateLease(owner.pack) !=
                        VN_OK) {
                        continue;
                    }
                    if (engine->packs.ValidateResourceClosure(
                            owner.pack.resourceClosureToken) != VN_OK) {
                        return VN_STALE_HANDLE;
                    }
                    const VnResult released =
                        engine->ReleasePackIdentityLease(owner.pack);
                    if (released != VN_OK) {
                        return released;
                    }
                }
                if (!engine->actionFirings.ReleaseRoot(firing)) return VN_DEVICE_ERROR;
                engine->ForgetReleasedOriginalActionFiringTree(firing);
                return VN_OK;
            }();
        } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
            result = VN_DEVICE_ERROR;
        }
        trace.U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result)));
        return result;
}

VnResult StopActionFiring(VnActionFiringHandle firing, uint32_t fadeMs) {
    const auto request = harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::NativeAPI, harken::monitor::kOperationStopAction);
    const auto cause = harken::MakeMonitorControlCause(request, 0, 0, UINT32_MAX);
    harken::monitor::RequestObservation observation(request);
    observation.TargetHandle(harken::monitor::kTargetAction, firing);
    observation.Submitted();
    const auto result = harken::detail::NormalizeApiResult(StopActionObserved(firing, fadeMs, cause));
    harken::monitor::ObserveOperation(harken::monitor::kOperationStopAction, result,
        harken::monitor::kEntityAction, {}, firing, fadeMs);
    if (result == VN_OK) observation.TargetValidated();
    return observation.Returned(result);
}

VnResult StopAll(uint32_t fadeMs) {
    const auto request = harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::NativeAPI, harken::monitor::kOperationStopAll);
    const auto cause = harken::MakeMonitorControlCause(request, 0, 0, UINT32_MAX);
    harken::monitor::RequestObservation observation(request);
    observation.TargetAll();
    observation.Submitted();
    const auto result = harken::detail::NormalizeApiResult(StopAllObserved(fadeMs, cause));
    harken::monitor::ObserveOperation(harken::monitor::kOperationStopAll, result,
        harken::monitor::kEntityNone, {}, 0, fadeMs);
    return observation.Returned(result);
}

static VnResult PostWithMonitor(const VnPostActionDesc* desc, VnActionFiringHandle* outFiring,
    harken::detail::ActionAdmissionValidator validator, const void* context,
    uint64_t expectedInit = 0, uint64_t expectedRevision = 0, uint64_t ownerPackStableId = 0,
    VnPackHandle expectedOwnerHandle = 0) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    const auto request = harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::NativeAPI, harken::monitor::kOperationPostAction);
    harken::monitor::RequestObservation observation(request);
    auto* engine = harken::detail::EngineForCurrentOperation();
    const auto* current = expectedInit && engine ? engine->packComposition.Published() : nullptr;
    const auto* owner = current ? FindPublishedOwner(*current, ownerPackStableId) : nullptr;
    const bool superseded = expectedInit && engine && !engine->callbackFatalSticky &&
        !engine->runtimeRecreateRequired && !harken::detail::CanonicalSetMutationBlocked() &&
        (!current || current->initHandle != expectedInit || current->ledger.setRevision != expectedRevision ||
         !owner || owner->handle != expectedOwnerHandle);
    const auto result = harken::detail::NormalizeApiResult(superseded ? VN_STALE_HANDLE :
        PostActionObserved(desc, outFiring, request, &observation, validator, context, ownerPackStableId));
    const bool readable = desc && desc->structSize == sizeof(*desc);
    harken::monitor::ObserveOperation(harken::monitor::kOperationPostAction, result,
        harken::monitor::kEntityAction, readable ? desc->actionId : VnObjectId{},
        result == VN_OK && outFiring ? *outFiring : 0,
        readable ? desc->emitter : 0, readable ? desc->callerSeed : 0);
    if (result == VN_OK && outFiring) {
        harken::detail::ArmTimelineWorker();
        observation.TargetValidated();
#if HARKEN_ENGINE_DEV
        harken::detail::CaptureMonitorAcceptedRequest(observation, harken::monitor::kSubjectAction, *outFiring);
#endif
    }
    return observation.Returned(result);
    });
}

VnResult PostAction(const VnPostActionDesc* desc, VnActionFiringHandle* outFiring) {
    return PostWithMonitor(desc, outFiring, nullptr, nullptr);
}

VnResult PostNamedResidentActionV1(const VnNamedResidentPostV1* desc, uint64_t* outFiring) {
    constexpr uint32_t width = 129;
    if (!outFiring) return VN_INVALID_ARG;
    *outFiring = 0;
    if (!desc || desc->structSize != sizeof(*desc) || !desc->keys || !desc->rows || !desc->name ||
        !desc->initHandle || !desc->setRevision || !desc->nameUnits || desc->nameUnits >= width ||
        !desc->rowCount || desc->rowCount > 32 || desc->keyCapacity < desc->rowCount * width)
        return VN_INVALID_ARG;
    for (uint32_t i = 0; i < desc->nameUnits; ++i) {
        const uint16_t c = desc->name[i];
        const bool letter = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        if (!letter && (!i || (c != '_' && (c < '0' || c > '9')))) return VN_INVALID_ARG;
    }
    for (uint32_t i = 0; i < desc->rowCount; ++i) {
        const auto* slot = desc->keys + i * width;
        if (slot[desc->nameUnits] != 0) continue;
        uint32_t j = 0;
        while (j < desc->nameUnits && desc->name[j] && slot[j] == desc->name[j]) ++j;
        if (j != desc->nameUnits) continue;
        const auto& row = desc->rows[i];
        if (!row.handle) return VN_STALE_HANDLE;
        struct Expected { uint64_t init, revision, pack, handle; };
        const Expected expected{desc->initHandle, desc->setRevision, row.packStableId, row.handle};
        const auto validate = [](const harken::detail::ActionAdmissionView& view, const void* context) noexcept -> VnResult {
            const auto& e = *static_cast<const Expected*>(context);
            return view.packBacked && view.publication && view.publication->initHandle == e.init &&
                view.publication->ledger.setRevision == e.revision && view.lease.packStableId == e.pack &&
                view.lease.handle == e.handle ? VN_OK : VN_STALE_HANDLE;
        };
        VnPostActionDesc post{};
        post.structSize = sizeof(post);
        post.actionId = row.rootActionId;
        post.emitter = desc->emitter;
        post.callerSeed = desc->callerSeed;
        return PostWithMonitor(&post, outFiring, validate, &expected, expected.init, expected.revision,
                               expected.pack, expected.handle);
    }
    return VN_UNKNOWN_ID;
}

} // namespace harken_api::ActionControl
