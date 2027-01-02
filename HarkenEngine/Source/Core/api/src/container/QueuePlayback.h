#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../playback/ChildHandoff.h"
#include "../playback/ServicePreparation.h"
#include "../schedule/NativeTransition.h"

namespace harken_api {

bool ExitCanonicalQueueChildResources(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool CancelFrontierQueueInitialDecision(void* opaque) noexcept;

void ClearQueueArrivalReferences(harken::EnginePlayableServiceRow& row) noexcept;

harken::EngineScheduleAggregateChild* FindRetiringQueueChild(
    harken::EnginePlayableServiceRow& parent, harken::PlayableInstanceHandle child, std::uint64_t epoch) noexcept;

harken::EngineScheduleAggregateChild* PendingNativeQueueTarget(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row, std::uint64_t version) noexcept;

harken::EngineSourceExit* PendingNativeQueueExit(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    const harken::EngineScheduleAggregateChild& child) noexcept;

harken::EngineScheduleAggregateChild* PendingQueueSignalChild(harken::EnginePlayableServiceRow& row,
    const harken::FrontierEntryReceiptRef& receipt) noexcept;

harken::EngineScheduleAggregateChild* LastQueueSignalChild(harken::EnginePlayableServiceRow& row) noexcept;

harken::EnginePlayableServiceRow* ResolveQueueSignalReceiptOwner(harken::Engine& engine,
    const harken::FrontierEntryReceiptRef& receipt) noexcept;

bool CaptureQueueSignalEntryPublication(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, const harken::FrontierEntryReceiptRef& receipt,
    QueueSignalEntryPublication* out) noexcept;

void ServiceNativeQueueInitialArms(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, std::uint64_t observed) noexcept;

bool QueueSignalArmMayPublishPending(harken::Engine& engine,
    harken::TimelineArmToken token, std::uint64_t observed) noexcept;

bool IsNativeInitialQueueMember(const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, harken::TimelineArmToken token,
    const harken::TimelineArmObservation& observed) noexcept;

bool ReconcileQueueFrontier(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t completedAudioSequence, bool cancel = false) noexcept;

bool TransferActiveQueueArrival(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept;

void ServiceDecisionRetirements(harken::Engine& engine, std::uint64_t observed) noexcept;

bool OwnsTransferredQueueArrival(
    const harken::EngineDecisionRetirement& record,
    const harken::EnginePlayableServiceRow& row) noexcept;

bool CancelTransferredQueueArrivals(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    bool preflightOnly) noexcept;

bool ReclaimCompletedDecisionGroup(
    harken::Engine& engine, harken::ArmGroupToken& group, std::uint64_t observed) noexcept;

bool TransferCanonicalQueueRetirement(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, harken::DecisionToken decision,
    harken::ArmGroupToken group) noexcept;

bool ReclaimCompletedQueueDecisionGroup(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, harken::ArmGroupToken& group,
    std::uint64_t observed) noexcept;

void ReclaimVariableControlSide(
    harken::Engine& engine, bool& cleanupStarted,
    harken::DecisionToken& decision, harken::ArmGroupToken& group,
    harken::PreparedGroupToken& pages, harken::BankVersionToken& bank,
    bool& committed, std::uint64_t observedAudioSequence,
    harken::VariableControlInstanceToken instance,
    harken::TransitionInstanceToken* transition = nullptr) noexcept;

bool CompleteVariableControlNestedQueueChild(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t outcomeOrdinal, QueueChildObservation origin = QueueChildObservation::Playback,
    harken::PlayableInstanceHandle observedLeaf = 0,
    std::uint64_t observedEpoch = 0, VnVoiceHandle observedRender = 0) noexcept;

bool ActivateScheduledQueueContainers(harken::Engine& engine,
    harken::PlayableInstanceHandle instance) noexcept;

bool ActivateVariableControlNestedQueueSuccessor(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept;

bool VariableControlDiscreteTargetStarted(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    std::uint32_t index, std::uint64_t observedAudioSequence) noexcept;

const harken::EnginePlayableServiceRow* FindVariableControlBranch(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& parent, const harken::EnginePlayableServiceRow& descendant) noexcept;

bool IsContinuousVariableDescendant(const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, harken::PlayableInstanceHandle instance,
    std::uint64_t epoch) noexcept;

// Preparation and retirement must agree on which child owns its voices.
inline bool OwnsRetargetSubtree(const harken::EnginePlayableServiceRow& service) noexcept {
    return service.ordinaryLifecycleOwned || service.queueMode || service.variableControlInstance.Valid();
}

bool DrainReplacedNestedControllers(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept;

} // namespace harken_api
