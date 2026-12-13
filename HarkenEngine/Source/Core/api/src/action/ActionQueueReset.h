#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../container/TraversalPlan.h"
#include "../playback/ChildHandoff.h"
#include "../playback/PreparationContracts.h"
#include "ImmediatePlan.h"

namespace harken_api {

bool ReserveImmediateActionSelectionResets(void* opaque,
                                           std::uint32_t count) noexcept;

void ReleaseImmediateActionSelectionResets(void* opaque,
                                           std::uint32_t count) noexcept;

void CommitImmediateActionSelectionResets(
    void* opaque, std::uint32_t count,
    harken::LogicCommitSequence sequence) noexcept;

bool PreparePlaysBeforeNativeMusicReset(const ImmediateActionPlan& plan) noexcept;

bool ReleaseImmediateActionQueueReplacement(
    harken::Engine& engine,
    harken::EngineActionQueueReplacementScratch& scratch) noexcept;

bool PrepareImmediateActionQueueReplacement(
    ImmediateActionPlan& plan, harken::EnginePlayableServiceRow& row,
    harken::EngineActionQueueReplacementScratch& scratch,
    const harken::QueueInstanceTable::PreparedCatalogResetScope* nativeScope = nullptr,
    const harken::PreparedQueueReplacementOrder* nativeOrder = nullptr,
    std::uint32_t executionOrdinal = UINT32_MAX,
    const harken::MonitorControlCause& cause = {}) noexcept;

bool ReserveImmediateActionQueueReplacements(
    void* opaque, std::uint32_t count) noexcept;

void ReleaseImmediateActionQueueReplacements(
    void* opaque, std::uint32_t count) noexcept;

bool AcceptImmediateActionNativeQueueResets(ImmediateActionPlan& plan,
    harken::ActionCommitBundle& bundle, harken::LogicCommitSequence* accepted) noexcept;

void FinishImmediateActionNativeQueueResets(ImmediateActionPlan& plan) noexcept;

void CommitImmediateActionQueueReplacements(
    void* opaque, std::uint32_t count,
    harken::LogicCommitSequence sequence) noexcept;

void ServiceNativeQueueReplacements(harken::Engine& engine, std::uint64_t completed) noexcept;

bool ReserveImmediateActionQueueResets(void* opaque,
                                       std::uint32_t count) noexcept;

void ReleaseImmediateActionQueueResets(void* opaque,
                                       std::uint32_t count) noexcept;

void CommitImmediateActionQueueResets(
    void* opaque, std::uint32_t count,
    harken::LogicCommitSequence sequence) noexcept;

bool ReserveImmediateActionQueueCheckpointResets(
    void* opaque, std::uint32_t count) noexcept;

void ReleaseImmediateActionQueueCheckpointResets(
    void* opaque, std::uint32_t count) noexcept;

void CommitImmediateActionQueueCheckpointResets(
    void* opaque, std::uint32_t count,
    harken::LogicCommitSequence sequence) noexcept;

} // namespace harken_api
