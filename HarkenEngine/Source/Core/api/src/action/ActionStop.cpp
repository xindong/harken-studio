#include "ActionStop.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../PrivateVcPageCohortFaultForTest.h"
#include "../TopologySlotPlan.h"
#include "../container/ContainerEntry.h"
#include "../container/QueuePlayback.h"
#include "../container/RandomSequencePlayback.h"
#include "../container/TraversalPlan.h"
#include "../control/Audibility.h"
#include "../playback/ChildHandoff.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/PreparationContracts.h"
#include "../playback/ServicePreparation.h"
#include "../playback/VoiceInstallPlan.h"
#include "../schedule/MaterializedSchedule.h"
#include "ActionAdmissionPlan.h"
#include "ActionPublication.h"
#include "ActionReservation.h"
#include "ActionSelection.h"
#include "ImmediatePlan.h"

#include "harken/abi/TimelineStopContract.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <memory>
#include <utility>

namespace harken_api {

bool ReserveNativeQueueResetStopLane(harken::Engine& engine,
    harken::EnginePreparedAuthoredStop& prepared, std::uint32_t controlSlot) noexcept {
    auto& control = engine.authoredStopResources[controlSlot];
    if (!control.nativeQueueReplacement.Valid() || !control.arm.Valid() || control.nativeStopLaneOwner.Valid()) return false;
    harken::EngineAuthoredStopResource* none = nullptr;
    auto slot = prepared.firstResource;
    for (std::uint32_t count = 0; count < prepared.resourceCount; ++count) {
        if (slot >= engine.authoredStopResources.size()) return false;
        auto& candidate = engine.authoredStopResources[slot];
        if (candidate.nativeQueueReplacement.slot == control.nativeQueueReplacement.slot &&
            candidate.nativeQueueReplacement.generation == control.nativeQueueReplacement.generation &&
            candidate.nativeReplacementDomain == control.nativeReplacementDomain && candidate.fence &&
            !candidate.fence->decision.Valid() && candidate.operationSlot == control.operationSlot) {
            if (none != nullptr) return false;
            none = &candidate;
        }
        slot = candidate.nextResource;
    }
    const harken::ImmediateLaneDemand demand{control.originalPlainEventCapacity + (none == nullptr ? 0u : 1u), 0, 0, 1};
    if (!engine.immediateActionLane.Reserve(control.originalPlainCohort, demand,
            &control.originalPlainLane, &control.nativeStopLaneOwner)) return false;
    control.nativeStopOwnerSlot = controlSlot;
    control.nativeStopOwnerGeneration = control.generation;
    if (none != nullptr) {
        none->originalPlainLane = control.originalPlainLane;
        none->nativeStopOwnerSlot = controlSlot;
        none->nativeStopOwnerGeneration = control.generation;
    }
    return true;
}

bool PrepareAuthoredStopResource(
    harken::Engine& engine, harken::EnginePreparedAuthoredStop& prepared,
    const harken::EngineTimelineVoiceInstallIdentity* installation,
    harken::DecisionToken decision, harken::CommandRecord* attach,
    const harken::EngineActionPlayScratch* originalPlainSource = nullptr,
    const harken::EngineActionQueueReplacementScratch* nativeReplacement = nullptr) noexcept {
    if (prepared.operationSlot >= engine.authoredStopRoots.size()) return false;
    auto& root = engine.authoredStopRoots[prepared.operationSlot];
    if (!root.operation || !root.operation->Active(root.operation->Identity())) return false;
    const auto identity = root.operation->Identity();
    if (installation != nullptr && (attach == nullptr ||
        AuthoredStopPublicRoot(engine, installation->rootInstance) != identity.root ||
        installation->renderHandle == 0)) {
        return false;
    }
    std::uint32_t slot = 0;
    for (; slot < engine.authoredStopResources.size(); ++slot) {
        const auto& candidate = engine.authoredStopResources[slot];
        if (candidate.operationSlot == UINT32_MAX && candidate.generation < UINT32_MAX) break;
    }
    if (slot == engine.authoredStopResources.size()) return false;
    auto& resource = engine.authoredStopResources[slot];
    ++resource.generation;
    resource.operationSlot = prepared.operationSlot;
    resource.prepared = true;
    resource.nextResource = prepared.firstResource;
    prepared.firstResource = slot;
    ++prepared.resourceCount;
    const auto generation = (resource.generation << 32) | slot;
    resource.runtime.generation = generation;
    resource.runtime.payloads = resource.payloads.data();
    if (originalPlainSource != nullptr &&
        !CaptureOriginalPlainStopSource(engine, resource, *originalPlainSource)) return false;
    if (nativeReplacement != nullptr &&
        !CaptureNativeQueueResetStopSource(engine, resource, *nativeReplacement)) return false;
    if (installation != nullptr && resource.originalPlainSelected) {
        if (!harken::OriginalSourceSubmissionRegistry::SameToken(
                installation->startArm, resource.originalPlainSource) ||
            installation->renderHandle != (nativeReplacement != nullptr
                ? nativeReplacement->successorStarts[0].renderHandle : originalPlainSource->voiceStarts[0].renderHandle))
            return false;
        resource.installation = {installation->renderHandle, installation->target, installation->releaseObserver};
        resource.originalPlainEventCapacity = root.fadeStartFrame < identity.stopFrame ? 2u : 1u;
        const auto input = OriginalPlainControlInput(engine, resource);
        const auto* holder = nativeReplacement == nullptr ? nullptr : engine.OriginalQueueReplacementFor(*nativeReplacement);
        if (!(nativeReplacement != nullptr
                ? holder != nullptr && engine.originalQueueReplacementSpans->PrepareSourceAuthoredControl(
                    holder->selected, engine.timelineArms, input, &resource.arm)
                : engine.timelineArms.PreparePendingAuthoredControl(input, &resource.arm))) return false;
        if (nativeReplacement != nullptr && !ReserveNativeQueueResetStopLane(engine, prepared, slot)) return false;
        *attach = {};
        attach->opcode = harken::kOpcodePlay;
        auto& play = attach->payload.play;
        play.batch.batchVersion = harken::kPlayLedBatchVersion;
        play.batch.batchKind = harken::PlayLedBatchKind::TimelineControlArm;
        play.batch.batchCommandCount = 1;
        play.batch.armToken = (static_cast<std::uint64_t>(resource.arm.generation) << 32) | resource.arm.slot;
        play.handle = installation->renderHandle;
        play.sourceIdentity = installation->renderHandle;
        return true;
    }
    std::uint32_t eventCount = 0;
    if (installation != nullptr) {
        resource.installation = {installation->renderHandle, installation->target, installation->releaseObserver};
        resource.dispatchFrame = std::min(identity.stopFrame,
            std::max(root.fadeStartFrame, installation->onsetFrame));
        const auto deadline = resource.dispatchFrame / engine.config.blockFrames *
            engine.config.blockFrames;
        if (!engine.timelineArms.Prepare(
                static_cast<std::uint32_t>(installation->renderHandle),
                static_cast<std::uint32_t>(installation->renderHandle >> 32),
                resource.dispatchFrame, deadline, generation, installation->target,
                &resource.arm, harken::TimelineArmOperationKind::TransientControl)) return false;
        if (root.fadeStartFrame < identity.stopFrame &&
            installation->onsetFrame < identity.stopFrame) {
            auto& payload = resource.payloads[eventCount];
            payload.kind = harken::TimelineEventKind::Envelope;
            payload.envelopeDirection = harken::TimelineEnvelopeDirection::FadeOut;
            payload.reserved = harken::kTimelineEventTransientControlArm;
            payload.envelopeIndex = 1;
            payload.target = installation->target;
            payload.envelopeStartFrame = root.fadeStartFrame;
            payload.envelopeEndFrame = identity.stopFrame;
            payload.authoredFadeOutCandidate = true;
            auto& event = resource.events[eventCount++];
            event.executeFrame = resource.dispatchFrame;
            event.subeventPhase = 30;
            event.authoredFadeOutCandidate = true;
        }
        *attach = {};
        attach->opcode = harken::kOpcodePlay;
        auto& play = attach->payload.play;
        play.batch.batchVersion = harken::kPlayLedBatchVersion;
        play.batch.batchKind = harken::PlayLedBatchKind::TimelineControlArm;
        play.batch.batchCommandCount = 1;
        play.batch.armToken = (static_cast<std::uint64_t>(resource.arm.generation) << 32) |
            resource.arm.slot;
        play.handle = installation->renderHandle;
        play.sourceIdentity = installation->renderHandle;
    } else {
        resource.dispatchFrame = identity.stopFrame;
        harken::DecisionFuturePin pin;
        if (decision.Valid() && !engine.decisions.AcquireFuturePin(decision, &pin)) return false;
        resource.fence.emplace(&*root.operation, identity, decision,
                               &resource.runtime, generation, std::move(pin));
        resource.runtime.role = harken::TimelineProgramRole::AuthoredStopFence;
        resource.runtime.authoredStopFence = &*resource.fence;
    }
    auto& payload = resource.payloads[eventCount];
    payload.kind = harken::TimelineEventKind::Stop;
    payload.reserved = harken::kTimelineEventAuthoredRootStop |
        (installation != nullptr ? harken::kTimelineEventTransientControlArm : 0);
    payload.authoredStopOperation = identity;
    payload.controlCause = root.controlCause;
    if (installation != nullptr) payload.target = installation->target;
    payload.envelopeEndFrame = identity.stopFrame;
    payload.authoredFadeOutCandidate = eventCount != 0;
    auto& stopEvent = resource.events[eventCount];
    stopEvent.executeFrame = identity.stopFrame;
    stopEvent.subeventPhase = 50;
    stopEvent.authoredFadeOutCandidate = eventCount != 0;
    ++eventCount;
    for (std::uint32_t index = 0; index < eventCount; ++index) {
        resource.events[index].executionOrdinal = identity.executionOrdinal;
        resource.events[index].eventIndex = index;
        resource.events[index].payload = index;
        resource.events[index].armToken = resource.arm;
    }
    resource.runtime.generation = generation;
    resource.runtime.payloads = resource.payloads.data();
    resource.runtime.payloadCount = eventCount;
    if (resource.originalPlainSelected) {
        resource.originalPlainEventCapacity = eventCount;
        return true;
    }
    harken::TransactionRequest request{};
    request.transportEpoch = engine.timelinePool.Epoch();
    request.ownerInstanceHandle = identity.root;
    request.ownerInstanceScheduleEpoch = identity.sourceEpoch;
    request.program = {generation, &resource.runtime};
    request.armToken = resource.arm;
    request.events = resource.events.data();
    request.eventCount = eventCount;
    return engine.timelinePool.PrepareTransactionBatch(
        &request, 1, engine.timelinePool.PublishCutoffFrame(), &resource.transactions) ==
        harken::ReserveRefusal::None;
}

bool PrepareInheritedAuthoredStopDecision(
    harken::Engine& engine, harken::PlayableInstanceHandle root, std::uint64_t onset,
    harken::DecisionToken decision, harken::EnginePreparedAuthoredStop& prepared) noexcept {
    const auto slot = FindAuthoredStopOperation(engine, root);
    if (slot == UINT32_MAX) return true;
    const auto& operation = engine.authoredStopRoots[slot];
    if (onset >= operation.operation->Identity().stopFrame) return false;
    if (prepared.operationSlot != UINT32_MAX && prepared.operationSlot != slot) return false;
    prepared.operationSlot = slot;
    if (!decision.Valid()) return true;
    for (const auto& resource : engine.authoredStopResources) {
        if (resource.operationSlot == slot && !resource.retiring && resource.fence &&
            resource.fence->decision.slot == decision.slot &&
            resource.fence->decision.generation == decision.generation) return true;
    }
    return PrepareAuthoredStopResource(engine, prepared, nullptr, decision, nullptr);
}

bool PrepareInheritedAuthoredStop(
    harken::Engine& engine, harken::PlayableInstanceHandle root, std::uint64_t onset,
    harken::DecisionToken decision, harken::EnginePreparedTimelineVoiceStart& prepared,
    const harken::EngineActionQueueReplacementScratch* nativeReplacement) noexcept {
    if (!PrepareInheritedAuthoredStopDecision(
            engine, root, onset, decision, prepared.inheritedStop)) return false;
    if (prepared.inheritedStop.operationSlot == UINT32_MAX) return true;
    harken::EngineTimelineVoiceInstallIdentity installation{};
    if (!engine.CaptureTimelineVoiceInstallIdentity(prepared.renderHandle, &installation) ||
        installation.rootInstance != root || installation.onsetFrame != onset ||
        prepared.commandCount >= prepared.commands.size() ||
        !PrepareAuthoredStopResource(engine, prepared.inheritedStop, &installation, {},
                                    &prepared.commands[prepared.commandCount], nullptr, nativeReplacement)) return false;
    ++prepared.commandCount;
    return true;
}

void RetireCommittedAuthoredStopResources(
    harken::Engine& engine, harken::EnginePreparedAuthoredStop& resources) noexcept {
    auto slot = resources.firstResource;
    for (std::uint32_t index = 0; index < resources.resourceCount; ++index) {
        if (slot >= engine.authoredStopResources.size()) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return;
        }
        auto& resource = engine.authoredStopResources[slot];
        resource.retiring = true;
        if (ReturnOriginalPlainStopReference(engine, resource, engine.mixer.BlocksRendered())) {
            if (resource.fence) (void)resource.fence->DisarmAndReleaseDecisionPin();
            if (resource.arm.Valid()) (void)AbortTimelineArm(engine, resource.arm);
        }
        slot = resource.nextResource;
    }
    resources = {};
}

