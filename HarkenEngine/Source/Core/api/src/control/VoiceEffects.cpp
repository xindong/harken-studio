#include "VoiceEffects.h"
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

#include "Audibility.h"
#include "DiagnosticsSupport.h"
#include "VoiceControl.h"

namespace harken_api {}
using namespace harken_api;

namespace harken_api::VoiceEffects {

VnResult SetVoiceEffectBypass(VnVoiceHandle handle, uint32_t slot,
                                 uint32_t bypass01) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoiceEffectBypass)
        .U64(handle)
        .U32(slot)
        .U32(bypass01);
    // Value checks precede the handle check, matching the voice-setter
    // shape. bypass01 is a two-value flag (the spatialized-flag precedent);
    // slot must index the configured chain, whose length the audio side
    // mirrors as the voice's fxSlotCount.
    if (bypass01 > 1u) {
        return VN_INVALID_ARG;
    }
    if (slot >= engine->config.fxSlotsPerVoice) {
        return VN_INVALID_ARG;
    }
    // A pending-start voice stages the bypass target; applied at the deferred
    // start before the effect installs (empty-slot settle, no ramp).
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        // Per-slot bypass, independent of the staged effect: persists across a
        // staged clear and applies whether or not an effect is staged in the
        // slot, matching the live/parked per-slot bypass target.
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        rec.effectBypass[slot] = (bypass01 != 0u);
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        // Per-slot bypass persists independent of an installed effect, matching
        // the live/pending path: a slot bypassed while empty stays bypassed when
        // an effect is later installed into it, and returns bypassed.
        harken::ParkRecord& rec = engine->parkRecords[resolved.ledgerSlot];
        if (slot < rec.effectBypass.size()) {
            rec.effectBypass[slot] = (bypass01 != 0u);
        }
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    // A direct command carrying no logic-side combine state, like Vn_Stop:
    // admission is gated up front and a refusal has no side effects.
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetVoiceEffectBypass;
    command.payload.setVoiceEffectBypass.handle = render;
    command.payload.setVoiceEffectBypass.slot = slot;
    command.payload.setVoiceEffectBypass.bypass = bypass01;
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    (void)engine->commands.TryPush(command); // space verified above
    // Mirror the bypass for audibility-parking reconstruction (bypass persists
    // per slot across effect installs, matching the render side).
    const std::uint32_t bypassSlotIndex = static_cast<std::uint32_t>(render);
    if (bypassSlotIndex < engine->effectSlotConfig.size()) {
        engine->effectSlotConfig[bypassSlotIndex][slot].bypass =
            (bypass01 != 0u);
    }
    return VN_OK;
}

VnResult ResetVoiceEffect(VnVoiceHandle handle, uint32_t effectSlot,
                             VnEffectType expectedEffectType) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallResetVoiceEffect)
        .U64(handle)
        .U32(effectSlot)
        .U32(expectedEffectType);
    if (effectSlot >= engine->config.fxSlotsPerVoice ||
        expectedEffectType != VN_EFFECT_COMPRESSOR) {
        return VN_INVALID_ARG;
    }
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        const harken::PendingStartRecord& record =
            engine->pendingStarts[resolved.ledgerSlot];
        if (!record.effects[effectSlot].set ||
            record.effects[effectSlot].type != expectedEffectType) {
            return VN_INVALID_ARG;
        }
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        const harken::ParkRecord& record =
            engine->parkRecords[resolved.ledgerSlot];
        bool found = false;
        for (const harken::CapturedEffect& effect : record.effects) {
            if (effect.slot == effectSlot) {
                found = effect.type == expectedEffectType;
                break;
            }
        }
        return found ? VN_OK : VN_INVALID_ARG;
    }
    if (resolved.kind != harken::VoiceLedger::HandleKind::Live) {
        return VN_STALE_HANDLE;
    }
    const VnResult live = engine->voices.CheckLive(resolved.renderHandle);
    if (live != VN_OK) {
        return live;
    }
    const std::uint32_t renderSlot =
        static_cast<std::uint32_t>(resolved.renderHandle);
    if (renderSlot >= engine->effectSlotTypes.size() ||
        engine->effectSlotTypes[renderSlot][effectSlot] !=
            expectedEffectType) {
        return VN_INVALID_ARG;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetVoiceEffectBypass;
    command.payload.setVoiceEffectBypass.handle = resolved.renderHandle;
    command.payload.setVoiceEffectBypass.slot = effectSlot;
    command.payload.setVoiceEffectBypass.action = harken::kEffectActionReset;
    command.payload.setVoiceEffectBypass.expectedEffectType =
        expectedEffectType;
    (void)engine->commands.TryPush(command);
    return VN_OK;
}

