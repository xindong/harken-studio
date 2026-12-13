#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../Engine.h"
#include "../playback/ChildHandoff.h"
#include "../container/RandomSequencePlayback.h"
#include "../BusBindingSourceStamp.h"
#include "../CallbackByteSource.h"
#include "../EngineNativeBackingEnvelope.h"
#include <map>
#include <optional>
#include "../RealDeviceInitStage.h"
#include "../ActionAdmission.h"
#include "../PackVariablePublication.h"
#include "../MonitorSeam.h"
#include "../MonitorRequestObservation.h"
#include "../RemoteSeam.h"
#include "../PlayableRuntime.h"
#include "../TopologySlotPlan.h"
#include "../HarkenApiInternal.h"
#include "../TimelineCapacityOverrideForTest.h"
#include "../PrivateVcPageCohortFaultForTest.h"
#include "harken/core/ClockKernel.h"
#include "harken/core/CurrentWorldArtifact.h"
#include "harken/core/CurrentWorldCodec.h"
#include "harken/core/detail/CurrentWorldValidation.h"
#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/AllocGuard.h"
#include "harken/core/MediaContentRevision.h"
#include "harken/core/PcmRegistration.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/core/TimelineRuntimeInstall.h"
#include "harken/core/VariableControlGrid.h"
#include "harken/abi/TimelineStopContract.h"
#include "harken/core/MonitorLifecycleSink.h"
#include "harken/core/Utf8Path.h"
#include "harken/core/MonitorLifecycleSink.h"
#include "harken/media/PackFormat.h"
#include "harken/media/PackLogicImage.h"
#include "harken/media/ExternalMediaRoot.h"
#include "../ResidentPackDirectory.h"
#include "../TraceRuntimeMediaSource.h"
#include "harken/media/CanonicalAttenuationFingerprint.h"
#include "harken/core/PackComposition.h"
#include "harken/core/PlayablePropertyRuntime.h"
#include "harken/BusDefinitionFingerprintValue.h"
#include "harken/render/DynamicRoute.h"
#include "harken/render/BusActivityPlan.h"
#include "harken/core/ResamplerAdvance.h"
#include "harken/core/PackReadinessContract.h"
#include "harken/render/BuiltinEffects.h"
#include "harken/render/EffectRegistry.h"
#include "harken/dsp/GainRamp.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include "harken/core/StreamServiceWake.h"
#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>
#include <map>

#include "OrdinarySuccessor.h"
#include "QueueContinuation.h"
#include "../playback/PlaybackOperations.h"
#include "../playback/PlaybackTemplates.h"
#include "../playback/PlaybackTypes.h"

