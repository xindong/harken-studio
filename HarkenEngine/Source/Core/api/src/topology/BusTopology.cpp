#include "BusTopology.h"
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

#include "../control/BindingPublication.h"
#include "../control/DiagnosticsSupport.h"
#include "../control/VoiceControl.h"
#include "../playback/PlaybackTypes.h"
#include "TopologyPublication.h"

namespace harken_api {}
using namespace harken_api;
using harken::detail::BusEffectivelyAudible;

namespace harken_api::BusTopology {

VnResult ApplyBusTopology(const VnBusTopologyDesc* topology) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallApplyBusTopology)
        .BusTopologyDesc(topology);

    enum : std::uint32_t {
        kTopologyRefusalValidation = 1,
        kTopologyRefusalRevision = 2,
        kTopologyRefusalOwnership = 3,
        kTopologyRefusalCapacity = 4,
        kTopologyRefusalCycle = 5,
        kTopologyRefusalBackpressure = 6,
        kTopologyRefusalInternal = 7,
    };
    const auto refuse =
        [&](VnResult result, std::uint32_t category,
            VnBusId busId = {}, VnBusId relatedBusId = {}) {
            engine->lastTopologyRefusalResult = result;
            engine->lastTopologyRefusalCategory = category;
            engine->lastTopologyRefusalOwner =
                topology != nullptr ? topology->ownerId : 0;
            engine->lastTopologyRefusalBusId = busId;
            engine->lastTopologyRefusalRelatedBusId = relatedBusId;
            return result;
        };

    if (topology == nullptr ||
        topology->structSize != sizeof(VnBusTopologyDesc) ||
        topology->flags != 0 || topology->ownerId == 0 ||
        topology->revision == 0) {
        return refuse(VN_INVALID_ARG, kTopologyRefusalValidation);
    }
    if ((topology->busCount != 0 && topology->buses == nullptr) ||
        (topology->sendCount != 0 && topology->sends == nullptr) ||
        topology->busStructSize != sizeof(VnBusTopologyBus) ||
        topology->sendStructSize != sizeof(VnBusTopologySend)) {
        return refuse(VN_INVALID_ARG, kTopologyRefusalValidation);
    }
    if (topology->busCount == UINT32_MAX) return refuse(VN_INVALID_ARG, kTopologyRefusalValidation);

    struct CanonicalBus {
        VnBusId busId{};
        VnBusId parentId{};
    };
    struct CanonicalSend {
        VnBusId fromBusId{};
        VnBusId toBusId{};
        float levelDb = 0.0f;
        std::uint32_t rampMs = 0;
    };
    std::vector<CanonicalBus> desiredBuses;
    std::vector<CanonicalSend> desiredSends;
    desiredBuses.reserve(topology->busCount);
    desiredSends.reserve(topology->sendCount);
    for (std::uint32_t i = 0; i < topology->busCount; ++i) {
        const auto* row = reinterpret_cast<const VnBusTopologyBus*>(
            reinterpret_cast<const std::uint8_t*>(topology->buses) +
            static_cast<std::size_t>(i) * topology->busStructSize);
        if (row->structSize != topology->busStructSize || row->flags != 0 ||
            row->busId == VnObjectId{} || row->busId == VN_BUS_MASTER ||
            row->parentId == VnObjectId{} || row->parentId == row->busId) {
            return refuse(VN_INVALID_ARG, kTopologyRefusalValidation,
                          row->busId, row->parentId);
        }
        desiredBuses.push_back({row->busId, row->parentId});
    }
    for (std::uint32_t i = 0; i < topology->sendCount; ++i) {
        const auto* row = reinterpret_cast<const VnBusTopologySend*>(
            reinterpret_cast<const std::uint8_t*>(topology->sends) +
            static_cast<std::size_t>(i) * topology->sendStructSize);
        if (row->structSize != topology->sendStructSize ||
            row->reserved0 != 0 || row->fromBusId == VnObjectId{} ||
            row->toBusId == VnObjectId{} || row->fromBusId == row->toBusId ||
            !harken::TryVolumeGainFromDb(row->levelDb)) {
            return refuse(VN_INVALID_ARG, kTopologyRefusalValidation,
                          row->fromBusId, row->toBusId);
        }
        desiredSends.push_back(
            {row->fromBusId, row->toBusId,
             row->levelDb == 0.0f ? 0.0f : row->levelDb, row->rampMs});
    }
    std::sort(desiredBuses.begin(), desiredBuses.end(),
              [](const CanonicalBus& a, const CanonicalBus& b) {
                  return a.busId < b.busId;
              });
    std::sort(desiredSends.begin(), desiredSends.end(),
              [](const CanonicalSend& a, const CanonicalSend& b) {
                  return a.fromBusId < b.fromBusId ||
                         (a.fromBusId == b.fromBusId &&
                          a.toBusId < b.toBusId);
              });
    for (std::size_t i = 1; i < desiredBuses.size(); ++i) {
        if (desiredBuses[i - 1].busId == desiredBuses[i].busId) {
            return refuse(VN_INVALID_ARG, kTopologyRefusalValidation,
                          desiredBuses[i].busId);
        }
    }
    for (std::size_t i = 1; i < desiredSends.size(); ++i) {
        if (desiredSends[i - 1].fromBusId ==
                desiredSends[i].fromBusId &&
            desiredSends[i - 1].toBusId == desiredSends[i].toBusId) {
            return refuse(VN_INVALID_ARG, kTopologyRefusalValidation,
                          desiredSends[i].fromBusId,
                          desiredSends[i].toBusId);
        }
    }

    std::uint64_t digestLow = 1469598103934665603ull;
    std::uint64_t digestHigh = 1099511628211ull ^ 0x9e3779b97f4a7c15ull;
    const auto hashByte = [&](std::uint8_t value) {
        digestLow ^= value;
        digestLow *= 1099511628211ull;
        digestHigh ^= static_cast<std::uint64_t>(value) +
                      0x9e3779b97f4a7c15ull +
                      (digestHigh << 6) + (digestHigh >> 2);
        digestHigh *= 0x100000001b3ull;
    };
    const auto hashU64 = [&](std::uint64_t value) {
        for (std::uint32_t shift = 0; shift < 64; shift += 8) {
            hashByte(static_cast<std::uint8_t>(value >> shift));
        }
    };
    const auto hashObjectId = [&](VnObjectId id) {
        for (const auto byte : harken::ObjectIdBytes(id)) hashByte(byte);
    };
    hashU64(desiredBuses.size());
    for (const CanonicalBus& row : desiredBuses) {
        hashObjectId(row.busId);
        hashObjectId(row.parentId);
    }
    hashU64(desiredSends.size());
    for (const CanonicalSend& row : desiredSends) {
        std::uint32_t levelBits = 0;
        std::memcpy(&levelBits, &row.levelDb, sizeof(levelBits));
        hashObjectId(row.fromBusId);
        hashObjectId(row.toBusId);
        hashU64(levelBits);
        hashU64(row.rampMs);
    }

    const auto destinationReserved = [&](std::uint32_t destination) noexcept {
        for (std::size_t i = 0; i < engine->preparedOwnerClaims.size(); ++i) {
            if (engine->preparedOwnerClaims[i].inUse != 0 &&
                engine->preparedPreviewOwnerSlots[i] == destination) return true;
        }
        return false;
    };
    harken::BusTopologyOwnerRecord* ownerRecord = nullptr;
    harken::BusTopologyOwnerRecord* freeOwnerRecord = nullptr;
    for (std::uint32_t i = 0; i < engine->busTopologyOwners.size(); ++i) {
        auto& record = engine->busTopologyOwners[i];
        if (record.live && record.ownerId == topology->ownerId) {
            ownerRecord = &record;
            break;
        }
        if (!record.live && freeOwnerRecord == nullptr && !destinationReserved(i)) {
            freeOwnerRecord = &record;
        }
    }
    const std::uint64_t currentRevision =
        ownerRecord != nullptr ? ownerRecord->currentRevision : 0;
    const auto disposition = harken::ClassifyTopologyOwnerRevisionV1(ownerRecord,
        topology->baseRevision, topology->revision, digestLow, digestHigh);
    if (disposition == harken::TopologyOwnerRevisionDispositionV1::Retry) return VN_OK;
    if (disposition == harken::TopologyOwnerRevisionDispositionV1::Conflict)
        return refuse(VN_REVISION_CONFLICT, kTopologyRefusalRevision);
    if (ownerRecord == nullptr && freeOwnerRecord == nullptr) {
        const auto next = engine->busTopologyOwners.size();
        if (!engine->PrepareBusOwnerCapacity(next + 1))
            return refuse(VN_BACKPRESSURE, kTopologyRefusalCapacity);
        freeOwnerRecord = &engine->busTopologyOwners[next];
    }
    auto* ownerDestination = ownerRecord != nullptr ? ownerRecord : freeOwnerRecord;
    const auto ownerSlot = static_cast<std::uint32_t>(ownerDestination - engine->busTopologyOwners.data());
    if (destinationReserved(ownerSlot)) return refuse(VN_IN_USE, kTopologyRefusalOwnership);
    const auto expectedOwner = *ownerDestination;
    const auto expectedHolder = engine->previewMasterHolders[ownerSlot];
    if (expectedHolder.occupied && (expectedHolder.ownerId != topology->ownerId ||
        expectedHolder.revision != currentRevision)) return refuse(VN_IN_USE, kTopologyRefusalOwnership);
    const bool dropHolder = expectedHolder.occupied && desiredBuses.empty() && desiredSends.empty();
    const bool neutralMaster = dropHolder && harken::PreviewOwnsSoleMasterV1(*engine, topology->ownerId);
    if (neutralMaster && !harken::CanResetNeutralBusPropertiesV1(*engine, 0))
        return refuse(VN_IN_USE, kTopologyRefusalOwnership);

    std::uint64_t additions = 0;
    for (const auto& row : desiredBuses)
        if (engine->buses.FindIndex(row.busId) == harken::kInvalidBusIndex) ++additions;
    if (!engine->PrepareAdditionalBusDefinitions(additions))
        return refuse(VN_BACKPRESSURE, kTopologyRefusalCapacity);
    const std::uint32_t oldCount = engine->buses.BusCount();
    const std::uint32_t capacity = engine->BusCapacity();
    std::vector<VnBusId> busIds(capacity);
    std::vector<std::uint32_t> generations(capacity, 0);
    std::vector<std::uint32_t> parents(capacity, 0);
    std::vector<std::uint8_t> alive(capacity, 0);
    std::vector<std::uint8_t> removedOld(oldCount, 0);
    std::vector<std::uint8_t> newSlot(capacity, 0);
    std::vector<std::uint32_t> migrationTargets(capacity, 0);
    harken::BusSendTable candidateSends;
    std::vector<std::uint32_t> feederCount(capacity, 0);
    std::vector<std::uint32_t> emittedFeeders(capacity, 0);
    std::vector<std::uint8_t> emitted(capacity, 0);

    for (std::uint32_t i = 0; i < oldCount; ++i) {
        generations[i] = engine->buses.GenerationAt(i);
        parents[i] = engine->buses.ParentOf(i);
        if (engine->buses.AliveAt(i)) {
            alive[i] = 1;
            busIds[i] = engine->buses.IdAt(i);
        }
    }
    const auto desiredBusById = [&](VnBusId id) {
        return std::lower_bound(
            desiredBuses.begin(), desiredBuses.end(), id,
            [](const CanonicalBus& row, VnBusId value) {
                return row.busId < value;
            });
    };
    for (std::uint32_t i = 1; i < oldCount; ++i) {
        if (!engine->buses.AliveAt(i) ||
            engine->busTopologyOwnerIds[i] != topology->ownerId) {
            continue;
        }
        const auto found = desiredBusById(engine->buses.IdAt(i));
        if (found == desiredBuses.end() ||
            found->busId != engine->buses.IdAt(i)) {
            removedOld[i] = 1;
            alive[i] = 0;
            busIds[i] = {};
        }
    }

    std::uint32_t candidateCount = oldCount;
    const auto findCandidateBus = [&](VnBusId id) {
        if (id == VN_BUS_MASTER) {
            return 0u;
        }
        for (std::uint32_t i = 1; i < candidateCount; ++i) {
            if (alive[i] != 0 && busIds[i] == id) {
                return i;
            }
        }
        return harken::kInvalidBusIndex;
    };
    for (const CanonicalBus& row : desiredBuses) {
        const std::uint32_t liveIndex = engine->buses.FindIndex(row.busId);
        if (liveIndex != harken::kInvalidBusIndex) {
            if (engine->busOwnerCookies[liveIndex] != 0 ||
                engine->busTopologyOwnerIds[liveIndex] !=
                    topology->ownerId) {
                return refuse(VN_IN_USE, kTopologyRefusalOwnership,
                              row.busId);
            }
            continue;
        }
        std::uint32_t slot = harken::kInvalidBusIndex;
        for (std::uint32_t i = 1; i < capacity; ++i) {
            if (alive[i] != 0) {
                continue;
            }
            const std::uint32_t next =
                i < oldCount ? engine->buses.NextGenerationForSlot(i) : 1u;
            if (next != 0) {
                slot = i;
                generations[i] = next;
                break;
            }
        }
        if (slot == harken::kInvalidBusIndex) {
            return refuse(VN_NO_BUS, kTopologyRefusalCapacity, row.busId);
        }
        alive[slot] = 1;
        busIds[slot] = row.busId;
        newSlot[slot] = 1;
        if (slot >= candidateCount) {
            candidateCount = slot + 1;
        }
    }
    for (const CanonicalBus& row : desiredBuses) {
        const std::uint32_t bus = findCandidateBus(row.busId);
        const std::uint32_t parent = findCandidateBus(row.parentId);
        if (parent == harken::kInvalidBusIndex) {
            return refuse(VN_UNKNOWN_ID, kTopologyRefusalValidation,
                          row.busId, row.parentId);
        }
        if (bus == harken::kInvalidBusIndex || bus == parent) {
            return refuse(VN_INVALID_ARG, kTopologyRefusalValidation,
                          row.busId, row.parentId);
        }
        parents[bus] = parent;
    }
    for (std::uint32_t i = 1; i < oldCount; ++i) {
        if (!engine->buses.AliveAt(i) || removedOld[i] != 0) {
            continue;
        }
        const std::uint32_t parent = engine->buses.ParentOf(i);
        if (parent >= candidateCount || alive[parent] == 0 ||
            (parent < oldCount &&
             generations[parent] != engine->buses.GenerationAt(parent))) {
            if (engine->busTopologyOwnerIds[i] != topology->ownerId) {
                return refuse(VN_IN_USE, kTopologyRefusalOwnership,
                              engine->buses.IdAt(i),
                              engine->buses.IdAt(parent));
            }
        }
    }

    for (const auto& edge : engine->busSends.Records()) {
        const auto from = edge.source, target = edge.target;
        const bool owned = edge.ownerCookie == 0 && edge.topologyOwnerId == topology->ownerId;
        const bool endpointRemoved = from >= candidateCount || target >= candidateCount ||
            alive[from] == 0 || alive[target] == 0 ||
            generations[from] != engine->buses.GenerationAt(from) ||
            generations[target] != engine->buses.GenerationAt(target);
        if (!owned && endpointRemoved)
            return refuse(VN_IN_USE, kTopologyRefusalOwnership,
                engine->buses.IdAt(from), engine->buses.IdAt(target));
        if (!owned) candidateSends.Add(edge);
    }

    const auto desiredSendByIds =
        [&](VnBusId from, VnBusId to) {
            return std::lower_bound(
                desiredSends.begin(), desiredSends.end(),
                std::pair<VnBusId, VnBusId>{from, to},
                [](const CanonicalSend& row,
                   const std::pair<VnBusId, VnBusId>& value) {
                    return row.fromBusId < value.first ||
                           (row.fromBusId == value.first &&
                            row.toBusId < value.second);
                });
        };
    for (int retainedPass = 1; retainedPass >= 0; --retainedPass) {
    for (const CanonicalSend& row : desiredSends) {
        const std::uint32_t from = findCandidateBus(row.fromBusId);
        const std::uint32_t to = findCandidateBus(row.toBusId);
        if (from == harken::kInvalidBusIndex ||
            to == harken::kInvalidBusIndex) {
            return refuse(VN_UNKNOWN_ID, kTopologyRefusalValidation,
                          row.fromBusId, row.toBusId);
        }
        const auto oldFrom = engine->buses.FindIndex(row.fromBusId);
        const auto oldTo = engine->buses.FindIndex(row.toBusId);
        const auto* prior = engine->busSends.Find(oldFrom, oldTo);
        if (prior != nullptr && (prior->ownerCookie != 0 || prior->topologyOwnerId != topology->ownerId))
            return refuse(VN_IN_USE, kTopologyRefusalOwnership, row.fromBusId, row.toBusId);
        const bool retained = prior != nullptr && oldFrom == from && oldTo == to &&
            generations[from] == engine->buses.GenerationAt(from) &&
            generations[to] == engine->buses.GenerationAt(to);
        if (retained != (retainedPass != 0)) continue;
        harken::BusSendRecord edge;
        if (retained) edge = *prior;
        edge.source = from;
        edge.target = to;
        edge.topologyOwnerId = topology->ownerId;
        edge.generation = retained ? prior->generation : engine->NewBusSendGeneration();
        edge.applyLevel = !retained || std::memcmp(&prior->levelDb, &row.levelDb, sizeof(float)) != 0;
        edge.rampMs = retained && edge.applyLevel ? row.rampMs : 0;
        edge.levelDb = row.levelDb;
        edge.preparedGain = row.levelDb == 0 ? 1.0f : std::pow(10.0f, row.levelDb / 20.0f);
        candidateSends.Add(edge);
    }
    }

    for (std::uint32_t i = 0; i < oldCount; ++i) {
        if (!engine->buses.AliveAt(i)) {
            migrationTargets[i] = 0;
            continue;
        }
        const bool identityRetained =
            i < candidateCount && alive[i] != 0 &&
            generations[i] == engine->buses.GenerationAt(i);
        if (identityRetained) {
            migrationTargets[i] = i;
            continue;
        }
        std::uint32_t cursor = engine->buses.ParentOf(i);
        while (cursor != 0 &&
               (cursor >= candidateCount || alive[cursor] == 0 ||
                generations[cursor] !=
                    engine->buses.GenerationAt(cursor))) {
            cursor = engine->buses.ParentOf(cursor);
        }
        migrationTargets[i] = cursor;
    }
    for (std::uint32_t i = oldCount; i < candidateCount; ++i) {
        migrationTargets[i] = i;
    }

    struct BindingDetach {
        harken::BindingId bindingId{};
        std::uint32_t scopeKind = 0;
        VnObjectId objectId{};
    };
    std::vector<BindingDetach> detaches;
    detaches.reserve(engine->bindings.AttachmentCapacity());
    bool foreignDependency = false;
    engine->bindings.ForEachAttachment(
        [&](const harken::BindingTable::Attachment& attachment,
            const harken::BindingTable::Definition& definition) {
            if ((attachment.scopeKind != harken::kTargetScopeBus &&
                 attachment.scopeKind !=
                     VN_TARGET_SCOPE_BUS_EFFECT_PARAM) ||
                attachment.busIndex >= oldCount ||
                removedOld[attachment.busIndex] == 0) {
                return;
            }
            if (definition.ownerCookie != 0) {
                foreignDependency = true;
                return;
            }
            detaches.push_back({attachment.bindingId,
                                attachment.scopeKind,
                                attachment.objectId});
        });
    if (foreignDependency) {
        return refuse(VN_IN_USE, kTopologyRefusalOwnership);
    }
    for (std::uint32_t i = 1; i < oldCount; ++i) {
        if (removedOld[i] == 0) {
            continue;
        }
        if (engine->busEffects.HasOwner(i))
            return refuse(VN_IN_USE, kTopologyRefusalOwnership, engine->buses.IdAt(i));
    }
    std::vector<std::uint32_t> routeRemovals;
    std::vector<harken::DynamicRouteDefinition> expectedRouteRemovals;
    engine->dynamicRoutes.ForEachDefinition(
        [&](const harken::DynamicRouteDefinition& route) {
            const bool touches =
                (route.targetBusIndex < oldCount &&
                 removedOld[route.targetBusIndex] != 0) ||
                (route.sourceKind == VN_DYNAMIC_SOURCE_BUS &&
                 route.sourceIndex < oldCount &&
                 removedOld[route.sourceIndex] != 0);
            if (!touches) {
                return;
            }
            if (route.ownerKind == VN_DYNAMIC_ROUTE_OWNER_PACK ||
                route.ownerCookie != 0) {
                foreignDependency = true;
            } else {
                routeRemovals.push_back(route.tableIndex);
                expectedRouteRemovals.push_back(route);
            }
        });
    if (foreignDependency) {
        return refuse(VN_IN_USE, kTopologyRefusalOwnership);
    }
    for (const harken::PackPendingRevision& revision :
         engine->logicPacks.pending) {
        for (VnBusId id : revision.prospectiveBusIds) {
            const std::uint32_t bus = engine->buses.FindIndex(id);
            if (bus < oldCount && removedOld[bus] != 0) {
                foreignDependency = true;
            }
        }
    }
    if (foreignDependency) {
        return refuse(VN_IN_USE, kTopologyRefusalOwnership);
    }

    std::vector<harken::BindingTable::PreparedAttachmentToken> preparedDetaches(detaches.size());
    for (std::size_t i = 0; i < detaches.size(); ++i) {
        if (engine->bindings.PrepareDetach(detaches[i].bindingId, detaches[i].scopeKind,
            detaches[i].objectId, &preparedDetaches[i]) != VN_OK) {
            return refuse(VN_IN_USE, kTopologyRefusalOwnership);
        }
    }
    harken::TopologyPlanView routingCandidate{};
    routingCandidate.valid = true;
    routingCandidate.slotCount = candidateCount;
    routingCandidate.busIds = busIds.data();
    routingCandidate.generations = generations.data();
    routingCandidate.alive = alive.data();
    routingCandidate.migrationTargets = migrationTargets.data();
    harken::EnginePreparedRoutingMigrationV1 unpublishedRouting;
    if (!harken::PrepareUnpublishedTimelineRoutingV1(*engine, routingCandidate, unpublishedRouting))
        return refuse(VN_IN_USE, kTopologyRefusalOwnership);
    std::vector<harken::BusSlotRef> removedMeterRefs;
    removedMeterRefs.reserve(oldCount);
    for (std::uint32_t i = 1; i < oldCount; ++i)
        if (removedOld[i] != 0) removedMeterRefs.push_back({i, engine->buses.GenerationAt(i)});
    harken::MeterProbeSystem::PreparedBusRemovalV1 preparedMeterRemoval;
    const VnResult meterRemoval = engine->meterProbes.PrepareBusRemovalV1(*engine, removedMeterRefs, preparedMeterRemoval);
    if (meterRemoval != VN_OK) return refuse(meterRemoval,
        meterRemoval == VN_BACKPRESSURE ? kTopologyRefusalBackpressure : kTopologyRefusalOwnership);
    ProspectiveTopologyView prospective{};
    prospective.busCount = candidateCount;
    prospective.busIds = busIds.data();
    prospective.generations = generations.data();
    prospective.parents = parents.data();
    prospective.alive = alive.data();
    prospective.sends = &candidateSends;
    prospective.feederCount = feederCount.data();
    prospective.emittedFeeders = emittedFeeders.data();
    prospective.emitted = emitted.data();
    std::uint32_t orderCount = 0;
    if (!TopoSortBuses(
            *engine, harken::kInvalidBusIndex,
            harken::kInvalidBusIndex, nullptr,
            harken::kInvalidBusIndex, harken::kInvalidBusIndex,
            &orderCount, nullptr, false,
            harken::kInvalidBusIndex, 0xFFFFFFFFu, nullptr, 0,
            routeRemovals.empty() ? nullptr : routeRemovals.data(),
            static_cast<std::uint32_t>(routeRemovals.size()),
            nullptr, 0, nullptr, 0, &prospective)) {
        return refuse(VN_SEND_CYCLE, kTopologyRefusalCycle);
    }

    std::uint32_t newSoloActive = engine->busSoloActiveCount;
    for (std::uint32_t i = 1; i < oldCount; ++i) {
        if (removedOld[i] != 0 && engine->busSoloed[i] != 0 &&
            newSoloActive != 0) {
            --newSoloActive;
        }
    }
    const auto audibleAfter = [&](std::uint32_t bus) {
        if (engine->busMuted[bus] != 0) {
            return false;
        }
        if (newSoloActive == 0) {
            return true;
        }
        for (std::uint32_t cursor = bus;;) {
            if (cursor < oldCount && alive[cursor] != 0 &&
                engine->busSoloed[cursor] != 0) {
                return true;
            }
            const std::uint32_t parent = parents[cursor];
            if (parent == cursor) {
                break;
            }
            cursor = parent;
        }
        for (std::uint32_t solo = 1; solo < candidateCount; ++solo) {
            if (alive[solo] == 0 || solo >= oldCount ||
                engine->busSoloed[solo] == 0) {
                continue;
            }
            for (std::uint32_t cursor = solo; cursor != 0;) {
                cursor = parents[cursor];
                if (cursor == bus) {
                    return true;
                }
            }
        }
        return false;
    };

    for (std::uint32_t i = 0; i < candidateCount; ++i) {
        const bool sameGeneration =
            i < oldCount && alive[i] != 0 && engine->buses.AliveAt(i) &&
            generations[i] == engine->buses.GenerationAt(i);
        if (sameGeneration &&
            audibleAfter(i) != BusEffectivelyAudible(*engine, i) &&
            BusVolumeClaimed(*engine, i)) {
            engine->commands.NoteBackpressure();
            return refuse(VN_BACKPRESSURE, kTopologyRefusalBackpressure,
                          engine->buses.IdAt(i));
        }
    }

    engine->topologyPlans.DrainRetire();
    const std::uint32_t planIndex = engine->topologyPlans.AcquireSparse(engine->busSendActive + 1);
    if (planIndex == harken::kInvalidTopologyPlanIndex) {
        ++engine->topologyRefusedCount;
        return refuse(VN_BACKPRESSURE, kTopologyRefusalBackpressure);
    }
    harken::ClearPairedInstallAckIdentity(*engine, planIndex);
    std::uint32_t dynamicPlanIndex =
        harken::kInvalidDynamicRoutePlanIndex;
    if (!routeRemovals.empty()) {
        engine->dynamicRoutes.DrainAudioMessages();
        dynamicPlanIndex = engine->dynamicRoutes.AcquirePlan();
        if (dynamicPlanIndex ==
            harken::kInvalidDynamicRoutePlanIndex) {
            engine->topologyPlans.Recycle(planIndex);
            return refuse(VN_BACKPRESSURE,
                          kTopologyRefusalBackpressure);
        }
        if (!engine->dynamicRoutes.BuildPlanWithoutBusSet(
                dynamicPlanIndex, removedOld.data(), oldCount)) {
            engine->topologyPlans.Recycle(planIndex);
            return refuse(VN_BACKPRESSURE,
                          kTopologyRefusalBackpressure);
        }
    }
    try {
        FillPlan(
            *engine, planIndex, nullptr, false,
            harken::kInvalidBusIndex, 0xFFFFFFFFu, nullptr, 0,
            routeRemovals.empty() ? nullptr : routeRemovals.data(),
            static_cast<std::uint32_t>(routeRemovals.size()), nullptr,
            nullptr, nullptr, 0, nullptr, 0, &prospective);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        if (dynamicPlanIndex != harken::kInvalidDynamicRoutePlanIndex)
            engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
        engine->topologyPlans.Recycle(planIndex);
        return refuse(VN_DEVICE_ERROR, kTopologyRefusalBackpressure);
    }
    std::uint32_t* migrationPlan =
        engine->topologyPlans.MigrationTargetsData(planIndex);
    float* busVolumePlan =
        engine->topologyPlans.PreparedBusVolumeDbData(planIndex);
    std::uint32_t* busVolumeRampPlan =
        engine->topologyPlans.PreparedBusVolumeRampMsData(planIndex);
    std::uint8_t* busVolumeApplyPlan =
        engine->topologyPlans.BusVolumeApplyData(planIndex);
    std::uint32_t* outputLayouts =
        engine->topologyPlans.OutputLayoutData(planIndex);
    for (std::uint32_t i = 0; i < candidateCount; ++i) {
        migrationPlan[i] = migrationTargets[i];
        if (newSlot[i] != 0) {
            outputLayouts[i] = engine->config.mixChannelLayout;
            engine->topologyPlans.SetCustomDownmix(planIndex, i, {});
        }
        if (alive[i] == 0) {
            continue;
        }
        const bool after = audibleAfter(i);
        const bool before =
            i < oldCount && engine->buses.AliveAt(i) &&
                    generations[i] == engine->buses.GenerationAt(i)
                ? BusEffectivelyAudible(*engine, i)
                : true;
        if (after != before) {
            busVolumeApplyPlan[i] = harken::kApplyBusVolume;
            busVolumePlan[i] =
                after
                    ? engine->busTargets.Reduce(
                          i, harken::kBusTargetBusVolume)
                    : kBusMuteFloorDb;
            busVolumeRampPlan[i] = 0;
        }
    }
    if (neutralMaster) {
        busVolumeApplyPlan[0] = harken::kApplyBusNeutralProperties |
            harken::kApplyBusVolume | harken::kApplyBusOutputVolume;
        busVolumePlan[0] = 0.0f;
        busVolumeRampPlan[0] = 0;
        engine->topologyPlans.PreparedBusOutputVolumeDbData(planIndex)[0] = 0.0f;
        outputLayouts[0] = engine->config.deviceChannelLayout;
        engine->topologyPlans.SetCustomDownmix(planIndex, 0, {});
    }
    harken::CommandQueue::BatchReservation reservation{};
    if (!AdmitSingleCommand(*engine) ||
        !engine->commands.ReserveBatch(1, &reservation)) {
        engine->commands.NoteBackpressure();
        if (dynamicPlanIndex !=
            harken::kInvalidDynamicRoutePlanIndex) {
            engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
        }
        engine->topologyPlans.Recycle(planIndex);
        ++engine->topologyRefusedCount;
        return refuse(VN_BACKPRESSURE,
                      kTopologyRefusalBackpressure);
    }
    if (engine->acceptedBusTopologyRevision ==
        (std::numeric_limits<std::uint64_t>::max)()) {
        engine->commands.CancelReservedBatch(&reservation);
        if (dynamicPlanIndex !=
            harken::kInvalidDynamicRoutePlanIndex) {
            engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
        }
        engine->topologyPlans.Recycle(planIndex);
        return refuse(VN_DEVICE_ERROR, kTopologyRefusalInternal);
    }
    const std::uint64_t acceptedRevision =
        engine->acceptedBusTopologyRevision + 1;
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetBusTopologyPlan;
    command.payload.setBusTopologyPlan.planIndex = planIndex;
    command.payload.setBusTopologyPlan.dynamicRoutePlanIndex =
        dynamicPlanIndex;
    command.payload.setBusTopologyPlan.connectFrom =
        harken::kInvalidBusIndex;
    command.payload.setBusTopologyPlan.connectTo =
        harken::kInvalidBusIndex;
    command.payload.setBusTopologyPlan.acceptedGraphRevision =
        acceptedRevision;
    command.payload.setBusTopologyPlan.batchCommandCount = 1;

    const auto& holderNow = engine->previewMasterHolders[ownerSlot];
    bool snapshotsValid = harken::CanCommitUnpublishedTimelineRoutingV1(*engine, routingCandidate, unpublishedRouting) &&
        engine->meterProbes.CanCommitBusRemovalV1(*engine, preparedMeterRemoval) &&
        !destinationReserved(ownerSlot) && ownerDestination->live == expectedOwner.live &&
        ownerDestination->ownerId == expectedOwner.ownerId &&
        ownerDestination->currentRevision == expectedOwner.currentRevision &&
        ownerDestination->predecessorRevision == expectedOwner.predecessorRevision &&
        ownerDestination->digestLow == expectedOwner.digestLow && ownerDestination->digestHigh == expectedOwner.digestHigh &&
        holderNow.occupied == expectedHolder.occupied && holderNow.ownerId == expectedHolder.ownerId &&
        holderNow.revision == expectedHolder.revision && holderNow.fingerprint == expectedHolder.fingerprint &&
        (!neutralMaster || (harken::PreviewOwnsSoleMasterV1(*engine, topology->ownerId) &&
            harken::CanResetNeutralBusPropertiesV1(*engine, 0)));
    for (std::uint32_t i = 1; i < oldCount; ++i) {
        if (removedOld[i] != 0 && newSlot[i] == 0)
            snapshotsValid &= harken::CanRetireTopologyBusV1(*engine, {i, generations[i]}, acceptedRevision);
    }
    for (const auto& detach : preparedDetaches)
        snapshotsValid &= engine->bindings.CanCommitPreparedAttachment(detach);
    for (const auto& route : expectedRouteRemovals)
        snapshotsValid &= engine->dynamicRoutes.MatchesDefinition(route);
    const bool volumesValid = harken::ValidateTopologyPlanVolumesV1(engine->topologyPlans.View(planIndex));
    if (!snapshotsValid || !volumesValid) {
        engine->commands.CancelReservedBatch(&reservation);
        if (dynamicPlanIndex != harken::kInvalidDynamicRoutePlanIndex)
            engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
        engine->topologyPlans.Recycle(planIndex);
        return refuse(volumesValid ? VN_IN_USE : VN_INVALID_ARG,
            volumesValid ? kTopologyRefusalOwnership : kTopologyRefusalValidation);
    }
    harken::CommandQueue::PreparedBatchProof proof;
    std::size_t retirements = 0;
    for (std::uint32_t i = 1; i < oldCount; ++i)
        retirements += removedOld[i] != 0 && newSlot[i] == 0;
    if (!engine->PrepareBusRetirements(retirements) ||
        !harken::PrepareTopologyActivity(*engine, engine->topologyPlans.View(planIndex),
            reservation, {&command, 1}, proof)) {
        engine->commands.CancelReservedBatch(&reservation);
        if (dynamicPlanIndex != harken::kInvalidDynamicRoutePlanIndex)
            engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
        engine->topologyPlans.Recycle(planIndex);
        return refuse(VN_BACKPRESSURE, kTopologyRefusalBackpressure);
    }
    for (std::uint32_t i = 1; i < oldCount; ++i) {
        if (removedOld[i] != 0 && newSlot[i] == 0)
            harken::CommitRetireTopologyBusV1(*engine, {i, generations[i]}, acceptedRevision);
    }
    harken::CommitUnpublishedTimelineRoutingV1(*engine, unpublishedRouting);
    if (neutralMaster) harken::ResetNeutralBusPropertiesV1(*engine, 0);
    const auto bindingTargetsBefore = harken::BusPublicationUnionCount(*engine);
    for (auto& detach : preparedDetaches)
        engine->bindings.CommitPreparedAttachment(&detach, nullptr);
    engine->propertyPublisher.ShrinkWorstCase(bindingTargetsBefore - harken::BusPublicationUnionCount(*engine));
    engine->meterProbes.CommitBusRemovalV1(*engine, preparedMeterRemoval);
    for (std::uint32_t i = 1; i < oldCount; ++i) {
        if (removedOld[i] == 0) {
            continue;
        }
        if (newSlot[i] == 0) {
            harken::ClearRetiredBusPropertiesV1(*engine, {i, generations[i]});
        } else {
            ResetBusLogicSlot(*engine, i, engine->buses.GenerationAt(i), 0);
            engine->buses.MarkLogicDead(i);
        }
    }
    for (std::uint32_t i = 1; i < candidateCount; ++i) {
        if (alive[i] == 0) {
            continue;
        }
        if (newSlot[i] != 0) {
            ResetBusLogicSlot(*engine, i,
                              engine->buses.GenerationAt(i), generations[i]);
            engine->buses.CommitLogicSlot(
                i, busIds[i], parents[i], generations[i]);
        } else {
            engine->buses.SetLogicParent(i, parents[i]);
        }
        engine->busTopologyOwnerIds[i] =
            desiredBusById(busIds[i]) != desiredBuses.end() &&
                    desiredBusById(busIds[i])->busId == busIds[i]
                ? topology->ownerId
                : engine->busTopologyOwnerIds[i];
    }
    candidateSends.ClearActions();
    engine->busSends.Swap(candidateSends);
    engine->busSendActive = engine->busSends.Count();
    UpdateSendHighWater(*engine);
    harken::CommitMigratedLogicVoiceMirrorsV1(*engine, migrationTargets.data(), generations.data(),
        alive.data(), candidateCount);
    engine->busSoloActiveCount = newSoloActive;
    if (!routeRemovals.empty()) {
        engine->dynamicRoutes.CommitClearBusSet(
            removedOld.data(), oldCount);
    }
    auto& committedHolder = engine->previewMasterHolders[ownerSlot];
    if (dropHolder) committedHolder = {};
    else if (committedHolder.occupied) committedHolder.revision = topology->revision;
    harken::BusTopologyOwnerRecord* committedOwner = ownerDestination;
    committedOwner->live = true;
    committedOwner->ownerId = topology->ownerId;
    committedOwner->predecessorRevision = currentRevision;
    committedOwner->currentRevision = topology->revision;
    committedOwner->digestLow = digestLow;
    committedOwner->digestHigh = digestHigh;
    engine->acceptedBusTopologyRevision = acceptedRevision;
    ++engine->topologyPlanCount;
    harken::ClearPairedInstallAckIdentity(*engine, planIndex);
    harken::ClearCurrentWorldBusAdmissionV1(*engine);
    const auto published = engine->commands.ConsumePreparedBatch(std::move(proof));
    assert(published.Count() == 1);
    (void)published;
    engine->NoteBusSettingCommand(command);
    return VN_OK;

    } catch (const std::bad_alloc& failure) {
        harken::detail::RecordLogicAllocFailure(failure, harken::detail::LogicAllocSite::ApiEntry);
        harken::Engine* engine = harken::detail::g_engine;
        if (engine != nullptr) {
            engine->lastTopologyRefusalResult = VN_DEVICE_ERROR;
            engine->lastTopologyRefusalCategory = 7;
            engine->lastTopologyRefusalOwner =
                topology != nullptr ? topology->ownerId : 0;
        }
        return VN_DEVICE_ERROR;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return VN_DEVICE_ERROR;
    }    });
}

