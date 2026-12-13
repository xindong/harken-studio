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

#include "../playback/PlaybackOperations.h"
#include "../playback/PlaybackTypes.h"
#include "PackValidation.h"

namespace harken_api {

/* --- pack logic entries ---
 * The v2 container's staged, all-or-nothing load and its symmetric
 * unload, beside the untouched v1 media path. Staging exhausts every
 * failure mode — parse, closure, id conflicts, every pool capacity, the
 * variable table, the topology-plan slot, command-queue admission, and
 * the loader's own allocations — before the first mutation; the apply
 * path then cannot refuse for business reasons. Bus entries never
 * replay per-call public APIs: the loader creates buses and send edges
 * on the logic side, cycle-checks the combined graph once during
 * staging, and publishes ONE topology plan through the existing
 * plan-swap command (zero new opcodes), followed by per-edge level
 * snaps admitted as part of the same staged command batch. */

// Whole-file aligned read, the v1 reader's shape (local copy: the v1
// reader's helper is deliberately private to its translation unit).
harken::PackTable::AlignedBuffer ReadPackFileAligned(const char* utf8Path,
                                                    std::uint64_t* outBytes,
                                                    std::uint64_t maxBytes) {
    // UTF-8 path contract; the shared validator refuses ill-formed bytes with
    // the empty buffer the caller reads as VN_BAD_PACK, never a throw out of
    // the ABI.
    std::filesystem::path path;
    if (!harken::TryMakeUtf8Path(utf8Path, &path)) {
        return harken::PackTable::AlignedBuffer();
    }
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        return harken::PackTable::AlignedBuffer();
    }
    const auto end = in.tellg();
    if (end <= 0) {
        return harken::PackTable::AlignedBuffer();
    }
    const auto size = static_cast<std::uint64_t>(end);
    // Report the opened file's size even on budget refusal, so callers can
    // distinguish capacity from I/O failure without rereading the path.
    *outBytes = size;
    if (size > maxBytes || size > SIZE_MAX ||
        size > static_cast<std::uint64_t>((std::numeric_limits<std::streamsize>::max)())) {
        return harken::PackTable::AlignedBuffer();
    }
    in.seekg(0, std::ios::beg);
    if (!in) {
        return harken::PackTable::AlignedBuffer();
    }
    std::uint8_t* buffer = static_cast<std::uint8_t*>(::operator new[](
        static_cast<std::size_t>(size), std::align_val_t{HK_PACK_BLOB_ALIGN},
        std::nothrow));
    if (buffer == nullptr) {
        harken::detail::RecordLogicAllocFailure(harken::detail::LogicAllocSite::PackStorage);
        return harken::PackTable::AlignedBuffer();
    }
    in.read(reinterpret_cast<char*>(buffer),
            static_cast<std::streamsize>(size));
    if (in.gcount() != static_cast<std::streamsize>(size)) {
        ::operator delete[](buffer, std::align_val_t{HK_PACK_BLOB_ALIGN});
        return harken::PackTable::AlignedBuffer();
    }
    *outBytes = size;
    return harken::PackTable::AlignedBuffer(buffer);
}

bool FinalPackBindingVariable(
    const harken::Engine& engine, const harken::PackLogicImage& image,
    VnBindingId bindingId, VnVariableId* out) {
    for (const harken::PackLogicImage::BindingDefinition& definition :
         image.bindingDefinitions) {
        if (definition.id == bindingId) {
            *out = definition.desc.variableId;
            return true;
        }
    }
    const harken::BindingTable::Definition* live =
        engine.bindings.Find(bindingId);
    if (live == nullptr ||
        live->sourceKind != harken::BindingSourceKind::Variable) {
        return false;
    }
    *out = live->variableId;
    return true;
}

bool PackVariableBlocked(const harken::Engine& engine,
                         VnVariableId variableId) {
    return engine.variables.BlocksVariableConsumer(variableId);
}