namespace harken_api {

bool BuildOrdinarySuccessorPath(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, const std::uint32_t* ordinals,
    const harken::SelectionPathNodeV1* nodes, std::uint32_t count,
    OrdinarySuccessorPath& out) noexcept {
    if (count > out.ordinals.size() || (count != 0 && (ordinals == nullptr || nodes == nullptr))) return false;
    out = {};
    out.root = row.root;
    std::uint32_t begin = 0;
    const auto* branch = &row;
    for (std::size_t depth = 0; branch->parentService.Valid(); ++depth) {
        if (depth >= engine.playableServices.size()) return false;
        auto* parent = engine.ResolvePlayableService(branch->parentService);
        if (parent == nullptr || parent->invocation != row.invocation ||
            parent->invocationGeneration != row.invocationGeneration) return false;
        const auto* edge = FindDirectScheduleAggregateChild(*parent, branch->ownerInstance, branch->ownerEpoch);
        // Only an authored placement supplies a new property prefix.
        // A retained outgoing branch still uses its original selection path.
        if (edge != nullptr && edge->properties.propertyRoot.stableId != VnObjectId{} &&
            edge->content.kind == harken::PlayableKindV1::Container) {
            std::uint32_t index = 0;
            while (index < row.containerInstanceCount && row.containerInstances[index] != branch->ownerInstance) ++index;
            if (index < row.containerInstanceCount) {
                const auto view = engine.playableInstances.Classify(branch->ownerInstance);
                if (index > count || index >= row.selectionCount || !view.live || view.scheduleEpoch != branch->ownerEpoch ||
                    row.selectionPath[index].kind != harken::PlayableKindV1::Container ||
                    row.selectionPath[index].objectId != edge->content.stableId) return false;
                const auto& prefix = edge->properties;
                if (prefix.ordinals.size() != prefix.trackIds.size() ||
                    prefix.ordinals.size() != prefix.typedPrefix.size() ||
                    prefix.ordinals.size() > out.ordinals.size() - (count - index)) return false;
                out.root = prefix.propertyRoot;
                out.count = static_cast<std::uint32_t>(prefix.ordinals.size());
                std::copy(prefix.ordinals.begin(), prefix.ordinals.end(), out.ordinals.begin());
                std::copy(prefix.trackIds.begin(), prefix.trackIds.end(), out.tracks.begin());
                std::copy(prefix.typedPrefix.begin(), prefix.typedPrefix.end(), out.nodes.begin());
                out.seed = branch->selectionSeedProbe.captured ? &branch->selectionSeedProbe : nullptr;
                begin = index;
                break;
            }
        }
        branch = parent;
    }
    if (count != begin) {
        std::copy_n(ordinals + begin, count - begin, out.ordinals.begin() + out.count);
        std::copy_n(nodes + begin, count - begin, out.nodes.begin() + out.count);
    }
    out.count += count - begin;
    return true;
}

std::uint32_t ReadPlayableLoopCount(
    const harken::PlayableWorldViewV1& world,
    VnObjectId stableId) noexcept {
    using PropertyId = harken::playableproperties::PlayablePropertyIdV1;
    const std::size_t slot =
        static_cast<std::size_t>(PropertyId::LoopCount) - 1u;
    for (std::uint32_t index = 0; index < world.propertyCount; ++index) {
        const harken::PlayablePropertyProgramViewV1& row =
            world.properties[index];
        if (row.stableId != stableId) {
            continue;
        }
        if ((row.payload.presentMask & (UINT64_C(1) << slot)) == 0) {
            return 1u;
        }
        return static_cast<std::uint32_t>(row.payload.values[slot].bits);
    }
    return 1u;
}

std::uint32_t ReadPlayableLoopCount(
    const harken::PackPlaybackView& world,
    VnObjectId stableId, harken::playableproperties::ContentPropertyKindV1 kind) noexcept {
    using PropertyId = harken::playableproperties::PlayablePropertyIdV1;
    const std::size_t slot =
        static_cast<std::size_t>(PropertyId::LoopCount) - 1u;
    const auto* row = world.ResolveProperty(
        kind, stableId);
    if (row == nullptr ||
        (row->payload.presentMask & (UINT64_C(1) << slot)) == 0) {
        return 1u;
    }
    return static_cast<std::uint32_t>(row->payload.values[slot].bits);
}

const harken::PlayableWorldViewV1* ContainerLoopWorld(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept {
    if (row.containerLoopAuthorityKind ==
        harken::PlayableExecutionAuthorityKind::Pack) {
        return nullptr;
    }
    if (row.containerLoopAuthorityKind ==
        harken::PlayableExecutionAuthorityKind::CurrentWorld) {
        const harken::PlayableWorldViewV1 current =
            engine.variables.CurrentPlayableWorld();
        if (current.generation != row.Invocation().worldGeneration) {
            return nullptr;
        }
        row.ContainerLoopWorld() = current;
    }
    if (row.ContainerLoopWorld().generation != row.Invocation().worldGeneration) {
        return nullptr;
    }
    return &row.ContainerLoopWorld();
}

enum class ContainerLoopSuccessorStatus : std::uint8_t {
    Started,
    Deferred,
    Invalidated,
    Refused,
    RetryAtFrame,
    NaturalEnd,
};

void ClearOrdinaryCurrentProgram(harken::EnginePlayableServiceRow& row) noexcept {
    // Published storage remains alive until its actual readers have returned.
    if (row.HasFeatureArrays()) {
        row.QueuePayload().queueCurrentProgramBank = nullptr;
        row.QueuePayload().queueCurrentPrograms = {};
        row.QueuePayload().queueCurrentScheduleBase = 0;
        row.QueuePayload().queueCurrentScheduleLeafCount = 0;
    }
    row.scheduleStorageBase = 0;
    row.scheduleLeafCount = 0;
    row.capturedVoice = {};
    row.usesCapturedVoice = false;
    row.leaf = {};
    row.arm = {};
    row.renderHandle = 0;
    row.releaseObserver = {};
    row.payload = {};
    row.event = {};
    row.runtimeProgram = {};
    row.schedule = {};
}

// Allow for the control update period in addition to the page publication lead.
std::uint64_t ControlPreparationLimit(const harken::Engine& engine) noexcept {
    const auto earliest = QueueEarliestContinuationFrame(engine);
    const auto block = static_cast<std::uint64_t>(engine.config.blockFrames);
    const auto runway = engine.controlUpdateQuanta > 1 ? (2 * engine.controlUpdateQuanta + 1) * block : block;
    return std::min(engine.timelinePool.WindowEndFrame(), earliest > UINT64_MAX - runway ? UINT64_MAX : earliest + runway);
}

std::uint64_t OrdinaryLoopPreparationLimit(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& parent) noexcept {
    const auto earliest = QueueEarliestContinuationFrame(engine);
    const auto block = static_cast<std::uint64_t>(engine.config.blockFrames);
    auto runway = engine.controlUpdateQuanta > 1 ? 2 * engine.controlUpdateQuanta * block : block;
    const auto* outer = engine.ResolvePlayableService(parent.parentService);
    if ((!parent.parentService.Valid() || (outer && IsOrdinaryContainerStart(*outer))) &&
        (IsOrdinaryContainerStart(parent) ||
        (parent.scheduleAggregate != nullptr && parent.scheduleAggregate->ordinary != nullptr))) {
        // Cover the control update period before the regular page publication lead.
        runway = std::max(runway, static_cast<std::uint64_t>(engine.config.mixRate.SampleRate() / 50u) + block);
    }
    const auto limit = std::min(engine.timelinePool.WindowEndFrame(),
        earliest > UINT64_MAX - runway ? UINT64_MAX : earliest + runway);
    if (engine.authoredStopRootPrefixCount != 0 &&
        FindAuthoredStopOperation(engine, parent.rootInstance) != UINT32_MAX) return limit;
    auto start = parent.startFrame;
    if (parent.scheduleAggregate && parent.scheduleAggregate->ordinary) {
        const auto& batches = parent.scheduleAggregate->ordinary->batches;
        if (!batches.empty() && !batches.back()->children.empty() &&
            &batches.back()->children.back() == parent.scheduleAggregate->ordinary->tail)
            start += std::min(UINT64_MAX - start, batches.back()->children.back().startOffsetFrames);
    }
    if (parent.ordinaryChildHandoff && !parent.ordinaryChildHandoff->published.empty()) {
        const auto* tail = engine.ResolvePlayableService(parent.ordinaryChildHandoff->published.back());
        if (tail) start = tail->startFrame;
    }
    return std::max(limit, HandoffPreparationLimit(engine, start));
}

// Leaves a streamed start its preparation lead. The lead is bounded to half of
// the remaining timeline window so a boundary at or after it stays publishable;
// a stream that is still not ready there is refused without moving the source.
std::uint64_t StreamPreparationFloor(harken::Engine& engine, std::uint64_t floor) noexcept {
    std::uint64_t horizon = 0;
    if (!ScheduleSourcePreparationHorizon(engine, &horizon) || horizon <= floor) return floor;
    const auto windowEnd = engine.timelinePool.WindowEndFrame();
    const auto reachable = windowEnd > floor ? floor + (windowEnd - floor) / 2u : floor;
    return std::max(floor, std::min(horizon, reachable));
}

// A loop successor has no authored boundary, so a streamed one starts after its
// preparation lead instead of being refused at the earliest frame.
bool DeferContainerLoopSuccessorForStream(harken::Engine& engine, bool streamed,
    std::uint64_t continuationFrame, std::uint64_t* retryFrame) noexcept {
    if (!streamed) return false;
    const auto floor = StreamPreparationFloor(engine, continuationFrame);
    if (floor <= continuationFrame) return false;
    *retryFrame = floor;
    return true;
}

ContainerLoopSuccessorStatus ReserveOrdinaryNativeChild(harken::Engine&, harken::EnginePlayableServiceRow&,
    const harken::PlayableRefV1&, const OrdinarySuccessorPath&, std::uint64_t,
    const harken::SelectionPlayRequestV1&, std::uint32_t, harken::PlayableInstanceHandle, std::uint64_t) noexcept;

bool PublishPendingOrdinaryChild(harken::Engine&, harken::EnginePlayableServiceRow&, std::uint64_t*) noexcept;

ContainerLoopSuccessorStatus StartContainerLoopSuccessorAttempt(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::OrdinaryContainerNavigationNode& frame,
    std::uint64_t continuationFrame,
    std::uint64_t* retryFrame,
    harken::LogicCommitSequence* deferredTicket, harken::EnginePreparedLoopSound* preparedFuture = nullptr,
    std::uint32_t aheadOffset = 1u, bool nativeBoundary = false) noexcept {
    const bool prepareAhead = preparedFuture != nullptr;
    if (retryFrame == nullptr || deferredTicket == nullptr) {
        return ContainerLoopSuccessorStatus::Refused;
    }
    *retryFrame = 0;
    std::uint64_t clipProbeDuration = UINT64_MAX;
    const auto clipProbe = LimitInheritedNaturalClipDuration(engine, &row, row.ownerInstance,
        continuationFrame, &clipProbeDuration);
    if (clipProbe == harken::NaturalClipStartStatus::Invalid) return ContainerLoopSuccessorStatus::Invalidated;
    if (clipProbe == harken::NaturalClipStartStatus::Ended) return ContainerLoopSuccessorStatus::NaturalEnd;
    ServiceOrdinaryRetiringSources(engine);
    const bool logicalOnlyOutgoing =
        row.scheduleLeafCount == 0 &&
        row.renderHandle == 0 && !row.arm.Valid() &&
        !row.releaseObserver.Valid();
    harken::ContainerPlaybackRow ownerPlayback{};
    if (!engine.containerPlayback.Capture(frame.instance, &ownerPlayback)) {
        return ContainerLoopSuccessorStatus::Invalidated;
    }
    OrdinaryRetirementReservation retiring{engine};
    const auto* outgoingService = engine.ResolvePlayableService(row.frontierChildService);
    const bool childAlreadyRetired = row.frontierChildService.Valid() && row.activeLeafInstance == 0 &&
        (!engine.playableInstances.Classify(row.frontierChildService.owner).live ||
         (outgoingService != nullptr &&
          outgoingService->controlLifecycle == harken::PlayableControlLifecycle::LogicalComplete &&
          outgoingService->controlReason == harken::PlayableControlReason::Natural)) &&
        ownerPlayback.lastConsumedChild == row.frontierChildService.owner &&
        ownerPlayback.lastConsumedChildEpoch == row.frontierChildService.epoch &&
        ownerPlayback.lastConsumedOutcomeOrdinal != 0 && ownerPlayback.activeChild == 0;
    if (!prepareAhead && !childAlreadyRetired && !retiring.Prepare(row, OrdinaryOutgoingSubtree(engine, row, frame.instance))) {
        return ContainerLoopSuccessorStatus::Deferred;
    }
    const bool packAuthority =
        row.containerLoopAuthorityKind ==
        harken::PlayableExecutionAuthorityKind::Pack;
    const harken::PlayableWorldViewV1* world =
        packAuthority ? nullptr : ContainerLoopWorld(engine, row);
    if ((!packAuthority && world == nullptr) ||
        (packAuthority &&
         (row.Invocation().packLease.leaseToken == 0 ||
          row.Invocation().packLease.compositeGeneration != row.Invocation().worldGeneration ||
          engine.packComposition.ValidateLease(row.Invocation().packLease) != VN_OK ||
          row.Invocation().packPlaybackView.CompositeGeneration() != row.Invocation().worldGeneration))) {
        return ContainerLoopSuccessorStatus::Invalidated;
    }
    const auto authority = packAuthority
        ? harken::PlayableExecutionAuthority::Pack(row.Invocation().packPlaybackView)
        : row.containerLoopAuthorityKind ==
                  harken::PlayableExecutionAuthorityKind::CurrentWorld
            ? harken::PlayableExecutionAuthority::Current(*world)
            : harken::PlayableExecutionAuthority::Frozen(*world);
    const harken::PlayablePropertyProgramViewV1* frameProperty =
        packAuthority
            ? row.Invocation().packPlaybackView.ResolveProperty(
                  harken::playableproperties::ContentPropertyKindV1::Container,
                  ownerPlayback.containerStableId)
            : nullptr;
    if (!packAuthority) {
        for (std::uint32_t index = 0; index < world->propertyCount; ++index) {
            const auto& candidate = world->properties[index];
            if (candidate.contentPropertyKind ==
                    harken::playableproperties::ContentPropertyKindV1::Container &&
                candidate.stableId == ownerPlayback.containerStableId) {
                frameProperty = &candidate;
                break;
            }
        }
    }
    if (frameProperty == nullptr ||
        frameProperty->programSemanticFingerprint !=
            ownerPlayback.programSemanticFingerprint) {
        return ContainerLoopSuccessorStatus::Invalidated;
    }
    harken::PlayableRefV1 frameRef{};
    frameRef.kind = harken::PlayableKindV1::Container;
    frameRef.stableId = frameProperty->stableId;
    frameRef.expectedProgramSemanticFingerprint =
        frameProperty->programSemanticFingerprint;
    frameRef.contentRevision = frameProperty->contentRevision;
    frameRef.routeStableId = frameProperty->routeStableId;
    frameRef.compatibilityFingerprint =
        frameProperty->compatibilityFingerprint;
    const harken::ContainerProgramViewV3* program = nullptr;
    const bool programResolved = packAuthority
        ? ResolveSharedContainerProgram(
              authority, row.Invocation().packPlaybackView, frameRef, &program)
        : ResolveSharedContainerProgram(
              authority, *world, frameRef, &program);
    if (!programResolved || program == nullptr) {
        return ContainerLoopSuccessorStatus::Invalidated;
    }
    if (program == nullptr ||
        (program->mode != harken::ContainerModeV1::Random &&
         program->mode != harken::ContainerModeV1::Sequence)) {
        return ContainerLoopSuccessorStatus::Invalidated;
    }
    if (!prepareAhead && row.selectionCommitted) {
        row.selectionDeltaCount = 0;
        row.selectionCommitted = false;
    }
    CatchUpTimelineWindow(engine, continuationFrame, &row);
    // A stream deferral retries the same rolled-back selection once, at the floor
    // it chose, so it keeps the ticket that seeds it and does not defer again.
    const bool streamRetry = *deferredTicket != 0;
    harken::LogicCommitSequence ticket = std::exchange(*deferredTicket, 0);
    // Opening may span service passes. Preserve the selection seed without
    // consuming the separate prebuffer lead for a successfully opened stream.
    auto* mediaOwner = preparedFuture ? preparedFuture :
        (row.HasFeatureArrays() ? &row.PreparedLoopSound() : nullptr);
    if (!ticket && mediaOwner) ticket = std::exchange(mediaOwner->pendingMediaTicket, 0);
    const auto awaitMedia = [&]() noexcept {
        if (mediaOwner) mediaOwner->pendingMediaTicket = ticket;
        return ContainerLoopSuccessorStatus::Deferred;
    };
    if (ticket == 0 && engine.logicCommits.TryIssue(&ticket) !=
        harken::LogicCommitCoordinator::IssueStatus::Issued) {
        return ContainerLoopSuccessorStatus::Refused;
    }
    harken::SelectionMemoryKeyV1 key{};
    key.world = row.Invocation().worldGeneration;
    key.containerStableId = program->containerStableId;
    key.programSemanticFingerprint = program->programSemanticFingerprint;
    key.memoryScope = program->memoryScope;
    if (program->memoryScope == harken::MemoryScopeV1::Emitter) {
        if (row.Invocation().invocationEmitter == 0) {
            return ContainerLoopSuccessorStatus::Invalidated;
        }
        key.emitterSlot =
            static_cast<std::uint32_t>(row.Invocation().invocationEmitter);
        key.emitterGeneration =
            static_cast<std::uint32_t>(row.Invocation().invocationEmitter >> 32);
    } else {
        key.emitterSlot = UINT32_MAX;
        key.emitterGeneration = 0;
    }
    if (frame.pathPrefixCount >= harken::kSelectionPathNodeCapacity ||
        row.selectionDeltaCount >= row.selectionDeltas.size()) {
        return ContainerLoopSuccessorStatus::Refused;
    }
    std::array<harken::SelectionPathNodeV1,
               harken::kSelectionPathNodeCapacity> nextPath =
        row.selectionPath;
    std::array<std::uint32_t, harken::kSelectionPathNodeCapacity>
        nextSelectedChildOrdinals = row.selectedChildOrdinals;
    auto nextContainerInstances = row.containerInstances.Snapshot();
    nextContainerInstances[frame.pathPrefixCount] = frame.instance;
    std::uint32_t nextSelectionCount = frame.pathPrefixCount;
    auto* attempt = AcquireFrontierAttempt(engine);
    if (attempt == nullptr) return ContainerLoopSuccessorStatus::Refused;
    auto& scratch = *attempt;
    scratch.directExecution = true;
    scratch.continuationExecution = true;
    scratch.continuationService = {row.identity, row.ownerInstance, row.ownerEpoch,
                                   row.invocationGeneration};
    scratch.continuationPartition = row.partition;
    scratch.continuationOrder = {continuationFrame, ticket,
        0u,
        row.selectionDeltaCount + row.containerLoopIteration + aheadOffset, 0, 20, 0};
    scratch.continuationTransportEpoch = engine.timelinePool.Epoch();
    scratch.continuationParentSnapshot = ownerPlayback;
    scratch.authorityOwnerContext.engine = &engine;
    scratch.authorityOwnerContext.worldGeneration = row.Invocation().worldGeneration;
    scratch.authorityOwnerContext.pack = packAuthority;
    scratch.authorityOwnerContext.packLease = row.Invocation().packLease;
    scratch.authorityOwnerContext.frozen = row.containerLoopAuthorityKind ==
        harken::PlayableExecutionAuthorityKind::FrozenWorld;
    scratch.directExposureOwnerContext = {&engine, &scratch};
    UnpublishedFrontierAttemptScope attemptScope{engine, scratch};
    auto& treeStep = scratch.playableTreeExecutor;
    auto& preparedSelections = scratch.selectionPlays;
    auto& preparedSelectionCount = scratch.selectionPlayCount;
    auto& selectionOwnerContexts = scratch.selectionOwnerContexts;
    for (std::uint32_t index = 0; index < selectionOwnerContexts.size(); ++index)
        selectionOwnerContexts[index] = {&engine.selectionMemory, &preparedSelections[index], false};
    const auto cancelPreparedSelections = [&]() noexcept {
        if (scratch.storage.phase != harken::EngineFrontierAttemptPhase::Free &&
            scratch.storage.phase != harken::EngineFrontierAttemptPhase::CancelPending)
            (void)CancelDirectFrontierAttempt(engine, scratch);
    };
    harken::SelectionPlayRequestV1 selection{};
    selection.key = key;
    selection.program = program;
    selection.worldSemanticFingerprint = packAuthority
        ? row.Invocation().packPlaybackView.WorldSemanticFingerprint()
        : world->identity.runtimeSemanticFingerprint;
    selection.rootStableId = row.root.stableId;
    selection.acceptedPostOrdinal = ticket;
    selection.pathCount = frame.pathPrefixCount;
    selection.path = frame.pathPrefixCount == 0 ? nullptr : nextPath.data();
    selection.occurrenceOrdinal = frame.pathPrefixCount == 0
        ? 0u : nextSelectedChildOrdinals[frame.pathPrefixCount - 1u];
    selection.loopIteration = row.containerLoopIteration + aheadOffset;
    selection.ticket = ticket;
    selection.executeFrame = scratch.continuationOrder.executeFrame;
    selection.eventIndex =
        row.selectionDeltaCount + row.containerLoopIteration + aheadOffset;
    OrdinarySuccessorPath selectionPath;
    if (!BuildOrdinarySuccessorPath(engine, row, nextSelectedChildOrdinals.data(), nextPath.data(),
            frame.pathPrefixCount, selectionPath)) return ContainerLoopSuccessorStatus::Invalidated;
    selection.rootStableId = selectionPath.root.stableId;
    selection.pathCount = selectionPath.count;
    selection.path = selectionPath.count == 0 ? nullptr : selectionPath.nodes.data();
    if (selectionPath.count && selectionPath.nodes[selectionPath.count - 1u].kind == harken::PlayableKindV1::Container)
        selection.occurrenceOrdinal = selectionPath.nodes[selectionPath.count - 1u].childOrdinal;
    if (selectionPath.seed != nullptr) {
        selection.callerSeed = selectionPath.seed->derivedCallerSeed;
        selection.acceptedPostOrdinal = selectionPath.seed->acceptedPostOrdinal;
    }
    std::uint32_t selectedChildOrdinal = 0;
    harken::SelectionDeltaRefV1 appendedSelectionDelta{};
    if (!prepareAhead && engine.selectionInputHookForTest != nullptr) {
        engine.selectionInputHookForTest(
            engine, selection, engine.selectionInputContextForTest);
    }
    const auto appendDirectSelection =
        [&](std::uint32_t* selectedOrdinal,
            harken::PreparedSelectionPlayV1* prepared = nullptr) noexcept {
            if (selectedOrdinal == nullptr || appendedSelectionDelta ||
                scratch.directSelectionOwnerCount >=
                    scratch.directSelectionOwnerContexts.size()) {
                return false;
            }
            harken::SelectionDeltaRefV1 delta{};
            if (prepared != nullptr) {
                if (engine.selectionMemory.MovePreparedPlayToPending(
                        prepared, ticket, &delta) !=
                    harken::SelectionMemoryStatusV1::Ok) {
                    return false;
                }
            } else {
                const auto appendedSelection =
                    engine.selectionMemory.AppendPlay(selection);
                if (appendedSelection.status !=
                        harken::SelectionMemoryStatusV1::Ok ||
                    !appendedSelection.delta) {
                    return false;
                }
                delta = appendedSelection.delta;
            }
            const auto selected = engine.selectionMemory.Delta(delta);
            if (!selected.live ||
                selected.status != harken::SelectionMemoryStatusV1::Ok) {
                (void)engine.selectionMemory.CancelDelta(delta);
                return false;
            }
            *selectedOrdinal = selected.selectedChildOrdinal;
            appendedSelectionDelta = delta;
            auto& directSelectionOwner =
                scratch.directSelectionOwnerContexts[
                    scratch.directSelectionOwnerCount++];
            directSelectionOwner = {
                &engine.selectionMemory, delta};
            if (!RegisterFrontierPreparedOwner(
                    scratch, &directSelectionOwner,
                    ValidatePreparedDirectSelectionOwner,
                    CommitPreparedDirectSelectionOwner,
                    CancelPreparedDirectSelectionOwner)) {
                (void)engine.selectionMemory.CancelDelta(delta);
                appendedSelectionDelta = {};
                --scratch.directSelectionOwnerCount;
                return false;
            }
            return true;
        };
    const auto preparedSelectionStatus =
        engine.selectionMemory.PreparePlay(
            selection, &preparedSelections[preparedSelectionCount],
            &selectedChildOrdinal);
    if (preparedSelectionStatus == harken::SelectionMemoryStatusV1::Ok) {
        ++preparedSelectionCount;
    } else if ((logicalOnlyOutgoing || prepareAhead) &&
               preparedSelectionStatus ==
                   harken::SelectionMemoryStatusV1::Capacity) {
        if (!appendDirectSelection(&selectedChildOrdinal)) {
            return ContainerLoopSuccessorStatus::Refused;
        }
    } else {
        return ContainerLoopSuccessorStatus::Refused;
    }
    const auto transferSuccessor = [&] (
        harken::EnginePlayableServiceRow& selectionOwner) noexcept {
        const bool movesOuterSelections = &selectionOwner != &row;
        if (row.selectionCommitted ||
            (movesOuterSelections &&
             (selectionOwner.selectionCommitted ||
              selectionOwner.selectionDeltaCount != 0)) ||
            row.selectionDeltaCount >= row.selectionDeltas.size()) {
            return false;
        }
        if (appendedSelectionDelta) {
            row.selectionDeltas[row.selectionDeltaCount++] =
                appendedSelectionDelta;
        }
        if (movesOuterSelections) {
            selectionOwner.selectionDeltaCount =
                std::exchange(row.selectionDeltaCount, 0);
            selectionOwner.selectionDeltas = row.selectionDeltas;
            selectionOwner.selectionCommitted = false;
        }
        if (!TransferFrontierAttempt(engine, scratch)) return false;
        appendedSelectionDelta = {};
        return true;
    };
    nextSelectedChildOrdinals[nextSelectionCount] = selectedChildOrdinal;
    nextPath[nextSelectionCount] = MakeContainerSelectionPathNode(
        program->containerStableId, selectedChildOrdinal);
    ++nextSelectionCount;
    const harken::ContainerChildProgramViewV2* child = nullptr;
    if (!ResolveSharedContainerChild(
            authority, *program, selectedChildOrdinal, &child) ||
        child == nullptr) {
        cancelPreparedSelections();
        return ContainerLoopSuccessorStatus::Invalidated;
    }
    const auto reserveNativeChild = [&]() noexcept {
        OrdinarySuccessorPath prefix;
        if (!BuildOrdinarySuccessorPath(engine, row, nextSelectedChildOrdinals.data(), nextPath.data(),
                nextSelectionCount, prefix)) return ContainerLoopSuccessorStatus::Invalidated;
        cancelPreparedSelections();
        if (scratch.storage.phase != harken::EngineFrontierAttemptPhase::Free)
            return ContainerLoopSuccessorStatus::Deferred;
        const auto status = ReserveOrdinaryNativeChild(engine, row, child->playable, prefix, continuationFrame,
            selection, selectedChildOrdinal, prepareAhead ? ownerPlayback.activeChild : ownerPlayback.lastConsumedChild,
            prepareAhead ? ownerPlayback.activeChildEpoch : ownerPlayback.lastConsumedChildEpoch);
        if (prepareAhead && row.ordinaryChildHandoff && row.ordinaryChildHandoff->entry.pendingEntry) {
            // Publish before returning. Even the first filed block can contain multiple starts.
            const auto count = row.ordinaryChildHandoff->published.size();
            if (!PublishPendingOrdinaryChild(engine, row, nullptr)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return ContainerLoopSuccessorStatus::Invalidated;
            }
            if (row.ordinaryChildHandoff && row.ordinaryChildHandoff->published.size() > count &&
                engine.selectionInputHookForTest)
                engine.selectionInputHookForTest(engine, selection, engine.selectionInputContextForTest);
        }
        return status;
    };
    // An exposed member needs a direct rebind so its aliases follow the new voice.
    // Otherwise keep the whole mixed playlist on a single ordered frontier.
    const bool rebindMember = prepareAhead && nativeBoundary && !row.frontierChildService.Valid() &&
        !row.ordinaryChildHandoff && row.parentService.Valid() && row.scheduleLeafCount == 1 &&
        child->playable.kind == harken::PlayableKindV1::Sound;
    if (rebindMember) {
        preparedFuture->precedingChild = ownerPlayback.activeChild;
        preparedFuture->precedingEpoch = ownerPlayback.activeChildEpoch;
    } else if (frame.instance == row.ownerInstance && (nativeBoundary ||
        (prepareAhead && aheadOffset == 1 && std::any_of(program->children, program->children + program->childCount,
            [](const auto& item) { return item.playable.kind != harken::PlayableKindV1::Sound; }))))
        return reserveNativeChild();
    if (prepareAhead && child->playable.kind != harken::PlayableKindV1::Sound) {
        cancelPreparedSelections();
        return ContainerLoopSuccessorStatus::Deferred;
    }
    if (prepareAhead && engine.selectionInputHookForTest != nullptr)
        engine.selectionInputHookForTest(engine, selection, engine.selectionInputContextForTest);
    const harken::ContainerProgramViewV3* selectedControl = nullptr;
    if (child->playable.kind == harken::PlayableKindV1::Container) {
        const bool resolved = packAuthority
            ? ResolveSharedContainerProgram(authority, row.Invocation().packPlaybackView,
                child->playable, &selectedControl)
            : ResolveSharedContainerProgram(authority, *world, child->playable, &selectedControl);
        if (!resolved) return ContainerLoopSuccessorStatus::Invalidated;
    }
    const auto startControl = [&](const harken::ContainerProgramViewV3* selectedControl,
        const harken::PlayableRefV1& controlRef, harken::EnginePlayableServiceRow& controlParent,
        harken::PlayableInstanceHandle controlParentInstance, std::uint64_t controlParentEpoch,
        harken::PlayableInstanceHandle firstTreeRoot, harken::EnginePlayableServiceReference firstService)
        noexcept -> ContainerLoopSuccessorStatus {
        SharedVariableControlDecisionPlan decision{};
        std::array<float, 64> values{};
        harken::BankVersionToken bank{};
        const auto emitter = row.Invocation().invocationEmitter;
        if (CollectSharedVariableControlInputs(*selectedControl, &decision) != harken::GridEvaluationStatus::Ok ||
            engine.variables.HasPendingBankWrite(emitter, decision.uniqueVariableIds.data(),
                decision.uniqueVariableCount) ||
            !engine.variables.CaptureCurrentBank(emitter, decision.variableIds.data(),
                decision.variableCount, values.data(), &bank)) return ContainerLoopSuccessorStatus::Refused;
        const auto evaluated = packAuthority
            ? PrepareSharedVariableControlDecision(engine, row.Invocation().packPlaybackView,
                *selectedControl, values.data(), decision.variableCount, &decision)
            : PrepareSharedVariableControlDecision(engine, *world, *selectedControl,
                values.data(), decision.variableCount, &decision);
        if (evaluated != harken::GridEvaluationStatus::Ok) return ContainerLoopSuccessorStatus::Refused;
        auto* service = engine.PrepareFreePlayableService();
        if (service == nullptr) return ContainerLoopSuccessorStatus::Refused;
        scratch.directExecution = false;
        scratch.variableControlParentInstance = controlParentInstance;
        scratch.variableControlParentEpoch = controlParentEpoch;
        scratch.packLeaseBorrowed = packAuthority;
        scratch.packLease = row.Invocation().packLease;
        scratch.packPlaybackView = row.Invocation().packPlaybackView;
        harken::PlayableStartRequest request{};
        request.playbackRequest = row.Invocation().playbackRequest;
        request.emitterOrigin = row.Invocation().emitterOrigin;
        request.root = controlRef;
        request.emitter = emitter;
        request.callerSeed = selection.callerSeed;
        harken::PlayableRootMetadata metadata{};
        metadata.projectId = packAuthority
            ? row.Invocation().packPlaybackView.ProjectId() : world->identity.projectId;
        metadata.definitionKind = harken::PlayableKind::Container;
        metadata.definitionStableId = request.root.stableId;
        metadata.programSemanticFingerprint = request.root.expectedProgramSemanticFingerprint;
        metadata.worldGeneration = row.Invocation().worldGeneration;
        metadata.invocationEmitter = emitter;
        metadata.actionFiring = row.Invocation().actionFiring;
        metadata.actionExecutionOrdinal = row.Invocation().actionExecutionOrdinal;
        const auto* discrete = decision.discreteMatched ? &decision.discrete : nullptr;
        const auto prepared = packAuthority
            ? PrepareVariableControlInitialImpl(engine, row.Invocation().packPlaybackView,
                &row.Invocation().packLease, request, *selectedControl, discrete, decision.weights.data(),
                decision.weightCount, bank, *service, ticket, metadata, &scratch, continuationFrame, &controlParent,
                nextSelectedChildOrdinals.data(), nextSelectionCount, false, nullptr, {},
                nextPath.data(), nextContainerInstances.data())
            : PrepareVariableControlInitialImpl(engine, *world, nullptr, request, *selectedControl,
                discrete, decision.weights.data(), decision.weightCount, bank, *service, ticket, metadata,
                &scratch, continuationFrame, &controlParent, nextSelectedChildOrdinals.data(), nextSelectionCount,
                false, nullptr, {}, nextPath.data(), nextContainerInstances.data());
        if (prepared.status != harken::PlayableStartStatus::Accepted) {
            const auto selectedMembers = static_cast<std::uint32_t>(decision.discreteMatched) + decision.weightCount;
            // A single selected branch can wait for capacity. A mixed group
            // keeps its existing atomic refusal when admission fails.
            return selectedMembers == 1 && prepared.status == harken::PlayableStartStatus::Backpressure
                ? ContainerLoopSuccessorStatus::Deferred : ContainerLoopSuccessorStatus::Refused;
        }
        scratch.continuationChildRoot = firstTreeRoot != 0 ? firstTreeRoot : scratch.instance.Handle();
        if (&controlParent != &row)
            controlParent.frontierChildService = PlayableServiceReference(*service);
        const auto committed = CommitVariableControlInitialStart(engine, &scratch, ticket, true);
        if (committed.status != harken::PlayableStartStatus::Accepted) return ContainerLoopSuccessorStatus::Refused;
        if (!childAlreadyRetired) retiring.Commit(row);
        ClearOrdinaryCurrentProgram(row);
        row.selectionPath = nextPath;
        row.selectedChildOrdinals = nextSelectedChildOrdinals;
        row.selectionCount = nextSelectionCount;
        row.containerInstances = nextContainerInstances;
        row.containerInstanceCount = frame.pathPrefixCount + 1u;
        row.frontierChildService = firstService.Valid() ? firstService : PlayableServiceReference(*service);
        row.activeLeafInstance = 0;
        row.pendingFutureCount = 1;
        row.ticket = ticket;
        row.terminalObserved = false;
        row.phase = harken::EnginePlayableStartPhase::AwaitingArmAck;
        if (!transferSuccessor(*service)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return ContainerLoopSuccessorStatus::Refused;
        }
        return ContainerLoopSuccessorStatus::Started;
    };
    if (selectedControl != nullptr && selectedControl->mode == harken::ContainerModeV1::VariableControl)
        return startControl(selectedControl, child->playable, row, frame.instance,
            ownerPlayback.expectedScheduleEpoch, 0, {});
    harken::PlayableInstanceHandle leafInstance = 0;
    harken::PlayableInstanceHandle parentInstance = frame.instance;
    const harken::ContainerChildProgramViewV2* selectedLeaf = child;
    std::uint32_t selectedPrefix = nextSelectionCount - 1u;
    std::array<harken::PlayableInstanceHandle,
               harken::kSelectionPathNodeCapacity> newlyCreatedContainers{};
    std::uint32_t newlyCreatedContainerCount = 0;
    harken::EnginePlayableServiceRow* nestedModeService = nullptr;
    harken::EnginePlayableServiceRow* nestedRootService = nullptr;
    harken::PlayableInstanceHandle createdTreeRoot = 0;
    harken::PlayableInstanceHandle selectedTreeRoot = 0;
    std::array<harken::PlayableInstanceHandle,
               harken::kMaxKnownScheduleLeaves> scheduleLeafInstances{};
    std::array<std::uint64_t, harken::kMaxKnownScheduleLeaves> scheduleLeafEpochs{};
    MaterializedScheduleSet materializedSchedule{};
    std::uint64_t zeroWorkCompletionFrame = 0;
    bool markerOnlySchedule = false;
    auto preparedScheduleLeavesStorage = AllocatePreparedScheduleLeaves(engine);
    if (!preparedScheduleLeavesStorage) {
        cancelPreparedSelections();
        return ContainerLoopSuccessorStatus::Refused;
    }
    auto& preparedScheduleLeaves = *preparedScheduleLeavesStorage;
    std::uint32_t scheduleLeafCount = 0;
    const auto rollbackCreated = [&]() noexcept {
        cancelPreparedSelections();
    };
    if (selectedLeaf != nullptr && selectedLeaf->playable.kind == harken::PlayableKindV1::Container) {
        PreparedFrontierPath path{};
        path.path = nextPath;
        path.ordinals = nextSelectedChildOrdinals;
        path.containers = nextContainerInstances;
        path.selectionCount = nextSelectionCount;
        const auto parentView = engine.playableInstances.Classify(parentInstance);
        const bool expanded = packAuthority
            ? PrepareFrontierContainerPath(engine, scratch, row, authority, row.Invocation().packPlaybackView,
                selectedLeaf->playable, parentInstance, parentView.scheduleEpoch, selection.worldSemanticFingerprint,
                selection.callerSeed, ticket, continuationFrame, selection.loopIteration, path, true)
            : PrepareFrontierContainerPath(engine, scratch, row, authority, *world,
                selectedLeaf->playable, parentInstance, parentView.scheduleEpoch, selection.worldSemanticFingerprint,
                selection.callerSeed, ticket, continuationFrame, selection.loopIteration, path, true);
        if (!expanded || path.terminalChild == nullptr) return ContainerLoopSuccessorStatus::Refused;
        selectedLeaf = path.terminalChild;
        parentInstance = path.terminalParent;
        nextPath = path.path;
        nextSelectedChildOrdinals = path.ordinals;
        nextSelectionCount = path.selectionCount;
        nextContainerInstances = path.containers;
        selectedPrefix = path.selectionCount - 1u;
        for (auto depth = path.firstNewDepth; depth < path.selectionCount; ++depth)
            newlyCreatedContainers[newlyCreatedContainerCount++] = path.containers[depth];
        createdTreeRoot = newlyCreatedContainers[0];
        nestedModeService = engine.ResolvePlayableService(path.resourceService);
        nestedRootService = engine.ResolvePlayableService(path.rootService);
        if (nestedModeService == nullptr || nestedRootService == nullptr) return ContainerLoopSuccessorStatus::Refused;
        if (path.terminal.kind == harken::PlayableKindV1::Container) {
            const bool resolved = packAuthority
                ? ResolveSharedContainerProgram(authority, row.Invocation().packPlaybackView, path.terminal, &selectedControl)
                : ResolveSharedContainerProgram(authority, *world, path.terminal, &selectedControl);
            if (!resolved || selectedControl == nullptr || selectedControl->mode != harken::ContainerModeV1::VariableControl)
                return ContainerLoopSuccessorStatus::Refused;
            return startControl(selectedControl, path.terminal, *nestedModeService,
                path.terminalParent, path.terminalParentEpoch, createdTreeRoot, path.rootService);
        }
    }
    if (!RegisterFrontierPreparedOwner(scratch, &scratch.directExposureOwnerContext,
            ValidatePreparedDirectExposureOwner, CommitPreparedDirectExposureOwner,
            CancelPreparedDirectExposureOwner)) return ContainerLoopSuccessorStatus::Refused;
    if (selectedLeaf == nullptr) {
        cancelPreparedSelections();
        rollbackCreated();
        return ContainerLoopSuccessorStatus::Invalidated;
    }
    OrdinarySuccessorPath property;
    if (!BuildOrdinarySuccessorPath(engine, row, nextSelectedChildOrdinals.data(), nextPath.data(),
            nextSelectionCount, property)) {
        rollbackCreated();
        return ContainerLoopSuccessorStatus::Invalidated;
    }
    const harken::PlayableKindV1 selectedKind = selectedLeaf->playable.kind;
    if (selectedKind == harken::PlayableKindV1::Sound) {
        if (!treeStep.PrepareInstance(engine.playableInstances,
                                      harken::PlayableKind::Sound,
                                      parentInstance)) {
            cancelPreparedSelections();
            rollbackCreated();
            // A speculative successor can wait for the outgoing instances to retire.
            return prepareAhead ? ContainerLoopSuccessorStatus::Deferred : ContainerLoopSuccessorStatus::Refused;
        }
        leafInstance = treeStep.PreparedInstanceHandle(
            treeStep.InstanceReservationCount() - 1u);
        selectedTreeRoot = leafInstance;
        ObservePreparedContent(engine, treeStep, leafInstance, packAuthority
            ? MonitorContentFor(row.Invocation().packPlaybackView, selectedLeaf->playable)
            : MonitorContentFor(*world, selectedLeaf->playable));
        if (createdTreeRoot == 0) {
            createdTreeRoot = leafInstance;
        }
    } else if (selectedKind == harken::PlayableKindV1::Track ||
               selectedKind == harken::PlayableKindV1::Segment) {
        const harken::PlayableKind intermediate =
            selectedKind == harken::PlayableKindV1::Track
                ? harken::PlayableKind::Track
                : harken::PlayableKind::Segment;
        if (!treeStep.PrepareInstance(engine.playableInstances, intermediate,
                                      parentInstance)) {
            rollbackCreated();
            return ContainerLoopSuccessorStatus::Refused;
        }
        const harken::PlayableInstanceHandle intermediateInstance =
            treeStep.PreparedInstanceHandle(
                treeStep.InstanceReservationCount() - 1u);
        selectedTreeRoot = intermediateInstance;
        ObservePreparedContent(engine, treeStep, intermediateInstance, packAuthority
            ? MonitorContentFor(row.Invocation().packPlaybackView, selectedLeaf->playable)
            : MonitorContentFor(*world, selectedLeaf->playable));
        if (createdTreeRoot == 0) {
            createdTreeRoot = intermediateInstance;
        }
        const auto materializeStatus = packAuthority
            ? MaterializeSchedule(
                  row.Invocation().packPlaybackView, selectedLeaf->playable,
                  engine.config.mixRate.SampleRate(),
                  engine.config.maxKnownScheduleLeaves,
                  harken::kSelectionPathNodeCapacity, &materializedSchedule)
            : MaterializeSchedule(
                  *world, selectedLeaf->playable,
                  engine.config.mixRate.SampleRate(), &materializedSchedule);
        if (materializeStatus == ScheduleMaterializeStatus::Dynamic && !prepareAhead &&
            selectedLeaf == child && frame.instance == row.ownerInstance) return reserveNativeChild();
        const auto clipStatus = BoundScheduleToNaturalClip(engine, row,
            scratch.continuationOrder.executeFrame, materializedSchedule);
        if (clipStatus == harken::NaturalClipStartStatus::Invalid ||
            clipStatus == harken::NaturalClipStartStatus::Ended) {
            rollbackCreated();
            return clipStatus == harken::NaturalClipStartStatus::Ended
                ? ContainerLoopSuccessorStatus::NaturalEnd : ContainerLoopSuccessorStatus::Invalidated;
        }
        markerOnlySchedule =
            (materializeStatus == ScheduleMaterializeStatus::ZeroWork ||
             materializeStatus == ScheduleMaterializeStatus::Ok) &&
            materializedSchedule.leafCount == 0 &&
            materializedSchedule.hasZeroWorkCompletion;
        if ((materializeStatus != ScheduleMaterializeStatus::Ok &&
             !markerOnlySchedule) ||
            (materializedSchedule.leafCount == 0 && !markerOnlySchedule) ||
            materializedSchedule.leafCount >
                harken::kMaxKnownScheduleLeaves) {
            rollbackCreated();
            return materializeStatus == ScheduleMaterializeStatus::Invalid
                ? ContainerLoopSuccessorStatus::Invalidated
                : ContainerLoopSuccessorStatus::Refused;
        }
        if (markerOnlySchedule) {
            if (!ResolveZeroWorkCompletionFrame(
                    materializedSchedule,
                    scratch.continuationOrder.executeFrame,
                    &zeroWorkCompletionFrame)) {
                rollbackCreated();
                return ContainerLoopSuccessorStatus::Refused;
            }
            leafInstance = intermediateInstance;
        }
        scheduleLeafCount = materializedSchedule.leafCount;
        for (std::uint32_t index = 0; index < scheduleLeafCount; ++index) {
            MaterializedScheduleLeaf& scheduleLeaf =
                materializedSchedule.leaves[index];
            if (property.count + scheduleLeaf.selectionCount >
                scheduleLeaf.selectedOrdinals.size()) {
                rollbackCreated();
                return ContainerLoopSuccessorStatus::Refused;
            }
            for (std::uint32_t move = scheduleLeaf.selectionCount;
                 move-- > 0;) {
                scheduleLeaf.selectedOrdinals[property.count + move] =
                    scheduleLeaf.selectedOrdinals[move];
                scheduleLeaf.pathTrackIds[property.count + move] =
                    scheduleLeaf.pathTrackIds[move];
            }
            std::copy_n(property.ordinals.begin(),
                        property.count,
                        scheduleLeaf.selectedOrdinals.begin());
            std::copy_n(property.tracks.begin(), property.count, scheduleLeaf.pathTrackIds.begin());
            scheduleLeaf.selectionCount += property.count;
            const auto leafStatus = packAuthority
                ? BuildScheduleLeafStart(
                      engine, row.Invocation().packPlaybackView, property.root, scheduleLeaf,
                      row.Invocation().packLease, &preparedScheduleLeaves[index], true)
                : BuildScheduleLeafStart(
                      engine, *world, property.root, scheduleLeaf,
                      &preparedScheduleLeaves[index], true);
            if (leafStatus != harken::PlayableStartStatus::Accepted ||
                !treeStep.PrepareInstance(
                    engine.playableInstances, harken::PlayableKind::Sound,
                    intermediateInstance)) {
                rollbackCreated();
                if (leafStatus == harken::PlayableStartStatus::Backpressure) return awaitMedia();
                return leafStatus == harken::PlayableStartStatus::InvalidInput ||
                        leafStatus == harken::PlayableStartStatus::MediaMismatch
                    ? ContainerLoopSuccessorStatus::Invalidated
                    : ContainerLoopSuccessorStatus::Refused;
            }
            scheduleLeafInstances[index] =
                treeStep.PreparedInstanceHandle(
                    treeStep.InstanceReservationCount() - 1u);
            scheduleLeafEpochs[index] = treeStep.PreparedInstanceEpoch(treeStep.InstanceReservationCount() - 1u);
            ObservePreparedContent(engine, treeStep, scheduleLeafInstances[index], packAuthority
                ? MonitorContentFor(row.Invocation().packPlaybackView, scheduleLeaf.leaf)
                : MonitorContentFor(*world, scheduleLeaf.leaf));
            if (index == 0) leafInstance = scheduleLeafInstances[index];
        }
    }
    bool streamedSchedule = false;
    for (std::uint32_t index = 0; index < scheduleLeafCount; ++index)
        streamedSchedule = streamedSchedule || preparedScheduleLeaves[index].voice.streamed;
    if (!streamRetry && DeferContainerLoopSuccessorForStream(engine, streamedSchedule, continuationFrame, retryFrame)) {
        rollbackCreated();
        *deferredTicket = ticket;
        return ContainerLoopSuccessorStatus::RetryAtFrame;
    }
    if (leafInstance == 0) {
        cancelPreparedSelections();
        rollbackCreated();
        return ContainerLoopSuccessorStatus::Refused;
    }
    if (prepareAhead && !appendedSelectionDelta) {
        std::uint32_t boundOrdinal = 0;
        if (preparedSelectionCount != 1 || !appendDirectSelection(&boundOrdinal, &preparedSelections[0]) ||
            boundOrdinal != selectedChildOrdinal) return ContainerLoopSuccessorStatus::Refused;
        preparedSelectionCount = 0;
    }
    if (markerOnlySchedule && preparedSelectionCount != 0 && nestedModeService == nullptr) {
        if (preparedSelectionCount != 1 ||
            engine.selectionMemory.CancelPreparedPlay(
                &preparedSelections[0]) !=
                harken::SelectionMemoryStatusV1::Ok) {
            rollbackCreated();
            return ContainerLoopSuccessorStatus::Refused;
        }
        preparedSelectionCount = 0;
        selection.executeFrame = zeroWorkCompletionFrame;
        const auto markerSelectionStatus =
            engine.selectionMemory.PreparePlay(
                selection, &preparedSelections[0],
                &selectedChildOrdinal);
        if (markerSelectionStatus != harken::SelectionMemoryStatusV1::Ok) {
            rollbackCreated();
            return ContainerLoopSuccessorStatus::Refused;
        }
        preparedSelectionCount = 1;
        const std::uint32_t markerChildOrdinal = selectedChildOrdinal;
        if (markerChildOrdinal !=
            nextSelectedChildOrdinals[frame.pathPrefixCount]) {
            *retryFrame = zeroWorkCompletionFrame;
            rollbackCreated();
            return ContainerLoopSuccessorStatus::RetryAtFrame;
        }
        std::uint32_t appendedChildOrdinal = 0;
        if (!appendDirectSelection(
                &appendedChildOrdinal, &preparedSelections[0]) ||
            appendedChildOrdinal != markerChildOrdinal) {
            rollbackCreated();
            return ContainerLoopSuccessorStatus::Refused;
        }
        preparedSelectionCount = 0;
    }
    for (std::uint32_t index = 0; index < preparedSelectionCount; ++index)
        if (!RegisterFrontierPreparedOwner(scratch, &selectionOwnerContexts[index],
                ValidatePreparedSelectionOwner, CommitPreparedSelectionOwner,
                CancelPreparedSelectionOwner)) return ContainerLoopSuccessorStatus::Refused;
    scratch.continuationChildRoot = createdTreeRoot;
    if (markerOnlySchedule) {
        if (!treeStep.Validate()) {
            cancelPreparedSelections();
            rollbackCreated();
            return ContainerLoopSuccessorStatus::Refused;
        }
        scratch.frontierOwnerLedgerComplete = true;
        if (!treeStep.Commit(ticket)) {
            rollbackCreated();
            return ContainerLoopSuccessorStatus::Refused;
        }
        scratch.continuationParentLinked = true;
        if (engine.forceContainerLoopPostFailureForTest) {
            engine.forceContainerLoopPostFailureForTest = false;
            rollbackCreated();
            return ContainerLoopSuccessorStatus::Refused;
        }
        for (std::uint32_t depth = frame.pathPrefixCount;
             depth <= selectedPrefix; ++depth) {
            const auto parent = depth == frame.pathPrefixCount
                ? frame.instance
                : newlyCreatedContainers[
                      depth - frame.pathPrefixCount - 1u];
            const auto childHandle = depth == selectedPrefix
                ? selectedTreeRoot
                : newlyCreatedContainers[depth - frame.pathPrefixCount];
            if (!harken::PlayableTreeExecutor::ServiceActiveChild(
                    engine.playableInstances, engine.containerPlayback,
                    parent, childHandle)) {
                rollbackCreated();
                return ContainerLoopSuccessorStatus::Refused;
            }
        }
        if (!childAlreadyRetired) retiring.Commit(row);
        ClearOrdinaryCurrentProgram(row);
        auto& markerRow = nestedModeService != nullptr ? *nestedModeService : row;
        markerRow.leaf = selectedLeaf->playable;
        for (std::uint32_t index = frame.pathPrefixCount;
             index < nextSelectionCount; ++index) {
            markerRow.selectionPath[index] = nextPath[index];
            markerRow.selectedChildOrdinals[index] =
                nextSelectedChildOrdinals[index];
        }
        markerRow.selectionCount = nextSelectionCount;
        const std::uint32_t firstCreatedContainerDepth =
            frame.pathPrefixCount + 1u;
        for (std::uint32_t index = 0;
             index < newlyCreatedContainerCount; ++index) {
            markerRow.containerInstances[firstCreatedContainerDepth + index] =
                newlyCreatedContainers[index];
        }
        markerRow.containerInstanceCount =
            firstCreatedContainerDepth + newlyCreatedContainerCount;
        markerRow.activeLeafInstance = selectedTreeRoot;
        markerRow.ticket = ticket;
        markerRow.scheduleStorageBase = 0;
        markerRow.scheduleLeafCount = 0;
        markerRow.startFrame = zeroWorkCompletionFrame;
        markerRow.zeroWorkMarker = true;
        markerRow.hasZeroWorkCompletion = false;
        markerRow.zeroWorkCompletionFrame = 0;
        markerRow.pendingFutureCount = 1;
        markerRow.terminalObserved = false;
        markerRow.frontierChildService = {};
        markerRow.phase = harken::EnginePlayableStartPhase::Filed;
        if (nestedModeService != nullptr) {
            scratch.row = &row;
            row.frontierChildService = PlayableServiceReference(*nestedRootService);
            row.activeLeafInstance = 0;
            row.pendingFutureCount = 1;
            row.terminalObserved = false;
        }
        scratch.storage.phase = harken::EngineFrontierAttemptPhase::Published;
        if (!transferSuccessor(markerRow)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return ContainerLoopSuccessorStatus::Refused;
        }
        return ContainerLoopSuccessorStatus::Started;
    }
    if (scheduleLeafCount != 0) {
        auto& scheduleRow = nestedModeService != nullptr ? *nestedModeService : row;
        harken::StableStoragePreparation relationBacking;
        if (!engine.PrepareMemberRelationWrite(scheduleLeafCount, &relationBacking)) {
            rollbackCreated();
            return ContainerLoopSuccessorStatus::Refused;
        }
        const PlayableStorageBases bases = StorageBasesForRow(engine, scheduleRow);
        const std::size_t memberBase = bases.member;
        const std::size_t pairedBase = bases.paired;
        if (memberBase > UINT32_MAX ||
            memberBase + scheduleLeafCount >
                engine.PlayableMemberCount() ||
            pairedBase + scheduleLeafCount >
                engine.PlayablePairedCount()) {
            rollbackCreated();
            return ContainerLoopSuccessorStatus::Refused;
        }
        scratch.frontierProgramBank = ReserveQueueProgramBank(engine,
            {scheduleLeafCount, scheduleLeafCount});
        if (scratch.frontierProgramBank == nullptr) {
            rollbackCreated();
            return ContainerLoopSuccessorStatus::Refused;
        }
        auto& programBank = *scratch.frontierProgramBank;
        for (std::uint32_t index = 0; index < scheduleLeafCount; ++index) {
            if (engine.AcquireQueueProgramMember(programBank, index) == nullptr) {
                rollbackCreated();
                return ContainerLoopSuccessorStatus::Refused;
            }
        }
        const std::uint64_t baseStartFrame = scratch.continuationOrder.executeFrame;
        if (PreflightScheduleLeafStarts(
                engine, preparedScheduleLeaves.data(), scheduleLeafCount,
                baseStartFrame) != harken::PlayableStartStatus::Accepted) {
            rollbackCreated();
            return ContainerLoopSuccessorStatus::Refused;
        }
        std::uint64_t latestStartFrame = baseStartFrame;
        for (std::uint32_t index = 0; index < scheduleLeafCount; ++index) {
            latestStartFrame = std::max(
                latestStartFrame,
                baseStartFrame +
                    preparedScheduleLeaves[index].startOffsetFrames);
        }
        if (latestStartFrame >= engine.timelinePool.WindowEndFrame()) {
            CatchUpTimelineWindow(
                engine, latestStartFrame + engine.config.blockFrames, &scheduleRow);
        }
        if (latestStartFrame >= engine.timelinePool.WindowEndFrame()) {
            rollbackCreated();
            return ContainerLoopSuccessorStatus::Refused;
        }
        auto& parentOccurrence = scratch.queueCurrentOccurrence;
        auto& parentOccurrencePrepared = scratch.queueCurrentOccurrencePrepared;
        harken::OccurrenceKey parentOccurrenceKey{};
        parentOccurrenceKey.arrangingInstance = selectedTreeRoot;
        parentOccurrenceKey.clipId = selectedLeaf->playable.stableId;
        parentOccurrenceKey.occurrenceOrdinal =
            nextSelectedChildOrdinals[nextSelectionCount - 1u];
        if (!engine.PrepareOriginalOccurrence(
                parentOccurrenceKey, &parentOccurrence)) {
            rollbackCreated();
            return ContainerLoopSuccessorStatus::Refused;
        }
        parentOccurrencePrepared = true;
        auto& parentOccurrenceOwnerContext = scratch.queueCurrentOccurrenceOwnerContext;
        parentOccurrenceOwnerContext = {
                &engine.timelineOccurrences, &parentOccurrence,
                &parentOccurrencePrepared};
        if (!RegisterFrontierPreparedOwner(scratch,
                &parentOccurrenceOwnerContext,
                ValidatePreparedOccurrenceOwner,
                CommitPreparedOccurrenceOwner,
                CancelPreparedOccurrenceOwner)) {
            rollbackCreated();
            return ContainerLoopSuccessorStatus::Refused;
        }
        if (!engine.PrepareNativeVoiceSide(scratch, false, scheduleLeafCount)) {
            rollbackCreated();
            return ContainerLoopSuccessorStatus::Refused;
        }
        auto& leafOccurrences = scratch.queueCurrentLeafOccurrences;
        auto& leafOccurrencePrepared = scratch.queueCurrentLeafOccurrencesPrepared;
        auto& leafOccurrenceOwnerContexts = scratch.queueCurrentLeafOccurrenceOwnerContexts;
        auto& preparedVoiceStarts = scratch.voiceStarts;
        auto voiceOwnerContexts = scratch.voiceStarts.Owners();
        std::array<TimelineVoiceInstallResult,
                   harken::kMaxKnownScheduleLeaves>
            installedLeaves{};
        std::array<harken::CapturedTimelineVoiceInstall, harken::kMaxKnownScheduleLeaves> capturedLeaves{};
        std::array<harken::KnownScheduleLeafV1,
                   harken::kMaxKnownScheduleLeaves>
            knownLeaves{};
        bool installFailed = false;
        bool allKnown = true;
        for (std::uint32_t index = 0; index < scheduleLeafCount; ++index) {
            PreparedScheduleLeafStart& source =
                preparedScheduleLeaves[index];
            source.voice.target.programSemanticFingerprint =
                program->programSemanticFingerprint;
            source.voice.target.subjectId = source.leaf.stableId;
            source.voice.target.occurrenceOrdinal = source.occurrenceOrdinal;
            harken::OccurrenceKey occurrenceKey{};
            occurrenceKey.arrangingInstance = selectedTreeRoot;
            occurrenceKey.clipId = source.leaf.stableId;
            occurrenceKey.occurrenceOrdinal = source.occurrenceOrdinal;
            if (!engine.PrepareOriginalOccurrence(
                    occurrenceKey, &leafOccurrences[index])) {
                installFailed = true;
                break;
            }
            leafOccurrencePrepared[index] = true;
            scratch.queueCurrentLeafOccurrenceCount = index + 1u;
            leafOccurrenceOwnerContexts[index] = {
                &engine.timelineOccurrences, &leafOccurrences[index],
                &leafOccurrencePrepared[index]};
            if (!RegisterFrontierPreparedOwner(scratch,
                    &leafOccurrenceOwnerContexts[index],
                    ValidatePreparedOccurrenceOwner,
                    CommitPreparedOccurrenceOwner,
                    CancelPreparedOccurrenceOwner)) {
                installFailed = true;
                break;
            }
            harken::PlayableProgramKey completionProgram{};
            completionProgram.kind = harken::PlayableKindV1::Sound;
            completionProgram.stableId = source.leaf.stableId;
            completionProgram.world = scheduleRow.Invocation().worldGeneration;
            completionProgram.runtimeSemanticFingerprint =
                source.leaf.expectedProgramSemanticFingerprint;
            const std::uint64_t leafStartFrame =
                baseStartFrame + source.startOffsetFrames;
            if (CaptureTimelineVoiceInstall(source.voice, &capturedLeaves[index]) !=
                    harken::PlayableStartStatus::Accepted) {
                installFailed = true;
                break;
            }
            installedLeaves[index] = InstallTimelineVoiceStart(
                engine, capturedLeaves[index].Input(), scheduleLeafInstances[index],
                leafStartFrame, scheduleRow.rootInstance, scheduleRow.rootInstance, &leafOccurrences[index],
                &completionProgram, harken::ParentAudioGroupRef{}, UINT16_MAX,
                nullptr, &preparedVoiceStarts[index], nullptr, nullptr, &scheduleRow);
            voiceOwnerContexts[index] = {
                &engine, &preparedVoiceStarts[index], false};
            scratch.voiceStartCount = index + 1u;
            if (installedLeaves[index].status != VN_OK) {
                installFailed = true;
                break;
            }
            allKnown = allKnown && installedLeaves[index].completionPredictability ==
                harken::CompletionPredictability::KnownFinite;
            if (!RegisterFrontierPreparedOwner(scratch,
                    &voiceOwnerContexts[index],
                    ValidatePreparedTimelineVoiceOwner,
                    CommitPreparedTimelineVoiceOwner,
                    CancelPreparedTimelineVoiceOwner)) {
                installFailed = true;
                break;
            }
            harken::KnownScheduleLeafV1& known = knownLeaves[index];
            known.stableLeafOrdinal =
                materializedSchedule.leaves[index].stableLeafOrdinal;
            known.authoredOffset.domain =
                harken::AuthoredTimeDomainV1::SourceFrames;
            known.authoredOffset.numerator = static_cast<std::int64_t>(
                source.startOffsetFrames);
            known.authoredOffset.denominator = 1;
            known.occurrence = leafOccurrences[index];
            known.renderGeneration = static_cast<std::uint32_t>(
                installedLeaves[index].renderHandle >> 32);
            known.absoluteLeafStartFrame = leafStartFrame;
            known.predicate = installedLeaves[index].completionPredicate;
        }
        auto& compositeOwner = scratch.queueCurrentCompositeOwner;
        auto& compositeOwnerPrepared = scratch.queueCurrentCompositeOwnerPrepared;
        auto& compositeOwnerContext = scratch.queueCurrentCompositeOwnerContext;
        std::array<harken::KnownCompletionPredicateV1,
                   harken::kMaxKnownScheduleLeaves>
            boundCompletions{};
        // Ordinary playback consumes real Source outcomes. A fixed composite
        // completion proof is optional, including when render workers are active.
        if (!installFailed && allKnown &&
            engine.PrepareOriginalCompositeCompletion(
                parentOccurrence, 1, knownLeaves.data(), scheduleLeafCount,
                engine.timelineOccurrences, &compositeOwner, &scratch.queueCurrentOriginalComposite) !=
                harken::CompositeCompletionAcquireStatus::Ok) {
            installFailed = true;
        }
        if (!installFailed && allKnown) {
            compositeOwnerPrepared = true;
            compositeOwnerContext = {
                &engine.compositeCompletionOwners, &compositeOwner,
                &engine.timelineOccurrences, &compositeOwnerPrepared, false};
            if (!RegisterFrontierPreparedOwner(scratch,
                    &compositeOwnerContext, ValidatePreparedCompositeOwner,
                    CommitPreparedCompositeOwner,
                    CancelPreparedCompositeOwner)) {
                installFailed = true;
            }
        }
        for (std::uint32_t index = 0;
             !installFailed && allKnown && index < scheduleLeafCount; ++index) {
            if (!engine.compositeCompletionOwners.CapturePreparedLeaf(
                    compositeOwner, index, &knownLeaves[index]) ||
                !engine.BindOriginalCompositeLedgerPreparation(preparedVoiceStarts[index],
                    scratch.queueCurrentOriginalComposite, index)) {
                installFailed = true;
                break;
            }
            boundCompletions[index] = knownLeaves[index].predicate;
            scratch.queueCompletionMutationCount = index + 1u;
        }
        if (!installFailed && allKnown && !engine.PrepareOriginalCompositeLeafCompletionCommits(scratch.queueCurrentOriginalComposite))
            installFailed = true;
        auto* const payloads = programBank.payloads.data();
        auto* const events = programBank.events.data();
        auto* const runtimePrograms = programBank.runtimes.data();
        auto* const schedules = programBank.schedules.data();
        std::array<harken::ScheduledEventInput,
                   harken::kMaxKnownScheduleLeaves>
            transactionEvents{};
        std::array<harken::TransactionRequest,
                   harken::kMaxKnownScheduleLeaves>
            transactionRequests{};
        const std::uint64_t firstStartFrame =
            baseStartFrame + preparedScheduleLeaves[0].startOffsetFrames;
        for (std::uint32_t index = 0;
             !installFailed && index < scheduleLeafCount; ++index) {
            const std::uint64_t leafStartFrame = baseStartFrame +
                preparedScheduleLeaves[index].startOffsetFrames;
            payloads[index] = {};
            payloads[index].kind = harken::TimelineEventKind::Start;
            payloads[index].target =
                preparedScheduleLeaves[index].voice.target;
            events[index] = {};
            events[index].frameOffsetFromEntry = static_cast<std::int64_t>(
                leafStartFrame - firstStartFrame);
            events[index].logicCommitSequence = ticket;
            events[index].executionOrdinal = scratch.continuationOrder.executionOrdinal;
            events[index].eventIndex = scratch.continuationOrder.eventIndex + index;
            events[index].transactionOrdinal = index;
            events[index].subeventPhase = 20;
            events[index].armToken = installedLeaves[index].armToken;
            runtimePrograms[index] = {};
            runtimePrograms[index].generation = scheduleLeafInstances[index];
            runtimePrograms[index].payloads = &payloads[index];
            runtimePrograms[index].payloadCount = 1;
            schedules[index] = {};
            schedules[index].ownerInstance = selectedTreeRoot;
            for (std::uint32_t preparedIndex = 0;
                 preparedIndex < treeStep.InstanceReservationCount();
                 ++preparedIndex) {
                if (treeStep.PreparedInstanceHandle(preparedIndex) ==
                    selectedTreeRoot) {
                    schedules[index].ownerInstanceScheduleEpoch =
                        treeStep.PreparedInstanceEpoch(preparedIndex);
                    break;
                }
            }
            schedules[index].transactionId = ticket;
            schedules[index].entryAnchorFrame = firstStartFrame;
            schedules[index].events = &events[index];
            schedules[index].eventCount = 1;
            schedules[index].runtimeProgram = {
                scheduleLeafInstances[index], &runtimePrograms[index]};
            schedules[index].occurrence.present = true;
            schedules[index].occurrence.token = leafOccurrences[index];
            schedules[index].occurrence.occurrenceScheduleEpoch =
                engine.timelineOccurrences.ScheduleEpochOf(
                    leafOccurrences[index]);
            schedules[index].occurrence.arrangingInstanceScheduleEpoch =
                schedules[index].ownerInstanceScheduleEpoch;
            const auto* occurrenceKey =
                engine.timelineOccurrences.KeyOf(leafOccurrences[index]);
            if (occurrenceKey == nullptr ||
                occurrenceKey->arrangingInstance != selectedTreeRoot) {
                installFailed = true;
                break;
            }
            schedules[index].armToken = installedLeaves[index].armToken;
            auto& member = *engine.FindQueueProgramMember(&programBank, index);
            CaptureQueueProgramMember(engine, member, std::move(capturedLeaves[index]),
                preparedScheduleLeaves[index].leaf, installedLeaves[index], leafStartFrame, leafOccurrences[index]);
            if (allKnown) member.nativeCompletion = boundCompletions[index];
            engine.SetPlayableMemberCompletion(member, {scheduleLeafInstances[index], scheduleLeafEpochs[index],
                installedLeaves[index].sourceTerminal});
            if (FreezeQueueProgram(engine, programBank, schedules[index]) == nullptr) {
                installFailed = true;
                break;
            }
            transactionEvents[index].executeFrame = leafStartFrame;
            transactionEvents[index].logicCommitSequence = ticket;
            transactionEvents[index].executionOrdinal = events[index].executionOrdinal;
            transactionEvents[index].eventIndex = events[index].eventIndex;
            transactionEvents[index].transactionOrdinal = index;
            transactionEvents[index].subeventPhase = 20;
            transactionEvents[index].payload = 0;
            transactionEvents[index].armToken =
                installedLeaves[index].armToken;
            transactionRequests[index].transactionId = ticket;
            transactionRequests[index].transportEpoch =
                scratch.continuationTransportEpoch;
            transactionRequests[index].ownerInstanceHandle =
                selectedTreeRoot;
            transactionRequests[index].ownerInstanceScheduleEpoch =
                schedules[index].ownerInstanceScheduleEpoch;
            transactionRequests[index].occurrence =
                schedules[index].occurrence;
            transactionRequests[index].program = schedules[index].runtimeProgram;
            transactionRequests[index].armToken =
                installedLeaves[index].armToken;
            transactionRequests[index].events = &transactionEvents[index];
            transactionRequests[index].eventCount = 1;
            installFailed =
                schedules[index].ownerInstanceScheduleEpoch == 0 ||
                schedules[index].occurrence.occurrenceScheduleEpoch == 0;
        }
        harken::ProgramView aggregate{};
        aggregate.ownerInstance = selectedTreeRoot;
        aggregate.ownerInstanceScheduleEpoch = schedules[0].ownerInstanceScheduleEpoch;
        aggregate.transactionId = ticket;
        aggregate.entryAnchorFrame = firstStartFrame;
        aggregate.eventCount = scheduleLeafCount;
        if (!installFailed && !FreezeQueueAggregate(programBank, aggregate, 0, scheduleLeafCount))
            installFailed = true;
        auto& transactionBatch = scratch.queueTransactions;
        if (!installFailed &&
            engine.timelinePool.PrepareTransactionBatch(
                transactionRequests.data(), scheduleLeafCount,
                engine.timelinePool.PublishCutoffFrame(),
                &transactionBatch) != harken::ReserveRefusal::None) {
            installFailed = true;
        }
        auto& commandReservation = scratch.directCommandReservation;
        std::uint32_t commandCount = 0;
        for (std::uint32_t index = 0;
             !installFailed && index < scheduleLeafCount; ++index) {
            if (preparedVoiceStarts[index].commandCount >
                    UINT32_MAX - commandCount ||
                commandCount > engine.playLedBatchScratch.size() ||
                preparedVoiceStarts[index].commandCount >
                    engine.playLedBatchScratch.size() - commandCount) {
                installFailed = true;
                break;
            }
            commandCount += preparedVoiceStarts[index].commandCount;
        }
        auto& commandsReserved = scratch.directCommandsReserved;
        const bool commandBatchPrepared = !installFailed && commandCount != 0;
        commandsReserved = commandBatchPrepared &&
            engine.commands.ReserveBatch(commandCount, &commandReservation);
        if (!commandsReserved) installFailed = true;
        const bool transportDeferred = commandBatchPrepared && !commandsReserved &&
            std::none_of(preparedVoiceStarts.begin(), preparedVoiceStarts.begin() + scheduleLeafCount,
                [](const auto& voice) { return voice.inheritedStop.resourceCount != 0; });
        if (commandsReserved) {
            std::uint32_t commandOffset = 0;
            for (std::uint32_t index = 0; index < scheduleLeafCount; ++index) {
                std::copy_n(
                    preparedVoiceStarts[index].commands.begin(),
                    preparedVoiceStarts[index].commandCount,
                    engine.playLedBatchScratch.begin() + commandOffset);
                commandOffset += preparedVoiceStarts[index].commandCount;
            }
        }
        if (commandsReserved && !PrepareVoiceCommandBatch(engine, &commandReservation,
                {engine.playLedBatchScratch.data(), commandCount})) installFailed = true;
        for (std::uint32_t index = 0; !installFailed && index < scheduleLeafCount; ++index)
            if (!engine.PreparePlayableMemberBinding(scheduleRow, index, programBank.members[index])) installFailed = true;
        if (installFailed || !treeStep.Validate()) {
            rollbackCreated();
            return transportDeferred ? ContainerLoopSuccessorStatus::Deferred
                                     : ContainerLoopSuccessorStatus::Refused;
        }
        const auto rollbackCommittedComposite = [&]() noexcept {
            rollbackCreated();
        };
        scratch.frontierOwnerLedgerComplete = true;
        if (!treeStep.Commit(ticket)) {
            rollbackCreated();
            return ContainerLoopSuccessorStatus::Refused;
        }
        scratch.continuationParentLinked = true;
        if (engine.forceContainerLoopPostFailureForTest) {
            engine.forceContainerLoopPostFailureForTest = false;
            rollbackCommittedComposite();
            return ContainerLoopSuccessorStatus::Refused;
        }
        for (std::uint32_t depth = frame.pathPrefixCount;
             depth <= selectedPrefix; ++depth) {
            const auto parent = depth == frame.pathPrefixCount
                ? frame.instance
                : newlyCreatedContainers[
                      depth - frame.pathPrefixCount - 1u];
            const auto childHandle = depth == selectedPrefix
                ? selectedTreeRoot
                : newlyCreatedContainers[depth - frame.pathPrefixCount];
            if (!harken::PlayableTreeExecutor::ServiceActiveChild(
                    engine.playableInstances, engine.containerPlayback,
                    parent, childHandle)) {
                rollbackCommittedComposite();
                return ContainerLoopSuccessorStatus::Refused;
            }
        }
        const auto relationUse = relationBacking.Use();
        if (!engine.timelinePool.CommitPreparedTransactionBatch(
                &transactionBatch, ticket, true)) {
            rollbackCommittedComposite();
            return ContainerLoopSuccessorStatus::Refused;
        }
        if (!childAlreadyRetired) retiring.Commit(row);
        ClearOrdinaryCurrentProgram(row);
        for (std::uint32_t index = 0; index < scheduleLeafCount; ++index) {
            const auto old = engine.ReadPlayableMemberReference(memberBase + index);
            if (!engine.BindPlayableMember(scheduleRow, index, programBank.members[index])) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return ContainerLoopSuccessorStatus::Refused;
            }
            if (!engine.SetPlayableMemberReference(memberBase + index, {
                PlayableServiceReference(scheduleRow), scheduleRow.partition.generation, index,
                scheduleLeafInstances[index], scheduleLeafEpochs[index]})) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return ContainerLoopSuccessorStatus::Refused;
            }
            ReplacePlayableMemberReferences(engine, old, engine.ReadPlayableMemberReference(memberBase + index));
        }
        for (std::uint32_t index = frame.pathPrefixCount;
             index < nextSelectionCount; ++index) {
            scheduleRow.selectionPath[index] = nextPath[index];
            scheduleRow.selectedChildOrdinals[index] =
                nextSelectedChildOrdinals[index];
        }
        scheduleRow.selectionCount = nextSelectionCount;
        const std::uint32_t firstCreatedContainerDepth =
            frame.pathPrefixCount + 1u;
        for (std::uint32_t index = 0;
             index < newlyCreatedContainerCount; ++index) {
            scheduleRow.containerInstances[firstCreatedContainerDepth + index] =
                newlyCreatedContainers[index];
        }
        scheduleRow.containerInstanceCount =
            firstCreatedContainerDepth + newlyCreatedContainerCount;
        scheduleRow.activeLeafInstance = leafInstance;
        scheduleRow.ticket = ticket;
        scheduleRow.scheduleStorageBase = static_cast<std::uint32_t>(memberBase);
        scheduleRow.scheduleLeafCount = scheduleLeafCount;
        scheduleRow.pendingFutureCount = scheduleLeafCount;
        scheduleRow.startFrame = firstStartFrame;
        scheduleRow.capturedVoice = {};
        scheduleRow.usesCapturedVoice = false;
        scheduleRow.leaf = engine.ReadPlayableMember(memberBase).leaf;
        scheduleRow.arm = engine.ReadPlayableMember(memberBase).arm;
        scheduleRow.renderHandle =
            engine.ReadPlayableMember(memberBase).render;
        scheduleRow.releaseObserver = engine.ReadPlayableMember(memberBase).release;
        scheduleRow.QueuePayload().queueCurrentProgramBank = std::exchange(scratch.frontierProgramBank, nullptr);
        scheduleRow.QueuePayload().queueCurrentPrograms = {0, scheduleLeafCount};
        scheduleRow.QueuePayload().queueCurrentScheduleBase = static_cast<std::uint32_t>(memberBase);
        scheduleRow.QueuePayload().queueCurrentScheduleLeafCount = scheduleLeafCount;
        scheduleRow.schedule = aggregate;
        scheduleRow.runtimeProgram = *aggregate.runtimeProgram.program;
        programBank.published = true;
        scheduleRow.containerLoopOccurrence = parentOccurrence;
        scheduleRow.containerLoopCompositeOwner = compositeOwner;
        scheduleRow.containerLoopOwnsScheduleResources = true;
        scheduleRow.phase = harken::EnginePlayableStartPhase::AwaitingArmAck;
        scheduleRow.terminalObserved = false;
        if (nestedModeService != nullptr) {
            scratch.row = &row;
            row.frontierChildService = PlayableServiceReference(*nestedRootService);
            row.activeLeafInstance = 0;
            row.pendingFutureCount = 1;
        } else row.frontierChildService = {};
        scratch.storage.phase = harken::EngineFrontierAttemptPhase::Published;
        PublishVoiceCommandBatch(engine,
            &commandReservation, {engine.playLedBatchScratch.data(), commandCount});
        commandsReserved = false;
        if (!engine.timelinePool.ReleasePreparedTransactionPublication(&transactionBatch)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return ContainerLoopSuccessorStatus::Refused;
        }
        PublishMonitorInitialSelections(engine, scratch, false);
        if (!transferSuccessor(scheduleRow)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return ContainerLoopSuccessorStatus::Refused;
        }
        return ContainerLoopSuccessorStatus::Started;
    }
    if (!treeStep.Validate()) {
        cancelPreparedSelections();
        rollbackCreated();
        return ContainerLoopSuccessorStatus::Refused;
    }
    if (!engine.PrepareNativeVoiceSide(scratch, false, 1)) {
        rollbackCreated();
        return ContainerLoopSuccessorStatus::Refused;
    }
    auto& preparedVoice = scratch.voiceStarts[0];
    auto& transactionBatch = scratch.queueTransactions;
    auto& commandReservation = scratch.directCommandReservation;
    auto& commandsReserved = scratch.directCommandsReserved;
    const auto rollbackCommitted = [&]() noexcept {
        rollbackCreated();
    };
    const auto cutStatus = packAuthority
        ? engine.playablePropertyCutScratch.Resolve(
              row.Invocation().packPlaybackView, property.root,
              property.ordinals.data(), property.count, property.tracks.data())
        : engine.playablePropertyCutScratch.Resolve(
              *world, property.root, property.ordinals.data(), property.count, property.tracks.data());
    if (cutStatus !=
        harken::ResolvedPlayablePropertyCutStatusV1::Ok) {
        rollbackCommitted();
        return cutStatus == harken::ResolvedPlayablePropertyCutStatusV1::Capacity
            ? ContainerLoopSuccessorStatus::Refused
            : ContainerLoopSuccessorStatus::Invalidated;
    }
    const harken::ResolvedPlayablePropertyCutViewV1& cut =
        engine.playablePropertyCutScratch.View();
    harken::TimelineVoiceInstallDesc voice{};
    const auto voiceStatus = BuildTimelineVoiceInstallFromCut(
        engine, cut, &voice, packAuthority ? &row.Invocation().packLease : nullptr, true);
    if (voiceStatus != harken::PlayableStartStatus::Accepted) {
        rollbackCommitted();
        if (voiceStatus == harken::PlayableStartStatus::Backpressure) return awaitMedia();
        return voiceStatus == harken::PlayableStartStatus::MediaMismatch
                   ? ContainerLoopSuccessorStatus::Invalidated
                   : ContainerLoopSuccessorStatus::Refused;
    }
    if (!streamRetry && DeferContainerLoopSuccessorForStream(engine, voice.streamed, continuationFrame, retryFrame)) {
        rollbackCommitted();
        *deferredTicket = ticket;
        return ContainerLoopSuccessorStatus::RetryAtFrame;
    }
    voice.target.programSemanticFingerprint =
        program->programSemanticFingerprint;
    voice.target.subjectId = cut.leaf.stableId;
    voice.target.occurrenceOrdinal =
        nextSelectedChildOrdinals[nextSelectionCount - 1u];
    if (!std::isfinite(voice.outputBusVolumeDb) ||
        !std::isfinite(voice.volumeDb) ||
        !std::isfinite(voice.pitchRatio) || voice.pitchRatio <= 0.0f ||
        !engine.buses.FindRef(voice.outputBusId).Valid() ||
        PreflightTimelineVoiceStart(engine, voice) != VN_OK) {
        rollbackCommitted();
        return ContainerLoopSuccessorStatus::Refused;
    }
    const std::uint64_t startFrame = scratch.continuationOrder.executeFrame;
    if (startFrame >= engine.timelinePool.WindowEndFrame()) {
        CatchUpTimelineWindow(
            engine, startFrame + engine.config.blockFrames, &row);
    }
    if (startFrame >= engine.timelinePool.WindowEndFrame() ||
        engine.timelinePool.PreflightSingleEvent(
            startFrame, engine.timelinePool.PublishCutoffFrame()) !=
            harken::ReserveRefusal::None) {
        rollbackCommitted();
        return ContainerLoopSuccessorStatus::Refused;
    }
    const auto clipStatus = LimitInheritedNaturalClipDuration(engine,
        nestedModeService != nullptr ? nestedModeService : &row, parentInstance,
        startFrame, &voice.authoredDurationFrames);
    if (clipStatus == harken::NaturalClipStartStatus::Invalid ||
        clipStatus == harken::NaturalClipStartStatus::Ended) {
        rollbackCommitted();
        return clipStatus == harken::NaturalClipStartStatus::Ended
            ? ContainerLoopSuccessorStatus::NaturalEnd : ContainerLoopSuccessorStatus::Invalidated;
    }
    harken::CapturedTimelineVoiceInstall captured;
    if (CaptureTimelineVoiceInstall(voice, &captured) != harken::PlayableStartStatus::Accepted) {
        rollbackCommitted();
        return ContainerLoopSuccessorStatus::Refused;
    }
    auto& scheduleRow = nestedModeService != nullptr ? *nestedModeService : row;
    harken::StableStoragePreparation relationBacking;
    if (!engine.PrepareMemberRelationWrite(1, &relationBacking)) {
        rollbackCommitted();
        return ContainerLoopSuccessorStatus::Refused;
    }
    scratch.frontierProgramBank = ReserveQueueProgramBank(engine, {1, 1});
    auto* member = scratch.frontierProgramBank == nullptr ? nullptr
        : engine.AcquireQueueProgramMember(*scratch.frontierProgramBank, 0);
    if (member == nullptr) {
        rollbackCommitted();
        return ContainerLoopSuccessorStatus::Refused;
    }
    auto& programBank = *scratch.frontierProgramBank;
    const TimelineVoiceInstallResult installed = InstallTimelineVoiceStart(
        engine, captured.Input(), leafInstance, startFrame, row.rootInstance,
        row.rootInstance, nullptr, nullptr, {}, UINT16_MAX, nullptr, &preparedVoice, nullptr,
        &scheduleRow, &scheduleRow, false, false, false, false, nullptr, {}, false, 0, nullptr,
        prepareAhead ? TimelineVoiceInstallPublication::OnInstallation : TimelineVoiceInstallPublication::Default);
    scratch.voiceStartCount = 1;
    scratch.voiceStarts.Owners()[0] = {&engine, &preparedVoice, false};
    if (installed.status != VN_OK) {
        rollbackCommitted();
        return ContainerLoopSuccessorStatus::Refused;
    }
    if (!RegisterFrontierPreparedOwner(scratch, &scratch.voiceStarts.Owners()[0],
            ValidatePreparedTimelineVoiceOwner, CommitPreparedTimelineVoiceOwner,
            CancelPreparedTimelineVoiceOwner)) return ContainerLoopSuccessorStatus::Refused;
    harken::TimelineEventPayload nextPayload{};
    nextPayload.kind = harken::TimelineEventKind::Start;
    nextPayload.target = voice.target;
    harken::TimelineProgramView nextRuntimeProgram{};
    nextRuntimeProgram.generation = leafInstance;
    if (prepareAhead) nextRuntimeProgram.cancelledStartGeneration = &programBank.cancelledStartGeneration;
    nextRuntimeProgram.payloads = &nextPayload;
    nextRuntimeProgram.payloadCount = 1;
    harken::EventTemplate nextEvent{};
    nextEvent.logicCommitSequence = ticket;
    nextEvent.executionOrdinal = scratch.continuationOrder.executionOrdinal;
    nextEvent.eventIndex = scratch.continuationOrder.eventIndex;
    nextEvent.subeventPhase = 20;
    harken::ProgramView nextSchedule{};
    nextSchedule.ownerInstance = leafInstance;
    nextSchedule.ownerInstanceScheduleEpoch =
        treeStep.PreparedInstanceEpoch(treeStep.InstanceReservationCount() - 1u);
    nextSchedule.transactionId = ticket;
    nextSchedule.entryAnchorFrame = startFrame;
    nextSchedule.events = &nextEvent;
    nextSchedule.eventCount = 1;
    nextSchedule.runtimeProgram = {leafInstance, &nextRuntimeProgram};
    nextSchedule.armToken = installed.armToken;
    CaptureQueueProgramMember(engine, *member, std::move(captured), cut.leaf, installed, startFrame, {});
    engine.SetPlayableMemberCompletion(*member, {leafInstance, nextSchedule.ownerInstanceScheduleEpoch, installed.sourceTerminal});
    if (FreezeQueueProgram(engine, programBank, nextSchedule) == nullptr ||
        !engine.PreparePlayableMemberBinding(scheduleRow, 0, programBank.members[0])) {
        rollbackCommitted();
        return ContainerLoopSuccessorStatus::Refused;
    }
    harken::ScheduledEventInput startEvent{};
    startEvent.executeFrame = startFrame;
    startEvent.logicCommitSequence = ticket;
    startEvent.executionOrdinal = nextEvent.executionOrdinal;
    startEvent.eventIndex = nextEvent.eventIndex;
    startEvent.subeventPhase = 20;
    startEvent.armToken = installed.armToken;
    harken::TransactionRequest startRequest{};
    startRequest.transactionId = ticket;
    startRequest.transportEpoch = scratch.continuationTransportEpoch;
    startRequest.ownerInstanceHandle = leafInstance;
    startRequest.ownerInstanceScheduleEpoch = nextSchedule.ownerInstanceScheduleEpoch;
    startRequest.program = nextSchedule.runtimeProgram;
    startRequest.armToken = installed.armToken;
    startRequest.events = &startEvent;
    startRequest.eventCount = 1;
    const auto cutoff = engine.timelinePool.PublishCutoffFrame();
    const auto refusal = prepareAhead
        ? engine.timelinePool.PreflightTransaction(startRequest, cutoff)
        : engine.timelinePool.PrepareTransactionBatch(&startRequest, 1, cutoff, &transactionBatch);
    if (refusal != harken::ReserveRefusal::None) {
        rollbackCommitted();
        return ContainerLoopSuccessorStatus::Refused;
    }
    if (!engine.commands.ReserveBatch(preparedVoice.commandCount, &commandReservation)) {
        const bool inheritedStop = preparedVoice.inheritedStop.resourceCount != 0;
        rollbackCommitted();
        return inheritedStop ? ContainerLoopSuccessorStatus::Refused
                             : ContainerLoopSuccessorStatus::Deferred;
    }
    commandsReserved = true;
    if (!PrepareVoiceCommandBatch(engine, &commandReservation,
            {preparedVoice.commands.data(), preparedVoice.commandCount})) {
        rollbackCommitted();
        return ContainerLoopSuccessorStatus::Refused;
    }
    scratch.frontierOwnerLedgerComplete = true;
    const auto relationUse = relationBacking.Use();
    if (!treeStep.Validate() || !treeStep.Commit(ticket)) {
        rollbackCommitted();
        return ContainerLoopSuccessorStatus::Refused;
    }
    scratch.continuationParentLinked = true;
    if (engine.forceContainerLoopPostFailureForTest) {
        engine.forceContainerLoopPostFailureForTest = false;
        rollbackCommitted();
        return ContainerLoopSuccessorStatus::Refused;
    }
    for (std::uint32_t depth = frame.pathPrefixCount; !prepareAhead && depth <= selectedPrefix; ++depth) {
        const auto parent = depth == frame.pathPrefixCount
            ? frame.instance
            : newlyCreatedContainers[depth - frame.pathPrefixCount - 1u];
        const auto childHandle = depth == selectedPrefix ? leafInstance
            : newlyCreatedContainers[depth - frame.pathPrefixCount];
        if (!harken::PlayableTreeExecutor::ServiceActiveChild(
                engine.playableInstances, engine.containerPlayback, parent, childHandle)) {
            rollbackCommitted();
            return ContainerLoopSuccessorStatus::Refused;
        }
    }
    if (!prepareAhead && !engine.timelinePool.CommitPreparedTransactionBatch(&transactionBatch, ticket, true)) {
        rollbackCommitted();
        return ContainerLoopSuccessorStatus::Refused;
    }
    if (prepareAhead) {
        harken::Engine::NativeBackingReturnPlan backing;
        if (!scratch.storage.ownerLedger.CanTransfer(scratch.storage.generation) ||
            !treeStep.CanReleasePublishedOwnership() || !engine.PrepareNativeBackingReturn(scratch, &backing)) {
            rollbackCommitted();
            return ContainerLoopSuccessorStatus::Refused;
        }
        const auto posted = engine.timelinePool.Reserve(startRequest, harken::PrePublishLatePolicy::Refuse, cutoff);
        if (posted.status != harken::ReserveStatus::Committed) {
            rollbackCommitted();
            return ContainerLoopSuccessorStatus::Refused;
        }
        auto& future = *preparedFuture;
        future.transaction = posted.committed;
        future.bank = std::exchange(scratch.frontierProgramBank, nullptr);
        future.bank->published = true;
        future.selection = appendedSelectionDelta;
        future.ordinal = selectedChildOrdinal;
        scratch.storage.phase = harken::EngineFrontierAttemptPhase::Published;
        PublishVoiceCommandBatch(engine, &commandReservation,
            {preparedVoice.commands.data(), preparedVoice.commandCount});
        commandsReserved = false;
        if (!TransferFrontierAttempt(engine, scratch)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return ContainerLoopSuccessorStatus::Refused;
        }
        return ContainerLoopSuccessorStatus::Started;
    }
    if (!childAlreadyRetired) retiring.Commit(row);
    ClearOrdinaryCurrentProgram(row);
    if (!BindSinglePlayableProgram(engine, scheduleRow, programBank, 0)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return ContainerLoopSuccessorStatus::Refused;
    }
    scratch.frontierProgramBank = nullptr;
    programBank.published = true;
    for (std::uint32_t index = frame.pathPrefixCount;
         index < nextSelectionCount; ++index) {
        scheduleRow.selectionPath[index] = nextPath[index];
        scheduleRow.selectedChildOrdinals[index] = nextSelectedChildOrdinals[index];
    }
    scheduleRow.selectionCount = nextSelectionCount;
    const std::uint32_t firstCreatedContainerDepth =
        frame.pathPrefixCount + 1u;
    for (std::uint32_t index = 0; index < newlyCreatedContainerCount; ++index) {
        const std::uint32_t depth = firstCreatedContainerDepth + index;
        if (depth < scheduleRow.containerInstances.size()) {
            scheduleRow.containerInstances[depth] = newlyCreatedContainers[index];
        }
    }
    scheduleRow.containerInstanceCount = std::max(
        scheduleRow.containerInstanceCount,
        firstCreatedContainerDepth + newlyCreatedContainerCount);
    scheduleRow.ticket = ticket;
    scheduleRow.scheduleLeafCount = 0;
    scheduleRow.phase = harken::EnginePlayableStartPhase::AwaitingArmAck;
    scheduleRow.terminalObserved = false;
    scheduleRow.pendingFutureCount = 1;
    if (nestedModeService != nullptr) {
        scratch.row = &row;
        row.frontierChildService = PlayableServiceReference(*nestedRootService);
        row.activeLeafInstance = 0;
        row.pendingFutureCount = 1;
    } else row.frontierChildService = {};
    scratch.storage.phase = harken::EngineFrontierAttemptPhase::Published;
    PublishVoiceCommandBatch(engine, &commandReservation,
        {preparedVoice.commands.data(), preparedVoice.commandCount});
    commandsReserved = false;
    if (!engine.timelinePool.ReleasePreparedTransactionPublication(&transactionBatch)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return ContainerLoopSuccessorStatus::Refused;
    }
    PublishMonitorInitialSelections(engine, scratch, false);
    if (!transferSuccessor(scheduleRow)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return ContainerLoopSuccessorStatus::Refused;
    }
    return ContainerLoopSuccessorStatus::Started;
}

