#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"

namespace harken_api {

bool PublishNaturalPlayableCompletion(
    harken::Engine& engine, harken::PlayableInstanceHandle instance,
    std::uint64_t outcomeOrdinal) noexcept;

bool ConsumeNaturalContainerChild(
    harken::Engine& engine, harken::PlayableInstanceHandle parent,
    harken::PlayableInstanceHandle child) noexcept;

void RetireEmptyQueueBranch(harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    harken::PlayableInstanceHandle child, std::uint64_t outcomeOrdinal) noexcept;

void ObserveVariableControlMemberCompletion(
    harken::Engine& engine,
    std::uint64_t observedAudioSequence) noexcept;

bool RestoreDeferredQueueSourceObservation(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::TimelineArmObservation* observation) noexcept;

void ServiceImmediateLaneReceipts(harken::Engine& engine,
    std::uint64_t observedAudioSequence) noexcept;

} // namespace harken_api