bool FinalPackEffectDependenciesBlocked(
    const harken::Engine& engine, const harken::PackLogicImage& image,
    VnPackHandle owner, const harken::PackBusEffectEntry& effect) {
    for (const harken::PackBindingAttachmentEntry& attachment :
         image.bindingAttachments) {
        if (attachment.scopeKind !=
                VN_TARGET_SCOPE_BUS_EFFECT_PARAM ||
            attachment.objectId != effect.busId) {
            continue;
        }
        VnVariableId variableId{};
        if (!FinalPackBindingVariable(engine, image, attachment.bindingId,
                                      &variableId)) {
            continue;
        }
        std::uint32_t targetId = 0;
        bool foundIncomingDefinition = false;
        for (const harken::PackLogicImage::BindingDefinition& definition :
             image.bindingDefinitions) {
            if (definition.id == attachment.bindingId) {
                targetId = definition.desc.targetId;
                foundIncomingDefinition = true;
                break;
            }
        }
        if (!foundIncomingDefinition) {
            const harken::BindingTable::Definition* definition =
                engine.bindings.Find(attachment.bindingId);
            if (definition != nullptr) {
                targetId = definition->targetId;
            }
        }
        const harken::EffectParamLocator locator =
            harken::UnpackEffectParamLocator(targetId);
        if (locator.slot == effect.slot &&
            locator.effectType == effect.effectType &&
            PackVariableBlocked(engine, variableId)) {
            return true;
        }
    }
    bool blocked = false;
    engine.bindings.ForEachAttachment(
        [&](const harken::BindingTable::Attachment& attachment,
            const harken::BindingTable::Definition& definition) {
            if (blocked ||
                attachment.scopeKind !=
                    VN_TARGET_SCOPE_BUS_EFFECT_PARAM ||
                attachment.objectId != effect.busId ||
                definition.sourceKind !=
                    harken::BindingSourceKind::Variable ||
                (owner != 0 && attachment.ownerCookie == owner)) {
                return;
            }
            const harken::EffectParamLocator locator =
                harken::UnpackEffectParamLocator(definition.targetId);
            if (locator.slot == effect.slot &&
                locator.effectType == effect.effectType &&
                PackVariableBlocked(engine, definition.variableId)) {
                blocked = true;
            }
        });
    return blocked;
}

bool InitialPackVariableDependenciesBlocked(
    const harken::Engine& engine, const harken::PackLogicImage& image) {
    for (const harken::PackBindingAttachmentEntry& attachment :
         image.bindingAttachments) {
        VnVariableId variableId{};
        if (FinalPackBindingVariable(engine, image, attachment.bindingId,
                                     &variableId) &&
            PackVariableBlocked(engine, variableId)) {
            return true;
        }
    }
    for (const harken::PackBusEffectEntry& effect : image.busEffects) {
        if (FinalPackEffectDependenciesBlocked(engine, image, 0, effect)) {
            return true;
        }
    }
    return false;
}

bool PendingPackVariableDependenciesBlocked(
    const harken::Engine& engine,
    const harken::PackPendingRevision& revision) {
    for (std::size_t imageIndex : revision.reviseBindingDefs) {
        if (imageIndex < revision.image.bindingDefinitions.size() &&
            PackVariableBlocked(
                engine,
                revision.image.bindingDefinitions[imageIndex]
                    .desc.variableId)) {
            return true;
        }
    }
    for (const harken::PackBindingAttachmentEntry& attachment :
         revision.addAttachments) {
        VnVariableId variableId{};
        if (FinalPackBindingVariable(engine, revision.image,
                                     attachment.bindingId, &variableId) &&
            PackVariableBlocked(engine, variableId)) {
            return true;
        }
    }
    const auto effectsBlocked = [&](const std::vector<std::size_t>& indices) {
        for (std::size_t imageIndex : indices) {
            if (imageIndex < revision.image.busEffects.size() &&
                FinalPackEffectDependenciesBlocked(
                    engine, revision.image, revision.handle,
                    revision.image.busEffects[imageIndex])) {
                return true;
            }
        }
        return false;
    };
    return effectsBlocked(revision.addBusEffects) ||
           effectsBlocked(revision.replaceBusEffects) ||
           effectsBlocked(revision.reviseBusEffects);
}