VnResult SetVoiceEffect(VnVoiceHandle handle, uint32_t slot,
                           VnEffectType type, const VnEffectDesc* desc) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoiceEffect)
        .U64(handle)
        .U32(slot)
        .U32(type)
        .EffectDesc(type, desc);
    // Shape/value checks precede the handle check (voice-setter shape). The
    // type selects the concrete descriptor; ValidateEffectDesc enforces its
    // size and every parameter's range up front, so a refused call never
    // reaches the pool. A type with no registry row is unknown and refused here
    // (registry-driven, not a hand-written built-in enumeration).
    if (harken::FindEffectRow(type) == nullptr) {
        return VN_INVALID_ARG;
    }
    if (slot >= engine->config.fxSlotsPerVoice) {
        return VN_INVALID_ARG;
    }
    if (desc == nullptr) {
        return VN_INVALID_ARG;
    }
    const VnResult descOk =
        harken::ValidateEffectDesc(
            type, desc, engine->config.mixRate.SampleRate());
    if (descOk != VN_OK) {
        return descOk;
    }
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        // Synchronous pool acquisition and configuration at call time, exactly
        // like a live voice (VN_NO_EFFECT on exhaustion); only the audio-thread
        // install defers to the deferred start, so start-time installation
        // cannot fail. An in-place replace recycles the slot's prior instance.
        engine->effectBank.DrainRetire();
        const harken::EffectInstanceRef ref = engine->effectBank.Acquire(type,
            {desc->effectId, engine->CurrentProjectId()});
        if (ref.type == harken::kEffectTypeNone) {
            return VN_NO_EFFECT;
        }
        void* state = engine->effectBank.StateFor(ref.type, ref.poolIndex);
        harken::InsertEffect built = harken::BuildEffect(ref.type, state);
        if (built.reset != nullptr) {
            built.reset(state);
        }
        harken::ApplyEffectDesc(type, desc, state);
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        harken::PendingStartRecord::StagedEffect& staged = rec.effects[slot];
        std::array<float, harken::kMaxEffectParamCount> params{};
        harken::EffectParamsFromDesc(type, desc, params.data());
        if (rec.effectSeedsPrepared) {
            bool seedReady = false;
            if (staged.set) {
                seedReady =
                    engine->effectParamTargets.
                        ReplacePreparedInstalledEffectSeed(
                            &rec.preparedSeedTokens[slot], type,
                            params.data(), harken::EffectParamCount(type));
            } else {
                seedReady =
                    engine->effectParamTargets.PrepareInstalledEffectSeed(
                        harken::EffectParamTargetStore::Scope::Voice,
                        static_cast<std::uint64_t>(
                            rec.preparedSeedRenderHandle),
                        slot, type, params.data(),
                        harken::EffectParamCount(type),
                        &rec.preparedSeedTokens[slot]);
            }
            if (!seedReady) {
                engine->effectBank.Recycle(ref);
                return VN_DEVICE_ERROR;
            }
        }
        if (staged.set && staged.ownsInstance) {
            engine->effectBank.Recycle(
                harken::EffectInstanceRef{
                    staged.type, staged.poolIndex, staged.poolGeneration});
        }
        staged.set = true;
        staged.ownsInstance = true;
        staged.type = type;
        staged.poolIndex = ref.poolIndex;
        staged.poolGeneration = ref.generation;
        staged.params = params;
        staged.identity = engine->effectBank.ObjectIdentity(ref);
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        harken::ParkRecord& rec = engine->parkRecords[resolved.ledgerSlot];
        const std::size_t effectIndex = FindParkedEffectIndex(rec, slot);
        const bool replacing = effectIndex < rec.effects.size();
        std::array<float, harken::kMaxEffectParamCount> params{};
        harken::EffectParamsFromDesc(type, desc, params.data());
        if (!rec.returnEffectsPrepared) {
            if (replacing) {
                rec.effects[effectIndex].type = type;
                rec.effects[effectIndex].params = params;
                rec.effects[effectIndex].identity = {desc->effectId, engine->CurrentProjectId()};
                return VN_OK;
            }
            harken::CapturedEffect added;
            added.slot = slot;
            added.type = type;
            added.params = params;
            added.identity = {desc->effectId, engine->CurrentProjectId()};
            try {
                harken::detail::CheckedGrow(
                    rec.effects, rec.effects.size() + 1,
                    harken::detail::LogicAllocSite::VoiceEffectParked);
                rec.effects.push_back(added);
            } catch (const std::bad_alloc& failure) {
        harken::detail::RecordLogicAllocFailure(failure, harken::detail::LogicAllocSite::ApiEntry);
                return VN_NO_EFFECT;
            } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
                return VN_DEVICE_ERROR;
            }
            return VN_OK;
        }

        if (!replacing) {
            try {
                const std::size_t required = rec.effects.size() + 1;
                harken::detail::CheckedGrow(
                    rec.effects, required,
                    harken::detail::LogicAllocSite::VoiceEffectParked);
                rec.effects.reserve(required);
            } catch (const std::bad_alloc& failure) {
        harken::detail::RecordLogicAllocFailure(failure, harken::detail::LogicAllocSite::ApiEntry);
                return VN_NO_EFFECT;
            } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
                return VN_DEVICE_ERROR;
            }
        }

        engine->effectBank.DrainRetire();
        const harken::EffectInstanceRef replacement =
            engine->effectBank.Acquire(type, {desc->effectId, engine->CurrentProjectId()});
        if (replacement.type == harken::kEffectTypeNone) {
            return VN_NO_EFFECT;
        }
        void* replacementState =
            engine->effectBank.StateFor(replacement.type,
                                        replacement.poolIndex);
        harken::InsertEffect replacementEffect =
            harken::BuildEffect(replacement.type, replacementState);
        if (replacementEffect.reset != nullptr) {
            replacementEffect.reset(replacementState);
        }
        harken::ApplyEffectDesc(type, desc, replacementState);
        if (replacing) {
            if (!engine->effectParamTargets.
                    ReplacePreparedInstalledEffectSeed(
                        &rec.returnSeedTokens[effectIndex], type,
                        params.data(), harken::EffectParamCount(type))) {
                engine->effectBank.Recycle(replacement);
                return VN_DEVICE_ERROR;
            }
            engine->effectBank.Recycle(rec.returnEffectRefs[effectIndex]);
            rec.returnEffectRefs[effectIndex] = replacement;
            rec.effects[effectIndex].type = type;
            rec.effects[effectIndex].params = params;
            rec.effects[effectIndex].identity = engine->effectBank.ObjectIdentity(replacement);
            return VN_OK;
        }

        const std::uint32_t preparedIndex = rec.returnEffectCount;
        if (preparedIndex >= rec.returnEffectRefs.size() ||
            !engine->effectParamTargets.PrepareInstalledEffectSeed(
                harken::EffectParamTargetStore::Scope::Voice,
                static_cast<std::uint64_t>(
                    rec.returnPreparedRenderHandle),
                slot, type, params.data(),
                harken::EffectParamCount(type),
                &rec.returnSeedTokens[preparedIndex])) {
            engine->effectBank.Recycle(replacement);
            return VN_DEVICE_ERROR;
        }
        harken::CapturedEffect added;
        added.slot = slot;
        added.type = type;
        added.params = params;
        added.identity = engine->effectBank.ObjectIdentity(replacement);
        rec.effects.push_back(added);
        rec.returnEffectRefs[preparedIndex] = replacement;
        ++rec.returnEffectCount;
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    const std::uint32_t renderGeneration =
        static_cast<std::uint32_t>(render >> 32);
    if (engine->effectParamTargets.ForeignClaimInSlot(
            harken::EffectParamTargetStore::Scope::Voice,
            static_cast<std::uint64_t>(render), renderGeneration, slot)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const std::uint32_t seedCount = harken::EffectParamCount(type);
    if (!engine->effectParamTargets.CanSeedInstalledEffect(
            harken::EffectParamTargetStore::Scope::Voice,
            static_cast<std::uint64_t>(render), renderGeneration, slot, type,
            seedCount)) {
        return VN_DEVICE_ERROR;
    }
    bool variableDependencyBlocked = false;
    engine->bindings.ForEachEffectInstallVariableDependency(
        harken::EffectParamTargetStore::Scope::Voice,
        static_cast<std::uint64_t>(render), slot, type,
        [&](VnVariableId variableId) {
            variableDependencyBlocked =
                variableDependencyBlocked ||
                engine->variables.BlocksVariableConsumer(variableId);
        });
    if (variableDependencyBlocked) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // Reclaim retired instances first so a caller that Sets/Clears without
    // pumping Vn_Update still sees freed pool slots.
    engine->effectBank.DrainRetire();
    // Queue admission BEFORE acquiring, so a backpressure refusal takes no
    // instance from the pool (zero side effects on refusal).
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const harken::EffectInstanceRef ref = engine->effectBank.Acquire(type,
        {desc->effectId, engine->CurrentProjectId()});
    if (ref.type == harken::kEffectTypeNone) {
        return VN_NO_EFFECT; // this type's instance pool is exhausted
    }
    // Construct the instance on the logic side (the audio thread never does):
    // deterministic reset, then configure from the descriptor through the
    // effect's logic-side parameter path.
    void* state = engine->effectBank.StateFor(ref.type, ref.poolIndex);
    harken::InsertEffect built = harken::BuildEffect(ref.type, state);
    if (built.reset != nullptr) {
        built.reset(state);
    }
    harken::ApplyEffectDesc(type, desc, state);
    float seedParams[harken::kMaxEffectParamCount] = {};
    (void)harken::EffectParamsFromDesc(type, desc, seedParams);
    const bool seeded = engine->effectParamTargets.SeedInstalledEffect(
        harken::EffectParamTargetStore::Scope::Voice,
        static_cast<std::uint64_t>(render), renderGeneration, slot, type,
        seedParams, seedCount);
    if (!seeded) {
        engine->effectBank.Recycle(ref);
        return VN_DEVICE_ERROR;
    }
    // Hand the configured instance to the audio thread; it installs the
    // instance at the block boundary and retires whatever the slot held.
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetVoiceEffect;
    command.payload.setVoiceEffect.handle = render;
    command.payload.setVoiceEffect.slot = slot;
    command.payload.setVoiceEffect.effectType = type;
    command.payload.setVoiceEffect.poolIndex = ref.poolIndex;
    command.payload.setVoiceEffect.poolGeneration = ref.generation;
    (void)engine->commands.TryPush(command); // space verified above
    // Mirror the installed type for parameter-range validation, keyed by the
    // render slot the mirror is sized to.
    const std::uint32_t slotIndex = static_cast<std::uint32_t>(render);
    if (slotIndex < engine->effectSlotTypes.size()) {
        engine->effectSlotTypes[slotIndex][slot] = type;
        engine->voiceEffectInstanceRefs[slotIndex][slot] = ref;
        engine->effectBank.PublishInstalled(ref);
    }
    // Mirror the committed parameters for audibility-parking reconstruction. A
    // fresh install does not change the slot's bypass (it persists per slot), so
    // only the params are written here.
    if (slotIndex < engine->effectSlotConfig.size()) {
        harken::EffectParamsFromDesc(
            type, desc, engine->effectSlotConfig[slotIndex][slot].params.data());
    }
    return VN_OK;
}

