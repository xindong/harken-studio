#include "Audibility.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../TopologySlotPlan.h"
#include "../action/ReadCutPreparation.h"
#include "../container/MusicPlanService.h"
#include "../playback/VoiceInstallPlan.h"
#include "../playback/VoicePublication.h"
#include "../topology/TopologyPublication.h"
#include "CommandBatch.h"
#include "DiagnosticsSupport.h"
#include "InitialProperties.h"
#include "VoiceAdmission.h"
#include "VoiceBindings.h"
#include "VoiceControl.h"
#include "VoiceStopPlan.h"

#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/MonitorLifecycleSink.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/media/PackFormat.h"
#include "harken/render/BuiltinEffects.h"
#include "harken/render/EffectRegistry.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <limits>
#include <new>
#include <utility>
#include <vector>

#if !defined(HARKEN_RT_QUALIFICATION)
namespace harken::detail {
namespace {
thread_local void (*parkedReadCutCapturedHook)(Engine&, VariableReadCutRef, void*) = nullptr;
thread_local void* parkedReadCutCapturedContext = nullptr;
}
void SetParkedReadCutCapturedHookForTest(
    void (*hook)(Engine&, VariableReadCutRef, void*), void* context) noexcept {
    parkedReadCutCapturedHook = hook;
    parkedReadCutCapturedContext = context;
}
} // namespace harken::detail
#endif