bool PackFaultHit(harken::PackStagingFault step) {
    return harken::PackStagingFaultForTests() == step;
}

// Builds the complete ledger content for an applied image. Runs during
// STAGING (every vector allocation happens before the first mutation);
// the apply paths only move the result into the slot.
void BuildPackLedgerContent(const harken::PackLogicImage& image,
                            std::vector<VnPackHandle>&& providers,
                            harken::PackLogicRecord* out) {
    out->packKind = image.packKind;
    out->buses = image.buses;
    out->busSends = image.busSends;
    out->busEffects = image.busEffects;
    out->dynamicRoutes = image.dynamicRoutes;
    out->attenuations.reserve(image.attenuations.size());
    for (const harken::PackLogicImage::Attenuation& attenuation :
         image.attenuations) {
        out->attenuations.push_back(attenuation.id);
    }
    out->bindingDefinitions.reserve(image.bindingDefinitions.size());
    for (const harken::PackLogicImage::BindingDefinition& def :
         image.bindingDefinitions) {
        out->bindingDefinitions.push_back(def.id);
    }
    out->bindingAttachments = image.bindingAttachments;
    out->voiceRecipes = image.voiceRecipes;
    out->providers = std::move(providers);
    out->stamps = image.stamps;
}

// Owner-pack probes for provider-dependency capture. The live Bus slot's
// provenance imprint is authoritative; the pack ledger is historical and
// must not attribute a caller-recreated same-id Bus to its old pack.
VnPackHandle OwnerPackOfBus(const harken::Engine& engine, VnBusId id) {
    const std::uint32_t index = engine.buses.FindIndex(id);
    if (index == harken::kInvalidBusIndex ||
        index >= engine.busOwnerCookies.size()) {
        return 0;
    }
    return engine.busOwnerCookies[index];
}

VnPackHandle OwnerPackOfBinding(const harken::Engine& engine, VnBindingId id) {
    // The definition's provenance imprint IS the owning pack handle (0
    // for a caller registration), and unlike the ledger scan it survives
    // the recycle race: a caller who unregistered a pack's definition
    // and re-registered the id owns the live slot, and the imprint says
    // so — the ledger would still claim it for the pack.
    return engine.bindings.DefinitionOwnerOf(id);
}

VnResult CheckPackClosureAgainstLoadedState(
    harken::Engine& engine, const harken::PackLogicImage& image,
    VnPackHandle self, std::vector<VnPackHandle>& providers) {
    struct ClosureContext {
        harken::Engine& engine;
        VnPackHandle self = 0;
        std::vector<VnPackHandle>& providers;

        bool NoteProvider(VnPackHandle owner) {
            if (owner == self && owner != 0) {
                return false;
            }
            if (owner != 0 &&
                std::find(providers.begin(), providers.end(), owner) ==
                    providers.end()) {
                providers.push_back(owner);
            }
            return true;
        }
    } context{engine, self, providers};
    harken::PackClosureResolver resolver;
    resolver.ctx = &context;
    resolver.playableExists = [](void* opaque, VnObjectId id) {
        auto& state = *static_cast<ClosureContext*>(opaque);
        const harken::PCMView media = state.engine.registry.Lookup(id);
        if (media.Valid()) {
            return state.NoteProvider(
                state.engine.packs.OwnerOfSound(id, state.engine.registry));
        }
        return false;
    };
    resolver.busExists = [](void* opaque, VnBusId id) {
        auto& state = *static_cast<ClosureContext*>(opaque);
        return state.engine.buses.FindIndex(id) != harken::kInvalidBusIndex &&
               state.NoteProvider(OwnerPackOfBus(state.engine, id));
    };
    resolver.bindingExists = [](void* opaque, VnBindingId id) {
        auto& state = *static_cast<ClosureContext*>(opaque);
        return state.engine.bindings.Find(id) != nullptr &&
               state.NoteProvider(OwnerPackOfBinding(state.engine, id));
    };
    harken::PackClosureRef refClass{};
    VnObjectId referrerId{};
    VnObjectId missingId{};
    const VnResult result = harken::CheckPackClosure(
        image, resolver, &refClass, &referrerId, &missingId);
    if (result != VN_OK) {
        harken::LogRecord log{};
        log.level = VN_LOG_WARN;
        log.code = harken::kLogCodePackClosureRefused;
        log.objectId = missingId;
        log.arg1 = static_cast<std::uint64_t>(refClass);
        engine.logicLogRing.Push(log);
    }
    return result;
}