VnResult ClearVoiceEffect(VnVoiceHandle handle, uint32_t slot) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallClearVoiceEffect)
        .U64(handle)
        .U32(slot);
    if (slot >= engine->config.fxSlotsPerVoice) {
        return VN_INVALID_ARG;
    }
    // A pending-start voice clears only its staged install, recycling the
    // instance logic-side; the slot's per-slot bypass target persists (it is
    // independent of the installed effect, matching the live/parked path). No
    // audio command is involved.
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        harken::PendingStartRecord::StagedEffect& staged = rec.effects[slot];
        if (staged.set) {
            if (rec.effectSeedsPrepared) {
                engine->effectParamTargets.
                    CancelPreparedInstalledEffectSeed(
                        &rec.preparedSeedTokens[slot]);
            }
            if (staged.ownsInstance) {
                engine->effectBank.Recycle(
                    harken::EffectInstanceRef{
                        staged.type, staged.poolIndex,
                        staged.poolGeneration});
            }
        }
        staged = harken::PendingStartRecord::StagedEffect{};
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        // Drop the captured effect for this slot so the return re-stages nothing
        // there. No pool instance is held by a parked voice, so none is recycled.
        harken::ParkRecord& rec = engine->parkRecords[resolved.ledgerSlot];
        for (std::size_t i = 0; i < rec.effects.size(); ++i) {
            if (rec.effects[i].slot == slot) {
                if (rec.returnEffectsPrepared) {
                    engine->effectParamTargets.
                        CancelPreparedInstalledEffectSeed(
                            &rec.returnSeedTokens[i]);
                    engine->effectBank.Recycle(
                        rec.returnEffectRefs[i]);
                    for (std::size_t j = i + 1;
                         j < rec.returnEffectCount; ++j) {
                        rec.returnSeedTokens[j - 1] =
                            rec.returnSeedTokens[j];
                        rec.returnEffectRefs[j - 1] =
                            rec.returnEffectRefs[j];
                    }
                    --rec.returnEffectCount;
                    rec.returnSeedTokens[rec.returnEffectCount] =
                        harken::EffectParamTargetStore::
                            PreparedSeedToken{};
                    rec.returnEffectRefs[rec.returnEffectCount] =
                        harken::EffectInstanceRef{};
                }
                rec.effects.erase(rec.effects.begin() +
                                  static_cast<std::ptrdiff_t>(i));
                break;
            }
        }
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    const std::uint32_t renderGeneration =
        static_cast<std::uint32_t>(render >> 32);
    if (engine->effectParamTargets.ForeignClaimInSlot(
            harken::EffectParamTargetStore::Scope::Voice,
            static_cast<std::uint64_t>(render), renderGeneration, slot)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // A direct command carrying no logic-side combine state, like Vn_Stop:
    // admission is gated up front and a refusal has no side effects.
    // The cleared instance is reclaimed via the retire path after the audio
    // side confirms the slot released it.
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeClearVoiceEffect;
    command.payload.clearVoiceEffect.handle = render;
    command.payload.clearVoiceEffect.slot = slot;
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    (void)engine->commands.TryPush(command); // space verified above
    const std::uint32_t slotIndex = static_cast<std::uint32_t>(render);
    if (slotIndex < engine->effectSlotTypes.size()) {
        engine->effectSlotTypes[slotIndex][slot] = harken::kEffectTypeNone;
        engine->voiceEffectInstanceRefs[slotIndex][slot] =
            harken::EffectInstanceRef{};
    }
    // Clear the params mirror alongside the type, but KEEP the slot's bypass:
    // the render settles a cleared slot to its bypass target and keeps it (an
    // empty slot behaves like a never-occupied one), so bypass persists here too.
    if (slotIndex < engine->effectSlotConfig.size()) {
        engine->effectSlotConfig[slotIndex][slot].params.fill(0.0f);
    }
    // Drop the effect-parameter binding store's records for this slot so a
    // cleared parameter's base can never leak to the slot's next occupant.
    engine->effectParamTargets.ClearSlot(
        harken::EffectParamTargetStore::Scope::Voice,
        static_cast<std::uint64_t>(render), renderGeneration, slot);
    return VN_OK;
}

