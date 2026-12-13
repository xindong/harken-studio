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

#include "../playback/PlaybackTemplates.h"

namespace harken_api {}
using namespace harken_api;

namespace harken {

bool Engine::FreezePreparedPendingVariableGroupChildren(EngineActionPlayScratch& producer,
    const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement,
    bool* outWaiting) noexcept {
    if (outWaiting != nullptr) *outWaiting = false;
    if (!StagePreparedPendingVariableGroupChildren(producer, attempt, placement)) return false;
    bool waiting = false;
    if (!variables.PreparedPendingVariableGroupReadyToFreeze(*this, producer, attempt, placement, &waiting)) {
        if (!waiting) return false;
        const auto* child = OriginalPreparedPendingVariableGroupChildren(producer, attempt, placement);
        if (child == nullptr || !variables.PrepareReadCutSources(*this, child->pendingVariableReplacementCut)) return false;
    }
    return variables.FreezePreparedPendingVariableGroup(*this, producer, attempt, placement, outWaiting);
}

bool Engine::StagePreparedPendingVariableGroupChildren(EngineActionPlayScratch& producer,
    const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement) noexcept {
    VariableReadCutReader reader;
    if (!variables.BeginPreparedPendingVariableGroupPlacement(*this, producer, attempt, placement, &reader)) return false;
    const auto* child = OriginalPreparedPendingVariableGroupChildren(producer, attempt, placement);
    if (child == nullptr) return false;
    if (child->voiceStartCount == 0 ||
        variables.PendingTimelineReadUseFrozen(child->voiceStarts[0].initialVariableReadUse)) return true;
    const bool staged = [&]() noexcept {
        if (!params.BeginVariableProjection()) return false;
        struct Restore {
            ParamSystem& params;
            ~Restore() { params.RestoreVariableProjection(); }
        } restore{params};
        for (std::uint32_t index = 0; index < child->voiceStartCount; ++index) {
            const auto& start = child->voiceStarts[index];
            if (variables.PendingTimelineReadUseStaged(start.initialVariableReadUse)) continue;
            struct Writer {
                std::array<CommandRecord, kBuiltinTargetCount + 4u> commands{};
                std::uint32_t count = 0;
                bool valid = true;
                bool Push(const CommandRecord& command) noexcept {
                    if (count == commands.size()) { valid = false; return false; }
                    commands[count++] = command;
                    return true;
                }
            } writer;
            if (!PushPrimedInitialValuesWith(*this, start.renderHandle, writer, &reader, true) || !writer.valid ||
                !variables.StagePreparedPendingVariableGroupInitializer(*this, producer, attempt, placement,
                    index, {writer.commands.data(), writer.count})) return false;
        }
        return true;
    }();
    return staged;
}

// Send-slot observability: the high-water of concurrently tracked send slots
// (bus->bus edges + voice sends). Bus edges are exact; a voice's sends are
// tracked from the logic mirror, reset when its render slot is reused (the
// established per-slot-mirror discipline).
void UpdateSendHighWater(harken::Engine& engine) noexcept {
    const std::uint64_t total = engine.busSendActive + engine.voiceSendActive;
    if (total > engine.sendSlotHighWater) {
        engine.sendSlotHighWater = total;
    }
}

void ResetBusLogicSlot(harken::Engine& engine,
                       std::uint32_t busIndex,
                       std::uint32_t retiringGeneration,
                       std::uint32_t newGeneration) noexcept {
    if (busIndex >= engine.BusCapacity()) {
        return;
    }
    if (retiringGeneration != 0) {
        engine.busTargets.RetireBusGeneration(busIndex,
                                              retiringGeneration);
        engine.effectParamTargets.ClearObject(
            harken::EffectParamTargetStore::Scope::Bus,
            static_cast<std::uint64_t>(busIndex), retiringGeneration);
    }
    if (newGeneration != 0) {
        engine.busTargets.InitializeBusGeneration(busIndex, newGeneration);
    }
    engine.busEffects.ClearBus(busIndex);
    engine.SetBusEffectRefs(busIndex, {});

    engine.busFilterSettings.Clear(busIndex);
    engine.busVolumePublished[busIndex] = 0;

    if (busIndex < engine.busEffectSlotBypass.size()) {
        engine.busEffectSlotBypass[busIndex] = 0;
    }
    engine.busFaderAfterSlots[busIndex] = engine.config.fxSlotsPerBus;
    engine.busOwnerCookies[busIndex] = 0;
    engine.busTopologyOwnerIds[busIndex] = 0;
    engine.busMuted[busIndex] = 0;
    engine.busSoloed[busIndex] = 0;
    engine.busOutputLayout[busIndex] = engine.config.mixChannelLayout;
    engine.busCustomDownmix.erase(busIndex);

    engine.busSends.EraseIf([&](const auto& edge) { return edge.source == busIndex; });
}

namespace {

using RoutingStore = EnginePreparedRoutingMigrationV1::Store;

template <typename Fn>
bool VisitPreparedRoutingOwners(Engine& engine, Fn&& fn) {
    const auto visit = [&](RoutingStore store, std::uint32_t outer, auto& starts,
                           std::uint32_t count, std::uint64_t generation,
                           EnginePlayableServiceRow* service) {
        if (count > starts.size()) return false;
        for (std::uint32_t i = 0; i < count; ++i) {
            if (starts[i].prepared && !fn(store, outer, i, generation, service, starts[i])) return false;
        }
        return true;
    };
    for (std::uint32_t i = 0; i < engine.actionPlayScratch.size(); ++i) {
        if (!engine.actionPlayScratch.IsConstructed(i)) continue;
        auto& scratch = engine.actionPlayScratch[i];
        if (!visit(RoutingStore::ActionCurrent, i, scratch.voiceStarts, scratch.voiceStartCount,
                   scratch.storage.generation, scratch.row) ||
            !visit(RoutingStore::ActionFuture, i, scratch.queueSuccessorVoiceStarts,
                   scratch.queueSuccessorVoiceStartCount, scratch.storage.generation, scratch.row)) return false;
    }
    for (std::uint32_t i = 0; i < engine.actionQueueReplacementScratch.size(); ++i) {
        auto& scratch = engine.actionQueueReplacementScratch[i];
        if (scratch.prepared && !visit(RoutingStore::Replacement, i, scratch.successorStarts,
                                     scratch.successorLeafCount, 0, scratch.row)) return false;
    }
    auto& scratch = engine.timelineStartScratch;
    return !scratch.occupied || visit(RoutingStore::Timeline, 0, scratch.starts,
        static_cast<std::uint32_t>(scratch.starts.size()), 0, nullptr);
}

bool SameTimelineRoutingIdentity(const EngineTimelineVoiceInstallIdentity& a,
                                const EngineTimelineVoiceInstallIdentity& b) noexcept {
    if (a.renderHandle != b.renderHandle || a.rootInstance != b.rootInstance ||
        a.onsetFrame != b.onsetFrame || a.startArm.slot != b.startArm.slot ||
        a.startArm.generation != b.startArm.generation || a.releaseObserver.slot != b.releaseObserver.slot ||
        a.releaseObserver.targetSequence != b.releaseObserver.targetSequence ||
        a.busIndex != b.busIndex || a.busGeneration != b.busGeneration) return false;
    const auto& x = a.target;
    const auto& y = b.target;
    if (x.programSemanticFingerprint != y.programSemanticFingerprint ||
        x.clipGuidHigh != y.clipGuidHigh || x.clipGuidLow != y.clipGuidLow ||
        x.subjectGuidHigh != y.subjectGuidHigh || x.subjectGuidLow != y.subjectGuidLow ||
        x.trackId != y.trackId || x.clipId != y.clipId || x.subjectId != y.subjectId ||
        x.loopIteration != y.loopIteration || x.occurrenceOrdinal != y.occurrenceOrdinal) return false;
    return a.voiceSends == b.voiceSends;
}

bool CandidateRetainsRef(const Engine& engine, const TopologyPlanView& candidate,
                        std::uint32_t index, std::uint32_t generation) noexcept {
    return index < candidate.slotCount && candidate.alive[index] != 0 &&
        candidate.generations[index] == generation && engine.buses.LogicRefMatches({index, generation}) &&
        candidate.busIds[index] == engine.buses.IdAt(index);
}

bool ValidRoutingCandidate(const TopologyPlanView& candidate) noexcept {
    return candidate.valid && candidate.slotCount != 0 && candidate.alive != nullptr &&
        candidate.busIds != nullptr && candidate.generations != nullptr && candidate.migrationTargets != nullptr;
}

}

bool CaptureBusActivityOwners(Engine& engine, const TopologyPlanView& topology,
    std::span<const CommandRecord> prospective, BusActivityRoots& out) noexcept {
    if (!topology.valid || topology.slotCount == 0 || topology.alive == nullptr ||
        topology.generations == nullptr || !topology.alive[0]) return false;
    try {
        BusActivityRoots next;
        const auto* signals = topology.signals;
        std::vector<std::uint32_t> matches(signals != nullptr ? signals->NodeCount() : 0);
        const auto valid = [&](BusSlotRef ref) {
            return ref.index < topology.slotCount && topology.alive[ref.index] &&
                topology.generations[ref.index] == ref.generation;
        };
        const auto dryTarget = [&](BusSlotRef ref) {
            if (valid(ref)) return ref;
            const auto migrated = ref.index < topology.slotCount && topology.migrationTargets != nullptr
                ? topology.migrationTargets[ref.index] : 0u;
            const auto index = migrated < topology.slotCount && topology.alive[migrated] ? migrated : 0u;
            return BusSlotRef{index, topology.generations[index]};
        };
        const auto member = [&](std::span<const PlaybackPathRow> path) {
            const auto count = signals != nullptr ? signals->MatchMember(path, matches) : 0u;
            if (count == UINT32_MAX) return UINT32_MAX;
            next.signals.insert(next.signals.end(), matches.begin(), matches.begin() + count);
            return count;
        };
        const auto route = [&](BusSlotRef ref, std::uint32_t members, bool dry) {
            if (dry) ref = dryTarget(ref);
            else if (!valid(ref)) return;
            next.buses.push_back(ref);
            // MatchMember preserves the actual inner-to-outer carrier order.
            if (members != 0) next.members.push_back({matches[members - 1], ref});
        };
        const auto installed = [&](VnVoiceHandle render, BusSlotRef dry, const VoiceSendConfigs& sends) {
            std::uint32_t count = 0;
            const auto slot = static_cast<std::uint32_t>(render);
            if (signals != nullptr && render != 0 && slot < engine.playbackPaths.size() &&
                engine.playbackPaths[slot].voiceInstance == render) {
                const auto path = engine.playbackPaths[slot].Capture();
                count = member({path.path.rows, path.path.rowCount});
                if (count == UINT32_MAX) return false;
            }
            route(dry, count, true);
            for (const auto& send : sends) if (send.active)
                route({send.targetBusIndex, send.targetBusGeneration}, count, false);
            return true;
        };
        const auto prepared = [&](VnVoiceHandle render) {
            VoicePool::PreparedRoutingV1 routing;
            std::span<const PlaybackPathRow> path;
            if (!engine.voices.CapturePreparedRoutingV1(render, &routing, &path)) return false;
            const auto count = member(path);
            if (count == UINT32_MAX) return false;
            route({routing.busIndex, routing.busGeneration}, count, true);
            for (const auto& send : routing.SendRoutes()) if (send.active)
                route({send.busIndex, send.busGeneration}, count, false);
            return true;
        };
        for (std::size_t slot = 0; slot < engine.voicePlayFacts.size(); ++slot) {
            const auto& facts = engine.voicePlayFacts[slot];
            if (facts.valid && facts.renderHandle != 0 && engine.voices.IsAlive(facts.renderHandle) &&
                !installed(facts.renderHandle, {facts.busIndex, facts.busGeneration}, engine.voiceSendConfig[slot]))
                return false;
        }
        for (std::size_t slot = 0; slot < engine.timelineVoiceInstallIdentities.size(); ++slot) {
            const auto& identity = engine.timelineVoiceInstallIdentities[slot];
            if (identity.renderHandle != 0 && engine.voices.IsAlive(identity.renderHandle) &&
                !installed(identity.renderHandle, {identity.busIndex, identity.busGeneration}, engine.voiceSendConfig[slot]))
                return false;
        }
        bool ok = true;
        engine.ledger.ForEachPending([&](std::uint32_t slot, VnVoiceHandle handle) {
            const auto& pending = engine.pendingStarts[slot];
            if (pending.active && pending.publicHandle == handle)
                ok &= installed(0, {pending.busIndex, pending.busGeneration}, pending.voiceSends);
        });
        engine.ledger.ForEachParked([&](std::uint32_t slot, VnVoiceHandle) {
            const auto& park = engine.parkRecords[slot];
            if (park.active)
                ok &= installed(park.facts.renderHandle, {park.facts.busIndex, park.facts.busGeneration}, park.voiceSends);
        });
        if (!ok || !VisitPreparedRoutingOwners(engine,
            [&](RoutingStore, std::uint32_t, std::uint32_t, std::uint64_t,
                EnginePlayableServiceRow*, EnginePreparedTimelineVoiceStart& start) {
                return prepared(start.renderHandle);
            })) return false;
        struct SliceRoots { const TopologyPlanView& topology; BusActivityRoots& roots; };
        SliceRoots sliceRoots{topology, next};
        if (!engine.variableSlices.VisitPendingTargets(&sliceRoots,
            [](void* context, VariableSliceRef, const VariableTargetLocator& target) {
                auto& data = *static_cast<SliceRoots*>(context);
                if (target.scope != VariableTargetScope::Bus && target.scope != VariableTargetScope::BusEffect)
                    return true;
                if (target.object >= data.topology.slotCount) return true;
                const auto bus = static_cast<std::uint32_t>(target.object);
                if (data.topology.alive[bus] && data.topology.generations[bus] == target.objectGeneration)
                    data.roots.buses.push_back({bus, target.objectGeneration});
                return true;
            })) return false;
        const auto setting = [&](std::uint32_t bus, std::uint32_t generation) {
            if (bus < topology.slotCount)
                route({bus, generation != 0 ? generation : topology.generations[bus]}, 0, false);
        };
        for (const auto& command : prospective) {
            switch (command.opcode) {
            case kOpcodeSetBusVolume:
                setting(command.payload.setBusVolume.busIndex, command.payload.setBusVolume.busGeneration); break;
            case kOpcodeSetBusFilter:
                setting(command.payload.setBusFilter.busIndex, command.payload.setBusFilter.busGeneration); break;
            case kOpcodeSetBusSendLevel:
                setting(command.payload.setBusSendLevel.fromBus, command.payload.setBusSendLevel.fromGeneration);
                setting(command.payload.setBusSendLevel.toBus, command.payload.setBusSendLevel.toGeneration); break;
            case kOpcodeSetBusEffect:
                setting(command.payload.setBusEffect.busIndex, command.payload.setBusEffect.busGeneration); break;
            case kOpcodeClearBusEffect:
                setting(command.payload.clearBusEffect.busIndex, command.payload.clearBusEffect.busGeneration); break;
            case kOpcodeSetBusEffectParam:
                if (command.flags == kCommandFlagPreviewBusEffect) {
                    const auto bus = BusSlotRef::FromPacked(command.payload.previewBusEffectControl.host);
                    setting(bus.index, bus.generation);
                } else if (command.flags == kCommandFlagPreparedCompressor) {
                    const auto bus = BusSlotRef::FromPacked(command.payload.setCompressorEffectParam.host);
                    setting(bus.index, bus.generation);
                } else setting(command.payload.setBusEffectParam.busIndex, command.payload.setBusEffectParam.busGeneration);
                break;
            case kOpcodeSetBusEffectBypass:
                if (command.flags == kCommandFlagPreviewBusEffect) {
                    const auto bus = BusSlotRef::FromPacked(command.payload.previewBusEffectControl.host);
                    setting(bus.index, bus.generation);
                } else setting(command.payload.setBusEffectBypass.busIndex, command.payload.setBusEffectBypass.busGeneration);
                break;
            case kOpcodeSetBusFaderPoint:
                setting(command.payload.setBusFaderPoint.busIndex, command.payload.setBusFaderPoint.busGeneration); break;
            default: break;
            }
            if (command.opcode == kOpcodePlay &&
                command.payload.play.batch.batchKind != PlayLedBatchKind::TimelineControlArm &&
                !prepared(command.payload.play.handle)) return false;
            if (command.opcode == kOpcodeSetVoiceSend) {
                if ((command.flags & kCommandFlagVoiceSendSet) == 0) return false;
                const auto* set = reinterpret_cast<const VoiceSendSet*>(command.payload.setVoiceSend.setAddress);
                if (set == nullptr || set->preparedRoutes == nullptr ||
                    set->host != command.payload.setVoiceSend.handle) return false;
                for (const auto& send : *set->preparedRoutes) if (send.active)
                    route({send.busIndex, send.busGeneration}, 0, false);
            }
        }
        out = std::move(next);
        return true;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
}

bool ValidatePreparedTimelineVoiceStartRoutingV1(Engine& engine,
    const EnginePreparedTimelineVoiceStart& prepared) noexcept {
    if (!prepared.prepared || !prepared.voiceOwnershipHeld || !prepared.ledgerOwnershipHeld ||
        !prepared.armOwnershipHeld || prepared.ledgerSlot == UINT32_MAX || !prepared.arm.Valid() ||
        prepared.commandCount == 0 || prepared.commandCount > prepared.commands.size() ||
        prepared.effectCount > prepared.effects.size()) return false;
    for (std::uint32_t i = 0; i < prepared.effectCount; ++i)
        if (!prepared.effectOwnershipHeld[i]) return false;
    VoicePool::PreparedRoutingV1 routing{};
    EngineTimelineVoiceInstallIdentity identity{};
    if (!engine.voices.CapturePreparedRoutingV1(prepared.renderHandle, &routing) ||
        !engine.CaptureTimelineVoiceInstallIdentity(prepared.renderHandle, &identity) ||
        identity.startArm.slot != prepared.arm.slot || identity.startArm.generation != prepared.arm.generation ||
        identity.releaseObserver.slot != prepared.releaseObserver.slot ||
        identity.releaseObserver.targetSequence != prepared.releaseObserver.targetSequence ||
        routing.busIndex != identity.busIndex || routing.busGeneration != identity.busGeneration ||
        !engine.buses.LogicRefMatches({routing.busIndex, routing.busGeneration})) return false;
    const auto& head = prepared.commands[0];
    const std::uint32_t inheritedCommands = prepared.inheritedStop.operationSlot != UINT32_MAX ? 1u : 0u;
    if (head.opcode != kOpcodePlay || head.payload.play.handle != prepared.renderHandle ||
        head.payload.play.batch.batchKind != PlayLedBatchKind::TimelineArm ||
        head.payload.play.batch.batchVersion != kPlayLedBatchVersion ||
        head.payload.play.batch.batchCommandCount == 0 ||
        head.payload.play.batch.batchCommandCount != prepared.commandCount - inheritedCommands ||
        head.payload.play.batch.armToken != ((static_cast<std::uint64_t>(prepared.arm.generation) << 32) | prepared.arm.slot)) return false;
    if (inheritedCommands != 0) {
        const auto slot = prepared.inheritedStop.firstResource;
        if (slot >= engine.authoredStopResources.size()) return false;
        const auto& resource = engine.authoredStopResources[slot];
        const auto& command = prepared.commands[prepared.commandCount - 1];
        if (!resource.prepared || resource.operationSlot != prepared.inheritedStop.operationSlot ||
            !resource.arm.Valid() || resource.installation.renderHandle != prepared.renderHandle ||
            command.opcode != kOpcodePlay || command.payload.play.handle != prepared.renderHandle ||
            command.payload.play.sourceIdentity != prepared.renderHandle ||
            command.payload.play.batch.batchKind != PlayLedBatchKind::TimelineControlArm ||
            command.payload.play.batch.batchVersion != kPlayLedBatchVersion ||
            command.payload.play.batch.batchCommandCount != 1 ||
            command.payload.play.batch.armToken != ((static_cast<std::uint64_t>(resource.arm.generation) << 32) | resource.arm.slot)) return false;
    }
    const auto routes = routing.SendRoutes();
    std::size_t active = 0;
    for (const auto& route : routes) {
        if (!route.active) continue;
        const auto* send = identity.voiceSends.Find(route.slot);
        if (send == nullptr || !send->active || send->targetBusIndex != route.busIndex ||
            send->targetBusGeneration != route.busGeneration || send->incarnation != route.incarnation ||
            !engine.buses.LogicRefMatches({route.busIndex, route.busGeneration})) return false;
        ++active;
    }
    if (active != identity.voiceSends.size()) return false;
    // Initial membership is owned by the prepared Voice; no per-Send command
    // may bypass that exact routing proof.
    for (std::uint32_t i = 1; i < prepared.commandCount; ++i)
        if (prepared.commands[i].opcode == kOpcodeSetVoiceSend ||
            prepared.commands[i].opcode == kOpcodeClearVoiceSend) return false;
    return true;
}

bool PrepareUnpublishedTimelineRoutingV1(Engine& engine, const TopologyPlanView& candidate,
                                         EnginePreparedRoutingMigrationV1& out) {
    if (out.owner != nullptr || !ValidRoutingCandidate(candidate)) return false;
    const auto domain = engine.projectGenerationReservationDomain;
    if (domain == nullptr || !domain->live || domain->liveEngine != &engine) return false;
    out.rows.clear();
    out.sendMirrors = PrepareVoiceSendMirrorMigrationV1(engine,
        candidate.generations, candidate.alive, candidate.slotCount);
    std::vector<VnVoiceHandle> handles;
    const bool captured = VisitPreparedRoutingOwners(engine,
        [&](RoutingStore store, std::uint32_t outer, std::uint32_t index,
            std::uint64_t generation, EnginePlayableServiceRow* service,
            EnginePreparedTimelineVoiceStart& token) {
        if (!ValidatePreparedTimelineVoiceStartRoutingV1(engine, token)) return false;
        EnginePreparedRoutingMigrationV1::Row row{};
        row.store = store;
        row.outer = outer;
        row.index = index;
        row.storageGeneration = generation;
        row.service = service;
        if (service != nullptr) {
            row.serviceIdentity = service->identity;
            row.serviceOwner = service->ownerInstance;
            row.serviceEpoch = service->ownerEpoch;
        }
        row.address = &token;
        row.handle = token.renderHandle;
        row.ledgerSlot = token.ledgerSlot;
        row.arm = token.arm;
        row.commandCount = token.commandCount;
        if (!engine.voices.CapturePreparedRoutingV1(row.handle, &row.before) ||
            !engine.CaptureTimelineVoiceInstallIdentity(row.handle, &row.identityBefore)) return false;
        row.after = row.before;
        row.identityAfter = row.identityBefore;
        const auto bytes = static_cast<std::size_t>(row.commandCount) * sizeof(CommandRecord);
        row.expectedCommands.resize(bytes);
        row.nextCommands.resize(row.commandCount);
        std::memcpy(row.expectedCommands.data(), token.commands.data(), bytes);
        std::memcpy(row.nextCommands.data(), token.commands.data(), bytes);
        if (!CandidateRetainsRef(engine, candidate, row.before.busIndex, row.before.busGeneration)) {
            if (row.before.busIndex >= candidate.slotCount) return false;
            const auto target = candidate.migrationTargets[row.before.busIndex];
            if (target >= candidate.slotCount ||
                !CandidateRetainsRef(engine, candidate, target, candidate.generations[target])) return false;
            row.after.busIndex = target;
            row.after.busGeneration = candidate.generations[target];
            row.identityAfter.busIndex = target;
            row.identityAfter.busGeneration = candidate.generations[target];
            row.changed = true;
        }
        row.identityAfter.voiceSends = row.identityBefore.voiceSends.Without([&](const auto& send) {
            return !CandidateRetainsRef(engine, candidate, send.targetBusIndex, send.targetBusGeneration);
        });
        if (!(row.identityAfter.voiceSends == row.identityBefore.voiceSends)) {
            const auto routes = row.before.SendRoutes();
            auto changed = std::make_shared<std::vector<VoiceSendRoute>>(routes.begin(), routes.end());
            for (auto& route : *changed)
                if (!row.identityAfter.voiceSends.Find(route.slot)) route.active = false;
            row.after.sends = std::move(changed);
            row.changed = true;
        }
        if (!engine.voices.CanCommitPreparedRoutingMigrationV1(row.handle, row.before, row.after)) return false;
        handles.push_back(row.handle);
        out.rows.push_back(std::move(row));
        return true;
    });
    if (!captured) return false;
    std::sort(handles.begin(), handles.end());
    if (std::adjacent_find(handles.begin(), handles.end()) != handles.end()) return false;
    out.owner = &engine;
    out.domain = domain;
    out.domainEpoch = domain->epoch;
    out.graphRevision = engine.acceptedBusTopologyRevision;
    return true;
}

bool CanCommitUnpublishedTimelineRoutingV1(Engine& engine, const TopologyPlanView& candidate,
    const EnginePreparedRoutingMigrationV1& prepared) noexcept {
    const auto domain = prepared.domain.lock();
    if (prepared.owner != &engine || domain == nullptr || !domain->live || domain->liveEngine != &engine ||
        domain->epoch != prepared.domainEpoch || prepared.graphRevision != engine.acceptedBusTopologyRevision ||
        !ValidRoutingCandidate(candidate)) return false;
    if (!CanCommitVoiceSendMirrorMigrationV1(prepared.sendMirrors)) return false;
    std::size_t cursor = 0;
    const bool matched = VisitPreparedRoutingOwners(engine,
        [&](RoutingStore store, std::uint32_t outer, std::uint32_t index,
            std::uint64_t generation, EnginePlayableServiceRow* service,
            EnginePreparedTimelineVoiceStart& token) noexcept {
        if (cursor >= prepared.rows.size()) return false;
        const auto& row = prepared.rows[cursor++];
        if (row.store != store || row.outer != outer || row.index != index || row.storageGeneration != generation ||
            row.address != &token || row.service != service || row.handle != token.renderHandle ||
            row.ledgerSlot != token.ledgerSlot || row.arm.slot != token.arm.slot ||
            row.arm.generation != token.arm.generation || row.commandCount != token.commandCount) return false;
        if (service != nullptr && (service->identity.slot != row.serviceIdentity.slot ||
            service->identity.generation != row.serviceIdentity.generation || service->ownerInstance != row.serviceOwner ||
            service->ownerEpoch != row.serviceEpoch)) return false;
        if (!ValidatePreparedTimelineVoiceStartRoutingV1(engine, token) ||
            !engine.voices.CanCommitPreparedRoutingMigrationV1(row.handle, row.before, row.after)) return false;
        EngineTimelineVoiceInstallIdentity identity{};
        if (!engine.CaptureTimelineVoiceInstallIdentity(row.handle, &identity) ||
            !SameTimelineRoutingIdentity(identity, row.identityBefore) ||
            row.expectedCommands.size() != static_cast<std::size_t>(token.commandCount) * sizeof(CommandRecord) ||
            row.nextCommands.size() != token.commandCount ||
            std::memcmp(row.expectedCommands.data(), token.commands.data(), row.expectedCommands.size()) != 0) return false;
        if (!CandidateRetainsRef(engine, candidate, row.after.busIndex, row.after.busGeneration)) return false;
        for (const auto& send : row.identityAfter.voiceSends) {
            if (send.active && !CandidateRetainsRef(engine, candidate, send.targetBusIndex, send.targetBusGeneration)) return false;
        }
        return true;
    });
    return matched && cursor == prepared.rows.size();
}

void CommitUnpublishedTimelineRoutingV1(Engine& engine,
                                        EnginePreparedRoutingMigrationV1& prepared) noexcept {
    assert(prepared.owner == &engine);
    for (const auto& row : prepared.rows) {
        if (row.changed && !engine.voices.CanCommitPreparedRoutingMigrationV1(
                row.handle, row.before, row.after)) return;
    }
    CommitVoiceSendMirrorMigrationV1(engine, prepared.sendMirrors);
    for (const auto& row : prepared.rows) {
        if (!row.changed) continue;
        engine.voices.CommitPreparedRoutingMigrationV1(row.handle, row.before, row.after);
        row.address->voicePreparation.routing = row.after;
        engine.timelineVoiceInstallIdentities[static_cast<std::uint32_t>(row.handle)] = row.identityAfter;
        std::memcpy(row.address->commands.data(), row.nextCommands.data(),
                    static_cast<std::size_t>(row.commandCount) * sizeof(CommandRecord));
    }
    prepared.owner = nullptr;
}

} // namespace harken
