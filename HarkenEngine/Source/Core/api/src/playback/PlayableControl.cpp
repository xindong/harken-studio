#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../MonitorSeam.h"
#include "../PlayableRuntime.h"
#include "../PrivateVcPageCohortFaultForTest.h"
#include "../TimelineControl.h"
#include "../TopologySlotPlan.h"
#include "../action/ActionAdmissionPlan.h"
#include "../action/ActionPublication.h"
#include "../action/ActionStop.h"
#include "../action/DeferredExecution.h"
#include "../action/EntryOwnership.h"
#include "../container/ContainerEntry.h"
#include "../container/MusicPlanService.h"
#include "../container/PendingVariableControl.h"
#include "../container/QueueContinuation.h"
#include "../container/QueuePlayback.h"
#include "../container/RandomSequencePlayback.h"
#include "../container/SelectionControl.h"
#include "../container/VariableControlPlayback.h"
#include "../control/Audibility.h"
#include "../control/VoiceControl.h"
#include "../schedule/TimelineWorker.h"
#include "../playback/ChildHandoff.h"
#include "../schedule/LeafPreparation.h"
#include "../topology/TopologyPublication.h"
#include "FrontierOwnership.h"
#include "PlaybackCancellation.h"
#include "PlaybackControl.h"
#include "PlaybackOperations.h"
#include "PlaybackPreparation.h"
#include "PlaybackRetirement.h"
#include "PreparationContracts.h"
#include "ServicePreparation.h"
#include "StartPublication.h"
#include "StopCommands.h"
#include "VoiceInstallPlan.h"

#include "harken/abi/TimelineStopContract.h"
#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/MonitorLifecycleSink.h"
#include "harken/core/PackComposition.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/core/PlayablePropertyRuntime.h"
#include "harken/core/TimelineRuntimeInstall.h"
#include "harken/dsp/GainRamp.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/media/PackLogicImage.h"
#include "harken/render/BuiltinEffects.h"
#include "harken/render/PreviewEffectTargets.h"
#include "harken/render/BusActivityPlan.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <memory>
#include <new>
#include <tuple>
#include <utility>
#include <vector>

using namespace harken_api;

