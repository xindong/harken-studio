#include "PlaybackPreparation.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../EngineNativeBackingEnvelope.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../PrivateVcPageCohortFaultForTest.h"
#include "../TopologySlotPlan.h"
#include "../action/ActionReservation.h"
#include "../action/EntryOwnership.h"
#include "../container/ContainerSelection.h"
#include "../container/QueuePlayback.h"
#include "../container/RandomSequencePlayback.h"
#include "../container/TraversalPlan.h"
#include "../playback/ChildHandoff.h"
#include "../schedule/LeafPreparation.h"
#include "FrontierOwnership.h"
#include "InitialAttempts.h"
#include "PlaybackCancellation.h"
#include "PreparationContracts.h"
#include "ServicePreparation.h"
#include "VoiceInstallPlan.h"
#include "VoicePublication.h"

#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/media/PackLogicImage.h"
#include "harken/render/BusActivityPlan.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <memory>
#include <new>
#include <tuple>
#include <utility>

namespace harken_api {

bool CommitPreparedServiceOwner(harken::Engine* engine,
                                harken::EnginePlayableServiceRow* row) noexcept {
    return ValidatePreparedServiceCommitRouting(engine, row) &&
        (row == nullptr || engine->playablePartitions.Commit(row->partition, row->identity));
}

bool CancelPreparedServiceOwner(harken::Engine* engine,
                                harken::EnginePlayableServiceRow* row) noexcept {
    return row == nullptr || (engine != nullptr &&
        engine->playablePartitions.RollbackCommit(row->partition, row->identity));
}

bool ValidateFrontierServiceOwner(void* opaque) noexcept {
    const auto* context = static_cast<harken::EngineFrontierServiceOwnerContext*>(opaque);
    return context != nullptr && context->engine != nullptr &&
        context->engine->ResolvePlayableService(context->service) != nullptr;
}

bool CommitFrontierServiceOwner(void* opaque, std::uint64_t) noexcept {
    auto* context = static_cast<harken::EngineFrontierServiceOwnerContext*>(opaque);
    return ValidateFrontierServiceOwner(opaque) && CommitPreparedServiceOwner(context->engine,
        context->engine->ResolvePlayableService(context->service));
}

bool CancelFrontierServiceOwner(void* opaque) noexcept {
    auto* context = static_cast<harken::EngineFrontierServiceOwnerContext*>(opaque);
    return ValidateFrontierServiceOwner(opaque) && CancelPreparedServiceOwner(context->engine,
        context->engine->ResolvePlayableService(context->service));
}

void PublishPlayableServiceOwnership(harken::Engine& engine,
                                     harken::EnginePlayableServiceRow* row) noexcept {
    if (row == nullptr) return;
    if (!engine.playablePartitions.Publish(row->partition, row->identity)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return;
    }
    for (auto& child : engine.playableServices) {
        if (&child == row || !child.actionPrepared || !child.parentService.Valid() || !child.InvocationValid() ||
            child.invocation != row->invocation || child.invocationGeneration != row->invocationGeneration)
            continue;
#if defined(HARKEN_TEST_CORE_INJECTION)
        if (engine.forceDeferredFrontierChildPublishFailureForTest) {
            engine.forceDeferredFrontierChildPublishFailureForTest = false;
            engine.deferredFrontierRejectedChildForTest = child.identity;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            continue;
        }
#endif
        if (!engine.playablePartitions.Publish(child.partition, child.identity)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            continue;
        }
        child.actionPrepared = false;
        const bool awaitsOwnArms = child.ordinaryLifecycleOwned ||
            child.variableControlIndependentFrontier;
        child.phase = child.pendingImmediateEntry
            ? harken::EnginePlayableStartPhase::PendingImmediateEntry
            : awaitsOwnArms ? harken::EnginePlayableStartPhase::AwaitingArmAck
                : child.variableControlInstance.Valid() ? harken::EnginePlayableStartPhase::Filed
                    : harken::EnginePlayableStartPhase::Started;
        child.controlLifecycle = awaitsOwnArms || child.variableControlInstance.Valid()
            ? harken::PlayableControlLifecycle::Preparing : harken::PlayableControlLifecycle::Active;
    }
}

bool ValidatePreparedQueueInstanceOwner(void* opaque) noexcept {
    const auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedQueueInstanceOwnerContext*>(opaque);
    return context != nullptr && context->table != nullptr &&
           context->prepared != nullptr && context->prepared->Valid() &&
           ValidatePreparedServiceOwner(context->engine, context->service) &&
           (context->resources == nullptr || ValidatePreparedActionResourceOwner(context->resources));
}

bool CommitPreparedQueueInstanceOwner(void* opaque,
                                      std::uint64_t ticket) noexcept {
    auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedQueueInstanceOwnerContext*>(opaque);
    if (!ValidatePreparedQueueInstanceOwner(context) ||
        context->output == nullptr) {
        return false;
    }
    if (context->resources != nullptr &&
        !CommitPreparedActionResourceOwner(context->resources, ticket)) return false;
    context->committed = context->table->CommitPreparedAcquire(
        context->prepared, context->output);
    return context->committed && CommitPreparedServiceOwner(context->engine, context->service);
}

bool CancelPreparedQueueInstanceOwner(void* opaque) noexcept {
    auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedQueueInstanceOwnerContext*>(opaque);
    if (context == nullptr || context->table == nullptr ||
        context->prepared == nullptr) {
        return true;
    }
    if (context->engine != nullptr &&
        context->table != &context->engine->queueInstances) return false;
    if (context->resources != nullptr &&
        (!CancelPreparedActionResourceOwner(context->resources) ||
         !CancelPreparedQueueCompletionBindings(*context->engine, *context->resources->scratch))) return false;
    if (context->committed) {
#if defined(HARKEN_TEST_CORE_INJECTION)
        if (context->cancelAttemptsForTest != nullptr) {
            ++*context->cancelAttemptsForTest;
        }
#endif
        const bool released = context->output != nullptr &&
                              context->output->Valid() &&
                              (context->engine != nullptr
                                  ? context->engine->ReleaseOriginalQueue(*context->output)
                                  : context->table->Release(*context->output));
        if (released) {
            *context->output = {};
            context->committed = false;
        }
        return released && CancelPreparedServiceOwner(context->engine, context->service);
    }
    if (context->prepared->Valid() &&
        !(context->engine != nullptr
            ? context->engine->CancelOriginalQueueAcquire(context->prepared)
            : context->table->CancelPreparedAcquire(context->prepared))) return false;
    return CancelPreparedServiceOwner(context->engine, context->service);
}

bool ValidateQueueInstanceOwner(const harken::EngineQueueInstanceOwnerContext* context) noexcept {
    return context != nullptr && context->engine != nullptr && context->prepared.Valid() &&
        context->engine->ResolvePlayableService(context->service) != nullptr;
}

bool CommitQueueInstanceOwner(harken::EngineQueueInstanceOwnerContext* context) noexcept {
    if (!ValidateQueueInstanceOwner(context)) return false;
    auto* service = context->engine->ResolvePlayableService(context->service);
    context->committed = context->engine->queueInstances.CommitPreparedAcquire(
        &context->prepared, &service->queueInstance);
    return context->committed;
}

bool CancelQueueInstanceOwner(harken::EngineQueueInstanceOwnerContext* context) noexcept {
    if (context == nullptr || context->engine == nullptr) return false;
    auto* service = context->engine->ResolvePlayableService(context->service);
    if (service == nullptr) return false;
    if (context->committed) {
        if (!context->engine->ReleaseOriginalQueue(service->queueInstance)) return false;
        service->queueInstance = {};
        context->committed = false;
        return true;
    }
    if (context->prepared.Valid() &&
        !context->engine->CancelOriginalQueueAcquire(&context->prepared)) return false;
    service->queueInstance = {};
    return true;
}

bool ValidateFrontierQueueOwner(void* opaque) noexcept {
    return ValidateQueueInstanceOwner(static_cast<harken::EngineFrontierQueueOwnerContext*>(opaque));
}

bool CommitFrontierQueueOwner(void* opaque, std::uint64_t) noexcept {
    return CommitQueueInstanceOwner(static_cast<harken::EngineFrontierQueueOwnerContext*>(opaque));
}

bool CancelFrontierQueueOwner(void* opaque) noexcept {
    return CancelQueueInstanceOwner(static_cast<harken::EngineFrontierQueueOwnerContext*>(opaque));
}

bool ValidatePreparedVariableControlOwner(void* opaque) noexcept {
    const auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedVariableControlOwnerContext*>(opaque);
    return context != nullptr && context->table != nullptr &&
           context->prepared != nullptr && context->prepared->Valid() &&
           context->output != nullptr &&
            (!context->ServiceCommitProofRequired() ||
             (context->OriginalServiceAssociationMatches(context->engine, context->service) &&
              context->serviceCommitProof.Associated(context->OriginalServiceInput()))) &&
           (!context->commitProofRequired ||
            (context->commitProof.Associated(context->table, context->prepared) &&
             context->output->slot == context->commitProof.Token().slot &&
             context->output->generation == context->commitProof.Token().generation)) &&
           ValidatePreparedServiceOwner(context->engine, context->service);
}

bool CommitPreparedVariableControlOwner(void* opaque,
                                       std::uint64_t) noexcept {
    auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedVariableControlOwnerContext*>(opaque);
    if (!ValidatePreparedVariableControlOwner(context)) return false;
    if (context->commitProofRequired) {
        const auto originalToken = context->commitProof.Token();
        harken::VariableControlInstanceTable::ConsumePreparedAcquire(std::move(context->commitProof));
        *context->output = originalToken;
    } else if (!context->table->CommitPreparedAcquire(
            context->prepared, context->output)) {
        return false;
    }
    context->committed = true;
    if (context->ServiceCommitProofRequired()) {
        if (!ValidatePreparedServiceCommitRouting(context->engine, context->service)) {
            context->serviceCommitProof.Release();
            return false;
        }
        harken::EnginePlayablePartitionPool::ConsumePreparedCommit(std::move(context->serviceCommitProof));
    } else if (!CommitPreparedServiceOwner(context->engine, context->service)) return false;
    if (context->nestedIndex != UINT32_MAX && context->row != nullptr &&
        context->nestedCount != nullptr) {
        const std::uint32_t index = context->nestedIndex;
        context->row->variableControlControllers[index].instance =
            *context->output;
        context->row->variableControlControllers[index].service =
            {context->service->identity, context->service->ownerInstance,
             context->service->ownerEpoch, context->service->invocationGeneration};
        context->row->variableControlControllers[index].decision = *context->activationDecision;
        context->row->variableControlControllers[index].continuous =
            context->activationSide == harken::VariableControlSide::Continuous;
        *context->nestedCount = std::max(*context->nestedCount, index + 1u);
    }
    if (context->activate) {
        if (context->activationDecision == nullptr ||
            context->activationBank == nullptr ||
            !context->activationDecision->Valid() ||
            !context->activationBank->Valid() ||
            !context->table->ActivateSide(
                *context->output, context->activationSide,
                *context->activationDecision, *context->activationBank)) {
            return false;
        }
        context->activated = true;
    }
    return true;
}

bool CancelPreparedVariableControlOwner(void* opaque) noexcept {
    auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedVariableControlOwnerContext*>(opaque);
    if (context != nullptr) {
        context->serviceCommitProof.Release();
        context->commitProof.Release();
    }
    if (context == nullptr || context->table == nullptr ||
        context->prepared == nullptr) {
        return true;
    }
    if (!context->committed) {
        if (context->prepared->Valid()) {
            const bool childOnly = context->nestedIndex != UINT32_MAX && context->row == nullptr;
            const auto token = context->prepared->Token();
            if (childOnly && (context->output == nullptr || context->output->slot != token.slot ||
                context->output->generation != token.generation)) return false;
            if (!context->table->CancelPreparedAcquire(context->prepared)) return false;
            if (childOnly) *context->output = {};
        }
        return CancelPreparedServiceOwner(context->engine, context->service);
    }
    bool resolved = true;
    const auto cancelSide = [&](harken::VariableControlSide side,
                                harken::DecisionToken decision,
                                const harken::BankVersionToken* privatelyAppliedBank) noexcept {
        harken::VariableControlInstanceSnapshot snapshot{};
        if (context->output == nullptr ||
            !context->table->Capture(*context->output, &snapshot)) return false;
        const auto& captured = side == harken::VariableControlSide::Discrete
            ? snapshot.discrete : snapshot.continuous;
        if (captured.decision.slot != decision.slot ||
            captured.decision.generation != decision.generation) return false;
        if (captured.state == harken::VariableControlSideState::Pending)
            return context->table->CancelSide(*context->output, side, decision);
        if (captured.state == harken::VariableControlSideState::Terminal) return true;
        // Nested initial activation is private promotion; Release can unwind
        // its exact committed side after all exposure owners have cancelled.
        return privatelyAppliedBank != nullptr &&
            captured.state == harken::VariableControlSideState::Committed &&
            captured.lastApplied.slot == privatelyAppliedBank->slot &&
            captured.lastApplied.generation == privatelyAppliedBank->generation;
    };
    if (context->output != nullptr &&
        context->activationDecision != nullptr &&
        context->activationDecision->Valid()) {
        resolved = cancelSide(context->activationSide,
                       *context->activationDecision, context->activated ? context->activationBank : nullptr) &&
                   resolved;
    }
    if (context->discreteDecision != nullptr &&
        context->discreteDecision->Valid()) {
        resolved = cancelSide(harken::VariableControlSide::Discrete,
                       *context->discreteDecision, nullptr) &&
                   resolved;
    }
    if (context->continuousDecision != nullptr &&
        context->continuousDecision->Valid()) {
        resolved = cancelSide(harken::VariableControlSide::Continuous,
                       *context->continuousDecision, nullptr) &&
                   resolved;
    }
    if (resolved && context->output != nullptr && context->output->Valid()) {
        resolved = context->table->Release(*context->output);
    }
    if (resolved) {
        if (context->output != nullptr) *context->output = {};
        context->committed = false;
        context->activated = false;
        if (context->nestedIndex != UINT32_MAX &&
            context->row != nullptr && context->nestedCount != nullptr &&
            *context->nestedCount > context->nestedIndex) {
            context->row->variableControlControllers[
                context->nestedIndex].instance = {};
        }
    }
    return resolved && CancelPreparedServiceOwner(context->engine, context->service);
}

bool ValidatePreparedCompositeOwner(void* opaque) noexcept {
    const auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedCompositeOwnerContext*>(opaque);
    return context != nullptr && context->pool != nullptr &&
           context->occurrences != nullptr && context->token != nullptr &&
           context->token->Valid() && context->preparedFlag != nullptr &&
           *context->preparedFlag;
}

bool CommitPreparedCompositeOwner(void* opaque,
                                  std::uint64_t) noexcept {
    auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedCompositeOwnerContext*>(opaque);
    if (!ValidatePreparedCompositeOwner(context)) return false;
    const auto status = context->pool->CommitPrepared(
        *context->token, *context->occurrences);
    context->committed = status == harken::CompositeCompletionAcquireStatus::Ok;
    if (context->committed) *context->preparedFlag = false;
    return context->committed;
}

bool CancelPreparedCompositeOwner(void* opaque) noexcept {
    auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedCompositeOwnerContext*>(opaque);
    if (context == nullptr || context->pool == nullptr ||
        context->occurrences == nullptr || context->token == nullptr ||
        !context->token->Valid()) {
        return true;
    }
    bool released = true;
    if (context->preparedFlag != nullptr && *context->preparedFlag) {
        released = context->pool->CancelPrepared(*context->token);
    } else if (context->committed) {
        released = context->pool->RollbackBeforePublication(
            *context->token, *context->occurrences);
        if (!released) {
            released = context->pool->Release(
                *context->token, *context->occurrences, 0);
        }
    }
    if (released) {
        *context->token = {};
        if (context->preparedFlag != nullptr) {
            *context->preparedFlag = false;
        }
        context->committed = false;
    }
    return released;
}

bool ValidatePreparedTimelineVoiceOwner(void* opaque) noexcept {
    const auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedTimelineVoiceOwnerContext*>(opaque);
    return context != nullptr && context->engine != nullptr && context->token != nullptr &&
           harken::ValidatePreparedTimelineVoiceStartRoutingV1(*context->engine, *context->token);
}

bool ValidatePreparedAuthorityOwner(void* opaque) noexcept {
    const auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedAuthorityOwnerContext*>(opaque);
    if (context == nullptr || context->engine == nullptr) return false;
    if (!ValidatePreparedServiceOwner(context->engine, context->service)) return false;
    if (context->pack) {
        return context->packLease.leaseToken != 0 &&
               context->engine->packComposition.ValidateLease(
                   context->packLease) == VN_OK;
    }
    return context->worldGeneration != 0 && (context->frozen ||
           context->engine->variables.CurrentWorldGeneration() ==
               context->worldGeneration);
}

bool CommitPreparedAuthorityOwner(void* opaque, std::uint64_t) noexcept {
    auto* context = static_cast<harken::EngineActionPlayScratch::PreparedAuthorityOwnerContext*>(opaque);
    return context != nullptr && CommitPreparedServiceOwner(context->engine, context->service);
}

bool CancelPreparedAuthorityOwner(void* opaque) noexcept {
    auto* context = static_cast<harken::EngineActionPlayScratch::PreparedAuthorityOwnerContext*>(opaque);
    return context != nullptr &&
        (context->dependencies == nullptr || context->dependencies->Empty()) &&
        CancelPreparedServiceOwner(context->engine, context->service);
}

bool CommitPreparedTimelineVoiceOwner(void* opaque,
                                      std::uint64_t sequence) noexcept {
    auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedTimelineVoiceOwnerContext*>(opaque);
    if (context == nullptr || context->engine == nullptr ||
        context->token == nullptr || !context->token->prepared) {
        if (context != nullptr) context->ReleaseCommitProofs();
        return false;
    }
    const bool originalSingleLedger = context->engine->HasOriginalQueueLedgerCommit(*context->token);
    if (context->preparedCommitProofsRequired &&
        (!context->armCommitProof.Valid() ||
         (!context->ledgerCommitProof.Valid() && !originalSingleLedger) ||
         (context->ledgerCommitProof.Valid() && originalSingleLedger) ||
         !context->voiceCommitProof.Valid() || !context->EffectsProved())) {
        context->ReleaseCommitProofs();
        return false;
    }
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (context->engine->forceActionTimelineVoiceOwnerCommitFailureForTest) {
        context->engine->forceActionTimelineVoiceOwnerCommitFailureForTest =
            false;
        context->ReleaseCommitProofs();
        return false;
    }
#endif
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
    if (harken::detail::RefuseTimelineVoiceOwnerCommitForTest(*context->engine, *context->token)) {
        context->ReleaseCommitProofs();
        return false;
    }
#endif
    const bool committed = CommitPreparedTimelineVoiceStart(
        *context->engine, context->token, sequence,
        context->preparedCommitProofsRequired ? &context->armCommitProof : nullptr, true,
        context->preparedCommitProofsRequired && !originalSingleLedger ? &context->ledgerCommitProof : nullptr,
        context->preparedCommitProofsRequired ? &context->voiceCommitProof : nullptr,
        context->preparedCommitProofsRequired ? &context->effectCommitProofs : nullptr);
    context->committed = committed;
    return committed;
}

bool CancelPreparedTimelineVoiceOwnerImpl(void* opaque,
    const harken::UnpublishedGroupArmCancellationProof* jointCancellation) noexcept {
    auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedTimelineVoiceOwnerContext*>(opaque);
    if (context != nullptr) context->ReleaseCommitProofs();
    if (context == nullptr || context->engine == nullptr ||
        context->token == nullptr) {
        return true;
    }
    if (!context->engine->CanCancelPendingVariableReplacementVoiceOwner(*context)) return false;
    if (context->committed) {
#if defined(HARKEN_TEST_CORE_INJECTION)
        ++context->engine->actionTimelineVoiceOwnerRollbackAttemptsForTest;
        if (context->engine->
                forceActionTimelineVoiceOwnerRollbackFailureForTest) {
            context->engine->
                forceActionTimelineVoiceOwnerRollbackFailureForTest = false;
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
            harken::detail::ObserveTimelineVoiceOwnerRollbackRefusalForTest(*context->engine, *context->token);
#endif
            return false;
        }
#endif
        const bool rolledBack = RollbackCommittedTimelineVoiceStart(
            *context->engine, context->token, jointCancellation);
        if (rolledBack && jointCancellation == nullptr) context->committed = false;
        return rolledBack;
    }
    if (!context->token->prepared) {
        return jointCancellation == nullptr || RollbackCommittedTimelineVoiceStart(
            *context->engine, context->token, jointCancellation);
    }
    return CancelPreparedTimelineVoiceStart(*context->engine, context->token, jointCancellation);
}

bool CancelPreparedTimelineVoiceOwner(void* opaque) noexcept {
    return CancelPreparedTimelineVoiceOwnerImpl(opaque, nullptr);
}

void ReleasePreparedTimelineVoiceProofs(harken::EngineActionPlayScratch& scratch) noexcept {
    scratch.privateInitialVcPageCohort.ReleasePageTransferProofs();
    scratch.privateInitialVcPageCohort.ReleaseLaneTransferProofs();
    scratch.variableControlOwnerContext.serviceCommitProof.Release();
    scratch.playableTreeExecutor.ReleaseCommitProofs();
    scratch.queueDecisionOwnerContext.ticketCommitProof.Release();
    for (std::uint32_t i = 0; i < scratch.frontierQueueCount; ++i)
        scratch.storage.frontierQueues[i].current.originalSingleDecisionCommitProof.Release();
    for (const auto side : scratch.VoiceOwnerContextSides()) {
        for (auto& owner : side) {
            owner.ReleaseCommitProofs();
            if (owner.engine != nullptr && owner.token != nullptr)
                (void)owner.engine->ReleaseOriginalQueuePreparationProofs(*owner.token);
        }
    }
    scratch.variableControlDiscreteDecisionOwnerContext.ticketCommitProof.Release();
    scratch.variableControlContinuousDecisionOwnerContext.ticketCommitProof.Release();
    scratch.variableControlOwnerContext.commitProof.Release();
}

bool ValidatePreparedDecisionOwner(void* opaque) noexcept {
    const auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedDecisionOwnerContext*>(opaque);
    return context != nullptr && context->table != nullptr &&
           context->reservation != nullptr && context->reservation->Valid() &&
           (!context->ticketCommitProofRequired ||
            (context->ticketCommitProof.Associated(context->table, context->reservation) &&
             context->output != nullptr && context->committedTicket != nullptr));
}

bool CommitPreparedDecisionOwner(void* opaque,
                                 std::uint64_t ticket) noexcept {
    auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedDecisionOwnerContext*>(opaque);
    if (context != nullptr && context->ticketCommitProofRequired) {
        if (!ValidatePreparedDecisionOwner(context) || context->ticketCommitProof.Sequence() != ticket) {
            context->ticketCommitProof.Release();
            return false;
        }
        const auto originalToken = context->ticketCommitProof.Token();
        harken::DecisionTable::ConsumePreparedReservationCommit(std::move(context->ticketCommitProof));
        *context->output = originalToken;
        *context->committedTicket = ticket;
        context->committed = true;
        return true;
    }
    if (context == nullptr || context->table == nullptr ||
        context->reservation == nullptr || !context->reservation->Valid()) {
        return true;
    }
    harken::DecisionToken committed{};
    if (!context->table->CommitPreparedReservation(
            context->reservation, ticket, &committed)) {
        return false;
    }
    if (context->output != nullptr) *context->output = committed;
    if (context->committedTicket != nullptr) {
        *context->committedTicket = ticket;
    }
    context->committed = true;
    return true;
}

bool CancelPreparedDecisionOwner(void* opaque) noexcept {
    auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedDecisionOwnerContext*>(opaque);
    if (context != nullptr) context->ticketCommitProof.Release();
    if (context == nullptr || context->table == nullptr ||
        context->reservation == nullptr) {
        return true;
    }
    if (context->committed) {
        if (context->output == nullptr || !context->output->Valid()) {
            return false;
        }
        bool reclaimed = context->table->ReclaimCancelled(*context->output);
        if (!reclaimed) {
            reclaimed = context->table->Cancel(*context->output) &&
                context->table->ReclaimCancelled(*context->output);
        }
        if (!reclaimed) return false;
        *context->output = {};
        if (context->committedTicket != nullptr) {
            *context->committedTicket = {};
        }
        context->committed = false;
        return true;
    }
    if (!context->reservation->Valid()) {
        return true;
    }
    return context->table->CancelPreparedReservation(context->reservation);
}

bool SameCanonicalDecision(harken::DecisionToken a, harken::DecisionToken b) noexcept {
    return a.slot == b.slot && a.generation == b.generation;
}

bool ValidateFrontierQueueCurrentOwner(void* opaque) noexcept {
    const auto* context = static_cast<harken::EngineFrontierQueueCurrentOwnerContext*>(opaque);
    return context != nullptr && context->engine != nullptr && context->decision.Valid() &&
        context->occurrencePrepared && context->engine->ResolvePlayableService(context->service) != nullptr;
}

bool CommitFrontierQueueCurrentOwner(void* opaque, std::uint64_t ticket) noexcept {
    auto& current = *static_cast<harken::EngineFrontierQueueCurrentOwnerContext*>(opaque);
    auto& engine = *current.engine;
    auto* row = engine.ResolvePlayableService(current.service);
    if (row == nullptr) return false;
    harken::EngineActionPlayScratch::PreparedDecisionOwnerContext decision{
        &engine.decisions, &current.decision, &row->QueueFiling().queueDecision, &row->ticket, current.decisionCommitted};
    if (current.originalSingleDecisionCommitProof.Valid()) {
        decision.ticketCommitProof = std::move(current.originalSingleDecisionCommitProof);
        decision.ticketCommitProofRequired = true;
    }
    const bool decisionOk = CommitPreparedDecisionOwner(&decision, ticket);
    current.decisionCommitted = decision.committed;
    if (!decisionOk) return false;
    if (current.canonicalInitial) {
        if (row->QueuePayload().privateInitialQueueCurrent != &current ||
            !SameCanonicalDecision(row->QueueFiling().queueDecision, current.canonicalDecision) ||
            !SameCanonicalDecision(row->initialQueueEntryDecision, current.canonicalDecision)) return false;
        current.canonicalTicket = ticket;
        current.canonicalRequest.ticket = {ticket};
        row->CanonicalInitialQueueRequest() = current.canonicalRequest;
        current.canonicalProgress = harken::EngineInitialQueueDecisionProgress::PrivateOpen;
    }
    row->QueuePayload().queueTicket = ticket;
    const auto commitOccurrence = [&](auto& token, bool& prepared) {
        harken::EngineActionPlayScratch::PreparedOccurrenceOwnerContext owner{
            &engine.timelineOccurrences, &token, &prepared};
        return CommitPreparedOccurrenceOwner(&owner, ticket);
    };
    if (!commitOccurrence(current.occurrence, current.occurrencePrepared)) return false;
    for (std::uint32_t index = 0; index < current.leafCount; ++index)
        if (current.leafOccurrences[index].generation != 0 &&
            !commitOccurrence(current.leafOccurrences[index], current.leafPrepared[index])) return false;
    if (current.compositePrepared) {
        if (engine.compositeCompletionOwners.CommitPrepared(current.composite, engine.timelineOccurrences) !=
            harken::CompositeCompletionAcquireStatus::Ok) return false;
        current.compositePrepared = false;
    }
    return true;
}

bool CancelFrontierQueueBindings(void* opaque) noexcept {
    auto* binding = static_cast<harken::EngineFrontierQueueBindingOwnerContext*>(opaque);
    if (binding == nullptr || binding->current == nullptr) return true;
    auto& current = *binding->current;
    auto& engine = *current.engine;
    current.originalSingleDecisionCommitProof.Release();
    if (current.compositePrepared && !engine.ReleaseOriginalCompositeLeafPreparationProofs(current.composite)) return false;
    for (std::uint32_t i = 0; i < current.leafCount; ++i)
        if (current.voices[i] != nullptr && !engine.ReleaseOriginalQueuePreparationProofs(*current.voices[i])) return false;
    while (current.mutationCount != 0) {
        const auto index = current.mutationCount - 1u;
        harken::CompletionMutationBinding mutation{current.occurrence, current.owner};
        if (current.composite.Valid()) {
            harken::KnownScheduleLeafV1 leaf{};
            const bool captured = current.compositePrepared
                ? engine.compositeCompletionOwners.CapturePreparedLeaf(current.composite, index, &leaf)
                : engine.compositeCompletionOwners.CaptureLeaf(current.composite, index, &leaf);
            if (!captured) return false;
            mutation = {leaf.occurrence, leaf.predicate.owner};
        }
        if (!engine.ledger.ClearCompletionMutationExact(current.voices[index]->ledgerSlot, mutation)) return false;
        --current.mutationCount;
    }
    if (current.ownerPinned) {
        if (!engine.timelineOccurrences.RollbackCompletionOwnerPinExact(current.occurrence, current.owner)) return false;
        current.ownerPinned = false;
    }
    return true;
}

bool ValidateFrontierQueueBindings(void* opaque) noexcept {
    auto* binding = static_cast<harken::EngineFrontierQueueBindingOwnerContext*>(opaque);
    return binding != nullptr && binding->current != nullptr && binding->current->engine != nullptr;
}

bool CommitFrontierQueueBindings(void* opaque, std::uint64_t) noexcept {
    return ValidateFrontierQueueBindings(opaque);
}

bool CancelFrontierQueueCurrentOwner(void* opaque) noexcept {
    auto& current = *static_cast<harken::EngineFrontierQueueCurrentOwnerContext*>(opaque);
    auto& engine = *current.engine;
    current.originalSingleDecisionCommitProof.Release();
    if (current.mutationCount != 0 || current.ownerPinned) return false;
    if (current.sourceCompletionExited) return true;
    harken::EngineActionPlayScratch::PreparedCompositeOwnerContext composite{
        &engine.compositeCompletionOwners, &current.composite, &engine.timelineOccurrences,
        &current.compositePrepared, !current.compositePrepared && current.composite.Valid()};
    if (!CancelPreparedCompositeOwner(&composite)) return false;
    const auto cancelOccurrence = [&](auto& token, bool& prepared) {
        harken::EngineActionPlayScratch::PreparedOccurrenceOwnerContext owner{
            &engine.timelineOccurrences, &token, &prepared};
        return CancelPreparedOccurrenceOwner(&owner);
    };
    for (std::uint32_t index = current.leafCount; index-- > 0;)
        if (!cancelOccurrence(current.leafOccurrences[index], current.leafPrepared[index])) return false;
    if (!cancelOccurrence(current.occurrence, current.occurrencePrepared)) return false;
    if (current.canonicalInitial) {
        current.sourceCompletionExited = true;
        return true;
    }
    auto* row = engine.ResolvePlayableService(current.service);
    if (row == nullptr) return false;
    harken::EngineActionPlayScratch::PreparedDecisionOwnerContext decision{
        &engine.decisions, &current.decision, &row->QueueFiling().queueDecision, &row->ticket, current.decisionCommitted};
    const bool cancelled = CancelPreparedDecisionOwner(&decision);
    current.decisionCommitted = decision.committed;
    return cancelled;
}

bool CommitRetargetQueueCurrent(harken::EngineRetargetQueueOwnerContext& queue, std::uint64_t ticket) noexcept {
    auto& engine = *queue.engine;
    auto& current = queue.current;
    auto* row = engine.ResolvePlayableService(queue.service);
    if (row == nullptr) return false;
    harken::EngineActionPlayScratch::PreparedDecisionOwnerContext decision{
        &engine.decisions, &current.decision, &row->QueueFiling().queueDecision, &row->ticket, current.decisionCommitted};
    const bool committed = CommitPreparedDecisionOwner(&decision, ticket);
    current.decisionCommitted = decision.committed;
    if (!committed) return false;
    row->QueuePayload().queueTicket = ticket;
    harken::EngineActionPlayScratch::PreparedOccurrenceOwnerContext occurrence{
        &engine.timelineOccurrences, &current.occurrence, &current.occurrencePrepared};
    return CommitPreparedOccurrenceOwner(&occurrence, ticket);
}

bool CancelRetargetQueueCurrent(harken::EngineRetargetQueueOwnerContext& queue) noexcept {
    auto& engine = *queue.engine;
    auto& current = queue.current;
    harken::EngineActionPlayScratch::PreparedOccurrenceOwnerContext occurrence{
        &engine.timelineOccurrences, &current.occurrence, &current.occurrencePrepared};
    if (!CancelPreparedOccurrenceOwner(&occurrence)) return false;
    auto* row = engine.ResolvePlayableService(queue.service);
    if (row == nullptr) return false;
    harken::EngineActionPlayScratch::PreparedDecisionOwnerContext decision{
        &engine.decisions, &current.decision, &row->QueueFiling().queueDecision, &row->ticket, current.decisionCommitted};
    const bool cancelled = CancelPreparedDecisionOwner(&decision);
    current.decisionCommitted = decision.committed;
    return cancelled;
}

bool CancelPreparedQueueCompletionBindings(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    const auto clearSide = [&](auto& voices, std::uint32_t& mutationCount,
                               harken::OccurrenceToken occurrence,
                               harken::CompletionOwnerRef owner, bool& pinned,
                               harken::CompositeCompletionOwnerToken composite,
                               bool compositePrepared, bool successor) noexcept {
        if (compositePrepared && !engine.ReleaseOriginalCompositeLeafPreparationProofs(composite)) return false;
        for (std::uint32_t i = 0; i < mutationCount; ++i)
            if (i >= voices.size() || !engine.ReleaseOriginalQueuePreparationProofs(voices[i])) return false;
        while (mutationCount != 0) {
            const auto index = mutationCount - 1u;
            if (index >= voices.size()) return false;
            harken::CompletionMutationBinding binding{occurrence, owner};
            if (composite.Valid()) {
                harken::KnownScheduleLeafV1 leaf{};
                const bool captured = compositePrepared
                    ? engine.compositeCompletionOwners.CapturePreparedLeaf(composite, index, &leaf)
                    : engine.compositeCompletionOwners.CaptureLeaf(composite, index, &leaf);
                if (!captured) return false;
                binding = {leaf.occurrence, leaf.predicate.owner};
            }
            if (!engine.ledger.ClearCompletionMutationExact(voices[index].ledgerSlot, binding)) return false;
            --mutationCount;
        }
        if (pinned) {
            if (!engine.timelineOccurrences.RollbackCompletionOwnerPinExact(occurrence, owner)) return false;
            pinned = false;
            // A privately committed queue mirrors the binding in its service.
            // Forget only the withdrawn generation before the occurrence is returned.
            auto* row = scratch.row;
            if (row != nullptr && row->queueMode && row->HasFeatureArrays()) {
                auto& completion = successor ? row->QueueFiling().queueSuccessorCompletion
                                             : row->QueuePayload().queueCurrentCompletion;
                if (harken::SameCompletionMutationBinding(
                        {completion.occurrence, completion.owner}, {occurrence, owner})) completion = {};
            }
        }
        return true;
    };
    const bool successor = clearSide(scratch.queueSuccessorVoiceStarts,
        scratch.queueSuccessorCompletionMutationCount, scratch.queueSuccessorOccurrence,
        scratch.queueSuccessorOwner, scratch.queueSuccessorCompletionOwnerPinned,
        scratch.queueSuccessorCompositeOwner, scratch.queueSuccessorCompositeOwnerPrepared, true);
    if (scratch.queueFutureExecution) return successor;
    return clearSide(scratch.voiceStarts, scratch.queueCompletionMutationCount,
        scratch.queueCurrentOccurrence, scratch.queueCurrentOwner, scratch.queueCompletionOwnerPinned,
        scratch.queueCurrentCompositeOwner, scratch.queueCurrentCompositeOwnerPrepared, false) && successor;
}

bool ValidatePreparedActionResourceOwner(void* opaque) noexcept {
    const auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedActionResourceOwnerContext*>(opaque);
    if (context == nullptr || context->engine == nullptr ||
        context->scratch == nullptr || context->row == nullptr) {
        return false;
    }
    const auto& scratch = *context->scratch;
    if (scratch.queueTransitionPrepared &&
        !scratch.queueTransition.Valid()) {
        return false;
    }
    for (std::uint32_t index = 0;
         index < scratch.queueSourceControlArmCount; ++index) {
        if (!context->row->QueueFiling().queueTransitionGroupArms[index].Valid()) {
            return false;
        }
    }
    if (scratch.queueArmGroupPrepared &&
        !scratch.queueArmGroup.Valid()) {
        return false;
    }
    if (scratch.queueInitialLaneArmGroupPrepared &&
        !scratch.queueInitialLaneArmGroup.Valid()) return false;
    if (scratch.queueConditional.Valid() == false && context->row->HasFeatureArrays() &&
        context->row->QueueFiling().queueConditional.Valid()) {
        return false;
    }
    for (std::uint32_t index = 0;
         index < scratch.queueGroupSliceCount; ++index) {
        if (!scratch.queueGroupSlices[index].Valid()) return false;
    }
    return true;
}

bool CommitPreparedActionResourceOwner(
    void* opaque, std::uint64_t ticket) noexcept {
    auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedActionResourceOwnerContext*>(opaque);
    if (context == nullptr || context->engine == nullptr ||
        context->scratch == nullptr || context->row == nullptr) {
        return false;
    }
    auto& engine = *context->engine;
    auto& scratch = *context->scratch;
    auto& row = *context->row;
    if (scratch.queueTransitionPrepared) {
        if (!engine.transitionInstances.CommitPreparedAcquire(
                scratch.queueTransition)) {
            return false;
        }
        scratch.queueTransitionPrepared = false;
        context->transitionCommitted = true;
    }
    for (std::uint32_t index = 0;
         index < scratch.queueSourceControlArmCount; ++index) {
        if (!engine.timelineArms.CommitPrepared(
                row.QueueFiling().queueTransitionGroupArms[index])) {
            return false;
        }
        context->sourceArmsCommitted = index + 1u;
    }
    if (scratch.queueArmGroupPrepared) {
        if (!engine.armGroups.CommitPrepared(scratch.queueArmGroup)) {
            return false;
        }
        scratch.queueArmGroupPrepared = false;
        context->armGroupCommitted = true;
    }
    if (scratch.queueInitialLaneArmGroupPrepared) {
        if (!engine.armGroups.CommitPrepared(
                scratch.queueInitialLaneArmGroup)) return false;
        scratch.queueInitialLaneArmGroupPrepared = false;
        context->queueInitialLaneArmGroupCommitted = true;
    }
    if (scratch.queueConditional.Valid()) {
        if (context->preparedQueue == nullptr) {
            context->preparedQueue = &scratch.queueInstance;
            context->conditionalQueue = scratch.queueInstance.Token();
            context->conditionalDecision = row.QueueFiling().queueDecision;
        }
        if (!context->preparedQueue->Valid() ||
            !context->conditionalQueue.Valid() ||
            !context->conditionalDecision.Valid()) {
            return false;
        }
        harken::ConditionalQueueVersionToken conditional{};
        if (!engine.queueInstances.CommitPreparedConditional(
                &scratch.queueConditional, &conditional)) {
            return false;
        }
        row.QueueFiling().queueConditional = conditional;
        context->conditionalVersion = conditional;
        context->conditionalCommitted = true;
    }
    for (std::uint32_t index = 0;
         index < scratch.queueGroupSliceCount; ++index) {
        if (!engine.timelinePool.CommitPreparedScheduleGroupSlice(
                &scratch.queueGroupSlices[index],
                &scratch.queueCommittedGroupSlices[index])) {
            return false;
        }
        context->groupSlicesCommitted = index + 1u;
    }
    // Keep native Queue futures private until the external music admission
    // publishes. Their decisions and cancellation owners remain independent.
    const auto* publicationOwner = scratch.queueFutureExecution
        ? FindFrontierAttempt(engine, scratch.queueFutureParent) : &scratch;
    const bool externalAdmission = publicationOwner != nullptr && publicationOwner->initialExternalAdmission.Valid();
    // The selected VC batch remains private until its real Frontier bindings exist.
    if ((!scratch.initialForestPublication || externalAdmission) && !scratch.privateInitialVcPageCohort.pageBatchSelected &&
        scratch.queueTransactions.Valid()) {
        if (!engine.timelinePool.CommitPreparedTransactionBatch(
                &scratch.queueTransactions, ticket, externalAdmission)) {
            return false;
        }
        context->transactionsCommitted = true;
    }
    return true;
}

bool HasMusicScheduleAncestor(harken::Engine& engine, const harken::EnginePlayableServiceRow& row) noexcept {
    const auto* ancestor = &row;
    for (std::size_t depth = 0; ancestor != nullptr && depth < engine.playableServices.size(); ++depth) {
        if (ancestor->scheduleAggregate && (ancestor->scheduleAggregate->music ||
            ancestor->scheduleAggregate->musicTree)) return true;
        ancestor = engine.ResolvePlayableService(ancestor->parentService);
    }
    return false;
}

bool HasPendingNativeScheduleChildren(const harken::EnginePlayableServiceRow& row) noexcept {
    if (row.phase != harken::EnginePlayableStartPhase::Cancelling && row.scheduleAggregate != nullptr &&
        row.scheduleAggregate->failureReason == harken::PlayableControlReason::None &&
        ((row.scheduleAggregate->music != nullptr && !row.scheduleAggregate->music->finalPassMaterialized) ||
         (row.scheduleAggregate->trackRepeat != nullptr && !row.scheduleAggregate->trackRepeat->finalPassMaterialized) ||
         (row.scheduleAggregate->ordinary != nullptr && !row.scheduleAggregate->ordinary->exhausted))) return true;
    if (row.scheduleTerminalChild != nullptr && row.scheduleTerminalChild->pendingEntry) return true;
    if (row.scheduleAggregate != nullptr)
        return !row.scheduleAggregate->VisitChildren([](const auto& child) noexcept {
            return !child.pendingEntry;
        });
    return false;
}

bool ReleaseNativeEntryDependency(harken::EnginePlayableServiceRow& row,
    std::uint64_t completedAudioSequence) noexcept {
    auto* owned = row.nativeEntryDependency.get();
    if (owned == nullptr) return true;
    if (owned->appliedSignal != nullptr && owned->entryBound) return false;
    // Both group loans precede the receipt loan; partial release remains owned.
    if (!owned->memberPin.Release(completedAudioSequence) ||
        !owned->primaryPin.Release(completedAudioSequence) ||
        !owned->coordinatorPin.Release()) return false;
    row.nativeEntryDependency.reset();
    return true;
}

bool ReleaseUnusedNativeEntrySeed(harken::EnginePlayableServiceRow& row,
    std::uint64_t completedAudioSequence) noexcept {
    return row.nativeEntryDependency == nullptr || row.nativeEntryDependency->entryBound ||
        HasPendingNativeScheduleChildren(row) || ReleaseNativeEntryDependency(row, completedAudioSequence);
}

bool MatchesNativeEntryDependencyOwner(harken::Engine& engine,
    const harken::EngineNativeEntryDependency& owned,
    const harken::EnginePlayableServiceRow& child) noexcept {
    const auto* parent = engine.ResolvePlayableService(owned.parentService);
    if (parent == nullptr || !parent->InvocationValid() || !child.InvocationValid() ||
        parent->partition.slot != owned.parentPartition.slot ||
        parent->partition.generation != owned.parentPartition.generation ||
        parent->invocationGeneration != owned.invocationGeneration ||
        parent->invocation != child.invocation || child.invocationGeneration != owned.invocationGeneration ||
        !owned.entry.Valid() || !owned.primary.Exact() || !owned.member.Exact() ||
        !owned.coordinatorPin.Valid() || owned.coordinatorPin.Owner() != &engine.decisions ||
        !SameCanonicalDecision(owned.coordinatorPin.Token(), owned.entry.coordinator)) return false;
    // Preserve every actual service edge. The outer signal is not the immediate parent.
    const auto* current = &child;
    for (std::size_t depth = 0; depth < engine.playableServices.size(); ++depth) {
        if (current == parent) return true;
        if (!current->parentService.Valid()) return false;
        const auto* next = engine.ResolvePlayableService(current->parentService);
        if (next == nullptr || next == current || next->invocation != child.invocation ||
            next->invocationGeneration != child.invocationGeneration) return false;
        current = next;
    }
    return false;
}

bool MatchesNativeEntryDependency(harken::Engine& engine,
    const harken::EngineNativeEntryDependency& owned,
    const harken::EnginePlayableServiceRow& child) noexcept {
    if (!MatchesNativeEntryDependencyOwner(engine, owned, child)) return false;
    if (owned.appliedSignal != nullptr) {
        return owned.kind == harken::FrontierEntryPrerequisiteKind::SourceCohortChild
            ? engine.decisions.IsAppliedSourceCohortDependencyFor(*owned.appliedSignal,
                owned.entry, owned.primary, owned.member, engine.mixer.BlocksRendered())
            : engine.decisions.IsAppliedSignalDependencyFor(*owned.appliedSignal,
                owned.entry, owned.primary, owned.member, engine.mixer.BlocksRendered());
    }
    return engine.timelinePool.IsScheduleGroupReaderFor(owned.primaryPin, owned.primary) &&
        engine.timelinePool.IsScheduleGroupReaderFor(owned.memberPin, owned.member);
}

bool CloneNativeEntryDependency(harken::Engine& engine,
    const harken::EngineNativeEntryDependency& original,
    harken::EnginePlayableServiceRow& child) noexcept {
    if (child.nativeEntryDependency != nullptr) return false;
    try {
        child.nativeEntryDependency = std::make_unique<harken::EngineNativeEntryDependency>();
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
    auto& owned = *child.nativeEntryDependency;
    owned.kind = original.kind;
    owned.parentService = original.parentService;
    owned.parentPartition = original.parentPartition;
    owned.invocationGeneration = original.invocationGeneration;
    owned.entry = original.entry;
    owned.primary = original.primary;
    owned.member = original.member;
    // Clone keeps the actual original receipt alive, including after its Decision retires.
    if (!engine.decisions.CloneFuturePin(original.coordinatorPin, &owned.coordinatorPin)) return false;
    if (original.appliedSignal != nullptr) {
        try {
            owned.appliedSignal = std::make_unique<harken::FrontierAppliedSignalDependency>(*original.appliedSignal);
        } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
    } else if (!engine.timelinePool.CloneScheduleGroupReader(original.primaryPin, &owned.primaryPin) ||
        !engine.timelinePool.CloneScheduleGroupReader(original.memberPin, &owned.memberPin)) return false;
    return MatchesNativeEntryDependency(engine, owned, child);
}

bool SourceCohortEntryBindingDetached(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, std::uint64_t completed) noexcept {
    const auto* owned = row.nativeEntryDependency.get();
    if (owned == nullptr || owned->kind != harken::FrontierEntryPrerequisiteKind::SourceCohortChild)
        return false;
    if (!owned->entryBound) return true;
    const auto* activation = engine.decisions.ResolveFrontierActivation(row.frontierEntry.coordinator);
    harken::FrontierActivationReceipt receipt{};
    return row.frontierEntry.Valid() && activation != nullptr &&
        activation->Descriptor().entry == row.frontierEntry &&
        row.frontierEntry.owner.child == row.ownerInstance &&
        row.frontierEntry.owner.childEpoch == row.ownerEpoch &&
        row.frontierEntry.owner.serviceSlot == row.identity.slot &&
        row.frontierEntry.owner.serviceGeneration == row.identity.generation &&
        activation->Read(row.frontierEntry, completed, &receipt) == harken::FrontierReceiptRead::Ready &&
        !engine.timelinePool.HasFrontierOwnerOperations(row.frontierEntry.owner, row.frontierEntry.coordinator);
}

NativeEntryRetentionStatus RetainAppliedNativeEntryDependency(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept {
    using Status = NativeEntryRetentionStatus;
    auto* owned = row.nativeEntryDependency.get();
    if (owned == nullptr) return Status::Ready;
    // A detached Source child can return its own member loan before its read-use
    // retires. Live bindings and Queue signal dependencies retain their readers.
    if (owned->entryBound && !SourceCohortEntryBindingDetached(engine, row, engine.mixer.BlocksRendered()))
        return Status::Waiting;
    if (!MatchesNativeEntryDependency(engine, *owned, row)) return Status::Failed;
    const auto completed = engine.mixer.BlocksRendered();
    if (owned->appliedSignal == nullptr) {
        const auto* activation = engine.decisions.ResolveFrontierActivation(owned->entry.coordinator);
        harken::FrontierActivationReceipt receipt{};
        if (activation == nullptr) return Status::Failed;
        const auto read = activation->Read(owned->entry, completed, &receipt);
        if (read == harken::FrontierReceiptRead::InFlight) return Status::Waiting;
        if (read != harken::FrontierReceiptRead::Ready ||
            receipt.outcome != harken::FrontierReceiptOutcome::Applied) return Status::Failed;
        std::unique_ptr<harken::FrontierAppliedSignalDependency> proof;
        try {
            proof = std::make_unique<harken::FrontierAppliedSignalDependency>();
        } catch (const std::bad_alloc&) { return Status::Waiting; }
        const bool captured = owned->kind == harken::FrontierEntryPrerequisiteKind::SourceCohortChild
            ? engine.decisions.CaptureAppliedSourceCohortDependency(owned->coordinatorPin,
                owned->primaryPin, owned->memberPin, engine.timelinePool, completed, proof.get())
            : engine.decisions.CaptureAppliedSignalDependency(owned->coordinatorPin,
                owned->primaryPin, owned->memberPin, engine.timelinePool, completed, proof.get());
        if (!captured) return Status::Failed;
        owned->appliedSignal = std::move(proof);
    }
    // Release checks the strict-greater actual read fence. A partial release stays owned.
    if (!owned->memberPin.Release(completed) || !owned->primaryPin.Release(completed)) return Status::Waiting;
    return Status::Ready;
}

bool SealPrivateInitialForest(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept {
    const auto privateGroup = [&](const harken::ScheduleGroupSliceIdentity& identity) noexcept {
        if (!identity.Exact()) return true;
        harken::ScheduleExactGroupSnapshot snapshot{};
        return engine.timelinePool.CaptureExactScheduleGroup(identity, &snapshot) &&
            snapshot.publicationHeld && snapshot.pagePublicationHolds != 0 &&
            !snapshot.page.frozen && snapshot.lastAudioSequence == 0 &&
            snapshot.effectiveLease.state == harken::AudioSliceState::Ready;
    };
    // First seal the complete producer graph. No dependency is released until
    // every still-owned attempt is unable to publish or expose a transaction.
    if (!VisitPrivateInitialForest(engine, root, [&](auto& attempt) noexcept {
        if (attempt.initialForestCancellationSealed) return true;
        const auto phase = attempt.storage.phase;
        if (phase != harken::EngineFrontierAttemptPhase::Preparing &&
            phase != harken::EngineFrontierAttemptPhase::PrivateCommitted &&
            phase != harken::EngineFrontierAttemptPhase::CancelPending) return false;
        const auto* activation = engine.decisions.ResolveFrontierActivation(attempt.frontierCoordinator);
        if (activation != nullptr && activation->State() != harken::FrontierReceiptState::Prepared) return false;
        if (!privateGroup(attempt.frontierDescriptor.primary) ||
            (activation != nullptr && attempt.queueTransactions.Valid() &&
             !engine.timelinePool.CanReleasePreparedTransactionPublication(attempt.queueTransactions))) return false;
        attempt.initialForestCancellationSealed = true;
        return true;
    })) return false;
    return VisitPrivateInitialForest(engine, root, [&](auto& attempt) noexcept {
        if (!attempt.initialForestCancellationSealed) return false;
        return VisitInitialAttemptServices(engine, attempt, [&](auto& row) noexcept {
            if (row.nativeEntryDependency == nullptr) return true;
            const auto& owned = *row.nativeEntryDependency;
            const auto* parent = engine.decisions.ResolveFrontierActivation(owned.entry.coordinator);
            if (parent == nullptr || !(parent->Descriptor().entry == owned.entry) ||
                !(parent->Descriptor().primary == owned.primary)) return false;
            if (parent->State() == harken::FrontierReceiptState::Prepared &&
                ((owned.primaryPin.Valid() && !privateGroup(owned.primary)) ||
                 (owned.memberPin.Valid() && !privateGroup(owned.member)))) return false;
            // A private child with applied evidence keeps its holder until the
            // direct exposure owner detaches that exact child binding.
            if (owned.appliedSignal != nullptr && owned.entryBound) return true;
            // Every child binding is sealed and private. An earlier applied parent
            // keeps its original read fence; a legal fence wait retains these loans.
            return ReleaseNativeEntryDependency(row, engine.mixer.BlocksRendered());
        });
    });
}

bool SealNativeEntryPrivateOwner(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    if (scratch.initialNativeForestOwner.Valid()) {
        auto* root = FindFrontierAttempt(engine, scratch.initialNativeForestOwner);
        return root != nullptr && root->initialForestPublication &&
            (root->initialQueueSignalAdmission != nullptr || root->nativeEntrySeedService.Valid() ||
             IsInitialQueueRootForest(engine, *root) || root->initialForestCancellationSealed) && SealPrivateInitialForest(engine, *root);
    }
    // A delayed entry owns a fresh attempt; its prerequisite can already be
    // applied. Its own unpublished binding must be detached before the loans.
    return true;
}

bool IsInitialNativeAdmissionDecision(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, harken::DecisionToken decision) noexcept {
    bool found = false;
    const bool valid = VisitInitialScheduleAttempts(engine, root, [&](auto& attempt) noexcept {
        if (attempt.row == nullptr) return false;
        const auto owns = [&](const harken::EnginePlayableServiceRow& row) noexcept {
            return SameCanonicalDecision(decision, row.variableControlDiscreteDecision) ||
                SameCanonicalDecision(decision, row.variableControlContinuousDecision);
        };
        found = found || owns(*attempt.row);
        for (std::uint32_t index = 0; index < attempt.variableControlNestedVariableControlCount; ++index) {
            const auto* row = engine.ResolvePlayableService(attempt.variableControlNestedServices[index]);
            if (row == nullptr) return false;
            found = found || owns(*row);
        }
        for (const auto& queue : attempt.initialSourceAdmissions)
            found = found || (queue != nullptr && SameCanonicalDecision(decision, queue->decision));
        return true;
    });
    return decision.Valid() && valid && found;
}

bool CollectVariableScheduleInitialArms(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent) noexcept {
    auto& row = *parent.row;
    if (!parent.initialNativeForestOwner.Valid() || row.scheduleVariableChildren == nullptr) return true;
    std::uint32_t discrete = 0, continuous = 0;
    const bool valid = VisitInitialScheduleAttempts(engine, parent, [&](auto& attempt) noexcept {
        if (&attempt == &parent) return true;
        for (std::uint32_t index = 0; index < attempt.voiceStartCount; ++index) {
            const auto token = attempt.voiceStarts[index].arm;
            harken::TimelineArmObservation arm{};
            if (!engine.timelineArms.Observe(token, &arm)) return false;
            const bool discreteArm = row.variableControlDiscreteDecision.Valid() &&
                SameCanonicalDecision(arm.parentGroup.decision, row.variableControlDiscreteDecision);
            const bool continuousArm = row.variableControlContinuousDecision.Valid() &&
                SameCanonicalDecision(arm.parentGroup.decision, row.variableControlContinuousDecision);
            if (!discreteArm && !continuousArm) {
                if (!IsInitialNativeAdmissionDecision(engine, parent, arm.parentGroup.decision)) return false;
                continue;
            }
            auto storage = discreteArm ? row.variableControlInitialArms.Discrete()
                : row.variableControlInitialArms.Continuous();
            const auto expected = discreteArm ? row.variableControlInitialDiscreteMemberCount
                : row.variableControlInitialContinuousMemberCount;
            if (arm.memberIndex >= expected || arm.memberIndex >= storage.size() || storage[arm.memberIndex].Valid())
                return false;
            storage[arm.memberIndex] = token;
            ++(discreteArm ? discrete : continuous);
        }
        return true;
    });
    return valid && discrete == row.variableControlInitialDiscreteMemberCount &&
        continuous == row.variableControlInitialContinuousMemberCount;
}

InitialSourceAdmission* FindInitialSourceAdmission(
    harken::EngineActionPlayScratch& scratch,
    const harken::EnginePlayableServiceReference& service) noexcept {
    for (const auto& owned : scratch.initialSourceAdmissions) {
        if (owned != nullptr && harken::Engine::SameSelectionServiceReference(owned->service, service))
            return owned.get();
    }
    return nullptr;
}

bool IsInitialQueueRootForest(harken::Engine& engine,
    const harken::EngineActionPlayScratch& root) noexcept {
    if (root.queueFutureExecution || !root.initialForestPublication ||
        !root.initialNativeForestOwner.Valid() || FindFrontierAttempt(engine, root.initialNativeForestOwner) != &root ||
        root.queueSignalEntryOwner.Valid() || root.initialQueueSignalAdmission != nullptr ||
        root.nativeEntryForestRoot || root.nativeEntrySeedService.Valid() ||
        root.row == nullptr || !root.row->InvocationValid()) return false;
    if (!root.row->parentService.Valid())
        return !root.continuationExecution && root.scheduleParentOwner == nullptr &&
            (root.directExecution || root.row->Invocation().actionFiring != 0);
    if (root.continuationExecution) {
        const auto* parent = engine.ResolvePlayableService(root.continuationService);
        return root.directExecution && root.scheduleParentOwner == nullptr && parent != nullptr &&
            FindFrontierAttempt(engine, root.continuationScheduleAttempt) == &root &&
            harken::Engine::SameSelectionServiceReference(root.row->parentService, root.continuationService) &&
            root.row->invocation == parent->invocation && root.row->invocationGeneration == parent->invocationGeneration &&
            MatchesPendingScheduleEntryParent(engine, root, *parent);
    }
    auto* owner = root.scheduleParentOwner;
    harken::EngineActionPlayScratch* parent = nullptr;
    harken::EngineActionPlayScratch* child = nullptr;
    harken::EnginePlayableServiceRow* service = nullptr;
    harken::EnginePlayableServiceRow* entry = nullptr;
    if (owner == nullptr || owner->engine != &engine ||
        !ResolveScheduleChildAttemptOwner(*owner, &parent, &child, &service, &entry) ||
        child != &root || entry != root.row || parent->storage.scheduleChildren == nullptr)
        return false;
    const auto& children = *parent->storage.scheduleChildren;
    if (children.count > children.owners.size()) return false;
    for (std::uint32_t i = 0; i < children.count; ++i)
        if (&children.owners[i] == owner) return true;
    return false;
}

bool IsScheduleSourceNativeForest(harken::Engine& engine,
    const harken::EngineActionPlayScratch& root) noexcept {
    const auto* pending = root.pendingScheduleChild;
    const auto* parent = engine.ResolvePlayableService(root.continuationService);
    if (!root.initialForestPublication || !root.nativeEntryForestRoot || !root.continuationExecution ||
        !root.initialNativeForestOwner.Valid() || FindFrontierAttempt(engine, root.initialNativeForestOwner) != &root ||
        root.initialQueueSignalAdmission != nullptr || root.queueSignalEntryOwner.Valid() ||
        pending == nullptr || pending->content.kind == harken::PlayableKindV1::Sound ||
        pending->sourceCohort == nullptr || parent == nullptr || !MatchesPendingScheduleEntryParent(engine, root, *parent))
        return false;
    const auto& cohort = *pending->sourceCohort;
    const auto* owner = engine.ResolvePlayableService(cohort.owner);
    return owner != nullptr && (owner == parent || IsPlayableServiceDescendant(engine, *parent, *owner)) &&
        owner->invocation == parent->invocation &&
        owner->invocationGeneration == parent->invocationGeneration &&
        cohort.partition.slot == owner->partition.slot && cohort.partition.generation == owner->partition.generation &&
        std::count_if(cohort.children.begin(), cohort.children.end(), [&](const auto& member) {
            return member.child == pending && engine.ResolvePlayableService(member.parent) == parent;
        }) == 1;
}

harken::EngineActionPlayScratch* ScheduleSourceNativeForestOwner(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept {
    auto* root = FindFrontierAttempt(engine, scratch.initialNativeForestOwner);
    return root != nullptr && IsScheduleSourceNativeForest(engine, *root) ? root : nullptr;
}

harken::EngineActionPlayScratch* ResolveInitialNativeQueueForest(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept {
    const auto token = scratch.initialNativeForestOwner.Valid()
        ? scratch.initialNativeForestOwner : scratch.queueSignalEntryOwner;
    auto* root = FindFrontierAttempt(engine, token);
    if (root == nullptr || !root->initialForestPublication ||
        (!root->continuationExecution && !IsInitialQueueRootForest(engine, *root)) ||
        root->initialForestCancellationSealed) return nullptr;
    if (root->initialQueueSignalAdmission != nullptr || IsInitialQueueRootForest(engine, *root) ||
        IsScheduleSourceNativeForest(engine, *root)) return root;
    const auto* seed = engine.ResolvePlayableService(root->nativeEntrySeedService);
    if (!root->nativeEntryForestRoot || seed == nullptr || seed->nativeEntryDependency == nullptr ||
        !MatchesPendingScheduleEntryParent(engine, *root, *seed) ||
        !MatchesNativeEntryDependency(engine, *seed->nativeEntryDependency, *seed)) return nullptr;
    return root;
}

bool ReserveInitialSourceAdmission(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::EnginePlayableServiceRow& service,
    std::uint64_t entryFrame,
    InitialSourceAdmission::Kind kind) noexcept {
    if (!scratch.initialForestPublication) return true;
    // A music target's original Source arms already share the transition
    // admission. Queue state and future programs retain their native owners.
    if (scratch.initialExternalAdmission.Valid())
        return !scratch.initialNativeForestOwner.Valid() && !scratch.queueSignalEntryOwner.Valid() &&
            scratch.storage.phase == harken::EngineFrontierAttemptPhase::Preparing;
    auto* root = ResolveInitialNativeQueueForest(engine, scratch);
    if (root == nullptr || !service.InvocationValid() ||
        (kind == InitialSourceAdmission::Kind::ScheduleSource &&
         ScheduleSourceNativeForestOwner(engine, scratch) != root) ||
        service.ticket == 0 || scratch.storage.generation == 0 ||
        scratch.storage.phase != harken::EngineFrontierAttemptPhase::Preparing) return false;
    const auto reference = PlayableServiceReference(service);
    auto* existing = FindInitialSourceAdmission(scratch, reference);
    if (existing != nullptr)
        return existing->kind == kind && existing->decision.Valid() && existing->entryFrame == entryFrame &&
            !existing->prepared.Valid() && !existing->committed.Valid();
    try {
        auto owned = std::make_unique<InitialSourceAdmission>(engine.config.maxArmsPerGroup, kind);
        owned->service = reference;
        owned->entryFrame = entryFrame;
        scratch.initialSourceAdmissions.push_back(std::move(owned));
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
    auto& owned = *scratch.initialSourceAdmissions.back();
    harken::DecisionReserveRequest request{};
    request.ticket.sequence = service.ticket;
    request.world = service.Invocation().worldGeneration;
    request.transport = engine.timelinePool.Epoch();
    request.expectedContinuationGeneration = scratch.storage.generation;
    request.sliceCount = 1;
    if (!engine.decisions.Reserve(request, &owned.decision)) return false;
    // The signal root already owns its coordinator. A descendant attempt owns
    // its own native entry; several Queue services may share that entry frame.
    if (!IsInitialQueueRootForest(engine, *root) &&
        (&scratch != root || root->nativeEntryForestRoot)) scratch.nativeEntryDomain = true;
    return true;
}

harken::EngineActionPlayScratch* InitialNativePlacementOwner(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept {
    auto* root = ResolveInitialNativeQueueForest(engine, scratch);
    return root != nullptr && root->initialNativePlacementPending &&
        IsInitialQueueRootForest(engine, *root) ? root : nullptr;
}

bool ResolveInitialSourceAdmission(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::EnginePlayableServiceRow& resource,
    harken::ParentAudioGroupRef* group, std::uint16_t* member, bool* routed) noexcept {
    if (group == nullptr || member == nullptr || routed == nullptr) return false;
    *routed = false;
    if (!scratch.initialForestPublication ||
        (!scratch.initialNativeForestOwner.Valid() && !scratch.queueSignalEntryOwner.Valid())) return true;
    auto* root = ResolveInitialNativeQueueForest(engine, scratch);
    if (root == nullptr || !resource.InvocationValid()) return false;
    auto* service = &resource;
    for (std::size_t depth = 0; depth < engine.playableServices.size(); ++depth) {
        // A nearer VC owns its original Source admission even when an outer
        // Queue remains in the real ancestry. Lifecycle membership is separate.
        if (service->variableControlInstance.Valid() || service->variableControlIndependentFrontier)
            return true;
        InitialSourceAdmission* native = nullptr;
        if (!VisitInitialScheduleAttempts(engine, *root, [&](auto& attempt) noexcept {
            auto* found = FindInitialSourceAdmission(attempt, PlayableServiceReference(*service));
            if (found == nullptr) return true;
            if (native != nullptr) return false;
            native = found;
            return true;
        })) return false;
        if (native != nullptr) {
            if (!native->decision.Valid() || native->prepared.Valid() || native->committed.Valid() ||
                native->memberCount >= native->members.size() || native->memberCount >= UINT16_MAX)
                return false;
            *group = {native->decision};
            *member = static_cast<std::uint16_t>(native->memberCount++);
            *routed = true;
            return true;
        }
        const auto boundary = root->initialQueueSignalAdmission != nullptr
            ? root->initialQueueSignalAdmission->service : root->nativeEntrySeedService;
        if (harken::Engine::SameSelectionServiceReference(PlayableServiceReference(*service), boundary)) return true;
        // A real nested Queue must have reserved its own admission before any
        // descendant Source is born; an outer signal is not a substitute.
        if (service->queueMode) return false;
        if (!service->parentService.Valid()) return true;
        auto* parent = engine.ResolvePlayableService(service->parentService);
        if (parent == nullptr || parent == service || parent->invocation != resource.invocation ||
            parent->invocationGeneration != resource.invocationGeneration) return false;
        service = parent;
    }
    return false;
}

bool MatchesInitialSourceAdmissionOwner(harken::Engine& engine,
    const harken::EngineActionPlayScratch& attempt, const InitialSourceAdmission& admission,
    const harken::EnginePlayableServiceRow& service) noexcept {
    if (!harken::Engine::SameSelectionServiceReference(admission.service, PlayableServiceReference(service))) return false;
    if (admission.kind == InitialSourceAdmission::Kind::QueueEntry)
        return service.queueMode && service.queueInstance.Valid();
    const auto* forest = ScheduleSourceNativeForestOwner(engine, attempt);
    if (forest == nullptr || forest->row == nullptr || !service.InvocationValid()) return false;
    const auto* ancestor = &service;
    for (std::size_t depth = 0; depth < engine.playableServices.size(); ++depth) {
        if (!ancestor->InvocationValid() || ancestor->invocation != forest->row->invocation ||
            ancestor->invocationGeneration != forest->row->invocationGeneration) return false;
        if (ancestor->queueMode || ancestor->variableControlInstance.Valid() ||
            ancestor->variableControlIndependentFrontier) return false;
        if (ancestor == forest->row) return true;
        if (!ancestor->parentService.Valid()) return false;
        ancestor = engine.ResolvePlayableService(ancestor->parentService);
        if (ancestor == nullptr) return false;
    }
    return false;
}

bool PrepareInitialSourceArmGroups(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept {
    return VisitInitialScheduleAttempts(engine, root, [&](auto& owner) noexcept {
        for (auto iterator = owner.initialSourceAdmissions.begin(); iterator != owner.initialSourceAdmissions.end();) {
            auto* native = iterator->get();
            if (native == nullptr) return false;
            if (native->kind != InitialSourceAdmission::Kind::ScheduleSource || native->memberCount != 0) {
                ++iterator;
                continue;
            }
            if (native->armGroup.Valid() || native->prepared.Valid() || native->committed.Valid() ||
                !engine.decisions.Cancel(native->decision) || !engine.decisions.ReclaimCancelled(native->decision)) return false;
            iterator = owner.initialSourceAdmissions.erase(iterator);
        }
        for (const auto& pointer : owner.initialSourceAdmissions) {
            if (pointer == nullptr) return false;
            auto& native = *pointer;
            auto* service = engine.ResolvePlayableService(native.service);
            if (service == nullptr || !MatchesInitialSourceAdmissionOwner(engine, owner, native, *service) ||
                !native.decision.Valid() || native.group.Exact() || native.prepared.Valid() ||
                native.committed.Valid() || native.memberCount > native.members.size()) return false;
            std::uint32_t count = 0;
            if (!VisitInitialScheduleAttempts(engine, root, [&](auto& attempt) noexcept {
                for (std::uint32_t index = 0; index < attempt.voiceStartCount; ++index) {
                    const auto token = attempt.voiceStarts[index].arm;
                    harken::TimelineArmObservation observed{};
                    if (!token.Valid() || !engine.timelineArms.Observe(token, &observed)) return false;
                    if (!SameCanonicalDecision(observed.parentGroup.decision, native.decision)) continue;
                    if (native.kind == InitialSourceAdmission::Kind::ScheduleSource) {
                        const auto& voice = attempt.voiceStarts[index];
                        const auto* source = engine.sourceTerminals.Resolve(voice.sourceTerminal);
                        if (source == nullptr || engine.ResolveSourceResourceOwner(source->resourceOwner) != service ||
                            source->render != voice.renderHandle || voice.renderHandle !=
                                ((static_cast<std::uint64_t>(token.renderGeneration) << 32u) | token.renderSlot)) return false;
                    }
                    if (observed.memberIndex >= native.memberCount ||
                        native.members[observed.memberIndex].Valid()) return false;
                    native.members[observed.memberIndex] = token;
                    ++count;
                }
                return attempt.row != nullptr && FreezeInitialQueuePrograms(engine, *attempt.row);
            }) || count != native.memberCount || count > UINT16_MAX ||
                !engine.armGroups.Reserve(native.decision, native.members.data(),
                    static_cast<std::uint16_t>(count), &native.armGroup)) return false;
        }
        return true;
    });
}

bool PrepareInitialSourcePages(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept {
    return VisitInitialScheduleAttempts(engine, root, [&](auto& owner) noexcept {
        for (const auto& pointer : owner.initialSourceAdmissions) {
            if (pointer == nullptr) return false;
            auto& native = *pointer;
            auto* service = engine.ResolvePlayableService(native.service);
            harken::ArmGroupSnapshot arms{};
            const auto count = native.memberCount;
            if (service == nullptr || !MatchesInitialSourceAdmissionOwner(engine, owner, native, *service) ||
                !native.decision.Valid() || native.group.Exact() || native.prepared.Valid() ||
                native.committed.Valid() || count > native.members.size() || count > UINT16_MAX ||
                !engine.armGroups.Capture(native.armGroup, &arms) ||
                !SameCanonicalDecision(arms.parent, native.decision) || arms.memberCount != count ||
                arms.ackedCount != 0 || arms.tombstonedCount != 0) return false;
            harken::ScheduleGroupSliceInput input{};
            input.executeFrame = native.entryFrame;
            input.decision = native.decision;
            input.members = native.members.data();
            input.memberCount = static_cast<std::uint16_t>(count);
            if (engine.timelinePool.PrepareScheduleGroupSlice(input, engine.timelineArms, &native.prepared) !=
                    harken::ScheduleGroupReserveStatus::Committed ||
                !engine.timelinePool.CommitPreparedScheduleGroupSlice(&native.prepared, &native.committed, true)) return false;
            auto& groups = engine.timelineGroupCaptureScratch;
            const auto groupCount = engine.timelinePool.CaptureLiveScheduleGroups(groups.data(), groups.size());
            if (groupCount > groups.size()) return false;
            for (std::size_t index = 0; index < groupCount; ++index) {
                const auto& actual = groups[index];
                if (!engine.timelinePool.MatchesCommittedScheduleGroupSlice(native.committed, actual.identity)) continue;
                if (native.group.Exact() || actual.identity.backing != harken::ScheduleGroupBacking::Page ||
                    !SameCanonicalDecision(actual.identity.decision, native.decision) ||
                    actual.identity.sliceIndex != input.sliceIndex || actual.memberCount != count ||
                    actual.sourceControlCount != 0 || (count != 0 && actual.members == nullptr)) return false;
                for (std::uint32_t member = 0; member < count; ++member)
                    if (!harken::Engine::SameOriginalSingleArm(actual.members[member], native.members[member])) return false;
                native.group = actual.identity;
            }
            if (!native.group.Exact()) return false;
        }
        return true;
    });
}

bool PrepareInitialSourceGroups(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept {
    return PrepareInitialSourceArmGroups(engine, root) &&
        PrepareInitialSourcePages(engine, root);
}

bool CanReleaseInitialSourceAdmissionOwners(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept {
    for (const auto& pointer : scratch.initialSourceAdmissions) {
        if (pointer == nullptr || !pointer->decisionCommitted || pointer->decisionCancelled || !pointer->initialBound ||
            pointer->prepared.Valid() || !pointer->committed.Valid() ||
            !engine.timelinePool.CanReleaseCommittedScheduleGroupSliceOwnership(pointer->committed)) return false;
        if (pointer->kind == InitialSourceAdmission::Kind::ScheduleSource) {
            harken::DecisionCommittedSnapshot decision{};
            const auto* service = engine.ResolvePlayableService(pointer->service);
            if (service == nullptr || service->ownerInstance == 0 || service->ownerEpoch == 0 ||
                pointer->decision.slot >= engine.decisionRetirements.size() ||
                engine.decisionRetirements[pointer->decision.slot].decision.Valid() ||
                !engine.decisions.CaptureCommitted(pointer->decision, &decision) ||
                decision.armGroup.slot != pointer->armGroup.slot ||
                decision.armGroup.generation != pointer->armGroup.generation ||
                decision.participantCount != pointer->memberCount) return false;
        }
    }
    return true;
}

bool ReleaseInitialSourceAdmissionOwners(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    if (!CanReleaseInitialSourceAdmissionOwners(engine, scratch)) return false;
    for (const auto& pointer : scratch.initialSourceAdmissions) {
        if (!engine.timelinePool.ReleaseCommittedScheduleGroupSliceOwnership(&pointer->committed)) return false;
        if (pointer->kind == InitialSourceAdmission::Kind::ScheduleSource) {
            // Source-only sides have no Queue/Variable owner after publication.
            // Preserve their actual arm receipts before the generic arm reclaimer.
            auto& retirement = engine.decisionRetirements[pointer->decision.slot];
            const auto* service = engine.ResolvePlayableService(pointer->service);
            retirement.decision = pointer->decision;
            retirement.group = pointer->armGroup;
            retirement.rootInstance = service->ownerInstance;
            retirement.rootScheduleEpoch = service->ownerEpoch;
            retirement.phase = harken::EngineDecisionOwnershipPhase::ActiveSource;
        }
    }
    scratch.initialSourceAdmissions.clear();
    return true;
}

harken::UnpublishedGroupArmCancellationStatus CancelUnpublishedInitialGroupSources(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    std::span<harken::CommittedScheduleGroupSlice*> originals,
    std::span<harken::UnpublishedGroupCancellationHold> groupStorage,
    std::span<harken::UnpublishedArmCancellationHold> armStorage,
    std::span<harken::EnginePreparedTimelineVoiceStart*> voices,
    std::span<harken::EngineActionPlayScratch::PreparedTimelineVoiceOwnerContext*> owners,
    std::span<const harken::TimelineArmTable::OriginalUnpublishedSourceDisposition*> sources) noexcept {
    using Status = harken::UnpublishedGroupArmCancellationStatus;
    if (originals.empty()) return Status::NotEligible;
    if (groupStorage.size() < originals.size() || voices.size() < armStorage.size() ||
        owners.size() < armStorage.size() || sources.size() < armStorage.size()) return Status::StorageTooSmall;
    if (!VisitInitialScheduleAttempts(engine, scratch, [&](auto& attempt) noexcept {
        ReleasePreparedTimelineVoiceProofs(attempt);
        return true;
    })) return Status::Busy;
    std::fill(voices.begin(), voices.end(), nullptr);
    std::fill(owners.begin(), owners.end(), nullptr);
    std::fill(sources.begin(), sources.end(), nullptr);
    harken::UnpublishedGroupArmCancellationProof proof;
    const auto status = engine.timelinePool.BeginUnpublishedGroupArmCancellation(
        originals, engine.timelineArms, groupStorage, armStorage, &proof);
    if (status != Status::Held) return status;
    const auto count = proof.OriginalArmCount();
    // Traverse only the original child-attempt ownership graph.
    for (std::size_t index = 0; index < count; ++index) {
        const auto arm = proof.OriginalArm(index);
        if (!VisitInitialScheduleAttempts(engine, scratch, [&](auto& attempt) noexcept {
            const auto find = [&](auto& starts, std::uint32_t size) noexcept {
                if (size > starts.size()) return false;
                for (std::uint32_t i = 0; i < size; ++i) {
                    auto& candidate = starts[i];
                    if (!harken::OriginalSourceSubmissionRegistry::SameToken(candidate.arm, arm)) continue;
                    if (voices[index] != nullptr || !candidate.armOwnershipHeld) return false;
                    voices[index] = &candidate;
                    for (const auto side : attempt.VoiceOwnerContextSides()) {
                        for (auto& owner : side) {
                            if (owner.token != &candidate) continue;
                            if (owners[index] != nullptr || owner.engine != &engine) return false;
                            owners[index] = &owner;
                        }
                    }
                }
                return true;
            };
            return find(attempt.voiceStarts, attempt.voiceStartCount) &&
                find(attempt.queueSuccessorVoiceStarts, attempt.queueSuccessorVoiceStartCount);
        }) || voices[index] == nullptr) return Status::Busy;
    }
    if (!VisitInitialScheduleAttempts(engine, scratch, [&](auto& attempt) noexcept {
        return CancelPreparedQueueCompletionBindings(engine, attempt);
    })) return Status::Busy;
    for (std::size_t index = count; index-- > 0;) {
        auto& voice = *voices[index];
        const bool disposed = owners[index] != nullptr
            ? CancelPreparedTimelineVoiceOwnerImpl(owners[index], &proof)
            : voice.prepared ? CancelPreparedTimelineVoiceStart(engine, &voice, &proof)
                             : RollbackCommittedTimelineVoiceStart(engine, &voice, &proof);
        if (!disposed) return Status::Busy;
        sources[index] = engine.originalSourceSubmissions.OriginalUnpublishedDisposition(voice.arm);
    }
    const auto finished = engine.timelinePool.FinishUnpublishedGroupArmCancellation(
        proof, {sources.data(), count});
    if (finished != Status::Consumed) return Status::Busy;
    // Native consumption is the sole permission to retire the original aliases.
    for (std::size_t index = 0; index < count; ++index) {
        auto& voice = *voices[index];
        assert(proof.ConsumedOriginalArm(voice.arm));
        voice.armOwnershipHeld = false;
        if (engine.voices.ReleaseObserved(voice.releaseObserver))
            (void)engine.ClearOriginalTimelineVoiceInstallIdentity(
                voice.renderHandle, voice.releaseObserver, voice.arm);
        voice = {};
        if (owners[index] != nullptr) owners[index]->committed = false;
    }
    return Status::Consumed;
}

harken::UnpublishedGroupArmCancellationStatus CancelUnpublishedActionGroupSources(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::EngineActionPlayScratch::PreparedActionResourceOwnerContext& resources) noexcept {
    using Status = harken::UnpublishedGroupArmCancellationStatus;
    if (resources.groupSlicesCommitted == 0) return Status::NotEligible;
    if (resources.groupSlicesCommitted > scratch.queueCommittedGroupSlices.size()) return Status::StorageTooSmall;
    std::array<harken::CommittedScheduleGroupSlice*, 2> originals{};
    std::array<harken::UnpublishedGroupCancellationHold, 2> groupStorage{};
    constexpr std::size_t kSourceCapacity = 2u * harken::kMaxKnownScheduleLeaves;
    std::array<harken::UnpublishedArmCancellationHold, kSourceCapacity> armStorage{};
    std::array<harken::EnginePreparedTimelineVoiceStart*, kSourceCapacity> voices{};
    std::array<harken::EngineActionPlayScratch::PreparedTimelineVoiceOwnerContext*, kSourceCapacity> owners{};
    std::array<const harken::TimelineArmTable::OriginalUnpublishedSourceDisposition*, kSourceCapacity> sources{};
    for (std::uint32_t index = 0; index < resources.groupSlicesCommitted; ++index)
        originals[index] = &scratch.queueCommittedGroupSlices[index];
    const auto result = CancelUnpublishedInitialGroupSources(engine, scratch,
        {originals.data(), resources.groupSlicesCommitted}, groupStorage, armStorage, voices, owners, sources);
    if (result == Status::Consumed) resources.groupSlicesCommitted = 0;
    return result;
}

bool CancelPreparedActionResourceOwnerImpl(void* opaque, bool preserveCanonicalResources) noexcept {
    auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedActionResourceOwnerContext*>(opaque);
    if (context == nullptr || context->engine == nullptr ||
        context->scratch == nullptr || context->row == nullptr) {
        return false;
    }
    auto& engine = *context->engine;
    auto& scratch = *context->scratch;
    auto& row = *context->row;
    bool resolved = true;
    if (scratch.queueTransactions.Valid()) {
        const bool cancelled = engine.timelinePool.CancelPreparedTransactionBatch(
            &scratch.queueTransactions);
        if (cancelled) context->transactionsCommitted = false;
        resolved = cancelled && resolved;
    } else {
        context->transactionsCommitted = false;
    }
    bool preparedSlicesResolved = true;
    for (std::uint32_t index = scratch.queueGroupSliceCount;
         index-- > context->groupSlicesCommitted;) {
        if (scratch.queueGroupSlices[index].Valid()) {
            preparedSlicesResolved =
                engine.timelinePool.CancelPreparedScheduleGroupSlice(
                    &scratch.queueGroupSlices[index]) &&
                preparedSlicesResolved;
        }
    }
    if (!preparedSlicesResolved) return false;
    const auto joint = CancelUnpublishedActionGroupSources(engine, scratch, *context);
    if (joint != harken::UnpublishedGroupArmCancellationStatus::NotEligible &&
        joint != harken::UnpublishedGroupArmCancellationStatus::Consumed) return false;
    while (context->groupSlicesCommitted != 0) {
        const std::uint32_t index = context->groupSlicesCommitted - 1u;
        if (!engine.timelinePool.RollbackCommittedScheduleGroupSlice(
                &scratch.queueCommittedGroupSlices[index])) {
            resolved = false;
            break;
        }
        --context->groupSlicesCommitted;
    }
    if (context->groupSlicesCommitted == 0 && preparedSlicesResolved) {
        scratch.queueGroupSliceCount = 0;
    }
    resolved = !context->transactionsCommitted &&
               scratch.queueGroupSliceCount == 0 &&
               preparedSlicesResolved && resolved;
    if (context->conditionalCommitted) {
        const bool initializing = context->preparedQueue != nullptr && context->preparedQueue->Valid();
        auto* bank = row.QueueFiling().queueSuccessorProgramBank;
        const bool withdrawn = !initializing && resolved &&
            joint == harken::UnpublishedGroupArmCancellationStatus::Consumed &&
            context->preparedQueue != nullptr && (scratch.queueFutureExecution ||
                (context->preparedQueue == &scratch.queueInstance && scratch.queueInstanceOwnerContext.committed)) &&
            bank && bank->chain.original.Valid() && engine.queueInstances.RollbackPrivateInitialConditional(
                bank->chain.original, engine.decisions, context->conditionalQueue, context->conditionalVersion,
                context->conditionalDecision);
        const bool retired = initializing
            ? engine.queueInstances.RollbackInitializingConditional(*context->preparedQueue,
                context->conditionalQueue, context->conditionalVersion, context->conditionalDecision)
            : withdrawn || engine.queueInstances.RetireConditionalForAbort(context->conditionalQueue,
                context->conditionalVersion, context->conditionalDecision);
        if (retired) {
            row.QueueFiling().queueConditional = {};
            context->conditionalCommitted = false;
        }
        resolved = retired && resolved;
    } else if (scratch.queueConditional.Valid()) {
        resolved = engine.queueInstances.CancelPreparedConditional(
                       &scratch.queueConditional) &&
                   resolved;
    }
    // A private child rolls back its queue instance in this same ledger pass.
    // Return the detached bank's own loan before the instance is released.
    if (auto* bank = row.HasFeatureArrays() ? row.QueueFiling().queueSuccessorProgramBank : nullptr;
        bank && bank->chain.original.Valid() && engine.QueueConditionalEnded(bank->chain.original)) {
        bank->chain.original.Release();
    }
    if (preserveCanonicalResources) {
        // Actual committed group ownership is retained by the parent.
    } else if (context->armGroupCommitted) {
        const bool cancelled =
            engine.armGroups.CancelBeforePublication(scratch.queueArmGroup);
        if (cancelled) {
            scratch.queueArmGroup = {};
            context->armGroupCommitted = false;
            if (scratch.queueFutureCanonicalCurrent != nullptr)
                scratch.queueFutureCanonicalCurrent->canonicalGroupExited = true;
        }
        resolved = cancelled && resolved;
    } else if (scratch.queueArmGroupPrepared) {
        const bool cancelled =
            engine.armGroups.CancelPrepared(scratch.queueArmGroup);
        if (cancelled) {
            scratch.queueArmGroupPrepared = false;
            scratch.queueArmGroup = {};
            if (scratch.queueFutureCanonicalCurrent != nullptr)
                scratch.queueFutureCanonicalCurrent->canonicalGroupExited = true;
        }
        resolved = cancelled && resolved;
    }
    if (context->queueInitialLaneArmGroupCommitted) {
        const bool cancelled = engine.armGroups.CancelBeforePublication(
            scratch.queueInitialLaneArmGroup);
        if (cancelled) {
            scratch.queueInitialLaneArmGroup = {};
            row.QueuePayload().queueInitialLaneArmGroup = {};
            context->queueInitialLaneArmGroupCommitted = false;
        }
        resolved = cancelled && resolved;
    } else if (scratch.queueInitialLaneArmGroupPrepared) {
        const bool cancelled = engine.armGroups.CancelPrepared(
            scratch.queueInitialLaneArmGroup);
        if (cancelled) {
            scratch.queueInitialLaneArmGroupPrepared = false;
            scratch.queueInitialLaneArmGroup = {};
            row.QueuePayload().queueInitialLaneArmGroup = {};
        }
        resolved = cancelled && resolved;
    }
    const std::uint64_t observed = engine.mixer.BlocksRendered();
    bool allArmsCancelled = true;
    for (std::uint32_t index = scratch.queueSourceControlArmCount;
         index-- > 0;) {
        const auto token = row.QueueFiling().queueTransitionGroupArms[index];
        const bool cancelled = index < context->sourceArmsCommitted
            ? DropTimelineArm(engine, token, observed)
            : engine.timelineArms.CancelPrepared(token);
        if (cancelled) row.QueueFiling().queueTransitionGroupArms[index] = {};
        allArmsCancelled = cancelled && allArmsCancelled;
        resolved = cancelled && resolved;
    }
    if (allArmsCancelled) {
        scratch.queueSourceControlArmCount = 0;
        if (row.HasFeatureArrays()) row.QueueFiling().queueSourceControlArmCount = 0;
        row.ClearQueueSourcePrograms();
        if (row.HasFeatureArrays()) row.QueuePayload().queueSourceArm = {};
        context->sourceArmsCommitted = 0;
    }
    if (preserveCanonicalResources) {
        // Transition and Bank follow the same actual committed Decision.
    } else if (context->transitionCommitted) {
        const bool cancelled = engine.transitionInstances.
            CancelBeforePublication(scratch.queueTransition);
        if (cancelled) {
            scratch.queueTransition = {};
            context->transitionCommitted = false;
            if (scratch.queueFutureCanonicalCurrent != nullptr)
                scratch.queueFutureCanonicalCurrent->canonicalTransitionExited = true;
        }
        resolved = cancelled && resolved;
    } else if (scratch.queueTransitionPrepared) {
        const bool cancelled = engine.transitionInstances.
            CancelPreparedAcquire(scratch.queueTransition);
        if (cancelled) {
            scratch.queueTransitionPrepared = false;
            scratch.queueTransition = {};
            if (scratch.queueFutureCanonicalCurrent != nullptr)
                scratch.queueFutureCanonicalCurrent->canonicalTransitionExited = true;
        }
        resolved = cancelled && resolved;
    }
    return resolved;
}

bool CancelPreparedActionResourceOwner(void* opaque) noexcept {
    auto* context = static_cast<harken::EngineActionPlayScratch::PreparedActionResourceOwnerContext*>(opaque);
    if (context != nullptr && context->scratch != nullptr &&
        context->scratch->queueFutureCanonicalCurrent != nullptr)
        return ExitCanonicalQueueChildResources(*context->engine, *context->scratch);
    return CancelPreparedActionResourceOwnerImpl(opaque, false);
}

#if defined(HARKEN_TEST_CORE_INJECTION)
bool ValidatePreparedActionFinalOwnerFault(void* opaque) noexcept {
    return opaque != nullptr;
}

bool CommitPreparedActionFinalOwnerFault(void* opaque,
                                         std::uint64_t) noexcept {
    auto* engine = static_cast<harken::Engine*>(opaque);
    if (engine == nullptr) return false;
    if (engine->forceActionFinalOwnerCommitFailureForTest) {
        if (engine->actionFinalOwnerCommitFailureSkipForTest != 0) {
            --engine->actionFinalOwnerCommitFailureSkipForTest;
            return true;
        }
        engine->forceActionFinalOwnerCommitFailureForTest = false;
        return false;
    }
    return true;
}

bool CancelPreparedActionFinalOwnerFault(void*) noexcept { return true; }
#endif

bool ValidatePreparedDirectSelectionOwner(void* opaque) noexcept {
    const auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedDirectSelectionOwnerContext*>(opaque);
    return context != nullptr && context->table != nullptr &&
        context->delta && context->table->Delta(context->delta).live;
}

bool CommitPreparedDirectSelectionOwner(void* opaque, std::uint64_t) noexcept {
    return ValidatePreparedDirectSelectionOwner(opaque);
}

bool CancelPreparedDirectSelectionOwner(void* opaque) noexcept {
    auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedDirectSelectionOwnerContext*>(opaque);
    if (context == nullptr || context->table == nullptr || !context->delta) return true;
    if (context->table->CancelDelta(context->delta) != harken::SelectionMemoryStatusV1::Ok)
        return false;
    context->delta = {};
    return true;
}

bool MatchesPendingScheduleEntryRecord(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& parent,
    const harken::EngineScheduleAggregateChild& record, bool cancellingOriginal) noexcept {
    if (!parent.InvocationValid() || !record.pendingEntry ||
        (record.content.kind != harken::PlayableKindV1::Container &&
         record.content.kind != harken::PlayableKindV1::Sound &&
         record.content.kind != harken::PlayableKindV1::Segment &&
         record.content.kind != harken::PlayableKindV1::Track) || record.service.Valid() ||
        record.lifecycleOwned || record.logicalComplete || record.resourcesReleased ||
        !record.naturalClipDeadline.Empty()) return false;
    const auto actual = engine.playableInstances.Classify(parent.ownerInstance);
    if (!actual.live || (actual.scheduleEpoch != parent.ownerEpoch && !cancellingOriginal)) return false;
    if (parent.scheduleAggregate != nullptr) {
        if (!parent.scheduleAggregate->committed ||
            (actual.kind != harken::PlayableKind::Track && actual.kind != harken::PlayableKind::Segment &&
             !(actual.kind == harken::PlayableKind::Container && parent.scheduleAggregate->musicTree) &&
             !(actual.kind == harken::PlayableKind::Container && parent.scheduleAggregate->ordinary != nullptr &&
               (parent.scheduleAggregate->ordinary->mode == static_cast<std::uint8_t>(harken::ContainerModeV1::Random) ||
                parent.scheduleAggregate->ordinary->mode == static_cast<std::uint8_t>(harken::ContainerModeV1::Sequence))))) return false;
        return !parent.scheduleAggregate->VisitChildren([&](const auto& owned) noexcept {
            return &owned != &record;
        });
    }
    harken::ContainerPlaybackRow playback{};
    return actual.kind == harken::PlayableKind::Container &&
        (parent.scheduleTerminalChild.get() == &record ||
         (parent.ordinaryChildHandoff && &parent.ordinaryChildHandoff->entry == &record)) && !parent.actionPrepared &&
        parent.ordinaryLifecycleOwned && !parent.queueMode && !parent.variableControlInstance.Valid() &&
        engine.containerPlayback.Capture(parent.ownerInstance, &playback) &&
        playback.expectedScheduleEpoch == parent.ownerEpoch &&
        (playback.mode == static_cast<std::uint8_t>(harken::ContainerModeV1::Random) ||
         playback.mode == static_cast<std::uint8_t>(harken::ContainerModeV1::Sequence));
}

bool MatchesPendingScheduleEntryParent(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch,
    const harken::EnginePlayableServiceRow& parent) noexcept {
    // Stop invalidates the parent's playback epoch before returning a private successor.
    // Only its original attempt may unwind against that retired epoch.
    const bool cancellingOriginal = parent.phase == harken::EnginePlayableStartPhase::Cancelling &&
        scratch.storage.phase == harken::EngineFrontierAttemptPhase::CancelPending &&
        FindFrontierAttempt(engine, scratch.continuationScheduleAttempt) == &scratch &&
        scratch.continuationService.owner == parent.ownerInstance &&
        scratch.continuationService.epoch == parent.ownerEpoch;
    return scratch.pendingScheduleChild != nullptr &&
        engine.ResolvePlayableService(scratch.continuationService) == &parent &&
        engine.playablePartitions.Owns(scratch.continuationPartition, parent.identity) &&
        scratch.continuationPartition.slot == parent.partition.slot &&
        scratch.continuationPartition.generation == parent.partition.generation &&
        MatchesPendingScheduleEntryRecord(engine, parent, *scratch.pendingScheduleChild, cancellingOriginal);
}

bool ValidatePreparedDirectExposureOwner(void* opaque) noexcept {
    const auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedDirectExposureOwnerContext*>(opaque);
    if (context == nullptr || context->engine == nullptr || context->scratch == nullptr) return false;
    if (!context->scratch->continuationExecution) return true;
    const auto& scratch = *context->scratch;
    auto& engine = *context->engine;
    const auto& parent = scratch.continuationParentSnapshot;
    const auto* service = engine.ResolvePlayableService(scratch.continuationService);
    const bool pendingSchedule = scratch.pendingScheduleChild != nullptr;
    if (pendingSchedule && (service == nullptr ||
        !MatchesPendingScheduleEntryParent(engine, scratch, *service) ||
        service->phase == harken::EnginePlayableStartPhase::Cancelling ||
        service->pendingCancellationIntent != 0)) return false;
    const auto current = engine.playableInstances.Classify(
        pendingSchedule ? scratch.continuationService.owner : parent.instance);
    return current.live && current.scheduleEpoch ==
        (pendingSchedule ? scratch.continuationService.epoch : parent.expectedScheduleEpoch) &&
        service != nullptr && service->InvocationValid() &&
        engine.playablePartitions.Owns(scratch.continuationPartition, scratch.continuationService.token) &&
        engine.timelinePool.Epoch() == scratch.continuationTransportEpoch &&
        scratch.continuationOrder.executeFrame >= engine.timelinePool.PublishCutoffFrame() &&
        engine.mixer.BlocksRendered() <= scratch.continuationOrder.executeFrame / engine.config.blockFrames &&
        ValidatePreparedAuthorityOwner(&context->scratch->authorityOwnerContext);
}

bool CommitPreparedDirectExposureOwner(void* opaque, std::uint64_t) noexcept {
    if (!ValidatePreparedDirectExposureOwner(opaque)) return false;
    auto& context = *static_cast<harken::EngineActionPlayScratch::PreparedDirectExposureOwnerContext*>(opaque);
    return !context.scratch->frontierSignal.Valid() ||
        context.engine->queueInstances.CommitPreparedSignalAdvance(&context.scratch->frontierSignal);
}

bool CompletedPrivateVcArmRetirement(const harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept {
    const auto& storage = scratch.storage;
    if (storage.initialVcUnboundRetirementConsumed) {
        if (storage.retiredInitialVcAttemptGeneration != storage.generation ||
            storage.retiredInitialVcArmCount != 2) return false;
        for (std::uint32_t i = 0; i < storage.retiredInitialVcArmCount; ++i) {
            harken::ArmState state{};
            if (engine.timelineArms.State(storage.retiredInitialVcArms[i], &state)) return false;
        }
        return true;
    }
    return storage.retiredInitialVcAttemptGeneration == storage.generation &&
        storage.retiredInitialVcArmCount != 0 && storage.initialVcRetirementDecisionsOpen &&
        storage.initialVcRetirementEntry == scratch.frontierDescriptor.entry &&
        storage.initialVcRetirementPrimary == scratch.frontierDescriptor.primary &&
        engine.decisions.IsOpen(scratch.frontierCoordinator);
}

bool CancelInitialSourceAdmissions(harken::Engine&, harken::EngineActionPlayScratch&) noexcept;

bool CancelInstalledPrivateInitialNativeForest(harken::Engine&, harken::EngineActionPlayScratch&) noexcept;

bool CancelNativeEntryForestAdmissions(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    auto* root = scratch.initialNativeForestOwner.Valid()
        ? FindFrontierAttempt(engine, scratch.initialNativeForestOwner) : &scratch;
    if (root == nullptr) return false;
    const bool ordinarySchedule = !scratch.initialNativeForestOwner.Valid() &&
        !root->queueSignalEntryOwner.Valid() && !root->nativeEntryForestRoot &&
        !root->nativeEntrySeedService.Valid() && root->initialQueueSignalAdmission == nullptr;
    if (!root->initialForestPublication || ordinarySchedule)
        return CancelInitialSourceAdmissions(engine, scratch);
    if (!root->initialForestCancellationSealed ||
        (root->initialNativePlacementPending && root->initialNativeSourcesPublished &&
         !CancelInstalledPrivateInitialNativeForest(engine, *root)) ||
        !CancelInitialQueueSignalAdmission(engine, *root)) return false;
    return VisitPrivateInitialForest(engine, *root, [&](auto& attempt) noexcept {
        return attempt.initialForestCancellationSealed && CancelInitialSourceAdmissions(engine, attempt);
    });
}

bool RollbackInitialNativeSideDecisions(harken::Engine&, harken::EngineActionPlayScratch&) noexcept;

bool ReleaseInitialNativeSideLifetimes(harken::Engine&, harken::EngineActionPlayScratch&) noexcept;

bool CancelInitialSourceAdmissions(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    if (scratch.initialSourceAdmissions.empty()) return true;
    const auto forestOwner = scratch.initialNativeForestOwner.Valid()
        ? scratch.initialNativeForestOwner : scratch.queueSignalEntryOwner;
    auto* root = FindFrontierAttempt(engine, forestOwner);
    if (root == nullptr || !root->initialForestPublication ||
        (!root->continuationExecution && !IsInitialQueueRootForest(engine, *root))) return false;
    if (scratch.queueTransactions.Valid() &&
        !engine.timelinePool.CancelPreparedTransactionBatch(&scratch.queueTransactions)) return false;
    if (!RollbackInitialNativeSideDecisions(engine, scratch)) return false;
    if (engine.decisions.ResolveFrontierActivation(scratch.frontierCoordinator) != nullptr &&
        !ReleaseInitialFrontierBindings(engine, scratch.frontierDescriptor.entry, 0, &scratch, nullptr)) return false;
    if (!ReleaseInitialNativeSideLifetimes(engine, scratch)) return false;
    for (std::size_t index = scratch.initialSourceAdmissions.size(); index-- > 0;) {
        auto& native = *scratch.initialSourceAdmissions[index];
        if (native.group.Exact()) {
            harken::SchedulePageGroupView group{};
            if (!engine.timelinePool.ResolveScheduleGroupSliceProducer(native.group, &group)) return false;
            if (group.frontier != nullptr && group.frontier->Valid() &&
                !engine.timelinePool.DetachScheduleGroupFrontier(native.group, 0)) return false;
            native.initialBound = false;
        }
        if (native.prepared.Valid() &&
            !engine.timelinePool.CancelPreparedScheduleGroupSlice(&native.prepared)) return false;
        if (native.committed.Valid()) {
            std::array<harken::CommittedScheduleGroupSlice*, 1> originals{&native.committed};
            if (CancelUnpublishedInitialGroupSources(engine, *root, originals, native.cancellationGroups,
                    native.cancellationArms, native.voices, native.owners, native.sources) !=
                    harken::UnpublishedGroupArmCancellationStatus::Consumed) return false;
        }
        // The original held page was consumed. A partial later retry must not
        // resolve its retired identity or touch a reused page-group slot.
        native.group = {};
        native.initialBound = false;
        if (root->initialNativePlacementPending && root->initialNativeSourcesPublished) {
            if (!ReclaimCompletedDecisionGroup(engine, native.armGroup, engine.mixer.BlocksRendered())) return false;
        } else if (native.armGroup.Valid() && !engine.armGroups.CancelBeforePublication(native.armGroup)) return false;
        native.armGroup = {};
        if (native.decision.Valid()) {
            if (!native.decisionCancelled) {
                if (!engine.decisions.Cancel(native.decision)) return false;
                native.decisionCancelled = true;
            }
            if (!engine.decisions.ReclaimCancelled(native.decision)) return false;
            native.decision = {};
            native.decisionCancelled = false;
        }
    }
    scratch.initialSourceAdmissions.clear();
    return true;
}

bool RollbackInitialNativeSideDecisions(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    if (scratch.initialFrontierSideCount > scratch.storage.initialFrontierSides.size()) return false;
    for (std::uint32_t index = 0; index < scratch.initialFrontierSideCount; ++index) {
        const auto& side = scratch.storage.initialFrontierSides[index];
        harken::DecisionCommittedSnapshot committed{};
        if (!engine.decisions.CaptureCommitted(side.decision, &committed)) continue;
        auto* service = engine.ResolvePlayableService(side.service);
        harken::SchedulePageGroupView group{};
        if (service == nullptr || !engine.timelinePool.ResolveScheduleGroupSliceProducer(side.group, &group) ||
            group.frontier == nullptr || !(group.frontier->entry == scratch.frontierDescriptor.entry) ||
            !engine.decisions.CanRollbackPreparedFrontierDecision(side.decision,
                scratch.frontierCoordinator, group.frontier)) return false;
        bool* originalCommitted = nullptr;
        auto* signal = scratch.initialQueueSignalAdmission.get();
        if (signal != nullptr && SameCanonicalDecision(signal->decision, side.decision))
            originalCommitted = &signal->decisionCommitted;
        for (const auto& pointer : scratch.initialSourceAdmissions) {
            if (pointer == nullptr) return false;
            if (!SameCanonicalDecision(pointer->decision, side.decision)) continue;
            if (originalCommitted != nullptr) return false;
            originalCommitted = &pointer->decisionCommitted;
        }
        if (originalCommitted == nullptr) {
            if (SameCanonicalDecision(service->variableControlDiscreteDecision, side.decision))
                originalCommitted = &service->variableControlDiscreteDecisionCommitted;
            else if (SameCanonicalDecision(service->variableControlContinuousDecision, side.decision))
                originalCommitted = &service->variableControlContinuousDecisionCommitted;
            else return false;
        }
        if (!*originalCommitted || !engine.decisions.RollbackPreparedFrontierDecision(
                side.decision, scratch.frontierCoordinator, group.frontier)) return false;
        *originalCommitted = false;
    }
    return true;
}

bool ReleaseInitialNativeSideLifetimes(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    for (std::uint32_t index = 0; index < scratch.initialFrontierSideCount; ++index) {
        const auto& side = scratch.storage.initialFrontierSides[index];
        auto* service = engine.ResolvePlayableService(side.service);
        if (service == nullptr) return false;
        // The signal side belongs to the outer Queue service, whose own
        // lifetime may name an older entry. Return only this entry's loans.
        if (!(service->frontierLifetimeEntry == scratch.frontierDescriptor.entry)) continue;
        if (!service->frontierLifetimePin.Release()) return false;
        service->frontierLifetimeEntry = {};
    }
    return true;
}

bool CancelInitialQueueSignalAdmission(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    auto* owned = scratch.initialQueueSignalAdmission.get();
    if (owned == nullptr) return true;
    if (!RollbackInitialNativeSideDecisions(engine, scratch)) return false;
    if (scratch.queueTransactions.Valid() &&
        !engine.timelinePool.CancelPreparedTransactionBatch(&scratch.queueTransactions)) return false;
    if (owned->decisionCommitted) {
        harken::SchedulePageGroupView group{};
        if (!engine.timelinePool.ResolveScheduleGroupSliceProducer(owned->group, &group) ||
            group.frontier == nullptr || !engine.decisions.RollbackPreparedFrontierDecision(
                owned->decision, scratch.frontierCoordinator, group.frontier)) return false;
        owned->decisionCommitted = false;
    }
    if (!owned->signalBound && owned->group.Exact()) {
        harken::SchedulePageGroupView group{};
        if (!engine.timelinePool.ResolveScheduleGroupSliceProducer(owned->group, &group)) return false;
        if (group.frontier != nullptr && group.frontier->Valid() &&
            !engine.timelinePool.DetachScheduleGroupFrontier(owned->group, 0)) return false;
    }
    if (engine.decisions.ResolveFrontierActivation(scratch.frontierCoordinator) != nullptr &&
        !ReleaseInitialFrontierBindings(engine, scratch.frontierDescriptor.entry, 0, &scratch, nullptr))
        return false;
    if (!ReleaseInitialNativeSideLifetimes(engine, scratch)) return false;
    if (owned->prepared.Valid() &&
        !engine.timelinePool.CancelPreparedScheduleGroupSlice(&owned->prepared)) return false;
    if (owned->committed.Valid()) {
        std::array<harken::CommittedScheduleGroupSlice*, 1> originals{&owned->committed};
        if (CancelUnpublishedInitialGroupSources(engine, scratch, originals, owned->cancellationGroups,
                owned->cancellationArms, owned->voices, owned->owners, owned->sources) !=
                harken::UnpublishedGroupArmCancellationStatus::Consumed) return false;
    }
    owned->group = {};
    owned->signalBound = false;
    if (owned->armGroup.Valid() && !engine.armGroups.CancelBeforePublication(owned->armGroup)) return false;
    owned->armGroup = {};
    if (owned->decision.Valid()) {
        if (!owned->decisionCancelled) {
            if (!engine.decisions.Cancel(owned->decision)) return false;
            owned->decisionCancelled = true;
        }
        if (!engine.decisions.ReclaimCancelled(owned->decision)) return false;
        owned->decision = {};
        owned->decisionCancelled = false;
    }
    scratch.initialQueueSignalAdmission.reset();
    return true;
}

bool CancelPreparedDirectExposureOwnerImpl(
    void* opaque, bool preserveCommittedCoordinator) noexcept {
    if (opaque == nullptr) return false;
    auto& context = *static_cast<harken::EngineActionPlayScratch::
        PreparedDirectExposureOwnerContext*>(opaque);
    if (context.engine == nullptr || context.scratch == nullptr) return false;
    auto& scratch = *context.scratch;
    auto& engine = *context.engine;
    if (scratch.queueCurrentStartTransactions.Valid() &&
        !engine.timelinePool.CancelPreparedTransactionBatch(&scratch.queueCurrentStartTransactions)) return false;
    while (!scratch.queueCurrentDeferredStarts.empty()) {
        auto& post = scratch.queueCurrentDeferredStarts.back();
        if (post.Valid() && !engine.timelinePlanner.AbandonPreparedDeferredPlay(&post)) return false;
        scratch.queueCurrentDeferredStarts.pop_back();
    }
    if (!SealNativeEntryPrivateOwner(engine, scratch) ||
        !CancelInitialQueueSignalAdmission(engine, scratch) ||
        !CancelNativeEntryForestAdmissions(engine, scratch)) return false;
    const auto* activation = engine.decisions.ResolveFrontierActivation(scratch.frontierCoordinator);
    const bool armsRetired = CompletedPrivateVcArmRetirement(engine, scratch);
    if (scratch.initialForestPublication && scratch.frontierDescriptor.entry.Valid()) {
        for (auto& owned : engine.initialFrontierArmPins) {
            if (!owned.pin.Valid() || !(owned.entry == scratch.frontierDescriptor.entry)) continue;
            if (!owned.pin.Release(0)) return false;
            owned.arm = {};
            owned.entry = {};
        }
    }
    if (activation != nullptr && !armsRetired && !engine.decisions.CanRollbackPreparedFrontierDecision(
            scratch.frontierCoordinator, scratch.frontierCoordinator)) {
        return false;
    }
    if (scratch.frontierArmPin.Valid() && !scratch.frontierArmPin.Release(0)) {
        return false;
    }
    if (scratch.frontierDescriptor.entry.Valid() &&
        engine.timelinePool.HasFrontierOwnerOperations(scratch.frontierDescriptor.entry.owner,
            scratch.frontierCoordinator) &&
        !engine.timelinePool.DetachScheduleGroupFrontier(scratch.frontierDescriptor.primary, 0)) {
        return false;
    }
    if (!scratch.queueSignalEntryOwner.Valid() && scratch.row != nullptr &&
        scratch.row->nativeEntryDependency != nullptr) {
        scratch.row->nativeEntryDependency->entryBound = false;
        if (!ReleaseNativeEntryDependency(*scratch.row, engine.mixer.BlocksRendered())) return false;
    }
    if (scratch.frontierSignal.Valid() &&
        !engine.queueInstances.CancelPreparedSignalAdvance(&scratch.frontierSignal)) {
        return false;
    }
    if (scratch.frontierCoordinator.Valid() &&
        !preserveCommittedCoordinator) {
        const auto* activation = engine.decisions.ResolveFrontierActivation(scratch.frontierCoordinator);
        if (activation != nullptr && !armsRetired && !engine.decisions.RollbackPreparedFrontierDecision(
                scratch.frontierCoordinator, scratch.frontierCoordinator)) {
            return false;
        }
        if (activation != nullptr &&
            !engine.variables.CancelPreparedFrontierEntryReadUse(activation->Descriptor().entry)) {
            return false;
        }
        if (activation != nullptr &&
            !engine.decisions.CancelPreparedFrontierActivation(scratch.frontierCoordinator)) {
            return false;
        }
    }
    if (scratch.directCommandsReserved) {
        engine.commands.CancelReservedBatch(&scratch.directCommandReservation);
        scratch.directCommandsReserved = false;
    }
    if (scratch.queueTransactions.Valid() &&
        !engine.timelinePool.CancelPreparedTransactionBatch(&scratch.queueTransactions)) {
        return false;
    }
    if (scratch.frontierPreparedPrimary.Valid() &&
        !engine.timelinePool.CancelPreparedScheduleGroupSlice(&scratch.frontierPreparedPrimary)) {
        return false;
    }
    if (scratch.frontierPrimary.Valid() &&
        !engine.timelinePool.RollbackCommittedScheduleGroupSlice(&scratch.frontierPrimary)) {
        return false;
    }
    if (scratch.frontierCoordinatorGroup.Valid()) {
        if (!engine.armGroups.CancelBeforePublication(scratch.frontierCoordinatorGroup)) {
            return false;
        }
        scratch.frontierCoordinatorGroup = {};
    }
    if (scratch.frontierCoordinator.Valid() &&
        !preserveCommittedCoordinator) {
        if (!scratch.frontierCoordinatorCancelled) {
            if (!engine.decisions.Cancel(scratch.frontierCoordinator)) {
                return false;
            }
            scratch.frontierCoordinatorCancelled = true;
        }
        if (!engine.decisions.ReclaimCancelled(scratch.frontierCoordinator)) {
            return false;
        }
        scratch.frontierCoordinator = {};
        scratch.frontierCoordinatorCancelled = false;
    }
    if (scratch.continuationParentLinked) {
        harken::PreparedPlayableInstance* childToken =
            scratch.instance.Handle() == scratch.continuationChildRoot ? &scratch.instance : nullptr;
        for (std::uint32_t index = 0; childToken == nullptr &&
                index < scratch.playableTreeExecutor.InstanceReservationCount(); ++index) {
            if (scratch.playableTreeExecutor.PreparedInstanceHandle(index) == scratch.continuationChildRoot) {
                childToken = scratch.playableTreeExecutor.PreparedInstanceToken(index);
                break;
            }
        }
        const bool pendingSchedule = scratch.pendingScheduleChild != nullptr;
        if (childToken == nullptr || !engine.playableInstances.WithdrawUnpublishedParentLink(
                *childToken, pendingSchedule ? scratch.continuationService.owner : scratch.continuationParentSnapshot.instance,
                pendingSchedule ? scratch.continuationService.epoch : scratch.continuationParentSnapshot.expectedScheduleEpoch))
            return false;
        if (!pendingSchedule && !engine.containerPlayback.Restore(scratch.continuationParentSnapshot)) return false;
        scratch.continuationParentLinked = false;
    }
    if (!CancelPreparedQueueCompletionBindings(engine, scratch)) {
        return false;
    }
    return true;
}

bool CancelPreparedDirectExposureOwner(void* opaque) noexcept {
    return CancelPreparedDirectExposureOwnerImpl(opaque, false);
}

bool MatchesPrivateInitialVcPageBatchProof(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch, harken::LogicCommitSequence sequence) noexcept {
    const auto& held = scratch.privateInitialVcPageCohort;
    const auto& scope = held.pageTransferScope;
    if (!held.pageBatchSelected || !held.pageTransferRequired || held.pageBatchConsumed ||
        held.backing != harken::EngineActionPlayScratch::PrivateInitialVcPageCohort::Backing::Page ||
        scratch.row == nullptr || sequence == 0 || scope.sequence != sequence ||
        scope.attemptGeneration != scratch.storage.generation ||
        held.attemptGeneration != scratch.storage.generation ||
        held.frame != scratch.row->startFrame || scope.world != scratch.row->Invocation().worldGeneration ||
        held.pageBatchWorld != scope.world || scope.cohortRoot != scratch.row->Invocation().actionFiring ||
        held.cohortRoot != scope.cohortRoot || held.pageBatchTransport != engine.timelinePool.Epoch()) return false;
    return held.pageBatchTransferProof.MatchesOriginalScope(scratch.queueTransactions, scope,
        held.pageBatchOriginalEvents, held.pageBatchPlannedBindings);
}

bool ValidatePrivateInitialVcPageBatch(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept {
    const auto& held = scratch.privateInitialVcPageCohort;
    if (!held.pageBatchSelected) return !held.pageTransferRequired;
    return !held.pageBatchBindingsStarted && held.sequence != 0 &&
        MatchesPrivateInitialVcPageBatchProof(engine, scratch, held.sequence);
}

bool ValidatePrivateInitialVcPageTransfer(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept {
    const auto& held = scratch.privateInitialVcPageCohort;
    if (!held.pageTransferRequired) return true;
    if (held.backing != harken::EngineActionPlayScratch::PrivateInitialVcPageCohort::Backing::Page ||
        scratch.row == nullptr || held.sequence == 0 || held.attemptGeneration != scratch.storage.generation ||
        held.frame != scratch.row->startFrame || held.pageTransferScope.cohortRoot != held.cohortRoot ||
        held.cohortRoot != scratch.row->Invocation().actionFiring ||
        held.pageTransferScope.sequence != held.sequence ||
        held.pageTransferScope.world != scratch.row->Invocation().worldGeneration ||
        held.pageTransferScope.attemptGeneration != scratch.storage.generation) return false;
    harken::ScheduleGroupSliceInput primary{};
    primary.executeFrame = held.frame;
    primary.decision = held.coordinator;
    for (std::size_t position = 0; position < held.pageTransferProofs.size(); ++position) {
        const auto& original = position < 2 ? held.sides[position] : scratch.frontierPreparedPrimary;
        const auto& input = position < 2 ? held.descriptors[position] : primary;
        harken::ScheduleGroupSliceIdentity prospective{};
        if (!original.CaptureProspectiveIdentity(&prospective) ||
            !(prospective == held.pageProspectiveIdentities[position]) ||
            prospective.transportEpoch != engine.timelinePool.Epoch() ||
            !held.pageTransferProofs[position].MatchesOriginalScope(original, held.pageTransferScope,
                input, engine.timelineArms)) return false;
    }
    return true;
}

bool MatchesPrivateImmediateEntryReceiver(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, bool requireAssociation) noexcept {
    const auto& receiver = row.privateImmediateEntry;
    const auto capacity = receiver.results.size();
    return row.identity.slot < engine.playableServices.size() &&
        capacity != 0 && receiver.shape.cells == receiver.results.data() &&
        receiver.shape.capacity == capacity && receiver.shape.count <= capacity &&
        (!receiver.projectionReceived || (receiver.terminal.cells == receiver.shape.cells &&
            receiver.terminal.capacity == capacity && receiver.terminal.count == receiver.shape.count &&
            receiver.terminal.coordinator == receiver.shape.coordinator)) &&
        receiver.Valid() && row.InvocationValid() && receiver.service == row.identity &&
        receiver.partition.slot == row.partition.slot &&
        receiver.partition.generation == row.partition.generation &&
        receiver.invocationGeneration == row.invocationGeneration &&
        row.BelongsToImmediateCohort(receiver.root) &&
        receiver.entry.owner.child == row.ownerInstance &&
        receiver.entry.owner.childEpoch == row.ownerEpoch &&
        receiver.entry.owner.invocation == row.rootInstance &&
        receiver.entry.owner.serviceSlot == row.identity.slot &&
        receiver.entry.owner.serviceGeneration == row.identity.generation &&
        engine.ResolvePlayableService(receiver.service, row.ownerInstance, row.ownerEpoch) == &row &&
        (!requireAssociation || engine.immediateActionLane.MatchesPrivateEntryAssociation(
            receiver.lane, receiver.root, receiver.ordinal, receiver.entry));
}

bool PrivateImmediateEntryStopPending(const harken::EnginePlayableServiceRow& row) noexcept {
    return row.privateImmediateEntry.Valid() && !row.privateImmediateEntry.commonPinsRetired &&
        row.pendingCancellationIntent == 1u;
}

bool MonitorSourceFinishedIndependently(harken::Engine& engine,
    harken::PlayableInstanceHandle instance) noexcept {
    const auto slot = engine.playableInstances.SourceRetirementSlot(instance);
    const auto* source = engine.sourceTerminals.At(slot);
    if (source == nullptr || !source->occupied || source->leaf != instance) return false;
    harken::SourceTerminalPayload payload{};
    if (!engine.sourceTerminals.Capture({slot, source->generation},
            engine.mixer.BlocksRendered(), &payload)) return false;
    return payload.kind == harken::SourceTerminalKind::Natural || harken::SourceFailureResult(payload.kind) != VN_OK;
}

const harken::MonitorControlCause* MonitorCauseForInstance(harken::Engine& engine,
    harken::PlayableInstanceHandle instance, const harken::MonitorControlCause& cause) noexcept {
    return MonitorSourceFinishedIndependently(engine, instance) ? nullptr : &cause;
}

void WakePlayableServiceTree(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& root) noexcept {
    if (root.IsStandaloneSound()) {
        if (auto* row = engine.ResolvePlayableService(root.identity, root.ownerInstance, root.ownerEpoch);
            row == &root) {
            engine.SetPlayableServiceNeedsWork(*row, true);
            return;
        }
    }
    // Control must also reach descendants without an active render voice.
    for (std::uint32_t cursor = 0; auto* row = engine.NextOccupiedPlayableService(&cursor);)
        if (row == &root || IsPlayableServiceDescendant(engine, *row, root))
            engine.SetPlayableServiceNeedsWork(*row, true);
}

void RecordPlayableControlTree(harken::Engine& engine,
    harken::PlayableInstanceHandle root, const harken::MonitorControlCause& cause) noexcept {
    engine.playableInstances.VisitPublishedSubtree(root, [&](auto instance) {
        if (!MonitorSourceFinishedIndependently(engine, instance))
            engine.playableInstances.RecordControlCause(instance, cause);
    });
}

void RecordServiceControlCause(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, const harken::MonitorControlCause& cause) noexcept {
    RecordPlayableControlTree(engine, row.rootInstance, cause);
    const auto savedTarget = engine.playableInstances.Classify(row.pendingControlTarget);
    if (savedTarget.live && savedTarget.scheduleEpoch == row.pendingControlTargetEpoch)
        RecordPlayableControlTree(engine, row.pendingControlTarget, cause);
    if (!row.parentService.Valid() && row.InvocationValid()) {
        const auto& invocation = row.Invocation();
        const auto outer = engine.playableInstances.Classify(invocation.variableControlOuterRootInstance);
        if (outer.live && outer.scheduleEpoch == invocation.variableControlOuterRootEpoch)
            RecordPlayableControlTree(engine, invocation.variableControlOuterRootInstance, cause);
    }
}

bool CaptureServiceControlCause(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, harken::MonitorControlCause* out) noexcept {
    const auto* member = &row;
    for (std::size_t depth = 0; member != nullptr && depth < engine.playableServices.size(); ++depth) {
        if (member->pendingCancellationIntent != 0 || member->pendingRegisteredStopCapture) {
            *out = member->pendingControlCause;
            return true;
        }
        if (engine.playableInstances.CaptureControlCause(member->rootInstance, out)) return true;
        member = engine.ResolvePlayableService(member->parentService);
    }
    return false;
}

void RecordPreparedControlCause(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, const harken::MonitorControlCause& cause) noexcept {
    if (scratch.playableTreeExecutor.PublishedOwnershipTransferred()) return;
    if (!scratch.cancellationCauseAccepted) {
        scratch.cancellationCause = cause;
        scratch.cancellationCauseAccepted = true;
    }
    const auto& executor = scratch.playableTreeExecutor;
    for (std::size_t index = 0; index < executor.PreparedInstanceCensusCount(); ++index) {
        const auto* token = executor.PreparedInstanceCensusToken(index);
        if (token == nullptr || (!engine.playableInstances.OwnsPrepared(*token) &&
            !engine.playableInstances.ValidateStamp(token->Handle(), token->ScheduleEpoch()))) continue;
        if (!MonitorSourceFinishedIndependently(engine, token->Handle()))
            engine.playableInstances.RecordControlCause(token->Handle(), scratch.cancellationCause);
    }
}

void MarkObservedPlayableVoiceTerminating(harken::Engine& engine, VnVoiceHandle render,
    const harken::MonitorControlCause& cause) noexcept {
    bool recordCause = true;
    for (std::uint32_t slot = 0; slot < engine.sourceTerminals.Capacity(); ++slot) {
        const auto* source = engine.sourceTerminals.At(slot);
        if (source->occupied && source->render == render) {
            recordCause = !MonitorSourceFinishedIndependently(engine, source->leaf);
            break;
        }
    }
    engine.ledger.MarkTerminating(render, cause, recordCause);
}

bool ServicePrivateImmediateEntryVoiceStops(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept {
    if (!PrivateImmediateEntryStopPending(row)) return true;
    if (!MatchesPrivateImmediateEntryReceiver(engine, row)) return false;
    const auto& receiver = row.privateImmediateEntry;
    const bool canCancelSources = receiver.projectionReceived ||
        engine.immediateActionLane.CanCancelPrivateEntrySources(
            receiver.lane, receiver.root, receiver.ordinal, receiver.entry);
    bool allIssued = true;
    engine.ledger.ForEachPlayableOwnedLive([&](VnVoiceHandle render,
        const harken::VoiceLedger::PlayableParentRef& parent) {
        const harken::EnginePlayableServiceRow* actual = nullptr;
        bool foundSource = false;
        std::uint32_t sourceSlot = UINT32_MAX;
        for (std::uint32_t slot = 0; slot < engine.sourceTerminals.Capacity(); ++slot) {
            const auto* source = engine.sourceTerminals.At(slot);
            if (!source->occupied || source->render != render) continue;
            foundSource = true;
            sourceSlot = slot;
            actual = engine.ResolveSourceResourceOwner(source->resourceOwner);
            break;
        }
        if (!foundSource) for (const auto& candidate : engine.playableServices) {
            if (candidate.phase != harken::EnginePlayableStartPhase::Free &&
                candidate.rootInstance == parent.internalToken &&
                IsPlayableServiceDescendant(engine, candidate, row)) {
                actual = &candidate;
                break;
            }
        }
        if (actual == nullptr || !IsPlayableServiceDescendant(engine, *actual, row)) return;
        const auto* voice = engine.voices.Resolve(render);
        if (voice == nullptr || engine.ledger.IsTerminating(render)) return;
        if (voice->timelineGated) {
            const auto* source = sourceSlot == UINT32_MAX ? nullptr : engine.sourceTerminals.At(sourceSlot);
            harken::EngineTimelineVoiceInstallIdentity installation{};
            if (!canCancelSources || source == nullptr ||
                !engine.CaptureTimelineVoiceInstallIdentity(render, &installation) ||
                installation.rootInstance != source->controller ||
                installation.releaseObserver.slot != source->release.slot ||
                installation.releaseObserver.targetSequence != source->release.targetSequence ||
                installation.startArm.renderSlot != static_cast<std::uint32_t>(render) ||
                installation.startArm.renderGeneration != static_cast<std::uint32_t>(render >> 32) ||
                !AbortTimelineArm(engine, installation.startArm)) {
                allIssued = false;
                return;
            }
        }
        harken::CommandRecord stop{};
        stop.opcode = harken::kOpcodeStop;
        stop.payload.stop.handle = render;
        // A withdrawn future Start has no audible tail, but still needs a real Stop.
        stop.payload.stop.fadeMs = voice->timelineGated ? 0 : row.pendingCancellationFadeMs;
        if (engine.commands.TryPush(stop)) MarkObservedPlayableVoiceTerminating(engine, render, row.pendingControlCause);
        else allIssued = false;
    });
    return allIssued;
}

void MarkPrivateImmediateEntryPinsRetired(harken::Engine& engine,
    harken::ImmediateLaneHandle lane) noexcept {
    for (auto& row : engine.playableServices) {
        auto& receiver = row.privateImmediateEntry;
        if (!receiver.Valid() || receiver.lane.slot != lane.slot ||
            receiver.lane.generation != lane.generation) continue;
        if (!MatchesPrivateImmediateEntryReceiver(engine, row, false)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            continue;
        }
        receiver.commonPinsRetired = true;
    }
}

bool ReceivePrivateImmediateEntryTerminals(harken::Engine& engine,
    const harken::EngineImmediateEntryAttempt& attempt, std::uint64_t completed) noexcept {
    std::uint32_t received = 0, expected = 0;
    for (auto& row : engine.playableServices) {
        auto& receiver = row.privateImmediateEntry;
        if (!receiver.Valid() || receiver.lane.slot != attempt.lane.slot ||
            receiver.lane.generation != attempt.lane.generation) continue;
        if (!MatchesPrivateImmediateEntryReceiver(engine, row) || receiver.root != attempt.root ||
            receiver.commonPinsRetired || receiver.shape.count == 0) return false;
        if (!receiver.projectionReceived) {
            auto terminal = receiver.shape;
            if (!engine.immediateActionLane.CapturePrivateEntryTerminalProjection(receiver.lane,
                    receiver.root, receiver.ordinal, receiver.entry, completed, &terminal)) return false;
            receiver.terminal = terminal;
            receiver.projectionReceived = true;
        }
        if (expected == 0) expected = receiver.terminal.registeredEntryCount;
        if (expected == 0 || receiver.terminal.registeredEntryCount != expected ||
            receiver.ordinal >= expected) return false;
        for (const auto& other : engine.playableServices) {
            if (&other == &row) continue;
            const auto& prior = other.privateImmediateEntry;
            if (prior.Valid() && prior.lane.slot == receiver.lane.slot &&
                prior.lane.generation == receiver.lane.generation && prior.ordinal == receiver.ordinal)
                return false;
        }
        ++received;
    }
    if (received == 0 || received != expected) return false;
    // Every receipt has its original stable recipient before any lease is changed.
    for (auto& row : engine.playableServices) {
        auto& receiver = row.privateImmediateEntry;
        if (!receiver.Valid() || receiver.lane.slot != attempt.lane.slot ||
            receiver.lane.generation != attempt.lane.generation) continue;
        const harken::ImmediateLaneEntryOutcomeSnapshot* coordinator = nullptr;
        for (std::uint32_t index = 0; index < receiver.terminal.count; ++index)
            if (receiver.terminal.cells[index].bucketOrdinal == receiver.shape.coordinator)
                coordinator = &receiver.terminal.cells[index].outcome;
        if (coordinator == nullptr) return false;
        auto* activation = engine.decisions.ResolveFrontierActivation(receiver.entry.coordinator);
        if (activation == nullptr || !(activation->Descriptor().entry == receiver.entry)) return false;
        harken::FrontierActivationReceipt actual{};
        auto read = activation->Read(receiver.entry, completed, &actual);
        if (coordinator->outcome == harken::ImmediateLaneEntryOutcome::Applied) {
            if (read != harken::FrontierReceiptRead::Ready ||
                actual.outcome != harken::FrontierReceiptOutcome::Applied) return false;
        } else {
            if (read == harken::FrontierReceiptRead::InFlight) {
                (void)activation->Cancel(receiver.entry, harken::AudioSliceInvalidateReason::Cancel);
                read = activation->Read(receiver.entry, completed, &actual);
            }
            if (read != harken::FrontierReceiptRead::Ready ||
                actual.outcome != harken::FrontierReceiptOutcome::DefinitivelyNotApplied) return false;
        }
    }
    return true;
}

bool BuildPrivateInitialVcLaneEntryScope(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch,
    harken::ImmediateLanePrivateVariableControlEntryScope* out) noexcept {
    const auto& held = scratch.privateInitialVcPageCohort;
    harken::FrontierOwnerIdentity owner{};
    if (out == nullptr || !CapturePrivateInitialVcPreparedOwner(engine, scratch, &owner))
        return false;
    *out = {};
    out->entry = {held.coordinator, held.attemptGeneration, owner};
    out->coordinatorRequest = held.coordinatorRequest;
    out->provisionalFrame = held.frame;
    out->firstMember = held.laneFirstMemberOrdinal;
    out->memberCount = held.laneMemberCount;
    out->members = held.laneMemberManifests.data();
    out->groups[0] = held.descriptors[0];
    out->groups[1] = held.descriptors[1];
    out->groups[2].executeFrame = held.frame;
    out->groups[2].decision = held.coordinator;
    return true;
}

bool ValidatePrivateInitialVcLaneTransfer(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept {
    const auto& held = scratch.privateInitialVcPageCohort;
    if (!held.laneTransferRequired) return true;
    if (held.backing != harken::EngineActionPlayScratch::PrivateInitialVcPageCohort::Backing::ImmediateLane ||
        !held.laneMembersDeclared || held.laneFirstMemberOrdinal == UINT32_MAX ||
        held.laneMemberCount == 0 || held.laneMemberCount > held.laneMemberManifests.size() ||
        scratch.row == nullptr ||
        held.sequence == 0 || held.attemptGeneration != scratch.storage.generation ||
        held.frame != scratch.row->startFrame ||
        held.cohortRoot != scratch.row->PendingImmediateCohortRoot()) return false;
    const auto* attempt = FindImmediateEntryAttempt(engine, held.cohortRoot);
    if (attempt == nullptr || attempt->lane.slot != held.originalLane.slot ||
        attempt->lane.generation != held.originalLane.generation ||
        !engine.immediateActionLane.MatchesReservedMemberSpan(held.originalLane,
            held.cohortRoot, held.originalLaneDemand,
            held.laneFirstMemberOrdinal,
            held.laneMemberManifests.data(), held.laneMemberCount)) return false;
    for (std::size_t side = 0; side < held.laneSides.size(); ++side)
        if (!(held.laneSides[side] == held.laneOriginals[side].Identity()) ||
            !held.laneTransferProofs[side].MatchesOriginalScope(held.laneOriginals[side],
                held.cohortRoot, held.frame, held.descriptors[side], engine.timelineArms)) return false;
    harken::ScheduleGroupSliceInput primary{};
    primary.executeFrame = held.frame;
    primary.decision = held.coordinator;
    harken::ImmediateLanePrivateVariableControlEntryScope entryScope{};
    return held.lanePrimary == held.laneOriginals[2].Identity() &&
        held.laneTransferProofs[2].MatchesOriginalScope(held.laneOriginals[2],
            held.cohortRoot, held.frame, primary, engine.timelineArms) &&
        BuildPrivateInitialVcLaneEntryScope(engine, scratch, &entryScope) &&
        engine.immediateActionLane.MatchesPrivateVariableControlEntry(held.originalLane,
            held.cohortRoot, held.originalLaneDemand, held.laneEntryOrdinal, entryScope,
            engine.timelinePool, engine.timelineArms, engine.decisions,
            held.laneOriginals, held.laneTransferProofs);
}

bool ValidatePreparedVariableControlExposureOwner(void* opaque) noexcept {
    const auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedVariableControlExposureOwnerContext*>(opaque);
    if (context == nullptr || context->engine == nullptr ||
        context->scratch == nullptr || context->row == nullptr) return false;
    harken::EngineActionPlayScratch::PreparedDirectExposureOwnerContext parent{
        context->engine, context->scratch};
    return ValidatePrivateInitialVcPageTransfer(*context->engine, *context->scratch) &&
        ValidatePrivateInitialVcPageBatch(*context->engine, *context->scratch) &&
        ValidatePrivateInitialVcLaneTransfer(*context->engine, *context->scratch) &&
        ValidatePreparedDirectExposureOwner(&parent);
}

bool CommitPreparedVariableControlExposureOwner(void* opaque, std::uint64_t) noexcept {
    return ValidatePreparedVariableControlExposureOwner(opaque);
}

bool ReleaseInitialFrontierBindings(harken::Engine& engine,
    const harken::FrontierEntryReceiptRef& entry, std::uint64_t completedAudioSequence,
    const harken::EngineActionPlayScratch* prepared,
    const harken::ScheduleUnpublishedRetirementToken* witnessed) noexcept {
    if (!entry.Valid()) return true;
    for (const auto& scratch : engine.actionPlayScratch) {
        const auto& owner = scratch.storage.deferredContainerOwner;
        if (scratch.storage.phase != harken::EngineFrontierAttemptPhase::PublishedStopping ||
            !owner.active || owner.attemptGeneration != scratch.storage.generation ||
            !(owner.stoppingEntry == entry)) continue;
        if (witnessed == nullptr || !witnessed->Valid() ||
            !(*witnessed == owner.unpublishedRetirement)) return false;
    }
    auto& groups = engine.timelineGroupCaptureScratch;
    const auto count = engine.timelinePool.CaptureLiveScheduleGroups(groups.data(), groups.size());
    if (count > groups.size()) return false;
    const auto* originalActivation = engine.decisions.ResolveFrontierActivation(entry.coordinator);
    if (originalActivation == nullptr || !(originalActivation->Descriptor().entry == entry))
        return false;
    // Applied initial admission must remain available until each delayed Start is read.
    // Check the complete cohort before returning any pins or detaching any binding.
    for (std::size_t index = 0; index < count; ++index) {
        const auto& group = groups[index];
        if (group.frontier == nullptr || group.lease == nullptr ||
            !(group.frontier->entry == entry) || group.frontier->role != harken::FrontierGroupRole::EntryMember ||
            (!group.frontier->variableSide.Valid() && !group.frontier->queueSignal.Valid() &&
             !(group.identity.backing == harken::ScheduleGroupBacking::Page && group.frontier->queueInitial.Valid())) ||
            group.frontier->transition.Valid() ||
            group.lease->Capture().state != harken::AudioSliceState::SliceApplied) continue;
        if ((group.frontier->queueSignal.Valid() ||
             (group.identity.backing == harken::ScheduleGroupBacking::Page && group.frontier->queueInitial.Valid())) && engine.timelinePool.FrontierMemberBindingDetached(
                group.identity, entry, completedAudioSequence)) continue;
        for (std::uint32_t member = group.sourceControlCount; member < group.memberCount; ++member) {
            const auto arm = group.members[member];
            if (arm.slot >= engine.initialFrontierArmPins.size()) return false;
            const auto& owned = engine.initialFrontierArmPins[arm.slot];
            if (!owned.pin.Valid()) continue;
            if (!(owned.entry == entry) || !harken::Engine::SameOriginalSingleArm(owned.arm, arm)) return false;
            auto* row = engine.timelineArms.RowAt(arm.slot);
            if (row == nullptr || row->reservation.test_and_set(std::memory_order_acquire)) return false;
            const auto state = row->state.load(std::memory_order_acquire);
            const auto read = row->frontierLastReadSequence.load(std::memory_order_acquire);
            const bool exact = row->identity.load(std::memory_order_acquire) ==
                    ((static_cast<std::uint64_t>(arm.generation) << 32) | arm.slot) &&
                row->renderSlot == arm.renderSlot && row->renderGeneration == arm.renderGeneration &&
                row->frontierAdmission == group.frontier && row->frontierAdmissionLease == group.lease;
            const bool waiting = row->startFrame > group.frontier->operation.order.executeFrame &&
                row->startedBlockSequence.load(std::memory_order_acquire) == 0 &&
                state != harken::ArmState::CancelRequested && state != harken::ArmState::Tombstoned;
            row->reservation.clear(std::memory_order_release);
            if (!exact || waiting || (read != 0 && completedAudioSequence <= read)) return false;
        }
    }
    const auto sameConditional = [](const auto& a, const auto& b) noexcept {
        return a.slot == b.slot && a.generation == b.generation && a.currentVersion == b.currentVersion &&
            a.pendingVersion == b.pendingVersion && a.current.slot == b.current.slot &&
            a.current.generation == b.current.generation && a.successor.slot == b.successor.slot &&
            a.successor.generation == b.successor.generation;
    };
    const auto conditionalCompletion = [&](const harken::SchedulePageGroupView& target) noexcept {
        if (target.frontier == nullptr || target.lease == nullptr || target.members == nullptr ||
            target.frontier->role != harken::FrontierGroupRole::Future ||
            !(target.frontier->entry == entry) ||
            target.identity.backing != harken::ScheduleGroupBacking::ImmediateLane || target.identity.sliceIndex != 1u ||
            !target.frontier->queueConditional.Valid() || !target.frontier->transition.Valid() ||
            target.sourceControlCount != 1u || target.memberCount <= target.sourceControlCount) return false;
        harken::DecisionCommittedSnapshot decision{};
        if (!engine.decisions.CaptureCommitted(target.identity.decision, &decision) || decision.sliceCount != 2u ||
            decision.transitionGate.slot != target.frontier->transition.slot ||
            decision.transitionGate.generation != target.frontier->transition.generation) return false;
        std::uint32_t matches = 0;
        for (std::size_t candidate = 0; candidate < count; ++candidate) {
            const auto& source = groups[candidate];
            if (source.frontier == nullptr || source.lease == nullptr || source.members == nullptr ||
                source.frontier->role != harken::FrontierGroupRole::EntryMember ||
                !(source.frontier->entry == entry) || source.identity.backing != target.identity.backing ||
                source.identity.sliceIndex != 0u || !SameCanonicalDecision(source.identity.decision, target.identity.decision) ||
                !sameConditional(source.frontier->queueConditional, target.frontier->queueConditional) ||
                !(source.frontier->primary == target.frontier->primary) ||
                source.frontier->operation.owner != target.frontier->operation.owner ||
                source.frontier->transition.slot != target.frontier->transition.slot ||
                source.frontier->transition.generation != target.frontier->transition.generation ||
                source.frontier->operation.order.executeFrame != source.frontier->transition.audibleFrame ||
                source.frontier->operation.order.executeFrame >= target.frontier->operation.order.executeFrame ||
                source.memberCount != target.memberCount || source.sourceControlCount != target.sourceControlCount) continue;
            for (std::uint16_t member = 0; member < target.memberCount; ++member)
                if (!harken::Engine::SameOriginalSingleArm(source.members[member], target.members[member])) return false;
            ++matches;
        }
        return matches == 1u;
    };
    // The natural C1 owns both phases. Keep its Source loans until the
    // actual Target slice is final; retiring only the Prelude leaks C1.
    for (std::size_t index = 0; index < count; ++index) {
        const auto& group = groups[index];
        if (!conditionalCompletion(group)) continue;
        const auto state = group.lease->Capture().state;
        if (state != harken::AudioSliceState::SliceApplied && state != harken::AudioSliceState::SliceInvalidated)
            return false;
    }
    // Nongrouped Current Starts own an Engine pin bound to the empty primary
    // Coordinator. Return only those original loans before any backing detach.
    // EntryMember and Future loans retain their existing retirement paths.
    for (std::size_t slot = 0; slot < engine.initialFrontierArmPins.size(); ++slot) {
        auto& owned = engine.initialFrontierArmPins[slot];
        if (!owned.pin.Valid() || !(owned.entry == entry)) continue;
        const auto arm = owned.arm;
        if (!arm.Valid() || arm.slot != slot) return false;
        auto* row = engine.timelineArms.RowAt(arm.slot);
        if (row == nullptr || row->reservation.test_and_set(std::memory_order_acquire))
            return false;
        const bool originalRow = row->identity.load(std::memory_order_acquire) ==
                ((static_cast<std::uint64_t>(arm.generation) << 32) | arm.slot) &&
            row->renderSlot == arm.renderSlot &&
            row->renderGeneration == arm.renderGeneration;
        bool primaryLoan = false;
        bool primaryValid = false;
        bool waitingForStart = false;
        if (originalRow) {
            for (std::size_t index = 0; index < count; ++index) {
                const auto& group = groups[index];
                if (group.frontier == nullptr || group.lease == nullptr ||
                    !group.frontier->Valid() || !(group.frontier->entry == entry) ||
                    group.frontier->role != harken::FrontierGroupRole::Coordinator ||
                    row->frontierAdmission != group.frontier ||
                    row->frontierAdmissionLease != group.lease) continue;
                primaryLoan = true;
                primaryValid = group.identity == originalActivation->Descriptor().primary &&
                    group.identity == group.frontier->primary &&
                    group.identity == group.frontier->operation.group &&
                    group.frontier->operation.kind == harken::FrontierOperationKind::Entry &&
                    group.memberCount == 0u && group.sourceControlCount == 0u &&
                    !row->parentGroup.Valid() &&
                    row->memberIndex == UINT16_MAX;
                const auto state = row->state.load(std::memory_order_acquire);
                waitingForStart = group.lease->Capture().state == harken::AudioSliceState::SliceApplied &&
                    row->startFrame > group.frontier->operation.order.executeFrame &&
                    row->startedBlockSequence.load(std::memory_order_acquire) == 0 &&
                    state != harken::ArmState::CancelRequested && state != harken::ArmState::Tombstoned;
                break;
            }
        }
        row->reservation.clear(std::memory_order_release);
        if (!originalRow) return false;
        if (!primaryLoan) continue;
        if (waitingForStart) return false;
        // The held original pin prevents reuse. Native Release independently
        // rechecks the full identity, admission and strict-greater read fence.
        if (!primaryValid || !owned.pin.Release(completedAudioSequence)) return false;
        owned.arm = {};
        owned.entry = {};
    }
    // Detach the Target while its Prelude still proves the shared two-slice identity.
    for (std::uint32_t phase = 0; phase < 2u; ++phase) {
        for (std::size_t index = 0; index < count; ++index) {
            const auto& group = groups[index];
            if (group.frontier == nullptr || !(group.frontier->entry == entry) ||
                (phase == 0u ? !conditionalCompletion(group) :
                    group.frontier->role != harken::FrontierGroupRole::EntryMember)) continue;
            // Returned native members may already have retired and reused their arm slots.
            if ((group.frontier->queueSignal.Valid() ||
                 (group.identity.backing == harken::ScheduleGroupBacking::Page && group.frontier->queueInitial.Valid())) && engine.timelinePool.FrontierMemberBindingDetached(
                    group.identity, entry, completedAudioSequence)) continue;
            for (std::uint32_t member = 0; member < group.memberCount; ++member) {
                const auto arm = group.members[member];
                if (arm.slot >= engine.initialFrontierArmPins.size()) return false;
                auto& owned = engine.initialFrontierArmPins[arm.slot];
                if (!owned.pin.Valid()) continue;
                if (!(owned.entry == entry) || owned.arm.generation != arm.generation ||
                    owned.arm.renderGeneration != arm.renderGeneration ||
                    !owned.pin.Release(completedAudioSequence)) return false;
                owned.arm = {};
                owned.entry = {};
            }
            if (group.frontier->queueSignal.Valid() ||
                (group.identity.backing == harken::ScheduleGroupBacking::Page && group.frontier->queueInitial.Valid())) {
                const auto decision = group.identity.decision;
                const bool hasBinding = engine.timelinePool.HasFrontierOwnerOperations(
                    group.frontier->operation.owner, decision);
                harken::DecisionCommittedSnapshot committed{};
                const bool published = originalActivation->State() != harken::FrontierReceiptState::Prepared;
                if (published && (decision.slot >= engine.decisionRetirements.size() ||
                    !engine.decisions.CaptureCommitted(decision, &committed))) return false;
                if (published) {
                    const auto& prior = engine.decisionRetirements[decision.slot];
                    if (prior.decision.Valid() &&
                        (!SameCanonicalDecision(prior.decision, decision) ||
                         prior.group.slot != committed.armGroup.slot || prior.group.generation != committed.armGroup.generation ||
                         prior.rootInstance != entry.owner.invocation || prior.rootScheduleEpoch != entry.owner.invocationEpoch ||
                         (prior.phase != harken::EngineDecisionOwnershipPhase::ActiveArrival &&
                          prior.phase != harken::EngineDecisionOwnershipPhase::Retiring))) return false;
                    if (group.memberCount == 0) {
                        harken::FrontierActivationReceipt receipt{};
                        harken::ArmGroupSnapshot arms{};
                        if (group.sourceControlCount != 0 ||
                            originalActivation->Read(entry, completedAudioSequence, &receipt) !=
                                harken::FrontierReceiptRead::Ready ||
                            !engine.armGroups.Capture(committed.armGroup, &arms) ||
                            !SameCanonicalDecision(arms.parent, decision) || arms.memberCount != 0 ||
                            arms.ackedCount != 0 || arms.tombstonedCount != 0 || arms.maxTombstoneSequence != 0 ||
                            (arms.state != harken::ArmGroupState::Ready &&
                             arms.state != harken::ArmGroupState::Retiring)) return false;
                        // A completed entry without Sources has no member tombstone to wait for.
                        if (arms.state != harken::ArmGroupState::Retiring &&
                            !engine.armGroups.BeginRetire(committed.armGroup)) return false;
                    }
                }
                // Native detachment may erase an unread binding. Copy everything first.
                if (hasBinding) {
                    const bool detached = group.frontier->queueSignal.Valid()
                        ? engine.queueInstances.ReleaseFrontierSignal(*group.frontier, completedAudioSequence)
                        : engine.timelinePool.DetachScheduleGroupFrontier(group.identity, completedAudioSequence);
                    if (!detached) return false;
                }
                if (published) {
                    auto& retirement = engine.decisionRetirements[decision.slot];
                    if (!retirement.decision.Valid()) {
                        retirement.decision = decision;
                        retirement.group = committed.armGroup;
                        retirement.rootInstance = entry.owner.invocation;
                        retirement.rootScheduleEpoch = entry.owner.invocationEpoch;
                        retirement.phase = harken::EngineDecisionOwnershipPhase::ActiveArrival;
                    }
                    if (group.memberCount == 0)
                        retirement.phase = harken::EngineDecisionOwnershipPhase::Retiring;
                }
            } else if ((witnessed == nullptr || !(group.identity == witnessed->member)) &&
                engine.timelinePool.HasFrontierOwnerOperations(group.frontier->operation.owner, group.identity.decision) &&
                !engine.timelinePool.FrontierMemberBindingDetached(group.identity, entry, completedAudioSequence) &&
                !engine.timelinePool.DetachScheduleGroupFrontier(group.identity, completedAudioSequence)) return false;
        }
    }
    const auto* activation = engine.decisions.ResolveFrontierActivation(entry.coordinator);
    if (activation == nullptr || !(activation->Descriptor().entry == entry)) return false;
    if ((witnessed == nullptr || !(activation->Descriptor().primary == witnessed->primary)) &&
        engine.timelinePool.HasFrontierOwnerOperations(entry.owner, entry.coordinator) &&
        !engine.timelinePool.DetachScheduleGroupFrontier(activation->Descriptor().primary,
            completedAudioSequence)) return false;
    for (auto& record : engine.queueContinuationRecords) {
        if (!record.occupied || record.descriptor.entry != entry || !record.sourceTransitionBinding.Valid()) continue;
        if (!engine.transitionInstances.ReleaseFrontierBinding(record.sourceTransitionBinding)) return false;
        record.sourceTransitionBinding = {};
    }
    harken::DecisionCommittedSnapshot coordinator{};
    const bool committed = engine.decisions.CaptureCommitted(entry.coordinator, &coordinator);
    if (!committed && prepared == nullptr) return false;
    const auto decisionCount = committed ? coordinator.participantCount : prepared->initialFrontierSideCount;
    for (std::uint32_t index = 0; index < decisionCount; ++index) {
        harken::DecisionParticipantRef participant{};
        if (committed) {
            if (!engine.decisions.CaptureCommittedParticipant(entry.coordinator, index, &participant) ||
                participant.kind != harken::DecisionParticipantKind::Subdecision) return false;
        } else participant = prepared->storage.initialFrontierParticipants[index];
        const harken::DecisionToken decision{participant.slot, participant.generation};
        if (engine.decisions.HasFrontierDecisionBinding(decision) &&
            !engine.decisions.ReleaseFrontierDecisionBinding(decision)) return false;
    }
    harken::SchedulePageGroupView sourceRoot{};
    const bool directSourceRoot = engine.timelinePool.ResolveScheduleGroupSliceProducer(
        originalActivation->Descriptor().primary, &sourceRoot) && sourceRoot.frontier != nullptr &&
        sourceRoot.frontier->entry == entry &&
        sourceRoot.frontier->primary == originalActivation->Descriptor().primary &&
        sourceRoot.frontier->prerequisiteKind == harken::FrontierEntryPrerequisiteKind::SourceCohortChild &&
        sourceRoot.frontier->primary == sourceRoot.frontier->prerequisiteMember;
    if (directSourceRoot && originalActivation->State() != harken::FrontierReceiptState::Prepared) {
        // Every borrower of this direct Source root's Page must return its loan
        // before the root read-use can prove exclusive structural ownership.
        for (auto& service : engine.playableServices) {
            auto* dependency = service.nativeEntryDependency.get();
            if (dependency == nullptr || dependency->kind != harken::FrontierEntryPrerequisiteKind::SourceCohortChild ||
                dependency->member != originalActivation->Descriptor().primary) continue;
            if (!SourceCohortEntryBindingDetached(engine, service, completedAudioSequence)) return false;
            const auto retained = RetainAppliedNativeEntryDependency(engine, service);
            if (retained == NativeEntryRetentionStatus::Ready) continue;
            // Cancellation may have returned one Page loan on an earlier pass.
            // Authenticate the original owner and every remaining loan without
            // treating that partial return as authority to start another child.
            if (retained == NativeEntryRetentionStatus::Waiting || dependency->appliedSignal != nullptr ||
                !MatchesNativeEntryDependencyOwner(engine, *dependency, service) ||
                dependency->entry != sourceRoot.frontier->prerequisite ||
                (dependency->memberPin.Valid() &&
                 !engine.timelinePool.IsScheduleGroupReaderFor(dependency->memberPin, dependency->member)) ||
                (dependency->primaryPin.Valid() &&
                 !engine.timelinePool.IsScheduleGroupReaderFor(dependency->primaryPin, dependency->primary)) ||
                (HasPendingNativeScheduleChildren(service) &&
                 service.phase != harken::EnginePlayableStartPhase::Cancelling &&
                 service.pendingCancellationIntent == 0)) return false;
            const auto* parent = engine.decisions.ResolveFrontierActivation(dependency->entry.coordinator);
            harken::FrontierActivationReceipt receipt{};
            if (parent == nullptr || parent->Descriptor().primary != dependency->primary ||
                parent->Read(dependency->entry, completedAudioSequence, &receipt) !=
                    harken::FrontierReceiptRead::Ready ||
                receipt.outcome != harken::FrontierReceiptOutcome::DefinitivelyNotApplied ||
                !ReleaseNativeEntryDependency(service, completedAudioSequence)) return false;
        }
    }
    return originalActivation->State() == harken::FrontierReceiptState::Prepared
        ? engine.variables.CancelPreparedFrontierEntryReadUse(entry)
        : engine.variables.FinishFrontierEntryReadUse(entry, completedAudioSequence);
}

bool ValidatePrivateInitialVcLaneGroup(harken::Engine& engine,
    std::uint64_t root, const harken::ScheduleGroupSliceIdentity& identity,
    const harken::ScheduleGroupSliceInput& expected, bool cancelling) noexcept {
    harken::SchedulePageGroupView actual{};
    std::array<harken::ScheduleImmediateLaneGroupDescriptor, 3> cohort{};
    const auto count = engine.timelinePool.CaptureImmediateLaneCohortGroups(
        root, cohort.data(), cohort.size());
    if (!identity.Exact() || identity.backing != harken::ScheduleGroupBacking::ImmediateLane ||
        identity.transportEpoch != engine.timelinePool.Epoch() ||
        !SameCanonicalDecision(identity.decision, expected.decision) ||
        identity.sliceIndex != expected.sliceIndex || count > cohort.size() ||
        std::none_of(cohort.begin(), cohort.begin() + count,
            [&](const auto& group) noexcept { return group.identity == identity; }) ||
        !(engine.timelinePool.PrivateScheduleGroupBindable(identity) ||
            (cancelling && engine.timelinePool.PrivateImmediateLaneGroupRetirementReady(
                identity, engine.mixer.BlocksRendered()))) ||
        !engine.timelinePool.ResolveScheduleGroupSliceProducer(identity, &actual) ||
        !(actual.identity == identity) || actual.memberCount != expected.memberCount ||
        actual.sourceControlCount != expected.sourceControlCount ||
        (actual.frontier != nullptr && actual.frontier->Valid())) return false;
    for (std::uint16_t index = 0; index < expected.memberCount; ++index) {
        if (expected.members == nullptr || actual.members == nullptr) return false;
        const auto& arm = actual.members[index];
        const auto& member = expected.members[index];
        harken::TimelineArmObservation observed{};
        if (arm.slot != member.slot || arm.generation != member.generation ||
            arm.renderSlot != member.renderSlot || arm.renderGeneration != member.renderGeneration ||
            !engine.timelineArms.Observe(member, &observed) ||
            !SameCanonicalDecision(observed.parentGroup.decision, expected.decision) ||
            observed.memberIndex != index) return false;
    }
    return true;
}

bool CancelPrivateInitialVcPageCohort(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    auto& held = scratch.privateInitialVcPageCohort;
    held.ReleasePageTransferProofs();
    held.ReleaseLaneTransferProofs();
    // The private batch borrows Decision and Voice programs until actual cancellation.
    if (held.pageBatchSelected && !held.pageBatchConsumed && scratch.queueTransactions.Valid()) {
        if (!engine.timelinePool.CancelPreparedTransactionBatch(&scratch.queueTransactions)) return false;
        held.pageBatchCancelledAttemptGeneration = scratch.storage.generation;
    }
    const bool hasPreparedSide = std::any_of(held.sides.begin(), held.sides.end(),
        [](const auto& side) noexcept { return side.Valid(); });
    const bool hasLane = held.lanePrimary.Exact() || std::any_of(
        held.laneSides.begin(), held.laneSides.end(),
        [](const auto& side) noexcept { return side.Exact(); });
    if (held.sequence == 0 && !hasPreparedSide && !hasLane) return true;
    const auto fail = [&engine]() noexcept {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    };
    if (scratch.storage.phase == harken::EngineFrontierAttemptPhase::Published)
        return fail();
    if (held.attemptGeneration != scratch.storage.generation) return fail();
    if (held.backing == harken::EngineActionPlayScratch::PrivateInitialVcPageCohort::Backing::ImmediateLane) {
        if (held.cohortRoot == 0 || scratch.row == nullptr ||
            held.cohortRoot != scratch.row->PendingImmediateCohortRoot()) return fail();
        for (std::size_t side = held.laneSides.size(); side-- > 0;) {
            if (!held.laneSides[side].Exact()) continue;
            if (held.laneOriginals[side].Valid()) {
                if (!engine.timelinePool.CancelPrivateImmediateLaneGroup(
                        &held.laneOriginals[side], &held.laneSides[side])) return false;
            } else {
                if (held.laneTransferRequired ||
                    !ValidatePrivateInitialVcLaneGroup(engine, held.cohortRoot,
                        held.laneSides[side], held.descriptors[side], true)) return fail();
                if (!engine.CancelOriginalQueueLaneGroup(
                        held.cohortRoot, held.laneSides[side])) return false;
                held.laneSides[side] = {};
            }
        }
        if (held.lanePrimary.Exact()) {
            harken::ScheduleGroupSliceInput primary{};
            primary.executeFrame = held.frame;
            primary.decision = held.coordinator;
            if (held.laneOriginals[2].Valid()) {
                if (!engine.timelinePool.CancelPrivateImmediateLaneGroup(
                        &held.laneOriginals[2], &held.lanePrimary)) return false;
            } else {
                if (held.laneTransferRequired ||
                    !ValidatePrivateInitialVcLaneGroup(engine, held.cohortRoot,
                        held.lanePrimary, primary, true)) return fail();
                if (!engine.CancelOriginalQueueLaneGroup(
                        held.cohortRoot, held.lanePrimary)) return false;
                held.lanePrimary = {};
            }
        }
    }
    for (std::size_t side = held.sides.size(); side-- > 0;) {
        if (held.sides[side].Valid() &&
            !engine.timelinePool.CancelPreparedScheduleGroupSlice(&held.sides[side]))
            return fail();
    }
    // Only the unbound coordinator can exit before the exposure owner.
    // Bound or committed frontiers keep their existing cancellation order.
    if (scratch.frontierCoordinator.Valid() &&
        engine.decisions.ResolveFrontierActivation(scratch.frontierCoordinator) == nullptr &&
        !scratch.frontierPrimary.Valid()) {
        harken::EngineActionPlayScratch::PreparedDirectExposureOwnerContext context{
            &engine, &scratch};
        if (!CancelPreparedDirectExposureOwner(&context)) return fail();
    }
    held.sequence = 0;
    return true;
}

bool WithdrawUnpublishedSourceLoansBeforeExposure(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    ReleasePreparedTimelineVoiceProofs(scratch);
    const auto retire = [&](harken::EnginePreparedTimelineVoiceStart& start) noexcept {
        const auto* source = engine.originalSourceSubmissions.Find(start.arm);
        if (!start.arm.Valid() || source == nullptr) return true;
        // Disposed is published only after the real consumer has dropped both loans.
        // An applied source can still own a physical voice; its ordinary Stop tail remains.
        if (source->State() == harken::OriginalSourceSubmissionRegistry::Phase::Disposed) {
            // Installation also disposes the command range. Only a real physical
            // release permits returning the new storage loans here.
            (void)engine.ReturnPendingVariableLeafSourceAfterPhysicalRelease(start.arm);
            return true;
        }
        const auto phase = source->State();
        if (phase == harken::OriginalSourceSubmissionRegistry::Phase::Published ||
            phase == harken::OriginalSourceSubmissionRegistry::Phase::ConsumerOwned ||
            phase == harken::OriginalSourceSubmissionRegistry::Phase::CleanupPending) {
            (void)engine.timelineArms.RequestCancel(start.arm);
            return false;
        }
        if (!engine.originalSourceSubmissions.CancelBoundPreparation(
                start.arm, engine.preparedVoiceCommandBatchProof)) return false;
        // The private initializer owns an Arm pin. Return it before Exposure
        // retires the Arm; the later Voice owner still releases its resources.
        if (start.initialVariableReadUse.Valid()) {
            if (!engine.variables.CancelPreparedTimelineReadUse(start.initialVariableReadUse)) return false;
            start.initialVariableReadUse = {};
        }
        if (engine.originalSourceSubmissions.OriginalVoiceStillCurrent(start.arm))
            ReleaseTimelineVoiceBindings(engine, start.renderHandle, false);
        if (!engine.originalSourceSubmissions.DisposeUnpublishedVoice(start.arm)) return false;
        // Transfer the actual completed physical disposition to the stable owner before
        // Exposure can retire the Arm and another issuance can reuse the registry row.
        start.voiceOwnershipHeld = false;
        if (!engine.ReturnPendingVariableLeafSourceAfterPhysicalRelease(start.arm)) return false;
        return engine.originalSourceSubmissions.WithdrawUnpublished(start.arm);
    };
    for (std::uint32_t i = 0; i < scratch.voiceStartCount; ++i)
        if (!retire(scratch.voiceStarts[i])) return false;
    for (std::uint32_t i = 0; i < scratch.queueSuccessorVoiceStartCount; ++i)
        if (!retire(scratch.queueSuccessorVoiceStarts[i])) return false;
    return true;
}

bool CancelPreparedVariableControlExposureOwner(void* opaque) noexcept {
    if (opaque == nullptr) return false;
    auto& context = *static_cast<harken::EngineActionPlayScratch::
        PreparedVariableControlExposureOwnerContext*>(opaque);
    if (context.engine == nullptr || context.scratch == nullptr || context.row == nullptr) return false;
    auto& scratch = *context.scratch;
    ReleasePreparedTimelineVoiceProofs(scratch);
    auto& engine = *context.engine;
    auto& row = *context.row;
    if (!WithdrawUnpublishedSourceLoansBeforeExposure(engine, scratch)) return false;
    if (!CancelPrivateInitialVcPageCohort(engine, scratch)) return false;
    auto& retirement = scratch.storage;
    if (engine.decisions.ResolveFrontierActivation(scratch.frontierCoordinator) == nullptr &&
        scratch.privateInitialVcPageCohort.pageBatchSelected &&
        !scratch.privateInitialVcPageCohort.pageBatchConsumed &&
        scratch.variableControlInitialCommittedSliceCount != 0 &&
        !RetirePrivateUnboundInitialVariableControlArms(engine, scratch)) return false;
    const bool resumeRetirement = retirement.initialVcRetirementProof.Valid() &&
        retirement.initialVcRetirementDecisionsOpen;
    const bool completedRetirement = CompletedPrivateVcArmRetirement(engine, scratch);
    if ((resumeRetirement || (completedRetirement && !retirement.initialVcUnboundRetirementConsumed)) &&
        (retirement.initialVcRetirementEntry != scratch.frontierDescriptor.entry ||
         retirement.initialVcRetirementPrimary != scratch.frontierDescriptor.primary ||
         !engine.decisions.IsOpen(scratch.frontierCoordinator))) return false;
    // A reserved coordinator has no activation until PrepareFrontierActivation.
    // CanRollbackPreparedFrontierDecision rejects that empty state. Skip it and
    // release the reservation in CancelPreparedDirectExposureOwner instead.
    if (scratch.frontierCoordinator.Valid() &&
        engine.decisions.ResolveFrontierActivation(scratch.frontierCoordinator) !=
            nullptr) {
        if (!resumeRetirement && !completedRetirement &&
            !engine.decisions.CanRollbackPreparedFrontierDecision(
                scratch.frontierCoordinator, scratch.frontierCoordinator)) {
            return false;
        }
        for (std::uint32_t index = 0; !resumeRetirement && !completedRetirement &&
                index < scratch.initialFrontierSideCount; ++index) {
            const auto& side = scratch.storage.initialFrontierSides[index];
            harken::SchedulePageGroupView group{};
            harken::DecisionCommittedSnapshot committed{};
            if (!engine.decisions.CaptureCommitted(side.decision, &committed)) continue;
            auto* service = engine.ResolvePlayableService(side.service);
            if (service == nullptr ||
                !engine.timelinePool.ResolveScheduleGroupSliceProducer(side.group, &group) ||
                group.frontier == nullptr || !engine.decisions.CanRollbackPreparedFrontierDecision(
                side.decision, scratch.frontierCoordinator, group.frontier)) {
                return false;
            }
        }
        const bool beginRetirement = !retirement.initialVcRetirementProof.Valid() &&
            !completedRetirement && retirement.initialVcExactCommandAttemptGeneration ==
                scratch.storage.generation && retirement.initialVcExactCommandCount != 0 &&
            scratch.initialFrontierSideCount != 0 && !row.pendingImmediateEntry;
        if (beginRetirement &&
            !PreparePrivateInitialVariableControlArmRetirement(engine, scratch)) return false;
        for (std::uint32_t index = 0; !resumeRetirement && !completedRetirement &&
                index < scratch.initialFrontierSideCount; ++index) {
            const auto& side = scratch.storage.initialFrontierSides[index];
            harken::SchedulePageGroupView group{};
            harken::DecisionCommittedSnapshot committed{};
            if (!engine.decisions.CaptureCommitted(side.decision, &committed)) continue;
            if (!engine.timelinePool.ResolveScheduleGroupSliceProducer(side.group, &group) || group.frontier == nullptr ||
                !engine.decisions.RollbackPreparedFrontierDecision(side.decision,
                scratch.frontierCoordinator, group.frontier)) {
                return false;
            }
            auto* service = engine.ResolvePlayableService(side.service);
            if (service == nullptr) return false;
            if (service->variableControlDiscreteDecision.slot == side.decision.slot &&
                service->variableControlDiscreteDecision.generation == side.decision.generation)
                service->variableControlDiscreteDecisionCommitted = false;
            else service->variableControlContinuousDecisionCommitted = false;
        }
        if (retirement.initialVcRetirementProof.Valid()) {
            if (!retirement.initialVcRetirementDecisionsOpen) {
                if (!engine.decisions.RollbackPreparedFrontierDecision(
                        scratch.frontierCoordinator, scratch.frontierCoordinator)) return false;
                retirement.initialVcRetirementDecisionsOpen = true;
            }
            if (!FinishPrivateInitialVariableControlArmRetirement(engine, scratch)) return false;
        }
        if (!ReleaseInitialFrontierBindings(engine, scratch.frontierDescriptor.entry, 0, &scratch)) {
            return false;
        }
        for (std::uint32_t index = 0; index < scratch.initialFrontierSideCount; ++index) {
            auto* service = engine.ResolvePlayableService(scratch.storage.initialFrontierSides[index].service);
            if (service == nullptr) return false;
            if (!service->frontierLifetimeEntry.Valid()) continue;
            if (!(service->frontierLifetimeEntry == scratch.frontierDescriptor.entry) ||
                !service->frontierLifetimePin.Release()) {
                return false;
            }
            service->frontierLifetimeEntry = {};
        }
    }
    harken::EngineActionPlayScratch::PreparedDirectExposureOwnerContext exposure{&engine, &scratch};
    if (!CancelPreparedDirectExposureOwner(&exposure)) {
        return false;
    }
    while (scratch.variableControlInitialCommittedSliceCount != 0) {
        auto& slice = scratch.variableControlInitialCommittedSlices[
            scratch.variableControlInitialCommittedSliceCount - 1u];
        if (!engine.timelinePool.RollbackCommittedScheduleGroupSlice(&slice)) {
            return false;
        }
        --scratch.variableControlInitialCommittedSliceCount;
    }
    if (!CancelInitialVariableControlArmGroups(engine, scratch)) return false;
    return CancelPreparedQueueCompletionBindings(engine, scratch);
}

bool CancelInstalledPrivateInitialNativeForest(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept {
    if (!root.initialNativePlacementPending || !root.initialNativeSourcesPublished ||
        !root.initialForestCancellationSealed) return false;
    if (root.initialNativeSourcesRetired) return true;
    // Capture every installed episode before withdrawing any Page. A partially
    // installed command batch keeps all original owners and retries next Update.
    if (!VisitPrivateInitialForest(engine, root, [&](auto& attempt) noexcept {
            for (std::uint32_t index = 0; index < attempt.voiceStartCount; ++index)
                if (!engine.DetachPrivateInitialNativeSource(attempt, attempt.voiceStarts[index])) return false;
            return true;
        })) return false;
    if (!VisitPrivateInitialForest(engine, root, [&](auto& attempt) noexcept {
            if (!RollbackInitialNativeSideDecisions(engine, attempt)) return false;
            const auto* activation = engine.decisions.ResolveFrontierActivation(attempt.frontierCoordinator);
            if (activation != nullptr &&
                !ReleaseInitialFrontierBindings(engine, attempt.frontierDescriptor.entry, 0, &attempt, nullptr))
                return false;
            if (!ReleaseInitialNativeSideLifetimes(engine, attempt)) return false;
            if (attempt.queueTransactions.Valid() &&
                !engine.timelinePool.CancelPreparedTransactionBatch(&attempt.queueTransactions)) return false;
            // Withdraw member Pages before their primary. Sources remain Armed
            // until the entire forest has left every private admission.
            while (attempt.variableControlInitialCommittedSliceCount != 0) {
                auto& slice = attempt.variableControlInitialCommittedSlices[
                    attempt.variableControlInitialCommittedSliceCount - 1u];
                if (!engine.timelinePool.RollbackCommittedScheduleGroupSlice(&slice)) return false;
                --attempt.variableControlInitialCommittedSliceCount;
            }
            for (const auto& pointer : attempt.initialSourceAdmissions) {
                if (pointer == nullptr) return false;
                auto& native = *pointer;
                if (native.prepared.Valid() &&
                    !engine.timelinePool.CancelPreparedScheduleGroupSlice(&native.prepared)) return false;
                if (native.committed.Valid() &&
                    !engine.timelinePool.RollbackCommittedScheduleGroupSlice(&native.committed)) return false;
                native.group = {};
                native.initialBound = false;
            }
            if (activation != nullptr &&
                (!engine.decisions.RollbackPreparedFrontierDecision(
                    attempt.frontierCoordinator, attempt.frontierCoordinator) ||
                 !engine.decisions.CancelPreparedFrontierActivation(attempt.frontierCoordinator))) return false;
            if (attempt.frontierPreparedPrimary.Valid() &&
                !engine.timelinePool.CancelPreparedScheduleGroupSlice(&attempt.frontierPreparedPrimary)) return false;
            return !attempt.frontierPrimary.Valid() ||
                engine.timelinePool.RollbackCommittedScheduleGroupSlice(&attempt.frontierPrimary);
        })) return false;
    bool settled = true;
    if (!VisitPrivateInitialForest(engine, root, [&](auto& attempt) noexcept {
            for (std::uint32_t index = 0; index < attempt.voiceStartCount; ++index) {
                auto& voice = attempt.voiceStarts[index];
                settled = engine.RetirePrivateInitialNativeSource(attempt, voice) && settled;
                harken::TimelineArmObservation observed{};
                if (engine.timelineArms.Observe(voice.arm, &observed))
                    RecordDecisionMemberTombstone(engine, voice.arm, observed);
            }
            for (const auto& pointer : attempt.initialSourceAdmissions) {
                if (pointer == nullptr) return false;
                auto& native = *pointer;
                if (!native.armGroup.Valid()) continue;
                harken::ArmGroupSnapshot group{};
                if (!engine.armGroups.Capture(native.armGroup, &group) ||
                    !SameCanonicalDecision(group.parent, native.decision) ||
                    group.memberCount != native.memberCount ||
                    (group.state != harken::ArmGroupState::Retiring &&
                     !engine.armGroups.BeginRetire(native.armGroup))) return false;
                for (std::uint32_t index = 0; index < native.memberCount; ++index) {
                    harken::TimelineArmObservation observed{};
                    harken::ArmGroupMemberSnapshot member{};
                    if (!engine.timelineArms.Observe(native.members[index], &observed) ||
                        !SameCanonicalDecision(observed.parentGroup.decision, native.decision) ||
                        observed.memberIndex != index ||
                        !engine.armGroups.CaptureMember(native.armGroup, static_cast<std::uint16_t>(index), &member) ||
                        !harken::Engine::SameOriginalSingleArm(member.token, native.members[index])) return false;
                    if (observed.state != harken::ArmState::Tombstoned) { settled = false; continue; }
                    if (observed.tombstoneAudioSequence == 0 ||
                        (member.tombstoned ? group.maxTombstoneSequence < observed.tombstoneAudioSequence :
                         !engine.armGroups.Tombstone(native.armGroup, native.members[index],
                            observed.tombstoneAudioSequence))) return false;
                }
            }
            return true;
        })) return false;
    if (settled) root.initialNativeSourcesRetired = true;
    return settled;
}

bool CancelInitialVariableControlArmGroups(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    const auto cancelGroups = [&](harken::EnginePlayableServiceRow& row,
        const auto& prepared,
        const harken::EngineActionPlayScratch::PreparedVariableControlOwnerContext& owner) noexcept {
        for (const auto side : {harken::VariableControlSide::Discrete,
                               harken::VariableControlSide::Continuous}) {
            auto* group = side == harken::VariableControlSide::Discrete
                ? &row.variableControlDiscreteArmGroup : &row.variableControlContinuousArmGroup;
            if (!group->Valid()) continue;
            harken::ArmGroupSnapshot snapshot{};
            if (!engine.armGroups.Capture(*group, &snapshot)) return false;
            // Real audio tombstones retain the group for ordinary fenced retirement.
            if (snapshot.ackedCount != 0 || snapshot.tombstonedCount != 0) continue;
            const auto decision = side == harken::VariableControlSide::Discrete
                ? row.variableControlDiscreteDecision : row.variableControlContinuousDecision;
            const auto count = side == harken::VariableControlSide::Discrete
                ? row.variableControlInitialDiscreteMemberCount : row.variableControlInitialContinuousMemberCount;
            auto& receipt = side == harken::VariableControlSide::Discrete
                ? row.VariableControlDiscreteGroupCancellation() : row.VariableControlContinuousGroupCancellation();
            harken::VariableControlInstanceSnapshot instance{};
            const bool liveInstance = engine.variableControlInstances.Capture(row.variableControlInstance, &instance);
            if (snapshot.parent.slot != decision.slot || snapshot.parent.generation != decision.generation ||
                snapshot.memberCount != count || snapshot.tombstonedCount != 0 || receipt.group.Valid()) return false;
            harken::EnginePlayableServiceRow::UnpublishedVariableGroupCancellation next{};
            if (liveInstance) {
                const auto& actualSide = side == harken::VariableControlSide::Discrete ? instance.discrete : instance.continuous;
                // CancelSide can terminate this exact Pending side before exposure
                // rollback. Its unpublished group still needs the same ownership checks.
                if (!row.InvocationValid() || engine.ResolvePlayableService(harken::EnginePlayableServiceReference{
                        row.identity, row.ownerInstance, row.ownerEpoch, row.invocationGeneration}) != &row ||
                    !engine.playablePartitions.Owns(row.partition, row.identity) ||
                    instance.rootInstance != row.ownerInstance || instance.world != row.Invocation().worldGeneration ||
                    actualSide.decision.slot != decision.slot || actualSide.decision.generation != decision.generation ||
                    (actualSide.state != harken::VariableControlSideState::Pending &&
                     actualSide.state != harken::VariableControlSideState::Terminal &&
                     !(owner.activated && owner.activationSide == side && owner.activationDecision != nullptr &&
                       SameCanonicalDecision(*owner.activationDecision, decision) && owner.activationBank != nullptr &&
                       actualSide.state == harken::VariableControlSideState::Committed &&
                       actualSide.lastApplied.slot == owner.activationBank->slot &&
                       actualSide.lastApplied.generation == owner.activationBank->generation)) ||
                    !engine.decisions.IsOpen(decision)) return false;
                next = {row.identity, row.partition, row.variableControlInstance, side, decision, *group,
                    instance.rootInstance, row.rootInstance, row.ownerInstance, row.ownerEpoch, row.invocationGeneration,
                    row.Invocation().worldGeneration, row.Invocation().actionFiring, count};
            } else {
                if (owner.committed) return false;
                if (prepared.Valid()) {
                    if (prepared.Token().slot != row.variableControlInstance.slot ||
                        prepared.Token().generation != row.variableControlInstance.generation) return false;
                } else {
                    // A cancelled VC does not release its independently owned groups.
                    // Prove the original unpublished decision and each actual arm instead.
                    const auto& original = side == harken::VariableControlSide::Discrete
                        ? scratch.variableControlDiscreteDecision : scratch.variableControlContinuousDecision;
                    if (&row != scratch.row ||
                        !owner.OriginalServiceAssociationMatches(&engine, &row) ||
                        owner.OriginalServiceInput().Pool() != &engine.playablePartitions ||
                        !engine.decisions.OwnsOpenPreparedReservation(original) ||
                        !SameCanonicalDecision(original.Token(), decision) ||
                        snapshot.maxTombstoneSequence != 0 ||
                        scratch.voiceStartCount > scratch.voiceStarts.size()) return false;
                    for (std::uint32_t memberIndex = 0; memberIndex < count; ++memberIndex) {
                        harken::ArmGroupMemberSnapshot member{};
                        harken::TimelineArmObservation arm{};
                        if (!engine.armGroups.CaptureMember(*group, static_cast<std::uint16_t>(memberIndex), &member) ||
                            member.acked || member.tombstoned ||
                            !engine.timelineArms.Observe(member.token, &arm) ||
                            arm.state != harken::ArmState::Prepared ||
                            !SameCanonicalDecision(arm.parentGroup.decision, decision) ||
                            arm.memberIndex != memberIndex || arm.startedBlockSequence != 0 ||
                            arm.tombstoneAudioSequence != 0 || arm.finalSourcePublished) return false;
                        std::uint32_t matches = 0;
                        for (std::uint32_t index = 0; index < scratch.voiceStartCount; ++index) {
                            const auto& voice = scratch.voiceStarts[index];
                            if (!harken::Engine::SameOriginalSingleArm(voice.arm, member.token)) continue;
                            if (!voice.prepared || !voice.armOwnershipHeld ||
                                !harken::Engine::SameOriginalSingleArm(voice.armPreparation.arm, member.token) ||
                                !SameCanonicalDecision(voice.armPreparation.parentGroup.decision, decision) ||
                                voice.armPreparation.memberIndex != memberIndex) return false;
                            ++matches;
                        }
                        if (matches != 1u) return false;
                    }
                }
            }
            if (!engine.armGroups.CancelBeforePublication(*group)) return false;
            receipt = next;
            *group = {};
        }
        return true;
    };
    if (scratch.row != nullptr && !cancelGroups(*scratch.row, scratch.variableControlInstance,
            scratch.variableControlOwnerContext)) return false;
    for (std::uint32_t index = 0; index < scratch.variableControlNestedVariableControlCount; ++index) {
        if (!scratch.variableControlNestedServices[index].Valid()) {
            if (scratch.variableControlNestedVariableControls[index].Valid() ||
                scratch.variableControlNestedDecisions[index].Valid() ||
                scratch.storage.nestedContinuousDecisions[index].Valid()) return false;
            continue;
        }
        auto* nested = engine.ResolvePlayableService(scratch.variableControlNestedServices[index]);
        if (nested == nullptr || !cancelGroups(*nested, scratch.variableControlNestedVariableControls[index],
                scratch.variableControlNestedOwnerContexts[index])) return false;
    }
    return true;
}

harken::EngineActionPlayScratch* ResolveSelectionProducer(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    const auto token = scratch.storage.selectionProducer;
    if (!token.Valid()) {
        const auto& selection = scratch.storage.initialSelection;
        return scratch.storage.musicSelection.enabled && selection.BoundFor(scratch.storage.generation) &&
            selection.identity.operationIndexed && selection.identity.perOperationFrames &&
            selection.preparation.mode == harken::EngineSelectionPreparationMode::PendingInitial &&
            selection.preparation.replacementOwner == nullptr ? &scratch : nullptr;
    }
    auto* root = FindFrontierAttempt(engine, token);
    if (root == nullptr || root->storage.selectionProducer.slot != token.slot ||
        root->storage.selectionProducer.generation != token.generation ||
        !root->storage.initialSelection.BoundFor(token.generation) ||
        !root->storage.musicSelection.enabled || !root->storage.initialSelection.identity.operationIndexed ||
        !root->storage.initialSelection.identity.perOperationFrames) return nullptr;
    if (&scratch != root && scratch.storage.initialSelection.attemptGeneration != 0 &&
        (!scratch.storage.initialSelection.BoundFor(scratch.storage.generation) ||
         !harken::Engine::SameSelectionProducerIdentity(scratch.storage.initialSelection.identity,
             root->storage.initialSelection.identity))) return nullptr;
    return root;
}

bool DecorateSelectionProducerRequest(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, ContainerTraversalRequest& request) noexcept {
    if (!scratch.storage.selectionProducer.Valid() && !scratch.storage.musicSelection.enabled) return true;
    auto* producer = ResolveSelectionProducer(engine, scratch);
    if (producer == nullptr || !producer->storage.initialSelectionBatch.Empty()) return false;
    auto& choices = producer->storage.musicSelection;
    const auto& identity = producer->storage.initialSelection.identity;
    if (!choices.PrepareNext()) return false;
    request.worldGeneration = identity.world;
    request.worldSemanticFingerprint = identity.worldSemanticFingerprint;
    request.rootStableId = identity.rootStableId;
    request.callerSeed = identity.callerSeed;
    request.acceptedPostOrdinal = identity.acceptedPostOrdinal;
    request.ticket = identity.ticket;
    request.eventIndex = identity.eventBegin;
    request.operationIndex = choices.count;
    request.ownership = ContainerTraversalOwnership::PreparedToken;
    request.delta = nullptr;
    request.prepared = &choices.prepared[choices.count];
    request.preparation = producer->storage.initialSelection.preparation;
    request.materializedOrdinal = &choices.ordinals[choices.count];
    choices.frames[choices.count] = request.executeFrame;
    return true;
}

bool IssueInitialSelectionBatch(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    auto& storage = scratch.storage;
    if (storage.selectionProducer.Valid()) {
        auto* producer = ResolveSelectionProducer(engine, scratch);
        if (producer == nullptr) return false;
        if (producer != &scratch) return storage.initialSelectionBatch.Empty() && scratch.selectionPlayCount == 0;
    }
    if (storage.initialSelection.preparation.mode == harken::EngineSelectionPreparationMode::Legacy)
        return storage.initialSelectionBatch.Empty() ||
            (storage.initialSelection.BoundFor(storage.generation) &&
             storage.initialSelectionBatch.MatchesOwner(&engine.selectionMemory, storage.initialSelection.identity));
    if (storage.initialSelection.preparation.mode != harken::EngineSelectionPreparationMode::PendingInitial)
        return false;
    if (!storage.initialSelectionBatch.Empty())
        return storage.initialSelectionBatch.MatchesOwner(&engine.selectionMemory, storage.initialSelection.identity);
    if (storage.musicSelection.enabled) {
        auto& operations = storage.musicSelection;
        if (scratch.selectionPlayCount != 0 || !storage.initialSelection.BoundFor(storage.generation) ||
            !storage.initialSelection.identity.operationIndexed ||
            storage.initialSelection.preparation.replacementOwner != nullptr || !operations.PrepareMembers()) return false;
        return storage.initialSelectionBatch.Issue(engine.selectionMemory, storage.initialSelection.identity,
            operations.members.data(), operations.count, storage.initialSelection.executeFrame,
            operations.ordinals.data(), storage.initialSelection.identity.perOperationFrames
                ? operations.frames.data() : nullptr) == harken::SelectionMemoryStatusV1::Ok &&
            storage.initialSelectionBatch.MatchesMaterialized();
    }
    if (scratch.selectionPlayCount > scratch.selectionPlays.size()) return false;
    std::array<harken::PreparedSelectionPlayV1*, harken::kSelectionPathNodeCapacity> members{};
    for (std::uint32_t index = 0; index < scratch.selectionPlayCount; ++index) {
        if (!scratch.selectionPlays[index].Valid()) return false;
        members[index] = &scratch.selectionPlays[index];
    }
    return storage.initialSelection.IssueBatch(engine.selectionMemory, storage.initialSelectionBatch,
        storage.generation, members.data(), scratch.selectionPlayCount) == harken::SelectionMemoryStatusV1::Ok &&
        storage.initialSelectionBatch.MatchesMaterialized();
}

bool RegisterInitialSelectionOwners(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    if (!IssueInitialSelectionBatch(engine, scratch)) return false;
    if (scratch.storage.selectionProducer.Valid() && ResolveSelectionProducer(engine, scratch) != &scratch)
        return true;
    if (scratch.storage.initialSelection.preparation.mode == harken::EngineSelectionPreparationMode::PendingInitial) {
        using Context = harken::EngineActionPlayScratch::PreparedPendingSelectionOwnerContext;
        auto& context = scratch.pendingSelectionOwnerContext;
        context = {&scratch.storage, scratch.storage.generation, &engine.selectionMemory};
        return RegisterFrontierPreparedOwner(scratch, &context, Context::Validate, Context::Commit, Context::Cancel);
    }
    for (std::uint32_t index = 0; index < scratch.selectionPlayCount; ++index) {
        auto& context = scratch.selectionOwnerContexts[index];
        context = {&engine.selectionMemory, &scratch.selectionPlays[index], false};
        if (!RegisterFrontierPreparedOwner(scratch, &context, ValidatePreparedSelectionOwner,
                CommitPreparedSelectionOwner, CancelPreparedSelectionOwner)) return false;
    }
    return true;
}

bool RegisterCurrentFrontierVoiceOwners(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    while (scratch.frontierCurrentVoiceOwnerCount < scratch.voiceStartCount) {
        const auto index = scratch.frontierCurrentVoiceOwnerCount;
        auto& context = scratch.voiceStarts.Owners()[index];
        context = {&engine, &scratch.voiceStarts[index], false};
        if (!RegisterFrontierPreparedOwner(scratch, &context,
                ValidatePreparedTimelineVoiceOwner, CommitPreparedTimelineVoiceOwner,
                CancelPreparedTimelineVoiceOwner)) return false;
        ++scratch.frontierCurrentVoiceOwnerCount;
    }
    return true;
}

} // namespace harken_api
