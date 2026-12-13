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

#include "../control/VoiceControl.h"
#include "../playback/PlaybackTypes.h"
#include "TopologyPublication.h"

namespace harken_api {

// Whether a bus lies on a solo path — inside a soloed bus's subtree
// (soloed ancestor-or-self), or on a soloed bus's ancestor chain to the
// master. Tree edges only: send-fed paths deliberately do not follow solo.
// One bus's solo flag can be overridden so the solo flip computes its
// audibility change set before mutating anything (an override bus of
// kInvalidBusIndex matches nothing and reads the live flags), and one bus's
// tree parent can be overridden the same way so a reparent computes its solo
// audibility shift as a pure preflight.
bool BusOnSoloPathWith(const harken::Engine& engine, std::uint32_t busIndex,
                       std::uint32_t overrideBus, std::uint8_t overrideValue,
                       std::uint32_t treeChild,
                       std::uint32_t treeNewParent) {
    const auto soloed = [&engine, overrideBus,
                         overrideValue](std::uint32_t i) -> bool {
        return i == overrideBus ? overrideValue != 0
                                : engine.busSoloed[i] != 0;
    };
    const auto parentOf = [&engine, treeChild,
                           treeNewParent](std::uint32_t c) -> std::uint32_t {
        return (c == treeChild && treeNewParent != harken::kInvalidBusIndex)
                   ? treeNewParent
                   : engine.buses.ParentOf(c);
    };
    // A soloed ancestor-or-self keeps the whole subtree audible.
    for (std::uint32_t cursor = busIndex;;) {
        if (soloed(cursor)) {
            return true;
        }
        const std::uint32_t parent = parentOf(cursor);
        if (parent == cursor) {
            break; // master reached
        }
        cursor = parent;
    }
    // An ancestor of a soloed bus stays audible so the soloed signal
    // reaches the master.
    const std::uint32_t count = engine.buses.BusCount();
    for (std::uint32_t s = 0; s < count; ++s) {
        if (!soloed(s)) {
            continue;
        }
        for (std::uint32_t up = s;;) {
            const std::uint32_t parent = parentOf(up);
            if (parent == up) {
                break;
            }
            up = parent;
            if (up == busIndex) {
                return true;
            }
        }
    }
    return false;
}

// Effective audibility under a prospective solo state (one flag overridden,
// prospective active count supplied). The live-state reader below fixes the
// override to nothing.
bool BusEffectivelyAudibleWith(const harken::Engine& engine,
                               std::uint32_t busIndex,
                               std::uint32_t soloOverrideBus,
                               std::uint8_t soloOverrideValue,
                               std::uint32_t soloActiveCount) {
    if (busIndex >= engine.busMuted.size()) {
        return true;
    }
    if (engine.busMuted[busIndex] != 0) {
        return false;
    }
    if (soloActiveCount == 0) {
        return true;
    }
    return BusOnSoloPathWith(engine, busIndex, soloOverrideBus,
                             soloOverrideValue);
}

template<class Visitor>
void ForEachTopologySend(const harken::Engine& engine,
    const ProspectiveTopologyView* prospective, std::uint32_t source, Visitor&& visit,
    const harken::BusSendTable* sendsOverride = nullptr) {
    if (sendsOverride != nullptr) {
        for (const auto& edge : sendsOverride->From(source))
            visit(edge, sendsOverride->IndexOf(edge));
    } else if (prospective != nullptr) {
        prospective->ForEachSend(source, engine.config.busSendSlotsPerBus,
            std::forward<Visitor>(visit));
    } else {
        for (const auto& edge : engine.busSends.From(source))
            visit(edge, engine.busSends.IndexOf(edge));
    }
}

bool TopoSortBuses(harken::Engine& engine, std::uint32_t extraFrom,
                   std::uint32_t extraTo, std::uint32_t* order,
                   std::uint32_t treeChild,
                   std::uint32_t treeNewParent,
                   std::uint32_t* outOrderCount,
                   const harken::DynamicRouteDefinition* routeReplacement,
                   bool clearRouteReplacement,
                   std::uint32_t clearTargetBusIndex,
                   std::uint32_t clearTargetEffectSlot,
                   const harken::DynamicRouteDefinition* routeUpserts,
                   std::uint32_t routeUpsertCount,
                   const std::uint32_t* routeRemovals,
                   std::uint32_t routeRemovalCount,
                   const std::uint8_t* excludedBuses,
                   std::uint32_t excludedBusCount,
                   const std::uint8_t* removedSendSlots,
                   std::uint32_t removedSendSlotCount,
                   const ProspectiveTopologyView* prospective,
                   harken::TopologyBuildScratch* buildScratch,
                   const harken::BusSendTable* sendsOverride) {
    const std::uint32_t n =
        prospective != nullptr ? prospective->busCount
                               : engine.buses.BusCount();
    const std::uint32_t slots = engine.config.busSendSlotsPerBus;
    const auto excluded = [excludedBuses, excludedBusCount](
                              std::uint32_t index) {
        return excludedBuses != nullptr && index < excludedBusCount &&
               excludedBuses[index] != 0;
    };
    const auto aliveAt = [&engine, prospective](std::uint32_t index) {
        return prospective != nullptr
                   ? prospective->alive[index] != 0
                   : engine.buses.AliveAt(index);
    };
    const auto parentOf = [&engine, prospective, treeChild,
                           treeNewParent](std::uint32_t c) -> std::uint32_t {
        return (c == treeChild && treeNewParent != harken::kInvalidBusIndex)
                   ? treeNewParent
                   : (prospective != nullptr
                          ? prospective->parents[c]
                          : engine.buses.ParentOf(c));
    };
    // feederCount[x] = edges feeding x (tree children + send sources);
    // emittedFeeders[x] rises as those feeders emit; x is ready when equal.
    // Tombstoned slots take no part: pre-marked emitted, feeding nothing,
    // never picked — the emitted order covers exactly the live buses.
    std::vector<std::uint32_t> localFeederCount;
    std::vector<std::uint32_t> localEmittedFeeders;
    std::vector<std::uint8_t> localEmitted;
    std::uint32_t* feederCount = nullptr;
    std::uint32_t* emittedFeeders = nullptr;
    std::uint8_t* emitted = nullptr;
    if (prospective != nullptr && prospective->feederCount != nullptr &&
        prospective->emittedFeeders != nullptr &&
        prospective->emitted != nullptr) {
        feederCount = prospective->feederCount;
        emittedFeeders = prospective->emittedFeeders;
        emitted = prospective->emitted;
        std::fill_n(feederCount, n, 0u);
        std::fill_n(emittedFeeders, n, 0u);
        std::fill_n(emitted, n, static_cast<std::uint8_t>(0));
    } else if (buildScratch != nullptr) {
        feederCount = buildScratch->feeders.data();
        emittedFeeders = buildScratch->emittedFeeders.data();
        emitted = buildScratch->emitted.data();
        std::fill_n(feederCount, n, 0u);
        std::fill_n(emittedFeeders, n, 0u);
        std::fill_n(emitted, n, static_cast<std::uint8_t>(0));
    } else {
        localFeederCount.assign(n, 0);
        localEmittedFeeders.assign(n, 0);
        localEmitted.assign(n, 0);
        feederCount = localFeederCount.data();
        emittedFeeders = localEmittedFeeders.data();
        emitted = localEmitted.data();
    }
    std::uint32_t liveCount = 0;
    for (std::uint32_t i = 0; i < n; ++i) {
        if (aliveAt(i) && !excluded(i)) {
            ++liveCount;
        } else {
            emitted[i] = 1;
        }
    }
    for (std::uint32_t c = 1; c < n; ++c) {
        if (aliveAt(c) && !excluded(c)) {
            const std::uint32_t parent = parentOf(c);
            if (parent < n && !excluded(parent)) {
                ++feederCount[parent]; // child feeds its parent
            }
        }
    }
    auto forEachSendTarget = [&](std::uint32_t from, auto&& fn) {
        ForEachTopologySend(engine, prospective, from, [&](const harken::BusSendRecord& edge,
                                                         std::uint32_t index) {
            if (removedSendSlots != nullptr && index < removedSendSlotCount &&
                removedSendSlots[index] != 0) return;
            if (!excluded(edge.target)) fn(edge.target);
        }, sendsOverride);
        if (from == extraFrom && extraTo != harken::kInvalidBusIndex &&
            !excluded(extraTo)) {
            fn(extraTo);
        }
    };
    const auto forEachDynamicTarget = [&](std::uint32_t from, auto&& fn) {
        bool replacementSeen = false;
        const auto overlayFor =
            [&](std::uint32_t tableIndex)
            -> const harken::DynamicRouteDefinition* {
            for (std::uint32_t i = 0; i < routeUpsertCount; ++i) {
                if (routeUpserts[i].tableIndex == tableIndex) {
                    return &routeUpserts[i];
                }
            }
            return nullptr;
        };
        const auto overlayRemoved = [&](std::uint32_t tableIndex) {
            for (std::uint32_t i = 0; i < routeRemovalCount; ++i) {
                if (routeRemovals[i] == tableIndex) {
                    return true;
                }
            }
            return false;
        };
        engine.dynamicRoutes.ForEachDefinition(
            [&](const harken::DynamicRouteDefinition& route) {
                if (overlayRemoved(route.tableIndex)) {
                    return;
                }
                if (route.targetBusIndex == clearTargetBusIndex &&
                    route.effectSlot == clearTargetEffectSlot) {
                    return;
                }
                const harken::DynamicRouteDefinition* selected = &route;
                if (const harken::DynamicRouteDefinition* overlay =
                        overlayFor(route.tableIndex)) {
                    selected = overlay;
                }
                if (routeReplacement != nullptr &&
                    route.tableIndex == routeReplacement->tableIndex) {
                    replacementSeen = true;
                    if (clearRouteReplacement) {
                        return;
                    }
                    selected = routeReplacement;
                }
                if (selected->sourceKind == VN_DYNAMIC_SOURCE_BUS &&
                    selected->sourceIndex == from) {
                    fn(selected->targetBusIndex);
                }
            });
        if (routeReplacement != nullptr && !clearRouteReplacement &&
            !replacementSeen &&
            routeReplacement->sourceKind == VN_DYNAMIC_SOURCE_BUS &&
            routeReplacement->sourceIndex == from) {
            fn(routeReplacement->targetBusIndex);
        }
        for (std::uint32_t i = 0; i < routeUpsertCount; ++i) {
            bool live = false;
            engine.dynamicRoutes.ForEachDefinition(
                [&](const harken::DynamicRouteDefinition& route) {
                    if (route.tableIndex == routeUpserts[i].tableIndex) {
                        live = true;
                    }
                });
            if (!live &&
                routeUpserts[i].sourceKind == VN_DYNAMIC_SOURCE_BUS &&
                routeUpserts[i].sourceIndex == from) {
                fn(routeUpserts[i].targetBusIndex);
            }
        }
    };
    for (std::uint32_t from = 0; from < n; ++from) {
        if (!aliveAt(from) || excluded(from)) {
            continue; // a tombstoned row's edges were scrubbed at destroy
        }
        forEachSendTarget(from, [&](std::uint32_t to) {
            if (to < n) {
                ++feederCount[to];
            }
        });
        forEachDynamicTarget(from, [&](std::uint32_t to) {
            if (to < n) {
                ++feederCount[to];
            }
        });
    }
    std::uint32_t count = 0;
    while (true) {
        // Highest-index ready node: reproduces descending order on a pure tree.
        std::uint32_t pick = harken::kInvalidBusIndex;
        for (std::uint32_t i = n; i-- > 0;) {
            if (emitted[i] == 0 &&
                emittedFeeders[i] == feederCount[i]) {
                pick = i;
                break;
            }
        }
        if (pick == harken::kInvalidBusIndex) {
            break; // no ready node: the remainder forms a cycle
        }
        emitted[pick] = 1;
        if (order != nullptr) {
            order[count] = pick;
        }
        ++count;
        if (pick != 0) {
            const std::uint32_t parent = parentOf(pick);
            if (parent < n && !excluded(parent)) {
                ++emittedFeeders[parent];
            }
        }
        forEachSendTarget(pick, [&](std::uint32_t to) {
            if (to < n) {
                ++emittedFeeders[to];
            }
        });
        forEachDynamicTarget(pick, [&](std::uint32_t to) {
            if (to < n) {
                ++emittedFeeders[to];
            }
        });
    }
    if (outOrderCount != nullptr) {
        *outOrderCount = count;
    }
    return count == liveCount;
}

// Fills an acquired plan slot from the current tree + send adjacency: the
// feeds-first order (the graph is known acyclic here), a row-for-row copy of
// the send membership, and the per-bus output fold config (output layout +
// downmix matrix). The fold config is copied on every publish because a plan
// swap fully replaces the audio-side fold state, so any structural change
// re-carries the current (logic-authoritative) fold config for every bus.
// Logic thread only.
void FillPlan(harken::Engine& engine, std::uint32_t planIndex,
              const harken::DynamicRouteDefinition* routeReplacement,
              bool clearRouteReplacement,
              std::uint32_t clearTargetBusIndex,
              std::uint32_t clearTargetEffectSlot,
              const harken::DynamicRouteDefinition* routeUpserts,
              std::uint32_t routeUpsertCount,
              const std::uint32_t* routeRemovals,
              std::uint32_t routeRemovalCount,
              const std::vector<harken::PackBusSendEntry>*
                  preparedSendLevelsA,
              const std::vector<harken::PackBusSendEntry>*
                  preparedSendLevelsB,
              const std::uint8_t* excludedBuses,
              std::uint32_t excludedBusCount,
              const std::uint8_t* removedSendSlots,
              std::uint32_t removedSendSlotCount,
              const ProspectiveTopologyView* prospective,
              harken::TopologyPlanPool* destinationPool,
              const harken::BusSendTable* sendsOverride) {
    harken::TopologyPlanPool& plans =
        destinationPool != nullptr ? *destinationPool : engine.topologyPlans;
    const std::uint32_t n =
        prospective != nullptr ? prospective->busCount
                               : engine.buses.BusCount();
    plans.PreparePlanBusCapacity(planIndex, n);
    harken::TopologyBuildScratch scratch;
    scratch.feeders.resize(n);
    scratch.emittedFeeders.resize(n);
    scratch.emitted.resize(n);
    const std::uint32_t slots = engine.config.busSendSlotsPerBus;
    const auto excluded = [excludedBuses, excludedBusCount](
                              std::uint32_t index) {
        return excludedBuses != nullptr && index < excludedBusCount &&
               excludedBuses[index] != 0;
    };
    std::uint32_t* order = plans.OrderData(planIndex);
    std::uint32_t liveCount = 0;
    (void)TopoSortBuses(engine, harken::kInvalidBusIndex,
                        harken::kInvalidBusIndex, order,
                        harken::kInvalidBusIndex, harken::kInvalidBusIndex,
                        &liveCount, routeReplacement, clearRouteReplacement,
                        clearTargetBusIndex, clearTargetEffectSlot,
                        routeUpserts, routeUpsertCount, routeRemovals,
                        routeRemovalCount, excludedBuses, excludedBusCount,
                        removedSendSlots, removedSendSlotCount, prospective,
                        &scratch, sendsOverride);
    plans.SetOrderCount(planIndex, liveCount);
    const auto included = [&](std::uint32_t from, const harken::BusSendRecord& edge,
                              std::uint32_t index) {
        return !(removedSendSlots != nullptr && index < removedSendSlotCount &&
                 removedSendSlots[index] != 0) && !excluded(from) && !excluded(edge.target);
    };
    auto& sendCounts = scratch.feeders;
    std::fill(sendCounts.begin(), sendCounts.end(), 0u);
    for (std::uint32_t from = 0; from < n; ++from)
        ForEachTopologySend(engine, prospective, from, [&](const auto& edge, auto index) {
            if (included(from, edge, index)) ++sendCounts[from];
        }, sendsOverride);
    if (!plans.PrepareSendRows(planIndex, std::span(sendCounts.data(), n)))
        throw harken::detail::LogicPreparationFailure{};
    for (std::uint32_t from = 0; from < n; ++from) {
        auto* row = plans.SendTargetsRow(planIndex, from);
        auto* identities = plans.SendSlotsRow(planIndex, from);
        auto* generations = plans.SendGenerationsRow(planIndex, from);
        auto* prepared = plans.PreparedSendLevelsRow(planIndex, from);
        auto* apply = plans.SendLevelApplyRow(planIndex, from);
        auto* ramps = plans.SendLevelRampMsRow(planIndex, from);
        std::uint32_t used = 0;
        ForEachTopologySend(engine, prospective, from, [&](const auto& edge, auto index) {
            if (!included(from, edge, index)) return;
            row[used] = edge.target;
            identities[used] = edge.slot;
            generations[used] = edge.generation;
            prepared[used] = edge.preparedGain;
            apply[used] = (prospective != nullptr || sendsOverride != nullptr) && edge.applyLevel ? 1 : 0;
            ramps[used] = (prospective != nullptr || sendsOverride != nullptr) ? edge.rampMs : 0;
            ++used;
        }, sendsOverride);
    }
    const auto prepareSendLevels =
        [&](const std::vector<harken::PackBusSendEntry>* sends) {
            if (sends == nullptr) {
                return;
            }
            const auto findBus = [&](VnBusId id) {
                if (prospective == nullptr) {
                    return engine.buses.FindIndex(id);
                }
                for (std::uint32_t i = 0; i < n; ++i) {
                    if (prospective->alive[i] != 0 &&
                        prospective->busIds[i] == id) {
                        return i;
                    }
                }
                return harken::kInvalidBusIndex;
            };
            for (const harken::PackBusSendEntry& send : *sends) {
                const std::uint32_t from = findBus(send.fromBusId);
                const std::uint32_t to = findBus(send.toBusId);
                if (from == harken::kInvalidBusIndex ||
                    to == harken::kInvalidBusIndex || from >= n) {
                    continue;
                }
                std::uint32_t* row = plans.SendTargetsRow(planIndex, from);
                float* prepared = plans.PreparedSendLevelsRow(planIndex, from);
                std::uint8_t* apply = plans.SendLevelApplyRow(planIndex, from);
                for (std::uint32_t s = 0; s < sendCounts[from]; ++s) {
                    if (row[s] != to) {
                        continue;
                    }
                    prepared[s] =
                        send.levelDb == 0.0f
                            ? 1.0f
                            : std::pow(10.0f, send.levelDb / 20.0f);
                    apply[s] = 1;
                    break;
                }
            }
        };
    prepareSendLevels(preparedSendLevelsA);
    prepareSendLevels(preparedSendLevelsB);
    std::uint32_t* layouts = plans.OutputLayoutData(planIndex);
    plans.SetMixLayout(planIndex, engine.config.mixChannelLayout);
    const std::uint32_t liveBusCount = engine.buses.BusCount();
    for (std::uint32_t i = 0; i < n; ++i) {
        if (i < liveBusCount) {
            layouts[i] = engine.busOutputLayout[i];
            plans.SetCustomDownmix(planIndex, i, engine.CustomDownmix(i));
        } else {
            layouts[i] = engine.config.mixChannelLayout;
            plans.SetCustomDownmix(planIndex, i, {});
        }
    }
    // Tree parents and slot liveness ride every publish like the fold config:
    // the swap installs the full authoritative set, so a parent change needs
    // no opcode of its own and a destroyed slot's exclusion travels with the
    // same atomic command.
    std::uint32_t* parents = plans.ParentsData(planIndex);
    std::uint8_t* alive = plans.AliveData(planIndex);
    VnBusId* busIds = plans.BusIdsData(planIndex);
    std::uint32_t* generations = plans.GenerationsData(planIndex);
    for (std::uint32_t i = 0; i < n; ++i) {
        parents[i] =
            prospective != nullptr ? prospective->parents[i]
                                   : engine.buses.ParentOf(i);
        const bool isAlive =
            prospective != nullptr ? prospective->alive[i] != 0
                                   : engine.buses.AliveAt(i);
        alive[i] = isAlive && !excluded(i) ? 1 : 0;
        busIds[i] =
            prospective != nullptr ? prospective->busIds[i]
                                   : engine.buses.IdAt(i);
        if (prospective != nullptr &&
            prospective->generations != nullptr) {
            generations[i] = prospective->generations[i];
        } else if (i < engine.buses.BusCount()) {
            generations[i] = engine.buses.GenerationAt(i);
        } else {
            generations[i] = isAlive ? 1u : 0u;
        }
    }
    plans.SetSlotCount(planIndex, n);
    plans.SetSignals(planIndex, engine.acceptedSignalPlan);
    if (&plans == &engine.topologyPlans &&
        !engine.mixer.PrepareVoiceBacking(engine.voices.ConstructedSlotCount())) throw harken::detail::LogicPreparationFailure{};
}

bool PrepareBusSendTopology(harken::Engine& engine, std::uint32_t index,
                            const harken::BusSendTable& sends) {
    try {
        FillPlan(engine, index, nullptr, false, harken::kInvalidBusIndex, UINT32_MAX,
            nullptr, 0, nullptr, 0, nullptr, nullptr, nullptr, 0, nullptr, 0,
            nullptr, nullptr, &sends);
        return true;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        engine.topologyPlans.Recycle(index);
        return false;
    }
}

// Reserves the two resources a structural change needs: one free plan slot and
// one command admission — plus `extraCommands` further admissions for a caller
// whose change publishes companion commands in the same atomic call (a
// reparent's solo-audibility republishes). Drains plan retires first (a
// plan-pool shortage clears after a pump — the documented retry). On shortage
// returns kInvalidTopologyPlanIndex and counts the refusal; the caller then
// returns VN_BACKPRESSURE having mutated nothing. Logic thread only.
std::uint32_t ReserveTopologyChange(harken::Engine& engine,
                                    std::uint32_t extraCommands) {
    engine.topologyPlans.DrainRetire();
    if (extraCommands != 0 && !AdmitCommandBatch(engine, 1 + extraCommands)) {
        engine.commands.NoteBackpressure();
        ++engine.topologyRefusedCount;
        return harken::kInvalidTopologyPlanIndex;
    }
    if (!AdmitSingleCommand(engine)) {
        // Command-admission shortage: clears after the audio thread drains a
        // block (the established command-queue backpressure convention).
        engine.commands.NoteBackpressure();
        ++engine.topologyRefusedCount;
        return harken::kInvalidTopologyPlanIndex;
    }
    const std::uint32_t planIndex = engine.topologyPlans.AcquireSparse(engine.busSendActive + 1);
    if (planIndex == harken::kInvalidTopologyPlanIndex) {
        // Plan-pool shortage: clears after Vn_Update drains plan retires.
        ++engine.topologyRefusedCount;
        return harken::kInvalidTopologyPlanIndex;
    }
    harken::ClearPairedInstallAckIdentity(engine, planIndex);
    return planIndex;
}

// Releases a render slot's voice-send mirror at reuse: decrements the live count
// for each active slot, then clears the row. Called wherever a slot's per-voice
// logic mirrors are reset (each play path).
void ResetVoiceSendMirror(harken::Engine& engine, std::uint32_t slot) {
    if (slot >= engine.voiceSendConfig.size()) {
        return;
    }
    for (const harken::VoiceSendConfig& c : engine.voiceSendConfig[slot]) {
        if (c.active && engine.voiceSendActive > 0) {
            --engine.voiceSendActive;
        }
    }
    engine.voiceSendConfig[slot] = {};
}

void ResetFreeVoiceSendMirror(harken::Engine& engine, std::uint32_t slot) {
    // Only the logic thread claims slots. An old source's release observer
    // cannot prove that the physical slot is still unoccupied after reuse.
    std::uint32_t generation = 0;
    if (slot < engine.voiceSendConfig.size() && !engine.voiceSendConfig[slot].empty() &&
        engine.voices.FreeSlotGeneration(slot, &generation)) {
        ResetVoiceSendMirror(engine, slot);
    }
}

std::uint64_t NextVoiceSendIncarnation(harken::Engine& engine) {
    if (engine.nextVoiceSendIncarnation == UINT64_MAX) throw harken::detail::LogicPreparationFailure{};
    return engine.nextVoiceSendIncarnation++;
}

VnResult PrepareVoiceSendBacking(harken::Engine& engine, VnVoiceHandle render,
    const harken::VoiceSendConfigs& sends, bool resetEdited, std::uint32_t editedSlot,
    harken::VoiceSendSet** out) noexcept {
    *out = nullptr;
    try {
    std::vector<harken::VoiceSendDefinition> definitions;
    definitions.reserve(sends.size());
    for (const auto& send : sends) {
        if (!send.active) continue;
        definitions.push_back({send.slot, send.targetBusIndex, send.targetBusGeneration,
            send.levelDb, send.incarnation});
    }
    const auto status = engine.voices.PrepareVoiceSendSet(render, definitions, resetEdited, editedSlot, out);
    if (status != VN_OK) return status;
    if (!engine.mixer.PreparePreparedChannelBacking(engine.voices.ConstructedSlotCount())) {
        engine.voices.CancelVoiceSendSet(**out);
        *out = nullptr;
        engine.voices.DrainVoiceSendSets();
        return VN_DEVICE_ERROR;
    }
    return VN_OK;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return VN_DEVICE_ERROR; }
}

void CommitVoiceSendMirror(harken::Engine& engine, VnVoiceHandle render,
    const harken::VoiceSendConfigs& sends) noexcept {
    const auto slot = static_cast<std::uint32_t>(render);
    ResetVoiceSendMirror(engine, slot);
    engine.voiceSendConfig[slot] = sends;
    engine.voiceSendActive += sends.size();
    UpdateSendHighWater(engine);
}

void CancelPreparedVoiceSends(harken::Engine& engine, harken::PreparedVoiceSends& prepared) noexcept {
    if (prepared.set != nullptr) engine.voices.CancelVoiceSendSet(*prepared.set);
    prepared = {};
}

VnResult PrepareFutureVoiceSends(harken::Engine& engine, VnVoiceHandle render,
    const harken::VoiceSendConfigs& sends, harken::PreparedVoiceSends& prepared) noexcept {
    if (prepared.render == render && prepared.snapshot == sends) return VN_OK;
    harken::VoiceSendSet* next = nullptr;
    if (!sends.empty()) {
        const auto status = PrepareVoiceSendBacking(engine, render, sends, false, 0, &next);
        if (status != VN_OK) return status;
    }
    CancelPreparedVoiceSends(engine, prepared);
    prepared.set = next;
    prepared.render = render;
    prepared.snapshot = sends;
    return VN_OK;
}

VnResult InstallFutureVoiceSends(harken::Engine& engine, VnVoiceHandle render,
    const harken::VoiceSendConfigs& sends, harken::PreparedVoiceSends& prepared) noexcept {
    if (prepared.render != render || !(prepared.snapshot == sends)) return VN_STALE_HANDLE;
    if (prepared.set != nullptr && !engine.voices.InstallPreparedVoiceSendSet(render, *prepared.set))
        return VN_STALE_HANDLE;
    prepared = {};
    CommitVoiceSendMirror(engine, render, sends);
    return VN_OK;
}

VnResult PrepareInitialVoiceSends(harken::Engine& engine, VnVoiceHandle render,
    const harken::VoiceSendConfigs& sends) {
    if (sends.empty()) {
        CommitVoiceSendMirror(engine, render, sends);
        return VN_OK;
    }
    harken::VoiceSendSet* set = nullptr;
    const auto status = PrepareVoiceSendBacking(engine, render, sends, false, 0, &set);
    if (status != VN_OK) return status;
    if (!engine.voices.InstallPreparedVoiceSendSet(render, *set)) {
        engine.voices.CancelVoiceSendSet(*set);
        return VN_STALE_HANDLE;
    }
    CommitVoiceSendMirror(engine, render, sends);
    return VN_OK;
}

VnResult ApplyVoiceSendLive(harken::Engine& engine, VnVoiceHandle render,
    std::uint32_t sendSlot, std::uint32_t targetBusIndex, float levelDb) noexcept {
    try {
    const auto slot = static_cast<std::uint32_t>(render);
    auto candidate = engine.voiceSendConfig[slot].WithSet({true, targetBusIndex, levelDb,
        engine.buses.GenerationAt(targetBusIndex), sendSlot, NextVoiceSendIncarnation(engine)});
    harken::VoiceSendSet* set = nullptr;
    const auto status = PrepareVoiceSendBacking(engine, render, candidate, true, sendSlot, &set);
    if (status != VN_OK) return status;
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetVoiceSend;
    command.flags = harken::kCommandFlagVoiceSendSet;
    command.payload.setVoiceSend.handle = render;
    command.payload.setVoiceSend.setAddress = reinterpret_cast<std::uint64_t>(set);
    harken::CommandQueue::BatchReservation reservation;
    harken::CommandQueue::PreparedBatchProof proof;
    if (!engine.commands.ReserveBatch(1, &reservation)) {
        engine.voices.CancelVoiceSendSet(*set);
        return VN_BACKPRESSURE;
    }
    if (!engine.commands.ProvePreparedBatch(&reservation, &command, 1, &proof) ||
        !harken::PrepareBusActivityWake(engine, reservation, {&command, 1}, proof)) {
        proof.Release();
        engine.commands.CancelReservedBatch(&reservation);
        engine.voices.CancelVoiceSendSet(*set);
        return VN_DEVICE_ERROR;
    }
    set->phase.store(harken::VoiceSendSet::Phase::Queued, std::memory_order_release);
    const auto published = engine.commands.ConsumePreparedBatch(std::move(proof));
    assert(published.Count() == 1);
    (void)published;
    CommitVoiceSendMirror(engine, render, candidate);
    return VN_OK;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return VN_DEVICE_ERROR; }
}

bool DynamicInfluenceReaches(
    harken::Engine& engine, std::uint32_t fromBus,
    std::uint32_t targetBus,
    const harken::DynamicRouteDefinition* routeReplacement) {
    const std::uint32_t count = engine.buses.BusCount();
    if (fromBus >= count || targetBus >= count) {
        return false;
    }
    std::fill_n(engine.influenceVisited.data(), count,
                static_cast<std::uint8_t>(0));
    std::uint32_t stackSize = 0;
    engine.influenceVisited[fromBus] = 1;
    engine.influenceStack[stackSize++] = fromBus;
    const std::uint32_t sendSlots = engine.config.busSendSlotsPerBus;
    while (stackSize != 0) {
        const std::uint32_t bus = engine.influenceStack[--stackSize];
        if (bus == targetBus) {
            return true;
        }
        const auto visit = [&](std::uint32_t next) {
            if (next < count && engine.influenceVisited[next] == 0) {
                engine.influenceVisited[next] = 1;
                engine.influenceStack[stackSize++] = next;
            }
        };
        if (bus != 0) {
            visit(engine.buses.ParentOf(bus));
        }
        for (const auto& edge : engine.busSends.From(bus)) visit(edge.target);
        bool replacementSeen = false;
        engine.dynamicRoutes.ForEachDefinition(
            [&](const harken::DynamicRouteDefinition& live) {
                const harken::DynamicRouteDefinition* selected = &live;
                if (routeReplacement != nullptr &&
                    live.tableIndex == routeReplacement->tableIndex) {
                    replacementSeen = true;
                    selected = routeReplacement;
                }
                if (selected->sourceKind == VN_DYNAMIC_SOURCE_BUS &&
                    selected->sourceIndex == bus) {
                    visit(selected->targetBusIndex);
                }
            });
        if (routeReplacement != nullptr && !replacementSeen &&
            routeReplacement->sourceKind == VN_DYNAMIC_SOURCE_BUS &&
            routeReplacement->sourceIndex == bus) {
            visit(routeReplacement->targetBusIndex);
        }
    }
    return false;
}

} // namespace harken_api