namespace harken_api {

bool FindUnclaimedFreeRender(
    harken::Engine& engine, harken::VoiceManager::FreeRender* out);

bool FindRenderForClaimant(
    harken::Engine& engine, VnVoiceHandle publicHandle,
    harken::VoiceManager::FreeRender* out);

// The section-5.6 per-tick re-evaluation of a parked voice's binding
// instances: volume (feeds the return-audibility metric) and pitch (the
// virtual cursor's advance rate), read against the CURRENT definition
// revision and the CURRENT scoped Variable values (emitter-local when the
// captured emitter is live, else global). A definition a park identity
// references cannot unregister while parked, so a missing definition is
// only defensive.
bool ReevaluateParkedInstances(harken::Engine& engine,
                               harken::ParkRecord& rec,
                               const harken::VariableReadCutReader* reader = nullptr) {
    double volumeDb = 0.0;
    double pitchCents = 0.0;
    for (const harken::ParamSystem::InstanceState& inst :
         rec.bindingInstances) {
        const harken::BindingTable::Definition* def =
            engine.bindings.Find(inst.definitionId);
        if (def == nullptr || def->scopeKind != harken::kTargetScopeVoice) {
            continue;
        }
        float input = 0.0f;
        bool hasInput = false;
        if (reader != nullptr && def->sourceKind == harken::BindingSourceKind::Variable) {
            const auto status = reader->Read(def->variableId, &input);
            if (status == harken::VariableReadCutValueStatus::Failed) return false;
            hasInput = status == harken::VariableReadCutValueStatus::Value;
        } else {
            hasInput = engine.params.ScopedVariableValue(&engine.emitters,
                rec.stateEmitter, def->variableId, &input);
        }
        if (!hasInput) {
            continue;
        }
        const float contribution = def->Evaluate(input);
        if (def->targetId == harken::kTargetVoiceVolume) {
            volumeDb = harken::AddFiniteContributions(volumeDb, contribution);
        } else if (def->targetId == harken::kTargetVoicePitch) {
            pitchCents += static_cast<double>(contribution);
        }
    }
    rec.instanceVolumeDb = volumeDb;
    rec.instancePitchCents = pitchCents;
    rec.resolvedPitchRatio =
        WireRatioFromCents(rec.resolvedPitchCents + pitchCents);
    return true;
}

// Parks one live PCM voice at the given source cursor: captures its replay
// state, issues the internal Stop(0) that frees the render slot, transitions
// the ledger entry to Parked (keeping the public handle), and emits PARKED.
// Command room for the stop was verified by the caller.
void LogLogicAllocFailure(harken::Engine& engine,
                          harken::detail::LogicAllocSite site,
                          std::uint64_t object = 0) noexcept;

void DoParkVoice(harken::Engine& engine, VnVoiceHandle render,
                 std::uint64_t cursor, std::uint32_t loopsRemaining) {
    const std::uint32_t slot = static_cast<std::uint32_t>(render);
    const harken::VoicePlayFacts facts = engine.voicePlayFacts[slot];
    const VnVoiceHandle publicHandle = engine.ledger.ToPublic(render);
    const float metric =
        engine.params.ResolvedValue(render, harken::kTargetVoiceVolume);

    harken::Spatializer::SpatialVoiceState spatial;
    float attenAtPark = 0.0f;
    engine.spatial.CaptureVoice(render, &spatial, &attenAtPark);

    const harken::VoiceLedger::Resolved resolved =
        engine.ledger.Classify(publicHandle);
    if (resolved.kind != harken::VoiceLedger::HandleKind::Live) {
        return;
    }
    if (GuardCompletionMutation(engine, publicHandle) != VN_OK) {
        return;
    }
    std::uint32_t ledgerSlot = resolved.ledgerSlot;
    harken::ParkRecord& rec = engine.parkRecords[ledgerSlot];
    rec = harken::ParkRecord{};
    try {
        harken::detail::CheckedGrow(
            rec.apiDirect, harken::kBuiltinTargetCount,
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        rec.apiDirect.reserve(harken::kBuiltinTargetCount);
        harken::detail::CheckedGrow(
            rec.bindings, engine.params.VoiceBindingCount(render),
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        rec.bindings.reserve(engine.params.VoiceBindingCount(render));
        harken::detail::CheckedGrow(
            rec.bindingInstances, engine.params.VoiceBindingCount(render),
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        rec.bindingInstances.reserve(engine.params.VoiceBindingCount(render));
        harken::detail::CheckedGrow(
            rec.effects, engine.config.fxSlotsPerVoice,
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        rec.effects.reserve(engine.config.fxSlotsPerVoice);
    } catch (const std::bad_alloc&) {
        harken::LogRecord record{};
        record.level = VN_LOG_ERROR;
        record.code = harken::kLogCodeLogicAllocFailure;
        record.arg0 = static_cast<std::uint64_t>(
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        record.arg1 = publicHandle;
        engine.logicLogRing.Push(record);
        return;
    }

    harken::CommandRecord stop{};
    stop.opcode = harken::kOpcodeStop;
    stop.payload.stop.handle = render;
    stop.payload.stop.fadeMs = 0; // immediate cut: the render slot frees
    if (!engine.bindings.PrepareVoiceEffectInstancePark(render)) return;
    if (!engine.commands.TryPush(stop)) {
        engine.bindings.CancelVoiceEffectInstancePark(render);
        // The live voice and ledger identity remain untouched when the internal
        // stop cannot be admitted despite the caller's capacity preflight.
        harken::LogRecord record{};
        record.level = VN_LOG_INFO;
        record.code = harken::kLogCodeParkStopDeferredNoCommandRoom;
        record.arg0 = publicHandle;
        engine.logicLogRing.Push(record);
        return;
    }

    if (!engine.ledger.Park(render, &ledgerSlot)) {
        engine.bindings.CancelVoiceEffectInstancePark(render);
        return; // defensive: the entry was not Live
    }
    rec.active = true;
    rec.facts = facts;
    rec.recipeBindingStorage = facts.recipeBindingStorage;
    rec.recipeBindingIds = facts.recipeBindingIds;
    rec.recipeBindingCount = facts.recipeBindingCount;
    rec.streamResumeFrame = 0;
    rec.virtualCursor = static_cast<double>(cursor);
    rec.lastAdvanceFrame = engine.serviceFrameClock;
    // Virtual time advances at the pitch the render side actually consumed
    // frames at: the full combine-resolved cents, wire-clamped exactly as
    // the pitch command path clamps. The definition-backed instance term
    // is split out and kept LIVE (section 5.6): resolvedPitchCents holds
    // the frozen non-instance remainder (base + API-direct + raw
    // bindings), and every tick re-evaluates the instance term so the
    // cursor advances at the CURRENT resolved pitch.
    const double instanceVolumeDb = engine.params.InstanceContribution(
        render, harken::kTargetVoiceVolume, &engine.emitters);
    const double instancePitchCents =
        static_cast<double>(engine.params.InstanceContribution(
            render, harken::kTargetVoicePitch, &engine.emitters));
    rec.resolvedPitchCents =
        static_cast<double>(engine.params.ResolvedValue(
            render, harken::kTargetVoicePitch)) -
        instancePitchCents;
    rec.instancePitchCents = instancePitchCents;
    rec.resolvedPitchRatio =
        WireRatioFromCents(rec.resolvedPitchCents + instancePitchCents);
    rec.loopsRemaining = loopsRemaining;
    // Non-spatial, non-instance contribution frozen at park (base +
    // API-direct + raw bindings); the parked metric adds live distance
    // attenuation AND the live instance volume term to this.
    rec.frozenNonSpatialDb = harken::AddFiniteContributions(
        harken::AddFiniteContributions(metric, -attenAtPark), -instanceVolumeDb);
    rec.instanceVolumeDb = instanceVolumeDb;
    rec.spatial = spatial;
    rec.stateEmitter = engine.params.EmitterHandleOf(render);
    engine.params.CaptureVoiceState(render, &rec.apiDirect, &rec.bindings);
    // Binding instance identities, never curve copies (section 5.6): the
    // parked voice keeps LIVE instances, re-evaluated each tick against
    // the current definition revision and current scoped values, and
    // re-applied by identity on return. The instance ENTRIES leave the
    // parameter table now — the identities above are the parked voice's
    // instances — and their worst-case demand transfers to the record as
    // a held reservation, so the return's re-binds grow back into
    // guaranteed room and the later slot reuse releases only the raw
    // bindings' demand (no double release, no leak).
    engine.params.CaptureVoiceInstances(render, &rec.bindingInstances);
    rec.instanceReservedTargets = engine.params.PurgeVoiceInstances(render);
    // Park the voice's effect-parameter binding apply-instances: they KEEP their
    // pool slots as a held reservation (still keyed by this render handle), so
    // the return can retarget them to the fresh slot without re-allocating (it
    // cannot be refused) and a new apply that would exceed capacity while the
    // voice is parked refuses correctly. The vacated render slot's store records
    // are cleared here; return re-seeds a fresh slot and the reservation folds
    // onto it. A parked voice keeps its effect-parameter bindings by identity,
    // exactly like its built-in instances above.
    rec.parkedRenderHandle = render;
    engine.bindings.ParkVoiceEffectInstances(render);
    engine.meterProbes.NoteVoiceTerminal(engine, publicHandle, render);
    engine.params.RetireVoiceTargets(render);
    engine.effectParamTargets.ClearObject(
        harken::EffectParamTargetStore::Scope::Voice,
        static_cast<std::uint64_t>(render),
        static_cast<std::uint32_t>(render >> 32));
    // Capture the voice's effect chain (type + committed params + bypass) so the
    // return reconstructs it. A fresh instance is acquired at return, so only the
    // configuration travels — never the DSP state.
    rec.effects.clear();
    if (slot < engine.effectSlotTypes.size()) {
        for (std::uint32_t fx = 0; fx < engine.config.fxSlotsPerVoice; ++fx) {
            // Capture every slot's bypass (persists per slot, independent of an
            // installed effect); capture params only for populated slots.
            rec.effectBypass[fx] = engine.effectSlotConfig[slot][fx].bypass;
            const std::uint32_t type = engine.effectSlotTypes[slot][fx];
            if (type == harken::kEffectTypeNone) {
                continue;
            }
            harken::CapturedEffect cap;
            cap.slot = fx;
            cap.type = type;
            cap.params = engine.effectSlotConfig[slot][fx].params;
            cap.identity = engine.effectBank.ObjectIdentity(engine.voiceEffectInstanceRefs[slot][fx]);
            rec.effects.push_back(cap);
        }
    }
    // Capture the voice's sends (dense target + level) so the return re-issues
    // them. A parked voice holds no render slot, so its sends contribute nothing
    // while parked and reappear on return.
    if (slot < engine.voiceSendConfig.size()) {
        rec.voiceSends = engine.voiceSendConfig[slot];
    }
    // Pin the PCM source against unregister while parked; released at return or
    // when the parked voice ends.
    if (!facts.isStream && facts.view.useCount != nullptr) {
        facts.view.useCount->fetch_add(1, std::memory_order_relaxed);
        rec.heldPcmRef = true;
    }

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
            harken::AddFiniteContributions(rec.frozenNonSpatialDb, rec.instanceVolumeDb));
        facts.volumeKnown = true;
        facts.notifyType = VN_NOTIFY_VOICE_PARKED;
        engine.ledger.ObserveVoice(harken::MonitorLifecyclePhase::VoicePark,
                                   ledgerSlot, VN_ACTION_TERMINAL_NONE, facts);
    }
#endif
}

StreamVictimCompletionGuard PreflightStreamVictimCompletion(
    harken::Engine& engine, VnVoiceHandle victim) {
    if (!engine.HasVirtualCapacity()) {
        return StreamVictimCompletionGuard::NotApplicable;
    }
    const std::uint32_t renderSlot =
        static_cast<std::uint32_t>(victim);
    if (renderSlot >= engine.voicePlayFacts.size()) {
        return StreamVictimCompletionGuard::NotApplicable;
    }
    const harken::VoicePlayFacts& facts =
        engine.voicePlayFacts[renderSlot];
    if (!facts.valid || !facts.isStream) {
        return StreamVictimCompletionGuard::NotApplicable;
    }
    const VnVoiceHandle publicHandle = engine.ledger.ToPublic(victim);
    const harken::VoiceLedger::Resolved resolved =
        engine.ledger.Classify(publicHandle);
    if (publicHandle == 0 ||
        resolved.kind != harken::VoiceLedger::HandleKind::Live) {
        return StreamVictimCompletionGuard::Invalid;
    }
    return GuardCompletionMutation(engine, publicHandle) == VN_OK
               ? StreamVictimCompletionGuard::Allowed
               : StreamVictimCompletionGuard::CompletionGuarded;
}

StreamVictimWaitResult TryWaitStreamVictim(
    harken::Engine& engine, VnVoiceHandle victim,
    VnVoiceHandle claimant) {
    const StreamVictimCompletionGuard completionGuard =
        PreflightStreamVictimCompletion(engine, victim);
    if (completionGuard == StreamVictimCompletionGuard::NotApplicable) {
        return StreamVictimWaitResult::NotApplicable;
    }
    if (completionGuard != StreamVictimCompletionGuard::Allowed) {
        return StreamVictimWaitResult::Refused;
    }
    const std::uint32_t renderSlot =
        static_cast<std::uint32_t>(victim);
    const harken::VoicePlayFacts facts =
        engine.voicePlayFacts[renderSlot];
    const VnVoiceHandle publicHandle = engine.ledger.ToPublic(victim);
    const harken::VoiceLedger::Resolved resolved =
        engine.ledger.Classify(publicHandle);
    if (!AdmitSingleCommand(engine) ||
        !engine.streams.AcquirePendingRef(facts.streamFileIndex)) {
        return StreamVictimWaitResult::Refused;
    }
    harken::ParkRecord& rec = engine.parkRecords[resolved.ledgerSlot];
    rec = harken::ParkRecord{};
    try {
        harken::detail::CheckedGrow(
            rec.apiDirect, harken::kBuiltinTargetCount,
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        rec.apiDirect.reserve(harken::kBuiltinTargetCount);
        harken::detail::CheckedGrow(
            rec.bindings, engine.params.VoiceBindingCount(victim),
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        rec.bindings.reserve(engine.params.VoiceBindingCount(victim));
        harken::detail::CheckedGrow(
            rec.bindingInstances, engine.params.VoiceBindingCount(victim),
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        rec.bindingInstances.reserve(
            engine.params.VoiceBindingCount(victim));
        harken::detail::CheckedGrow(
            rec.effects, engine.config.fxSlotsPerVoice,
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        rec.effects.reserve(engine.config.fxSlotsPerVoice);
    } catch (const std::bad_alloc& failure) {
        harken::detail::RecordLogicAllocFailure(failure,
            harken::detail::LogicAllocSite::ParkCaptureStorage, publicHandle);
        engine.streams.ReleasePendingRef(facts.streamFileIndex);
        LogLogicAllocFailure(
            engine, harken::detail::LogicAllocSite::ParkCaptureStorage,
            publicHandle);
        return StreamVictimWaitResult::Refused;
    }

    harken::Spatializer::SpatialVoiceState spatial;
    float attenAtPark = 0.0f;
    engine.spatial.CaptureVoice(victim, &spatial, &attenAtPark);
    const float metric =
        engine.params.ResolvedValue(victim, harken::kTargetVoiceVolume);
    const double instanceVolumeDb = engine.params.InstanceContribution(
        victim, harken::kTargetVoiceVolume, &engine.emitters);
    const double instancePitchCents =
        static_cast<double>(engine.params.InstanceContribution(
            victim, harken::kTargetVoicePitch, &engine.emitters));

    rec.facts = facts;
    rec.recipeBindingStorage = facts.recipeBindingStorage;
    rec.recipeBindingIds = facts.recipeBindingIds;
    rec.recipeBindingCount = facts.recipeBindingCount;
    rec.lastAdvanceFrame = engine.serviceFrameClock;
    rec.resolvedPitchCents =
        static_cast<double>(engine.params.ResolvedValue(
            victim, harken::kTargetVoicePitch)) -
        instancePitchCents;
    rec.instancePitchCents = instancePitchCents;
    rec.resolvedPitchRatio =
        WireRatioFromCents(rec.resolvedPitchCents + instancePitchCents);
    rec.frozenNonSpatialDb = harken::AddFiniteContributions(
        harken::AddFiniteContributions(metric, -attenAtPark), -instanceVolumeDb);
    rec.instanceVolumeDb = instanceVolumeDb;
    rec.spatial = spatial;
    rec.stateEmitter = engine.params.EmitterHandleOf(victim);
    engine.params.CaptureVoiceState(victim, &rec.apiDirect, &rec.bindings);
    engine.params.CaptureVoiceInstances(victim, &rec.bindingInstances);
    rec.parkedRenderHandle = victim;
    for (std::uint32_t fx = 0;
         fx < engine.config.fxSlotsPerVoice; ++fx) {
        rec.effectBypass[fx] =
            engine.effectSlotConfig[renderSlot][fx].bypass;
        const std::uint32_t type =
            engine.effectSlotTypes[renderSlot][fx];
        if (type == harken::kEffectTypeNone) {
            continue;
        }
        harken::CapturedEffect cap;
        cap.slot = fx;
        cap.type = type;
        cap.params = engine.effectSlotConfig[renderSlot][fx].params;
        cap.identity = engine.effectBank.ObjectIdentity(engine.voiceEffectInstanceRefs[renderSlot][fx]);
        rec.effects.push_back(cap);
    }
    rec.voiceSends = engine.voiceSendConfig[renderSlot];
    rec.heldStreamRef = true;
    std::uint64_t requestSequence =
        engine.nextStreamParkRequestSequence++;
    if (requestSequence == 0) {
        requestSequence = engine.nextStreamParkRequestSequence++;
    }
    rec.streamParkRequestSequence = requestSequence;
    if (!engine.bindings.PrepareVoiceEffectInstancePark(victim)) {
        engine.streams.ReleasePendingRef(facts.streamFileIndex);
        rec = harken::ParkRecord{};
        return StreamVictimWaitResult::Refused;
    }
    if (!engine.voices.ReserveStreamPark(
            victim, publicHandle, requestSequence,
            facts.resampleProfile)) {
        engine.bindings.CancelVoiceEffectInstancePark(victim);
        engine.streams.ReleasePendingRef(facts.streamFileIndex);
        rec = harken::ParkRecord{};
        return StreamVictimWaitResult::Refused;
    }
    if (!engine.voiceManager.PublishClaim(victim, claimant)) {
        engine.bindings.CancelVoiceEffectInstancePark(victim);
        engine.voices.AbortStreamParkReservation(
            victim, publicHandle, requestSequence);
        engine.streams.ReleasePendingRef(facts.streamFileIndex);
        rec = harken::ParkRecord{};
        return StreamVictimWaitResult::Refused;
    }
    std::uint32_t ledgerSlot = resolved.ledgerSlot;
    if (!engine.ledger.Park(victim, &ledgerSlot)) {
        engine.bindings.CancelVoiceEffectInstancePark(victim);
        engine.voiceManager.ReleaseClaim(claimant);
        engine.voices.AbortStreamParkReservation(
            victim, publicHandle, requestSequence);
        engine.streams.ReleasePendingRef(facts.streamFileIndex);
        rec = harken::ParkRecord{};
        return StreamVictimWaitResult::Refused;
    }

    rec.active = true;
    rec.state = harken::ParkRecord::State::StreamAckPending;
    rec.streamResumeFrame = 0;
    rec.instanceReservedTargets =
        engine.params.PurgeVoiceInstances(victim);
    engine.bindings.ParkVoiceEffectInstances(victim);
    engine.meterProbes.NoteVoiceTerminal(
        engine, publicHandle, victim);
    engine.params.RetireVoiceTargets(victim);
    engine.effectParamTargets.ClearObject(
        harken::EffectParamTargetStore::Scope::Voice,
        static_cast<std::uint64_t>(victim),
        static_cast<std::uint32_t>(victim >> 32));

    harken::CommandRecord stop{};
    stop.opcode = harken::kOpcodeStop;
    stop.payload.stop.handle = victim;
    stop.payload.stop.fadeFrames = engine.config.blockFrames;
    stop.payload.stop.mode = harken::kStopModeStreamPark;
    stop.payload.stop.publicHandle = publicHandle;
    stop.payload.stop.parkRequestSequence = requestSequence;
    (void)engine.commands.TryPush(stop);

    ++engine.voiceParkedCount;
    const std::uint64_t parked = engine.ledger.ParkedCount();
    if (parked > engine.parkedHighWater) {
        engine.parkedHighWater = parked;
    }
    return StreamVictimWaitResult::Committed;
}

// A successor owns both its exact source generation and a render seat from
// release through installation. A different free source row cannot spend it.
std::uint32_t AvailableUnclaimedRenders(const harken::Engine& engine) noexcept {
    const auto& pool = engine.voices;
    const auto slots = pool.AvailableSlotCount();
    if (!slots || !pool.Managed() || pool.Limits().Enabled()) return slots;
    const auto occupied = pool.OccupiedRenderCount();
    if (occupied >= pool.RenderCapacity()) return 0;
    const auto free = pool.RenderCapacity() - occupied;
    const auto promised = engine.voiceManager.ReleasedClaims(
        [&](auto source) { return pool.IsAlive(source); });
    return promised >= free ? 0u : std::min(slots, free - promised);
}

bool HasUnclaimedRender(const harken::Engine& engine) noexcept {
    if (!engine.voices.HasFreeRender()) return false;
    if (!engine.voices.Managed()) return true;
    const auto promised = engine.voiceManager.ReleasedClaims(
        [&](auto source) { return engine.voices.IsAlive(source); });
    return !promised || engine.voices.OccupiedRenderCount() + promised < engine.voices.RenderCapacity();
}

bool FindUnclaimedSource(harken::Engine& engine, harken::VoiceManager::FreeRender* out) {
    *out = {};
    for (std::uint32_t slot = 0; slot < engine.voices.Capacity(); ++slot) {
        if (engine.voiceManager.IsSlotClaimed(slot)) {
            continue;
        }
        std::uint32_t generation = 0;
        if (engine.voices.FreeSlotGeneration(slot, &generation)) {
            out->available = true;
            out->slot = slot;
            out->generation = generation;
            return true;
        }
    }
    return false;
}

bool FindUnclaimedFreeRender(
    harken::Engine& engine, harken::VoiceManager::FreeRender* out) {
    *out = {};
    return HasUnclaimedRender(engine) && FindUnclaimedSource(engine, out);
}

bool FindRenderForClaimant(
    harken::Engine& engine, VnVoiceHandle publicHandle,
    harken::VoiceManager::FreeRender* out) {
    VnVoiceHandle victim = 0;
    if (!engine.voiceManager.ClaimFor(publicHandle, &victim)) {
        return FindUnclaimedFreeRender(engine, out);
    }
    *out = harken::VoiceManager::FreeRender{};
    if (engine.voices.Resolve(victim) != nullptr) {
        return false;
    }
    const std::uint32_t slot = static_cast<std::uint32_t>(victim);
    std::uint32_t generation = 0;
    if (!engine.voices.FreeSlotGeneration(slot, &generation) ||
        !engine.voiceManager.IsClaimReady(publicHandle, generation,
                                          /*victimStillLive=*/false)) {
        return false;
    }
    out->available = true;
    out->slot = slot;
    out->generation = generation;
    return true;
}

static bool GatherStealCandidates(harken::Engine& engine) {
    if (engine.voiceManager.CandidatesCollected()) return true;
    using Manager = harken::VoiceManager;
    engine.voiceManager.ClearCandidates();
    bool complete = true;
    engine.ledger.ForEachResource(
        [&](VnVoiceHandle render, VnVoiceHandle identity, std::uint32_t priority,
            std::uint64_t startOrder, bool terminating, auto visibility) {
            if (!complete) return;
            if (!engine.voices.HasRender(render)) {
                // A held source cannot be offered twice. Its fallback rank
                // can still change before the original claim is resolved.
                if (engine.config.voiceStealPolicy == 1 && engine.voices.Limits().Enabled() &&
                    !engine.voices.IsVirtual(render)) {
                    Manager::LiveCandidate held;
                    held.audibilityDb = engine.params.ResolvedValue(render, harken::kTargetVoiceVolume);
                    if (std::isfinite(held.audibilityDb))
                        engine.voices.RefreshHeldPressureOrder(render, Manager::PressureOrder(held, 1));
                }
                return;
            }
            const auto slot = static_cast<std::uint32_t>(render);
            const auto& facts = engine.voicePlayFacts[slot];
            const bool internal = visibility == harken::VoiceLedger::PublicVisibility::PlayableOwnedInternal;
            const bool resident = facts.timelineSource && facts.renderHandle == render;
            if (internal && !resident) return;
            const bool directResident = !internal && facts.valid && facts.renderHandle == render &&
                !facts.isStream;
            const bool rawPcm = directResident && !facts.view.encoded &&
                facts.resampleProfile == harken::ResampleProfile::LegacyCompatibility;
            const bool claimed = engine.voiceManager.IsSlotClaimed(slot);
            harken::CompletionMutationBinding completionBinding{};
            bool completionProtected =
                !engine.ledger.CaptureCompletionMutationForRender(render, &completionBinding);
            if (!completionProtected && !harken::IsCanonicalUnboundCompletionMutation(completionBinding)) {
                harken::CompletionOwnerRef owner{};
                // Trading only the DSP seat leaves the original completion
                // producer installed. Stale or terminal ownership is never transferable.
                completionProtected = !resident || !facts.canVirtualize ||
                    !engine.config.audibilityParkEnabled ||
                    !engine.timelineOccurrences.CaptureCompletionOwner(completionBinding.occurrence, &owner) ||
                    harken::EvaluateCompletionMutationBinding(completionBinding, &owner) !=
                        harken::CompletionMutationGuardResult::OwnerPinned;
            }
            const double audibility = engine.params.ResolvedValue(render, harken::kTargetVoiceVolume);
            Manager::LiveCandidate candidate;
            candidate.renderHandle = render;
            candidate.publicHandle = identity;
            candidate.priority = priority;
            candidate.startOrder = startOrder;
            candidate.audibilityDb = audibility;
            candidate.internal = internal;
            const bool streamWait = facts.isStream && facts.canWaitForStream &&
                engine.config.audibilityParkEnabled && facts.renderHandle == render;
            candidate.canYield = resident && (facts.canVirtualize || streamWait);
            const bool direct = (directResident || (!internal && streamWait)) && engine.voices.CanYieldRender(render) &&
                !engine.variables.HasNativePublicationHold(render);
            // A resident decoder or insert can finish its own fade without
            // being eligible for PCM cursor-only virtualization.
            candidate.directReplace = direct && directResident;
            candidate.directTransfer = direct && (rawPcm || streamWait) &&
                std::all_of(engine.effectSlotTypes[slot].begin(), engine.effectSlotTypes[slot].end(),
                    [](auto type) { return type == harken::kEffectTypeNone; });
            candidate.residency = facts.isStream ? Manager::Residency::RenderRequired
                                                 : Manager::Residency::ApproximateParkingAllowed;
            const bool protectedWindow = resident && (!engine.voices.CanYieldRender(render) ||
                engine.variables.HasNativePublicationHold(render) || (facts.isStream && !streamWait));
            candidate.protection = terminating || claimed || completionProtected || protectedWindow
                ? Manager::Protection::Protected : Manager::Protection::Displaceable;
            if (!engine.voiceManager.AddCandidate(candidate)) {
                harken::LogRecord record{};
                record.level = VN_LOG_ERROR;
                record.code = 0x4D380002u;
                record.arg0 = render;
                engine.logicLogRing.Push(record);
                complete = false;
                return;
            }
            if (!std::isfinite(audibility)) {
                harken::LogRecord record{};
                record.level = VN_LOG_ERROR;
                record.code = 0x4D380001u;
                record.arg0 = candidate.publicHandle;
                record.arg1 = render;
                engine.logicLogRing.Push(record);
            }
        });
    if (!complete) {
        engine.voiceManager.ClearCandidates();
        return false;
    }
    if (engine.voices.Limits().Enabled() && engine.config.audibilityParkEnabled &&
        engine.config.voiceStealPolicy) {
        // Supply the eligible set once for all authored starts. Reuse the
        // manager's priority and protection checks. Eligibility alone never
        // grants virtual capacity, which a real reservation must supply.
        Manager::RenderRequest start;
        start.kind = Manager::RequestKind::PlayableStart;
        start.priority = Manager::kPlayablePriority;
        start.residency = Manager::Residency::RenderRequired;
        start.canWaitForFade = false;
        for (const auto& candidate : engine.voiceManager.Candidates()) {
            const auto choice = engine.voiceManager.Decide(start, true, true, engine.config.parkThresholdDb,
                engine.config.voiceStealPolicy, {}, &candidate, 1);
            engine.voices.PublishPressureChoice(candidate.renderHandle,
                choice.kind == Manager::DecisionKind::YieldRender,
                Manager::PressureOrder(candidate, engine.config.voiceStealPolicy));
        }
    }
    engine.voiceManager.FinishCollection();
    return true;
}

bool ReserveTimelineRender(harken::Engine& engine, VnVoiceHandle source,
                           std::uint32_t ledgerSlot, float volumeDb, bool streamed,
                           bool canVirtualize, bool canWaitForFade, bool scheduledQueueItem) {
    using Manager = harken::VoiceManager;
    const auto slot = static_cast<std::uint32_t>(source);
    auto& facts = engine.voicePlayFacts[slot];
    facts.timelineSource = true;
    facts.renderHandle = source;
    facts.isStream = streamed;
    facts.canVirtualize = canVirtualize;
    if (engine.voices.DynamicStatus(source) != harken::VoicePool::DynamicState::Off) {
        facts.belowThreshold = volumeDb < engine.config.parkThresholdDb;
        return engine.voices.GrantPreparedRender(source, {0, true});
    }
    const bool parking = engine.config.audibilityParkEnabled != 0;
    const auto threshold = engine.config.parkThresholdDb;
    Manager::RenderRequest request;
    request.kind = Manager::RequestKind::PlayableStart;
    // A limit replacement starts on the same frame as the old fade.
    // A terminal handoff cannot provide that overlap.
    request.canWaitForFade = canWaitForFade && !engine.voices.Limits().Enabled();
    request.priority = Manager::kPlayablePriority;
    request.ledgerSlot = ledgerSlot;
    request.audibilityDb = volumeDb;
    // Music and synchronized PCM already have their own virtual clock and
    // can share a render seat. Preserve that contract in opted-in sessions.
    const bool legacy = canVirtualize && !facts.AllowsElapsedPark();
    request.residency = legacy ? Manager::Residency::ApproximateParkingAllowed
                               : Manager::Residency::RenderRequired;
    Manager::FreeRender free;
    free.available = HasUnclaimedRender(engine);
    const bool needsVirtual = ((legacy || facts.AllowsElapsedPark()) && volumeDb < threshold) ||
        (!free.available && engine.config.voiceStealPolicy);
    const bool available = parking && needsVirtual && engine.voiceManager.HasVirtualBudget([&] {
        return engine.ledger.DetachedParkedCount() + engine.voices.ReservedVirtualCount(source);
    });
    const bool quiet = legacy && available && volumeDb < threshold;
    // A fixed Queue successor can share its predecessor's last block.
    // Protect unrelated incumbents until the sample-exact exit proof is
    // available. If it never arrives, surface insufficient render capacity.
    const bool deferSeat = scheduledQueueItem && engine.voices.Limits().Enabled();
    const bool compete = !quiet && !free.available && engine.config.voiceStealPolicy && !deferSeat;
    if (compete && !GatherStealCandidates(engine)) return false;
    const auto candidates = compete ? engine.voiceManager.Candidates()
                                    : std::span<const Manager::LiveCandidate>{};
    const auto decision = engine.voiceManager.Decide(request, parking, available, threshold,
        engine.config.voiceStealPolicy, free, candidates.data(), static_cast<std::uint32_t>(candidates.size()));
    if (decision.kind == Manager::DecisionKind::Refuse) {
        // A rule may reject this leaf or a sibling before either needs DSP.
        // Keep the preparation private until the coordinator knows the winners.
        return engine.voices.Limits().Enabled() &&
            engine.voices.GrantPreparedRender(source, {0, false, false, true, compete && parking});
    }
    const harken::VoiceRenderGrant grant{decision.victimRenderHandle,
        decision.kind == Manager::DecisionKind::DirectVirtual,
        decision.kind == Manager::DecisionKind::ReplaceRender};
    if (!engine.voices.GrantPreparedRender(source, grant)) return false;
    const bool elapsed = facts.AllowsElapsedPark() && !grant.incumbent && available && volumeDb < threshold &&
        engine.voices.ParkElapsed(source, true);
    if (elapsed || grant.startVirtual || decision.kind == Manager::DecisionKind::YieldRender)
        engine.voiceManager.ChargeVirtualBudget();
    if (grant.incumbent) engine.voiceManager.ProtectCandidate(grant.incumbent);
    facts.belowThreshold = elapsed || grant.startVirtual;
    return true;
}

bool DecideRenderAdmission(
    harken::Engine& engine,
    const harken::VoiceManager::RenderRequest& request,
    bool virtualCapacityAvailable,
    harken::VoiceManager::Decision* outDecision) {
    if (outDecision == nullptr) {
        return false;
    }
    harken::VoiceManager::FreeRender freeRender;
    (void)FindUnclaimedFreeRender(engine, &freeRender);
    const bool compete = !freeRender.available && engine.config.voiceStealPolicy;
    if (compete && !GatherStealCandidates(engine)) {
        *outDecision = {};
        return false;
    }
    const auto candidates = compete ? engine.voiceManager.Candidates()
        : std::span<const harken::VoiceManager::LiveCandidate>{};
    if (request.kind == harken::VoiceManager::RequestKind::ParkedReturn)
        virtualCapacityAvailable = true;
    else if (request.residency == harken::VoiceManager::Residency::RenderRequired)
        virtualCapacityAvailable = engine.HasVirtualCapacity();
    *outDecision = engine.voiceManager.Decide(
        request, engine.config.audibilityParkEnabled != 0,
        virtualCapacityAvailable, engine.config.parkThresholdDb,
        engine.config.voiceStealPolicy, freeRender, candidates.data(),
        static_cast<std::uint32_t>(candidates.size()));
    if (outDecision->TransfersSeat()) {
        if (!FindUnclaimedSource(engine, &freeRender)) return false;
        outDecision->renderSlot = freeRender.slot;
        outDecision->renderGeneration = freeRender.generation;
    }
    if (outDecision->victimRenderHandle) engine.voiceManager.ProtectCandidate(outDecision->victimRenderHandle);
    return true;
}

// Sets (or appends) a parked voice's captured API-direct value for a target so
// the return re-applies the setter's effect. Logic thread only.
void SetParkedApiDirect(harken::ParkRecord& rec, std::uint32_t targetId,
                        float value) {
    for (harken::ParamSystem::ApiDirectState& a : rec.apiDirect) {
        if (a.targetId == targetId) {
            a.value = value;
            return;
        }
    }
    harken::ParamSystem::ApiDirectState added;
    added.targetId = targetId;
    added.value = value;
    rec.apiDirect.push_back(added);
}

bool CompletionMutationBindingBlocks(
    const harken::Engine& engine,
    const harken::CompletionMutationBinding& binding) {
    harken::CompletionOwnerRef authority{};
    const harken::CompletionOwnerRef* authorityPtr = nullptr;
    if (!harken::IsCanonicalUnboundCompletionMutation(binding) &&
        engine.timelineOccurrences.CaptureCompletionOwner(
            binding.occurrence, &authority)) {
        authorityPtr = &authority;
    }
    return harken::EvaluateCompletionMutationBinding(binding, authorityPtr) !=
           harken::CompletionMutationGuardResult::Allowed;
}

bool BindingReplaceTouchesGuardedVoice(harken::Engine& engine,
                                       harken::BindingId id) {
    bool blocked = false;
    engine.params.ForEachInstanceOf(id, [&](VnVoiceHandle render) {
        if (blocked || !engine.ledger.OwnerForRender(render).live) {
            return;
        }
        harken::CompletionMutationBinding binding{};
        blocked =
            !engine.ledger.CaptureCompletionMutationForRender(render,
                                                               &binding) ||
            CompletionMutationBindingBlocks(engine, binding);
    });
    for (const auto& rec : engine.parkRecords) {
        if (blocked) break;
        const auto slot = engine.parkRecords.IndexOf(rec);
        if (!rec.active) {
            continue;
        }
        bool references = false;
        for (const harken::ParamSystem::InstanceState& instance :
             rec.bindingInstances) {
            references = references || instance.definitionId == id;
        }
        if (!references) {
            continue;
        }
        harken::CompletionMutationBinding binding{};
        blocked =
            !engine.ledger.CaptureCompletionMutationForSlot(slot, &binding) ||
            CompletionMutationBindingBlocks(engine, binding);
    }
    for (const auto& rec : engine.pendingStarts) {
        if (blocked) break;
        const auto slot = engine.pendingStarts.IndexOf(rec);
        if (!rec.active) {
            continue;
        }
        bool references = false;
        for (std::uint32_t i = 0; i < rec.pinnedBindingCount; ++i) {
            references = references || rec.pinnedBindings[i].bindingId == id;
        }
        if (!references) {
            continue;
        }
        harken::CompletionMutationBinding binding{};
        blocked =
            !engine.ledger.CaptureCompletionMutationForSlot(slot, &binding) ||
            CompletionMutationBindingBlocks(engine, binding);
    }
    return blocked;
}

bool BindingDetachTouchesGuardedVoice(harken::Engine& engine,
                                      harken::BindingId id,
                                      VnObjectId objectId) {
    bool blocked = false;
    engine.params.ForEachInstance(
        [&](const harken::ParamSystem::InstanceCaptureRow& row) {
            if (blocked || row.definitionId != id || row.viaApply ||
                row.attachmentObjectId != objectId || row.neutralized) {
                return;
            }
            if (!engine.ledger.OwnerForRender(row.handle).live) {
                return;
            }
            harken::CompletionMutationBinding binding{};
            blocked = !engine.ledger.CaptureCompletionMutationForRender(
                          row.handle, &binding) ||
                      CompletionMutationBindingBlocks(engine, binding);
        });
    for (const auto& rec : engine.parkRecords) {
        if (blocked) break;
        const auto slot = engine.parkRecords.IndexOf(rec);
        if (!rec.active) {
            continue;
        }
        bool references = false;
        for (const harken::ParamSystem::InstanceState& instance :
             rec.bindingInstances) {
            references = references ||
                         (instance.definitionId == id &&
                          !instance.viaApply &&
                          instance.attachmentObjectId == objectId);
        }
        if (!references) {
            continue;
        }
        harken::CompletionMutationBinding binding{};
        blocked =
            !engine.ledger.CaptureCompletionMutationForSlot(slot, &binding) ||
            CompletionMutationBindingBlocks(engine, binding);
    }
    return blocked;
}

bool CurrentPcmGenerationTouchesGuardedVoice(
    harken::Engine& engine,
    const std::atomic<std::uint32_t>* generation) {
    if (generation == nullptr) {
        return false;
    }
    bool blocked = false;
    engine.ledger.ForEachLive(
        [&](VnVoiceHandle render, std::uint32_t, std::uint64_t, bool) {
            if (blocked) {
                return;
            }
            const std::uint32_t slot = static_cast<std::uint32_t>(render);
            if (slot >= engine.voicePlayFacts.size()) {
                return;
            }
            const harken::VoicePlayFacts& facts = engine.voicePlayFacts[slot];
            if (!facts.valid || facts.renderHandle != render ||
                facts.isStream || facts.view.useCount != generation) {
                return;
            }
            harken::CompletionMutationBinding binding{};
            blocked = !engine.ledger.CaptureCompletionMutationForRender(
                          render, &binding) ||
                      CompletionMutationBindingBlocks(engine, binding);
        });
    for (const auto& rec : engine.pendingStarts) {
        if (blocked) break;
        const auto slot = engine.pendingStarts.IndexOf(rec);
        if (!rec.active || rec.isStream || !rec.heldPcmRef ||
            rec.view.useCount != generation) {
            continue;
        }
        harken::CompletionMutationBinding binding{};
        blocked =
            !engine.ledger.CaptureCompletionMutationForSlot(slot, &binding) ||
            CompletionMutationBindingBlocks(engine, binding);
    }
    for (const auto& rec : engine.parkRecords) {
        if (blocked) break;
        const auto slot = engine.parkRecords.IndexOf(rec);
        if (!rec.active || rec.facts.isStream || !rec.heldPcmRef ||
            rec.facts.view.useCount != generation) {
            continue;
        }
        harken::CompletionMutationBinding binding{};
        blocked =
            !engine.ledger.CaptureCompletionMutationForSlot(slot, &binding) ||
            CompletionMutationBindingBlocks(engine, binding);
    }
    return blocked;
}

bool PackProviderHasConsumer(harken::Engine& engine, VnPackHandle handle) {
    const VnPackHandle consumer = engine.logicPacks.ConsumerOf(handle);
    if (consumer == 0) {
        return false;
    }
    harken::LogRecord log{};
    log.level = VN_LOG_WARN;
    log.code = harken::kLogCodePackProviderInUse;
    log.arg0 = handle;
    log.arg1 = consumer;
    engine.logicLogRing.Push(log);
    return true;
}

bool PackReplacementRemovesMedia(
    const harken::Engine& engine, VnPackHandle handle,
    const std::vector<harken::PackTocEntry>& successor) {
    const auto* original = engine.packs.Entries(handle);
    return original != nullptr && std::any_of(original->begin(), original->end(),
        [&](const harken::PackEntry& entry) {
            return std::none_of(successor.begin(), successor.end(),
                [&](const harken::PackTocEntry& media) {
                    return media.soundId == entry.soundId;
                });
        });
}

bool PackCurrentMediaTouchesGuardedVoice(harken::Engine& engine,
                                         VnPackHandle handle) {
    const std::vector<harken::PackEntry>* entries =
        engine.packs.Entries(handle);
    if (entries == nullptr) {
        return false;
    }
    for (const harken::PackEntry& entry : *entries) {
        if (!entry.registration.Valid() && engine.registry.CookieOf(entry.soundId) != entry.registrationCookie)
            continue;
        const auto current = entry.registration.Valid() ? entry.registration.View() : engine.registry.Lookup(entry.soundId);
        if (current.useCount != nullptr && CurrentPcmGenerationTouchesGuardedVoice(
                                   engine, current.useCount)) {
            return true;
        }
    }
    return false;
}

VnResult GuardCompletionMutation(harken::Engine& engine,
                                 VnVoiceHandle publicHandle) {
    harken::CompletionMutationBinding binding{};
    if (engine.ledger.CaptureCompletionMutation(publicHandle, &binding) &&
        !CompletionMutationBindingBlocks(engine, binding)) {
        return VN_OK;
    }
    engine.commands.NoteBackpressure();
    return VN_BACKPRESSURE;
}

std::size_t FindParkedEffectIndex(const harken::ParkRecord& rec,
                                  std::uint32_t slot) {
    for (std::size_t i = 0; i < rec.effects.size(); ++i) {
        if (rec.effects[i].slot == slot) {
            return i;
        }
    }
    return rec.effects.size();
}

// Attempts to return a parked voice: compiles a Play at its virtual offset,
// re-applies the captured parameter state (base, spatial, emitter, Variable
// bindings, API-direct targets, and the effect chain — type, committed
// params, bypass) to the new render slot, and rebinds the ledger entry (keeping
// the public handle). Subject to normal capacity and steal policy (spec §6),
// command room, and effect-instance availability; returns false to keep the
// voice parked and retry next tick. Only DSP state — resampler history, effect
// delay/filter memory — is not preserved: a return is a fresh start at the
// virtual offset, so re-staged effects begin with clean internal state.
bool ParkedEffectMatches(const harken::ParkRecord& rec, const harken::EffectParamLocator& locator) {
    for (const auto& effect : rec.effects)
        if (effect.slot == locator.slot && effect.type == locator.effectType &&
            locator.paramIndex < harken::EffectParamCount(effect.type)) return true;
    return false;
}

bool CaptureParkedReadCut(harken::Engine& engine, const harken::ParkRecord& rec,
                         VnVoiceHandle publicHandle, NativeReadCutPreparation& cut) {
    bool needed = !rec.bindings.empty();
    for (const auto& inst : rec.bindingInstances) {
        const auto* def = engine.bindings.Find(inst.definitionId);
        needed = needed || (def != nullptr && def->sourceKind == harken::BindingSourceKind::Variable);
    }
    engine.bindings.ForEachVoiceEffectInstanceForHandle(publicHandle, [&](const auto&, const auto& def) {
        needed = needed || (def.sourceKind == harken::BindingSourceKind::Variable &&
            ParkedEffectMatches(rec, harken::UnpackEffectParamLocator(def.targetId)));
    });
    if (!needed) return true;
    const auto emitter = engine.emitters.IsLive(rec.stateEmitter) ? rec.stateEmitter : 0u;
    if (!cut.Capture(emitter)) return false;
    for (const auto& binding : rec.bindings) {
        float input = 0;
        if (cut.reader.Read(binding.variableId, &input) == harken::VariableReadCutValueStatus::Failed) return false;
    }
    for (const auto& inst : rec.bindingInstances)
        if (!cut.ReadBinding(inst.definitionId)) return false;
    bool valid = true;
    engine.bindings.ForEachVoiceEffectInstanceForHandle(publicHandle, [&](const auto&, const auto& def) {
        if (def.sourceKind != harken::BindingSourceKind::Variable ||
            !ParkedEffectMatches(rec, harken::UnpackEffectParamLocator(def.targetId))) return;
        float input = 0;
        valid = valid && cut.reader.Read(def.variableId, &input) != harken::VariableReadCutValueStatus::Failed;
    });
    return valid;
}

std::uint32_t ParkedEffectTargetCount(const harken::Engine& engine,
                                    const harken::ParkRecord& rec, VnVoiceHandle publicHandle) {
    std::array<bool, harken::kMaxFxSlotsPerVoice * harken::kMaxEffectParamCount> targets{};
    engine.bindings.ForEachVoiceEffectInstanceForHandle(publicHandle, [&](const auto&, const auto& def) {
        const auto locator = harken::UnpackEffectParamLocator(def.targetId);
        if (def.sourceKind == harken::BindingSourceKind::Variable && ParkedEffectMatches(rec, locator))
            targets[locator.slot * harken::kMaxEffectParamCount + locator.paramIndex] = true;
    });
    return static_cast<std::uint32_t>(std::count(targets.begin(), targets.end(), true));
}

bool PrimeParkedEffectBindings(harken::Engine& engine, const harken::ParkRecord& rec,
                              VnVoiceHandle publicHandle, VnVoiceHandle render,
                              AdmittedCommandWriter& writer, const harken::VariableReadCutReader* reader) {
    constexpr auto kCapacity = harken::kMaxFxSlotsPerVoice * harken::kMaxEffectParamCount;
    std::array<double, kCapacity> contributions{};
    std::array<float, kCapacity> resolved{};
    std::array<bool, kCapacity> active{};
    bool valid = true;
    engine.bindings.ForEachVoiceEffectInstanceForHandle(publicHandle, [&](const auto&, const auto& def) {
        const auto locator = harken::UnpackEffectParamLocator(def.targetId);
        if (!valid || def.sourceKind != harken::BindingSourceKind::Variable || !ParkedEffectMatches(rec, locator)) return;
        const auto* meta = harken::FindEffectParamMeta(locator.effectType, locator.paramIndex);
        if (meta == nullptr) return;
        const auto index = locator.slot * harken::kMaxEffectParamCount + locator.paramIndex;
        if (!active[index]) {
            active[index] = true;
            contributions[index] = meta->neutral;
        }
        float input = 0;
        bool hasInput = false;
        if (reader != nullptr) {
            const auto status = reader->Read(def.variableId, &input);
            if (status == harken::VariableReadCutValueStatus::Failed) { valid = false; return; }
            hasInput = status == harken::VariableReadCutValueStatus::Value;
        } else {
            hasInput = engine.params.ScopedVariableValue(&engine.emitters, engine.params.EmitterHandleOf(render),
                def.variableId, &input);
        }
        if (hasInput) {
            const auto contribution = def.Evaluate(input);
            if (meta->combine == harken::EffectParamCombine::Multiply) contributions[index] = static_cast<float>(contributions[index]) * contribution;
            else contributions[index] = harken::AddFiniteContributions(contributions[index], contribution);
        }
    });
    if (!valid) return false;
    for (const auto& effect : rec.effects) {
        const auto count = harken::EffectParamCount(effect.type);
        for (std::uint32_t param = 0; param < count; ++param) {
            const auto index = effect.slot * harken::kMaxEffectParamCount + param;
            if (active[index] && !engine.effectParamTargets.PrimeContribution(
                    harken::EffectParamTargetStore::Scope::Voice, render, effect.slot, param,
                    effect.type, contributions[index], &resolved[index])) return false;
        }
    }
    for (const auto& effect : rec.effects) {
        std::array<float, harken::kMaxEffectParamCount> fullParams{};
        const auto count = harken::EffectParamCount(effect.type);
        for (std::uint32_t param = 0; param < count; ++param)
            fullParams[param] = engine.effectParamTargets.LastCommitted(
                harken::EffectParamTargetStore::Scope::Voice, render, effect.slot, param);
        for (std::uint32_t param = 0; param < count; ++param) {
            const auto index = effect.slot * harken::kMaxEffectParamCount + param;
            if (!active[index]) continue;
            harken::CommandRecord command{};
            if (!MakeEffectParamCommand(engine, harken::EffectParamTargetStore::Scope::Voice,
                    render, effect.slot, param, resolved[index], effect.type, &command,
                    fullParams.data(), count) || !writer.Push(command)) return false;
        }
    }
    return true;
}

std::uint32_t ParkReturnCommandDemand(harken::Engine& engine,
                                      const harken::ParkRecord& rec, VnVoiceHandle publicHandle) {
    std::uint32_t needed = 2; // play plus spatialization mix
    needed += SpatialStartCommandDemand(rec.spatial.spatialized,
                                         rec.spatial.attenuationId != VnObjectId{});
    needed += static_cast<std::uint32_t>(rec.apiDirect.size());
    std::uint32_t mask = 0;
    for (const harken::ParamSystem::BindingState& binding : rec.bindings) {
        if (binding.targetId < harken::kBuiltinTargetCount) {
            mask |= (1u << binding.targetId);
        }
    }
    for (const harken::ParamSystem::InstanceState& instance :
         rec.bindingInstances) {
        const harken::BindingTable::Definition* def =
            engine.bindings.Find(instance.definitionId);
        if (def != nullptr && def->scopeKind == harken::kTargetScopeVoice &&
            def->targetId < harken::kBuiltinTargetCount) {
            mask |= (1u << def->targetId);
        }
    }
    while (mask != 0) {
        mask &= mask - 1u;
        ++needed;
    }
    needed += static_cast<std::uint32_t>(rec.effects.size());
    needed += rec.facts.hasTonePreset ? 4u : 0u;
    needed += ParkedEffectTargetCount(engine, rec, publicHandle);
    for (std::uint32_t slot = 0;
         slot < engine.config.fxSlotsPerVoice &&
         slot < rec.effectBypass.size();
         ++slot) {
        needed += rec.effectBypass[slot] ? 1u : 0u;
    }
    return needed;
}

bool TryReturnParked(harken::Engine& engine, std::uint32_t ledgerSlot,
                     VnVoiceHandle publicHandle, bool* bankBlocked) {
    if (bankBlocked != nullptr) {
        *bankBlocked = false;
    }
    harken::ParkRecord& rec = engine.parkRecords[ledgerSlot];
    SampleParkedSource(engine, rec);
    if (engine.variables.AdmissionClosed()) {
        if (bankBlocked != nullptr) {
            *bankBlocked = true;
        }
        return false;
    }
    const bool streamReturn = rec.facts.isStream;
    if (streamReturn &&
        rec.state != harken::ParkRecord::State::StreamResumeReady) {
        return false;
    }
    if (!harken::PrepareVoiceBindings(engine, rec.preparedBindings,
            rec.bindings.size() + rec.bindingInstances.size())) return false;
    const auto recyclePreparedEffects = [&]() {
        CancelPreparedParkReturn(engine, rec);
    };
    const auto prepareEffects = [&](VnVoiceHandle renderHandle) {
        if (rec.returnEffectsPrepared &&
            rec.returnPreparedRenderHandle == renderHandle) {
            return PrepareFutureVoiceSends(engine, renderHandle, rec.voiceSends, rec.preparedSends) == VN_OK;
        }
        if (rec.returnEffectsPrepared) {
            recyclePreparedEffects();
        }
        engine.effectBank.DrainRetire();
        for (const harken::CapturedEffect& cap : rec.effects) {
            const harken::EffectInstanceRef ref =
                engine.effectBank.Acquire(cap.type, cap.identity);
            if (ref.type == harken::kEffectTypeNone) {
                recyclePreparedEffects();
                return false;
            }
            const std::uint32_t index = rec.returnEffectCount++;
            rec.returnEffectRefs[index] = ref;
            if (!engine.effectParamTargets.PrepareInstalledEffectSeed(
                    harken::EffectParamTargetStore::Scope::Voice,
                    static_cast<std::uint64_t>(renderHandle), cap.slot,
                    cap.type, cap.params.data(),
                    harken::EffectParamCount(cap.type),
                    &rec.returnSeedTokens[index])) {
                recyclePreparedEffects();
                return false;
            }
        }
        rec.returnPreparedRenderHandle = renderHandle;
        rec.returnEffectsPrepared = true;
        if (PrepareFutureVoiceSends(engine, renderHandle, rec.voiceSends, rec.preparedSends) != VN_OK) {
            recyclePreparedEffects();
            return false;
        }
        return true;
    };
    harken::VoiceManager::FreeRender target;
    VnVoiceHandle claimedVictim = 0;
    const bool hasClaim = !streamReturn &&
        engine.voiceManager.ClaimFor(publicHandle, &claimedVictim);
    if (streamReturn) {
        if (!FindUnclaimedFreeRender(engine, &target) ||
            engine.streams.FreeSlotCount() <=
                engine.pendingStreamReservations) {
            return false;
        }
    } else if (hasClaim) {
        if (!FindRenderForClaimant(engine, publicHandle, &target)) {
            return false;
        }
    } else {
        harken::VoiceManager::RenderRequest request;
        request.kind = harken::VoiceManager::RequestKind::ParkedReturn;
        request.publicHandle = publicHandle;
        request.ledgerSlot = ledgerSlot;
        request.priority = rec.facts.priority;
        request.audibilityDb = ParkedMetricDb(engine, rec);
        request.residency =
            harken::VoiceManager::Residency::ApproximateParkingAllowed;
        harken::VoiceManager::Decision decision;
        if (!DecideRenderAdmission(engine, request,
                                   /*virtualCapacityAvailable=*/false,
                                   &decision) ||
            decision.kind == harken::VoiceManager::DecisionKind::Refuse) {
            return false;
        }
        if (decision.kind == harken::VoiceManager::DecisionKind::UseFreeRender ||
            decision.TransfersSeat()) {
            target.incumbent = decision.victimRenderHandle;
            target.terminal = decision.kind == harken::VoiceManager::DecisionKind::ReplaceRender;
            target.available = true;
            target.slot = decision.renderSlot;
            target.generation = decision.renderGeneration;
        } else {
        // Return is subject to capacity and steal policy (spec §6). Refuse
        // policy: stay parked (the caller counts the refusal).
        // A steal this return already issued may still be resolving: while the
        // victim occupies its slot, wait rather than steal a second voice. If
        // the victim freed but the slot was taken by another voice, the steal is
        // spent — clear it and issue a fresh one this tick.
        // Preflight both the victim stop and the claimant's complete future
        // return batch before publishing the claim.
        const VnVoiceHandle victim = decision.victimRenderHandle;
        if (PreflightStreamVictimCompletion(engine, victim) ==
            StreamVictimCompletionGuard::CompletionGuarded) {
            return false;
        }
        if (!AdmitCommandBatch(
                engine, ParkReturnCommandDemand(engine, rec, publicHandle) + 1u)) {
            return false;
        }
        // Same victim selection a fresh raw-Voice start uses, with this
        // voice's own priority. No eligible victim (all higher priority): stay parked.
        const std::uint32_t futureGeneration =
            harken::VoiceManager::SuccessorGeneration(victim);
        const VnVoiceHandle futureRender =
            (static_cast<VnVoiceHandle>(futureGeneration) << 32u) |
            static_cast<std::uint32_t>(victim);
        if (!prepareEffects(futureRender)) {
            return false;
        }
        if (!engine.voices.PrepareSlotWorkingSet(static_cast<std::uint32_t>(victim),
                rec.facts.view.channelCount, rec.facts.resampleProfile)) {
            recyclePreparedEffects();
            return false;
        }
        const StreamVictimWaitResult waitResult =
            TryWaitStreamVictim(engine, victim, publicHandle);
        if (waitResult == StreamVictimWaitResult::Refused) {
            recyclePreparedEffects();
            return false;
        }
        if (waitResult == StreamVictimWaitResult::NotApplicable) {
            if (!engine.voiceManager.PublishClaim(victim, publicHandle)) {
                recyclePreparedEffects();
                return false;
            }
            engine.ledger.MarkStolen(victim);
            ++engine.voiceStolenCount;
            harken::CommandRecord stop{};
            stop.opcode = harken::kOpcodeStop;
            stop.payload.stop.handle = victim;
            stop.payload.stop.fadeFrames = engine.config.blockFrames;
            (void)engine.commands.TryPush(stop);
        }
        // The slot frees once the audio thread applies the declick; the return
        // completes on a later tick through the free-slot path below. Deferred-
        // start machinery does not apply — the parked record itself is the
        // pending state.
        return false;
        }
    }
    const auto needed = ParkReturnCommandDemand(engine, rec, publicHandle);
    if (!AtomicBatchFitsCapacities(engine, needed) ||
        !AdmitCommandBatch(engine, needed)) {
        return false;
    }
    harken::StreamManager::StreamFacts resumeStreamFacts;
    std::uint32_t resumeStreamSlot = 0;
    if (streamReturn &&
        (!engine.streams.FactsForFileIndex(
             rec.facts.streamFileIndex, &resumeStreamFacts) ||
         engine.streams.FreeSlotCount() <=
             engine.pendingStreamReservations ||
         !engine.streams.PeekPreparedFreeSlot(resumeStreamFacts.channelCount, &resumeStreamSlot))) {
        return false;
    }
    const VnVoiceHandle expectedRender =
        (static_cast<VnVoiceHandle>(target.generation) << 32u) |
        target.slot;
    if (!prepareEffects(expectedRender)) {
        return false;
    }
    NativeReadCutPreparation variableCut{&engine};
    if (!CaptureParkedReadCut(engine, rec, publicHandle, variableCut) || !variableCut.PrepareSources()) {
        if (bankBlocked != nullptr) *bankBlocked = true;
        return false;
    }
    VnVoiceHandle newRender = 0;
    struct ParkReturnPreparationGuard {
        harken::Engine& engine;
        harken::ParkRecord& rec;
        VnVoiceHandle& render;
        std::uint32_t reservedTargets;
        bool transferredTargets = false;
        bool armed = true;
        ~ParkReturnPreparationGuard() {
            if (!armed || render == 0) return;
            engine.params.ReleaseVoice(render);
            if (transferredTargets && reservedTargets != 0) {
                const bool restored = engine.propertyPublisher.TryGrowWorstCase(reservedTargets, &engine.logicLogRing);
                assert(restored);
                (void)restored;
            }
            engine.spatial.NoteVoiceEnded(render);
            engine.effectParamTargets.ClearObject(harken::EffectParamTargetStore::Scope::Voice,
                render, static_cast<std::uint32_t>(render >> 32));
            CancelPreparedParkReturn(engine, rec);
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
    } preparationGuard{engine, rec, newRender, rec.instanceReservedTargets};
    const std::uint32_t activeLoopCount =
        rec.facts.loopCount > 1u ? rec.loopsRemaining
                                 : rec.facts.loopCount;
    VnResult r = VN_OK;
    if (streamReturn) {
        const std::uint64_t prebufferFrames64 =
            (static_cast<std::uint64_t>(engine.config.prebufferMs) *
                 resumeStreamFacts.sampleRate +
             999) /
            1000;
        const std::uint32_t prebufferFrames =
            static_cast<std::uint32_t>(std::min<std::uint64_t>(
                prebufferFrames64,
                engine.streams.RingFrames()));
        r = engine.voices.PlayStream(
            engine.streams.RingOf(resumeStreamSlot),
            resumeStreamFacts.channelCount,
            resumeStreamFacts.sampleRate, prebufferFrames,
            static_cast<float>(rec.facts.baseVolumeDb),
            rec.streamParkToken.IsValid()
                ? rec.resolvedPitchRatio
                : rec.facts.basePitchRatio,
            rec.facts.busIndex,
            rec.spatial.spatialized, rec.spatial.posX,
            rec.spatial.posY, rec.spatial.posZ,
            harken::ResolvePanGains(engine.config.mixChannelLayout,
                                   0.0f),
            rec.streamResumeFrame,
            resumeStreamFacts.frameCount,
            rec.facts.loopStartFrame, rec.facts.loopEndFrame,
            activeLoopCount, rec.facts.resampleProfile, &newRender,
            rec.facts.busGeneration,
            target.slot, target.generation,
            rec.streamParkToken.IsValid()
                ? &rec.streamParkToken
                : nullptr, rec.facts.outputBusVolumeDb, true, 1.0f, {}, true, true,
            {target.incumbent, false, target.terminal});
    } else {
        r = engine.voices.Play(
            rec.facts.view, static_cast<float>(rec.facts.baseVolumeDb),
            rec.facts.basePitchRatio, rec.facts.busIndex,
            rec.spatial.spatialized, rec.spatial.posX,
            rec.spatial.posY, rec.spatial.posZ,
            harken::ResolvePanGains(engine.config.mixChannelLayout,
                                   0.0f),
            rec.facts.loopStartFrame, rec.facts.loopEndFrame,
            activeLoopCount, rec.facts.resampleProfile, &newRender,
            rec.facts.busGeneration,
            target.slot, target.generation, true, rec.facts.outputBusVolumeDb,
            1.0f, true, true, {}, {target.incumbent, false, target.terminal});
    }
    if (r != VN_OK) {
        recyclePreparedEffects();
        engine.voiceManager.ReleaseClaim(publicHandle);
        return false;
    }
    if (streamReturn) {
        std::uint64_t streamRingToken = 0;
        const VnResult activated = engine.streams.ActivateSlot(
            resumeStreamSlot, rec.facts.streamFileIndex,
            rec.streamResumeFrame,
            rec.facts.loopStartFrame, rec.facts.loopEndFrame,
            activeLoopCount, &streamRingToken);
        if (activated != VN_OK ||
            !engine.voices.BindStreamRingToken(
                newRender, engine.streams.RingOf(resumeStreamSlot),
                streamRingToken)) {
            return false;
        }
    }
    (void)engine.voices.BindMonitorControl(newRender, engine.ledger.ArmMonitorControl(ledgerSlot, newRender));
    AdmittedCommandWriter commands(engine, needed,
                                   harken::PlayLedBatchKind::ParkReturn);
    harken::CommandRecord play{};
    play.opcode = harken::kOpcodePlay;
    play.payload.play.handle = newRender;
    play.payload.play.sourceIdentity = publicHandle;
    play.payload.play.sourceStartFrame =
        streamReturn ? 0
                     : static_cast<std::uint64_t>(rec.virtualCursor);
    (void)commands.Push(play);

    const VnEmitterHandle em = engine.emitters.IsLive(rec.stateEmitter)
                                   ? rec.stateEmitter : 0u;
    const VnEmitterHandle spatialEmitter = engine.emitters.Context(em).spatialEmitter;
    engine.params.OnVoiceStarted(newRender,
                                 static_cast<float>(rec.facts.baseVolumeDb),
                                 rec.facts.basePitchRatio, em);
    engine.voicePlayFacts[static_cast<std::uint32_t>(newRender)].outputBusVolumeDb =
        rec.facts.outputBusVolumeDb;
    // OnVoiceStarted reset the tone bases to defaults; a returning recipe
    // voice re-installs its authored preset into this same admitted batch
    // (the "+4 tone" reservation above), exactly as a fresh start does.
    if (rec.facts.hasTonePreset) {
        ApplyTonePresetAndPrime(engine, newRender, rec.facts.tonePreset,
                                commands);
    }
    engine.spatial.OnVoiceStarted(newRender, rec.spatial.spatialized,
                                  rec.spatial.posX, rec.spatial.posY,
                                  rec.spatial.posZ, spatialEmitter);
    engine.spatial.RestoreVoiceSource(newRender, {
        rec.spatial.posX, rec.spatial.posY, rec.spatial.posZ,
        rec.spatial.fwdX, rec.spatial.fwdY, rec.spatial.fwdZ,
        rec.spatial.emitterDistanceScale});
    engine.spatial.SetVoiceDistanceScale(newRender,
                                         rec.spatial.distanceScale);
    engine.spatial.SetVoiceSpatializationMix(
        newRender, rec.spatial.spatializationMix);
    harken::CommandRecord mixCommand{};
    mixCommand.opcode = harken::kOpcodeSetVoiceSpatialScalar;
    mixCommand.payload.setVoiceSpatialScalar.handle = newRender;
    mixCommand.payload.setVoiceSpatialScalar.value =
        rec.spatial.spatializationMix;
    mixCommand.payload.setVoiceSpatialScalar.kind =
        harken::kSpatialScalarKindSpatializationMix;
    (void)commands.Push(mixCommand);
    if (rec.spatial.attenuationId != VnObjectId{}) {
        if (engine.spatial.BindVoice(newRender, rec.spatial.attenuationId,
                                      rec.spatial.attenuationGeneration) != VN_OK) return false;
    }
    // Re-apply the captured orientation for a detached spatialized voice.
    // OnVoiceStarted seeded the mirror with the default forward, so without this
    // a returning cone voice would render a wrong cone attenuation. An attached
    // voice instead takes its orientation from the emitter fan-out each tick, so
    // only the detached case needs the explicit re-apply.
    if (rec.spatial.spatialized && spatialEmitter == 0) {
        VnVec3 forward;
        forward.x = rec.spatial.fwdX;
        forward.y = rec.spatial.fwdY;
        forward.z = rec.spatial.fwdZ;
        (void)engine.spatial.SetVoiceOrientation(newRender, forward);
    }
    // Re-register raw Variable bindings (curve copies — the M1
    // engine-internal wiring), and re-apply binding instances BY IDENTITY
    // against the current definition revisions (section 5.6): a Replace
    // that landed while the voice was parked is what the returned voice
    // evaluates. Their resolved values are primed into this same batch
    // below, so the first rendered block already carries them.
    std::size_t bindingIndex = 0;
    for (const harken::ParamSystem::BindingState& b : rec.bindings) {
        if (!engine.params.BindVoiceTarget(b.variableId, newRender, b.targetId, b.curve,
                &rec.preparedBindings[bindingIndex++], true)) {
            NoteOnsetBindFailure(engine);
            return false;
        }
    }
    // The park hold releases here and the re-binds grow back into that
    // room (single-threaded swap), so re-application by identity cannot
    // fail the capacity gate; a refusal that still fires is booked
    // loudly, never dropped in silence.
    if (rec.instanceReservedTargets > 0) {
        engine.propertyPublisher.ShrinkWorstCase(rec.instanceReservedTargets);
        preparationGuard.transferredTargets = true;
    }
    for (const harken::ParamSystem::InstanceState& inst :
         rec.bindingInstances) {
        auto& preparation = rec.preparedBindings[bindingIndex++];
        const harken::BindingTable::Definition* def =
            engine.bindings.Find(inst.definitionId);
        if (def == nullptr || def->scopeKind != harken::kTargetScopeVoice) {
            continue;
        }
        if (engine.params.BindVoiceInstance(engine.bindings.ViewOf(*def),
                                            newRender,
                                            inst.attachmentObjectId,
                                            inst.viaApply, &preparation, true) !=
            harken::ParamSystem::InstanceBindResult::Ok) {
            NoteOnsetBindFailure(engine);
            return false;
        }
    }
    // Re-apply every API-direct target through the shared command translation so
    // SetApiDirect and its audio-thread command remain one atomic logic action.
    for (const harken::ParamSystem::ApiDirectState& a : rec.apiDirect) {
        harken::ParamCommit commit;
        commit.handle = newRender;
        commit.targetId = a.targetId;
        commit.resolved =
            engine.params.SetApiDirect(newRender, a.targetId, a.value);
        commit.pan2d = engine.params.ReduceWithSlot(
            newRender, harken::kTargetVoicePan, harken::kSlotAttenuation, 0.0f);
        commit.rampMs = 0;
        harken::CommandRecord command;
        if (MakeParamCommand(engine, commit, &command)) {
            (void)commands.Push(command);
        }
    }
    // First-block correctness for the return (section 5.6): evaluate the
    // re-applied bindings, instances and spatial state now and push their resolved
    // values into this admitted batch — the returned voice's first block
    // renders with current binding state (a replaced curve included),
    // not with a one-tick hole. Values equal to the published base
    // need no command. An illegal initial volume abandons the unpublished
    // return batch and leaves the voice parked.
    std::uint32_t spatialInitialTargets = 0;
    if (engine.spatial.EvaluateVoice(newRender, engine.params, engine.emitters,
                                     &spatialInitialTargets) != VN_OK) return false;
    if (!PushPrimedInitialValuesWith(engine, newRender, commands, variableCut.Reader(),
                                     false, spatialInitialTargets)) return false;

    const std::uint32_t newSlot = static_cast<std::uint32_t>(newRender);
    if (newSlot < engine.voiceOriginPlayable.size()) {
        engine.voiceOriginPlayable[newSlot] = rec.facts.originPlayable;
    }
    if (newSlot < engine.effectSlotTypes.size()) {
        engine.effectSlotTypes[newSlot].fill(harken::kEffectTypeNone);
        engine.voiceEffectInstanceRefs[newSlot].fill(
            harken::EffectInstanceRef{});
    }
    if (newSlot < engine.effectSlotConfig.size()) {
        engine.effectSlotConfig[newSlot].fill(
            harken::Engine::VoiceEffectSlotConfig{});
    }
    // Release any prior voice's send mirror on the fresh render slot before the
    // captured sends repopulate it below.
    ResetVoiceSendMirror(engine, newSlot);
    // Re-apply per-slot bypass BEFORE installing effects. On the fresh render
    // slot each bypassed slot is still empty, so the bypass command settles its
    // mix directly to the target (no ramp); the effect install that follows
    // keeps that settled mix, so a returning bypassed effect is dry from the
    // first block — matching the live "bypass while empty, then install" path.
    // Installing first would arm a one-block wet->dry ramp and leak a wet block.
    for (std::uint32_t s = 0;
         s < engine.config.fxSlotsPerVoice && s < rec.effectBypass.size(); ++s) {
        if (!rec.effectBypass[s]) {
            continue;
        }
        harken::CommandRecord byp{};
        byp.opcode = harken::kOpcodeSetVoiceEffectBypass;
        byp.payload.setVoiceEffectBypass.handle = newRender;
        byp.payload.setVoiceEffectBypass.slot = s;
        byp.payload.setVoiceEffectBypass.bypass = 1u;
        (void)commands.Push(byp);
        if (newSlot < engine.effectSlotConfig.size()) {
            engine.effectSlotConfig[newSlot][s].bypass = true;
        }
    }
    // Then re-stage the captured effect chain using the pre-acquired instances:
    // reset each (clean DSP state — the spec's "fresh start at the virtual
    // offset"), apply the committed parameters, install it, mirror the config.
    // Command room (installs + bypasses) was verified above.
    for (std::uint32_t i = 0; i < rec.returnEffectCount; ++i) {
        const harken::CapturedEffect& cap = rec.effects[i];
        const harken::EffectInstanceRef ref = rec.returnEffectRefs[i];
        void* state = engine.effectBank.StateFor(ref.type, ref.poolIndex);
        harken::InsertEffect built = harken::BuildEffect(ref.type, state);
        if (built.reset != nullptr) {
            built.reset(state);
        }
        if (built.setParam != nullptr) {
            const std::uint32_t count = harken::EffectParamCount(cap.type);
            for (std::uint32_t p = 0; p < count; ++p) {
                built.setParam(state, p, cap.params[p]);
            }
        }
        harken::CommandRecord install{};
        install.opcode = harken::kOpcodeSetVoiceEffect;
        install.payload.setVoiceEffect.handle = newRender;
        install.payload.setVoiceEffect.slot = cap.slot;
        install.payload.setVoiceEffect.effectType = cap.type;
        install.payload.setVoiceEffect.poolIndex = ref.poolIndex;
        install.payload.setVoiceEffect.poolGeneration = ref.generation;
        (void)commands.Push(install);
        if (newSlot < engine.effectSlotTypes.size()) {
            engine.effectSlotTypes[newSlot][cap.slot] = cap.type;
            engine.voiceEffectInstanceRefs[newSlot][cap.slot] = ref;
            engine.effectSlotConfig[newSlot][cap.slot].params = cap.params;
        }
        engine.effectParamTargets.CommitPreparedInstalledEffectSeed(
            &rec.returnSeedTokens[i]);
    }
    // Retarget the parked voice's effect-parameter binding apply-instances onto
    // the fresh render slot. The effects above were re-seeded first, so each
    // binding composes on its restored base. These instances kept their pool
    // slots across the park (the held reservation), so this is a pure retarget
    // that never allocates and cannot be refused — the reservation guarantees
    // the restore is all-or-nothing.
    if (!PrimeParkedEffectBindings(engine, rec, publicHandle, newRender, commands, variableCut.Reader())) return false;
    if (InstallFutureVoiceSends(engine, newRender, rec.voiceSends, rec.preparedSends) != VN_OK) return false;
    if (commands.Overflowed() || commands.Prepare() != VN_OK ||
        !variableCut.BindVoice(newRender) || !engine.voices.CommitPreparedVoice(newRender)) return false;
    engine.params.CommitStagedVoiceBindings(newRender);
    rec.preparedBindings.clear();
    variableCut.Commit();
    engine.bindings.ReturnVoiceEffectInstances(rec.parkedRenderHandle, newRender, em);
    if (rec.recipeBindingCount != 0) {
        const bool activated = engine.bindings.ActivateReservedVoiceEffectInstances(publicHandle, newRender, em);
        assert(activated);
        (void)activated;
    }
    engine.voiceManager.ReleaseClaim(publicHandle);
    rec.instanceReservedTargets = 0;
    for (std::uint32_t i = 0; i < rec.returnEffectCount; ++i)
        engine.effectBank.PublishInstalled(rec.returnEffectRefs[i]);
    rec.returnEffectCount = 0;
    rec.returnPreparedRenderHandle = 0;
    rec.returnEffectsPrepared = false;
    const harken::StreamManager::StreamFacts recordedStreamFacts =
        streamReturn ? resumeStreamFacts
                     : harken::StreamManager::StreamFacts{};
    RecordPlayFacts(engine, newRender, rec.facts.originPlayable,
                    rec.facts.leaf,
                    streamReturn, rec.facts.view, recordedStreamFacts,
                    rec.facts.busIndex,
                    rec.facts.loopStartFrame, rec.facts.loopEndFrame,
                    rec.facts.loopCount,
                    static_cast<float>(rec.facts.baseVolumeDb),
                    rec.facts.basePitchRatio, rec.facts.resampleProfile,
                    rec.facts.priority,
                    rec.recipeBindingStorage, rec.recipeBindingCount,
                    rec.facts.hasTonePreset ? &rec.facts.tonePreset
                                            : nullptr,
                    rec.facts.outputBusVolumeDb);

    commands.Publish();
    variableCut.ReleaseCalendar();
    preparationGuard.armed = false;
    engine.ledger.ReturnPark(ledgerSlot, newRender);
    if (rec.heldStreamRef) {
        engine.streams.ReleasePendingRef(rec.facts.streamFileIndex);
        rec.heldStreamRef = false;
    }
    if (rec.streamParkToken.IsValid()) {
        engine.voices.ReleaseParkOwnedToken(rec.streamParkToken);
        rec.streamParkToken = {};
    }
    if (rec.heldPcmRef && rec.facts.view.useCount != nullptr) {
        rec.facts.view.useCount->fetch_sub(1, std::memory_order_release);
    }
    rec.streamResumeFrame = 0;
    rec.active = false;

    VnNotification ev{};
    ev.type = VN_NOTIFY_VOICE_RETURNED;
    ev.voiceHandle = publicHandle;
    engine.logicNotifications.Push(ev);
    ++engine.voiceReturnedCount;
    return true;
}

void LogLogicAllocFailure(harken::Engine& engine,
                          harken::detail::LogicAllocSite site,
                          std::uint64_t object) noexcept {
    harken::LogRecord record{};
    record.level = VN_LOG_ERROR;
    record.code = harken::kLogCodeLogicAllocFailure;
    record.arg0 = static_cast<std::uint64_t>(site);
    record.arg1 = object;
    engine.logicLogRing.Push(record);
}

// Advances one finite PCM timeline without work proportional to the number of
// crossed loop seams. loopsRemaining includes the traversal in progress.
bool AdvanceFiniteParkedTimeline(harken::ParkRecord& rec, double advance) {
    assert(rec.facts.loopCount > 1u);
    assert(rec.loopsRemaining > 0u);
    const std::uint64_t spanFrames =
        rec.facts.loopEndFrame - rec.facts.loopStartFrame;
    assert(spanFrames > 0u);
    const double loopStart =
        static_cast<double>(rec.facts.loopStartFrame);
    const double roundedLoopEnd =
        static_cast<double>(rec.facts.loopEndFrame);
    const double sourceEnd =
        static_cast<double>(rec.facts.sourceFrameCount);
    const double span = static_cast<double>(spanFrames);

    if (rec.loopsRemaining == 1u) {
        if (advance >= sourceEnd - rec.virtualCursor) {
            rec.virtualCursor = sourceEnd;
            return true;
        }
        rec.virtualCursor += advance;
        return false;
    }

    double firstDistance = 0.0;
    if (rec.virtualCursor < loopStart) {
        firstDistance = (loopStart - rec.virtualCursor) + span;
    } else {
        double offset = std::fmod(rec.virtualCursor - loopStart, span);
        if (offset < 0.0) {
            offset += span;
        }
        firstDistance = span - offset;
    }
    if (advance < firstDistance) {
        rec.virtualCursor += advance;
        return false;
    }

    advance -= firstDistance;
    --rec.loopsRemaining;
    rec.virtualCursor = loopStart;

    if (rec.loopsRemaining > 1u) {
        const std::uint32_t wrapCount = rec.loopsRemaining - 1u;
        const double wrapDistance =
            span * static_cast<double>(wrapCount);
        if (advance < wrapDistance) {
            const std::uint32_t completed =
                std::min(static_cast<std::uint32_t>(advance / span),
                         wrapCount - 1u);
            rec.loopsRemaining -= completed;
            rec.virtualCursor =
                loopStart + std::fmod(advance, span);
            if (rec.virtualCursor >= roundedLoopEnd) {
                rec.virtualCursor = loopStart;
            }
            return false;
        }
        advance -= wrapDistance;
        rec.loopsRemaining = 1u;
        rec.virtualCursor = loopStart;
    }

    if (advance >= sourceEnd - rec.virtualCursor) {
        rec.virtualCursor = sourceEnd;
        return true;
    }
    rec.virtualCursor += advance;
    return false;
}

double PendingRequestAudibility(harken::Engine& engine,
                                 harken::PendingStartRecord& rec,
                                 const harken::VariableReadCutReader* reader = nullptr) {
    float voiceDb = 0.0f;
    if (!TryPendingStartVoiceDb(engine, rec, &voiceDb, reader))
        return std::numeric_limits<double>::quiet_NaN();
    double metric = voiceDb;
    const VnEmitterHandle emitter =
        engine.emitters.IsLive(rec.emitterHandle) ? rec.emitterHandle : 0u;
    (void)engine.emitters.Pose(emitter, &rec.source);
    if (rec.spatialized && rec.hasAttenuation && rec.attenuationId != VnObjectId{}) {
        metric = harken::AddFiniteContributions(metric, engine.spatial.AttenuationVolumeDb(
            engine.emitters, rec.attenuationId, rec.source.posX, rec.source.posY, rec.source.posZ,
            rec.hasDistanceScale ? rec.distanceScale : 1.0f,
            rec.attenuationGeneration, rec.source.emitterDistanceScale));
    }
    return metric;
}

// A pending start is the deferred pass's business once its record is live and
// its onset gate has passed — but never while it is a staged install, whose
// publication belongs to its caller's commit alone.
bool PendingStartDueForService(const harken::Engine& engine,
                               const harken::PendingStartRecord& rec) {
    return rec.active && !rec.stagedInstall &&
           rec.dueFrame <= engine.serviceFrameClock;
}

PendingStartOutcome ServicePendingRenderRequest(harken::Engine& engine,
                                               std::uint32_t ledgerSlot) {
    harken::PendingStartRecord& rec = engine.pendingStarts[ledgerSlot];
    if (!PendingStartDueForService(engine, rec)) {
        return PendingStartOutcome::NotDue;
    }
    if (engine.variables.AdmissionClosed()) {
        return PendingStartOutcome::BankBlocked;
    }
    VnVoiceHandle claimedVictim = 0;
    const bool hasClaim =
        engine.voiceManager.ClaimFor(rec.publicHandle, &claimedVictim);
    if (hasClaim && engine.voices.Resolve(claimedVictim) != nullptr) {
        return PendingStartOutcome::Unavailable;
    }
    NativeReadCutPreparation variableCut{&engine};
    if (!variableCut.CapturePending(rec)) return PendingStartOutcome::BankBlocked;
    const auto* initialReader = variableCut.Reader();
    float voiceDb = 0;
    if (!TryPendingStartVoiceDb(engine, rec, &voiceDb, initialReader)) return PendingStartOutcome::BankBlocked;
    if (!VolumeStagesConvertible(voiceDb, rec.outputBusVolumeDb)) return PendingStartOutcome::InvalidInput;
    const std::uint32_t needed = PendingStartCommandDemand(engine, rec);
    if (!AtomicBatchFitsCapacities(engine, needed)) {
        return PendingStartOutcome::BatchTooLarge;
    }
    harken::VoiceManager::RenderRequest request;
    request.kind = harken::VoiceManager::RequestKind::Pending;
    request.publicHandle = rec.publicHandle;
    request.ledgerSlot = ledgerSlot;
    request.priority = rec.priority;
    request.audibilityDb = PendingRequestAudibility(engine, rec, initialReader);
    if (!std::isfinite(request.audibilityDb)) return PendingStartOutcome::BankBlocked;
    request.residency =
        (rec.isStream || engine.config.elapsedVoiceParkEnabled) ? harken::VoiceManager::Residency::RenderRequired
                     : harken::VoiceManager::Residency::
                           ApproximateParkingAllowed;
    const bool virtualAvailable =
        !rec.isStream && engine.HasVirtualCapacity();
    harken::VoiceManager::FreeRender target;
    if (hasClaim) {
        if (!FindRenderForClaimant(engine, rec.publicHandle, &target)) {
            return PendingStartOutcome::Unavailable;
        }
        const harken::VoiceManager::Decision decision =
            engine.voiceManager.Decide(
                request, engine.config.audibilityParkEnabled != 0,
                virtualAvailable, engine.config.parkThresholdDb,
                /*stealPolicy=*/0, target, nullptr, 0);
        if (decision.kind ==
            harken::VoiceManager::DecisionKind::DirectVirtual) {
            const DirectParkPendingResult parked =
                CommitDirectParkPending(engine, ledgerSlot, initialReader);
            return parked == DirectParkPendingResult::Parked
                       ? PendingStartOutcome::Parked
                       : parked == DirectParkPendingResult::CompletionGuarded
                             ? PendingStartOutcome::CompletionGuarded
                             : PendingStartOutcome::DeviceError;
        }
        if (decision.kind !=
            harken::VoiceManager::DecisionKind::UseFreeRender) {
            return PendingStartOutcome::NoRender;
        }
    } else {
        harken::VoiceManager::Decision decision;
        if (!DecideRenderAdmission(
                engine, request, virtualAvailable,
                &decision)) {
            return PendingStartOutcome::NoRender;
        }
        if (decision.kind ==
            harken::VoiceManager::DecisionKind::DirectVirtual) {
            const DirectParkPendingResult parked =
                CommitDirectParkPending(engine, ledgerSlot, initialReader);
            return parked == DirectParkPendingResult::Parked
                       ? PendingStartOutcome::Parked
                       : parked == DirectParkPendingResult::CompletionGuarded
                             ? PendingStartOutcome::CompletionGuarded
                             : PendingStartOutcome::DeviceError;
        }
        if (decision.kind ==
            harken::VoiceManager::DecisionKind::Refuse) {
            return PendingStartOutcome::NoRender;
        }
        if (decision.kind == harken::VoiceManager::DecisionKind::UseFreeRender ||
            decision.TransfersSeat()) {
            target.incumbent = decision.victimRenderHandle;
            target.terminal = decision.kind == harken::VoiceManager::DecisionKind::ReplaceRender;
            target.available = true;
            target.slot = decision.renderSlot;
            target.generation = decision.renderGeneration;
        } else {
            const VnVoiceHandle victim = decision.victimRenderHandle;
            if (PreflightStreamVictimCompletion(engine, victim) ==
                StreamVictimCompletionGuard::CompletionGuarded) {
                return PendingStartOutcome::CompletionGuarded;
            }
            if (!AdmitCommandBatch(engine, needed + 1u)) {
                return PendingStartOutcome::QueueFull;
            }
            const VnVoiceHandle futureRender =
                (static_cast<VnVoiceHandle>(
                     harken::VoiceManager::SuccessorGeneration(victim))
                 << 32u) |
                static_cast<std::uint32_t>(victim);
            if (!PreparePendingEffectSeeds(engine, rec, futureRender)) {
                return PendingStartOutcome::DeviceError;
            }
            if (!engine.voices.PrepareSlotWorkingSet(static_cast<std::uint32_t>(victim),
                    rec.isStream ? rec.streamFacts.channelCount : rec.view.channelCount,
                    rec.resampleProfile)) {
                CancelPendingEffectSeeds(engine, rec);
                return PendingStartOutcome::NoRender;
            }
            const StreamVictimWaitResult waitResult =
                TryWaitStreamVictim(engine, victim,
                                    rec.publicHandle);
            if (waitResult == StreamVictimWaitResult::Refused) {
                return PendingStartOutcome::NoRender;
            }
            if (waitResult ==
                StreamVictimWaitResult::NotApplicable) {
                if (!engine.voiceManager.PublishClaim(
                        victim, rec.publicHandle)) {
                    CancelPendingEffectSeeds(engine, rec);
                    return PendingStartOutcome::NoRender;
                }
                engine.ledger.MarkStolen(victim);
                ++engine.voiceStolenCount;
                harken::CommandRecord stop{};
                stop.opcode = harken::kOpcodeStop;
                stop.payload.stop.handle = victim;
                stop.payload.stop.fadeFrames =
                    engine.config.blockFrames;
                (void)engine.commands.TryPush(stop);
            }
            return PendingStartOutcome::StealArmed;
        }
    }
    if (!AdmitCommandBatch(engine, needed)) {
        return PendingStartOutcome::QueueFull;
    }
    const VnVoiceHandle targetRender =
        (static_cast<VnVoiceHandle>(target.generation) << 32u) |
        target.slot;
    if (!PreparePendingEffectSeeds(engine, rec, targetRender)) {
        return PendingStartOutcome::DeviceError;
    }
    return StartDeferredVoice(engine, ledgerSlot, target, needed, variableCut);
}

// Rebalance installed sources at the resolved per-voice threshold.
// The source row stays installed while the DSP seat changes owners. The
// audio thread advances the source clock, so no stale cursor copy or second
// completion producer is involved in a handoff.
// A seat can have one current source and one proposed successor. Selection
// only publishes intent. Audio retains the incumbent until the successor is
// ready, including the first-render checks for authored limits.
void ScheduleDynamicVoices(harken::Engine& engine) {
    using State = harken::VoicePool::DynamicState;
    auto& pool = engine.voices;
    auto& candidates = engine.dynamicCandidates;
    if (candidates.empty()) return;
    const auto occupied = pool.OccupiedRenderCount();
    auto other = occupied;
    for (const auto& row : candidates)
        if (row.reserved && other) --other;
    const auto successors = engine.voiceManager.ReleasedClaims([&](auto source) { return pool.IsAlive(source); });
    // Re-evaluate accepted music handoffs at the actual resource cut. A
    // dynamic source may outlive the music plan present at its logical start.
    const auto music = OutstandingMusicClaims(engine);
    const auto held = successors + music.voices;
    const auto capacity = pool.RenderCapacity();
    const auto remainder = [](std::uint32_t total, std::uint32_t used) {
        return total > used ? total - used : 0u;
    };
    auto slots = remainder(capacity, other + held);
    auto vacant = remainder(capacity, occupied + held);
    const auto pending = engine.pendingStreamReservations + music.streams;
    auto feeds = remainder(engine.streams.FreeSlotCount(), pending);
    std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
        if (a.eligible != b.eligible) return a.eligible;
        if (a.score != b.score) return a.score > b.score;
        if (a.order != b.order) return a.order < b.order;
        return a.source < b.source;
    });
    // A music plan can be accepted after a loop was already audible.
    // Withdraw only the shortfall, starting with the lowest ranked owners.
    // A retiring ring already covers a claim but cannot serve a new request.
    if (music.voices || music.streams) {
        auto seats = std::min(music.voices, remainder(occupied + held, capacity));
        const auto returning = engine.streams.FreeOrRetiringSlotCount();
        auto rings = std::min(music.streams, remainder(pending, returning));
        for (auto i = candidates.rbegin(); rings && i != candidates.rend(); ++i) {
            if (i->state == State::Virtual || !engine.voicePlayFacts[static_cast<std::uint32_t>(i->source)].isStream ||
                (i->state == State::Queued && pool.NeedsDynamicFeed(i->source))) continue;
            i->eligible = false;
            --rings;
            if (seats && i->reserved) {
                i->reserved = false;
                --seats;
            }
        }
        for (auto i = candidates.rbegin(); seats && i != candidates.rend(); ++i) {
            if (!i->reserved) continue;
            i->eligible = i->reserved = false;
            --seats;
        }
    }
    for (auto& row : candidates) {
        const auto& facts = engine.voicePlayFacts[static_cast<std::uint32_t>(row.source)];
        if (slots && row.eligible) {
            // A seek can invalidate a queued ring before it attaches. An
            // unbacked retry must compete for the same feed as a cold start.
            const bool needsFeed = facts.isStream && pool.NeedsDynamicFeed(row.source);
            if (facts.isStream && row.state == State::Virtual && !needsFeed) continue;
            if (!needsFeed || feeds) {
                if (needsFeed) --feeds;
                row.selected = true;
                --slots;
            }
        }
        // A louder source may still fail its resource or hard-limit proof.
        // Only an inaudible incumbent may give up its seat unconditionally.
        if (row.state != State::Virtual) {
            const bool owner = row.state == State::Live || (row.preparing && row.reserved);
            pool.SetDynamicWanted(row.source, owner ? row.eligible : row.selected);
        }
    }
    const auto block = engine.mixer.BlocksRendered();
    if (engine.dynamicPreparationBlock != block) {
        engine.dynamicPreparationBlock = block;
        engine.dynamicPreparations = 0;
        engine.initialResidentPreparations = 0;
    }
    constexpr std::uint32_t kPreparationBudget = 4;
    auto last = candidates.size();
    for (const auto& row : candidates) {
        if (!row.selected || row.state == State::Live) continue;
        const auto& facts = engine.voicePlayFacts[static_cast<std::uint32_t>(row.source)];
        if (row.state == State::Queued && (!facts.isStream || !pool.NeedsDynamicFeed(row.source))) continue;
        // Only first starts on vacant seats can prepare up to the physical
        // capacity. A source that ran virtually already owns a moving clock,
        // even if it never produced a sample. It keeps the return budget.
        // In automatic mode the selection already accounts for available
        // stream feeds. Deferring a fresh start can consume a whole short clip.
        const bool initialAutoStream = vacant && row.preparing && facts.isStream &&
                                       engine.config.automaticRenderVoices;
        if (vacant && row.preparing && !facts.isStream && facts.view.encoded) {
            if (engine.initialResidentPreparations >= capacity) continue;
            ++engine.initialResidentPreparations;
        } else if (!initialAutoStream && (facts.isStream || facts.view.encoded)) {
            if (engine.dynamicPreparations == kPreparationBudget) continue;
            ++engine.dynamicPreparations;
        }
        if (row.state == State::Queued) {
            if (!pool.PrepareStreamReturn(row.source, engine.streams, pending, row.windowFrames))
                pool.SetDynamicWanted(row.source, false);
            continue;
        }
        VnVoiceHandle incumbent = 0;
        if (!vacant) {
            while (last) {
                const auto& old = candidates[--last];
                if (old.selected || !old.reserved) continue;
                if ((old.state == State::Queued && old.preparing && pool.HasDynamicOffer(old.source)) ||
                    (old.state == State::Live && pool.CanYieldRender(old.source))) {
                    incumbent = old.source;
                    break;
                }
            }
            if (!incumbent) continue;
        }
        if (pool.QueueDynamic(row.source, incumbent, facts.view, engine.streams, pending, row.windowFrames) && !incumbent)
            --vacant;
    }
}

// Rank all fresh sources in this publication together. Existing owners
// are not candidates here, so only vacant seats can be offered at birth.
void CollectInitialDynamicVoice(harken::Engine& engine, VnVoiceHandle source) {
    using State = harken::VoicePool::DynamicState;
    if (engine.voices.DynamicStatus(source) != State::Virtual) return;
    const auto& facts = engine.voicePlayFacts[static_cast<std::uint32_t>(source)];
    if (facts.renderHandle != source || facts.belowThreshold) return;
    const auto window = facts.isStream ? facts.DynamicWindowFrames(engine.config, facts.basePitchRatio) : 0u;
    if (facts.isStream && !window) return;
    auto& candidates = engine.dynamicCandidates;
    const auto volume = engine.params.ResolvedValue(source, harken::kTargetVoiceVolume);
    candidates.push_back({source, candidates.size(), volume, State::Virtual, true, false, true, window});
}

static bool CollectResidentRequests(harken::Engine& engine) {
    using Manager = harken::VoiceManager;
    auto& manager = engine.voiceManager;
    auto& pool = engine.voices;
    if (!pool.Managed()) return true;
    bool complete = true;
    engine.dynamicCandidates.clear();
    auto used = engine.ledger.DetachedParkedCount() + pool.ReservedVirtualCount();
    const auto threshold = engine.config.parkThresholdDb;
    engine.ledger.ForEachResource(
        [&](VnVoiceHandle source, VnVoiceHandle identity, std::uint32_t priority,
            std::uint64_t order, bool terminating, auto visibility) {
            if (!pool.IsAlive(source)) return;
            // A scheduled emitter can move while the start is gated. Refresh
            // its reserved seat without reporting a park before the first sample.
            const auto state = pool.RenderedState(source);
            const bool preparing = state == harken::kVoiceSnapshotPreparing ||
                state == harken::kVoiceSnapshotInactive;
            if (state != harken::kVoiceSnapshotActive && !preparing) return;
            const bool internal = visibility == harken::VoiceLedger::PublicVisibility::PlayableOwnedInternal;
            const auto slot = static_cast<std::uint32_t>(source);
            const auto logical = static_cast<std::uint32_t>(identity);
            auto& facts = engine.voicePlayFacts[slot];
            if (facts.renderHandle != source || (preparing && !facts.AllowsElapsedPark()) ||
                (!facts.AllowsElapsedPark() && (internal ? !(facts.canVirtualize || facts.canWaitForStream) :
                 (!facts.virtualReported && !pool.IsVirtual(source))))) return;
            const auto metric = engine.params.ResolvedValue(source, harken::kTargetVoiceVolume);
            if (!std::isfinite(metric)) return;
            const bool parked = pool.IsVirtual(source);
            if (!preparing && parked != facts.virtualReported && (parked || pool.CanYieldRender(source))) {
                facts.virtualReported = parked;
                facts.resourcePressure = parked && !facts.belowThreshold;
                engine.ledger.SetResidentVirtual(logical, parked);
#if HARKEN_ENGINE_DEV
                if (!internal) {
                    harken::MonitorLifecycleFacts observed{};
                    observed.notifyType = parked ? VN_NOTIFY_VOICE_PARKED : VN_NOTIFY_VOICE_RETURNED;
                    observed.volumeDb = harken::NarrowResolvedValue(metric);
                    observed.volumeKnown = true;
                    engine.ledger.ObserveVoice(parked ? harken::MonitorLifecyclePhase::VoicePark
                                                     : harken::MonitorLifecyclePhase::VoiceLive,
                        logical, VN_ACTION_TERMINAL_NONE, observed);
                }
#endif
            }
            using State = harken::VoicePool::DynamicState;
            if (const auto dynamic = pool.DynamicStatus(source); dynamic != State::Off) {
                if (dynamic == State::Tail) return;
                if (terminating || manager.IsSlotClaimed(slot)) {
                    if (dynamic == State::Queued) pool.SetDynamicWanted(source, false);
                    return;
                }
                const auto hysteresis = !preparing && facts.belowThreshold ? kParkReturnHysteresisDb : 0.f;
                facts.belowThreshold = metric < threshold + hysteresis;
                if (facts.belowThreshold && dynamic == State::Virtual) return;
                constexpr double kIncumbentMarginDb = 3.0;
                const auto score = metric + (dynamic == State::Live ? kIncumbentMarginDb : 0.);
                const auto window = facts.isStream ? facts.DynamicWindowFrames(engine.config,
                    WireRatioFromCents(engine.params.ResolvedValue(source, harken::kTargetVoicePitch))) : 0u;
                // Insufficient capacity cannot be cured by retrying I/O. An
                // already live feed may finish; a parked one keeps its clock.
                const bool eligible = !facts.belowThreshold && (!facts.isStream || window || dynamic == State::Live);
                engine.dynamicCandidates.push_back({source, order, score, dynamic,
                    eligible, dynamic != State::Virtual && pool.HasRender(source), preparing, window});
                return;
            }
            if (facts.AllowsElapsedPark() && (!parked || pool.HoldsElapsedSeat(source))) {
                const bool protectedSource = engine.variables.HasNativePublicationHold(source) ||
                    (!internal && engine.dynamicRoutes.HasVoiceSource(identity)) ||
                    std::any_of(engine.effectSlotTypes[slot].begin(), engine.effectSlotTypes[slot].end(),
                        [](auto type) { return type != harken::kEffectTypeNone; });
                if (terminating || manager.IsSlotClaimed(slot)) return;
                if (pool.HoldsElapsedSeat(source)) {
                    const auto hysteresis = preparing ? 0.f : kParkReturnHysteresisDb;
                    facts.belowThreshold = !protectedSource && metric < threshold + hysteresis;
                    const auto window = facts.dynamicFrameLimit ? facts.DynamicWindowFrames(engine.config,
                        WireRatioFromCents(engine.params.ResolvedValue(source, harken::kTargetVoicePitch))) : 0u;
                    const bool canReturn = !facts.belowThreshold && (!facts.dynamicFrameLimit || window);
                    pool.RequestElapsedReturn(source, canReturn);
                    if (!preparing && facts.isStream && canReturn)
                        pool.PrepareStreamReturn(source, engine.streams, engine.pendingStreamReservations, window);
                } else if (!protectedSource && metric < threshold &&
                           used < engine.config.voiceCapacity.Virtual() &&
                           (!facts.isStream || facts.CanBufferReturn(engine.config, WireRatioFromCents(
                                engine.params.ResolvedValue(source, harken::kTargetVoicePitch)))) &&
                           pool.ParkElapsed(source, preparing)) {
                    facts.belowThreshold = true;
                    ++used;
                }
                return;
            }
            if (preparing) return;
            // A rejected quiet park leaves the source audible. It must not
            // impose hysteresis on a later pressure-only handoff.
            const bool quiet = !facts.AllowsElapsedPark() && !facts.isStream && metric < threshold;
            if (parked && quiet) facts.belowThreshold = true;
            else if (metric >= threshold + kParkReturnHysteresisDb) facts.belowThreshold = false;
            if (terminating || manager.IsSlotClaimed(slot) ||
                engine.variables.HasNativePublicationHold(source)) return;
            if (parked) {
                if (!facts.belowThreshold) {
                    Manager::RenderRequest request;
                    request.kind = Manager::RequestKind::Rebalance;
                    request.publicHandle = identity;
                    request.ledgerSlot = logical;
                    request.residentSource = source;
                    request.priority = priority;
                    request.audibilityDb = metric;
                    if (!manager.AddRequest(request)) complete = false;
                }
            } else if (internal && quiet && used < engine.config.voiceCapacity.Virtual() &&
                       pool.YieldRender(source)) {
                facts.belowThreshold = true;
                ++used;
            }
        });
    ScheduleDynamicVoices(engine);
    // A pending start may need an alternate if its incumbent must fade.
    // Refresh eligible alternatives on the normal audibility pass. Their
    // order must not depend on a later Post that happens to collect them.
    // The batch reuses this collection for any resident returns below.
    if (used && engine.config.voiceStealPolicy && pool.Limits().Enabled() && pool.HasPendingPressureHold())
        (void)GatherStealCandidates(engine);
    engine.parkedHighWater = std::max<std::uint64_t>(engine.parkedHighWater, engine.ledger.ParkedCount());
    return complete;
}

static void RestoreResident(harken::Engine& engine,
                            const harken::VoiceManager::RenderRequest& request) {
    using Manager = harken::VoiceManager;
    auto& manager = engine.voiceManager;
    const auto source = request.residentSource;
    if (!engine.voices.IsVirtual(source)) return;
    Manager::FreeRender free;
    free.available = HasUnclaimedRender(engine);
    if (!free.available && (!engine.config.voiceStealPolicy || !GatherStealCandidates(engine))) return;
    const auto candidates = free.available ? std::span<const Manager::LiveCandidate>{} : manager.Candidates();
    // A returning source trades its own virtual quota for the incumbent.
    const auto decision = manager.Decide(request, true, true, engine.config.parkThresholdDb,
        engine.config.voiceStealPolicy, free, candidates.data(), static_cast<std::uint32_t>(candidates.size()));
    if ((decision.kind == Manager::DecisionKind::UseFreeRender ||
         decision.kind == Manager::DecisionKind::YieldRender) &&
        (!engine.voicePlayFacts[static_cast<std::uint32_t>(source)].isStream ||
         engine.voices.PrepareStreamReturn(source, engine.streams, engine.pendingStreamReservations)) &&
        engine.voices.RestoreRender(source, decision.victimRenderHandle) && decision.victimRenderHandle)
        manager.ProtectCandidate(decision.victimRenderHandle);
}

void RunAudibilityPass(harken::Engine& engine) {
    engine.voices.ServiceStreamWaits(engine.streams, false, &engine.logicLogRing);
    const harken::VoiceManager::Batch batch(engine.voiceManager);
    harken::detail::LogicAllocCallScope backgroundAllocation;
    const bool parkingEnabled =
        engine.config.audibilityParkEnabled != 0;
    // Suspended audio-side lifecycle decisions are meaningless while their
    // commands cannot be consumed, so defer them until the first update after
    // Vn_Resume.
    if (engine.suspended) {
        return;
    }
    if (!parkingEnabled) {
        engine.voiceManager.ClearRequests();
        bool requestsComplete = true;
        engine.ledger.ForEachPending(
            [&](std::uint32_t ledgerSlot, VnVoiceHandle publicHandle) {
                if (!requestsComplete) {
                    return;
                }
                harken::PendingStartRecord& rec =
                    engine.pendingStarts[ledgerSlot];
                if (!PendingStartDueForService(engine, rec)) {
                    return;
                }
                if (engine.variables.AdmissionClosed()) {
                    return;
                }
                harken::VoiceManager::RenderRequest request;
                request.kind =
                    harken::VoiceManager::RequestKind::Pending;
                request.publicHandle = publicHandle;
                request.ledgerSlot = ledgerSlot;
                request.priority = rec.priority;
                request.audibilityDb =
                    PendingRequestAudibility(engine, rec);
                request.residency =
                    rec.isStream
                        ? harken::VoiceManager::Residency::RenderRequired
                        : harken::VoiceManager::Residency::
                              ApproximateParkingAllowed;
                if (!engine.voiceManager.AddRequest(request)) {
                    harken::LogRecord record{};
                    record.level = VN_LOG_ERROR;
                    record.code = 0x4D380002u;
                    record.arg0 = publicHandle;
                    engine.logicLogRing.Push(record);
                    requestsComplete = false;
                }
            });
        if (!requestsComplete) {
            engine.voiceManager.ClearRequests();
            return;
        }
        engine.voiceManager.SortRequests();
        for (const harken::VoiceManager::RenderRequest& request :
             engine.voiceManager.Requests()) {
            const PendingStartOutcome outcome =
                ServicePendingRenderRequest(engine, request.ledgerSlot);
            if (outcome == PendingStartOutcome::BatchTooLarge ||
                outcome == PendingStartOutcome::InvalidInput ||
                outcome == PendingStartOutcome::UnknownProfile) {
                CancelPendingStart(engine, request.ledgerSlot, 0);
            }
        }
        return;
    }
    const float threshold = engine.config.parkThresholdDb;
    const float returnThreshold = threshold + kParkReturnHysteresisDb;
    const std::uint32_t blockFrames =
        engine.config.blockFrames == 0 ? 1 : engine.config.blockFrames;

    auto& rows = engine.audibilityCursorRows;
    auto& parkedSlots = engine.audibilityParkedSlots;
    auto& parkedHandles = engine.audibilityParkedHandles;
    parkedSlots.clear();
    parkedHandles.clear();
    // Coherent snapshot of the per-slot source cursors (timeline authority).
    harken::SourceCursorMirror::Publication mirrorPublication{};
    const bool haveMirror =
        engine.sourceCursors.CaptureParking(rows.data(), rows.size(), &mirrorPublication);
    const std::uint64_t mirrorBlock = mirrorPublication.blockIndex;
    const std::uint64_t currentBlock = engine.serviceFrameClock / blockFrames;

    // Virtual time + return runs first. Each record owns its last advance frame,
    // and its cursor advances by that record's elapsed service time scaled by
    // pitch and the source/engine rate ratio.
    engine.voiceManager.ClearRequests();
    bool requestsComplete = CollectResidentRequests(engine);
    if (parkingEnabled) {
        engine.ledger.ForEachParked(
            [&](std::uint32_t ledgerSlot, VnVoiceHandle publicHandle) {
                parkedSlots.push_back(ledgerSlot);
                parkedHandles.push_back(publicHandle);
            });
    }
    for (std::size_t k = 0; k < parkedSlots.size(); ++k) {
        const std::uint32_t ledgerSlot = parkedSlots[k];
        const VnVoiceHandle publicHandle = parkedHandles[k];
        harken::ParkRecord& rec = engine.parkRecords[ledgerSlot];
        if (!rec.active) {
            continue;
        }
        if (engine.variables.AdmissionClosed()) {
            continue;
        }
        NativeReadCutPreparation variableCut{&engine};
        if (!CaptureParkedReadCut(engine, rec, publicHandle, variableCut)) continue;
        if (rec.facts.isStream) {
            if (rec.state ==
                harken::ParkRecord::State::StreamAckPending) {
                continue;
            }
            harken::VoiceManager::RenderRequest request;
            request.kind =
                harken::VoiceManager::RequestKind::ParkedReturn;
            request.publicHandle = publicHandle;
            request.ledgerSlot = ledgerSlot;
            request.priority = rec.facts.priority;
            request.audibilityDb = ParkedMetricDb(engine, rec);
            request.residency =
                harken::VoiceManager::Residency::RenderRequired;
            if (!engine.voiceManager.AddRequest(request)) {
                harken::LogRecord record{};
                record.level = VN_LOG_ERROR;
                record.code = 0x4D380002u;
                record.arg0 = publicHandle;
                engine.logicLogRing.Push(record);
                requestsComplete = false;
                break;
            }
            continue;
        }
        const std::uint64_t delta =
            engine.serviceFrameClock - rec.lastAdvanceFrame;
#if !defined(HARKEN_RT_QUALIFICATION)
        if (harken::detail::parkedReadCutCapturedHook != nullptr)
            harken::detail::parkedReadCutCapturedHook(
                engine, variableCut.cut, harken::detail::parkedReadCutCapturedContext);
#endif
        // Section 5.6: re-evaluate the instance terms BEFORE advancing
        // the cursor and testing the metric, so this tick's advance runs
        // at the current resolved pitch and a Replace or Variable change
        // that makes the voice audible returns it on THIS pass.
        if (!ReevaluateParkedInstances(engine, rec, variableCut.Reader())) continue;
        rec.lastAdvanceFrame = engine.serviceFrameClock;
        double advance = 0.0;
        if (delta > 0 && rec.facts.sourceSampleRate > 0) {
            const double rateRatio =
                static_cast<double>(rec.facts.sourceSampleRate) /
                static_cast<double>(engine.config.mixRate.SampleRate());
            advance =
                static_cast<double>(delta) * rec.resolvedPitchRatio *
                rateRatio;
        }
        bool ended = false;
        // Infinite loops normalize in constant work regardless of the number
        // of crossed seams. The first traversal keeps its intro; once the
        // cursor reaches loopEnd it stays canonical in [loopStart, loopEnd).
        if (rec.facts.loopCount == 0u) {
            rec.virtualCursor += advance;
            const std::uint64_t loopStart = rec.facts.loopStartFrame;
            const std::uint64_t loopEnd = rec.facts.loopEndFrame;
            if (loopEnd > loopStart) {
                const double hi = static_cast<double>(loopEnd);
                if (rec.virtualCursor >= hi) {
                    const double lo = static_cast<double>(loopStart);
                    const double span =
                        static_cast<double>(loopEnd - loopStart);
                    rec.virtualCursor =
                        lo + std::fmod(rec.virtualCursor - lo, span);
                    if (rec.virtualCursor >= hi) {
                        rec.virtualCursor = lo;
                    }
                }
            }
        } else if (rec.facts.loopCount == 1u) {
            rec.virtualCursor += advance;
            ended = rec.virtualCursor >=
                    static_cast<double>(rec.facts.sourceFrameCount);
        } else {
            ended = AdvanceFiniteParkedTimeline(rec, advance);
        }
        if (ended) {
            // Natural virtual EOF owns the parked identity and pin cleanup.
            engine.meterProbes.NoteVoiceTerminal(
                engine, publicHandle, rec.parkedRenderHandle);
            engine.voiceManager.ReleaseClaim(publicHandle);
            CancelPreparedParkReturn(engine, rec);
            VnNotification ev{};
            ev.type = VN_NOTIFY_VOICE_ENDED;
            ev.voiceHandle = publicHandle;
            engine.logicNotifications.Push(ev);
            if (rec.heldPcmRef && rec.facts.view.useCount != nullptr) {
                rec.facts.view.useCount->fetch_sub(1,
                                                   std::memory_order_release);
            }
            if (rec.instanceReservedTargets > 0) {
                engine.propertyPublisher.ShrinkWorstCase(
                    rec.instanceReservedTargets);
            }
            engine.bindings.RemoveVoiceEffectInstances(
                rec.parkedRenderHandle);
            engine.bindings.CancelReservedVoiceEffectInstances(
                publicHandle);
            engine.params.RetireVoiceTargets(rec.parkedRenderHandle);
            rec.preparedBindings.clear();
            engine.effectParamTargets.ClearObject(
                harken::EffectParamTargetStore::Scope::Voice,
                static_cast<std::uint64_t>(rec.parkedRenderHandle),
                static_cast<std::uint32_t>(
                    rec.parkedRenderHandle >> 32));
            rec.streamResumeFrame = 0;
            rec.active = false;
            engine.ledger.EndParked(ledgerSlot);
            continue;
        }
        const double parkedMetric = ParkedMetricDb(engine, rec);
        VnVoiceHandle claimedVictim = 0;
        if (engine.voiceManager.ClaimFor(publicHandle, &claimedVictim) &&
            (!std::isfinite(parkedMetric) ||
             parkedMetric < returnThreshold)) {
            CancelPreparedParkReturn(engine, rec);
            engine.voiceManager.ReleaseClaim(publicHandle);
        }
        if (parkedMetric >= returnThreshold &&
            VolumeStagesConvertible(
                harken::AddFiniteContributions(rec.frozenNonSpatialDb, rec.instanceVolumeDb),
                rec.facts.outputBusVolumeDb)) {
            harken::VoiceManager::RenderRequest request;
            request.kind =
                harken::VoiceManager::RequestKind::ParkedReturn;
            request.publicHandle = publicHandle;
            request.ledgerSlot = ledgerSlot;
            request.priority = rec.facts.priority;
            request.audibilityDb = parkedMetric;
            request.residency =
                harken::VoiceManager::Residency::
                    ApproximateParkingAllowed;
            if (!engine.voiceManager.AddRequest(request)) {
                harken::LogRecord record{};
                record.level = VN_LOG_ERROR;
                record.code = 0x4D380002u;
                record.arg0 = publicHandle;
                engine.logicLogRing.Push(record);
                requestsComplete = false;
                break;
            }
        }
    }

    engine.ledger.ForEachPending(
        [&](std::uint32_t ledgerSlot, VnVoiceHandle publicHandle) {
            if (!requestsComplete) {
                return;
            }
            harken::PendingStartRecord& rec =
                engine.pendingStarts[ledgerSlot];
            if (!PendingStartDueForService(engine, rec)) {
                return;
            }
            if (engine.variables.AdmissionClosed()) {
                return;
            }
            NativeReadCutPreparation variableCut{&engine};
            if (!variableCut.CapturePending(rec)) return;
            harken::VoiceManager::RenderRequest request;
            request.kind = harken::VoiceManager::RequestKind::Pending;
            request.publicHandle = publicHandle;
            request.ledgerSlot = ledgerSlot;
            request.priority = rec.priority;
            request.audibilityDb = PendingRequestAudibility(engine, rec, variableCut.Reader());
            request.residency =
                (rec.isStream || engine.config.elapsedVoiceParkEnabled)
                    ? harken::VoiceManager::Residency::RenderRequired
                    : harken::VoiceManager::Residency::
                          ApproximateParkingAllowed;
            if (!std::isfinite(request.audibilityDb)) {
                harken::LogRecord record{};
                record.level = VN_LOG_ERROR;
                record.code = 0x4D380001u;
                record.arg0 = publicHandle;
                engine.logicLogRing.Push(record);
            }
            if (!engine.voiceManager.AddRequest(request)) {
                harken::LogRecord record{};
                record.level = VN_LOG_ERROR;
                record.code = 0x4D380002u;
                record.arg0 = publicHandle;
                engine.logicLogRing.Push(record);
                requestsComplete = false;
            }
        });
    if (!requestsComplete) {
        engine.voiceManager.ClearRequests();
        return;
    }
    engine.voiceManager.SortRequests();
    for (const harken::VoiceManager::RenderRequest& request :
         engine.voiceManager.Requests()) {
        if (request.kind == harken::VoiceManager::RequestKind::Rebalance) {
            RestoreResident(engine, request);
            continue;
        }
        const harken::VoiceLedger::Resolved current =
            engine.ledger.Classify(request.publicHandle);
        if (request.kind ==
                harken::VoiceManager::RequestKind::ParkedReturn &&
            current.kind == harken::VoiceLedger::HandleKind::Parked) {
            bool bankBlocked = false;
            if (!TryReturnParked(engine, request.ledgerSlot,
                                 request.publicHandle, &bankBlocked) &&
                !bankBlocked) {
                ++engine.returnRefusedCount;
            }
        } else if (request.kind ==
                       harken::VoiceManager::RequestKind::Pending &&
                   current.kind ==
                       harken::VoiceLedger::HandleKind::Pending) {
            const PendingStartOutcome outcome =
                ServicePendingRenderRequest(engine, request.ledgerSlot);
            if (outcome == PendingStartOutcome::BatchTooLarge ||
                outcome == PendingStartOutcome::InvalidInput ||
                outcome == PendingStartOutcome::UnknownProfile) {
                CancelPendingStart(engine, request.ledgerSlot, 0);
            }
        }
    }

    if (engine.config.elapsedVoiceParkEnabled) return;
    // Park pass: collect eligible live PCM voices below threshold, then park up
    // to capacity in stable priority/audibility/render-slot order.
    engine.voiceManager.ClearCandidates();
    bool candidatesComplete = true;
    engine.ledger.ForEachLive([&](VnVoiceHandle render, std::uint32_t priority,
                                  std::uint64_t startOrder, bool stolen) {
        if (!candidatesComplete || !engine.voices.HasRender(render)) {
            return;
        }
        if (stolen || engine.ledger.IsTerminating(render) ||
            engine.variables.HasNativePublicationHold(render) ||
            engine.voiceManager.IsSlotClaimed(
                static_cast<std::uint32_t>(render))) {
            return;
        }
        const std::uint32_t slot = static_cast<std::uint32_t>(render);
        if (slot >= engine.voicePlayFacts.size() ||
            !engine.voicePlayFacts[slot].valid ||
            engine.voicePlayFacts[slot].isStream) {
            // Automatic audibility-driven parking remains PCM-only. M9 stream
            // waiting is pressure-triggered through the victim transaction.
            return;
        }
        const float metric =
            engine.params.ResolvedValue(render, harken::kTargetVoiceVolume);
        if (!std::isfinite(metric)) {
            harken::LogRecord record{};
            record.level = VN_LOG_ERROR;
            record.code = 0x4D380001u;
            record.arg0 = engine.ledger.ToPublic(render);
            record.arg1 = render;
            engine.logicLogRing.Push(record);
            return;
        }
        if (metric >= threshold) {
            return;
        }
        // One coherent row no more than one block stale is timeline authority.
        // The generation prevents slot reuse from donating another voice's
        // cursor or remaining-pass count.
        const harken::VoicePlayFacts& facts = engine.voicePlayFacts[slot];
        const std::uint32_t renderGeneration =
            static_cast<std::uint32_t>(render >> 32);
        if (!haveMirror || slot >= mirrorPublication.availableCount || !rows[slot].active ||
            currentBlock > mirrorBlock + 1 ||
            rows[slot].renderGeneration != renderGeneration ||
            (facts.loopCount > 1u &&
             (rows[slot].loopPassesRemaining == 0u ||
              rows[slot].loopPassesRemaining > facts.loopCount))) {
            ++engine.parkDeferredCount;
            harken::LogRecord rec{};
            rec.level = VN_LOG_INFO;
            rec.code = harken::kLogCodeParkDeferredStaleCursor;
            rec.arg0 = engine.ledger.ToPublic(render);
            engine.logicLogRing.Push(rec);
            return;
        }
        harken::VoiceManager::LiveCandidate candidate;
        candidate.renderHandle = render;
        candidate.publicHandle = engine.ledger.ToPublic(render);
        candidate.priority = priority;
        candidate.startOrder = startOrder;
        candidate.sourceCursor = rows[slot].sourceFrame;
        candidate.loopsRemaining =
            facts.loopCount > 1u ? rows[slot].loopPassesRemaining
                                 : facts.loopCount;
        candidate.audibilityDb = static_cast<double>(metric);
        candidate.residency =
            harken::VoiceManager::Residency::ApproximateParkingAllowed;
        if (!engine.voiceManager.AddCandidate(candidate)) {
            harken::LogRecord record{};
            record.level = VN_LOG_ERROR;
            record.code = 0x4D380002u;
            record.arg0 = render;
            engine.logicLogRing.Push(record);
            candidatesComplete = false;
        }
    });
    if (!candidatesComplete) {
        engine.voiceManager.ClearCandidates();
        return;
    }
    engine.voiceManager.SortParkCandidates();
    for (const harken::VoiceManager::LiveCandidate& c :
         engine.voiceManager.Candidates()) {
        if (!engine.HasVirtualCapacity()) {
            break; // parked pool full: remaining eligible voices stay live
        }
        if (!AdmitSingleCommand(engine)) {
            // No room for the internal stop this tick: skip (logged), retry next
            // tick. Not a park deferral (that is the stale-cursor case).
            harken::LogRecord rec{};
            rec.level = VN_LOG_INFO;
            rec.code = harken::kLogCodeParkStopDeferredNoCommandRoom;
            rec.arg0 = c.publicHandle;
            engine.logicLogRing.Push(rec);
            break;
        }
        DoParkVoice(engine, c.renderHandle, c.sourceCursor,
                    c.loopsRemaining);
    }
}

} // namespace harken_api