namespace harken {
BusAdmissionVerdict CheckPlayableWorldBusAdmissionV1(
    const Engine& engine, const PlayableWorldViewV1& world) noexcept {
    if (world.generation == 0) {
        return BusAdmissionVerdict::NotAuthored;
    }
    bool tableArmed = false;
    const Engine::CurrentWorldBusAdmissionRowV1* hit = nullptr;
    for (const auto& row : engine.currentWorldBusAdmission) {
        if (!row.occupied ||
            row.key.tag != kBusAdmissionTagStudioCurrentWorld) {
            continue;
        }
        tableArmed = true;
        if (row.generation == world.generation) {
            hit = &row;
            break;
        }
    }
    if (!tableArmed) {
        return BusAdmissionVerdict::NotAuthored;
    }
    if (hit == nullptr) {
        if (world.generation == engine.variables.CurrentPlayableWorld().generation) {
            return BusAdmissionVerdict::GenerationConflict;
        }
        return BusAdmissionVerdict::NotAuthored;
    }
    if (hit->key.tag != kBusAdmissionTagStudioCurrentWorld ||
        hit->key.zero != 0) {
        return BusAdmissionVerdict::GenerationConflict;
    }
    switch (hit->state) {
    case BusAdmissionClaimState::Open:
        return BusAdmissionVerdict::Admit;
    case BusAdmissionClaimState::Pending:
        return BusAdmissionVerdict::Backpressure;
    case BusAdmissionClaimState::Closed:
        return BusAdmissionVerdict::GenerationConflict;
    }
    return BusAdmissionVerdict::GenerationConflict;
}

void RecycleStaleCurrentWorldBusAdmissionV1(
    Engine& engine, WorldGeneration keepGeneration) noexcept {
    for (auto& row : engine.currentWorldBusAdmission) {
        if (!row.occupied) {
            continue;
        }
        if (row.key.tag != kBusAdmissionTagStudioCurrentWorld) {
            continue;
        }
        if (keepGeneration != 0 && row.generation == keepGeneration) {
            continue;
        }
        row = Engine::CurrentWorldBusAdmissionRowV1{};
    }
}

bool ArmCurrentWorldBusAdmissionV1(
    Engine& engine, WorldGeneration generation,
    const BusAdmissionClaimKeyV1& key,
    BusAdmissionClaimState state) noexcept {
    if (generation == 0 || engine.currentWorldBusAdmission.empty()) {
        return false;
    }
    Engine::CurrentWorldBusAdmissionRowV1* target = nullptr;
    Engine::CurrentWorldBusAdmissionRowV1* freeRow = nullptr;
    Engine::CurrentWorldBusAdmissionRowV1* oldestStudio = nullptr;
    for (auto& row : engine.currentWorldBusAdmission) {
        if (row.occupied && row.generation == generation) {
            target = &row;
            break;
        }
        if (freeRow == nullptr && !row.occupied) {
            freeRow = &row;
        }
        if (row.occupied &&
            row.key.tag == kBusAdmissionTagStudioCurrentWorld &&
            (oldestStudio == nullptr ||
             row.generation < oldestStudio->generation)) {
            oldestStudio = &row;
        }
    }
    if (target == nullptr) {
        target = freeRow;
    }
    if (target == nullptr && key.tag == kBusAdmissionTagStudioCurrentWorld) {
        target = oldestStudio;
    }
    if (target == nullptr) {
        return false;
    }
    target->generation = generation;
    target->key = key;
    target->state = state;
    target->occupied = true;
    return true;
}

void ClearCurrentWorldBusAdmissionV1(Engine& engine) noexcept {
    for (auto& row : engine.currentWorldBusAdmission) {
        if (row.occupied && row.key.tag != kBusAdmissionTagStudioCurrentWorld) {
            continue;
        }
        row = Engine::CurrentWorldBusAdmissionRowV1{};
    }
}

PlayableStartResult PrepareDirectPlayableExecution(
    Engine& engine, const PlayableWorldViewV1& world,
    const PlayableStartRequest& request) noexcept;

bool UsesCurrentPlayableWorld(const Engine& engine,
    const PlayableWorldViewV1& world) noexcept {
    const auto current = engine.variables.CurrentPlayableWorld();
    return world.generation != 0 && world.generation == current.generation &&
        world.properties == current.properties && world.occurrences == current.occurrences &&
        world.trackSchedules == current.trackSchedules && world.segmentSchedules == current.segmentSchedules &&
        world.containers == current.containers;
}

PlayableStartResult StartPlayable(
    Engine& engine, const PlayableStartRequest& request) noexcept {
    if (engine.currentWorldReplacementAdmissionClosed ||
        engine.runtimeTransportResetActive ||
        engine.variables.AdmissionClosed()) {
        PlayableStartResult result{};
        result.status = PlayableStartStatus::Backpressure;
        return result;
    }
    return StartPlayable(engine, engine.variables.CurrentPlayableWorld(),
                         request);
}

PlayableStartResult StartPlayable(
    Engine& engine, const PlayableWorldViewV1& world,
    const PlayableStartRequest& request) noexcept {
    auto observedRequest = request;
#if HARKEN_ENGINE_DEV
    if (observedRequest.emitterOrigin.kind == MonitorEmitterKind::Unknown) {
        observedRequest.emitterOrigin = engine.monitorEmitters.CaptureOrigin(
            request.emitter == 0 ? engine.emitters.DefaultState() : request.emitter);
    }
#endif
    return PrepareDirectPlayableExecution(engine, world, observedRequest);
}

// Runtime-internal Direct orchestration. The public entry above is kept as a
// read-only authority adapter; prepare/validate/commit/cancel ownership stays
// in this shared implementation domain.
PlayableStartResult PrepareDirectPlayableExecution(
    Engine& engine, const PlayableWorldViewV1& world,
    const PlayableStartRequest& request) noexcept {
    PlayableStartResult result{};
    if (engine.runtimeTransportResetActive) {
        result.status = PlayableStartStatus::Backpressure;
        return result;
    }
    if (engine.runtimeRecreateRequired || engine.logicCommits.Exhausted()) {
        result.status = PlayableStartStatus::RuntimeRecreateRequired;
        return result;
    }
    const bool worldUsesCurrentAuthority = UsesCurrentPlayableWorld(engine, world);
    if (worldUsesCurrentAuthority && engine.variables.AdmissionClosed()) {
        result.status = PlayableStartStatus::Backpressure;
        return result;
    }
    if (worldUsesCurrentAuthority) {
        const BusAdmissionVerdict admission =
            CheckPlayableWorldBusAdmissionV1(engine, world);
        engine.lastPreviewBusAdmission = admission;
        switch (admission) {
        case BusAdmissionVerdict::Admit:
        case BusAdmissionVerdict::NotAuthored:
            break;
        case BusAdmissionVerdict::Backpressure:
            result.status = PlayableStartStatus::Backpressure;
            return result;
        case BusAdmissionVerdict::GenerationConflict:
            result.status = PlayableStartStatus::GenerationConflict;
            return result;
        }
    }
    if (world.generation == 0 || request.root.stableId == VnObjectId{} ||
        (request.root.kind != PlayableKindV1::Sound &&
         request.root.kind != PlayableKindV1::Container &&
         request.root.kind != PlayableKindV1::Track &&
         request.root.kind != PlayableKindV1::Segment) ||
        (request.emitter != 0 && !engine.emitters.IsLive(request.emitter))) {
        return result;
    }
    // Resolve the entry through the shared authority seam before selection.
    // Start-specific admission, selection memory, and lease bookkeeping stay
    // owned by this entry; the resolver only canonicalizes the root identity.
    const PlayableExecutionAuthority authority =
        worldUsesCurrentAuthority
            ? PlayableExecutionAuthority::Current(world)
            : PlayableExecutionAuthority::Frozen(world);
    const PlayableExecutionCanonicalResult resolved =
        ResolvePlayableExecutionEntry(authority, {request.root});
    if (resolved.status != PlayableExecutionResolveStatus::Ok) {
        switch (resolved.status) {
        case PlayableExecutionResolveStatus::InvalidRequest:
            result.status = PlayableStartStatus::InvalidInput;
            break;
        case PlayableExecutionResolveStatus::UnknownPlayable:
        case PlayableExecutionResolveStatus::FingerprintMismatch:
            result.status = PlayableStartStatus::UnknownPlayable;
            break;
        case PlayableExecutionResolveStatus::UnsupportedPlayable:
            result.status = PlayableStartStatus::CapabilityUnavailable;
            break;
        case PlayableExecutionResolveStatus::AuthorityUnavailable:
            result.status = PlayableStartStatus::UnknownPlayable;
            break;
        case PlayableExecutionResolveStatus::Ok:
            break;
        }
        return result;
    }
    ReclaimSilentStartOccupancy(engine);
    const auto consumer = engine.timelinePool.ConsumerFrontier().load(std::memory_order_acquire);
    const auto rendered = engine.mixer.BlocksRendered();
    if (consumer < rendered &&
        engine.timelinePool.PublishedEmptyPrefixEnd(consumer, rendered) < rendered &&
        engine.timelineService != nullptr) {
        // Direct entry may be the first control call after a silent producer gap.
        engine.timelineService->Service();
        if (engine.runtimeRecreateRequired || engine.logicCommits.Exhausted()) {
            result.status = PlayableStartStatus::RuntimeRecreateRequired;
            return result;
        }
        if (worldUsesCurrentAuthority && engine.variables.AdmissionClosed()) {
            result.status = PlayableStartStatus::Backpressure;
            return result;
        }
    }
    std::uint64_t admittedFrame = 0;
    if (!EnsureImmediatePlayableTimelineWindow(engine, &admittedFrame, false)) {
        result.status = PlayableStartStatus::Backpressure;
        return result;
    }
    const bool scheduleRoot = request.root.kind == PlayableKindV1::Track ||
        request.root.kind == PlayableKindV1::Segment;
    if (!engine.PreparePlayableStateStorage(true, 1u, !scheduleRoot)) {
        result.status = PlayableStartStatus::Backpressure;
        return result;
    }
    EnginePlayableServiceRow* targetRow = engine.PrepareFreePlayableService();
    if (targetRow == nullptr || engine.playableInstances.FreeCount() == 0) {
        result.status = PlayableStartStatus::Capacity;
        return result;
    }
    return PrepareDirectPlayableStart(engine, world, request, admittedFrame);
}

static void TransferAbortedQueueArrival(Engine& engine, EnginePlayableServiceRow& row, bool cancelled) noexcept {
    const std::uint32_t arrivalCount =
        row.QueueFiling().queueSameProgramKey
            ? 0u
            : row.QueueFiling().queueSuccessorScheduleLeafCount > 1
            ? row.QueueFiling().queueSuccessorScheduleLeafCount
            : 1u;
    const std::uint32_t arrivalBase =
        row.QueueFiling().queueSuccessorScheduleBase;
    const TimelineArmToken arrivalArm =
        row.QueueFiling().queueSameProgramKey ? TimelineArmToken{}
                                 : row.QueueFiling().queueSuccessorArm;
    BeginQueueSuccessorAbort(engine, row);
    row.queueArrivalDecision = row.QueueFiling().queueDecision;
    row.QueuePayload().queueArrivalArmGroup = row.QueueFiling().queueArmGroup;
    row.QueuePayload().queueArrivalArm = arrivalArm;
    row.QueuePayload().queueArrivalSourceArm = row.QueuePayload().queueSourceArm;
    row.QueuePayload().queueArrivalSourceControlArmCount =
        row.QueueFiling().queueSourceControlArmCount;
    row.QueuePayload().queueArrivalTransitionGroupArmCount =
        row.QueueFiling().queueTransitionGroupArmCount;
    row.QueuePayload().queueArrivalTransition = row.QueueFiling().queueTransition;
    row.QueuePayload().queueArrivalScheduleBase = arrivalBase;
    row.QueuePayload().queueArrivalScheduleLeafCount = arrivalCount;
    row.queueArrivalUsesSuccessorStorage = arrivalCount > 1;
    row.queueArrivalDecisionCancelled = cancelled;
    row.QueueFiling().queueDecision = {};
    row.QueueFiling().queueArmGroup = {};
    row.QueuePayload().queueSourceArm = {};
    row.QueueFiling().queueSourceControlArmCount = 0;
    row.ClearQueueSourcePrograms();
    row.QueueFiling().queueTransitionGroupArmCount = 0;
    row.QueueFiling().queueTransitionGroupArms.Clear();
    row.QueueFiling().queueTransition = {};
    row.QueueFiling().queueTransitionEndFrame = 0;
    row.QueueFiling().queueSameProgramKey = false;
    // Keep the actual cancelled successor's full Arm/render identity
    // across arrival cleanup until strict native End clears the install.
    row.QueueFiling().queueConditional = {};
    row.QueuePayload().queuePreparedPages = {};
    row.queueContinuationPrepared = false;
    row.QueueFiling().queueDecisionCommitted = false;
}

// A standalone Sound has one leaf. Rebuild this proof for each pass because
// committing cancellation can change both the service and the ledger.
static bool OwnsSingleSoundRender(Engine& engine, const EnginePlayableServiceRow& row,
    bool& invalidOwnedSource) noexcept {
    if (!row.IsStandaloneSound() || !row.renderHandle) return false;

    const auto owner = engine.ledger.OwnerForRender(row.renderHandle);
    if (!owner.live || owner.visibility != VoiceLedger::PublicVisibility::PlayableOwnedInternal ||
        owner.parent.internalToken != row.rootInstance) return false;

    const auto slot = engine.playableInstances.SourceRetirementSlot(row.rootInstance);
    if (slot != UINT32_MAX) {
        const auto* source = engine.sourceTerminals.At(slot);
        return source != nullptr && source->occupied && source->leaf == row.rootInstance &&
            source->render == row.renderHandle && source->controller == row.rootInstance &&
            engine.ResolveSourceResourceOwner(source->resourceOwner) == &row;
    }

    // Without a limit table, resident Sounds can omit the source record
    // even when streams require one. Conflicting records still take precedence.
    if (engine.playableInstances.SourceRetirementEpoch(row.rootInstance) == 0) return false;
    if (!engine.sourceTerminals.ConflictsWithUntrackedSource(row.renderHandle, row.identity.slot)) return true;
    invalidOwnedSource = true;
    return false;
}

PlayableControlStatus BeginPlayableCancellation(
    Engine& engine, PlayableInstanceHandle instance,
    std::uint32_t fadeMs, PlayableCancellationIntent intent,
    bool preflightOnly,
    std::uint32_t* outCommandCount,
    bool preparedCommit,
    bool* outCancellationRequired,
    bool serviceRegisteredCapture,
    bool aggregatePreflight,
    const MonitorControlCause& requestCause,
    PreparedPlayableStopCommands* externalCommands,
    std::vector<CapturedStopTarget>* groupTargets,
    EnginePlayableServiceRow* knownRoot) noexcept {
    auto cause = requestCause;
    const auto requestedInstance = instance;
    assert(!aggregatePreflight || preflightOnly);
    if (outCommandCount != nullptr) {
        *outCommandCount = 0;
    }
    if (outCancellationRequired != nullptr) {
        *outCancellationRequired = false;
    }
    const bool contentRevision =
        intent == PlayableCancellationIntent::ContentRevision;
    const bool transportReset =
        intent == PlayableCancellationIntent::TransportReset;
    const PlayableInstanceView owner =
        engine.playableInstances.Classify(instance);
    if (!owner.live) {
        return PlayableControlStatus::StaleHandle;
    }
    if (externalCommands != nullptr) {
        if (intent != PlayableCancellationIntent::Stop || fadeMs != 0 ||
            (!preflightOnly && (!externalCommands->ready || externalCommands->root != instance ||
                externalCommands->epoch != owner.scheduleEpoch))) return PlayableControlStatus::InvalidHandle;
        if (preflightOnly) {
            externalCommands->ready = false;
            externalCommands->root = instance;
            externalCommands->epoch = owner.scheduleEpoch;
            externalCommands->commands.clear();
        }
    }
    const auto publishStop = [&](const CommandRecord& command) noexcept {
        if (groupTargets != nullptr) {
            if (groupTargets->size() == groupTargets->capacity()) return false;
            groupTargets->push_back({command.payload.stop.handle, command.payload.stop.fadeMs});
            return true;
        }
        if (externalCommands == nullptr) return engine.commands.TryPush(command);
        return std::any_of(externalCommands->commands.begin(), externalCommands->commands.end(),
            [&](const auto& frozen) noexcept { return frozen.payload.stop.handle == command.payload.stop.handle; });
    };
    EnginePlayableServiceRow* row = nullptr;
    if (knownRoot && knownRoot->phase != EnginePlayableStartPhase::Free &&
        knownRoot->rootInstance == instance && knownRoot->IsStandaloneSound()) {
        row = knownRoot;
    } else {
        for (EnginePlayableServiceRow& candidate : engine.playableServices) {
            if (candidate.phase == EnginePlayableStartPhase::Free) continue;
            // The public wrapper owns this root; its descendants share the invocation alias.
            if (candidate.rootInstance == instance) {
                row = &candidate;
                break;
            }
            if (row == nullptr && candidate.Invocation().variableControlOuterRootInstance == instance)
                row = &candidate;
        }
    }
    if (row == nullptr) {
        return PlayableControlStatus::InvalidHandle;
    }
    if (contentRevision || transportReset) {
        auto ancestor = row->parentService;
        for (std::size_t depth = 0; ancestor.Valid() && depth < engine.playableServices.size(); ++depth) {
            const auto* parent = engine.ResolvePlayableService(ancestor);
            if (parent == nullptr) break;
            // Keep descendants intact until the native Queue accepts cancellation.
            if (parent->queueMode && parent->HasFeatureArrays() && parent->QueuePayload().nativeTransitionPending &&
                !parent->queueAbortRequested && parent->phase != EnginePlayableStartPhase::Cancelling &&
                parent->controlLifecycle != PlayableControlLifecycle::Cancelling)
                return PlayableControlStatus::Backpressure;
            ancestor = parent->parentService;
        }
    }
    if (!preflightOnly) {
        // A later refusal still safely leaves the original polling path enabled.
        WakePlayableServiceTree(engine, *row);
    }
    const auto rememberControlTarget = [&]() noexcept {
        if (!preflightOnly && row->pendingControlTarget == 0 && requestedInstance != row->rootInstance) {
            row->pendingControlTarget = requestedInstance;
            row->pendingControlTargetEpoch = owner.scheduleEpoch;
        }
    };
    const auto acceptCancellation = [&]() noexcept {
        if (!preflightOnly) {
            if (row->pendingCancellationIntent != 0) rememberControlTarget();
            row->pendingRegisteredStopCapture = false;
        }
        return PlayableControlStatus::Ok;
    };
    if (intent == PlayableCancellationIntent::Stop && row->pendingRegisteredStopCapture) {
        fadeMs = row->pendingCancellationFadeMs;
        cause = row->pendingControlCause;
    }
    if (row->pendingCancellationIntent != 0) return acceptCancellation();
    if (transportReset && !preflightOnly && !preparedCommit) {
        auto* attempt = FindImmediateEntryAttempt(engine, row->PendingImmediateCohortRoot());
        if (attempt != nullptr && attempt->privateVcProducerCount != 0 &&
            !engine.RegisteredPendingVariableCohortRepreparePending(*attempt) &&
            (engine.immediateActionLane.OwnsPrivate(attempt->lane, attempt->root) ||
             engine.immediateActionLane.OwnsNeverCommitted(attempt->lane, attempt->root))) {
            if (!MatchesPrivateImmediateVcProducerChain(engine, *attempt, true))
                return PlayableControlStatus::Backpressure;
            for (const auto& member : engine.playableServices) {
                if (member.phase == EnginePlayableStartPhase::Free ||
                    member.PendingImmediateCohortRoot() != attempt->root) continue;
                if (!member.BelongsToImmediateCohort(attempt->root) ||
                    engine.ResolvePlayableService(EnginePlayableServiceReference{member.identity,
                        member.ownerInstance, member.ownerEpoch, member.invocationGeneration}) != &member)
                    return PlayableControlStatus::Backpressure;
            }
            if (!engine.actionFirings.MarkTreeStopping(attempt->root, ActionTerminalReason::TransportReset)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return PlayableControlStatus::Backpressure;
            }
            // Preserve the originals until the registered abort has captured and returned every owner.
            for (auto& member : engine.playableServices) {
                if (member.phase == EnginePlayableStartPhase::Free ||
                    member.PendingImmediateCohortRoot() != attempt->root) continue;
                if (member.pendingCancellationIntent == 0 && !member.pendingRegisteredStopCapture)
                    member.pendingControlCause = cause;
                member.pendingCancellationIntent = static_cast<std::uint8_t>(intent) + 1u;
                member.pendingCancellationFadeMs = 0;
                member.pendingRegisteredStopCapture = false;
                member.Invocation().actionTerminalResult = VN_OK;
                member.Invocation().actionTerminalReason = ActionTerminalReason::TransportReset;
                member.controlReason = PlayableControlReason::None;
                member.controlLifecycle = PlayableControlLifecycle::Cancelling;
            }
            attempt->producerAbortPendingVariableStop = true;
            attempt->producerAbortPending = true;
            (void)ServiceAbortingVariableControlProducer(engine, *attempt, engine.mixer.BlocksRendered());
            return acceptCancellation();
        }
    }
    if (intent == PlayableCancellationIntent::Stop) {
        auto* attempt = FindImmediateEntryAttempt(engine, row->PendingImmediateCohortRoot());
        if (attempt != nullptr && !preflightOnly && !preparedCommit &&
            !engine.RegisteredPendingVariableCohortRepreparePending(*attempt) &&
            attempt->privateVcProducerCount != 0 &&
            engine.immediateActionLane.OwnsPrivate(attempt->lane, attempt->root) &&
            MatchesPrivateImmediateVcProducerChain(engine, *attempt, true)) {
            bool capturable = true;
            bool participant = false;
            bool installationPending = false;
            bool queueFree = attempt->queueContinuationCount == 0 && attempt->queueFutureCount == 0 &&
                !attempt->QueueCoordinators().initialQueueCoordinator.Valid();
            auto token = attempt->privateVcProducerHead;
            for (std::uint32_t index = 0; index < attempt->privateVcProducerCount; ++index) {
                auto* member = FindFrontierAttempt(engine, token);
                auto* group = member == nullptr ? nullptr : engine.OriginalPendingVariableGroupForProducer(*member, *attempt);
                if (group == nullptr || !PendingVariableGroupHasDeterministicTreeDomain(engine, *member, *attempt, *group)) {
                    capturable = false;
                    break;
                }
                participant |= member->row == row;
                queueFree &= group->queueNativeOriginCount == 0 && member->frontierQueueCount == 0;
                for (std::uint32_t leaf = 0; leaf < group->leafCount; ++leaf) {
                    if (!engine.MatchesPendingVariableGroupLeaf(*group, leaf)) return PlayableControlStatus::Backpressure;
                    const auto& source = engine.pendingVariableLeafSources[group->leafArms[leaf].slot];
                    if (engine.originalSourceSubmissions.IsOriginalInstalledSourceCurrent(source.source, source.sourceIdentity) &&
                        engine.voices.IsOriginalSourceBodyCurrent(source.body)) continue;
                    if (!engine.originalSourceSubmissions.IsOriginalSourceInstallationPending(
                            source.source, source.body, source.sourceIdentity)) return PlayableControlStatus::Backpressure;
                    installationPending = true;
                }
                token = member->privateInitialVcPageCohort.rootProducerNext;
            }
            if (capturable && participant && !token.Valid()) {
                if (!row->pendingRegisteredStopCapture) {
                    row->pendingCancellationFadeMs = fadeMs;
                    row->pendingControlCause = cause;
                }
                row->pendingRegisteredStopCapture = true;
                rememberControlTarget();
                if (installationPending || (queueFree && !serviceRegisteredCapture)) {
                    // First filing stays in Update, after the original Source commands are installed.
                    return PlayableControlStatus::Ok;
                }
                std::uint64_t anchor = ActionImmediateStartFrame(engine);
                bool waiting = false;
                if (queueFree) {
                    if (attempt->producerAbortPending) return PlayableControlStatus::Backpressure;
                    const bool prepared = FileRegisteredPrivateVcRoot(engine, *attempt, anchor, &anchor, &waiting);
                    if (!prepared && waiting) {
                        if (!engine.RegisteredPendingVariableCohortRepreparePending(*attempt))
                            return PlayableControlStatus::Ok;
                    } else {
                        bool stopped = prepared && CaptureRegisteredPrivateVcAbortVoices(engine, *attempt);
                        // Withdraw every accepted Stop before the shared lane becomes visible to audio.
                        // Cancellation intents and physical stops must wait until Bind has authenticated the originals.
                        for (auto& member : engine.playableServices) {
                            if (!stopped) break;
                            if (member.phase == EnginePlayableStartPhase::Free ||
                                member.PendingImmediateCohortRoot() != attempt->root || !member.pendingRegisteredStopCapture) continue;
                            auto& receiver = member.privateImmediateEntry;
                            stopped = MatchesPrivateImmediateEntryReceiver(engine, member) &&
                                engine.immediateActionLane.RequestPrivateEntryStop(receiver.lane, receiver.root,
                                    receiver.ordinal, receiver.entry);
                            if (stopped) receiver.stopAccepted = true;
                        }
                        auto* head = FindFrontierAttempt(engine, attempt->privateVcProducerHead);
                        const bool filed = stopped && head != nullptr && head->row != nullptr &&
                            BindPendingVariableControlLane(engine, *head->row, *head, *attempt, anchor, 0, 0, 0);
                        if (!filed) {
                            attempt->producerAbortPending = true;
                            attempt->producerFailureCapacity = !prepared;
                            (void)ServiceAbortingVariableControlProducer(engine, *attempt, engine.mixer.BlocksRendered());
                            return PlayableControlStatus::Backpressure;
                        }
                        // Bind releases the producer chain; row identities remain owned by the same cohort.
                        for (auto& member : engine.playableServices) {
                            if (member.phase == EnginePlayableStartPhase::Free ||
                                member.PendingImmediateCohortRoot() != attempt->root || !member.pendingRegisteredStopCapture) continue;
                            member.pendingCancellationIntent = static_cast<std::uint8_t>(intent) + 1u;
                            member.pendingRegisteredStopCapture = false;
                            RecordServiceControlCause(engine, member, member.pendingControlCause);
                            (void)ServicePrivateImmediateEntryVoiceStops(engine, member);
                        }
                        return acceptCancellation();
                    }
                } else {
                    // Queue timing and actual reselection retain the existing complete-cohort reprepare path.
                    (void)FileRegisteredPrivateVcRoot(engine, *attempt, anchor, &anchor, &waiting, true);
                    if (!waiting || !engine.RegisteredPendingVariableCohortRepreparePending(*attempt))
                        return PlayableControlStatus::Backpressure;
                }
            }
        }
        if (attempt != nullptr && engine.RegisteredPendingVariableCohortRepreparePending(*attempt)) {
            auto token = attempt->privateVcProducerHead;
            bool participant = false;
            bool allStopping = true;
            for (std::uint32_t index = 0; index < attempt->privateVcProducerCount; ++index) {
                const auto* member = FindFrontierAttempt(engine, token);
                if (member == nullptr || !engine.MatchesRegisteredPendingVariableCohortReprepare(*member, *attempt))
                    return PlayableControlStatus::Backpressure;
                participant |= member->row == row;
                allStopping &= member->row == row || member->row->pendingCancellationIntent != 0 ||
                    member->row->pendingRegisteredStopCapture;
                token = member->privateInitialVcPageCohort.rootProducerNext;
            }
            if (!participant || token.Valid()) return PlayableControlStatus::Backpressure;
            if (outCancellationRequired != nullptr) *outCancellationRequired = true;
            if (!preflightOnly) {
                row->pendingControlCause = cause;
                row->pendingCancellationIntent = static_cast<std::uint8_t>(intent) + 1u;
                row->pendingCancellationFadeMs = fadeMs;
                if (allStopping) {
                    attempt->producerAbortPendingVariableStop = true;
                    attempt->producerAbortPending = true;
                }
            }
            return acceptCancellation();
        }
        auto* producer = attempt == nullptr ? nullptr : FindFrontierAttempt(engine,
            {attempt->producerSlot, attempt->producerGeneration});
        auto* retired = producer == nullptr || producer->row != row ? nullptr
            : engine.OriginalPendingVariableGroupForProducer(*producer, *attempt);
        const bool retiredUnbound = retired != nullptr && engine.PendingVariableGroupSourcesSettled(*retired) &&
            attempt->queueContinuationCount == 1 && attempt->queueFutureCount == 0 &&
            engine.immediateActionLane.OwnsNeverCommitted(attempt->lane, attempt->root);
        if (retiredUnbound &&
            (!ProveUnboundInitialVariableControlAbort(engine, *attempt, *producer, retired) ||
             !CaptureRetiredPendingVariableAbortVoices(engine, *attempt, *producer, retired)))
            return PlayableControlStatus::Backpressure;
        if (producer != nullptr && producer->row == row &&
            (retiredUnbound || engine.OriginalPendingVariableGroupForReprepare(*producer, *attempt) != nullptr)) {
            if (outCancellationRequired != nullptr) *outCancellationRequired = true;
            if (!preflightOnly) {
                // Return prepared child ancestry before the normal Stop bumps its parent epoch.
                row->pendingControlCause = cause;
                row->pendingCancellationIntent = static_cast<std::uint8_t>(intent) + 1u;
                row->pendingCancellationFadeMs = fadeMs;
                attempt->producerAbortPendingVariableStop = true;
                attempt->producerAbortRetiredSources = retiredUnbound;
                attempt->producerAbortPending = true;
            }
            return acceptCancellation();
        }
    }
    if (HasRetainedImmediateRetryCleanup(engine, *row)) {
        if (outCancellationRequired != nullptr) *outCancellationRequired = true;
        if (!preflightOnly) {
            row->pendingControlCause = cause;
            row->pendingCancellationIntent = static_cast<std::uint8_t>(intent) + 1u;
            row->pendingCancellationFadeMs = fadeMs;
        }
        return acceptCancellation();
    }
    if (intent == PlayableCancellationIntent::Stop && row->privateImmediateEntry.Valid() &&
        !row->privateImmediateEntry.commonPinsRetired) {
        if (!MatchesPrivateImmediateEntryReceiver(engine, *row)) return PlayableControlStatus::Backpressure;
        if (outCancellationRequired != nullptr) *outCancellationRequired = true;
        if (preflightOnly) {
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
            test::ObservePrivateEntryStopPreflightForTest(engine, *row);
#endif
            return acceptCancellation();
        }
        auto* original = FindImmediateEntryAttempt(engine, row->PendingImmediateCohortRoot());
        if (original != nullptr && original->privateVcProducerCount != 0 &&
            (engine.immediateActionLane.OwnsPrivate(original->lane, original->root) ||
             engine.immediateActionLane.OwnsNeverCommitted(original->lane, original->root)) &&
            (!MatchesPrivateImmediateVcProducerChain(engine, *original, true) ||
             !CaptureRegisteredPrivateVcAbortVoices(engine, *original))) return PlayableControlStatus::Backpressure;
        row->pendingControlCause = cause;
        row->pendingCancellationIntent = static_cast<std::uint8_t>(intent) + 1u;
        row->pendingCancellationFadeMs = fadeMs;
        auto& receiver = row->privateImmediateEntry;
        if (engine.immediateActionLane.RequestPrivateEntryStop(receiver.lane, receiver.root,
                receiver.ordinal, receiver.entry)) receiver.stopAccepted = true;
        // Audio may have genuinely ended this same association after preflight.
        // Its saved intent still proceeds through the real terminal receiver.
        (void)ServicePrivateImmediateEntryVoiceStops(engine, *row);
        return acceptCancellation();
    }
    const auto* privateAttempt = FindImmediateEntryAttempt(
        engine, row->PendingImmediateCohortRoot());
    if (privateAttempt != nullptr &&
        privateAttempt->privateCleanupPhase !=
            InitialQueuePrivateCleanupPhase::None &&
        privateAttempt->privateCleanupPhase !=
            InitialQueuePrivateCleanupPhase::Finished) {
        if (outCancellationRequired != nullptr)
            *outCancellationRequired = true;
        if (!preflightOnly) {
            row->pendingControlCause = cause;
            row->pendingCancellationIntent = static_cast<std::uint8_t>(intent) + 1u;
            row->pendingCancellationFadeMs = fadeMs;
        }
        return acceptCancellation();
    }
    // Nested VariableControl keeps its own row root for internal scheduling,
    // while public control targets the complete enclosing playable tree.
    instance = row->rootInstance;
    const PlayableStorageBases storageBases =
        StorageBasesForRow(engine, *row);
    if (row->controlLifecycle == PlayableControlLifecycle::Cancelling ||
        (contentRevision &&
         row->controlReason == PlayableControlReason::ContentRevision) ||
        (transportReset &&
         row->phase == EnginePlayableStartPhase::Cancelling)) {
        return acceptCancellation();
    }

    std::uint32_t liveChildCount = 0;
    bool guardedChild = false;
    bool invalidOwnedSource = false;
    const auto serviceForOwnedRender = [&](VnVoiceHandle render, PlayableInstanceHandle root) {
        if (engine.sourceTerminals.OccupiedCount() != 0) {
            for (std::uint32_t slot = 0; slot < engine.sourceTerminals.Capacity(); ++slot) {
                const auto* source = engine.sourceTerminals.At(slot);
                if (!source->occupied || source->render != render) continue;
                const auto* resourceOwner = engine.ResolveSourceResourceOwner(source->resourceOwner);
                // A live service from another controller cannot authorize this render.
                if (resourceOwner == nullptr || resourceOwner->rootInstance != source->controller) {
                    for (const auto& candidate : engine.playableServices) {
                        if (candidate.phase != EnginePlayableStartPhase::Free && candidate.rootInstance == root &&
                            IsPlayableServiceDescendant(engine, candidate, *row)) invalidOwnedSource = true;
                    }
                    return static_cast<const EnginePlayableServiceRow*>(nullptr);
                }
                return IsPlayableServiceDescendant(engine, *resourceOwner, *row)
                    ? resourceOwner : static_cast<const EnginePlayableServiceRow*>(nullptr);
            }
        }
        for (const auto& candidate : engine.playableServices) {
            if (candidate.phase != EnginePlayableStartPhase::Free &&
                candidate.rootInstance == root &&
                IsPlayableServiceDescendant(engine, candidate, *row)) {
                return &candidate;
            }
        }
        return static_cast<const EnginePlayableServiceRow*>(nullptr);
    };
    const auto forEachOwnedRender = [&](const auto& visit) {
        if (OwnsSingleSoundRender(engine, *row, invalidOwnedSource)) {
            visit(row->renderHandle, row, row->rootInstance);
            return;
        }
        if (invalidOwnedSource) return;
        // Each pass has stable service ancestry and source occupancy. Cancellation
        // between passes can change both, so this proof is local to one visit.
        const EnginePlayableServiceRow* onlyDescendant = nullptr;
        bool useSingleDescendant = engine.sourceTerminals.OccupiedCount() == 0;
        if (useSingleDescendant) {
            for (const auto& candidate : engine.playableServices) {
                if (candidate.phase == EnginePlayableStartPhase::Free ||
                    !IsPlayableServiceDescendant(engine, candidate, *row)) continue;
                if (onlyDescendant != nullptr) {
                    useSingleDescendant = false;
                    break;
                }
                onlyDescendant = &candidate;
            }
        }
        engine.ledger.ForEachPlayableOwnedLive(
            [&](VnVoiceHandle render, const VoiceLedger::PlayableParentRef& parent) {
                const auto* service = useSingleDescendant
                    ? (onlyDescendant != nullptr && onlyDescendant->rootInstance == parent.internalToken
                        ? onlyDescendant : nullptr)
                    : serviceForOwnedRender(render, parent.internalToken);
                visit(render, service, PlayableInstanceHandle{});
            });
    };
    const auto stopOwnedRender = [&](const CommandRecord& stop, PlayableInstanceHandle provenLeaf) {
        if (!publishStop(stop)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        } else if (provenLeaf) {
            engine.ledger.MarkTerminating(stop.payload.stop.handle, cause,
                !MonitorSourceFinishedIndependently(engine, provenLeaf));
        } else {
            MarkObservedPlayableVoiceTerminating(engine, stop.payload.stop.handle, cause);
        }
    };
    const auto bindingOwnedByComposite = [&engine](
        const CompletionMutationBinding& binding,
        CompositeCompletionOwnerToken composite) {
        CompositeCompletionOwnerInfo info{};
        if (!engine.compositeCompletionOwners.Capture(composite, &info)) return false;
        for (std::uint32_t index = 0; index < info.leafCount; ++index) {
            KnownScheduleLeafV1 leaf{};
            if (!engine.compositeCompletionOwners.CaptureLeaf(composite, index, &leaf)) return false;
            if (SameCompletionMutationBinding(binding, {leaf.occurrence, leaf.predicate.owner})) return true;
        }
        return false;
    };
    forEachOwnedRender(
        [&](VnVoiceHandle render, const EnginePlayableServiceRow* row, PlayableInstanceHandle) {
            if (row != nullptr &&
                engine.voices.IsAlive(render)) {
                const auto storageBases = StorageBasesForRow(engine, *row);
                ++liveChildCount;
                if (externalCommands != nullptr && preflightOnly) {
                    CommandRecord stop{};
                    stop.opcode = kOpcodeStop;
                    stop.payload.stop.handle = render;
                    try { externalCommands->commands.push_back(stop); }
                    catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); invalidOwnedSource = true; }
                }
                CompletionMutationBinding binding{};
                if (!engine.ledger.CaptureCompletionMutationForRender(
                        render, &binding)) {
                    if (!(row->queueMode &&
                          (render == row->renderHandle ||
                           render == (row->HasFeatureArrays() ? row->QueuePayload().queueSuccessorRenderHandle : 0u) ||
                           QueueChainOwnsRender(*row, render)))) {
                        guardedChild = true;
                    }
                    return;
                }
                const bool ownedByRetainedNativeFuture = [&]() noexcept {
                    if (!row->queueMode || !row->queueInstance.Valid() ||
                        row->queueInstance.slot >= engine.originalQueueReplacementHolders.size()) return false;
                    const auto& held = engine.originalQueueReplacementHolders[row->queueInstance.slot];
                    if (held.phase < Engine::OriginalQueueReplacementHolder::Phase::Selected ||
                        held.queue.generation != row->queueInstance.generation ||
                        engine.ResolvePlayableService(held.service) != row || !held.serviceRetention.Valid() ||
                        !held.current.Valid() || !held.oldBankRetention.Valid()) return false;
                    const auto& old = held.oldFuture;
                    return old.queueSuccessorProgramBank != nullptr &&
                        held.oldBankRetention.Generation() == old.queueSuccessorProgramBank->Generation() &&
                        old.queueSuccessorArm.Valid() &&
                        render == ((static_cast<std::uint64_t>(old.queueSuccessorArm.renderGeneration) << 32) |
                            old.queueSuccessorArm.renderSlot) &&
                        SameCompletionMutationBinding(binding,
                            {old.queueSuccessorOccurrence, old.queueSuccessorCompletion.owner});
                }();
                const bool ownedByQueue =
                    row->queueMode && row->HasFeatureArrays() &&
                    ((IsBoundKnownCompletionPredicate(
                          row->QueuePayload().queueCurrentCompletion) &&
                      SameCompletionMutationBinding(
                          binding,
                          {row->QueuePayload().queueCurrentOccurrence,
                           row->QueuePayload().queueCurrentCompletion.owner})) ||
                     (row->HasFeatureArrays() && IsBoundKnownCompletionPredicate(
                          row->QueueFiling().queueSuccessorCompletion) &&
                      SameCompletionMutationBinding(
                          binding,
                          {row->QueueFiling().queueSuccessorOccurrence,
                            row->QueueFiling().queueSuccessorCompletion.owner})) ||
                     bindingOwnedByComposite(
                         binding, row->QueuePayload().queueCurrentCompositeOwner) ||
                     (row->HasFeatureArrays() && bindingOwnedByComposite(
                         binding, row->QueueFiling().queueSuccessorCompositeOwner)));
                guardedChild =
                    guardedChild ||
                    (!ownedByQueue && !ownedByRetainedNativeFuture && !QueueChainOwnsRender(*row, render, &binding) &&
                     !AuthoredStopOwnsCompletionBinding(engine, *row, render, binding) &&
                     CompletionMutationBindingBlocks(engine, binding));
            }
        });
    TimelineArmObservation arm{};
    const bool armLive = engine.timelineArms.Observe(row->arm, &arm);
    const bool audibleRetiring =
        row->controlLifecycle == PlayableControlLifecycle::AudibleRetiring ||
        row->controlLifecycle ==
            PlayableControlLifecycle::FailingAudibleRetiring;
    if (audibleRetiring && liveChildCount == 0 &&
        (!armLive || arm.state == ArmState::Tombstoned)) {
        return acceptCancellation();
    }
    if (guardedChild || invalidOwnedSource) {
        engine.commands.NoteBackpressure();
        return PlayableControlStatus::Backpressure;
    }
    if (row->queueMode && row->queueArrivalDecision.Valid() &&
        intent != PlayableCancellationIntent::Stop) {
        engine.commands.NoteBackpressure();
        return PlayableControlStatus::Backpressure;
    }
    if (row->queueMode && row->queueContinuationPrepared &&
        !CanAbortQueueSourceArm(engine, *row) &&
        intent != PlayableCancellationIntent::Stop) {
        engine.commands.NoteBackpressure();
        return PlayableControlStatus::Backpressure;
    }
    if (!engine.playableInstances.CanBumpScheduleEpoch(instance)) {
        engine.commands.NoteBackpressure();
        return PlayableControlStatus::Backpressure;
    }
    if (externalCommands == nullptr && groupTargets == nullptr && !aggregatePreflight && !AdmitCommandBatch(engine, liveChildCount)) {
        engine.commands.NoteBackpressure();
        return PlayableControlStatus::Backpressure;
    }
    if (!CancelTransferredQueueArrivals(engine, *row, true)) {
        engine.commands.NoteBackpressure();
        return PlayableControlStatus::Backpressure;
    }
    if (outCommandCount != nullptr) {
        *outCommandCount = liveChildCount;
    }
    const AudioSliceInvalidateReason sliceReason =
        transportReset
            ? AudioSliceInvalidateReason::TransportReset
            : contentRevision
                  ? AudioSliceInvalidateReason::WorldReplacement
                  : AudioSliceInvalidateReason::Cancel;
    const std::uint32_t sliceReasonBit =
        transportReset
            ? AudioSliceReasonTransportReset
            : contentRevision
                  ? AudioSliceReasonWorldReplacement
                  : AudioSliceReasonCancel;
    const auto cancellationGroupIdentity = [&engine](
        DecisionToken decision, std::uint64_t frame,
        PreparedGroupToken pages, ScheduleGroupSliceIdentity lane,
        ScheduleGroupSliceIdentity* out) noexcept {
        if (out == nullptr || !pages.Valid() ||
            engine.config.blockFrames == 0) return false;
        if (lane.Valid()) {
            if (!lane.Exact() ||
                lane.backing != ScheduleGroupBacking::ImmediateLane ||
                lane.decision.slot != decision.slot ||
                lane.decision.generation != decision.generation ||
                lane.committedRow != pages.slot ||
                lane.rowClaimGeneration != pages.generation) return false;
            *out = lane;
            return true;
        }
        *out = {};
        out->absoluteQuantum = frame / engine.config.blockFrames;
        out->pageGeneration = pages.generation;
        out->decision = decision;
        return true;
    };
    const auto canInvalidateCommittedDecision =
        [&engine, row, sliceReasonBit, &cancellationGroupIdentity](
            bool committed, DecisionToken decision,
            std::uint64_t frame, PreparedGroupToken pages,
            ScheduleGroupSliceIdentity lane) {
            if (!committed) {
                return true;
            }
            DecisionCommittedSnapshot decisionSnapshot{};
            if (!decision.Valid() ||
                !engine.decisions.CaptureCommitted(
                    decision, &decisionSnapshot)) {
                return false;
            }
            if (!pages.Valid()) {
                return true;
            }
            if (engine.config.blockFrames == 0 ||
                !decisionSnapshot.pages.Valid() ||
                decisionSnapshot.pages.slot != pages.slot ||
                decisionSnapshot.pages.generation != pages.generation) {
                return false;
            }
            ScheduleGroupSliceIdentity identity{};
            if (!cancellationGroupIdentity(
                    decision, frame, pages, lane, &identity)) return false;
            SchedulePageGroupView group{};
            if (!engine.timelinePool.ResolveScheduleGroupSliceProducer(
                    identity, &group) &&
                !engine.timelinePool.ResolveScheduleGroupSliceProducer(
                    identity, &group)) {
                // A fully consumed transient Start page may retire before
                // its playing source or persistent controller is stopped.
                const bool applied =
                    decisionSnapshot.audioState == AudioGroupState::Admitted &&
                    decisionSnapshot.sliceCount != 0 &&
                    decisionSnapshot.consumedSlices == decisionSnapshot.sliceCount &&
                    decisionSnapshot.lastAudioSequence != 0 &&
                    decisionSnapshot.lastAudioSequence <= engine.mixer.BlocksRendered();
                return applied || decisionSnapshot.audioState ==
                           AudioGroupState::Invalidated ||
                       decisionSnapshot.audioState ==
                           AudioGroupState::PostStartInvalidated ||
                       decisionSnapshot.audioState ==
                           AudioGroupState::DeadlineInvalidated ||
                       decisionSnapshot.audioState ==
                           AudioGroupState::PostStartDeadlineInvalidated ||
                       decisionSnapshot.audioState ==
                           AudioGroupState::Retired;
            }
            if (group.lease == nullptr) {
                return false;
            }
            const AudioSliceLeaseSnapshot lease = group.lease->Capture();
            if (lease.state != AudioSliceState::SliceClaimed &&
                lease.state !=
                    AudioSliceState::SliceClaimedWithInvalidation) {
                return true;
            }
            const bool sameDeferredIdentity =
                row->variableControlDeferredCancellation &&
                row->variableControlDeferredCancellationSlice.
                        absoluteQuantum == identity.absoluteQuantum &&
                row->variableControlDeferredCancellationSlice.
                        pageGeneration == identity.pageGeneration &&
                row->variableControlDeferredCancellationSlice.
                        decision.slot == identity.decision.slot &&
                row->variableControlDeferredCancellationSlice.
                        decision.generation ==
                    identity.decision.generation &&
                row->variableControlDeferredCancellationSlice.
                        sliceIndex == identity.sliceIndex;
            return !row->variableControlDeferredCancellation ||
                   (sameDeferredIdentity &&
                    row->variableControlDeferredCancellationReasonBit ==
                        sliceReasonBit);
        };
    if (preflightOnly &&
        ((row->variableControlDiscreteDecisionCommitted &&
          !canInvalidateCommittedDecision(
             row->variableControlDiscreteDecisionCommitted,
             row->variableControlDiscreteDecision, row->startFrame,
             row->variableControlDiscretePages,
             row->InitialLaneDiscreteGroup())) ||
         (row->variableControlContinuousDecisionCommitted &&
          !canInvalidateCommittedDecision(
             row->variableControlContinuousDecisionCommitted,
             row->variableControlContinuousDecision, row->startFrame,
             row->variableControlContinuousPages,
             row->InitialLaneContinuousGroup())) ||
         (row->variableControlDiscreteRetargetDecisionCommitted &&
          !canInvalidateCommittedDecision(
             row->variableControlDiscreteRetargetDecisionCommitted,
             row->VariablePayload().variableControlDiscreteRetargetDecision,
             row->VariablePayload().variableControlDiscreteRetargetFrame,
             row->VariablePayload().variableControlDiscreteRetargetPages, {})) ||
         (row->variableControlRetargetDecisionCommitted &&
          !canInvalidateCommittedDecision(
             row->variableControlRetargetDecisionCommitted,
             row->VariablePayload().variableControlRetargetDecision,
             row->VariablePayload().variableControlRetargetFrame,
             row->VariablePayload().variableControlRetargetPages, {})))) {
        engine.commands.NoteBackpressure();
        return PlayableControlStatus::Backpressure;
    }
    if (row->queueMode) {
        const QueueCancellationLeaseStatus queueLease =
            GuardQueueCancellationSlices(
                engine, *row, sliceReason, false);
        if (queueLease == QueueCancellationLeaseStatus::Deferred) {
            if (intent != PlayableCancellationIntent::Stop &&
                (preflightOnly || !preparedCommit)) {
                if (!preflightOnly && DropLiveScheduleGroupMemberArms(engine,
                        engine.mixer.BlocksRendered(), true, row, false, sliceReason, true) ==
                    QueueCancellationLeaseStatus::Failed) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                engine.commands.NoteBackpressure();
                return PlayableControlStatus::Backpressure;
            }
        }
        if (queueLease == QueueCancellationLeaseStatus::Failed) {
            if (intent != PlayableCancellationIntent::Stop) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return PlayableControlStatus::Backpressure;
            }
        }
    }
    if (preflightOnly) {
        if (externalCommands != nullptr) externalCommands->ready = true;
        if (outCancellationRequired != nullptr) {
            *outCancellationRequired = true;
        }
        return acceptCancellation();
    }
    if (auto* anchor = FindPendingScheduleAnchorAttempt(engine, *row); anchor != nullptr &&
        !RetirePendingScheduleAnchorSources(engine, *anchor)) {
        // Capture the real pending Source receipt before a generic Stop can release its voice.
        row->pendingControlCause = cause;
        row->pendingCancellationIntent = static_cast<std::uint8_t>(intent) + 1u;
        row->pendingCancellationFadeMs = fadeMs;
        return acceptCancellation();
    }
    const auto cancelGuard = DropLiveScheduleGroupMemberArms(engine, engine.mixer.BlocksRendered(),
        true, row, false, sliceReason, true);
    if (cancelGuard == QueueCancellationLeaseStatus::Failed) {
        engine.commands.NoteBackpressure();
        return PlayableControlStatus::Backpressure;
    }
    if (cancelGuard == QueueCancellationLeaseStatus::Deferred) {
        row->pendingControlCause = cause;
        row->pendingCancellationIntent = static_cast<std::uint8_t>(intent) + 1u;
        row->pendingCancellationFadeMs = fadeMs;
        forEachOwnedRender([&](VnVoiceHandle render, const EnginePlayableServiceRow* actual,
                               PlayableInstanceHandle provenLeaf) {
            const auto* voice = engine.voices.Resolve(render);
            if (actual == nullptr || voice == nullptr || voice->timelineGated || engine.ledger.IsTerminating(render)) return;
            CommandRecord stop{};
            stop.opcode = kOpcodeStop;
            stop.payload.stop.handle = render;
            stop.payload.stop.fadeMs = fadeMs;
            stopOwnedRender(stop, provenLeaf);
        });
        return acceptCancellation();
    }
    if (!ReturnOriginalPlainSourceReferences(engine, *row, engine.mixer.BlocksRendered(),
            static_cast<std::uint8_t>(intent) + 1u, fadeMs, cause)) {
        row->pendingControlCause = cause;
        row->pendingCancellationIntent = static_cast<std::uint8_t>(intent) + 1u;
        row->pendingCancellationFadeMs = fadeMs;
        return acceptCancellation();
    }
    row->pendingCancellationIntent = 0;
    if (row->immediateLane.Valid() && !engine.immediateActionLane.Cancel(row->immediateLane)) {
        row->pendingControlCause = cause;
        row->pendingCancellationIntent = static_cast<std::uint8_t>(intent) + 1u;
        row->pendingCancellationFadeMs = fadeMs;
        return acceptCancellation();
    }
    const auto invalidateCommittedDecision = [&engine, row, sliceReason,
                                               sliceReasonBit,
                                               &cancellationGroupIdentity](
        bool committed, DecisionToken decision,
        std::uint64_t frame, PreparedGroupToken pages,
        ScheduleGroupSliceIdentity lane,
        bool* outDeferred) {
        *outDeferred = false;
        if (!committed || !decision.Valid()) {
            return true;
        }
        if (pages.Valid() && engine.config.blockFrames != 0) {
            SchedulePageGroupView group{};
            ScheduleGroupSliceIdentity identity{};
            if (!cancellationGroupIdentity(
                    decision, frame, pages, lane, &identity)) return false;
            if ((engine.timelinePool.ResolveScheduleGroupSliceProducer(
                     identity, &group) ||
                 engine.timelinePool.ResolveScheduleGroupSliceProducer(
                     identity, &group)) &&
                group.lease != nullptr) {
                const bool sameDeferredIdentity =
                    row->variableControlDeferredCancellation &&
                    row->variableControlDeferredCancellationSlice.
                            absoluteQuantum == identity.absoluteQuantum &&
                    row->variableControlDeferredCancellationSlice.
                            pageGeneration == identity.pageGeneration &&
                    row->variableControlDeferredCancellationSlice.
                            decision.slot == identity.decision.slot &&
                    row->variableControlDeferredCancellationSlice.
                            decision.generation ==
                        identity.decision.generation &&
                    row->variableControlDeferredCancellationSlice.
                            sliceIndex == identity.sliceIndex;
                if (row->variableControlDeferredCancellation &&
                    !sameDeferredIdentity &&
                    group.lease->Capture().state ==
                        AudioSliceState::SliceClaimed) {
                    return false;
                }
                const AudioSliceInvalidateDisposition disposition =
                    group.lease->Invalidate(sliceReason);
                if (disposition ==
                    AudioSliceInvalidateDisposition::DeferredAfterClaim) {
                    if (row->variableControlDeferredCancellation &&
                        (!sameDeferredIdentity ||
                         row->variableControlDeferredCancellationReasonBit !=
                             sliceReasonBit)) {
                        return false;
                    }
                    *outDeferred = true;
                    row->variableControlDeferredCancellationSlice = identity;
                    row->variableControlDeferredCancellationReasonBit =
                        sliceReasonBit;
                    row->variableControlDeferredCancellation = true;
                    return true;
                }
            }
        }
        const DecisionInvalidationDisposition invalidated =
            engine.decisions.Invalidate(decision);
        if (invalidated ==
                DecisionInvalidationDisposition::NewlyInvalidated ||
            invalidated ==
                DecisionInvalidationDisposition::AlreadyInvalidated) {
            return true;
        }
        DecisionCommittedSnapshot snapshot{};
        if (invalidated != DecisionInvalidationDisposition::NotEligible ||
            !engine.decisions.CaptureCommitted(decision, &snapshot)) {
            return false;
        }
        return snapshot.audioState == AudioGroupState::DeadlineInvalidated ||
               snapshot.audioState ==
                   AudioGroupState::PostStartDeadlineInvalidated ||
               snapshot.audioState == AudioGroupState::Retired;
    };
    bool discreteInitialDeferred = false;
    bool continuousInitialDeferred = false;
    bool discreteRetargetDeferred = false;
    bool continuousRetargetDeferred = false;
    if ((row->variableControlDiscreteDecisionCommitted &&
         !invalidateCommittedDecision(
            row->variableControlDiscreteDecisionCommitted,
            row->variableControlDiscreteDecision,
            row->startFrame,
            row->variableControlDiscretePages,
            row->InitialLaneDiscreteGroup(),
            &discreteInitialDeferred)) ||
        (row->variableControlContinuousDecisionCommitted &&
         !invalidateCommittedDecision(
            row->variableControlContinuousDecisionCommitted,
            row->variableControlContinuousDecision,
            row->startFrame,
            row->variableControlContinuousPages,
            row->InitialLaneContinuousGroup(),
            &continuousInitialDeferred)) ||
        (row->variableControlDiscreteRetargetDecisionCommitted &&
         !invalidateCommittedDecision(
            row->variableControlDiscreteRetargetDecisionCommitted,
            row->VariablePayload().variableControlDiscreteRetargetDecision,
            row->VariablePayload().variableControlDiscreteRetargetFrame,
            row->VariablePayload().variableControlDiscreteRetargetPages,
            {},
            &discreteRetargetDeferred)) ||
        (row->variableControlRetargetDecisionCommitted &&
         !invalidateCommittedDecision(
            row->variableControlRetargetDecisionCommitted,
            row->VariablePayload().variableControlRetargetDecision,
            row->VariablePayload().variableControlRetargetFrame,
            row->VariablePayload().variableControlRetargetPages,
            {},
            &continuousRetargetDeferred))) {
        engine.commands.NoteBackpressure();
        return PlayableControlStatus::Backpressure;
    }
    if (!preflightOnly && row->ordinaryStartTransaction.Valid())
        (void)CaptureOrdinaryUnpublishedStartProof(engine, *row);
    const auto invalidateQueue = [&]() noexcept {
        const auto blocks = engine.mixer.BlocksRendered();
        const auto frame = blocks > UINT64_MAX / engine.config.blockFrames
            ? UINT64_MAX : blocks * engine.config.blockFrames;
        return contentRevision ? FailQueueForWorldReplacement(engine, *row, frame)
                               : FailQueueForTransportReset(engine, *row, frame);
    };
    const bool nativeQueueInvalidation = (contentRevision || transportReset) && row->queueMode &&
        row->HasFeatureArrays() && row->QueuePayload().nativeTransitionPending;
    // A pending activation may need its normal settlement before cancellation.
    // A retry must not change the epoch of that still-owned native subtree.
    if (nativeQueueInvalidation && !invalidateQueue()) return PlayableControlStatus::Backpressure;
    const IssueResult epoch =
        engine.playableInstances.BumpScheduleEpochChecked(instance, MonitorCauseForInstance(engine, instance, cause));
    if (epoch.status != IssueStatus::Ok) {
        engine.commands.NoteBackpressure();
        return PlayableControlStatus::Backpressure;
    }
    row->pendingControlCause = cause;
    RecordServiceControlCause(engine, *row, cause);
    if (requestedInstance != instance)
        engine.playableInstances.RecordControlCause(requestedInstance, cause);
    if (!CancelTransferredQueueArrivals(engine, *row, false)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return PlayableControlStatus::Backpressure;
    }

    if ((contentRevision || transportReset) && row->queueMode && !nativeQueueInvalidation &&
        !invalidateQueue()) return PlayableControlStatus::Backpressure;

    if ((contentRevision || transportReset) && row->Invocation().actionFiring != 0 &&
        !engine.actionFirings.MarkTreeStopping(
            row->Invocation().actionFiring,
            contentRevision ? ActionTerminalReason::WorldReplaced
                            : ActionTerminalReason::TransportReset)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return PlayableControlStatus::Backpressure;
    }
    if ((contentRevision || transportReset) && row->Invocation().actionFiring != 0) {
        auto stoppedRoot = row->Invocation().actionFiring;
        bool capturedRoot = false;
        for (std::uint32_t depth = 0; depth < engine.actionFirings.Capacity(); ++depth) {
            ActionFiringSnapshot snapshot{};
            if (!engine.actionFirings.Capture(stoppedRoot, &snapshot)) break;
            if (snapshot.parent == 0) { capturedRoot = true; break; }
            stoppedRoot = snapshot.parent;
        }
        if (!capturedRoot) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return PlayableControlStatus::Backpressure;
        }
        bool returned = true;
        for (auto& stop : engine.authoredStopRoots) {
            if (!stop.committed || !stop.operation ||
                !engine.actionFirings.BelongsToTree(stoppedRoot,
                    stop.operation->Identity().actionFiring)) continue;
            returned = CancelAuthoredStopOperation(engine, stop, true) && returned;
        }
        if (!returned) {
            row->pendingControlCause = cause;
            row->pendingCancellationIntent = static_cast<std::uint8_t>(intent) + 1u;
            row->pendingCancellationFadeMs = fadeMs;
            return acceptCancellation();
        }
        auto& pending = row->Invocation().pendingStopRetirement;
        if (pending.actionFiring != 0 &&
            engine.actionFirings.BelongsToTree(stoppedRoot, pending.actionFiring)) pending = {};
    }
    if (contentRevision) {
        row->Invocation().actionTerminalResult = VN_OK;
        row->Invocation().actionTerminalReason = ActionTerminalReason::WorldReplaced;
    } else if (transportReset) {
        row->Invocation().actionTerminalResult = VN_OK;
        row->Invocation().actionTerminalReason = ActionTerminalReason::TransportReset;
    }

    if (row->queueMode) {
        if (row->HasFeatureArrays() && ClearQueueCompletionOwner(engine, row->renderHandle,
                row->QueuePayload().queueCurrentCompletion)) {
            row->QueuePayload().queueCurrentCompletion = {};
        }
        if (!row->HasFeatureArrays() ||
            ClearQueueCompletionOwner(engine, row->QueuePayload().queueSuccessorRenderHandle,
                row->QueueFiling().queueSuccessorCompletion)) {
            if (row->HasFeatureArrays()) row->QueueFiling().queueSuccessorCompletion = {};
            if (row->HasFeatureArrays()) row->QueueFiling().queueSuccessorSignalOnlyNoOverlap = false;
            if (row->HasFeatureArrays()) row->QueuePayload().queueSuccessorOwner = {};
        }
        if (row->queueContinuationPrepared &&
            row->QueueFiling().queueDecision.Valid() &&
            row->QueueFiling().queueConditional.Valid() &&
            !row->queueArrivalDecision.Valid()) {
            const bool cancelled = !row->QueueFiling().queueDecisionCommitted;
            const bool decisionStopped =
                cancelled
                    ? engine.decisions.Cancel(row->QueueFiling().queueDecision)
                    : engine.decisions.Invalidate(row->QueueFiling().queueDecision) ==
                          DecisionInvalidationDisposition::NewlyInvalidated;
            if (decisionStopped) {
                (void)engine.queueInstances.RetireConditionalForAbort(
                    row->queueInstance, row->QueueFiling().queueConditional,
                    row->QueueFiling().queueDecision);
            }
            TransferAbortedQueueArrival(engine, *row, cancelled);
        } else if (row->queueContinuationPrepared && row->QueueFiling().queueDecision.Valid() &&
                   row->QueueFiling().queueConditional.Valid() && row->queueArrivalDecision.Valid()) {
            const auto invalidation = row->QueueFiling().queueDecisionCommitted
                ? engine.decisions.Invalidate(row->QueueFiling().queueDecision)
                : DecisionInvalidationDisposition::NotEligible;
            const bool stopped = !row->QueueFiling().queueDecisionCommitted
                ? engine.decisions.Cancel(row->QueueFiling().queueDecision)
                : invalidation == DecisionInvalidationDisposition::NewlyInvalidated ||
                  invalidation == DecisionInvalidationDisposition::AlreadyInvalidated;
            if (!stopped || !engine.queueInstances.RetireConditionalForAbort(
                    row->queueInstance, row->QueueFiling().queueConditional, row->QueueFiling().queueDecision)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return PlayableControlStatus::Backpressure;
            }
            BeginQueueSuccessorAbort(engine, *row);
            row->QueueFiling().queueConditional = {};
            row->queueContinuationPrepared = false;
        }
        if (row->queueSuccessorDecision.Valid()) {
            if (!TransferDecisionRetirement(engine, row->queueSuccessorDecision, true)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return PlayableControlStatus::Backpressure;
            }
            row->queueSuccessorDecision = {};
        }
        row->queueAbortRequested = true;
        row->queueNaturalEnd = true;
        row->queueSignalOnlyNoOverlap = false;
    }

    const bool failing = contentRevision ||
        row->controlLifecycle ==
            PlayableControlLifecycle::FailingSourceActive ||
        row->controlLifecycle ==
            PlayableControlLifecycle::FailingAudibleRetiring;
    if (contentRevision) {
        row->sourceCohortFailureOwner = {};
        row->controlReason = PlayableControlReason::ContentRevision;
        row->controlLifecycle =
            PlayableControlLifecycle::FailingSourceActive;
    } else if (transportReset && !failing) {
        row->sourceCohortFailureOwner = {};
        row->controlReason = PlayableControlReason::None;
        row->controlLifecycle = PlayableControlLifecycle::Cancelling;
    } else if (!failing) {
        row->sourceCohortFailureOwner = {};
        row->controlReason = PlayableControlReason::StopRequested;
        row->controlLifecycle = PlayableControlLifecycle::Cancelling;
    }
    const bool music = row->scheduleAggregate && row->scheduleAggregate->musicTree;
    if (music) harken_api::StopMusicTree(engine, *row, fadeMs != 0);
    row->phase = EnginePlayableStartPhase::Cancelling;
    row->pendingFutureCount = 0;
    row->variableControlDiscreteSilent = false;
    if (row->HasFeatureArrays()) {
        row->VariablePayload().variableControlNextEvaluationFrame = 0;
        row->VariablePayload().variableControlDiscretePendingDesiredOrdinal = 0;
        row->VariablePayload().variableControlDiscretePendingDesiredFrame = 0;
    }

    bool aborted = false;
    const auto abortTimelineArm = [&](TimelineArmToken arm) {
        TimelineArmObservation observation{};
        if (engine.timelineArms.Observe(arm, &observation)) {
            const DecisionToken parent =
                observation.parentGroup.decision;
            if ((discreteInitialDeferred &&
                 parent.slot == row->variableControlDiscreteDecision.slot &&
                 parent.generation ==
                     row->variableControlDiscreteDecision.generation) ||
                (continuousInitialDeferred &&
                 parent.slot ==
                     row->variableControlContinuousDecision.slot &&
                 parent.generation ==
                     row->variableControlContinuousDecision.generation) ||
                (discreteRetargetDeferred &&
                 parent.slot ==
                     row->VariablePayload().variableControlDiscreteRetargetDecision.slot &&
                 parent.generation ==
                     row->VariablePayload().variableControlDiscreteRetargetDecision.generation) ||
                (continuousRetargetDeferred &&
                 parent.slot == row->VariablePayload().variableControlRetargetDecision.slot &&
                 parent.generation ==
                     row->VariablePayload().variableControlRetargetDecision.generation)) {
                return false;
            }
        }
        const bool pendingCancelled = AbortTimelineArm(engine, arm);
        if (!pendingCancelled) {
            (void)engine.timelineArms.RequestCancelStartedVoice(arm);
        }
        return pendingCancelled;
    };
    if (row->scheduleLeafCount > 1 &&
        static_cast<std::size_t>(row->scheduleStorageBase) +
                row->scheduleLeafCount <=
            engine.PlayableMemberCount()) {
        aborted = true;
        for (std::uint32_t index = 0;
             index < row->scheduleLeafCount; ++index) {
            aborted = abortTimelineArm(
                          engine.ReadPlayableMember(
                              row->scheduleStorageBase + index).arm) &&
                      aborted;
        }
    } else {
        aborted = abortTimelineArm(row->arm);
    }
    CancelPreparedLoopSubtree(engine, *row);
    if (DefersOrdinarySelection(row)) {
        row->scheduleAggregate->VisitChildren([&](const auto& child) noexcept {
            auto* sound = engine.ResolvePlayableService(child.service);
            if (sound == nullptr) return true;
            const bool initial = !row->selectionCommitted && row->selectionDeltaCount != 0 &&
                !row->scheduleAggregate->children.empty() && &child == &row->scheduleAggregate->children.front();
            if (initial) {
                bool cancelled = false;
                if (engine.timelineArms.RequestCancel(sound->arm, &cancelled) && cancelled) {
                    CancelPlayableSelections(engine, *row);
                    row->selectionDeltaCount = 0;
                }
                return true;
            }
            if (sound->onsetSelection == nullptr || sound->onsetSelection->Empty()) return true;
            bool cancelled = false;
            if (engine.timelineArms.RequestCancel(sound->arm, &cancelled) && cancelled &&
                !sound->onsetSelection->Cancel()) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return true;
        });
    }
    // Stop must not keep WindowStart pinned by Live Schedule members. Abort the
    // actual captured group arms (CancelRequested) so Advance can slide the
    // consumed page; do not Drop/Reclaim them before mixer consumes cancel.
    DropLiveScheduleGroupMemberArms(engine, engine.mixer.BlocksRendered(), true,
                                  row, false, sliceReason);
    {
        forEachOwnedRender(
            [&](VnVoiceHandle render, const EnginePlayableServiceRow* renderService,
                PlayableInstanceHandle provenLeaf) {
                if (renderService == nullptr ||
                    !engine.voices.IsAlive(render)) {
                    return;
                }
                if (renderService == row && !row->queueMode && aborted &&
                    !OrdinaryOwnsRetiringRender(engine, *row, render) &&
                    !PreparedLoopOwnsRender(*row, render)) {
                    return;
                }
                CommandRecord stop{};
                stop.opcode = kOpcodeStop;
                stop.payload.stop.handle = render;
                // The music gate already disarmed unclaimed targets. A claimed
                // Start can still be waiting for this block's voice cascade.
                stop.payload.stop.fadeMs = fadeMs;
                if (music) {
                    if (fadeMs && !engine.voices.MusicAudio().TargetClaimed(render)) stop.payload.stop.fadeMs = 0;
                } else if (const auto* voice = engine.voices.Resolve(render); voice && voice->timelineGated) {
                    stop.payload.stop.fadeMs = 0;
                }
                if (!engine.ledger.IsTerminating(render)) stopOwnedRender(stop, provenLeaf);
            });
    }
    return acceptCancellation();
}

