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

#include "DiagnosticsSupport.h"
#include "../topology/TopologyPublication.h"

namespace harken_api {
using harken::detail::TraceQuery;

// Renders one drained log record as text. Logic thread only — the audio
// side ships binary records; strings exist solely for the caller's sink.
// Known codes get a semantic message; anything else degrades to a raw
// field dump instead of being dropped.
void FormatLogRecord(const harken::LogRecord& record, char* out,
                     std::size_t capacity) {
    const auto objectText = harken::FormatObjectId(record.objectId);
    char entryText[37]{};
    if (record.objectId == VnObjectId{})
        std::snprintf(entryText, sizeof(entryText), "%llu",
            static_cast<unsigned long long>(record.arg0));
    else
        std::memcpy(entryText, objectText.data(), objectText.size());
    char reloadText[37]{};
    if (record.objectId == VnObjectId{})
        std::snprintf(reloadText, sizeof(reloadText), "%llu",
            static_cast<unsigned long long>(record.arg1));
    else
        std::memcpy(reloadText, objectText.data(), objectText.size());
    switch (record.code) {
    case harken::kLogCodeSelectionStorageRefused: {
        const auto kind = static_cast<harken::SelectionStorageFailureKind>(record.arg0 & 0xffu);
        const auto resource = static_cast<harken::SelectionStorageResource>((record.arg0 >> 8) & 0xffu);
        const char* resourceName = "unknown";
        switch (resource) {
        case harken::SelectionStorageResource::Rows: resourceName = "history rows"; break;
        case harken::SelectionStorageResource::Deltas: resourceName = "in-flight deltas"; break;
        case harken::SelectionStorageResource::Batches: resourceName = "in-flight batches"; break;
        case harken::SelectionStorageResource::RowIndex: resourceName = "row index"; break;
        case harken::SelectionStorageResource::DeltaIndex: resourceName = "delta index"; break;
        case harken::SelectionStorageResource::BatchIndex: resourceName = "batch index"; break;
        case harken::SelectionStorageResource::HistoryState: resourceName = "history state"; break;
        case harken::SelectionStorageResource::DeltaPath: resourceName = "delta path"; break;
        case harken::SelectionStorageResource::SharedScratch: resourceName = "shared scratch"; break;
        }
        std::snprintf(out, capacity,
                      "selection storage refused: %s, %s, requested count %llu", resourceName,
                      kind == harken::SelectionStorageFailureKind::Allocation
                          ? "allocation failed"
                          : kind == harken::SelectionStorageFailureKind::PreparedBacking
                              ? "prepared backing unavailable"
                              : kind == harken::SelectionStorageFailureKind::InFlightCapacity
                                  ? "in-flight capacity exhausted" : "index range exhausted",
                      static_cast<unsigned long long>(record.arg1));
        break;
    }
    case harken::kLogCodeArenaOverflow:
        std::snprintf(out, capacity,
                      "render arena overflow: %llu bytes requested, block "
                      "%llu",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeActionRegisterRejected:
        std::snprintf(out, capacity,
                      "Action %llu registration rejected (invalid descriptor)",
                      static_cast<unsigned long long>(record.arg0));
        break;
    case harken::kLogCodeActionStepSkipped:
        std::snprintf(out, capacity,
                      "Action %llu Step %llu skipped (runtime failure)",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeActionStepDroppedDeadEmitter:
        std::snprintf(out, capacity,
                      "Action %llu Step %llu dropped (emitter died)",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeActionTriggerCycle:
        std::snprintf(out, capacity,
                      "Action trigger cycle edge: %llu -> %llu",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeActionTriggerDepthDropped:
        std::snprintf(out, capacity,
                      "Action chain %llu dropped nested trigger of %llu "
                      "(depth ceiling)",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeParkDeferredStaleCursor:
        std::snprintf(out, capacity,
                      "voice %llu park deferred (source cursor stale)",
                      static_cast<unsigned long long>(record.arg0));
        break;
    case harken::kLogCodeParkStopDeferredNoCommandRoom:
        std::snprintf(out, capacity,
                      "voice %llu park deferred (command queue full)",
                      static_cast<unsigned long long>(record.arg0));
        break;
    case harken::kLogCodeLogicAllocFailure:
        std::snprintf(out, capacity,
                      "logic allocation failed at %s for object %llu",
                      harken::detail::LogicAllocSiteName(static_cast<harken::detail::LogicAllocSite>(record.arg0)),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeHotReloadApplied:
        std::snprintf(out, capacity,
                      "hot reload applied: asset class %llu id %s",
                      static_cast<unsigned long long>(record.arg0),
                      reloadText);
        break;
    case harken::kLogCodeHotReloadRefused:
        std::snprintf(out, capacity,
                      "hot reload refused: asset class %llu id %s",
                      static_cast<unsigned long long>(record.arg0),
                      reloadText);
        break;
    case harken::kLogCodeMonitorDrainFailed:
        std::snprintf(out, capacity, "monitor capture stopped: drain worker exception");
        break;
    case harken::kLogCodeTraceWriteFailed:
        std::snprintf(out, capacity,
                      "session trace stopped: write failed at record %llu",
                      static_cast<unsigned long long>(record.arg0));
        break;
    case harken::kLogCodePropertyCapacityRefused:
        std::snprintf(out, capacity,
                      "property wiring refused: worst-case %llu commits "
                      "exceeds command queue capacity %llu",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodePropertyBatchOverflow:
        std::snprintf(out, capacity,
                      "property batch overflow: %llu commits staged at "
                      "capacity %llu, overflow retries next tick",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeBindingPoolExhausted:
        std::snprintf(out, capacity,
                      "binding pool exhausted: pool %llu (0=definitions, "
                      "1=attachments, 2=voice instance slots) capacity %llu",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodePropertyCapacityEstimate:
        std::snprintf(out, capacity,
                      "property capacity estimate (not usage): %llu "
                      "spatial/bus updates, %llu queue slots; full-load "
                      "updates may need batching",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeMeterLoopFrozen:
        std::snprintf(out, capacity,
                      "meter control loop: bus %llu meter drives bus %llu "
                      "volume inside a loop; contribution frozen at neutral",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeMeterRingOverflow:
        std::snprintf(out, capacity,
                      "meter ring overflow: %llu blocks max-hold compressed "
                      "(total %llu)",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeCaptureTruncated:
        std::snprintf(out, capacity,
                      "capture truncated: surface %llu "
                      "(0=targets, 1=bindings, 2=effect capabilities, "
                      "3=effect parameter capabilities) requires %llu rows",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodePackClosureRefused:
        std::snprintf(out, capacity,
                      "pack refused: reference to id %s (class %llu) "
                      "does not close against loaded state",
                      objectText.data(),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodePackContentConflict:
        std::snprintf(out, capacity,
                      "pack content conflict: object %s declared by pack %llu has inconsistent content",
                      objectText.data(),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodePackResidentUnloadRefused:
        std::snprintf(out, capacity,
                      "unload refused: pack %llu is resident "
                      "(engine-lifetime infrastructure; replace is the "
                      "iteration path)",
                      static_cast<unsigned long long>(record.arg0));
        break;
    case harken::kLogCodePackProviderInUse:
        std::snprintf(out, capacity,
                      "pack %llu is a provider for loaded pack %llu; "
                      "unload the consumer first",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodePackApplyDefect:
        std::snprintf(out, capacity,
                      "pack apply defect: entry %s refused with code "
                      "%llu after staging — bookkeeping bug, not content",
                      entryText,
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodePackRevisionDiscarded:
        std::snprintf(out, capacity,
                      "pack %llu staged revision discarded at activation "
                      "(re-screen code %llu); the old revision stays in "
                      "force",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeActionEmitterMultichannelFallback:
        std::snprintf(out, capacity,
                      "Action %llu Step %llu multichannel leaf demoted to 2D",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeStreamWorkerFailed:
        std::snprintf(out, capacity,
                      "streaming thread stopped; active streams ended and "
                      "streamed playback is refused from here on");
        break;
    case harken::kLogCodeCommandBudgetBehind:
        std::snprintf(out, capacity,
                      "control commands behind the per-quantum ceiling: "
                      "%llu left for a later block, %llu blocks running "
                      "behind; they still apply, later",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeRenderBatchDeferred:
        std::snprintf(out, capacity,
                      "render worker synchronization deferred %llu us past its "
                      "wait budget: %llu jobs unfinished; playback state and "
                      "capacity are retained until the work completes",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeRenderDeadlineBelowJitterFloor:
        std::snprintf(out, capacity,
                      "render worker cutoff is %llu us from block entry; the "
                      "budget is below the %llu us jitter warning: healthy "
                      "batches may be deferred at this block size",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    default:
        std::snprintf(out, capacity,
                      "log code %u: arg0=%llu arg1=%llu",
                      static_cast<unsigned>(record.code),
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    }
}

// Cancels a pending-start voice — a steal's deferred start that has not yet
// claimed a render slot. Releases the held PCM reference and any staged effect
// instances back to their pools (no audio-thread involvement), ends the ledger
// entry, and emits the notification a stopped voice would — stopped-by-fade
// when fadeMs > 0, otherwise ended — carrying the public handle through the
// logic-side notification queue (it has no render block, so its timestamp is 0).
void CancelPendingEffectSeeds(harken::Engine& engine,
                              harken::PendingStartRecord& rec) {
    CancelPreparedVoiceSends(engine, rec.preparedSends);
    for (auto& token : rec.preparedSeedTokens) {
        engine.effectParamTargets.CancelPreparedInstalledEffectSeed(&token);
    }
    rec.preparedSeedRenderHandle = 0;
    rec.effectSeedsPrepared = false;
}

bool PreparePendingEffectSeeds(harken::Engine& engine,
                               harken::PendingStartRecord& rec,
                               VnVoiceHandle renderHandle) {
    if (rec.effectSeedsPrepared &&
        rec.preparedSeedRenderHandle == renderHandle) {
        return PrepareFutureVoiceSends(engine, renderHandle, rec.voiceSends, rec.preparedSends) == VN_OK;
    }
    if (rec.effectSeedsPrepared) {
        CancelPendingEffectSeeds(engine, rec);
    }
    for (std::uint32_t slot = 0; slot < rec.effects.size(); ++slot) {
        harken::PendingStartRecord::StagedEffect& staged =
            rec.effects[slot];
        if (!staged.set) {
            continue;
        }
        if (!engine.effectParamTargets.PrepareInstalledEffectSeed(
                harken::EffectParamTargetStore::Scope::Voice,
                static_cast<std::uint64_t>(renderHandle), slot,
                staged.type, staged.params.data(),
                harken::EffectParamCount(staged.type),
                &rec.preparedSeedTokens[slot])) {
            CancelPendingEffectSeeds(engine, rec);
            return false;
        }
    }
    rec.preparedSeedRenderHandle = renderHandle;
    rec.effectSeedsPrepared = true;
    if (PrepareFutureVoiceSends(engine, renderHandle, rec.voiceSends, rec.preparedSends) != VN_OK) {
        CancelPendingEffectSeeds(engine, rec);
        return false;
    }
    return true;
}

harken::TraceCallScribe TraceStateful(harken::Engine* engine,
                                     std::uint16_t callId) noexcept {
    engine->statefulCallSeen = true;
    engine->traceOriginWorldProbeOnly = false;
    return TraceQuery(engine, callId);
}

void JournalCanonicalPackVintage2(
    harken::TraceCallScribe& trace, const harken::Engine& engine,
    std::uint64_t packStableId, std::uint64_t contentRevision,
    std::uint64_t expectedContentHash, std::uint32_t providerTag,
    const std::vector<harken::PackDependencyEdge>* incomingEdges,
    VnPackHandle returnedHandle, bool recordReturnedHandle) noexcept {
    trace.U32(2)
        .U64(packStableId)
        .U64(contentRevision)
        .U64(expectedContentHash)
        .U32(providerTag)
        .U32(0);
    std::uint32_t closureCount = 0;
    if (incomingEdges != nullptr) {
        for (const auto& edge : *incomingEdges) {
            if (edge.required01 != 0 && edge.prerequisitePackStableId != 0) ++closureCount;
        }
    }
    trace.U32(closureCount);
    if (incomingEdges != nullptr) {
        const auto* published = engine.packComposition.Published();
        for (const harken::PackDependencyEdge& edge : *incomingEdges) {
            if (edge.required01 == 0 || edge.prerequisitePackStableId == 0) {
                continue;
            }
            trace.U64(edge.prerequisitePackStableId).U64(0);
        }
    }
    if (recordReturnedHandle) {
        trace.U64(returnedHandle);
    }
    const auto* published = engine.packComposition.Published();
    const std::uint64_t generation =
        published != nullptr ? published->compositeGeneration : 0;
    std::uint32_t ownerCount = 0;
    if (published != nullptr) {
        for (const auto& owner : published->owners) {
            if (owner.readiness == harken::PackOwnerReadiness::Active) {
                ++ownerCount;
            }
        }
    }
    trace.U64(generation).U32(ownerCount);
}

void RecordCurrentWorldLoadTrace(
    harken::Engine* engine, const char* utf8Path, VnResult result,
    const VnCurrentWorldLoadReport& report,
    harken::TraceCurrentWorldImageTagV1 imageTag,
    harken::TraceCurrentWorldCaptureDispositionV1 disposition,
    bool observedLengthKnown, bool wholeArtifactHashKnown,
    std::uint64_t observedFileBytes, std::uint64_t wholeArtifactHash,
    const std::uint8_t* capturedPrefix, std::size_t capturedPrefixBytes,
    const std::uint8_t* capturedSuffix,
    std::size_t capturedSuffixBytes) noexcept {
    const std::size_t capturedBytes =
        capturedPrefixBytes + capturedSuffixBytes;
    harken::TraceCallScribe trace =
        TraceStateful(engine, harken::kTraceCallLoadCurrentWorld);
    trace.U32(1)
        .Str(utf8Path)
        .U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result)))
        .U32(report.structSize)
        .U32(report.status)
        .U32(static_cast<std::uint32_t>(report.result))
        .U32(report.reserved0)
        .U64(report.priorGeneration)
        .U64(report.resultGeneration)
        .U64(report.runtimeSemanticFingerprint)
        .U64(report.capabilityMask)
        .U64(report.bodyBytes)
        .U64(report.bodyChecksum)
        .U32(static_cast<std::uint32_t>(imageTag))
        .U32(static_cast<std::uint32_t>(disposition))
        .U32(observedLengthKnown ? 1u : 0u)
        .U32(wholeArtifactHashKnown ? 1u : 0u)
        .U64(observedFileBytes)
        .U64(wholeArtifactHash)
        .U64(capturedBytes)
        .Bytes(capturedPrefix, capturedPrefixBytes)
        .Bytes(capturedSuffix, capturedSuffixBytes);
}

} // namespace harken_api
