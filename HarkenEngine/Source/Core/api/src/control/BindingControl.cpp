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
#include "BindingPublication.h"
#include "VoiceBindings.h"

namespace harken_api {}
using namespace harken_api;

namespace harken {
// --- engine-session entries of the binding seam. The public verbs
// surface these one for one: the C entry
// points at the header tail unpack their descriptors and forward here, so
// semantics, validation order, and result codes live in this layer. ---

VnResult RegisterBinding(Engine& engine, BindingId id,
                         VnVariableId variableId, std::uint32_t scopeKind,
                         std::uint32_t targetId, const CurvePoint* points,
                         const CurveHandlePair* handles,
                         std::uint32_t pointCount,
                         std::uint32_t transitionMs,
                         std::uint64_t ownerCookie) {
    // Registration has no audible side effect: it touches the definition
    // pool only, never a voice, a bus, or the command queue. The owner
    // cookie stamps provenance (0 = caller; the pack apply paths pass
    // their handle so later unwinds can tell their entries from same-id
    // caller re-registrations).
    return engine.bindings.RegisterBinding(id, variableId, scopeKind,
                                           targetId, points, handles,
                                           pointCount, transitionMs,
                                           &engine.logicLogRing, ownerCookie);
}

VnResult UnregisterBindingImpl(Engine& engine, BindingId id,
                               VnPackHandle ignoredRecipeOwner) {
    if (engine.bindings.Find(id) == nullptr) {
        return VN_UNKNOWN_ID;
    }
    // Section 5.4: refused while ANY reference exists — attachments, live
    // voice instances, parked identity holders, or pending-start pinned
    // sets (parked and pending logical voices hold live instances,
    // sections 5.6/5.7). Detach first; no hidden cascade.
    if (engine.bindings.AnyAttachmentOf(id)) {
        return VN_IN_USE;
    }
    bool recipeReferenced = false;
    engine.logicPacks.ForEachRecord(
        [id, ignoredRecipeOwner,
         &recipeReferenced](const PackLogicRecord& record) {
            if (ignoredRecipeOwner != 0 &&
                record.handle == ignoredRecipeOwner) {
                return;
            }
            for (const PackLogicImage::VoiceRecipe& recipe :
                 record.voiceRecipes) {
                for (VnBindingId recipeBinding : recipe.Bindings()) {
                    if (recipeBinding == id) {
                        recipeReferenced = true;
                        return;
                    }
                }
            }
        });
    if (recipeReferenced) {
        return VN_IN_USE;
    }
    bool referenced = false;
    engine.params.ForEachInstanceOf(id, [&](VnVoiceHandle render) {
        if (engine.voices.IsAlive(render)) {
            referenced = true;
        }
    });
    // A voice-effect apply instance (effect-parameter scope) references the
    // definition just as a built-in instance does; unregister is refused while
    // one exists, or a recycled definition slot could be driven by a stale
    // instance (section 5.4 extended to the effect-parameter instance layer). A
    // parked voice's instances keep their slots as a held reservation, so they
    // are caught by this same scan (no separate parked-id list): a parked
    // instance is an unconditional reference (its render handle no longer
    // resolves), a live one while its render identity is alive.
    engine.bindings.ForEachVoiceEffectInstanceOf(
        id, [&](VnVoiceHandle render, bool parked) {
            if (parked || engine.voices.IsAlive(render)) {
                referenced = true;
            }
        });
    if (referenced) {
        return VN_IN_USE;
    }
    for (const ParkRecord& rec : engine.parkRecords) {
        if (!rec.active) {
            continue;
        }
        for (const ParamSystem::InstanceState& inst : rec.bindingInstances) {
            if (inst.definitionId == id) {
                return VN_IN_USE;
            }
        }
    }
    for (const PendingStartRecord& rec : engine.pendingStarts) {
        if (!rec.active) {
            continue;
        }
        for (std::uint32_t i = 0; i < rec.pinnedBindingCount; ++i) {
            if (rec.pinnedBindings[i].bindingId == id) {
                return VN_IN_USE;
            }
        }
    }
    const VnResult result = engine.bindings.UnregisterBinding(id);
    if (result == VN_OK) {
        // Only inert leftovers (dead voices awaiting slot reuse) can
        // remain; removing them keeps the recycled definition slot
        // unreadable through stale instances.
        engine.params.PurgeInstancesOf(id);
        engine.bindings.PurgeVoiceEffectInstancesOf(id);
    }
    return result;
}

VnResult UnregisterBinding(Engine& engine, BindingId id) {
    return UnregisterBindingImpl(engine, id, 0);
}

VnResult UnregisterPackBinding(Engine& engine, BindingId id,
                               VnPackHandle owner) {
    if (owner == 0 || engine.bindings.DefinitionOwnerOf(id) != owner) {
        return VN_IN_USE;
    }
    return UnregisterBindingImpl(engine, id, owner);
}

VnResult ReplaceBinding(Engine& engine, BindingId id, VnVariableId variableId,
                        std::uint32_t scopeKind, std::uint32_t targetId,
                        const CurvePoint* points,
                        const CurveHandlePair* handles,
                        std::uint32_t pointCount,
                        std::uint32_t transitionMs) {
    BindingTable::PreparedDefinitionToken prepared;
    const VnResult valid = engine.bindings.PrepareReplaceDefinition(
        id, variableId, scopeKind, targetId, points, handles, pointCount,
        transitionMs, &prepared);
    if (valid != VN_OK) {
        return valid;
    }
    const BindingTable::Definition* definition = engine.bindings.Find(id);
    if (definition != nullptr && definition->scopeKind == kTargetScopeVoice &&
        definition->targetId == kTargetVoicePitch &&
        ::BindingReplaceTouchesGuardedVoice(engine, id)) {
        engine.commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    engine.bindings.CommitPreparedDefinition(&prepared);
    return VN_OK;
}

bool VariableConsumerBlocked(const Engine& engine,
                             VnVariableId variableId) noexcept {
    return engine.variables.BlocksVariableConsumer(variableId);
}

bool HasPendingBusPublicationTarget(const Engine& engine, const BusPublicationTarget& key,
    const PackPendingRevision* skip = nullptr) noexcept {
    for (const auto& pending : engine.logicPacks.pending) {
        if (&pending != skip && std::binary_search(pending.publicationTargets.begin(),
                pending.publicationTargets.end(), key)) return true;
    }
    return false;
}

// The pending directory owns future demand. Count its union with live targets,
// including the generation that will receive each pending publication.
std::uint64_t BusPublicationUnionCount(const Engine& engine,
    const PackPendingRevision* skip,
    std::span<const BusPublicationTarget> extra) noexcept {
    std::uint64_t count = engine.bindings.Dependencies().BusPublicationTargetCount();
    for (const auto& pending : engine.logicPacks.pending) {
        if (&pending == skip) continue;
        for (const auto& key : pending.publicationTargets) {
            if (engine.bindings.Dependencies().HasBusPublicationTarget(key)) continue;
            bool earlier = false;
            for (const auto& prior : engine.logicPacks.pending) {
                if (&prior == &pending) break;
                if (&prior != skip && std::binary_search(prior.publicationTargets.begin(),
                        prior.publicationTargets.end(), key)) { earlier = true; break; }
            }
            if (!earlier) ++count;
        }
    }
    for (const auto& key : extra)
        if (!engine.bindings.Dependencies().HasBusPublicationTarget(key) && !HasPendingBusPublicationTarget(engine, key, skip)) ++count;
    return count;
}

VnResult AttachBinding(Engine& engine, BindingId id, std::uint32_t scopeKind,
                       VnObjectId objectId) {
    std::uint32_t busIndex = 0;
    if (scopeKind == kTargetScopeBus ||
        scopeKind == VN_TARGET_SCOPE_BUS_EFFECT_PARAM) {
        busIndex = engine.buses.FindIndex(objectId);
        if (busIndex == kInvalidBusIndex) {
            return VN_UNKNOWN_ID;
        }
    } else if (scopeKind == kTargetScopeVoice) {
        if (engine.registry.CookieOf(objectId) == 0) {
            bool knownHost = false;
            const auto world = engine.variables.CurrentPlayableWorld();
            for (std::uint32_t i = 0; !knownHost && i < world.propertyCount; ++i)
                knownHost = world.properties[i].stableId == objectId;
            if (!knownHost) {
                return VN_UNKNOWN_ID;
            }
        }
    } else {
        // Unsupported scope refused, never guessed. VN_TARGET_SCOPE_VOICE_-
        // EFFECT_PARAM lands here too: a voice-effect binding attaches to a
        // LIVE voice via Vn_ApplyVoiceBinding, not to a playable id — no
        // playable-id attach path exists for it.
        return VN_INVALID_ARG;
    }
    // A bus-effect binding attaches only to a slot that already holds the
    // matching effect type and a bindable parameter: an empty slot, a
    // mismatched installed type, or a slot beyond the bus's fx slots is refused
    // VN_INVALID_ARG with zero side effects (no dormant bind-before-install on
    // the live path). The fold-time type recheck remains as defense in depth.
    if (scopeKind == VN_TARGET_SCOPE_BUS_EFFECT_PARAM) {
        const BindingTable::Definition* def = engine.bindings.Find(id);
        if (def == nullptr) {
            return VN_UNKNOWN_ID;
        }
        if (engine.buses.PreviewEffectOwned(engine.buses.RefAt(busIndex))) return VN_IN_USE;
        if (!engine.effectParamTargets.CanBind(
                EffectParamTargetStore::Scope::Bus, busIndex,
                UnpackEffectParamLocator(def->targetId))) {
            return VN_INVALID_ARG;
        }
    }
    // Section 10.4: every attach runs the publication-capacity check.
    // The pure precheck keeps the ordering side-effect-free: only an
    // otherwise-admissible attach consumes worst-case growth, so a pool
    // or validation refusal never needs a capacity undo.
    const VnResult pre = engine.bindings.CanAttach(id, scopeKind, objectId);
    const auto targetGeneration =
        scopeKind == kTargetScopeBus || scopeKind == VN_TARGET_SCOPE_BUS_EFFECT_PARAM
            ? engine.buses.GenerationAt(busIndex) : 0u;
    if (pre != VN_OK) {
        // Re-route through attach so a pool-full refusal logs the
        // pool-naming record exactly once.
        return engine.bindings.Attach(id, scopeKind, objectId, busIndex,
                                      &engine.logicLogRing, 0, targetGeneration);
    }
    const BindingTable::Definition* definition = engine.bindings.Find(id);
    if (definition != nullptr &&
        definition->sourceKind == BindingSourceKind::Variable &&
        VariableConsumerBlocked(engine, definition->variableId)) {
        engine.commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // Effect-parameter bindings emit on their own command path (opcodes 14/22
    // via the update's fold+flush), not through the property publisher's
    // transaction, so they do not consume its section-10.4 worst-case budget.
    if (scopeKind == kTargetScopeVoice) {
        const auto count = engine.bindings.VoiceAttachmentCount(objectId);
        if (count == UINT32_MAX) return VN_OUT_OF_MEMORY;
        const std::pair<VnObjectId, std::uint32_t> demand{objectId, count + 1u};
        const auto prepared = engine.PrepareNativeBindingGrowth({&demand, 1});
        if (prepared != VN_OK) return prepared;
    }
    const BusPublicationTarget publication{busIndex, targetGeneration, definition->targetId};
    const bool usesPublisher = scopeKind == kTargetScopeBus && definition->sourceKind == BindingSourceKind::Variable &&
        !engine.bindings.Dependencies().HasBusPublicationTarget(publication) &&
        !HasPendingBusPublicationTarget(engine, publication);
    if (scopeKind == kTargetScopeBus && definition != nullptr &&
        !engine.busTargets.PrepareActivity(busIndex, definition->targetId)) {
        return VN_BACKPRESSURE;
    }
    if (usesPublisher &&
        !engine.propertyPublisher.TryGrowWorstCase(1, &engine.logicLogRing)) {
        return VN_INVALID_CONFIG;
    }
    const VnResult result = engine.bindings.Attach(
        id, scopeKind, objectId, busIndex, &engine.logicLogRing, 0, targetGeneration);
    if (result != VN_OK) {
        if (usesPublisher) {
            engine.propertyPublisher.ShrinkWorstCase(1); // defensive undo
        }
    } else if (scopeKind == kTargetScopeBus) {
        // The control graph grew: the next update's loop scan refreshes
        // the section-11.5 freeze marks against the new wiring.
    }
    return result;
}

VnResult DetachBinding(Engine& engine, BindingId id, std::uint32_t scopeKind,
                       VnObjectId objectId) {
    // A departing BUS contribution marks its target in the store (ramping
    // back to neutral over the definition's transitionMs at the next
    // publication); detaching also shrinks the control graph, so the next
    // update rescans the section-11.5 freeze marks.
    const auto* attachment = engine.bindings.FindAttachment(id, scopeKind, objectId);
    if (attachment == nullptr) {
        return VN_UNKNOWN_ID;
    }
    const BindingTable::Definition* definition = engine.bindings.Find(id);
    if (scopeKind == kTargetScopeVoice && definition != nullptr &&
        definition->targetId == kTargetVoicePitch &&
        ::BindingDetachTouchesGuardedVoice(engine, id, objectId)) {
        engine.commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const bool usesPublisher = scopeKind == kTargetScopeBus && definition != nullptr &&
        definition->sourceKind == BindingSourceKind::Variable;
    const BusPublicationTarget publication{attachment->busIndex, attachment->targetGeneration,
                                           definition == nullptr ? UINT32_MAX : definition->targetId};
    const VnResult result =
        engine.bindings.Detach(id, scopeKind, objectId, &engine.busTargets);
    if (result != VN_OK) {
        return result;
    }
    // Symmetric with AttachBinding: effect-parameter attachments never grew the
    // publisher's worst-case budget, so their detach must not shrink it.
    if (usesPublisher && !engine.bindings.Dependencies().HasBusPublicationTarget(publication) &&
        !HasPendingBusPublicationTarget(engine, publication)) {
        engine.propertyPublisher.ShrinkWorstCase(1);
    }
    if (scopeKind == kTargetScopeVoice) {
        // Section 5.3: detach stops future instantiation AND neutralizes
        // the live instances born from this attachment (their
        // contribution ramps to neutral with the definition's
        // transitionMs; the slots free when their voices end). Parked
        // logical voices hold live instances, so their identity lists
        // shed the attachment too; pending-start pinned sets are
        // deliberately NOT altered (section 5.7 — an already-resolved
        // queued play keeps its resolved set).
        engine.params.NeutralizeInstancesOf(id, objectId);
        for (ParkRecord& rec : engine.parkRecords) {
            if (!rec.active) {
                continue;
            }
            for (std::size_t i = rec.bindingInstances.size(); i-- > 0;) {
                const ParamSystem::InstanceState& inst =
                    rec.bindingInstances[i];
                if (inst.definitionId == id && !inst.viaApply &&
                    inst.attachmentObjectId == objectId) {
                    rec.bindingInstances.erase(rec.bindingInstances.begin() +
                                               static_cast<std::ptrdiff_t>(i));
                }
            }
        }
    }
    return VN_OK;
}

bool PrepareVoiceBindings(Engine& engine,
    std::vector<ParamSystem::PreparedBindingToken>& preparations, std::size_t count) noexcept {
    try {
        if (count > preparations.capacity() && !engine.AllowNativeBackingAllocation()) return false;
        preparations.resize(count);
        for (auto& preparation : preparations)
            if (!preparation.IsPrepared() && !engine.params.PrepareBinding(&preparation)) return false;
        return true;
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return false;
    } catch (const std::length_error&) {
        return false;
    }
}

VnResult ApplyVoiceBinding(Engine& engine, VnVoiceHandle publicHandle,
                           BindingId id) {
    const BindingTable::Definition* def = engine.bindings.Find(id);
    if (def == nullptr) {
        return VN_UNKNOWN_ID;
    }
    const VoiceLedger::Resolved resolved =
        engine.ledger.Classify(publicHandle);
    // Voice-effect-parameter scope: apply to the live voice via the effect-
    // parameter instance layer (BindingTable), leaving ParamSystem's built-in
    // target instance layer untouched. The definition's locator names the fx
    // slot / parameter; slot/type/index liveness against the installed effect
    // is enforced by the store at fold time.
    if (def->scopeKind == VN_TARGET_SCOPE_VOICE_EFFECT_PARAM) {
        if (resolved.kind == VoiceLedger::HandleKind::Parked) {
            ParkRecord& rec = engine.parkRecords[resolved.ledgerSlot];
            const EffectParamLocator locator =
                UnpackEffectParamLocator(def->targetId);
            bool compatibleEffect = false;
            for (const CapturedEffect& effect : rec.effects) {
                if (effect.slot == locator.slot &&
                    effect.type == locator.effectType &&
                    locator.paramIndex <
                        EffectParamCount(effect.type)) {
                    compatibleEffect = true;
                    break;
                }
            }
            if (!compatibleEffect) {
                return VN_INVALID_ARG;
            }
            const VnResult pre =
                engine.bindings.CanApplyVoiceEffectInstance(
                    id, publicHandle, rec.parkedRenderHandle);
            if (pre == VN_OK &&
                def->sourceKind == BindingSourceKind::Variable &&
                VariableConsumerBlocked(engine, def->variableId)) {
                engine.commands.NoteBackpressure();
                return VN_BACKPRESSURE;
            }
            const VnResult applied =
                engine.bindings.ApplyVoiceEffectInstance(
                    id, publicHandle, rec.parkedRenderHandle,
                    &engine.logicLogRing, rec.stateEmitter);
            if (applied == VN_OK) {
                if (!engine.bindings.PrepareVoiceEffectInstancePark(rec.parkedRenderHandle)) {
                    (void)engine.bindings.ClearVoiceEffectInstance(rec.parkedRenderHandle, id);
                    return kResultNoBinding;
                }
                engine.bindings.ParkVoiceEffectInstances(
                    rec.parkedRenderHandle);
            }
            return applied;
        }
        if (resolved.kind != VoiceLedger::HandleKind::Live) {
            return VN_STALE_HANDLE;
        }
        const VnResult voiceLive =
            engine.voices.CheckLive(resolved.renderHandle);
        if (voiceLive != VN_OK) {
            return voiceLive;
        }
        // The effect must already be installed at the locator's slot with the
        // matching type and a bindable parameter: an empty slot, a mismatched
        // type, or a slot beyond fxSlotsPerVoice is refused VN_INVALID_ARG with
        // zero side effects (no dormant bind-before-install on the live path).
        if (!engine.effectParamTargets.CanBind(
                EffectParamTargetStore::Scope::Voice,
                resolved.renderHandle,
                UnpackEffectParamLocator(def->targetId))) {
            return VN_INVALID_ARG;
        }
        const VnResult pre = engine.bindings.CanApplyVoiceEffectInstance(
            id, publicHandle, resolved.renderHandle);
        if (pre == VN_OK &&
            def->sourceKind == BindingSourceKind::Variable &&
            VariableConsumerBlocked(engine, def->variableId)) {
            engine.commands.NoteBackpressure();
            return VN_BACKPRESSURE;
        }
        return engine.bindings.ApplyVoiceEffectInstance(
            id, publicHandle, resolved.renderHandle,
            &engine.logicLogRing, engine.params.EmitterHandleOf(resolved.renderHandle));
    }
    if (def->scopeKind != kTargetScopeVoice) {
        return VN_INVALID_ARG;
    }
    if (resolved.kind == VoiceLedger::HandleKind::Parked) {
        ParkRecord& rec = engine.parkRecords[resolved.ledgerSlot];
        for (const ParamSystem::InstanceState& instance :
             rec.bindingInstances) {
            if (instance.definitionId == id && instance.viaApply) {
                return VN_IN_USE;
            }
        }
        try { rec.bindingInstances.reserve(rec.bindingInstances.size() + 1u); }
        catch (...) {
            detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::BindingStorage);
            return VN_OUT_OF_MEMORY;
        }
        bool targetAlreadyOwned = false;
        for (const ParamSystem::BindingState& binding : rec.bindings) {
            if (binding.targetId == def->targetId) {
                targetAlreadyOwned = true;
                break;
            }
        }
        if (!targetAlreadyOwned) {
            for (const ParamSystem::InstanceState& instance :
                 rec.bindingInstances) {
                const BindingTable::Definition* existing =
                    engine.bindings.Find(instance.definitionId);
                if (existing != nullptr &&
                    existing->scopeKind == kTargetScopeVoice &&
                    existing->targetId == def->targetId) {
                    targetAlreadyOwned = true;
                    break;
                }
            }
        }
        if (def->sourceKind == BindingSourceKind::Variable &&
            VariableConsumerBlocked(engine, def->variableId)) {
            engine.commands.NoteBackpressure();
            return VN_BACKPRESSURE;
        }
        if (def->targetId == kTargetVoicePitch &&
            ::GuardCompletionMutation(engine, publicHandle) != VN_OK) {
            return VN_BACKPRESSURE;
        }
        if (!targetAlreadyOwned &&
            !engine.propertyPublisher.TryGrowWorstCase(
                1, &engine.logicLogRing)) {
            return VN_INVALID_CONFIG;
        }
        ParamSystem::InstanceState instance;
        instance.definitionId = id;
        instance.attachmentObjectId = {};
        instance.viaApply = true;
        rec.bindingInstances.push_back(instance);
        if (!targetAlreadyOwned) {
            ++rec.instanceReservedTargets;
        }
        return VN_OK;
    }
    if (resolved.kind != VoiceLedger::HandleKind::Live) {
        return VN_STALE_HANDLE;
    }
    const VnResult live = engine.voices.CheckLive(resolved.renderHandle);
    if (live != VN_OK) {
        return live;
    }
    const BindingDefinitionView view = engine.bindings.ViewOf(*def);
    const ParamSystem::InstanceBindResult pre =
        engine.params.CanBindVoiceInstance(view, resolved.renderHandle,
                                           /*attachmentObjectId=*/{},
                                           /*viaApply=*/true);
    if (pre != ParamSystem::InstanceBindResult::Ok) {
        switch (engine.params.BindVoiceInstance(
            view, resolved.renderHandle, /*attachmentObjectId=*/{},
            /*viaApply=*/true)) {
        case ParamSystem::InstanceBindResult::Duplicate:
            return VN_IN_USE;
        case ParamSystem::InstanceBindResult::CapacityRefused:
            return VN_INVALID_CONFIG;
        case ParamSystem::InstanceBindResult::SlotCeiling:
        case ParamSystem::InstanceBindResult::TableFull:
        default: {
            ++engine.bindingInstanceRefusedCount;
            LogRecord record{};
            record.level = VN_LOG_WARN;
            record.code = kLogCodeBindingPoolExhausted;
            record.arg0 = kBindingPoolVoiceInstances;
            record.arg1 = engine.params.BindingCapacity();
            engine.logicLogRing.Push(record);
            return kResultNoBinding;
        }
        }
    }
    if (pre == ParamSystem::InstanceBindResult::Ok &&
        def->sourceKind == BindingSourceKind::Variable &&
        VariableConsumerBlocked(engine, def->variableId)) {
        engine.commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    ParamSystem::PreparedBindingToken preparation;
    if (!engine.params.PrepareBinding(&preparation)) return VN_BACKPRESSURE;
    if (def->targetId == kTargetVoicePitch &&
        ::GuardCompletionMutation(engine, publicHandle) != VN_OK) {
        return VN_BACKPRESSURE;
    }
    switch (engine.params.BindVoiceInstance(view,
                                            resolved.renderHandle,
                                            /*attachmentObjectId=*/{},
                                            /*viaApply=*/true, &preparation)) {
    case ParamSystem::InstanceBindResult::Ok:
        return VN_OK;
    case ParamSystem::InstanceBindResult::Duplicate:
        return VN_IN_USE;
    case ParamSystem::InstanceBindResult::CapacityRefused:
        // The section-10.4 growth refusal already logged both numbers.
        return VN_INVALID_CONFIG;
    case ParamSystem::InstanceBindResult::SlotCeiling:
    case ParamSystem::InstanceBindResult::TableFull:
    default: {
        ++engine.bindingInstanceRefusedCount;
        LogRecord record{};
        record.level = VN_LOG_WARN;
        record.code = kLogCodeBindingPoolExhausted;
        record.arg0 = kBindingPoolVoiceInstances;
        record.arg1 = engine.params.BindingCapacity();
        engine.logicLogRing.Push(record);
        return kResultNoBinding;
    }
    }
}

VnResult ClearVoiceBinding(Engine& engine, VnVoiceHandle publicHandle,
                           BindingId id) {
    const VoiceLedger::Resolved resolved =
        engine.ledger.Classify(publicHandle);
    const BindingTable::Definition* def = engine.bindings.Find(id);
    if (resolved.kind == VoiceLedger::HandleKind::Parked) {
        ParkRecord& rec = engine.parkRecords[resolved.ledgerSlot];
        if (def != nullptr &&
            def->scopeKind == VN_TARGET_SCOPE_VOICE_EFFECT_PARAM) {
            return engine.bindings.ClearVoiceEffectInstance(
                       rec.parkedRenderHandle, id)
                       ? VN_OK
                       : VN_UNKNOWN_ID;
        }
        for (std::size_t i = 0; i < rec.bindingInstances.size(); ++i) {
            const ParamSystem::InstanceState& instance =
                rec.bindingInstances[i];
            if (instance.definitionId != id || !instance.viaApply) {
                continue;
            }
            const std::uint32_t targetId =
                def != nullptr ? def->targetId : UINT32_MAX;
            if (targetId == kTargetVoicePitch &&
                ::GuardCompletionMutation(engine, publicHandle) != VN_OK) {
                return VN_BACKPRESSURE;
            }
            rec.bindingInstances.erase(rec.bindingInstances.begin() +
                                       static_cast<std::ptrdiff_t>(i));
            if (targetId != UINT32_MAX) {
                bool targetStillOwned = false;
                for (const ParamSystem::BindingState& binding :
                     rec.bindings) {
                    if (binding.targetId == targetId) {
                        targetStillOwned = true;
                        break;
                    }
                }
                if (!targetStillOwned) {
                    for (const ParamSystem::InstanceState& remaining :
                         rec.bindingInstances) {
                        const BindingTable::Definition* existing =
                            engine.bindings.Find(
                                remaining.definitionId);
                        if (existing != nullptr &&
                            existing->scopeKind ==
                                kTargetScopeVoice &&
                            existing->targetId == targetId) {
                            targetStillOwned = true;
                            break;
                        }
                    }
                }
                if (!targetStillOwned &&
                    rec.instanceReservedTargets > 0) {
                    engine.propertyPublisher.ShrinkWorstCase(1);
                    --rec.instanceReservedTargets;
                }
            }
            return VN_OK;
        }
        return VN_UNKNOWN_ID;
    }
    if (resolved.kind != VoiceLedger::HandleKind::Live) {
        return VN_STALE_HANDLE;
    }
    const VnResult live = engine.voices.CheckLive(resolved.renderHandle);
    if (live != VN_OK) {
        return live;
    }
    // A voice-effect-parameter binding's instance lives in the effect-parameter
    // layer; its removal returns the parameter to its base at the next fold.
    if (def != nullptr &&
        def->scopeKind == VN_TARGET_SCOPE_VOICE_EFFECT_PARAM) {
        return engine.bindings.ClearVoiceEffectInstance(resolved.renderHandle, id)
                   ? VN_OK
                   : VN_UNKNOWN_ID;
    }
    if (def != nullptr && def->scopeKind == kTargetScopeVoice &&
        def->targetId == kTargetVoicePitch) {
        bool hasExactInstance = false;
        engine.params.ForEachInstance(
            [&](const ParamSystem::InstanceCaptureRow& row) {
                if (row.handle == resolved.renderHandle &&
                    row.definitionId == id && row.viaApply &&
                    !row.neutralized) {
                    hasExactInstance = true;
                }
            });
        if (!hasExactInstance) {
            return VN_UNKNOWN_ID;
        }
        if (::GuardCompletionMutation(engine, publicHandle) != VN_OK) {
            return VN_BACKPRESSURE;
        }
    }
    return engine.params.NeutralizeVoiceInstance(resolved.renderHandle, id)
               ? VN_OK
               : VN_UNKNOWN_ID;
}

} // namespace harken