VnResult ValidatePackVoiceRecipes(const harken::Engine& engine,
                                  const harken::PackLogicImage& image,
                                  VnPackHandle replacingHandle) {
    for (const harken::PackLogicImage::VoiceRecipe& recipe :
         image.voiceRecipes) {
        if (recipe.spatial.attenuationId != VnObjectId{}) {
            bool profileAvailable =
                engine.spatial.HasProfile(recipe.spatial.attenuationId);
            for (const harken::PackLogicImage::Attenuation& attenuation :
                 image.attenuations) {
                profileAvailable =
                    profileAvailable ||
                    attenuation.id == recipe.spatial.attenuationId;
            }
            if (!profileAvailable) {
                return VN_UNKNOWN_ID;
            }
            if (!std::isfinite(recipe.spatial.distanceScale) ||
                recipe.spatial.distanceScale <= 0.0f) {
                return VN_INVALID_ARG;
            }
        }
        if (recipe.tone.present != 0) {
            // Largest float strictly below Nyquist — the same bound the
            // published effect-parameter capabilities advertise, so the
            // load-time accept domain matches the published clamp.
            const float nyquist = std::nextafter(
                0.5f *
                    static_cast<float>(engine.config.mixRate.SampleRate()),
                0.0f);
            const float frequencies[] = {
                recipe.tone.lowpassFrequencyHz,
                recipe.tone.highpassFrequencyHz,
                recipe.tone.lowShelfFrequencyHz,
                recipe.tone.highShelfFrequencyHz,
            };
            for (float frequency : frequencies) {
                if (!std::isfinite(frequency) || frequency <= 0.0f ||
                    frequency > nyquist) {
                    return VN_INVALID_ARG;
                }
            }
            const float qs[] = {
                recipe.tone.lowpassQ, recipe.tone.highpassQ,
                recipe.tone.lowShelfQ, recipe.tone.highShelfQ,
            };
            for (float q : qs) {
                if (!std::isfinite(q) || q < 0.1f || q > 10.0f) {
                    return VN_INVALID_ARG;
                }
            }
            if (!std::isfinite(recipe.tone.lowShelfGainDb) ||
                !std::isfinite(recipe.tone.highShelfGainDb) ||
                recipe.tone.lowShelfGainDb < -48.0f ||
                recipe.tone.lowShelfGainDb > 48.0f ||
                recipe.tone.highShelfGainDb < -48.0f ||
                recipe.tone.highShelfGainDb > 48.0f) {
                return VN_INVALID_ARG;
            }
        }
        VnPackHandle existingOwner = 0;
        if (engine.logicPacks.FindVoiceRecipe(recipe.header.playableId,
                                              &existingOwner) != nullptr &&
            existingOwner != replacingHandle) {
            return VN_IN_USE;
        }
        for (const harken::PackVoiceRecipeInstall& install :
             recipe.installs) {
            const harken::EffectRegistryRow* row =
                harken::FindEffectRow(install.effectType);
            if (row == nullptr ||
                install.slot >= engine.config.fxSlotsPerVoice ||
                install.paramCount != row->paramCount) {
                return VN_INVALID_ARG;
            }
            for (std::uint32_t p = 0; p < install.paramCount; ++p) {
                if (harken::ValidateEffectParam(
                        install.effectType, p, install.params[p],
                        engine.config.mixRate.SampleRate()) != VN_OK) {
                    return VN_INVALID_ARG;
                }
            }
        }
        for (VnBindingId bindingId : recipe.Bindings()) {
            const harken::PackLogicImage::BindingDefinition* packedDef =
                nullptr;
            for (const harken::PackLogicImage::BindingDefinition& packed :
                 image.bindingDefinitions) {
                if (packed.id == bindingId) {
                    packedDef = &packed;
                    break;
                }
            }
            std::uint32_t scopeKind = 0;
            std::uint32_t targetId = 0;
            if (packedDef != nullptr) {
                scopeKind = packedDef->desc.targetScopeKind;
                targetId = packedDef->desc.targetId;
            } else {
                const harken::BindingTable::Definition* liveDef =
                    engine.bindings.Find(bindingId);
                if (liveDef == nullptr ||
                    (replacingHandle != 0 &&
                     liveDef->ownerCookie == replacingHandle)) {
                    return VN_UNKNOWN_ID;
                }
                scopeKind = liveDef->scopeKind;
                targetId = liveDef->targetId;
            }
            if (scopeKind != VN_TARGET_SCOPE_VOICE_EFFECT_PARAM) {
                return VN_INVALID_ARG;
            }
            const harken::EffectParamLocator locator =
                harken::UnpackEffectParamLocator(targetId);
            bool declaredTarget = false;
            for (const harken::PackVoiceRecipeInstall& install :
                 recipe.installs) {
                if (install.slot == locator.slot) {
                    if (install.effectType != locator.effectType ||
                        locator.paramIndex >= install.paramCount) {
                        return VN_INVALID_ARG;
                    }
                    const harken::EffectParamMeta* meta =
                        harken::FindEffectParamMeta(locator.effectType,
                                                   locator.paramIndex);
                    declaredTarget =
                        meta != nullptr &&
                        meta->combine != harken::EffectParamCombine::None;
                    break;
                }
            }
            if (!declaredTarget) {
                return VN_INVALID_ARG;
            }
        }
    }
    return VN_OK;
}