bool PrepareAuthoredStopOperation(
    harken::Engine& engine, harken::PlayableInstanceHandle handle,
    harken::ActionFiringHandle firing,
    std::uint32_t executionOrdinal, std::uint64_t fadeStart, std::uint64_t silence,
    harken::EnginePreparedAuthoredStop& prepared,
    const harken::MonitorControlCause& cause,
    const harken::EngineActionPlayScratch* originalPlainSource = nullptr,
    const harken::EngineActionQueueReplacementScratch* nativeReplacement = nullptr) noexcept {
    if (prepared.operationSlot != UINT32_MAX || fadeStart > silence) return false;
    std::uint32_t slot = 0;
    for (; slot < engine.authoredStopRoots.size(); ++slot) {
        const auto& candidate = engine.authoredStopRoots[slot];
        if (!candidate.operation && candidate.generation != UINT64_MAX) break;
    }
    if (slot == UINT32_MAX || !engine.authoredStopRoots.ConstructThrough(slot + 1u)) return false;
    auto& root = engine.authoredStopRoots[slot];
    if (!engine.playableInstances.PrepareDelayedCancellation(
            handle, firing, executionOrdinal, &root.cancellation)) return false;
    ++root.generation;
    root.controlCause = cause;
    root.fadeStartFrame = fadeStart;
    root.committed = false;
    root.applied = false;
    root.cancellationPending = false;
    root.detachObserverPending = false;
    root.operation.emplace(harken::AuthoredStopOperationIdentity{
        slot, root.generation, handle, root.cancellation.SourceEpoch(), firing, executionOrdinal, silence});
    engine.authoredStopRootPrefixCount = std::max(engine.authoredStopRootPrefixCount, slot + 1u);
    prepared.operationSlot = slot;
    prepared.ownsOperation = true;
    return PrepareAuthoredStopResource(engine, prepared, nullptr, {}, nullptr, originalPlainSource, nativeReplacement);
}

bool CommitPreparedAuthoredStop(
    harken::Engine& engine, harken::EnginePreparedAuthoredStop& prepared,
    harken::LogicCommitSequence sequence) noexcept {
    if (prepared.operationSlot == UINT32_MAX) return true;
    if (prepared.operationSlot >= engine.authoredStopRoots.size()) return false;
    auto& root = engine.authoredStopRoots[prepared.operationSlot];
    if (!root.operation || (prepared.ownsOperation &&
        !engine.playableInstances.CommitPreparedDelayedCancellation(&root.cancellation))) {
        return false;
    }
    auto slot = prepared.firstResource;
    std::uint32_t last = UINT32_MAX;
    for (std::uint32_t index = 0; index < prepared.resourceCount; ++index) {
        if (slot >= engine.authoredStopResources.size()) return false;
        auto& resource = engine.authoredStopResources[slot];
        if (resource.originalPlainSelected) {
            resource.nativeStopSequence = sequence;
            if (resource.arm.Valid() && resource.nativeQueueReplacement.Valid()) {
                if (!resource.nativeControlCommit.Valid() ||
                    resource.originalControlHeader.State() != harken::CommandQueue::OriginalRangeState::Prepared) return false;
                harken::TimelineArmTable::ConsumePreparedCommit(std::move(resource.nativeControlCommit));
            } else if (resource.arm.Valid()) {
                harken::TimelineArmTable::PreparedCommitProof proof;
                if (resource.originalControlHeader.State() != harken::CommandQueue::OriginalRangeState::Prepared ||
                    !engine.timelineArms.ProvePendingAuthoredControlCommit(resource.arm,
                        OriginalPlainControlInput(engine, resource), &proof)) return false;
                engine.timelineArms.ConsumePreparedCommit(std::move(proof));
            }
        } else if ((resource.arm.Valid() && !engine.timelineArms.CommitPrepared(resource.arm)) ||
            !engine.timelinePool.CommitPreparedTransactionBatch(&resource.transactions, sequence)) {
            return false;
        }
        resource.prepared = false;
        resource.committed = true;
        last = slot;
        slot = resource.nextResource;
    }
    if (last != UINT32_MAX) {
        engine.authoredStopResources[last].nextResource = root.firstResource;
        root.firstResource = prepared.firstResource;
        root.resourceCount += prepared.resourceCount;
    }
    root.committed = true;
    prepared = {};
    return true;
}

void DisarmAuthoredStopDecision(
    harken::Engine& engine, harken::DecisionToken decision) noexcept {
    if (!decision.Valid()) return;
    for (auto& resource : engine.authoredStopResources) {
        if (resource.fence && resource.fence->decision.slot == decision.slot &&
            resource.fence->decision.generation == decision.generation) {
            resource.retiring = true;
            (void)resource.fence->DisarmAndReleaseDecisionPin();
        }
    }
}

harken::EngineQueueProgramBank* ReserveQueueProgramBank(harken::Engine& engine) noexcept {
    return engine.ReserveOriginalQueueBank();
}

bool PrepareQueueProgramColumns(harken::Engine& engine, harken::EngineQueueProgramBank& bank,
    harken::QueueScheduleShape shape) noexcept {
    if (bank.scheduleStorageLoan.Valid()) return bank.Shape().Covers(shape);
    return engine.queueScheduleStorage.Acquire(bank, shape, &bank.scheduleStorageLoan,
        [&]() noexcept { return engine.AllowNativeBackingAllocation(); });
}

harken::EngineQueueProgramBank* ReserveQueueProgramBank(harken::Engine& engine,
    harken::QueueScheduleShape shape) noexcept {
    auto* bank = engine.ReserveOriginalQueueBank();
    if (bank == nullptr) return nullptr;
    if (PrepareQueueProgramColumns(engine, *bank, shape)) return bank;
    const bool returned = engine.ResetOriginalQueueBank(*bank);
    assert(returned);
    (void)returned;
    return nullptr;
}