bool ResumePendingPlayableCancellation(Engine& engine, EnginePlayableServiceRow& row) noexcept {
    if (row.pendingCancellationIntent == 0) return true;
    const auto* attempt = FindImmediateEntryAttempt(engine, row.PendingImmediateCohortRoot());
    if (attempt != nullptr && engine.RegisteredPendingVariableCohortRepreparePending(*attempt)) return false;
    const auto* producer = attempt == nullptr ? nullptr : FindFrontierAttempt(engine,
        {attempt->producerSlot, attempt->producerGeneration});
    if (attempt != nullptr && attempt->producerAbortPending &&
        attempt->producerAbortPendingVariableStop && !attempt->producerAbortMembersMarked &&
        (attempt->privateVcProducerCount != 0 || (producer != nullptr && producer->row == &row))) {
        // Resume cancellation after the complete producer cohort has returned its loans and exposure.
        return false;
    }
    if (PrivateImmediateEntryStopPending(row)) {
        (void)ServicePrivateImmediateEntryVoiceStops(engine, row);
        return false;
    }
    if (!CompleteDeferredPlayableCancellation(engine, row, engine.mixer.BlocksRendered())) return false;
    const auto savedIntent = row.pendingCancellationIntent;
    row.pendingCancellationIntent = 0;
    const auto result = BeginPlayableCancellation(engine, row.rootInstance, row.pendingCancellationFadeMs,
        static_cast<PlayableCancellationIntent>(savedIntent - 1u),
        false, nullptr, false, nullptr, false, false, row.pendingControlCause);
    if (result != PlayableControlStatus::Ok) row.pendingCancellationIntent = savedIntent;
    return row.pendingCancellationIntent == 0;
}