VnResult CreateBus(VnBusId busId, VnBusId parentId) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallCreateBus).ObjectId(busId).ObjectId(parentId);
    // Read-only preflight so the existing create refusals fire independent of
    // queue state and a refused create mutates nothing. These mirror
    // BusTree::CreateBus's checks exactly.
    if (busId == VnObjectId{}) {
        return VN_INVALID_ARG;
    }
    if (engine->buses.FindIndex(busId) != harken::kInvalidBusIndex) {
        return VN_IN_USE;
    }
    if (engine->buses.FindIndex(parentId) == harken::kInvalidBusIndex) {
        return VN_UNKNOWN_ID;
    }
    if (!engine->PrepareAdditionalBusDefinitions(1)) return VN_BACKPRESSURE;
    // A create is a structural change: it publishes a topology plan. Secure the
    // plan slot + command admission BEFORE mutating the tree so a resource
    // shortage refuses with zero side effects.
    const std::uint32_t planIndex = ReserveTopologyChange(*engine);
    if (planIndex == harken::kInvalidTopologyPlanIndex) {
        return VN_BACKPRESSURE;
    }
    PreparedTopologyPublication publication(*engine, planIndex);
    std::uint32_t newBusIndex = 1;
    while (newBusIndex < engine->buses.BusCount() &&
        (engine->buses.AliveAt(newBusIndex) || engine->buses.NextGenerationForSlot(newBusIndex) == 0)) ++newBusIndex;
    const auto generation = engine->buses.NextGenerationForSlot(newBusIndex);
    if (generation == 0) return VN_NO_BUS;
    const auto count = std::max(engine->buses.BusCount(), newBusIndex + 1);
    std::vector<VnBusId> ids(count);
    std::vector<std::uint32_t> parents(count), generations(count);
    std::vector<std::uint8_t> alive(count);
    for (std::uint32_t i = 0; i < engine->buses.BusCount(); ++i) {
        ids[i] = engine->buses.IdAt(i);
        parents[i] = engine->buses.ParentOf(i);
        generations[i] = engine->buses.GenerationAt(i);
        alive[i] = engine->buses.AliveAt(i);
    }
    ids[newBusIndex] = busId;
    parents[newBusIndex] = engine->buses.FindIndex(parentId);
    generations[newBusIndex] = generation;
    alive[newBusIndex] = 1;
    ProspectiveTopologyView prospective{};
    prospective.busCount = count;
    prospective.busIds = ids.data();
    prospective.parents = parents.data();
    prospective.generations = generations.data();
    prospective.alive = alive.data();
    prospective.sends = &engine->busSends;
    harken::FillLiveOrPreparedPlan(*engine, engine->topologyPlans, planIndex, &prospective);
    engine->topologyPlans.OutputLayoutData(planIndex)[newBusIndex] = engine->config.mixChannelLayout;
    engine->topologyPlans.SetCustomDownmix(planIndex, newBusIndex, {});
    if (!publication.Prepare()) return VN_BACKPRESSURE;
    engine->buses.CommitLogicSlot(newBusIndex, busId, parents[newBusIndex], generation);
    ResetBusLogicSlot(*engine, newBusIndex, 0, generation);

