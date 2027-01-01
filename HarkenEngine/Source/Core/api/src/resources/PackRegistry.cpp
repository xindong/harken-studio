#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../TopologySlotPlan.h"
#include "../control/Audibility.h"
#include "../control/BindingDescriptors.h"
#include "../control/BindingPublication.h"
#include "../control/CommandBatch.h"
#include "../control/DiagnosticsSupport.h"
#include "../control/VoiceAdmission.h"
#include "../control/VoiceControl.h"
#include "../playback/VoiceInstallPlan.h"
#include "../topology/BusEffectConflict.h"
#include "../topology/CombinedBusGraph.h"
#include "../topology/BusAudibility.h"
#include "../topology/TopologyPlan.h"
#include "../topology/TopologyPublication.h"
#include "PackAdmission.h"
#include "PackDefect.h"
#include "PackStaging.h"
#include "PackValidation.h"

#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/PcmRegistration.h"
#include "harken/core/Utf8Path.h"
#include "harken/dsp/GainRamp.h"
#include "harken/media/PackFormat.h"
#include "harken/media/PackLogicImage.h"
#include "harken/render/BuiltinEffects.h"
#include "harken/render/DynamicRoute.h"
#include "harken/render/EffectRegistry.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <limits>
#include <new>
#include <tuple>
#include <utility>
#include <vector>

using namespace harken_api;