bool ResetQueueProgramBank(harken::Engine& engine,
    harken::EngineQueueProgramBank& bank) noexcept {
    return engine.ResetOriginalQueueBank(bank);
}

bool CancelQueueProgramBank(harken::Engine& engine,
    harken::EngineQueueProgramBank*& bank) noexcept {
    return engine.CancelOriginalQueueBank(bank);
}

bool CancelAuthoredStopOperation(
    harken::Engine& engine, harken::EngineAuthoredStopRoot& root,
    bool detachObserver) noexcept {
    if (!root.operation) return true;
    root.cancellationPending = true;
    root.detachObserverPending = root.detachObserverPending || detachObserver;
    auto slot = root.firstResource;
    bool disarmed = true;
    // Applying descriptors retain the operation until their exact audio use ends.
    // Disarm every descriptor before retiring arms or cancelling the operation.
    for (std::uint32_t count = 0; count < root.resourceCount; ++count) {
        if (slot >= engine.authoredStopResources.size()) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        auto& resource = engine.authoredStopResources[slot];
        if (!ReturnOriginalPlainStopReference(engine, resource, engine.mixer.BlocksRendered())) {
            disarmed = false;
            slot = resource.nextResource;
            continue;
        }
        if (resource.fence) {
            if (resource.fence->operation != &*root.operation ||
                resource.fence->identity != root.operation->Identity()) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
            disarmed = resource.fence->DisarmAndReleaseDecisionPin() && disarmed;
        }
        slot = resource.nextResource;
    }
    if (!disarmed || root.operation->Cancel() ==
        harken::AuthoredStopCancelDisposition::DeferredApplying) return false;
    if (root.detachObserverPending && root.cancellation.Handle() != 0) {
        // A source epoch change does not return the original observer capability.
        if (!engine.playableInstances.CancelDelayedCancellation(&root.cancellation) &&
            root.cancellation.Handle() != 0) return false;
    }
    root.cancellationPending = false;
    root.detachObserverPending = false;
    slot = root.firstResource;
    for (std::uint32_t count = 0; count < root.resourceCount; ++count) {
        auto& resource = engine.authoredStopResources[slot];
        resource.retiring = true;
        if (resource.arm.Valid()) (void)AbortTimelineArm(engine, resource.arm);
        slot = resource.nextResource;
    }
    return true;
}

bool ClearQueueCompletionOwner(
    harken::Engine& engine, VnVoiceHandle render,
    const harken::KnownCompletionPredicateV1& completion) noexcept {
    if (!harken::IsBoundKnownCompletionPredicate(completion)) return true;
    const auto renderOwner = engine.ledger.OwnerForRender(render);
    return (!renderOwner.live || engine.ledger.ClearCompletionMutationExact(
                renderOwner.ledgerSlot, {completion.occurrence, completion.owner})) &&
        engine.timelineOccurrences.ClearCompletionOwnerExact(completion.occurrence, completion.owner);
}

