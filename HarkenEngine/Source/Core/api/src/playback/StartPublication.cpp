#include "StartPublication.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../EngineNativeBackingEnvelope.h"
#include "../HarkenApiInternal.h"
#include "../MonitorRequestObservation.h"
#include "../PlayableRuntime.h"
#include "../PrivateVcPageCohortFaultForTest.h"
#include "../TopologySlotPlan.h"
#include "../action/ActionAdmissionPlan.h"
#include "../action/EntryOwnership.h"
#include "../container/ContainerSelection.h"
#include "../container/FrontierPath.h"
#include "../container/PendingSelectionProof.h"
#include "../container/PendingVariableControl.h"
#include "../container/QueueResources.h"
#include "../container/QueueResourcesVisit.h"
#include "../container/TraversalPlan.h"
#include "../container/VariableControlPlayback.h"
#include "../playback/ChildHandoff.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializedSchedule.h"
#include "FrontierOwnership.h"
#include "InitialAttempts.h"
#include "InitialFrontier.h"
#include "PlaybackCancellation.h"
#include "PlaybackPreparation.h"
#include "PlaybackRetirement.h"
#include "ServicePreparation.h"
#include "SharedStart.h"
#include "StreamPreparation.h"
#include "VoiceInstallPlan.h"
#include "VoicePublication.h"

#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/media/PackLogicImage.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <memory>
#include <new>
#include <tuple>
#include <utility>
#include <vector>