namespace harken {
using detail::BusEffectivelyAudible;

VnResult RegisterPcmWithLoopRegionV1(
    VnSoundId soundId, const VnPCMDesc& desc, PcmLoopRegion loop,
    std::uint64_t* outContentRevision) {
    if (outContentRevision == nullptr)
        return VN_INVALID_ARG;
    *outContentRevision = 0;
    auto* engine = detail::g_engine;
    if (engine == nullptr || engine->callbackFatalSticky)
        return VN_NOT_INITIALIZED;
    if (loop.startFrame == 0 && loop.endFrame == 0) {
        const auto result = engine->registry.Lookup(soundId).Valid()
            ? Vn_ReplacePCM(soundId, &desc) : Vn_RegisterPCM(soundId, &desc);
        if (result == VN_OK)
            *outContentRevision = engine->registry.Lookup(soundId).contentRevision;
        return result;
    }
    try {
        SweepRetiredGenerations(*engine);
        VnResult result;
        if (engine->registry.Lookup(soundId).Valid()) {
            PCMRegistry::PreparedReplaceToken prepared;
            result = engine->registry.PrepareReplacePCM(
                soundId, &desc, &prepared, loop);
            if (result != VN_OK)
                return result;
            if (CurrentPcmGenerationTouchesGuardedVoice(
                    *engine, prepared.GenerationIdentity()))
                return VN_BACKPRESSURE;
            result = engine->registry.CommitPreparedReplacePCM(&prepared);
        } else {
            result = engine->registry.RegisterPCM(soundId, &desc, nullptr, loop);
        }
        if (result == VN_OK)
            *outContentRevision = engine->registry.Lookup(soundId).contentRevision;
        return result;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }
}

#if HARKEN_ENGINE_DEV
static VnResult PublishResidentVorbis(Engine& engine, VnSoundId soundId, const VnPackByteSpan& media,
                                      std::uint64_t& outContentRevision) {
    try {
        SweepRetiredGenerations(engine);
        const auto current = engine.registry.Lookup(soundId);
        if (current.Valid()) {
            if (engine.registry.HasRetired(soundId)) return VN_IN_USE;
            if (CurrentPcmGenerationTouchesGuardedVoice(engine, current.useCount)) {
                engine.commands.NoteBackpressure();
                return VN_BACKPRESSURE;
            }
        } else if (engine.registry.CookieOf(soundId)) {
            return VN_IN_USE;
        }
        const auto budget = std::min<std::uint64_t>(engine.config.maxPackDecodeStagingBytes, SIZE_MAX);
        std::vector<std::uint8_t> copy;
        if (media.byteCount > budget || media.byteCount > copy.max_size())
            return VN_PACK_RESIDENT_CAPACITY;
        copy.assign(media.bytes, media.bytes + static_cast<std::size_t>(media.byteCount));
        PCMRegistry::PreparedPackSamples samples;
        const auto prepared = engine.registry.PrepareResidentVorbis(
            soundId, std::move(copy), static_cast<std::size_t>(budget), &samples);
        if (prepared != VN_OK) return prepared;
        const auto revision = samples.View().contentRevision;
        const auto result = engine.registry.PublishResidentVorbis(samples);
        if (result == VN_OK) outContentRevision = revision;
        return result;
    } catch (const std::bad_alloc&) {
        detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }
}

VnResult RegisterResidentVorbis(VnSoundId soundId, const VnPackByteSpan& media,
                                std::uint64_t& outContentRevision) {
    auto* engine = detail::g_engine;
    if (!engine || engine->callbackFatalSticky) return VN_NOT_INITIALIZED;
    if (detail::CanonicalSetMutationBlocked()) return VN_IN_USE;
    const auto result = PublishResidentVorbis(*engine, soundId, media, outContentRevision);
    const auto resource = result == VN_OK && engine->trace
        ? tracing::RecordPackBytes(engine->trace.get(), media.bytes, media.byteCount) : 0;
    auto trace = ::TraceStateful(engine, kTraceCallRegisterResidentVorbis);
    if (result == VN_OK)
        trace.ObjectId(soundId).U64(resource).U64(outContentRevision);
    else
        trace.MarkUnreplayable();
    return result;
}
#endif

#if defined(HARKEN_TEST_CORE_INJECTION)
namespace {
PackStagingFault g_packStagingFault = PackStagingFault::None;
} // namespace

void SetPackStagingFaultForTests(PackStagingFault fault) {
    g_packStagingFault = fault;
}

PackStagingFault PackStagingFaultForTests() { return g_packStagingFault; }
#endif

bool PeekPackHeader(const char* utf8Path, std::uint32_t* outVersion,
                    std::uint32_t* outHeaderBytes) {
    // UTF-8 path contract; ill-formed bytes peek as "no readable version"
    // rather than throwing out of this bool-returning probe.
    std::filesystem::path path;
    if (!TryMakeUtf8Path(utf8Path, &path)) {
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    std::uint8_t head[kPackBytes<HkPackFilePrefix>] = {};
    in.read(reinterpret_cast<char*>(head), sizeof head);
    if (in.gcount() != static_cast<std::streamsize>(sizeof head)) {
        return false;
    }
    PackFilePrefix prefix;
    if (!ParsePackRow<HkPackFilePrefix>(head, sizeof head, &prefix)) return false;
    *outVersion = prefix.formatVersion;
    *outHeaderBytes = prefix.headerBytes;
    return true;
}

static VnResult ReadLogicPack(const char* path, PackTable::AlignedBuffer& bytes,
                              PackLogicImage& image) {
    std::uint64_t fileBytes = 0;
    bytes = ReadPackFileAligned(path, &fileBytes);
    if (!bytes) return VN_BAD_PACK;
    const auto parsed = ParsePackV2Image(bytes.get(), fileBytes, &image);
    if (parsed != VN_OK) return parsed;
    return image.containers.empty() ? VN_OK : VN_BAD_PACK;
}

VnResult LoadPackFile(Engine& engine, const char* utf8Path,
                      VnPackHandle* outHandle) {
    PackStaging staging;
    PackTable::MediaFile media;
    const auto read = PrepareSinglePackInput(engine, [&]() -> VnResult {
        std::uint32_t version = 0, headerBytes = 0;
        if (!PeekPackHeader(utf8Path, &version, &headerBytes) ||
            !SupportedPackFormatVersion(version)) return VN_BAD_PACK;
        if (headerBytes == kPackBytes<HkPackMediaFileHeader>)
            return PackTable::ReadMediaFile(utf8Path, media);
        if (headerBytes != kPackBytes<HkPackFileHeader>) return VN_BAD_PACK;
        return ReadLogicPack(utf8Path, staging.bytes, staging.image);
    });
    if (read != VN_OK) return read;
    VariableOperationScope variableOperation(&engine);
    if (media.IsReady()) return engine.packs.Load(std::move(media), engine.registry, outHandle);
    const VnResult closureResult = CheckPackClosureAgainstLoadedState(
        engine, staging.image, 0, staging.providers);
    if (closureResult != VN_OK) {
        return closureResult;
    }
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (PackFaultHit(PackStagingFault::AfterClosure)) {
        return VN_BAD_PACK;
    }
#endif
    const VnResult staged = StagePackLogic(engine, staging);
    if (staged != VN_OK) {
        return staged; // staging released its own reservations
    }
    if (InitialPackVariableDependenciesBlocked(engine, staging.image)) {
        engine.commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    return PrepareAndApplyInitialPackLogic(engine, staging, outHandle);
}

namespace {
// Defined with the revision-replace helpers below; the unload gate
// shares its per-triple ownership screen.
VnResult ScreenPackBindingRemoval(Engine& engine,
                                  const PackLogicRecord& record,
                                  VnBindingId id);

bool SamePackRoute(const PackEffectDynamicRouteEntry& authored,
                   const DynamicRouteDefinition& live) {
    return authored.targetBusId == live.targetBusId &&
           authored.effectSlot == live.effectSlot &&
           authored.routeSlot == live.routeSlot &&
           authored.expectedEffectType == live.targetEffectType &&
           authored.signalForm == live.signalForm &&
           authored.sourceKind == live.sourceKind &&
           authored.tap == live.tap &&
           authored.sourceId == live.sourceId &&
           authored.levelDb == live.levelDb;
}

const PackBusEffectEntry* FindOwnedPackEffect(
    const PackLogicRecord& record, VnBusId busId, std::uint32_t slot) {
    for (const PackBusEffectEntry& effect : record.busEffects) {
        if (effect.busId == busId && effect.slot == slot) {
            return &effect;
        }
    }
    return nullptr;
}

// Pack removal cannot withdraw a probe owned by a different caller.
// A requested withdrawal still reads its source until it has retired.
bool HasSourceProbe(const Engine& engine, BusSlotRef ref) {
    for (std::uint32_t i = 0; i < engine.meterDetectors.Capacity(); ++i) {
        const auto* probe = engine.meterDetectors.RowAt(i);
        if ((probe->state == MeterSystem::State::Installed ||
             probe->state == MeterSystem::State::Withdrawing) &&
            probe->sourceBusIndex == ref.index &&
            probe->identity.sourceBusGeneration == ref.generation) return true;
    }
    return false;
}

VnResult UnloadReversibleResident(Engine& engine,
                                  PackLogicRecord& record) {
    const VnPackHandle handle = record.handle;
    const std::vector<PackEntry>* mediaEntries =
        engine.packs.Entries(handle);
    if (mediaEntries == nullptr) {
        return VN_STALE_HANDLE;
    }
    const bool reversibleOnly =
        mediaEntries->empty() && record.attenuations.empty() &&
        record.bindingDefinitions.empty() &&
        record.bindingAttachments.empty() &&
        record.voiceRecipes.empty();
    if (!reversibleOnly) {
        LogRecord log{};
        log.level = VN_LOG_WARN;
        log.code = kLogCodePackResidentUnloadRefused;
        log.arg0 = handle;
        engine.logicLogRing.Push(log);
        return VN_IN_USE;
    }

    if (PackProviderHasConsumer(engine, handle)) {
        return VN_IN_USE;
    }
    VnResult result = engine.packs.CanUnload(handle, engine.registry);
    if (result != VN_OK) {
        return result;
    }

    if (engine.acceptedBusTopologyRevision == UINT64_MAX) return VN_DEVICE_ERROR;
    const auto removalRevision = engine.acceptedBusTopologyRevision + 1;
    const std::uint32_t busCount = engine.buses.BusCount();
    std::vector<std::uint8_t> dead;
    std::vector<std::uint8_t> removedSendSlots;
    std::vector<std::uint32_t> childFirst;
    std::vector<std::uint32_t> routeRemovals;
    std::vector<std::uint32_t> soloFlips;
    std::vector<std::uint8_t> soloAfterAudible;
    std::vector<CommandRecord> commands;
    try {
        dead.assign(busCount, 0);
        removedSendSlots.assign(engine.busSends.Count(), 0);
        childFirst.reserve(record.buses.size());
        routeRemovals.reserve(record.dynamicRoutes.size());
        soloFlips.reserve(busCount);
        soloAfterAudible.assign(busCount, 0);
        commands.reserve(record.busEffects.size() + busCount + 1);
    } catch (const std::bad_alloc&) {
        harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::PackStorage);
        return VN_BACKPRESSURE;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }

    // Exact Bus identity/provenance, including the authored parent. The full
    // dead set is built before screening descendants and graph references.
    for (const PackBusEntry& authored : record.buses) {
        const std::uint32_t index =
            engine.buses.FindIndex(authored.busId);
        const std::uint32_t parent =
            engine.buses.FindIndex(authored.parentBusId);
        if (index == kInvalidBusIndex || parent == kInvalidBusIndex ||
            index >= engine.busControl.Cookies().size() ||
            engine.busControl.Cookies()[index] != handle ||
            engine.buses.ParentOf(index) != parent || dead[index] != 0) {
            return VN_IN_USE;
        }
        dead[index] = 1;
        childFirst.push_back(index);
    }

    // Every authored Send must still carry this Pack cookie. The removal mask
    // addresses the current immutable candidate, never a configured matrix.
    for (const PackBusSendEntry& authored : record.busSends) {
        const std::uint32_t from =
            engine.buses.FindIndex(authored.fromBusId);
        const std::uint32_t to =
            engine.buses.FindIndex(authored.toBusId);
        if (from == kInvalidBusIndex || to == kInvalidBusIndex) {
            return VN_IN_USE;
        }
        const auto* edge = engine.busSends.Find(from, to);
        if (edge == nullptr || edge->ownerCookie != handle) return VN_IN_USE;
        removedSendSlots[engine.busSends.IndexOf(*edge)] = 1;
    }

    // No foreign child or Send may be removed as collateral damage.
    for (std::uint32_t index = 1; index < busCount; ++index) {
        if (!engine.buses.AliveAt(index) || dead[index] != 0) {
            continue;
        }
        const std::uint32_t parent = engine.buses.ParentOf(index);
        if (parent < busCount && dead[parent] != 0) {
            return VN_IN_USE;
        }
    }
    for (const auto& edge : engine.busSends.Records()) {
        const bool touchesDead = dead[edge.source] != 0 ||
            (edge.target < busCount && dead[edge.target] != 0);
        if (touchesDead && removedSendSlots[engine.busSends.IndexOf(edge)] == 0) return VN_IN_USE;
    }
    auto candidateSends = engine.busSends;
    candidateSends.EraseIf([&](const auto& edge) {
        return removedSendSlots[candidateSends.IndexOf(edge)] != 0;
    });

    // Every Pack Effect must retain its exact Bus/slot/type cookie. Conversely
    // a Bus tombstone may not retire an Effect absent from this removal set.
    for (const PackBusEffectEntry& effect : record.busEffects) {
        const std::uint32_t bus = engine.buses.FindIndex(effect.busId);
        if (bus == kInvalidBusIndex ||
            effect.slot >= engine.config.fxSlotsPerBus ||
            engine.busControl.Effects().Get(bus, effect.slot).owner != handle ||
            engine.busControl.Effects().Get(bus, effect.slot).type !=
                effect.effectType) {
            return VN_IN_USE;
        }
        if (dead[bus] == 0 &&
            engine.effectParamTargets.ClaimedInSlot(
                EffectParamTargetStore::Scope::Bus,
                static_cast<std::uint64_t>(bus),
                engine.buses.GenerationAt(bus), effect.slot)) {
            engine.commands.NoteBackpressure();
            return VN_BACKPRESSURE;
        }
    }
    for (std::uint32_t bus = 0; bus < busCount; ++bus) {
        if (dead[bus] == 0) {
            continue;
        }
        const VnBusId busId = engine.buses.IdAt(bus);
        for (std::uint32_t slot = 0;
             slot < engine.config.fxSlotsPerBus; ++slot) {
            const std::uint32_t type =
                engine.busControl.Effects().Get(bus, slot).type;
            if (type == kEffectTypeNone) {
                continue;
            }
            const PackBusEffectEntry* authored =
                FindOwnedPackEffect(record, busId, slot);
            if (authored == nullptr || authored->effectType != type ||
                engine.busControl.Effects().Get(bus, slot).owner != handle) {
                return VN_IN_USE;
            }
        }
    }

    // Exact route identity and ownership; any foreign route touching a removed
    // Bus or Pack Effect is a foreign reference and blocks the transaction.
    for (const PackEffectDynamicRouteEntry& authored :
         record.dynamicRoutes) {
        const DynamicRouteDefinition* live =
            engine.dynamicRoutes.Find(authored.targetBusId,
                                      authored.effectSlot,
                                      authored.routeSlot);
        if (live == nullptr || live->ownerCookie != handle ||
            live->ownerKind != VN_DYNAMIC_ROUTE_OWNER_PACK ||
            !SamePackRoute(authored, *live)) {
            return VN_IN_USE;
        }
        routeRemovals.push_back(live->tableIndex);
    }
    bool foreignRoute = false;
    engine.dynamicRoutes.ForEachDefinition(
        [&](const DynamicRouteDefinition& route) {
            bool targetsOwnedEffect = false;
            for (const PackBusEffectEntry& effect : record.busEffects) {
                if (effect.busId == route.targetBusId &&
                    effect.slot == route.effectSlot) {
                    targetsOwnedEffect = true;
                    break;
                }
            }
            const bool touchesDead =
                (route.targetBusIndex < busCount &&
                 dead[route.targetBusIndex] != 0) ||
                (route.sourceKind == VN_DYNAMIC_SOURCE_BUS &&
                 route.sourceIndex < busCount &&
                 dead[route.sourceIndex] != 0);
            if (!touchesDead && !targetsOwnedEffect) {
                return;
            }
            bool authoredByPack = false;
            for (const PackEffectDynamicRouteEntry& authored :
                 record.dynamicRoutes) {
                if (route.ownerCookie == handle &&
                    SamePackRoute(authored, route)) {
                    authoredByPack = true;
                    break;
                }
            }
            if (!authoredByPack) {
                foreignRoute = true;
            }
        });
    if (foreignRoute) {
        return VN_IN_USE;
    }

    // Meter and Binding state is outside the reversible four-kind set, so any
    // live reference into a removed Bus/Effect is necessarily foreign.
    for (const auto bus : childFirst) {
        if (HasSourceProbe(engine, engine.buses.RefAt(bus))) return VN_IN_USE;
    }
    bool foreignBinding = false;
    engine.bindings.ForEachAttachment(
        [&](const BindingTable::Attachment& attachment,
            const BindingTable::Definition& definition) {
            if (attachment.busIndex < busCount &&
                dead[attachment.busIndex] != 0) {
                foreignBinding = true;
                return;
            }
            if (attachment.scopeKind !=
                VN_TARGET_SCOPE_BUS_EFFECT_PARAM) {
                return;
            }
            const EffectParamLocator locator =
                UnpackEffectParamLocator(definition.targetId);
            for (const PackBusEffectEntry& effect :
                 record.busEffects) {
                const std::uint32_t bus =
                    engine.buses.FindIndex(effect.busId);
                if (bus == attachment.busIndex &&
                    locator.slot == effect.slot) {
                    foreignBinding = true;
                    return;
                }
            }
        });
    if (foreignBinding) {
        return VN_IN_USE;
    }

    // Live, parked, and pending Voice dry routes and Voice Sends are foreign
    // references. Unload refuses rather than migrating caller gameplay state.
    const auto sendsTouchDead =
        [&](const auto& voiceSends) {
            for (const VoiceSendConfig& send : voiceSends) {
                if (send.active && send.targetBusIndex < busCount &&
                    dead[send.targetBusIndex] != 0) {
                    return true;
                }
            }
            return false;
        };
    bool foreignLiveVoice = false;
    engine.ledger.ForEachLive(
        [&](VnVoiceHandle render, std::uint32_t, std::uint64_t, bool) {
            if (foreignLiveVoice) {
                return;
            }
            const std::uint32_t slot =
                static_cast<std::uint32_t>(render);
            if (slot >= engine.voicePlayFacts.size() ||
                slot >= engine.voiceMirror.Size()) {
                foreignLiveVoice = true;
                return;
            }
            const VoicePlayFacts& facts = engine.voicePlayFacts[slot];
            if ((facts.valid && facts.busIndex < busCount &&
                 dead[facts.busIndex] != 0) ||
                sendsTouchDead(engine.voiceMirror.Sends(slot))) {
                foreignLiveVoice = true;
            }
        });
    if (foreignLiveVoice) {
        return VN_IN_USE;
    }
    for (const PendingStartRecord& pending : engine.pendingStarts) {
        if (!pending.active) {
            continue;
        }
        if ((pending.busIndex < busCount &&
             dead[pending.busIndex] != 0) ||
            sendsTouchDead(pending.voiceSends)) {
            return VN_IN_USE;
        }
    }
    for (const ParkRecord& parked : engine.parkRecords) {
        if (!parked.active) {
            continue;
        }
        if ((parked.facts.busIndex < busCount &&
             dead[parked.facts.busIndex] != 0) ||
            sendsTouchDead(parked.voiceSends)) {
            return VN_IN_USE;
        }
    }

    // Child-first commit order and destroy-equivalent Solo survivor flips are
    // prepared before any plan or command publication.
    std::sort(childFirst.begin(), childFirst.end(),
              [&](std::uint32_t a, std::uint32_t b) {
                  const auto depth = [&](std::uint32_t node) {
                      std::uint32_t value = 0;
                      while (node != 0) {
                          node = engine.buses.ParentOf(node);
                          ++value;
                      }
                      return value;
                  };
                  return depth(a) > depth(b);
              });
    std::uint32_t newSoloActive = engine.busSoloActiveCount;
    for (std::uint32_t bus : childFirst) {
        if (engine.busSoloed[bus] != 0 && newSoloActive > 0) {
            --newSoloActive;
        }
    }
    if (engine.busSoloActiveCount != 0) {
        const auto soloedAfter = [&](std::uint32_t index) {
            return dead[index] == 0 && engine.busSoloed[index] != 0;
        };
        const auto audibleAfter = [&](std::uint32_t index) {
            if (engine.busMuted[index] != 0) {
                return false;
            }
            return newSoloActive == 0 || OnSoloPath(index, busCount,
                [&](std::uint32_t i) { return engine.buses.ParentOf(i); }, soloedAfter);
        };
        for (std::uint32_t bus = 0; bus < busCount; ++bus) {
            if (!engine.buses.AliveAt(bus) || dead[bus] != 0) {
                continue;
            }
            const bool before = BusEffectivelyAudible(engine, bus);
            const bool after = audibleAfter(bus);
            if (before != after) {
                soloFlips.push_back(bus);
                soloAfterAudible[bus] = after ? 1 : 0;
            }
        }
    }

    if (AnyBusVolumeClaimed(engine, soloFlips)) {
        engine.commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }

    for (const PackBusEffectEntry& effect : record.busEffects) {
        CommandRecord command{};
        command.opcode = kOpcodeClearBusEffect;
        command.payload.clearBusEffect.busIndex =
            engine.buses.FindIndex(effect.busId);
        command.payload.clearBusEffect.slot = effect.slot;
        command.payload.clearBusEffect.topologyPlanIndex =
            kInvalidTopologyPlanIndex;
        command.payload.clearBusEffect.dynamicRoutePlanIndex =
            kInvalidDynamicRoutePlanIndex;
        command.payload.clearBusEffect.busGeneration =
            engine.buses.GenerationAt(
                command.payload.clearBusEffect.busIndex);
        commands.push_back(command);
    }
    for (std::uint32_t bus : soloFlips) {
        CommandRecord command{};
        command.opcode = kOpcodeSetBusVolume;
        command.payload.setBusVolume.busIndex = bus;
        command.payload.setBusVolume.volumeDb =
            soloAfterAudible[bus] != 0
                ? engine.busTargets.Reduce(bus, kBusTargetBusVolume)
                : kBusMuteFloorDb;
        command.payload.setBusVolume.rampMs = 0;
        command.payload.setBusVolume.busGeneration =
            engine.buses.GenerationAt(bus);
        commands.push_back(command);
    }
    // Refuse an unsatisfiable size before an unavailable one: a batch this
    // engine could never apply is a configuration mismatch, and telling the
    // caller to retry it would never come true.
    if (!AtomicBatchFitsCapacities(
            engine, static_cast<std::uint32_t>(commands.size() + 1))) {
        ++engine.topologyRefusedCount;
        return VN_INVALID_CONFIG;
    }
    if (!AdmitCommandBatch(
            engine, static_cast<std::uint32_t>(commands.size() + 1))) {
        engine.commands.NoteBackpressure();
        ++engine.topologyRefusedCount;
        return VN_BACKPRESSURE;
    }

    engine.topologyPlans.DrainRetire();
    const std::uint32_t topologyPlan = engine.topologyPlans.AcquireSparse(engine.busSendActive + 1);
    harken::ClearPairedInstallAckIdentity(engine, topologyPlan);
    if (topologyPlan == kInvalidTopologyPlanIndex) {
        ++engine.topologyRefusedCount;
        return VN_BACKPRESSURE;
    }
    engine.dynamicRoutes.DrainAudioMessages();
    std::uint32_t dynamicPlan = engine.dynamicRoutes.AcquirePlan();
    if (dynamicPlan == kInvalidDynamicRoutePlanIndex) {
        engine.topologyPlans.Recycle(topologyPlan);
        return VN_BACKPRESSURE;
    }
    if (!engine.dynamicRoutes.BuildPlanOverlay(
            dynamicPlan, nullptr, 0,
            routeRemovals.empty() ? nullptr : routeRemovals.data(),
            static_cast<std::uint32_t>(routeRemovals.size()))) {
        // BuildPlanOverlay recycles its plan on failure.
        dynamicPlan = kInvalidDynamicRoutePlanIndex;
        engine.topologyPlans.Recycle(topologyPlan);
        return VN_BACKPRESSURE;
    }
    try {
        FillPlan(
            engine, topologyPlan, nullptr, false, kInvalidBusIndex,
            0xFFFFFFFFu, nullptr, 0,
            routeRemovals.empty() ? nullptr : routeRemovals.data(),
            static_cast<std::uint32_t>(routeRemovals.size()), nullptr,
            nullptr, dead.data(), busCount, removedSendSlots.data(),
            static_cast<std::uint32_t>(removedSendSlots.size()));
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        engine.dynamicRoutes.AbandonPlan(dynamicPlan);
        engine.topologyPlans.Recycle(topologyPlan);
        return VN_BACKPRESSURE;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        engine.dynamicRoutes.AbandonPlan(dynamicPlan);
        engine.topologyPlans.Recycle(topologyPlan);
        return VN_DEVICE_ERROR;
    }
    CommandRecord swap{};
    swap.opcode = kOpcodeSetBusTopologyPlan;
    swap.payload.setBusTopologyPlan.planIndex = topologyPlan;
    swap.payload.setBusTopologyPlan.dynamicRoutePlanIndex = dynamicPlan;
    swap.payload.setBusTopologyPlan.connectFrom = kInvalidBusIndex;
    swap.payload.setBusTopologyPlan.acceptedGraphRevision = removalRevision;
    swap.payload.setBusTopologyPlan.batchCommandCount =
        static_cast<std::uint32_t>(commands.size() + 1);
    commands.insert(commands.begin(), swap); // capacity was reserved above

    CommandQueue::BatchReservation reservation{};
    CommandQueue::PreparedBatchProof proof;
    if (!engine.busControl.PrepareRetirements(childFirst.size()) ||
        !std::all_of(childFirst.begin(), childFirst.end(), [&](auto slot) {
            return engine.busControl.CanRetire(engine.buses.RefAt(slot), removalRevision);
        }) ||
        !engine.commands.ReserveBatch(static_cast<std::uint32_t>(commands.size()), &reservation) ||
        !PrepareTopologyActivity(engine, engine.topologyPlans.View(topologyPlan), reservation, commands, proof)) {
        engine.commands.CancelReservedBatch(&reservation);
        engine.dynamicRoutes.AbandonPlan(dynamicPlan);
        engine.topologyPlans.Recycle(topologyPlan);
        return VN_BACKPRESSURE;
    }
    const std::uint64_t dynamicPlanRevision =
        engine.dynamicRoutes.PlanRevision(dynamicPlan);

    // Non-failing commit tail. The old audio plans retain their own tap pins
    // until retirement; clearing definitions releases only the logic refs.
    for (std::uint32_t tableIndex : routeRemovals) {
        engine.dynamicRoutes.CommitClear(tableIndex,
                                         dynamicPlanRevision);
    }
    for (const PackBusEffectEntry& effect : record.busEffects) {
        const std::uint32_t bus = engine.buses.FindIndex(effect.busId);
        engine.busControl.PublishEffect(engine.buses.RefAt(bus), effect.slot, {}, {});
        engine.effectParamTargets.ClearSlot(
            EffectParamTargetStore::Scope::Bus,
            static_cast<std::uint64_t>(bus),
            engine.buses.GenerationAt(bus), effect.slot);
    }
    engine.busSends.Swap(candidateSends);
    engine.busSendActive = engine.busSends.Count();
    for (std::uint32_t bus : childFirst) {
        const auto ref = engine.buses.RefAt(bus);
        engine.busControl.Retire(ref, removalRevision);
        ClearRetiredBusPropertiesV1(engine, ref);
    }
    engine.busSoloActiveCount = newSoloActive;
    engine.acceptedBusTopologyRevision = removalRevision;
    const auto published = engine.commands.ConsumePreparedBatch(std::move(proof));
    assert(published.Count() == commands.size());
    (void)published;
    for (const auto& command : commands) engine.NoteBusSettingCommand(command);
    ++engine.topologyPlanCount;
    engine.packs.CommitUnloadEmptyResident(handle);
    engine.logicPacks.Release(handle);
    return VN_OK;
}
} // namespace

namespace {
bool PackUnloadTouchesGuardedCompletion(
    Engine& engine, const PackLogicRecord& record) {
    if (PackCurrentMediaTouchesGuardedVoice(engine, record.handle)) {
        return true;
    }
    for (VnBindingId id : record.bindingDefinitions) {
        const BindingTable::Definition* definition = engine.bindings.Find(id);
        if (definition != nullptr &&
            definition->ownerCookie == record.handle &&
            definition->scopeKind == kTargetScopeVoice &&
            definition->targetId == kTargetVoicePitch &&
            BindingReplaceTouchesGuardedVoice(engine, id)) {
            return true;
        }
    }
    for (const PackBindingAttachmentEntry& attachment :
         record.bindingAttachments) {
        const BindingTable::Definition* definition =
            engine.bindings.Find(attachment.bindingId);
        if (definition != nullptr &&
            definition->scopeKind == kTargetScopeVoice &&
            definition->targetId == kTargetVoicePitch &&
            engine.bindings.HasOwnedAttachment(
                attachment.bindingId, attachment.scopeKind,
                attachment.objectId, record.handle) &&
            BindingDetachTouchesGuardedVoice(
                engine, attachment.bindingId, attachment.objectId)) {
            return true;
        }
    }
    return false;
}
} // namespace

VnResult UnloadPackV2(Engine& engine, VnPackHandle handle) {
    PackLogicRecord* record = engine.logicPacks.RecordFor(handle);
    if (record == nullptr) {
        return VN_STALE_HANDLE; // caller checked; defensive
    }
    // A staged revision is in its gap: the pack cannot leave while an
    // activation (holding reservations against this very ledger) is
    // scheduled. Activate or discard first — one gap at a time.
    if (engine.logicPacks.PendingFor(handle) != nullptr) {
        return VN_IN_USE;
    }
    if (record->packKind == HK_PACK_KIND_RESIDENT) {
        return UnloadReversibleResident(engine, *record);
    }
    if (PackProviderHasConsumer(engine, handle)) {
        return VN_IN_USE;
    }

    if (PackUnloadTouchesGuardedCompletion(engine, *record)) {
        engine.commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }

    // Whole-unload gates, all before the first mutation: the refusal is
    // as all-or-nothing as the load.
    VnResult r = engine.packs.CanUnload(handle, engine.registry);
    if (r != VN_OK) {
        return r;
    }
    for (VnBindingId id : record->bindingDefinitions) {
        // A recorded definition the caller has since unregistered (and
        // possibly re-registered under the same id) is no longer the
        // pack's to screen or to remove — the provenance imprint, not
        // the id, decides (the v1 cookie rule).
        if (engine.bindings.DefinitionOwnerOf(id) != handle) {
            continue;
        }
        // Only this pack's still-present own attachments may reference
        // the definition (they detach below); anything else — a foreign
        // triple, a live/parked/pending instance — refuses. The shared
        // screen decides ownership per exact imprinted triple.
        r = ScreenPackBindingRemoval(engine, *record, id);
        if (r != VN_OK) {
            return r;
        }
    }

    // Gates all green: the mutations below cannot refuse. Reverse of the
    // apply order — attachments, actions, definitions, then media + the slot
    // itself.
    for (std::size_t i = record->bindingAttachments.size(); i-- > 0;) {
        const PackBindingAttachmentEntry& attachment =
            record->bindingAttachments[i];
        // A recorded triple the caller already detached is no longer the
        // pack's to touch (the v1 cookie rule) — and a SAME triple the
        // caller re-attached after detaching carries a caller imprint,
        // which the ownership probe distinguishes where bare existence
        // cannot. Both skip benignly, never a defect.
        if (!engine.bindings.HasOwnedAttachment(attachment.bindingId,
                                                attachment.scopeKind,
                                                attachment.objectId,
                                                handle)) {
            continue;
        }
        r = DetachBinding(engine, attachment.bindingId, attachment.scopeKind,
                          attachment.objectId);
        if (r != VN_OK) {
            NotePackApplyDefect(engine, attachment.bindingId, r);
        }
    }
    for (std::size_t i = record->bindingDefinitions.size(); i-- > 0;) {
        // A definition the caller took over (unregister + same-id
        // re-register) carries a caller imprint: not the pack's to
        // remove — the cookie-rule skip, mirroring the screen above.
        if (engine.bindings.DefinitionOwnerOf(record->bindingDefinitions[i]) !=
            handle) {
            continue;
        }
        r = UnregisterPackBinding(engine, record->bindingDefinitions[i],
                                  handle);
        if (r != VN_OK) {
            NotePackApplyDefect(engine, record->bindingDefinitions[i], r);
        }
    }
    r = engine.packs.Unload(handle, engine.registry);
    if (r != VN_OK) {
        NotePackApplyDefect(engine, handle, r);
        return r;
    }
    engine.logicPacks.Release(handle);
    return VN_OK;
}

// --- pack revision replace (section 19.5) ---

namespace {

const PackLogicImage::Stamp* FindStamp(
    const std::vector<PackLogicImage::Stamp>& stamps, std::uint32_t kind,
    VnObjectId id) {
    for (const PackLogicImage::Stamp& stamp : stamps) {
        if (stamp.kind == kind && stamp.id == id) {
            return &stamp;
        }
    }
    return nullptr;
}

// The section-5.4 reference screen for removing one of this pack's
// binding definitions: everything beyond the pack's OWN attachments
// (which detach as part of the same activation) refuses — a foreign
// attachment, a live voice instance, a parked identity, a pinned
// pending-start set. Shared by the unload gate's logic and the replace
// diff, phrased against the ledger record.
VnResult ScreenPackBindingRemoval(Engine& engine,
                                  const PackLogicRecord& record,
                                  VnBindingId id) {
    // Ownership is per exact IMPRINTED triple, never count arithmetic or
    // bare existence: a recorded triple the caller has since detached is
    // no longer the pack's (the v1 cookie rule) — and one the caller
    // detached and re-attached VERBATIM is a caller-imprinted rebirth
    // that existence alone cannot tell from the pack's own. Only triples
    // that are live and still carry this pack's imprint count as own;
    // everything beyond them on the definition is foreign and refuses.
    std::uint32_t presentOwn = 0;
    for (const PackBindingAttachmentEntry& attachment :
         record.bindingAttachments) {
        if (attachment.bindingId == id &&
            engine.bindings.HasOwnedAttachment(id, attachment.scopeKind,
                                               attachment.objectId,
                                               record.handle)) {
            ++presentOwn;
        }
    }
    if (engine.bindings.AttachmentCountOf(id) > presentOwn) {
        return VN_IN_USE;
    }
    bool foreignRecipeReferenced = false;
    engine.logicPacks.ForEachRecord(
        [&record, id,
         &foreignRecipeReferenced](const PackLogicRecord& candidate) {
            if (candidate.handle == record.handle) {
                return;
            }
            for (const PackLogicImage::VoiceRecipe& recipe :
                 candidate.voiceRecipes) {
                for (VnBindingId recipeBinding : recipe.Bindings()) {
                    if (recipeBinding == id) {
                        foreignRecipeReferenced = true;
                        return;
                    }
                }
            }
        });
    if (foreignRecipeReferenced) {
        return VN_IN_USE;
    }
    bool referenced = false;
    engine.params.ForEachInstanceOf(id, [&](VnVoiceHandle render) {
        if (engine.voices.IsAlive(render)) {
            referenced = true;
        }
    });
    // Voice-effect apply instances reference the definition just as built-in
    // instances do, and the pack gate must screen them in the SAME atomic
    // preflight — otherwise a pack-owned scope-2 definition applied to a live or
    // parked voice would pass this gate, the unload would begin mutating, and the
    // inner UnregisterBinding would then refuse VN_IN_USE mid-unwind, breaking
    // the gate's all-or-nothing contract. A parked instance keeps its slot, so
    // this one scan catches the parked case too (unconditional reference), while
    // a live one references while its render identity is alive.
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
    return VN_OK;
}

    // Removal screens shared by the call-time staging and the activation
    // re-screen: a removed or identity-changed definition may have no
    // reference beyond the pack's own attachments.
VnResult ScreenPackRevisionRemovals(Engine& engine,
                                    const PackLogicRecord& record,
                                    const PackPendingRevision& revision) {
    for (const auto& bus : revision.removeBuses) {
        const auto ref = engine.buses.FindRef(bus.busId);
        if (ref.Valid() && HasSourceProbe(engine, ref)) return VN_IN_USE;
    }
    for (std::size_t i = 0;
         i < revision.removeBindingDefs.size(); ++i) {
        const VnBindingId id = revision.removeBindingDefs[i];
        // A definition the caller took over during the gap is no longer
        // the pack's to remove or to screen (the cookie rule): the apply
        // skips it, so its foreign references must not block this
        // revision either.
        if (engine.bindings.DefinitionOwnerOf(id) != revision.handle) {
            continue;
        }
        const VnResult r = ScreenPackBindingRemoval(engine, record, id);
        if (r != VN_OK) {
            return r;
        }
    }
    return VN_OK;
}

// Conflict + capacity + structural screens over the revision's diff,
// against CURRENT engine state. Runs at the call (after the diff) and
// again at activation (the gap re-screen): everything here is
// side-effect-free and answerable from live state, so drift between the
// two runs surfaces as an activation discard, never as an apply refusal.
VnResult ScreenPackRevision(Engine& engine, const PackLogicRecord& record,
                            const PackPendingRevision& revision) {
    const PackLogicImage& image = revision.image;

    {
        const VnResult r =
            ValidatePackVoiceRecipes(engine, image, revision.handle);
        if (r != VN_OK) {
            return r;
        }
    }
    for (const PackBindingAttachmentEntry& attachment :
         image.bindingAttachments) {
        const VnResult r =
            ValidatePackBusEffectAttachment(engine, image, attachment);
        if (r != VN_OK) {
            return r;
        }
    }

    // Coarse provider protection, re-run at activation too (a consumer
    // loaded DURING the gap counts): any removal a loaded consumer could
    // have resolved through refuses while a consumer exists. Per-entry
    // consumer edges are not recorded, so the gate is conservative — it
    // never orphans, it only over-refuses.
    const bool removesReferenceable = !revision.removeBindingDefs.empty() ||
        PackReplacementRemovesMedia(engine, revision.handle, image.media);
    if (removesReferenceable && PackProviderHasConsumer(engine, revision.handle)) {
        return VN_IN_USE;
    }

    // Media: the v1 replace gates (retiring bound, foreign ownership).
    VnResult r = engine.packs.CanReplacePreparedV2(revision.handle, image.media, engine.registry);
    if (r != VN_OK) {
        return r;
    }

    // Every retained resident object must still be the exact live object this
    // pack installed. The ledger is historical; a caller may destroy/recreate
    // a Bus id or disconnect/reconnect the same Send endpoints during the
    // revision gap. Validate the live dense slot, authored parent, and
    // provenance imprint before any reservation or mutation.
    for (const PackBusEntry& oldBus : record.buses) {
        const std::uint32_t busIndex =
            engine.buses.FindIndex(oldBus.busId);
        if (busIndex == kInvalidBusIndex ||
            busIndex >= engine.busControl.Cookies().size() ||
            engine.busControl.Cookies()[busIndex] != revision.handle) {
            return VN_IN_USE;
        }
        const std::uint32_t parentIndex =
            engine.buses.ParentOf(busIndex);
        if (parentIndex >= engine.buses.BusCount() ||
            !engine.buses.AliveAt(parentIndex) ||
            engine.buses.IdAt(parentIndex) != oldBus.parentBusId) {
            return VN_IN_USE;
        }
    }
    for (const PackBusSendEntry& oldSend : record.busSends) {
        const std::uint32_t from =
            engine.buses.FindIndex(oldSend.fromBusId);
        const std::uint32_t to =
            engine.buses.FindIndex(oldSend.toBusId);
        if (from == kInvalidBusIndex || to == kInvalidBusIndex) {
            return VN_IN_USE;
        }
        const auto* edge = engine.busSends.Find(from, to);
        if (edge == nullptr || edge->ownerCookie != revision.handle) return VN_IN_USE;
    }

    r = ScreenPackRevisionRemovals(engine, record, revision);
    if (r != VN_OK) {
        return r;
    }

    // Added buses: vacant ids and the capacity of the table.
    for (std::size_t index : revision.addBuses) {
        const PackBusEntry& bus = image.buses[index];
        if (bus.busId == VnObjectId{}) {
            return VN_BAD_PACK;
        }
        if (engine.buses.FindIndex(bus.busId) != kInvalidBusIndex) {
            return VN_IN_USE;
        }
    }
    if (!engine.PrepareAdditionalBusDefinitions(revision.addBuses.size())) return VN_BACKPRESSURE;
    for (const PackBusEffectEntry& oldEffect : record.busEffects) {
        const std::uint32_t busIndex =
            engine.buses.FindIndex(oldEffect.busId);
        if (busIndex == kInvalidBusIndex ||
            engine.busControl.Effects().Get(busIndex, oldEffect.slot).owner !=
                revision.handle) {
            return VN_BAD_PACK;
        }
    }
    std::array<std::uint32_t, kMaxEffectTypeStats> newInstances{};
    for (std::size_t i = 0; i < image.busEffects.size(); ++i) {
        const PackBusEffectEntry& effect = image.busEffects[i];
        const EffectRegistryRow* row = FindEffectRow(effect.effectType);
        if (row == nullptr ||
            (row->hostScopeMask & VN_EFFECT_HOST_SCOPE_BUS) == 0 ||
            effect.slot >= engine.config.fxSlotsPerBus ||
            effect.faderPointGuard > engine.config.fxSlotsPerBus ||
            effect.descriptorVintage != row->descriptorVintage ||
            effect.paramCount != row->paramCount ||
            effect.paramBytes != row->paramCount * sizeof(float)) {
            return VN_BAD_PACK;
        }
        for (std::uint32_t p = 0; p < effect.paramCount; ++p) {
            if (ValidateEffectParam(effect.effectType, p, effect.params[p],
                                    engine.config.mixRate.SampleRate()) !=
                                VN_OK) {
                return VN_BAD_PACK;
            }
        }
        const std::uint32_t busIndex =
            engine.buses.FindIndex(effect.busId);
        bool oldIdentity = false;
        for (const PackBusEffectEntry& oldEffect : record.busEffects) {
            if (oldEffect.busId == effect.busId &&
                oldEffect.slot == effect.slot) {
                oldIdentity = true;
                break;
            }
        }
        if (busIndex != kInvalidBusIndex) {
            if (engine.busFaderAfterSlots[busIndex] !=
                    effect.faderPointGuard ||
                (oldIdentity
                     ? engine.busControl.Effects().Get(busIndex, effect.slot).owner !=
                           revision.handle
                     : engine.busControl.Effects().Get(busIndex, effect.slot).type !=
                               kEffectTypeNone ||
                           engine.busControl.Effects().Get(busIndex, effect.slot).owner != 0)) {
                return VN_BAD_PACK;
            }
        } else if (effect.faderPointGuard !=
                   engine.config.fxSlotsPerBus) {
            return VN_BAD_PACK;
        }
        bool needsInstance = false;
        for (std::size_t index : revision.addBusEffects) {
            needsInstance |= index == i;
        }
        for (std::size_t index : revision.replaceBusEffects) {
            needsInstance |= index == i;
        }
        if (needsInstance) {
            ++newInstances[effect.effectType];
        }
    }
    engine.effectBank.DrainRetire();
    for (std::uint32_t type = 0; type < newInstances.size(); ++type) {
        std::uint32_t heldByRevision = 0;
        for (const PackBusEffectReservation& reservation :
             revision.busEffectRefs) {
            if (reservation.ref.type == type) {
                ++heldByRevision;
            }
        }
        const auto remaining = newInstances[type] > heldByRevision
            ? newInstances[type] - heldByRevision : 0u;
        if (remaining != 0 && !engine.effectBank.EnsureAvailable(type, remaining)) {
            return VN_NO_EFFECT;
        }
    }
    for (const PackBusEffectEntry& gone : revision.removeBusEffects) {
        const std::uint32_t busIndex =
            engine.buses.FindIndex(gone.busId);
        bool foreignRoute = false;
        engine.dynamicRoutes.ForEachDefinition(
            [&](const DynamicRouteDefinition& route) {
                if (route.targetBusIndex == busIndex &&
                    route.effectSlot == gone.slot &&
                    route.ownerCookie != revision.handle) {
                    foreignRoute = true;
                }
            });
        if (foreignRoute) {
            return VN_IN_USE;
        }
    }
    for (std::size_t index : revision.replaceBusEffects) {
        const PackBusEffectEntry& effect = image.busEffects[index];
        const std::uint32_t busIndex =
            engine.buses.FindIndex(effect.busId);
        bool foreignRoute = false;
        engine.dynamicRoutes.ForEachDefinition(
            [&](const DynamicRouteDefinition& route) {
                if (route.targetBusIndex == busIndex &&
                    route.effectSlot == effect.slot &&
                    route.ownerCookie != revision.handle) {
                    foreignRoute = true;
                }
            });
        if (foreignRoute) {
            return VN_IN_USE;
        }
    }
    for (const PackEffectDynamicRouteEntry& oldRoute :
         record.dynamicRoutes) {
        const DynamicRouteDefinition* live = engine.dynamicRoutes.Find(
            oldRoute.targetBusId, oldRoute.effectSlot,
            oldRoute.routeSlot);
        if (live == nullptr || live->ownerCookie != revision.handle) {
            return VN_BAD_PACK;
        }
    }
    const std::uint32_t finalRoutes =
        engine.dynamicRoutes.ActiveRouteCount() -
        static_cast<std::uint32_t>(record.dynamicRoutes.size()) +
        static_cast<std::uint32_t>(image.dynamicRoutes.size());
    if (finalRoutes > engine.dynamicRoutes.RouteCapacity()) {
        return VN_NO_DYNAMIC_ROUTE;
    }
    // Send-slot budgets per from-bus under the diff, then the combined
    // cycle check with removals honored (the plan republish re-sorts the
    // real graph, so it must be provably acyclic here).
    {
        CombinedBusGraph graph;
        graph.engine = &engine;
        graph.image = &image;
        graph.existing = engine.buses.BusCount();
        graph.total =
            graph.existing + static_cast<std::uint32_t>(image.buses.size());
        graph.addSends = &revision.addSends;
        graph.removeSends = &revision.removeSends;
        graph.replaceDynamicRouteOwner = revision.handle;
        if (!CombinedBusGraphAcyclic(graph)) {
            return VN_BAD_PACK;
        }
        // Added edges must not already exist outside the diff (a foreign
        // or gap-created edge between the same endpoints).
        for (const PackBusSendEntry& send : revision.addSends) {
            const std::uint32_t from = engine.buses.FindIndex(send.fromBusId);
            const std::uint32_t to = engine.buses.FindIndex(send.toBusId);
            if (from == kInvalidBusIndex || to == kInvalidBusIndex) {
                continue; // an endpoint is an added bus: no live edge
            }
            if (engine.busSends.Find(from, to) != nullptr) return VN_IN_USE;
        }
    }
    // Binding definitions and attachments, with net-arithmetic capacity.
    for (std::size_t index : revision.addBindingDefs) {
        const PackLogicImage::BindingDefinition& def =
            image.bindingDefinitions[index];
        const UnpackedBindingCurve& curve = revision.bindingCurves[index];
        r = engine.bindings.CanRegister(
            def.id, def.desc.variableId, def.desc.targetScopeKind,
            def.desc.targetId, curve.points, curve.handles, curve.pointCount,
            def.desc.transitionMs);
        // An identity-changed definition re-registers its own id, which
        // is still live at screening time: IN_USE then certifies a valid
        // desc (content checks run first). A genuinely NEW id must screen
        // clean of everything but the pool — IN_USE on it means the gap
        // took the id, while a pool-full result is deferred to the net
        // arithmetic below (the same revision's removals free their
        // slots before the adds land, so a full pool at screening time
        // does not mean a full pool at the add).
        bool reRegistersOwnId = false;
        for (VnBindingId gone : revision.removeBindingDefs) {
            if (gone == def.id) {
                reRegistersOwnId = true;
                break;
            }
        }
        // The IN_USE certificate is honored only when the live holder of
        // the id still carries THIS pack's imprint: a caller who took the
        // id over during the gap (unregister + re-register) must surface
        // as a conflict, not be silently unregistered by the apply.
        const bool acceptable =
            r == VN_OK || r == kResultNoBinding ||
            (reRegistersOwnId && r == VN_IN_USE &&
             engine.bindings.DefinitionOwnerOf(def.id) == revision.handle);
        if (!acceptable) {
            return r;
        }
    }
    for (std::size_t index : revision.reviseBindingDefs) {
        const PackLogicImage::BindingDefinition& def =
            image.bindingDefinitions[index];
        const UnpackedBindingCurve& curve = revision.bindingCurves[index];
        const BindingTable::Definition* live =
            engine.bindings.Find(def.id);
        if (live == nullptr) {
            return VN_UNKNOWN_ID;
        }
        if (live->ownerCookie != revision.handle) {
            // The caller took the id over during the gap: even an
            // identical-identity same-id definition is not the pack's to
            // revise in place.
            return VN_IN_USE;
        }
        if (live->variableId != def.desc.variableId ||
            live->scopeKind != def.desc.targetScopeKind ||
            live->targetId != def.desc.targetId) {
            return VN_INVALID_ARG; // identity drifted; the diff is stale
        }
        r = engine.bindings.CanRegister(
            def.id, def.desc.variableId, def.desc.targetScopeKind,
            def.desc.targetId, curve.points, curve.handles, curve.pointCount,
            def.desc.transitionMs);
        if (r != VN_IN_USE) {
            return r == VN_OK ? VN_UNKNOWN_ID : r;
        }
    }
    // Net capacity credits ONLY removals that are live and still this
    // pack's (the imprint decides): a removal whose target the caller
    // already detached or took over frees nothing at the apply, so
    // crediting it would admit adds the pool cannot actually seat.
    std::size_t fundedDefRemovals = 0;
    for (VnBindingId gone : revision.removeBindingDefs) {
        if (engine.bindings.DefinitionOwnerOf(gone) == revision.handle) {
            ++fundedDefRemovals;
        }
    }
    std::size_t fundedAttachmentRemovals = 0;
    for (const PackBindingAttachmentEntry& gone :
         revision.removeAttachments) {
        if (engine.bindings.HasOwnedAttachment(gone.bindingId, gone.scopeKind,
                                               gone.objectId,
                                               revision.handle)) {
            ++fundedAttachmentRemovals;
        }
    }
    if (!engine.bindings.PrepareCapacity(
            engine.bindings.DefinitionCount() - fundedDefRemovals + revision.addBindingDefs.size(),
            engine.bindings.AttachmentCount() - fundedAttachmentRemovals + revision.addAttachments.size())) {
        return VN_OUT_OF_MEMORY;
    }
    for (const PackBindingAttachmentEntry& attachment :
         revision.addAttachments) {
        for (const PackLogicImage::BindingDefinition& def :
             image.bindingDefinitions) {
            if (def.id == attachment.bindingId) {
                if (def.desc.targetScopeKind != attachment.scopeKind) {
                    return VN_INVALID_ARG;
                }
                break;
            }
        }
        // The duplicate/admission check is skipped ONLY in the two
        // provably safe shapes: (a) the identical triple is removed by
        // this very revision AND is still live under THIS pack's imprint
        // (a genuine remove + add pair — the live duplicate detaches
        // before the re-attach; a same-triple caller rebirth carries a
        // caller imprint and is NOT a safe twin), or (b) the definition
        // id is not registered at all (no live attachment can reference
        // an unregistered definition). Everything else — kept pack
        // definitions included — runs the real admission, so a triple an
        // external caller attached during the gap surfaces as VN_IN_USE
        // here and discards the revision instead of reaching the apply
        // path and corrupting ownership.
        bool removedTwin = false;
        for (const PackBindingAttachmentEntry& gone :
             revision.removeAttachments) {
            if (gone.bindingId == attachment.bindingId &&
                gone.scopeKind == attachment.scopeKind &&
                gone.objectId == attachment.objectId) {
                removedTwin = engine.bindings.HasOwnedAttachment(
                    gone.bindingId, gone.scopeKind, gone.objectId,
                    revision.handle);
                break;
            }
        }
        const bool liveDefinition =
            engine.bindings.Find(attachment.bindingId) != nullptr;
        if (!removedTwin && liveDefinition) {
            r = engine.bindings.CanAttach(attachment.bindingId,
                                          attachment.scopeKind,
                                          attachment.objectId);
            // A full pool defers to the net arithmetic below: this
            // revision's removals detach before the adds attach, so
            // pool-full at screening time is not pool-full at the add.
            // Everything else — the duplicate a gap caller attached
            // included — refuses here.
            if (r != VN_OK && r != kResultNoBinding) {
                return r;
            }
        }
    }

    return VN_OK;
}

bool PackRevisionTouchesGuardedCompletion(
    Engine& engine, const PackPendingRevision& revision) {
    if (PackCurrentMediaTouchesGuardedVoice(engine, revision.handle)) {
        return true;
    }
    const auto guardedPitchDefinition = [&](VnBindingId id) {
        const BindingTable::Definition* definition =
            engine.bindings.Find(id);
        return definition != nullptr &&
               definition->scopeKind == kTargetScopeVoice &&
               definition->targetId == kTargetVoicePitch &&
               BindingReplaceTouchesGuardedVoice(engine, id);
    };
    for (std::size_t imageIndex : revision.reviseBindingDefs) {
        if (guardedPitchDefinition(
                revision.image.bindingDefinitions[imageIndex].id)) {
            return true;
        }
    }
    for (VnBindingId id : revision.removeBindingDefs) {
        if (guardedPitchDefinition(id)) {
            return true;
        }
    }
    for (const PackBindingAttachmentEntry& attachment :
         revision.removeAttachments) {
        const BindingTable::Definition* definition =
            engine.bindings.Find(attachment.bindingId);
        if (definition != nullptr &&
            definition->scopeKind == kTargetScopeVoice &&
            definition->targetId == kTargetVoicePitch &&
            BindingDetachTouchesGuardedVoice(
                engine, attachment.bindingId, attachment.objectId)) {
            return true;
        }
    }
    return false;
}

// Computes the per-kind diff between the loaded revision (the ledger
// record + its stamps) and the incoming image, enforcing the removal
// legality rules: attenuation profiles never shrink; Pack-owned Buses use
// complete-snapshot semantics; send edges, attachments, and every content
// kind diff freely; an identity-changed binding
// definition becomes remove + add and drags its kept attachments along.
VnResult DiffPackRevision(Engine& engine, const PackLogicRecord& record,
                          PackPendingRevision& revision) {
    const PackLogicImage& image = revision.image;

    // Buses.
    for (const PackBusEntry& oldBus : record.buses) {
        bool present = false;
        for (const PackBusEntry& bus : image.buses) {
            if (bus.busId == oldBus.busId) {
                present = true;
                break;
            }
        }
        if (!present) {
            revision.removeBuses.push_back(oldBus);
        }
    }
    std::vector<std::size_t> pendingAdds;
    for (std::size_t i = 0; i < image.buses.size(); ++i) {
        const PackBusEntry& bus = image.buses[i];
        const PackLogicImage::Stamp* oldStamp =
            FindStamp(record.stamps, HK_PACK_ENTRY_KIND_BUS, bus.busId);
        const PackLogicImage::Stamp* newStamp =
            FindStamp(image.stamps, HK_PACK_ENTRY_KIND_BUS, bus.busId);
        if (oldStamp != nullptr) {
            if (newStamp == nullptr ||
                newStamp->checksum != oldStamp->checksum) {
                revision.reparentBuses.push_back(i);
            }
            continue;
        }
        pendingAdds.push_back(i);
    }
    // Parent-first creation order over the additions (kept and live
    // buses resolve through the bus table).
    {
        std::vector<bool> placed(pendingAdds.size(), false);
        bool progressed = true;
        while (revision.addBuses.size() < pendingAdds.size() && progressed) {
            progressed = false;
            for (std::size_t p = 0; p < pendingAdds.size(); ++p) {
                if (placed[p]) {
                    continue;
                }
                const VnBusId parent =
                    image.buses[pendingAdds[p]].parentBusId;
                bool parentReady =
                    engine.buses.FindIndex(parent) != kInvalidBusIndex;
                if (!parentReady) {
                    for (std::size_t ordered : revision.addBuses) {
                        if (image.buses[ordered].busId == parent) {
                            parentReady = true;
                            break;
                        }
                    }
                }
                if (parentReady) {
                    placed[p] = true;
                    revision.addBuses.push_back(pendingAdds[p]);
                    progressed = true;
                }
            }
        }
        if (revision.addBuses.size() != pendingAdds.size()) {
            return VN_INVALID_ARG; // a parent cycle among added buses
        }
    }

    // Send edges, by (from, to) identity.
    for (const PackBusSendEntry& oldSend : record.busSends) {
        const PackBusSendEntry* kept = nullptr;
        for (const PackBusSendEntry& send : image.busSends) {
            if (send.fromBusId == oldSend.fromBusId &&
                send.toBusId == oldSend.toBusId) {
                kept = &send;
                break;
            }
        }
        if (kept == nullptr) {
            revision.removeSends.push_back(oldSend);
        } else if (kept->levelDb != oldSend.levelDb) {
            revision.relevelSends.push_back(*kept);
        }
    }
    for (const PackBusSendEntry& send : image.busSends) {
        bool existed = false;
        for (const PackBusSendEntry& oldSend : record.busSends) {
            if (oldSend.fromBusId == send.fromBusId &&
                oldSend.toBusId == send.toBusId) {
                existed = true;
                break;
            }
        }
        if (!existed) {
            revision.addSends.push_back(send);
        }
    }

    // Bus Effects diff by authored target identity, never directory ordinal.
    for (const PackBusEffectEntry& oldEffect : record.busEffects) {
        const PackBusEffectEntry* kept = nullptr;
        std::size_t keptIndex = 0;
        for (std::size_t i = 0; i < image.busEffects.size(); ++i) {
            if (image.busEffects[i].busId == oldEffect.busId &&
                image.busEffects[i].slot == oldEffect.slot) {
                kept = &image.busEffects[i];
                keptIndex = i;
                break;
            }
        }
        if (kept == nullptr) {
            revision.removeBusEffects.push_back(oldEffect);
        } else if (kept->effectType != oldEffect.effectType ||
                   kept->effectId != oldEffect.effectId) {
            revision.replaceBusEffects.push_back(keptIndex);
        } else if (kept->bypass != oldEffect.bypass ||
                   kept->faderPointGuard != oldEffect.faderPointGuard ||
                   kept->paramCount != oldEffect.paramCount ||
                   !std::equal(kept->params.begin(),
                               kept->params.begin() + kept->paramCount,
                               oldEffect.params.begin())) {
            revision.reviseBusEffects.push_back(keptIndex);
        }
    }
    for (std::size_t i = 0; i < image.busEffects.size(); ++i) {
        bool existed = false;
        for (const PackBusEffectEntry& oldEffect : record.busEffects) {
            if (oldEffect.busId == image.busEffects[i].busId &&
                oldEffect.slot == image.busEffects[i].slot) {
                existed = true;
                break;
            }
        }
        if (!existed) {
            revision.addBusEffects.push_back(i);
        }
    }

    const auto sameRouteIdentity =
        [](const PackEffectDynamicRouteEntry& a,
           const PackEffectDynamicRouteEntry& b) {
            return a.targetBusId == b.targetBusId &&
                   a.effectSlot == b.effectSlot &&
                   a.routeSlot == b.routeSlot;
        };
    const auto sameRoute = [&](const PackEffectDynamicRouteEntry& a,
                               const PackEffectDynamicRouteEntry& b) {
        return sameRouteIdentity(a, b) &&
               a.expectedEffectType == b.expectedEffectType &&
               a.signalForm == b.signalForm &&
               a.sourceKind == b.sourceKind && a.tap == b.tap &&
               a.sourceId == b.sourceId && a.levelDb == b.levelDb;
    };
    for (const PackEffectDynamicRouteEntry& oldRoute :
         record.dynamicRoutes) {
        const PackEffectDynamicRouteEntry* kept = nullptr;
        std::size_t keptIndex = 0;
        for (std::size_t i = 0; i < image.dynamicRoutes.size(); ++i) {
            if (sameRouteIdentity(oldRoute, image.dynamicRoutes[i])) {
                kept = &image.dynamicRoutes[i];
                keptIndex = i;
                break;
            }
        }
        if (kept == nullptr) {
            revision.removeDynamicRoutes.push_back(oldRoute);
        } else if (!sameRoute(oldRoute, *kept)) {
            revision.reviseDynamicRoutes.push_back(keptIndex);
        }
    }
    for (std::size_t i = 0; i < image.dynamicRoutes.size(); ++i) {
        bool existed = false;
        for (const PackEffectDynamicRouteEntry& oldRoute :
             record.dynamicRoutes) {
            if (sameRouteIdentity(oldRoute, image.dynamicRoutes[i])) {
                existed = true;
                break;
            }
        }
        if (!existed) {
            revision.addDynamicRoutes.push_back(i);
        }
    }

    // Attenuation profiles: add or revise, never remove.
    for (VnAttenuationId oldId : record.attenuations) {
        bool present = false;
        for (const PackLogicImage::Attenuation& attenuation :
             image.attenuations) {
            if (attenuation.id == oldId) {
                present = true;
                break;
            }
        }
        if (!present) {
            return VN_INVALID_ARG; // attenuation has no unregister verb
        }
    }
    for (std::size_t i = 0; i < image.attenuations.size(); ++i) {
        const VnAttenuationId id = image.attenuations[i].id;
        const PackLogicImage::Stamp* oldStamp =
            FindStamp(record.stamps, HK_PACK_ENTRY_KIND_ATTENUATION, id);
        const PackLogicImage::Stamp* newStamp =
            FindStamp(image.stamps, HK_PACK_ENTRY_KIND_ATTENUATION, id);
        if (oldStamp == nullptr) {
            revision.addAttenuations.push_back(i);
        } else if (newStamp != nullptr &&
                   newStamp->checksum != oldStamp->checksum) {
            revision.reviseAttenuations.push_back(i);
        }
    }

    // Binding definitions: the section-5.5 identity rule.
    for (VnBindingId oldId : record.bindingDefinitions) {
        bool present = false;
        for (const PackLogicImage::BindingDefinition& def :
             image.bindingDefinitions) {
            if (def.id == oldId) {
                present = true;
                break;
            }
        }
        if (!present) {
            revision.removeBindingDefs.push_back(oldId);
        }
    }
    std::vector<VnBindingId> identityChanged;
    for (std::size_t i = 0; i < image.bindingDefinitions.size(); ++i) {
        const PackLogicImage::BindingDefinition& def =
            image.bindingDefinitions[i];
        bool existed = false;
        for (VnBindingId oldId : record.bindingDefinitions) {
            if (oldId == def.id) {
                existed = true;
                break;
            }
        }
        if (!existed) {
            revision.addBindingDefs.push_back(i);
            continue;
        }
        const BindingTable::Definition* live = engine.bindings.Find(def.id);
        if (live == nullptr) {
            return VN_UNKNOWN_ID; // ledger/table divergence: refuse honestly
        }
        if (live->variableId != def.desc.variableId ||
            live->scopeKind != def.desc.targetScopeKind ||
            live->targetId != def.desc.targetId) {
            // Variable/target changed: remove + add, never in-place.
            revision.removeBindingDefs.push_back(def.id);
            revision.addBindingDefs.push_back(i);
            identityChanged.push_back(def.id);
            continue;
        }
        const PackLogicImage::Stamp* oldStamp = FindStamp(
            record.stamps, HK_PACK_ENTRY_KIND_BINDING_DEFINITION, def.id);
        const PackLogicImage::Stamp* newStamp = FindStamp(
            image.stamps, HK_PACK_ENTRY_KIND_BINDING_DEFINITION, def.id);
        if (oldStamp == nullptr || newStamp == nullptr ||
            newStamp->checksum != oldStamp->checksum) {
            revision.reviseBindingDefs.push_back(i);
        }
    }

    // Attachments, by (binding, scope, object) identity. Attachments of
    // an identity-changed definition ride the remove + add with it.
    const auto tripleEqual = [](const PackBindingAttachmentEntry& a,
                                const PackBindingAttachmentEntry& b) {
        return a.bindingId == b.bindingId && a.scopeKind == b.scopeKind &&
               a.objectId == b.objectId;
    };
    const auto defIdentityChanged = [&](VnBindingId id) {
        for (VnBindingId changed : identityChanged) {
            if (changed == id) {
                return true;
            }
        }
        return false;
    };
    for (const PackBindingAttachmentEntry& oldAttachment :
         record.bindingAttachments) {
        bool kept = false;
        for (const PackBindingAttachmentEntry& attachment :
             image.bindingAttachments) {
            if (tripleEqual(oldAttachment, attachment)) {
                kept = true;
                break;
            }
        }
        if (!kept || defIdentityChanged(oldAttachment.bindingId)) {
            revision.removeAttachments.push_back(oldAttachment);
        }
    }
    for (const PackBindingAttachmentEntry& attachment :
         image.bindingAttachments) {
        bool existed = false;
        for (const PackBindingAttachmentEntry& oldAttachment :
             record.bindingAttachments) {
            if (tripleEqual(attachment, oldAttachment)) {
                existed = true;
                break;
            }
        }
        if (!existed || defIdentityChanged(attachment.bindingId)) {
            revision.addAttachments.push_back(attachment);
        }
    }
    // Identity-changed definitions pass the removal reference screen too
    // (their instances and foreign attachments block the replace).
    for (VnBindingId id : identityChanged) {
        const VnResult r = ScreenPackBindingRemoval(engine, record, id);
        if (r != VN_OK) {
            return r;
        }
    }

    return VN_OK;
}

const PackBusEffectEntry* FindPackBusEffect(
    const PackLogicRecord& record, VnBusId busId, std::uint32_t slot) {
    for (const PackBusEffectEntry& effect : record.busEffects) {
        if (effect.busId == busId && effect.slot == slot) {
            return &effect;
        }
    }
    return nullptr;
}

std::uint32_t ProspectiveRevisionBusIndex(
    const Engine& engine, const PackPendingRevision& revision,
    VnBusId busId) {
    if (revision.needsPlan && revision.prospectiveBusCount != 0) {
        for (std::uint32_t index = 0;
             index < revision.prospectiveBusCount; ++index) {
            if (revision.prospectiveAlive[index] != 0 &&
                revision.prospectiveBusIds[index] == busId) {
                return index;
            }
        }
        return kInvalidBusIndex;
    }
    const std::uint32_t live = engine.buses.FindIndex(busId);
    if (live != kInvalidBusIndex) {
        return live;
    }
    for (std::size_t i = 0; i < revision.addBuses.size(); ++i) {
        if (revision.image.buses[revision.addBuses[i]].busId == busId) {
            return engine.buses.BusCount() + static_cast<std::uint32_t>(i);
        }
    }
    return kInvalidBusIndex;
}

std::uint32_t ProspectiveRevisionBusGeneration(
    const Engine& engine, const PackPendingRevision& revision,
    VnBusId busId) {
    const std::uint32_t index =
        ProspectiveRevisionBusIndex(engine, revision, busId);
    if (index == kInvalidBusIndex) {
        return 0;
    }
    if (revision.needsPlan &&
        index < revision.prospectiveBusGenerations.size()) {
        return revision.prospectiveBusGenerations[index];
    }
    return index < engine.buses.BusCount()
               ? engine.buses.GenerationAt(index)
               : 1u;
}

const PackBusEffectReservation* FindRevisionEffectReservation(
    const PackPendingRevision& revision, std::size_t imageIndex) {
    for (const PackBusEffectReservation& reservation :
         revision.busEffectRefs) {
        if (reservation.imageIndex == imageIndex) {
            return &reservation;
        }
    }
    return nullptr;
}

std::uint32_t RevisionCommandCount(
    const Engine& engine, const PackLogicRecord& record,
    const PackPendingRevision& revision) {
    std::uint32_t count =
        static_cast<std::uint32_t>(revision.removeBusEffects.size()) +
        static_cast<std::uint32_t>(revision.addBusEffects.size()) +
        static_cast<std::uint32_t>(
            revision.replaceBusEffects.size() * 2) +
        (revision.needsPlan ? 1u : 0u);
    for (std::size_t imageIndex : revision.addBusEffects) {
        if (revision.image.busEffects[imageIndex].bypass != 0) {
            ++count;
        }
    }
    for (std::size_t imageIndex : revision.replaceBusEffects) {
        const PackBusEffectEntry& effect =
            revision.image.busEffects[imageIndex];
        const PackBusEffectEntry* old =
            FindPackBusEffect(record, effect.busId, effect.slot);
        if (old != nullptr && old->bypass != effect.bypass) {
            ++count;
        }
    }
    for (std::size_t imageIndex : revision.reviseBusEffects) {
        const PackBusEffectEntry& effect =
            revision.image.busEffects[imageIndex];
        const PackBusEffectEntry* old =
            FindPackBusEffect(record, effect.busId, effect.slot);
        if (old == nullptr) {
            continue;
        }
        const std::uint32_t busIndex =
            engine.buses.FindIndex(effect.busId);
        for (std::uint32_t p = 0; p < effect.paramCount; ++p) {
            if (old->params[p] == effect.params[p]) {
                continue;
            }
            if (!engine.bindings.HasEffectParamBinding(
                    EffectParamTargetStore::Scope::Bus,
                    static_cast<std::uint64_t>(busIndex), effect.slot, p,
                    effect.effectType)) {
                ++count;
            }
        }
        if (old->bypass != effect.bypass) {
            ++count;
        }
    }
    return count;
}

bool PrepareRevisionProspectiveTopology(
    Engine& engine, PackPendingRevision& revision) try {
    if (!revision.needsPlan) {
        revision.prospectiveBusCount = engine.buses.BusCount();
        return true;
    }
    const std::uint32_t oldCount = engine.buses.BusCount();
    const std::uint32_t capacity = engine.BusCapacity();
    revision.prospectiveBusIds.resize(capacity);
    revision.prospectiveBusGenerations.resize(capacity);
    revision.prospectiveParents.resize(capacity);
    revision.prospectiveAlive.resize(capacity);
    revision.topologyFeederCount.resize(capacity);
    revision.topologyEmittedFeeders.resize(capacity);
    revision.topologyEmitted.resize(capacity);
    revision.prospectiveBusVolumeDb.resize(capacity);
    revision.prospectiveBusOutputVolumeDb.resize(capacity);
    revision.prospectiveBusVolumeApply.resize(capacity);
    std::fill(revision.prospectiveBusIds.begin(),
              revision.prospectiveBusIds.end(), VnBusId{});
    std::fill(revision.prospectiveBusGenerations.begin(),
              revision.prospectiveBusGenerations.end(), 0);
    std::fill(revision.prospectiveParents.begin(),
              revision.prospectiveParents.end(), 0);
    std::fill(revision.prospectiveAlive.begin(),
              revision.prospectiveAlive.end(), 0);
    BusSendTable candidateSends;
    candidateSends.Reserve(engine.busSends.Count() + revision.image.busSends.size());
    std::fill(revision.prospectiveBusVolumeDb.begin(),
              revision.prospectiveBusVolumeDb.end(), 0.0f);
    std::fill(revision.prospectiveBusOutputVolumeDb.begin(),
              revision.prospectiveBusOutputVolumeDb.end(), 0.0f);
    std::fill(revision.prospectiveBusVolumeApply.begin(),
              revision.prospectiveBusVolumeApply.end(), 0);
    for (std::uint32_t bus = 0; bus < oldCount; ++bus) {
        revision.prospectiveBusIds[bus] = engine.buses.IdAt(bus);
        revision.prospectiveBusGenerations[bus] =
            engine.buses.GenerationAt(bus);
        revision.prospectiveParents[bus] = engine.buses.ParentOf(bus);
        revision.prospectiveAlive[bus] =
            engine.buses.AliveAt(bus) ? 1 : 0;
    }
    for (const PackBusEntry& removed : revision.removeBuses) {
        const std::uint32_t index = engine.buses.FindIndex(removed.busId);
        if (index == kInvalidBusIndex ||
            engine.busControl.Cookies()[index] != revision.handle) {
            return false;
        }
        revision.prospectiveBusIds[index] = {};
        revision.prospectiveAlive[index] = 0;
    }
    std::uint32_t count = oldCount;
    for (const PackBusEntry& bus : revision.image.buses) {
        std::uint32_t index = engine.buses.FindIndex(bus.busId);
        if (index != kInvalidBusIndex &&
            engine.busControl.Cookies()[index] != revision.handle) {
            return false;
        }
        if (index != kInvalidBusIndex &&
            revision.prospectiveAlive[index] != 0) {
            continue;
        }
        index = kInvalidBusIndex;
        for (std::uint32_t candidate = 1; candidate < capacity;
             ++candidate) {
            if (revision.prospectiveAlive[candidate] == 0 &&
                engine.buses.NextGenerationForSlot(candidate) != 0) {
                index = candidate;
                break;
            }
        }
        if (index == kInvalidBusIndex) {
            return false;
        }
        revision.prospectiveBusIds[index] = bus.busId;
        revision.prospectiveBusGenerations[index] =
            index < oldCount
                ? engine.buses.NextGenerationForSlot(index)
                : 1u;
        revision.prospectiveAlive[index] = 1;
        count = (std::max)(count, index + 1);
    }
    const auto findBus = [&](VnBusId id) {
        for (std::uint32_t index = 0; index < count; ++index) {
            if (revision.prospectiveAlive[index] != 0 &&
                revision.prospectiveBusIds[index] == id) {
                return index;
            }
        }
        return kInvalidBusIndex;
    };
    for (const PackBusEntry& bus : revision.image.buses) {
        const std::uint32_t index = findBus(bus.busId);
        const std::uint32_t parent = findBus(bus.parentBusId);
        if (index == kInvalidBusIndex || parent == kInvalidBusIndex ||
            index == parent) {
            return false;
        }
        revision.prospectiveParents[index] = parent;
    }
    for (const auto& edge : engine.busSends.Records()) {
        if (edge.ownerCookie == revision.handle) continue;
        const auto from = edge.source, to = edge.target;
        if (from >= count || to >= count ||
            revision.prospectiveAlive[from] == 0 || revision.prospectiveAlive[to] == 0 ||
            revision.prospectiveBusGenerations[from] != engine.buses.GenerationAt(from) ||
            revision.prospectiveBusGenerations[to] != engine.buses.GenerationAt(to)) return false;
        candidateSends.Add(edge);
    }
    for (int retainedPass = 1; retainedPass >= 0; --retainedPass) {
    for (const PackBusSendEntry& send : revision.image.busSends) {
        const auto from = findBus(send.fromBusId), to = findBus(send.toBusId);
        if (from == kInvalidBusIndex || to == kInvalidBusIndex)
            return false;
        const auto* prior = engine.busSends.Find(from, to);
        const bool retained = prior && prior->ownerCookie == revision.handle &&
            revision.prospectiveBusGenerations[from] == engine.buses.GenerationAt(from) &&
            revision.prospectiveBusGenerations[to] == engine.buses.GenerationAt(to);
        if (retained != (retainedPass != 0)) continue;
        if (candidateSends.Find(from, to)) return false;
        BusSendRecord edge;
        edge.source = from;
        edge.target = to;
        edge.slot = retained ? prior->slot : UINT32_MAX;
        edge.ownerCookie = revision.handle;
        edge.generation = retained ? prior->generation : engine.NewBusSendGeneration();
        if (edge.generation == 0) return false;
        edge.levelDb = send.levelDb;
        edge.preparedGain = send.levelDb == 0.0f ? 1.0f : std::pow(10.0f, send.levelDb / 20.0f);
        edge.applyLevel = !retained || prior->levelDb != send.levelDb;
        candidateSends.Add(edge);
    }
    }
    for (const PackBusEntry& bus : revision.image.buses) {
        const std::uint32_t index = findBus(bus.busId);
        if (index == kInvalidBusIndex) {
            return false;
        }
        const float mixDb = bus.volume;
        if (!std::isfinite(mixDb)) {
            return false;
        }
        const bool retained =
            index < oldCount && engine.buses.AliveAt(index) &&
            engine.buses.IdAt(index) == bus.busId &&
            engine.buses.GenerationAt(index) ==
                revision.prospectiveBusGenerations[index] &&
            engine.busControl.Cookies()[index] == revision.handle;
        const float prospective = retained
            ? engine.busTargets.ReduceWithSlot(
                  index, kBusTargetBusVolume,
                  BusTargetStore::kSlotAuthoredIndex, mixDb)
            : mixDb;
        if (!std::isfinite(prospective)) {
            return false;
        }
        const float prospectiveOutput = retained
            ? engine.busTargets.ReduceWithSlot(
                  index, kBusTargetBusOutputVolume,
                  BusTargetStore::kSlotAuthoredIndex, bus.outputBusVolume)
            : bus.outputBusVolume;
        if (!VolumeStagesConvertible(prospective, prospectiveOutput)) {
            return false;
        }
        const bool authoredActive = engine.busTargets.SlotActive(
            index, kBusTargetBusVolume,
            BusTargetStore::kSlotAuthoredIndex);
        std::uint8_t apply =
            !retained || !authoredActive ||
                    engine.busTargets.SlotValue(
                        index, kBusTargetBusVolume,
                        BusTargetStore::kSlotAuthoredIndex) != mixDb
                ? kApplyBusVolume
                : 0;
        const bool outputAuthoredActive = engine.busTargets.SlotActive(
            index, kBusTargetBusOutputVolume,
            BusTargetStore::kSlotAuthoredIndex);
        if (!retained || !outputAuthoredActive ||
            engine.busTargets.SlotValue(
                index, kBusTargetBusOutputVolume,
                BusTargetStore::kSlotAuthoredIndex) != bus.outputBusVolume) {
            apply |= kApplyBusOutputVolume;
        }
        revision.prospectiveBusVolumeDb[index] = mixDb;
        revision.prospectiveBusOutputVolumeDb[index] = bus.outputBusVolume;
        revision.prospectiveBusVolumeApply[index] = apply;
    }
    revision.prospectiveSends.Swap(candidateSends);
    revision.prospectiveBusCount = count;
    return true;
} catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
    return false;
}

void StampRevisionMigrationTargets(
    Engine& engine, const PackPendingRevision& revision) noexcept {
    if (!revision.needsPlan ||
        revision.planIndex == kInvalidTopologyPlanIndex) {
        return;
    }
    std::uint32_t* migration =
        engine.topologyPlans.MigrationTargetsData(revision.planIndex);
    const std::uint32_t oldCount = engine.buses.BusCount();
    for (std::uint32_t index = 0;
         index < revision.prospectiveBusCount; ++index) {
        migration[index] = index;
    }
    for (std::uint32_t index = 0; index < oldCount; ++index) {
        if (!engine.buses.AliveAt(index)) {
            migration[index] = 0;
            continue;
        }
        const bool retained =
            index < revision.prospectiveBusCount &&
            revision.prospectiveAlive[index] != 0 &&
            revision.prospectiveBusGenerations[index] ==
                engine.buses.GenerationAt(index);
        if (retained) {
            migration[index] = index;
            continue;
        }
        std::uint32_t cursor = engine.buses.ParentOf(index);
        while (cursor != 0 &&
               (cursor >= revision.prospectiveBusCount ||
                revision.prospectiveAlive[cursor] == 0 ||
                revision.prospectiveBusGenerations[cursor] !=
                    engine.buses.GenerationAt(cursor))) {
            cursor = engine.buses.ParentOf(cursor);
        }
        migration[index] = cursor;
    }
}

void StampRevisionPreparedBusVolumes(
    Engine& engine, const PackPendingRevision& revision) noexcept {
    if (!revision.needsPlan ||
        revision.planIndex == kInvalidTopologyPlanIndex) {
        return;
    }
    float* volumePlan =
        engine.topologyPlans.PreparedBusVolumeDbData(revision.planIndex);
    float* outputPlan =
        engine.topologyPlans.PreparedBusOutputVolumeDbData(revision.planIndex);
    std::uint32_t* rampPlan =
        engine.topologyPlans.PreparedBusVolumeRampMsData(
            revision.planIndex);
    std::uint8_t* applyPlan =
        engine.topologyPlans.BusVolumeApplyData(revision.planIndex);
    for (std::uint32_t index = 0;
         index < revision.prospectiveBusCount; ++index) {
        std::uint8_t apply = revision.prospectiveBusVolumeApply[index];
        if (apply == 0) {
            continue;
        }
        const float reduced =
            engine.busTargets.Reduce(index, kBusTargetBusVolume);
        const float outputDb =
            engine.busTargets.SlotActive(
                index, kBusTargetBusOutputVolume,
                BusTargetStore::kSlotAuthoredIndex)
                ? engine.busTargets.Reduce(
                      index, kBusTargetBusOutputVolume)
                : revision.prospectiveBusOutputVolumeDb[index];
        if ((apply & kApplyBusVolume) != 0 &&
            !harken::TryVolumeGainFromDb(reduced)) {
            apply = static_cast<std::uint8_t>(apply & ~kApplyBusVolume);
        }
        if ((apply & kApplyBusOutputVolume) != 0 &&
            !harken::TryVolumeGainFromDb(outputDb)) {
            apply = static_cast<std::uint8_t>(apply & ~kApplyBusOutputVolume);
        }
        if ((apply & kApplyBusVolume) != 0 &&
            (apply & kApplyBusOutputVolume) != 0 &&
            !VolumeStagesConvertible(reduced, outputDb)) {
            apply = 0;
        }
        if (apply == 0) {
            continue;
        }
        // A solo-path change may already require a mix update on a row
        // whose authored edit only changes the output gain.
        applyPlan[index] |= apply;
        outputPlan[index] = outputDb;
        volumePlan[index] = WireBusVolumeDb(engine, index, reduced);
        rampPlan[index] = 0;
    }
}

bool PrepareRevisionEffectParamSeeds(
    Engine& engine, PackPendingRevision& revision) noexcept {
    if (revision.effectParamSeedsPrepared) {
        return true;
    }
    if (revision.effectParamSeedTokens.size() !=
        revision.busEffectRefs.size()) {
        assert(false && "Pack effect seed scratch must be staged");
        return false;
    }
    for (std::size_t i = 0; i < revision.busEffectRefs.size(); ++i) {
        const PackBusEffectReservation& reservation =
            revision.busEffectRefs[i];
        const PackBusEffectEntry& effect =
            revision.image.busEffects[reservation.imageIndex];
        const std::uint32_t busIndex =
            ProspectiveRevisionBusIndex(
                engine, revision, effect.busId);
        const std::uint32_t busGeneration =
            ProspectiveRevisionBusGeneration(
                engine, revision, effect.busId);
        if (busIndex == kInvalidBusIndex ||
            !engine.effectParamTargets.PrepareInstalledEffectSeed(
                EffectParamTargetStore::Scope::Bus,
                static_cast<std::uint64_t>(busIndex), busGeneration,
                effect.slot, effect.effectType, effect.params.data(),
                effect.paramCount,
                &revision.effectParamSeedTokens[i])) {
            for (std::size_t prepared = 0; prepared < i; ++prepared) {
                engine.effectParamTargets
                    .CancelPreparedInstalledEffectSeed(
                        &revision.effectParamSeedTokens[prepared]);
            }
            return false;
        }
    }
    revision.effectParamSeedsPrepared = true;
    return true;
}

CandidateBusAudibility RevisionAudibility(
    const Engine& engine, const PackPendingRevision& revision) {
    return {engine, revision.prospectiveBusCount, revision.prospectiveAlive.data(),
            revision.prospectiveBusGenerations.data(), revision.prospectiveParents.data()};
}

bool PackRevisionClaimsBlocked(
    const Engine& engine, const PackPendingRevision& revision) noexcept {
    if (revision.needsPlan && engine.busSoloActiveCount != 0 &&
        RevisionAudibility(engine, revision).ClaimedChange() != kInvalidBusIndex) return true;
    const auto prospectiveClaimed = [&](const PackBusEffectEntry& effect) {
        const std::uint32_t busIndex = ProspectiveRevisionBusIndex(
            engine, revision, effect.busId);
        const std::uint32_t busGeneration =
            ProspectiveRevisionBusGeneration(
                engine, revision, effect.busId);
        return busIndex != kInvalidBusIndex && busGeneration != 0 &&
               engine.effectParamTargets.ClaimedInSlot(
                   EffectParamTargetStore::Scope::Bus,
                   static_cast<std::uint64_t>(busIndex), busGeneration,
                   effect.slot);
    };
    for (std::size_t imageIndex : revision.addBusEffects) {
        if (prospectiveClaimed(revision.image.busEffects[imageIndex])) {
            return true;
        }
    }
    for (std::size_t imageIndex : revision.replaceBusEffects) {
        if (prospectiveClaimed(revision.image.busEffects[imageIndex])) {
            return true;
        }
    }
    for (std::size_t imageIndex : revision.reviseBusEffects) {
        if (prospectiveClaimed(revision.image.busEffects[imageIndex])) {
            return true;
        }
    }
    for (const PackBusEffectEntry& effect : revision.removeBusEffects) {
        const std::uint32_t currentIndex =
            engine.buses.FindIndex(effect.busId);
        if (currentIndex == kInvalidBusIndex) {
            continue;
        }
        const std::uint32_t currentGeneration =
            engine.buses.GenerationAt(currentIndex);
        if (ProspectiveRevisionBusIndex(engine, revision, effect.busId) !=
                currentIndex ||
            ProspectiveRevisionBusGeneration(
                engine, revision, effect.busId) != currentGeneration) {
            continue;
        }
        if (engine.effectParamTargets.ClaimedInSlot(
                EffectParamTargetStore::Scope::Bus,
                static_cast<std::uint64_t>(currentIndex),
                currentGeneration, effect.slot)) {
            return true;
        }
    }
    return false;
}

void CancelRevisionAttenuationDiscrete(
    Engine& engine, PackPendingRevision& revision) noexcept {
    for (Spatializer::PreparedProfileToken& token :
         revision.preparedAttenuationProfiles) {
        engine.spatial.CancelPreparedProfile(&token);
    }
}

VnResult PrepareRevisionAttenuationDiscrete(
    Engine& engine, PackPendingRevision& revision) noexcept {
    CancelRevisionAttenuationDiscrete(engine, revision);
    if (revision.addAttenuations.size() > UINT32_MAX) return VN_PACK_RESIDENT_CAPACITY;
    const auto storage = engine.spatial.PrepareProfileSlots(
        static_cast<std::uint32_t>(revision.addAttenuations.size()));
    if (storage != VN_OK) return storage;
    std::size_t attenuationToken = 0;
    std::uint32_t appendOrdinal = 0;
    for (std::size_t imageIndex : revision.addAttenuations) {
        const PackLogicImage::Attenuation& entry =
            revision.image.attenuations[imageIndex];
        const VnResult result = engine.spatial.PrepareRegisterProfile(
            entry.id, &entry.desc,
            engine.spatial.FreeProfileSlotAtOrdinal(appendOrdinal),
            &revision.preparedAttenuationProfiles[attenuationToken]);
        if (result != VN_OK) {
            CancelRevisionAttenuationDiscrete(engine, revision);
            return result;
        }
        ++appendOrdinal;
        ++attenuationToken;
    }
    for (std::size_t imageIndex : revision.reviseAttenuations) {
        const PackLogicImage::Attenuation& entry =
            revision.image.attenuations[imageIndex];
        const VnResult result = engine.spatial.PrepareReplaceProfile(
            entry.id, &entry.desc,
            &revision.preparedAttenuationProfiles[attenuationToken]);
        if (result != VN_OK) {
            CancelRevisionAttenuationDiscrete(engine, revision);
            return result;
        }
        ++attenuationToken;
    }
    return VN_OK;
}

void CancelRevisionBindings(
    Engine& engine, PackPendingRevision& revision) noexcept {
    engine.params.CancelPreparedPurgeInstances(
        &revision.preparedBindingPurge);
    for (BindingTable::PreparedAttachmentToken& token :
         revision.preparedBindingAttachmentRemovals) {
        engine.bindings.CancelPreparedAttachment(&token);
    }
    for (BindingTable::PreparedDefinitionToken& token :
         revision.preparedBindingDefinitionRemovals) {
        engine.bindings.CancelPreparedDefinition(&token);
    }
    for (BindingTable::PreparedDefinitionToken& token :
         revision.preparedBindingDefinitionAdds) {
        engine.bindings.CancelPreparedDefinition(&token);
    }
    for (BindingTable::PreparedDefinitionToken& token :
         revision.preparedBindingDefinitionRevisions) {
        engine.bindings.CancelPreparedDefinition(&token);
    }
    for (BindingTable::PreparedAttachmentToken& token :
         revision.preparedBindingAttachmentAdds) {
        engine.bindings.CancelPreparedAttachment(&token);
    }
}

VnResult PrepareRevisionBindings(
    Engine& engine, PackPendingRevision& revision) noexcept {
    CancelRevisionBindings(engine, revision);
    try {
        std::vector<std::pair<VnObjectId, std::uint32_t>> demand;
        for (const auto& attachment : revision.addAttachments) {
            if (attachment.scopeKind != kTargetScopeVoice) continue;
            const auto at = std::lower_bound(demand.begin(), demand.end(), attachment.objectId,
                [](const auto& row, VnObjectId id) { return row.first < id; });
            if (at != demand.end() && at->first == attachment.objectId) {
                if (at->second == UINT32_MAX) return VN_OUT_OF_MEMORY;
                ++at->second;
            } else {
                const auto count = engine.bindings.VoiceAttachmentCount(attachment.objectId);
                if (count == UINT32_MAX) return VN_OUT_OF_MEMORY;
                demand.insert(at, {attachment.objectId, count + 1u});
            }
        }
        const auto prepared = engine.PrepareNativeBindingGrowth(demand);
        if (prepared != VN_OK) return prepared;
    } catch (...) {
        detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::BindingStorage);
        return VN_OUT_OF_MEMORY;
    }

    for (std::uint32_t i = 0;
         i < revision.bindingDefinitionOccupancy.size(); ++i) {
        revision.bindingDefinitionOccupancy[i] =
            engine.bindings.DefinitionUsedAt(i) ? 1u : 0u;
    }
    for (std::uint32_t i = 0;
         i < revision.bindingAttachmentOccupancy.size(); ++i) {
        revision.bindingAttachmentOccupancy[i] =
            engine.bindings.AttachmentUsedAt(i) ? 1u : 0u;
    }

    for (std::size_t i = 0; i < revision.removeAttachments.size(); ++i) {
        const PackBindingAttachmentEntry& entry =
            revision.removeAttachments[i];
        if (!engine.bindings.HasOwnedAttachment(
                entry.bindingId, entry.scopeKind, entry.objectId,
                revision.handle)) {
            continue;
        }
        const VnResult result = engine.bindings.PrepareDetach(
            entry.bindingId, entry.scopeKind, entry.objectId,
            &revision.preparedBindingAttachmentRemovals[i]);
        if (result != VN_OK) {
            CancelRevisionBindings(engine, revision);
            return result;
        }
        revision.bindingAttachmentOccupancy[
            revision.preparedBindingAttachmentRemovals[i].SlotIndex()] = 0;
    }

    for (std::size_t i = 0; i < revision.removeBindingDefs.size(); ++i) {
        const VnBindingId id = revision.removeBindingDefs[i];
        if (engine.bindings.DefinitionOwnerOf(id) != revision.handle) {
            continue;
        }
        bool unplannedReference = false;
        engine.bindings.ForEachAttachment(
            [&](const BindingTable::Attachment& attachment,
                const BindingTable::Definition&) {
                if (attachment.bindingId != id) {
                    return;
                }
                bool planned = false;
                for (const PackBindingAttachmentEntry& removed :
                     revision.removeAttachments) {
                    if (removed.bindingId == id &&
                        removed.scopeKind == attachment.scopeKind &&
                        removed.objectId == attachment.objectId &&
                        engine.bindings.HasOwnedAttachment(
                            removed.bindingId, removed.scopeKind,
                            removed.objectId, revision.handle)) {
                        planned = true;
                        break;
                    }
                }
                unplannedReference |= !planned;
            });
        if (unplannedReference) {
            CancelRevisionBindings(engine, revision);
            return VN_IN_USE;
        }
        const VnResult result =
            engine.bindings.PrepareRemoveDefinition(
                id, &revision.preparedBindingDefinitionRemovals[i], true);
        if (result != VN_OK) {
            CancelRevisionBindings(engine, revision);
            return result;
        }
        revision.bindingDefinitionOccupancy[
            revision.preparedBindingDefinitionRemovals[i].SlotIndex()] = 0;
    }

    std::uint32_t purgeDefinitionCount = 0;
    for (std::size_t i = 0;
         i < revision.removeBindingDefs.size(); ++i) {
        if (revision.preparedBindingDefinitionRemovals[i].IsPrepared()) {
            revision.preparedBindingPurgeDefinitionIds[
                purgeDefinitionCount++] =
                revision.removeBindingDefs[i];
        }
    }
    {
        const VnResult result =
            engine.params.PreparePurgeInstancesOf(
                revision.preparedBindingPurgeDefinitionIds.data(),
                purgeDefinitionCount,
                revision.preparedBindingPurgeExits.data(),
                static_cast<std::uint32_t>(
                    revision.preparedBindingPurgeExits.size()),
                &revision.preparedBindingPurge);
        if (result != VN_OK) {
            CancelRevisionBindings(engine, revision);
            return result;
        }
    }

    for (std::size_t i = 0; i < revision.addBindingDefs.size(); ++i) {
        const std::size_t imageIndex = revision.addBindingDefs[i];
        const PackLogicImage::BindingDefinition& def =
            revision.image.bindingDefinitions[imageIndex];
        const UnpackedBindingCurve& curve =
            revision.bindingCurves[imageIndex];
        std::uint32_t slot = 0xFFFFFFFFu;
        for (std::uint32_t candidate = 0;
             candidate < revision.bindingDefinitionOccupancy.size();
             ++candidate) {
            if (revision.bindingDefinitionOccupancy[candidate] == 0) {
                slot = candidate;
                break;
            }
        }
        if (slot == 0xFFFFFFFFu) {
            CancelRevisionBindings(engine, revision);
            return kResultNoBinding;
        }
        bool idWillBeRemoved = false;
        for (const BindingTable::PreparedDefinitionToken& removed :
             revision.preparedBindingDefinitionRemovals) {
            if (removed.IsPrepared() &&
                engine.bindings.DefinitionSlotOf(def.id) ==
                    removed.SlotIndex()) {
                idWillBeRemoved = true;
                break;
            }
        }
        const VnResult result =
            engine.bindings.PrepareRegisterDefinition(
                def.id, def.desc.variableId, def.desc.targetScopeKind,
                def.desc.targetId, curve.points, curve.handles,
                curve.pointCount, def.desc.transitionMs, slot,
                revision.handle,
                &revision.preparedBindingDefinitionAdds[i],
                engine.bindings.DefinitionUsedAt(slot),
                idWillBeRemoved);
        if (result != VN_OK) {
            CancelRevisionBindings(engine, revision);
            return result;
        }
        revision.bindingDefinitionOccupancy[slot] = 1;
    }

    for (std::size_t i = 0; i < revision.reviseBindingDefs.size(); ++i) {
        const std::size_t imageIndex = revision.reviseBindingDefs[i];
        const PackLogicImage::BindingDefinition& def =
            revision.image.bindingDefinitions[imageIndex];
        const UnpackedBindingCurve& curve =
            revision.bindingCurves[imageIndex];
        const VnResult result =
            engine.bindings.PrepareReplaceDefinition(
                def.id, def.desc.variableId, def.desc.targetScopeKind,
                def.desc.targetId, curve.points, curve.handles,
                curve.pointCount, def.desc.transitionMs,
                &revision.preparedBindingDefinitionRevisions[i]);
        if (result != VN_OK) {
            CancelRevisionBindings(engine, revision);
            return result;
        }
    }

    for (std::size_t i = 0; i < revision.addAttachments.size(); ++i) {
        const PackBindingAttachmentEntry& entry =
            revision.addAttachments[i];
        std::uint32_t slot = 0xFFFFFFFFu;
        for (std::uint32_t candidate = 0;
             candidate < revision.bindingAttachmentOccupancy.size();
             ++candidate) {
            if (revision.bindingAttachmentOccupancy[candidate] == 0) {
                slot = candidate;
                break;
            }
        }
        if (slot == 0xFFFFFFFFu) {
            CancelRevisionBindings(engine, revision);
            return kResultNoBinding;
        }
        std::uint32_t definitionSlot =
            engine.bindings.DefinitionSlotOf(entry.bindingId);
        const auto* existingDefinition = engine.bindings.Find(entry.bindingId);
        std::uint32_t activityTarget = existingDefinition != nullptr
            ? existingDefinition->targetId : UINT32_MAX;
        bool definitionWillBeAdded = false;
        for (std::size_t added = 0;
             added < revision.addBindingDefs.size(); ++added) {
            const auto& def = revision.image.bindingDefinitions[
                revision.addBindingDefs[added]];
            if (def.id == entry.bindingId) {
                activityTarget = def.desc.targetId;
                definitionSlot =
                    revision.preparedBindingDefinitionAdds[added]
                        .SlotIndex();
                definitionWillBeAdded = true;
                break;
            }
        }
        std::uint32_t busIndex = 0;
        if (entry.scopeKind == kTargetScopeBus ||
            entry.scopeKind ==
                VN_TARGET_SCOPE_BUS_EFFECT_PARAM) {
            busIndex = ProspectiveRevisionBusIndex(
                engine, revision, entry.objectId);
        }
        if (entry.scopeKind == kTargetScopeBus &&
            !engine.busTargets.PrepareActivity(busIndex, activityTarget)) {
            CancelRevisionBindings(engine, revision);
            return VN_BACKPRESSURE;
        }
        bool duplicateWillBeDetached = false;
        for (const BindingTable::PreparedAttachmentToken& removed :
             revision.preparedBindingAttachmentRemovals) {
            if (removed.IsPrepared()) {
                const PackBindingAttachmentEntry* removedEntry = nullptr;
                for (const PackBindingAttachmentEntry& candidate :
                     revision.removeAttachments) {
                    if (engine.bindings.HasOwnedAttachment(
                            candidate.bindingId, candidate.scopeKind,
                            candidate.objectId, revision.handle) &&
                        removed.SlotIndex() <
                            revision.bindingAttachmentOccupancy.size() &&
                        candidate.bindingId == entry.bindingId &&
                        candidate.scopeKind == entry.scopeKind &&
                        candidate.objectId == entry.objectId) {
                        removedEntry = &candidate;
                        break;
                    }
                }
                if (removedEntry != nullptr) {
                    duplicateWillBeDetached = true;
                    break;
                }
            }
        }
        const VnResult result = engine.bindings.PrepareAttach(
            entry.bindingId, entry.scopeKind, entry.objectId, busIndex,
            slot, revision.handle,
            &revision.preparedBindingAttachmentAdds[i], definitionSlot,
            definitionWillBeAdded, engine.bindings.AttachmentUsedAt(slot),
            duplicateWillBeDetached,
            entry.scopeKind == kTargetScopeBus || entry.scopeKind == VN_TARGET_SCOPE_BUS_EFFECT_PARAM
                ? ProspectiveRevisionBusGeneration(engine, revision, entry.objectId) : 0u);
        if (result != VN_OK) {
            CancelRevisionBindings(engine, revision);
            return result;
        }
        revision.bindingAttachmentOccupancy[slot] = 1;
    }
    return VN_OK;
}

void ReleaseRevisionActivationAttempt(
    Engine& engine, PackPendingRevision& revision) {
    if (revision.planIndex != kInvalidTopologyPlanIndex) {
        engine.topologyPlans.Recycle(revision.planIndex);
        revision.planIndex = kInvalidTopologyPlanIndex;
    }
    if (revision.dynamicPlanIndex != kInvalidDynamicRoutePlanIndex) {
        engine.dynamicRoutes.AbandonPlan(revision.dynamicPlanIndex);
        revision.dynamicPlanIndex = kInvalidDynamicRoutePlanIndex;
    }
    for (DynamicRouteDefinition& route :
         revision.dynamicRouteCandidates) {
        if (route.tapSlot != kInvalidDynamicTapSlot) {
            engine.dynamicRoutes.ReleaseRouteTap(route);
            route.tapSlot = kInvalidDynamicTapSlot;
            route.tapGeneration = 0;
            route.pendingPlanRevision = 0;
        }
    }
    for (EffectParamTargetStore::PreparedSeedToken& token :
         revision.effectParamSeedTokens) {
        engine.effectParamTargets.CancelPreparedInstalledEffectSeed(
            &token);
    }
    revision.effectParamSeedsPrepared = false;
    CancelRevisionAttenuationDiscrete(engine, revision);
    CancelRevisionBindings(engine, revision);
    revision.activationAttemptPrepared = false;
    revision.activationAttemptTopologyPlanCount = 0;
}

void ReleaseRevisionReservations(Engine& engine,
                                 PackPendingRevision& revision) {
    ReleaseRevisionActivationAttempt(engine, revision);
    for (const DynamicRouteDefinition& route :
         revision.dynamicRouteCandidates) {
        bool existing = false;
        engine.dynamicRoutes.ForEachDefinition(
            [&](const DynamicRouteDefinition& live) {
                existing |= live.tableIndex == route.tableIndex;
            });
        if (!existing) {
            engine.dynamicRoutes.ReleaseUncommittedRouteSlot(
                route.tableIndex);
        }
    }
    revision.dynamicRouteCandidates.clear();
    revision.dynamicBusTapBacking.Release();
    revision.dynamicRouteRemovals.clear();
    for (const PackBusEffectReservation& reservation :
         revision.busEffectRefs) {
        engine.effectBank.Recycle(reservation.ref);
    }
    revision.busEffectRefs.clear();
    const auto before = BusPublicationUnionCount(engine, &revision, revision.publicationTargets);
    const auto after = BusPublicationUnionCount(engine, &revision);
    engine.propertyPublisher.ShrinkWorstCase(before - after);
    revision.publicationTargets.clear();
}

// The activation apply publishes one already-prepared transaction. Every
// allocation, graph build, command fill, and queue reservation completes
// before the media swap. Media is the last fallible operation; after it
// succeeds, hidden Bus materialization, batch publication, and the logic
// commit tail are invariant-only and non-failing.
VnResult ApplyPreparedPackTransaction(
    Engine& engine, PackPendingRevision& revision,
    PackTable::PreparedLoadToken* initialLoadToken,
    PackLogicStore::PreparedClaimToken* initialClaimToken,
    VnPackHandle* initialOutHandle, bool preserveMedia = false) {
    if (initialLoadToken == nullptr &&
        PackRevisionTouchesGuardedCompletion(engine, revision)) {
        return VN_BACKPRESSURE;
    }
    PackLogicImage& image = revision.image;
    PackLogicRecord* record =
        initialLoadToken == nullptr
            ? engine.logicPacks.RecordFor(revision.handle)
            : nullptr;
    std::vector<CommandRecord>& packCommands =
        revision.activationCommands;
    packCommands.clear();
    std::uint64_t initialCommandCount =
        static_cast<std::uint64_t>(revision.addBusEffects.size()) +
        (revision.needsPlan ? 1u : 0u);
    for (std::size_t imageIndex : revision.addBusEffects) {
        if (image.busEffects[imageIndex].bypass != 0) {
            ++initialCommandCount;
        }
    }
    if (initialCommandCount >
        (std::numeric_limits<std::uint32_t>::max)()) {
        return VN_INVALID_CONFIG;
    }
    const std::uint32_t commandsExpected =
        record != nullptr
            ? RevisionCommandCount(engine, *record, revision)
            : static_cast<std::uint32_t>(initialCommandCount);
    if (packCommands.capacity() < commandsExpected) {
        assert(false && "Pack command scratch must be staged before activation");
        return VN_DEVICE_ERROR;
    }
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (initialLoadToken != nullptr &&
        PackFaultHit(
            PackStagingFault::InitialCommandScratchAllocation)) {
        throw std::bad_alloc{};
    }
#endif
    VnResult r = VN_OK;
    const bool sendsChanged =
        !revision.addSends.empty() || !revision.removeSends.empty();
    const auto appendClearEffect =
        [&](VnBusId busId, std::uint32_t slot) {
            CommandRecord command{};
            command.opcode = kOpcodeClearBusEffect;
            command.payload.clearBusEffect.busIndex =
                ProspectiveRevisionBusIndex(engine, revision, busId);
            command.payload.clearBusEffect.slot = slot;
            command.payload.clearBusEffect.topologyPlanIndex =
                kInvalidTopologyPlanIndex;
            command.payload.clearBusEffect.dynamicRoutePlanIndex =
                kInvalidDynamicRoutePlanIndex;
            command.payload.clearBusEffect.busGeneration =
                ProspectiveRevisionBusGeneration(
                    engine, revision, busId);
            packCommands.push_back(command);
        };
    const auto appendSetEffect = [&](std::size_t imageIndex) {
        const PackBusEffectEntry& effect =
            image.busEffects[imageIndex];
        const PackBusEffectReservation* reservation =
            FindRevisionEffectReservation(revision, imageIndex);
        if (reservation == nullptr) {
            return;
        }
        CommandRecord command{};
        command.opcode = kOpcodeSetBusEffect;
        command.payload.setBusEffect.busIndex =
            ProspectiveRevisionBusIndex(
                engine, revision, effect.busId);
        command.payload.setBusEffect.slot = effect.slot;
        command.payload.setBusEffect.effectType = effect.effectType;
        command.payload.setBusEffect.poolIndex =
            reservation->ref.poolIndex;
        command.payload.setBusEffect.poolGeneration =
            reservation->ref.generation;
        command.payload.setBusEffect.topologyPlanIndex =
            kInvalidTopologyPlanIndex;
        command.payload.setBusEffect.dynamicRoutePlanIndex =
            kInvalidDynamicRoutePlanIndex;
        command.payload.setBusEffect.busGeneration =
            ProspectiveRevisionBusGeneration(
                engine, revision, effect.busId);
        packCommands.push_back(command);
    };
    const auto appendBypass = [&](const PackBusEffectEntry& effect) {
        CommandRecord command{};
        command.opcode = kOpcodeSetBusEffectBypass;
        command.payload.setBusEffectBypass.busIndex =
            ProspectiveRevisionBusIndex(
                engine, revision, effect.busId);
        command.payload.setBusEffectBypass.slot = effect.slot;
        command.payload.setBusEffectBypass.bypass = effect.bypass;
        command.payload.setBusEffectBypass.busGeneration =
            ProspectiveRevisionBusGeneration(
                engine, revision, effect.busId);
        packCommands.push_back(command);
    };
    for (const PackBusEffectEntry& effect :
         revision.removeBusEffects) {
        appendClearEffect(effect.busId, effect.slot);
    }
    for (std::size_t imageIndex : revision.replaceBusEffects) {
        const PackBusEffectEntry& effect =
            image.busEffects[imageIndex];
        appendClearEffect(effect.busId, effect.slot);
        appendSetEffect(imageIndex);
        const PackBusEffectEntry* old =
            record != nullptr
                ? FindPackBusEffect(*record, effect.busId, effect.slot)
                : nullptr;
        if (old != nullptr && old->bypass != effect.bypass) {
            appendBypass(effect);
        }
    }
    for (std::size_t imageIndex : revision.addBusEffects) {
        const PackBusEffectEntry& effect =
            image.busEffects[imageIndex];
        appendSetEffect(imageIndex);
        if (effect.bypass != 0) {
            appendBypass(effect);
        }
    }
    for (std::size_t imageIndex : revision.reviseBusEffects) {
        const PackBusEffectEntry& effect =
            image.busEffects[imageIndex];
        const PackBusEffectEntry* old =
            record != nullptr
                ? FindPackBusEffect(*record, effect.busId, effect.slot)
                : nullptr;
        if (old == nullptr) {
            continue;
        }
        const std::uint32_t busIndex =
            engine.buses.FindIndex(effect.busId);
        for (std::uint32_t p = 0; p < effect.paramCount; ++p) {
            if (old->params[p] == effect.params[p] ||
                engine.bindings.HasEffectParamBinding(
                    EffectParamTargetStore::Scope::Bus,
                    static_cast<std::uint64_t>(busIndex), effect.slot, p,
                    effect.effectType)) {
                continue;
            }
            CommandRecord command{};
            if (MakeEffectParamCommand(
                    engine, EffectParamTargetStore::Scope::Bus,
                    static_cast<std::uint64_t>(busIndex), effect.slot, p,
                    effect.params[p], effect.effectType, &command,
                    effect.params.data(), effect.paramCount)) {
                packCommands.push_back(command);
            }
        }
        if (old->bypass != effect.bypass) {
            appendBypass(effect);
        }
    }
    const std::uint64_t dynamicPlanRevision =
        revision.dynamicPlanIndex != kInvalidDynamicRoutePlanIndex
            ? engine.dynamicRoutes.PlanRevision(
                  revision.dynamicPlanIndex)
            : 0;
    if (revision.needsPlan) {
        if (engine.acceptedBusTopologyRevision ==
            (std::numeric_limits<std::uint64_t>::max)()) {
            return VN_DEVICE_ERROR;
        }
        CommandRecord swap{};
        swap.opcode = kOpcodeSetBusTopologyPlan;
        swap.payload.setBusTopologyPlan.planIndex =
            revision.planIndex;
        swap.payload.setBusTopologyPlan.dynamicRoutePlanIndex =
            revision.dynamicPlanIndex;
        swap.payload.setBusTopologyPlan.connectFrom =
            kInvalidBusIndex;
        swap.payload.setBusTopologyPlan.acceptedGraphRevision =
            engine.acceptedBusTopologyRevision + 1;
        swap.payload.setBusTopologyPlan.batchCommandCount =
            static_cast<std::uint32_t>(commandsExpected);
        packCommands.insert(packCommands.begin(), swap);
    }

    if (packCommands.size() != commandsExpected) {
        assert(false && "prepared Pack command count must be exact");
        return VN_DEVICE_ERROR;
    }
    CommandQueue::BatchReservation queueReservation{};
    struct QueueReservationGuard {
        Engine* engine = nullptr;
        CommandQueue::BatchReservation* reservation = nullptr;
        bool active = false;
        CommandQueue::PreparedBatchProof proof;

        ~QueueReservationGuard() {
            Cancel();
        }
        void Cancel() noexcept {
            proof.Release();
            engine->buses.DrainActivities();
            if (active) {
                engine->commands.CancelReservedBatch(reservation);
                active = false;
            }
        }
        void Commit(const CommandRecord* commands) noexcept {
            assert(active);
            (void)commands;
            const auto published = engine->commands.ConsumePreparedBatch(std::move(proof));
            assert(published.Count() != 0);
            (void)published;
            active = false;
        }
    } queueGuard{&engine, &queueReservation, false};
    const std::uint32_t commandCount =
        static_cast<std::uint32_t>(packCommands.size());
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (initialLoadToken != nullptr &&
        PackFaultHit(
            PackStagingFault::
                InitialPlanPreparedBeforeQueueReservation)) {
        return VN_BACKPRESSURE;
    }
#endif
    if (commandCount != 0 &&
        !AtomicBatchFitsCapacities(engine, commandCount)) {
        // Unsatisfiable at any time, so not backpressure (see
        // AtomicBatchFitsCapacities).
        return VN_INVALID_CONFIG;
    }
    if (commandCount != 0) {
#if defined(HARKEN_TEST_CORE_INJECTION)
        const PackStagingFault queueFault =
            initialLoadToken != nullptr
                ? PackStagingFault::InitialQueueReservation
                : PackStagingFault::ActivationQueueReservation;
        if (PackFaultHit(queueFault)) return VN_BACKPRESSURE;
#endif
        if (!engine.commands.ReserveBatch(
                commandCount, &queueReservation)) {
            return VN_BACKPRESSURE;
        }
        queueGuard.active = true;
    }
    r = PrepareRevisionAttenuationDiscrete(engine, revision);
    if (r != VN_OK) {
        if (commandCount != 0) {
            queueGuard.Cancel();
        }
        return r;
    }
    r = PrepareRevisionBindings(engine, revision);
    if (r != VN_OK) {
        if (commandCount != 0) {
            queueGuard.Cancel();
        }
        CancelRevisionAttenuationDiscrete(engine, revision);
        return r;
    }
    if (PreviewBusEffectAttachmentConflict(engine, image.bindingAttachments)) {
        if (commandCount != 0) queueGuard.Cancel();
        CancelRevisionAttenuationDiscrete(engine, revision);
        CancelRevisionBindings(engine, revision);
        return VN_IN_USE;
    }

    // The media generation swap is the final fallible operation. It guarantees
    // zero mutation on refusal, so the unpublished queue ticket can be
    // cancelled and the complete activation attempt retried.
    std::vector<VoiceSendMirrorMigrationV1> sendMirrorMigration;
    if (revision.needsPlan) {
        try {
            sendMirrorMigration = PrepareVoiceSendMirrorMigrationV1(engine,
                revision.prospectiveBusGenerations.data(), revision.prospectiveAlive.data(),
                revision.prospectiveBusCount);
        } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
            if (commandCount != 0) queueGuard.Cancel();
            CancelRevisionAttenuationDiscrete(engine, revision);
            CancelRevisionBindings(engine, revision);
            return VN_DEVICE_ERROR;
        }
    }
    // Pure removals keep their claims until audio has adopted the new plan.
    // An in-place replacement transfers the slot to the next generation in this plan.
    const auto removed = [&](std::uint32_t index) {
        return index >= revision.prospectiveBusCount || revision.prospectiveAlive[index] == 0;
    };
    bool settingsReady = true;
    if (revision.needsPlan) {
        std::size_t retirements = 0;
        for (std::uint32_t index = 1; index < engine.buses.BusCount(); ++index) {
            if (!engine.buses.AliveAt(index) || engine.busControl.Cookies()[index] != revision.handle ||
                !removed(index)) continue;
            ++retirements;
            settingsReady &= engine.busControl.CanRetire(engine.buses.RefAt(index),
                engine.acceptedBusTopologyRevision + 1);
        }
        settingsReady &= engine.busControl.PrepareRetirements(retirements);
    }
    for (std::uint32_t bus = 0; revision.needsPlan && bus < revision.prospectiveBusCount; ++bus) {
        if ((revision.prospectiveBusVolumeApply[bus] & kApplyBusVolume) != 0)
            settingsReady &= engine.busTargets.PrepareSettings(bus, kBusTargetBusVolume);
        if ((revision.prospectiveBusVolumeApply[bus] & kApplyBusOutputVolume) != 0)
            settingsReady &= engine.busTargets.PrepareSettings(bus, kBusTargetBusOutputVolume);
    }
    try {
        std::vector<BusEffectSettings::Write> effectWrites;
        effectWrites.reserve(revision.busEffectRefs.size());
        for (const auto& reservation : revision.busEffectRefs) {
            const auto& effect = image.busEffects[reservation.imageIndex];
            effectWrites.push_back({ProspectiveRevisionBusIndex(engine, revision, effect.busId), effect.slot,
                {effect.effectType, engine.effectBank.ObjectIdentity(reservation.ref), revision.handle}});
        }
        settingsReady &= engine.busControl.PrepareEffects(effectWrites);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); settingsReady = false; }
    if (!settingsReady) {
        if (commandCount != 0) queueGuard.Cancel();
        CancelRevisionAttenuationDiscrete(engine, revision);
        CancelRevisionBindings(engine, revision);
        return VN_DEVICE_ERROR;
    }
    if (commandCount != 0 && !(revision.needsPlan
            ? PrepareTopologyActivity(engine, engine.topologyPlans.View(revision.planIndex),
                queueReservation, packCommands, queueGuard.proof)
            : engine.commands.ProvePreparedBatch(&queueReservation, packCommands.data(), commandCount, &queueGuard.proof))) {
        queueGuard.Cancel();
        CancelRevisionAttenuationDiscrete(engine, revision);
        CancelRevisionBindings(engine, revision);
        return VN_BACKPRESSURE;
    }
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (initialLoadToken != nullptr &&
        PackFaultHit(PackStagingFault::InitialMediaPreparation)) {
        if (commandCount != 0) {
            queueGuard.Cancel();
        }
        CancelRevisionAttenuationDiscrete(engine, revision);
        CancelRevisionBindings(engine, revision);
        throw std::bad_alloc{};
    }
    if (initialLoadToken == nullptr &&
        PackFaultHit(PackStagingFault::ActivationMediaPreparation)) {
        if (commandCount != 0) {
            queueGuard.Cancel();
        }
        CancelRevisionAttenuationDiscrete(engine, revision);
        CancelRevisionBindings(engine, revision);
        return VN_BACKPRESSURE;
    }
