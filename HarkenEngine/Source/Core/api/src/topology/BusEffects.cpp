#include "BusEffects.h"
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

#include "../control/DiagnosticsSupport.h"
#include "../control/VoiceControl.h"
#include "../playback/PlaybackTypes.h"
#include "TopologyPublication.h"

namespace harken_api {}
using namespace harken_api;

namespace harken_api::BusEffects {

/* Bus insert-effect chain + fader point. Buses are persistent nodes, so unlike
 * the voice quartet there is no pending/parked/live handle classification — a
 * bus always exists once created. The chain mechanics are otherwise a pure
 * mirror of the voice quartet: the same pool, the same logic-side acquire/
 * configure + audio-side install/retire handoff, the same descriptor validation
 * and EffectParamsFromDesc mapping. */

VnResult SetBusEffect(VnBusId busId, uint32_t slot, VnEffectType type,
                         const VnEffectDesc* desc) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusEffect)
        .ObjectId(busId)
        .U32(slot)
        .U32(type)
        .EffectDesc(type, desc);
    // Shape/value checks precede the bus resolve (voice-setter shape). The type
    // selects the concrete descriptor; ValidateEffectDesc enforces its size and
    // every parameter's range up front, so a refused call never reaches the pool.
    // A type with no registry row is unknown and refused here (registry-driven,
    // not a hand-written built-in enumeration).
    if (harken::FindEffectRow(type) == nullptr) {
        return VN_INVALID_ARG;
    }
    if (slot >= engine->config.fxSlotsPerBus) {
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
    std::uint32_t busIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    if (engine->buses.PreviewEffectOwned(engine->buses.RefAt(busIndex))) return VN_IN_USE;
    if (engine->busEffects.Get(busIndex, slot).owner != 0) {
        return VN_IN_USE;
    }
    const std::uint32_t busGeneration =
        engine->buses.GenerationAt(busIndex);
    if (engine->effectParamTargets.ForeignClaimInSlot(
            harken::EffectParamTargetStore::Scope::Bus,
            static_cast<std::uint64_t>(busIndex), busGeneration, slot)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const std::uint32_t seedCount = harken::EffectParamCount(type);
    if (!engine->effectParamTargets.CanSeedInstalledEffect(
            harken::EffectParamTargetStore::Scope::Bus,
            static_cast<std::uint64_t>(busIndex), busGeneration, slot, type,
            seedCount)) {
        return VN_DEVICE_ERROR;
    }
    bool variableDependencyBlocked = false;
    engine->bindings.ForEachEffectInstallVariableDependency(
        harken::EffectParamTargetStore::Scope::Bus,
        static_cast<std::uint64_t>(busIndex), slot, type,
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
    // pumping still sees freed pool slots. Queue admission is checked BEFORE
    // acquiring, so a backpressure refusal takes no instance from the pool.
    engine->effectBank.DrainRetire();
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const bool clearDynamicRoutes =
        type != VN_EFFECT_COMPRESSOR &&
        engine->dynamicRoutes.HasTargetRoutes(busIndex, slot);
    std::uint32_t topologyPlanIndex = harken::kInvalidTopologyPlanIndex;
    std::uint32_t dynamicPlanIndex =
        harken::kInvalidDynamicRoutePlanIndex;
    std::optional<PreparedTopologyPublication> publication;
    if (clearDynamicRoutes) {
        engine->topologyPlans.DrainRetire();
        engine->dynamicRoutes.DrainAudioMessages();
        topologyPlanIndex = engine->topologyPlans.AcquireSparse(engine->busSendActive + 1);
        harken::ClearPairedInstallAckIdentity(*engine, topologyPlanIndex);
        dynamicPlanIndex = engine->dynamicRoutes.AcquirePlan();
        if (topologyPlanIndex == harken::kInvalidTopologyPlanIndex ||
            dynamicPlanIndex == harken::kInvalidDynamicRoutePlanIndex) {
            if (topologyPlanIndex != harken::kInvalidTopologyPlanIndex) {
                engine->topologyPlans.Recycle(topologyPlanIndex);
            }
            if (dynamicPlanIndex !=
                harken::kInvalidDynamicRoutePlanIndex) {
                engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
            }
            return VN_BACKPRESSURE;
        }
        if (!engine->dynamicRoutes.BuildPlanWithoutTarget(
                dynamicPlanIndex, busIndex, slot)) {
            engine->topologyPlans.Recycle(topologyPlanIndex);
            return VN_BACKPRESSURE;
        }
        publication.emplace(*engine, topologyPlanIndex, dynamicPlanIndex);
        FillPlan(*engine, topologyPlanIndex, nullptr, false, busIndex, slot);
    }
    const harken::EffectInstanceRef ref = engine->effectBank.Acquire(type,
        {desc->effectId, engine->CurrentProjectId()});
    if (ref.type == harken::kEffectTypeNone) return VN_NO_EFFECT;
    struct EffectRollback {
        harken::Engine& engine;
        harken::EffectInstanceRef ref;
        bool transferred = false;
        ~EffectRollback() { if (!transferred) engine.effectBank.Recycle(ref); }
    } effectRollback{*engine, ref};
    // Construct on the logic side (the audio thread never does): deterministic
    // reset, then configure from the descriptor through the effect's logic-side
    // parameter path.
    void* state = engine->effectBank.StateFor(ref.type, ref.poolIndex);
    harken::InsertEffect built = harken::BuildEffect(ref.type, state);
    if (built.reset != nullptr) {
        built.reset(state);
    }
    harken::ApplyEffectDesc(type, desc, state);
    float seedParams[harken::kMaxEffectParamCount] = {};
    (void)harken::EffectParamsFromDesc(type, desc, seedParams);
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetBusEffect;
    command.payload.setBusEffect.busIndex = busIndex;
    command.payload.setBusEffect.slot = slot;
    command.payload.setBusEffect.effectType = type;
    command.payload.setBusEffect.poolIndex = ref.poolIndex;
    command.payload.setBusEffect.poolGeneration = ref.generation;
    command.payload.setBusEffect.topologyPlanIndex = topologyPlanIndex;
    command.payload.setBusEffect.dynamicRoutePlanIndex = dynamicPlanIndex;
    command.payload.setBusEffect.busGeneration =
        engine->buses.GenerationAt(busIndex);
    if (publication && !publication->PrepareEmbedded(command)) return VN_BACKPRESSURE;
    harken::PreparedBusCommandBatch coldPublication(*engine);
    if (!publication && !coldPublication.Prepare({&command, 1})) return VN_BACKPRESSURE;
    const harken::BusEffectSettings::Write settingsWrite{busIndex, slot,
        {type, {desc->effectId, engine->CurrentProjectId()}, 0}};
    if (!engine->busEffects.Prepare({&settingsWrite, 1})) return VN_DEVICE_ERROR;
    const bool seeded = engine->effectParamTargets.SeedInstalledEffect(
        harken::EffectParamTargetStore::Scope::Bus,
        static_cast<std::uint64_t>(busIndex), busGeneration, slot, type,
        seedParams, seedCount);
    if (!seeded) return VN_DEVICE_ERROR;
    if (publication) publication->Publish();
    else coldPublication.Publish();
    effectRollback.transferred = true;
    if (clearDynamicRoutes) engine->dynamicRoutes.CommitClearTarget(busIndex, slot);
    // Mirror the installed type for parameter-range validation.
    if (busIndex < engine->busOwnerCookies.size()) {
        engine->busEffects.Set(busIndex, slot, {type, {desc->effectId, engine->CurrentProjectId()}, 0});
        engine->SetBusEffectRef(busIndex, slot, ref);
        engine->effectBank.PublishInstalled(ref);
    }
#if HARKEN_ENGINE_DEV
    {
        harken::MonitorEffectFacts facts{};
        facts.bypass01 =
            (busIndex < engine->busEffectSlotBypass.size())
                ? engine->BusEffectBypass(busIndex, slot)
                : 0u;
        facts.latencyFrames = 0;
        void* state = engine->effectBank.StateFor(ref.type, ref.poolIndex);
        harken::InsertEffect built = harken::BuildEffect(ref.type, state);
        if (built.tailFrames != nullptr) {
            facts.tailFrames = built.tailFrames(state);
            facts.tailKnown = true;
        }
        const std::uint64_t handle =
            PackedMonitorEffectHandle(busIndex, slot);
        harken::ObserveMonitorEffect(handle, ref.generation, desc->effectId,
                             VN_ACTION_TERMINAL_NONE, facts);
    }
#endif
    return VN_OK;
}

VnResult ClearBusEffect(VnBusId busId, uint32_t slot) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallClearBusEffect).ObjectId(busId).U32(slot);
    if (slot >= engine->config.fxSlotsPerBus) {
        return VN_INVALID_ARG;
    }
    std::uint32_t busIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    if (engine->buses.PreviewEffectOwned(engine->buses.RefAt(busIndex))) return VN_IN_USE;
    if (engine->busEffects.Get(busIndex, slot).owner != 0) {
        return VN_IN_USE;
    }
    const std::uint32_t busGeneration =
        engine->buses.GenerationAt(busIndex);
    if (engine->effectParamTargets.ForeignClaimInSlot(
            harken::EffectParamTargetStore::Scope::Bus,
            static_cast<std::uint64_t>(busIndex), busGeneration, slot)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // A direct command carrying no logic-side state: admission is gated up
    // front and a refusal has no side effects. The cleared instance is
    // reclaimed via the retire path after the audio side releases the slot.
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeClearBusEffect;
    command.payload.clearBusEffect.busIndex = busIndex;
    command.payload.clearBusEffect.slot = slot;
    command.payload.clearBusEffect.busGeneration =
        engine->buses.GenerationAt(busIndex);
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const bool clearDynamicRoutes =
        engine->dynamicRoutes.HasTargetRoutes(busIndex, slot);
    std::uint32_t topologyPlanIndex = harken::kInvalidTopologyPlanIndex;
    std::uint32_t dynamicPlanIndex =
        harken::kInvalidDynamicRoutePlanIndex;
    std::optional<PreparedTopologyPublication> publication;
    if (clearDynamicRoutes) {
        engine->topologyPlans.DrainRetire();
        engine->dynamicRoutes.DrainAudioMessages();
        topologyPlanIndex = engine->topologyPlans.AcquireSparse(engine->busSendActive + 1);
        harken::ClearPairedInstallAckIdentity(*engine, topologyPlanIndex);
        dynamicPlanIndex = engine->dynamicRoutes.AcquirePlan();
        if (topologyPlanIndex == harken::kInvalidTopologyPlanIndex ||
            dynamicPlanIndex == harken::kInvalidDynamicRoutePlanIndex) {
            if (topologyPlanIndex != harken::kInvalidTopologyPlanIndex) {
                engine->topologyPlans.Recycle(topologyPlanIndex);
            }
            if (dynamicPlanIndex !=
                harken::kInvalidDynamicRoutePlanIndex) {
                engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
            }
            return VN_BACKPRESSURE;
        }
        if (!engine->dynamicRoutes.BuildPlanWithoutTarget(
                dynamicPlanIndex, busIndex, slot)) {
            engine->topologyPlans.Recycle(topologyPlanIndex);
            return VN_BACKPRESSURE;
        }
        publication.emplace(*engine, topologyPlanIndex, dynamicPlanIndex);
        FillPlan(*engine, topologyPlanIndex, nullptr, false, busIndex, slot);
    }
    command.payload.clearBusEffect.topologyPlanIndex =
        topologyPlanIndex;
    command.payload.clearBusEffect.dynamicRoutePlanIndex =
        dynamicPlanIndex;
    if (publication && !publication->PrepareEmbedded(command)) return VN_BACKPRESSURE;
    if (publication) publication->Publish();
    else if (!engine->PublishBusSettingCommand(command)) return VN_BACKPRESSURE;
    if (clearDynamicRoutes) engine->dynamicRoutes.CommitClearTarget(busIndex, slot);
    harken::EffectInstanceRef released{};
    const auto releasedIdentity = engine->busEffects.Get(busIndex, slot).identity;
    if (busIndex < engine->busOwnerCookies.size()) {
        released = engine->BusEffectRefs(busIndex)[slot];
    }
    if (busIndex < engine->busOwnerCookies.size()) {
        engine->busEffects.Set(busIndex, slot, {});
        engine->SetBusEffectRef(busIndex, slot, harken::EffectInstanceRef{});
    }
    if (released.generation != 0 && released.type != harken::kEffectTypeNone) {
        const std::uint64_t handle =
            PackedMonitorEffectHandle(busIndex, slot);
        harken::ObserveMonitorEffectRelease(handle, released.generation,
                                    releasedIdentity.effectId,
                                    VN_ACTION_TERMINAL_NONE);
    }
    engine->effectParamTargets.ClearSlot(
        harken::EffectParamTargetStore::Scope::Bus,
        static_cast<std::uint64_t>(busIndex), busGeneration, slot);
    return VN_OK;
}

static VnResult SetPreviewBusEffectControl(harken::Engine& engine, std::uint32_t busIndex,
    std::uint32_t slot, std::uint32_t parameter, float value, bool bypass) {
    const auto host = engine.buses.RefAt(busIndex);
    auto* state = engine.buses.PreviewEffectState(host);
    if (state == nullptr || !engine.buses.PreviewEffectOwned(host)) return VN_IN_USE;
    const auto& current = state->accepted[slot];
    if (current.effectType != VN_EFFECT_LIMITER || (!bypass && parameter >= 2)) return VN_INVALID_ARG;
    std::array<float, 2> parameters{current.ceilingDb, current.releaseMs};
    if (!bypass) parameters[parameter] = value;
    return harken::SetPreviewBusEffect(state->owner, engine.buses.IdAt(busIndex),
        current.effectId, VN_EFFECT_LIMITER, parameters.data(), parameters.size(),
        bypass ? parameter : static_cast<std::uint32_t>(current.bypass));
}

VnResult SetBusEffectParam(VnBusId busId, uint32_t slot, uint32_t paramIndex,
                              float value) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusEffectParam)
        .ObjectId(busId)
        .U32(slot)
        .U32(paramIndex)
        .F32(value);
    if (slot >= engine->config.fxSlotsPerBus) {
        return VN_INVALID_ARG;
    }
    if (!std::isfinite(value)) {
        return VN_INVALID_ARG;
    }
    std::uint32_t busIndex = engine->buses.FindIndex(busId);
    if (busIndex != harken::kInvalidBusIndex &&
        engine->buses.PreviewEffectOwned(engine->buses.RefAt(busIndex)))
        return SetPreviewBusEffectControl(*engine, busIndex, slot, paramIndex, value, false);
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    if (engine->busEffects.Get(busIndex, slot).owner != 0) {
        return VN_IN_USE;
    }
    // The installed type at this slot fixes the parameter's valid range, read
    // from the logic-side mirror (an empty slot has no parameterizable effect).
    if (busIndex >= engine->busOwnerCookies.size()) {
        return VN_INVALID_ARG;
    }
    const std::uint32_t type = engine->busEffects.Get(busIndex, slot).type;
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
            *engine, harken::EffectParamTargetStore::Scope::Bus,
            static_cast<std::uint64_t>(busIndex), slot, paramIndex, value,
            type, &command)) {
        return VN_INVALID_ARG;
    }
    if (engine->effectParamTargets.ForeignClaim(
            harken::EffectParamTargetStore::Scope::Bus,
            static_cast<std::uint64_t>(busIndex),
            engine->buses.GenerationAt(busIndex), slot, paramIndex)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // Interpose (see Vn_SetVoiceEffectParam): a bound bus parameter's direct set
    // retargets the base and defers to the fold+flush; unbound remains a single
    // direct emit.
    if (engine->bindings.HasEffectParamBinding(
            harken::EffectParamTargetStore::Scope::Bus,
            static_cast<std::uint64_t>(busIndex), slot, paramIndex, type)) {
        engine->effectParamTargets.NoteDirectBound(
            harken::EffectParamTargetStore::Scope::Bus,
            static_cast<std::uint64_t>(busIndex), slot, paramIndex, value);
        return VN_OK;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!engine->PublishBusSettingCommand(command)) return VN_BACKPRESSURE;
    // Commit the direct base only after cold preparation and publication.
    engine->effectParamTargets.NoteDirect(
        harken::EffectParamTargetStore::Scope::Bus,
        static_cast<std::uint64_t>(busIndex), slot, paramIndex, value, value);
    return VN_OK;
}

