#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"

namespace harken_api {

void ServicePendingImmediateEntries(
    harken::Engine& engine,
    std::uint64_t* requiredPublicationFrame, std::uint64_t* blockingFrame,
    harken::EnginePlayableServiceRow* preparedSound = nullptr, bool useAdmittedFrame = false) noexcept;

bool InitialVariableCohortMayPublishPending(harken::Engine& engine,
    const harken::FrontierEntryReceiptRef& entry) noexcept;

bool PendingVariableGroupOwnsNestedService(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, const harken::EngineImmediateEntryAttempt& attempt) noexcept;

int CommitNativeQueueFutureDecision(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::EngineQueueFutureFilingLayout& filing, harken::PreparedGroupToken pages) noexcept;

} // namespace harken_api
