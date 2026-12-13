#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../playback/ChildHandoff.h"
#include "../playback/ServicePreparation.h"
#include "../playback/VoiceInstallPlan.h"

namespace harken_api {

QueueUnplacedCreditStatus ReserveQueueUnplacedCredit(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    const harken::EngineQueueProgramBank* bank,
    std::uint32_t transactionCount,
    const std::uint64_t* groupFrames,
    std::uint32_t groupCount) noexcept;

bool BindQueueSourcePrograms(harken::EnginePlayableServiceRow& row,
    harken::EngineQueueProgramBank& bank, std::uint32_t firstProgram,
    std::uint32_t firstEvent, std::uint32_t programCount,
    std::uint32_t eventCount) noexcept;

bool PrepareQueueSourcePrograms(harken::EnginePlayableServiceRow& row,
    harken::EngineQueueProgramBank& bank, std::uint32_t firstProgram,
    std::uint32_t firstEvent, std::uint32_t programCount,
    std::uint32_t eventCount) noexcept;

bool FreezeQueueAggregate(harken::EngineQueueProgramBank& bank, harken::ProgramView& mirror,
                          std::uint32_t first, std::uint32_t count) noexcept;

bool BindQueueSuccessorPrograms(harken::EngineQueueFutureFilingLayout& future,
    harken::EngineQueueProgramBank& bank, std::uint32_t first, std::uint32_t count) noexcept;

harken::ProgramView* ResolveQueueSuccessorProgram(
    const harken::EngineQueueFutureFilingLayout& future, std::size_t index) noexcept;

harken::ProgramView* ResolveQueueCurrentProgram(
    const harken::EnginePlayableServiceRow& row, std::size_t index) noexcept;

bool StampQueueProgramBank(harken::EngineQueueProgramBank& bank,
    harken::LogicCommitSequence sequence) noexcept;

bool StampQueueSuccessorPrograms(const harken::EngineQueueFutureFilingLayout& future,
    std::uint32_t targetCount, harken::LogicCommitSequence sequence) noexcept;

bool CanonicalQueueBankHasReaders(const harken::Engine& engine,
    const harken::EngineQueueProgramBank& bank) noexcept;

bool HasOrdinaryRetirementOwner(harken::Engine& engine,
    harken::PlayableInstanceHandle instance, std::uint64_t epoch) noexcept;

void ServiceQueueProgramBanks(harken::Engine& engine) noexcept;

bool AppendQueueLaneProgram(const harken::ProgramView& program,
    std::span<harken::ImmediateLaneEvent> events, std::uint32_t& count) noexcept;

bool CaptureQueueStopRetirementIdentity(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    QueueStopRetirementIdentity& identity) noexcept;

void DetachQueueFollowingChain(harken::EnginePlayableServiceRow& row) noexcept;

bool ServiceRetiringQueueChain(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t observed) noexcept;

bool ReleaseQueueStopNativeOccupancy(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    std::uint64_t observedAudioSequence) noexcept;

bool QueueArrivalGroupParentMatches(
    const harken::EnginePlayableServiceRow& row,
    harken::DecisionToken parent) noexcept;

bool ReleaseQueueStopPhysicalArms(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    std::uint64_t observedAudioSequence) noexcept;

bool TransferQueueStopDecisions(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const QueueStopRetirementIdentity& identity,
    std::uint64_t observedAudioSequence) noexcept;

bool ReleaseQueueStopFactories(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    std::uint64_t observedAudioSequence) noexcept;

bool ReleaseQueueStopOccupancy(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    std::uint64_t observedAudioSequence) noexcept;

bool IsPlayableDescendant(const harken::Engine& engine,
                          harken::PlayableInstanceHandle node,
                          harken::PlayableInstanceHandle ancestor) noexcept;

bool ReserveQueueDecision(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::DecisionToken* outDecision,
    harken::LogicCommitSequence* outTicket,
    harken::TransitionInstanceToken transition = {},
    std::uint16_t sliceCount = 1,
    harken::LogicCommitSequence forcedTicket = 0) noexcept;

} // namespace harken_api
