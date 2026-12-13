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

#include "../action/StopControl.h"
#include "Audibility.h"
#include "DiagnosticsSupport.h"
#include "VoiceAdmission.h"
#include "VoiceBindings.h"
#include "VoiceControl.h"
#include "../playback/PlaybackTemplates.h"
#include "../playback/PlaybackTypes.h"
#include "../playback/VoicePublication.h"
#include "../topology/TopologyPublication.h"

namespace harken_api {
using harken::detail::PinnedGenerationCount;

void ReleasePendingStartResources(harken::Engine& engine,
                                  harken::PendingStartRecord& rec) {
    engine.voiceManager.ReleaseClaim(rec.publicHandle);
    CancelPendingEffectSeeds(engine, rec);
    if (rec.heldPcmRef && rec.view.useCount != nullptr) {
        rec.view.useCount->fetch_sub(1, std::memory_order_release);
    }
    if (rec.heldStreamRef) {
        engine.streams.ReleasePendingRef(rec.streamFileIndex);
    }
    if (rec.heldStreamReservation) {
        --engine.pendingStreamReservations;
    }
    for (const harken::PendingStartRecord::StagedEffect& staged : rec.effects) {
        if (staged.set && staged.ownsInstance) {
            engine.effectBank.Recycle(
                harken::EffectInstanceRef{
                    staged.type, staged.poolIndex, staged.poolGeneration});
        }
    }
    // Release the acceptance-reserved worst-case demand of the pinned
    // set: the cancelled play will never instantiate it.
    if (rec.pinnedReservedTargets > 0) {
        engine.propertyPublisher.ShrinkWorstCase(rec.pinnedReservedTargets);
    }
    engine.bindings.CancelReservedVoiceEffectInstances(rec.publicHandle);
}

void AbandonPendingStart(harken::Engine& engine, std::uint32_t ledgerSlot) {
    harken::PendingStartRecord& rec = engine.pendingStarts[ledgerSlot];
    ReleasePendingStartResources(engine, rec);
    rec.Reset();
    engine.ledger.CancelPending(ledgerSlot);
}

void CancelPendingStart(harken::Engine& engine, std::uint32_t ledgerSlot,
                        std::uint32_t fadeMs, const harken::MonitorControlCause& cause) {
    harken::PendingStartRecord& rec = engine.pendingStarts[ledgerSlot];
    const VnVoiceHandle publicHandle = rec.publicHandle;
    ReleasePendingStartResources(engine, rec);
    rec.Reset();
    engine.ledger.CancelPending(ledgerSlot, cause);
    VnNotification notification{};
    notification.type = (fadeMs > 0) ? VN_NOTIFY_VOICE_STOPPED_BY_FADE
                                   : VN_NOTIFY_VOICE_ENDED;
    notification.voiceHandle = publicHandle;
    engine.logicNotifications.Push(notification);
}

bool IsParkedRenderHandle(const harken::Engine& engine,
                          VnVoiceHandle renderHandle) {
    return std::any_of(
        engine.parkRecords.begin(), engine.parkRecords.end(),
        [renderHandle](const harken::ParkRecord& rec) {
            return rec.active && rec.parkedRenderHandle == renderHandle;
        });
}

void CancelPreparedParkReturn(harken::Engine& engine,
                              harken::ParkRecord& rec) {
    CancelPreparedVoiceSends(engine, rec.preparedSends);
    for (std::uint32_t i = 0; i < rec.returnEffectCount; ++i) {
        engine.effectParamTargets.CancelPreparedInstalledEffectSeed(
            &rec.returnSeedTokens[i]);
        engine.effectBank.Recycle(rec.returnEffectRefs[i]);
        rec.returnEffectRefs[i] = harken::EffectInstanceRef{};
    }
    rec.returnEffectCount = 0;
    rec.returnPreparedRenderHandle = 0;
    rec.returnEffectsPrepared = false;
}

void FinalizeParkedVoice(harken::Engine& engine, std::uint32_t ledgerSlot,
                         VnVoiceHandle publicHandle,
                         std::uint32_t fadeMs, const harken::MonitorControlCause& cause = {}) {
    harken::ParkRecord& rec = engine.parkRecords[ledgerSlot];
    engine.meterProbes.NoteVoiceTerminal(
        engine, publicHandle, rec.parkedRenderHandle);
    engine.voiceManager.ReleaseClaim(publicHandle);
    CancelPreparedParkReturn(engine, rec);
    if (rec.heldPcmRef && rec.facts.view.useCount != nullptr) {
        rec.facts.view.useCount->fetch_sub(1, std::memory_order_release);
    }
    if (rec.heldStreamRef) {
        engine.streams.ReleasePendingRef(rec.facts.streamFileIndex);
        rec.heldStreamRef = false;
    }
    if (rec.streamParkToken.IsValid()) {
        engine.voices.ReleaseParkOwnedToken(rec.streamParkToken);
        rec.streamParkToken = {};
    }
    if (rec.instanceReservedTargets > 0) {
        engine.propertyPublisher.ShrinkWorstCase(rec.instanceReservedTargets);
    }
    // Release the held effect-parameter binding reservation: the parked voice's
    // apply-instances kept their pool slots (keyed by the stale render handle),
    // so a park-end that never returns reclaims them here. The store records
    // were already cleared at park.
    engine.bindings.RemoveVoiceEffectInstances(rec.parkedRenderHandle);
    engine.bindings.CancelReservedVoiceEffectInstances(publicHandle);
    rec.preparedBindings.clear();
    rec.streamResumeFrame = 0;
    rec.active = false;
    engine.ledger.EndParked(ledgerSlot, cause);
    VnNotification notification{};
    notification.type = (fadeMs > 0) ? VN_NOTIFY_VOICE_STOPPED_BY_FADE
                                   : VN_NOTIFY_VOICE_ENDED;
    notification.voiceHandle = publicHandle;
    engine.logicNotifications.Push(notification);
}

bool ApplyStreamParkOutcome(harken::Engine& engine,
                            const harken::StreamParkOutcome& outcome,
                            bool cancelled) {
    const auto releaseUnadoptedToken = [&]() {
        if (outcome.token.IsValid())
            engine.voices.ReleaseParkOwnedToken(outcome.token);
    };
    if (cancelled) {
        releaseUnadoptedToken();
        return false;
    }
    const harken::VoiceLedger::Resolved resolved =
        engine.ledger.Classify(outcome.publicHandle);
    if (resolved.kind != harken::VoiceLedger::HandleKind::Parked ||
        !engine.parkRecords.IsConstructed(resolved.ledgerSlot)) {
        releaseUnadoptedToken();
        return false;
    }
    harken::ParkRecord& rec =
        engine.parkRecords[resolved.ledgerSlot];
    if (!rec.active ||
        rec.state != harken::ParkRecord::State::StreamAckPending ||
        rec.parkedRenderHandle != outcome.renderHandle ||
        rec.streamParkRequestSequence != outcome.requestSequence) {
        releaseUnadoptedToken();
        return false;
    }
    if (outcome.disposition ==
        harken::StreamParkDisposition::ResumeReady) {
        rec.streamResumeFrame = outcome.sourceFrame;
        rec.loopsRemaining = outcome.loopsRemaining;
        rec.streamParkToken = outcome.token;
        rec.state = harken::ParkRecord::State::StreamResumeReady;
        rec.lastAdvanceFrame = engine.serviceFrameClock;
        VnNotification parked{};
        parked.type = VN_NOTIFY_VOICE_PARKED;
        parked.voiceHandle = outcome.publicHandle;
        engine.logicNotifications.Push(parked);
        return true;
    }
    FinalizeParkedVoice(engine, resolved.ledgerSlot,
                        outcome.publicHandle, 0);
    releaseUnadoptedToken();
    return false;
}

// Ends a parked voice (a stop reaching it). A published audio outcome wins
// and is applied first; otherwise the exact Reserved request transitions to
// its cancellation tombstone before logic ownership is released.
void EndParkedVoice(harken::Engine& engine, std::uint32_t ledgerSlot,
                    VnVoiceHandle publicHandle, std::uint32_t fadeMs,
                    const harken::MonitorControlCause& cause) {
    harken::ParkRecord& rec = engine.parkRecords[ledgerSlot];
    if (rec.state == harken::ParkRecord::State::StreamAckPending) {
        const harken::StreamParkCancelResult cancel =
            engine.voices.CancelStreamPark(
                rec.parkedRenderHandle, publicHandle,
                rec.streamParkRequestSequence);
        if (cancel == harken::StreamParkCancelResult::Published) {
            harken::StreamParkOutcome outcome;
            bool cancelled = false;
            if (engine.voices.ConsumeStreamParkOutcomeExact(
                    rec.parkedRenderHandle, publicHandle,
                    rec.streamParkRequestSequence, &outcome,
                    &cancelled)) {
                if (!ApplyStreamParkOutcome(engine, outcome,
                                            cancelled)) {
                    return;
                }
            }
        }
    }
    FinalizeParkedVoice(engine, ledgerSlot, publicHandle, fadeMs, cause);
}

void DrainStreamParkMailboxes(harken::Engine& engine) {
    if (!engine.voices.HasPendingStreamParkMailboxes()) return;
    for (std::uint32_t slot = 0; slot < engine.voices.ConstructedSlotCount(); ++slot) {
        harken::StreamParkOutcome outcome;
        bool cancelled = false;
        if (!engine.voices.ConsumeStreamParkOutcome(
                slot, &outcome, &cancelled)) {
            continue;
        }
        (void)ApplyStreamParkOutcome(engine, outcome, cancelled);
    }
}

// Retains immutable authored Play facts for PCM audibility return and M9 stream
// pressure waiting. Written at every start, including a return; an active
// remaining-loop count never replaces the authored count. Logic thread only.
void RecordPlayFacts(harken::Engine& engine, VnVoiceHandle renderHandle,
                     VnSoundId originPlayable, VnSoundId leaf, bool isStream,
                     const harken::PCMView& view,
                     const harken::StreamManager::StreamFacts& streamFacts,
                     std::uint32_t busIndex, std::uint64_t loopStart,
                     std::uint64_t loopEnd, std::uint32_t loopCount,
                     float baseVolumeDb, double basePitchRatio,
                     harken::ResampleProfile resampleProfile,
                     std::uint32_t priority,
                      const std::shared_ptr<const std::vector<VnBindingId>>& recipeBindingStorage,
                      std::uint32_t recipeBindingCount,
                      const harken::VoiceTonePreset* tonePreset,
                      float outputBusVolumeDb) {
    const std::uint32_t renderSlot =
        static_cast<std::uint32_t>(renderHandle);
    if (renderHandle == 0 || renderSlot >= engine.voicePlayFacts.size()) {
        return;
    }
    harken::VoicePlayFacts& facts = engine.voicePlayFacts[renderSlot];
    facts = harken::VoicePlayFacts{};
    facts.valid = true;
    facts.renderHandle = renderHandle;
    facts.originPlayable = originPlayable;
    facts.leaf = leaf;
    facts.isStream = isStream;
    facts.busIndex = busIndex;
    facts.busGeneration = engine.buses.GenerationAt(busIndex);
    facts.loopStartFrame = loopStart;
    facts.loopEndFrame = loopEnd;
    facts.loopCount = loopCount;
    facts.baseVolumeDb = baseVolumeDb;
    facts.outputBusVolumeDb = outputBusVolumeDb;
    facts.basePitchRatio = basePitchRatio;
    facts.resampleProfile = resampleProfile;
    facts.priority = priority;
    facts.hasTonePreset = tonePreset != nullptr;
    if (tonePreset != nullptr) {
        facts.tonePreset = *tonePreset;
    }
    facts.recipeBindingCount = recipeBindingCount;
    facts.recipeBindingStorage = recipeBindingStorage;
    facts.recipeBindingIds = recipeBindingStorage ? std::span<const VnBindingId>(*recipeBindingStorage) : std::span<const VnBindingId>{};
    if (isStream) {
        facts.streamFileIndex = streamFacts.fileIndex;
        facts.sourceSampleRate = streamFacts.sampleRate;
        facts.sourceFrameCount = streamFacts.frameCount;
    } else {
        facts.view = view;
        facts.sourceSampleRate = view.sampleRate;
        facts.sourceFrameCount = view.frames;
    }
}

DirectParkPendingResult CommitDirectParkPending(
    harken::Engine& engine, std::uint32_t ledgerSlot,
    const harken::VariableReadCutReader* reader) {
    harken::PendingStartRecord& rec = engine.pendingStarts[ledgerSlot];
    if (GuardCompletionMutation(engine, rec.publicHandle) != VN_OK) {
        return DirectParkPendingResult::CompletionGuarded;
    }
    // Sample all source facts together. A dead emitter preserves this record's
    // last sample, including orientation and distance scale.
    const VnEmitterHandle em =
        engine.emitters.IsLive(rec.emitterHandle) ? rec.emitterHandle : 0u;
    (void)engine.emitters.Pose(em, &rec.source);
    const VnAttenuationId attenId = rec.hasAttenuation ? rec.attenuationId : VnAttenuationId{};
    const float distanceScale =
        rec.hasDistanceScale ? rec.distanceScale : 1.0f;

    // Would-be metric in the combine model's additive-dB volume domain: play
    // base + staged API-direct volume + distance attenuation, plus the
    // pinned binding instances' live volume term (pending-start logical
    // voices hold live instances, section 5.7 — their contribution is
    // evaluated at the current definition revisions and current scoped
    // values, exactly as a parked voice's would be). The pinned pitch
    // term seeds the virtual advance rate below.
    double pinnedVolumeDb = 0.0;
    double pinnedPitchCents = 0.0;
    for (std::uint32_t i = 0; i < rec.pinnedBindingCount; ++i) {
        const harken::BindingTable::Definition* def =
            engine.bindings.Find(rec.pinnedBindings[i].bindingId);
        if (def == nullptr || def->scopeKind != harken::kTargetScopeVoice) {
            continue;
        }
        float input = 0.0f;
        bool hasInput = false;
        if (reader != nullptr && def->sourceKind == harken::BindingSourceKind::Variable) {
            const auto status = reader->Read(def->variableId, &input);
            if (status == harken::VariableReadCutValueStatus::Failed) return DirectParkPendingResult::Retry;
            hasInput = status == harken::VariableReadCutValueStatus::Value;
        } else {
            hasInput = engine.params.ScopedVariableValue(&engine.emitters, em, def->variableId, &input);
        }
        if (!hasInput) {
            continue;
        }
        const float contribution = def->Evaluate(input);
        if (def->targetId == harken::kTargetVoiceVolume) {
            pinnedVolumeDb = harken::AddFiniteContributions(pinnedVolumeDb, contribution);
        } else if (def->targetId == harken::kTargetVoicePitch) {
            pinnedPitchCents += static_cast<double>(contribution);
        }
    }
    double attenDb = 0.0;
    if (rec.spatialized && attenId != VnObjectId{}) {
        attenDb = static_cast<double>(
            engine.spatial.AttenuationVolumeDb(
                engine.emitters, attenId, rec.source.posX, rec.source.posY, rec.source.posZ,
                distanceScale, rec.attenuationGeneration,
                rec.source.emitterDistanceScale));
    }
    // Below threshold: park directly. Build the play facts locally — there is no
    // render slot to key RecordPlayFacts on.
    harken::VoicePlayFacts facts{};
    facts.valid = true;
    facts.originPlayable = rec.originPlayable;
    facts.leaf = rec.soundId; // the resolved leaf staged at admission
    facts.isStream = false;
    facts.view = rec.view;
    facts.busIndex = rec.busIndex;
    facts.busGeneration = rec.busGeneration;
    facts.loopStartFrame = rec.loopStartFrame;
    facts.loopEndFrame = rec.loopEndFrame;
    facts.loopCount = rec.loopCount;
    facts.baseVolumeDb = rec.baseVolumeDb;
    facts.outputBusVolumeDb = rec.outputBusVolumeDb;
    facts.basePitchRatio = rec.ratio;
    facts.resampleProfile = rec.resampleProfile;
    facts.sourceSampleRate = rec.view.sampleRate;
    facts.sourceFrameCount = rec.view.frames;
    facts.priority = rec.priority;
    facts.hasTonePreset = rec.hasTonePreset;
    facts.tonePreset = rec.tonePreset;
    facts.recipeBindingStorage = rec.recipeBindingStorage;
    facts.recipeBindingIds = rec.recipeBindingIds;
    facts.recipeBindingCount = rec.recipeBindingCount;

    harken::ParkRecord& prec = engine.parkRecords[ledgerSlot];
    prec = harken::ParkRecord{};
    std::size_t capturedEffectCount = 0;
    for (const harken::PendingStartRecord::StagedEffect& staged : rec.effects) {
        capturedEffectCount += staged.set ? 1u : 0u;
    }
    try {
        harken::detail::CheckedGrow(
            prec.bindingInstances, rec.pinnedBindingCount,
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        prec.bindingInstances.reserve(rec.pinnedBindingCount);
        harken::detail::CheckedGrow(
            prec.apiDirect, 8,
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        prec.apiDirect.reserve(8);
        harken::detail::CheckedGrow(
            prec.effects, capturedEffectCount,
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        prec.effects.reserve(capturedEffectCount);
    } catch (const std::bad_alloc& failure) {
        harken::detail::RecordLogicAllocFailure(failure,
            harken::detail::LogicAllocSite::ParkCaptureStorage, rec.publicHandle);
        harken::LogRecord record{};
        record.level = VN_LOG_ERROR;
        record.code = harken::kLogCodeLogicAllocFailure;
        record.arg0 = static_cast<std::uint64_t>(
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        record.arg1 = rec.publicHandle;
        engine.logicLogRing.Push(record);
        return DirectParkPendingResult::Retry;
    }

    CancelPendingEffectSeeds(engine, rec);
    engine.voiceManager.ReleaseClaim(rec.publicHandle);
    engine.ledger.ParkPending(ledgerSlot);
    prec.active = true;
    prec.facts = facts;
    prec.recipeBindingStorage = facts.recipeBindingStorage;
    prec.recipeBindingIds = facts.recipeBindingIds;
    prec.recipeBindingCount = facts.recipeBindingCount;
    prec.streamResumeFrame = 0;
    prec.virtualCursor = 0.0; // a fresh play starts at source frame 0
    prec.lastAdvanceFrame = engine.serviceFrameClock;
    // Non-instance pitch cents from the staged state (base + staged
    // API-direct); the pinned instances' live pitch term is kept apart
    // and re-evaluated each tick, and the wire-clamped sum is the
    // virtual advance rate exactly as the render path would produce it.
    prec.resolvedPitchCents =
        harken::RatioToCents(rec.ratio) +
        (rec.hasPitch ? harken::RatioToCents(rec.pitchRatio) : 0.0);
    prec.instancePitchCents = pinnedPitchCents;
    prec.resolvedPitchRatio =
        WireRatioFromCents(prec.resolvedPitchCents + pinnedPitchCents);
    prec.loopsRemaining = facts.loopCount;
    prec.frozenNonSpatialDb = harken::AddFiniteContributions(
        rec.baseVolumeDb, rec.hasVolume ? rec.volumeDb : 0.0f);
    prec.instanceVolumeDb = pinnedVolumeDb;
    // The pinned identities become the parked voice's live instances
    // (sections 5.6/5.7): identities, never curve copies — a Replace
    // while parked is live at the next re-evaluation and on return. The
    // acceptance-reserved capacity transfers to the park hold with them
    // (the logical voice lives on; rec.Reset() below clears the pending
    // record without releasing).
    prec.bindingInstances.reserve(rec.pinnedBindingCount);
    for (std::uint32_t i = 0; i < rec.pinnedBindingCount; ++i) {
        harken::ParamSystem::InstanceState inst;
        inst.definitionId = rec.pinnedBindings[i].bindingId;
        inst.attachmentObjectId = rec.pinnedBindings[i].attachmentObjectId;
        inst.viaApply = false;
        prec.bindingInstances.push_back(inst);
    }
    prec.instanceReservedTargets = rec.pinnedReservedTargets;
    prec.preparedBindings = std::move(rec.preparedBindings);
    prec.spatial.spatialized = rec.spatialized;
    prec.spatial.posX = rec.source.posX;
    prec.spatial.posY = rec.source.posY;
    prec.spatial.posZ = rec.source.posZ;
    prec.spatial.fwdX = rec.source.fwdX;
    prec.spatial.fwdY = rec.source.fwdY;
    prec.spatial.fwdZ = rec.source.fwdZ;
    prec.spatial.distanceScale = distanceScale;
    prec.spatial.emitterDistanceScale = rec.source.emitterDistanceScale;
    prec.spatial.spatializationMix =
        rec.hasSpatializationMix ? rec.spatializationMix : 1.0f;
    prec.spatial.attenuationId = attenId;
    prec.spatial.attenuationGeneration = rec.attenuationGeneration;
    prec.stateEmitter = em;
    prec.spatial.emitterHandle = engine.emitters.Context(em).spatialEmitter;
    // Staged API-direct values, captured in each target's combine domain so the
    // return path can re-apply them.
    if (rec.hasVolume) {
        harken::ParamSystem::ApiDirectState a;
        a.targetId = harken::kTargetVoiceVolume;
        a.value = rec.volumeDb;
        prec.apiDirect.push_back(a);
    }
    if (rec.hasPitch) {
        harken::ParamSystem::ApiDirectState a;
        a.targetId = harken::kTargetVoicePitch;
        a.value = static_cast<float>(harken::RatioToCents(rec.pitchRatio));
        prec.apiDirect.push_back(a);
    }
    if (rec.hasPan) {
        harken::ParamSystem::ApiDirectState a;
        a.targetId = harken::kTargetVoicePan;
        a.value = rec.pan;
        prec.apiDirect.push_back(a);
    }
    if (rec.hasWidth) {
        harken::ParamSystem::ApiDirectState a;
        a.targetId = harken::kTargetVoiceWidth;
        a.value = rec.width;
        prec.apiDirect.push_back(a);
    }
    if (rec.hasLowpass) {
        harken::ParamSystem::ApiDirectState cutoff;
        cutoff.targetId = harken::kTargetVoiceLowpassCutoff;
        cutoff.value = rec.lowpassCutoffHz;
        prec.apiDirect.push_back(cutoff);
        harken::ParamSystem::ApiDirectState q;
        q.targetId = harken::kTargetVoiceLowpassQ;
        q.value = rec.lowpassQ;
        prec.apiDirect.push_back(q);
    }
    if (rec.hasHighpass) {
        harken::ParamSystem::ApiDirectState cutoff;
        cutoff.targetId = harken::kTargetVoiceHighpassCutoff;
        cutoff.value = rec.highpassCutoffHz;
        prec.apiDirect.push_back(cutoff);
        harken::ParamSystem::ApiDirectState q;
        q.targetId = harken::kTargetVoiceHighpassQ;
        q.value = rec.highpassQ;
        prec.apiDirect.push_back(q);
    }
    // Transfer the pending PCM pin to the park record: exactly one use-count
    // reference stays held (released at the parked voice's return or end), so the
    // source cannot be unregistered while parked. rec.Reset() below clears the
    // pending flag without releasing — the reference is now the park's.
    prec.heldPcmRef = rec.heldPcmRef;
    // Carry the staged effect configuration into the park record (return
    // reconstructs it with fresh instances), then recycle the staged pool
    // instances — they never rendered. This matches the live-park path, which
    // likewise re-stages effect config on return.
    for (std::uint32_t fx = 0; fx < rec.effects.size(); ++fx) {
        const harken::PendingStartRecord::StagedEffect& staged = rec.effects[fx];
        // Per-slot bypass persists independent of an installed effect (staged in
        // its own array, so a staged clear did not drop it).
        if (fx < prec.effectBypass.size() && fx < rec.effectBypass.size()) {
            prec.effectBypass[fx] = rec.effectBypass[fx];
        }
        if (!staged.set) {
            continue;
        }
        harken::CapturedEffect cap;
        cap.slot = fx;
        cap.type = staged.type;
        cap.params = staged.params;
        cap.identity = staged.identity;
        prec.effects.push_back(cap);
        if (staged.ownsInstance) {
            engine.effectBank.Recycle(
                harken::EffectInstanceRef{
                    staged.type, staged.poolIndex, staged.poolGeneration});
        }
    }
    // Carry the staged voice sends into the park record so the return re-issues
    // them (a directly-parked voice never rendered, so nothing was ever sent).
    prec.voiceSends = rec.voiceSends;

    const VnVoiceHandle publicHandle = rec.publicHandle;
    VnNotification ev{};
    ev.type = VN_NOTIFY_VOICE_PARKED;
    ev.voiceHandle = publicHandle;
    engine.logicNotifications.Push(ev);
    ++engine.voiceParkedCount;
    const std::uint64_t parked = engine.ledger.ParkedCount();
    if (parked > engine.parkedHighWater) {
        engine.parkedHighWater = parked;
    }
#if HARKEN_ENGINE_DEV
    {
        harken::MonitorLifecycleFacts facts{};
        facts.volumeDb = harken::NarrowResolvedValue(
            harken::AddFiniteContributions(prec.frozenNonSpatialDb, prec.instanceVolumeDb));
        facts.volumeKnown = true;
        facts.notifyType = VN_NOTIFY_VOICE_PARKED;
        engine.ledger.ObserveVoice(harken::MonitorLifecyclePhase::VoicePark,
                                   ledgerSlot, VN_ACTION_TERMINAL_NONE, facts);
    }
#endif
    rec.Reset();
    return DirectParkPendingResult::Parked;
}

std::uint32_t PendingStartCommandDemand(harken::Engine& engine,
                                        const harken::PendingStartRecord& rec) {
    std::uint32_t needed = 1;
    needed += rec.hasVolume ? 1u : 0u;
    needed += rec.hasPitch ? 1u : 0u;
    needed += rec.hasPosition ? 1u : 0u;
    needed += rec.hasSpatializationMix ? 1u : 0u;
    needed += rec.hasPan ? 1u : 0u;
    needed += rec.hasWidth ? 1u : 0u;
    needed += rec.hasLowpass ? 1u : 0u;
    needed += rec.hasHighpass ? 1u : 0u;
    for (const harken::PendingStartRecord::StagedEffect& staged : rec.effects) {
        needed += staged.set ? 1u : 0u;
    }
    for (bool bypassed : rec.effectBypass) {
        needed += bypassed ? 1u : 0u;
    }
    needed += UniquePinnedTargetCount(engine, rec.pinnedBindings.data(),
                                      rec.pinnedBindingCount);
    needed += UniqueRecipeTargetCount(
        engine, rec.recipeBindingIds.data(), rec.recipeBindingCount);
    needed += rec.hasTonePreset ? 4u : 0u;
    needed += SpatialStartCommandDemand(rec.spatialized, rec.hasAttenuation);
    return needed;
}

bool TryPendingStartVoiceDb(harken::Engine& engine,
                          const harken::PendingStartRecord& rec,
                          float* result,
                          const harken::VariableReadCutReader* reader,
                          const float* directOverride) {
    double voiceDb = rec.baseVolumeDb;
    if (directOverride != nullptr) {
        voiceDb = harken::AddFiniteContributions(voiceDb, *directOverride);
    } else if (rec.hasVolume) {
        voiceDb = harken::AddFiniteContributions(voiceDb, rec.volumeDb);
    }
    double bindingsDb = 0.0;
    const VnEmitterHandle emitter =
        engine.emitters.IsLive(rec.emitterHandle) ? rec.emitterHandle : 0u;
    for (std::uint32_t i = 0; i < rec.pinnedBindingCount; ++i) {
        float contribution = 0;
        if (!TryVoiceVolumeBindingContribution(
                engine, emitter, rec.pinnedBindings[i].bindingId, &contribution, reader)) return false;
        bindingsDb = harken::AddFiniteContributions(bindingsDb, contribution);
    }
    for (std::uint32_t i = 0; i < rec.recipeBindingCount; ++i) {
        float contribution = 0;
        if (!TryVoiceVolumeBindingContribution(
                engine, emitter, rec.recipeBindingIds[i], &contribution, reader)) return false;
        bindingsDb = harken::AddFiniteContributions(bindingsDb, contribution);
    }
    *result = harken::NarrowResolvedValue(
        harken::AddFiniteContributions(voiceDb, bindingsDb));
    return true;
}

// Issues a pending voice's compiled play now that a render slot is free, then
// replays every per-voice value and effect the caller staged while the voice
// was pending, so the voice behaves as if it had started when the raw-Voice
// seam returned.
// The caller has already verified a free slot exists and admitted the complete
// command batch. The logic thread is the only producer and fills fixed scratch
// through one writer; a single head release publishes the complete run, and the
// audio drain waits until its per-quantum budget can apply all records. Logic
// thread only.
PendingStartOutcome StartDeferredVoice(
    harken::Engine& engine, std::uint32_t ledgerSlot,
    const harken::VoiceManager::FreeRender& target,
    std::uint32_t admittedCommandCount,
    NativeReadCutPreparation& variableCut) {
    harken::PendingStartRecord& rec = engine.pendingStarts[ledgerSlot];
    const VnVoiceHandle expectedRender =
        (static_cast<VnVoiceHandle>(target.generation) << 32u) |
        target.slot;
    if (!rec.effectSeedsPrepared ||
        rec.preparedSeedRenderHandle != expectedRender) {
        return PendingStartOutcome::Unavailable;
    }
    const VnEmitterHandle startEmitter =
        engine.emitters.IsLive(rec.emitterHandle) ? rec.emitterHandle : 0u;
    (void)engine.emitters.Pose(startEmitter, &rec.source);
    const auto* initialReader = variableCut.Reader();
    float voiceDb = 0;
    if (!TryPendingStartVoiceDb(engine, rec, &voiceDb, initialReader)) return PendingStartOutcome::BankBlocked;
    if (!VolumeStagesConvertible(voiceDb, rec.outputBusVolumeDb)) {
        return PendingStartOutcome::InvalidInput;
    }
    if (!variableCut.PrepareSources()) return PendingStartOutcome::BankBlocked;
    VnVoiceHandle render = 0;
    struct PendingVoicePreparationGuard {
        harken::Engine& engine;
        harken::PendingStartRecord& rec;
        VnVoiceHandle& render;
        bool pinnedTransferred = false;
        bool recipeAttempted = false;
        bool armed = true;
        ~PendingVoicePreparationGuard() {
            if (!armed || render == 0) return;
            engine.bindings.RemoveVoiceEffectInstances(render);
            if (recipeAttempted && rec.recipeBindingCount != 0) {
                engine.bindings.CancelReservedVoiceEffectInstances(rec.publicHandle);
                const auto reserved = engine.bindings.ReserveVoiceEffectInstances(
                    rec.publicHandle, rec.recipeBindingIds.data(), rec.recipeBindingCount, &engine.logicLogRing);
                assert(reserved == VN_OK);
                (void)reserved;
            }
            ReleaseTimelineVoiceBindings(engine, render, false);
            if (pinnedTransferred && rec.pinnedReservedTargets != 0) {
                const bool restored = engine.propertyPublisher.TryGrowWorstCase(rec.pinnedReservedTargets, &engine.logicLogRing);
                assert(restored);
                (void)restored;
            }
            engine.spatial.NoteVoiceEnded(render);
            engine.effectParamTargets.ClearObject(harken::EffectParamTargetStore::Scope::Voice,
                render, static_cast<std::uint32_t>(render >> 32));
            CancelPendingEffectSeeds(engine, rec);
            const auto slot = static_cast<std::uint32_t>(render);
            if (slot < engine.effectSlotTypes.size()) {
                engine.effectSlotTypes[slot].fill(harken::kEffectTypeNone);
                engine.voiceEffectInstanceRefs[slot].fill(harken::EffectInstanceRef{});
            }
            if (slot < engine.effectSlotConfig.size())
                engine.effectSlotConfig[slot].fill(harken::Engine::VoiceEffectSlotConfig{});
            ResetVoiceSendMirror(engine, slot);
            const bool cancelled = engine.voices.CancelPreparedVoice(render);
            assert(cancelled);
            (void)cancelled;
        }
    } preparationGuard{engine, rec, render};

    if (rec.isStream) {
        // Resolve by the pinned file index, not the id: a logical voice
        // admitted before a hot reload starts on the generation it was
        // admitted against, even if the id was replaced while it waited
        // (the pending ref keeps that file open as a retiring generation).
        harken::StreamManager::StreamFacts facts;
        if (!engine.streams.FactsForFileIndex(rec.streamFileIndex, &facts)) {
            // Defensive: the pending ref pins the file open, so it cannot
            // vanish while pending and this is not expected. Handle it
            // anyway — recycle staged effects, release the pin, and end the
            // entry with a logic-side ENDED so the handle goes stale
            // cleanly.
            for (const harken::PendingStartRecord::StagedEffect& staged :
                 rec.effects) {
                if (staged.set && staged.ownsInstance) {
                    engine.effectBank.Recycle(harken::EffectInstanceRef{
                        staged.type, staged.poolIndex, staged.poolGeneration});
                }
            }
            if (rec.heldStreamRef) {
                engine.streams.ReleasePendingRef(rec.streamFileIndex);
            }
            if (rec.heldStreamReservation) {
                --engine.pendingStreamReservations;
            }
            if (rec.pinnedReservedTargets > 0) {
                engine.propertyPublisher.ShrinkWorstCase(
                    rec.pinnedReservedTargets);
            }
            VnNotification ended{};
            ended.type = VN_NOTIFY_VOICE_ENDED;
            ended.voiceHandle = rec.publicHandle;
            engine.logicNotifications.Push(ended);
            engine.bindings.CancelReservedVoiceEffectInstances(
                rec.publicHandle);
            CancelPendingEffectSeeds(engine, rec);
            engine.voiceManager.ReleaseClaim(rec.publicHandle);
            rec.Reset();
            engine.ledger.CancelPending(ledgerSlot);
            return PendingStartOutcome::Ended;
        }
        std::uint32_t streamSlot = 0;
        if (!engine.streams.PeekPreparedFreeSlot(facts.channelCount, &streamSlot)) {
            return PendingStartOutcome::NoStream;
        }
        const std::uint64_t prebufferFrames64 =
            (static_cast<std::uint64_t>(engine.config.prebufferMs) *
                 facts.sampleRate +
             999) /
            1000;
        const std::uint32_t prebufferFrames =
            static_cast<std::uint32_t>(std::min<std::uint64_t>(
                prebufferFrames64, engine.streams.RingFrames()));
        const VnResult played = engine.voices.PlayStream(
            engine.streams.RingOf(streamSlot), facts.channelCount,
            facts.sampleRate, prebufferFrames, rec.baseVolumeDb, rec.ratio,
            rec.busIndex, rec.spatialized, rec.source.posX, rec.source.posY, rec.source.posZ,
            harken::ResolvePanGains(engine.config.mixChannelLayout, 0.0f),
            /*activationStartFrame=*/0, facts.frameCount,
            rec.loopStartFrame, rec.loopEndFrame, rec.loopCount,
            rec.resampleProfile, &render, rec.busGeneration, target.slot,
            target.generation, nullptr, rec.outputBusVolumeDb, true);
        if (played != VN_OK) {
            CancelPendingEffectSeeds(engine, rec);
            return PendingStartOutcome::Unavailable; // slot taken between checks
        }
        // A fresh deferred start begins at frame 0. M9 pressure waiting may
        // later resume that voice mid-source from an audio acknowledgement.
        std::uint64_t streamRingToken = 0;
        const VnResult activated = engine.streams.ActivateSlot(
            streamSlot, facts.fileIndex, /*startFrame=*/0,
            rec.loopStartFrame, rec.loopEndFrame, rec.loopCount,
            &streamRingToken);
        if (activated != VN_OK ||
            !engine.voices.BindStreamRingToken(
                render, engine.streams.RingOf(streamSlot),
                streamRingToken)) {
            CancelPendingEffectSeeds(engine, rec);
            return PendingStartOutcome::DeviceError;
        }
    } else {
        const VnResult played = engine.voices.Play(
            rec.view, rec.baseVolumeDb, rec.ratio, rec.busIndex,
            rec.spatialized, rec.source.posX, rec.source.posY, rec.source.posZ,
            harken::ResolvePanGains(engine.config.mixChannelLayout, 0.0f),
            rec.loopStartFrame, rec.loopEndFrame, rec.loopCount,
            rec.resampleProfile, &render, rec.busGeneration, target.slot,
            target.generation, true, rec.outputBusVolumeDb);
        if (played != VN_OK) {
            CancelPendingEffectSeeds(engine, rec);
            return PendingStartOutcome::Unavailable; // slot taken between checks
        }
    }

    (void)engine.voices.BindMonitorControl(render, engine.ledger.ArmMonitorControl(ledgerSlot, render));
    AdmittedCommandWriter commands(engine, admittedCommandCount,
                                   harken::PlayLedBatchKind::DeferredStart);
    harken::CommandRecord play{};
    play.opcode = harken::kOpcodePlay;
    play.payload.play.handle = render;
    play.payload.play.sourceIdentity = rec.publicHandle;
    (void)commands.Push(play);
    // If the staged emitter was destroyed while the start was pending, start
    // the voice detached (emitter 0): it keeps the staged spatial state and is
    // individually addressable, mirroring the destroy-detaches-live-voices
    // rule for a voice that had not yet claimed its slot.
    engine.params.OnVoiceStarted(render, rec.baseVolumeDb, rec.ratio,
                                 startEmitter);
    engine.voicePlayFacts[static_cast<std::uint32_t>(render)].outputBusVolumeDb =
        rec.outputBusVolumeDb;
    if (rec.hasTonePreset) {
        ApplyTonePresetAndPrime(engine, render, rec.tonePreset, commands);
    }
    engine.spatial.OnVoiceStarted(render, rec.spatialized, rec.source.posX, rec.source.posY,
                                  rec.source.posZ, engine.emitters.Context(startEmitter).spatialEmitter);
    engine.spatial.RestoreVoiceSource(render, rec.source);
    const std::uint32_t renderSlot = static_cast<std::uint32_t>(render);
    if (renderSlot < engine.effectSlotTypes.size()) {
        engine.effectSlotTypes[renderSlot].fill(harken::kEffectTypeNone);
        engine.voiceEffectInstanceRefs[renderSlot].fill(
            harken::EffectInstanceRef{});
    }
    if (renderSlot < engine.effectSlotConfig.size()) {
        engine.effectSlotConfig[renderSlot].fill(
            harken::Engine::VoiceEffectSlotConfig{});
    }
    // Release any prior voice's send mirror on this reused slot before the
    // staged sends repopulate it below.
    ResetVoiceSendMirror(engine, renderSlot);
    // Replay staged per-voice state through the same paths the live setters
    // use, so a deferred voice ends up identical to one set after a normal
    // start.
    if (rec.hasVolume) {
        const float resolvedDb = engine.params.SetApiDirect(
            render, harken::kTargetVoiceVolume, rec.volumeDb);
        harken::CommandRecord cmd{};
        cmd.opcode = harken::kOpcodeSetVoiceVolume;
        cmd.payload.setVoiceVolume.handle = render;
        cmd.payload.setVoiceVolume.volumeDb = resolvedDb;
        cmd.payload.setVoiceVolume.rampMs = 0;
        (void)commands.Push(cmd);
    }
    if (rec.hasPitch) {
        const float cents =
            static_cast<float>(harken::RatioToCents(rec.pitchRatio));
        const float resolvedCents = engine.params.SetApiDirect(
            render, harken::kTargetVoicePitch, cents);
        harken::CommandRecord cmd{};
        cmd.opcode = harken::kOpcodeSetVoicePitch;
        cmd.payload.setVoicePitch.handle = render;
        cmd.payload.setVoicePitch.ratio =
            WireRatioFromCents(static_cast<double>(resolvedCents));
        cmd.payload.setVoicePitch.rampMs = 0;
        (void)commands.Push(cmd);
    }
    if (rec.hasPosition) {
        harken::CommandRecord cmd{};
        cmd.opcode = harken::kOpcodeSetVoicePosition;
        cmd.payload.setVoicePosition.handle = render;
        cmd.payload.setVoicePosition.x = rec.setPosX;
        cmd.payload.setVoicePosition.y = rec.setPosY;
        cmd.payload.setVoicePosition.z = rec.setPosZ;
        (void)commands.Push(cmd);
    }
    if (rec.hasAttenuation) {
        if (engine.spatial.BindVoice(render, rec.attenuationId,
                                      rec.attenuationGeneration) != VN_OK) {
            return PendingStartOutcome::UnknownProfile;
        }
    }
    if (rec.hasDistanceScale) {
        engine.spatial.SetVoiceDistanceScale(render, rec.distanceScale);
    }
    if (rec.hasSpatializationMix) {
        engine.spatial.SetVoiceSpatializationMix(render,
                                                 rec.spatializationMix);
        harken::CommandRecord cmd{};
        cmd.opcode = harken::kOpcodeSetVoiceSpatialScalar;
        cmd.payload.setVoiceSpatialScalar.handle = render;
        cmd.payload.setVoiceSpatialScalar.value = rec.spatializationMix;
        cmd.payload.setVoiceSpatialScalar.kind =
            harken::kSpatialScalarKindSpatializationMix;
        (void)commands.Push(cmd);
    }
    if (rec.hasPan) {
        const float resolvedPan = engine.params.SetApiDirect(
            render, harken::kTargetVoicePan, rec.pan);
        const harken::ResolvedPanGains gains =
            harken::ResolvePanGains(engine.config.mixChannelLayout, resolvedPan);
        harken::CommandRecord cmd{};
        cmd.opcode = harken::kOpcodeSetVoicePan;
        cmd.payload.setVoicePan.handle = render;
        cmd.payload.setVoicePan.pan = gains.pan;
        cmd.payload.setVoicePan.pan2d = engine.params.ReduceWithSlot(
            render, harken::kTargetVoicePan, harken::kSlotAttenuation, 0.0f);
        cmd.payload.setVoicePan.gain0 = gains.gain0;
        cmd.payload.setVoicePan.gain1 = gains.gain1;
        cmd.payload.setVoicePan.channel0 = gains.channel0;
        cmd.payload.setVoicePan.channel1 = gains.channel1;
        (void)commands.Push(cmd);
    }
    if (rec.hasWidth) {
        const float resolvedWidth = engine.params.SetApiDirect(
            render, harken::kTargetVoiceWidth, rec.width);
        harken::CommandRecord cmd{};
        cmd.opcode = harken::kOpcodeSetVoiceSpatialScalar;
        cmd.payload.setVoiceSpatialScalar.handle = render;
        cmd.payload.setVoiceSpatialScalar.value = resolvedWidth;
        cmd.payload.setVoiceSpatialScalar.kind =
            harken::kSpatialScalarKindWidth;
        (void)commands.Push(cmd);
    }
    auto replayPendingFilter = [&](bool has, std::uint32_t cutoffTarget,
                                   std::uint32_t qTarget, float cutoff,
                                   float q) {
        if (!has) {
            return;
        }
        engine.params.SetApiDirect(render, cutoffTarget, cutoff);
        engine.params.SetApiDirect(render, qTarget, q);
        harken::ParamCommit commit;
        commit.handle = render;
        commit.targetId = cutoffTarget;
        commit.resolved = engine.params.ResolvedValue(render, cutoffTarget);
        commit.rampMs = 0;
        harken::CommandRecord cmd{};
        if (MakeParamCommand(engine, commit, &cmd)) {
            (void)commands.Push(cmd);
        }
    };
    replayPendingFilter(rec.hasLowpass, harken::kTargetVoiceLowpassCutoff,
                        harken::kTargetVoiceLowpassQ, rec.lowpassCutoffHz,
                        rec.lowpassQ);
    replayPendingFilter(rec.hasHighpass, harken::kTargetVoiceHighpassCutoff,
                        harken::kTargetVoiceHighpassQ, rec.highpassCutoffHz,
                        rec.highpassQ);
    // Apply per-slot bypass BEFORE installing effects: on the fresh render slot
    // each bypassed slot is still empty, so the command settles its mix directly
    // to the target (no ramp), and the effect install that follows keeps that
    // settled mix — a staged bypassed effect is dry from the first block, the
    // same as the live "bypass while empty, then install" path. Installing first
    // would arm a one-block wet->dry ramp.
    for (std::uint32_t slot = 0;
         slot < engine.config.fxSlotsPerVoice && slot < rec.effectBypass.size();
         ++slot) {
        if (!rec.effectBypass[slot]) {
            continue;
        }
        harken::CommandRecord cmd{};
        cmd.opcode = harken::kOpcodeSetVoiceEffectBypass;
        cmd.payload.setVoiceEffectBypass.handle = render;
        cmd.payload.setVoiceEffectBypass.slot = slot;
        cmd.payload.setVoiceEffectBypass.bypass = 1u;
        (void)commands.Push(cmd);
        if (renderSlot < engine.effectSlotConfig.size()) {
            engine.effectSlotConfig[renderSlot][slot].bypass = true;
        }
    }
    for (std::uint32_t slot = 0; slot < rec.effects.size(); ++slot) {
        harken::PendingStartRecord::StagedEffect& staged =
            rec.effects[slot];
        if (!staged.set) {
            continue;
        }
        assert(staged.ownsInstance);
        harken::CommandRecord cmd{};
        cmd.opcode = harken::kOpcodeSetVoiceEffect;
        cmd.payload.setVoiceEffect.handle = render;
        cmd.payload.setVoiceEffect.slot = slot;
        cmd.payload.setVoiceEffect.effectType = staged.type;
        cmd.payload.setVoiceEffect.poolIndex = staged.poolIndex;
        cmd.payload.setVoiceEffect.poolGeneration = staged.poolGeneration;
        (void)commands.Push(cmd);
        if (renderSlot < engine.effectSlotTypes.size()) {
            engine.effectSlotTypes[renderSlot][slot] = staged.type;
            engine.voiceEffectInstanceRefs[renderSlot][slot] = {
                staged.type, staged.poolIndex, staged.poolGeneration};
        }
        // Mirror the installed config so a later park captures it (the command
        // path above bypasses the live setters' mirroring).
        if (renderSlot < engine.effectSlotConfig.size()) {
            engine.effectSlotConfig[renderSlot][slot].params = staged.params;
        }
        // Seed the effect-parameter binding store from the applied values, like
        // the live install path — a deferred-start install must not leave the
        // store without a base for a parameter a binding may later drive.
        engine.effectParamTargets.CommitPreparedInstalledEffectSeed(
            &rec.preparedSeedTokens[slot]);
    }
    rec.effectSeedsPrepared = false;
    rec.preparedSeedRenderHandle = 0;
    preparationGuard.recipeAttempted = true;
    const bool recipePrimed = PrimeRecipeBindings(
        engine, rec.publicHandle, render, rec.recipeBindingIds.data(),
        rec.recipeBindingCount, commands, initialReader);
    // Recipe effect instances and target seeds were reserved before admission;
    // command room is protected by the single-producer admission writer. A
    // refusal here therefore indicates broken bookkeeping, not a runtime path.
    if (!recipePrimed) return PendingStartOutcome::InvalidInput;
    if (InstallFutureVoiceSends(engine, render, rec.voiceSends, rec.preparedSends) != VN_OK)
        return PendingStartOutcome::Unavailable;
    // Onset of the pinned attachment set (section 5.7): instantiate the
    // identities pinned at acceptance against the CURRENT definition
    // revisions and publish the resolved initial targets into this same
    // admitted run. A Replace that landed while the start was pending is live
    // in these ordered records; audio-side prefix visibility still follows the
    // command-run contract above. Runs after the staged setters so the primed
    // reduction includes their API-direct slots. The acceptance reservation
    // hands over to the binds inside.
    std::uint32_t spatialInitialTargets = 0;
    const auto spatialInitial = engine.spatial.EvaluateVoice(
        render, engine.params, engine.emitters, &spatialInitialTargets);
    if (spatialInitial != VN_OK) return PendingStartOutcome::UnknownProfile;
    preparationGuard.pinnedTransferred = true;
    if (!InstantiatePinnedAndPrime(engine, render, rec.pinnedBindings.data(),
                                   rec.pinnedBindingCount,
                                   rec.pinnedReservedTargets, rec.preparedBindings, commands,
                                   initialReader, spatialInitialTargets)) {
        return PendingStartOutcome::InvalidInput;
    }
    if (commands.Overflowed()) return PendingStartOutcome::BatchTooLarge;
    const auto preparedCommands = commands.Prepare();
    if (preparedCommands != VN_OK) return preparedCommands == VN_BACKPRESSURE
        ? PendingStartOutcome::QueueFull : PendingStartOutcome::DeviceError;
    if (!variableCut.BindVoice(render)) return PendingStartOutcome::BankBlocked;
    if (!engine.voices.CommitPreparedVoice(render)) return PendingStartOutcome::DeviceError;
    engine.params.CommitStagedVoiceBindings(render);
    variableCut.Commit();
    engine.ledger.StartPending(ledgerSlot, render);
    engine.voiceManager.ReleaseClaim(rec.publicHandle);
    if (rec.heldStreamRef) engine.streams.ReleasePendingRef(rec.streamFileIndex);
    if (rec.heldStreamReservation) --engine.pendingStreamReservations;
    if (rec.heldPcmRef && rec.view.useCount != nullptr)
        rec.view.useCount->fetch_sub(1, std::memory_order_release);
    if (renderSlot < engine.voiceOriginPlayable.size()) engine.voiceOriginPlayable[renderSlot] = rec.originPlayable;
    RecordPlayFacts(engine, render, rec.originPlayable, rec.soundId,
                    rec.isStream, rec.view, rec.streamFacts, rec.busIndex, rec.loopStartFrame,
                    rec.loopEndFrame, rec.loopCount, rec.baseVolumeDb, rec.ratio,
                    rec.resampleProfile, rec.priority, rec.recipeBindingStorage,
                    rec.recipeBindingCount, rec.hasTonePreset ? &rec.tonePreset : nullptr,
                    rec.outputBusVolumeDb);
    for (std::uint32_t slot = 0; slot < rec.effects.size(); ++slot)
        if (rec.effects[slot].set) engine.effectBank.PublishInstalled(engine.voiceEffectInstanceRefs[renderSlot][slot]);
    commands.Publish();
    variableCut.ReleaseCalendar();
    preparationGuard.armed = false;
    rec.Reset();
    return PendingStartOutcome::Started;
}

// --- Action Step execution and the pending-Step service ---

// Refreshes the logic-side audio-frame clock (blocks rendered x blockFrames)
// from the published snapshot — a coherent cross-thread read. Monotonic: a
// failed capture leaves the last value in place. Called both when a delayed
// Step is scheduled and when the queue is serviced (Vn_Update),
// so a due frame is measured against a clock current as of the trigger, not the
// previous update.
void RefreshServiceFrameClock(harken::Engine& engine) {
    harken::SnapshotPayload clockPayload;
    if (engine.mixer.Snapshots().Capture(clockPayload)) {
        const std::uint64_t frames =
            clockPayload.blocksRendered * engine.config.blockFrames;
        if (frames > engine.serviceFrameClock) {
            engine.serviceFrameClock = frames;
        }
    }
}

void ObservePinnedGenerationHighWater(harken::Engine& engine) noexcept {
    try {
        const std::uint64_t pinned = PinnedGenerationCount(engine);
        if (pinned > engine.pinnedGenerationHighWater) {
            engine.pinnedGenerationHighWater = pinned;
        }
    } catch (...) {
        // Diagnostics never alter the result of an already-published change.
    }
}

// Logic-thread retirement detection: destroys every drained old generation.
// Runs each Vn_Update and ahead of every media replace, so drained generations
// release their fixed retirement rows. Memory frees here on the logic thread;
// stream file
// handles close on the streaming thread (the thread that owns all file
// I/O), which is nudged only when a retiring file actually exists so the
// common update path pays no cross-thread round trip.
void SweepRetiredGenerations(harken::Engine& engine) {
    engine.vorbis.states.Collect();
    engine.registry.SweepRetired();
    const auto retainResourceToken = [](void* ctx,
                                        harken::PackResourceRevisionToken token) {
        return static_cast<harken::PackComposition*>(ctx)
            ->HasLiveResourceToken(token);
    };
    engine.packs.SweepRetiring(+retainResourceToken,
                               &engine.packComposition);
}

VnResult StopAllCore(harken::Engine& engine, std::uint32_t fadeMs,
                     const harken::MonitorControlCause& cause) {
    if (StopTargetSetTouchesGuardedVoice(
            engine, [](VnVoiceHandle) { return true; },
            [](std::uint32_t, const harken::PendingStartRecord&) {
                return true;
            },
            [](std::uint32_t, const harken::ParkRecord&) { return true; })) {
        engine.commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    std::uint32_t liveCount = 0;
    engine.ledger.ForEachLive(
        [&](VnVoiceHandle, std::uint32_t, std::uint64_t, bool) {
            ++liveCount;
        });
    CapturedGroupStop group;
    const VnResult playables = StopAllPlayablesCore(engine, fadeMs, liveCount, cause, group);
    if (playables != VN_OK) return playables;
    if (!group.Publish(engine, cause))
        engine.ledger.ForEachLive(
        [&](VnVoiceHandle render, std::uint32_t, std::uint64_t, bool) {
            harken::CommandRecord stop{};
            stop.opcode = harken::kOpcodeStop;
            stop.payload.stop.handle = render;
            stop.payload.stop.fadeMs = fadeMs;
            engine.ledger.MarkTerminating(render, cause);
            (void)engine.commands.TryPush(stop);
        });
    if (engine.runtimeRecreateRequired) return VN_RUNTIME_RECREATE_REQUIRED;
    for (const auto& rec : engine.pendingStarts) {
        if (rec.active) {
            const auto slot = engine.pendingStarts.IndexOf(rec);
            CancelPendingStart(engine, slot, fadeMs, cause);
        }
    }
    for (const auto& rec : engine.parkRecords) {
        if (rec.active) {
            const auto slot = engine.parkRecords.IndexOf(rec);
            EndParkedVoice(engine, slot,
                           engine.ledger.PublicHandleForSlot(slot), fadeMs, cause);
        }
    }
    return VN_OK;
}

// Retain the complete last sampled source even without a render slot.
void SampleParkedSource(harken::Engine& engine, harken::ParkRecord& rec) {
    if (rec.spatial.emitterHandle != 0) {
        harken::SpatialSourceState source;
        if (engine.emitters.Pose(rec.spatial.emitterHandle, &source)) {
            rec.spatial.posX = source.posX;
            rec.spatial.posY = source.posY;
            rec.spatial.posZ = source.posZ;
            rec.spatial.fwdX = source.fwdX;
            rec.spatial.fwdY = source.fwdY;
            rec.spatial.fwdZ = source.fwdZ;
            rec.spatial.emitterDistanceScale = source.emitterDistanceScale;
        } else {
            rec.spatial.emitterHandle = 0;
        }
    }
}

// A parked voice's recomputed audibility metric: the non-spatial,
// non-instance contribution frozen at park, plus the live binding
// instance volume term (re-evaluated each tick — section 5.6), plus the
// live distance attenuation. Distance- and binding-driven return are both
// tracked; the cone angular term stayed frozen at park.
float ParkedMetricDb(harken::Engine& engine, harken::ParkRecord& rec) {
    SampleParkedSource(engine, rec);
    if (!rec.spatial.spatialized || rec.spatial.attenuationId == VnObjectId{}) {
        return harken::NarrowResolvedValue(
            harken::AddFiniteContributions(rec.frozenNonSpatialDb, rec.instanceVolumeDb));
    }
    return harken::NarrowResolvedValue(harken::AddFiniteContributions(
        harken::AddFiniteContributions(rec.frozenNonSpatialDb, rec.instanceVolumeDb),
        engine.spatial.AttenuationVolumeDb(
               engine.emitters, rec.spatial.attenuationId, rec.spatial.posX, rec.spatial.posY,
               rec.spatial.posZ, rec.spatial.distanceScale,
               rec.spatial.attenuationGeneration, rec.spatial.emitterDistanceScale)));
}

VnResult PlayImpl(const VnPlayDesc* desc, VnVoiceHandle* outHandle,
                  const harken::MonitorRequestContext& request, bool actionEmitterPlay,
                  bool* outDemotedToTwoD, harken::monitor::RequestObservation* observation) {
    if (outDemotedToTwoD != nullptr) {
        *outDemotedToTwoD = false;
    }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    // Direct plays can arrive between Update calls after audio published a
    // park outcome. Drain first so a released Render slot never carries an
    // occupied mailbox into the next pressure admission on that slot.
    DrainStreamParkMailboxes(*engine);
    // structSize versions the struct across three vintages: the current full
    // size, the vintage that predates the appended emitter/priority fields,
    // and the vintage that also predates loopCount (offsetof marks each field's
    // start, the VnConfig vintage precedent). Appended fields of an older
    // caller read as their defaults; do not remap loopCount 0 (it means
    // infinite).
    const std::uint32_t loopVintageSize =
        static_cast<std::uint32_t>(offsetof(VnPlayDesc, loopCount));
    const std::uint32_t priorityVintageSize =
        static_cast<std::uint32_t>(offsetof(VnPlayDesc, emitterHandle));
    // Past the end of the last field of the emitter/priority vintage, so the
    // presence test below stays true for a caller compiled at this size after
    // something is appended. Testing it against sizeof would silently ignore a
    // priority and an emitter such a caller did set.
    const std::uint32_t emitterPriorityPresentSize =
        static_cast<std::uint32_t>(offsetof(VnPlayDesc, priority) +
                                   sizeof(VnPlayDesc::priority));
    if (desc == nullptr || outHandle == nullptr ||
        (desc->structSize != sizeof(VnPlayDesc) &&
         desc->structSize != priorityVintageSize &&
         desc->structSize != loopVintageSize)) {
        return VN_INVALID_ARG;
    }
    if (observation) {
        observation->TargetContent(desc->soundId, harken::monitor::kContentMedia);
        observation->Submitted();
    }
    // reserved0 is the play-flag bit field. It sits ahead of every vintage
    // boundary, so an older caller has the storage — but not the entry points
    // the flags pair with, so any bit set there is a mis-set field rather than
    // a request. Within the full vintage only defined bits are accepted:
    // refusing an unknown bit keeps the field's meaning single-valued, where
    // ignoring one would silently drop a capability the caller believed it
    // asked for.
    if (desc->reserved0 != 0 &&
        (desc->structSize != sizeof(VnPlayDesc) ||
         (desc->reserved0 & ~static_cast<std::uint32_t>(
                                VN_PLAY_FLAG_STAGED_INSTALL)) != 0)) {
        return VN_INVALID_ARG;
    }
    // A staged install publishes nothing here: it resolves, reserves and stages
    // the whole start. Vn_CommitVoiceStart admits and publishes one indivisible
    // command batch, and the audio side applies it within one quantum. A caller
    // that installs onto a started voice cannot preserve that boundary, since the
    // audio side renders whatever it has when a block comes due.
    const bool stagedInstall =
        (desc->reserved0 &
         static_cast<std::uint32_t>(VN_PLAY_FLAG_STAGED_INSTALL)) != 0;
    std::uint32_t loopCount =
        (desc->structSize >= priorityVintageSize) ? desc->loopCount : 1u;
    // priority defaults to 128 for a caller whose struct predates the field;
    // when present it is 0..255 (0 is the lowest valid priority, not "unset").
    const std::uint32_t priority =
        (desc->structSize >= emitterPriorityPresentSize) ? desc->priority
                                                         : 128u;
    if (desc->structSize >= emitterPriorityPresentSize &&
        desc->priority > 255u) {
        return VN_INVALID_ARG;
    }
    // emitterHandle (present only at the full vintage; 0 = none) attaches the
    // voice to an emitter. A nonzero handle that does not name a live emitter
    // is a stale handle — refuse the play before any side effect, benignly, so
    // a caller racing a destroy gets VN_STALE_HANDLE rather than a wrong-scope
    // voice.
    const VnEmitterHandle emitterHandle =
        (desc->structSize >= emitterPriorityPresentSize)
            ? desc->emitterHandle
            : 0u;
    if (emitterHandle != 0 && !engine->emitters.IsPublicLive(emitterHandle)) {
        return VN_STALE_HANDLE;
    }
    const auto emitterOrigin = engine->monitorEmitters.CaptureOrigin(emitterHandle);
    // Non-finite values must be refused up front: a NaN or infinity ratio
    // reaches the resampler's read position where float-to-integer
    // conversion is undefined behavior. isfinite also rejects NaN that
    // ordinary range comparisons let through.
    if (!std::isfinite(desc->pitchRatio) || desc->pitchRatio < 0.0f ||
        desc->pitchRatio > 64.0f) {
        return VN_INVALID_ARG;
    }
    if (!std::isfinite(desc->volumeDb) ||
        !harken::TryVolumeGainFromDb(desc->volumeDb)) {
        return VN_INVALID_ARG;
    }
    // The spatial mode is a two-value flag; anything else came from a
    // header vintage this engine does not know and is refused rather than
    // guessed at. A 3D voice's initial position becomes acoustic input,
    // so it is validated like every other spatial vector; a 2D voice's
    // position fields stay inert storage, exactly the pre-3D behavior.
    if (desc->spatialized > 1u) {
        return VN_INVALID_ARG;
    }
    bool spatialized = desc->spatialized == 1u;
    if (spatialized &&
        (!std::isfinite(desc->positionX) ||
         !std::isfinite(desc->positionY) ||
         !std::isfinite(desc->positionZ))) {
        return VN_INVALID_ARG;
    }
    const std::uint32_t busIndex = engine->buses.FindIndex(desc->busId);
    if (busIndex == harken::kInvalidBusIndex) {
        return VN_UNKNOWN_ID;
    }

    const VnSoundId originPlayable = desc->soundId;
    const VnSoundId playableId = desc->soundId;
    const auto reference = engine->registry.ReferenceOf(playableId, engine->registry.CookieOf(playableId));
    if (!reference.Valid()) return VN_UNKNOWN_ID;
    const auto view = reference.View();
    const auto range = reference.Range();
    const bool isStream = !view.Valid() && range != nullptr;
    if (!view.Valid() && !isStream) return VN_UNKNOWN_ID;
    harken::StreamManager::StreamFacts streamFacts;
    std::shared_ptr<const harken::PackMediaRange> preparationLease;
    if (isStream) {
        const auto resolved = engine->streams.ResolvePackSource(range, &streamFacts, &preparationLease);
        if (resolved != VN_OK) return resolved;
    }
    const std::uint32_t sourceSampleRate =
        isStream ? streamFacts.sampleRate : view.sampleRate;
    const harken::ResampleProfile resampleProfile =
        harken::SelectResampleProfile(
            sourceSampleRate, engine->config.mixRate.SampleRate());
    const harken::PackLogicImage::VoiceRecipe* voiceRecipe =
        FindPlayVoiceRecipe(*engine, originPlayable, playableId);
    // A playback block is emitted only for an authored non-default pass count,
    // so its presence is the authoring decision and outranks the descriptor.
    if (voiceRecipe != nullptr && voiceRecipe->playback.present != 0) {
        loopCount = voiceRecipe->playback.loopCount;
    }
    const std::uint32_t recipeBindingCount =
        voiceRecipe == nullptr
            ? 0u
            : static_cast<std::uint32_t>(voiceRecipe->Bindings().size());
    const auto recipeBindingStorage = voiceRecipe ? voiceRecipe->bindingStorage : nullptr;
    const std::uint32_t recipeTargets =
        UniqueRecipeTargetCount(*engine, voiceRecipe);

    // Spatial mono/stereo sources retain their channels through processing.
    // Unsupported wider sources are refused consistently for direct and Action plays.
    const std::uint32_t sourceChannels =
        isStream ? streamFacts.channelCount : view.channelCount;
    if (spatialized && sourceChannels > 2) return VN_INVALID_ARG;
    // Resolve the loop region on the logic side so the audio thread performs
    // no lookups: loopable metadata contributes its loop points, everything
    // else loops over the whole file. The stream path passes the resolved
    // region to the streaming thread; the audio thread still consumes only
    // the ring's ordinary end-of-data signal.
    std::uint64_t loopStart = isStream ? 0 : view.loop.startFrame;
    std::uint64_t loopEnd = isStream ? streamFacts.frameCount : view.LoopEndFrame();
    if (isStream) {
        if ((streamFacts.flags & HK_PACK_MEDIA_FLAG_LOOPABLE) != 0) {
            const std::uint64_t end =
                streamFacts.loopEndFrame == 0 ? streamFacts.frameCount
                                               : streamFacts.loopEndFrame;
            if (streamFacts.loopStartFrame < end &&
                end <= streamFacts.frameCount) {
                loopStart = streamFacts.loopStartFrame;
                loopEnd = end;
            }
        }
    } else {
        const harken::PackEntry* loopEntry =
            engine->packs.FindEntryBySound(playableId, engine->registry);
        if (loopEntry != nullptr &&
            (loopEntry->flags & HK_PACK_MEDIA_FLAG_LOOPABLE) != 0) {
            const std::uint64_t end = (loopEntry->loopEndFrame == 0)
                                          ? view.frames
                                          : loopEntry->loopEndFrame;
            // The loader validated loopStart < loopEnd <= frameCount; stay
            // defensive here, collapsing any region that is not strictly
            // inside the resolved length to whole-file.
            if (loopEntry->loopStartFrame < end && end <= view.frames) {
                loopStart = loopEntry->loopStartFrame;
                loopEnd = end;
            }
        }
    }

    // Binding acceptance (sections 5.3/5.7), before any admission or slot
    // claim so every refusal below is side-effect-free. The resolved
    // attachment set pins WHOLE or refuses: a set beyond the per-voice instance slots
    // refuses the play (the no-binding code, instance pool named in the
    // log; the spec pins the resolved set, never a truncation). The
    // section-10.4 worst-case demand for the set's unique targets is
    // reserved HERE, at the earliest failure point, so instantiation at
    // onset (or right below, for an immediate start) cannot fail the
    // capacity gate; the guard releases the reservation on every later
    // refusal path, and success hands it to the pending record, the
    // park hold, or the immediate instantiation.
    const auto pinCount = std::uint64_t{engine->bindings.VoiceAttachmentCount(originPlayable)} +
        (originPlayable == playableId ? 0u : engine->bindings.VoiceAttachmentCount(playableId));
    if (pinCount > UINT32_MAX) return VN_OUT_OF_MEMORY;
    // Borrow reusable control-side storage. Nested calls get independent vectors;
    // pending or parked starts move their accepted storage into their own records.
    struct BindingAdmissionStorage {
        harken::Engine& engine;
        std::vector<harken::PendingStartRecord::PinnedBinding> pins;
        std::vector<harken::ParamSystem::PreparedBindingToken> preparations;
        explicit BindingAdmissionStorage(harken::Engine& owner) : engine(owner) {
            pins.swap(engine.voiceBindingAdmissionScratch);
            preparations.swap(engine.voiceBindingPreparationScratch);
        }
        ~BindingAdmissionStorage() {
            preparations.clear();
            pins.clear();
            if (pins.capacity() > engine.voiceBindingAdmissionScratch.capacity())
                pins.swap(engine.voiceBindingAdmissionScratch);
            if (preparations.capacity() > engine.voiceBindingPreparationScratch.capacity())
                preparations.swap(engine.voiceBindingPreparationScratch);
        }
    } admissionStorage(*engine);
    auto& pinnedBindingStorage = admissionStorage.pins;
    pinnedBindingStorage.resize(static_cast<std::size_t>(pinCount));
    auto* pinnedBindings = pinnedBindingStorage.data();
    std::uint32_t pinnedTargetMask = 0;
    bool hasVariableBindings = false;
    const std::uint32_t matchedBindingCount = MatchVoiceAttachments(
        *engine, originPlayable, playableId, pinnedBindings, static_cast<std::uint32_t>(pinCount),
        pinnedTargetMask, hasVariableBindings);
    assert(matchedBindingCount == pinCount);
    const auto pinnedTargets = static_cast<std::uint32_t>(std::popcount(pinnedTargetMask));
    auto& preparedBindings = admissionStorage.preparations;
    if (!harken::PrepareVoiceBindings(*engine, preparedBindings, matchedBindingCount))
        return VN_BACKPRESSURE;
    const auto resolveInitialVoiceDb = [&](const harken::VariableReadCutReader* reader,
                                           double* result) {
        double bindingsDb = 0.0;
        for (std::uint32_t i = 0; i < matchedBindingCount; ++i) {
            float contribution = 0;
            if (!TryVoiceVolumeBindingContribution(
                    *engine, emitterHandle, pinnedBindings[i].bindingId, &contribution, reader)) return VN_BACKPRESSURE;
            bindingsDb = harken::AddFiniteContributions(bindingsDb, contribution);
        }
        for (std::uint32_t i = 0; i < recipeBindingCount; ++i) {
            float contribution = 0;
            if (!TryVoiceVolumeBindingContribution(
                    *engine, emitterHandle, voiceRecipe->Bindings()[i], &contribution, reader)) return VN_BACKPRESSURE;
            bindingsDb = harken::AddFiniteContributions(bindingsDb, contribution);
        }
        // Match the authoritative Variable slot, then compose with the base.
        *result = harken::AddFiniteContributions(desc->volumeDb, bindingsDb);
        return VN_OK;
    };
    for (std::uint32_t i = 0;
         i < recipeBindingCount; ++i) {
        const harken::BindingTable::Definition* definition =
            engine->bindings.Find(voiceRecipe->Bindings()[i]);
        const bool variable = definition != nullptr &&
            definition->sourceKind == harken::BindingSourceKind::Variable;
        hasVariableBindings = hasVariableBindings || variable;
    }
    if (engine->variables.AdmissionClosed()) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    NativeReadCutPreparation variableCut{engine};
    if (!stagedInstall && hasVariableBindings) {
        if (!variableCut.Capture(emitterHandle)) return VN_BACKPRESSURE;
        for (std::uint32_t i = 0; i < matchedBindingCount; ++i)
            if (!variableCut.ReadBinding(pinnedBindings[i].bindingId)) return VN_BACKPRESSURE;
        for (std::uint32_t i = 0; i < recipeBindingCount; ++i)
            if (!variableCut.ReadBinding(voiceRecipe->Bindings()[i])) return VN_BACKPRESSURE;
    }
    const auto* initialReader = variableCut.Reader();
    double initialVoiceDb = 0.0;
    const auto initialVolumeResult = resolveInitialVoiceDb(initialReader, &initialVoiceDb);
    if (initialVolumeResult != VN_OK) return initialVolumeResult;
    if ((!stagedInstall || !hasVariableBindings) &&
        !VolumeStagesConvertible(initialVoiceDb, 0.0f)) {
        return VN_INVALID_ARG;
    }
    if (pinnedTargets > 0 &&
        !engine->propertyPublisher.TryGrowWorstCase(pinnedTargets,
                                                    &engine->logicLogRing)) {
        return VN_INVALID_CONFIG; // section 10.4, surfaced at acceptance
    }
    struct PinReservationGuard {
        harken::PropertyPublisher* publisher;
        std::uint32_t reserved;
        bool armed = true;
        ~PinReservationGuard() {
            if (armed && reserved > 0) {
                publisher->ShrinkWorstCase(reserved);
            }
        }
    } pinGuard{&engine->propertyPublisher, pinnedTargets};

    if (recipeBindingCount > 0) {
        const VnResult bindingRoom =
            engine->bindings.CanReserveVoiceEffectInstances(
                voiceRecipe->Bindings().data(), recipeBindingCount,
                &engine->logicLogRing);
        if (bindingRoom != VN_OK) {
            return bindingRoom;
        }
    }

    std::array<harken::PendingStartRecord::StagedEffect,
               harken::kMaxFxSlotsPerVoice>
        recipeEffects{};
    std::array<bool, harken::kMaxFxSlotsPerVoice> recipeBypass{};
    struct RecipeEffectGuard {
        harken::Engine* engine;
        std::array<harken::PendingStartRecord::StagedEffect,
                   harken::kMaxFxSlotsPerVoice>* effects;
        bool armed = false;
        ~RecipeEffectGuard() {
            if (armed) {
                RecycleRecipeEffects(*engine, *effects);
            }
        }
    } recipeGuard{engine, &recipeEffects};
    const auto stageRecipe = [&](bool prepared = false) {
        const VnResult result = StageVoiceRecipe(
            *engine, voiceRecipe, &recipeEffects, &recipeBypass, prepared);
        recipeGuard.armed = result == VN_OK;
        return result;
    };

    const double ratio =
        (desc->pitchRatio == 0.0f)
            ? 1.0
            : ClampWireRatio(static_cast<double>(desc->pitchRatio));

    harken::SpatialSourceState acceptedSource;
    acceptedSource.posX = desc->positionX;
    acceptedSource.posY = desc->positionY;
    acceptedSource.posZ = desc->positionZ;
    (void)engine->emitters.Pose(emitterHandle, &acceptedSource);
    double immediateAudibilityDb = initialVoiceDb;
    if (spatialized && voiceRecipe != nullptr &&
        voiceRecipe->spatial.attenuationId != VnObjectId{}) {
        immediateAudibilityDb = harken::AddFiniteContributions(
            immediateAudibilityDb, engine->spatial.AttenuationVolumeDb(
                engine->emitters, voiceRecipe->spatial.attenuationId, acceptedSource.posX,
                acceptedSource.posY, acceptedSource.posZ,
                voiceRecipe->spatial.distanceScale, 0,
                acceptedSource.emitterDistanceScale));
    }
    harken::VoiceManager::RenderRequest freshRequest;
    freshRequest.kind = harken::VoiceManager::RequestKind::Fresh;
    freshRequest.priority = priority;
    freshRequest.audibilityDb = immediateAudibilityDb;
    freshRequest.residency =
        isStream ? harken::VoiceManager::Residency::RenderRequired
                 : harken::VoiceManager::Residency::
                       ApproximateParkingAllowed;
    const bool virtualCapacityAvailable =
        !isStream &&
        engine->ledger.ParkedCount() <
            engine->config.voiceCapacity.Virtual();
    harken::VoiceManager::FreeRender noFree;
    const harken::VoiceManager::Decision virtualDecision =
        engine->voiceManager.Decide(
            freshRequest, engine->config.audibilityParkEnabled != 0,
            virtualCapacityAvailable, engine->config.parkThresholdDb,
            /*stealPolicy=*/0, noFree, nullptr, 0);
    // An immediately inaudible resident PCM voice can be born Virtual when
    // every current voice-volume term is known before admission. A staged
    // install's terms are not all known yet — the caller has not installed its
    // gain, attenuation or effects — so it stages instead and is judged at its
    // commit, against the complete state.
    if (!stagedInstall && virtualDecision.kind ==
        harken::VoiceManager::DecisionKind::DirectVirtual) {
        CaptureVoiceRecipeConfig(voiceRecipe, engine->CurrentProjectId(),
            &recipeEffects, &recipeBypass);
        VnVoiceHandle pendingPublic = 0;
        std::uint32_t pendingSlot = 0;
        if (!engine->ledger.AcquirePending(
                &pendingPublic, &pendingSlot, priority, request, emitterOrigin, desc->soundId)) {
            engine->voices.NoteNoVoiceRefusal();
            return VN_NO_VOICE;
        }
        if (recipeBindingCount > 0) {
            const VnResult reserved =
                engine->bindings.ReserveVoiceEffectInstances(
                    pendingPublic, voiceRecipe->Bindings().data(),
                    recipeBindingCount, &engine->logicLogRing);
            if (reserved != VN_OK) {
                engine->ledger.CancelPending(pendingSlot);
                return reserved;
            }
        }
        harken::PendingStartRecord& rec = engine->pendingStarts[pendingSlot];
        rec.Reset();
        rec.active = true;
        rec.publicHandle = pendingPublic;
        rec.isStream = false;
        rec.view = view;
        rec.soundId = playableId;
        rec.originPlayable = originPlayable;
        rec.loopStartFrame = loopStart;
        rec.loopEndFrame = loopEnd;
        rec.loopCount = loopCount;
        rec.baseVolumeDb = desc->volumeDb;
        rec.ratio = ratio;
        rec.resampleProfile = resampleProfile;
        rec.busIndex = busIndex;
        rec.busGeneration = engine->buses.GenerationAt(busIndex);
        rec.spatialized = spatialized;
        rec.source = acceptedSource;
        rec.priority = priority;
        rec.emitterHandle = emitterHandle;
        rec.pinnedBindings = std::move(pinnedBindingStorage);
        rec.pinnedBindingCount = matchedBindingCount;
        rec.pinnedReservedTargets = pinnedTargets;
        rec.preparedBindings = std::move(preparedBindings);
        AdoptVoiceRecipe(*engine, rec, voiceRecipe, recipeBindingStorage, recipeEffects, recipeBypass);
        recipeGuard.armed = false;
        pinGuard.armed = false;
        if (view.useCount != nullptr) {
            view.useCount->fetch_add(1, std::memory_order_relaxed);
            rec.heldPcmRef = true;
        }
        if (CommitDirectParkPending(*engine, pendingSlot, initialReader) !=
            DirectParkPendingResult::Parked) {
            AbandonPendingStart(*engine, pendingSlot);
            return VN_DEVICE_ERROR;
        }
        *outHandle = pendingPublic;
        return VN_OK;
    }

    // A staged install stays in the pending-start ledger until the caller's
    // commit admits and publishes one indivisible command batch.
    if (stagedInstall) {
        if (isStream) {
            // Guarantee the deferred stream start a slot the same way the
            // steal path does: only free capacity beyond the outstanding
            // reservations counts, and the reservation taken below keeps this
            // start's slot from being handed out twice.
            if (engine->streams.FreeSlotCount() <=
                engine->pendingStreamReservations) {
                return VN_NO_STREAM;
            }
        }
        const VnResult recipeStaged = stageRecipe();
        if (recipeStaged != VN_OK) {
            return recipeStaged;
        }
        VnVoiceHandle pendingPublic = 0;
        std::uint32_t pendingSlot = 0;
        if (!engine->ledger.AcquirePending(&pendingPublic, &pendingSlot,
                                           priority, request, emitterOrigin, desc->soundId)) {
            engine->voices.NoteNoVoiceRefusal();
            return VN_NO_VOICE;
        }
        if (recipeBindingCount > 0) {
            const VnResult reserved =
                engine->bindings.ReserveVoiceEffectInstances(
                    pendingPublic, voiceRecipe->Bindings().data(),
                    recipeBindingCount, &engine->logicLogRing);
            if (reserved != VN_OK) {
                engine->ledger.CancelPending(pendingSlot);
                return reserved;
            }
        }
        harken::PendingStartRecord& rec = engine->pendingStarts[pendingSlot];
        rec.Reset();
        rec.active = true;
        rec.publicHandle = pendingPublic;
        // Hold the record out of the deferred pass until the caller commits.
        rec.stagedInstall = stagedInstall;
        rec.isStream = isStream;
        rec.priority = priority;
        rec.emitterHandle = emitterHandle;
        rec.baseVolumeDb = desc->volumeDb;
        rec.ratio = ratio;
        rec.resampleProfile = resampleProfile;
        rec.busIndex = busIndex;
        rec.busGeneration = engine->buses.GenerationAt(busIndex);
        rec.spatialized = spatialized;
        rec.source = acceptedSource;
        rec.loopStartFrame = loopStart;
        rec.loopEndFrame = loopEnd;
        rec.loopCount = loopCount;
        // The Sound id this deferred start named, stamped onto the render
        // slot's origin when the start lands.
        rec.originPlayable = originPlayable;
        // The registered Sound id kept for the deferred-start play facts.
        rec.soundId = playableId;
        // Pin the resolved attachment set at acceptance (section 5.7):
        // "resolve first, then schedule" extends to bindings — attaching
        // or detaching after this point does not alter this queued play.
        // Identities only: the curves are read at onset, so a Replace in
        // the gap is live on the first audible block. The acceptance-
        // reserved worst-case demand rides the record from here on.
        rec.pinnedBindings = std::move(pinnedBindingStorage);
        rec.pinnedBindingCount = matchedBindingCount;
        rec.pinnedReservedTargets = pinnedTargets;
        rec.preparedBindings = std::move(preparedBindings);
        AdoptVoiceRecipe(*engine, rec, voiceRecipe, recipeBindingStorage, recipeEffects, recipeBypass);
        recipeGuard.armed = false;
        pinGuard.armed = false;
        if (isStream) {
            // Pin the stream registration and reserve a slot for the onset,
            // exactly as a steal-deferred stream start does.
            rec.streamFileIndex = streamFacts.fileIndex;
            rec.streamFacts = streamFacts;
            rec.heldStreamRef =
                engine->streams.AcquirePendingRef(streamFacts.fileIndex);
            if (!rec.heldStreamRef) {
                AbandonPendingStart(*engine, pendingSlot);
                return VN_NO_STREAM;
            }
            ++engine->pendingStreamReservations;
            rec.heldStreamReservation = true;
        } else {
            rec.view = view;
            // Hold a use-count reference so the resolved PCM survives the
            // onset window; the deferred start transfers it to the live
            // voice.
            if (view.useCount != nullptr) {
                view.useCount->fetch_add(1, std::memory_order_relaxed);
                rec.heldPcmRef = true;
            }
        }
        *outHandle = pendingPublic;
        return VN_OK;
    }

    harken::VoiceManager::Decision admission;
    if (!DecideRenderAdmission(*engine, freshRequest,
                               virtualCapacityAvailable, &admission)) {
        engine->voices.NoteNoVoiceRefusal();
        return VN_NO_VOICE;
    }
    if (admission.kind == harken::VoiceManager::DecisionKind::Refuse ||
        admission.kind ==
            harken::VoiceManager::DecisionKind::DirectVirtual) {
        engine->voices.NoteNoVoiceRefusal();
        return VN_NO_VOICE;
    }
    harken::VoiceManager::FreeRender freeRender;
    if (admission.kind == harken::VoiceManager::DecisionKind::Steal) {
        // Steal: choose a victim among live voices with priority <= incoming
        // under the configured policy (quietest / oldest). No candidate degrades
        // to VN_NO_VOICE like refuse.
        const VnVoiceHandle victim = admission.victimRenderHandle;
        if (victim == 0) {
            engine->voices.NoteNoVoiceRefusal();
            return VN_NO_VOICE;
        }
        if (PreflightStreamVictimCompletion(*engine, victim) ==
            StreamVictimCompletionGuard::CompletionGuarded) {
            return VN_BACKPRESSURE;
        }
        // A stream incoming needs a stream slot at start, not just a voice
        // slot. Preflight it here, side-effect-free, so the deferred start is
        // bounded. A slot is guaranteed only if either:
        //   - an unreserved free slot exists now (free slots exceed the slots
        //     already promised to other pending starts), which this start then
        //     reserves so a later admission cannot overbook the same slot; or
        //   - the chosen victim is itself a stream voice, whose release frees a
        //     stream slot promised to this start (each victim is stolen at most
        //     once — already-stolen voices are excluded from candidates).
        // Both cases take a reservation (committed in the staging block below,
        // after AcquirePending succeeds, so a later refusal leaks nothing):
        // even the victim's slot, once it frees and detaches, would otherwise
        // be claimable by an unrelated normal play before this deferred start
        // runs, reintroducing the unbounded spin. The guarantee is decided
        // here, before any side effect.
        if (isStream) {
            const bool unreservedFreeSlot =
                engine->streams.FreeSlotCount() >
                engine->pendingStreamReservations;
            bool streamGuaranteed = unreservedFreeSlot;
            if (!streamGuaranteed) {
                const std::uint32_t victimSlot =
                    static_cast<std::uint32_t>(victim);
                streamGuaranteed =
                    victimSlot < engine->voicePlayFacts.size() &&
                    engine->voicePlayFacts[victimSlot].valid &&
                    engine->voicePlayFacts[victimSlot].isStream;
            }
            if (!streamGuaranteed) {
                return VN_NO_STREAM;
            }
        }
        const VnResult recipeStaged = stageRecipe();
        if (recipeStaged != VN_OK) {
            return recipeStaged;
        }
        // Reserve the incoming voice as a pending-start entry (deferred start).
        VnVoiceHandle pendingPublic = 0;
        std::uint32_t pendingSlot = 0;
        if (!engine->ledger.AcquirePending(&pendingPublic, &pendingSlot,
                                           priority, request, emitterOrigin, desc->soundId)) {
            engine->voices.NoteNoVoiceRefusal();
            return VN_NO_VOICE;
        }
        if (recipeBindingCount > 0) {
            const VnResult reserved =
                engine->bindings.ReserveVoiceEffectInstances(
                    pendingPublic, voiceRecipe->Bindings().data(),
                    recipeBindingCount, &engine->logicLogRing);
            if (reserved != VN_OK) {
                engine->ledger.CancelPending(pendingSlot);
                return reserved;
            }
        }
        // Stage every resource the deferred start needs before publishing the
        // victim claim or mutating the victim.
        harken::PendingStartRecord& rec = engine->pendingStarts[pendingSlot];
        rec.Reset();
        rec.active = true;
        rec.publicHandle = pendingPublic;
        rec.isStream = isStream;
        rec.priority = priority;
        rec.emitterHandle = emitterHandle;
        rec.baseVolumeDb = desc->volumeDb;
        rec.ratio = ratio;
        rec.resampleProfile = resampleProfile;
        rec.busIndex = busIndex;
        rec.busGeneration = engine->buses.GenerationAt(busIndex);
        rec.spatialized = spatialized;
        rec.source = acceptedSource;
        rec.loopStartFrame = loopStart;
        rec.loopEndFrame = loopEnd;
        rec.loopCount = loopCount;
        // The Sound id stamped onto the render slot's origin when the deferred
        // start lands.
        rec.originPlayable = originPlayable;
        // The registered Sound id kept for the deferred-start play facts.
        rec.soundId = playableId;
        // Pin the resolved attachment set at acceptance (section 5.7),
        // exactly as the onset-deferred path does: identities, read
        // against current revisions when the steal-deferred start lands,
        // with the acceptance reservation riding the record.
        rec.pinnedBindings = std::move(pinnedBindingStorage);
        rec.pinnedBindingCount = matchedBindingCount;
        rec.pinnedReservedTargets = pinnedTargets;
        rec.preparedBindings = std::move(preparedBindings);
        AdoptVoiceRecipe(*engine, rec, voiceRecipe, recipeBindingStorage, recipeEffects, recipeBypass);
        recipeGuard.armed = false;
        pinGuard.armed = false;
        if (isStream) {
            // A pending stream voice holds no stream slot; pin its
            // registration so the source survives the pending window and
            // cannot be swapped (unregister refuses VN_IN_USE while pinned).
            // The deferred start re-resolves the (guaranteed-live) source and
            // hands the pin off to the active stream's own count.
            rec.streamFileIndex = streamFacts.fileIndex;
            rec.streamFacts = streamFacts;
            rec.heldStreamRef =
                engine->streams.AcquirePendingRef(streamFacts.fileIndex);
            if (!rec.heldStreamRef) {
                AbandonPendingStart(*engine, pendingSlot);
                return VN_NO_STREAM;
            }
            // Reserve a stream slot for this deferred start (guaranteed above).
            ++engine->pendingStreamReservations;
            rec.heldStreamReservation = true;
        } else {
            rec.view = view;
            // Hold a use-count reference so the PCM survives while pending; the
            // deferred start transfers it to the live voice.
            if (view.useCount != nullptr) {
                view.useCount->fetch_add(1, std::memory_order_relaxed);
                rec.heldPcmRef = true;
            }
        }
        if (!AdmitCommandBatch(
                *engine, PendingStartCommandDemand(*engine, rec) + 1u)) {
            AbandonPendingStart(*engine, pendingSlot);
            engine->commands.NoteBackpressure();
            return VN_BACKPRESSURE;
        }
        const VnVoiceHandle futureRender =
            (static_cast<VnVoiceHandle>(
                 harken::VoiceManager::SuccessorGeneration(victim))
             << 32u) |
            static_cast<std::uint32_t>(victim);
        if (!PreparePendingEffectSeeds(*engine, rec, futureRender)) {
            AbandonPendingStart(*engine, pendingSlot);
            return VN_DEVICE_ERROR;
        }
        if (!engine->voices.PrepareSlotWorkingSet(static_cast<std::uint32_t>(victim),
                sourceChannels, resampleProfile)) {
            AbandonPendingStart(*engine, pendingSlot);
            engine->voices.NoteNoVoiceRefusal();
            return VN_NO_VOICE;
        }
        const StreamVictimWaitResult waitResult =
            TryWaitStreamVictim(*engine, victim, pendingPublic);
        if (waitResult == StreamVictimWaitResult::Refused) {
            AbandonPendingStart(*engine, pendingSlot);
            engine->voices.NoteNoVoiceRefusal();
            return VN_NO_VOICE;
        }
        if (waitResult == StreamVictimWaitResult::NotApplicable) {
            if (!engine->voiceManager.PublishClaim(victim,
                                                   pendingPublic)) {
                AbandonPendingStart(*engine, pendingSlot);
                engine->voices.NoteNoVoiceRefusal();
                return VN_NO_VOICE;
            }
            // The exact claim is now visible to every other admission path.
            // Commit the victim's bounded stop only after all fallible staging
            // completed.
            engine->ledger.MarkStolen(victim);
            ++engine->voiceStolenCount;
            harken::CommandRecord stop{};
            stop.opcode = harken::kOpcodeStop;
            stop.payload.stop.handle = victim;
            stop.payload.stop.fadeFrames = engine->config.blockFrames;
            (void)engine->commands.TryPush(stop);
        }
        *outHandle = pendingPublic;
        return VN_OK;
    }
    freeRender.available = true;
    freeRender.slot = admission.renderSlot;
    freeRender.generation = admission.renderGeneration;

    if (!variableCut.PrepareSources()) return VN_BACKPRESSURE;

    // Normal start: a free render slot exists. The matched attachment
    // set (resolved and reserved at acceptance above) admits its play
    // command TOGETHER with the instances' resolved initial values —
    // first-block correctness (section 5.7) applies to an immediate start
    // exactly as to a deferred one, and the refusal stays side-effect-free
    // (nothing is claimed yet; the acceptance guard releases the
    // capacity reservation on this and every later refusal path).
    std::uint32_t recipeCommands = recipeTargets;
    if (voiceRecipe != nullptr) {
        if (voiceRecipe->tone.present != 0) {
            recipeCommands += 4;
        }
        recipeCommands +=
            static_cast<std::uint32_t>(voiceRecipe->installs.size());
        for (const harken::PackVoiceRecipeInstall& install :
             voiceRecipe->installs) {
            if (install.bypass != 0) {
                ++recipeCommands;
            }
        }
    }
    const std::uint32_t initialCommandBound = 1 + pinnedTargets + recipeCommands +
        SpatialStartCommandDemand(spatialized, voiceRecipe != nullptr &&
            voiceRecipe->spatial.attenuationId != VnObjectId{});
    // Reserve the owning Logical identity before preparing successor-generation
    // records or staging effect instances. A ledger-full play must refuse as
    // VN_NO_VOICE without consulting the seed budget, and every prepared set is
    // thereby covered by the Logical-capacity-derived store budget.
    VnVoiceHandle publicHandle = 0;
    std::uint32_t ledgerSlot = 0;
    if (!engine->ledger.Acquire(&publicHandle, &ledgerSlot, request, emitterOrigin, desc->soundId)) {
        engine->voices.NoteNoVoiceRefusal();
        return VN_NO_VOICE;
    }
    struct LedgerReservationGuard {
        harken::VoiceLedger* ledger;
        std::uint32_t slot;
        bool armed = true;
        ~LedgerReservationGuard() {
            if (armed) {
                ledger->Release(slot);
            }
        }
    } ledgerGuard{&engine->ledger, ledgerSlot};
    const VnResult recipeStaged = stageRecipe(true);
    if (recipeStaged != VN_OK) {
        return recipeStaged;
    }
    std::array<harken::EffectParamTargetStore::PreparedSeedToken,
               harken::kMaxFxSlotsPerVoice>
        recipeSeedTokens{};
    struct RecipeSeedGuard {
        harken::Engine* engine;
        std::array<harken::EffectParamTargetStore::PreparedSeedToken,
                   harken::kMaxFxSlotsPerVoice>* tokens;
        bool armed = false;
        ~RecipeSeedGuard() {
            if (armed) {
                CancelPreparedRecipeEffectSeeds(*engine, *tokens);
            }
        }
    } recipeSeedGuard{engine, &recipeSeedTokens};
    const VnVoiceHandle expectedRender =
        (static_cast<VnVoiceHandle>(freeRender.generation) << 32u) |
        freeRender.slot;
    if (!PrepareRecipeEffectSeeds(
            *engine, recipeEffects, expectedRender,
            &recipeSeedTokens)) {
        return VN_DEVICE_ERROR;
    }
    recipeSeedGuard.armed = true;
    if (recipeBindingCount > 0) {
        const VnResult reserved =
            engine->bindings.ReserveVoiceEffectInstances(
                publicHandle, voiceRecipe->Bindings().data(),
                recipeBindingCount, &engine->logicLogRing);
        if (reserved != VN_OK) {
            return reserved;
        }
    }
    struct RecipeBindingGuard {
        harken::BindingTable* bindings;
        VnVoiceHandle publicHandle;
        bool armed;
        ~RecipeBindingGuard() {
            if (armed) {
                bindings->CancelReservedVoiceEffectInstances(publicHandle);
            }
        }
    } recipeBindingGuard{&engine->bindings, publicHandle,
                         recipeBindingCount > 0};

    // The internal render-slot handle the audio thread and the logic-side
    // maps (parameter system, spatializer, effect mirror) are keyed by.
    VnVoiceHandle renderHandle = 0;
    struct DirectPreparationGuard {
        harken::Engine* engine;
        VnVoiceHandle* render;
        bool armed = true;
        ~DirectPreparationGuard() {
            if (!armed || *render == 0) return;
            engine->bindings.RemoveVoiceEffectInstances(*render);
            ReleaseTimelineVoiceBindings(*engine, *render, false);
            engine->spatial.NoteVoiceEnded(*render);
            engine->effectParamTargets.ClearObject(
                harken::EffectParamTargetStore::Scope::Voice, *render,
                static_cast<std::uint32_t>(*render >> 32));
            const auto index = static_cast<std::uint32_t>(*render);
            if (index < engine->effectSlotTypes.size()) {
                engine->effectSlotTypes[index].fill(harken::kEffectTypeNone);
                engine->voiceEffectInstanceRefs[index].fill(harken::EffectInstanceRef{});
            }
            if (index < engine->effectSlotConfig.size())
                engine->effectSlotConfig[index].fill(harken::Engine::VoiceEffectSlotConfig{});
            ResetVoiceSendMirror(*engine, index);
            const bool cancelled = engine->voices.CancelPreparedVoice(*render);
            assert(cancelled);
            (void)cancelled;
        }
    } directPreparationGuard{engine, &renderHandle};
    if (isStream) {
        // Refusal order: voice capacity, then stream-slot capacity — each
        // side-effect-free. The probe carries play()'s refusal accounting;
        // the peek claims nothing, so a VN_NO_STREAM refusal leaves no
        // trace. Only this thread claims voice or stream slots, so both
        // observations hold through the claims below.
        const VnResult capacity = engine->voices.CheckCapacityForPlay();
        if (capacity != VN_OK) {
            return capacity;
        }
        // A slot promised to a steal-deferred stream start is not available to
        // a normal play: only free capacity beyond the outstanding
        // reservations counts, so a reserved slot cannot be consumed out from
        // under a pending start. With no reservations this is exactly the prior
        // peek behavior (bit-for-bit under the default config).
        std::uint32_t streamSlot = 0;
        if (engine->streams.FreeSlotCount() <=
                engine->pendingStreamReservations ||
            !engine->streams.PeekFreeSlot(&streamSlot) ||
            !engine->streams.PrepareSlotWorkingSet(streamSlot, streamFacts.channelCount)) {
            return VN_NO_STREAM;
        }
        // Prebuffer span converted to source frames, rounded up so a
        // nonzero configured span never resolves to a zero-frame gate.
        // The math stays in 64 bits and is clamped to the ring capacity
        // (the effective gate ceiling anyway) before narrowing, so no
        // sampleRate/prebufferMs combination can wrap the cast.
        const std::uint64_t prebufferFrames64 =
            (static_cast<std::uint64_t>(engine->config.prebufferMs) *
                 streamFacts.sampleRate +
             999) /
            1000;
        const std::uint32_t prebufferFrames =
            static_cast<std::uint32_t>(std::min<std::uint64_t>(
                prebufferFrames64,
                engine->streams.RingFrames()));
        const VnResult played = engine->voices.PlayStream(
            engine->streams.RingOf(streamSlot), streamFacts.channelCount,
            streamFacts.sampleRate, prebufferFrames, desc->volumeDb, ratio,
            busIndex, spatialized, desc->positionX, desc->positionY,
            desc->positionZ,
            harken::ResolvePanGains(engine->config.mixChannelLayout, 0.0f),
            /*activationStartFrame=*/0, streamFacts.frameCount,
            loopStart, loopEnd, loopCount,
            resampleProfile, &renderHandle,
            engine->buses.GenerationAt(busIndex),
            freeRender.slot, freeRender.generation,
            /*resumeToken=*/nullptr, /*outputBusVolumeDb=*/0.0f,
            /*prepared=*/true);
        if (played != VN_OK) {
            return played; // unreachable after the probe; defensive
        }
        // Publish the stream slot only after the voice context is fully
        // wired: the streaming thread starts feeding the ring the moment
        // Active is visible.
        // A fresh play begins at frame 0 because no public field requests an
        // offset. M9 pressure waiting may later resume it mid-source from an
        // exact audio-side checkpoint.
        std::uint64_t streamRingToken = 0;
        const VnResult activated = engine->streams.ActivateSlot(
            streamSlot, streamFacts.fileIndex, /*startFrame=*/0, loopStart,
            loopEnd, loopCount, &streamRingToken);
        if (activated != VN_OK ||
            !engine->voices.BindStreamRingToken(
                renderHandle, engine->streams.RingOf(streamSlot),
                streamRingToken)) {
            return activated != VN_OK ? activated : VN_DEVICE_ERROR;
        }
    } else {
        const VnResult result = engine->voices.Play(
            view, desc->volumeDb, ratio, busIndex, spatialized,
            desc->positionX, desc->positionY, desc->positionZ,
            harken::ResolvePanGains(engine->config.mixChannelLayout, 0.0f),
            loopStart, loopEnd, loopCount, resampleProfile, &renderHandle,
            engine->buses.GenerationAt(busIndex), freeRender.slot,
            freeRender.generation, /*prepared=*/true);
        if (result != VN_OK) {
            return result;
        }
    }

    (void)engine->voices.BindMonitorControl(renderHandle,
        engine->ledger.ArmMonitorControl(ledgerSlot, renderHandle));
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodePlay;
    command.payload.play.handle = renderHandle;
    command.payload.play.sourceIdentity = publicHandle;
    AdmittedCommandWriter writer(*engine, std::min(initialCommandBound,
        static_cast<std::uint32_t>(engine->playLedBatchScratch.size())),
                                harken::PlayLedBatchKind::DirectStart);
    (void)writer.Push(command);
    // The authored volume and pitch become the combine model's base
    // values: setters and bindings layer on top of them, never overwrite.
    // The logic-side maps key on the render-slot handle, not the public one.
    engine->params.OnVoiceStarted(renderHandle, desc->volumeDb, ratio,
                                  emitterHandle);
    engine->voicePlayFacts[static_cast<std::uint32_t>(renderHandle)].outputBusVolumeDb = 0.0f;
    harken::VoiceTonePreset recipeTonePreset;
    const bool hasRecipeTonePreset =
        RecipeTonePreset(voiceRecipe, &recipeTonePreset);
    if (hasRecipeTonePreset) {
        ApplyTonePresetAndPrime(*engine, renderHandle, recipeTonePreset, writer);
    }
    // Known start-time geometry joins the same admitted batch as the source.
    engine->spatial.OnVoiceStarted(renderHandle, spatialized,
                                   desc->positionX, desc->positionY,
                                   desc->positionZ,
                                   engine->emitters.Context(emitterHandle).spatialEmitter);
    engine->spatial.RestoreVoiceSource(renderHandle, acceptedSource);
    if (voiceRecipe != nullptr &&
        voiceRecipe->spatial.attenuationId != VnObjectId{}) {
        const auto bound = engine->spatial.BindVoice(
            renderHandle, voiceRecipe->spatial.attenuationId,
            engine->spatial.CurrentProfileGeneration(
                voiceRecipe->spatial.attenuationId));
        if (bound != VN_OK) return bound;
        engine->spatial.SetVoiceDistanceScale(
            renderHandle, voiceRecipe->spatial.distanceScale);
    }
    // Reset this render slot's effect-type mirror: reusing a slot must not
    // inherit the previous voice's installed effect types (param validation).
    const std::uint32_t slotIndex = static_cast<std::uint32_t>(renderHandle);
    if (slotIndex < engine->effectSlotTypes.size()) {
        engine->effectSlotTypes[slotIndex].fill(harken::kEffectTypeNone);
        engine->voiceEffectInstanceRefs[slotIndex].fill(
            harken::EffectInstanceRef{});
    }
    if (slotIndex < engine->effectSlotConfig.size()) {
        engine->effectSlotConfig[slotIndex].fill(
            harken::Engine::VoiceEffectSlotConfig{});
    }
    for (std::uint32_t slot = 0; slot < recipeEffects.size(); ++slot) {
        if (recipeBypass[slot]) {
            harken::CommandRecord bypass{};
            bypass.opcode = harken::kOpcodeSetVoiceEffectBypass;
            bypass.payload.setVoiceEffectBypass.handle = renderHandle;
            bypass.payload.setVoiceEffectBypass.slot = slot;
            bypass.payload.setVoiceEffectBypass.bypass = 1u;
            (void)writer.Push(bypass);
            if (slotIndex < engine->effectSlotConfig.size()) {
                engine->effectSlotConfig[slotIndex][slot].bypass = true;
            }
        }
        const harken::PendingStartRecord::StagedEffect& staged =
            recipeEffects[slot];
        if (!staged.set) {
            continue;
        }
        harken::CommandRecord install{};
        install.opcode = harken::kOpcodeSetVoiceEffect;
        install.payload.setVoiceEffect.handle = renderHandle;
        install.payload.setVoiceEffect.slot = slot;
        install.payload.setVoiceEffect.effectType = staged.type;
        install.payload.setVoiceEffect.poolIndex = staged.poolIndex;
        install.payload.setVoiceEffect.poolGeneration =
            staged.poolGeneration;
        (void)writer.Push(install);
        if (slotIndex < engine->effectSlotTypes.size()) {
            engine->effectSlotTypes[slotIndex][slot] = staged.type;
            engine->voiceEffectInstanceRefs[slotIndex][slot] = {
                staged.type, staged.poolIndex, staged.poolGeneration};
        }
        if (slotIndex < engine->effectSlotConfig.size()) {
            engine->effectSlotConfig[slotIndex][slot].params = staged.params;
        }
        engine->effectParamTargets.CommitPreparedInstalledEffectSeed(
            &recipeSeedTokens[slot]);
    }
    recipeSeedGuard.armed = false;
    if (recipeBindingCount > 0) {
        const bool recipePrimed = PrimeRecipeBindings(
            *engine, publicHandle, renderHandle,
            voiceRecipe->Bindings().data(), recipeBindingCount, writer, initialReader);
        if (!recipePrimed) return writer.Overflowed() ? VN_INVALID_CONFIG : VN_INVALID_ARG;
        recipeBindingGuard.armed = false;
    }
    // Release any prior voice's send mirror on this reused render slot: a fresh
    // voice starts with no sends (matching the render context's fresh state).
    ResetVoiceSendMirror(*engine, slotIndex);
    // Instantiate the activated attachments and publish their resolved
    // initial values into this same admitted batch (headroom verified
    // above): the voice's first block renders with bound initial values.
    // The acceptance reservation hands over to the binds inside
    // (release-then-regrow), so the guard disarms first.
    std::uint32_t spatialInitialTargets = 0;
    const auto spatialInitial = engine->spatial.EvaluateVoice(
        renderHandle, engine->params, engine->emitters, &spatialInitialTargets);
    if (spatialInitial != VN_OK) return spatialInitial;
    if (matchedBindingCount > 0 || spatialInitialTargets != 0) {
        pinGuard.armed = false;
        if (!InstantiatePinnedAndPrime(*engine, renderHandle, pinnedBindings,
                                       matchedBindingCount, pinnedTargets, preparedBindings, writer,
                                       initialReader, spatialInitialTargets)) {
            return writer.Overflowed() ? VN_INVALID_CONFIG : VN_INVALID_ARG;
        }
    }
    // Only the physical command count determines permanent batch capacity.
    // Neutral lanes and tone tuple deduplication can reduce the upper bound.
    if (writer.Overflowed() || !AtomicBatchFitsCapacities(*engine, writer.Count()))
        return VN_INVALID_CONFIG;
    std::array<harken::EffectPoolBank::PreparedCommitProof, harken::kMaxFxSlotsPerVoice> recipeProofs;
    for (std::uint32_t slot = 0; slot < recipeEffects.size(); ++slot) {
        if (!recipeEffects[slot].set) continue;
        if (!engine->effectBank.ProvePreparedCommit(engine->voiceEffectInstanceRefs[slotIndex][slot],
                recipeEffects[slot].identity, &recipeProofs[slot])) return VN_DEVICE_ERROR;
    }
    if (!AdmitCommandBatch(*engine, writer.Count())) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const auto preparedCommands = writer.Prepare();
    if (preparedCommands != VN_OK) return preparedCommands;
    if (!variableCut.BindVoice(renderHandle)) return VN_BACKPRESSURE;
    if (!engine->voices.CommitPreparedVoice(renderHandle)) return VN_DEVICE_ERROR;
    engine->params.CommitStagedVoiceBindings(renderHandle);
    variableCut.Commit();
    for (auto& proof : recipeProofs) if (proof.Valid()) std::move(proof).Consume();
    engine->ledger.BindRender(ledgerSlot, renderHandle, priority);
    if (slotIndex < engine->voiceOriginPlayable.size())
        engine->voiceOriginPlayable[slotIndex] = originPlayable;
    RecordPlayFacts(*engine, renderHandle, originPlayable, playableId,
                    isStream, view, streamFacts, busIndex, loopStart, loopEnd, loopCount,
                    desc->volumeDb, ratio, resampleProfile, priority,
                    recipeBindingStorage,
                    recipeBindingCount, hasRecipeTonePreset ? &recipeTonePreset : nullptr);
    for (std::uint32_t slot = 0; slot < recipeEffects.size(); ++slot)
        if (recipeEffects[slot].set)
            engine->effectBank.PublishInstalled(engine->voiceEffectInstanceRefs[slotIndex][slot]);
    writer.Publish();
    variableCut.ReleaseCalendar();
    directPreparationGuard.armed = false;
    recipeGuard.armed = false;
    ledgerGuard.armed = false;
    *outHandle = publicHandle;
    return VN_OK;
}

} // namespace harken_api