ContainerLoopSuccessorStatus StartContainerLoopSuccessor(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::OrdinaryContainerNavigationNode& frame) noexcept {
    auto trees = engine.UseDeferredTrees(row.InvocationValid() ? row.Invocation().actionFiring : 0,
        row.InvocationValid() ? row.Invocation().deferredTreeOwner : 0);
    std::uint64_t continuationFrame = QueueEarliestContinuationFrame(engine);
    harken::LogicCommitSequence deferredTicket = 0;
    if (row.HasFeatureArrays() && row.PreparedLoopSound().streamTicket != 0) {
        auto& next = row.PreparedLoopSound();
        continuationFrame = std::max(continuationFrame, next.streamFloor);
        deferredTicket = std::exchange(next.streamTicket, 0);
    }
    for (std::uint32_t attempt = 0;
         attempt <= engine.playableInstances.Capacity(); ++attempt) {
        std::uint64_t retryFrame = 0;
        const auto status = StartContainerLoopSuccessorAttempt(
            engine, row, frame, continuationFrame, &retryFrame, &deferredTicket);
        if (status != ContainerLoopSuccessorStatus::RetryAtFrame) {
            return status;
        }
        if (retryFrame <= continuationFrame) {
            return ContainerLoopSuccessorStatus::Refused;
        }
        continuationFrame = retryFrame;
    }
    return ContainerLoopSuccessorStatus::Refused;
}