PlayableControlStatus StopPlayable(
    Engine& engine, PlayableInstanceHandle instance,
    std::uint32_t fadeMs, const MonitorControlCause& cause) noexcept {
    return BeginPlayableCancellation(
        engine, instance, fadeMs, PlayableCancellationIntent::Stop,
        false, nullptr, false, nullptr, false, false, cause);
}

PlayableControlStatus ServiceRegisteredStopCapture(
    Engine& engine, PlayableInstanceHandle instance, std::uint32_t fadeMs,
    const MonitorControlCause& cause) noexcept {
    return BeginPlayableCancellation(engine, instance, fadeMs, PlayableCancellationIntent::Stop,
        false, nullptr, false, nullptr, true, false, cause);
}

static bool ServiceUsesQueueOrVariableControlCurrentAuthority(
    const EnginePlayableServiceRow& row) noexcept {
    return row.queueWorldUsesCurrentAuthority ||
           row.variableControlWorldUsesCurrentAuthority;
}

static bool ServiceUsesDirectCurrentWorldPublication(
    const Engine& engine, const EnginePlayableServiceRow& row) noexcept {
    if (row.containerLoopAuthorityKind ==
        PlayableExecutionAuthorityKind::CurrentWorld) {
        return true;
    }
    if (!row.InvocationValid()) {
        return false;
    }
    const EnginePlayableStartRow& invocation = row.Invocation();
    if (invocation.packLease.leaseToken != 0) {
        return false;
    }
    const WorldGeneration current = engine.variables.CurrentWorldGeneration();
    return current != 0 && invocation.worldGeneration == current;
}

