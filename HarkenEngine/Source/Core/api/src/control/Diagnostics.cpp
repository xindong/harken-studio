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

namespace harken_api {}
using namespace harken_api;

namespace harken {
// --- attribution capture (section 12): the two caller-buffer verbs. Both
// read logic-thread state only, never allocate, and share the buffer /
// truncation contract documented at the public header. ---

#if HARKEN_ENGINE_DEV
namespace {

// Shared buffer validation: requiredCount is mandatory (truncation
// reports through it); a sized buffer must exist and declare a known row
// vintage. Row shapes have a single vintage so far, so the check is an
// exact sizeof match — later vintages widen this the VnConfig way.
template <typename Row>
VnResult ValidateCaptureBuffer(const Row* out, std::uint32_t capacity,
                               const std::uint32_t* requiredCount) {
    if (requiredCount == nullptr) {
        return VN_INVALID_ARG;
    }
    if (capacity > 0 && (out == nullptr || out->structSize != sizeof(Row))) {
        return VN_INVALID_ARG;
    }
    return VN_OK;
}

// Books one capture truncation: counted, and flagged through the
// logic-side ring with the named code. requiredCount already reported
// the full need, so the call itself stays VN_OK.
} // namespace
void NoteCaptureTruncated(harken::Engine& engine, std::uint64_t surface,
                          std::uint64_t required) {
    ++engine.captureTruncationCount;
    harken::LogRecord record{};
    record.level = VN_LOG_WARN;
    record.code = harken::kLogCodeCaptureTruncated;
    record.arg0 = surface;
    record.arg1 = required;
    engine.logicLogRing.Push(record);
}
namespace {

// The value an untouched combine slot reports in a target row: the fold's
// no-op — 0 for the additive domains, the reduction's starting base for
// the min/max domains (a printed 0 would read as a hard filter clamp).
float UntouchedSlotValue(std::uint32_t scopeKind, std::uint32_t targetId,
                         float base) {
    const harken::TargetMeta* meta =
        harken::FindTargetMeta(scopeKind, targetId);
    if (meta == nullptr) {
        return 0.0f;
    }
    switch (meta->domain) {
    case harken::CombineDomain::AddDb:
    case harken::CombineDomain::AddCents:
    case harken::CombineDomain::Add:
    case harken::CombineDomain::AddLogHz:
    case harken::CombineDomain::AddLogQ:
        return 0.0f;
    case harken::CombineDomain::MinHz:
    case harken::CombineDomain::MaxHz:
    case harken::CombineDomain::Max:
        return base;
    }
    return 0.0f;
}

} // namespace

VnResult CapturePropertyTargets(Engine& engine, VnPropertyTargetInfo* out,
                                std::uint32_t capacity,
                                std::uint32_t* requiredCount) {
    const VnResult valid =
        ValidateCaptureBuffer(out, capacity, requiredCount);
    if (valid != VN_OK) {
        return valid;
    }
    std::uint32_t required = 0;
    const auto emit = [&](const VnPropertyTargetInfo& row) {
        if (required < capacity) {
            out[required] = row;
        }
        ++required;
    };
    // Bus rows first, dense (creation) index order x target id order. A
    // bus target is active when a combine slot is set, a publication
    // demand mark is pending, an attachment feeds it, or its committed
    // value sits off the neutral base (the quiescent -18 dB case the
    // capture exists to explain). Pack-authored mix lives in its own
    // slot and is not reported as apiDirectValue.
    const std::uint32_t busCount = engine.buses.BusCount();
    for (std::uint32_t bus = 0; bus < busCount; ++bus) {
        for (std::uint32_t t = 0; t < kBusTargetCount; ++t) {
            std::uint32_t feeders = 0;
            engine.bindings.ForEachBusAttachment(
                [&](const BindingTable::Attachment& a,
                    const BindingTable::Definition& def) {
                    if (a.busIndex == bus && def.targetId == t) {
                        ++feeders;
                    }
                });
            const TargetMeta* meta = FindTargetMeta(kTargetScopeBus, t);
            const float base = meta != nullptr ? meta->neutral : 0.0f;
            const bool authoredActive = engine.busTargets.SlotActive(
                bus, t, BusTargetStore::kSlotAuthoredIndex);
            const bool apiActive = engine.busTargets.SlotActive(
                bus, t, BusTargetStore::kSlotApiDirectIndex);
            const bool varActive = engine.busTargets.SlotActive(
                bus, t, BusTargetStore::kSlotVariableIndex);
            const bool pending =
                engine.busTargets.PendingPublication(bus, t) ||
                engine.variables.HasPendingWriteForBusTarget(engine.bindings,
                                                             bus, t);
            if (!authoredActive && !apiActive && !varActive && !pending &&
                feeders == 0 &&
                engine.busTargets.LastCommitted(bus, t) == base) {
                continue;
            }
            VnPropertyTargetInfo row{};
            row.structSize = sizeof(VnPropertyTargetInfo);
            row.scopeKind = VN_TARGET_SCOPE_BUS;
            row.objectId = engine.buses.IdAt(bus);
            row.targetId = t;
            row.pendingPublication = pending ? 1u : 0u;
            row.base = base;
            row.apiDirectValue =
                apiActive ? engine.busTargets.SlotValue(
                                bus, t, BusTargetStore::kSlotApiDirectIndex)
                          : UntouchedSlotValue(kTargetScopeBus, t, base);
            row.variableValue =
                varActive ? engine.busTargets.SlotValue(
                                bus, t, BusTargetStore::kSlotVariableIndex)
                          : UntouchedSlotValue(kTargetScopeBus, t, base);
            row.finalValue = engine.busTargets.Reduce(bus, t);
            row.activeBindingCount = feeders;
            row.lastPublishedRampMs =
                engine.busTargets.LastPublishedRampMs(bus, t);
            emit(row);
        }
    }
    // Live-voice rows, slot order x target id order. The walker's active
    // predicate is the parameter system's; engine-level voice liveness
    // filters here (an ended render slot awaiting reuse is not a live
    // target), and the row reports the caller's PUBLIC handle.
    engine.params.ForEachActiveTarget(
        [&](const ParamSystem::TargetCaptureRow& r) {
            if (!engine.voices.IsAlive(r.handle)) {
                return;
            }
            VnPropertyTargetInfo row{};
            row.structSize = sizeof(VnPropertyTargetInfo);
            row.scopeKind = VN_TARGET_SCOPE_VOICE;
            row.instanceHandle = engine.ledger.ToPublic(r.handle);
            row.targetId = r.targetId;
            const bool pending =
                r.pendingPublication ||
                engine.variables.HasPendingWriteForVoiceTarget(
                    engine.params, r.handle, r.targetId);
            row.pendingPublication = pending ? 1u : 0u;
            row.base = r.base;
            row.apiDirectValue =
                r.apiActive ? r.apiValue
                            : UntouchedSlotValue(kTargetScopeVoice,
                                                 r.targetId, r.base);
            row.variableValue =
                r.variableActive
                    ? r.variableValue
                    : UntouchedSlotValue(kTargetScopeVoice, r.targetId,
                                         r.base);
            row.finalValue = r.resolved;
            row.activeBindingCount = r.feederCount;
            row.lastPublishedRampMs = r.lastPublishedRampMs;
            emit(row);
        });
    *requiredCount = required;
    if (capacity > 0 && required > capacity) {
        NoteCaptureTruncated(engine, kCaptureSurfaceTargets, required);
    }
    return VN_OK;
}

VnResult CapturePropertyBindings(Engine& engine, VnPropertyBindingInfo* out,
                                 std::uint32_t capacity,
                                 std::uint32_t* requiredCount) {
    const VnResult valid =
        ValidateCaptureBuffer(out, capacity, requiredCount);
    if (valid != VN_OK) {
        return valid;
    }
    std::uint32_t required = 0;
    const auto emit = [&](const VnPropertyBindingInfo& row) {
        if (required < capacity) {
            out[required] = row;
        }
        ++required;
    };
    // 1. Attachment pool entries, pool index order, both scopes. A BUS
    // attachment's contribution is its last realized fold (what the
    // target rows' Variable slot sums); a VOICE attachment is an armed
    // template for future plays and contributes nothing itself.
    engine.bindings.ForEachAttachment(
        [&](const BindingTable::Attachment& a,
            const BindingTable::Definition& def) {
            VnPropertyBindingInfo row{};
            row.structSize = sizeof(VnPropertyBindingInfo);
            row.bindingId = a.bindingId;
            row.variableId = def.variableId;
            row.scopeKind = def.scopeKind;
            row.targetId = def.targetId;
            row.objectId = a.objectId;
            row.definitionRevision = def.revision;
            row.transitionMs = def.transitionMs;
            float input = 0.0f;
            if (engine.params.ScopedVariableValue(nullptr, 0,
                                                  def.variableId, &input)) {
                row.currentInput = input;
            }
            std::uint32_t flags = 0;
            if (a.scopeKind == kTargetScopeBus) {
                if (a.meterFrozen) {
                    flags |= VN_PROPERTY_BINDING_NEUTRALIZING;
                } else if (a.lastHadValue) {
                    flags |= VN_PROPERTY_BINDING_ACTIVE;
                    row.currentContribution = a.lastContribution;
                }
            } else {
                flags |= VN_PROPERTY_BINDING_ACTIVE;
            }
            row.stateFlags = flags;
            emit(row);
        });
    // 2. Live definition-backed instances, table order. Contribution and
    // the ACTIVE flag reflect the last realized evaluation; the input is
    // the Variable's value right now at the voice's emitter scope.
    engine.params.ForEachInstance(
        [&](const ParamSystem::InstanceCaptureRow& r) {
            if (!engine.voices.IsAlive(r.handle)) {
                return; // inert leftover awaiting slot reuse
            }
            VnPropertyBindingInfo row{};
            row.structSize = sizeof(VnPropertyBindingInfo);
            row.bindingId = r.definitionId;
            row.variableId = r.variableId;
            row.scopeKind = VN_TARGET_SCOPE_VOICE;
            row.targetId = r.targetId;
            row.instanceHandle = engine.ledger.ToPublic(r.handle);
            row.definitionRevision = r.lastRevision;
            row.transitionMs = r.transitionMs;
            float input = 0.0f;
            if (engine.params.ScopedVariableValue(&engine.emitters,
                                                  r.emitterHandle,
                                                  r.variableId, &input)) {
                row.currentInput = input;
            }
            // Lifecycle flags are exhaustive for instances: every live
            // entry is either evaluating (ACTIVE — an unset Variable
            // just contributes 0) or on its way out (NEUTRALIZING).
            const std::uint32_t flags =
                r.neutralized ? VN_PROPERTY_BINDING_NEUTRALIZING
                              : VN_PROPERTY_BINDING_ACTIVE;
            // The last realized contribution, unconditionally: inside
            // the clear/detach window it is still the in-force value the
            // target rows' Variable slot folds (the exit evaluation is
            // what zeroes it), and it reads 0 while the Variable has
            // never resolved — so binding rows sum to the target rows in
            // every phase, the section-12 attribution invariant.
            row.currentContribution = r.lastContribution;
            row.stateFlags = flags;
            emit(row);
        });
    // 3. Instance identities held by parked voices (section 5.6) and
    // pinned by pending-start voices (section 5.7): PENDING rows, not
    // currently evaluating. Revision and transition are the definition's
    // current (held identities evaluate the current revision at
    // return/onset), and the contribution is what the current input
    // would apply then — mirroring the parked re-evaluation.
    const auto emitHeldIdentity = [&](BindingId bindingId,
                                      VnVoiceHandle publicHandle,
                                      VnEmitterHandle emitterHandle) {
        const BindingTable::Definition* def = engine.bindings.Find(bindingId);
        if (def == nullptr) {
            return; // defensive: a held identity pins its definition
        }
        VnPropertyBindingInfo row{};
        row.structSize = sizeof(VnPropertyBindingInfo);
        row.bindingId = bindingId;
        row.variableId = def->variableId;
        row.scopeKind = def->scopeKind;
        row.targetId = def->targetId;
        row.instanceHandle = publicHandle;
        row.definitionRevision = def->revision;
        row.transitionMs = def->transitionMs;
        float input = 0.0f;
        if (engine.params.ScopedVariableValue(&engine.emitters,
                                              emitterHandle,
                                              def->variableId, &input)) {
            row.currentInput = input;
            row.currentContribution = def->Evaluate(input);
        }
        row.stateFlags = VN_PROPERTY_BINDING_PENDING;
        emit(row);
    };
    for (const ParkRecord& rec : engine.parkRecords) {
        const auto slot = engine.parkRecords.IndexOf(rec);
        if (!rec.active) {
            continue;
        }
        const VnVoiceHandle publicHandle = engine.ledger.PublicHandleForSlot(
            static_cast<std::uint32_t>(slot));
        for (const ParamSystem::InstanceState& inst : rec.bindingInstances) {
            emitHeldIdentity(inst.definitionId, publicHandle,
                             rec.stateEmitter);
        }
    }
    for (const PendingStartRecord& rec : engine.pendingStarts) {
        if (!rec.active) {
            continue;
        }
        for (std::uint32_t i = 0; i < rec.pinnedBindingCount; ++i) {
            emitHeldIdentity(rec.pinnedBindings[i].bindingId,
                             rec.publicHandle, rec.emitterHandle);
        }
    }
    *requiredCount = required;
    if (capacity > 0 && required > capacity) {
        NoteCaptureTruncated(engine, kCaptureSurfaceBindings, required);
    }
    return VN_OK;
}

static_assert(static_cast<std::uint32_t>(EffectParamUnit::Db) ==
                  VN_EFFECT_PARAMETER_UNIT_DB &&
              static_cast<std::uint32_t>(EffectParamUnit::Linear) ==
                  VN_EFFECT_PARAMETER_UNIT_LINEAR &&
              static_cast<std::uint32_t>(EffectParamUnit::Hz) ==
                  VN_EFFECT_PARAMETER_UNIT_HZ &&
              static_cast<std::uint32_t>(EffectParamUnit::Q) ==
                  VN_EFFECT_PARAMETER_UNIT_Q &&
              static_cast<std::uint32_t>(EffectParamUnit::Ms) ==
                  VN_EFFECT_PARAMETER_UNIT_MS,
              "public effect parameter units must mirror the registry");
static_assert(static_cast<std::uint32_t>(EffectParamCombine::AddDb) ==
                  VN_EFFECT_PARAMETER_COMBINE_ADD_DB &&
              static_cast<std::uint32_t>(EffectParamCombine::Multiply) ==
                  VN_EFFECT_PARAMETER_COMBINE_MULTIPLY &&
              static_cast<std::uint32_t>(EffectParamCombine::AddLogHz) ==
                  VN_EFFECT_PARAMETER_COMBINE_ADD_LOG_HZ &&
              static_cast<std::uint32_t>(EffectParamCombine::AddLogQ) ==
                  VN_EFFECT_PARAMETER_COMBINE_ADD_LOG_Q &&
              static_cast<std::uint32_t>(EffectParamCombine::None) ==
                  VN_EFFECT_PARAMETER_COMBINE_NONE &&
              static_cast<std::uint32_t>(EffectParamCombine::AddLogTime) ==
                  VN_EFFECT_PARAMETER_COMBINE_ADD_LOG_TIME,
              "public effect parameter combines must mirror the registry");
static_assert(kTargetVoiceVolume == VN_TARGET_VOICE_VOLUME &&
                  kTargetVoicePitch == VN_TARGET_VOICE_PITCH &&
                  kTargetVoiceLowpassCutoff ==
                      VN_TARGET_VOICE_LOWPASS_CUTOFF &&
                  kTargetVoiceHighpassCutoff ==
                      VN_TARGET_VOICE_HIGHPASS_CUTOFF &&
                  kTargetVoicePan == VN_TARGET_VOICE_PAN &&
                  kTargetVoiceWidth == VN_TARGET_VOICE_WIDTH &&
                  kTargetVoiceLowShelfGainDb ==
                      VN_TARGET_VOICE_LOW_SHELF_GAIN_DB &&
                  kTargetVoiceLowpassQ == VN_TARGET_VOICE_LOWPASS_Q &&
                  kTargetVoiceHighpassQ == VN_TARGET_VOICE_HIGHPASS_Q &&
                  kTargetVoiceLowShelfFreqHz ==
                      VN_TARGET_VOICE_LOW_SHELF_FREQUENCY_HZ &&
                  kTargetVoiceLowShelfQ == VN_TARGET_VOICE_LOW_SHELF_Q &&
                  kTargetVoiceHighShelfGainDb ==
                      VN_TARGET_VOICE_HIGH_SHELF_GAIN_DB &&
                  kTargetVoiceHighShelfFreqHz ==
                      VN_TARGET_VOICE_HIGH_SHELF_FREQUENCY_HZ &&
                  kTargetVoiceHighShelfQ == VN_TARGET_VOICE_HIGH_SHELF_Q,
              "public voice target ids must mirror the runtime table");

VnResult CaptureEffectCapabilities(Engine& engine, VnEffectCapability* out,
                                   std::uint32_t capacity,
                                   std::uint32_t* requiredCount) {
    const VnResult valid =
        ValidateCaptureBuffer(out, capacity, requiredCount);
    if (valid != VN_OK) {
        return valid;
    }
    const std::uint32_t required = kEffectRegistryRowCount;
    *requiredCount = required;
    const std::uint32_t written =
        std::min(capacity, required);
    for (std::uint32_t i = 0; i < written; ++i) {
        const EffectRegistryRow& source = kEffectRegistry[i];
        VnEffectCapability row{};
        row.structSize = sizeof(VnEffectCapability);
        row.effectType = source.effectType;
        row.descriptorSize = source.descriptorSize;
        row.descriptorVintage = source.descriptorVintage;
        row.parameterCount = source.paramCount;
        row.hostScopeMask = source.hostScopeMask;
        out[i] = row;
    }
    if (capacity > 0 && required > capacity) {
        NoteCaptureTruncated(engine, kCaptureSurfaceEffectCapabilities,
                             required);
    }
    return VN_OK;
}

VnResult CaptureEffectParameterCapabilities(
    Engine& engine, VnEffectParameterCapability* out,
    std::uint32_t capacity, std::uint32_t* requiredCount) {
    const VnResult valid =
        ValidateCaptureBuffer(out, capacity, requiredCount);
    if (valid != VN_OK) {
        return valid;
    }
    std::uint32_t required = 0;
    for (std::uint32_t effectIndex = 0;
         effectIndex < kEffectRegistryRowCount; ++effectIndex) {
        required += kEffectRegistry[effectIndex].paramCount;
    }
    *requiredCount = required;
    std::uint32_t emitted = 0;
    for (std::uint32_t effectIndex = 0;
         effectIndex < kEffectRegistryRowCount && emitted < capacity;
         ++effectIndex) {
        const EffectRegistryRow& effect = kEffectRegistry[effectIndex];
        for (std::uint32_t paramIndex = 0;
             paramIndex < effect.paramCount && emitted < capacity;
             ++paramIndex) {
            const EffectParamMeta& source = effect.params[paramIndex];
            VnEffectParameterCapability row{};
            row.structSize = sizeof(VnEffectParameterCapability);
            row.effectType = effect.effectType;
            row.parameterIndex = paramIndex;
            row.unit = static_cast<std::uint32_t>(source.unit);
            row.combine = static_cast<std::uint32_t>(source.combine);
            row.flags =
                source.combine != EffectParamCombine::None
                    ? VN_EFFECT_PARAMETER_BINDABLE
                    : 0u;
            if (source.supportsTransition) {
                row.flags |= VN_EFFECT_PARAMETER_SUPPORTS_TRANSITION;
            }
            row.neutral = source.neutral;
            row.clampMin =
                source.clampMin == kEffectParamClampStrictlyPositive
                    ? std::numeric_limits<float>::denorm_min()
                    : source.clampMin;
            row.clampMax =
                source.clampMax == kEffectParamClampNyquist
                    ? std::nextafter(
                          0.5f *
                              static_cast<float>(
                                  engine.config.mixRate.SampleRate()),
                          0.0f)
                    : source.clampMax ==
                              kEffectParamClampStrictlyBelowOne
                          ? std::nextafter(1.0f, 0.0f)
                          : source.clampMax;
            out[emitted++] = row;
        }
    }
    if (capacity > 0 && required > capacity) {
        NoteCaptureTruncated(
            engine, kCaptureSurfaceEffectParameterCapabilities, required);
    }
    return VN_OK;
}

VnResult CaptureEffectDynamicCapabilities(
    Engine& engine, VnEffectDynamicCapability* out,
    std::uint32_t capacity, std::uint32_t* requiredCount) {
    const VnResult valid =
        ValidateCaptureBuffer(out, capacity, requiredCount);
    if (valid != VN_OK) {
        return valid;
    }
    *requiredCount = kEffectRegistryRowCount;
    const std::uint32_t written =
        (std::min)(capacity, kEffectRegistryRowCount);
    for (std::uint32_t i = 0; i < written; ++i) {
        const EffectRegistryRow& source = kEffectRegistry[i];
        VnEffectDynamicCapability row{};
        row.structSize = sizeof row;
        row.effectType = source.effectType;
        row.acceptedSignalFormsMask = source.dynamicSignalFormsMask;
        row.allowedSourceKindsMask = source.dynamicSourceKindsMask;
        row.allowedBusTapsMask = source.dynamicBusTapsMask;
        row.allowedVoiceTapsMask = source.dynamicVoiceTapsMask;
        row.hostScopeMask = source.hostScopeMask;
        row.maxRawRoutesPerInstance = source.dynamicMaxRawRoutes;
        if (source.dynamicMaxRawRoutes != 0) {
            row.configuredGlobalRouteCapacity =
                engine.config.dynamicRouteCapacity;
            row.configuredBusTapCapacity =
                engine.config.dynamicBusTapCapacity;
            row.configuredVoiceTapCapacity =
                engine.config.dynamicVoiceTapCapacity;
        }
        row.rawBusLatencyBlocks = source.dynamicRawBusLatencyBlocks;
        row.rawVoiceLatencyBlocks = source.dynamicRawVoiceLatencyBlocks;
        row.flags = source.dynamicFlags;
        row.descriptorVintage = source.descriptorVintage;
        row.rawRouteLevelMinDb = source.dynamicRawRouteLevelMinDb;
        row.rawRouteLevelMaxDb = source.dynamicRawRouteLevelMaxDb;
        row.rawRouteLevelDefaultDb =
            source.dynamicRawRouteLevelDefaultDb;
        row.rawRouteCombine = source.dynamicRawRouteCombine;
        row.rawChannelReduction = source.dynamicRawChannelReduction;
        out[i] = row;
    }
    if (capacity > 0 && *requiredCount > capacity) {
        NoteCaptureTruncated(
            engine, kCaptureSurfaceEffectDynamicCapabilities,
            *requiredCount);
    }
    return VN_OK;
}

VnResult CaptureEffectDynamicParameterCapabilities(
    Engine& engine, VnEffectDynamicParameterCapability* out,
    std::uint32_t capacity, std::uint32_t* requiredCount) {
    const VnResult valid =
        ValidateCaptureBuffer(out, capacity, requiredCount);
    if (valid != VN_OK) {
        return valid;
    }
    std::uint32_t required = 0;
    for (std::uint32_t effect = 0;
         effect < kEffectRegistryRowCount; ++effect) {
        for (std::uint32_t parameter = 0;
             parameter < kEffectRegistry[effect].paramCount; ++parameter) {
            if (kEffectRegistry[effect]
                    .params[parameter].dynamicControlSafe) {
                ++required;
            }
        }
    }
    *requiredCount = required;
    std::uint32_t emitted = 0;
    const std::uint32_t smoothingFrames =
        CompressorTransitionFrames(engine.config.mixRate.SampleRate());
    for (std::uint32_t effect = 0;
         effect < kEffectRegistryRowCount && emitted < capacity; ++effect) {
        const EffectRegistryRow& effectRow = kEffectRegistry[effect];
        for (std::uint32_t parameter = 0;
             parameter < effectRow.paramCount && emitted < capacity;
             ++parameter) {
            if (!effectRow.params[parameter].dynamicControlSafe) {
                continue;
            }
            VnEffectDynamicParameterCapability row{};
            row.structSize = sizeof row;
            row.effectType = effectRow.effectType;
            row.parameterIndex = parameter;
            row.acceptedSignalFormsMask = VN_DYNAMIC_SIGNAL_CONTROL;
            row.sourceKindsMask = VN_DYNAMIC_SOURCE_VARIABLE;
            row.updateCadence = VN_DYNAMIC_CADENCE_UPDATE;
            row.smoothingOwner = VN_DYNAMIC_SMOOTHING_EFFECT_INTERNAL;
            row.smoothingFrames = smoothingFrames;
            row.flags = VN_DYNAMIC_PARAM_CONTROL_SAFE;
            out[emitted++] = row;
        }
    }
    if (capacity > 0 && required > capacity) {
        NoteCaptureTruncated(
            engine, kCaptureSurfaceEffectDynamicParameterCapabilities,
            required);
    }
    return VN_OK;
}

float RuntimePeakDb(float linear) {
    if (!std::isfinite(linear) || linear <= 0.0f) {
        return -160.0f;
    }
    const float db = 20.0f * std::log10(linear);
    return db < -160.0f ? -160.0f : db;
}

VnResult CaptureCompressorRuntimeInfo(
    Engine& engine, VnCompressorRuntimeInfo* out,
    std::uint32_t capacity, std::uint32_t* requiredCount) {
    const VnResult valid =
        ValidateCaptureBuffer(out, capacity, requiredCount);
    if (valid != VN_OK) {
        return valid;
    }
    std::uint32_t required = 0;
    const auto emit = [&](const EffectInstanceRef& ref,
                          std::uint32_t hostScope,
                          std::uint32_t hostDenseIndex,
                          VnObjectId objectId, std::uint64_t internalIdentity,
                          std::uint64_t publicIdentity,
                          std::uint32_t effectSlot) {
        VnCompressorRuntimeInfo info{};
        info.structSize = sizeof info;
        info.objectId = objectId;
        info.instanceHandle = publicIdentity;
        info.hostScope = hostScope;
        info.effectSlot = effectSlot;
        info.stateFlags = VN_COMPRESSOR_RUNTIME_STALE;
        info.mainInputPeakDb = -160.0f;
        info.detectorPeakDb = -160.0f;
        info.outputPeakDb = -160.0f;

        CompressorRuntimePayload payload{};
        const bool coherent =
            engine.effectBank.CaptureCompressorRuntime(ref, &payload);
        const bool identityMatches =
            payload.poolGeneration == ref.generation &&
            payload.hostScope == hostScope &&
            payload.hostDenseIndex == hostDenseIndex &&
            payload.hostIdentity == internalIdentity &&
            payload.hostObjectId == objectId &&
            payload.effectSlot == effectSlot;
        if (identityMatches) {
            info.blockEpoch = payload.blockEpoch;
            info.detectorNonFiniteCount =
                payload.detectorNonFiniteCount;
            info.detectorSaturationCount =
                payload.detectorSaturationCount;
            info.stateFlags = payload.stateFlags;
            if (!coherent) {
                info.stateFlags |= VN_COMPRESSOR_RUNTIME_STALE;
            }
            info.transitionFramesRemaining =
                payload.transitionFramesRemaining;
            info.staleRouteCount = payload.staleRouteCount;
            info.mainInputPeakDb =
                RuntimePeakDb(payload.mainInputPeakLinear);
            info.detectorPeakDb =
                RuntimePeakDb(payload.detectorPeakLinear);
            info.outputPeakDb =
                RuntimePeakDb(payload.outputPeakLinear);
            info.maxGainReductionDb =
                payload.maxGainReductionDb;
            info.endGainReductionDb =
                payload.endGainReductionDb;
        }
        if (required < capacity) {
            out[required] = info;
        }
        ++required;
    };

    for (std::uint32_t renderSlot = 0;
         renderSlot < engine.voiceEffectInstanceRefs.size();
         ++renderSlot) {
        const VnVoiceHandle renderHandle =
            engine.ledger.CurrentRenderHandle(renderSlot);
        const VnVoiceHandle publicHandle = engine.ledger.ToPublic(renderHandle);
        if (publicHandle == 0) {
            continue;
        }
        for (std::uint32_t effectSlot = 0;
             effectSlot < engine.config.fxSlotsPerVoice; ++effectSlot) {
            const EffectInstanceRef& ref =
                engine.voiceEffectInstanceRefs[renderSlot][effectSlot];
            if (ref.type == VN_EFFECT_COMPRESSOR) {
                emit(ref, VN_EFFECT_HOST_SCOPE_VOICE, renderSlot,
                     {}, renderHandle, publicHandle, effectSlot);
            }
        }
    }
    const std::uint32_t busCount = engine.buses.BusCount();
    for (std::uint32_t bus = 0; bus < busCount; ++bus) {
        if (!engine.buses.AliveAt(bus)) {
            continue;
        }
        for (std::uint32_t effectSlot = 0;
             effectSlot < engine.config.fxSlotsPerBus; ++effectSlot) {
            const EffectInstanceRef& ref =
                engine.BusEffectRefs(bus)[effectSlot];
            if (ref.type == VN_EFFECT_COMPRESSOR) {
                const VnBusId busId = engine.buses.IdAt(bus);
                emit(ref, VN_EFFECT_HOST_SCOPE_BUS, bus, busId, 0, 0,
                     effectSlot);
            }
        }
    }
    *requiredCount = required;
    if (capacity > 0 && required > capacity) {
        NoteCaptureTruncated(
            engine, kCaptureSurfaceCompressorRuntime, required);
    }
    return VN_OK;
}
#endif

} // namespace harken