#if HARKEN_ENGINE_DEV
    {
        harken::MonitorBusFacts facts{};
        facts.mute01 = engine->busMuted[newBusIndex];
        facts.solo01 = engine->busSoloed[newBusIndex];
        facts.routeBusId = parentId;
        harken::ObserveMonitorBus(newBusIndex + 1u, engine->buses.GenerationAt(newBusIndex), busId,
                          facts);
    }
#endif
    publication.Publish();
    return VN_OK;
}

VnResult ReparentBus(VnBusId busId, VnBusId newParentId) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallReparentBus)
        .ObjectId(busId)
        .ObjectId(newParentId);
    // Read-only preflight refusals, checked before any resource or mutation.
    const std::uint32_t busIndex = engine->buses.FindIndex(busId);
    if (busIndex == harken::kInvalidBusIndex) {
        return VN_UNKNOWN_ID;
    }
    if (busIndex == 0) {
        return VN_INVALID_ARG; // the master is the fixed root
    }
    if (engine->busOwnerCookies[busIndex] != 0 ||
        engine->busTopologyOwnerIds[busIndex] != 0) {
        return VN_IN_USE;
    }
    try {
    const std::uint32_t parentIndex = engine->buses.FindIndex(newParentId);
    if (parentIndex == harken::kInvalidBusIndex) {
        return VN_UNKNOWN_ID;
    }
    if (parentIndex == busIndex) {
        return VN_INVALID_ARG; // a bus cannot parent itself
    }
    if (parentIndex == engine->buses.ParentOf(busIndex)) {
        // Already the tree parent: benign no-op, nothing republishes.
        return VN_OK;
    }
    // Cycle check over the combined tree+send graph with the prospective
    // parent (zero side effects on refusal): reparenting under the bus's own
    // subtree, or closing a loop through send edges, refuses here.
    if (!TopoSortBuses(*engine, harken::kInvalidBusIndex,
                       harken::kInvalidBusIndex, nullptr, busIndex,
                       parentIndex)) {
        return VN_SEND_CYCLE;
    }
    // Solo audibility rides tree paths, so a reparent can shift the audible
    // set: compute the flip set under the prospective parent (pure
    // preflight) and reserve its gain republishes together with the plan
    // swap, so the whole call admits or refuses atomically.
    std::vector<std::uint32_t> soloFlips;
    if (engine->busSoloActiveCount != 0) {
        const std::uint32_t count = engine->buses.BusCount();
        soloFlips.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            const bool before = BusEffectivelyAudible(*engine, i);
            const bool after =
                engine->busMuted[i] == 0 &&
                BusOnSoloPathWith(*engine, i, harken::kInvalidBusIndex, 0,
                                  busIndex, parentIndex);
            if (before != after) {
                soloFlips.push_back(i);
            }
        }
    }
    if (AnyBusVolumeClaimed(*engine, soloFlips)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const std::uint32_t planIndex = ReserveTopologyChange(
        *engine, static_cast<std::uint32_t>(soloFlips.size()));
    if (planIndex == harken::kInvalidTopologyPlanIndex) {
        return VN_BACKPRESSURE;
    }
    PreparedTopologyPublication publication(*engine, planIndex);
    FillPlan(*engine, planIndex);
    if (!TopoSortBuses(*engine, harken::kInvalidBusIndex, harken::kInvalidBusIndex,
            engine->topologyPlans.OrderData(planIndex), busIndex, parentIndex)) return VN_SEND_CYCLE;
    engine->topologyPlans.ParentsData(planIndex)[busIndex] = parentIndex;
    std::vector<harken::CommandRecord> volumes;
    volumes.reserve(soloFlips.size());
    for (const auto i : soloFlips) {
        harken::CommandRecord command{};
        command.opcode = harken::kOpcodeSetBusVolume;
        command.payload.setBusVolume.busIndex = i;
        const bool audible = engine->busMuted[i] == 0 &&
            BusOnSoloPathWith(*engine, i, harken::kInvalidBusIndex, 0, busIndex, parentIndex);
        command.payload.setBusVolume.volumeDb = audible
            ? engine->busTargets.Reduce(i, harken::kBusTargetBusVolume) : kBusMuteFloorDb;
        command.payload.setBusVolume.busGeneration = engine->buses.GenerationAt(i);
        volumes.push_back(command);
    }
    if (!publication.Prepare(volumes)) return VN_BACKPRESSURE;
    engine->buses.SetLogicParent(busIndex, parentIndex);
    publication.Publish();
    for (const auto& command : volumes) engine->NoteBusSettingCommand(command);
    // Tree edges are control-graph edges for the meter loop scan: rescan at
    // the next Vn_Update, exactly like a send connect/disconnect.
    return VN_OK;
    } catch (const std::bad_alloc& failure) {
        harken::detail::RecordLogicAllocFailure(failure, harken::detail::LogicAllocSite::ApiEntry);
        return VN_BACKPRESSURE;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return VN_DEVICE_ERROR;
    }
}