void PrepareAuthoredStopQueueRetirement(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept {
    if (!row.queueMode) return;
    if (row.HasFeatureArrays() && ClearQueueCompletionOwner(engine, row.renderHandle,
            row.QueuePayload().queueCurrentCompletion)) {
        row.QueuePayload().queueCurrentCompletion = {};
    }
    if (!row.HasFeatureArrays() ||
        ClearQueueCompletionOwner(engine, row.QueuePayload().queueSuccessorRenderHandle,
            row.QueueFiling().queueSuccessorCompletion)) {
        if (row.HasFeatureArrays()) row.QueueFiling().queueSuccessorCompletion = {};
        if (row.HasFeatureArrays()) row.QueueFiling().queueSuccessorSignalOnlyNoOverlap = false;
        if (row.HasFeatureArrays()) row.QueuePayload().queueSuccessorOwner = {};
    }
    row.queueAbortRequested = true;
    row.queueNaturalEnd = true;
    row.queueSignalOnlyNoOverlap = false;
}

void ServiceAuthoredStops(
    harken::Engine& engine, std::uint64_t observed, std::uint64_t* blockingFrame,
    std::uint64_t* requiredPublicationFrame) noexcept {
    if (engine.authoredStopRootPrefixCount == 0) return;
    const auto blockFrames = engine.config.blockFrames;
    const auto observedFrame = observed > UINT64_MAX / blockFrames ? UINT64_MAX : observed * blockFrames;
    // Retained cleanup can outlive its operation, so the used prefix never shrinks.
    for (std::uint32_t index = 0; index < engine.authoredStopRootPrefixCount; ++index) {
        auto& root = engine.authoredStopRoots[index];
        if (root.retainedPreparation.operationSlot != UINT32_MAX) {
            if (!CancelPreparedAuthoredStop(engine, root.retainedPreparation)) continue;
            root.committed = false;
        }
        if (!root.committed || !root.operation) continue;
        if (root.cancellationPending && !CancelAuthoredStopOperation(engine, root)) continue;
        const auto identity = root.operation->Identity();
        harken::PlayableRetirementObserver observer{};
        if (!root.applied && (!engine.playableInstances.ValidateStamp(identity.root, identity.sourceEpoch) ||
            !engine.playableInstances.CaptureRetirementObserver(identity.root, &observer) ||
            observer.actionFiring != identity.actionFiring ||
            observer.actionExecutionOrdinal != identity.executionOrdinal)) {
            if (!CancelAuthoredStopOperation(engine, root)) continue;
        }
        bool ready = true;
        bool deadlineFailed = false;
        bool hasUnselectedResources = false;
        std::uint64_t earliest = identity.stopFrame;
        auto slot = root.firstResource;
        for (std::uint32_t count = 0; count < root.resourceCount; ++count) {
            auto& resource = engine.authoredStopResources[slot];
            if (resource.originalPlainSelected) {
                if (resource.installation.renderHandle != 0 &&
                    engine.voices.ReleaseObserved(resource.installation.releaseObserver)) resource.retiring = true;
                if (resource.retiring && ReturnOriginalPlainStopReference(engine, resource, observed)) {
                    if (resource.fence) (void)resource.fence->DisarmAndReleaseDecisionPin();
                    if (resource.arm.Valid()) {
                        (void)AbortTimelineArm(engine, resource.arm);
                        const auto rangeState = resource.originalControlHeader.State();
                        if (rangeState != harken::CommandQueue::OriginalRangeState::Prepared &&
                            rangeState != harken::CommandQueue::OriginalRangeState::Published &&
                            resource.ReturnOriginalControlHeaderAfterDisposition())
                            (void)DropTimelineArm(engine, resource.arm, observed);
                    }
                }
                slot = resource.nextResource;
                continue;
            }
            hasUnselectedResources = true;
            if (resource.installation.renderHandle != 0 &&
                engine.voices.ReleaseObserved(resource.installation.releaseObserver)) {
                resource.retiring = true;
            }
            if (resource.fence && resource.fence->Access() != harken::AuthoredStopFenceAccess::Armed) {
                (void)resource.fence->DisarmAndReleaseDecisionPin();
            }
            if (resource.retiring) {
                if (resource.fence) (void)resource.fence->DisarmAndReleaseDecisionPin();
                if (resource.arm.Valid()) (void)DropTimelineArm(engine, resource.arm, observed);
            } else if (resource.arm.Valid()) {
                harken::ArmState state{};
                std::uint64_t ack = 0;
                earliest = std::min(earliest, resource.dispatchFrame);
                const auto quantum = resource.dispatchFrame / blockFrames;
                const bool ackRead = engine.timelineArms.AckSnapshot(resource.arm, &state, &ack);
                const bool alreadyPublished = state == harken::ArmState::Published ||
                    state == harken::ArmState::Started || state == harken::ArmState::AudioClaimed;
                const bool timely = ackRead && (alreadyPublished ||
                    IsTimelyTimelineArmAck(state, ack, observed, quantum));
                ready = ready && timely;
                deadlineFailed = deadlineFailed || (!timely && observed >= quantum);
            }
            slot = resource.nextResource;
        }
        const auto applied = root.operation->AppliedAudioSequence();
        // Stop execution precedes worker completion. An unfinished quantum can
        // already tombstone its arms without publishing the completed block.
        if (applied > observed) continue;
        if (!root.applied && root.operation->Active(identity) &&
            observedFrame > identity.stopFrame && applied != 0 && applied <= observed &&
            engine.playableInstances.ActivateDelayedCancellation(&root.cancellation,
                MonitorCauseForInstance(engine, identity.root, root.controlCause))) {
            root.applied = true;
            RecordPlayableControlTree(engine, identity.root, root.controlCause);
            for (auto& row : engine.playableServices) {
                if (AuthoredStopPublicRoot(engine, row.rootInstance) == identity.root) {
                    engine.SetPlayableServiceNeedsWork(row, true);
                    PrepareAuthoredStopQueueRetirement(engine, row);
                    row.pendingControlCause = root.controlCause;
                    (void)engine.playableInstances.CaptureControlCause(row.rootInstance, &row.pendingControlCause);
                    row.controlReason = harken::PlayableControlReason::StopRequested;
                    row.controlLifecycle = harken::PlayableControlLifecycle::Cancelling;
                    row.phase = harken::EnginePlayableStartPhase::Cancelling;
                    row.pendingFutureCount = 0;
                }
            }
            CancelAuthoredStopOperation(engine, root);
        }
        if (hasUnselectedResources && root.operation->Active(identity) && !root.applied) {
            if (deadlineFailed) {
                if (!engine.playableInstances.ActivateDelayedCancellation(&root.cancellation)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                }
                CancelAuthoredStopOperation(engine, root);
                for (auto& row : engine.playableServices) {
                    if (AuthoredStopPublicRoot(engine, row.rootInstance) == identity.root) {
                        engine.SetPlayableServiceNeedsWork(row, true);
                        PrepareAuthoredStopQueueRetirement(engine, row);
                        row.pendingFutureCount = 0;
                        row.controlReason = harken::PlayableControlReason::Deadline;
                        row.controlLifecycle = harken::PlayableControlLifecycle::Cancelling;
                        row.phase = harken::EnginePlayableStartPhase::Cancelling;
                    }
                }
            } else if (!ready) {
                *blockingFrame = std::min(*blockingFrame, earliest);
            } else {
                // A live native group can retain old pages while Stop follows the audio clock.
                const auto lead = static_cast<std::uint64_t>(
                    engine.timelinePool.PublishLeadQuanta() - 1u) * blockFrames;
                const auto rollingFrame = observedFrame > UINT64_MAX - lead
                    ? UINT64_MAX : observedFrame + lead;
                *requiredPublicationFrame = std::max(*requiredPublicationFrame,
                    std::min(identity.stopFrame, rollingFrame));
                slot = root.firstResource;
                for (std::uint32_t count = 0; count < root.resourceCount; ++count) {
                    auto& resource = engine.authoredStopResources[slot];
                    harken::ArmState state{};
                    if (!resource.originalPlainSelected && !resource.retiring && resource.arm.Valid() &&
                        engine.timelineArms.State(resource.arm, &state) && state == harken::ArmState::Armed) {
                        const auto publication =
                            engine.timelineArms.PublishExact(resource.arm);
                        if (publication == harken::ArmPublishStatus::DeferredReservation)
                            *blockingFrame = std::min(*blockingFrame,
                                                      resource.dispatchFrame);
                        else if (publication != harken::ArmPublishStatus::Published)
                            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    }
                    slot = resource.nextResource;
                }
            }
        }
        auto* link = &root.firstResource;
        while (*link != UINT32_MAX) {
            auto& resource = engine.authoredStopResources[*link];
            const bool referenced = engine.timelinePool.HasProgramReference(
                {resource.runtime.generation, &resource.runtime}) ||
                (resource.originalPlainSelected && (!resource.originalPlainReferencesReturned ||
                 engine.immediateActionLane.HasProgramReference(
                     {resource.runtime.generation, &resource.runtime})));
            harken::ArmState state{};
            const bool terminalArm = !resource.arm.Valid() ||
                !engine.timelineArms.State(resource.arm, &state) ||
                (!resource.originalPlainSelected && state == harken::ArmState::Tombstoned);
            const auto fenceAccess = resource.fence ? resource.fence->Access() :
                harken::AuthoredStopFenceAccess::Disarmed;
            const bool releasedPin = fenceAccess != harken::AuthoredStopFenceAccess::Applying &&
                fenceAccess != harken::AuthoredStopFenceAccess::Prepared;
            const bool headerReturned = !resource.originalPlainSelected ||
                resource.originalControlHeader.State() == harken::CommandQueue::OriginalRangeState::Empty;
            if (!referenced && terminalArm && releasedPin && headerReturned) {
                if (!resource.retirementObserved) {
                    resource.retirementObserved = true;
                    resource.retirementAudioSequence = observed;
                } else if (observed > resource.retirementAudioSequence) {
                    if (resource.fence && !resource.fence->DisarmAndReleaseDecisionPin()) {
                        link = &resource.nextResource;
                        continue;
                    }
                    const auto next = resource.nextResource;
                    ResetAuthoredStopResource(resource);
                    *link = next;
                    --root.resourceCount;
                    continue;
                }
            }
            link = &resource.nextResource;
        }
        if (root.resourceCount == 0 && !root.operation->Active(identity) &&
            (!root.cancellation.Valid() || !engine.playableInstances.Classify(identity.root).live)) {
            root.cancellation = {};
            root.operation.reset();
            root.controlCause = {};
            root.committed = false;
        }
    }
}

bool TryQueueTimelineDeclickStop(
    harken::Engine& engine,
    harken::EngineTimelineOccurrence& occurrence) noexcept {
    if (!AdmitCommandBatch(engine, 1)) {
        return false;
    }
    harken::CommandRecord stop{};
    stop.opcode = harken::kOpcodeStop;
    stop.payload.stop.handle =
        (static_cast<std::uint64_t>(occurrence.arm.renderGeneration) << 32) |
        occurrence.arm.renderSlot;
    stop.payload.stop.fadeMs = harken::kTimelineStopDeclickMs;
    if (!engine.commands.TryPush(stop)) {
        return false;
    }
    occurrence.phase = harken::EngineTimelineOccurrencePhase::Stopping;
    return true;
}

bool TryReleaseOccurrenceAfterFence(
    harken::Engine& engine, harken::OccurrenceToken& token,
    std::uint64_t observedAudioSequence) noexcept {
    if (token.generation == 0) {
        return true;
    }
    if (engine.timelineOccurrences.StageOf(token) ==
        harken::OccurrenceStage::Preparing) {
        (void)engine.timelineOccurrences.Advance(
            token, harken::OccurrenceStage::Active);
    }
    if (engine.timelineOccurrences.StageOf(token) ==
        harken::OccurrenceStage::Active) {
        (void)engine.timelineOccurrences.Advance(
            token, harken::OccurrenceStage::LogicalDone);
    }
    if (engine.timelineOccurrences.StageOf(token) ==
        harken::OccurrenceStage::LogicalDone) {
        (void)engine.timelineOccurrences.Advance(
            token, harken::OccurrenceStage::AwaitingEventFence);
    }
    if (!engine.timelineOccurrences.ReleaseAfterFence(
            token, observedAudioSequence)) {
        return false;
    }
    token = {};
    return true;
}

void RetireTimelineOccurrence(harken::Engine& engine,
                              harken::EngineTimelineOccurrence& occurrence) {
    (void)TryReleaseOccurrenceAfterFence(
        engine, occurrence.occurrenceToken, 0);
    const harken::PlayableInstanceView owner =
        engine.playableInstances.Classify(occurrence.ownerInstance);
    if (owner.live) {
        (void)engine.playableInstances.AdvanceLifecycle(
            occurrence.ownerInstance,
            harken::PlayableLifecycle::LogicalComplete);
        (void)engine.playableInstances.AdvanceLifecycle(
            occurrence.ownerInstance,
            harken::PlayableLifecycle::AudibleRetiring);
        engine.ReleaseOriginalSingleRetirementHold(occurrence.ownerInstance);
        (void)engine.playableInstances.AdvanceLifecycle(
            occurrence.ownerInstance, harken::PlayableLifecycle::Retired);
    }
}

bool PlayableSelectionsAtHead(
    const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept {
    for (std::uint32_t i = 0; i < row.selectionDeltaCount; ++i) {
        const harken::SelectionDeltaViewV1 delta =
            engine.selectionMemory.Delta(row.selectionDeltas[i]);
        if (!delta.live || !delta.head ||
            delta.status != harken::SelectionMemoryStatusV1::Ok) {
            return false;
        }
    }
    return true;
}

void CancelPlayableSelections(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept {
    if (row.selectionCommitted) return;
    if (row.onsetSelection != nullptr && !row.onsetSelection->Cancel())
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    for (std::uint32_t i = row.selectionDeltaCount; i != 0; --i) {
        (void)engine.selectionMemory.CancelDelta(
            row.selectionDeltas[i - 1]);
    }
}

bool CommitPlayableSelections(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::TimelineArmObservation* startedSound) noexcept {
    if (row.selectionCommitted) return true;
    auto* parent = engine.ResolvePlayableService(row.parentService);
    if (parent != nullptr && parent->selectionDeltaCount != 0 && !parent->selectionCommitted &&
        parent->scheduleAggregate != nullptr && parent->scheduleAggregate->ordinary != nullptr &&
        parent->scheduleAggregate->ordinary->selectAtSoundOnset && !parent->scheduleAggregate->children.empty() &&
        parent->scheduleAggregate->children.front().service.owner == row.ownerInstance &&
        !CommitPlayableSelections(engine, *parent)) return false;
    if (!PlayableSelectionsAtHead(engine, row)) return false;
    if (row.onsetSelection != nullptr && !row.onsetSelection->Empty()) {
        harken::PendingSelectionBatchCommitV1 commit{};
        if (row.onsetSelection->CertifyMaterialized(row.startFrame, &row.parentChildOrdinal, 1, &row.startFrame)) {
            commit = row.onsetSelection->CommitInput();
        } else {
            if (startedSound == nullptr || startedSound->startedBlockSequence == 0) return false;
            commit = row.onsetSelection->StartedDirectSoundCommitInput(startedSound->actualStartFrame, row.parentChildOrdinal);
        }
        if (engine.selectionMemory.CommitPendingBatches(&commit, 1) != harken::SelectionMemoryStatusV1::Ok) return false;
        if (!row.onsetSelection->ReturnAfterCommit()) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
    }
    for (std::uint32_t i = 0; i < row.selectionDeltaCount; ++i) {
        if (engine.selectionMemory.CommitHead(row.selectionDeltas[i]) !=
            harken::SelectionMemoryStatusV1::Ok) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
    }
    row.selectionCommitted = true;
    return true;
}

bool CaptureDeferredActionStopRoots(
    ImmediateActionPlan& plan, std::uint32_t plannedStepIndex,
    std::uint32_t* outCount, std::unique_ptr<harken::Engine::DeferredTreeBacking>& futureTrees) noexcept {
    if (plan.engine == nullptr || plannedStepIndex >= plan.stepCount ||
        outCount == nullptr) {
        return false;
    }
    *outCount = 0;
    harken::Engine& engine = *plan.engine;
    const auto& planned = engine.actionStepPlanScratch[plannedStepIndex];
    const auto& authored = *planned.step;
    harken::PlayableKindV1 definitionKind{};
    harken::PlayableKind instanceKind{};
    if (authored.opcode != harken::ActionOpcodeV1::Stop ||
        !ResolveImmediateActionPlayableKind(
            authored.target.kind, &definitionKind, &instanceKind)) {
        plan.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }

    const std::uint32_t captureStart = plan.deferredPreparedCount;
    // Keep the capture on the observing firing. The original Play owns the
    // definition, and cancellation can return either firing independently.
    if (planned.deferredPlayCaptures && !ActionStopTimingIsLocal(authored)) {
        const auto add = [&](harken::ActionFiringHandle firing, std::uint32_t step,
                             const harken::PackPartitionLease& sourceLease) {
            if (plan.deferredPreparedCount == UINT32_MAX ||
                !engine.actionDeferredScratch.ConstructThrough(plan.deferredPreparedCount + 1u)) {
                plan.result = VN_BACKPRESSURE;
                return false;
            }
            auto& scratch = engine.actionDeferredScratch[plan.deferredPreparedCount++];
            if (scratch.originalPackLease.Valid()) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                plan.result = VN_RUNTIME_RECREATE_REQUIRED;
                return false;
            }
            scratch = {};
            scratch.plannedStepIndex = plannedStepIndex;
            scratch.pendingPlayFiring = firing;
            scratch.pendingPlayStepIndex = step;
            scratch.silenceFrame = planned.deferredFrame ? planned.deferredFrame : planned.quantizeBaseFrame;
            if (authored.quantizeTiming == harken::ActionQuantizeTimingV1::Immediate) {
                if (scratch.silenceFrame >= UINT64_MAX - planned.fadeFrames) {
                    plan.result = VN_CAPABILITY_UNAVAILABLE;
                    return false;
                }
                scratch.silenceFrame += planned.fadeFrames;
            }
            std::uint32_t fade{};
            if (!ComputeStopFadeWindows(scratch.silenceFrame, planned.fadeFrames, planned.quantizeBaseFrame,
                engine.timelinePool.PublishCutoffFrame(), &scratch.fadeStartFrame, &fade)) {
                plan.result = VN_BACKPRESSURE;
                return false;
            }
            if (plan.deferredParentFiring != 0) return true;
            std::uint32_t unusedPlayableRows = 0;
            plan.result = CountDeferredInstanceRows(plan, authored, sourceLease, planned.depth,
                unusedPlayableRows, futureTrees, true);
            return plan.result == VN_OK;
        };
        for (std::uint32_t i = 0; i < plannedStepIndex; ++i) {
            const auto& play = engine.actionStepPlanScratch[i];
            if (play.followingStopIndex != plannedStepIndex) continue;
            const harken::PackPartitionLease* sourceLease = nullptr;
            for (std::uint32_t j = 0; j < captureStart; ++j) {
                const auto& candidate = engine.actionDeferredScratch[j];
                if (candidate.plannedStepIndex == i ||
                    (play.deferredSoundGroup != UINT32_MAX &&
                     engine.actionStepPlanScratch[candidate.plannedStepIndex].deferredSoundGroup ==
                         play.deferredSoundGroup)) {
                    sourceLease = &candidate.targetPackLease;
                    break;
                }
            }
            if (!sourceLease) {
                plan.result = VN_DEVICE_ERROR;
                return false;
            }
            if (!add(engine.actionFiringPlanScratch[play.firingIndex].handle,
                     play.step->authoredEventIndex, *sourceLease)) return false;
        }
        for (const auto& pending : plan.pendingStopTargets) {
            if (pending.stopIndex != plannedStepIndex) continue;
            harken::ActionDeferredRecord play{};
            if (!engine.actionDeferredRecords.Capture(pending.play, &play)) {
                plan.result = VN_BACKPRESSURE;
                return false;
            }
            if (!add(play.firing, pending.step, play.targetPackLease)) return false;
        }
    }
    for (harken::EnginePlayableServiceRow& row : engine.playableServices) {
        if ((row.phase == harken::EnginePlayableStartPhase::Free && !row.actionPrepared) ||
            row.parentService.Valid()) continue;
        const bool nestedVariableControlRoot =
            row.Invocation().variableControlOuterRootInstance != 0;
        if ((row.phase == harken::EnginePlayableStartPhase::Free &&
             !row.actionPrepared) ||
            row.Invocation().actionFiring == 0 ||
            row.Invocation().invocationEmitter != plan.emitter ||
            (!nestedVariableControlRoot &&
             (row.root.kind != definitionKind ||
              row.root.stableId != authored.target.stableId ||
              row.root.expectedProgramSemanticFingerprint !=
                  authored.target.expectedProgramSemanticFingerprint)) ||
            (row.actionPrepared &&
             row.Invocation().actionExecutionOrdinal >= planned.executionOrdinal) ||
            (row.controlLifecycle !=
                 harken::PlayableControlLifecycle::Preparing &&
             row.controlLifecycle !=
                 harken::PlayableControlLifecycle::Active) ||
            engine.playableInstances.HasCancellationClaim(row.rootInstance)) {
            continue;
        }
        const harken::PlayableInstanceHandle metadataRoot =
            nestedVariableControlRoot ? row.Invocation().variableControlOuterRootInstance
                                      : row.rootInstance;
        harken::PlayableRootMetadata metadata{};
        const bool metadataMatches =
            engine.playableInstances.CaptureRootMetadata(
                metadataRoot, &metadata) &&
            metadata.definitionKind == instanceKind &&
            metadata.definitionStableId == authored.target.stableId &&
            metadata.programSemanticFingerprint ==
                authored.target.expectedProgramSemanticFingerprint &&
            metadata.invocationEmitter == plan.emitter &&
            metadata.actionFiring != 0 &&
            metadata.actionFiring == row.Invocation().actionFiring;
        if (!metadataMatches) {
            if (nestedVariableControlRoot) {
                continue;
            }
            plan.result = VN_DEVICE_ERROR;
            return false;
        }
        const auto* sourceLease = &row.Invocation().packLease;
        std::uint64_t scheduleEpoch = 0;
        if (row.actionPrepared) {
            for (std::uint32_t index = 0; index < plan.playCount; ++index) {
                const auto* attempt = FindImmediateActionPlay(plan, index);
                if (attempt == nullptr) continue;
                const auto& scratch = *attempt;
                if (scratch.row == &row && scratch.instance.Valid()) {
                    if (scratch.packLease.leaseToken != 0) sourceLease = &scratch.packLease;
                    scheduleEpoch = scratch.instance.ScheduleEpoch();
                    break;
                }
            }
        } else {
            scheduleEpoch =
                engine.playableInstances.Classify(row.rootInstance)
                    .scheduleEpoch;
        }
        if (scheduleEpoch == 0) {
            plan.result = VN_DEVICE_ERROR;
            return false;
        }
        const bool pendingEntry =
            row.phase == harken::EnginePlayableStartPhase::PendingImmediateEntry &&
            ActionStopTimingIsLocal(authored);
        std::uint64_t silence = 0;
        bool missing = false;
        if (!pendingEntry) {
            const auto resolved = ResolveStopLeafSilence(
                engine, row, planned, planned.deferredFrame,
                planned.fadeFrames, &silence, &missing);
            if (resolved != VN_OK) {
                plan.result = resolved;
                return false;
            }
        }
        if (missing) {
            if (authored.ifSilent == harken::ActionIfSilentV1::Drop) {
                continue;
            }
            silence = ActionQuantizeBaseFrame(engine, planned.deferredFrame);
        }
        if (!planned.deferred && !pendingEntry && !ActionStopWaits(engine, planned, silence)) {
            continue;
        }
        std::uint64_t fadeStart = 0;
        std::uint32_t effectiveFade = 0;
        const std::uint64_t delayBase = planned.quantizeBaseFrame;
        if (!pendingEntry && !ComputeStopFadeWindows(
                silence, planned.fadeFrames, delayBase,
                engine.timelinePool.PublishCutoffFrame(), &fadeStart,
                &effectiveFade)) {
            plan.result = VN_CAPABILITY_UNAVAILABLE;
            return false;
        }
        if (plan.deferredPreparedCount == UINT32_MAX ||
                !engine.actionDeferredScratch.ConstructThrough(plan.deferredPreparedCount + 1u)) {
            plan.result = VN_BACKPRESSURE;
            return false;
        }
        auto& scratch =
            engine.actionDeferredScratch[plan.deferredPreparedCount++];
        if (scratch.originalPackLease.Valid()) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            plan.result = VN_RUNTIME_RECREATE_REQUIRED;
            return false;
        }
        scratch = {};
        scratch.plannedStepIndex = plannedStepIndex;
        if (plan.deferredParentFiring == 0) {
            // Size the Stop from the captured playback while it still owns its definition.
            std::uint32_t unusedPlayableRows = 0;
            plan.result = CountDeferredInstanceRows(plan, authored, *sourceLease, planned.depth,
                unusedPlayableRows, futureTrees, true);
            if (plan.result != VN_OK) return false;
        }
        scratch.rootPlayable = row.rootInstance;
        scratch.rootScheduleEpoch = scheduleEpoch;
        scratch.silenceFrame = pendingEntry ? UINT64_MAX : silence;
        scratch.fadeStartFrame = pendingEntry ? UINT64_MAX : fadeStart;
    }
    *outCount = plan.deferredPreparedCount - captureStart;
    plan.result = VN_OK;
    return true;
}

bool PrepareAuthoredStopDecision(
    harken::Engine& engine, harken::EnginePreparedAuthoredStop& prepared,
    harken::DecisionToken decision) noexcept {
    if (!decision.Valid()) return true;
    auto slot = prepared.firstResource;
    for (std::uint32_t count = 0; count < prepared.resourceCount; ++count) {
        const auto& resource = engine.authoredStopResources[slot];
        if (resource.fence && resource.fence->decision.slot == decision.slot &&
            resource.fence->decision.generation == decision.generation) return true;
        slot = resource.nextResource;
    }
    return PrepareAuthoredStopResource(engine, prepared, nullptr, decision, nullptr);
}

bool CaptureAuthoredStopInstallationBinding(
    ImmediateActionPlan& plan, const harken::EnginePlayableServiceRow& row,
    std::uint32_t stopStep, VnVoiceHandle render,
    harken::CompletionMutationBinding* binding) noexcept {
    auto& engine = *plan.engine;
    if (engine.ledger.CaptureCompletionMutationForRender(render, binding)) return true;
    const auto fromPrepared = [&](const harken::EnginePreparedTimelineVoiceStart& voice) {
        harken::TimelineArmObservation arm{};
        return voice.prepared && voice.voiceOwnershipHeld && voice.ledgerOwnershipHeld &&
            voice.armOwnershipHeld && voice.renderHandle == render &&
            voice.arm.renderSlot == static_cast<std::uint32_t>(render) &&
            voice.arm.renderGeneration == static_cast<std::uint32_t>(render >> 32) &&
            engine.timelineArms.Observe(voice.arm, &arm) && arm.state == harken::ArmState::Prepared &&
            engine.ledger.CaptureCompletionMutationForSlot(voice.ledgerSlot, binding);
    };
    for (std::uint32_t index = 0; index < plan.playCount; ++index) {
        const auto* attempt = FindImmediateActionPlay(plan, index);
        if (attempt == nullptr) continue;
        const auto& play = *attempt;
        if (!play.prepared || play.row != &row || play.plannedStepIndex >= stopStep) continue;
        for (std::uint32_t voice = 0; voice < play.voiceStartCount; ++voice) {
            if (fromPrepared(play.voiceStarts[voice])) return true;
        }
        for (std::uint32_t voice = 0; voice < play.queueSuccessorVoiceStartCount; ++voice) {
            if (fromPrepared(play.queueSuccessorVoiceStarts[voice])) return true;
        }
    }
    for (std::uint32_t index = 0; index < plan.queueReplacementCount; ++index) {
        const auto& replacement = engine.actionQueueReplacementScratch[index];
        if (!replacement.prepared || replacement.row != &row) continue;
        for (std::uint32_t voice = 0; voice < replacement.successorLeafCount; ++voice) {
            if (fromPrepared(replacement.successorStarts[voice])) return true;
        }
    }
    return false;
}

bool AuthoredStopOwnsCompletionBinding(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    VnVoiceHandle render, const harken::CompletionMutationBinding& binding) noexcept {
    if (!CompletionMutationBindingBlocks(engine, binding) ||
        OrdinaryOwnsCompletionBinding(engine, row, render, binding)) return true;
    const auto matches = [&](VnVoiceHandle expectedRender, harken::OccurrenceToken occurrence,
                             const harken::KnownCompletionPredicateV1& completion) {
        harken::CompletionOwnerRef owner{};
        return render == expectedRender && harken::SameCompletionMutationBinding(
            binding, {occurrence, completion.owner}) &&
            engine.timelineOccurrences.CaptureCompletionOwner(occurrence, &owner) &&
            harken::SameCompletionOwner(owner, completion.owner);
    };
    if (row.queueMode && row.HasFeatureArrays() && (matches(row.renderHandle, row.QueuePayload().queueCurrentOccurrence, row.QueuePayload().queueCurrentCompletion) ||
        (row.HasFeatureArrays() && matches(row.QueuePayload().queueSuccessorRenderHandle,
            row.QueueFiling().queueSuccessorOccurrence, row.QueueFiling().queueSuccessorCompletion)))) {
        return true;
    }
    if (row.queueMode && row.HasFeatureArrays() && harken::SameCompletionMutationBinding(
            binding, {row.QueuePayload().queueRetiringOccurrence, row.QueuePayload().queueRetiringOwner})) {
        harken::CompletionOwnerRef owner{};
        if (engine.timelineOccurrences.CaptureCompletionOwner(row.QueuePayload().queueRetiringOccurrence, &owner) &&
            harken::SameCompletionOwner(owner, row.QueuePayload().queueRetiringOwner)) return true;
    }
    const auto bases = StorageBasesForRow(engine, row);
    for (std::uint32_t index = 0; index < engine.playableStorage.memberStride; ++index) {
        if (bases.member + index < engine.PlayableMemberCount() &&
            bases.endpoint + index < engine.PlayableEndpointCount() &&
            bases.paired + index < engine.PlayablePairedCount() &&
            matches(engine.ReadPlayableMember(bases.member + index).render,
                    engine.ReadPlayableMember(bases.member + index).occurrence,
                    engine.ReadPlayableMember(bases.member + index).nativeCompletion)) return true;
    }
    const auto matchesProgram = [&](const harken::EngineQueueProgramBank* bank,
                                   harken::EngineQueueProgramRange range) {
        for (std::uint32_t index = 0; index < range.count; ++index) {
            const auto* member = engine.FindQueueProgramMember(bank, range.first + index);
            if (member != nullptr && matches(member->render, member->occurrence, member->nativeCompletion)) return true;
        }
        return false;
    };
    if ((row.HasFeatureArrays() && matchesProgram(row.QueuePayload().queueCurrentProgramBank, row.QueuePayload().queueCurrentPrograms)) ||
        (row.HasFeatureArrays() && matchesProgram(row.QueueFiling().queueSuccessorProgramBank,
                                                 row.QueueFiling().queueSuccessorPrograms))) return true;
    for (auto* bank = row.HasFeatureArrays() ? row.QueueFiling().queueSuccessorProgramBank : nullptr; bank != nullptr; bank = bank->chain.following) {
        const auto& future = bank->chain;
        if (future.recorded && matches(future.render, future.occurrence, future.completion)) return true;
    }
    harken::EngineTimelineVoiceInstallIdentity installed{};
    if (!engine.CaptureTimelineVoiceInstallIdentity(render, &installed) ||
        installed.renderHandle != render || installed.rootInstance != row.rootInstance ||
        installed.startArm.renderSlot != static_cast<std::uint32_t>(render) ||
        installed.startArm.renderGeneration != static_cast<std::uint32_t>(render >> 32)) return false;
    const harken::EnginePlayableServiceRow* resource = nullptr;
    for (std::uint32_t index = 0; index < engine.sourceTerminals.Capacity(); ++index) {
        const auto* source = engine.sourceTerminals.At(index);
        if (!source->occupied || source->render != render) continue;
        auto* owner = engine.ResolveSourceResourceOwner(source->resourceOwner);
        if (resource != nullptr || owner == nullptr || owner == &row ||
            source->controller != owner->rootInstance ||
            source->release.slot != installed.releaseObserver.slot ||
            source->release.targetSequence != installed.releaseObserver.targetSequence ||
            engine.playableInstances.Classify(source->leaf).scheduleEpoch != source->acceptedEpoch ||
            owner->invocation != row.invocation ||
            owner->invocationGeneration != row.invocationGeneration) return false;
        const auto* descendant = owner;
        for (std::size_t depth = 0; descendant != &row &&
             depth < engine.playableServices.size(); ++depth) {
            const auto* parent = engine.ResolvePlayableService(descendant->parentService);
            const auto childInstance = engine.playableInstances.Classify(descendant->ownerInstance);
            if (parent == nullptr || !parent->InvocationValid() ||
                parent->invocation != row.invocation ||
                parent->invocationGeneration != row.invocationGeneration ||
                !childInstance.live || childInstance.scheduleEpoch != descendant->ownerEpoch ||
                childInstance.parent != parent->ownerInstance) return false;
            descendant = parent;
        }
        if (descendant != &row) return false;
        resource = owner;
    }
    if (resource != nullptr)
        return AuthoredStopOwnsCompletionBinding(engine, *resource, render, binding);
    return false;
}

// Freeze execution identities, not the current selection's storage layout. This
// includes continuous, retiring and future sources, and earlier private Play steps.
template <class Visitor>
bool VisitAuthoredStopInstallations(
    ImmediateActionPlan& plan, harken::EnginePlayableServiceRow& row,
    std::uint32_t stepIndex, Visitor&& visit) noexcept {
    auto& engine = *plan.engine;
    for (const auto& installation : engine.timelineVoiceInstallIdentities) {
        if (installation.rootInstance != row.rootInstance || installation.renderHandle == 0 ||
            engine.voices.ReleaseObserved(installation.releaseObserver)) continue;
        harken::CompletionMutationBinding binding{};
        if (!CaptureAuthoredStopInstallationBinding(plan, row, stepIndex, installation.renderHandle, &binding))
            return false;
        bool owned = AuthoredStopOwnsCompletionBinding(engine, row, installation.renderHandle, binding);
        for (std::uint32_t index = 0; !owned && index < plan.queueReplacementCount; ++index) {
            const auto& replacement = engine.actionQueueReplacementScratch[index];
            if (!replacement.prepared || replacement.row != &row) continue;
            for (std::uint32_t voice = 0; voice < replacement.successorLeafCount; ++voice) {
                owned = owned || (replacement.successorStarts[voice].renderHandle == installation.renderHandle &&
                    harken::SameCompletionMutationBinding(binding,
                        {replacement.successorLeafOccurrences[voice], replacement.successorLeafCompletions[voice].owner}));
            }
        }
        if (!owned || !visit(installation)) return false;
    }
    return true;
}

bool PrepareScheduledActionStop(
    ImmediateActionPlan& plan, harken::EnginePlayableServiceRow& row,
    harken::PlayableInstanceHandle publicInstance, std::uint32_t stepIndex,
    std::uint64_t fadeStart, std::uint64_t silence) noexcept {
    auto& engine = *plan.engine;
    if (plan.stopCaptureCount == UINT32_MAX ||
        !engine.actionStopScratch.ConstructThrough(plan.stopCaptureCount + 1u)) return false;
    auto& scratch = engine.actionStopScratch[plan.stopCaptureCount++];
    scratch = {};
    scratch.row = &row;
    scratch.publicInstance = publicInstance;
    scratch.plannedStepIndex = stepIndex;
    scratch.fadeStartFrame = fadeStart;
    scratch.silenceFrame = silence;
    scratch.scheduledControl = true;
    scratch.prepared = true;
    scratch.commandBase = plan.playCommandCount;
    const auto& planned = engine.actionStepPlanScratch[stepIndex];
    const auto firing = engine.actionFiringPlanScratch[planned.firingIndex].handle;
    scratch.controlCause = harken::MakeMonitorControlCause(plan.playbackRequest, firing, 0, planned.executionOrdinal);
    const auto publicRoot = AuthoredStopPublicRoot(engine, row.rootInstance);
    for (std::uint32_t index = 0; index + 1 < plan.stopCaptureCount; ++index) {
        const auto& previous = engine.actionStopScratch[index];
        if (previous.prepared && previous.scheduledControl &&
            previous.plannedStepIndex == stepIndex && previous.row != nullptr &&
            AuthoredStopPublicRoot(engine, previous.row->rootInstance) == publicRoot) {
            scratch.authoredStop.operationSlot = previous.authoredStop.operationSlot;
            break;
        }
    }
    const harken::EngineActionPlayScratch* originalPlainSource = nullptr;
    if (plan.originalPlainSoundRoute && row.actionPrepared && row.pendingImmediateEntry &&
        row.InvocationValid() && row.Invocation().actionFiring == plan.rootHandle &&
        row.Invocation().actionExecutionOrdinal < planned.executionOrdinal) {
        for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
            const auto* play = FindImmediateActionPlay(plan, index);
            if (play != nullptr && play->row == &row && play->plannedStepIndex < stepIndex) {
                originalPlainSource = play;
                break;
            }
        }
        if (originalPlainSource == nullptr) return false;
    }
    const harken::EngineActionQueueReplacementScratch* nativeReplacement = nullptr;
    for (std::uint32_t index = 0; index < plan.queueReplacementCount; ++index) {
        const auto& candidate = engine.actionQueueReplacementScratch[index];
        if (candidate.prepared && candidate.row == &row && candidate.nativeReplacement.Valid() && !candidate.sameProgramKey) {
            if (nativeReplacement != nullptr) return false;
            nativeReplacement = &candidate;
        }
    }
    if (scratch.authoredStop.operationSlot == UINT32_MAX) {
        if (!PrepareAuthoredStopOperation(engine, publicRoot, firing,
                planned.executionOrdinal, fadeStart, silence, scratch.authoredStop,
                scratch.controlCause, originalPlainSource, nativeReplacement)) return false;
        // The operation observes the public root, which reports this step's
        // completion once regardless of which row in its tree was captured.
        scratch.treeObserver = true;
    }
    if (!VisitAuthoredStopInstallations(plan, row, stepIndex, [&](const auto& installation) {
        if (plan.playCommandCount >= engine.actionPlayCommandScratch.size() ||
            !PrepareAuthoredStopResource(engine, scratch.authoredStop, &installation, {},
                &engine.actionPlayCommandScratch[plan.playCommandCount], originalPlainSource,
                nativeReplacement != nullptr && installation.renderHandle == nativeReplacement->successorStarts[0].renderHandle
                    ? nativeReplacement : nullptr)) return false;
        ++plan.playCommandCount;
        ++scratch.commandCount;
        return true;
    })) return false;
    const auto captureDecision = [&](harken::DecisionToken decision) {
        return PrepareAuthoredStopDecision(engine, scratch.authoredStop, decision);
    };
    if ((row.HasFeatureArrays() && !captureDecision(row.QueueFiling().queueDecision)) ||
        !captureDecision(row.queueArrivalDecision) ||
        !captureDecision(row.queueSuccessorDecision) ||
        !captureDecision(row.variableControlDiscreteDecision) ||
        !captureDecision(row.variableControlContinuousDecision) ||
        (row.HasFeatureArrays() && !captureDecision(row.VariablePayload().variableControlRetargetDecision)) ||
        (row.HasFeatureArrays() && !captureDecision(row.VariablePayload().variableControlDiscreteRetargetDecision))) return false;
    for (auto* bank = row.HasFeatureArrays() ? row.QueueFiling().queueSuccessorProgramBank : nullptr; bank != nullptr; bank = bank->chain.following) {
        if (bank->chain.recorded &&
            (!captureDecision(bank->chain.decision) || !captureDecision(bank->chain.successorDecision))) return false;
    }
    for (const auto& record : engine.decisionRetirements) {
        if (OwnsTransferredQueueArrival(record, row) && !captureDecision(record.decision)) return false;
    }
    for (std::uint32_t index = 0; index < row.variableControlNestedVariableControlCount; ++index) {
        if (!captureDecision(row.variableControlControllers[index].decision)) return false;
    }
    for (std::uint32_t index = 0; row.HasFeatureArrays() && index < row.VariablePayload().variableControlDiscreteRetargetIncomingNestedVariableControlCount; ++index) {
        if (!captureDecision(row.VariableControlRetargetIncoming().controllers[index].decision)) return false;
    }
    for (std::uint32_t index = 0; index < plan.queueReplacementCount; ++index) {
        const auto& replacement = engine.actionQueueReplacementScratch[index];
        if (replacement.prepared && replacement.row == &row &&
            (!captureDecision(replacement.nativeReplacement.Valid() ? replacement.nativeMemberDecision : replacement.decision.Token()) ||
             !captureDecision(replacement.nativeReplacement.Valid() ? replacement.nativeSourceDecision : replacement.successorDecision.Token()))) return false;
    }
    for (std::uint32_t index = 0; index < plan.playCount; ++index) {
        const auto* attempt = FindImmediateActionPlay(plan, index);
        if (attempt == nullptr) continue;
        const auto& play = *attempt;
        if (play.prepared && play.row == &row && play.plannedStepIndex < stepIndex &&
            (!captureDecision(play.queueDecision.Token()) ||
             !captureDecision(play.queueSuccessorDecision.Token()))) return false;
    }
    return true;
}