namespace harken_api {

bool RegisterScheduleSourcePublicationWork(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, bool anchor) noexcept {
    if (!row.scheduleSourceSyncOwner.Valid() && !anchor) return true;
    if (auto* owner = engine.ResolvePlayableService(row.scheduleSourceSyncOwner))
        engine.SetPlayableServiceNeedsWork(*owner, true);
    if (engine.scheduleSourceServicePhase == harken::EngineScheduleSourceServicePhase::Idle) return true;
    const auto reference = PlayableServiceReference(row);
    if (std::any_of(engine.scheduleSourcePublicationWork.begin(), engine.scheduleSourcePublicationWork.end(),
            [&](const auto& existing) { return harken::Engine::SameSelectionServiceReference(existing, reference); }))
        return true;
    try { engine.scheduleSourcePublicationWork.push_back(reference); return true; }
    catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
}

bool PreparePlayableServiceRow(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::PlayableInstanceHandle owner, std::uint64_t epoch,
    harken::EnginePlayableStartRow* invocationOwner,
    harken::EngineActionPlayScratch::PreparedVariableControlOwnerContext* originalContext,
    harken::EngineActionPlayStorage* preparingStorage,
    const harken::EnginePlayableServiceRow* preparingParent,
    bool requireFeatureArrays) noexcept {
    if (originalContext != nullptr && !originalContext->CanPrepareOriginalService()) return false;
    if (row.phase != harken::EnginePlayableStartPhase::Free || row.actionPrepared ||
        row.partition.Valid() || row.quarantined ||
        owner == 0 || epoch == 0) return false;
    for (const auto& existing : engine.playableServices) {
        if (existing.partition.Valid() && existing.ownerInstance == owner &&
            existing.ownerEpoch == epoch) return false;
    }
    const bool rootService = invocationOwner == nullptr;
    if (rootService) {
        const auto free = std::find_if(engine.playableStarts.begin(), engine.playableStarts.end(),
            [](const auto& invocation) { return invocation.serviceCount == 0 && !invocation.quarantined; });
        if (free == engine.playableStarts.end()) return false;
        invocationOwner = &*free;
    } else if (invocationOwner->serviceCount == 0 || invocationOwner->quarantined ||
               invocationOwner->slot >= engine.playableStarts.size() ||
               &engine.playableStarts[invocationOwner->slot] != invocationOwner) {
        return false;
    }
    if (requireFeatureArrays &&
        (!engine.PrepareOriginalSingleCurrentStorage() || !engine.PreparePlayablePublicationStorage() ||
         !engine.PrepareTimelineStartStorage() || !engine.PrepareVariableControlRetargetStorage())) return false;
    if (requireFeatureArrays && !row.HasFeatureArrays() &&
        (engine.playableServices.PreparedUseActive() || !row.PrepareFeatureArrays())) return false;
    if (preparingParent != nullptr && preparingParent->scheduleSourceSyncOwner.Valid() &&
        engine.scheduleSourceServicePhase != harken::EngineScheduleSourceServicePhase::Idle) {
        try { engine.scheduleSourcePublicationWork.reserve(engine.scheduleSourcePublicationWork.size() + 1u); }
        catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
    }
    if (!engine.PrepareOriginalPlayableServiceStorage(
        row, owner, epoch, *invocationOwner, rootService, originalContext, preparingStorage, preparingParent)) return false;
    if (preparingParent != nullptr) row.scheduleSourceSyncOwner = preparingParent->scheduleSourceSyncOwner;
    return RegisterScheduleSourcePublicationWork(engine, row);
}

harken::PlayableRootMetadata PreparedServiceMetadata(harken::PlayableRootMetadata metadata,
    const harken::EnginePlayableServiceRow* parent) noexcept {
    // Descendant scheduling and read-cut ordinals do not identify a public Action step.
    if (parent != nullptr) {
        metadata.actionFiring = parent->Invocation().actionFiring;
        metadata.actionExecutionOrdinal = parent->Invocation().actionExecutionOrdinal;
    }
    return metadata;
}

harken::EnginePlayableServiceReference PlayableServiceReference(
    const harken::EnginePlayableServiceRow& row) noexcept {
    return {row.identity, row.ownerInstance, row.ownerEpoch, row.invocationGeneration};
}

harken::EnginePlayableServiceRow* PrepareNestedPlayableService(
    harken::Engine& engine, harken::EnginePlayableServiceRow& parent,
    harken::PlayableInstanceHandle owner, std::uint64_t epoch,
    const harken::ContainerProgramViewV3& program) noexcept {
    if (!parent.InvocationValid()) return nullptr;
    auto* free = engine.PrepareFreePlayableService();
    if (free == nullptr ||
        !PreparePlayableServiceRow(engine, *free, owner, epoch, &parent.Invocation(),
            nullptr, nullptr, &parent)) return nullptr;
    auto& service = *free;
    service.parentService = PlayableServiceReference(parent);
    service.rootInstance = owner;
    service.root.kind = harken::PlayableKindV1::Container;
    service.root.stableId = program.containerStableId;
    service.root.expectedProgramSemanticFingerprint = program.programSemanticFingerprint;
    service.variableControlAcceptedEpoch = epoch;
    service.startFrame = parent.startFrame;
    service.variableControlEmitter = parent.variableControlEmitter;
    service.variableControlWorldUsesCurrentAuthority = parent.variableControlWorldUsesCurrentAuthority;
    service.VariableControlWorld() = parent.VariableControlWorld();
    service.variableControlContinuousMemberOffset = engine.config.maxKnownScheduleLeaves;
    service.variableControlDiscreteTransitionOffset =
        service.variableControlContinuousMemberOffset + engine.config.maxVariableControlLiveRows;
    service.scheduleStorageBase = static_cast<std::uint32_t>(
        engine.playableStorage.MemberBase(service.partition.slot));
    return &service;
}

harken::EnginePlayableServiceRow* PrepareFrontierPathService(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& parent, harken::PlayableInstanceHandle owner,
    std::uint64_t epoch, const harken::ContainerProgramViewV3& program) noexcept {
    if (scratch.frontierServiceCount >= scratch.storage.frontierServices.size()) return nullptr;
    auto* service = PrepareNestedPlayableService(engine, parent, owner, epoch, program);
    if (service == nullptr) return nullptr;
    auto& context = scratch.storage.frontierServices[scratch.frontierServiceCount++];
    context = {&engine, PlayableServiceReference(*service)};
    if (!RegisterFrontierPreparedOwner(scratch, &context, ValidateFrontierServiceOwner,
            CommitFrontierServiceOwner, CancelFrontierServiceOwner)) return nullptr;
    service->root = parent.root;
    service->containerLoopAuthorityKind = parent.containerLoopAuthorityKind;
    service->ContainerLoopWorld() = parent.ContainerLoopWorld();
    service->ordinaryLifecycleOwned = true;
    service->selectionCount = parent.selectionCount;
    service->selectionPath = parent.selectionPath;
    service->selectedChildOrdinals = parent.selectedChildOrdinals;
    service->containerInstances = parent.containerInstances;
    service->containerInstanceCount = parent.containerInstanceCount;
    service->activeLeafInstance = parent.activeLeafInstance;
    service->ticket = parent.ticket;
    return service;
}

harken::EnginePlayableServiceRow* PrepareFrontierOrdinaryService(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& parent, harken::PlayableInstanceHandle owner,
    std::uint64_t epoch, const harken::ContainerProgramViewV3& program) noexcept {
    if (program.mode != harken::ContainerModeV1::Random && program.mode != harken::ContainerModeV1::Sequence)
        return nullptr;
    return PrepareFrontierPathService(engine, scratch, parent, owner, epoch, program);
}

bool PrepareQueueInstanceOwner(harken::Engine& engine, harken::EngineQueueInstanceOwnerContext& context,
    harken::EnginePlayableServiceRow& service, const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& initial, const harken::EffectiveQueueState& resetInitial,
    const harken::RandomQueueSeedContext& seed, bool hasSuccessor,
    harken::EngineActionPlayScratch* checkpointOwner,
    QueueActionInitialization action) noexcept {
    if (service.queueInstance.Valid() || !engine.PreparePlayableMemberDirectory(service)) return false;
    QueueEmitterIdentity emitter{};
    if (ResolveQueueEmitterIdentity(program.mode, program.memoryScope, program.resumePosition != 0,
            service.Invocation().invocationEmitter, &emitter) != QueueRootPlanStatus::Ok) return false;
    context.engine = &engine;
    context.service = PlayableServiceReference(service);
    context.committed = false;
    harken::QueueInstanceCreateRequest create{};
    create.projectId = service.Invocation().projectId;
    create.world = service.Invocation().worldGeneration;
    create.rootInstance = service.ownerInstance;
    create.containerStableId = program.containerStableId;
    create.programSemanticFingerprint = program.programSemanticFingerprint;
    create.childCount = program.childCount;
    create.cycle = program.queueCycle;
    create.resumePosition = program.resumePosition != 0;
    create.resetEpoch = engine.transportEpochOwner.Current();
    create.emitterSlot = emitter.slot;
    create.emitterGeneration = emitter.generation;
    create.initial = initial;
    create.resetInitial = resetInitial;
    if (!engine.PrepareOriginalQueueAcquire(create, &context.prepared,
            service.actionPrepared ? &engine.originalPlayableServiceLifetimeHolders[service.identity.slot] : nullptr,
            checkpointOwner)) return false;
    if (!PrepareQueueInitializationReset(action, create, context.prepared)) {
        if (!engine.CancelOriginalQueueAcquire(&context.prepared)) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    service.queueInstance = context.prepared.Token();
    service.queueMode = true;
    service.queueWorldUsesCurrentAuthority = service.containerLoopAuthorityKind == harken::PlayableExecutionAuthorityKind::CurrentWorld;
    service.QueueWorld() = service.ContainerLoopWorld();
    service.QueuePayload().queueContainerStableId = program.containerStableId;
    service.QueuePayload().queueProgramSemanticFingerprint = program.programSemanticFingerprint;
    service.queueResumePosition = program.resumePosition != 0;
    service.QueueCheckpointKey() = {create.world, create.containerStableId, create.programSemanticFingerprint,
        create.resetEpoch, create.emitterSlot, create.emitterGeneration};
    service.QueueRandomSeed() = seed;
    service.queueRandomSeedValid = program.mode == harken::ContainerModeV1::RandomQueue;
    service.queueNaturalEnd = !hasSuccessor;
    service.queueSignalOnlyNoOverlap = hasSuccessor;
    return true;
}

bool PrepareFrontierQueueOwner(harken::Engine& engine, harken::EngineFrontierQueueOwnerContext& context,
    harken::EnginePlayableServiceRow& service, const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& initial, const harken::EffectiveQueueState& resetInitial,
    const harken::EffectiveQueueState& next,
    const harken::RandomQueueSeedContext& seed, bool hasSuccessor,
    harken::EngineActionPlayScratch* checkpointOwner = nullptr,
    QueueActionInitialization action = {}) noexcept {
    context.program = &program;
    context.initial = initial;
    context.next = next;
    context.hasSuccessor = hasSuccessor;
    return PrepareQueueInstanceOwner(engine, context, service, program, initial, resetInitial,
        seed, hasSuccessor, checkpointOwner, action);
}

void SetPendingImmediateEntryWork(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, bool pending) noexcept {
    const auto identity = engine.CapturePlayableServiceWorkIdentity(row.identity.slot);
    const bool recorded = engine.playableServiceWork.SetMembership(identity,
        harken::RuntimeActivitySet::Ready, pending,
        [&](harken::Engine::PlayableServiceWorkIdentity current) noexcept {
            return current == engine.CapturePlayableServiceWorkIdentity(current.slot);
        });
    assert(recorded);
    if (!recorded) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
}

// Ready covers both initial admission and the later discharge of its Queue clock.
void SetQueueTimingPending(harken::Engine& engine, harken::EnginePlayableServiceRow& row, bool pending) noexcept {
    row.queueTimingPending = pending;
    if (pending) SetPendingImmediateEntryWork(engine, row, true);
}

bool PrepareFrontierQueueMode(harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& service, const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& initial, const harken::EffectiveQueueState& resetInitial,
    const harken::EffectiveQueueState& next,
    const harken::RandomQueueSeedContext& seed, bool hasSuccessor,
    QueueActionInitialization action) noexcept {
    if (scratch.pendingVariableReplacementService.Valid() && !scratch.queueRolesBorrowed) return false;
    auto* record = scratch.storage.frontierQueues.Acquire(scratch.frontierQueueCount,
        scratch.storage.queueRoleCapacity, !scratch.queueRolesBorrowed,
        [&]() noexcept { return engine.AllowNativeBackingAllocation(); });
    if (record == nullptr) return false;
    auto& context = *record;
    ++scratch.frontierQueueCount;
    if (!PrepareFrontierQueueOwner(engine, context, service, program, initial,
            resetInitial, next, seed, hasSuccessor, scratch.queueRolesBorrowed ? &scratch : nullptr, action)) return false;
    const auto* initialService = scratch.row;
    if (initialService != nullptr && initialService->pendingImmediateEntry &&
        !scratch.continuationExecution && !scratch.queueFutureExecution &&
        initialService->InvocationValid() && service.InvocationValid() &&
        initialService->invocation == service.invocation &&
        initialService->invocationGeneration == service.invocationGeneration &&
        initialService->PendingImmediateCohortRoot() != 0) {
        SetQueueTimingPending(engine, service, true);
        service.queueInitialCohortEntryFrame =
            initialService->queueInitialCohortEntryFrame;
        engine.SetPlayableServiceCohortRoot(service,
            initialService->PendingImmediateCohortRoot());
    }
    if (!RegisterFrontierPreparedOwner(scratch, &context, ValidateFrontierQueueOwner,
            CommitFrontierQueueOwner, CancelFrontierQueueOwner)) {
        (void)CancelFrontierQueueOwner(&context);
        return false;
    }
    return ReserveInitialSourceAdmission(engine, scratch, service, service.startFrame);
}

harken::EnginePlayableServiceRow* NextPendingImmediateEntryService(
    harken::Engine& engine, std::uint32_t* cursor) noexcept {
    const auto identity = engine.playableServiceWork.Next(harken::RuntimeActivitySet::Ready,
        cursor, [&](std::uint32_t slot) noexcept {
            return engine.CapturePlayableServiceWorkIdentity(slot);
        });
    return identity.Valid() ? &engine.playableServices[identity.slot] : nullptr;
}

void TransferFrontierLeafResource(harken::Engine& engine,
                                  harken::EnginePlayableServiceRow& parent,
                                  harken::EnginePlayableServiceRow& child) noexcept {
    child.capturedVoice = std::move(parent.capturedVoice);
    child.usesCapturedVoice = std::exchange(parent.usesCapturedVoice, false);
    child.leaf = parent.leaf;
    child.startFrame = parent.startFrame;
    child.ticket = parent.ticket;
    child.payload = parent.payload;
    child.runtimeProgram = parent.runtimeProgram;
    child.event = parent.event;
    child.schedule = parent.schedule;
    if (parent.QueuePayload().queueCurrentProgramBank == nullptr) {
        child.runtimeProgram.payloads = &child.payload;
        child.schedule.events = &child.event;
        child.schedule.runtimeProgram = {child.runtimeProgram.generation, &child.runtimeProgram};
    }
    child.arm = std::exchange(parent.arm, {});
    child.renderHandle = std::exchange(parent.renderHandle, 0);
    child.releaseObserver = std::exchange(parent.releaseObserver, {});
    child.monitorSelection = std::exchange(parent.monitorSelection, {});
    child.QueuePayload().queueCurrentProgramBank = std::exchange(parent.QueuePayload().queueCurrentProgramBank, nullptr);
    child.QueuePayload().queueCurrentPrograms = std::exchange(parent.QueuePayload().queueCurrentPrograms, {});
    child.selectionDeltaCount = std::exchange(parent.selectionDeltaCount, 0);
    child.selectionDeltas = parent.selectionDeltas;
    child.selectionCommitted = parent.selectionCommitted;
    child.pendingFutureCount = 1;
    // The real leaf keeps its parent's initial cohort even when its local
    // container is an ordinary Random/Sequence rather than another Queue.
    child.pendingImmediateEntry = parent.pendingImmediateEntry;
    SetPendingImmediateEntryWork(engine, child, child.pendingImmediateEntry || child.queueTimingPending);
    if (child.pendingImmediateEntry) {
        engine.SetPlayableServiceCohortRoot(child, parent.PendingImmediateCohortRoot());
        child.queueInitialCohortEntryFrame = parent.queueInitialCohortEntryFrame;
    }
    child.phase = child.pendingImmediateEntry
        ? harken::EnginePlayableStartPhase::PendingImmediateEntry
        : harken::EnginePlayableStartPhase::AwaitingArmAck;
    parent.frontierChildService = PlayableServiceReference(child);
    parent.schedule.armToken = {};
    parent.activeLeafInstance = 0;
    parent.pendingFutureCount = 1;
}

harken::EnginePlayableServiceRow* ResolvePlainInitialForwardedResource(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& root,
    bool requirePending, bool allowRetiredRetry, std::uint64_t stoppedRootEpoch) noexcept {
    const auto* wrapper = &root;
    for (std::size_t depth = 0; depth < engine.playableServices.size(); ++depth) {
        if (!wrapper->InvocationValid() || wrapper->invocation != root.invocation ||
            wrapper->invocationGeneration != root.invocationGeneration ||
            !engine.playablePartitions.Owns(wrapper->partition, wrapper->identity) ||
            wrapper->variableControlIndependentFrontier || wrapper->variableControlInstance.Valid() ||
            wrapper->scheduleLeafCount > 1 || wrapper->arm.Valid() || wrapper->renderHandle != 0 ||
            wrapper->activeLeafInstance != 0 ||
            (requirePending && (!wrapper->pendingImmediateEntry ||
                wrapper->PendingImmediateCohortRoot() != root.PendingImmediateCohortRoot() ||
                wrapper->queueInitialCohortEntryFrame != root.queueInitialCohortEntryFrame)))
            return nullptr;
        for (std::uint32_t index = 0; index < engine.sourceTerminals.Capacity(); ++index) {
            const auto* source = engine.sourceTerminals.At(index);
            if (source->occupied && engine.ResolveSourceResourceOwner(source->resourceOwner) == wrapper)
                return nullptr;
        }
        auto* child = engine.ResolvePlayableService(wrapper->frontierChildService);
        const auto owner = engine.playableInstances.Classify(wrapper->ownerInstance);
        if (child == nullptr || child == wrapper || !child->InvocationValid() ||
            child->invocation != root.invocation || child->invocationGeneration != root.invocationGeneration ||
            engine.ResolvePlayableService(child->parentService) != wrapper ||
            !owner.live || owner.scheduleEpoch !=
                (wrapper == &root && stoppedRootEpoch != 0 ? stoppedRootEpoch : wrapper->ownerEpoch))
            return nullptr;
        const auto childOwner = engine.playableInstances.Classify(child->ownerInstance);
        if (!childOwner.live || childOwner.scheduleEpoch != child->ownerEpoch ||
            childOwner.parent != wrapper->ownerInstance ||
            !engine.playablePartitions.Owns(child->partition, child->identity) ||
            (requirePending && (!child->pendingImmediateEntry ||
                child->PendingImmediateCohortRoot() != root.PendingImmediateCohortRoot() ||
                child->queueInitialCohortEntryFrame != root.queueInitialCohortEntryFrame))) return nullptr;
        if (child->arm.Valid() && child->renderHandle != 0) {
            const harken::SourceTerminalRecord* found = nullptr;
            for (std::uint32_t index = 0; index < engine.sourceTerminals.Capacity(); ++index) {
                const auto* source = engine.sourceTerminals.At(index);
                if (!source->occupied || source->render != child->renderHandle) continue;
                const auto leaf = engine.playableInstances.Classify(source->leaf);
                if (found != nullptr || engine.ResolveSourceResourceOwner(source->resourceOwner) != child ||
                    source->controller != child->rootInstance || !leaf.live ||
                    leaf.scheduleEpoch != source->acceptedEpoch || leaf.parent != child->ownerInstance ||
                    source->release.slot != child->releaseObserver.slot ||
                    source->release.targetSequence != child->releaseObserver.targetSequence) return nullptr;
                found = source;
            }
            if (found != nullptr) return child;
            // Original Source commands retain their real Voice and installation
            // instead of a SourceTerminal row. Authenticate that existing path
            // before classifying the resource-free wrapper as a physical leaf.
            harken::EngineTimelineVoiceInstallIdentity installed{};
            const auto originalLeaf = engine.playableInstances.Classify(child->activeLeafInstance);
            const auto* source = engine.originalSourceSubmissions.Find(child->arm);
            const auto rootToken = root.Invocation().rootService;
            const auto* invocationRoot = rootToken.Valid() && rootToken.slot < engine.playableServices.size()
                ? &engine.playableServices[rootToken.slot] : nullptr;
            const bool rootCurrent = invocationRoot != nullptr &&
                invocationRoot->invocation == root.invocation &&
                invocationRoot->invocationGeneration == root.invocationGeneration &&
                engine.ResolvePlayableService(rootToken, invocationRoot->ownerInstance,
                    invocationRoot->ownerEpoch) == invocationRoot;
            if (source != nullptr && rootCurrent &&
                engine.originalSourceSubmissions.HasOriginalVoice(child->arm) &&
                engine.originalSourceSubmissions.OriginalVoiceStillCurrent(child->arm) &&
                engine.CaptureTimelineVoiceInstallIdentity(child->renderHandle, &installed) &&
                harken::Engine::SameOriginalSingleArm(installed.startArm, child->arm) &&
                installed.renderHandle == child->renderHandle &&
                installed.rootInstance == invocationRoot->rootInstance &&
                installed.onsetFrame == child->startFrame &&
                installed.releaseObserver.slot == child->releaseObserver.slot &&
                installed.releaseObserver.targetSequence == child->releaseObserver.targetSequence &&
                originalLeaf.live && originalLeaf.kind == harken::PlayableKind::Sound &&
                originalLeaf.parent == child->ownerInstance && originalLeaf.scheduleEpoch != 0 &&
                child->schedule.ownerInstanceScheduleEpoch == originalLeaf.scheduleEpoch &&
                child->schedule.runtimeProgram.program != nullptr &&
                child->schedule.runtimeProgram.program->payloadCount == 1 &&
                child->schedule.runtimeProgram.program->payloads != nullptr &&
                child->schedule.runtimeProgram.program->payloads[0].kind == harken::TimelineEventKind::Start &&
                harken::Engine::SameOriginalSingleArm(child->schedule.armToken, child->arm) &&
                child->schedule.ownerInstance == child->activeLeafInstance &&
                installed.target == child->schedule.runtimeProgram.program->payloads[0].target)
                return child;
            if (!allowRetiredRetry || !child->pendingImmediateRetry ||
                !HasSingleInitialQueueCurrent(*child) ||
                !harken::IsBoundKnownCompletionPredicate(child->QueuePayload().queueCurrentCompletion) ||
                !engine.voices.ReleaseObserved(child->releaseObserver) ||
                engine.voices.Resolve(child->renderHandle) != nullptr) return nullptr;
            const auto slot = child->QueuePayload().queueCurrentScheduleBase;
            const auto base = engine.playableStorage.MemberBase(child->partition.slot);
            if (slot < base || slot - base >= engine.playableStorage.memberStride ||
                slot >= engine.PlayableMemberCount()) return nullptr;
            const auto& physical = engine.ReadPlayableMember(slot).completion;
            const auto* retired = engine.sourceTerminals.At(physical.source.slot);
            const auto leaf = engine.playableInstances.Classify(physical.leafInstance);
            harken::CompletionOwnerRef completionOwner{};
            if (!physical.source.Valid() || physical.source.generation == UINT32_MAX ||
                retired == nullptr || retired->quarantined ||
                retired->generation != physical.source.generation + 1u ||
                retired->leaf != physical.leafInstance || retired->acceptedEpoch != physical.leafEpoch ||
                retired->controller != child->rootInstance ||
                engine.ResolveSourceResourceOwner(retired->resourceOwner) != child ||
                !leaf.live || leaf.scheduleEpoch != physical.leafEpoch || leaf.parent != child->ownerInstance ||
                !engine.timelineOccurrences.CaptureCompletionOwner(child->QueuePayload().queueCurrentOccurrence,
                    &completionOwner) ||
                !harken::SameCompletionOwner(completionOwner, child->QueuePayload().queueCurrentCompletion.owner))
                return nullptr;
            return child;
        }
        wrapper = child;
    }
    return nullptr;
}

bool ForwardPlainInitialQueuePending(
    harken::Engine& engine, harken::EnginePlayableServiceRow& parent,
    harken::EnginePlayableServiceRow& resource) noexcept {
    if (!resource.pendingImmediateEntry) return true;
    if (ResolvePlainInitialForwardedResource(engine, parent, false) != &resource) return false;
    auto* child = engine.ResolvePlayableService(parent.frontierChildService);
    for (std::size_t depth = 0; child != nullptr && depth < engine.playableServices.size(); ++depth) {
        child->pendingImmediateEntry = true;
        SetPendingImmediateEntryWork(engine, *child, true);
        engine.SetPlayableServiceCohortRoot(*child, parent.PendingImmediateCohortRoot());
        child->queueInitialCohortEntryFrame = parent.queueInitialCohortEntryFrame;
        child->ticket = parent.ticket;
        child->phase = harken::EnginePlayableStartPhase::PendingImmediateEntry;
        if (child == &resource) return true;
        child = engine.ResolvePlayableService(child->frontierChildService);
    }
    return false;
}

bool PreparePlayableMemberStorage(
    harken::Engine& engine, harken::EnginePlayableServiceRow& owner,
    std::size_t logicalSlot, harken::PlayableInstanceHandle leaf,
    std::uint64_t epoch, std::size_t* physicalSlot,
    harken::EnginePlayableMemberReference* privateReference,
    bool memberOnly) noexcept {
    if (physicalSlot == nullptr || leaf == 0 || epoch == 0 ||
        logicalSlot >= engine.PlayableMemberCount() ||
        !engine.playablePartitions.Owns(owner.partition, owner.identity) ||
        !engine.PreparePlayableMemberDirectory(owner)) return false;
    const auto base = engine.playableStorage.MemberBase(owner.partition.slot);
    const auto firstOffset = logicalSlot >= base &&
        logicalSlot - base < engine.playableStorage.memberStride ? logicalSlot - base : 0u;
    for (std::uint32_t index = 0; index < engine.playableStorage.memberStride; ++index) {
        const auto offset = static_cast<std::uint32_t>(
            (firstOffset + index) % engine.playableStorage.memberStride);
        if (privateReference != nullptr && !memberOnly && (offset >= engine.playableStorage.currentEventStride ||
                offset >= engine.playableStorage.initialProgramStride)) continue;
        const auto slot = base + offset;
        if (offset >= owner.members.size()) return false;
        if (owner.members[offset].Valid()) {
            if (engine.FindPlayableMember(owner, offset) == nullptr) return false;
            continue;
        }
        if (engine.AcquirePlayableMember(owner, offset) == nullptr) return false;
        engine.SetPlayableMemberCompletion(slot, {leaf, epoch, {}});
        const harken::EnginePlayableMemberReference reference{
            PlayableServiceReference(owner), owner.partition.generation, offset, leaf, epoch};
        if (privateReference != nullptr) *privateReference = reference;
        else if (!engine.SetPlayableMemberReference(logicalSlot, reference)) {
            if (!engine.ReleasePlayableMember(owner, offset)) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        *physicalSlot = slot;
        return true;
    }
    return false;
}

struct PreparedPlayableMemberRecords {
    harken::Engine& engine;
    harken::EnginePlayableServiceRow& owner;
    std::array<std::uint32_t, harken::kMaxKnownScheduleLeaves> offsets{};
    std::array<harken::EnginePlayableMemberToken, harken::kMaxKnownScheduleLeaves> tokens{};
    std::uint32_t count = 0;
    bool retained = false;

    bool Acquire(std::uint32_t offset) noexcept {
        if (offset >= engine.playableStorage.memberStride ||
            !engine.PreparePlayableMemberDirectory(owner)) return false;
        const bool existing = owner.members[offset].Valid();
        if ((!existing && count == offsets.size()) || engine.AcquirePlayableMember(owner, offset) == nullptr)
            return false;
        if (!existing) {
            offsets[count] = offset;
            tokens[count++] = owner.members[offset];
        }
        return true;
    }
    ~PreparedPlayableMemberRecords() {
        if (retained) return;
        for (std::uint32_t index = 0; index < count; ++index) {
            const auto offset = offsets[index];
            const auto token = owner.members[offset];
            if (token.slot != tokens[index].slot || token.generation != tokens[index].generation) continue;
            if (!engine.ReleasePlayableMember(owner, offset)) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
    }
};

void ReplacePlayableMemberReferences(harken::Engine& engine,
    const harken::EnginePlayableMemberReference& old,
    const harken::EnginePlayableMemberReference& next,
    const harken::EnginePlayableServiceRow* aliasOwner) noexcept {
    if (!old.service.Valid()) return;
    const auto replace = [&](harken::EnginePlayableMemberReference& reference) noexcept {
        if (reference.service.token != old.service.token || reference.service.owner != old.service.owner ||
            reference.service.epoch != old.service.epoch ||
            reference.service.invocationGeneration != old.service.invocationGeneration ||
            reference.partitionGeneration != old.partitionGeneration || reference.memberOffset != old.memberOffset ||
            reference.leaf != old.leaf || reference.leafEpoch != old.leafEpoch) return false;
        const auto ordinal = reference.authoredChildOrdinal;
        reference = next;
        reference.authoredChildOrdinal = ordinal;
        return true;
    };
    const auto replaceInstalled = [&](harken::EnginePlayableServiceRow& service) noexcept {
        engine.VisitPlayableMemberReferences(service, [&](std::size_t slot,
                harken::EnginePlayableMemberReference reference) noexcept {
            if (!replace(reference)) return;
            // The incoming queue can advance while the previous controller
            // drains. Keep the start check tied to the same promoted member.
            if (service.variableControlDiscreteRetargetPrepared &&
                service.variableControlDiscreteRetargetEntering &&
                !service.variableControlDiscreteRetargetSourceExited) {
                const auto first = service.scheduleStorageBase + (service.variableControlDiscreteRetargetReplacement
                    ? service.variableControlDiscreteTransitionOffset : 0u);
                if (slot >= first && slot - first < service.VariablePayload().variableControlDiscreteRetargetIncomingLeafCount) {
                    auto& leaf = service.VariableControlRetargetIncoming().leaves[slot - first];
                    if (leaf.handle == old.leaf && leaf.epoch == old.leafEpoch)
                        leaf = {next.leaf, next.leafEpoch};
                }
            }
            const bool stored = engine.SetPlayableMemberReference(slot, reference);
            assert(stored);
            if (!stored) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        });
    };
    if (aliasOwner == nullptr) {
        for (auto& service : engine.playableServices) {
            replaceInstalled(service);
            if (service.HasFeatureArrays())
                for (auto& member : service.VariablePayload().variableControlRetargetMembers) replace(member.reference);
        }
        return;
    }
    for (std::uint32_t depth = 0; aliasOwner != nullptr && depth < engine.playableServices.size(); ++depth) {
        auto* service = engine.ResolvePlayableService(PlayableServiceReference(*aliasOwner));
        if (service != nullptr) {
            replaceInstalled(*service);
            if (service->HasFeatureArrays())
                for (auto& member : service->VariablePayload().variableControlRetargetMembers) replace(member.reference);
        }
        aliasOwner = engine.ResolvePlayableService(aliasOwner->parentService);
    }
}

PlayableStorageBases StorageBasesForRow(
    const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept {
    assert(engine.playablePartitions.Owns(row.partition, row.identity));
    const auto partition = row.partition.slot;
    return {
        engine.playableStorage.MemberBase(partition),
        engine.playableStorage.PairedBase(partition),
        engine.playableStorage.CurrentEventBase(partition),
        engine.playableStorage.InitialProgramBase(partition),
        engine.playableStorage.EndpointBase(partition),
        engine.playableStorage.ContinuousBase(partition)};
}

harken::ProgramView* ResolveInitialMemberProgram(
    harken::Engine& engine, std::size_t logicalMemberSlot) noexcept {
    if (logicalMemberSlot >= engine.PlayableMemberCount()) return nullptr;
    const auto& reference = engine.ReadPlayableMemberReference(logicalMemberSlot);
    auto* record = engine.ResolveMemberProgram(reference);
    return record == nullptr ? nullptr : &record->schedule;
}

std::uint32_t VariableControlMemberOrdinal(const harken::Engine& engine,
    std::size_t logicalSlot, std::size_t resourceSlot) noexcept {
    const auto ordinal = engine.ReadPlayableMemberReference(logicalSlot).authoredChildOrdinal;
    return ordinal != 0 ? ordinal : engine.ReadPlayableMember(resourceSlot).voice.Facts().target.occurrenceOrdinal;
}

bool TimelineArmHasStorageReaders(harken::Engine& engine,
    harken::TimelineArmToken arm) noexcept {
    harken::TimelineArmObservation observation{};
    if (!engine.timelineArms.Observe(arm, &observation)) return false;
    if (observation.state != harken::ArmState::Tombstoned) return true;
    // A producer-assigned retirement sequence is not an audio observation.
    // Native identity, ACK and reader proofs are shared by mapping and storage exit.
    if (engine.timelineArms.HasUnobservedTombstoneExact(
            arm, observation.parentGroup, observation.memberIndex)) return false;
    return engine.mixer.BlocksRendered() <= observation.tombstoneAudioSequence;
}

bool PlayableMemberStorageHasReaders(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row) noexcept {
    if (engine.RetiredMemberProgramsHoldService(row)) return true;
    if (row.frontierEntry.Valid() || row.immediateLane.Valid()) return true;
    if (row.schedule.runtimeProgram.program != nullptr &&
        (engine.timelinePool.HasProgramReference(row.schedule.runtimeProgram) ||
         engine.timelinePlanner.HasProgramReference(row.schedule.runtimeProgram)))
        return true;
    for (const auto& scratch : engine.actionPlayScratch) {
        if (scratch.continuationExecution &&
            scratch.storage.phase != harken::EngineFrontierAttemptPhase::Free &&
            scratch.continuationService.token == row.identity &&
            scratch.continuationService.owner == row.ownerInstance &&
            scratch.continuationService.epoch == row.ownerEpoch &&
            scratch.continuationService.invocationGeneration == row.invocationGeneration &&
            scratch.continuationPartition.slot == row.partition.slot &&
            scratch.continuationPartition.generation == row.partition.generation) return true;
    }
    const auto bases = StorageBasesForRow(engine, row);
    if (engine.sourceTerminals.OccupiedCount() != 0) {
        for (std::uint32_t index = 0; index < engine.sourceTerminals.Capacity(); ++index) {
            const auto& source = *engine.sourceTerminals.At(index);
            if (source.occupied && source.resourceOwner.serviceSlot == row.identity.slot &&
                source.resourceOwner.serviceGeneration == row.identity.generation) return true;
        }
    }
    // Retarget references require a constructed member; relation occupancy
    // independently covers aliases. Fault recovery keeps the full scan.
    if (engine.runtimeRecreateRequired || engine.occupiedMemberRelations != 0 ||
        engine.playableMemberRecords.ConstructedCount() != 0) {
        for (const auto& service : engine.playableServices) {
            if (&service == &row) continue;
            for (auto index = service.memberRelationHead; index != UINT32_MAX;
                 index = engine.memberRelations[index].next) {
                const auto target = engine.memberRelations[index].service;
                if (target == row.identity) return true;
                if (!target.Valid() || target.slot >= engine.playableServices.size()) continue;
                const auto& resource = engine.playableServices[target.slot];
                auto* branch = engine.ResolvePlayableService(target, resource.ownerInstance, resource.ownerEpoch);
                // An alias resolves through the service ancestry. Keep that path
                // alive until its holder detaches the alias, excluding the holder.
                for (std::size_t depth = 0; branch != nullptr && branch != &service &&
                        depth < engine.playableServices.size(); ++depth) {
                    if (branch == &row) return true;
                    branch = engine.ResolvePlayableService(branch->parentService);
                }
            }
            if (service.HasFeatureArrays())
                for (const auto& member : service.VariablePayload().variableControlRetargetMembers)
                    if (member.reference.service.token == row.identity &&
                        member.reference.partitionGeneration == row.partition.generation) return true;
        }
    }
    for (std::uint32_t index = 0; index < row.memberPrograms.size(); ++index) {
        if (!row.memberPrograms[index].Valid()) continue;
        const auto* record = engine.FindMemberProgram(row, index);
        if (record == nullptr || engine.timelinePool.HasProgramReference(record->schedule.runtimeProgram) ||
            engine.timelinePlanner.HasProgramReference(record->schedule.runtimeProgram)) return true;
    }
    if (engine.VariableControlRetargetProgramsHaveReaders(row.identity)) return true;
    const auto memberCount = engine.playableMemberRecords.ConstructedCount() == 0
        ? std::size_t{0} : engine.playableStorage.memberStride;
    for (std::size_t index = 0; index < memberCount; ++index) {
        const auto slot = bases.member + index;
        if (engine.ReadPlayableMember(slot).completion.leafInstance == 0) continue;
        const auto& release = engine.ReadPlayableMember(slot).release;
        if (release.Valid() && !engine.voices.ReleaseObserved(release)) return true;
        if (TimelineArmHasStorageReaders(engine, engine.ReadPlayableMember(slot).arm)) return true;
    }
    return false;
}

bool OrdinaryStartIdentityMatches(
    const harken::EnginePlayableServiceRow& row) noexcept {
    const auto* runtime = row.schedule.runtimeProgram.program;
    const auto* current = ResolveQueueCurrentProgram(row, 0);
    if (!row.ordinaryStartTransaction.Valid() || row.queueMode ||
        row.variableControlInstance.Valid() || row.pendingImmediateEntry ||
        row.lastAppliedBlockSequence != 0 || !row.InvocationValid() ||
        (runtime != &row.runtimeProgram && (current == nullptr || current->runtimeProgram.program != runtime)) ||
        runtime == nullptr || row.schedule.runtimeProgram.programGeneration != runtime->generation ||
        row.schedule.eventCount != 1 || runtime->payloadCount != 1 ||
        runtime->payloads == nullptr || runtime->payloads[0].kind != harken::TimelineEventKind::Start ||
        !harken::Engine::SameOriginalSingleArm(row.schedule.armToken, row.arm))
        return false;
    return true;
}

bool OrdinaryStartIsUnpublished(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row) noexcept {
    if (!OrdinaryStartIdentityMatches(row)) return false;
    harken::TimelineArmObservation observation{};
    if (!engine.timelineArms.Observe(row.arm, &observation) ||
        observation.startedBlockSequence != 0 ||
        observation.state == harken::ArmState::AudioClaimed ||
        observation.state == harken::ArmState::Started ||
        observation.state == harken::ArmState::Tombstoned)
        return false;
    std::uint32_t page = 0;
    if (!engine.timelinePool.PageForFrame(row.startFrame, &page)) return false;
    const auto* header = engine.timelinePool.Page(page);
    if (header == nullptr || header->frozen ||
        header->transportEpoch != row.ordinaryStartTransaction.epoch ||
        header->absoluteQuantumIndex !=
            row.ordinaryStartTransaction.absoluteQuantum ||
        header->pageGeneration != row.ordinaryStartTransaction.pageGeneration ||
        engine.timelinePool.PageStamp(header->absoluteQuantumIndex) ==
            header->absoluteQuantumIndex)
        return false;
    return true;
}

bool CaptureOrdinaryUnpublishedStartProof(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept {
    if (!OrdinaryStartIdentityMatches(row)) return false;
    if (row.ordinaryStartCancelProof) return true;
    if (!OrdinaryStartIsUnpublished(engine, row)) return false;
    row.ordinaryStartProofService = row.identity;
    row.ordinaryStartProofPartition = row.partition;
    row.ordinaryStartProofInvocationGeneration = row.invocationGeneration;
    row.ordinaryStartProofArm = row.arm;
    row.ordinaryStartProofProgram = row.schedule.runtimeProgram;
    row.ordinaryStartCancelProof = true;
    return true;
}

bool ServiceOrdinaryUnpublishedStartExit(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept {
    if (row.ordinaryStartCancelFault) return false;
    if (!row.ordinaryStartTransaction.Valid() || row.ordinaryStartPageRemoved)
        return true;
    const auto program = row.schedule.runtimeProgram;
    if (!engine.timelinePool.HasProgramReference(program) &&
        !engine.timelinePlanner.HasProgramReference(program)) {
        row.ordinaryStartTransaction = {};
        row.ordinaryStartCancelProof = false;
        return true;
    }
    if (!row.ordinaryStartCancelProof ||
        row.ordinaryStartProofService != row.identity ||
        row.ordinaryStartProofPartition.slot != row.partition.slot ||
        row.ordinaryStartProofPartition.generation != row.partition.generation ||
        row.ordinaryStartProofInvocationGeneration != row.invocationGeneration ||
        row.ordinaryStartProofArm.slot != row.arm.slot ||
        row.ordinaryStartProofArm.generation != row.arm.generation ||
        row.ordinaryStartProofArm.renderSlot != row.arm.renderSlot ||
        row.ordinaryStartProofArm.renderGeneration != row.arm.renderGeneration ||
        row.ordinaryStartProofProgram.program != program.program ||
        row.ordinaryStartProofProgram.programGeneration != program.programGeneration ||
        row.lastAppliedBlockSequence != 0)
        return false;
    harken::TimelineArmObservation observation{};
    if (engine.timelineArms.Observe(row.arm, &observation) &&
        (observation.startedBlockSequence != 0 ||
         observation.state == harken::ArmState::AudioClaimed ||
         observation.state == harken::ArmState::Started))
        return false;
    harken::OrdinaryStartTransactionIdentity identity{};
    identity.transactionId = row.schedule.transactionId;
    identity.ownerInstance = row.schedule.ownerInstance;
    identity.ownerScheduleEpoch = row.schedule.ownerInstanceScheduleEpoch;
    identity.program = program;
    identity.arm = row.arm;
    identity.startFrame = row.startFrame;
    identity.serviceSlot = row.identity.slot;
    identity.serviceGeneration = row.identity.generation;
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (row.privateOrdinaryDeferredRollbackGeneration != 0 &&
        engine.holdOrdinaryDeferredPageCancellationForTest)
        return false;
#endif
    const auto result = engine.timelinePool.CancelUnpublishedOrdinaryStartExact(
        row.ordinaryStartTransaction, identity);
    if (result == harken::OrdinaryStartCancelResult::Removed) {
        row.ordinaryStartPageRemoved = true;
#if defined(HARKEN_TEST_CORE_INJECTION)
        const bool forcedPostcheckFailure =
            engine.forceOrdinaryStartPostRemoveVerificationFailureForTest;
        engine.forceOrdinaryStartPostRemoveVerificationFailureForTest = false;
#endif
        if (
#if defined(HARKEN_TEST_CORE_INJECTION)
            forcedPostcheckFailure ||
#endif
            engine.timelinePool.HasProgramReference(program) ||
            engine.timelinePlanner.HasProgramReference(program)) {
            row.ordinaryStartCancelFault = true;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        return true;
    }
    if (result == harken::OrdinaryStartCancelResult::ProtocolViolation) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    if (result == harken::OrdinaryStartCancelResult::Stale &&
        engine.timelinePool.HasProgramReference(program)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    return result == harken::OrdinaryStartCancelResult::Stale &&
           !engine.timelinePool.HasProgramReference(program) &&
           !engine.timelinePlanner.HasProgramReference(program);
}

const harken::TimelineEventPayload* FindInheritedScheduleTargetFade(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    const harken::EngineActionPlayScratch* privateOwner) noexcept {
    const auto* ancestor = &row;
    for (std::size_t depth = 0; depth < engine.playableServices.size(); ++depth) {
        harken::EngineScheduleAggregateChild* child = nullptr;
        harken::EnginePlayableServiceRow* owner = nullptr;
        if (!TryResolveScheduleAggregateChild(engine, *ancestor, &child, &owner, privateOwner) ||
            child == nullptr || owner == nullptr) break;
        if (child->targetFade != nullptr) return &child->targetFade->payload;
        ancestor = owner;
    }
    return nullptr;
}

harken::ProgramView* FreezeQueueProgramWithTargetFade(harken::Engine& engine,
    harken::EngineQueueProgramBank& bank, harken::ProgramView& schedule,
    const harken::TimelineEventPayload* targetFade) noexcept {
    if (targetFade == nullptr) return FreezeQueueProgram(engine, bank, schedule);
    const auto* runtime = schedule.runtimeProgram.program;
    if (schedule.events == nullptr || schedule.eventCount != 1 ||
        runtime == nullptr || runtime->payloads == nullptr || runtime->payloadCount != 1 ||
        runtime->payloads[0].kind != harken::TimelineEventKind::Start ||
        targetFade->kind != harken::TimelineEventKind::Envelope ||
        targetFade->envelopeDirection != harken::TimelineEnvelopeDirection::FadeIn ||
        targetFade->envelopeCurve == nullptr ||
        targetFade->envelopeEndFrame < targetFade->envelopeStartFrame) return nullptr;
    const auto startFrame = harken::AnchoredFrame(schedule.entryAnchorFrame,
        schedule.events[0].frameOffsetFromEntry);
    if (targetFade->envelopeStartFrame > startFrame) return nullptr;
    if (startFrame >= targetFade->envelopeEndFrame) return FreezeQueueProgram(engine, bank, schedule);
    std::array<harken::TimelineEventPayload, 2> payloads{runtime->payloads[0], *targetFade};
    payloads[1].target = payloads[0].target;
    std::array<harken::EventTemplate, 2> events{schedule.events[0], schedule.events[0]};
    events[1].eventIndex = events[0].eventIndex + 1u;
    events[1].payload = 1;
    events[1].subeventPhase = 30;
    auto sourceRuntime = *runtime;
    sourceRuntime.payloads = payloads.data();
    sourceRuntime.payloadCount = payloads.size();
    auto source = schedule;
    source.runtimeProgram.program = &sourceRuntime;
    source.events = events.data();
    source.eventCount = events.size();
    // Freeze copies the curve and both events into the original bank lifetime.
    auto* const frozen = FreezeQueueProgram(engine, bank, source);
    if (frozen != nullptr) schedule = source;
    return frozen;
}

bool FreezeInitialOrdinaryProgram(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::EnginePlayableServiceRow& resource, const TimelineVoiceInstallResult& installed,
    harken::PlayableInstanceHandle leaf, std::uint64_t epoch,
    const harken::TimelineEventPayload* targetFade) noexcept {
    if (row.QueuePayload().queueCurrentProgramBank != nullptr || !row.capturedVoice.Valid() || leaf == 0 || epoch == 0)
        return false;
    if (targetFade != nullptr &&
        (targetFade->kind != harken::TimelineEventKind::Envelope ||
         targetFade->envelopeDirection != harken::TimelineEnvelopeDirection::FadeIn ||
         targetFade->envelopeCurve == nullptr || targetFade->envelopeStartFrame > row.startFrame ||
         targetFade->envelopeEndFrame < targetFade->envelopeStartFrame)) return false;
    const bool fading = targetFade != nullptr && row.startFrame < targetFade->envelopeEndFrame;
    auto* member = engine.AcquirePlayableMember(resource, 0);
    if (member == nullptr) return false;
    auto*& bank = row.QueuePayload().queueCurrentProgramBank;
    bank = ReserveQueueProgramBank(engine, {1, fading ? 2u : 1u});
    if (bank == nullptr || !engine.RetainQueueProgramMember(*bank, 0, resource.members[0])) return false;
    member->voice = row.capturedVoice.Share();
    SetQueueProgramMemberFacts(*member, row.leaf, installed, row.startFrame, {});
    engine.SetPlayableMemberCompletion(member->physicalSlot, {leaf, epoch, installed.sourceTerminal});
    if (!engine.SetPlayableMemberReference(member->physicalSlot, {
            PlayableServiceReference(resource), resource.partition.generation, 0, leaf, epoch})) return false;
    resource.scheduleStorageBase = static_cast<std::uint32_t>(member->physicalSlot);
    row.QueuePayload().queueCurrentPrograms = {0, 1};
    return FreezeQueueProgramWithTargetFade(engine, *bank, row.schedule, targetFade) != nullptr;
}

bool BindSinglePlayableProgram(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::EngineQueueProgramBank& bank, std::uint32_t index) noexcept {
    auto* member = engine.FindQueueProgramMember(&bank, index);
    if (member == nullptr || index >= bank.programCount) return false;
    const auto base = engine.playableStorage.MemberBase(row.partition.slot);
    const auto old = engine.ReadPlayableMemberReference(base);
    if (!engine.BindPlayableMember(row, 0, bank.members[index])) return false;
    if (!engine.SetPlayableMemberReference(base, {PlayableServiceReference(row), row.partition.generation, 0,
            member->completion.leafInstance, member->completion.leafEpoch})) return false;
    ReplacePlayableMemberReferences(engine, old, engine.ReadPlayableMemberReference(base));
    row.QueuePayload().queueCurrentProgramBank = &bank;
    row.QueuePayload().queueCurrentPrograms = {index, 1};
    row.schedule = bank.schedules[index];
    row.runtimeProgram = *row.schedule.runtimeProgram.program;
    row.payload = row.runtimeProgram.payloads[0];
    row.event = row.schedule.events[0];
    row.capturedVoice = {};
    row.usesCapturedVoice = false;
    row.leaf = member->leaf;
    row.arm = member->arm;
    row.renderHandle = member->render;
    row.releaseObserver = member->release;
    row.monitorSelection = member->monitorSelection;
    row.startFrame = member->startFrame;
    row.activeLeafInstance = member->completion.leafInstance;
    row.scheduleStorageBase = static_cast<std::uint32_t>(base);
    return true;
}

bool FreezeInitialQueuePrograms(harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept {
    if (!row.queueMode || row.QueuePayload().queueCurrentProgramBank != nullptr) return true;
    if ((row.scheduleTerminalChild != nullptr || (row.frontierChildService.Valid() && row.schedule.eventCount == 0)) &&
        row.scheduleLeafCount == 0 && row.QueuePayload().queueCurrentScheduleLeafCount == 0 &&
        !row.arm.Valid() && row.renderHandle == 0) {
        // A forwarding Queue can reach the separately prepared terminal through other containers.
        const auto* parent = &row;
        for (std::size_t depth = 0; depth < engine.playableServices.size(); ++depth) {
            if (!parent->actionPrepared || !parent->ordinaryLifecycleOwned || !parent->InvocationValid() ||
                parent->variableControlInstance.Valid() || parent->zeroWorkMarker || parent->hasZeroWorkCompletion)
                return false;
            const auto* record = parent->scheduleTerminalChild.get();
            const auto* child = engine.ResolvePlayableService(record ? record->service : parent->frontierChildService);
            if (child == nullptr || !child->actionPrepared || engine.ResolvePlayableService(child->parentService) != parent ||
                child->invocation != row.invocation || child->invocationGeneration != row.invocationGeneration)
                return false;
            if (record != nullptr)
                return !record->logicalComplete && !record->resourcesReleased && !record->lifecycleOwned &&
                    (child->root.kind == harken::PlayableKindV1::Sound ||
                     (child->scheduleAggregate != nullptr && (child->root.kind == harken::PlayableKindV1::Track ||
                      child->root.kind == harken::PlayableKindV1::Segment)) ||
                     (child->root.kind == harken::PlayableKindV1::Container &&
                        (child->variableControlInstance.Valid() || child->queueMode || child->ordinaryLifecycleOwned ||
                         child->scheduleLeafCount != 0 || child->arm.Valid())));
            if (child->root.kind != harken::PlayableKindV1::Container || child->arm.Valid() ||
                child->renderHandle != 0 || child->scheduleLeafCount != 0 || child->schedule.eventCount != 0)
                return false;
            parent = child;
        }
        return false;
    }
    const auto bases = StorageBasesForRow(engine, row);
    harken::QueueScheduleShape shape{};
    const auto include = [&](const harken::ProgramView* program) noexcept {
        if (program == nullptr || program->eventCount > UINT32_MAX - shape.events) return false;
        ++shape.programs;
        shape.events += static_cast<std::uint32_t>(program->eventCount);
        return true;
    };
    const auto count = std::max(row.scheduleLeafCount, row.QueuePayload().queueCurrentScheduleLeafCount);
    if (row.variableControlInstance.Valid()) {
        for (std::uint32_t index = 0; index < row.variableControlDiscreteMemberCount; ++index)
            if (!include(ResolveInitialMemberProgram(engine, bases.member + index))) return false;
        for (std::uint32_t index = 0; index < row.variableControlContinuousMemberCount; ++index)
            if (!include(ResolveInitialMemberProgram(engine,
                    bases.member + row.variableControlContinuousMemberOffset + index))) return false;
    } else if (count != 0 || !(row.zeroWorkMarker || row.hasZeroWorkCompletion)) {
        if (count <= 1 && !row.QueuePayload().queueCurrentCompositeOwner.Valid()) {
            if (!include(&row.schedule)) return false;
        } else {
            for (std::uint32_t index = 0; index < count; ++index)
                if (!include(ResolveInitialMemberProgram(engine, bases.member + index))) return false;
        }
    }
    auto*& bank = row.QueuePayload().queueCurrentProgramBank;
    bank = ReserveQueueProgramBank(engine, shape);
    if (bank == nullptr) return false;
    row.QueuePayload().queueCurrentPrograms = {0, shape.programs};
    if (row.variableControlInstance.Valid()) {
        const auto freezeMembers = [&](std::uint32_t offset, std::uint32_t count) {
            for (std::uint32_t index = 0; index < count; ++index) {
                auto* program = ResolveInitialMemberProgram(engine, bases.member + offset + index);
                if (program == nullptr || FreezeQueueProgram(engine, *bank, *program) == nullptr) return false;
            }
            return true;
        };
        return freezeMembers(0, row.variableControlDiscreteMemberCount) &&
            freezeMembers(row.variableControlContinuousMemberOffset, row.variableControlContinuousMemberCount);
    }
    if (count == 0 &&
        (row.zeroWorkMarker || row.hasZeroWorkCompletion)) {
        return true;
    }
    if (count <= 1 && !row.QueuePayload().queueCurrentCompositeOwner.Valid())
        return FreezeQueueProgram(engine, *bank, row.schedule) != nullptr;
    for (std::uint32_t index = 0; index < count; ++index) {
        const auto logicalSlot = bases.member + index;
        auto* program = ResolveInitialMemberProgram(engine, logicalSlot);
        harken::EnginePlayableServiceRow* owner = nullptr;
        std::size_t physicalSlot = 0;
        if (program == nullptr ||
            !engine.ResolvePlayableMember(engine.ReadPlayableMemberReference(logicalSlot), &owner, &physicalSlot) ||
            RetainQueueProgramMemberAt(engine, *bank, bank->programCount, *owner, physicalSlot) == nullptr ||
            FreezeQueueProgram(engine, *bank, *program) == nullptr) return false;
    }
    return FreezeQueueAggregate(*bank, row.schedule, 0, count);
}

const harken::ProgramView& FrozenInitialQueueProgram(
    const harken::EnginePlayableServiceRow& row, std::uint32_t index,
    const harken::ProgramView& mirror) noexcept {
    if (!row.HasFeatureArrays() || row.QueuePayload().queueCurrentProgramBank == nullptr) return mirror;
    const auto* program = ResolveQueueCurrentProgram(row, index);
    assert(program != nullptr);
    return *program;
}

void PublishInitialQueuePrograms(harken::EnginePlayableServiceRow& row) noexcept {
    if (!row.HasFeatureArrays() || row.QueuePayload().queueCurrentProgramBank == nullptr) return;
    auto& bank = *row.QueuePayload().queueCurrentProgramBank;
    bank.groups = {row.variableControlDiscreteArmGroup, row.variableControlContinuousArmGroup};
    bank.published = true;
}

bool ObserveActiveArrivalMembers(
    harken::Engine& engine, const harken::EngineDecisionRetirement& record,
    harken::ArmGroupSnapshot* snapshot) noexcept {
    if (!engine.armGroups.Capture(record.group, snapshot) ||
        snapshot->parent.slot != record.decision.slot ||
        snapshot->parent.generation != record.decision.generation) return false;
    for (std::uint16_t index = 0; index < snapshot->memberCount; ++index) {
        harken::ArmGroupMemberSnapshot member{};
        if (!engine.armGroups.CaptureMember(record.group, index, &member)) return false;
        if (member.tombstoned) continue;
        harken::TimelineArmObservation arm{};
        if (!engine.timelineArms.Observe(member.token, &arm)) {
            return false;
        }
        if (arm.state == harken::ArmState::Tombstoned) {
            const auto expectedToken = member.token;
            if (arm.parentGroup.decision.slot != record.decision.slot ||
                arm.parentGroup.decision.generation != record.decision.generation ||
                arm.memberIndex != index ||
                arm.tombstoneAudioSequence == 0) return false;
            harken::ArmGroupSnapshot current{};
            if (!engine.armGroups.Capture(record.group, &current) ||
                current.parent.slot != record.decision.slot ||
                current.parent.generation != record.decision.generation) return false;
            if (current.state == harken::ArmGroupState::Ready ||
                current.state == harken::ArmGroupState::AwaitingAcks) {
                if (!engine.armGroups.BeginRetire(record.group)) return false;
            } else if (current.state != harken::ArmGroupState::Retiring) {
                return false;
            }
            if (!engine.armGroups.Tombstone(record.group, member.token,
                    arm.tombstoneAudioSequence) ||
                !engine.armGroups.CaptureMember(record.group, index, &member) ||
                !member.tombstoned ||
                member.token.slot != expectedToken.slot ||
                member.token.generation != expectedToken.generation ||
                member.token.renderSlot != expectedToken.renderSlot ||
                member.token.renderGeneration != expectedToken.renderGeneration)
                return false;
#if defined(HARKEN_TEST_CORE_INJECTION)
            if (engine.armGroupTombstoneObservationHookForTest != nullptr)
                engine.armGroupTombstoneObservationHookForTest(
                    engine, record.decision, record.group, expectedToken, index,
                    arm.tombstoneAudioSequence,
                    engine.armGroupTombstoneObservationContextForTest);
#endif
        }
    }
    return engine.armGroups.Capture(record.group, snapshot);
}

#if HARKEN_ENGINE_DEV
void CapturePlayablePlaybackEnd(harken::Engine& engine, std::uint32_t ledgerSlot,
    std::uint64_t observedAudioSequence) noexcept {
    harken::MonitorVoicePlaybackEnd end{};
    const auto leaf = engine.ledger.CaptureMonitorPlaybackEnd(ledgerSlot, &end);
    if (leaf == 0 || end.audioBlock > observedAudioSequence) return;
    if (end.kind == harken::SourceTerminalKind::Parked) return;
    const auto kind = end.kind == harken::SourceTerminalKind::Natural
        ? harken::PlayableTerminalKind::NaturalCompletion
        : end.kind == harken::SourceTerminalKind::Stop
            ? harken::PlayableTerminalKind::RequestedStop
            : harken::SourceFailureResult(end.kind) != VN_OK
                ? harken::PlayableTerminalKind::Failure
                : harken::PlayableTerminalKind::ParentCancellation;
    const auto result = harken::SourceFailureResult(end.kind);
    engine.playableInstances.RecordPlaybackEnd(leaf, end.audioBlock, end.frame,
        {kind, result, 0, 0}, end.cause);
}
#endif

void ObservePlayablePlayback(harken::Engine& engine, std::uint64_t observedAudioSequence) noexcept {
#if HARKEN_ENGINE_DEV
    if (observedAudioSequence == UINT64_MAX) observedAudioSequence = engine.mixer.BlocksRendered();
    for (std::uint32_t slot = 0, count = engine.ledger.ConstructedEntryCount(); slot < count; ++slot)
        CapturePlayablePlaybackEnd(engine, slot, observedAudioSequence);
    auto& events = engine.monitorPlaybackEvents;
    events.clear();
    for (std::uint32_t slot = 0, count = engine.playableInstances.HasPendingStartedObservations()
             ? engine.timelineArms.ConstructedRowCount() : 0;
         slot < count; ++slot) {
        const auto* arm = engine.timelineArms.RowAt(slot);
        if (arm == nullptr || arm->originalSourceSubmission == nullptr ||
            arm->programGeneration == 0 ||
            !engine.playableInstances.NeedsStartedObservation(arm->programGeneration)) continue;
        const harken::TimelineArmToken token{
            slot, arm->generation, arm->renderSlot, arm->renderGeneration};
        harken::TimelineArmObservation onset{};
        if (!engine.timelineArms.Observe(token, &onset) ||
            onset.startedBlockSequence == 0 ||
            onset.startedBlockSequence > observedAudioSequence) continue;
        events.push_back({arm->programGeneration, onset.startedBlockSequence, arm->startFrame, false});
    }
    for (std::uint32_t slot = 0, count = engine.playableInstances.HasPendingPlaybackEndObservations()
             ? engine.playableInstances.ConstructedEntryCount() : 0;
         slot < count; ++slot) {
        std::uint64_t block = 0, frame = 0;
        const auto instance = engine.playableInstances.CapturePlaybackEndAt(slot, &block, &frame);
        if (instance != 0 && block <= observedAudioSequence)
            events.push_back({instance, block, frame, true});
    }
    std::sort(events.begin(), events.end(), [](const auto& a, const auto& b) {
        return std::make_tuple(a.frame, !a.finished, a.instance) <
               std::make_tuple(b.frame, !b.finished, b.instance);
    });
    for (auto first = events.begin(); first != events.end();) {
        const auto last = std::find_if(first, events.end(),
            [&](const auto& event) { return event.frame != first->frame; });
        for (auto event = first; event != last; ++event) {
            if (event->finished && !engine.playableInstances.NeedsStartedObservation(event->instance))
                engine.playableInstances.ObserveFinished(event->instance);
        }
        for (auto event = first; event != last; ++event) {
            if (!event->finished)
                engine.playableInstances.ObserveStarted(event->instance, event->audioBlock, event->frame);
        }
        for (auto event = first; event != last; ++event) {
            if (event->finished) engine.playableInstances.ObserveFinished(event->instance);
        }
        first = last;
    }
#endif
}

bool PlayableMemberArmOnsetUnchanged(const harken::Engine& engine,
    const harken::EnginePlayableMemberRecord& record) noexcept {
    const auto& member = record.completion;
    const auto arm = record.arm;
    if (!record.occupied || member.leafInstance == 0 || member.leafEpoch == 0 ||
        record.render == 0 || !arm.Valid() || record.render !=
            ((static_cast<std::uint64_t>(arm.renderGeneration) << 32) | arm.renderSlot)) return false;
    const bool retainedOnset = member.sourceRender == record.render &&
        harken::Engine::SameOriginalSingleArm(member.sourceStartArm, arm) &&
        member.sourceStartedBlockSequence != 0 && member.sourceActualStartFrame != UINT64_MAX;
    if (retainedOnset) {
        harken::ArmState state{};
        // A live Started arm cannot change its original onset. Other states
        // still need the full observation, including the retirement receipt.
        if (engine.timelineArms.State(arm, &state) && state == harken::ArmState::Started) return true;
    }
    return false;
}

void ObservePlayableMemberArm(harken::Engine& engine,
    harken::EnginePlayableMemberRecord& record) noexcept {
    if (PlayableMemberArmOnsetUnchanged(engine, record)) return;
    auto& member = record.completion;
    const auto arm = record.arm;
    if (!record.occupied || member.leafInstance == 0 || member.leafEpoch == 0 ||
        record.render == 0 || !arm.Valid() || record.render !=
            ((static_cast<std::uint64_t>(arm.renderGeneration) << 32) | arm.renderSlot)) return;
    harken::TimelineArmObservation observed{};
    if (!engine.timelineArms.Observe(arm, &observed)) return;
    // Unchanged receipts need neither source resolution nor repeated writes.
    // Keep observing until the original arm's tombstone has been retained.
    if (member.sourceRender == record.render &&
        harken::Engine::SameOriginalSingleArm(member.sourceStartArm, arm) &&
        observed.state != harken::ArmState::Tombstoned &&
        (observed.startedBlockSequence == 0 ||
         (observed.startedBlockSequence == member.sourceStartedBlockSequence &&
          (observed.actualStartFrame == UINT64_MAX ||
           observed.actualStartFrame == member.sourceActualStartFrame)))) return;
    const auto* source = engine.sourceTerminals.Resolve(member.source);
    if (source != nullptr) {
        if (source->leaf != member.leafInstance || source->acceptedEpoch != member.leafEpoch ||
            source->render != record.render) return;
    } else if (!member.resourcesRetired || member.sourceRender != record.render ||
        !harken::Engine::SameOriginalSingleArm(member.sourceStartArm, arm)) return;
    member.sourceStartArm = arm;
    member.sourceRender = record.render;
    if (observed.startedBlockSequence != 0) {
        member.sourceStartedBlockSequence = observed.startedBlockSequence;
        if (observed.actualStartFrame != UINT64_MAX)
            member.sourceActualStartFrame = observed.actualStartFrame;
    }
    if (observed.state == harken::ArmState::Tombstoned)
        member.sourceArmTombstoneSequence = observed.tombstoneAudioSequence;
    if (source != nullptr)
        if (auto* owner = engine.ResolveSourceResourceOwner(source->resourceOwner))
            engine.SetPlayableServiceNeedsWork(*owner, true);
}

std::unique_ptr<PreparedScheduleLeaves> AllocatePreparedScheduleLeaves(
    [[maybe_unused]] const harken::Engine& engine) noexcept {
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (engine.forcePreparedScheduleAllocationFailureForTest) {
        return nullptr;
    }
#endif
    auto result = std::unique_ptr<PreparedScheduleLeaves>(
        new (std::nothrow) PreparedScheduleLeaves{});
    if (!result) harken::detail::RecordLogicAllocFailure(harken::detail::LogicAllocSite::CapturedScheduleVoices);
    return result;
}

std::unique_ptr<PreparedScheduleLeafStart[]> AllocatePreparedScheduleLeafBuffer(
    [[maybe_unused]] const harken::Engine& engine, std::uint32_t count) noexcept {
    if (count == 0 || count > harken::kMaxKnownScheduleLeaves) return {};
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (engine.forcePreparedScheduleAllocationFailureForTest) return {};
#endif
    auto result = std::unique_ptr<PreparedScheduleLeafStart[]>(
        new (std::nothrow) PreparedScheduleLeafStart[count]{});
    if (!result) harken::detail::RecordLogicAllocFailure(harken::detail::LogicAllocSite::CapturedScheduleVoices);
    return result;
}

ServicePreparationLease BorrowServicePreparation(harken::Engine& engine) noexcept {
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (engine.forcePreparedScheduleAllocationFailureForTest) return {};
#endif
    if (engine.servicePreparedScheduleLeavesInUse) return {};
    engine.servicePreparedScheduleLeavesInUse = true;
    return ServicePreparationLease(&engine.servicePreparedScheduleLeavesInUse);
}

bool ResolveVariableControlLeafBinding(harken::Engine& engine,
    const std::vector<harken::EngineFrontierWorkItem>& policies, std::uint32_t policyCount,
    std::uint32_t childPolicy, std::uint64_t onset,
    PreparedVariableControlLeafBinding* out,
    const harken::PackPlaybackView* preparingPack) noexcept {
    if (out == nullptr || policyCount > policies.size()) return false;
    *out = {};
    while (childPolicy != UINT32_MAX) {
        if (childPolicy >= policyCount) return false;
        const auto& child = policies[childPolicy];
        if (child.parentIndex == UINT32_MAX) break;
        if (child.parentIndex >= childPolicy) return false;
        const auto& parent = policies[child.parentIndex];
        if (parent.controlBank.Valid()) {
            auto* owner = engine.ResolvePlayableService(parent.service);
            const auto* program = owner == nullptr ? nullptr : preparingPack != nullptr
                ? FindVariableControlNestedContainer(*preparingPack, parent.authored)
                : owner->Invocation().packLease.leaseToken != 0
                ? FindVariableControlNestedContainer(owner->Invocation().packPlaybackView, parent.authored)
                : FindVariableControlNestedContainer(owner->variableControlWorldUsesCurrentAuthority
                    ? engine.variables.CurrentPlayableWorld() : owner->VariableControlWorld(), parent.authored);
            if (owner == nullptr || program == nullptr || out->memberCount >= out->members.size()) return false;
            out->members[out->memberCount++] = {owner, child.occurrenceOrdinal, !child.continuousMember};
            if (child.continuousMember) {
                if (out->weightCount >= out->weights.size() ||
                    std::max(2u, program->envelopeFrames) > UINT64_MAX - onset) return false;
                auto& binding = out->weights[out->weightCount++];
                binding.owner = {owner->ownerInstance, owner->ownerEpoch, 1};
                binding.segment.startFrame = onset;
                binding.segment.endFrame = onset + std::max(2u, program->envelopeFrames);
                binding.segment.startWeight = program->envelopeFrames == 0 ? child.controlWeight : 0.0f;
                binding.segment.endWeight = child.controlWeight;
                binding.segment.segmentGeneration = 1;
                binding.segment.decision = owner->variableControlContinuousDecision;
                binding.segment.bank = parent.controlBank;
            }
        }
        childPolicy = child.parentIndex;
    }
    return true;
}

bool BindVariableControlLeafMembers(harken::Engine& engine, harken::EnginePlayableServiceRow& control,
    const PreparedVariableControlLeafBinding& binding, const MaterializedScheduleLeaf& source,
    const TimelineVoiceInstallResult& installed, std::size_t logicalSlot) noexcept {
    for (std::uint32_t index = 0; index < binding.memberCount; ++index) {
        const auto& member = binding.members[index];
        if (member.owner != &control && !member.discrete &&
            !engine.PrepareVariableControlMemberWeights(*member.owner,
                member.owner->variableControlContinuousMemberCount + 1u)) return false;
    }
    if (binding.weightCount != 0 && !engine.voices.PrepareVariableWeightControls(installed.renderHandle,
            binding.weights.data(), binding.weightCount)) return false;
    for (std::uint32_t index = 0; index < binding.memberCount; ++index) {
        auto& member = binding.members[index];
        auto& controller = *member.owner;
        if (&controller == &control) continue;
        const auto offset = member.discrete ? controller.variableControlDiscreteMemberCount
            : controller.variableControlContinuousMemberOffset + controller.variableControlContinuousMemberCount;
        const auto leafIndex = controller.scheduleLeafCount;
        const auto bases = StorageBasesForRow(engine, controller);
        if (leafIndex >= controller.variableControlLeafInstances.size() ||
            offset >= engine.playableStorage.memberStride) return false;
        auto reference = engine.ReadPlayableMemberReference(logicalSlot);
        reference.authoredChildOrdinal = member.ordinal;
        if (!engine.SetPlayableMemberReference(bases.member + offset, reference)) return false;
        if (member.discrete) {
            ++controller.variableControlDiscreteMemberCount;
            controller.variableControlDiscreteCurrentChildOrdinal = member.ordinal;
            controller.variableControlDiscreteSilent = false;
        } else {
            ++controller.variableControlContinuousMemberCount;
            for (std::uint32_t weight = 0; weight < binding.weightCount; ++weight)
                if (binding.weights[weight].owner.instance == controller.ownerInstance)
                    controller.VariablePayload().variableControlMemberWeights[controller.variableControlContinuousMemberCount - 1u] =
                        binding.weights[weight].segment;
        }
        controller.variableControlLeafInstances[leafIndex] = reference.leaf;
        controller.variableControlLeafEpochs[leafIndex] = reference.leafEpoch;
        ++controller.scheduleLeafCount;
        ++controller.pendingFutureCount;
        if (leafIndex == 0) {
            controller.leaf = source.leaf;
            controller.arm = installed.armToken;
            controller.renderHandle = installed.renderHandle;
        }
    }
    return true;
}

bool BindVariableControlRetargetFrontierLeaf(harken::Engine& engine,
    harken::EnginePlayableServiceRow& control, harken::EnginePlayableServiceRow& owner,
    const MaterializedScheduleLeaf& source, const TimelineVoiceInstallResult& installed,
    const harken::ProgramView& schedule, std::size_t logicalSlot) noexcept {
    PreparedVariableControlLeafBinding binding{};
    const auto& tree = engine.VariableControlRetargetScratch();
    if (!ResolveVariableControlLeafBinding(engine, tree.storage.frontierPolicies, tree.frontierPolicyCount,
            source.frontierPolicyIndex, schedule.entryAnchorFrame, &binding)) return false;
    for (auto* branch = &control; branch->parentService.Valid();) {
        auto* ancestor = engine.ResolvePlayableService(branch->parentService);
        if (ancestor == nullptr) return false;
        harken::WeightSegmentV1 weight{};
        if (CaptureVariableBranchWeight(*ancestor, *branch, &weight)) {
            if (binding.weightCount >= binding.weights.size()) return false;
            binding.weights[binding.weightCount++] = {{ancestor->ownerInstance, ancestor->ownerEpoch, 1}, weight};
        }
        branch = ancestor;
    }
    if (!BindVariableControlLeafMembers(engine, control, binding, source, installed, logicalSlot)) return false;
    if (&owner != &control && owner.ordinaryLifecycleOwned) {
        const auto memberIndex = owner.scheduleLeafCount;
        const auto bases = StorageBasesForRow(engine, owner);
        if (memberIndex >= engine.playableStorage.memberStride ||
            owner.pendingFutureCount == UINT32_MAX ||
            !engine.SetPlayableMemberReference(bases.member + memberIndex,
                engine.ReadPlayableMemberReference(logicalSlot))) return false;
        if (memberIndex == 0) {
            owner.leaf = source.leaf;
            owner.arm = installed.armToken;
            owner.renderHandle = installed.renderHandle;
            owner.releaseObserver = installed.releaseObserver;
            owner.schedule = schedule;
        }
        ++owner.scheduleLeafCount;
        ++owner.pendingFutureCount;
        owner.ticket = schedule.transactionId;
    }
    if (schedule.entryAnchorFrame < source.startOffsetFrames) return false;
    const auto entryFrame = schedule.entryAnchorFrame - source.startOffsetFrames;
    auto* ancestor = &owner;
    while (ancestor != nullptr && ancestor != &control) {
        ancestor->startFrame = entryFrame;
        ancestor = engine.ResolvePlayableService(ancestor->parentService);
    }
    return true;
}

bool ObserveRetargetNestedControllerEntry(harken::Engine& engine,
    const harken::EngineVariableTreeStorage::Controller* controllers, std::uint32_t count,
    const harken::DecisionCommittedSnapshot& decision, std::uint64_t onset,
    std::uint64_t observedAudioSequence, harken::PlayableInstanceHandle enteringRoot) noexcept {
    if (decision.lastAudioSequence == 0 || decision.lastAudioSequence > observedAudioSequence ||
        decision.lastAudioSequence < onset / engine.config.blockFrames + 1u) return true;
    for (std::uint32_t index = 0; index < count; ++index) {
        auto* service = engine.ResolvePlayableService(controllers[index].service);
        if (service == nullptr) return false;
        if (service->controlLifecycle != harken::PlayableControlLifecycle::Preparing) continue;
        if (!service->variableControlInstance.Valid() || !AcceptedVariableControlAlive(engine, *service)) return false;
        const auto* program = service->Invocation().packLease.leaseToken != 0
            ? FindVariableControlNestedContainer(service->Invocation().packPlaybackView, service->root)
            : FindVariableControlNestedContainer(service->variableControlWorldUsesCurrentAuthority
                  ? engine.variables.CurrentPlayableWorld() : service->VariableControlWorld(), service->root);
        if (program == nullptr || program->evaluationPeriodFrames > UINT64_MAX - onset) return false;
        service->lastAppliedBlockSequence = decision.lastAudioSequence;
        service->startFrame = onset;
        service->VariablePayload().variableControlNextEvaluationFrame = program->continuousRowCount != 0 && program->continuousAxisCount != 0 && program->continuousTiming == 1
            ? onset + program->evaluationPeriodFrames : 0;
        service->variableControlDiscreteNextEvaluationFrame = program->discreteTiming == 1
            ? onset + program->evaluationPeriodFrames : 0;
        service->phase = harken::EnginePlayableStartPhase::Started;
        service->controlLifecycle = harken::PlayableControlLifecycle::Active;
    }
    for (auto& service : engine.playableServices) {
        if (!service.ordinaryLifecycleOwned || service.scheduleLeafCount != 0 ||
            service.controlLifecycle != harken::PlayableControlLifecycle::Preparing || enteringRoot == 0 ||
            !IsPlayableDescendant(engine, service.ownerInstance, enteringRoot)) continue;
        service.lastAppliedBlockSequence = decision.lastAudioSequence;
        service.phase = harken::EnginePlayableStartPhase::Started;
        service.controlLifecycle = harken::PlayableControlLifecycle::Active;
    }
    return true;
}

void SnapshotVoiceBindingCatalog(harken::Engine& engine,
    const harken::ResolvedPlayablePropertyCutViewV1& cut) noexcept {
    auto& scratch = engine.voiceBindingCatalogScratch;
    scratch.clear();
    for (std::uint32_t i = 0; i < cut.pathCount; ++i) {
        const auto object = cut.path[i].stableId;
        bool seen = false;
        for (std::uint32_t j = 0; j < i; ++j) seen = seen || cut.path[j].stableId == object;
        if (seen) continue;
        engine.bindings.ForEachVoiceAttachment(object, object,
        [&](const harken::BindingTable::Definition& definition, VnObjectId objectId) {
            assert(scratch.size() < scratch.capacity());
            harken::PackVoiceBinding row{};
            row.objectId = objectId;
            row.bindingId = definition.id;
            row.descriptor.structSize = sizeof(VnBindingDesc);
            row.descriptor.variableId = definition.variableId;
            row.descriptor.targetScopeKind = definition.scopeKind;
            row.descriptor.targetId = definition.targetId;
            row.descriptor.transitionMs = definition.transitionMs;
            row.curve = definition.curve;
            row.revision = definition.revision;
            row.descriptor.curve.structSize = sizeof(VnCurveDesc);
            row.descriptor.curve.pointCount = definition.curve.pointCount;
            for (std::uint32_t i = 0; i < definition.curve.pointCount &&
                                      i < VN_CURVE_MAX_POINTS; ++i) {
                row.descriptor.curve.points[i].x = definition.curve.points[i].x;
                row.descriptor.curve.points[i].y = definition.curve.points[i].y;
            }
            for (std::uint32_t i = 0; i + 1 < definition.curve.pointCount &&
                                      i + 1 < VN_CURVE_MAX_POINTS; ++i) {
                row.descriptor.curve.handles[i].h1x = definition.curve.handles[i].h1x;
                row.descriptor.curve.handles[i].h1y = definition.curve.handles[i].h1y;
                row.descriptor.curve.handles[i].h2x = definition.curve.handles[i].h2x;
                row.descriptor.curve.handles[i].h2y = definition.curve.handles[i].h2y;
            }
            scratch.push_back(row);
        });
    }
}

void ServiceInitialVariableControlSideArms(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, harken::VariableControlSide side,
    std::uint64_t observedAudioSequence, bool sourceWaiting,
    const harken::FrontierEntryReceiptRef& entry, bool commitGroup, bool publishArms,
    bool& ready, bool& failed) noexcept {
    const bool discrete = side == harken::VariableControlSide::Discrete;
    const auto decision = discrete ? row.variableControlDiscreteDecision : row.variableControlContinuousDecision;
    const auto group = discrete ? row.variableControlDiscreteArmGroup : row.variableControlContinuousArmGroup;
    const auto pages = discrete ? row.variableControlDiscretePages : row.variableControlContinuousPages;
    const auto* members = discrete ? row.variableControlInitialArms.Discrete().data()
        : row.variableControlInitialArms.Continuous().data();
    const auto count = discrete ? row.variableControlInitialDiscreteMemberCount : row.variableControlInitialContinuousMemberCount;
    auto& committed = discrete ? row.variableControlDiscreteDecisionCommitted : row.variableControlContinuousDecisionCommitted;
    const auto blockFrames = engine.config.blockFrames;
    if (count == 0) return;
    harken::ArmGroupSnapshot groupSnapshot{};
    const bool groupCaptured =
        engine.armGroups.Capture(group, &groupSnapshot);
    if (!groupCaptured ||
        groupSnapshot.parent.slot != decision.slot ||
        groupSnapshot.parent.generation != decision.generation ||
        groupSnapshot.state != harken::ArmGroupState::AwaitingAcks ||
        groupSnapshot.memberCount != count || groupSnapshot.ackedCount != 0 ||
        groupSnapshot.tombstonedCount != 0) {
        failed = true;
        return;
    }
    bool acknowledged = true;
    for (std::uint32_t index = 0; index < count; ++index) {
        harken::TimelineArmObservation observation{};
        harken::ArmGroupMemberSnapshot member{};
        const bool memberCaptured = engine.armGroups.CaptureMember(
            group, static_cast<std::uint16_t>(index), &member);
        const bool armObserved =
            engine.timelineArms.Observe(members[index], &observation);
        harken::DecisionCommittedSnapshot actualDecision{};
        const bool actualDecisionCaptured = observation.parentGroup.Valid() &&
            engine.decisions.CaptureCommitted(
                observation.parentGroup.decision, &actualDecision);
        const auto* nativeArm = sourceWaiting ? engine.timelineArms.Resolve(members[index]) : nullptr;
        if (!memberCaptured ||
            member.token.slot != members[index].slot ||
            member.token.generation != members[index].generation ||
            member.token.renderGeneration != members[index].renderGeneration ||
            member.acked || member.tombstoned || !armObserved ||
            (sourceWaiting && (!actualDecisionCaptured || nativeArm == nullptr ||
             observation.parentGroup.decision.slot != decision.slot ||
             observation.parentGroup.decision.generation != decision.generation ||
             observation.memberIndex != index || actualDecision.armGroup.slot != group.slot ||
             actualDecision.armGroup.generation != group.generation ||
             actualDecision.world != row.Invocation().worldGeneration ||
             actualDecision.transport != engine.timelinePool.Epoch() ||
             nativeArm->frontierAdmission == nullptr ||
             !(nativeArm->frontierAdmission->entry == entry) ||
             nativeArm->frontierAdmission->operation.owner.child != row.ownerInstance ||
             nativeArm->frontierAdmission->operation.owner.childEpoch != row.ownerEpoch ||
             nativeArm->frontierAdmissionLease == nullptr ||
             nativeArm->frontierAdmissionLease->Capture().state != harken::AudioSliceState::Ready))) {
            failed = true;
            return;
        }
        if (!IsTimelyTimelineArmAck(observation.state, observation.armedCompletionSequence,
                observedAudioSequence, sourceWaiting ? observedAudioSequence : row.startFrame / blockFrames)) {
            ready = false;
            // The due callback must adjudicate the original Entry
            // before logic can require its source-wait record.
            failed = failed || (!sourceWaiting && observedAudioSequence > row.startFrame / blockFrames) ||
                (observation.state != harken::ArmState::PendingApply && observation.state != harken::ArmState::Armed);
            return;
        }
        if (commitGroup) acknowledged = engine.armGroups.Acknowledge(group, members[index],
            observation.armedCompletionSequence) && acknowledged;
    }
    if (!commitGroup) return;
    if (!acknowledged) { failed = true; return; }
    if (publishArms) for (std::uint32_t index = 0; index < count; ++index)
        if (!engine.timelineArms.Publish(members[index])) { failed = true; return; }
    if (!committed) {
        harken::DecisionParticipantRef participant{};
        participant.kind = harken::DecisionParticipantKind::Variable;
        participant.slot = row.variableControlInstance.slot;
        participant.generation = row.variableControlInstance.generation;
        harken::DecisionCommitPayload payload{};
        payload.participants = &participant;
        payload.participantCount = 1;
        payload.pages = pages;
        payload.armGroup = group;
        committed = engine.decisions.Commit(decision, payload);
        failed = !committed || failed;
    }
}

DirectPendingStartResult PreparePrivateInitialNativePlacement(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept {
    using Result = DirectPendingStartResult;
    if (InitialNativePlacementOwner(engine, root) != &root || root.row == nullptr ||
        root.storage.phase != harken::EngineFrontierAttemptPhase::PrivateCommitted ||
        engine.config.blockFrames == 0) return Result::Refused;
    const auto completed = engine.mixer.BlocksRendered();
    bool waiting = false;
    if (!VisitInitialScheduleAttempts(engine, root, [&](auto& attempt) noexcept {
            for (std::uint32_t index = 0; index < attempt.voiceStartCount; ++index) {
                const auto& voice = attempt.voiceStarts[index];
                const auto* arm = engine.timelineArms.Resolve(voice.arm);
                harken::EngineTimelineVoiceInstallIdentity installed{};
                harken::TimelineArmObservation observed{};
                if (arm == nullptr || !arm->pendingImmediateStart || arm->startBound ||
                    !engine.timelineArms.Observe(voice.arm, &observed) ||
                    !engine.CaptureTimelineVoiceInstallIdentity(voice.renderHandle, &installed) ||
                    !harken::Engine::SameOriginalSingleArm(installed.startArm, voice.arm)) return false;
                if (!root.initialNativeSourcesPublished) {
                    waiting = waiting || installed.streamed;
                    if (observed.state != harken::ArmState::PendingApply) return false;
                    continue;
                }
                const auto media = engine.CapturedTimelineStreamStartStatus(installed);
                if (media == harken::VariableReadCutStatus::Failed) return false;
                waiting = waiting || media == harken::VariableReadCutStatus::Waiting ||
                    observed.state == harken::ArmState::PendingApply;
                if (observed.state != harken::ArmState::PendingApply &&
                    (observed.state != harken::ArmState::Armed || observed.armedCompletionSequence == 0 ||
                     observed.armedCompletionSequence > completed)) return false;
            }
            return true;
        })) return Result::Refused;
    if (waiting) return Result::Waiting;
    struct Source {
        harken::EnginePreparedTimelineVoiceStart* start;
        harken::EngineTimelineVoiceInstallIdentity installation;
    };
    std::vector<Source> sources;
    std::vector<harken::EnginePlayableServiceRow*> rows;
    std::vector<harken::ProgramView*> programs;
    std::vector<harken::EnginePlayableMemberRecord*> members;
    const auto unique = [](auto& values, auto* value) {
        if (value != nullptr && std::find(values.begin(), values.end(), value) == values.end())
            values.push_back(value);
    };
    try {
        if (!VisitInitialScheduleAttempts(engine, root, [&](auto& attempt) {
            try {
                if (attempt.row == nullptr || attempt.prepared) return false;
                for (std::uint32_t index = 0; index < attempt.voiceStartCount; ++index) {
                    auto& voice = attempt.voiceStarts[index];
                    harken::EngineTimelineVoiceInstallIdentity installed{};
                    if (!engine.CaptureTimelineVoiceInstallIdentity(voice.renderHandle, &installed) ||
                        !harken::Engine::SameOriginalSingleArm(installed.startArm, voice.arm)) return false;
                    sources.push_back({&voice, installed});
                }
                return VisitInitialAttemptServices(engine, attempt, [&](auto& row) {
                  try {
                    unique(rows, &row);
                    unique(programs, &row.schedule);
                    auto* bank = row.HasFeatureArrays() ? row.QueuePayload().queueCurrentProgramBank : nullptr;
                    if (bank != nullptr) {
                        for (std::uint32_t index = 0; index < row.QueuePayload().queueCurrentPrograms.count; ++index)
                            unique(programs, ResolveQueueCurrentProgram(row, index));
                        for (std::uint32_t index = 0; index < bank->aggregateCount; ++index)
                            unique(programs, &bank->aggregateSchedules[index]);
                    }
                    const auto count = row.variableControlInstance.Valid()
                        ? std::max(row.variableControlDiscreteMemberCount,
                            row.variableControlContinuousMemberCount == 0 ? 0u :
                                row.variableControlContinuousMemberOffset + row.variableControlContinuousMemberCount)
                        : row.scheduleLeafCount;
                    const auto base = StorageBasesForRow(engine, row).member;
                    for (std::uint32_t index = 0; index < count; ++index) {
                        if (row.variableControlInstance.Valid() && index >= row.variableControlDiscreteMemberCount &&
                            index < row.variableControlContinuousMemberOffset) continue;
                        std::size_t physical = 0;
                        if (!engine.ResolvePlayableMemberSlot(base + index, &physical)) return false;
                        auto* member = engine.FindPlayableMember(physical);
                        if (member == nullptr) return false;
                        unique(members, member);
                        unique(programs, ResolveInitialMemberProgram(engine, base + index));
                    }
                    return true;
                  } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
                });
            } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
            })) return Result::Refused;
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return Result::Refused; }
    const auto block = engine.config.blockFrames;
    const auto configuredLead = std::max<std::uint64_t>(1u, engine.timelinePool.PublishLeadQuanta());
    const auto sourceLead = std::max<std::uint64_t>(configuredLead, 3u);
    std::uint64_t runway = 1u;
    for (const auto* row : rows) {
        if (row->scheduleAggregate == nullptr) continue;
        for (const auto& cohort : row->scheduleAggregate->sourceCohorts) {
            const auto offset = cohort->onsetOffset / block;
            if (!cohort->retired && !cohort->cancelling && offset < sourceLead)
                runway = std::max(runway, sourceLead - offset);
        }
    }
    const auto lead = std::max(configuredLead, runway);
    if (completed > UINT64_MAX - lead || completed + lead > UINT64_MAX / block) return Result::Refused;
    const auto originalAnchor = root.row->startFrame;
    const auto safe = std::max(engine.timelinePool.PublishCutoffFrame(), (completed + runway) * block);
    const auto anchor = originalAnchor >= safe ? originalAnchor
        : std::max({originalAnchor, engine.timelinePool.PublishCutoffFrame(), (completed + lead) * block});
    const auto shift = anchor - originalAnchor;
    const auto canShift = [shift](std::uint64_t frame) { return frame <= UINT64_MAX - shift; };
    for (const auto* program : programs) if (!canShift(program->entryAnchorFrame)) return Result::Refused;
    for (const auto* member : members) if (!canShift(member->startFrame)) return Result::Refused;
    for (const auto& source : sources) if (!canShift(source.installation.onsetFrame)) return Result::Refused;
    for (auto* row : rows) {
        if (!canShift(row->startFrame) || (row->hasZeroWorkCompletion && !canShift(row->zeroWorkCompletionFrame)) ||
            !ShiftVariableControlDerivedTiming(*row, shift, true, false))
            return Result::Refused;
        if (row->scheduleTerminalChild != nullptr && !row->scheduleTerminalChild->naturalClipDeadline.Empty() &&
            !canShift(row->scheduleTerminalChild->naturalClipDeadline.frame)) return Result::Refused;
        if (row->scheduleAggregate != nullptr && !row->scheduleAggregate->VisitChildren([&](const auto& child) {
                return child.naturalClipDeadline.Empty() || canShift(child.naturalClipDeadline.frame);
            })) return Result::Refused;
    }
    if (!VisitInitialScheduleAttempts(engine, root, [&](const auto& attempt) {
            for (const auto& admission : attempt.initialSourceAdmissions)
                if (admission == nullptr || !canShift(admission->entryFrame)) return false;
            return true;
        })) return Result::Refused;
    // Only the physical placement moves; the original Source, selection and
    // Variable read cut remain the outputs captured by the one committed prefix.
    if (root.initialNativeSourcesPublished)
        for (const auto& source : sources) {
            const auto onset = source.installation.onsetFrame + shift;
            if (!engine.timelineArms.BindPendingImmediateStart(source.start->arm, onset, onset / block * block))
                return Result::Refused;
        }
    for (auto* program : programs) program->entryAnchorFrame += shift;
    for (auto* member : members) member->startFrame += shift;
    for (const auto& source : sources)
        engine.timelineVoiceInstallIdentities[source.start->arm.renderSlot].onsetFrame += shift;
    for (auto* row : rows) {
        (void)ShiftVariableControlDerivedTiming(*row, shift, true, true);
        row->startFrame += shift;
        if (row->pendingDirectStartBinding) row->pendingDirectEntryFrame += shift;
        if (row->hasZeroWorkCompletion) row->zeroWorkCompletionFrame += shift;
        if (row->scheduleTerminalChild != nullptr && !row->scheduleTerminalChild->naturalClipDeadline.Empty())
            row->scheduleTerminalChild->naturalClipDeadline.frame += shift;
        if (row->scheduleAggregate != nullptr)
            (void)row->scheduleAggregate->VisitChildren([&](auto& child) {
                if (!child.naturalClipDeadline.Empty()) child.naturalClipDeadline.frame += shift;
                return true;
            });
    }
    for (auto* row : rows)
        if (!RegisterSharedScheduleSourceCensus(engine, *row)) return Result::Refused;
    if (!VisitInitialScheduleAttempts(engine, root, [&](auto& attempt) {
            for (const auto& admission : attempt.initialSourceAdmissions)
                admission->entryFrame += shift;
            return true;
        }) || !CompletePrivateInitialNativePages(engine, root)) return Result::Refused;
    return Result::Filed;
}

bool CanTransferPrivateInitialNativeForest(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept {
    const auto serviceReady = [&](const harken::EnginePlayableServiceRow& row) noexcept {
        return engine.playablePartitions.PrivateCommitted(row.partition, row.identity) ||
            engine.playablePartitions.Published(row.partition, row.identity);
    };
    const auto attemptReady = [&](harken::EngineActionPlayScratch& attempt) noexcept {
        const auto& storage = attempt.storage;
        const auto* pending = engine.PreparedPendingVariableGroupFor(attempt.storage);
        harken::Engine::NativeBackingReturnPlan backing;
        if (attempt.row == nullptr || attempt.row->pendingImmediateEntry ||
            storage.phase != harken::EngineFrontierAttemptPhase::PrivateCommitted ||
            !CanResetImmediateActionPlayScratchUnchangedResources(&attempt) ||
            attempt.pendingScheduleOccurrence.generation != 0 || attempt.pendingScheduleOccurrencePrepared ||
            (storage.initialSelection.attemptGeneration != 0 && !storage.initialSelection.BoundFor(storage.generation)) ||
            (!storage.initialSelectionBatch.Empty() &&
             (!storage.musicSelection.enabled || storage.selectionProducer.Valid())) ||
            storage.musicSelection.HasPreparedTokens() || !storage.initialSelectionCensus.Empty() ||
            pending == nullptr || !pending->Empty() || !storage.originalPendingVariableProducer.ReclaimReady() ||
            !storage.ownerLedger.CanTransfer(storage.generation) ||
            !attempt.playableTreeExecutor.CanResetAfterPublishedOwnershipTransfer() ||
            !engine.PrepareNativeBackingReturn(attempt, &backing) || !serviceReady(*attempt.row) ||
            (storage.variableControlRollbackSnapshotCaptured &&
             (storage.variableControlRollbackStage != harken::EngineActionPlayStorage::VariableControlRollbackStage::ParentReleased ||
              storage.variableControlRollbackEdgeCount != 0)) ||
            !CanTransferFrontierQueueResponsibilities(engine, attempt) ||
            !CanReleaseInitialSourceAdmissionOwners(engine, attempt) ||
            attempt.actionResourceOwnerContext.groupSlicesCommitted > attempt.queueCommittedGroupSlices.size() ||
            attempt.variableControlInitialCommittedSliceCount > attempt.variableControlInitialCommittedSlices.size() ||
            attempt.frontierServiceCount > storage.frontierServices.size()) return false;
        for (std::uint32_t index = 0; index < attempt.frontierServiceCount; ++index) {
            const auto* row = engine.ResolvePlayableService(storage.frontierServices[index].service);
            if (row == nullptr || !serviceReady(*row)) return false;
        }
        if (attempt.frontierPrimary.Valid() &&
            !engine.timelinePool.CanReleaseCommittedScheduleGroupSliceOwnership(attempt.frontierPrimary)) return false;
        for (std::uint32_t index = 0; index < attempt.actionResourceOwnerContext.groupSlicesCommitted; ++index)
            if (!engine.timelinePool.CanReleaseCommittedScheduleGroupSliceOwnership(attempt.queueCommittedGroupSlices[index])) return false;
        for (std::uint32_t index = 0; index < attempt.variableControlInitialCommittedSliceCount; ++index)
            if (!engine.timelinePool.CanReleaseCommittedScheduleGroupSliceOwnership(attempt.variableControlInitialCommittedSlices[index])) return false;
        if (attempt.frontierOwnerBatchRegistered &&
            storage.initialSelection.preparation.mode == harken::EngineSelectionPreparationMode::Legacy) {
            if (attempt.selectionPlayCount > attempt.selectionOwnerContexts.size()) return false;
            for (std::uint32_t index = 0; index < attempt.selectionPlayCount; ++index) {
                const auto& owner = attempt.selectionOwnerContexts[index];
                if (!owner.committed || owner.table == nullptr || owner.token == nullptr ||
                    owner.table->CanFinalizeCommittedPlay(owner.token) != harken::SelectionMemoryStatusV1::Ok) return false;
                std::size_t matches = 0;
                if (!VisitNativeTransitionQueueResources(engine, root, [&](const auto& peer) noexcept {
                    if (peer.selectionPlayCount > peer.selectionOwnerContexts.size()) return false;
                    for (std::uint32_t other = 0; other < peer.selectionPlayCount; ++other)
                        matches += peer.selectionOwnerContexts[other].token == owner.token;
                    return true;
                }) || matches != 1) return false;
            }
        }
        if (attempt.frontierInitialChild.Valid()) {
            const auto* child = engine.ResolvePlayableService(attempt.frontierInitialChild);
            const auto* resource = attempt.frontierResourceService.Valid()
                ? engine.ResolvePlayableService(attempt.frontierResourceService) : child;
            // The resource inherits this native parent's non-immediate entry before forwarding.
            if (child == nullptr || resource == nullptr) return false;
        }
        return true;
    };
    if (!CanTransferScheduleChildResponsibilities(engine, root) ||
        !VisitNativeTransitionQueueResources(engine, root, attemptReady)) return false;
    // PublishPlayableServiceOwnership also publishes private descendants sharing this invocation.
    for (const auto& row : engine.playableServices)
        if (row.actionPrepared && row.parentService.Valid() && row.InvocationValid() &&
            row.invocation == root.row->invocation && row.invocationGeneration == root.row->invocationGeneration &&
            !serviceReady(row)) return false;
    return true;
}

bool FilePublishedInitialVariableControlServices(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept {
    return VisitInitialScheduleAttempts(engine, root, [&](auto& attempt) noexcept {
        return VisitInitialAttemptServices(engine, attempt, [&](auto& row) noexcept {
            if (row.variableControlInstance.Valid() && row.variableControlIndependentFrontier &&
                row.phase == harken::EnginePlayableStartPhase::AwaitingArmAck)
                row.phase = harken::EnginePlayableStartPhase::Filed;
            return true;
        });
    });
}

bool PublishPrivateInitialNativePlacement(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, bool transferOwnership) noexcept {
    if (InitialNativePlacementOwner(engine, root) != &root || root.row == nullptr ||
        !CanTransferPrivateInitialNativeForest(engine, root) ||
        !CanCommitInitialScheduleReadUses(engine, root) ||
        !CanPublishInitialScheduleFrontiers(engine, root)) return false;
    std::uint32_t count = 0;
    if (root.initialNativeSourcesPublished &&
        !VisitInitialScheduleAttempts(engine, root, [&](auto& attempt) noexcept {
            for (std::uint32_t index = 0; index < attempt.voiceStartCount; ++index) {
                auto& voice = attempt.voiceStarts[index];
                auto* arm = engine.timelineArms.Resolve(voice.arm);
                if (arm == nullptr || !arm->startBound || arm->frontierAdmission == nullptr ||
                    arm->frontierAdmissionLease == nullptr ||
                    count >= engine.initialRootArmPublicationInputs.size() ||
                    voice.arm.slot >= engine.initialFrontierArmPins.size()) return false;
                auto& reader = engine.initialFrontierArmPins[voice.arm.slot];
                if (!reader.pin.Valid() || !harken::Engine::SameOriginalSingleArm(reader.arm, voice.arm)) return false;
                auto& input = engine.initialRootArmPublicationInputs[count++];
                input = {};
                input.expected = voice.armPreparation;
                input.expected.startFrame = arm->startFrame;
                input.expected.armDeadline = arm->armDeadline;
                input.reader = &reader.pin;
                input.admission = arm->frontierAdmission;
                input.lease = arm->frontierAdmissionLease;
            }
            return true;
        })) return false;
    // The native group owns its ACK and Decision commit before its Sources publish.
    // All-resident first calls retain their installation-time grouped publication.
    if (root.initialNativeSourcesPublished) for (const bool commit : {false, true}) {
        if (!VisitInitialScheduleAttempts(engine, root, [&](auto& attempt) noexcept {
            return VisitInitialAttemptServices(engine, attempt, [&](auto& row) noexcept {
                if (!row.variableControlInstance.Valid() || !row.variableControlIndependentFrontier ||
                    row.phase != harken::EnginePlayableStartPhase::AwaitingArmAck) return true;
                bool ready = true, failed = false;
                const auto& entry = row.frontierLifetimeEntry.Valid() ? row.frontierLifetimeEntry : row.frontierEntry;
                for (const auto side : {harken::VariableControlSide::Discrete, harken::VariableControlSide::Continuous}) {
                    ServiceInitialVariableControlSideArms(engine, row, side, engine.mixer.BlocksRendered(),
                        false, entry, commit, false, ready, failed);
                    if (!ready || failed) return false;
                }
                return true;
            });
        })) return false;
    }
    PendingPrivateVcRootPublicationProof publication(engine);
    auto& arms = publication.arms;
    if (count != 0 && !engine.timelineArms.ProveBoundArmPublicationBatch(
            engine.initialRootArmPublicationInputs.data(), count,
            engine.initialRootArmPublicationRows.data(), engine.initialRootArmPublicationRows.size(), &arms)) return false;
    if (count != 0 && !VisitInitialScheduleAttempts(engine, root, [&](auto& attempt) noexcept {
            for (std::uint32_t index = 0; index < attempt.voiceStartCount; ++index) {
                const auto use = attempt.voiceStarts[index].initialVariableReadUse;
                if (use.Valid() && !engine.variables.CanBindFixedTimelineReadUseOnset(use, arms)) return false;
            }
            return true;
        })) return false;
    if (!VisitInitialScheduleAttempts(engine, root, [&](auto& attempt) noexcept {
            if (!attempt.frontierCoordinator.Valid()) return true;
            if (publication.activationCount >= engine.initialRootActivationPublicationProofs.size() ||
                !engine.decisions.ProveFrontierActivationPublication(attempt.frontierCoordinator,
                    attempt.frontierDescriptor.entry, engine.timelinePool,
                    &engine.initialRootActivationPublicationProofs[publication.activationCount])) return false;
            ++publication.activationCount;
            return true;
        })) return false;
    if (count != 0) (void)VisitInitialScheduleAttempts(engine, root, [&](auto& attempt) noexcept {
        for (std::uint32_t index = 0; index < attempt.voiceStartCount; ++index) {
            const auto use = attempt.voiceStarts[index].initialVariableReadUse;
            if (use.Valid()) engine.variables.ApplyFixedTimelineReadUseOnset(use, arms);
        }
        return true;
    });
    if (!CommitInitialScheduleReadUses(engine, root)) return false;
    if (!VisitInitialScheduleAttempts(engine, root, [&](auto& attempt) noexcept {
            return VisitInitialAttemptServices(engine, attempt, [&](auto& row) noexcept {
                PublishInitialQueuePrograms(row);
                row.pendingDirectStartBinding = false;
                row.pendingDirectEntryFrame = 0;
                return true;
            });
        })) return false;
    if (arms.Valid()) harken::TimelineArmTable::ApplyBoundArmPublicationBatch(arms);
    if (!FilePublishedInitialVariableControlServices(engine, root)) return false;
    root.storage.phase = harken::EngineFrontierAttemptPhase::Published;
    if (!PublishInitialScheduleFrontiers(engine, root,
            publication.activationCount) ||
        (transferOwnership && !TransferFrontierAttempt(engine, root))) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    if (transferOwnership) root.initialNativePlacementPending = false;
    return true;
}

bool IsScheduleSourceAnchorWrapper(const harken::EnginePlayableServiceRow& row) noexcept {
    return row.pendingDirectStartBinding && row.scheduleAggregate == nullptr &&
        (row.scheduleTerminalChild != nullptr || row.frontierChildService.Valid()) && row.ordinaryLifecycleOwned &&
        row.scheduleLeafCount == 0 && row.schedule.eventCount == 0 && !row.arm.Valid() &&
        row.renderHandle == 0 && !row.variableControlInstance.Valid() && !row.frontierEntry.Valid();
}

harken::EngineActionPlayScratch* FindPendingPrivateInitialNativeRoot(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept {
    if (!row.pendingDirectStartBinding) return nullptr;
    for (auto& attempt : engine.actionPlayScratch) {
        if (!attempt.initialNativePlacementPending || !attempt.initialNativeSourcesPublished ||
            !attempt.directExecution || attempt.row == nullptr ||
            (attempt.storage.phase != harken::EngineFrontierAttemptPhase::PrivateCommitted &&
             attempt.storage.phase != harken::EngineFrontierAttemptPhase::CancelPending) ||
            FindFrontierAttempt(engine, attempt.initialNativeForestOwner) != &attempt) continue;
        if (attempt.row->invocation == row.invocation &&
            attempt.row->invocationGeneration == row.invocationGeneration) return &attempt;
    }
    return nullptr;
}

harken::EngineActionPlayScratch* FindPendingScheduleAnchorAttempt(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept {
    const bool wrapper = IsScheduleSourceAnchorWrapper(row);
    if (!row.pendingDirectStartBinding || row.parentService.Valid() ||
        (!wrapper && (row.scheduleAggregate == nullptr || row.scheduleAggregate->committed))) return nullptr;
    for (auto& attempt : engine.actionPlayScratch)
        if (attempt.row == &row && attempt.directExecution &&
            (attempt.storage.phase == harken::EngineFrontierAttemptPhase::PrivateCommitted ||
             attempt.storage.phase == harken::EngineFrontierAttemptPhase::CancelPending) &&
            attempt.storage.scheduleChildren != nullptr &&
            (!wrapper || (!attempt.initialNativeForestOwner.Valid() && !attempt.initialForestPublication &&
                attempt.initialSourceAdmissions.empty()))) return &attempt;
    return nullptr;
}

bool HasPendingScheduleAnchorAncestor(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept {
    for (auto* ancestor = engine.ResolvePlayableService(row.parentService); ancestor != nullptr;
         ancestor = engine.ResolvePlayableService(ancestor->parentService))
        if (FindPendingScheduleAnchorAttempt(engine, *ancestor) != nullptr) return true;
    return false;
}

bool IsEmptyScheduleSourceMarker(const harken::EnginePlayableServiceRow& row) noexcept {
    return row.zeroWorkMarker && !row.pendingDirectStartBinding && row.scheduleAggregate == nullptr &&
        row.schedule.eventCount == 0 && !row.arm.Valid() && row.renderHandle == 0 &&
        !row.queueMode && !row.variableControlInstance.Valid();
}

bool RetirePendingScheduleAnchorSources(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept {
    bool settled = true;
    const bool valid = VisitInitialScheduleAttempts(engine, root, [&](auto& attempt) noexcept {
        if (attempt.row == nullptr) return false;
        if (IsEmptyScheduleSourceMarker(*attempt.row) || IsScheduleSourceAnchorWrapper(*attempt.row))
            return attempt.voiceStartCount == 0;
        if (!attempt.row->pendingDirectStartBinding) return false;
        for (std::uint32_t index = 0; index < attempt.voiceStartCount; ++index)
            settled = engine.RetireOriginalSinglePendingSource(attempt.voiceStarts[index]) && settled;
        return true;
    });
    return valid && settled;
}

bool CancelSourceStartLaneMembers(harken::Engine& engine, harken::EnginePlayableServiceRow& root,
    std::uint64_t onset) noexcept {
    bool settled = true;
    for (std::uint32_t cursor = 0; auto* row = engine.NextOccupiedPlayableService(&cursor);) {
        if (row->scheduleAggregate != nullptr ||
            (row != &root && !IsPlayableServiceDescendant(engine, *row, root))) continue;
        auto* bank = row->HasFeatureArrays() ? row->QueuePayload().queueCurrentProgramBank : nullptr;
        const auto count = bank != nullptr ? row->QueuePayload().queueCurrentPrograms.count : 1u;
        for (std::uint32_t index = 0; index < count; ++index) {
            const auto* program = bank != nullptr ? ResolveQueueCurrentProgram(*row, index) : &row->schedule;
            if (program == nullptr || program->events == nullptr || program->eventCount != 1u ||
                (onset != UINT64_MAX &&
                 harken::AnchoredFrame(program->entryAnchorFrame, program->events[0].frameOffsetFromEntry) != onset))
                continue;
            const auto arm = program->armToken;
            const auto render = (static_cast<std::uint64_t>(arm.renderGeneration) << 32) | arm.renderSlot;
            RequestPlayableArmCancellation(engine, arm);
            if (const auto* voice = engine.voices.Resolve(render); voice != nullptr &&
                (!voice->timelineGated || !engine.voices.CancelTimelineBinding(arm.renderSlot, arm.renderGeneration)))
                settled = false;
        }
    }
    return settled;
}

void ServiceSourceStartLanes(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    bool cancel) noexcept {
    for (auto it = row.sourceStartLanes.begin(); it != row.sourceStartLanes.end();) {
        auto& held = **it;
        harken::ImmediateLaneObservation observed{};
        if (!engine.immediateActionLane.Observe(held.lane, &observed)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return;
        }
        if (observed.missed || observed.protocolRefused || observed.arenaCapacityMissed) {
            row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
            row.controlReason = harken::PlayableControlReason::StartRefused;
            row.phase = harken::EnginePlayableStartPhase::Cancelling;
            row.pendingFutureCount = 0;
            if (!CancelSourceStartLaneMembers(engine, row, held.onset)) {
                ++it;
                continue;
            }
        }
        if (cancel || row.phase == harken::EnginePlayableStartPhase::Cancelling)
            (void)engine.immediateActionLane.Cancel(held.lane);
        if (!engine.immediateActionLane.Retire(held.lane, engine.mixer.BlocksRendered(), &held.original)) {
            ++it;
            continue;
        }
        // Only deferred sources borrow a separate source lifetime. A fixed
        // resident queue start is fully pinned by its lane and arm readers.
        if (held.sourceArm.Valid() && !engine.ReturnSourceStartLane(held.sourceArm, held.source)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return;
        }
        it = row.sourceStartLanes.erase(it);
    }
}

DirectPendingStartResult BindAcknowledgedDirectStart(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept {
    using Result = DirectPendingStartResult;
    constexpr auto capacity = harken::kMaxKnownScheduleLeaves;
    if (!row.sourceStartLanes.empty()) return Result::Waiting;
    auto* const aggregateAttempt = FindPendingScheduleAnchorAttempt(engine, row);
    const bool ordinaryStream = row.ordinaryLifecycleOwned &&
        row.root.kind == harken::PlayableKindV1::Container && row.usesCapturedVoice &&
        row.capturedVoice.Facts().streamed && row.activeLeafInstance != 0 && row.selectionCount != 0;
    const bool wrapper = aggregateAttempt != nullptr && IsScheduleSourceAnchorWrapper(row);
    // A one-shot scalar Queue has no timed successor or separate schedule.
    const bool scalarQueue = row.queueMode && row.queueNaturalEnd && !row.queueContinuationPrepared &&
        !row.queueTimingPending && !row.queueSignalOnlyNoOverlap && row.HasFeatureArrays() &&
        row.QueuePayload().queueCurrentScheduleLeafCount == 0 && row.activeLeafInstance != 0;
    const bool relativeSibling = row.InvocationValid() && row.Invocation().actionFiring != 0 &&
        row.scheduleAggregate == nullptr && row.usesCapturedVoice &&
        (row.root.kind == harken::PlayableKindV1::Sound || scalarQueue ||
         (row.ordinaryLifecycleOwned && row.activeLeafInstance != 0 && row.selectionCount != 0));
    if (!row.pendingDirectStartBinding || !row.InvocationValid() ||
        (row.Invocation().actionFiring != 0 && !relativeSibling) || row.parentService.Valid() ||
        (!wrapper && !relativeSibling && (row.queueMode || (row.ordinaryLifecycleOwned && !ordinaryStream))) ||
        row.variableControlInstance.Valid() ||
        (aggregateAttempt == nullptr && row.phase != harken::EnginePlayableStartPhase::AwaitingArmAck) ||
        engine.config.blockFrames == 0) return Result::Refused;
    const auto visitRows = [&](auto&& visitor) noexcept {
        if (aggregateAttempt == nullptr) return visitor(row);
        return VisitInitialScheduleAttempts(engine, *aggregateAttempt, [&](auto& attempt) noexcept {
            return attempt.row != nullptr && VisitInitialAttemptServices(engine, attempt, visitor);
        });
    };
    std::array<harken::ProgramView*, capacity> programs{};
    std::array<harken::EnginePlayableServiceRow*, capacity> owners{};
    std::array<harken::EnginePlayableMemberRecord*, capacity> members{};
    std::uint32_t count = 0;
    if (!visitRows([&](auto& owner) noexcept {
            if (owner.scheduleAggregate != nullptr) return !owner.scheduleAggregate->committed;
            if (IsEmptyScheduleSourceMarker(owner) || IsScheduleSourceAnchorWrapper(owner)) return true;
            const bool scalar = &owner == &row && scalarQueue && relativeSibling;
            if (!owner.pendingDirectStartBinding || (owner.queueMode && !scalar) || owner.variableControlInstance.Valid())
                return false;
            auto* bank = !scalar && owner.HasFeatureArrays() ? owner.QueuePayload().queueCurrentProgramBank : nullptr;
            const auto leaves = bank != nullptr ? owner.QueuePayload().queueCurrentPrograms.count : 1u;
            if (leaves == 0 || leaves > capacity - count || (bank != nullptr && bank->published)) return false;
            for (std::uint32_t index = 0; index < leaves; ++index) {
                programs[count] = bank != nullptr ? ResolveQueueCurrentProgram(owner, index) : &owner.schedule;
                owners[count] = &owner;
                members[count] = bank != nullptr ? engine.FindQueueProgramMember(bank, index) : nullptr;
                if (bank != nullptr && members[count] == nullptr) return false;
                ++count;
            }
            return true;
        }) || (count == 0 && aggregateAttempt == nullptr)) return Result::Refused;
    std::array<harken::EngineTimelineVoiceInstallIdentity, capacity> installations{};
    const auto completed = engine.mixer.BlocksRendered();
    bool waiting = false;
    for (std::uint32_t index = 0; index < count; ++index) {
        auto* const program = programs[index];
        if (program == nullptr || program->events == nullptr || program->eventCount != 1 ||
            program->events[0].frameOffsetFromEntry < 0 ||
            engine.timelinePool.HasProgramReference(program->runtimeProgram) ||
            engine.timelinePlanner.HasProgramReference(program->runtimeProgram)) return Result::Refused;
        harken::TimelineArmObservation observed{};
        const auto arm = program->armToken;
        const auto* native = engine.timelineArms.Resolve(arm);
        const auto render = (static_cast<std::uint64_t>(arm.renderGeneration) << 32) | arm.renderSlot;
        if (native == nullptr || !native->pendingImmediateStart || native->startBound ||
            native->parentGroup.Valid() || native->startFrame != 0 || native->armDeadline != 0 ||
            !engine.timelineArms.Observe(arm, &observed) ||
            !engine.CaptureTimelineVoiceInstallIdentity(render, &installations[index]) ||
            !harken::OriginalSourceSubmissionRegistry::SameToken(installations[index].startArm, arm) ||
            installations[index].rootInstance != owners[index]->rootInstance)
            return Result::Refused;
        const auto media = engine.CapturedTimelineStreamStartStatus(installations[index]);
        if (media == harken::VariableReadCutStatus::Failed) return Result::Refused;
        waiting = waiting || media == harken::VariableReadCutStatus::Waiting;
        if (observed.state == harken::ArmState::PendingApply) waiting = true;
        else if (observed.state != harken::ArmState::Armed || observed.armedCompletionSequence == 0)
            return Result::Refused;
        // Apply can acknowledge a Source before the callback publishes its
        // completed sequence. Keep the same arm until that block has returned.
        else if (observed.armedCompletionSequence > completed) waiting = true;
    }
    if (waiting) return Result::Waiting;
    const auto block = engine.config.blockFrames;
    const auto configuredLead = std::max<std::uint64_t>(1u, engine.timelinePool.PublishLeadQuanta());
    std::uint64_t requiredRunway = 1u;
    bool hasFutureSourceCohorts = false;
    if (aggregateAttempt != nullptr) {
        // Honor Source preparation admission and the normal installation runway, including a retained anchor.
        const auto sourceLead = std::max<std::uint64_t>(configuredLead, 3u);
        if (!visitRows([&](const auto& owner) noexcept {
                if (owner.scheduleAggregate == nullptr) return true;
                hasFutureSourceCohorts = hasFutureSourceCohorts || !owner.scheduleAggregate->sourceCohorts.empty();
                for (const auto& cohort : owner.scheduleAggregate->sourceCohorts) {
                    const auto offsetQuanta = cohort->onsetOffset / block;
                    if (!cohort->retired && !cohort->cancelling && offsetQuanta < sourceLead)
                        requiredRunway = std::max(requiredRunway, sourceLead - offsetQuanta);
                }
                return true;
            })) return Result::Refused;
    }
    const auto lead = std::max(configuredLead, requiredRunway);
    if (completed > UINT64_MAX - lead || completed + lead > UINT64_MAX / block) return Result::Refused;
    std::uint64_t originalFirst = count == 0 ? row.pendingDirectEntryFrame : UINT64_MAX;
    for (std::uint32_t index = 0; index < count; ++index)
        originalFirst = std::min(originalFirst, installations[index].onsetFrame);
    const auto safeFirst = std::max(engine.timelinePool.PublishCutoffFrame(), (completed + requiredRunway) * block);
    const auto anchor = !relativeSibling && originalFirst >= safeFirst ? row.pendingDirectEntryFrame :
        std::max({row.pendingDirectEntryFrame, engine.timelinePool.PublishCutoffFrame(), (completed + lead) * block});
    const auto shift = anchor - row.pendingDirectEntryFrame;
    const auto canShift = [shift](std::uint64_t frame) noexcept { return frame <= UINT64_MAX - shift; };
    if (!visitRows([&](const auto& owner) noexcept {
            if (!canShift(owner.startFrame) || !canShift(owner.schedule.entryAnchorFrame) ||
                (owner.hasZeroWorkCompletion && !canShift(owner.zeroWorkCompletionFrame))) return false;
            const auto* bank = owner.HasFeatureArrays() ? owner.QueuePayload().queueCurrentProgramBank : nullptr;
            if (bank != nullptr) {
                if (bank->aggregateCount > bank->aggregateSchedules.size()) return false;
                for (std::uint32_t index = 0; index < bank->aggregateCount; ++index)
                    if (!canShift(bank->aggregateSchedules[index].entryAnchorFrame)) return false;
            }
            if (owner.scheduleTerminalChild != nullptr && !owner.scheduleTerminalChild->naturalClipDeadline.Empty() &&
                !canShift(owner.scheduleTerminalChild->naturalClipDeadline.frame)) return false;
            return owner.scheduleAggregate == nullptr || owner.scheduleAggregate->VisitChildren([&](const auto& child) noexcept {
                return child.naturalClipDeadline.Empty() || canShift(child.naturalClipDeadline.frame);
            });
        })) return Result::Refused;
    std::array<harken::TimelineArmTable::PrivatePendingImmediateArmInput, capacity> armInputs{};
    std::array<harken::TimelineArmTable::Row*, capacity> reservedRows{};
    std::array<harken::TimelineArmReaderPin, capacity> readers{};
    for (std::uint32_t index = 0; index < count; ++index) {
        const auto& program = *programs[index];
        const auto offset = static_cast<std::uint64_t>(program.events[0].frameOffsetFromEntry);
        const auto& installation = installations[index];
        const auto* member = members[index];
        if (!canShift(program.entryAnchorFrame) || !canShift(installation.onsetFrame) ||
            offset > UINT64_MAX - (program.entryAnchorFrame + shift) ||
            installation.onsetFrame != program.entryAnchorFrame + offset ||
            (member != nullptr && !canShift(member->startFrame)) ||
            (installation.pendingAuthoredDurationFrames != UINT64_MAX &&
             installation.pendingAuthoredDurationFrames > UINT64_MAX - (installation.onsetFrame + shift)))
            return Result::Refused;
        const auto due = installation.onsetFrame + shift;
        armInputs[index] = {program.armToken, due, due / block * block, &readers[index], nullptr, nullptr};
    }
    if (aggregateAttempt != nullptr &&
        (!CanTransferScheduleChildResponsibilities(engine, *aggregateAttempt) ||
         !CanCommitInitialScheduleReadUses(engine, *aggregateAttempt) ||
         !CanPublishInitialScheduleFrontiers(engine, *aggregateAttempt))) return Result::Refused;
    harken::TimelineArmTable::PrivatePendingImmediateArmProof arms;
    if (count != 0 && !engine.timelineArms.ProvePrivatePendingImmediateArmBatch(armInputs.data(), count,
            reservedRows.data(), reservedRows.size(), &arms)) return Result::Waiting;
    for (std::uint32_t index = 0; index < count; ++index) {
        const auto use = installations[index].initialVariableReadUse;
        if (use.Valid() && !engine.variables.CanBindFixedTimelineReadUseOnset(use, arms)) return Result::Refused;
    }

    // Only private placement changes. Original Source bodies and captured values remain fixed.
    for (std::uint32_t index = 0; index < count; ++index) programs[index]->entryAnchorFrame += shift;
    std::array<harken::ScheduledEventInput, capacity> events{};
    std::array<harken::TransactionRequest, capacity> requests{};
    std::array<harken::PreparedDeferredPost, capacity> deferred{};
    std::array<bool, capacity> laneOwned{};
    std::uint32_t eventCount = 0;
    std::uint32_t deferredCount = 0;
    bool hasCommittedDeferred = false;
    harken::PreparedTransactionBatch transactions;
    const auto withdraw = [&]() noexcept {
        bool clean = true;
        ServiceSourceStartLanes(engine, row, true);
        if (transactions.Valid()) clean = engine.timelinePool.CancelPreparedTransactionBatch(&transactions);
        while (deferredCount != 0) {
            auto& post = deferred[--deferredCount];
            if (post.Valid()) clean = engine.timelinePlanner.AbandonPreparedDeferredPlay(&post) && clean;
        }
        if (!hasCommittedDeferred)
            for (std::uint32_t index = 0; index < count; ++index) programs[index]->entryAnchorFrame -= shift;
        if (!clean) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return clean;
    };
    for (std::uint32_t leader = 0; leader < count; ++leader) {
        if (laneOwned[leader]) continue;
        if (!installations[leader].streamed) continue;
        const auto due = installations[leader].onsetFrame + shift;
        std::array<harken::ImmediateLaneEvent, capacity> cohort{};
        std::uint32_t cohortCount = 0;
        for (std::uint32_t index = 0; index < count; ++index) {
            if (installations[index].onsetFrame + shift != due) continue;
            const auto& program = *programs[index];
            const auto& source = program.events[0];
            auto& lane = cohort[cohortCount++];
            lane.timeDomain = harken::ImmediateLaneTimeDomain::FixedAbsoluteFrame;
            lane.fixedFrame = due;
            lane.armProgramGeneration = program.runtimeProgram.programGeneration;
            auto& event = lane.event;
            event.executeFrame = due;
            event.logicCommitSequence = source.logicCommitSequence;
            event.executionOrdinal = source.executionOrdinal;
            event.eventIndex = source.eventIndex;
            event.transactionOrdinal = source.transactionOrdinal;
            event.subeventPhase = source.subeventPhase;
            event.payload = source.payload;
            event.authoredFadeOutCandidate = source.authoredFadeOutCandidate;
            event.armToken = source.armToken;
            event.frontier = source.frontier;
            event.transactionId = program.transactionId;
            event.program = program.runtimeProgram;
            event.ownerInstanceHandle = program.ownerInstance;
            event.ownerInstanceScheduleEpoch = program.ownerInstanceScheduleEpoch;
            event.frozenTxnValid = true;
            laneOwned[index] = true;
        }
        try {
            row.sourceStartLanes.push_back(std::make_unique<harken::EngineSourceStartLane>());
        } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); (void)withdraw(); return Result::Refused; }
        auto& held = *row.sourceStartLanes.back();
        held.sourceArm = programs[leader]->armToken;
        held.onset = due;
        if (!engine.BorrowSourceStartLane(held.sourceArm, &held.source)) {
            row.sourceStartLanes.pop_back();
            (void)withdraw(); return Result::Refused;
        }
        if (!engine.immediateActionLane.Reserve(row.rootInstance, {cohortCount, 0, 0, 1},
                &held.lane, &held.original)) {
            (void)engine.ReturnSourceStartLane(held.sourceArm, held.source);
            row.sourceStartLanes.pop_back();
            (void)withdraw(); return Result::Refused;
        }
        if (!engine.immediateActionLane.Prepare(held.lane, cohort.data(), cohortCount) ||
            !engine.immediateActionLane.TryPlaceExactPrivate(held.lane, due)) {
            (void)withdraw(); return Result::Refused;
        }
    }
    for (std::uint32_t index = 0; index < count; ++index) {
        if (laneOwned[index]) continue;
        const auto& program = *programs[index];
        const auto& source = program.events[0];
        const auto due = program.entryAnchorFrame + static_cast<std::uint64_t>(source.frameOffsetFromEntry);
        if (due >= engine.timelinePool.WindowEndFrame()) {
            harken::PostInput input{};
            input.currentFrame = anchor;
            input.transportEpoch = engine.timelinePool.Epoch();
            input.logicCommitSequence = row.ticket;
            if (engine.timelinePlanner.PrepareDeferredPlay(program, input, &deferred[deferredCount]).status !=
                    harken::PostStatus::Deferred) {
                (void)withdraw(); return Result::Refused;
            }
            ++deferredCount;
            continue;
        }
        auto& event = events[eventCount];
        event.executeFrame = due;
        event.logicCommitSequence = source.logicCommitSequence;
        event.executionOrdinal = source.executionOrdinal;
        event.eventIndex = source.eventIndex;
        event.transactionOrdinal = source.transactionOrdinal;
        event.subeventPhase = source.subeventPhase;
        event.payload = source.payload;
        event.authoredFadeOutCandidate = source.authoredFadeOutCandidate;
        event.armToken = source.armToken;
        auto& request = requests[eventCount++];
        request.transactionId = program.transactionId;
        request.transportEpoch = engine.timelinePool.Epoch();
        request.ownerInstanceHandle = program.ownerInstance;
        request.ownerInstanceScheduleEpoch = program.ownerInstanceScheduleEpoch;
        request.occurrence = program.occurrence;
        request.program = program.runtimeProgram;
        request.armToken = program.armToken;
        request.events = &event;
        request.eventCount = 1;
    }
    if (eventCount != 0 && engine.timelinePool.PrepareTransactionBatch(requests.data(), eventCount,
            engine.timelinePool.PublishCutoffFrame(), &transactions) != harken::ReserveRefusal::None) {
        (void)withdraw(); return Result::Refused;
    }
    const auto fresh = engine.mixer.BlocksRendered();
    if (fresh > UINT64_MAX - lead || fresh + lead > UINT64_MAX / block) {
        (void)withdraw(); return Result::Refused;
    }
    if (originalFirst + shift < std::max(engine.timelinePool.PublishCutoffFrame(), (fresh + 1u) * block)) {
        // A slow private preparation can retry without rereading variables or reinstalling a Source.
        return withdraw() ? Result::Waiting : Result::Refused;
    }
    if (eventCount != 0 && !engine.timelinePool.CommitPreparedTransactionBatch(&transactions, row.ticket, true)) {
        (void)withdraw(); return Result::Refused;
    }
    for (std::uint32_t index = 0; index < deferredCount; ++index) {
        if (!engine.timelinePlanner.CommitPreparedDeferredPlay(&deferred[index])) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            (void)withdraw(); return Result::Refused;
        }
        hasCommittedDeferred = true;
    }
    deferredCount = 0;
    (void)visitRows([&](auto& owner) noexcept {
        owner.startFrame += shift;
        auto* bank = owner.HasFeatureArrays() ? owner.QueuePayload().queueCurrentProgramBank : nullptr;
        if ((bank != nullptr && !scalarQueue) || owner.scheduleAggregate != nullptr)
            owner.schedule.entryAnchorFrame += shift;
        if (bank != nullptr)
            for (std::uint32_t index = 0; index < bank->aggregateCount; ++index)
                bank->aggregateSchedules[index].entryAnchorFrame += shift;
        if (owner.hasZeroWorkCompletion) owner.zeroWorkCompletionFrame += shift;
        if (owner.scheduleAggregate != nullptr)
            owner.scheduleAggregate->VisitChildren([&](auto& child) noexcept {
                if (!child.naturalClipDeadline.Empty()) child.naturalClipDeadline.frame += shift;
                return true;
            });
        if (owner.scheduleTerminalChild != nullptr && !owner.scheduleTerminalChild->naturalClipDeadline.Empty())
            owner.scheduleTerminalChild->naturalClipDeadline.frame += shift;
        const bool sourceWrapper = IsScheduleSourceAnchorWrapper(owner);
        PublishInitialQueuePrograms(owner);
        owner.pendingDirectStartBinding = false;
        owner.pendingDirectEntryFrame = 0;
        if (owner.scheduleAggregate == nullptr && !sourceWrapper) owner.phase = harken::EnginePlayableStartPhase::Filed;
        return true;
    });
    for (std::uint32_t index = 0; index < count; ++index) {
        if (members[index] != nullptr) members[index]->startFrame += shift;
        engine.timelineVoiceInstallIdentities[armInputs[index].arm.renderSlot].onsetFrame += shift;
    }
    if (!visitRows([&](auto& owner) noexcept { return RegisterSharedScheduleSourceCensus(engine, owner); }))
        return Result::Refused;
    for (std::uint32_t index = 0; index < count; ++index) {
        const auto use = installations[index].initialVariableReadUse;
        if (use.Valid()) engine.variables.ApplyFixedTimelineReadUseOnset(use, arms);
    }
    if (count != 0) engine.timelineArms.ApplyPrivatePendingImmediateArmBatch(arms);
    bool released = true;
    for (const auto& held : row.sourceStartLanes)
        released = engine.immediateActionLane.PinArms(held->lane, engine.timelineArms) && released;
    for (std::uint32_t index = 0; index < count; ++index)
        released = readers[index].Release(engine.mixer.BlocksRendered()) && released;
    if (released && aggregateAttempt != nullptr)
        released = CommitInitialScheduleReadUses(engine, *aggregateAttempt);
    bool transferred = false;
    if (released && aggregateAttempt != nullptr && hasFutureSourceCohorts) {
        // The committed services own the final anchor before any initial Start
        // can reach audio. Near-future Sources can now use their fixed deadlines.
        aggregateAttempt->storage.phase = harken::EngineFrontierAttemptPhase::Published;
        transferred = released = PublishInitialScheduleFrontiers(engine, *aggregateAttempt) &&
            TransferFrontierAttempt(engine, *aggregateAttempt);
        if (released) {
            for (std::uint32_t cursor = 0; auto* service = engine.NextOccupiedPlayableService(&cursor);)
                if (service->scheduleAggregate != nullptr &&
                    !service->scheduleSourceSyncOwner.Valid() &&
                    (service == &row || IsPlayableServiceDescendant(engine, *service, row)))
                    (void)ServiceScheduleSourceCohorts(engine, *service, false, nullptr);
        }
    }
    for (const auto& held : row.sourceStartLanes) {
        released = engine.immediateActionLane.Publish(held->lane) && released;
#if defined(HARKEN_TEST_PACK_RESOURCE_OBSERVATION)
        if (released) harken::detail::ObserveDirectStartPublicationForTest(engine, row);
#endif
    }
    if (transactions.Valid()) released = engine.timelinePool.ReleasePreparedTransactionPublication(&transactions) && released;
    if (!released) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    if (released && aggregateAttempt != nullptr && !transferred) {
        aggregateAttempt->storage.phase = harken::EngineFrontierAttemptPhase::Published;
        released = PublishInitialScheduleFrontiers(engine, *aggregateAttempt) &&
            TransferFrontierAttempt(engine, *aggregateAttempt);
        if (!released) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    }
    return released ? Result::Filed : Result::Refused;
}

} // namespace harken_api