VnResult DestroyBus(VnBusId busId) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallDestroyBus).ObjectId(busId);
    // Read-only preflight refusals. FindIndex skips tombstones, so an
    // already-destroyed id refuses as unknown.
    const std::uint32_t busIndex = engine->buses.FindIndex(busId);
    if (busIndex == harken::kInvalidBusIndex) {
        return VN_UNKNOWN_ID;
    }
    if (busIndex == 0) {
        return VN_INVALID_ARG; // the master is the fixed root
    }
    if (engine->busOwnerCookies[busIndex] != 0 ||
        engine->busTopologyOwnerIds[busIndex] != 0) {
        return VN_IN_USE;
    }
    try {
    // Cascade set: the bus plus every live descendant, walked through the
    // logic parent shadow (a reparent may have placed a descendant at any
    // dense index, so each live bus checks its own ancestor chain).
    const std::uint32_t count = engine->buses.BusCount();
    std::vector<std::uint8_t> dead(count, 0);
    dead[busIndex] = 1;
    for (std::uint32_t i = 1; i < count; ++i) {
        if (i == busIndex || !engine->buses.AliveAt(i)) {
            continue;
        }
        for (std::uint32_t cursor = i;;) {
            const std::uint32_t parent = engine->buses.ParentOf(cursor);
            if (parent == cursor) {
                break;
            }
            if (parent == busIndex || dead[parent] != 0) {
                dead[i] = 1;
                break;
            }
            cursor = parent;
        }
    }
    for (std::uint32_t i = 1; i < count; ++i) {
        if (dead[i] != 0 &&
            (engine->busOwnerCookies[i] != 0 ||
             engine->busTopologyOwnerIds[i] != 0)) {
            return VN_IN_USE;
        }
    }
    // Where the cascade's routed voices (and staged plays) migrate: the
    // destroyed subtree root's surviving parent — every dead bus's nearest
    // alive ancestor, because the cascade removes whole subtrees.
    const std::uint32_t migrateTarget = engine->buses.ParentOf(busIndex);
    // Solo audibility among the SURVIVORS can shift when soloed buses die
    // (survivor ancestor chains never pass through the cascade, so only the
    // solo flags change). Pure preflight: nothing has mutated yet.
    std::uint32_t newSoloActive = engine->busSoloActiveCount;
    for (std::uint32_t i = 0; i < count; ++i) {
        if (dead[i] != 0 && engine->busSoloed[i] != 0) {
            --newSoloActive;
        }
    }
    std::vector<std::uint32_t> soloFlips;
    std::vector<std::uint8_t> survivorAudible(count, 0);
    if (engine->busSoloActiveCount != 0) {
        const auto soloedAfter = [&](std::uint32_t i) -> bool {
            return dead[i] == 0 && engine->busSoloed[i] != 0;
        };
        const auto onSoloPathAfter = [&](std::uint32_t i) -> bool {
            for (std::uint32_t cursor = i;;) {
                if (soloedAfter(cursor)) {
                    return true;
                }
                const std::uint32_t parent = engine->buses.ParentOf(cursor);
                if (parent == cursor) {
                    break;
                }
                cursor = parent;
            }
            for (std::uint32_t s = 0; s < count; ++s) {
                if (!soloedAfter(s)) {
                    continue;
                }
                for (std::uint32_t up = s;;) {
                    const std::uint32_t parent = engine->buses.ParentOf(up);
                    if (parent == up) {
                        break;
                    }
                    up = parent;
                    if (up == i) {
                        return true;
                    }
                }
            }
            return false;
        };
        soloFlips.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            if (dead[i] != 0 || !engine->buses.AliveAt(i)) {
                continue;
            }
            const bool before = BusEffectivelyAudible(*engine, i);
            const bool after = engine->busMuted[i] == 0 &&
                               (newSoloActive == 0 || onSoloPathAfter(i));
            survivorAudible[i] = static_cast<std::uint8_t>(after);
            if (before != after) {
                soloFlips.push_back(i);
            }
        }
    }
    if (AnyBusVolumeClaimed(*engine, soloFlips)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // Collect binding detach work before reserving/publishing or touching any
    // send adjacency. This keeps VN_BACKPRESSURE a zero-side-effect refusal.
    struct BindingDetach {
        harken::BindingId bindingId{};
        std::uint32_t scopeKind = 0;
        VnObjectId objectId{};
    };
    std::vector<BindingDetach> detaches;
    try {
        harken::detail::CheckedGrow(
            detaches, engine->bindings.AttachmentCapacity(),
            harken::detail::LogicAllocSite::DestroyBusDetaches);
        detaches.reserve(engine->bindings.AttachmentCapacity());
        engine->bindings.ForEachBusAttachment(
            [&](const harken::BindingTable::Attachment& a,
                const harken::BindingTable::Definition&) {
                if (a.busIndex < count && dead[a.busIndex] != 0) {
                    detaches.push_back(
                        {a.bindingId, harken::kTargetScopeBus, a.objectId});
                }
            });
        // Effect-parameter bus attachments use packed locators whose target
        // ids overlap the built-in bus-target vocabulary. Keep this a separate
        // scope-3 sweep so the scope-1-only iterator and its consumers retain
        // their existing semantics.
        engine->bindings.ForEachAttachment(
            [&](const harken::BindingTable::Attachment& a,
                const harken::BindingTable::Definition&) {
                if (a.scopeKind == VN_TARGET_SCOPE_BUS_EFFECT_PARAM &&
                    a.busIndex < count && dead[a.busIndex] != 0) {
                    detaches.push_back({a.bindingId,
                                        VN_TARGET_SCOPE_BUS_EFFECT_PARAM,
                                        a.objectId});
                }
            });
    } catch (const std::bad_alloc& failure) {
        harken::detail::RecordLogicAllocFailure(failure, harken::detail::LogicAllocSite::ApiEntry);
        return VN_BACKPRESSURE;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return VN_DEVICE_ERROR;
    }
    const auto sourceRevision = engine->acceptedBusTopologyRevision;
    if (sourceRevision == UINT64_MAX) return VN_DEVICE_ERROR;
    const auto acceptedRevision = sourceRevision + 1;
    std::vector<VnBusId> busIds(count);
    std::vector<std::uint32_t> generations(count), parents(count), migrations(count);
    std::vector<std::uint8_t> alive(count), wasAlive(count);
    std::vector<std::uint32_t> feederCount(count), emittedFeeders(count);
    std::vector<std::uint8_t> emitted(count);
    std::vector<harken::BusSlotRef> removedRefs;
    removedRefs.reserve(count);
    const auto sourceCookies = engine->busOwnerCookies;
    const auto sourceOwners = engine->busTopologyOwnerIds;
    const auto sourceSends = engine->busSends;
    auto candidateSends = sourceSends;
    candidateSends.EraseIf([&](const auto& edge) {
        return dead[edge.source] != 0 || (edge.target < count && dead[edge.target] != 0);
    });
    for (const auto& edge : candidateSends.Records())
        if (!harken::TryVolumeGainFromDb(edge.levelDb)) return VN_INVALID_ARG;
    const auto sourceMuted = engine->busMuted;
    const auto sourceSoloed = engine->busSoloed;
    const auto sourceSoloActive = engine->busSoloActiveCount;
    for (std::uint32_t i = 0; i < count; ++i) {
        busIds[i] = engine->buses.IdAt(i);
        generations[i] = engine->buses.GenerationAt(i);
        parents[i] = engine->buses.ParentOf(i);
        wasAlive[i] = static_cast<std::uint8_t>(engine->buses.AliveAt(i));
        alive[i] = static_cast<std::uint8_t>(wasAlive[i] != 0 && dead[i] == 0);
        migrations[i] = dead[i] != 0 ? migrateTarget : i;
        if (dead[i] != 0) removedRefs.push_back({i, generations[i]});

    }
    std::vector<harken::BindingTable::PreparedAttachmentToken> preparedDetaches(detaches.size());
    for (std::size_t i = 0; i < detaches.size(); ++i) {
        const auto& detach = detaches[i];
        const auto status = engine->bindings.PrepareDetach(detach.bindingId, detach.scopeKind,
            detach.objectId, &preparedDetaches[i]);
        if (status != VN_OK) return status;
    }
    std::vector<std::uint32_t> routeRemovals;
    std::vector<harken::DynamicRouteDefinition> expectedRoutes;
    engine->dynamicRoutes.ForEachDefinition([&](const auto& route) {
        if ((route.targetBusIndex < count && dead[route.targetBusIndex] != 0) ||
            (route.sourceKind == VN_DYNAMIC_SOURCE_BUS && route.sourceIndex < count && dead[route.sourceIndex] != 0)) {
            routeRemovals.push_back(route.tableIndex);
            expectedRoutes.push_back(route);
        }
    });
    ProspectiveTopologyView prospective{};
    prospective.busCount = count;
    prospective.busIds = busIds.data();
    prospective.generations = generations.data();
    prospective.parents = parents.data();
    prospective.alive = alive.data();
    prospective.sends = &candidateSends;
    prospective.feederCount = feederCount.data();
    prospective.emittedFeeders = emittedFeeders.data();
    prospective.emitted = emitted.data();
    std::uint32_t orderCount = 0;
    if (!TopoSortBuses(*engine, harken::kInvalidBusIndex, harken::kInvalidBusIndex, nullptr,
        harken::kInvalidBusIndex, harken::kInvalidBusIndex, &orderCount, nullptr, false,
        harken::kInvalidBusIndex, UINT32_MAX, nullptr, 0, routeRemovals.data(),
        static_cast<std::uint32_t>(routeRemovals.size()), nullptr, 0, nullptr, 0, &prospective)) return VN_SEND_CYCLE;
    harken::TopologyPlanView routingCandidate{};
    routingCandidate.valid = true;
    routingCandidate.slotCount = count;
    routingCandidate.busIds = busIds.data();
    routingCandidate.generations = generations.data();
    routingCandidate.alive = alive.data();
    routingCandidate.migrationTargets = migrations.data();
    harken::EnginePreparedRoutingMigrationV1 unpublishedRouting;
    if (!harken::PrepareUnpublishedTimelineRoutingV1(*engine, routingCandidate, unpublishedRouting)) return VN_IN_USE;
    harken::MeterProbeSystem::PreparedBusRemovalV1 meterRemoval;
    const auto meterStatus = engine->meterProbes.PrepareBusRemovalV1(*engine, removedRefs, meterRemoval);
    if (meterStatus != VN_OK) return meterStatus;
    std::vector<harken::CommandRecord> commands(1 + soloFlips.size());
    for (std::size_t i = 0; i < soloFlips.size(); ++i) {
        const auto bus = soloFlips[i];
        auto& command = commands[i + 1];
        command.opcode = harken::kOpcodeSetBusVolume;
        command.payload.setBusVolume.busIndex = bus;
        command.payload.setBusVolume.busGeneration = generations[bus];
        command.payload.setBusVolume.volumeDb = survivorAudible[bus] != 0
            ? engine->busTargets.Reduce(bus, harken::kBusTargetBusVolume) : kBusMuteFloorDb;
        command.payload.setBusVolume.rampMs = 0;
        if (!harken::TryVolumeGainFromDb(command.payload.setBusVolume.volumeDb)) return VN_INVALID_ARG;
    }
    const auto commandCount = static_cast<std::uint32_t>(commands.size());
    if (!AdmitCommandBatch(*engine, commandCount)) {
        engine->commands.NoteBackpressure();
        ++engine->topologyRefusedCount;
        return VN_BACKPRESSURE;
    }
    engine->topologyPlans.DrainRetire();
    const auto planIndex = engine->topologyPlans.AcquireSparse(engine->busSendActive + 1);
    if (planIndex == harken::kInvalidTopologyPlanIndex) return VN_BACKPRESSURE;
    harken::ClearPairedInstallAckIdentity(*engine, planIndex);
    const bool clearDynamicRoutes = !routeRemovals.empty();
    auto dynamicPlanIndex = harken::kInvalidDynamicRoutePlanIndex;
    if (clearDynamicRoutes) {
        engine->dynamicRoutes.DrainAudioMessages();
        dynamicPlanIndex = engine->dynamicRoutes.AcquirePlan();
        if (dynamicPlanIndex == harken::kInvalidDynamicRoutePlanIndex) {
            engine->topologyPlans.Recycle(planIndex);
            return VN_BACKPRESSURE;
        }
        if (!engine->dynamicRoutes.BuildPlanWithoutBusSet(dynamicPlanIndex, dead.data(), count)) {
            engine->topologyPlans.Recycle(planIndex);
            return VN_BACKPRESSURE;
        }
    }
    const auto abandonPlans = [&]() noexcept {
        if (dynamicPlanIndex != harken::kInvalidDynamicRoutePlanIndex)
            engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
        engine->topologyPlans.Recycle(planIndex);
    };
    try {
        FillPlan(*engine, planIndex, nullptr, false, harken::kInvalidBusIndex, UINT32_MAX,
            nullptr, 0, routeRemovals.data(), static_cast<std::uint32_t>(routeRemovals.size()),
            nullptr, nullptr, nullptr, 0, nullptr, 0, &prospective);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        abandonPlans();
        throw;
    }
    std::copy(migrations.begin(), migrations.end(), engine->topologyPlans.MigrationTargetsData(planIndex));
    auto& topologyCommand = commands[0];
    topologyCommand.opcode = harken::kOpcodeSetBusTopologyPlan;
    topologyCommand.payload.setBusTopologyPlan.planIndex = planIndex;
    topologyCommand.payload.setBusTopologyPlan.dynamicRoutePlanIndex = dynamicPlanIndex;
    topologyCommand.payload.setBusTopologyPlan.connectFrom = harken::kInvalidBusIndex;
    topologyCommand.payload.setBusTopologyPlan.connectTo = harken::kInvalidBusIndex;
    topologyCommand.payload.setBusTopologyPlan.acceptedGraphRevision = acceptedRevision;
    topologyCommand.payload.setBusTopologyPlan.batchCommandCount = 1;
    harken::CommandQueue::BatchReservation reservation{};
    if (!engine->commands.ReserveBatch(commandCount, &reservation)) {
        engine->commands.NoteBackpressure();
        abandonPlans();
        return VN_BACKPRESSURE;
    }
    bool valid = engine->acceptedBusTopologyRevision == sourceRevision && engine->buses.BusCount() == count &&
        engine->busOwnerCookies == sourceCookies && engine->busTopologyOwnerIds == sourceOwners &&
        engine->busSends == sourceSends && engine->busMuted == sourceMuted &&
        engine->busSoloed == sourceSoloed && engine->busSoloActiveCount == sourceSoloActive &&
        !AnyBusVolumeClaimed(*engine, soloFlips) &&
        engine->meterProbes.CanCommitBusRemovalV1(*engine, meterRemoval) &&
        harken::CanCommitUnpublishedTimelineRoutingV1(*engine, routingCandidate, unpublishedRouting) &&
        harken::ValidateTopologyPlanVolumesV1(engine->topologyPlans.View(planIndex));
    for (std::uint32_t i = 0; i < count; ++i)
        valid &= engine->buses.IdAt(i) == busIds[i] && engine->buses.GenerationAt(i) == generations[i] &&
            engine->buses.ParentOf(i) == parents[i] && engine->buses.AliveAt(i) == (wasAlive[i] != 0);
    for (const auto ref : removedRefs) valid &= harken::CanRetireTopologyBusV1(*engine, ref, acceptedRevision);
    for (const auto& detach : preparedDetaches) valid &= engine->bindings.CanCommitPreparedAttachment(detach);
    for (const auto& route : expectedRoutes) valid &= engine->dynamicRoutes.MatchesDefinition(route);
    for (std::size_t i = 0; i < soloFlips.size(); ++i) {
        const auto bus = soloFlips[i];
        const float volume = survivorAudible[bus] != 0
            ? engine->busTargets.Reduce(bus, harken::kBusTargetBusVolume) : kBusMuteFloorDb;
        valid &= harken::TryVolumeGainFromDb(volume) && volume == commands[i + 1].payload.setBusVolume.volumeDb;
    }
    if (!valid) {
        engine->commands.CancelReservedBatch(&reservation);
        abandonPlans();
        return VN_IN_USE;
    }
    harken::CommandQueue::PreparedBatchProof proof;
    if (!engine->PrepareBusRetirements(removedRefs.size()) ||
        !harken::PrepareTopologyActivity(*engine, engine->topologyPlans.View(planIndex), reservation, commands, proof)) {
        engine->commands.CancelReservedBatch(&reservation);
        abandonPlans();
        return VN_BACKPRESSURE;
    }
    for (const auto ref : removedRefs) harken::CommitRetireTopologyBusV1(*engine, ref, acceptedRevision);
    harken::CommitUnpublishedTimelineRoutingV1(*engine, unpublishedRouting);
    const auto bindingTargetsBefore = harken::BusPublicationUnionCount(*engine);
    for (auto& detach : preparedDetaches) engine->bindings.CommitPreparedAttachment(&detach, nullptr);
    engine->propertyPublisher.ShrinkWorstCase(bindingTargetsBefore - harken::BusPublicationUnionCount(*engine));
    engine->busSends.Swap(candidateSends);
    engine->busSendActive = engine->busSends.Count();
    // Voice-send mirrors (live staging, pending starts, parked replay state,
    // play facts, and published Timeline identities) drop dead targets / migrate
    // dead dry buses so a later park return or deferred start never resurrects a
    // dead index, and Drain does not wait on a stale identity after audio ack.
    harken::CommitMigratedLogicVoiceMirrorsV1(*engine, migrations.data(), generations.data(),
        alive.data(), count);
    engine->meterProbes.CommitBusRemovalV1(*engine, meterRemoval);
    for (const auto ref : removedRefs) harken::ClearRetiredBusPropertiesV1(*engine, ref);
    if (clearDynamicRoutes) engine->dynamicRoutes.CommitClearBusSet(dead.data(), count);
    engine->busSoloActiveCount = newSoloActive;
    engine->acceptedBusTopologyRevision = acceptedRevision;
    ++engine->topologyPlanCount;
    const auto published = engine->commands.ConsumePreparedBatch(std::move(proof));
    assert(published.Count() == commands.size());
    (void)published;
    for (const auto& command : commands) engine->NoteBusSettingCommand(command);
    // The control graph shrank: frozen meter loops through the cascade may
    // have opened, so the next Vn_Update rescans.
    return VN_OK;
    } catch (const std::bad_alloc& failure) {
        harken::detail::RecordLogicAllocFailure(failure, harken::detail::LogicAllocSite::ApiEntry);
        return VN_BACKPRESSURE;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return VN_DEVICE_ERROR;
    }
}