static bool ServiceOccupiesCurrentWorld(
    const Engine& engine, const EnginePlayableServiceRow& row,
    bool includeDirectPublication) noexcept {
    if (row.phase == EnginePlayableStartPhase::Free) {
        return false;
    }
    const bool usesAuthority =
        ServiceUsesQueueOrVariableControlCurrentAuthority(row) ||
        (includeDirectPublication &&
         ServiceUsesDirectCurrentWorldPublication(engine, row));
    if (!usesAuthority) {
        return false;
    }
    if ((row.partitionRetiring ||
         row.phase == EnginePlayableStartPhase::Cancelling) &&
        !engine.playableInstances.Classify(row.rootInstance).live) {
        return false;
    }
    return true;
}

bool HasCurrentWorldPlayableConsumers(const Engine& engine) noexcept {
    return std::any_of(
        engine.playableServices.begin(), engine.playableServices.end(),
        [&engine](const EnginePlayableServiceRow& row) {
            return ServiceOccupiesCurrentWorld(engine, row, false);
        });
}

bool HasCurrentWorldPublicationConsumers(const Engine& engine) noexcept {
    return std::any_of(
        engine.playableServices.begin(), engine.playableServices.end(),
        [&engine](const EnginePlayableServiceRow& row) {
            return ServiceOccupiesCurrentWorld(engine, row, true);
        });
}

bool HasEffectChainPublicationConsumers(const Engine& engine) noexcept {
    for (const auto& row : engine.playableServices) {
        if (row.phase == EnginePlayableStartPhase::Free) continue;
        if ((row.partitionRetiring || row.phase == EnginePlayableStartPhase::Cancelling) &&
            !engine.playableInstances.Classify(row.rootInstance).live) continue;
        return true;
    }
    bool live = false;
    const auto inspect = [&](VnVoiceHandle render) {
        live |= engine.voices.IsAlive(render);
    };
    engine.ledger.ForEachLive(
        [&](VnVoiceHandle render, std::uint32_t, std::uint32_t, bool) { inspect(render); });
    engine.ledger.ForEachPlayableOwnedLive(
        [&](VnVoiceHandle render, const VoiceLedger::PlayableParentRef&) { inspect(render); });
    return live;
}

void ReclaimRetiredSelectionMemory(Engine& engine) noexcept {
    if (engine.selectionMemory.RowCount() == 0) return;
    const bool packAuthority =
        engine.packComposition.Authority() == PackAuthorityMode::Pack;
    const WorldGeneration currentGeneration = packAuthority
        ? engine.packComposition.CompositeGeneration()
        : engine.variables.CurrentWorldGeneration();
    engine.selectionMemory.RetireUnusedWorldsBefore(
        currentGeneration,
        [](const void* context, WorldGeneration generation) noexcept {
            const auto& current = *static_cast<const Engine*>(context);
            const bool pack =
                current.packComposition.Authority() == PackAuthorityMode::Pack;
            for (const auto& row : current.playableServices) {
                if (row.phase != EnginePlayableStartPhase::Free && row.InvocationValid() &&
                    (row.Invocation().packLease.leaseToken != 0) == pack &&
                    row.Invocation().worldGeneration == generation) return true;
            }
            for (std::uint32_t slot = 0; slot < current.actionDeferredRecords.Capacity(); ++slot) {
                ActionDeferredRecordToken token{};
                ActionDeferredRecord record{};
                ActionDeferredRecordState state{};
                if (!current.actionDeferredRecords.CapturePublicationAt(
                        slot, &token, &record, &state)) continue;
                if (pack) {
                    if ((record.owner.kind == ActionFiringOwnerKind::Pack &&
                         record.owner.pack.compositeGeneration == generation) ||
                        (record.targetPackLease.leaseToken != 0 &&
                         record.targetPackLease.compositeGeneration == generation)) return true;
                } else if (record.owner.kind == ActionFiringOwnerKind::DirectWorld &&
                           record.owner.worldGeneration == generation) {
                    return true;
                }
            }
            return false;
        }, &engine);
}

void AdvanceCurrentWorldReplacementDrain(Engine& engine) noexcept {
    for (EnginePlayableServiceRow& row : engine.playableServices) {
        if (row.phase == EnginePlayableStartPhase::Free ||
            !ServiceUsesQueueOrVariableControlCurrentAuthority(row)) {
            continue;
        }
        (void)BeginPlayableCancellation(
            engine, row.rootInstance, 0,
            PlayableCancellationIntent::ContentRevision);
    }
}

bool CancelActionDeferredForWorldReplacement(
    Engine& engine, std::uint64_t predecessorGeneration) noexcept {
    return CancelActionDeferred(
        engine, ActionDeferredCancelMatch::DirectWorld,
        predecessorGeneration, ActionTerminalReason::WorldReplaced);
}

RuntimeTransportResetStatus BeginRuntimeTransportReset(
    Engine& engine, std::uint64_t resetFrame) noexcept {
    std::lock_guard lock(detail::TimelineControlMutex());
    VariableOperationScope variableOperation(&engine);
    harken::monitor::IdentityMutationScope identityMutation;
    if (engine.runtimeTransportResetActive) {
        if (engine.runtimeTransportResetFrame != resetFrame) {
            return RuntimeTransportResetStatus::InvalidRequest;
        }
    } else {
        if (engine.currentWorldReplacementAdmissionClosed ||
            engine.variables.DrainingWorld()) {
            return RuntimeTransportResetStatus::Backpressure;
        }
        if (engine.runtimeRecreateRequired ||
            engine.transportEpochOwner.Exhausted() ||
            !engine.variables.CanMintTransportResetBankVersions() ||
            !engine.timelineDeferred.CanResetForTransport() ||
            !engine.actionCooldowns.CanClearAll()) {
engine.RequireRecreation(RuntimeFaultForTransportReset(engine));
            return RuntimeTransportResetStatus::RuntimeRecreateRequired;
        }
        engine.runtimeTransportResetActive = true;
        engine.runtimeTransportResetFrame = resetFrame;
        engine.variables.SetEngineAdmissionClosed(true);
        const std::uint64_t audioSequence =
            engine.mixer.BlocksRendered();
        engine.timelinePrograms.BeginTransportReset(audioSequence);
        engine.timelineService->InvalidatePublication();
        for (std::unique_ptr<EngineTimelineProgramSet>& set :
             engine.timelineProgramSets) {
            if (set != nullptr) {
                set->supersededAtAudioSequence = audioSequence;
            }
        }
        if (!CancelActionDeferred(engine, ActionDeferredCancelMatch::All, 0,
                                  ActionTerminalReason::TransportReset)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return RuntimeTransportResetStatus::RuntimeRecreateRequired;
        }
    }

    for (EnginePlayableServiceRow& row : engine.playableServices) {
        if (row.phase == EnginePlayableStartPhase::Free) continue;
        const bool terminalRetirement = row.terminalObserved &&
            (row.controlLifecycle == PlayableControlLifecycle::AudibleRetiring ||
             row.controlLifecycle == PlayableControlLifecycle::FailingAudibleRetiring);
        if ((row.partitionRetiring || row.phase == EnginePlayableStartPhase::Cancelling || terminalRetirement) &&
            !engine.playableInstances.Classify(row.rootInstance).live) {
            // Native retirement can precede the final Source/storage release.
            // Let the original service finish; a dead root cannot accept another reset.
            engine.SetPlayableServiceNeedsWork(row, true);
            continue;
        }
        const PlayableControlStatus status = BeginPlayableCancellation(
            engine, row.rootInstance, 0,
            PlayableCancellationIntent::TransportReset);
        if (status == PlayableControlStatus::InvalidHandle ||
            status == PlayableControlStatus::StaleHandle) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return RuntimeTransportResetStatus::RuntimeRecreateRequired;
        }
    }
    if (std::any_of(
            engine.playableServices.begin(), engine.playableServices.end(),
            [](const EnginePlayableServiceRow& row) {
                return row.phase != EnginePlayableStartPhase::Free;
            })) {
        return RuntimeTransportResetStatus::Backpressure;
    }
    if (std::any_of(
            engine.timelineProgramSets.begin(),
            engine.timelineProgramSets.end(),
            [](const std::unique_ptr<EngineTimelineProgramSet>& set) {
                return set != nullptr;
            })) {
        return RuntimeTransportResetStatus::Backpressure;
    }
    if (engine.actionDeferredRecords.LiveCount() != 0) {
        return RuntimeTransportResetStatus::Backpressure;
    }
    if (!engine.timelineDeferred.ResetForTransport()) {
engine.RequireRecreation(RuntimeFaultForTransportReset(engine));
        return RuntimeTransportResetStatus::RuntimeRecreateRequired;
    }
    if (!engine.variables.ResetTransport(resetFrame)) {
        if (engine.transportEpochOwner.Exhausted() ||
            !engine.variables.CanMintTransportResetBankVersions()) {
engine.RequireRecreation(VN_RUNTIME_FAULT_GENERATION_EXHAUSTED);
            return RuntimeTransportResetStatus::RuntimeRecreateRequired;
        }
        return RuntimeTransportResetStatus::Backpressure;
    }
    if (!engine.timelinePlanner.ResetForTransport()) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return RuntimeTransportResetStatus::RuntimeRecreateRequired;
    }
    engine.timelinePrograms.ResetForTransport();
    for (std::unique_ptr<EngineTimelineProgramSet>& set :
         engine.timelineProgramSets) {
        set.reset();
    }
    if (!engine.actionCooldowns.ClearAll()) {
engine.RequireRecreation(VN_RUNTIME_FAULT_GENERATION_EXHAUSTED);
        return RuntimeTransportResetStatus::RuntimeRecreateRequired;
    }
    engine.queueCheckpoints.ClearAll();
    engine.runtimeTransportResetActive = false;
    engine.variables.SetEngineAdmissionClosed(false);
    return RuntimeTransportResetStatus::Complete;
}

PlayableControlStatus QueryPlayable(
    const Engine& engine, PlayableInstanceHandle instance,
    PlayableControlState* out) noexcept {
    if (out == nullptr) {
        return PlayableControlStatus::InvalidHandle;
    }
    if (!engine.playableInstances.Classify(instance).live) {
        return PlayableControlStatus::StaleHandle;
    }
    const EnginePlayableServiceRow* row = nullptr;
    for (const EnginePlayableServiceRow& candidate : engine.playableServices) {
        if (candidate.phase != EnginePlayableStartPhase::Free &&
            (candidate.rootInstance == instance ||
             candidate.Invocation().variableControlOuterRootInstance == instance)) {
            row = &candidate;
            break;
        }
    }
    if (row != nullptr) {
        PlayableControlState state{};
        state.kind = row->root.kind;
        state.lifecycle = row->controlLifecycle;
        state.reason = row->controlReason;
        if (row->pendingCancellationIntent != 0 || row->pendingRegisteredStopCapture) {
            state.lifecycle = PlayableControlLifecycle::Cancelling;
            if (row->pendingCancellationIntent == 1 || row->pendingRegisteredStopCapture)
                state.reason = PlayableControlReason::StopRequested;
        }
        state.stableId = row->root.stableId;
        state.worldGeneration = row->Invocation().worldGeneration;
        state.acceptedLogicTicket = row->ticket;
        state.lastAppliedBlockSequence = row->lastAppliedBlockSequence;
        state.childLiveCount = row->childLiveCount;
        state.childAudibleRetiringCount = row->childAudibleRetiringCount;
        state.pendingFutureCount = row->pendingFutureCount;
        *out = state;
        return PlayableControlStatus::Ok;
    }
    return PlayableControlStatus::InvalidHandle;
}

