#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"

namespace harken_api {

void ClearOrdinaryCurrentProgram(harken::EnginePlayableServiceRow& row) noexcept;

std::uint64_t ControlPreparationLimit(const harken::Engine& engine) noexcept;

std::uint64_t OrdinaryLoopPreparationLimit(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& parent) noexcept;

std::uint64_t StreamPreparationFloor(harken::Engine& engine, std::uint64_t floor) noexcept;

bool ServiceOrdinaryNativePreparation(harken::Engine& engine, harken::EnginePlayableServiceRow& parent,
    std::uint64_t* blockingFrame) noexcept;

bool SameSelectionOwner(const harken::SelectionMemoryKeyV1& a, const harken::SelectionMemoryKeyV1& b) noexcept;

bool YieldFutureSelection(harken::Engine& engine, const harken::SelectionMemoryKeyV1& key,
                          std::uint64_t anchor) noexcept;

bool ResolveOrdinaryMembersEnd(harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    std::uint64_t& end) noexcept;

void PrepareOrdinaryNativeHandoff(harken::Engine&, harken::EnginePlayableServiceRow&, std::size_t depth = 0) noexcept;

void PrepareOrdinaryNativeHandoff(harken::Engine& engine, harken::EnginePlayableServiceRow& row, std::size_t depth) noexcept;

void PrepareOrdinarySoundMembers(harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept;

void PrepareKnownOrdinarySoundHandoff(harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept;

bool ContinueContainerLoopIfNeeded(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept;

bool ConsumeCurrentContainerChildCompletion(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t outcomeOrdinal) noexcept;

} // namespace harken_api