ContainerLoopSuccessorStatus ReserveOrdinaryNativeChild(harken::Engine& engine,
    harken::EnginePlayableServiceRow& parent, const harken::PlayableRefV1& content,
    const OrdinarySuccessorPath& prefix, std::uint64_t start, const harken::SelectionPlayRequestV1& selection,
    std::uint32_t ordinal, harken::PlayableInstanceHandle predecessor, std::uint64_t epoch) noexcept {
    using Status = ContainerLoopSuccessorStatus;
    auto* handoff = parent.ordinaryChildHandoff.get();
    if (start < parent.startFrame || !predecessor || !epoch) return Status::Invalidated;
    if (handoff && (handoff->entry.pendingEntry || handoff->withdrawFrom != SIZE_MAX)) return Status::Deferred;
    std::unique_ptr<harken::EngineOrdinaryChildHandoff> pending;
    harken::EngineScheduleAggregateChild entry;
    try {
        if (!handoff) {
            pending = std::make_unique<harken::EngineOrdinaryChildHandoff>();
            handoff = pending.get();
            handoff->predecessor = predecessor;
            handoff->predecessorEpoch = epoch;
        }
        if (handoff->published.size() == handoff->published.capacity())
            handoff->published.reserve(std::max<std::size_t>(1, handoff->published.size() * 2u));
        entry.content = content;
        entry.pendingEntry = true;
        entry.stableLeafOrdinal = ordinal;
        entry.loopIteration = selection.loopIteration;
        entry.startOffsetFrames = start - parent.startFrame;
        std::uint64_t duration = UINT64_MAX;
        const auto clip = LimitInheritedNaturalClipDuration(engine, &parent, parent.ownerInstance, start, &duration);
        if (clip == harken::NaturalClipStartStatus::Ended) return Status::NaturalEnd;
        if (clip == harken::NaturalClipStartStatus::Invalid) return Status::Invalidated;
        if (duration != UINT64_MAX) {
            if (duration > UINT64_MAX - entry.startOffsetFrames) return Status::Invalidated;
            entry.endOffsetFrames = entry.startOffsetFrames + duration;
        }
        entry.properties.propertyRoot = prefix.root;
        entry.properties.ordinals.assign(prefix.ordinals.begin(), prefix.ordinals.begin() + prefix.count);
        entry.properties.trackIds.assign(prefix.tracks.begin(), prefix.tracks.begin() + prefix.count);
        entry.properties.typedPrefix.assign(prefix.nodes.begin(), prefix.nodes.begin() + prefix.count);
        if (!parent.scheduleVariableChildren)
            parent.scheduleVariableChildren = std::make_unique<std::vector<harken::EngineScheduleAggregateChild>>();
        auto& records = *parent.scheduleVariableChildren;
        if (records.size() == records.capacity()) records.reserve(std::max<std::size_t>(1, records.size() * 2u));
    } catch (const std::bad_alloc&) {
        harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return Status::Deferred;
    }
    const auto result = engine.selectionMemory.AppendPlay(selection);
    if (result.status != harken::SelectionMemoryStatusV1::Ok || !result.delta) return Status::Deferred;
    if (engine.selectionMemory.Delta(result.delta).selectedChildOrdinal != ordinal) {
        (void)engine.selectionMemory.CancelDelta(result.delta);
        return Status::Deferred;
    }
    handoff->selection = result.delta;
    handoff->callerSeed = selection.callerSeed;
    handoff->acceptedPostOrdinal = selection.acceptedPostOrdinal;
    handoff->entry = std::move(entry);
    if (pending) parent.ordinaryChildHandoff = std::move(pending);
    return Status::Deferred;
}