// Kahn's check over the combined graph: acyclic iff every node emits.
// Mirrors TopoSortBuses' edge model (tree child feeds parent + send
// source feeds target) without touching engine state.
bool CombinedBusGraphAcyclic(const CombinedBusGraph& graph) {
    const std::uint32_t n = graph.total;
    std::vector<std::uint32_t> feederCount(n, 0);
    std::vector<std::uint32_t> emittedFeeders(n, 0);
    std::vector<bool> emitted(n, false);
    for (std::uint32_t c = 1; c < n; ++c) {
        const std::uint32_t p = graph.ParentOf(c);
        if (p < n) {
            ++feederCount[p];
        }
    }
    for (std::uint32_t from = 0; from < n; ++from) {
        graph.ForEachSendTarget(from, [&](std::uint32_t to) {
            if (to < n) {
                ++feederCount[to];
            }
        });
    }
    std::uint32_t count = 0;
    while (true) {
        std::uint32_t pick = harken::kInvalidBusIndex;
        for (std::uint32_t i = n; i-- > 0;) {
            if (!emitted[i] && emittedFeeders[i] == feederCount[i]) {
                pick = i;
                break;
            }
        }
        if (pick == harken::kInvalidBusIndex) {
            break;
        }
        emitted[pick] = true;
        ++count;
        if (pick != 0) {
            const std::uint32_t p = graph.ParentOf(pick);
            if (p < n) {
                ++emittedFeeders[p];
            }
        }
        graph.ForEachSendTarget(pick, [&](std::uint32_t to) {
            if (to < n) {
                ++emittedFeeders[to];
            }
        });
    }
    return count == n;
}