/* Bus->bus send edges. A connect/disconnect is a structural change (it can
 * reorder evaluation), so each compiles to exactly one plan-swap command;
 * changing a send level is ordinary audio-thread state and republishes nothing.
 */

VnResult ConnectBusSend(VnBusId fromBus, VnBusId toBus, float levelDb) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallConnectBusSend)
        .ObjectId(fromBus)
        .ObjectId(toBus)
        .F32(levelDb);
    if (!harken::TryVolumeGainFromDb(levelDb)) {
        return VN_INVALID_ARG;
    }
    const std::uint32_t from = engine->buses.FindIndex(fromBus);
    const std::uint32_t to = engine->buses.FindIndex(toBus);
    if (from == harken::kInvalidBusIndex || to == harken::kInvalidBusIndex) {
        return VN_UNKNOWN_ID;
    }
    if (from == to) {
        return VN_INVALID_ARG; // a bus cannot send to itself
    }
    if (engine->busSends.Find(from, to) != nullptr) return VN_IN_USE;
    if (!TopoSortBuses(*engine, from, to, nullptr)) return VN_SEND_CYCLE;
    auto candidate = engine->busSends;
    harken::BusSendRecord edge;
    edge.source = from;
    edge.target = to;
    edge.levelDb = levelDb;
    edge.generation = engine->NewBusSendGeneration();
    edge.preparedGain = std::pow(10.0f, levelDb / 20.0f);
    edge.applyLevel = true;
    candidate.Add(edge);
    const auto planIndex = ReserveTopologyChange(*engine);
    if (planIndex == harken::kInvalidTopologyPlanIndex) return VN_BACKPRESSURE;
    if (!PrepareBusSendTopology(*engine, planIndex, candidate)) return VN_BACKPRESSURE;
    PreparedTopologyPublication publication(*engine, planIndex);
    if (!publication.Prepare()) return VN_BACKPRESSURE;
    candidate.ClearActions();
    engine->busSends.Swap(candidate);
    engine->busSendActive = engine->busSends.Count();
    UpdateSendHighWater(*engine);
    publication.Publish();
    // A send connect is the one LATER topology change that can close a
    // meter control loop (section 11.5): it is deliberately NOT refused
    // here — the next Vn_Update detects it and freezes the offending
    // bindings at neutral, benign degradation, never divergence.
    return VN_OK;
}

