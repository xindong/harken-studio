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

#include "../action/EntryOwnership.h"
#include "VariableControlInitial.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/PlaybackTemplates.h"
#include "../playback/PlaybackTypes.h"
#include "../playback/StartPublication.h"
#include "../playback/VoiceInstall.h"
#include "../playback/VoicePublication.h"

namespace harken_api {}
using namespace harken_api;

namespace harken {
static bool PreparePendingOrdinaryVoiceBacking(Engine& engine,
    const EnginePlayableServiceRow& row, const PlayableWorldViewV1* world,
    CapturedTimelineVoiceInstall* out, ParamSystem::BackingPreparation* bindingBacking) noexcept {
    namespace backing = native_backing;
    if (out == nullptr) return false;
    if (out->HasStorage()) return true;
    const bool pack = world == nullptr;
    backing::Limits limits{};
    limits.currentScheduleDepth = limits.directFutureScheduleDepth = pack
        ? WorldCapacitySummaryV1{}.maxTrackSegmentScheduleDepth : world->maxTrackSegmentScheduleDepth;
    limits.immediateFutureSides = limits.queueRoleCapacity = UINT32_MAX;
    const backing::AuthorityStamp stamp{row.Invocation().worldGeneration, pack
        ? row.Invocation().packPlaybackView.WorldSemanticFingerprint() : world->identity.runtimeSemanticFingerprint};
    std::vector<backing::MemoEntry> memo;
    try {
        for (;;) {
            backing::MemoWorkspace workspace(memo.data(), memo.size());
            const auto result = pack
                ? backing::Counter(backing::PackContent(row.Invocation().packPlaybackView), limits, workspace).Count(row.root, stamp)
                : backing::Counter(backing::WorldContent(*world, &engine.bindings), limits, workspace)
                    .Count(row.root, stamp);
            if (result.status == backing::Status::WorkspaceExhausted) {
                if (memo.size() > memo.max_size() / 2u || !engine.AllowNativeBackingAllocation()) return false;
                memo.resize(memo.empty() ? 64u : memo.size() * 2u);
                continue;
            }
            if (!result || !engine.AllowNativeBackingAllocation()) return false;
            const auto& columns = result.profile.voice;
            if (!engine.PrepareVoiceBindingResolutionStorage(columns.bindings)) return false;
            ParamSystem::BackingPreparation candidate;
            if (!engine.params.PrepareBindingBacking(columns.bindings, &candidate)) return false;
            if (CapturedTimelineVoiceInstallBuilder::Reserve(
                columns.bindings,
                columns.path, columns.sends,
                std::min({columns.effects, engine.config.fxSlotsPerVoice, kTimelineMaxVoiceEffects}), out) != PlayableStartStatus::Accepted) return false;
            *bindingBacking = std::move(candidate);
            return true;
        }
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return false;
    }
}

bool PreparePendingOrdinaryMemberDirectories(Engine& engine, EnginePlayableServiceRow& row,
    const Engine::OriginalPendingOrdinarySelectionHolder& holder, std::uint32_t childCount) noexcept {
    const auto prepare = [&engine](EnginePlayableServiceRow& service) noexcept {
        // Future ordinary services need their feature storage before the old
        // source retires. Plain member directories do not own that requirement.
        if (!service.HasFeatureArrays() &&
            (engine.playableServices.PreparedUseActive() || !service.PrepareFeatureArrays())) return false;
        return engine.PreparePlayableMemberDirectory(service);
    };
    if (!prepare(row)) return false;
    if (childCount == 0) return true;
    auto retiring = holder.retiredServices;
    auto retiringCount = holder.retiredServiceCount;
    if (retiringCount == 0 && !holder.sourceRetired) {
        auto next = row.frontierChildService;
        while (next.Valid()) {
            auto* service = engine.ResolvePlayableService(next);
            if (service == nullptr || retiringCount == retiring.size()) return false;
            retiring[retiringCount++] = next;
            next = service->frontierChildService;
        }
    }
    // Prepare the slots that the existing first-free policy can reuse after retirement.
    // Retiring children count toward capacity; they do not need duplicate service slots.
    for (auto& service : engine.playableServices) {
        if (&service == &row || service.quarantined) continue;
        const bool reusable = Engine::PlayableServiceReusable(service) ||
            (service.identity.generation != UINT64_MAX &&
             std::any_of(retiring.begin(), retiring.begin() + retiringCount,
                [&](const EnginePlayableServiceReference& reference) noexcept {
                    return engine.ResolvePlayableService(reference) == &service;
                }));
        if (!reusable) continue;
        if (!prepare(service)) return false;
        if (--childCount == 0) return true;
    }
    const auto previous = engine.playableServices.size();
    if (childCount > UINT32_MAX - previous ||
        !engine.playableServices.ConstructThrough(previous + childCount,
            [&](std::uint32_t required) noexcept {
                return engine.PreparePlayableServiceDependencies(required);
            })) return false;
    if (!engine.InitializePlayableServiceRows(previous)) return false;
    for (auto slot = previous; slot < previous + childCount; ++slot)
        if (!prepare(engine.playableServices[slot])) return false;
    return true;
}

Engine::PendingOrdinarySelectionResult Engine::ServicePendingOrdinarySelections(
    EngineImmediateEntryAttempt& attempt, std::uint64_t anchor,
    VnRuntimeFaultCategory* failureCategory) noexcept {
    using Result = PendingOrdinarySelectionResult;
    const auto refuse = [&](VnRuntimeFaultCategory category) {
        if (failureCategory != nullptr) *failureCategory = category;
        return Result::Refused;
    };
    if (failureCategory != nullptr) *failureCategory = VN_RUNTIME_FAULT_INTERNAL_STATE;
    if (!MatchesPendingSelectionCensus(attempt)) return Result::Refused;
    if (anchor == UINT64_MAX) return refuse(VN_RUNTIME_FAULT_GENERATION_EXHAUSTED);
    const auto reject = [&](VnResult status) noexcept {
        for (auto& member : playableServices) {
            if (member.PendingImmediateCohortRoot() != attempt.root ||
                member.phase != EnginePlayableStartPhase::PendingImmediateEntry) continue;
            if (member.arm.Valid()) (void)AbortTimelineArm(*this, member.arm);
            member.pendingImmediateEntry = false;
            member.phase = EnginePlayableStartPhase::Cancelling;
            member.controlLifecycle = PlayableControlLifecycle::FailingSourceActive;
            member.controlReason = PlayableControlReason::StartRefused;
            member.Invocation().actionTerminalResult = status;
            member.Invocation().actionTerminalReason = ActionTerminalReason::RuntimeError;
        }
        return Result::Rejected;
    };
    const auto temporary = [](VnResult status) noexcept {
        return status == VN_BACKPRESSURE || status == VN_NO_VOICE || status == VN_NO_STREAM ||
            status == VN_NO_EFFECT;
    };
    for (std::uint32_t index = 0; index < attempt.selectionProducerCount; ++index) {
        const auto& cell = attempt.selectionProducers[index];
        if (cell.returned || cell.variableControl) continue;
        auto* producer = FindFrontierAttempt(*this, cell.token);
        auto* batch = ResolvePendingSelectionCensusProducer(cell);
        if (producer == nullptr || producer->row == nullptr || batch == nullptr || !batch->Accepted())
            return Result::Refused;
        if (producer->storage.initialSelection.preparation.mode == EngineSelectionPreparationMode::Legacy)
            continue;
        auto& row = *producer->row;
        auto* holder = PendingOrdinarySelectionFor(producer->storage);
        if (holder == nullptr || !holder->accepted || !MatchesPendingOrdinarySelection(*holder, producer->storage, row) ||
            producer->storage.phase != EngineFrontierAttemptPhase::PrivateCommitted || row.queueMode ||
            row.selectionCount == 0 || row.selectionCount > row.selectedChildOrdinals.size() ||
            row.containerInstanceCount != row.selectionCount ||
            !row.pendingImmediateEntry || row.phase != EnginePlayableStartPhase::PendingImmediateEntry)
            return Result::Refused;
        auto* oldResource = ResolvePlayableService(holder->resourceReference);
        if (holder->sourceRetired) {
            if (!holder->retirement.StorageReturned() ||
                !originalSourceSubmissions.PendingInstalledSourceRetirementSettled(holder->retirement, holder->arm) ||
                holder->source.Valid() || holder->body.Valid() || !row.ordinaryFinalSourceTransferred ||
                row.arm.Valid() || row.renderHandle != 0 || row.releaseObserver.Valid() ||
                playableInstances.Classify(row.activeLeafInstance).live) return Result::Refused;
        } else if (oldResource == nullptr || !holder->resource.Valid() ||
            !SameSelectionServiceReference(holder->resource.FactoryReference(), holder->resourceReference) ||
            oldResource->invocation != row.invocation || oldResource->invocationGeneration != row.invocationGeneration ||
            !SameOriginalSingleArm(holder->arm, oldResource->arm) ||
            (row.frontierChildService.Valid() && ResolvePlainInitialForwardedResource(*this, row, true) != oldResource))
            return Result::Refused;
        if (!CancelPendingOrdinarySelectionCandidate(*holder)) return Result::Waiting;
        if (!holder->retirement.Valid() && !holder->sourceRetired) {
            TimelineArmObservation installed{};
            if (!timelineArms.Observe(holder->arm, &installed)) return Result::Refused;
            if (installed.state == ArmState::PendingApply) return Result::Waiting;
            if (installed.state != ArmState::Armed ||
                !originalSourceSubmissions.IsOriginalInstalledSourceCurrent(holder->source, oldResource->renderHandle))
                return Result::Refused;
        }
        if (batch->CertifyMaterialized(batch->MaterializedFrame(), row.selectedChildOrdinals.data(), row.selectionCount) &&
            batch->MaterializedFrame() == anchor) continue;
        if (!batch->CancelReplacement() || batch->BeginReplacement() != SelectionMemoryStatusV1::Ok)
            return Result::Waiting;
        const bool pack = row.containerLoopAuthorityKind == PlayableExecutionAuthorityKind::Pack;
        const auto* world = pack ? nullptr : ContainerLoopWorld(*this, row);
        if ((!pack && world == nullptr) || (pack && packComposition.ValidateLease(row.Invocation().packLease) != VN_OK))
            return Result::Refused;
        const auto authority = pack ? PlayableExecutionAuthority::Pack(row.Invocation().packPlaybackView)
            : PlayableExecutionAuthority::Current(*world);
        const auto& identity = producer->storage.initialSelection.identity;
        std::array<std::uint32_t, kSelectionPathNodeCapacity> ordinals{};
        std::array<SelectionPathNodeV1, kSelectionPathNodeCapacity> path{};
        std::uint32_t selectionCount = 0;
        auto current = row.root;
        PlayableRefV1 firstChild{};
        while (current.kind == PlayableKindV1::Container) {
            if (selectionCount == path.size()) return Result::Refused;
            ContainerTraversalRequest request{identity.world, identity.worldSemanticFingerprint, identity.rootStableId,
                row.Invocation().invocationEmitter, identity.callerSeed, identity.acceptedPostOrdinal, selectionCount,
                selectionCount == 0 ? nullptr : path.data(), selectionCount == 0 ? 0 : ordinals[selectionCount - 1u],
                identity.ticket, identity.eventBegin + selectionCount, anchor, 0,
                ContainerTraversalOwnership::PreparedToken, nullptr, nullptr,
                {EngineSelectionPreparationMode::PendingReplacement, batch}, nullptr};
            const auto traverse = [&](const auto& view) noexcept {
                return PrepareSharedContainerSelectionStep(*this, authority, view,
                    ClassifySharedContainerTraversalStep(*this, authority, view, current), request);
            };
            const auto selected = pack ? traverse(row.Invocation().packPlaybackView) : traverse(*world);
            if (selected.status != ContainerTraversalStatus::Ok || selected.child == nullptr || selected.program == nullptr ||
                (selected.program->mode != ContainerModeV1::Random && selected.program->mode != ContainerModeV1::Sequence))
                return refuse(selected.selectionStatus == SelectionMemoryStatusV1::Capacity
                    ? VN_RUNTIME_FAULT_CAPACITY
                    : selected.selectionStatus == SelectionMemoryStatusV1::RuntimeRecreateRequired
                        ? VN_RUNTIME_FAULT_GENERATION_EXHAUSTED : VN_RUNTIME_FAULT_INTERNAL_STATE);
            ordinals[selectionCount] = selected.selectedChildOrdinal;
            path[selectionCount++] = selected.pathNode;
            current = selected.canonicalChild;
            if (selectionCount == 1) firstChild = current;
        }
        if (current.kind != PlayableKindV1::Sound || selectionCount == 0) return Result::Refused;
        const auto sealed = batch->SealReplacement(anchor, ordinals.data(), selectionCount);
        if (sealed != SelectionMemoryStatusV1::Ok)
            return refuse(sealed == SelectionMemoryStatusV1::Capacity ? VN_RUNTIME_FAULT_CAPACITY
                : sealed == SelectionMemoryStatusV1::RuntimeRecreateRequired
                    ? VN_RUNTIME_FAULT_GENERATION_EXHAUSTED : VN_RUNTIME_FAULT_INTERNAL_STATE);
        if (selectionCount == row.selectionCount &&
            std::equal(ordinals.begin(), ordinals.begin() + selectionCount, row.selectedChildOrdinals.begin()) &&
            !holder->retirement.Valid()) {
            if (batch->InstallReplacement() != SelectionMemoryStatusV1::Ok) return Result::Waiting;
            producer->storage.initialSelection.executeFrame = anchor;
            continue;
        }
        const auto cut = pack
            ? playablePropertyCutScratch.Resolve(row.Invocation().packPlaybackView, row.root, ordinals.data(), selectionCount)
            : playablePropertyCutScratch.Resolve(*world, row.root, ordinals.data(), selectionCount);
        if (cut != ResolvedPlayablePropertyCutStatusV1::Ok) return Result::Refused;
        const auto actualLeaf = playablePropertyCutScratch.View().leaf;
        if (!holder->replacementVoice.HasStorage()) {
            if (holder->sourceRetired || holder->retirement.Valid()) return Result::Refused;
            if (!PreparePendingOrdinaryVoiceBacking(*this, row, world, &holder->replacementVoice, &holder->nativeBindingBacking))
                return Result::Waiting;
        }
        TimelineVoiceInstallDesc voice{};
        const auto built = ::BuildTimelineVoiceInstallFromCut(*this, playablePropertyCutScratch.View(), &voice,
            pack ? &row.Invocation().packLease : nullptr, false, &holder->replacementVoice);
        if (built != PlayableStartStatus::Accepted) {
            switch (built) {
            case PlayableStartStatus::Capacity: return reject(VN_INVALID_CONFIG);
            case PlayableStartStatus::InvalidInput: return reject(VN_INVALID_ARG);
            case PlayableStartStatus::MediaMismatch: return reject(VN_BAD_CURRENT_WORLD);
            case PlayableStartStatus::CapabilityUnavailable: return reject(VN_CAPABILITY_UNAVAILABLE);
            default: return Result::Refused;
            }
        }
        for (std::uint32_t effect = 0; effect < voice.effectCount; ++effect) {
            std::uint32_t demand = 1;
            for (std::uint32_t prior = 0; prior < effect; ++prior)
                demand += voice.effects[prior].type == voice.effects[effect].type;
            const auto limit = effectBank.ConfiguredLimitOf(voice.effects[effect].type);
            if (limit != 0 && demand > limit) return reject(VN_INVALID_CONFIG);
        }
        const auto preflight = PreflightTimelineVoiceStart(*this, voice);
        if (preflight != VN_OK && !temporary(preflight)) return reject(preflight);
        if (!PreparePendingOrdinaryMemberDirectories(*this, row, *holder, selectionCount - 1u))
            return Result::Waiting;
        if (holder->nativeReplacement.Empty()) {
            if (holder->sourceRetired || holder->retirement.Valid()) return Result::Refused;
            if (!holder->nativeReplacement.Construct(1, 0,
                    [&]() noexcept { return AllowNativeBackingAllocation(); })) return Result::Waiting;
        }
        if (!holder->nativeVoiceBacking.Valid()) {
            if (holder->sourceRetired || holder->retirement.Valid()) return Result::Refused;
            if (!voices.PrepareSlotBacking(1, &holder->nativeVoiceBacking)) return Result::Waiting;
        }
        if (!holder->nativePlayBacking.Valid()) {
            if (holder->sourceRetired || holder->retirement.Valid()) return Result::Refused;
            if (!PrepareActionPlayBacking(1, 0, &holder->nativePlayBacking)) return Result::Waiting;
        }
        if (!holder->nativeMemberBacking.Valid() || !holder->nativeRelationBacking.Valid() ||
            !holder->nativeProgramBacking.Valid() ||
            !holder->nativeScheduleBacking.Valid()) {
            if (holder->sourceRetired || holder->retirement.Valid()) return Result::Refused;
            if ((!holder->nativeMemberBacking.Valid() && !PreparePlayableMemberBacking(1, &holder->nativeMemberBacking)) ||
                (!holder->nativeRelationBacking.Valid() && !PrepareMemberRelationBacking(1, &holder->nativeRelationBacking)) ||
                (!holder->nativeProgramBacking.Valid() && !PrepareQueueProgramBankBacking(1, &holder->nativeProgramBacking)) ||
                (!holder->nativeScheduleBacking.Valid() && !queueScheduleStorage.Prepare({1, 1}, 1,
                    &holder->nativeScheduleBacking, [&]() noexcept { return AllowNativeBackingAllocation(); })))
                return Result::Waiting;
        }
        const ParamSystem::PreparedUse preparedBindingBacking(params, &holder->nativeBindingBacking);
        const auto preparedVoiceBacking = holder->nativeVoiceBacking.Use();
        const auto preparedLedgerBacking = holder->nativeLedgerBacking.Use();
        const auto preparedMonitorBacking = holder->nativeMonitorBacking.Use();
        const auto preparedPlayBacking = holder->nativePlayBacking.Use();
        const auto preparedMemberBacking = holder->nativeMemberBacking.Use();
        const auto preparedRelationBacking = holder->nativeRelationBacking.Use();
        const auto preparedProgramBacking = holder->nativeProgramBacking.Use();
        const auto preparedScheduleBacking = holder->nativeScheduleBacking.Use();
        if (!holder->sourceRetired) {
            if (!holder->retirement.Valid()) {
                if (!originalSourceSubmissions.IsOriginalInstalledSourceCurrent(holder->source, oldResource->renderHandle))
                    return Result::Waiting;
                ContainerPlaybackRow oldParent{};
                if (!containerPlayback.Capture(row.rootInstance, &oldParent) || oldParent.activeChild == 0 ||
                    oldParent.expectedScheduleEpoch != row.ownerEpoch) return Result::Refused;
                const auto oldChild = playableInstances.Classify(oldParent.activeChild);
                if (!oldChild.live || oldChild.parent != row.rootInstance ||
                    oldChild.scheduleEpoch != oldParent.activeChildEpoch) return Result::Refused;
                holder->retiredChild = oldParent.activeChild;
                holder->retiredChildEpoch = oldChild.scheduleEpoch;
                auto next = row.frontierChildService;
                auto* parent = &row;
                holder->retiredServiceCount = 0;
                while (next.Valid()) {
                    auto* service = ResolvePlayableService(next);
                    if (service == nullptr || service->invocation != row.invocation ||
                        service->invocationGeneration != row.invocationGeneration ||
                        ResolvePlayableService(service->parentService) != parent ||
                        holder->retiredServiceCount == holder->retiredServices.size()) return Result::Refused;
                    holder->retiredServices[holder->retiredServiceCount++] = next;
                    parent = service;
                    next = service->frontierChildService;
                }
                if (parent != oldResource) return Result::Refused;
                const auto retired = originalSourceSubmissions.RequestPendingInstalledSourceRetirementWithReceipt(
                    holder->source, holder->body, &holder->retirement);
                if (retired == OriginalSourceSubmissionRegistry::InstalledSourceRetirementRequest::Deferred)
                    return Result::Waiting;
                if (retired != OriginalSourceSubmissionRegistry::InstalledSourceRetirementRequest::Requested)
                    return Result::Refused;
            }
            if (!originalSourceSubmissions.PendingInstalledSourceRetirementSettled(holder->retirement, holder->arm))
                return Result::Waiting;
            if (!originalSourceSubmissions.ReturnPendingInstalledSourceRetirementStorage(holder->retirement, holder->arm))
                return Result::Waiting;
            holder->body.Release();
            holder->source.Release();
            if (!ReturnOriginalSingleSourcePreparationAfterPhysicalRelease(holder->arm) ||
                !DropTimelineArm(*this, holder->arm, mixer.BlocksRendered())) return Result::Waiting;
            const auto oldChild = holder->retiredChild;
            const auto state = playableInstances.Classify(oldChild);
            if (!state.live || state.parent != row.rootInstance || state.scheduleEpoch != holder->retiredChildEpoch)
                return Result::Refused;
            if (state.lifecycle < PlayableLifecycle::LogicalComplete &&
                (!playableInstances.SetTerminalOutcome(oldChild, {PlayableTerminalKind::ReplacementReset, VN_OK, 0}) ||
                 !playableInstances.AdvanceLifecycle(oldChild, PlayableLifecycle::LogicalComplete))) return Result::Waiting;
            const auto outcome = PlayableTreeExecutor::ServiceChildOutcome(
                playableInstances, containerPlayback, row.rootInstance, oldChild, state.scheduleEpoch, 0);
            if (outcome != ContainerPlaybackTable::ChildOutcomeStatus::Accepted &&
                outcome != ContainerPlaybackTable::ChildOutcomeStatus::Duplicate) return Result::Refused;
            (void)ClearTimelineVoiceInstallIdentity(oldResource->renderHandle);
            oldResource->ordinaryFinalSourceTransferred = true;
            oldResource->arm = {};
            oldResource->renderHandle = 0;
            oldResource->releaseObserver = {};
            oldResource->schedule.armToken = {};
            oldResource->activeLeafInstance = 0;
            // The original receipt and retired leaf discharge this source's final resource duty.
            row.ordinaryFinalSourceTransferred = true;
            row.arm = {};
            row.renderHandle = 0;
            row.releaseObserver = {};
            row.schedule.armToken = {};
            row.activeLeafInstance = 0;
            row.frontierChildService = {};
            // Detached outgoing services keep native retirement ownership, never entry eligibility.
            for (std::uint32_t index = 0; index < holder->retiredServiceCount; ++index) {
                auto* service = ResolvePlayableService(holder->retiredServices[index]);
                if (service == nullptr || service->invocation != row.invocation ||
                    service->invocationGeneration != row.invocationGeneration) return Result::Refused;
                service->ordinaryFinalSourceTransferred = true;
                service->pendingImmediateEntry = false;
                service->phase = EnginePlayableStartPhase::Cancelling;
                service->controlLifecycle = PlayableControlLifecycle::Cancelling;
            }
            holder->resource.Return();
            holder->sourceRetired = true;
        }
        // Retired services may outlive their storage fence, but require their old owner to end first.
        if (!PlayableTreeExecutor::RetirePlayableTreeBottomUp(playableInstances, containerPlayback,
                holder->retiredChild, PlayableTerminalKind::ReplacementReset)) return Result::Waiting;
        holder->retiredChild = 0;
        holder->retiredChildEpoch = 0;
        while (holder->retiredServiceCount != 0) {
            const auto index = holder->retiredServiceCount - 1u;
            const auto reference = holder->retiredServices[index];
            auto retired = reference;
            auto* service = ResolvePlayableService(reference);
            if (service != nullptr) {
                service->ordinaryFinalSourceTransferred = true;
                service->frontierChildService = {};
            }
            if (!RetireNestedVariableControlService(*this, retired) || ResolvePlayableService(reference) != nullptr)
                return Result::Waiting;
            holder->retiredServices[index] = {};
            --holder->retiredServiceCount;
        }
        auto* child = AcquireFrontierAttempt(*this, &holder->replacement);
        if (child == nullptr) return Result::Waiting;
        child->directExecution = true;
        child->continuationExecution = true;
        child->continuationService = holder->reference;
        child->continuationPartition = row.partition;
        child->continuationTransportEpoch = timelinePool.Epoch();
        const auto& currentEvent = row.event;
        child->continuationOrder = {anchor, row.ticket, row.Invocation().actionExecutionOrdinal,
            currentEvent.eventIndex, currentEvent.transactionOrdinal, currentEvent.subeventPhase, 0};
        child->authorityOwnerContext.engine = this;
        child->authorityOwnerContext.worldGeneration = row.Invocation().worldGeneration;
        child->authorityOwnerContext.pack = pack;
        child->authorityOwnerContext.packLease = row.Invocation().packLease;
        child->authorityOwnerContext.service = &row;
        if (!containerPlayback.Capture(row.rootInstance, &child->continuationParentSnapshot))
            return Result::Waiting;
        child->directExposureOwnerContext = {this, child};
        if (!RegisterFrontierPreparedOwner(*child, &child->directExposureOwnerContext,
                ValidatePreparedDirectExposureOwner, CommitPreparedDirectExposureOwner,
                CancelPreparedDirectExposureOwner)) return Result::Waiting;
        auto& tree = child->playableTreeExecutor;
        std::array<PlayableInstanceHandle, kSelectionPathNodeCapacity> containers{};
        containers[0] = row.rootInstance;
        EnginePlayableServiceRow* resource = &row;
        EnginePlayableServiceReference firstService{};
        if (selectionCount > 1) {
            if (firstChild.kind != PlayableKindV1::Container ||
                !tree.PrepareInstance(playableInstances, PlayableKind::Container, row.rootInstance)) return Result::Waiting;
            const auto nestedRoot = tree.PreparedInstanceHandle(0);
            const auto nestedEpoch = tree.PreparedInstanceEpoch(0);
            const auto loopLimit = [&](VnObjectId stableId) noexcept {
                return pack ? ReadPlayableLoopCount(row.Invocation().packPlaybackView, stableId)
                    : ReadPlayableLoopCount(*world, stableId);
            };
            const bool expanded = pack
                ? PrepareSharedPlayableFrontier(*this, tree, authority, row.Invocation().packPlaybackView,
                    firstChild, ordinals.data() + 1u, selectionCount - 1u, nestedRoot, nestedEpoch, loopLimit)
                : PrepareSharedPlayableFrontier(*this, tree, authority, *world, firstChild,
                    ordinals.data() + 1u, selectionCount - 1u, nestedRoot, nestedEpoch, loopLimit);
            if (!expanded) return Result::Waiting;
            for (std::uint32_t index = 1; index < selectionCount; ++index)
                containers[index] = tree.PreparedInstanceHandle(index - 1u);
            PreparedFrontierPath preparedPath{};
            preparedPath.path = path;
            preparedPath.ordinals = ordinals;
            preparedPath.containers = containers;
            preparedPath.selectionCount = 1;
            preparedPath.adoptedSelectionCount = selectionCount;
            const bool prepared = pack
                ? PrepareFrontierContainerPath(*this, *child, row, authority, row.Invocation().packPlaybackView,
                    firstChild, row.rootInstance, row.ownerEpoch, identity.worldSemanticFingerprint,
                    identity.callerSeed, identity.ticket, anchor, 0, preparedPath)
                : PrepareFrontierContainerPath(*this, *child, row, authority, *world,
                    firstChild, row.rootInstance, row.ownerEpoch, identity.worldSemanticFingerprint,
                    identity.callerSeed, identity.ticket, anchor, 0, preparedPath);
            if (!prepared || preparedPath.terminal.kind != PlayableKindV1::Sound ||
                preparedPath.selectionCount != selectionCount || !preparedPath.rootService.Valid()) return Result::Waiting;
            resource = ResolvePlayableService(preparedPath.resourceService);
            firstService = preparedPath.rootService;
            if (resource == nullptr) return Result::Waiting;
        } else if (!tree.PrepareInstance(playableInstances, PlayableKind::Sound, row.rootInstance)) return Result::Waiting;
        const auto newLeaf = tree.PreparedInstanceHandle(selectionCount - 1u);
        ObservePreparedContent(*this, tree, newLeaf, pack
            ? MonitorContentFor(row.Invocation().packPlaybackView, actualLeaf)
            : MonitorContentFor(*world, actualLeaf));
        const auto newLeafEpoch = tree.PreparedInstanceEpoch(selectionCount - 1u);
        if (resource != &row) resource->activeLeafInstance = newLeaf;
        OriginalPlayableServiceLifetimePin resourcePin;
        if (resource->identity.slot >= originalPlayableServiceLifetimeHolders.size() ||
            !originalPlayableServiceLifetimeHolders[resource->identity.slot].Borrow(&resourcePin)) return Result::Waiting;
        if (!PrepareNativeVoiceSide(*child, false, 1)) return Result::Waiting;
        auto& start = child->voiceStarts[0];
        auto& variablesCut = producer->storage.initialVariableCut;
        if (!variables.PreparePendingOrdinarySelectionReadCut(*this, *producer, attempt, anchor))
            return Result::Waiting;
        child->frontierProgramBank = ReserveQueueProgramBank(*this, {1, 1});
        auto* replacementMember = child->frontierProgramBank == nullptr ? nullptr
            : AcquireQueueProgramMember(*child->frontierProgramBank, 0);
        if (replacementMember == nullptr) return Result::Waiting;
        const auto installed = InstallTimelineVoiceStart(*this, holder->replacementVoice.Input(), newLeaf, anchor, row.rootInstance,
            row.rootInstance, nullptr, nullptr, {}, UINT16_MAX, nullptr, &start, nullptr,
            resource, nullptr,
            true, true, false, false, &variablesCut,
            {anchor, row.ticket, row.Invocation().actionExecutionOrdinal}, true, 0);
        child->voiceStartCount = start.prepared ? 1u : 0u;
        child->voiceStarts.Owners()[0] = {this, &start, false};
        if (installed.status != VN_OK) return temporary(installed.status) ? Result::Waiting : reject(installed.status);
        CaptureQueueProgramMember(*this, *replacementMember, holder->replacementVoice.Share(), actualLeaf, installed, anchor, {});
        SetPlayableMemberCompletion(*replacementMember, {newLeaf, newLeafEpoch, installed.sourceTerminal});
        auto payload = row.payload;
        payload.target = voice.target;
        auto runtime = row.runtimeProgram;
        runtime.generation = newLeaf;
        runtime.payloads = &payload;
        auto event = currentEvent;
        event.armToken = start.arm;
        auto schedule = row.schedule;
        schedule.armToken = start.arm;
        schedule.ownerInstance = newLeaf;
        schedule.ownerInstanceScheduleEpoch = newLeafEpoch;
        schedule.entryAnchorFrame = anchor;
        schedule.runtimeProgram = {newLeaf, &runtime};
        schedule.events = &event;
        if (FreezeQueueProgram(*this, *child->frontierProgramBank, schedule) == nullptr ||
            !PreparePlayableMemberBinding(*resource, 0, child->frontierProgramBank->members[0])) return Result::Waiting;
        if (!RegisterCurrentFrontierVoiceOwners(*this, *child)) return Result::Waiting;
        child->frontierOwnerLedgerComplete = true;
        auto* actualSource = OriginalSinglePreparationForArm(start.arm);
        OriginalSourceLifetimePin source;
        VoicePool::OriginalSourceBodyLifetimePin body;
        if (actualSource == nullptr || !BorrowOriginalSingleSourcePreparation(*actualSource, &source, &body) ||
            !commands.ReserveBatch(start.commandCount, &child->directCommandReservation)) return Result::Waiting;
        child->directCommandsReserved = true;
        if (!PrepareVoiceCommandBatch(*this, &child->directCommandReservation, {start.commands.data(), start.commandCount}) ||
            !ProvePreparedFrontierVoiceCommits(*this, *child) ||
            (tree.ContainerReservationCount() != 0 && !tree.ProveContainerCommits()) || !tree.ProveInstanceCommits() ||
            !tree.ProveParentLinks(playableInstances) || !IssueOriginalPlayableTreeLifetimes(tree) ||
            batch->CanInstallReplacement() != SelectionMemoryStatusV1::Ok || !tree.Validate()) return Result::Waiting;
        if (!tree.Commit(identity.ticket)) {
            RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return Result::Refused;
        }
        for (std::uint32_t index = 0; index < selectionCount; ++index) {
            if (!PlayableTreeExecutor::ServiceActiveChild(playableInstances, containerPlayback, containers[index],
                    tree.PreparedInstanceHandle(index))) {
                RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return Result::Refused;
            }
        }
        if (batch->InstallReplacement() != SelectionMemoryStatusV1::Ok) {
            RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return Result::Refused;
        }
        row.capturedVoice = std::move(holder->replacementVoice);
        row.usesCapturedVoice = true;
        row.leaf = actualLeaf;
        row.activeLeafInstance = newLeaf;
        row.arm = start.arm;
        row.renderHandle = start.renderHandle;
        row.releaseObserver = start.releaseObserver;
        row.monitorSelection = start.monitorSelection;
        row.startFrame = anchor;
        row.ordinaryFinalSourceTransferred = false;
        row.payload = payload;
        row.event = event;
        row.runtimeProgram = *schedule.runtimeProgram.program;
        row.schedule = schedule;
        auto& replacementBank = *child->frontierProgramBank;
        row.QueuePayload().queueCurrentProgramBank = &replacementBank;
        row.QueuePayload().queueCurrentPrograms = {0, 1};
        row.selectionCount = row.containerInstanceCount = selectionCount;
        row.containerInstances = containers;
        row.selectedChildOrdinals = ordinals;
        row.selectionPath = path;
        producer->storage.initialSelection.executeFrame = anchor;
        producer->storage.initialSelection.materializedOrdinals = ordinals;
        if (resource != &row) {
            TransferFrontierLeafResource(*this, row, *resource);
            row.frontierChildService = firstService;
        }
        if (!BindSinglePlayableProgram(*this, *resource, replacementBank, 0)) {
            RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return Result::Refused;
        }
        child->frontierProgramBank = nullptr;
        replacementBank.published = true;
        if (resource != &row) {
            if (!ForwardPlainInitialQueuePending(*this, row, *resource)) {
                RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return Result::Refused;
            }
        }
        holder->source = std::move(source);
        holder->body = std::move(body);
        holder->arm = start.arm;
        holder->release = start.releaseObserver;
        holder->resource = std::move(resourcePin);
        holder->resourceReference = PlayableServiceReference(*resource);
        holder->retirement.Release();
        holder->sourceRetired = false;
        if (!variables.CommitTimelineReadUse(start.initialVariableReadUse)) {
            RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return Result::Refused;
        }
        start.initialVariableReadUse = {};
        PublishVoiceCommandBatch(*this, &child->directCommandReservation, {start.commands.data(), start.commandCount});
        child->directCommandsReserved = false;
        for (std::uint32_t index = 0; index < child->frontierServiceCount; ++index) {
            auto* service = ResolvePlayableService(child->storage.frontierServices[index].service);
            if (service == nullptr || !playablePartitions.Publish(service->partition, service->identity)) {
                RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return Result::Refused;
            }
            service->actionPrepared = false;
        }
        NativeBackingReturnPlan nativeTransfer;
        if (!PrepareNativeBackingReturn(*child, &nativeTransfer)) return Result::Refused;
        if (!tree.ReleasePublishedOwnership() || !child->storage.ownerLedger.Transfer(child->storage.generation)) {
            RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return Result::Refused;
        }
        producer->voiceStarts[0] = std::move(start);
        CommitNativeBackingTransferEnd(*child, nativeTransfer);
        child->storage.phase = EngineFrontierAttemptPhase::Free;
        holder->replacement = {};
        return Result::Waiting;
    }
    return Result::Ready;
}

bool Engine::MatchesPendingVariableQueueRecordChains(const EngineImmediateEntryAttempt& attempt) const noexcept {
    if (!attempt.active || attempt.root == 0 || attempt.generation == 0) return false;
    const auto matches = [&](const auto& records, std::uint32_t head, std::uint32_t count,
        bool continuation) noexcept {
        if (count > records.size()) return false;
        auto slot = head;
        for (std::uint32_t index = 0; index < count; ++index) {
            if (slot >= records.size()) return false;
            const auto& record = records[slot];
            if (!record.occupied || record.generation == 0 || record.root != attempt.root ||
                record.attemptGeneration != attempt.generation || !record.service.Valid() ||
                record.service.slot >= playableServices.size()) return false;
            const auto& service = playableServices[record.service.slot];
            if (service.identity != record.service || !service.InvocationValid() ||
                service.Invocation().actionFiring != attempt.root || service.ownerInstance != record.ownerInstance ||
                service.ownerEpoch != record.ownerEpoch || !service.queueInstance.Valid() ||
                service.queueInstance.slot != record.queue.slot || service.queueInstance.generation != record.queue.generation ||
                service.queueFirstContinuationLane != continuation ||
                !SameCanonicalDecision(service.initialQueueEntryDecision, record.initialDecision) ||
                !SameCanonicalDecision(continuation ? service.QueueFiling().queueDecision : service.initialQueueEntryDecision,
                    record.memberDecision)) return false;
            for (const auto& other : records)
                if (&other != &record && other.occupied && other.root == attempt.root &&
                    other.attemptGeneration == attempt.generation && other.service == record.service) return false;
            if (attempt.queueContinuationService == record.service) return false;
            slot = record.next;
        }
        if (slot != UINT32_MAX) return false;
        std::uint32_t occupied = 0;
        for (const auto& record : records)
            occupied += record.occupied && record.root == attempt.root && record.attemptGeneration == attempt.generation;
        return occupied == count;
    };
    if (!matches(queueContinuationRecords, attempt.queueContinuationHead, attempt.queueContinuationCount, true) ||
        !matches(queueFutureRecords, attempt.queueFutureHead, attempt.queueFutureCount, false)) return false;
    for (const auto& continuation : queueContinuationRecords) {
        if (!continuation.occupied || continuation.root != attempt.root ||
            continuation.attemptGeneration != attempt.generation) continue;
        for (const auto& future : queueFutureRecords)
            if (future.occupied && future.root == attempt.root && future.attemptGeneration == attempt.generation &&
                future.service == continuation.service) return false;
    }
    return true;
}

bool Engine::MatchesPendingVariableRetiredInitialSide(const OriginalPendingVariableGroupHolder& group,
    const EnginePlayableServiceRow& service,
    const VariableControlInstanceTable::OriginalInitialSideReceipt& receipt,
    VariableControlSide side) noexcept {
    if (group.engine != this || !group.accepted ||
        group.leafRetirement != OriginalPendingVariableGroupHolder::LeafRetirement::Settled ||
        group.nestedInitialSideCount > group.nestedInitialSides.size()) return false;
    const auto* root = ResolvePlayableService(group.reference);
    if (root == nullptr || !root->InvocationValid() || service.invocation != root->invocation) return false;
    const bool discrete = side == VariableControlSide::Discrete;
    const auto decision = discrete ? service.variableControlDiscreteDecision : service.variableControlContinuousDecision;
    const auto bank = discrete ? service.variableControlDiscreteBank : service.variableControlContinuousBank;
    const auto armGroup = discrete ? service.variableControlDiscreteArmGroup : service.variableControlContinuousArmGroup;
    const auto members = discrete ? service.variableControlInitialDiscreteMemberCount : service.variableControlInitialContinuousMemberCount;
    const DecisionReserveRequest* input = nullptr;
    if (root == &service && &receipt == &group.initialSides[discrete ? 0u : 1u])
        input = &group.initialDecisionInputs[discrete ? 0u : 1u];
    for (std::uint32_t index = 0; index < group.nestedInitialSideCount; ++index) {
        const auto& saved = group.nestedInitialSides[index];
        if (ResolvePlayableService(saved.service) != &service || saved.side != side || &receipt != &saved.original) continue;
        if (input != nullptr || saved.instance.slot != service.variableControlInstance.slot ||
            saved.instance.generation != service.variableControlInstance.generation ||
            !SameCanonicalDecision(saved.decision, decision) || saved.bank.slot != bank.slot || saved.bank.generation != bank.generation ||
            saved.armGroup.slot != armGroup.slot || saved.armGroup.generation != armGroup.generation ||
            saved.memberCount != members || saved.group !=
                (discrete ? service.InitialLaneDiscreteGroup() : service.InitialLaneContinuousGroup())) return false;
        input = &saved.input;
    }
    if (input == nullptr || !variableControlInstances.MatchesOriginalInitialSideReceipt(receipt,
            service.variableControlInstance, side, decision, bank)) return false;
    const auto* baseline = ResolveOriginalSingleDecisionBaseline(this, decisions, decision);
    auto current = *input;
    current.ticket.sequence = root->ticket;
    return baseline != nullptr && decisions.MatchesOriginalDecisionFactory(*baseline, *input) &&
        decisions.MatchesOpenReservation(decision, current);
}

bool Engine::MatchesPendingVariableRetiredNativeScope(const OriginalPendingVariableGroupHolder& group,
    const ScheduleGroupSliceIdentity& identity, std::uint64_t root, std::uint64_t anchor,
    const ScheduleGroupSliceInput& input) noexcept {
    if (group.engine != this || !group.accepted || !group.cut.Valid() || !group.producer.Valid()) return false;
    const auto* service = ResolvePlayableService(group.reference);
    const auto* original = group.producer.original_;
    const EngineActionPlayScratch* producer = nullptr;
    for (const auto& candidate : actionPlayScratch)
        if (&candidate.storage.originalPendingVariableProducer == original) producer = &candidate;
    if (producer == nullptr || original->engine_ != this || original->storage_ != &producer->storage ||
        original->marker_ != group.producer.marker_ || original->storageGeneration_ != producer->storage.generation ||
        producer->storage.phase != EngineFrontierAttemptPhase::PrivateCommitted || !producer->variableControlCommitted ||
        producer->row != service || service == nullptr || !MatchesOriginalPlayableServiceStorage(*service) ||
        !service->InvocationValid() || original->service_ != service || original->invocation_ != service->invocation ||
        !SameSelectionServiceReference(original->reference_, group.reference) ||
        !MatchesOriginalPlayableServiceLifetime(group.service) ||
        !SameSelectionServiceReference(group.service.FactoryReference(), group.reference) ||
        !playableInstances.IsOriginalLifetimePinFor(group.root,
            service->Invocation().variableControlOuterRootInstance != 0
                ? service->Invocation().variableControlOuterRootInstance : service->rootInstance) ||
        !playableInstances.IsOriginalLifetimeCurrent(group.root) || service->Invocation().actionFiring != root ||
        !PendingVariableGroupSourcesSettled(group) || identity.committedRow >= originalQueueGroupHolders.size() ||
        input.sourceControlCount > input.memberCount || (input.memberCount != 0 && input.members == nullptr) ||
        !timelinePool.IsOriginalQueueFutureGroupRegistrationFor(
            originalQueueGroupHolders[identity.committedRow], identity, root)) return false;
    for (std::uint16_t member = input.sourceControlCount; member < input.memberCount; ++member) {
        std::uint32_t matches = 0;
        for (std::uint32_t leaf = 0; leaf < group.leafCount; ++leaf)
            matches += OriginalSourceSubmissionRegistry::SameToken(group.leafArms[leaf], input.members[member]) &&
                originalSourceSubmissions.PendingInstalledSourceRetirementSettled(
                    group.leafRetirementReceipts[leaf], group.leafArms[leaf]);
        for (const auto& future : pendingVariableFutureSources) {
            if (future.group != &group || !OriginalSourceSubmissionRegistry::SameToken(future.arm, input.members[member])) continue;
            SourceTerminalToken terminal{};
            matches += CapturePendingVariableRetiredFutureTerminal(future, &terminal);
        }
        if (matches != 1) return false;
    }
    return timelinePool.MatchesOriginalQueueFutureGroupScopeImpl(
        originalQueueGroupHolders[identity.committedRow], root, anchor, input, timelineArms, true);
}

bool Engine::MatchesPendingVariableQueueNativeOrigins(const OriginalPendingVariableGroupHolder& group) const noexcept {
    if (group.engine != this || group.queueNativeOriginCount > pendingVariableQueueNativeOrigins.size()) return false;
    const auto stride = timelinePool.MaxArmsPerGroup();
    std::uint32_t count = 0;
    for (std::size_t slot = 0; slot < pendingVariableQueueNativeOrigins.size(); ++slot) {
        const auto& original = pendingVariableQueueNativeOrigins[slot];
        if (original.group != &group) continue;
        if (++count > group.queueNativeOriginCount || original.ordinal >= group.queueNativeOriginCount ||
            !original.service.Valid() || !original.partition.Valid() || !original.queue.Valid() ||
            !original.identity.Exact() || original.attemptGeneration == 0 || original.scope.cohortRoot == 0 ||
            original.scope.input.memberCount > stride ||
            original.scope.input.sourceControlCount > original.scope.input.memberCount ||
            original.memberOffset > group.queueNativeMembers.size() ||
            original.scope.input.memberCount > group.queueNativeMembers.size() - original.memberOffset ||
            original.scope.input.members != (original.scope.input.memberCount == 0 ? nullptr :
                group.queueNativeMembers.data() + original.memberOffset) ||
            original.identity.decision.slot != original.scope.input.decision.slot ||
            original.identity.decision.generation != original.scope.input.decision.generation ||
            original.identity.sliceIndex != original.scope.input.sliceIndex) return false;
        for (const auto& other : pendingVariableQueueNativeOrigins) {
            if (&other == &original || other.group != &group) continue;
            if (other.ordinal == original.ordinal || other.identity == original.identity) return false;
            if (original.scope.input.memberCount != 0 && other.scope.input.memberCount != 0 &&
                (original.memberOffset >= other.memberOffset
                    ? original.memberOffset - other.memberOffset < other.scope.input.memberCount
                    : other.memberOffset - original.memberOffset < original.scope.input.memberCount)) return false;
        }
    }
    return count == group.queueNativeOriginCount;
}

void Engine::ObservePendingVariableQueueNativeDisposal(void* context, ScheduleGroupSliceIdentity identity,
    std::uint64_t root, std::uint64_t domain) noexcept {
    auto& engine = *static_cast<Engine*>(context);
    for (auto& original : engine.pendingVariableQueueNativeOrigins) {
        if (original.Empty() || !(original.identity == identity) || original.scope.cohortRoot != root ||
            original.scope.selectedFutureDomain != domain) continue;
        original.disposed = true;
    }
}

} // namespace harken