bool ServiceOrdinaryNativePreparation(harken::Engine& engine, harken::EnginePlayableServiceRow& parent,
    std::uint64_t* blockingFrame) noexcept {
    auto* handoff = parent.ordinaryChildHandoff.get();
    if (!handoff) return true;
    auto& published = handoff->published;
    auto& entry = handoff->entry;
    // A reset can change the projected choice of any later sibling. Withdraw the
    // dependent starts together, before releasing selection history in reverse order.
    for (std::size_t i = 0; i < published.size() && handoff->withdrawFrom == SIZE_MAX; ++i) {
        auto* target = engine.ResolvePlayableService(published[i]);
        if (!target || target->selectionCommitted || !target->selectionDeltaCount) continue;
        const auto delta = engine.selectionMemory.Delta(target->selectionDeltas[0]);
        if (delta.live && delta.selectedChildOrdinal != target->parentChildOrdinal &&
            harken::WithdrawOrdinarySelection(engine, *handoff, i) == harken::TimelineArmOperationDisposition::Cancelled)
            handoff->withdrawFrom = i;
    }
    if (handoff->withdrawFrom != SIZE_MAX) {
        if (entry.pendingEntry) {
            entry.reason = harken::PlayableControlReason::StopRequested;
            if (!ServicePendingScheduleChild(engine, parent, entry, blockingFrame)) return false;
            if (entry.pendingEntry) return true;
            (void)engine.selectionMemory.CancelDelta(std::exchange(handoff->selection, {}));
        }
        while (published.size() > handoff->withdrawFrom) {
            auto* target = engine.ResolvePlayableService(published.back());
            if (target && target->phase != harken::EnginePlayableStartPhase::Cancelling) {
                const auto result = harken::StopPlayable(engine, target->rootInstance, 0);
                if (result == harken::PlayableControlStatus::Backpressure) return true;
                if (result != harken::PlayableControlStatus::Ok) return false;
            }
            if (target && !target->selectionCommitted) {
                CancelPlayableSelections(engine, *target);
                target->selectionDeltaCount = 0;
            }
            published.pop_back();
        }
        handoff->withdrawFrom = SIZE_MAX;
        if (published.empty()) parent.ordinaryChildHandoff.reset();
        return true;
    }
    return !entry.pendingEntry || PublishPendingOrdinaryChild(engine, parent, blockingFrame);
}