#endif

    VnPackHandle loadedHandle = 0;
    if (preserveMedia) {
        loadedHandle = revision.handle;
    } else if (initialLoadToken != nullptr) {
        const VnPackHandle expectedHandle =
            initialLoadToken->Handle();
        r = engine.packs.LoadPrepared(
            initialLoadToken, revision.bytes,
            std::move(revision.mediaEntries), image.media,
            engine.registry, &loadedHandle);
        assert(r != VN_OK || loadedHandle == expectedHandle);
        if (r == VN_OK) {
            assert(loadedHandle == revision.handle);
        }
    } else {
        r = engine.packs.ReplacePreparedV2(
            revision.handle, revision.bytes, revision.mediaEntries,
            image.media, engine.registry);
    }
    if (r != VN_OK) {
        if (commandCount != 0) {
            queueGuard.Cancel();
        }
        CancelRevisionAttenuationDiscrete(engine, revision);
        CancelRevisionBindings(engine, revision);
        return r;
    }
    // Commit tail: every resource and capacity decision is already frozen.
    // These operations touch only preallocated state and cannot refuse.
    CommitVoiceSendMirrorMigrationV1(engine, sendMirrorMigration);
    if (revision.needsPlan) {
        // Snapshot the old generations before retirement clears their flags.
        const auto audibility = RevisionAudibility(engine, revision);
        audibility.Stamp(engine, revision.planIndex);
        engine.busSoloActiveCount = audibility.SoloCount();
        const std::uint32_t oldBusCount = engine.buses.BusCount();
        for (std::uint32_t index = 1; index < oldBusCount; ++index) {
            if (!engine.buses.AliveAt(index) ||
                engine.busControl.Cookies()[index] != revision.handle) {
                continue;
            }
            if (removed(index)) {
                const auto ref = engine.buses.RefAt(index);
                engine.busControl.Retire(ref, engine.acceptedBusTopologyRevision + 1);
                ClearRetiredBusPropertiesV1(engine, ref);
            }
        }
        for (std::uint32_t index = 1;
             index < revision.prospectiveBusCount; ++index) {
            if (revision.prospectiveAlive[index] == 0) {
                continue;
            }
            bool packBus = false;
            for (const PackBusEntry& bus : image.buses) {
                if (bus.busId == revision.prospectiveBusIds[index]) {
                    packBus = true;
                    break;
                }
            }
            if (!packBus) {
                continue;
            }
            const bool retained =
                engine.buses.AliveAt(index) &&
                engine.buses.IdAt(index) ==
                    revision.prospectiveBusIds[index] &&
                engine.buses.GenerationAt(index) ==
                    revision.prospectiveBusGenerations[index];
            if (retained) {
                engine.buses.SetLogicParent(
                    index, revision.prospectiveParents[index]);
            } else {
                ResetBusLogicSlot(engine, index, engine.buses.GenerationAt(index),
                                  revision.prospectiveBusGenerations[index]);
                engine.buses.CommitLogicSlot(
                    index, revision.prospectiveBusIds[index],
                    revision.prospectiveParents[index],
                    revision.prospectiveBusGenerations[index]);
            }
            engine.busControl.Assign({index, revision.prospectiveBusGenerations[index]}, 0, revision.handle);
            if ((revision.prospectiveBusVolumeApply[index] & kApplyBusVolume) != 0) {
                const float mixDb =
                    revision.prospectiveBusVolumeDb[index];
                const float prospective = engine.busTargets.ReduceWithSlot(
                    index, kBusTargetBusVolume,
                    BusTargetStore::kSlotAuthoredIndex, mixDb);
                if (harken::TryVolumeGainFromDb(prospective)) {
                    engine.busTargets.SetSlot(
                        index, kBusTargetBusVolume,
                        BusTargetStore::kSlotAuthoredIndex, mixDb);
                    engine.busTargets.MarkCommitted(
                        index, kBusTargetBusVolume,
                        engine.busTargets.Reduce(
                            index, kBusTargetBusVolume),
                        0);
                }
            }
            if ((revision.prospectiveBusVolumeApply[index] & kApplyBusOutputVolume) != 0) {
                const float outputDb =
                    revision.prospectiveBusOutputVolumeDb[index];
                const float prospective = engine.busTargets.ReduceWithSlot(
                    index, kBusTargetBusOutputVolume,
                    BusTargetStore::kSlotAuthoredIndex, outputDb);
                if (harken::TryVolumeGainFromDb(prospective)) {
                    engine.busTargets.SetSlot(
                        index, kBusTargetBusOutputVolume,
                        BusTargetStore::kSlotAuthoredIndex, outputDb);
                    engine.busTargets.MarkCommitted(
                        index, kBusTargetBusOutputVolume,
                        engine.busTargets.Reduce(
                            index, kBusTargetBusOutputVolume),
                        0);
                }
            }
        }
        StampRevisionPreparedBusVolumes(engine, revision);
        const std::uint32_t* migration =
            engine.topologyPlans.MigrationTargetsData(
                revision.planIndex);
        CommitMigratedLogicVoiceMirrorsV1(engine, migration,
            revision.prospectiveBusGenerations.data(),
            revision.prospectiveAlive.data(), revision.prospectiveBusCount);
    }
    if (revision.needsPlan) {
        revision.prospectiveSends.ClearActions();
        engine.busSends.Swap(revision.prospectiveSends);
        engine.busSendActive = engine.busSends.Count();
        UpdateSendHighWater(engine);
    }
    for (Spatializer::PreparedProfileToken& token :
         revision.preparedAttenuationProfiles) {
        engine.spatial.CommitPreparedProfile(&token);
    }
    if (revision.needsPlan) {
        revision.planIndex = kInvalidTopologyPlanIndex;
        revision.dynamicPlanIndex = kInvalidDynamicRoutePlanIndex;
        ++engine.topologyPlanCount;
    }
    for (const PackBusEffectEntry& effect :
         revision.removeBusEffects) {
        const std::uint32_t busIndex =
            engine.buses.FindIndex(effect.busId);
        if (busIndex == kInvalidBusIndex) {
            continue;
        }
        engine.busControl.PublishEffect(engine.buses.RefAt(busIndex), effect.slot, {}, {});
        engine.effectParamTargets.ClearSlot(
            EffectParamTargetStore::Scope::Bus,
            static_cast<std::uint64_t>(busIndex),
            engine.buses.GenerationAt(busIndex), effect.slot);
    }
    for (std::size_t reservationIndex = 0;
         reservationIndex < revision.busEffectRefs.size();
         ++reservationIndex) {
        const PackBusEffectReservation& reservation =
            revision.busEffectRefs[reservationIndex];
        const PackBusEffectEntry& effect =
            image.busEffects[reservation.imageIndex];
        const std::uint32_t busIndex =
            engine.buses.FindIndex(effect.busId);
        engine.busControl.PublishEffect(engine.buses.RefAt(busIndex), effect.slot,
            {effect.effectType, engine.effectBank.ObjectIdentity(reservation.ref), revision.handle}, reservation.ref);
        engine.effectBank.PublishInstalled(reservation.ref);
        engine.effectParamTargets.CommitPreparedInstalledEffectSeed(
            &revision.effectParamSeedTokens[reservationIndex]);
    }
    revision.effectParamSeedsPrepared = false;
    revision.activationAttemptPrepared = false;
    revision.activationAttemptTopologyPlanCount = 0;
    revision.busEffectRefs.clear();
    for (std::size_t imageIndex : revision.reviseBusEffects) {
        const PackBusEffectEntry& effect =
            image.busEffects[imageIndex];
        const PackBusEffectEntry* old =
            record != nullptr
                ? FindPackBusEffect(*record, effect.busId, effect.slot)
                : nullptr;
        if (old == nullptr) {
            continue;
        }
        const std::uint32_t busIndex =
            engine.buses.FindIndex(effect.busId);
        for (std::uint32_t p = 0; p < effect.paramCount; ++p) {
            if (old->params[p] == effect.params[p]) {
                continue;
            }
            if (engine.bindings.HasEffectParamBinding(
                    EffectParamTargetStore::Scope::Bus,
                    static_cast<std::uint64_t>(busIndex), effect.slot, p,
                    effect.effectType)) {
                engine.effectParamTargets.NoteDirectBound(
                    EffectParamTargetStore::Scope::Bus,
                    static_cast<std::uint64_t>(busIndex), effect.slot, p,
                    effect.params[p]);
            } else {
                engine.effectParamTargets.NoteDirect(
                    EffectParamTargetStore::Scope::Bus,
                    static_cast<std::uint64_t>(busIndex), effect.slot, p,
                    effect.params[p], effect.params[p]);
            }
        }
    }
    for (const DynamicRouteDefinition& candidate :
         revision.dynamicRouteCandidates) {
        engine.dynamicRoutes.CommitSet(candidate);
    }
    for (std::uint32_t tableIndex :
         revision.dynamicRouteRemovals) {
        engine.dynamicRoutes.CommitClear(tableIndex,
                                         dynamicPlanRevision);
    }
    revision.dynamicRouteCandidates.clear();
    revision.dynamicRouteRemovals.clear();
    if (sendsChanged) {
    }
    const auto busTargetsBefore = BusPublicationUnionCount(engine, &revision, revision.publicationTargets);
    for (std::size_t i = revision.removeAttachments.size(); i-- > 0;) {
        const PackBindingAttachmentEntry& attachment =
            revision.removeAttachments[i];
        // Caller-detached during the gap: no longer the pack's to touch
        // (the v1 cookie rule) — and a same-triple caller re-attach
        // carries a caller imprint, which the ownership probe tells
        // apart where bare existence cannot. Skipped benignly.
        BindingTable::PreparedAttachmentToken& token =
            revision.preparedBindingAttachmentRemovals[i];
        if (!token.IsPrepared()) {
            continue;
        }
        engine.bindings.CommitPreparedAttachment(
            &token, &engine.busTargets);
        if (attachment.scopeKind == kTargetScopeBus) {
            }
        if (attachment.scopeKind == kTargetScopeVoice) {
            engine.params.NeutralizeInstancesOf(
                attachment.bindingId, attachment.objectId);
            for (ParkRecord& rec : engine.parkRecords) {
                if (!rec.active) {
                    continue;
                }
                for (std::size_t parked =
                         rec.bindingInstances.size();
                     parked-- > 0;) {
                    const ParamSystem::InstanceState& inst =
                        rec.bindingInstances[parked];
                    if (inst.definitionId == attachment.bindingId &&
                        !inst.viaApply &&
                        inst.attachmentObjectId ==
                            attachment.objectId) {
                        rec.bindingInstances.erase(
                            rec.bindingInstances.begin() +
                            static_cast<std::ptrdiff_t>(parked));
                    }
                }
            }
        }
    }
    for (std::size_t i = 0;
         i < revision.removeBindingDefs.size(); ++i) {
        const VnBindingId id = revision.removeBindingDefs[i];
        // A definition the caller took over during the gap carries a
        // caller imprint: not the pack's to remove (the cookie rule).
        BindingTable::PreparedDefinitionToken& token =
            revision.preparedBindingDefinitionRemovals[i];
        if (!token.IsPrepared()) {
            continue;
        }
        engine.bindings.CommitPreparedDefinition(&token);
        engine.bindings.PurgeVoiceEffectInstancesOf(id);
    }
    engine.params.CommitPreparedPurgeInstances(
        &revision.preparedBindingPurge);
    for (BindingTable::PreparedDefinitionToken& token :
         revision.preparedBindingDefinitionAdds) {
        engine.bindings.CommitPreparedDefinition(&token);
    }
    for (BindingTable::PreparedDefinitionToken& token :
         revision.preparedBindingDefinitionRevisions) {
        engine.bindings.CommitPreparedDefinition(&token);
    }
    for (std::size_t i = 0;
         i < revision.addAttachments.size(); ++i) {
        const PackBindingAttachmentEntry& attachment =
            revision.addAttachments[i];
        engine.bindings.CommitPreparedAttachment(
            &revision.preparedBindingAttachmentAdds[i], nullptr);
        if (attachment.scopeKind == kTargetScopeBus) {
            }
    }
    // The ledger reflects the new revision wholesale (content built
    // during the call's staging; landing it is pure noexcept moves); the
    // section-10.4 growth now belongs to the record's publisher-backed
    // attachments.
    if (initialClaimToken != nullptr) {
        engine.logicPacks.CommitPreparedClaim(
            initialClaimToken,
            std::move(revision.stagedRecord));
    } else if (record != nullptr) {
        const VnPackHandle handle = record->handle;
        *record = std::move(revision.stagedRecord);
        record->used = true;
        record->handle = handle;
    }
    const auto busTargetsAfter = BusPublicationUnionCount(engine, &revision);
    assert(busTargetsBefore >= busTargetsAfter);
    engine.propertyPublisher.ShrinkWorstCase(busTargetsBefore - busTargetsAfter);
    revision.publicationTargets.clear();
    if (initialOutHandle != nullptr) {
        *initialOutHandle = revision.handle;
    }
    if (revision.needsPlan) {
        ++engine.acceptedBusTopologyRevision;
    }
    if (commandCount != 0) {
        queueGuard.Commit(packCommands.data());
        for (const auto& command : packCommands) engine.NoteBusSettingCommand(command);
    }
    return VN_OK;
}