bool PrepareImmediateActionStop(
    ImmediateActionPlan& plan, std::uint32_t plannedStepIndex) noexcept {
    if (plan.engine == nullptr || plannedStepIndex >= plan.stepCount) {
        return false;
    }
    harken::Engine& engine = *plan.engine;
    const auto& planned = engine.actionStepPlanScratch[plannedStepIndex];
    const auto& authored = *planned.step;
    harken::PlayableKindV1 definitionKind{};
    harken::PlayableKind instanceKind{};
    if (authored.opcode != harken::ActionOpcodeV1::Stop ||
        !ResolveImmediateActionPlayableKind(
            authored.target.kind, &definitionKind, &instanceKind)) {
        plan.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }

    const std::uint32_t captureStart = plan.stopCaptureCount;
    for (harken::EnginePlayableServiceRow& row : engine.playableServices) {
        if (row.phase == harken::EnginePlayableStartPhase::Free && !row.actionPrepared) continue;
        // Reject rows this Stop can never capture before walking their parent
        // chain, so a transiently unresolvable parent of an unrelated playable
        // cannot fail the whole Stop.
        if (row.Invocation().actionFiring == 0 ||
            row.Invocation().invocationEmitter != plan.emitter ||
            (row.actionPrepared &&
             row.Invocation().actionExecutionOrdinal >= planned.executionOrdinal) ||
            (row.controlLifecycle != harken::PlayableControlLifecycle::Preparing &&
             row.controlLifecycle != harken::PlayableControlLifecycle::Active &&
             row.controlLifecycle != harken::PlayableControlLifecycle::AudibleRetiring)) {
            continue;
        }
        const auto* publicService = &row;
        bool releasedAncestor = false;
        for (std::size_t depth = 0; publicService->parentService.Valid() &&
                depth < engine.playableServices.size(); ++depth) {
            publicService = engine.ResolvePlayableService(publicService->parentService);
            if (publicService == nullptr) {
                releasedAncestor = true;
                break;
            }
        }
        if (releasedAncestor) {
            // An audible tail may outlive its released parent. It no longer
            // belongs to any live public target, so let it finish naturally.
            if (row.controlLifecycle == harken::PlayableControlLifecycle::AudibleRetiring) {
                continue;
            }
            plan.result = VN_BACKPRESSURE;
            (void)ReleaseImmediateActionStops(plan);
            return false;
        }
        const auto publicInstance = PublicPlayableInstance(*publicService);
        if (plan.deferredPlayInputs) {
            // Existing live roots were captured at Post. Only the exact
            // postponed Play can acquire this additional Stop observer.
            const auto& inputs = plan.deferredPlayInputs->stops;
            if (!publicService->actionPrepared ||
                publicService->Invocation().actionFiring != engine.actionFiringPlanScratch[planned.firingIndex].handle ||
                std::none_of(inputs.begin(), inputs.end(), [&](const auto& saved) {
                    return saved.executionOrdinal == planned.executionOrdinal &&
                        saved.playOrdinal == publicService->Invocation().actionExecutionOrdinal;
                })) continue;
        }
        const bool nestedVariableControlRoot =
            row.Invocation().variableControlOuterRootInstance != 0;
        // A previous selection may be logically complete while its native
        // Sound still owns a live effect tail under the public target.
        const bool retiringChild = row.controlLifecycle == harken::PlayableControlLifecycle::AudibleRetiring &&
            row.parentService.Valid() && IsOrdinaryContainerStart(*publicService) &&
            engine.voices.IsAlive(row.renderHandle);
        if (plan.deferredStopRootCaptured &&
            (plan.deferredStopRoot == 0 ||
             publicInstance != plan.deferredStopRoot)) {
            continue;
        }
        if ((row.phase == harken::EnginePlayableStartPhase::Free &&
             !row.actionPrepared) ||
            row.Invocation().actionFiring == 0 ||
            row.Invocation().invocationEmitter != plan.emitter ||
            (!nestedVariableControlRoot &&
             (publicService->root.kind != definitionKind ||
              publicService->root.stableId != authored.target.stableId ||
              publicService->root.expectedProgramSemanticFingerprint !=
                  authored.target.expectedProgramSemanticFingerprint)) ||
            (row.actionPrepared &&
             row.Invocation().actionExecutionOrdinal >= planned.executionOrdinal) ||
            (row.controlLifecycle !=
                 harken::PlayableControlLifecycle::Preparing &&
             row.controlLifecycle !=
                 harken::PlayableControlLifecycle::Active && !retiringChild)) {
            continue;
        }
        if (plan.deferredStopRootCaptured &&
            !engine.playableInstances.ValidateStamp(
                publicInstance, plan.deferredStopScheduleEpoch)) {
            continue;
        }
        if (!plan.materializingDeferred && ActionStopTimingIsLocal(authored) &&
            row.phase == harken::EnginePlayableStartPhase::PendingImmediateEntry) {
            continue;
        }
        std::uint64_t silence = 0;
        bool missing = false;
        if (plan.materializingDeferred && planned.deferredFrame != 0) {
            silence = planned.deferredFrame;
        } else {
            // The public target owns this Stop boundary. Keep the existing
            // variable-control per-source timing for its independently timed members.
            const auto& timingOwner = nestedVariableControlRoot ? row : *publicService;
            const auto resolved = ResolveStopLeafSilence(
                engine, timingOwner, planned, planned.deferredFrame,
                planned.fadeFrames, &silence, &missing);
            if (resolved != VN_OK) {
                plan.result = resolved;
                (void)ReleaseImmediateActionStops(plan);
                return false;
            }
        }
        if (missing) {
            if (authored.ifSilent == harken::ActionIfSilentV1::Drop) {
                continue;
            }
            silence = ActionQuantizeBaseFrame(engine, planned.deferredFrame);
        }
        if (!plan.deferredStopRootCaptured &&
            authored.quantizeTiming !=
                harken::ActionQuantizeTimingV1::Immediate &&
            ActionStopWaits(engine, planned, silence)) {
            continue;
        }
        std::uint64_t fadeStart = 0;
        std::uint32_t effectiveFade = planned.fadeFrames;
        const std::uint64_t delayBase =
            plan.materializingDeferred
                ? (planned.capturedFadeStartFrame != 0
                       ? planned.capturedFadeStartFrame
                       : (silence >= planned.fadeFrames
                              ? silence - planned.fadeFrames
                              : 0))
                : planned.quantizeBaseFrame;
        const std::uint64_t frontier =
            engine.timelinePool.PublishCutoffFrame();
        if (frontier > silence) {
            plan.result = VN_BACKPRESSURE;
            (void)ReleaseImmediateActionStops(plan);
            return false;
        }
        if (!ComputeStopFadeWindows(silence, planned.fadeFrames, delayBase,
                                    frontier, &fadeStart, &effectiveFade)) {
            plan.result = VN_CAPABILITY_UNAVAILABLE;
            (void)ReleaseImmediateActionStops(plan);
            return false;
        }
        const std::uint64_t now = ActionImmediateStartFrame(engine);
        const bool scheduleControl =
            authored.quantizeTiming !=
                harken::ActionQuantizeTimingV1::Immediate
                ? fadeStart > now
                : planned.deferredFrame != 0 && fadeStart > now;

        const harken::PlayableInstanceHandle metadataRoot = publicInstance;
        harken::PlayableRootMetadata metadata{};
        const bool metadataMatches =
            engine.playableInstances.CaptureRootMetadata(
                metadataRoot, &metadata) &&
            metadata.definitionKind == instanceKind &&
            metadata.definitionStableId == authored.target.stableId &&
            metadata.programSemanticFingerprint ==
                authored.target.expectedProgramSemanticFingerprint &&
            metadata.invocationEmitter == plan.emitter &&
            metadata.actionFiring != 0 &&
            metadata.actionFiring == row.Invocation().actionFiring;
        if (!metadataMatches) {
            if (nestedVariableControlRoot) {
                continue;
            }
            plan.result = VN_DEVICE_ERROR;
            (void)ReleaseImmediateActionStops(plan);
            return false;
        }

        // A scheduled operation can already own this step's claim. Its
        // other rows still need their own control arms and transactions.
        if (engine.playableInstances.HasCancellationClaim(publicInstance)) {
            bool currentStep = false;
            for (auto index = captureStart; index < plan.stopCaptureCount; ++index) {
                const auto& prior = engine.actionStopScratch[index];
                if (prior.scheduledControl && prior.publicInstance == publicInstance) {
                    currentStep = true;
                    break;
                }
            }
            if (!currentStep) continue;
        }

        if (!CancelTransferredQueueArrivals(engine, row, true)) {
            plan.result = VN_BACKPRESSURE;
            (void)ReleaseImmediateActionStops(plan);
            return false;
        }
        if (scheduleControl) {
            if (!PrepareScheduledActionStop(plan, row, publicInstance, plannedStepIndex, fadeStart, silence)) {
                plan.result = VN_BACKPRESSURE;
                (void)ReleaseImmediateActionStops(plan);
                return false;
            }
            continue;
        }
        if (plan.materializingDeferred) {
            // The command acts on the next block, ahead of the published pages.
            const auto next = engine.mixer.BlocksRendered() * engine.config.blockFrames;
            effectiveFade = static_cast<std::uint32_t>(std::min<std::uint64_t>(
                planned.fadeFrames, silence - std::min(silence, next)));
        }
        const std::uint32_t commandBase = plan.playCommandCount;
        const bool captured = VisitAuthoredStopInstallations(
            plan, row, plannedStepIndex, [&](const auto& installation) {
                if (plan.playCommandCount >= engine.actionPlayCommandScratch.size()) return false;
                harken::CommandRecord stop{};
                stop.opcode = harken::kOpcodeStop;
                stop.payload.stop.handle = installation.renderHandle;
                stop.payload.stop.fadeFrames = effectiveFade;
                stop.payload.stop.fadeMs = harken::PlayableStopFadeMs(0); // if there is no other
                engine.actionPlayCommandScratch[plan.playCommandCount++] = stop;
                return true;
            });
        if (!captured || plan.stopCaptureCount == UINT32_MAX ||
            !engine.actionStopScratch.ConstructThrough(plan.stopCaptureCount + 1u)) {
            plan.result = VN_BACKPRESSURE;
            plan.playCommandCount = commandBase;
            (void)ReleaseImmediateActionStops(plan);
            return false;
        }
        const std::uint32_t commandCount = plan.playCommandCount - commandBase;

        auto& scratch =
            engine.actionStopScratch[plan.stopCaptureCount];
        scratch = {};
        const auto& stopFiring =
            engine.actionFiringPlanScratch[planned.firingIndex];
        scratch.publicInstance = publicInstance;
        scratch.row = &row;
        scratch.controlCause = harken::MakeMonitorControlCause(plan.playbackRequest, stopFiring.handle, 0, planned.executionOrdinal);
        scratch.plannedStepIndex = plannedStepIndex;
        scratch.commandBase = commandBase;
        scratch.commandCount = commandCount;
        scratch.fadeStartFrame = fadeStart;
        scratch.silenceFrame = silence;
        scratch.prepared = true;
        ++plan.stopCaptureCount;
    }

    // All older claims were excluded during capture. A claim seen here
    // belongs to this step, even when a child preceded its public service.
    const auto& stopFiring = engine.actionFiringPlanScratch[planned.firingIndex];
    for (auto index = captureStart; index < plan.stopCaptureCount; ++index) {
        auto& scratch = engine.actionStopScratch[index];
        if (scratch.scheduledControl || engine.playableInstances.HasCancellationClaim(scratch.publicInstance))
            continue;
        if (!engine.playableInstances.PrepareCancellation(scratch.publicInstance, stopFiring.handle,
                planned.executionOrdinal, &scratch.cancellation)) {
            plan.result = VN_BACKPRESSURE;
            (void)ReleaseImmediateActionStops(plan);
            return false;
        }
        scratch.treeObserver = true;
    }

    if (engine.actionFiringPlanScratch[planned.firingIndex].prepared.Valid()) {
        auto state = harken::ActionStepState::Active;
        if (plan.stopCaptureCount == captureStart) {
            if (!planned.deferredPlayCaptures) state = harken::ActionStepState::NoOp;
            else if (planned.stopHasFarLeaves && !ActionStopTimingIsLocal(authored))
                state = harken::ActionStepState::AwaitingMaterialization;
        }
        auto stepResult = MakeImmediateActionStepResult(plan, planned, state);
        stepResult.capturedPlayableCount = planned.deferredPlayCaptures;
        // Physical services retain their own exact Stop operations. The public
        // completion observer belongs to the invocation's whole playable tree.
        for (std::uint32_t index = captureStart; index < plan.stopCaptureCount; ++index)
            if (engine.actionStopScratch[index].treeObserver) ++stepResult.capturedPlayableCount;
        stepResult.remainingPlayableCount =
            stepResult.capturedPlayableCount;
        const auto& firing =
            engine.actionFiringPlanScratch[planned.firingIndex];
        if (!engine.actionFirings.SetPreparedStep(
                firing.prepared, authored.authoredEventIndex, stepResult)) {
            plan.result = VN_DEVICE_ERROR;
            (void)ReleaseImmediateActionStops(plan);
            return false;
        }
    }
    return true;
}

} // namespace harken_api