bool PublishPendingOrdinaryChild(harken::Engine& engine, harken::EnginePlayableServiceRow& parent,
    std::uint64_t* blockingFrame) noexcept {
    auto* handoff = parent.ordinaryChildHandoff.get();
    auto& published = handoff->published;
    auto& entry = handoff->entry;
    const auto projection = engine.selectionMemory.Delta(handoff->selection);
    if (!projection.live || projection.selectedChildOrdinal != entry.stableLeafOrdinal)
        entry.reason = harken::PlayableControlReason::ContentRevision;
    if (!ServicePendingScheduleChild(engine, parent, entry, blockingFrame)) return false;
    if (entry.pendingEntry) return true;
    if (!entry.service.Valid()) {
        if (projection.live) (void)engine.selectionMemory.CancelDelta(handoff->selection);
        handoff->selection = {};
        if (published.empty()) parent.ordinaryChildHandoff.reset();
        return true;
    }
    auto* child = engine.ResolvePlayableService(entry.service);
    if (!child || child->selectionCommitted || child->selectionDeltaCount >= child->selectionDeltas.size())
        return false;
    // The entry owns selection history from publication through onset or cancellation.
    std::move_backward(child->selectionDeltas.begin(), child->selectionDeltas.begin() + child->selectionDeltaCount,
        child->selectionDeltas.begin() + child->selectionDeltaCount + 1u);
    child->selectionDeltas[0] = std::exchange(handoff->selection, {});
    ++child->selectionDeltaCount;
    published.push_back(entry.service);
    parent.scheduleVariableChildren->push_back(std::move(entry));
    return true;
}

