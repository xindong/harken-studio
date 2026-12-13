#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"
#include "../playback/PlaybackTypes.h"

namespace harken_api {

bool BuildOrdinarySuccessorPath(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, const std::uint32_t* ordinals,
    const harken::SelectionPathNodeV1* nodes, std::uint32_t count,
    OrdinarySuccessorPath& out) noexcept;

std::uint32_t ReadPlayableLoopCount(
    const harken::PackPlaybackView& world,
    VnObjectId stableId,
    harken::playableproperties::ContentPropertyKindV1 kind =
        harken::playableproperties::ContentPropertyKindV1::Container) noexcept;

std::uint32_t ReadPlayableLoopCount(
    const harken::PlayableWorldViewV1& world,
    VnObjectId stableId) noexcept;

std::uint32_t ReadPlayableLoopCount(
    const harken::PackPlaybackView& world,
    VnObjectId stableId, harken::playableproperties::ContentPropertyKindV1 kind) noexcept;

const harken::PlayableWorldViewV1* ContainerLoopWorld(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept;

void ClearOrdinaryCurrentProgram(harken::EnginePlayableServiceRow& row) noexcept;

std::uint64_t ControlPreparationLimit(const harken::Engine& engine) noexcept;

std::uint64_t OrdinaryLoopPreparationLimit(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& parent) noexcept;

std::uint64_t StreamPreparationFloor(harken::Engine& engine, std::uint64_t floor) noexcept;

bool ServiceOrdinaryNativePreparation(harken::Engine& engine, harken::EnginePlayableServiceRow& parent,
    std::uint64_t* blockingFrame) noexcept;

bool ResolvePreparedChildEnd(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t& end, std::size_t depth, bool projected = false) noexcept;

bool SameSelectionOwner(const harken::SelectionMemoryKeyV1& a, const harken::SelectionMemoryKeyV1& b) noexcept;

bool YieldFutureSelection(harken::Engine& engine, const harken::SelectionMemoryKeyV1& key,
                          std::uint64_t anchor) noexcept;

bool ResolvePreparedChildEnd(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t& end, std::size_t depth, bool projected) noexcept;

void PrepareKnownOrdinarySoundHandoff(harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept;

bool ContinueContainerLoopIfNeeded(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept;

bool ConsumeCurrentContainerChildCompletion(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t outcomeOrdinal) noexcept;

} // namespace harken_api