VnResult SetVoiceEffectParam(VnVoiceHandle handle, uint32_t slot,
                                uint32_t paramIndex, float value) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoiceEffectParam)
        .U64(handle)
        .U32(slot)
        .U32(paramIndex)
        .F32(value);
    // Type-independent checks precede the handle check (voice-setter shape).
    if (slot >= engine->config.fxSlotsPerVoice) {
        return VN_INVALID_ARG;
    }
    if (!std::isfinite(value)) {
        return VN_INVALID_ARG;
    }
    // A pending-start voice applies the parameter directly to its staged
    // instance state (already acquired and configured); it rides into the audio
    // thread with the instance at deferred start. The staged type fixes the
    // valid range, mirroring the live path.
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        harken::PendingStartRecord::StagedEffect& staged =
            rec.effects[slot];
        if (!staged.set) {
            return VN_INVALID_ARG; // no effect staged in this slot
        }
        const VnResult valid = harken::ValidateEffectParam(
            staged.type, paramIndex, value,
            engine->config.mixRate.SampleRate());
        if (valid != VN_OK) {
            return valid;
        }
        std::array<float, harken::kMaxEffectParamCount> prospective =
            staged.params;
        prospective[paramIndex] = value;
        if (staged.type == VN_EFFECT_THREE_BAND_TONE) {
            float params[harken::kToneParamCount] = {};
            for (std::uint32_t i = 0; i < harken::kToneParamCount; ++i) {
                params[i] = prospective[i];
            }
            harken::BiquadCoeffs coeffs;
            std::uint32_t tailFrames = 0;
            if (!harken::PrepareToneSection(
                    paramIndex, params, engine->config.mixRate.SampleRate(),
                    &coeffs,
                    &tailFrames) ||
                !harken::IsBiquadStable(coeffs)) {
                return VN_INVALID_ARG;
            }
        }
        if (rec.effectSeedsPrepared &&
            !engine->effectParamTargets.
                ReplacePreparedInstalledEffectSeed(
                    &rec.preparedSeedTokens[slot], staged.type,
                    prospective.data(),
                    harken::EffectParamCount(staged.type))) {
            return VN_DEVICE_ERROR;
        }
        void* state =
            engine->effectBank.StateFor(staged.type, staged.poolIndex);
        harken::InsertEffect fx = harken::BuildEffect(staged.type, state);
        if (fx.setParam != nullptr) {
            fx.setParam(state, paramIndex, value);
        }
        // Mirror into the staging record so a directly-parked deferred voice
        // reconstructs this parameter on return (paramIndex validated above).
        staged.params = prospective;
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        // Update the captured effect's param, validated against its type's range
        // (the slot must hold a captured effect, mirroring the live "no effect
        // installed" refusal).
        harken::ParkRecord& rec =
            engine->parkRecords[resolved.ledgerSlot];
        const std::size_t effectIndex =
            FindParkedEffectIndex(rec, slot);
        if (effectIndex == rec.effects.size()) {
            return VN_INVALID_ARG;
        }
        harken::CapturedEffect& cap = rec.effects[effectIndex];
        const VnResult valid = harken::ValidateEffectParam(
            cap.type, paramIndex, value,
            engine->config.mixRate.SampleRate());
        if (valid != VN_OK) {
            return valid;
        }
        std::array<float, harken::kMaxEffectParamCount> prospective =
            cap.params;
        prospective[paramIndex] = value;
        if (cap.type == VN_EFFECT_THREE_BAND_TONE) {
            float params[harken::kToneParamCount] = {};
            for (std::uint32_t i = 0; i < harken::kToneParamCount; ++i) {
                params[i] = prospective[i];
            }
            harken::BiquadCoeffs coeffs;
            std::uint32_t tailFrames = 0;
            if (!harken::PrepareToneSection(
                    paramIndex, params, engine->config.mixRate.SampleRate(),
                    &coeffs,
                    &tailFrames) ||
                !harken::IsBiquadStable(coeffs)) {
                return VN_INVALID_ARG;
            }
        }
        if (rec.returnEffectsPrepared &&
            !engine->effectParamTargets.
                ReplacePreparedInstalledEffectSeed(
                    &rec.returnSeedTokens[effectIndex], cap.type,
                    prospective.data(),
                    harken::EffectParamCount(cap.type))) {
            return VN_DEVICE_ERROR;
        }
        cap.params = prospective;
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    // The installed type at this slot fixes the parameter's valid range, so it
    // is looked up from the logic-side mirror, keyed by the render slot (an
    // empty slot has no type and no parameterizable effect).
    const std::uint32_t slotIndex = static_cast<std::uint32_t>(render);
    if (slotIndex >= engine->effectSlotTypes.size()) {
        return VN_INVALID_ARG;
    }
    const std::uint32_t type = engine->effectSlotTypes[slotIndex][slot];
    if (type == harken::kEffectTypeNone) {
        return VN_INVALID_ARG; // no effect installed to parameterize
    }
    const VnResult valid = harken::ValidateEffectParam(
        type, paramIndex, value, engine->config.mixRate.SampleRate());
    if (valid != VN_OK) {
        return valid;
    }
    harken::CommandRecord command{};
    if (!MakeEffectParamCommand(
            *engine, harken::EffectParamTargetStore::Scope::Voice,
            static_cast<std::uint64_t>(render), slot, paramIndex, value, type,
            &command)) {
        return VN_INVALID_ARG;
    }
    // Interpose: when a binding drives this parameter, the direct set retargets
    // the base and defers to the update's fold+flush (which emits the composed
    // value) — it must NOT also emit opcode 14 here, or the parameter would
    // double-emit. When unbound, the path below keeps the same single emit,
    // admission, and refusal behavior.
    if (engine->effectParamTargets.ForeignClaim(
            harken::EffectParamTargetStore::Scope::Voice,
            static_cast<std::uint64_t>(render),
            static_cast<std::uint32_t>(render >> 32), slot, paramIndex)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (engine->bindings.HasEffectParamBinding(
            harken::EffectParamTargetStore::Scope::Voice,
            static_cast<std::uint64_t>(render), slot, paramIndex, type)) {
        engine->effectParamTargets.NoteDirectBound(
            harken::EffectParamTargetStore::Scope::Voice,
            static_cast<std::uint64_t>(render), slot, paramIndex, value);
        if (slotIndex < engine->effectSlotConfig.size()) {
            engine->effectSlotConfig[slotIndex][slot].params[paramIndex] = value;
        }
        return VN_OK;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // Mirror the committed value for audibility-parking reconstruction, keyed by
    // the render slot (validated in range above).
    if (slotIndex < engine->effectSlotConfig.size()) {
        engine->effectSlotConfig[slotIndex][slot].params[paramIndex] = value;
    }
    // Record the direct value as this parameter's base in the binding store; a
    // binding attached later composes onto it. The command carries the base
    // value, so it is also the committed reference here.
    engine->effectParamTargets.NoteDirect(
        harken::EffectParamTargetStore::Scope::Voice,
        static_cast<std::uint64_t>(render), slot, paramIndex, value, value);
    (void)engine->commands.TryPush(command); // space verified above
    return VN_OK;
}

} // namespace harken_api::VoiceEffects