VnResult ApplyPackRevision(
    Engine& engine, PackPendingRevision& revision) noexcept {
    return ApplyPreparedPackTransaction(
        engine, revision, nullptr, nullptr, nullptr);
}

} // namespace

VnResult PreparePackBusPublicationTargets(Engine& engine, PackPendingRevision& revision) {
    std::vector<BusPublicationTarget> targets;
    for (const auto& attachment : revision.addAttachments) {
        if (attachment.scopeKind != kTargetScopeBus) continue;
        const auto* definition = engine.bindings.Find(attachment.bindingId);
        auto target = definition == nullptr ? UINT32_MAX : definition->targetId;
        for (const auto& incoming : revision.image.bindingDefinitions)
            if (incoming.id == attachment.bindingId) { target = incoming.desc.targetId; break; }
        targets.push_back({ProspectiveRevisionBusIndex(engine, revision, attachment.objectId),
                           ProspectiveRevisionBusGeneration(engine, revision, attachment.objectId), target});
    }
    std::sort(targets.begin(), targets.end());
    targets.erase(std::unique(targets.begin(), targets.end()), targets.end());
    const auto before = BusPublicationUnionCount(engine, &revision, revision.publicationTargets);
    const auto after = BusPublicationUnionCount(engine, &revision, targets);
    if (after > UINT32_MAX || (after > before && !engine.propertyPublisher.TryGrowWorstCase(static_cast<std::uint32_t>(after - before), &engine.logicLogRing)))
        return VN_INVALID_CONFIG;
    if (before > after) engine.propertyPublisher.ShrinkWorstCase(before - after);
    revision.publicationTargets.swap(targets);
    return VN_OK;
}