VnResult SetBusEffectBypass(VnBusId busId, uint32_t slot,
                               uint32_t bypass01) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusEffectBypass)
        .ObjectId(busId)
        .U32(slot)
        .U32(bypass01);
    if (bypass01 > 1u) {
        return VN_INVALID_ARG;
    }
    if (slot >= engine->config.fxSlotsPerBus) {
        return VN_INVALID_ARG;
    }
    std::uint32_t busIndex = engine->buses.FindIndex(busId);
    if (busIndex != harken::kInvalidBusIndex &&
        engine->buses.PreviewEffectOwned(engine->buses.RefAt(busIndex)))
        return SetPreviewBusEffectControl(*engine, busIndex, slot, bypass01, 0, true);
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    if (engine->busEffects.Get(busIndex, slot).owner != 0) {
        return VN_IN_USE;
    }
    // Per-slot bypass is independent of an installed effect: a slot bypassed
    // while empty stays bypassed when an effect is later installed into it.
    // Logic mirrors the last committed target so install can copy it.
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetBusEffectBypass;
    command.payload.setBusEffectBypass.busIndex = busIndex;
    command.payload.setBusEffectBypass.slot = slot;
    command.payload.setBusEffectBypass.bypass = bypass01;
    command.payload.setBusEffectBypass.busGeneration =
        engine->buses.GenerationAt(busIndex);
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!engine->PublishBusSettingCommand(command)) return VN_BACKPRESSURE;
    if (busIndex < engine->busEffectSlotBypass.size()) {
        engine->SetBusEffectBypass(busIndex, slot, static_cast<std::uint8_t>(bypass01));
    }