bool PreparedLoopSoundClaimed(harken::Engine& engine, const harken::EnginePlayableMemberRecord& member) noexcept {
    harken::TimelineArmObservation observed{};
    if (engine.timelineArms.Observe(member.arm, &observed) &&
        (observed.startedBlockSequence != 0 || observed.state == harken::ArmState::AudioClaimed)) return true;
    return member.completion.sourceRender == member.render && member.completion.sourceStartedBlockSequence != 0 &&
        harken::Engine::SameOriginalSingleArm(member.completion.sourceStartArm, member.arm);
}

bool SameSelectionOwner(const harken::SelectionMemoryKeyV1& a, const harken::SelectionMemoryKeyV1& b) noexcept {
    return a.world == b.world && a.containerStableId == b.containerStableId &&
        a.programSemanticFingerprint == b.programSemanticFingerprint && a.memoryScope == b.memoryScope &&
        a.emitterSlot == b.emitterSlot && a.emitterGeneration == b.emitterGeneration;
}

bool RefreshPreparedLoopSelections(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
                                   const harken::SelectionMemoryKeyV1* incoming = nullptr,
                                   std::uint64_t earliest = UINT64_MAX) noexcept {
    auto* next = &row.PreparedLoopSound();
    while (next->bank != nullptr) {
        const auto projection = engine.selectionMemory.Delta(next->selection);
        const auto* member = engine.FindQueueProgramMember(next->bank, 0);
        if (member == nullptr) return false;
        const bool preempt = incoming && projection.live && projection.head && member->startFrame > earliest &&
            SameSelectionOwner(*incoming, projection.key);
        if ((!preempt && projection.live && projection.selectedChildOrdinal == next->ordinal) ||
            PreparedLoopSoundClaimed(engine, *member)) {
            next = &next->bank->followingLoopSound;
            continue;
        }
        // Withdraw in reverse playback order. An audio claim preserves its whole earlier prefix.
        std::vector<harken::EnginePreparedLoopSound*> suffix;
        try {
            for (auto* node = next; node->bank != nullptr; node = &node->bank->followingLoopSound)
                suffix.push_back(node);
        } catch (const std::bad_alloc&) {
            harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
            return false;
        }
        for (auto i = suffix.rbegin(); i != suffix.rend(); ++i) {
            auto& item = **i;
            if (CancelPreparedLoopMember(engine, row, item, true)) continue;
            const auto* held = engine.FindQueueProgramMember(item.bank, 0);
            if (held == nullptr || !PreparedLoopSoundClaimed(engine, *held)) return false;
            next = &item.bank->followingLoopSound;
            break;
        }
        // No unclaimed reader remains behind a bank that is being detached.
        while (next->bank != nullptr) {
            const auto* removed = engine.FindQueueProgramMember(next->bank, 0);
            if (next->selection || removed == nullptr || !RetirePreparedLoopMember(engine, row, *next, *removed,
                    harken::PlayableTerminalKind::ReplacementReset)) return false;
        }
        *next = {};
        if (incoming) engine.SetPlayableServiceNeedsWork(row, true);
        break;
    }
    return true;
}

// A second immediate post may need the same selection memory as a
// speculative successor. Withdraw only an unheard future suffix, then
// let the normal selection pass rebuild it after the incoming batch.
bool YieldFutureSelection(harken::Engine& engine, const harken::SelectionMemoryKeyV1& key,
                          std::uint64_t anchor) noexcept {
    for (std::uint32_t cursor = 0; auto* source = engine.NextOccupiedPlayableService(&cursor);) {
        if (!IsOrdinaryContainerStart(*source) || !source->HasFeatureArrays()) continue;
        if (source->PreparedLoopSound().bank) {
            const auto projection = engine.selectionMemory.Delta(source->PreparedLoopSound().selection);
            if (!projection.live || !projection.head || !SameSelectionOwner(key, projection.key)) continue;
            return RefreshPreparedLoopSelections(engine, *source, &key, anchor);
        }
        auto* handoff = source->ordinaryChildHandoff.get();
        if (!handoff || handoff->withdrawFrom != SIZE_MAX || handoff->published.empty()) continue;
        const auto* child = engine.ResolvePlayableService(handoff->published.front());
        if (!child || child->selectionCommitted || !child->selectionDeltaCount || child->startFrame <= anchor ||
            child->startFrame < engine.timelinePool.PublishCutoffFrame()) continue;
        const auto projection = engine.selectionMemory.Delta(child->selectionDeltas[0]);
        if (!projection.live || !projection.head || !SameSelectionOwner(key, projection.key)) continue;
        if (harken::WithdrawOrdinarySelection(engine, *handoff, 0) !=
            harken::TimelineArmOperationDisposition::Cancelled) return false;
        handoff->withdrawFrom = 0;
        engine.SetPlayableServiceNeedsWork(*source, true);
        return ServiceOrdinaryNativePreparation(engine, *source, nullptr);
    }
    return false;
}

bool ResolvePreparedMemberEnd(harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    const harken::EnginePlayableMemberRecord* member, std::uint64_t& end) noexcept {
    const auto* voice = member ? &member->voice : engine.ResolvePlayableServiceVoice(row);
    if (!voice || !row.InvocationValid()) return false;
    const auto render = member ? member->render : row.renderHandle;
    const auto slot = static_cast<std::uint32_t>(render);
    const auto& lease = row.Invocation().packLease;
    harken::KnownCompletionFactsV1 facts{};
    const auto leaf = member ? member->leaf.stableId : row.leaf.stableId;
    if (!ResolveLeafCompletionFacts(engine, *voice, leaf, lease.leaseToken ? &lease : nullptr, facts)) return false;
    std::uint64_t duration = 0;
    auto start = member ? member->startFrame : row.startFrame;
    if (harken::ResolveKnownCompletionDuration(facts, &duration) != harken::CompletionPredictability::KnownFinite ||
        !duration) return false;
    if (slot < engine.timelineVoiceInstallIdentities.size()) {
        const auto& installed = engine.timelineVoiceInstallIdentities[slot];
        if (render && installed.renderHandle == render) {
            if (!member || row.queueMode) start = installed.onsetFrame;
        }
    }
    if (duration > UINT64_MAX - start) return false;
    end = start + duration;
    return true;
}

bool ResolveOrdinaryMembersEnd(harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    std::uint64_t& end) noexcept {
    end = row.hasZeroWorkCompletion ? row.zeroWorkCompletionFrame : row.startFrame;
    const auto count = std::max<std::uint32_t>(1, row.scheduleLeafCount);
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto* member = engine.FindPlayableMember(row, i);
        std::uint64_t frame = 0;
        if (!member || !ResolvePreparedMemberEnd(engine, row, member, frame)) return false;
        end = std::max(end, frame);
    }
    return true;
}

void PrepareOrdinarySoundMembers(harken::Engine&, harken::EnginePlayableServiceRow&) noexcept;

void PrepareOrdinaryNativeHandoff(harken::Engine&, harken::EnginePlayableServiceRow&, std::size_t depth = 0) noexcept;

bool ResolvePreparedChildEnd(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t& end, std::size_t depth, bool projected) noexcept {
    if (depth >= harken::kSelectionPathNodeCapacity || !row.InvocationValid() ||
        row.controlReason != harken::PlayableControlReason::None || row.pendingCancellationIntent ||
        // Immediate entry may still rebase the child and all of its members.
        row.pendingImmediateEntry) return false;
    const auto childEnd = [&](const harken::EnginePlayableServiceReference& reference, std::uint64_t& frame, bool future = false) noexcept {
        auto* child = engine.ResolvePlayableService(reference);
        return child && engine.ResolvePlayableService(child->parentService) == &row &&
            ResolvePreparedChildEnd(engine, *child, frame, depth + 1u, projected || future);
    };
    if (row.scheduleAggregate) {
        const auto& schedule = *row.scheduleAggregate;
        if ((schedule.music && !schedule.music->finalPassMaterialized) ||
            (schedule.trackRepeat && !schedule.trackRepeat->finalPassMaterialized) ||
            (schedule.ordinary && !schedule.ordinary->exhausted)) return false;
        end = row.hasZeroWorkCompletion ? row.zeroWorkCompletionFrame : row.startFrame;
        return schedule.VisitChildren([&](const auto& item) noexcept {
            if (item.logicalComplete) return true;
            std::uint64_t frame = 0;
            if (!childEnd(item.service, frame)) return false;
            if (item.endOffsetFrames <= UINT64_MAX - row.startFrame)
                frame = std::min(frame, row.startFrame + item.endOffsetFrames);
            end = std::max(end, frame);
            return true;
        });
    }
    if (row.queueMode) {
        if (!row.HasFeatureArrays()) return false;
        const auto& payload = row.QueuePayload();
        if (row.queueContinuationPrepared && payload.preparedTerminalRender &&
            payload.preparedTerminalRender == payload.queueSuccessorRenderHandle) {
            const auto& filing = row.QueueFiling();
            const auto* last = engine.FindQueueProgramMember(filing.queueSuccessorProgramBank, filing.queueSuccessorPrograms.first);
            if (last && last->render == payload.preparedTerminalRender && filing.queueSuccessorArm.Valid() &&
                harken::Engine::SameOriginalSingleArm(last->arm, filing.queueSuccessorArm))
                return ResolvePreparedMemberEnd(engine, row, last, end);
        }
        if (!row.queueNaturalEnd || row.queueContinuationPrepared) return false;
        const auto frame = row.QueuePayload().queueCompletionFrame;
        if (frame > row.startFrame) {
            end = frame;
            return true;
        }
        if (row.frontierChildService.Valid()) return childEnd(row.frontierChildService, end);
        if (row.scheduleLeafCount > 1) return ResolveOrdinaryMembersEnd(engine, row, end);
        const auto* current = payload.queueCurrentPrograms.count ?
            engine.FindQueueProgramMember(payload.queueCurrentProgramBank, payload.queueCurrentPrograms.first) : nullptr;
        if (!current) current = engine.FindLogicalPlayableMember(row.scheduleStorageBase);
        if (current && (current->render != row.renderHandle || !harken::Engine::SameOriginalSingleArm(current->arm, row.arm))) return false;
        return ResolvePreparedMemberEnd(engine, row, current, end);
    }
    if (row.variableControlInstance.Valid()) {
        // A pending control can read a different value when it starts.
        if (projected || row.variableControlDiscreteRetargetPrepared || row.variableControlRetargetPrepared ||
            !row.scheduleLeafCount) return false;
        end = row.startFrame;
        for (unsigned i = 0; i < row.scheduleLeafCount; ++i) {
            // A selection installed by the enclosing schedule may reference a
            // member in a different partition. Validate that binding and its epoch.
            const bool continuous = row.variableControlIndependentFrontier && i >= row.variableControlDiscreteMemberCount;
            const auto index = continuous
                ? row.variableControlContinuousMemberOffset + i - row.variableControlDiscreteMemberCount : i;
            if (index >= engine.playableStorage.memberStride || row.scheduleStorageBase >= engine.PlayableMemberCount() ||
                index >= engine.PlayableMemberCount() - row.scheduleStorageBase) return false;
            const auto* member = engine.FindLogicalPlayableMember(row.scheduleStorageBase + index);
            std::uint64_t frame = 0;
            if (!member || !ResolvePreparedMemberEnd(engine, row, member, frame)) return false;
            end = std::max(end, frame);
        }
        // A member can be an alias to the currently sounding clip. Respect
        // the entire selected branch, including its still-pending entries.
        if (row.scheduleVariableChildren) {
            for (const auto& item : *row.scheduleVariableChildren) {
                if (item.logicalComplete) continue;
                std::uint64_t frame = 0;
                if (!childEnd(item.service, frame)) return false;
                end = std::max(end, frame);
            }
        }
        if (!row.variableControlDiscreteNextEvaluationFrame || row.variableControlDiscreteNextEvaluationFrame >= end)
            return true;
        // The discrete evaluator reserves a decision and a publication before
        // the new selection can take effect. Once that earliest possible
        // change falls past this branch, its natural end is stable.
        const auto block = static_cast<std::uint64_t>(engine.config.blockFrames);
        const auto lead = std::max<std::uint64_t>(4u, engine.timelinePool.PublishLeadQuanta() + 2ull);
        const auto rendered = engine.mixer.BlocksRendered();
        if (!block) return false;
        if (end <= engine.timelinePool.PublishCutoffFrame() ||
            rendered > UINT64_MAX - lead || (end - 1u) / block < rendered + lead) return true;
        const auto* program = ResolveVariableControlProgram(engine, row);
        const auto earliest = std::max((rendered + lead) * block, row.variableControlDiscreteNextEvaluationFrame);
        std::uint64_t decision = 0;
        return program && harken::ResolveVariableControlCadenceFrame(row.startFrame,
            program->evaluationPeriodFrames, earliest, &decision) && decision >= end;
    }
    if (IsOrdinaryContainerStart(row)) {
        PrepareOrdinarySoundMembers(engine, row);
        harken::ContainerPlaybackRow play{};
        if (!engine.containerPlayback.Capture(row.ownerInstance, &play) || !play.activeChild ||
            play.expectedScheduleEpoch != row.ownerEpoch || play.loopLimit <= play.completedSelections) return false;
        const auto remaining = play.loopLimit - play.completedSelections;
        if (remaining > 1 && !row.ordinaryChildHandoff && row.frontierChildService.Valid())
            PrepareOrdinaryNativeHandoff(engine, row, depth);
        // A speculative sibling is still revocable. Only expose the end of
        // a complete chain in the next publication window.
        if (const auto* future = row.ordinaryChildHandoff.get(); future && remaining > 1 &&
            // Music owns its crop and stop boundary until the last child is active.
            !HasMusicScheduleAncestor(engine, row) && future->withdrawFrom == SIZE_MAX && !future->entry.pendingEntry &&
            future->published.size() == remaining - 1 && future->predecessor == play.activeChild &&
            future->predecessorEpoch == play.activeChildEpoch)
            return childEnd(future->published.back(), end, true) &&
                end / engine.config.blockFrames <= QueueEarliestContinuationFrame(engine) / engine.config.blockFrames;
        if (row.frontierChildService.Valid())
            return remaining == 1 && childEnd(row.frontierChildService, end);
        if (!row.HasFeatureArrays()) return false;
        if (remaining == 1 && row.scheduleLeafCount > 1)
            return ResolveOrdinaryMembersEnd(engine, row, end);
        const auto* member = engine.FindPlayableMember(row, 0);
        auto* next = &row.PreparedLoopSound();
        for (unsigned i = 1; i < remaining; ++i) {
            if (!next->bank) return false;
            member = engine.FindQueueProgramMember(next->bank, 0);
            if (!member) return false;
            next = &next->bank->followingLoopSound;
        }
        return ResolvePreparedMemberEnd(engine, row, member, end);
    }
    return ResolvePreparedMemberEnd(engine, row, engine.FindPlayableMember(row, 0), end);
}

void PrepareOrdinaryNativeHandoff(harken::Engine& engine, harken::EnginePlayableServiceRow& row, std::size_t depth) noexcept {
    if (!IsOrdinaryContainerStart(row) || !row.HasFeatureArrays() || row.PreparedLoopSound().bank ||
        row.PreparedLoopSound().failure != harken::PlayableControlReason::None ||
        (row.phase != harken::EnginePlayableStartPhase::Started && row.phase != harken::EnginePlayableStartPhase::Filed &&
         row.phase != harken::EnginePlayableStartPhase::AwaitingArmAck) ||
        row.controlReason != harken::PlayableControlReason::None || row.pendingCancellationIntent) return;
    harken::ContainerPlaybackRow play{};
    if (!engine.containerPlayback.Capture(row.ownerInstance, &play) || !play.activeChild ||
        play.expectedScheduleEpoch != row.ownerEpoch ||
        (!row.ordinaryChildHandoff && !row.frontierChildService.Valid() && play.activeChild == row.activeLeafInstance &&
         engine.playableInstances.Classify(play.activeChild).kind == harken::PlayableKind::Sound)) return;
    const auto limit = OrdinaryLoopPreparationLimit(engine, row);
    for (;;) {
        auto* future = row.ordinaryChildHandoff.get();
        if (future && (future->entry.pendingEntry || future->withdrawFrom != SIZE_MAX)) return;
        const auto count = future ? future->published.size() : 0u;
        if (play.loopLimit && play.completedSelections + count + 1u >= play.loopLimit) return;
        const auto previous = count ? future->published.back() : row.frontierChildService;
        std::uint64_t end = 0;
        if (previous.Valid()) {
            auto* child = engine.ResolvePlayableService(previous);
            if (!child || engine.ResolvePlayableService(child->parentService) != &row ||
                (!count && child->ownerInstance != play.activeChild) ||
                !ResolvePreparedChildEnd(engine, *child, end, depth + 1u) || end <= child->startFrame) return;
        } else if (!ResolveOrdinaryMembersEnd(engine, row, end)) return;
        if (end < engine.timelinePool.PublishCutoffFrame() || end >= limit ||
            end / engine.config.blockFrames <= engine.mixer.BlocksRendered()) return;
        harken::OrdinaryContainerNavigation navigation{};
        if (!CaptureOrdinaryContainerNavigation(engine.playableInstances, engine.containerPlayback, row, navigation) || navigation.count != 1) return;
        std::uint64_t retry = 0;
        harken::LogicCommitSequence ticket = 0;
        auto trees = engine.UseDeferredTrees(row.Invocation().actionFiring, row.Invocation().deferredTreeOwner);
        (void)StartContainerLoopSuccessorAttempt(engine, row, navigation.nodes[0], end, &retry, &ticket,
            &row.PreparedLoopSound(), static_cast<std::uint32_t>(count + 1u), true);
        if (!row.ordinaryChildHandoff || row.ordinaryChildHandoff->published.size() <= count) return;
    }
}