VnResult PrepareAndApplyInitialPackLogic(
    Engine& engine, ::PackStaging& staging,
    VnPackHandle* outHandle, VnPackHandle existingMediaHandle,
    VnObjectId projectId) {
    static_assert(
        std::is_nothrow_move_assignable_v<PackLogicRecord>);
    static_assert(
        std::is_nothrow_move_assignable_v<
            PackTable::PreparedLoadToken>);
    static_assert(noexcept(
        std::declval<DynamicRouteSystem&>().CommitSet(
            std::declval<const DynamicRouteDefinition&>())));
    static_assert(noexcept(
        std::declval<DynamicRouteSystem&>().CommitClear(0, 0)));
    static_assert(noexcept(
        std::declval<DynamicRouteSystem&>().ReleaseRouteTap(
            std::declval<const DynamicRouteDefinition&>())));
    static_assert(noexcept(
        UpdateSendHighWater(std::declval<Engine&>())));
    static_assert(noexcept(
        std::declval<BindingTable&>().NoteBusVariableWrite(
            {}, std::declval<BusTargetStore&>())));
    static_assert(noexcept(
        std::declval<BusTargetStore&>().MarkPendingInput(0, 0)));
    static_assert(noexcept(
        std::declval<PackLogicStore&>().CommitPreparedClaim(
            std::declval<
                PackLogicStore::PreparedClaimToken*>(),
            std::declval<PackLogicRecord&&>())));

    PackPendingRevision& revision = staging.transaction;
    revision.packKind = staging.image.packKind;
    revision.image = std::move(staging.image);
    revision.bytes = std::move(staging.bytes);
    revision.bindingCurves = std::move(staging.bindingCurves);
    revision.stagedRecord = std::move(staging.stagedRecord);
    revision.mediaEntries = std::move(staging.mediaEntries);

    const auto appendAllIndices =
        [](std::size_t count, std::vector<std::size_t>* out) {
            out->reserve(count);
            for (std::size_t i = 0; i < count; ++i) {
                out->push_back(i);
            }
        };
    revision.addBuses.reserve(staging.busApplyOrder.size());
    for (std::uint32_t imageIndex : staging.busApplyOrder) {
        revision.addBuses.push_back(imageIndex);
    }
    revision.addSends = revision.image.busSends;
    appendAllIndices(revision.image.busEffects.size(),
                     &revision.addBusEffects);
    appendAllIndices(revision.image.dynamicRoutes.size(),
                     &revision.addDynamicRoutes);
    appendAllIndices(revision.image.attenuations.size(),
                     &revision.addAttenuations);
    appendAllIndices(revision.image.bindingDefinitions.size(),
                     &revision.addBindingDefs);
    revision.addAttachments =
        revision.image.bindingAttachments;
    revision.needsPlan = !revision.addBuses.empty() ||
                         !revision.addSends.empty() ||
                         !revision.addDynamicRoutes.empty();

    const auto fitsU32 = [](std::size_t value) {
        return value <=
               (std::numeric_limits<std::uint32_t>::max)();
    };
    const std::size_t countedVectors[] = {
        revision.addBuses.size(),
        revision.addSends.size(),
        revision.addBusEffects.size(),
        revision.addDynamicRoutes.size(),
        revision.addAttenuations.size(),
        revision.addBindingDefs.size(),
        revision.addAttachments.size(),
    };
    for (std::size_t count : countedVectors) {
        if (!fitsU32(count)) {
            return VN_INVALID_CONFIG;
        }
    }
    if (!engine.PrepareAdditionalBusDefinitions(revision.addBuses.size())) return VN_BACKPRESSURE;
    std::uint64_t commandCount =
        revision.addBusEffects.size() +
        (revision.needsPlan ? 1u : 0u);
    for (std::size_t imageIndex : revision.addBusEffects) {
        if (revision.image.busEffects[imageIndex].bypass != 0) {
            ++commandCount;
        }
    }
    // This pre-flight runs ahead of the activation's own admission, so it has
    // to separate the two cases the same way: a batch that does not fit the
    // configured capacities is a size mismatch no amount of draining resolves,
    // and reporting it as backpressure would ask the caller to retry forever.
    if (commandCount > (std::numeric_limits<std::uint32_t>::max)() ||
        !AtomicBatchFitsCapacities(
            engine, static_cast<std::uint32_t>(commandCount))) {
        return VN_INVALID_CONFIG;
    }
    const std::size_t busCapacity = engine.BusCapacity();

    // Every allocation is complete before the Pack token or any runtime
    // reservation is acquired.
    revision.busEffectRefs.reserve(
        revision.addBusEffects.size());
    revision.effectParamSeedTokens.resize(
        revision.addBusEffects.size());
    revision.preparedAttenuationProfiles.resize(
        revision.addAttenuations.size());
    revision.preparedBindingDefinitionAdds.resize(
        revision.addBindingDefs.size());
    revision.preparedBindingAttachmentAdds.resize(
        revision.addAttachments.size());
    revision.preparedBindingPurgeExits.resize(
        engine.params.BindingCapacity());
    revision.bindingDefinitionOccupancy.resize(
        engine.bindings.DefinitionCapacity());
    revision.bindingAttachmentOccupancy.resize(
        engine.bindings.AttachmentCapacity());
    revision.dynamicRouteCandidates.reserve(
        revision.addDynamicRoutes.size());
    revision.activationCommands.reserve(
        static_cast<std::size_t>(commandCount));
    revision.preparedBusSlots.resize(
        revision.addBuses.size());
    if (revision.needsPlan) {
        revision.prospectiveBusIds.resize(busCapacity);
        revision.prospectiveBusGenerations.resize(busCapacity);
        revision.prospectiveParents.resize(busCapacity);
        revision.prospectiveAlive.resize(busCapacity);
        revision.prospectiveBusVolumeDb.resize(busCapacity);
        revision.prospectiveBusOutputVolumeDb.resize(busCapacity);
        revision.prospectiveBusVolumeApply.resize(busCapacity);
        revision.topologyFeederCount.resize(busCapacity);
        revision.topologyEmittedFeeders.resize(busCapacity);
        revision.topologyEmitted.resize(busCapacity);
    }

    VnResult result = existingMediaHandle != 0 ? VN_OK :
        engine.packs.PrepareLoad(&staging.loadToken);
    if (result != VN_OK) {
        return result;
    }
    revision.handle = existingMediaHandle != 0 ? existingMediaHandle : staging.loadToken.Handle();
    struct InitialLoadGuard {
        Engine* engine = nullptr;
        PackTable::PreparedLoadToken* loadToken = nullptr;
        PackLogicStore::PreparedClaimToken* claimToken = nullptr;
        PackPendingRevision* revision = nullptr;
        bool active = true;

        ~InitialLoadGuard() {
            if (!active) {
                return;
            }
            engine->logicPacks.CancelPreparedClaim(claimToken);
            engine->packs.CancelPreparedLoad(loadToken);
            ReleaseRevisionReservations(*engine, *revision);
        }
    } guard{&engine, &staging.loadToken, &staging.claimToken,
            &revision, true};
    result = engine.logicPacks.PrepareClaim(
        revision.handle, &staging.claimToken);
    if (result != VN_OK) {
        return result;
    }

    if (!PrepareRevisionProspectiveTopology(engine, revision)) {
        return VN_BAD_PACK;
    }
    if (PackRevisionClaimsBlocked(engine, revision)) {
        engine.commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }

    const auto reserveEffect =
        [&](std::size_t imageIndex) -> VnResult {
            const PackBusEffectEntry& effect =
                revision.image.busEffects[imageIndex];
            const EffectInstanceRef ref =
                engine.effectBank.Acquire(effect.effectType,
                    {effect.effectId, projectId});
            if (ref.type == kEffectTypeNone) {
                return VN_NO_EFFECT;
            }
            void* state =
                engine.effectBank.StateFor(ref.type, ref.poolIndex);
            InsertEffect built = BuildEffect(ref.type, state);
            if (built.reset != nullptr) {
                built.reset(state);
            }
            for (std::uint32_t p = 0; p < effect.paramCount; ++p) {
                built.setParam(state, p, effect.params[p]);
            }
            revision.busEffectRefs.push_back(
                PackBusEffectReservation{imageIndex, ref});
            return VN_OK;
        };
    for (std::size_t imageIndex : revision.addBusEffects) {
        result = reserveEffect(imageIndex);
        if (result != VN_OK) {
            return result;
        }
    }

    for (std::size_t imageIndex : revision.addDynamicRoutes) {
        const PackEffectDynamicRouteEntry& route =
            revision.image.dynamicRoutes[imageIndex];
        DynamicRouteDefinition candidate{};
        if (!engine.dynamicRoutes.AllocateRouteSlot(
                &candidate.tableIndex)) {
            return VN_NO_DYNAMIC_ROUTE;
        }
        candidate.generation =
            engine.dynamicRoutes.NextRouteGeneration(
                candidate.tableIndex);
        candidate.revision = 1;
        candidate.targetBusId = route.targetBusId;
        candidate.targetBusIndex =
            ProspectiveRevisionBusIndex(
                engine, revision, route.targetBusId);
        candidate.targetEffectType = route.expectedEffectType;
        candidate.effectSlot = route.effectSlot;
        candidate.routeSlot = route.routeSlot;
        candidate.signalForm = route.signalForm;
        candidate.sourceKind = route.sourceKind;
        candidate.tap = route.tap;
        candidate.sourceId = route.sourceId;
        candidate.sourceIndex =
            ProspectiveRevisionBusIndex(
                engine, revision, route.sourceId);
        candidate.levelDb = route.levelDb;
        candidate.levelLinear =
            route.levelDb == 0.0f
                ? 1.0f
                : std::pow(10.0f, route.levelDb / 20.0f);
        candidate.ownerKind = VN_DYNAMIC_ROUTE_OWNER_PACK;
        candidate.ownerCookie = revision.handle;
        if (candidate.targetBusIndex == kInvalidBusIndex ||
            candidate.sourceIndex == kInvalidBusIndex) {
            engine.dynamicRoutes.ReleaseUncommittedRouteSlot(
                candidate.tableIndex);
            return VN_BAD_PACK;
        }
        revision.dynamicRouteCandidates.push_back(candidate);
    }

    const auto publicationReady = PreparePackBusPublicationTargets(engine, revision);
    if (publicationReady != VN_OK) return publicationReady;

    if (revision.needsPlan) {
        ProspectiveTopologyView prospective{};
        prospective.busCount = revision.prospectiveBusCount;
        prospective.busIds = revision.prospectiveBusIds.data();
        prospective.generations =
            revision.prospectiveBusGenerations.data();
        prospective.parents =
            revision.prospectiveParents.data();
        prospective.alive = revision.prospectiveAlive.data();
        prospective.sends = &revision.prospectiveSends;
        prospective.feederCount =
            revision.topologyFeederCount.data();
        prospective.emittedFeeders =
            revision.topologyEmittedFeeders.data();
        prospective.emitted = revision.topologyEmitted.data();
        if (!TopoSortBuses(
                engine, kInvalidBusIndex, kInvalidBusIndex,
                nullptr, kInvalidBusIndex, kInvalidBusIndex,
                nullptr, nullptr, false, kInvalidBusIndex,
                0xFFFFFFFFu,
                revision.dynamicRouteCandidates.empty()
                    ? nullptr
                    : revision.dynamicRouteCandidates.data(),
                static_cast<std::uint32_t>(
                    revision.dynamicRouteCandidates.size()),
                nullptr, 0, nullptr, 0, nullptr, 0,
                &prospective)) {
            return VN_BAD_PACK;
        }
        engine.topologyPlans.DrainRetire();
        revision.planIndex = engine.topologyPlans.AcquireSparse(engine.busSendActive + 1);
        harken::ClearPairedInstallAckIdentity(engine, revision.planIndex);
        if (revision.planIndex == kInvalidTopologyPlanIndex) {
            ++engine.topologyRefusedCount;
            return VN_BACKPRESSURE;
        }
        engine.dynamicRoutes.DrainAudioMessages();
        revision.dynamicPlanIndex =
            engine.dynamicRoutes.AcquirePlan();
        if (revision.dynamicPlanIndex ==
            kInvalidDynamicRoutePlanIndex) {
            return VN_BACKPRESSURE;
        }
        const std::uint64_t planRevision =
            engine.dynamicRoutes.PlanRevision(
                revision.dynamicPlanIndex);
        for (DynamicRouteDefinition& candidate :
             revision.dynamicRouteCandidates) {
            candidate.pendingPlanRevision = planRevision;
            if (!engine.dynamicRoutes.AcquireRouteTap(candidate)) {
                return VN_NO_DYNAMIC_ROUTE;
            }
        }
        if (!engine.dynamicRoutes.BuildPlanOverlay(
                revision.dynamicPlanIndex,
                revision.dynamicRouteCandidates.empty()
                    ? nullptr
                    : revision.dynamicRouteCandidates.data(),
                static_cast<std::uint32_t>(
                    revision.dynamicRouteCandidates.size()),
                nullptr, 0)) {
            // BuildPlanOverlay owns failure recycling.
            revision.dynamicPlanIndex =
                kInvalidDynamicRoutePlanIndex;
            return VN_BACKPRESSURE;
        }
        FillPlan(
            engine, revision.planIndex, nullptr, false,
            kInvalidBusIndex, 0xFFFFFFFFu,
            revision.dynamicRouteCandidates.empty()
                ? nullptr
                : revision.dynamicRouteCandidates.data(),
            static_cast<std::uint32_t>(
                revision.dynamicRouteCandidates.size()),
            nullptr, 0, nullptr, nullptr, nullptr, 0,
            nullptr, 0, &prospective);
        StampRevisionMigrationTargets(engine, revision);
        revision.activationAttemptPrepared = true;
        revision.activationAttemptTopologyPlanCount =
            engine.topologyPlanCount;
    }

    if (!PrepareRevisionEffectParamSeeds(engine, revision)) {
        return VN_BACKPRESSURE;
    }
    result = ApplyPreparedPackTransaction(
        engine, revision, &staging.loadToken,
        &staging.claimToken, outHandle, existingMediaHandle != 0);
    if (result != VN_OK) {
        return result;
    }
    guard.active = false;
    return VN_OK;
}

