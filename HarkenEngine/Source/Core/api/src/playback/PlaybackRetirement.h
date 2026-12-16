#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"

namespace harken_api {

bool TryResolveScheduleAggregateChild(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    harken::EngineScheduleAggregateChild** outChild,
    harken::EnginePlayableServiceRow** outAggregate,
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr) noexcept;

bool BindNaturalClipDeadline(
    harken::Engine& engine, harken::EnginePlayableServiceRow& service,
    harken::OccurrenceToken occurrence, std::uint64_t endFrame,
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr) noexcept;

harken::NaturalClipStartStatus LimitInheritedNaturalClipDuration(
    harken::Engine& engine, const harken::EnginePlayableServiceRow* service,
    harken::PlayableInstanceHandle instance, std::uint64_t onset,
    std::uint64_t* duration,
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr) noexcept;

bool ObserveActiveArrivalsBeforeArmReclaim(harken::Engine& engine) noexcept;

bool ReleaseServiceFutureBindings(harken::Engine& engine, harken::DecisionToken decision,
    std::uint64_t observed, harken::TransitionInstanceToken transition) noexcept;

bool ServiceDecisionRetirement(
    harken::Engine& engine, harken::EngineDecisionRetirement& record,
    std::uint64_t observed) noexcept;

bool TransferDecisionRetirement(
    harken::Engine& engine, harken::DecisionToken decision, bool cancelled,
    harken::ArmGroupToken group = {}, harken::TransitionInstanceToken transition = {},
    harken::EngineQueueProgramBank* programBank = nullptr,
    const harken::DecisionReserveRequest* canonicalRequest = nullptr,
    harken::VoiceReleaseObserver currentRelease = {}) noexcept;

bool ValidateFrontierQueueInitialDecision(void* opaque) noexcept;

bool CommitFrontierQueueInitialDecision(void* opaque, std::uint64_t ticket) noexcept;

harken::EngineScheduleAggregateChild* FindDirectScheduleAggregateChild(
    harken::EnginePlayableServiceRow&, harken::PlayableInstanceHandle, std::uint64_t,
    std::uint32_t = 0) noexcept;

void ReleaseVariableControlOccupancy(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t observedAudioSequence) noexcept;

bool RetireNestedVariableControlDecision(
    harken::Engine& engine, harken::DecisionToken decision) noexcept;

bool CaptureScheduleSourceFailureOwner(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& source,
    harken::EngineScheduleAggregateChild& child) noexcept;

bool ObserveScheduleAggregateChildBeforeRetire(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr) noexcept;

bool RetireNestedVariableControlService(
    harken::Engine& engine, harken::EnginePlayableServiceReference& reference,
    bool allowPreparedBorrowedFrontierCancellation = false,
    const harken::EngineActionPlayScratch* privateVariableControlOwner = nullptr) noexcept;

bool HasRetainedImmediateRetryCleanup(const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept;

bool ObserveRetiredRetrySource(harken::Engine& engine,
    const harken::EngineImmediateRetryCleanup& held,
    const harken::EnginePlayableServiceRow& row) noexcept;

bool ServiceRetainedImmediateRetryCleanup(harken::Engine& engine) noexcept;

bool ClearQueueSuccessorInstallationAfterNativeEnd(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    std::uint64_t observedAudioSequence) noexcept;

harken::PlayableInstanceHandle OrdinaryOutgoingSubtree(
    const harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    harken::PlayableInstanceHandle parent) noexcept;

void ServiceOrdinaryRetiringSources(harken::Engine& engine) noexcept;

bool CancelPreparedLoopMember(harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    harken::EnginePreparedLoopSound& next, bool onlyUnclaimed = false) noexcept;

void CancelUnheardPreparedLoopSound(harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept;

void CancelPreparedLoopSubtree(harken::Engine& engine, harken::EnginePlayableServiceRow& root) noexcept;

bool PreparedLoopOwnsRender(const harken::EnginePlayableServiceRow& row, VnVoiceHandle render) noexcept;

bool RetirePreparedLoopMember(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::EnginePreparedLoopSound& next, const harken::EnginePlayableMemberRecord& member,
    harken::PlayableTerminalKind terminalKind) noexcept;

bool OrdinaryOwnsCompletionBinding(
    const harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    VnVoiceHandle render, const harken::CompletionMutationBinding& binding) noexcept;

bool OrdinaryOwnsRetiringRender(const harken::Engine& engine,
                                const harken::EnginePlayableServiceRow& row,
                                VnVoiceHandle render) noexcept;

bool RetirePlayableInstanceTree(harken::Engine& engine,
                                harken::PlayableInstanceHandle handle,
                                harken::PlayableTerminalKind terminalKind) noexcept;

harken::EnginePlayableServiceRow* FindScheduleAggregateService(
    harken::Engine& engine, harken::PlayableInstanceHandle instance) noexcept;

harken::EngineScheduleAggregateChild* FindDirectScheduleAggregateChild(
    harken::EnginePlayableServiceRow& aggregate,
    harken::PlayableInstanceHandle instance, std::uint64_t epoch,
    std::uint32_t stableLeafOrdinal) noexcept;

bool RecordScheduleAggregateOutcome(
    harken::EngineScheduleAggregateChild& child,
    const harken::PlayableTerminalOutcome& outcome,
    harken::PlayableControlReason reason) noexcept;

bool MatchesPrivateScheduleSuccessorCancellation(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    const harken::EnginePlayableServiceRow& parent,
    const harken::EngineActionPlayScratch* scratch) noexcept;

bool ObserveScheduleAggregateChildBeforeRetire(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    const harken::EngineActionPlayScratch* privateScheduleOwner) noexcept;

bool RetirePlayableRoot(harken::Engine& engine,
                         harken::EnginePlayableServiceRow& row,
                         const harken::EngineActionPlayScratch* privateVariableControlOwner = nullptr) noexcept;

bool TryResolveScheduleAggregateChild(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    harken::EngineScheduleAggregateChild** outChild,
    harken::EnginePlayableServiceRow** outAggregate,
    const harken::EngineActionPlayScratch* privateScheduleOwner) noexcept;

bool PrepareInheritedSourceExits(harken::Engine& engine, const harken::EnginePlayableServiceRow& service,
    VnVoiceHandle voice, harken::VoiceReleaseObserver release,
    const harken::EngineActionPlayScratch* privateScheduleOwner) noexcept;

void ServiceDueMusicSourceExits(harken::Engine& engine, std::uint64_t observed) noexcept;

bool MusicSourceExitRetryPending(harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    std::uint64_t observed) noexcept;

void ServiceSourceExits(harken::Engine& engine, harken::EngineScheduleAggregateChild& child) noexcept;

bool PrepareMusicSourceFade(harken::Engine& engine, const harken::EnginePlayableServiceRow& source,
    const harken::EnginePlayableServiceRow& controller, std::uint64_t start, std::uint64_t end,
    const harken::CurveLUT& curve, bool fade, bool stop,
    std::unique_ptr<harken::EngineSourceExit>& out, std::uint64_t elapsedFrames = 0) noexcept;

bool BindNaturalClipDeadline(
    harken::Engine& engine, harken::EnginePlayableServiceRow& service,
    harken::OccurrenceToken occurrence, std::uint64_t endFrame,
    const harken::EngineActionPlayScratch* privateScheduleOwner) noexcept;

harken::NaturalClipStartStatus LimitInheritedNaturalClipDuration(
    harken::Engine& engine, const harken::EnginePlayableServiceRow* service,
    harken::PlayableInstanceHandle instance, std::uint64_t onset,
    std::uint64_t* duration,
    const harken::EngineActionPlayScratch* privateScheduleOwner) noexcept;

void CatchUpTimelineWindow(
    harken::Engine& engine, std::uint64_t needFrame,
    const harken::EnginePlayableServiceRow* self = nullptr) noexcept;

void ReleaseAdmissionOccupancyAndRetire(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    std::uint64_t observedAudioSequence) noexcept;

void CatchUpTimelineWindow(
    harken::Engine& engine, std::uint64_t needFrame,
    const harken::EnginePlayableServiceRow* self) noexcept;

bool AcceptedVariableControlAlive(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept;

void ReclaimSilentStartOccupancy(harken::Engine& engine) noexcept;

} // namespace harken_api