PlayableStartResult StartCurrentPlayable(
    const PlayableStartRequest& request) noexcept {
    detail::TimelineControlScope control;
    Engine* engine = detail::EngineForCurrentOperation();
    if (engine == nullptr) {
        PlayableStartResult result{};
        result.status = PlayableStartStatus::NotInitialized;
        return result;
    }
    if (request.emitter != 0 && !engine->emitters.IsPublicLive(request.emitter)) {
        PlayableStartResult result{};
        result.status = PlayableStartStatus::InvalidInput;
        return result;
    }
    auto normalized = request;
    if (normalized.emitter == 0) normalized.emitter = engine->emitters.DefaultState();
    return StartPlayable(*engine, normalized);
}

PlayableStartResult StartCurrentPlayableByIdentity(
    PlayableKindV1 kind, VnObjectId stableId,
    std::uint64_t emitter, const MonitorRequestContext& playbackRequest,
    std::uint64_t soundStartFrame) noexcept {
    PlayableStartResult result{};
    detail::TimelineControlScope control;
    Engine* engine = detail::EngineForCurrentOperation();
    if (engine == nullptr) {
        result.status = PlayableStartStatus::NotInitialized;
        return result;
    }
    if (engine->currentWorldReplacementAdmissionClosed ||
        engine->runtimeTransportResetActive) {
        result.status = PlayableStartStatus::Backpressure;
        return result;
    }
    if (stableId == VnObjectId{} ||
        static_cast<std::uint32_t>(kind) >
            static_cast<std::uint32_t>(PlayableKindV1::Segment)) {
        return result;
    }
    const PlayableWorldViewV1 world =
        engine->variables.CurrentPlayableWorld();
    if (world.generation == 0) {
        result.status = PlayableStartStatus::UnknownPlayable;
        return result;
    }
    playableproperties::ContentPropertyKindV1 contentKind =
        playableproperties::ContentPropertyKindV1::Sound;
    switch (kind) {
        case PlayableKindV1::Sound:
            contentKind = playableproperties::ContentPropertyKindV1::Sound;
            break;
        case PlayableKindV1::Container:
            contentKind =
                playableproperties::ContentPropertyKindV1::Container;
            break;
        case PlayableKindV1::Track:
            contentKind = playableproperties::ContentPropertyKindV1::Track;
            break;
        case PlayableKindV1::Segment:
            contentKind = playableproperties::ContentPropertyKindV1::Segment;
            break;
    }
    const PlayablePropertyProgramViewV1* root = nullptr;
    for (std::uint32_t i = 0; i < world.propertyCount; ++i) {
        const PlayablePropertyProgramViewV1& candidate =
            world.properties[i];
        if (candidate.contentPropertyKind == contentKind &&
            candidate.stableId == stableId) {
            root = &candidate;
            break;
        }
    }
    if (root == nullptr) {
        result.status = PlayableStartStatus::UnknownPlayable;
        return result;
    }
    if (kind == PlayableKindV1::Container) {
        const ContainerProgramViewV3* container = nullptr;
        for (std::uint32_t i = 0; i < world.containerCount; ++i) {
            const ContainerProgramViewV3& candidate = world.containers[i];
            if (candidate.containerStableId == stableId &&
                candidate.programSemanticFingerprint ==
                    root->programSemanticFingerprint) {
                container = &candidate;
                break;
            }
        }
        if (container == nullptr) {
            result.status = PlayableStartStatus::UnknownPlayable;
            return result;
        }
        if (container->mode != ContainerModeV1::Random &&
            container->mode != ContainerModeV1::Sequence &&
            container->mode != ContainerModeV1::RandomQueue &&
            container->mode != ContainerModeV1::SequenceQueue &&
            container->mode != ContainerModeV1::VariableControl) {
            result.status = PlayableStartStatus::CapabilityUnavailable;
            return result;
        }
    }
    PlayableStartRequest request{};
    request.playbackRequest = playbackRequest;
    request.root.kind = kind;
    request.root.stableId = root->stableId;
    request.root.expectedProgramSemanticFingerprint =
        root->programSemanticFingerprint;
    request.root.contentRevision = root->contentRevision;
    request.root.routeStableId = root->routeStableId;
    request.root.compatibilityFingerprint =
        root->compatibilityFingerprint;
    request.emitter = emitter;
    request.soundStartFrame = soundStartFrame;
    return StartCurrentPlayable(request);
}