VnResult ValidatePackBusEffectAttachment(
    const harken::Engine& engine, const harken::PackLogicImage& image,
    const harken::PackBindingAttachmentEntry& attachment) {
    if (attachment.scopeKind != VN_TARGET_SCOPE_BUS_EFFECT_PARAM) {
        return VN_OK;
    }
    const std::uint32_t busIndex =
        engine.buses.FindIndex(attachment.objectId);
    if (busIndex == harken::kInvalidBusIndex) {
        return VN_UNKNOWN_ID;
    }

    if (engine.buses.PreviewEffectOwned(engine.buses.RefAt(busIndex))) return VN_IN_USE;
    const harken::BindingTable::Definition* definition = nullptr;
    bool packDefinitionFound = false;
    std::uint32_t targetId = 0;
    for (const harken::PackLogicImage::BindingDefinition& candidate :
         image.bindingDefinitions) {
        if (candidate.id == attachment.bindingId) {
            if (candidate.desc.targetScopeKind !=
                VN_TARGET_SCOPE_BUS_EFFECT_PARAM) {
                return VN_INVALID_ARG;
            }
            targetId = candidate.desc.targetId;
            packDefinitionFound = true;
            break;
        }
    }
    if (!packDefinitionFound) {
        definition = engine.bindings.Find(attachment.bindingId);
        if (definition == nullptr) {
            return VN_UNKNOWN_ID;
        }
        if (definition->scopeKind != VN_TARGET_SCOPE_BUS_EFFECT_PARAM) {
            return VN_INVALID_ARG;
        }
        targetId = definition->targetId;
    }
    return engine.effectParamTargets.CanBind(
               harken::EffectParamTargetStore::Scope::Bus, busIndex,
               harken::UnpackEffectParamLocator(targetId))
               ? VN_OK
               : VN_INVALID_ARG;
}