#if HARKEN_ENGINE_DEV
    if (busIndex < engine->busOwnerCookies.size()) {
        const harken::EffectInstanceRef& ref =
            engine->BusEffectRefs(busIndex)[slot];
        if (ref.generation != 0 && ref.type != harken::kEffectTypeNone) {
            harken::MonitorEffectFacts facts{};
            facts.bypass01 = bypass01;
            facts.latencyFrames = 0;
            void* state = engine->effectBank.StateFor(ref.type, ref.poolIndex);
            harken::InsertEffect built = harken::BuildEffect(ref.type, state);
            if (built.tailFrames != nullptr) {
                facts.tailFrames = built.tailFrames(state);
                facts.tailKnown = true;
            }
            const std::uint64_t handle =
                PackedMonitorEffectHandle(busIndex, slot);
            harken::ObserveMonitorEffect(handle, ref.generation,
                                 engine->busEffects.Get(busIndex, slot).identity.effectId,
                                 VN_ACTION_TERMINAL_NONE, facts);
        }
    }
#endif
    return VN_OK;
}

VnResult ResetBusEffect(VnBusId busId, uint32_t effectSlot,
                           VnEffectType expectedEffectType) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallResetBusEffect)
        .ObjectId(busId)
        .U32(effectSlot)
        .U32(expectedEffectType);
    if (effectSlot >= engine->config.fxSlotsPerBus ||
        expectedEffectType != VN_EFFECT_COMPRESSOR) {
        return VN_INVALID_ARG;
    }
    std::uint32_t busIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    if (engine->busEffects.Get(busIndex, effectSlot).owner != 0) {
        return VN_IN_USE;
    }
    if (busIndex >= engine->busOwnerCookies.size() ||
        engine->busEffects.Get(busIndex, effectSlot).type !=
            expectedEffectType) {
        return VN_INVALID_ARG;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetBusEffectBypass;
    command.payload.setBusEffectBypass.busIndex = busIndex;
    command.payload.setBusEffectBypass.slot = effectSlot;
    command.payload.setBusEffectBypass.action = harken::kEffectActionReset;
    command.payload.setBusEffectBypass.expectedEffectType =
        expectedEffectType;
    command.payload.setBusEffectBypass.busGeneration =
        engine->buses.GenerationAt(busIndex);
    if (!engine->PublishBusSettingCommand(command)) return VN_BACKPRESSURE;
    return VN_OK;
}