VnResult DisconnectBusSend(VnBusId fromBus, VnBusId toBus) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallDisconnectBusSend)
        .ObjectId(fromBus)
        .ObjectId(toBus);
    const std::uint32_t from = engine->buses.FindIndex(fromBus);
    const std::uint32_t to = engine->buses.FindIndex(toBus);
    if (from == harken::kInvalidBusIndex || to == harken::kInvalidBusIndex) {
        return VN_UNKNOWN_ID;
    }
    const auto* edge = engine->busSends.Find(from, to);
    if (edge == nullptr) return VN_OK;
    if (edge->ownerCookie != 0 || edge->topologyOwnerId != 0) return VN_IN_USE;
    auto candidate = engine->busSends;
    candidate.EraseIf([&](const auto& row) { return row.source == from && row.target == to; });
    const auto planIndex = ReserveTopologyChange(*engine);
    if (planIndex == harken::kInvalidTopologyPlanIndex) return VN_BACKPRESSURE;
    if (!PrepareBusSendTopology(*engine, planIndex, candidate)) return VN_BACKPRESSURE;
    PreparedTopologyPublication publication(*engine, planIndex);
    if (!publication.Prepare()) return VN_BACKPRESSURE;
    engine->busSends.Swap(candidate);
    engine->busSendActive = engine->busSends.Count();
    publication.Publish();
    // The control graph shrank: a loop frozen through this edge may have
    // opened, so the next Vn_Update rescans the section-11.5 marks.
    return VN_OK;
}