// Whole-load staging: every refusal the apply path could otherwise meet
// is proven absent here, in refusal-class order — closure, id
// conflicts, semantic validation through the tables' own const
// preflights, every pool capacity, the combined-graph structural checks
// (bus cycles, container nesting, trigger cycles, meter control loops),
// and last the two reservations. Zero side effects on any refusal.
VnResult StagePackLogic(harken::Engine& engine, PackStaging& staging) {
    const harken::PackLogicImage& image = staging.image;
    const VnResult recipeResult = ValidatePackVoiceRecipes(engine, image);
    if (recipeResult != VN_OK) {
        return recipeResult;
    }
    // Buses: capacity, parent-first creation order (a parent cycle among
    // pack buses can never order), send-slot budgets, and the combined
    // tree+send cycle check.
    if (!engine.PrepareAdditionalBusDefinitions(image.buses.size())) return VN_BACKPRESSURE;
    staging.busApplyOrder.clear();
    staging.busApplyOrder.reserve(image.buses.size());
    {
        std::vector<bool> placed(image.buses.size(), false);
        bool progressed = true;
        while (staging.busApplyOrder.size() < image.buses.size() &&
               progressed) {
            progressed = false;
            for (std::size_t i = 0; i < image.buses.size(); ++i) {
                if (placed[i]) {
                    continue;
                }
                const VnBusId parent = image.buses[i].parentBusId;
                bool parentReady =
                    engine.buses.FindIndex(parent) != harken::kInvalidBusIndex;
                if (!parentReady) {
                    for (std::uint32_t j : staging.busApplyOrder) {
                        if (image.buses[j].busId == parent) {
                            parentReady = true;
                            break;
                        }
                    }
                }
                if (parentReady) {
                    placed[i] = true;
                    staging.busApplyOrder.push_back(
                        static_cast<std::uint32_t>(i));
                    progressed = true;
                }
            }
        }
        if (staging.busApplyOrder.size() != image.buses.size()) {
            return VN_INVALID_ARG; // a parent cycle among pack buses
        }
    }
    {
        CombinedBusGraph graph;
        graph.engine = &engine;
        graph.image = &image;
        graph.existing = engine.buses.BusCount();
        graph.total = graph.existing +
                      static_cast<std::uint32_t>(image.buses.size());
        if (!CombinedBusGraphAcyclic(graph)) {
            return VN_SEND_CYCLE;
        }
    }

    // Binding definitions: unpack every curve once, then the table's
    // const preflight, then the aggregate pool capacity.
    staging.bindingCurves.clear();
    staging.bindingCurves.resize(image.bindingDefinitions.size());
    for (std::size_t i = 0; i < image.bindingDefinitions.size(); ++i) {
        const harken::PackLogicImage::BindingDefinition& def =
            image.bindingDefinitions[i];
        if (!UnpackBindingDesc(&def.desc, &staging.bindingCurves[i])) {
            return VN_INVALID_ARG;
        }
        const VnResult r = engine.bindings.CanRegister(
            def.id, def.desc.variableId, def.desc.targetScopeKind,
            def.desc.targetId, staging.bindingCurves[i].points,
            staging.bindingCurves[i].handles,
            staging.bindingCurves[i].pointCount, def.desc.transitionMs);
        if (r != VN_OK) {
            return r;
        }
    }
    if (!engine.bindings.PrepareCapacity(
            engine.bindings.DefinitionCount() + image.bindingDefinitions.size(),
            engine.bindings.AttachmentCount() + image.bindingAttachments.size())) {
        return VN_OUT_OF_MEMORY;
    }
    for (const harken::PackBindingAttachmentEntry& attachment :
         image.bindingAttachments) {
        const VnResult targetResult =
            ValidatePackBusEffectAttachment(engine, image, attachment);
        if (targetResult != VN_OK) {
            return targetResult;
        }
        bool packDefinition = false;
        for (const harken::PackLogicImage::BindingDefinition& def :
             image.bindingDefinitions) {
            if (def.id == attachment.bindingId) {
                // Scope agreement against the pack's own definition; the
                // duplicate check is intra-pack only (the image layer did
                // it) — the definition is new, so no live duplicate can
                // exist.
                if (def.desc.targetScopeKind != attachment.scopeKind) {
                    return VN_INVALID_ARG;
                }
                packDefinition = true;
                break;
            }
        }
        if (!packDefinition) {
            const VnResult r = engine.bindings.CanAttach(
                attachment.bindingId, attachment.scopeKind,
                attachment.objectId);
            if (r != VN_OK) {
                return r;
            }
        }
    }

    if (PackFaultHit(harken::PackStagingFault::AfterCapacity)) {
        return VN_BAD_PACK;
    }

    // Ledger content builds here — every bookkeeping allocation is
    // exhausted before the first mutation, and the apply only moves it.
    BuildPackLedgerContent(image, std::move(staging.providers),
                           &staging.stagedRecord);
    // The pack table's media entry storage too: the apply's media step
    // only stamps cookies into these records and moves them.
    staging.mediaEntries.clear();
    staging.mediaEntries.reserve(image.media.size());
    for (const harken::PackTocEntry& media : image.media) {
        harken::PackEntry entry;
        entry.soundId = media.soundId;
        entry.flags = media.flags;
        entry.frameCount = media.frameCount;
        entry.loopStartFrame = media.loopStartFrame;
        entry.loopEndFrame = media.loopEndFrame;
        staging.mediaEntries.push_back(entry);
    }

    if (PackFaultHit(harken::PackStagingFault::BeforeApply)) {
        return VN_BAD_PACK;
    }
    return VN_OK;
}

} // namespace harken_api