PlayableResetStatus ResetCurrentPlayableByIdentity(
    PlayableKindV1 kind, VnObjectId stableId,
    std::uint64_t emitter, const MonitorControlCause& cause) noexcept {
    detail::TimelineControlScope control;
    Engine* engine = detail::EngineForCurrentOperation();
    if (engine == nullptr) return PlayableResetStatus::NotInitialized;
    if (engine->currentWorldReplacementAdmissionClosed ||
        engine->runtimeTransportResetActive) {
        return PlayableResetStatus::Backpressure;
    }
    if (kind != PlayableKindV1::Container || stableId == VnObjectId{}) {
        return PlayableResetStatus::InvalidInput;
    }
    if (emitter != 0 && !engine->emitters.IsPublicLive(emitter))
        return PlayableResetStatus::InvalidInput;
    if (emitter == 0) emitter = engine->emitters.DefaultState();
    const PlayableWorldViewV1 world = engine->variables.CurrentPlayableWorld();
    if (world.generation == 0) return PlayableResetStatus::UnknownPlayable;
    const PlayablePropertyProgramViewV1* root = nullptr;
    for (std::uint32_t i = 0; i < world.propertyCount; ++i) {
        const PlayablePropertyProgramViewV1& candidate = world.properties[i];
        if (candidate.contentPropertyKind ==
                playableproperties::ContentPropertyKindV1::Container &&
            candidate.stableId == stableId) {
            root = &candidate;
            break;
        }
    }
    if (root == nullptr) return PlayableResetStatus::UnknownPlayable;
    const ContainerProgramViewV3* container = nullptr;
    for (std::uint32_t i = 0; i < world.containerCount; ++i) {
        const ContainerProgramViewV3& candidate = world.containers[i];
        if (candidate.containerStableId == stableId &&
            candidate.programSemanticFingerprint ==
                root->programSemanticFingerprint) {
            container = &candidate;
            break;
        }
    }
    if (container == nullptr) return PlayableResetStatus::UnknownPlayable;
    if (container->mode == ContainerModeV1::VariableControl) {
        return PlayableResetStatus::Ok;
    }

    const auto mapMemory = [&](SelectionMemoryStatusV1 status) {
        if (status == SelectionMemoryStatusV1::Ok)
            return PlayableResetStatus::Ok;
        if (status == SelectionMemoryStatusV1::Capacity)
            return PlayableResetStatus::Backpressure;
        if (status == SelectionMemoryStatusV1::RuntimeRecreateRequired) {
            engine->RequireRecreation(VN_RUNTIME_FAULT_GENERATION_EXHAUSTED);
            return PlayableResetStatus::RuntimeRecreateRequired;
        }
        return PlayableResetStatus::InvalidInput;
    };
    bool queueGenerationExhausted = false;
    const auto mapQueue = [&](QueueResetStatusV1 status) {
        if (status == QueueResetStatusV1::Ok) return PlayableResetStatus::Ok;
        if (status == QueueResetStatusV1::Backpressure)
            return PlayableResetStatus::Backpressure;
        if (status == QueueResetStatusV1::RuntimeRecreateRequired) {
            engine->RequireRecreation(queueGenerationExhausted
                ? VN_RUNTIME_FAULT_GENERATION_EXHAUSTED : VN_RUNTIME_FAULT_INTERNAL_STATE);
            return PlayableResetStatus::RuntimeRecreateRequired;
        }
        return PlayableResetStatus::InvalidInput;
    };
    const auto issueSequence = [&](LogicCommitSequence* out) {
        if (engine->logicCommits.TryIssue(out) !=
            LogicCommitCoordinator::IssueStatus::Issued) {
            engine->RequireRecreation(engine->logicCommits.Exhausted() ? VN_RUNTIME_FAULT_GENERATION_EXHAUSTED : VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        return true;
    };

    if (container->mode == ContainerModeV1::Random ||
        container->mode == ContainerModeV1::Sequence) {
        SelectionMemoryKeyV1 key{};
        if (!MakeSelectionMemoryResetKey(world.generation, *container,
                                         container->memoryScope, emitter,
                                         &key)) {
            return container->memoryScope == MemoryScopeV1::Emitter ||
                           container->memoryScope == MemoryScopeV1::Global
                       ? PlayableResetStatus::InvalidInput
                       : PlayableResetStatus::CapabilityUnavailable;
        }
        LogicCommitSequence sequence = 0;
        if (!issueSequence(&sequence))
            return PlayableResetStatus::RuntimeRecreateRequired;
        return mapMemory(
            ApplySelectionMemoryReset(*engine, key, sequence, 0, 0, nullptr));
    }
    if (container->mode == ContainerModeV1::RandomQueue ||
        container->mode == ContainerModeV1::SequenceQueue) {
        if (emitter == 0) return PlayableResetStatus::InvalidInput;
        const QueueResetTargetV1 target =
            MakeQueueResetTarget(world.generation, *container, emitter);
        LogicCommitSequence sequence = 0;
        if (!issueSequence(&sequence))
            return PlayableResetStatus::RuntimeRecreateRequired;
        return mapQueue(ApplyQueueReset(*engine, target, sequence, nullptr, cause, UINT32_MAX, &queueGenerationExhausted));
    }
    return PlayableResetStatus::CapabilityUnavailable;
}

PlayableControlStatus StopCurrentPlayable(
    PlayableInstanceHandle instance, std::uint32_t fadeMs,
    const MonitorControlCause& cause) noexcept {
    detail::TimelineControlScope control;
    Engine* engine = detail::EngineForCurrentOperation();
    return engine == nullptr
               ? PlayableControlStatus::NotInitialized
               : StopPlayable(*engine, instance, PlayableStopFadeMs(fadeMs), cause);
}

PlayableControlStatus QueryCurrentPlayable(
    PlayableInstanceHandle instance, PlayableControlState* out) noexcept {
    std::lock_guard lock(detail::TimelineControlMutex());
    Engine* engine = detail::EngineForCurrentOperation();
    return engine == nullptr
               ? PlayableControlStatus::NotInitialized
               : QueryPlayable(*engine, instance, out);
}

bool ObserveCurrentPlaybackPaths(
    void (*visitor)(const PlaybackPathObservation&, void*), void* context) noexcept {
    std::lock_guard lock(detail::TimelineControlMutex());
    const Engine* engine = detail::EngineForCurrentOperation();
    if (engine == nullptr || visitor == nullptr) return false;
    for (const auto& path : engine->playbackPaths) {
        if (path.pathRowCount == 0) continue;
        const auto state = engine->voices.RenderedState(path.voiceInstance);
        if (state != kVoiceSnapshotActive && state != kVoiceSnapshotDraining) continue;
        const auto owner = engine->ledger.OwnerForRender(path.voiceInstance);
        if (owner.live && owner.visibility == VoiceLedger::PublicVisibility::PlayableOwnedInternal) {
            const auto observation = path.Capture();
            visitor(observation, context);
        }
    }
    return true;
}

bool BuildBusEffectParameterCommandV1(Engine& engine, std::uint32_t busIndex,
    std::uint32_t slot, std::uint32_t paramIndex, std::span<const float> parameters,
    std::uint32_t type, CommandRecord* out) noexcept {
    if (paramIndex >= parameters.size()) return false;
    return MakeEffectParamCommand(engine, EffectParamTargetStore::Scope::Bus,
        busIndex, slot, paramIndex, parameters[paramIndex], type, out,
        parameters.data(), static_cast<std::uint32_t>(parameters.size()));
}

VnResult SetPreviewVoiceEffect(std::uint64_t render, VnObjectId effectId,
    std::uint32_t effectType, const float* parameters, std::uint32_t parameterCount,
    std::uint32_t bypass) noexcept {
    detail::TimelineControlScope control;
    Engine* engine = detail::EngineForCurrentOperation();
    if (engine == nullptr || engine->callbackFatalSticky) return VN_NOT_INITIALIZED;
    if (IsNull(effectId) || parameters == nullptr || bypass > 1u
        || parameterCount == 0 || parameterCount > kMaxEffectParamCount
        || parameterCount != EffectParamCount(effectType)) return VN_INVALID_ARG;
    const auto owner = engine->ledger.OwnerForRender(render);
    if (!owner.live || owner.visibility != VoiceLedger::PublicVisibility::PlayableOwnedInternal
        || engine->voices.CheckLive(render) != VN_OK) return VN_STALE_HANDLE;
    const auto renderSlot = static_cast<std::uint32_t>(render);
    std::uint32_t slot = engine->config.fxSlotsPerVoice;
    for (std::uint32_t index = 0; index < engine->config.fxSlotsPerVoice; ++index) {
        if (engine->voiceMirror.Effects(renderSlot).refs[index].type == effectType
            && engine->effectBank.ObjectIdentity(
                engine->voiceMirror.Effects(renderSlot).refs[index]).effectId == effectId) {
            slot = index;
            break;
        }
    }
    if (slot == engine->config.fxSlotsPerVoice) return VN_UNKNOWN_ID;
    const auto& current = engine->voiceMirror.Effects(renderSlot).config[slot];
    std::array<CommandRecord, kMaxEffectParamCount + 1> commands{};
    std::array<bool, kMaxEffectParamCount> bound{};
    std::array<float, kMaxEffectParamCount> effectiveParameters{};
    std::uint32_t commandCount = 0;
    constexpr auto scope = EffectParamTargetStore::Scope::Voice;
    for (std::uint32_t index = 0; index < parameterCount; ++index) {
        const auto valid = ValidateEffectParam(effectType, index, parameters[index],
            engine->config.mixRate.SampleRate());
        if (valid != VN_OK) return valid;
        bound[index] = engine->bindings.HasEffectParamBinding(scope, render, slot, index, effectType);
        effectiveParameters[index] = bound[index] || current.params[index] == parameters[index]
            ? engine->effectParamTargets.LastCommitted(scope, render, slot, index) : parameters[index];
    }
    for (std::uint32_t index = 0; index < parameterCount; ++index) {
        if (current.params[index] == parameters[index]) continue;
        if (engine->effectParamTargets.ForeignClaim(scope, render,
                static_cast<std::uint32_t>(render >> 32), slot, index)) return VN_BACKPRESSURE;
        if (!bound[index] && !MakeEffectParamCommand(*engine, scope, render, slot, index,
                parameters[index], effectType, &commands[commandCount++], effectiveParameters.data(), parameterCount))
            return VN_INVALID_ARG;
    }
    if (commandCount != 0 && (effectType == VN_EFFECT_COMPRESSOR || effectType == VN_EFFECT_THREE_BAND_TONE) &&
        engine->effectParamTargets.ForeignClaimInSlot(scope, render,
            static_cast<std::uint32_t>(render >> 32), slot)) return VN_BACKPRESSURE;
    if (current.bypass != (bypass != 0)) {
        auto& command = commands[commandCount++];
        command.opcode = kOpcodeSetVoiceEffectBypass;
        command.payload.setVoiceEffectBypass.handle = render;
        command.payload.setVoiceEffectBypass.slot = slot;
        command.payload.setVoiceEffectBypass.bypass = bypass;
    }
    if (commandCount != 0 && (!AtomicBatchFitsCapacities(*engine, commandCount)
        || !AdmitCommandBatch(*engine, commandCount)
        || !engine->commands.TryPushBatch(commands.data(), commandCount))) return VN_BACKPRESSURE;
    for (std::uint32_t index = 0; index < parameterCount; ++index) {
        if (current.params[index] == parameters[index]) continue;
        if (bound[index])
            engine->effectParamTargets.NoteDirectBound(scope, render, slot, index, parameters[index]);
        else
            engine->effectParamTargets.NoteDirect(scope, render, slot, index, parameters[index], parameters[index]);
        engine->voiceMirror.SetParameter(render, slot, index, parameters[index]);
    }
    engine->voiceMirror.SetBypass(render, slot, bypass != 0);
    return VN_OK;
}

VnResult SetPreviewBusEffect(std::uint64_t ownerId, VnBusId busId, VnObjectId effectId,
    std::uint32_t effectType, const float* parameters, std::uint32_t parameterCount,
    std::uint32_t bypass) noexcept {
    detail::TimelineControlScope control;
    Engine* engine = detail::EngineForCurrentOperation();
    if (engine == nullptr || engine->callbackFatalSticky) return VN_NOT_INITIALIZED;
    if (ownerId == 0 || IsNull(effectId) || parameters == nullptr || bypass > 1u
        || parameterCount == 0 || parameterCount > kMaxEffectParamCount
        || parameterCount != EffectParamCount(effectType)) return VN_INVALID_ARG;
    const auto bus = engine->buses.FindIndex(busId);
    if (bus == kInvalidBusIndex) return VN_UNKNOWN_ID;
    const auto host = engine->buses.RefAt(bus);
    auto* liveState = engine->buses.PreviewEffectOwned(host)
        ? engine->buses.PreviewEffectState(host) : nullptr;
    if (engine->busControl.Cookies()[bus] != 0 ||
        (liveState ? liveState->owner != ownerId : engine->busControl.OwnerIds()[bus] != ownerId))
        return VN_IN_USE;
    std::uint32_t slot = engine->config.fxSlotsPerBus;
    for (std::uint32_t index = 0; index < engine->config.fxSlotsPerBus; ++index) {
        if (engine->busControl.Effects().Get(bus, index).type == effectType
            && engine->busControl.Effects().Get(bus, index).identity.effectId == effectId) {
            slot = index;
            break;
        }
    }
    if (slot == engine->config.fxSlotsPerBus) return VN_UNKNOWN_ID;
    if (engine->busControl.Effects().Get(bus, slot).owner != ownerId) return VN_IN_USE;
    if (liveState && HasPreviewEffectAttachment(*engine, host))
        return VN_IN_USE;
    const auto generation = engine->buses.GenerationAt(bus);
    constexpr auto scope = EffectParamTargetStore::Scope::Bus;
    std::array<CommandRecord, kMaxEffectParamCount + 1> commands{};
    std::array<bool, kMaxEffectParamCount> changed{};
    std::array<bool, kMaxEffectParamCount> bound{};
    std::array<float, kMaxEffectParamCount> effectiveParameters{};
    std::uint32_t commandCount = 0;
    for (std::uint32_t index = 0; index < parameterCount; ++index) {
        const auto valid = ValidateEffectParam(effectType, index, parameters[index],
            engine->config.mixRate.SampleRate());
        if (valid != VN_OK) return valid;
        changed[index] = engine->effectParamTargets.AuthoredBase(scope, bus, slot, index) != parameters[index];
        bound[index] = engine->bindings.HasEffectParamBinding(scope, bus, slot, index, effectType);
        effectiveParameters[index] = bound[index] || !changed[index]
            ? engine->effectParamTargets.LastCommitted(scope, bus, slot, index) : parameters[index];
    }
    for (std::uint32_t index = 0; index < parameterCount; ++index) {
        if (!changed[index]) continue;
        if (engine->effectParamTargets.ForeignClaim(scope, bus, generation, slot, index))
            return VN_BACKPRESSURE;
        if (bound[index]) continue;
        if (liveState) {
            auto& command = commands[commandCount++];
            float prepared = 0;
            if (!PrepareLimiterParam(index, parameters[index], engine->config.mixRate.SampleRate(), &prepared))
                return VN_INVALID_ARG;
            command.opcode = kOpcodeSetBusEffectParam;
            command.flags = kCommandFlagPreviewBusEffect;
            command.payload.previewBusEffectControl = {host.Packed(), ownerId, 0,
                slot, index, parameters[index], prepared,
                std::max(1u, static_cast<std::uint32_t>(
                    (static_cast<std::uint64_t>(engine->config.mixRate.SampleRate()) * 5u + 999u) / 1000u)),
                VN_EFFECT_LIMITER};
        } else if (!MakeEffectParamCommand(*engine, scope, bus, slot, index,
                parameters[index], effectType, &commands[commandCount++], effectiveParameters.data(), parameterCount))
            return VN_INVALID_ARG;
    }
    if (commandCount != 0 && (effectType == VN_EFFECT_COMPRESSOR || effectType == VN_EFFECT_THREE_BAND_TONE) &&
        engine->effectParamTargets.ForeignClaimInSlot(scope, bus, generation, slot)) return VN_BACKPRESSURE;
    if (engine->BusEffectBypass(bus, slot) != bypass) {
        auto& command = commands[commandCount++];
        command.opcode = kOpcodeSetBusEffectBypass;
        if (liveState) {
            command.flags = kCommandFlagPreviewBusEffect;
            command.payload.previewBusEffectControl = {host.Packed(), ownerId, 0,
                slot, bypass, 0, 0, 0, VN_EFFECT_LIMITER};
        } else {
            command.payload.setBusEffectBypass.busIndex = bus;
            command.payload.setBusEffectBypass.slot = slot;
            command.payload.setBusEffectBypass.bypass = bypass;
            command.payload.setBusEffectBypass.busGeneration = generation;
        }
    }
    if (liveState) {
        if (liveState->revision > UINT64_MAX - commandCount) return VN_RUNTIME_RECREATE_REQUIRED;
        for (std::uint32_t i = 0; i < commandCount; ++i)
            commands[i].payload.previewBusEffectControl.revision = liveState->revision + i + 1;
    }
    PreparedBusCommandBatch publication(*engine);
    if (commandCount != 0 && (!AtomicBatchFitsCapacities(*engine, commandCount)
        || !AdmitCommandBatch(*engine, commandCount)
        || !publication.Prepare({commands.data(), commandCount}))) return VN_BACKPRESSURE;
    if (commandCount != 0) publication.Publish();
    for (std::uint32_t index = 0; index < parameterCount; ++index) {
        if (!changed[index]) continue;
        if (bound[index])
            engine->effectParamTargets.NoteDirectBound(scope, bus, slot, index, parameters[index]);
        else
            engine->effectParamTargets.NoteDirect(scope, bus, slot, index, parameters[index], parameters[index]);
    }
    if (liveState) {
        liveState->revision += commandCount;
        liveState->accepted[slot].ceilingDb = parameters[0];
        liveState->accepted[slot].releaseMs = parameters[1];
        liveState->accepted[slot].bypass = bypass != 0;
    }
    engine->busControl.SetBypass(host, slot, bypass != 0);
#if HARKEN_ENGINE_DEV
    const auto& reference = engine->BusEffectRefs(bus)[slot];
    MonitorEffectFacts facts{};
    facts.bypass01 = bypass;
    void* storage = engine->effectBank.StateFor(reference.type, reference.poolIndex);
    const auto effect = BuildEffect(reference.type, storage);
    if (effect.tailFrames) {
        facts.tailFrames = effect.tailFrames(storage);
        facts.tailKnown = true;
    }
    ObserveMonitorEffect(PackedMonitorEffectHandle(bus, slot), reference.generation,
        effectId, VN_ACTION_TERMINAL_NONE, facts);
#endif
    return VN_OK;
}

VnResult RefreshPreviewVoiceBindings(std::uint64_t render) noexcept {
    detail::TimelineControlScope control;
    Engine* engine = detail::EngineForCurrentOperation();
    if (engine == nullptr || engine->callbackFatalSticky) return VN_NOT_INITIALIZED;
    const auto owner = engine->ledger.OwnerForRender(render);
    if (!owner.live || owner.visibility != VoiceLedger::PublicVisibility::PlayableOwnedInternal
        || engine->voices.CheckLive(render) != VN_OK) return VN_STALE_HANDLE;
    CompletionMutationBinding binding{};
    const bool allowPitch = engine->ledger.CaptureCompletionMutationForSlot(owner.ledgerSlot, &binding)
        && !CompletionMutationBindingBlocks(*engine, binding);
    return engine->params.RefreshPreviewBindings(render, engine->bindings, allowPitch)
        ? VN_OK : VN_BACKPRESSURE;
}

VnResult SetPreviewVoiceEffectChain(std::uint64_t render,
    std::span<const PreviewEffectChainEntry> chain) noexcept {
    detail::TimelineControlScope control;
    auto* engine = detail::EngineForCurrentOperation();
    if (engine == nullptr || engine->callbackFatalSticky) return VN_NOT_INITIALIZED;
    const auto owner = engine->ledger.OwnerForRender(render);
    if (!owner.live || owner.visibility != VoiceLedger::PublicVisibility::PlayableOwnedInternal ||
        engine->voices.CheckLive(render) != VN_OK) return VN_STALE_HANDLE;
    const auto observed = engine->voices.RenderedState(render);
    if (observed != kVoiceSnapshotActive && observed != kVoiceSnapshotDraining)
        return VN_STALE_HANDLE;
    if (chain.size() > engine->config.fxSlotsPerVoice) return VN_INVALID_ARG;
    for (std::size_t i = 0; i < chain.size(); ++i) {
        const auto& entry = chain[i];
        if (entry.effectType != VN_EFFECT_LIMITER || entry.effectId == VnObjectId{} ||
            ValidateEffectParam(VN_EFFECT_LIMITER, kLimiterParamCeilingDb, entry.ceilingDb,
                engine->config.mixRate.SampleRate()) != VN_OK ||
            ValidateEffectParam(VN_EFFECT_LIMITER, kLimiterParamReleaseMs, entry.releaseMs,
                engine->config.mixRate.SampleRate()) != VN_OK) return VN_INVALID_ARG;
        for (std::size_t j = 0; j < i; ++j)
            if (chain[j].effectId == entry.effectId) return VN_INVALID_ARG;
    }
    const auto row = static_cast<std::uint32_t>(render);
    if (row >= engine->voiceMirror.Size()) return VN_STALE_HANDLE;
    std::array<PreviewEffectChainEntry, kMaxFxSlotsPerVoice> targets{};
    std::copy(chain.begin(), chain.end(), targets.begin());
    std::array<std::uint8_t, kMaxFxSlotsPerVoice> parameterMask{};
    std::array<std::uint8_t, kMaxFxSlotsPerVoice> boundMask{};
    std::uint32_t structureMask = 0;
    constexpr auto scope = EffectParamTargetStore::Scope::Voice;
    const auto generation = static_cast<std::uint32_t>(render >> 32);
    std::uint32_t bypassMask = 0;
    bool identical = true;
    for (std::uint32_t i = 0; i < engine->config.fxSlotsPerVoice; ++i) {
        const auto& ref = engine->voiceMirror.Effects(row).refs[i];
        const auto& config = engine->voiceMirror.Effects(row).config[i];
        const auto& target = targets[i];
        if (config.params[0] != target.ceilingDb) parameterMask[i] |= 1;
        if (config.params[1] != target.releaseMs) parameterMask[i] |= 2;
        if (config.bypass != target.bypass) bypassMask |= 1u << i;
        const bool same = SamePreviewEffectIdentity(engine->effectBank, ref, target);
        if (!same) {
            structureMask |= 1u << i;
            if (engine->effectParamTargets.ForeignClaimInSlot(scope, render, generation, i))
                return VN_BACKPRESSURE;
            bool blocked = false;
            engine->bindings.ForEachEffectInstallVariableDependency(scope, render, i, target.effectType,
                [&](VnVariableId variable) { blocked |= engine->variables.BlocksVariableConsumer(variable); });
            if (blocked) return VN_BACKPRESSURE;
        } else if (target.effectType != kEffectTypeNone) {
            for (std::uint32_t p = 0; p < 2; ++p) {
                if ((parameterMask[i] & (1u << p)) == 0) continue;
                if (engine->effectParamTargets.ForeignClaim(scope, render, generation, i, p))
                    return VN_BACKPRESSURE;
                if (engine->bindings.HasEffectParamBinding(scope, render, i, p, target.effectType))
                    boundMask[i] |= 1u << p;
            }
        }
        identical = identical && same && (ref.type == kEffectTypeNone || parameterMask[i] == 0) &&
            config.bypass == target.bypass;
    }
    if (identical) return VN_OK;
    struct PreparedSeeds {
        Engine& engine;
        std::array<EffectParamTargetStore::PreparedSeedToken, kMaxFxSlotsPerVoice> tokens{};
        ~PreparedSeeds() {
            for (auto& token : tokens) engine.effectParamTargets.CancelPreparedInstalledEffectSeed(&token);
        }
    } seeds{*engine};
    try {
        for (std::uint32_t i = 0; i < engine->config.fxSlotsPerVoice; ++i) {
            if ((structureMask & (1u << i)) == 0 || targets[i].effectType == kEffectTypeNone) continue;
            const float values[]{targets[i].ceilingDb, targets[i].releaseMs};
            if (!engine->effectParamTargets.PrepareInstalledEffectSeed(scope, render, generation,
                    i, targets[i].effectType, values, 2, &seeds.tokens[i])) return VN_NO_EFFECT;
        }
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return VN_DEVICE_ERROR; }
    if (!AtomicBatchFitsCapacities(*engine, 1)) return VN_INVALID_CONFIG;
    if (!AdmitSingleCommand(*engine)) return VN_BACKPRESSURE;
    CommandQueue::BatchReservation reservation{};
    if (!engine->commands.ReserveBatch(1, &reservation)) return VN_BACKPRESSURE;
    engine->effectBank.DrainRetire();
    engine->voices.DrainEffectChainUpdates();
    engine->voices.DrainVoiceSendSets();
    engine->buses.DrainPreviewEffectChains();
    engine->buses.DrainActivities();
    EffectChainUpdate* update = nullptr;
    auto dspMask = parameterMask;
    for (std::uint32_t i = 0; i < engine->config.fxSlotsPerVoice; ++i)
        dspMask[i] &= ~boundMask[i];
    const auto prepared = engine->voices.PrepareEffectChainUpdate(render, targets,
        engine->voiceMirror.Effects(row).refs, dspMask, bypassMask, engine->CurrentProjectId(), &update);
    if (prepared != VN_OK) {
        engine->commands.CancelReservedBatch(&reservation);
        return prepared;
    }
    const auto refs = update->targetRefs;
    const auto revision = update->targetRevision;
    CommandRecord command{};
    command.opcode = kOpcodeApplyPreviewEffectChain;
    command.payload.applyPreviewEffectChain = {render, revision};
    engine->voices.QueueEffectChainUpdate(*update);
    if (!engine->commands.CommitReservedBatch(&reservation, &command)) {
        engine->commands.CancelReservedBatch(&reservation);
        engine->voices.CancelEffectChainUpdate(*update);
        return VN_BACKPRESSURE;
    }
    update->acceptedHandle = render;
    update->acceptedRevision = revision;
    for (std::uint32_t i = 0; i < engine->config.fxSlotsPerVoice; ++i) {
        if ((structureMask & (1u << i)) != 0) {
            if (targets[i].effectType == kEffectTypeNone)
                engine->effectParamTargets.ClearSlot(scope, render, generation, i);
            else engine->effectParamTargets.CommitPreparedInstalledEffectSeed(&seeds.tokens[i]);
        } else if (targets[i].effectType != kEffectTypeNone) {
            const float values[]{targets[i].ceilingDb, targets[i].releaseMs};
            for (std::uint32_t p = 0; p < 2; ++p) {
                if ((parameterMask[i] & (1u << p)) == 0) continue;
                if ((boundMask[i] & (1u << p)) != 0)
                    engine->effectParamTargets.NoteDirectBound(scope, render, i, p, values[p]);
                else engine->effectParamTargets.NoteDirect(scope, render, i, p, values[p], values[p]);
            }
        }
    }
    VoiceControlMirror::Chain installed;
    installed.refs = refs;
    for (std::uint32_t i = 0; i < kMaxFxSlotsPerVoice; ++i) {
        auto& config = installed.config[i];
        config.bypass = targets[i].bypass;
        if (targets[i].effectType != kEffectTypeNone) {
            config.params[0] = targets[i].ceilingDb;
            config.params[1] = targets[i].releaseMs;
            engine->effectBank.PublishInstalled(refs[i]);
        }
    }
    engine->voiceMirror.ReplaceChain(render, installed);
    return VN_OK;
}

bool ContainsOrdinaryRender(harken::Engine& engine, const harken::EnginePlayableServiceRow& subtree,
    VnVoiceHandle render) noexcept {
    for (std::uint32_t cursor = 0; auto* row = engine.NextOccupiedPlayableService(&cursor);) {
        if (!IsPlayableServiceDescendant(engine, *row, subtree)) continue;
        if (row->renderHandle == render || PreparedLoopOwnsRender(*row, render) ||
            QueueChainOwnsRender(*row, render)) return true;
        for (std::uint32_t i = 0; i < row->scheduleLeafCount; ++i) {
            const auto slot = row->variableControlInstance.Valid() && i >= row->variableControlDiscreteMemberCount
                ? row->variableControlContinuousMemberOffset + i - row->variableControlDiscreteMemberCount : i;
            const auto* member = engine.FindPlayableMember(*row, slot);
            if (member && member->render == render) return true;
        }
    }
    return false;
}

bool CollectOrdinaryStarts(Engine& engine, const EnginePlayableServiceRow& target,
    std::vector<TimelineArmToken>& starts) {
    for (const auto& installed : engine.timelineVoiceInstallIdentities) {
        if (!installed.renderHandle || !ContainsOrdinaryRender(engine, target, installed.renderHandle)) continue;
        if (!installed.startArm.Valid()) return false;
        if (std::none_of(starts.begin(), starts.end(), [&](auto arm) noexcept {
                return Engine::SameOriginalSingleArm(arm, installed.startArm);
            })) starts.push_back(installed.startArm);
    }
    return true;
}

bool CollectOrdinarySuffixStarts(Engine& engine, const EngineOrdinaryChildHandoff& handoff,
    std::size_t first, std::vector<TimelineArmToken>& starts) {
    for (auto i = first; i < handoff.published.size(); ++i) {
        const auto* target = engine.ResolvePlayableService(handoff.published[i]);
        if (!target || !CollectOrdinaryStarts(engine, *target, starts)) return false;
    }
    return true;
}

TimelineArmOperationDisposition WithdrawOrdinarySelection(Engine& engine,
    const EngineOrdinaryChildHandoff& handoff, std::size_t first) noexcept {
    const auto* target = engine.ResolvePlayableService(handoff.published[first]);
    if (!target || engine.mixer.BlocksRendered() > target->startFrame / engine.config.blockFrames)
        return TimelineArmOperationDisposition::Claimed;
    std::vector<TimelineArmToken> starts;
    try {
        if (CollectOrdinarySuffixStarts(engine, handoff, first, starts)) {
            auto& scratch = engine.timelineGroupCaptureScratch;
            return engine.timelinePool.WithdrawOrdinaryStarts(
                engine.timelineArms, starts, {scratch.data(), scratch.size()});
        }
    } catch (const std::bad_alloc&) {
        detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::EngineStorage);
    }
    return TimelineArmOperationDisposition::Deferred;
}

VnResult SetPreviewVoiceProperty(std::uint64_t render,
    playableproperties::PlayablePropertyIdV1 property, float value,
    VnObjectId sendBusId) noexcept {
    detail::TimelineControlScope control;
    Engine* engine = detail::EngineForCurrentOperation();
    if (engine == nullptr || engine->callbackFatalSticky) return VN_NOT_INITIALIZED;
    if (!std::isfinite(value)) return VN_INVALID_ARG;
    const auto owner = engine->ledger.OwnerForRender(render);
    if (!owner.live || owner.visibility != VoiceLedger::PublicVisibility::PlayableOwnedInternal
        || engine->voices.CheckLive(render) != VN_OK) return VN_STALE_HANDLE;
    using Property = playableproperties::PlayablePropertyIdV1;
    std::uint32_t target = kBuiltinTargetCount;
    float direct = value;
    switch (property) {
    case Property::Volume:
        target = kTargetVoiceVolume;
        direct -= engine->params.AuthoredBase(render, target);
        if (!VoiceVolumeTargetConvertible(*engine, render,
                engine->params.ReduceWithSlot(render, target, kSlotApiDirect, direct)))
            return VN_INVALID_ARG;
        break;
    case Property::Pitch: {
        if (value < -7200.0f || value > 7200.0f) return VN_INVALID_ARG;
        target = kTargetVoicePitch;
        direct -= engine->params.AuthoredBase(render, target);
        CompletionMutationBinding binding{};
        if (!engine->ledger.CaptureCompletionMutationForSlot(owner.ledgerSlot, &binding)
            || CompletionMutationBindingBlocks(*engine, binding)) return VN_BACKPRESSURE;
        break;
    }
    case Property::SpatialPanning:
        if (value < -1.0f || value > 1.0f) return VN_INVALID_ARG;
        target = kTargetVoicePan;
        break;
    case Property::SpatialSpread:
        if (!IsValidAuthoredSpreadPercent(value)) return VN_INVALID_ARG;
        target = kTargetVoiceWidth;
        direct = AuthoredSpreadPercentToRuntimeWidth(value);
        break;
    case Property::SpatializationMix:
        if (value < 0.0f || value > 1.0f) return VN_INVALID_ARG;
        break;
    case Property::OutputBusVolume:
        if (!VoiceOutputTargetConvertible(*engine, render, value))
            return VN_INVALID_ARG;
        if (engine->params.ForeignClaim(render, kTargetVoiceVolume))
            return VN_BACKPRESSURE;
        break;
    case Property::SpatialAttenuationDistanceScaling:
        if (value < 0.01f || value > 100.0f) return VN_INVALID_ARG;
        engine->spatial.SetVoiceDistanceScale(render, value);
        return VN_OK;
    case Property::Sends: {
        if (!TryVolumeGainFromDb(value)) return VN_INVALID_ARG;
        auto& path = engine->playbackPaths[static_cast<std::uint32_t>(render)];
        for (std::uint32_t slot = 0; slot < path.sendCount; ++slot) {
            if (path.sends[slot].targetBusId != sendBusId) continue;
            const auto& pinned = engine->timelineVoiceInstallIdentities[static_cast<std::uint32_t>(render)].voiceSends;
            const auto* send = pinned.Find(slot);
            if (send == nullptr) return VN_INVALID_ARG;
            if (!AdmitSingleCommand(*engine)) return VN_BACKPRESSURE;
            const auto status = ApplyVoiceSendLive(*engine, render, slot, send->targetBusIndex, value);
            if (status != VN_OK) return status;
            path.sends[slot].levelDb = value;
            return VN_OK;
        }
        return VN_UNKNOWN_ID;
    }
    default:
        return VN_INVALID_ARG;
    }
    if (target < kBuiltinTargetCount && engine->params.ForeignClaim(render, target))
        return VN_BACKPRESSURE;
    if (!AdmitSingleCommand(*engine)) return VN_BACKPRESSURE;
    constexpr std::uint32_t rampMs = 10;
    const float resolved = target < kBuiltinTargetCount
        ? engine->params.SetApiDirect(render, target, direct,
            property == Property::Volume ? rampMs : 0) : value;
    CommandRecord command{};
    switch (property) {
    case Property::Volume:
    case Property::OutputBusVolume:
        command.opcode = kOpcodeSetVoiceVolume;
        command.payload.setVoiceVolume.handle = render;
        command.payload.setVoiceVolume.volumeDb = resolved;
        command.payload.setVoiceVolume.rampMs = rampMs;
        command.payload.setVoiceVolume.outputOnly = property == Property::OutputBusVolume;
        break;
    case Property::Pitch:
        command.opcode = kOpcodeSetVoicePitch;
        command.payload.setVoicePitch.handle = render;
        command.payload.setVoicePitch.ratio = WireRatioFromCents(resolved);
        break;
    case Property::SpatialPanning: {
        const auto gains = ResolvePanGains(engine->config.mixChannelLayout, resolved);
        command.opcode = kOpcodeSetVoicePan;
        command.payload.setVoicePan.handle = render;
        command.payload.setVoicePan.pan = gains.pan;
        command.payload.setVoicePan.pan2d = engine->params.ReduceWithSlot(
            render, harken::kTargetVoicePan, harken::kSlotAttenuation, 0.0f);
        command.payload.setVoicePan.gain0 = gains.gain0;
        command.payload.setVoicePan.gain1 = gains.gain1;
        command.payload.setVoicePan.channel0 = gains.channel0;
        command.payload.setVoicePan.channel1 = gains.channel1;
        break;
    }
    case Property::SpatialSpread:
        command.opcode = kOpcodeSetVoiceSpatialScalar;
        command.payload.setVoiceSpatialScalar.handle = render;
        command.payload.setVoiceSpatialScalar.kind = kSpatialScalarKindWidth;
        command.payload.setVoiceSpatialScalar.value = resolved;
        break;
    case Property::SpatializationMix:
        command.opcode = kOpcodeSetVoiceSpatialScalar;
        command.payload.setVoiceSpatialScalar.handle = render;
        command.payload.setVoiceSpatialScalar.kind =
            kSpatialScalarKindSpatializationMix;
        command.payload.setVoiceSpatialScalar.value = resolved;
        engine->spatial.SetVoiceSpatializationMix(render, resolved);
        break;
    default:
        return VN_INVALID_ARG;
    }
    (void)engine->commands.TryPush(command);
    if (property == Property::OutputBusVolume)
        engine->voicePlayFacts[static_cast<std::uint32_t>(render)].outputBusVolumeDb = value;
    return VN_OK;
}

void RecordPreviewPlayPlayable(
    bool argsReadable, std::uint32_t structSize, std::uint32_t kind,
    VnObjectId stableId, std::uint64_t emitter, std::uint32_t flags,
    std::uint32_t reserved, std::int32_t result,
    std::uint32_t returnedKind, std::uint64_t handle,
    const std::int64_t* position, VnActionFiringHandle firing) noexcept {
    detail::TimelineControlScope control;
    Engine* engine = detail::EngineForCurrentOperation();
    if (engine == nullptr) return;
    VariableOperationScope variableOperation(engine);
    monitor::ObserveOperation(harken::monitor::kOperationPlayPreview, result,
        harken::monitor::kEntityPlayable, stableId, handle, emitter, kind);
    engine->statefulCallSeen = true;
    engine->traceOriginWorldProbeOnly = false;
    if (engine->trace != nullptr && harken::tracing::Active(engine->trace.get())) {
        harken::tracing::RecordPreviewPlayPlayable(engine->trace.get(),
            argsReadable, structSize, kind, stableId, emitter, flags,
            reserved, result, returnedKind, handle, position, firing);
    }
}

void RecordPreviewResetPlayable(
    bool argsReadable, std::uint32_t structSize, std::uint32_t kind,
    VnObjectId stableId, std::uint64_t emitter, std::uint32_t flags,
    std::uint32_t reserved, std::int32_t result) noexcept {
    detail::TimelineControlScope control;
    Engine* engine = detail::EngineForCurrentOperation();
    if (engine == nullptr) return;
    VariableOperationScope variableOperation(engine);
    engine->statefulCallSeen = true;
    engine->traceOriginWorldProbeOnly = false;
    if (engine->trace != nullptr && harken::tracing::Active(engine->trace.get())) {
        harken::tracing::RecordPreviewResetPlayable(engine->trace.get(),
            argsReadable, structSize, kind, stableId, emitter, flags,
            reserved, result);
    }
}

void RecordPreviewStopPlayable(std::uint64_t handle,
                               std::uint32_t fadeMs,
                               std::int32_t result) noexcept {
    detail::TimelineControlScope control;
    Engine* engine = detail::EngineForCurrentOperation();
    if (engine == nullptr) return;
    VariableOperationScope variableOperation(engine);
    monitor::ObserveOperation(harken::monitor::kOperationStopPreview, result,
        harken::monitor::kEntityPlayable, {}, handle, fadeMs);
    engine->statefulCallSeen = true;
    engine->traceOriginWorldProbeOnly = false;
    if (engine->trace != nullptr && harken::tracing::Active(engine->trace.get())) {
        harken::tracing::RecordPreviewStopPlayable(engine->trace.get(), handle, fadeMs, result);
    }
}

void RecordPreviewQueryPlayable(
    std::uint64_t handle, bool stateReadable, std::uint32_t structSize,
    std::int32_t result, const PlayableControlState* state) noexcept {
    std::lock_guard lock(detail::TimelineControlMutex());
    Engine* engine = detail::EngineForCurrentOperation();
    if (engine != nullptr && engine->trace != nullptr &&
        harken::tracing::Active(engine->trace.get())) {
        harken::tracing::RecordPreviewQueryPlayable(engine->trace.get(),
            handle, stateReadable, structSize, result, state);
    }
}

TimelineRuntimeInstallResult InstallTimelineProgram(
    const TimelineProgramInstallView& install) noexcept {
    std::lock_guard lock(detail::TimelineControlMutex());
    TimelineRuntimeInstallResult result{};
    Engine* engine = detail::g_engine;
    if (engine == nullptr) {
        result.status = TimelineRuntimeInstallStatus::NotInitialized;
        return result;
    }
    if (engine->runtimeRecreateRequired) {
        result.status = TimelineRuntimeInstallStatus::RuntimeRecreateRequired;
        return result;
    }
    if (install.program == nullptr || install.occurrences == nullptr ||
        install.occurrenceCount == 0 ||
        install.program->payloads == nullptr ||
        install.program->payloadCount == 0) {
        result.status = TimelineRuntimeInstallStatus::InvalidProgram;
        return result;
    }
    std::size_t audibleOccurrenceCount = 0;
    for (std::size_t i = 0; i < install.occurrenceCount; ++i) {
        const TimelineOccurrenceInstallView& source = install.occurrences[i];
        if (source.kind == TimelineOccurrenceInstallKind::LogicalOnly) {
            continue;
        }
        if (source.kind != TimelineOccurrenceInstallKind::Audible ||
            source.schedule == nullptr || source.schedule->events == nullptr ||
            source.schedule->eventCount == 0 || source.voice.soundId == VnObjectId{} ||
            source.voice.outputBusId == VnObjectId{}) {
            result.status = TimelineRuntimeInstallStatus::InvalidProgram;
            return result;
        }
        ++audibleOccurrenceCount;
    }
    if (audibleOccurrenceCount == 0) {
        result.status = TimelineRuntimeInstallStatus::InvalidProgram;
        return result;
    }
    // A reset clears Current() but does not restart the generation counter.
    // Check capacity before publication and let the issued id select the slot.
    if (engine->runtimeTransportResetActive ||
        engine->timelinePrograms.RetainedCount() >= engine->timelineProgramSets.size()) {
        result.status = TimelineRuntimeInstallStatus::ProgramCapacity;
        return result;
    }
    try {
        auto set = std::make_unique<EngineTimelineProgramSet>();
        set->programs.programs.emplace_back();
        OwningTimelineProgram& program = set->programs.programs.back();
        program.payloads.assign(install.program->payloads,
                                install.program->payloads +
                                    install.program->payloadCount);
        set->occurrences.reserve(audibleOccurrenceCount);
        for (std::size_t i = 0; i < install.occurrenceCount; ++i) {
            const TimelineOccurrenceInstallView& source = install.occurrences[i];
            if (source.kind == TimelineOccurrenceInstallKind::LogicalOnly) {
                continue;
            }
            set->occurrences.emplace_back();
            EngineTimelineOccurrence& occurrence = set->occurrences.back();
            occurrence.events.assign(source.schedule->events,
                                     source.schedule->events +
                                         source.schedule->eventCount);
            occurrence.schedule = *source.schedule;
            occurrence.schedule.events = occurrence.events.data();
            const auto captureStatus = CaptureTimelineVoiceInstall(source.voice, &occurrence.voice);
            if (captureStatus != PlayableStartStatus::Accepted) {
                result.status = captureStatus == PlayableStartStatus::InvalidInput
                    ? TimelineRuntimeInstallStatus::InvalidProgram
                    : TimelineRuntimeInstallStatus::ProgramCapacity;
                return result;
            }
        }
        if (set->occurrences.empty()) {
            result.status = TimelineRuntimeInstallStatus::InvalidProgram;
            return result;
        }
        if (!engine->ledger.PrepareBacking(static_cast<std::uint32_t>(std::min<std::size_t>(
                audibleOccurrenceCount, engine->ledger.Capacity())), &set->ledgerBacking) ||
            !engine->ledger.PrepareMonitorSelectionBacking(static_cast<std::uint32_t>(std::min<std::size_t>(
                audibleOccurrenceCount, engine->ledger.MonitorSelectionCapacity())), &set->monitorBacking)) {
            result.status = TimelineRuntimeInstallStatus::ProgramCapacity;
            return result;
        }
        const auto rollbackIdentities = [&]() {
            for (EngineTimelineOccurrence& occurrence : set->occurrences) {
                RetireTimelineOccurrence(*engine, occurrence);
            }
        };
        for (EngineTimelineOccurrence& occurrence : set->occurrences) {
            occurrence.ownerInstance =
                engine->playableInstances.Acquire(PlayableKind::Segment, 0);
            if (occurrence.ownerInstance == 0) {
                rollbackIdentities();
                result.status = TimelineRuntimeInstallStatus::ProgramCapacity;
                return result;
            }
            const PlayableInstanceView owner =
                engine->playableInstances.Classify(occurrence.ownerInstance);
            OccurrenceKey key{};
            key.arrangingInstance = occurrence.ownerInstance;
            key.clipId = occurrence.voice.Facts().target.clipId;
            key.loopIteration = occurrence.voice.Facts().target.loopIteration;
            key.occurrenceOrdinal = occurrence.voice.Facts().target.occurrenceOrdinal;
            if (!engine->timelineOccurrences.Acquire(
                    key, &occurrence.occurrenceToken)) {
                rollbackIdentities();
                result.status = TimelineRuntimeInstallStatus::ProgramCapacity;
                return result;
            }
            const std::uint64_t occurrenceEpoch =
                engine->timelineOccurrences.ScheduleEpochOf(
                    occurrence.occurrenceToken);
            (void)engine->timelineOccurrences.Advance(
                occurrence.occurrenceToken, OccurrenceStage::Active);
            occurrence.schedule.ownerInstance = occurrence.ownerInstance;
            occurrence.schedule.ownerInstanceScheduleEpoch = owner.scheduleEpoch;
            occurrence.schedule.occurrence = {
                true, occurrence.occurrenceToken, occurrenceEpoch,
                owner.scheduleEpoch};
        }
        const std::uint64_t audioSequence = engine->mixer.BlocksRendered();
        const ProgramGeneration previous = engine->timelinePrograms.Current();
        const ProgramGeneration generation = engine->timelinePrograms.Publish(
            reinterpret_cast<std::uint64_t>(set.get()), audioSequence);
        if (generation == 0) {
            rollbackIdentities();
            result.status = engine->timelinePrograms.GenerationExhausted()
                                ? TimelineRuntimeInstallStatus::
                                      RuntimeRecreateRequired
                                : TimelineRuntimeInstallStatus::ProgramCapacity;
            if (engine->timelinePrograms.GenerationExhausted())
                engine->RequireRecreation(VN_RUNTIME_FAULT_GENERATION_EXHAUSTED);
            return result;
        }
        // Publishing a generation changes the blockers without moving the
        // transport window. Keep pending requests for the next service pass.
        engine->timelineService->InvalidatePublication();
        if (previous != 0) {
            for (const std::unique_ptr<EngineTimelineProgramSet>& retained :
                 engine->timelineProgramSets) {
                if (retained != nullptr && retained->generation == previous) {
                    retained->supersededAtAudioSequence = audioSequence;
                    break;
                }
            }
        }
        set->generation = generation;
        program.Seal(generation);
        for (EngineTimelineOccurrence& occurrence : set->occurrences) {
            occurrence.schedule.runtimeProgram = {generation, &program.view};
        }
        const std::size_t setSlot = generation & 1u;
        engine->timelineProgramSets[setSlot] = std::move(set);
        result.status = TimelineRuntimeInstallStatus::Installed;
        result.generation = generation;
        result.occurrenceCount = static_cast<std::uint32_t>(
            engine->timelineProgramSets[setSlot]->occurrences.size());
        return result;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        result.status = TimelineRuntimeInstallStatus::ProgramCapacity;
        return result;
    }
}

} // namespace harken