VnResult SetBusSendLevel(VnBusId fromBus, VnBusId toBus, float levelDb,
                            uint32_t rampMs) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusSendLevel)
        .ObjectId(fromBus)
        .ObjectId(toBus)
        .F32(levelDb)
        .U32(rampMs);
    if (!harken::TryVolumeGainFromDb(levelDb)) {
        return VN_INVALID_ARG;
    }
    const std::uint32_t from = engine->buses.FindIndex(fromBus);
    const std::uint32_t to = engine->buses.FindIndex(toBus);
    if (from == harken::kInvalidBusIndex || to == harken::kInvalidBusIndex) {
        return VN_UNKNOWN_ID;
    }
    // The edge must be an active send of `from`; a level on a non-edge is
    // meaningless.
    auto* edge = engine->busSends.Find(from, to);
    if (edge == nullptr) return VN_UNKNOWN_ID;
    if (edge->ownerCookie != 0 || edge->topologyOwnerId != 0) return VN_IN_USE;
    // A level change is NOT a structural change: it republishes no plan (the
    // plan-publish counter stays static) and travels as its own audio-thread
    // command.
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    harken::CommandRecord cmd{};
    cmd.opcode = harken::kOpcodeSetBusSendLevel;
    cmd.payload.setBusSendLevel.fromBus = from;
    cmd.payload.setBusSendLevel.toBus = to;
    cmd.payload.setBusSendLevel.sendGeneration = edge->generation;
    cmd.payload.setBusSendLevel.levelDb = levelDb;
    cmd.payload.setBusSendLevel.rampMs = rampMs;
    cmd.payload.setBusSendLevel.fromGeneration =
        engine->buses.GenerationAt(from);
    cmd.payload.setBusSendLevel.toGeneration =
        engine->buses.GenerationAt(to);
    if (!engine->PublishBusSettingCommand(cmd)) return VN_BACKPRESSURE;
    edge->levelDb = levelDb;
    return VN_OK;
}

/* Voice->bus sends. Per-voice audio-thread state (never plan state): a voice
 * receives nothing, so a voice send can never form a cycle. The target bus is
 * resolved to a dense index here (logic side). Handle discipline matches the
 * other per-voice setters: a pending start stages the send for its deferred
 * start, a parked voice mutates its captured replay state, a live voice emits
 * the command. */

VnResult SetVoiceSend(VnVoiceHandle handle, uint32_t sendSlot, VnBusId toBus,
                         float levelDb) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoiceSend)
        .U64(handle)
        .U32(sendSlot)
        .ObjectId(toBus)
        .F32(levelDb);
    if (!harken::TryVolumeGainFromDb(levelDb)) {
        return VN_INVALID_ARG;
    }
    const std::uint32_t to = engine->buses.FindIndex(toBus);
    if (to == harken::kInvalidBusIndex) {
        return VN_UNKNOWN_ID;
    }
    const harken::VoiceLedger::Resolved resolved = engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        rec.voiceSends = rec.voiceSends.WithSet({true, to, levelDb,
            engine->buses.GenerationAt(to), sendSlot, NextVoiceSendIncarnation(*engine)});
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        harken::ParkRecord& rec = engine->parkRecords[resolved.ledgerSlot];
        rec.voiceSends = rec.voiceSends.WithSet({true, to, levelDb,
            engine->buses.GenerationAt(to), sendSlot, NextVoiceSendIncarnation(*engine)});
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
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    return ApplyVoiceSendLive(*engine, render, sendSlot, to, levelDb);
}