VnResult ReplacePackV2(Engine& engine, VnPackHandle handle,
                       const char* utf8Path) {
    if (!engine.logicPacks.RecordFor(handle)) return VN_STALE_HANDLE;
    if (engine.logicPacks.PendingFor(handle)) return VN_IN_USE;
    PackPendingRevision revision;
    VnResult r = PrepareSinglePackInput(engine, [&] {
        return ReadLogicPack(utf8Path, revision.bytes, revision.image);
    });
    if (r != VN_OK) return r;

    // Never carry a ledger borrow or a topology reservation through file I/O.
    VariableOperationScope variableOperation(&engine);
    auto* record = engine.logicPacks.RecordFor(handle);
    if (!record) return VN_STALE_HANDLE;
    if (engine.logicPacks.PendingFor(handle)) return VN_IN_USE;
    if (revision.image.packKind != record->packKind) {
        return VN_INVALID_ARG; // the pack kind is identity, never flipped
    }
    revision.handle = handle;
    revision.packKind = record->packKind;
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (PackFaultHit(PackStagingFault::AfterParse)) {
        return VN_BAD_PACK;
    }
#endif

    // Closure for the new revision excludes this pack's old live entries.
    r = CheckPackClosureAgainstLoadedState(
        engine, revision.image, handle, revision.providers);
    if (r != VN_OK) {
        return r;
    }
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (PackFaultHit(PackStagingFault::AfterClosure)) {
        return VN_BAD_PACK;
    }
#endif

    r = DiffPackRevision(engine, *record, revision);
    if (r != VN_OK) {
        return r;
    }
    revision.bindingCurves.resize(revision.image.bindingDefinitions.size());
    for (std::size_t i = 0; i < revision.image.bindingDefinitions.size();
         ++i) {
        if (!UnpackBindingDesc(
                &revision.image.bindingDefinitions[i].desc,
                &revision.bindingCurves[i])) {
            return VN_INVALID_ARG;
        }
    }
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (PackFaultHit(PackStagingFault::AfterConflicts)) {
        return VN_BAD_PACK;
    }
#endif
    r = ScreenPackRevision(engine, *record, revision);
    if (r != VN_OK) {
        if (r == VN_IN_USE &&
            PackRevisionTouchesGuardedCompletion(engine, revision)) {
            engine.commands.NoteBackpressure();
            return VN_BACKPRESSURE;
        }
        return r;
    }
    if (PackRevisionTouchesGuardedCompletion(engine, revision)) {
        engine.commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (PackFaultHit(PackStagingFault::AfterCapacity)) {
        return VN_BAD_PACK;
    }
#endif

    revision.needsPlan = !revision.addBuses.empty() ||
                         !revision.removeBuses.empty() ||
                         !revision.reparentBuses.empty() ||
                         !revision.addSends.empty() ||
                         !revision.relevelSends.empty() ||
                         !revision.removeSends.empty() ||
                         !revision.addDynamicRoutes.empty() ||
                         !revision.reviseDynamicRoutes.empty() ||
                         !revision.removeDynamicRoutes.empty();

    // Every bookkeeping allocation happens BEFORE the reservations: the
    // post-activation ledger content and the pack table's media entry
    // storage build here (the activation's media swap only stamps
    // cookies into the latter and moves it), and the pending list
    // reserves its slot so the enqueue below cannot throw while a plan
    // slot or capacity growth is held.
    BuildPackLedgerContent(revision.image,
                           std::vector<VnPackHandle>(revision.providers),
                           &revision.stagedRecord);
    revision.mediaEntries.reserve(revision.image.media.size());
    for (const PackTocEntry& media : revision.image.media) {
        PackEntry entry;
        entry.soundId = media.soundId;
        entry.flags = media.flags;
        entry.frameCount = media.frameCount;
        entry.loopStartFrame = media.loopStartFrame;
        entry.loopEndFrame = media.loopEndFrame;
        revision.mediaEntries.push_back(entry);
    }
    engine.logicPacks.pending.reserve(engine.logicPacks.pending.size() + 1);
    revision.busEffectRefs.reserve(revision.addBusEffects.size() +
                                   revision.replaceBusEffects.size());
    revision.effectParamSeedTokens.resize(
        revision.addBusEffects.size() +
        revision.replaceBusEffects.size());
    revision.preparedAttenuationProfiles.resize(
        revision.addAttenuations.size() +
        revision.reviseAttenuations.size());
    revision.preparedBindingAttachmentRemovals.resize(
        revision.removeAttachments.size());
    revision.preparedBindingDefinitionRemovals.resize(
        revision.removeBindingDefs.size());
    revision.preparedBindingDefinitionAdds.resize(
        revision.addBindingDefs.size());
    revision.preparedBindingDefinitionRevisions.resize(
        revision.reviseBindingDefs.size());
    revision.preparedBindingAttachmentAdds.resize(
        revision.addAttachments.size());
    revision.preparedBindingPurgeExits.resize(
        engine.params.BindingCapacity());
    revision.preparedBindingPurgeDefinitionIds.resize(
        revision.removeBindingDefs.size());
    revision.bindingDefinitionOccupancy.resize(
        engine.bindings.DefinitionCapacity());
    revision.bindingAttachmentOccupancy.resize(
        engine.bindings.AttachmentCapacity());
    revision.dynamicRouteCandidates.reserve(
        revision.addDynamicRoutes.size() +
        revision.reviseDynamicRoutes.size());
    revision.dynamicRouteRemovals.reserve(
        revision.removeDynamicRoutes.size());
    revision.activationCommands.reserve(
        RevisionCommandCount(engine, *record, revision));
    revision.preparedBusSlots.resize(revision.addBuses.size());
    if (revision.needsPlan) {
        const std::size_t busCapacity = engine.BusCapacity();
        revision.prospectiveBusIds.resize(busCapacity);
        revision.prospectiveBusGenerations.resize(busCapacity);
        revision.prospectiveParents.resize(busCapacity);
        revision.prospectiveAlive.resize(busCapacity);
        revision.prospectiveBusVolumeDb.resize(busCapacity);
        revision.prospectiveBusOutputVolumeDb.resize(busCapacity);
        revision.prospectiveBusVolumeApply.resize(busCapacity);
        revision.topologyFeederCount.resize(busCapacity);
        revision.topologyEmittedFeeders.resize(busCapacity);
        revision.topologyEmitted.resize(busCapacity);
    }

    if (!PrepareRevisionProspectiveTopology(engine, revision)) {
        return VN_BAD_PACK;
    }
    if (PackRevisionClaimsBlocked(engine, revision)) {
        engine.commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }

    // Reservations held across the gap; command admission is the
    // activation's own re-check (the queue drains between ticks).
    if (revision.needsPlan) {
        engine.topologyPlans.DrainRetire();
        revision.planIndex = engine.topologyPlans.AcquireSparse(engine.busSendActive + 1);
        harken::ClearPairedInstallAckIdentity(engine, revision.planIndex);
        if (revision.planIndex == kInvalidTopologyPlanIndex) {
            ++engine.topologyRefusedCount;
            return VN_BACKPRESSURE;
        }
    }
    const auto reserveEffect = [&](std::size_t imageIndex) -> VnResult {
        const PackBusEffectEntry& effect =
            revision.image.busEffects[imageIndex];
        const EffectInstanceRef ref =
            engine.effectBank.Acquire(effect.effectType,
                {effect.effectId, engine.CurrentProjectId()});
        if (ref.type == kEffectTypeNone) {
            return VN_NO_EFFECT;
        }
        void* state = engine.effectBank.StateFor(ref.type, ref.poolIndex);
        InsertEffect built = BuildEffect(ref.type, state);
        if (built.reset != nullptr) {
            built.reset(state);
        }
        for (std::uint32_t p = 0; p < effect.paramCount; ++p) {
            built.setParam(state, p, effect.params[p]);
        }
        revision.busEffectRefs.push_back(
            PackBusEffectReservation{imageIndex, ref});
        return VN_OK;
    };
    for (std::size_t imageIndex : revision.addBusEffects) {
        r = reserveEffect(imageIndex);
        if (r != VN_OK) {
            ReleaseRevisionReservations(engine, revision);
            return r;
        }
    }
    for (std::size_t imageIndex : revision.replaceBusEffects) {
        r = reserveEffect(imageIndex);
        if (r != VN_OK) {
            ReleaseRevisionReservations(engine, revision);
            return r;
        }
    }
    const auto stageRoute = [&](std::size_t imageIndex,
                                bool revise) -> VnResult {
        const PackEffectDynamicRouteEntry& route =
            revision.image.dynamicRoutes[imageIndex];
        DynamicRouteDefinition candidate{};
        if (revise) {
            const DynamicRouteDefinition* live =
                engine.dynamicRoutes.Find(route.targetBusId,
                                          route.effectSlot,
                                          route.routeSlot);
            if (live == nullptr ||
                live->ownerCookie != revision.handle) {
                return VN_BAD_PACK;
            }
            candidate.tableIndex = live->tableIndex;
            candidate.generation = live->generation;
            candidate.revision = live->revision + 1;
        } else {
            if (!engine.dynamicRoutes.AllocateRouteSlot(
                    &candidate.tableIndex)) {
                return VN_NO_DYNAMIC_ROUTE;
            }
            candidate.generation =
                engine.dynamicRoutes.NextRouteGeneration(
                    candidate.tableIndex);
            candidate.revision = 1;
        }
        candidate.targetBusId = route.targetBusId;
        candidate.targetBusIndex = ProspectiveRevisionBusIndex(
            engine, revision, route.targetBusId);
        candidate.targetEffectType = route.expectedEffectType;
        candidate.effectSlot = route.effectSlot;
        candidate.routeSlot = route.routeSlot;
        candidate.signalForm = route.signalForm;
        candidate.sourceKind = route.sourceKind;
        candidate.tap = route.tap;
        candidate.sourceId = route.sourceId;
        candidate.sourceIndex = ProspectiveRevisionBusIndex(
            engine, revision, route.sourceId);
        candidate.levelDb = route.levelDb;
        candidate.levelLinear =
            route.levelDb == 0.0f
                ? 1.0f
                : std::pow(10.0f, route.levelDb / 20.0f);
        candidate.ownerKind = VN_DYNAMIC_ROUTE_OWNER_PACK;
        candidate.ownerCookie = revision.handle;
        if (candidate.targetBusIndex == kInvalidBusIndex ||
            candidate.sourceIndex == kInvalidBusIndex) {
            if (!revise) {
                engine.dynamicRoutes.ReleaseUncommittedRouteSlot(
                    candidate.tableIndex);
            }
            return VN_BAD_PACK;
        }
        revision.dynamicRouteCandidates.push_back(candidate);
        return VN_OK;
    };
    for (std::size_t imageIndex : revision.addDynamicRoutes) {
        r = stageRoute(imageIndex, false);
        if (r != VN_OK) {
            ReleaseRevisionReservations(engine, revision);
            return r;
        }
    }
    for (std::size_t imageIndex : revision.reviseDynamicRoutes) {
        r = stageRoute(imageIndex, true);
        if (r != VN_OK) {
            ReleaseRevisionReservations(engine, revision);
            return r;
        }
    }
    if (!revision.dynamicRouteCandidates.empty() &&
        !engine.dynamicRoutes.PrepareBusTapBacking(
            revision.dynamicRouteCandidates.size(), &revision.dynamicBusTapBacking)) {
        ReleaseRevisionReservations(engine, revision);
        return VN_NO_DYNAMIC_ROUTE;
    }
    for (const PackEffectDynamicRouteEntry& route :
         revision.removeDynamicRoutes) {
        const DynamicRouteDefinition* live =
            engine.dynamicRoutes.Find(route.targetBusId, route.effectSlot,
                                      route.routeSlot);
        if (live == nullptr || live->ownerCookie != revision.handle) {
            ReleaseRevisionReservations(engine, revision);
            return VN_BAD_PACK;
        }
        revision.dynamicRouteRemovals.push_back(live->tableIndex);
    }
    VnResult publicationReady = VN_OK;
    try {
        publicationReady = PreparePackBusPublicationTargets(engine, revision);
    } catch (...) {
        ReleaseRevisionReservations(engine, revision);
        throw;
    }
    if (publicationReady != VN_OK) {
        ReleaseRevisionReservations(engine, revision);
        return publicationReady;
    }
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (PackFaultHit(PackStagingFault::BeforeApply)) {
        // The fault-injection golden's late staging failure: the staged
        // revision is discarded whole; the old revision stays intact.
        ReleaseRevisionReservations(engine, revision);
        return VN_BAD_PACK;
    }
#endif
    try {
        engine.logicPacks.pending.push_back(std::move(revision));
    } catch (...) {
        ReleaseRevisionReservations(engine, revision);
        throw;
    }
    return VN_OK;
}

void ActivatePendingPackRevisions(Engine& engine) {
    std::vector<PackPendingRevision>& pending = engine.logicPacks.pending;
    if (pending.empty()) {
        return; // the common tick pays one branch
    }
    // Drained old generations leave first so their fixed retirement rows are
    // available to this activation pass.
    SweepRetiredGenerations(engine);
    for (std::size_t i = 0; i < pending.size();) {
        PackPendingRevision& revision = pending[i];
        const PackLogicRecord* record =
            engine.logicPacks.RecordFor(revision.handle);
        VnResult r = record != nullptr ? VN_OK : VN_STALE_HANDLE;
        bool deferActivation = false;
        if (r == VN_OK) {
            // The re-screen allocates its own scratch (vanishing and
            // landing sets, walk state, the run-plan occupancy copy), so
            // it can itself throw on system exhaustion. No exception may
            // escape the update tick, and a re-screen that cannot run to
            // completion is a late staging failure — the section-19.5
            // sentence applies verbatim: the staged revision is
            // discarded, the old revision survives intact. Routed
            // through the same discard arm below.
            try {
#if defined(HARKEN_TEST_CORE_INJECTION)
                if (PackFaultHit(PackStagingFault::BeforeApply)) {
                    // At activation the BeforeApply fault step models
                    // the failure the call-time gates cannot reach: the
                    // re-screen's own scratch allocation throwing.
                    throw std::bad_alloc();
                }
#endif
                r = ScreenPackRevision(engine, *record, revision);
                if (r == VN_OK) {
                    // Caller mutations since staging can grow every binding store.
                    revision.preparedBindingPurgeExits.resize(engine.params.BindingCapacity());
                    revision.bindingDefinitionOccupancy.resize(engine.bindings.DefinitionCapacity());
                    revision.bindingAttachmentOccupancy.resize(engine.bindings.AttachmentCapacity());
                }
                if ((r == VN_OK || r == VN_IN_USE) &&
                    PackRevisionTouchesGuardedCompletion(engine, revision)) {
                    r = VN_OK;
                    deferActivation = true;
                }
                if (r == VN_OK &&
                    PendingPackVariableDependenciesBlocked(engine,
                                                           revision)) {
                    deferActivation = true;
                }
                if (!deferActivation && r == VN_OK &&
                    revision.activationAttemptPrepared &&
                    revision.activationAttemptTopologyPlanCount !=
                        engine.topologyPlanCount) {
                    ReleaseRevisionActivationAttempt(engine, revision);
                }
                if (!deferActivation && r == VN_OK && revision.needsPlan &&
                    !revision.activationAttemptPrepared) {
#if defined(HARKEN_TEST_CORE_INJECTION)
                    if (PackFaultHit(
                            PackStagingFault::
                                ActivationProspectiveTopology)) {
                        deferActivation = true;
                    } else
#endif
                    if (!PrepareRevisionProspectiveTopology(
                                   engine, revision)) {
                        r = VN_BAD_PACK;
                    } else {
                        ProspectiveTopologyView prospective{};
                        prospective.busCount =
                            revision.prospectiveBusCount;
                        prospective.busIds =
                            revision.prospectiveBusIds.data();
                        prospective.parents =
                            revision.prospectiveParents.data();
                        prospective.alive =
                            revision.prospectiveAlive.data();
                        prospective.sends = &revision.prospectiveSends;
                        prospective.feederCount =
                            revision.topologyFeederCount.data();
                        prospective.emittedFeeders =
                            revision.topologyEmittedFeeders.data();
                        prospective.emitted =
                            revision.topologyEmitted.data();
                        if (!TopoSortBuses(
                                engine, kInvalidBusIndex,
                                kInvalidBusIndex, nullptr,
                                kInvalidBusIndex, kInvalidBusIndex,
                                nullptr, nullptr, false,
                                kInvalidBusIndex, 0xFFFFFFFFu,
                                revision.dynamicRouteCandidates.empty()
                                    ? nullptr
                                    : revision.dynamicRouteCandidates.data(),
                                static_cast<std::uint32_t>(
                                    revision.dynamicRouteCandidates.size()),
                                revision.dynamicRouteRemovals.empty()
                                    ? nullptr
                                    : revision.dynamicRouteRemovals.data(),
                                static_cast<std::uint32_t>(
                                    revision.dynamicRouteRemovals.size()),
                                nullptr, 0, nullptr, 0,
                                &prospective)) {
                            r = VN_BAD_PACK;
                        }
                    }
                }
            } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
                // Diagnostic code for the discard log only; the value
                // never crosses the C boundary from here.
                r = VN_BACKPRESSURE;
            }
        }
        if (deferActivation) {
            ReleaseRevisionActivationAttempt(engine, revision);
            ++i;
            continue;
        }
        if (r == VN_OK &&
            !PrepareRevisionProspectiveTopology(engine, revision)) {
            r = VN_BAD_PACK;
        }
        if (r == VN_OK) {
            try {
                r = PreparePackBusPublicationTargets(engine, revision);
            } catch (const std::bad_alloc&) {
                harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
                r = VN_OUT_OF_MEMORY;
            }
        }
        if (r == VN_OK && PackRevisionClaimsBlocked(engine, revision)) {
            engine.commands.NoteBackpressure();
            deferActivation = true;
        }
        if (deferActivation) {
            ReleaseRevisionActivationAttempt(engine, revision);
            ++i;
            continue;
        }
        if (r != VN_OK) {
            // The world drifted during the gap: discard the staged
            // revision whole; the old revision stays in force.
            ReleaseRevisionReservations(engine, revision);
            LogRecord log{};
            log.level = VN_LOG_WARN;
            log.code = kLogCodePackRevisionDiscarded;
            log.arg0 = revision.handle;
            log.arg1 = static_cast<std::uint64_t>(
                static_cast<std::uint32_t>(r));
            engine.logicLogRing.Push(log);
            pending.erase(pending.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        const std::uint32_t commandsNeeded =
            RevisionCommandCount(engine, *record, revision);
        if (!AdmitCommandBatch(engine, commandsNeeded)) {
            if (!revision.activationAttemptPrepared) {
                ReleaseRevisionActivationAttempt(engine, revision);
            }
            ++i;
            continue;
        }
        if (revision.needsPlan &&
            !revision.activationAttemptPrepared) {
            if (revision.planIndex == kInvalidTopologyPlanIndex) {
                engine.topologyPlans.DrainRetire();
                revision.planIndex = engine.topologyPlans.AcquireSparse(engine.busSendActive + 1);
        harken::ClearPairedInstallAckIdentity(engine, revision.planIndex);
                if (revision.planIndex == kInvalidTopologyPlanIndex) {
                    ++i;
                    continue;
                }
            }
            engine.dynamicRoutes.DrainAudioMessages();
            revision.dynamicPlanIndex =
                engine.dynamicRoutes.AcquirePlan();
            if (revision.dynamicPlanIndex ==
                kInvalidDynamicRoutePlanIndex) {
                ReleaseRevisionActivationAttempt(engine, revision);
                ++i;
                continue;
            }
            const std::uint64_t planRevision =
                engine.dynamicRoutes.PlanRevision(
                    revision.dynamicPlanIndex);
            bool tapsReady = true;
            const auto tapUse = revision.dynamicBusTapBacking.Use();
            for (DynamicRouteDefinition& candidate :
                 revision.dynamicRouteCandidates) {
                candidate.targetBusIndex =
                    ProspectiveRevisionBusIndex(
                        engine, revision, candidate.targetBusId);
                candidate.sourceIndex =
                    ProspectiveRevisionBusIndex(
                        engine, revision, candidate.sourceId);
                candidate.pendingPlanRevision = planRevision;
                if (candidate.targetBusIndex == kInvalidBusIndex ||
                    candidate.sourceIndex == kInvalidBusIndex ||
                    !engine.dynamicRoutes.AcquireRouteTap(candidate)) {
                    tapsReady = false;
                    break;
                }
            }
            if (!tapsReady) {
                ReleaseRevisionActivationAttempt(engine, revision);
                ++i;
                continue;
            }
            if (!engine.dynamicRoutes.BuildPlanOverlay(
                    revision.dynamicPlanIndex,
                    revision.dynamicRouteCandidates.empty()
                        ? nullptr
                        : revision.dynamicRouteCandidates.data(),
                    static_cast<std::uint32_t>(
                        revision.dynamicRouteCandidates.size()),
                    revision.dynamicRouteRemovals.empty()
                        ? nullptr
                        : revision.dynamicRouteRemovals.data(),
                    static_cast<std::uint32_t>(
                        revision.dynamicRouteRemovals.size()))) {
                // BuildPlanOverlay already recycled the failed plan.
                revision.dynamicPlanIndex =
                    kInvalidDynamicRoutePlanIndex;
                ReleaseRevisionActivationAttempt(engine, revision);
                ++i;
                continue;
            }
            ProspectiveTopologyView prospective{};
            prospective.busCount = revision.prospectiveBusCount;
            prospective.busIds = revision.prospectiveBusIds.data();
            prospective.generations =
                revision.prospectiveBusGenerations.data();
            prospective.parents = revision.prospectiveParents.data();
            prospective.alive = revision.prospectiveAlive.data();
            prospective.sends = &revision.prospectiveSends;
            prospective.feederCount =
                revision.topologyFeederCount.data();
            prospective.emittedFeeders =
                revision.topologyEmittedFeeders.data();
            prospective.emitted = revision.topologyEmitted.data();
            try {
                FillPlan(
                    engine, revision.planIndex, nullptr, false,
                    kInvalidBusIndex, 0xFFFFFFFFu,
                    revision.dynamicRouteCandidates.empty()
                        ? nullptr
                        : revision.dynamicRouteCandidates.data(),
                    static_cast<std::uint32_t>(
                        revision.dynamicRouteCandidates.size()),
                    revision.dynamicRouteRemovals.empty()
                        ? nullptr
                        : revision.dynamicRouteRemovals.data(),
                    static_cast<std::uint32_t>(
                        revision.dynamicRouteRemovals.size()),
                    &revision.addSends, &revision.relevelSends,
                    nullptr, 0, nullptr, 0, &prospective);
                StampRevisionMigrationTargets(engine, revision);
            } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
                ReleaseRevisionActivationAttempt(engine, revision);
                ++i;
                continue;
            }
            revision.activationAttemptPrepared = true;
            revision.activationAttemptTopologyPlanCount =
                engine.topologyPlanCount;
        }
        // Effect seed tokens carry dense Bus indices. Prepare them only after
        // the complete topology/dynamic-route attempt has frozen its identity;
        // every earlier plan/tap refusal therefore leaves no index-bearing
        // reservation behind for a caller topology change to stale.
        if (!PrepareRevisionEffectParamSeeds(engine, revision)) {
            ReleaseRevisionActivationAttempt(engine, revision);
            ++i;
            continue;
        }
        if (ApplyPackRevision(engine, revision) != VN_OK) {
            // Preparation, exact queue reservation, or the transactional
            // media swap refused before publication. A complete plan/tap
            // attempt retains its identity for the retry; revisions without
            // a plan release their prepared seed reservations immediately.
            if (!revision.activationAttemptPrepared) {
                ReleaseRevisionActivationAttempt(engine, revision);
            }
            ++i;
            continue;
        }
        // The revision transaction is fully published and no rollback guard
        // remains live. This observation-only diagnostic is catch-all and
        // cannot change the result of the completed revision.
        ObservePinnedGenerationHighWater(engine);
        pending.erase(pending.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

} // namespace harken