VnResult SetBusEffectDynamicRoute(
    VnBusId targetBusId, uint32_t effectSlot, uint32_t routeSlot,
    const VnEffectDynamicRouteDesc* desc) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    harken::TraceCallScribe routeTrace =
        TraceStateful(engine, harken::kTraceCallSetBusEffectDynamicRoute);
    routeTrace.ObjectId(targetBusId)
        .U32(effectSlot)
        .U32(routeSlot)
        .EffectDynamicRouteDesc(desc);

    // Shape and scalar checks precede every identity lookup.
    if (desc == nullptr || desc->structSize != sizeof(*desc) ||
        desc->reserved0 != 0 || desc->reserved1 != 0 ||
        routeSlot >= harken::kDynamicRouteSlotsPerEffect ||
        desc->signalForm != VN_DYNAMIC_SIGNAL_RAW_AUDIO ||
        (desc->sourceKind != VN_DYNAMIC_SOURCE_BUS &&
         desc->sourceKind != VN_DYNAMIC_SOURCE_VOICE) ||
        !std::isfinite(desc->levelDb) || desc->levelDb < -96.0f ||
        desc->levelDb > 24.0f ||
        desc->expectedEffectType != VN_EFFECT_COMPRESSOR) {
        return VN_INVALID_ARG;
    }
    if ((desc->sourceKind == VN_DYNAMIC_SOURCE_BUS &&
         (desc->tap > VN_DYNAMIC_TAP_BUS_POST_FADER ||
          desc->sourceVoiceHandle != 0)) ||
        (desc->sourceKind == VN_DYNAMIC_SOURCE_VOICE &&
         (desc->tap != VN_DYNAMIC_TAP_VOICE_POST_GAIN_PRE_SPATIAL ||
          !harken::IsNull(desc->sourceId)))) {
        return VN_INVALID_ARG;
    }
    if (effectSlot >= engine->config.fxSlotsPerBus) {
        return VN_INVALID_ARG;
    }

    std::uint32_t targetBusIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, targetBusId, targetBusIndex);
    if (mutableBus != VN_OK) return mutableBus;

    harken::DynamicRouteDefinition candidate{};
    candidate.targetBusId = targetBusId;
    candidate.targetBusIndex = targetBusIndex;
    candidate.targetEffectType = desc->expectedEffectType;
    candidate.effectSlot = effectSlot;
    candidate.routeSlot = routeSlot;
    candidate.signalForm = desc->signalForm;
    candidate.sourceKind = desc->sourceKind;
    candidate.tap = desc->tap;
    candidate.sourceId = desc->sourceId;
    candidate.sourceVoiceHandle = desc->sourceVoiceHandle;
    candidate.levelDb = desc->levelDb;
    candidate.levelLinear =
        desc->levelDb == 0.0f
            ? 1.0f
            : std::pow(10.0f, desc->levelDb / 20.0f);
    candidate.ownerKind = VN_DYNAMIC_ROUTE_OWNER_CALLER;

    if (desc->sourceKind == VN_DYNAMIC_SOURCE_BUS) {
        candidate.sourceIndex = engine->buses.FindIndex(desc->sourceId);
        if (candidate.sourceIndex == harken::kInvalidBusIndex) {
            return VN_UNKNOWN_ID;
        }
    } else {
        const harken::VoiceLedger::Resolved source =
            engine->ledger.Classify(
                desc->sourceVoiceHandle);
        if (source.kind != harken::VoiceLedger::HandleKind::Live) {
            return VN_STALE_HANDLE;
        }
        const VnResult live = engine->voices.CheckLive(source.renderHandle);
        if (live != VN_OK) {
            return live;
        }
        candidate.sourceIndex =
            static_cast<std::uint32_t>(desc->sourceVoiceHandle);
        candidate.sourceGeneration =
            static_cast<std::uint32_t>(desc->sourceVoiceHandle >> 32);
    }

    // Capability and host guard follows identity validation.
    if (targetBusIndex >= engine->busOwnerCookies.size() ||
        engine->busEffects.Get(targetBusIndex, effectSlot).type !=
            VN_EFFECT_COMPRESSOR) {
        return VN_INVALID_ARG;
    }
    if (candidate.sourceKind == VN_DYNAMIC_SOURCE_BUS &&
        candidate.sourceIndex == targetBusIndex) {
        engine->dynamicRoutes.NoteRouteOrderRefusal();
        return VN_DYNAMIC_ROUTE_ORDER;
    }

    const harken::DynamicRouteDefinition* existing =
        engine->dynamicRoutes.Find(targetBusId, effectSlot, routeSlot);
    if (existing != nullptr && existing->ownerCookie != 0) {
        return VN_IN_USE;
    }
    if (existing != nullptr && existing->signalForm == candidate.signalForm &&
        existing->sourceKind == candidate.sourceKind &&
        existing->tap == candidate.tap &&
        existing->sourceId == candidate.sourceId &&
        existing->sourceVoiceHandle == candidate.sourceVoiceHandle &&
        existing->sourceIndex == candidate.sourceIndex &&
        existing->sourceGeneration == candidate.sourceGeneration &&
        existing->levelDb == candidate.levelDb &&
        existing->targetEffectType == candidate.targetEffectType) {
        return VN_OK;
    }

    bool newRouteSlot = existing == nullptr;
    if (existing != nullptr) {
        candidate.tableIndex = existing->tableIndex;
        candidate.generation = existing->generation;
        candidate.revision = existing->revision + 1;
    } else {
        if (!engine->dynamicRoutes.AllocateRouteSlot(
                &candidate.tableIndex)) {
            engine->dynamicRoutes.NoteRouteRefusal();
            return VN_NO_DYNAMIC_ROUTE;
        }
        candidate.generation =
            engine->dynamicRoutes.NextRouteGeneration(candidate.tableIndex);
        candidate.revision = 1;
    }
    candidate.armFirstBlock =
        candidate.sourceKind == VN_DYNAMIC_SOURCE_VOICE &&
        (existing == nullptr ||
         existing->sourceKind != candidate.sourceKind ||
         existing->sourceId != candidate.sourceId ||
         existing->sourceVoiceHandle != candidate.sourceVoiceHandle ||
         existing->tap != candidate.tap);

    // Combined graph checks precede every tap, plan, and queue reservation.
    if (candidate.sourceKind == VN_DYNAMIC_SOURCE_BUS &&
        DynamicInfluenceReaches(*engine, candidate.targetBusIndex,
                              candidate.sourceIndex, &candidate)) {
        if (newRouteSlot) {
            engine->dynamicRoutes.ReleaseUncommittedRouteSlot(
                candidate.tableIndex);
        }
        engine->dynamicRoutes.NoteRouteCycle();
        return VN_DYNAMIC_ROUTE_CYCLE;
    }
    if (!TopoSortBuses(*engine, harken::kInvalidBusIndex,
                       harken::kInvalidBusIndex, nullptr,
                       harken::kInvalidBusIndex, harken::kInvalidBusIndex,
                       nullptr, &candidate, false)) {
        if (newRouteSlot) {
            engine->dynamicRoutes.ReleaseUncommittedRouteSlot(
                candidate.tableIndex);
        }
        engine->dynamicRoutes.NoteRouteCycle();
        return VN_DYNAMIC_ROUTE_CYCLE;
    }

    if (!engine->dynamicRoutes.AcquireRouteTap(candidate)) {
        if (newRouteSlot) {
            engine->dynamicRoutes.ReleaseUncommittedRouteSlot(
                candidate.tableIndex);
        }
        engine->dynamicRoutes.NoteRouteRefusal();
        return VN_NO_DYNAMIC_ROUTE;
    }

    engine->topologyPlans.DrainRetire();
    engine->dynamicRoutes.DrainAudioMessages();
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        engine->dynamicRoutes.ReleaseRouteTap(candidate);
        if (newRouteSlot) {
            engine->dynamicRoutes.ReleaseUncommittedRouteSlot(
                candidate.tableIndex);
        }
        return VN_BACKPRESSURE;
    }
    const std::uint32_t topologyPlanIndex =
        engine->topologyPlans.AcquireSparse(engine->busSendActive + 1);
    harken::ClearPairedInstallAckIdentity(*engine, topologyPlanIndex);
    const std::uint32_t dynamicPlanIndex =
        engine->dynamicRoutes.AcquirePlan();
    if (topologyPlanIndex == harken::kInvalidTopologyPlanIndex ||
        dynamicPlanIndex == harken::kInvalidDynamicRoutePlanIndex) {
        if (topologyPlanIndex != harken::kInvalidTopologyPlanIndex) {
            engine->topologyPlans.Recycle(topologyPlanIndex);
        }
        if (dynamicPlanIndex != harken::kInvalidDynamicRoutePlanIndex) {
            engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
        }
        engine->dynamicRoutes.ReleaseRouteTap(candidate);
        if (newRouteSlot) {
            engine->dynamicRoutes.ReleaseUncommittedRouteSlot(
                candidate.tableIndex);
        }
        return VN_BACKPRESSURE;
    }
    candidate.pendingPlanRevision =
        engine->dynamicRoutes.PlanRevision(dynamicPlanIndex);
    if (!engine->dynamicRoutes.BuildPlan(dynamicPlanIndex, &candidate,
                                         false)) {
        engine->topologyPlans.Recycle(topologyPlanIndex);
        engine->dynamicRoutes.ReleaseRouteTap(candidate);
        if (newRouteSlot) {
            engine->dynamicRoutes.ReleaseUncommittedRouteSlot(
                candidate.tableIndex);
        }
        return VN_BACKPRESSURE;
    }
    PreparedTopologyPublication publication(*engine, topologyPlanIndex);
    try {
        FillPlan(*engine, topologyPlanIndex, &candidate, false);
        if (!publication.Prepare({}, dynamicPlanIndex)) {
            engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
        engine->dynamicRoutes.ReleaseRouteTap(candidate);
        if (newRouteSlot) engine->dynamicRoutes.ReleaseUncommittedRouteSlot(candidate.tableIndex);
            return VN_BACKPRESSURE;
        }
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
        engine->dynamicRoutes.ReleaseRouteTap(candidate);
        if (newRouteSlot) engine->dynamicRoutes.ReleaseUncommittedRouteSlot(candidate.tableIndex);
        throw;
    }
    engine->dynamicRoutes.CommitSet(candidate);
    publication.Publish();
    return VN_OK;
}