VnResult ClearVoiceSend(VnVoiceHandle handle, uint32_t sendSlot) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallClearVoiceSend)
        .U64(handle)
        .U32(sendSlot);
    const harken::VoiceLedger::Resolved resolved = engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        auto& sends = engine->pendingStarts[resolved.ledgerSlot].voiceSends;
        sends = sends.WithoutSlot(sendSlot);
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        auto& sends = engine->parkRecords[resolved.ledgerSlot].voiceSends;
        sends = sends.WithoutSlot(sendSlot);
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
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const auto slot = static_cast<std::uint32_t>(render);
    const auto& current = engine->voiceSendConfig[slot];
    const auto* removed = current.Find(sendSlot);
    if (removed == nullptr) return VN_OK;
    const auto incarnation = removed->incarnation;
    auto candidate = current.WithoutSlot(sendSlot);
    harken::CommandRecord cmd{};
    cmd.opcode = harken::kOpcodeClearVoiceSend;
    cmd.payload.clearVoiceSend.handle = render;
    cmd.payload.clearVoiceSend.sendSlot = sendSlot;
    cmd.payload.clearVoiceSend.incarnation = incarnation;
    if (!engine->commands.TryPush(cmd)) return VN_BACKPRESSURE;
    CommitVoiceSendMirror(*engine, render, candidate);
    return VN_OK;
}

VnResult SetVoiceSendLevel(VnVoiceHandle handle, uint32_t sendSlot,
                              float levelDb, uint32_t rampMs) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoiceSendLevel)
        .U64(handle)
        .U32(sendSlot)
        .F32(levelDb)
        .U32(rampMs);
    if (!harken::TryVolumeGainFromDb(levelDb)) {
        return VN_INVALID_ARG;
    }
    const harken::VoiceLedger::Resolved resolved = engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        const auto* existing = rec.voiceSends.Find(sendSlot);
        if (existing == nullptr) {
            return VN_INVALID_ARG; // no staged send to level
        }
        auto replacement = *existing;
        replacement.levelDb = levelDb;
        rec.voiceSends = rec.voiceSends.WithSet(replacement);
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        harken::ParkRecord& rec = engine->parkRecords[resolved.ledgerSlot];
        const auto* existing = rec.voiceSends.Find(sendSlot);
        if (existing == nullptr) {
            return VN_INVALID_ARG; // no captured send to level
        }
        auto replacement = *existing;
        replacement.levelDb = levelDb;
        rec.voiceSends = rec.voiceSends.WithSet(replacement);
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
    const std::uint32_t slot = static_cast<std::uint32_t>(render);
    const auto* existing = slot < engine->voiceSendConfig.size()
        ? engine->voiceSendConfig[slot].Find(sendSlot) : nullptr;
    if (existing == nullptr) {
        return VN_INVALID_ARG; // no active send in this slot
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    auto replacement = *existing;
    replacement.levelDb = levelDb;
    auto candidate = engine->voiceSendConfig[slot].WithSet(replacement);
    harken::CommandRecord cmd{};
    cmd.opcode = harken::kOpcodeSetVoiceSendLevel;
    cmd.payload.setVoiceSendLevel.handle = render;
    cmd.payload.setVoiceSendLevel.sendSlot = sendSlot;
    cmd.payload.setVoiceSendLevel.levelDb = levelDb;
    cmd.payload.setVoiceSendLevel.rampMs = rampMs;
    cmd.payload.setVoiceSendLevel.incarnation = replacement.incarnation;
    if (!engine->commands.TryPush(cmd)) return VN_BACKPRESSURE;
    engine->voiceSendConfig[slot] = std::move(candidate);
    return VN_OK;
}

/* The three downmix APIs are structural bus changes: they update the logic-side
 * authoritative fold config and publish a topology plan, which FillPlan
 * populates with the full per-bus fold config, so the block-boundary plan swap
 * carries the change to the audio thread through the existing
 * kOpcodeSetBusTopologyPlan command — no new opcode (the amendment's
 * narrow-waist boundary). They are ordinary stateful calls: TraceStateful marks
 * the Vn_TraceStart gate and journals the call so a trace that uses them
 * replays faithfully (VnDownmixMatrixDesc is a fixed no-pointer desc, copied at
 * its declared vintage by the generic desc scribe). */

VnResult SetBusOutputLayout(VnBusId busId, uint32_t layout) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusOutputLayout)
        .ObjectId(busId)
        .U32(layout);
    // Read-only preflight (mirrors Vn_CreateBus): the refusals fire independent
    // of queue state and a refused call mutates nothing. The DEFAULT sentinel
    // is not a concrete output layout; a layout the build does not know is
    // unsupported; a layout wider than the mix cannot be an output fold target.
    if (layout == VN_CHANNEL_LAYOUT_DEFAULT) {
        return VN_INVALID_ARG;
    }
    if (!harken::IsConcreteLayout(layout)) {
        return VN_UNSUPPORTED_LAYOUT;
    }
    if (harken::LayoutChannelCount(layout) > engine->config.mixChannelCount) {
        return VN_INVALID_ARG;
    }
    std::uint32_t busIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    const std::uint32_t planIndex = ReserveTopologyChange(*engine);
    if (planIndex == harken::kInvalidTopologyPlanIndex) {
        return VN_BACKPRESSURE;
    }
    PreparedTopologyPublication publication(*engine, planIndex);
    FillPlan(*engine, planIndex);
    engine->topologyPlans.OutputLayoutData(planIndex)[busIndex] = layout;
    engine->topologyPlans.SetCustomDownmix(planIndex, busIndex, {});
    if (!publication.Prepare()) return VN_BACKPRESSURE;
    // Adopt the new output layout and (re)seed its default matrix for the
    // resolved mix -> layout fold; a later Vn_SetBusDownmixMatrix overrides it,
    // and Vn_ResetBusDownmixMatrix returns to this default.
    engine->busOutputLayout[busIndex] = layout;
    engine->busCustomDownmix.erase(busIndex);
    publication.Publish();
    return VN_OK;
}

VnResult SetBusDownmixMatrix(VnBusId busId, const VnDownmixMatrixDesc* desc) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusDownmixMatrix)
        .ObjectId(busId)
        .DownmixMatrixDesc(desc);
    // Descriptor shape checks precede the bus resolve (the voice/bus
    // effect-setter order). A layout the build cannot honor is unsupported; a
    // non-narrowing pair is an invalid argument.
    if (desc == nullptr || desc->structSize != sizeof(VnDownmixMatrixDesc)) {
        return VN_INVALID_ARG;
    }
    if (!harken::IsConcreteLayout(desc->srcLayout) ||
        !harken::IsConcreteLayout(desc->dstLayout)) {
        return VN_UNSUPPORTED_LAYOUT;
    }
    if (harken::LayoutChannelCount(desc->dstLayout) >
        harken::LayoutChannelCount(desc->srcLayout)) {
        return VN_INVALID_ARG; // a matrix folds only narrower-or-equal
    }
    std::uint32_t busIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    // The desc must describe THIS bus's actual fold: src is the mix layout, dst
    // is the bus's current output layout (the device layout for the master).
    // A matrix whose layouts do not match the fold the audio thread performs
    // would read a different coefficient sub-block than validated — refused as
    // an invalid argument. (Vn_SetBusOutputLayout reseeds the bus's matrix to
    // the new fold's default, so a matrix is always set against the current
    // output layout — see that call.)
    if (desc->srcLayout != engine->config.mixChannelLayout ||
        desc->dstLayout != engine->busOutputLayout[busIndex]) {
        return VN_INVALID_ARG;
    }
    // Non-finite guard over exactly the sub-block the render reads: dst rows
    // are the bus's output-layout channels, src cols the mix-layout channels
    // (equal to the desc's layouts by the match above).
    const std::uint32_t dstCount =
        harken::LayoutChannelCount(engine->busOutputLayout[busIndex]);
    const std::uint32_t srcCount =
        harken::LayoutChannelCount(engine->config.mixChannelLayout);
    for (std::uint32_t r = 0; r < dstCount; ++r) {
        for (std::uint32_t c = 0; c < srcCount; ++c) {
            if (!std::isfinite(desc->coeffs[r * 8 + c])) {
                return VN_INVALID_ARG;
            }
        }
    }
    const std::uint32_t planIndex = ReserveTopologyChange(*engine);
    if (planIndex == harken::kInvalidTopologyPlanIndex) {
        return VN_BACKPRESSURE;
    }
    PreparedTopologyPublication publication(*engine, planIndex);
    FillPlan(*engine, planIndex);
    auto custom = std::make_shared<harken::BusDownmixMatrix>();
    std::copy_n(desc->coeffs, 64, custom->data());
    engine->topologyPlans.SetCustomDownmix(planIndex, busIndex, custom);
    if (!publication.Prepare()) return VN_BACKPRESSURE;
    // Store the full 8x8 table as given (no normalization); the fold reads only
    // the sub-block the bus's (mix -> output) layouts define, which the match
    // above pinned to the desc's own layouts.
    engine->busCustomDownmix.insert_or_assign(busIndex, std::move(custom));
    publication.Publish();
    return VN_OK;
}

VnResult ResetBusDownmixMatrix(VnBusId busId) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallResetBusDownmixMatrix).ObjectId(busId);
    std::uint32_t busIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    const std::uint32_t planIndex = ReserveTopologyChange(*engine);
    if (planIndex == harken::kInvalidTopologyPlanIndex) {
        return VN_BACKPRESSURE;
    }
    PreparedTopologyPublication publication(*engine, planIndex);
    FillPlan(*engine, planIndex);
    engine->topologyPlans.SetCustomDownmix(planIndex, busIndex, {});
    if (!publication.Prepare()) return VN_BACKPRESSURE;
    // Recompute the Appendix A default for the bus's current fold (src = mix,
    // dst = the bus's output layout; for the master that output layout is the
    // device layout).
    engine->busCustomDownmix.erase(busIndex);
    publication.Publish();
    return VN_OK;
}

} // namespace harken_api::BusTopology
