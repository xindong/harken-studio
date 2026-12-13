#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"
#include "../playback/PlaybackTypes.h"

namespace harken_api {

bool DynamicInfluenceReaches(
    harken::Engine& engine, std::uint32_t fromBus,
    std::uint32_t targetBus,
    const harken::DynamicRouteDefinition* routeReplacement = nullptr);

bool BusOnSoloPathWith(const harken::Engine& engine, std::uint32_t busIndex,
                       std::uint32_t overrideBus, std::uint8_t overrideValue,
                       std::uint32_t treeChild = harken::kInvalidBusIndex,
                       std::uint32_t treeNewParent = harken::kInvalidBusIndex);

bool BusEffectivelyAudibleWith(const harken::Engine& engine,
                               std::uint32_t busIndex,
                               std::uint32_t soloOverrideBus,
                               std::uint8_t soloOverrideValue,
                               std::uint32_t soloActiveCount);

bool TopoSortBuses(harken::Engine& engine, std::uint32_t extraFrom,
                   std::uint32_t extraTo, std::uint32_t* order,
                   std::uint32_t treeChild = harken::kInvalidBusIndex,
                   std::uint32_t treeNewParent = harken::kInvalidBusIndex,
                   std::uint32_t* outOrderCount = nullptr,
                   const harken::DynamicRouteDefinition* routeReplacement =
                       nullptr,
                   bool clearRouteReplacement = false,
                   std::uint32_t clearTargetBusIndex =
                       harken::kInvalidBusIndex,
                   std::uint32_t clearTargetEffectSlot =
                       0xFFFFFFFFu,
                   const harken::DynamicRouteDefinition* routeUpserts =
                       nullptr,
                   std::uint32_t routeUpsertCount = 0,
                   const std::uint32_t* routeRemovals = nullptr,
                   std::uint32_t routeRemovalCount = 0,
                   const std::uint8_t* excludedBuses = nullptr,
                   std::uint32_t excludedBusCount = 0,
                   const std::uint8_t* removedSendSlots = nullptr,
                   std::uint32_t removedSendSlotCount = 0,
                   const ProspectiveTopologyView* prospective = nullptr,
                   harken::TopologyBuildScratch* buildScratch = nullptr,
                   const harken::BusSendTable* sendsOverride = nullptr);

void FillPlan(harken::Engine& engine, std::uint32_t planIndex,
              const harken::DynamicRouteDefinition* routeReplacement = nullptr,
              bool clearRouteReplacement = false,
              std::uint32_t clearTargetBusIndex =
                  harken::kInvalidBusIndex,
              std::uint32_t clearTargetEffectSlot = 0xFFFFFFFFu,
              const harken::DynamicRouteDefinition* routeUpserts = nullptr,
              std::uint32_t routeUpsertCount = 0,
              const std::uint32_t* routeRemovals = nullptr,
              std::uint32_t routeRemovalCount = 0,
              const std::vector<harken::PackBusSendEntry>*
                  preparedSendLevelsA = nullptr,
              const std::vector<harken::PackBusSendEntry>*
                  preparedSendLevelsB = nullptr,
              const std::uint8_t* excludedBuses = nullptr,
              std::uint32_t excludedBusCount = 0,
              const std::uint8_t* removedSendSlots = nullptr,
              std::uint32_t removedSendSlotCount = 0,
              const ProspectiveTopologyView* prospective = nullptr,
              harken::TopologyPlanPool* destinationPool = nullptr,
              const harken::BusSendTable* sendsOverride = nullptr);

bool PrepareBusSendTopology(harken::Engine& engine, std::uint32_t index,
                            const harken::BusSendTable& sends);

std::uint32_t ReserveTopologyChange(harken::Engine& engine,
                                    std::uint32_t extraCommands = 0);

void ResetVoiceSendMirror(harken::Engine& engine, std::uint32_t slot);

void ResetFreeVoiceSendMirror(harken::Engine& engine, std::uint32_t slot);

std::uint64_t NextVoiceSendIncarnation(harken::Engine& engine);

void CommitVoiceSendMirror(harken::Engine& engine, VnVoiceHandle render,
    const harken::VoiceSendConfigs& sends) noexcept;

void CancelPreparedVoiceSends(harken::Engine& engine, harken::PreparedVoiceSends& prepared) noexcept;

VnResult PrepareFutureVoiceSends(harken::Engine& engine, VnVoiceHandle render,
    const harken::VoiceSendConfigs& sends, harken::PreparedVoiceSends& prepared) noexcept;

VnResult InstallFutureVoiceSends(harken::Engine& engine, VnVoiceHandle render,
    const harken::VoiceSendConfigs& sends, harken::PreparedVoiceSends& prepared) noexcept;

VnResult PrepareInitialVoiceSends(harken::Engine& engine, VnVoiceHandle render,
    const harken::VoiceSendConfigs& sends);

VnResult ApplyVoiceSendLive(harken::Engine& engine, VnVoiceHandle render,
    std::uint32_t sendSlot, std::uint32_t targetBusIndex, float levelDb) noexcept;

bool DynamicInfluenceReaches(
    harken::Engine& engine, std::uint32_t fromBus,
    std::uint32_t targetBus,
    const harken::DynamicRouteDefinition* routeReplacement);

} // namespace harken_api