void PrepareOrdinarySoundMembers(harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept {
    if (row.ordinaryChildHandoff) return;
    if (!IsOrdinaryContainerStart(row) || !row.HasFeatureArrays() ||
        row.frontierChildService.Valid() || row.scheduleAggregate != nullptr || row.rootInstance != row.ownerInstance ||
        row.selectionCount == 0 || row.containerInstances[row.selectionCount - 1u] != row.ownerInstance ||
        row.scheduleLeafCount > 1 || row.activeLeafInstance == 0 ||
        row.controlReason != harken::PlayableControlReason::None || row.pendingCancellationIntent != 0 ||
        (row.phase != harken::EnginePlayableStartPhase::Filed && row.phase != harken::EnginePlayableStartPhase::AwaitingArmAck && row.phase != harken::EnginePlayableStartPhase::Started))
        return;
    if (row.parentService.Valid()) {
        const auto* parent = engine.ResolvePlayableService(row.parentService);
        if (parent == nullptr) return;
    } else if (row.selectionCount != 1 || row.scheduleLeafCount != 0) return;
    if (row.phase != harken::EnginePlayableStartPhase::Started) {
        const auto* parent = engine.ResolvePlayableService(row.parentService);
        harken::TimelineArmObservation initial{};
        if (!engine.timelineArms.Observe(row.arm, &initial)) return;
        const bool initialNestedArm = parent && IsOrdinaryContainerStart(*parent) &&
            (engine.ResolvePlayableService(parent->frontierChildService) == &row ||
             (parent->ordinaryChildHandoff && std::any_of(parent->ordinaryChildHandoff->published.begin(),
                 parent->ordinaryChildHandoff->published.end(), [&](const auto& ref) { return engine.ResolvePlayableService(ref) == &row; }))) &&
            (initial.state == harken::ArmState::PendingApply || initial.state == harken::ArmState::Armed);
        if (!initialNestedArm && initial.state != harken::ArmState::Published &&
            initial.state != harken::ArmState::AudioClaimed && !initial.startedBlockSequence) return;
    }
    harken::ContainerPlaybackRow playback{};
    if (!engine.containerPlayback.Capture(row.ownerInstance, &playback) ||
        playback.activeChild != row.activeLeafInstance || playback.expectedScheduleEpoch != row.ownerEpoch) return;
    const auto* lease = row.Invocation().packLease.leaseToken != 0 ? &row.Invocation().packLease : nullptr;
    if (!RefreshPreparedLoopSelections(engine, row)) return;
    const auto limit = OrdinaryLoopPreparationLimit(engine, row);
    auto* next = &row.PreparedLoopSound();
    const auto* member = engine.FindPlayableMember(row, 0);
    auto preceding = playback.activeChild;
    auto epoch = playback.activeChildEpoch;
    auto anchor = row.startFrame;
    auto count = static_cast<std::uint64_t>(playback.completedSelections) + 1u;
    bool marker = row.zeroWorkMarker && row.hasZeroWorkCompletion;
    while ((marker || member != nullptr) && (playback.loopLimit == 0 || count < playback.loopLimit)) {
        if (next->bank == nullptr) {
            if (next->precedingChild == preceding) return;
            auto start = row.zeroWorkCompletionFrame;
            if (!marker) {
                harken::KnownCompletionFactsV1 facts{};
                std::uint64_t length = 0;
                if (member->completion.leafInstance != preceding || member->completion.leafEpoch != epoch ||
                    !ResolveQueueCompletionFacts(engine, *member, lease, facts) ||
                    harken::ResolveKnownCompletionDuration(facts, &length) != harken::CompletionPredictability::KnownFinite ||
                    length == 0 || anchor > UINT64_MAX - length) return;
                start = anchor + length;
            }
            if (start < engine.timelinePool.PublishCutoffFrame() || start >= limit ||
                start / engine.config.blockFrames <= engine.mixer.BlocksRendered()) return;
            std::uint64_t retryFrame = 0;
            harken::LogicCommitSequence deferredTicket = 0;
            auto trees = engine.UseDeferredTrees(row.Invocation().actionFiring, row.Invocation().deferredTreeOwner);
            next->precedingChild = preceding;
            next->precedingEpoch = epoch;
            const auto result = StartContainerLoopSuccessorAttempt(engine, row, {row.ownerInstance, row.selectionCount - 1u},
                start, &retryFrame, &deferredTicket, next, static_cast<std::uint32_t>(count - playback.completedSelections));
            if (result == ContainerLoopSuccessorStatus::Refused) next->failure = harken::PlayableControlReason::StartRefused;
            if (result == ContainerLoopSuccessorStatus::Invalidated) next->failure = harken::PlayableControlReason::ContentRevision;
            if (result == ContainerLoopSuccessorStatus::Deferred) next->precedingChild = 0;
            if (result == ContainerLoopSuccessorStatus::RetryAtFrame) {
                next->streamFloor = retryFrame;
                next->streamTicket = deferredTicket;
            }
            if (next->bank == nullptr) return;
        }
        marker = false;
        member = engine.FindQueueProgramMember(next->bank, 0);
        if (member == nullptr) return;
        preceding = member->completion.leafInstance;
        epoch = member->completion.leafEpoch;
        anchor = member->startFrame;
        next = &next->bank->followingLoopSound;
        ++count;
    }
}

void PrepareKnownOrdinarySoundHandoff(harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept {
    PrepareOrdinarySoundMembers(engine, row);
    PrepareOrdinaryNativeHandoff(engine, row);
    if (row.parentService.Valid() && row.HasFeatureArrays() && row.PreparedLoopSound().bank) {
        auto* parent = engine.ResolvePlayableService(row.parentService);
        if (parent && parent->frontierChildService.owner == row.ownerInstance)
            PrepareOrdinaryNativeHandoff(engine, *parent);
    }
}

bool PromotePreparedLoopSound(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    const harken::ContainerPlaybackRow& playback) noexcept {
    auto& future = row.PreparedLoopSound();
    auto* member = engine.FindQueueProgramMember(future.bank, 0);
    if (member == nullptr || !row.selectionCommitted || playback.activeChild != 0 ||
        playback.lastConsumedChild != future.precedingChild || playback.lastConsumedChildEpoch != future.precedingEpoch ||
        playback.lastConsumedOutcomeOrdinal == 0) return false;
    OrdinaryRetirementReservation retiring{engine};
    harken::StableStoragePreparation relationBacking;
    if (!retiring.Prepare(row, future.precedingChild) ||
        !engine.PrepareMemberRelationWrite(1, &relationBacking) ||
        !engine.PreparePlayableMemberBinding(row, 0, future.bank->members[0])) return true;
    const auto relationUse = relationBacking.Use();
    const auto child = engine.playableInstances.Classify(member->completion.leafInstance);
    if (!child.live || child.scheduleEpoch != member->completion.leafEpoch ||
        child.parent != row.ownerInstance || !harken::PlayableTreeExecutor::ServiceActiveChild(
            engine.playableInstances, engine.containerPlayback, row.ownerInstance, member->completion.leafInstance))
        return false;
    retiring.Commit(row);
    ClearOrdinaryCurrentProgram(row);
    if (!BindSinglePlayableProgram(engine, row, *future.bank, 0)) return false;
    row.ticket = row.schedule.transactionId;
    row.selectionDeltas[0] = future.selection;
    row.selectionDeltaCount = 1;
    row.selectionCommitted = false;
    row.hasZeroWorkCompletion = false;
    row.zeroWorkMarker = false;
    row.zeroWorkCompletionFrame = 0;
    const auto prefix = row.selectionCount - 1u;
    row.selectedChildOrdinals[prefix] = future.ordinal;
    row.selectionPath[prefix] = MakeContainerSelectionPathNode(playback.containerStableId, future.ordinal);
    row.terminalObserved = false;
    row.pendingFutureCount = 1;
    // The native install already publishes this arm before its scheduled frame.
    row.phase = harken::EnginePlayableStartPhase::Filed;
    future = std::exchange(future.bank->followingLoopSound, {});
    ++row.containerLoopIteration;
    return true;
}

bool ContinueContainerLoopIfNeeded(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept {
    if (!IsOrdinaryContainerStart(row)) {
        return false;
    }
    const auto fail = [&](harken::PlayableControlReason reason) noexcept {
        row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
        row.controlReason = reason;
        row.phase = harken::EnginePlayableStartPhase::Cancelling;
        row.pendingFutureCount = 0;
        return true;
    };
    harken::OrdinaryContainerNavigation navigation{};
    if (!CaptureOrdinaryContainerNavigation(engine.playableInstances, engine.containerPlayback, row, navigation)) {
        return fail(harken::PlayableControlReason::ContentRevision);
    }
    for (std::uint32_t index = navigation.count; index-- > 0;) {
        const auto& top = navigation.nodes[index];
        const auto container = top.instance;
        const auto instance = engine.playableInstances.Classify(container);
        harken::ContainerPlaybackRow playback{};
        if (!instance.live || !engine.containerPlayback.Capture(container, &playback)) {
            return fail(harken::PlayableControlReason::ContentRevision);
        }
        auto* next = row.ordinaryChildHandoff.get();
        const auto decision = DecideContainerLoop(instance, playback, next);
        switch (decision.step) {
        case harken::LoopStep::Yield: return false;
        case harken::LoopStep::Wait: return true;
        case harken::LoopStep::Reject: return fail(decision.reason);
        case harken::LoopStep::Select: break;
        case harken::LoopStep::Complete: {
            if (!PublishNaturalPlayableCompletion(
                    engine, container, playback.lastConsumedOutcomeOrdinal) ||
                (playback.phase < harken::ContainerPlaybackPhase::LogicalComplete &&
                 !engine.containerPlayback.MarkLogicalComplete(container)) ||
                (instance.parent != 0 &&
                 !ConsumeNaturalContainerChild(engine, instance.parent, container))) {
                return fail(harken::PlayableControlReason::StartRefused);
            }
            continue;
        }
        case harken::LoopStep::Adopt: {
            const auto ref = next->published.front();
            auto* child = engine.ResolvePlayableService(ref);
            const auto* record = FindDirectScheduleAggregateChild(row, ref.owner, ref.epoch);
            if (!record || !harken::Engine::SameSelectionServiceReference(record->service, ref))
                return fail(harken::PlayableControlReason::ContentRevision);
            const auto ordinal = record->logicalComplete &&
                record->outcome.kind == harken::PlayableTerminalKind::NaturalCompletion
                ? record->outcome.naturalCompletionOrdinal : 0;
            if (!child && !ordinal) return fail(harken::PlayableControlReason::StartRefused);
            OrdinaryRetirementReservation retiring{engine};
            const bool retireCurrent = !row.frontierChildService.Valid();
            if (retireCurrent && !retiring.Prepare(row, next->predecessor)) return true;
            const bool activated = !ordinal && child
                ? harken::PlayableTreeExecutor::ServiceActiveChild(engine.playableInstances, engine.containerPlayback,
                    row.ownerInstance, child->ownerInstance)
                : engine.containerPlayback.SetActiveChild(row.ownerInstance, record->service.owner, record->service.epoch);
            if (!activated) return fail(harken::PlayableControlReason::StartRefused);
            if (retireCurrent) {
                retiring.Commit(row);
                // Ancestor member references retain their bindings until the
                // next direct rebind or the owner's release.
                ClearOrdinaryCurrentProgram(row);
            }
            row.frontierChildService = ref;
            row.activeLeafInstance = 0;
            row.terminalObserved = false;
            row.phase = harken::EnginePlayableStartPhase::Started;
            row.controlLifecycle = harken::PlayableControlLifecycle::Active;
            row.selectedChildOrdinals[top.pathPrefixCount] = record->stableLeafOrdinal;
            row.selectionPath[top.pathPrefixCount] = MakeContainerSelectionPathNode(
                playback.containerStableId, record->stableLeafOrdinal);
            ++row.containerLoopIteration;
            next->predecessor = ref.owner;
            next->predecessorEpoch = ref.epoch;
            next->published.erase(next->published.begin());
            if (next->withdrawFrom != SIZE_MAX) --next->withdrawFrom;
            if (next->published.empty() && !next->entry.pendingEntry) row.ordinaryChildHandoff.reset();
            if (ordinal) {
                if (engine.containerPlayback.ConsumeNaturalSelectionOutcome(row.ownerInstance,
                        record->service.owner, record->service.epoch, ordinal) !=
                    harken::ContainerPlaybackTable::ChildOutcomeStatus::Accepted)
                    return fail(harken::PlayableControlReason::StartRefused);
                ++index;
                continue;
            }
            return true;
        }
        }
        if (row.HasFeatureArrays() && !RefreshPreparedLoopSelections(engine, row)) return true;
        if (row.HasFeatureArrays() && row.PreparedLoopSound().failure != harken::PlayableControlReason::None)
            return fail(row.PreparedLoopSound().failure);
        if (row.HasFeatureArrays() && row.PreparedLoopSound().bank != nullptr)
            return PromotePreparedLoopSound(engine, row, playback) || fail(harken::PlayableControlReason::StartRefused);
        const ContainerLoopSuccessorStatus status =
            StartContainerLoopSuccessor(engine, row, top);
        if (status == ContainerLoopSuccessorStatus::NaturalEnd) {
            if (!PublishNaturalPlayableCompletion(engine, container, playback.lastConsumedOutcomeOrdinal) ||
                (playback.phase < harken::ContainerPlaybackPhase::LogicalComplete &&
                 !engine.containerPlayback.MarkLogicalComplete(container)) ||
                (instance.parent != 0 && !ConsumeNaturalContainerChild(engine, instance.parent, container)))
                return fail(harken::PlayableControlReason::StartRefused);
            continue;
        }
        if (status == ContainerLoopSuccessorStatus::Deferred) {
            return true;
        }
        if (status == ContainerLoopSuccessorStatus::Refused) {
            return fail(harken::PlayableControlReason::StartRefused);
        }
        if (status == ContainerLoopSuccessorStatus::Invalidated) {
            return fail(harken::PlayableControlReason::ContentRevision);
        }
        ++row.containerLoopIteration;
        return true;
    }
    return false;
}

// Promote a real leaf completion to the nearest Container parent. Timeline
// completion only wakes the logic thread; it is not the parent authority.
bool ConsumeCurrentContainerChildCompletion(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t outcomeOrdinal) noexcept {
    if (IsOrdinaryContainerStart(row)) {
        harken::OrdinaryContainerNavigation navigation{};
        if (!CaptureOrdinaryContainerNavigation(engine.playableInstances, engine.containerPlayback, row, navigation)) {
            row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
            row.controlReason = harken::PlayableControlReason::ContentRevision;
            row.phase = harken::EnginePlayableStartPhase::Cancelling;
            row.pendingFutureCount = 0;
            return false;
        }
        auto current = row.activeLeafInstance;
        for (std::uint32_t depth = 0;
             current != 0 && depth < engine.playableInstances.Capacity(); ++depth) {
            if (!PublishNaturalPlayableCompletion(engine, current, outcomeOrdinal)) {
                return false;
            }
            const auto view = engine.playableInstances.Classify(current);
            // Deferred cleanup may remove arms; the published event remains authoritative.
            outcomeOrdinal = view.terminalOutcome.naturalCompletionOrdinal;
            if (view.parent == 0) return true;
            const auto parent = engine.playableInstances.Classify(view.parent);
            if (!parent.live) return false;
            if (parent.kind == harken::PlayableKind::Container ||
                FindScheduleAggregateService(engine, view.parent) != nullptr) {
                return ConsumeNaturalContainerChild(engine, view.parent, current);
            }
            current = view.parent;
        }
        return false;
    }
    if (row.activeLeafInstance == 0 || outcomeOrdinal == 0) return false;
    harken::PlayableInstanceHandle current = row.activeLeafInstance;
    harken::PlayableInstanceView currentView =
        engine.playableInstances.Classify(current);
    if (!currentView.live) return false;
    if (currentView.lifecycle == harken::PlayableLifecycle::Active) {
        if (!engine.playableInstances.SetTerminalOutcome(
                current,
                {harken::PlayableTerminalKind::NaturalCompletion, VN_OK,
                 static_cast<std::uint32_t>(outcomeOrdinal), outcomeOrdinal}) ||
            !engine.playableInstances.AdvanceLifecycle(
                current, harken::PlayableLifecycle::LogicalComplete)) {
            return false;
        }
        currentView = engine.playableInstances.Classify(current);
    }
    while (currentView.live && currentView.parent != 0) {
        const harken::PlayableInstanceHandle parent = currentView.parent;
        const harken::PlayableInstanceView parentView =
            engine.playableInstances.Classify(parent);
        if (!parentView.live) return false;
        if (FindScheduleAggregateService(engine, parent) != nullptr)
            return ConsumeNaturalContainerChild(engine, parent, current);
        if (parentView.kind == harken::PlayableKind::Container) {
            return ConsumeNaturalContainerChild(engine, parent, current);
        }
        if (parentView.lifecycle == harken::PlayableLifecycle::Active) {
            if (!engine.playableInstances.SetTerminalOutcome(
                    parent,
                    {harken::PlayableTerminalKind::NaturalCompletion, VN_OK,
                     static_cast<std::uint32_t>(outcomeOrdinal), outcomeOrdinal}) ||
                !engine.playableInstances.AdvanceLifecycle(
                    parent, harken::PlayableLifecycle::LogicalComplete)) {
                return false;
            }
        }
        current = parent;
        currentView = engine.playableInstances.Classify(current);
    }
    return true;
}

} // namespace harken_api