VnResult ClearBusEffectDynamicRoute(
    VnBusId targetBusId, uint32_t effectSlot, uint32_t routeSlot,
    VnEffectType expectedEffectType) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallClearBusEffectDynamicRoute)
        .ObjectId(targetBusId)
        .U32(effectSlot)
        .U32(routeSlot)
        .U32(expectedEffectType);
    if (effectSlot >= engine->config.fxSlotsPerBus ||
        routeSlot >= harken::kDynamicRouteSlotsPerEffect ||
        expectedEffectType != VN_EFFECT_COMPRESSOR) {
        return VN_INVALID_ARG;
    }
    std::uint32_t targetBusIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, targetBusId, targetBusIndex);
    if (mutableBus != VN_OK) return mutableBus;
    if (targetBusIndex >= engine->busOwnerCookies.size() ||
        engine->busEffects.Get(targetBusIndex, effectSlot).type !=
            expectedEffectType) {
        return VN_INVALID_ARG;
    }
    const harken::DynamicRouteDefinition* existing =
        engine->dynamicRoutes.Find(targetBusId, effectSlot, routeSlot);
    if (existing == nullptr) {
        return VN_OK;
    }
    if (existing->ownerCookie != 0) {
        return VN_IN_USE;
    }
    const harken::DynamicRouteDefinition removal = *existing;

    engine->topologyPlans.DrainRetire();
    engine->dynamicRoutes.DrainAudioMessages();
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const std::uint32_t topologyPlanIndex =
        engine->topologyPlans.AcquireSparse(engine->busSendActive + 1);
    harken::ClearPairedInstallAckIdentity(*engine, topologyPlanIndex);
    const std::uint32_t dynamicPlanIndex =
        engine->dynamicRoutes.AcquirePlan();
    if (topologyPlanIndex == harken::kInvalidTopologyPlanIndex ||
        dynamicPlanIndex == harken::kInvalidDynamicRoutePlanIndex) {
        if (topologyPlanIndex != harken::kInvalidTopologyPlanIndex) {
            engine->topologyPlans.Recycle(topologyPlanIndex);
        }
        if (dynamicPlanIndex != harken::kInvalidDynamicRoutePlanIndex) {
            engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
        }
        return VN_BACKPRESSURE;
    }
    if (!engine->dynamicRoutes.BuildPlan(dynamicPlanIndex, &removal, true)) {
        engine->topologyPlans.Recycle(topologyPlanIndex);
        return VN_BACKPRESSURE;
    }
    PreparedTopologyPublication publication(*engine, topologyPlanIndex);
    try {
        FillPlan(*engine, topologyPlanIndex, &removal, true);
        if (!publication.Prepare({}, dynamicPlanIndex)) {
            engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
            return VN_BACKPRESSURE;
        }
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
        throw;
    }
    engine->dynamicRoutes.CommitClear(removal.tableIndex,
        engine->dynamicRoutes.PlanRevision(dynamicPlanIndex));
    publication.Publish();
    return VN_OK;
}

} // namespace harken_api::BusEffects
