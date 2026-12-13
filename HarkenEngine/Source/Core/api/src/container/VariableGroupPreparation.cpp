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
#include "ContainerSelection.h"
#include "SelectionControl.h"
#include "VariableControlInitial.h"
#include "VariableControlPlayback.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackTypes.h"

namespace harken_api {}
using namespace harken_api;

namespace harken {
bool Engine::CapturePendingVariableQueueNativeOrigins(EngineActionPlayScratch& scratch,
    const PlayableInstanceTable::PreparedParentLinksProof& links) noexcept {
    using Origin = OriginalPendingVariableQueueNativeOrigin;
    auto* group = PreparedPendingVariableGroupFor(scratch.storage);
    if (group == nullptr || group->engine != this || group->queueNativeOriginCount != 0 || scratch.row == nullptr)
        return false;
    if (scratch.frontierQueueCount == 0 && scratch.queueFutureAttemptCount == 0) return true;
    if (scratch.frontierQueueCount > scratch.storage.frontierQueues.size() ||
        scratch.queueFutureAttemptCount > scratch.storage.queueFutureAttempts.size()) return false;
    const auto* attempt = FindImmediateEntryAttempt(*this, scratch.row->Invocation().actionFiring);
    if (attempt == nullptr || !MatchesPendingVariableQueueRecordChains(*attempt)) return false;
    auto& census = initialQueueLaneGroupsScratch;
    const auto count = timelinePool.CaptureLiveImmediateLaneCohortGroups(attempt->root, census.data(), census.size());
    if (count > census.size()) return false;
    const auto ownsService = [&](const EnginePlayableServiceRow& service) noexcept {
        // Wrappers delegate their audible current and issue no native timing groups.
        if (!service.queueTimingPending) return false;
        std::uint32_t currents = 0, futures = 0;
        for (std::uint32_t index = 0; index < scratch.frontierQueueCount; ++index) {
            const auto& queue = scratch.storage.frontierQueues[index];
            if (queue.engine == this && ResolvePlayableService(queue.service) == &service) ++currents;
        }
        for (std::uint32_t index = 0; index < scratch.queueFutureAttemptCount; ++index) {
            const auto* future = FindFrontierAttempt(*this, scratch.storage.queueFutureAttempts[index]);
            if (future != nullptr && future->row == &service &&
                ResolvePlayableService(future->continuationService) == &service) ++futures;
        }
        return currents == 1 && futures <= 1;
    };
    const auto nativeIssuer = [&](EnginePlayableServiceToken token) noexcept {
        if (!token.Valid() || token.slot >= playableServices.size()) return false;
        const auto& service = playableServices[token.slot];
        return service.identity == token && service.queueTimingPending &&
            !IsInitialQueueTimingOnlyCurrent(service);
    };
    // A recorded native issuer cannot disappear merely by clearing its timing flag.
    for (const auto& record : queueContinuationRecords)
        if (record.occupied && record.root == attempt->root && record.attemptGeneration == attempt->generation &&
            !nativeIssuer(record.service)) return false;
    for (const auto& record : queueFutureRecords)
        if (record.occupied && record.root == attempt->root && record.attemptGeneration == attempt->generation &&
            !nativeIssuer(record.service)) return false;
    if (attempt->queueContinuationService.Valid() && !nativeIssuer(attempt->queueContinuationService)) return false;
    const auto capture = [&](const ScheduleGroupSliceIdentity& identity, Origin& captured) noexcept {
        std::uint32_t matches = 0;
        for (const auto& service : playableServices) {
            if (!service.identity.Valid() || !service.InvocationValid() || !service.queueInstance.Valid() ||
                service.PendingImmediateCohortRoot() != attempt->root ||
                !ownsService(service) || IsInitialQueueTimingOnlyCurrent(service)) continue;
            Origin candidate{};
            candidate.service = {service.identity, service.ownerInstance, service.ownerEpoch, service.invocationGeneration};
            candidate.partition = service.partition;
            candidate.queue = service.queueInstance;
            candidate.identity = identity;
            candidate.attemptGeneration = attempt->generation;
            bool primary = false;
            auto continuation = attempt->queueContinuationHead;
            for (std::uint32_t index = 0; index < attempt->queueContinuationCount; ++index) {
                const auto& record = queueContinuationRecords[continuation];
                if (record.service == service.identity) {
                    candidate.recordKind = Origin::RecordKind::Continuation;
                    candidate.recordSlot = continuation;
                    candidate.recordGeneration = record.generation;
                    candidate.recordNext = record.next;
                    primary = identity == record.primaryGroup;
                }
                continuation = record.next;
            }
            auto future = attempt->queueFutureHead;
            for (std::uint32_t index = 0; index < attempt->queueFutureCount; ++index) {
                const auto& record = queueFutureRecords[future];
                if (record.service == service.identity) {
                    if (candidate.recordKind != Origin::RecordKind::None) return false;
                    candidate.recordKind = Origin::RecordKind::Future;
                    candidate.recordSlot = future;
                    candidate.recordGeneration = record.generation;
                    candidate.recordNext = record.next;
                    primary = identity == record.primaryGroup;
                }
                future = record.next;
            }
            if (attempt->queueContinuationService == service.identity) {
                if (candidate.recordKind != Origin::RecordKind::None ||
                    attempt->queueContinuationQueue.slot != service.queueInstance.slot ||
                    attempt->queueContinuationQueue.generation != service.queueInstance.generation ||
                    !SameCanonicalDecision(attempt->queueContinuationMemberDecision, service.QueueFiling().queueDecision)) return false;
                candidate.recordKind = Origin::RecordKind::Singleton;
                primary = identity == attempt->QueueCoordinators().queueContinuationPrimaryGroup;
            }
            const bool current = service.queueFirstContinuationLane &&
                SameCanonicalDecision(identity.decision, service.initialQueueEntryDecision);
            const bool successor = SameCanonicalDecision(identity.decision,
                service.queueFirstContinuationLane ? service.QueueFiling().queueDecision : service.initialQueueEntryDecision);
            if (!primary && !current && !successor) continue;
            if (candidate.recordKind == Origin::RecordKind::None ||
                ++matches != 1 || !playablePartitions.Owns(service.partition, service.identity) ||
                !playableInstances.MatchesPreparedOriginalAncestry(links, service.ownerInstance,
                    group->root.OriginalHandle()) || identity.committedRow >= originalQueueGroupHolders.size()) return false;
            auto& baseline = originalQueueGroupHolders[identity.committedRow];
            SchedulePageGroupView native{};
            if (!timelinePool.IsOriginalQueueFutureGroupRegistrationFor(baseline, identity, attempt->root) ||
                !baseline.CaptureOriginalScope(timelinePool, timelineArms, &candidate.scope) ||
                candidate.scope.cohortRoot != attempt->root || candidate.scope.selectedFutureDomain != 0 ||
                !timelinePool.ResolveScheduleGroupSliceProducer(identity, &native) || native.identity != identity ||
                native.memberCount != candidate.scope.input.memberCount ||
                native.sourceControlCount != candidate.scope.input.sourceControlCount ||
                (native.memberCount != 0 && native.members == nullptr)) return false;
            candidate.role = primary ? Origin::Role::Primary : current ? Origin::Role::Current : Origin::Role::Successor;
            const auto expectedCount = primary ? 0u : current ? service.QueuePayload().queueInitialCurrentDelayedCount : service.QueueFiling().queueTransitionGroupArmCount;
            const auto expectedControls = primary || current ? 0u : service.QueueFiling().queueSourceControlArmCount;
            const auto* expected = current ? service.QueuePayload().queueInitialCurrentDelayedArms.data() : service.QueueFiling().queueTransitionGroupArms.data();
            const auto frameIndex = primary ? (service.queueFirstContinuationLane ? 1u : 0u)
                : current ? 0u : identity.sliceIndex + (service.queueFirstContinuationLane ? 1u : 0u);
            if (service.QueuePayload().queueUnplacedGroupCount == 0 ||
                service.QueuePayload().queueUnplacedGroupCount > service.QueuePayload().queueUnplacedGroupFrames.size() ||
                expectedCount > (current ? service.QueuePayload().queueInitialCurrentDelayedArms.size() : service.QueueFiling().queueTransitionGroupArms.size()) ||
                frameIndex >= service.QueuePayload().queueUnplacedGroupCount ||
                candidate.scope.input.executeFrame != service.QueuePayload().queueUnplacedGroupFrames[frameIndex] ||
                native.memberCount != expectedCount || native.sourceControlCount != expectedControls ||
                (primary || current ? identity.sliceIndex != 0 :
                    identity.sliceIndex >= service.QueuePayload().queueUnplacedGroupCount - (service.queueFirstContinuationLane ? 1u : 0u))) return false;
            for (std::uint32_t member = 0; member < native.memberCount; ++member) {
                if (!SameOriginalSingleArm(native.members[member], candidate.scope.input.members[member])) return false;
                if (member < expectedControls && !SameOriginalSingleArm(native.members[member], expected[member])) return false;
                std::uint32_t members = 0;
                for (std::uint32_t index = 0; index < expectedCount; ++index)
                    members += SameOriginalSingleArm(native.members[member], expected[index]);
                if (members != 1) return false;
                for (std::uint32_t prior = 0; prior < member; ++prior)
                    if (SameOriginalSingleArm(native.members[member], native.members[prior])) return false;
            }
            if (!baseline.MatchesOriginalScope(candidate.scope.cohortRoot,
                    candidate.scope.provisionalAnchorFrame, candidate.scope.input, timelineArms)) return false;
            captured = candidate;
        }
        return matches <= 1;
    };
    std::uint32_t origins = 0, primaryOrigins = 0;
    std::size_t memberCount = 0;
    for (std::size_t index = 0; index < count; ++index) {
        Origin captured{};
        if (!capture(census[index].identity, captured)) return false;
        if (!captured.service.Valid()) continue;
        for (const auto& old : pendingVariableQueueNativeOrigins)
            if (!old.Empty() && old.identity == captured.identity) return false;
        if (++origins > pendingVariableQueueNativeOrigins.Capacity()) return false;
        primaryOrigins += captured.role == Origin::Role::Primary;
        if (captured.scope.input.memberCount > timelinePool.MaxArmsPerGroup() ||
            captured.scope.input.memberCount > group->queueNativeMembers.max_size() - memberCount) return false;
        memberCount += captured.scope.input.memberCount;
    }
    // Every owned Queue must have its primary and every issued native slice.
    for (const auto& service : playableServices) {
        if (!service.identity.Valid() || !service.InvocationValid() || !service.queueInstance.Valid() ||
            service.PendingImmediateCohortRoot() != attempt->root || !ownsService(service)) continue;
        if (IsInitialQueueTimingOnlyCurrent(service)) continue;
        std::uint32_t nativeCount = 0;
        for (std::size_t index = 0; index < count; ++index) {
            Origin captured{};
            if (!capture(census[index].identity, captured)) return false;
            nativeCount += captured.service.token == service.identity;
        }
        if (nativeCount != service.QueuePayload().queueUnplacedGroupCount + 1u) return false;
    }
    auto occupied = pendingVariableQueueNativeOrigins.ConstructedCount();
    while (occupied != 0 && pendingVariableQueueNativeOrigins[occupied - 1u].Empty()) --occupied;
    const auto required = static_cast<std::uint32_t>(std::min<std::uint64_t>(
        pendingVariableQueueNativeOrigins.Capacity(), static_cast<std::uint64_t>(occupied) + origins));
    if (!pendingVariableQueueNativeOrigins.ConstructThrough(required)) return false;
    if (static_cast<std::size_t>(std::count_if(pendingVariableQueueNativeOrigins.begin(), pendingVariableQueueNativeOrigins.end(),
            [](const auto& original) { return original.Empty(); })) < origins) return false;
    try {
        if (memberCount != 0) {
            if (!AllowNativeBackingAllocation()) return false;
            group->queueNativeMembers.resize(memberCount);
        }
        if (primaryOrigins != 0) {
            if (!AllowNativeBackingAllocation()) return false;
            group->boundAbort.queues.resize(primaryOrigins);
            if (!AllowNativeBackingAllocation()) return false;
            group->reprepare_.queues.resize(primaryOrigins);
        }
        if (origins != 0) {
            if (!AllowNativeBackingAllocation()) return false;
            group->reprepare_.nativeGroups.resize(std::size_t{3} + group->nestedInitialSideCount + origins);
        }
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return false;
    } catch (const std::length_error&) {
        return false;
    }
    std::size_t memberOffset = 0;
    for (std::size_t index = 0; index < count; ++index) {
        Origin captured{};
        const bool authenticated = capture(census[index].identity, captured);
        assert(authenticated);
        (void)authenticated;
        if (!captured.service.Valid()) continue;
        const auto found = std::find_if(pendingVariableQueueNativeOrigins.begin(), pendingVariableQueueNativeOrigins.end(),
            [](const auto& original) { return original.Empty(); });
        assert(found != pendingVariableQueueNativeOrigins.end());
        auto* members = captured.scope.input.memberCount == 0 ? nullptr : group->queueNativeMembers.data() + memberOffset;
        if (captured.scope.input.memberCount != 0)
            std::copy_n(captured.scope.input.members, captured.scope.input.memberCount, members);
        captured.scope.input.members = members;
        captured.memberOffset = memberOffset;
        memberOffset += captured.scope.input.memberCount;
        captured.group = group;
        captured.ordinal = group->queueNativeOriginCount++;
        *found = captured;
    }
    return true;
}

bool Engine::CanTransferPendingVariableQueueNativeOrigins(EngineActionPlayScratch& scratch,
    const EngineImmediateEntryAttempt& attempt) noexcept {
    auto* group = OriginalPendingVariableGroupForPublication(scratch, attempt);
    if (group == nullptr || !MatchesPendingVariableQueueNativeOrigins(*group)) return false;
    if (group->queueNativeOriginCount == 0) return true;
    if (!MatchesPendingVariableQueueRecordChains(attempt)) return false;
    for (auto& original : pendingVariableQueueNativeOrigins) {
        if (original.group != group) continue;
        // Exact disposal survives native slot reuse and ends this old responsibility.
        if (original.disposed) continue;
        const auto* service = ResolvePlayableService(original.service);
        if (original.scope.cohortRoot != attempt.root || original.attemptGeneration != attempt.generation ||
            service == nullptr || service->partition.slot != original.partition.slot ||
            service->partition.generation != original.partition.generation ||
            service->queueInstance.slot != original.queue.slot || service->queueInstance.generation != original.queue.generation ||
            original.identity.committedRow >= originalQueueGroupHolders.size() ||
            !timelinePool.IsOriginalQueueFutureGroupRegistrationFor(originalQueueGroupHolders[original.identity.committedRow],
                original.identity, attempt.root) ||
            !originalQueueGroupHolders[original.identity.committedRow].MatchesOriginalScope(original.scope.cohortRoot,
                original.scope.provisionalAnchorFrame, original.scope.input, timelineArms)) return false;
        if (original.recordKind == OriginalPendingVariableQueueNativeOrigin::RecordKind::Continuation) {
            if (original.recordSlot >= queueContinuationRecords.size()) return false;
            const auto& record = queueContinuationRecords[original.recordSlot];
            if (record.generation != original.recordGeneration || record.next != original.recordNext ||
                record.service != original.service.token || !record.prerequisiteMember.Exact() ||
                !record.conditionalMember.Exact() ||
                record.targetMember.Exact() != (service->QueuePayload().queueUnplacedGroupCount == 3u) ||
                (original.role == OriginalPendingVariableQueueNativeOrigin::Role::Primary
                    ? !(original.identity == record.primaryGroup)
                    : original.role == OriginalPendingVariableQueueNativeOrigin::Role::Current
                        ? !(original.identity == record.prerequisiteMember)
                        : original.identity != record.conditionalMember && original.identity != record.targetMember) ||
                !timelinePool.IsScheduleGroupReaderFor(record.prerequisiteMemberPin, record.prerequisiteMember)) return false;
        } else if (original.recordKind == OriginalPendingVariableQueueNativeOrigin::RecordKind::Future) {
            if (original.recordSlot >= queueFutureRecords.size()) return false;
            const auto& record = queueFutureRecords[original.recordSlot];
            if (record.generation != original.recordGeneration || record.next != original.recordNext ||
                record.service != original.service.token || !record.prerequisiteMember.Exact() ||
                !record.sourceMember.Exact() || !record.targetMember.Exact() ||
                (original.role == OriginalPendingVariableQueueNativeOrigin::Role::Primary
                    ? !(original.identity == record.primaryGroup)
                    : !(original.identity == record.sourceMember) && !(original.identity == record.targetMember)) ||
                !timelinePool.IsScheduleGroupReaderFor(record.prerequisiteMemberPin, record.prerequisiteMember) ||
                !record.parentPin.Valid() || record.parentPin.Owner() != &decisions ||
                !SameCanonicalDecision(record.parentPin.Token(), scratch.frontierDescriptor.entry.coordinator) ||
                !(record.parentEntry == scratch.frontierDescriptor.entry) ||
                scratch.initialFrontierSideCount > scratch.storage.initialFrontierSides.size()) return false;
            const auto queueOwner = playableInstances.Classify(service->ownerInstance);
            std::uint32_t prerequisites = 0;
            EnginePlayableServiceReference parentReference{};
            for (std::uint32_t index = 0; index < scratch.initialFrontierSideCount; ++index) {
                const auto& side = scratch.storage.initialFrontierSides[index];
                if (!(side.group == record.prerequisiteMember)) continue;
                const auto* parent = ResolvePlayableService(side.service);
                SchedulePageGroupView native{};
                if (++prerequisites != 1 || !queueOwner.live || parent == nullptr ||
                    parent->ownerInstance != queueOwner.parent || !parent->InvocationValid() ||
                    &parent->Invocation() != &scratch.row->Invocation() ||
                    !SameCanonicalDecision(side.decision, side.group.decision) ||
                    !timelinePool.ResolveScheduleGroupSliceProducer(side.group, &native) ||
                    native.frontier == nullptr || native.lease == nullptr ||
                    !(native.frontier->entry == record.parentEntry) ||
                    !(native.frontier->operation.group == side.group)) return false;
                const bool discrete = SameCanonicalDecision(side.decision, parent->variableControlDiscreteDecision);
                if (!(side.group == (discrete ? parent->InitialLaneDiscreteGroup() : parent->InitialLaneContinuousGroup()))) return false;
                const auto bank = discrete ? parent->variableControlDiscreteBank : parent->variableControlContinuousBank;
                const auto kind = discrete ? VariableControlSide::Discrete : VariableControlSide::Continuous;
                const VariableControlInstanceTable::OriginalInitialSideReceipt* receipt = nullptr;
                if (parent == scratch.row) receipt = &group->initialSides[discrete ? 0u : 1u];
                else for (std::uint32_t nested = 0; nested < group->nestedInitialSideCount; ++nested) {
                    const auto& held = group->nestedInitialSides[nested];
                    if (SameSelectionServiceReference(held.service, side.service) && held.side == kind && held.group == side.group)
                        receipt = &held.original;
                }
                if (receipt == nullptr || !variableControlInstances.MatchesOriginalInitialSideReceipt(
                        *receipt, parent->variableControlInstance, kind, side.decision, bank) ||
                    !variableControlInstances.MatchesPrivateInitialFrontierSide(*receipt,
                        *native.frontier, timelinePool, decisions)) return false;
                parentReference = side.service;
            }
            if (prerequisites != 1 || (original.prerequisite.Valid() &&
                    (!(original.prerequisite == record.prerequisiteMember) ||
                     !SameSelectionServiceReference(original.prerequisiteService, parentReference) ||
                     !(original.prerequisiteEntry == record.parentEntry)))) return false;
            original.prerequisite = record.prerequisiteMember;
            original.prerequisiteService = parentReference;
            original.prerequisiteEntry = record.parentEntry;
        } else if (original.recordKind == OriginalPendingVariableQueueNativeOrigin::RecordKind::Singleton &&
            attempt.queueContinuationService != original.service.token) return false;
    }
    return true;
}

void Engine::TransferPendingVariableQueueNativeOrigins(OriginalPendingVariableGroupHolder& group) noexcept {
    assert(MatchesPendingVariableQueueNativeOrigins(group));
    for (auto& original : pendingVariableQueueNativeOrigins)
        if (original.group == &group) original = {};
    group.queueNativeOriginCount = 0;
    std::vector<TimelineArmToken>().swap(group.queueNativeMembers);
}

bool Engine::ReturnDisposedPendingVariableQueueNativeOrigins(OriginalPendingVariableGroupHolder& group) noexcept {
    if (!MatchesPendingVariableQueueNativeOrigins(group)) return false;
    for (const auto& original : pendingVariableQueueNativeOrigins)
        if (original.group == &group && !original.disposed) return false;
    for (auto& original : pendingVariableQueueNativeOrigins)
        if (original.group == &group) original = {};
    group.queueNativeOriginCount = 0;
    std::vector<TimelineArmToken>().swap(group.queueNativeMembers);
    return true;
}

bool Engine::BindPendingVariableGroupQueueFutureSources(EngineActionPlayScratch& scratch,
    const PlayableInstanceTable::PreparedParentLinksProof& links) noexcept {
    auto* group = PreparedPendingVariableGroupFor(scratch.storage);
    if (group == nullptr || group->engine != this || group->accepted || !group->cut.Valid() ||
        !group->producer.Valid() || scratch.row == nullptr || group->futureSourceCount != 0 ||
        scratch.queueFutureAttemptCount > scratch.storage.queueFutureAttempts.size() ||
        scratch.queueFutureAttemptCount > scratch.storage.queueFutureOwners.size()) return false;
    std::size_t count = 0;
    const auto parentSlot = actionPlayScratch.IndexOf(scratch);
    // Authenticate all original prepared voices before attaching any association.
    for (std::uint32_t futureIndex = 0; futureIndex < scratch.queueFutureAttemptCount; ++futureIndex) {
        const auto token = scratch.storage.queueFutureAttempts[futureIndex];
        const auto& owner = scratch.storage.queueFutureOwners[futureIndex];
        const auto* future = FindFrontierAttempt(*this, token);
        if (future == nullptr || future->row == nullptr || !future->queueFutureExecution || !future->prepared ||
            !future->frontierOwnerLedgerComplete || future->storage.phase != EngineFrontierAttemptPhase::Preparing ||
            owner.engine != this || owner.committed || owner.parent.slot != parentSlot ||
            owner.parent.generation != scratch.storage.generation || owner.child.slot != token.slot ||
            owner.child.generation != token.generation || future->queueFutureParent.slot != parentSlot ||
            future->queueFutureParent.generation != scratch.storage.generation ||
            ResolvePlayableService(future->continuationService) != future->row ||
            future->continuationPartition.slot != future->row->partition.slot ||
            future->continuationPartition.generation != future->row->partition.generation ||
            future->row->invocation != scratch.row->invocation ||
            future->row->invocationGeneration != scratch.row->invocationGeneration ||
            !playableInstances.MatchesPreparedOriginalAncestry(links, future->row->ownerInstance,
                group->root.OriginalHandle()) ||
            future->queueSuccessorVoiceStartCount > future->queueSuccessorVoiceStarts.size() ||
            future->queueSuccessorVoiceStartCount > future->queueSuccessorVoiceStarts.Owners().size()) return false;
        if (future->row->QueueFiling().queueSameProgramKey) {
            if (future->queueSuccessorVoiceStartCount != 0) return false;
            continue;
        }
        if (owner.originalParentLinks != &links || !future->row->queueTimingPending ||
            future->queueFuturePreparedQueue == nullptr || !future->queueFuturePreparedQueue->Valid() ||
            future->queueFuturePreparedQueue->Token().slot != future->row->queueInstance.slot ||
            future->queueFuturePreparedQueue->Token().generation != future->row->queueInstance.generation ||
            !future->playableTreeExecutor.InstanceCommitProofsHeld() ||
            future->queueFutureMemberCount != future->queueSuccessorVoiceStartCount ||
            future->queueFutureMemberCount > future->queueFutureMemberSlots.size() ||
            future->queueFutureMemberBase > PlayableMemberCount() ||
            future->queueFutureMemberCount > PlayableMemberCount() - future->queueFutureMemberBase)
            return false;
        const auto& tree = future->playableTreeExecutor;
        const auto& row = *future->row;
        const auto controlCount = row.QueueFiling().queueSourceControlArmCount;
        const auto nativeCount = row.QueueFiling().queueTransitionGroupArmCount;
        if (!future->queueArmGroupPrepared || nativeCount > row.QueueFiling().queueTransitionGroupArms.size() ||
            nativeCount > UINT16_MAX || controlCount > nativeCount ||
            nativeCount - controlCount != future->queueSuccessorVoiceStartCount ||
            controlCount != future->queueSourceControlArmCount || controlCount != future->queueSourceCommandCount ||
            controlCount > future->queueSourceCommands.size() || controlCount > row.QueueRuntimeViews().queueSourceSchedules.size() ||
            controlCount > row.QueueRuntimeViews().queueSourceRuntimePrograms.size() ||
            future->queueArmGroup.slot != future->row->QueueFiling().queueArmGroup.slot ||
            future->queueArmGroup.generation != future->row->QueueFiling().queueArmGroup.generation) return false;
        const auto nativeParent = future->row->queueFirstContinuationLane
            ? future->queueFutureCurrentDecision : future->row->initialQueueEntryDecision;
        if (!armGroups.MatchesPreparedMembers(future->queueArmGroup, nativeParent,
                row.QueueFiling().queueTransitionGroupArms.data(), static_cast<std::uint16_t>(nativeCount))) return false;
        const auto* bank = future->queueFutureProgramBank;
        if (controlCount != 0 && (bank == nullptr || bank != row.QueueFiling().queueSuccessorProgramBank ||
                !bank->occupied || bank->published || bank->programCount != nativeCount ||
                bank->programCount > bank->schedules.size() || bank->eventCount > bank->events.size()))
            return false;
        for (std::uint32_t index = 0; index < controlCount; ++index) {
            const auto arm = row.QueueFiling().queueTransitionGroupArms[index];
            const auto& command = future->queueSourceCommands[index];
            const auto& schedule = row.QueueRuntimeViews().queueSourceSchedules[index];
            const auto programIndex = future->queueSuccessorVoiceStartCount + index;
            const auto& frozen = bank->schedules[programIndex];
            const auto& program = bank->runtimes[programIndex];
            std::uint32_t eventBase = 0;
            for (std::uint32_t prior = 0; prior < programIndex; ++prior) {
                if (bank->schedules[prior].eventCount > bank->eventCount - eventBase) return false;
                eventBase += bank->schedules[prior].eventCount;
            }
            const auto handle = (static_cast<VnVoiceHandle>(arm.renderGeneration) << 32) | arm.renderSlot;
            if (command.opcode != kOpcodePlay || command.payload.play.handle != handle ||
                command.payload.play.sourceIdentity != handle ||
                command.payload.play.batch.batchVersion != kPlayLedBatchVersion ||
                command.payload.play.batch.batchKind != PlayLedBatchKind::TimelineControlArm ||
                command.payload.play.batch.batchCommandCount != 1 ||
                command.payload.play.batch.armToken != (static_cast<std::uint64_t>(arm.generation) << 32 | arm.slot) ||
                !SameOriginalSingleArm(schedule.armToken, arm) || schedule.ownerInstance != row.rootInstance ||
                schedule.ownerInstanceScheduleEpoch != row.ownerEpoch || schedule.transactionId != row.ticket ||
                program.generation != row.rootInstance || program.payloadCount == 0 || program.payloads == nullptr ||
                schedule.runtimeProgram.program != &program || schedule.runtimeProgram.programGeneration != row.rootInstance ||
                !SameOriginalSingleArm(frozen.armToken, arm) || frozen.ownerInstance != row.rootInstance ||
                frozen.ownerInstanceScheduleEpoch != row.ownerEpoch || frozen.transactionId != row.ticket ||
                frozen.entryAnchorFrame != schedule.entryAnchorFrame || frozen.eventCount != schedule.eventCount ||
                frozen.eventCount != program.payloadCount || frozen.eventCount > bank->eventCount - eventBase ||
                frozen.runtimeProgram.program != &program || frozen.runtimeProgram.programGeneration != row.rootInstance ||
                frozen.events != bank->events.data() + eventBase || program.payloads != bank->payloads.data() + eventBase)
                return false;
            const auto& preparation = future->queueSourceArmPreparations[index];
            if (!SameOriginalSingleArm(preparation.arm, arm) ||
                preparation.programGeneration != row.rootInstance ||
                !(preparation.target == program.payloads[0].target) ||
                !SameCanonicalDecision(preparation.parentGroup.decision, nativeParent) ||
                preparation.memberIndex != index || !preparation.pendingImmediateStart ||
                preparation.startFrame != 0 || preparation.armDeadline != 0) return false;
            TimelineArmTable::PreparedCommitProof proof;
            if (!timelineArms.ProvePreparedCommit(preparation, &proof)) return false;
        }
        for (std::uint32_t index = 0; index < future->queueSuccessorVoiceStartCount; ++index) {
            const auto& start = future->queueSuccessorVoiceStarts[index];
            const auto& commit = future->queueSuccessorVoiceStarts.Owners()[index];
            if (!start.prepared || commit.engine != this || commit.token != &start || commit.committed ||
                !commit.preparedCommitProofsRequired || !start.armPreparation.pendingImmediateStart ||
                !start.armPreparation.parentGroup.Valid() || start.arm.slot >= pendingVariableLeafSources.size() ||
                start.commandCount == 0 || start.commandCount > start.commands.size()) return false;
            const auto& staged = pendingVariableLeafSources[start.arm.slot];
            if (staged.group != nullptr || staged.cut.Valid() ||
                staged.domain != OriginalPendingVariableLeafSource::Domain::Unbound ||
                !OriginalSourceSubmissionRegistry::SameToken(staged.arm, start.arm) ||
                staged.programGeneration != start.armPreparation.programGeneration ||
                staged.parent != start.ledgerPreparation.parent.internalToken ||
                staged.preparedStartFrame < scratch.row->startFrame ||
                staged.physicalRelease.slot != start.releaseObserver.slot ||
                staged.physicalRelease.targetSequence != start.releaseObserver.targetSequence ||
                !playableInstances.MatchesPreparedOriginalAncestry(links, staged.parent, group->root.OriginalHandle()) ||
                !originalSourceSubmissions.MatchesPreparedInitialGroupSourcePair(staged.source, staged.body,
                    commit.armCommitProof, commit.voiceCommitProof, start.voicePreparation,
                    preparedVoiceCommandBatchProof, start.arm, staged.sourceIdentity)) return false;
            const PreparedPlayableInstance* original = nullptr;
            for (std::size_t node = 0; node < tree.PreparedInstanceCensusCount(); ++node) {
                const auto* candidate = tree.PreparedInstanceCensusToken(node);
                if (candidate == nullptr || !candidate->Valid()) return false;
                if (candidate->Handle() == staged.programGeneration) {
                    if (original != nullptr) return false;
                    original = candidate;
                }
            }
            auto* baseline = ResolveOriginalPlayableBaseline(this, playableInstances, staged.programGeneration);
            if (original == nullptr || baseline == nullptr || baseline->OriginalParent() != original->Parent() ||
                baseline->OriginalScheduleEpoch() != original->ScheduleEpoch()) return false;
            const auto& member = ReadPlayableMemberReference(future->queueFutureMemberBase + index);
            const auto slot = future->queueFutureMemberSlots[index];
            auto* expectedResource = future->frontierResourceService.Valid()
                ? ResolvePlayableService(future->frontierResourceService) : future->row;
            EnginePlayableServiceRow* resource = nullptr;
            std::size_t physicalSlot = 0;
            if (expectedResource == nullptr || !ResolvePlayableMember(member, &resource, &physicalSlot) ||
                resource != expectedResource || resource->invocation != row.invocation ||
                resource->invocationGeneration != row.invocationGeneration || physicalSlot != slot ||
                member.leaf != staged.programGeneration || member.leafEpoch != original->ScheduleEpoch() ||
                slot >= PlayableMemberCount() || !OriginalSourceSubmissionRegistry::SameToken(
                    ReadPlayableMember(slot).arm, start.arm) || ReadPlayableMember(slot).render != start.renderHandle)
                return false;
            const auto root = future->variableControlNestedQueueSuccessor.Handle();
            auto cursor = original->Handle();
            bool resourceReached = resource == &row, queueReached = false;
            for (std::size_t depth = 0; depth < tree.PreparedInstanceCensusCount(); ++depth) {
                const PreparedPlayableInstance* ancestor = nullptr;
                for (std::size_t node = 0; node < tree.PreparedInstanceCensusCount(); ++node) {
                    const auto* candidate = tree.PreparedInstanceCensusToken(node);
                    if (candidate != nullptr && candidate->Handle() == cursor) ancestor = candidate;
                }
                if (ancestor == nullptr || !ancestor->Valid()) return false;
                if (ancestor->Handle() == resource->ownerInstance) {
                    if (ancestor->ScheduleEpoch() != resource->ownerEpoch) return false;
                    resourceReached = true;
                }
                if (ancestor->Handle() == root) {
                    queueReached = ancestor->Parent() == row.ownerInstance;
                    break;
                }
                cursor = ancestor->Parent();
            }
            if (!resourceReached || !queueReached) return false;
            if (!SameOriginalSingleArm(row.QueueFiling().queueTransitionGroupArms[controlCount + index], start.arm) ||
                !SameCanonicalDecision(nativeParent, start.armPreparation.parentGroup.decision) ||
                start.armPreparation.memberIndex != controlCount + index) return false;
            if (start.initialVariableReadUse.Valid() && !variables.MatchesPreparedTimelineReadUse(
                    start.initialVariableReadUse, group->cut, start.renderHandle, commit.armCommitProof,
                    originalSourceSubmissions, staged.preparedStartFrame - scratch.row->startFrame)) return false;
            for (std::uint32_t priorFuture = 0; priorFuture <= futureIndex; ++priorFuture) {
                const auto* previous = FindFrontierAttempt(*this, scratch.storage.queueFutureAttempts[priorFuture]);
                if (previous == nullptr) return false;
                const auto limit = priorFuture == futureIndex ? index : previous->queueSuccessorVoiceStartCount;
                for (std::uint32_t prior = 0; prior < limit; ++prior) {
                    const auto& voice = previous->queueSuccessorVoiceStarts[prior];
                    if (voice.arm.slot == start.arm.slot || voice.renderHandle == start.renderHandle ||
                        (SameCanonicalDecision(voice.armPreparation.parentGroup.decision,
                            start.armPreparation.parentGroup.decision) &&
                         voice.armPreparation.memberIndex == start.armPreparation.memberIndex)) return false;
                }
            }
            if (++count > pendingVariableFutureSources.size()) return false;
        }
    }
    if (static_cast<std::size_t>(std::count_if(pendingVariableFutureSources.begin(), pendingVariableFutureSources.end(),
            [](const auto& original) { return original.Empty(); })) < count) return false;
    if (scratch.row->Invocation().variableControlOuterRootInstance == 0 &&
        !CapturePendingVariableGroupFutureNodes(scratch, links, *group)) return false;
    if (!CapturePendingVariableQueueNativeOrigins(scratch, links)) return false;
    for (std::uint32_t futureIndex = 0; futureIndex < scratch.queueFutureAttemptCount; ++futureIndex) {
        const auto& future = *FindFrontierAttempt(*this, scratch.storage.queueFutureAttempts[futureIndex]);
        for (std::uint32_t index = 0; index < future.queueSuccessorVoiceStartCount; ++index) {
            const auto& start = future.queueSuccessorVoiceStarts[index];
            auto& staged = pendingVariableLeafSources[start.arm.slot];
            auto found = std::find_if(pendingVariableFutureSources.begin(), pendingVariableFutureSources.end(),
                [](const auto& original) { return original.Empty(); });
            assert(found != pendingVariableFutureSources.end());
            auto& captured = *found;
            captured.group = group;
            captured.service = future.continuationService;
            captured.partition = future.continuationPartition;
            captured.queue = future.queueFuturePreparedQueue->Token();
            captured.arm = start.arm;
            captured.parentGroup = start.armPreparation.parentGroup;
            captured.memberIndex = start.armPreparation.memberIndex;
            captured.ordinal = group->futureSourceCount++;
            captured.sourceIdentity = staged.sourceIdentity;
            captured.programGeneration = staged.programGeneration;
            captured.parent = staged.parent;
            captured.epoch = ReadPlayableMemberReference(future.queueFutureMemberBase + index).leafEpoch;
            captured.preparedStartFrame = staged.preparedStartFrame;
            captured.release = staged.physicalRelease;
            captured.retained = true;
            staged.group = group;
            staged.cut = group->cut;
            staged.leafIndex = static_cast<std::uint32_t>(found - pendingVariableFutureSources.begin());
            staged.domain = OriginalPendingVariableLeafSource::Domain::QueueFuture;
        }
    }
    return true;
}

bool Engine::SealPendingVariableGroupInitialSideNativeGroup(EngineActionPlayScratch& scratch,
    EnginePlayableServiceRow& service, bool discrete, const ScheduleGroupSliceIdentity& identity,
    const ScheduleGroupSliceInput& input) noexcept {
    auto* group = PreparedPendingVariableGroupFor(scratch.storage);
    if (group == nullptr || group->Empty()) return true;
    if (group->engine != this || scratch.row == nullptr || group->accepted ||
        &service.Invocation() != &scratch.row->Invocation()) return false;
    OriginalPendingVariableGroupHolder::NestedInitialSide* original = nullptr;
    for (std::uint32_t side = 0; side < group->nestedInitialSideCount; ++side) {
        auto& candidate = group->nestedInitialSides[side];
        if (ResolvePlayableService(candidate.service) != &service ||
            candidate.side != (discrete ? VariableControlSide::Discrete : VariableControlSide::Continuous)) continue;
        if (original != nullptr) return false;
        original = &candidate;
    }
    SchedulePageGroupView native{};
    ArmGroupSnapshot arms{};
    const auto actualArms = discrete ? service.variableControlDiscreteArmGroup : service.variableControlContinuousArmGroup;
    if (original == nullptr || !SameCanonicalDecision(original->decision, input.decision) ||
        original->memberCount != input.memberCount || original->armGroup.slot != actualArms.slot ||
        original->armGroup.generation != actualArms.generation ||
        !variableControlInstances.MatchesOriginalInitialSideReceipt(original->original,
            original->instance, original->side, input.decision, original->bank) ||
        (original->group.Valid() && !(original->group == identity)) ||
        !identity.Exact() || identity.committedRow >= originalQueueGroupHolders.size() ||
        !SameCanonicalDecision(identity.decision, input.decision) || identity.sliceIndex != input.sliceIndex ||
        !timelinePool.IsOriginalQueueFutureGroupRegistrationFor(
            originalQueueGroupHolders[identity.committedRow], identity, scratch.row->Invocation().actionFiring) ||
        !timelinePool.ResolveScheduleGroupSliceProducer(identity, &native) ||
        native.memberCount != input.memberCount || native.sourceControlCount != 0 || native.frontier != nullptr ||
        !armGroups.Capture(actualArms, &arms) || arms.memberCount != input.memberCount ||
        !SameCanonicalDecision(arms.parent, input.decision)) return false;
    for (std::uint16_t member = 0; member < input.memberCount; ++member) {
        ArmGroupMemberSnapshot actual{};
        if (native.members == nullptr || input.members == nullptr ||
            !armGroups.CaptureMember(actualArms, member, &actual) ||
            !SameOriginalSingleArm(native.members[member], input.members[member]) ||
            !SameOriginalSingleArm(actual.token, input.members[member])) return false;
    }
    original->group = identity;
    return true;
}

bool Engine::CapturePendingVariableGroupTopology(EngineActionPlayScratch& scratch,
    const PlayableInstanceTable::PreparedParentLinksProof& links,
    OriginalPendingVariableGroupHolder& group) noexcept {
    const auto& row = *scratch.row;
    if (row.Invocation().variableControlOuterRootInstance != 0) return true;
    for (std::uint32_t index = 0; index < scratch.variableControlChildCount; ++index) {
        const auto kind = scratch.variableControlChildKinds[index];
        if (kind != PlayableKind::Sound && kind != PlayableKind::Track && kind != PlayableKind::Segment &&
            kind != PlayableKind::Container) return true;
    }
    constexpr auto nodeCapacity = 2u * kMaxKnownScheduleLeaves;
    if (row.variableControlChildCount > kMaxKnownScheduleLeaves ||
        scratch.voiceStartCount > kMaxKnownScheduleLeaves ||
        scratch.variableControlChildCount > nodeCapacity ||
        scratch.variableControlLeafChildCount > nodeCapacity - scratch.variableControlChildCount) return false;
    OriginalPendingVariableGroupHolder::InitialTopology topology;
    try {
        const auto allocateColumn = [&](auto& column, std::size_t count) {
            if (count == 0) return true;
            if (!AllowNativeBackingAllocation()) return false;
            column.resize(count);
            return true;
        };
        if (!allocateColumn(topology.nodes, scratch.variableControlChildCount + scratch.variableControlLeafChildCount) ||
            !allocateColumn(topology.topNodes, row.variableControlChildCount) ||
            !allocateColumn(topology.leafNodes, scratch.voiceStartCount) ||
            !allocateColumn(topology.leafTops, scratch.voiceStartCount)) return false;
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return false;
    } catch (const std::length_error&) {
        return false;
    }
    if (row.ownerInstance != scratch.instance.Handle() || row.ownerEpoch != scratch.instance.ScheduleEpoch() ||
        row.variableControlChildCount > scratch.variableControlChildCount ||
        row.variableControlNestedChildCount != scratch.variableControlChildCount ||
        row.variableControlChildCount > topology.topNodes.size() ||
        scratch.voiceStartCount > topology.leafNodes.size() ||
        scratch.variableControlChildCount + scratch.variableControlLeafChildCount > topology.nodes.size()) return false;
    std::array<PlayableInstanceTable::PreparedNodeCensusEntry, 2u * kMaxKnownScheduleLeaves + 1u> census{};
    census[0] = {&scratch.instance, PlayableKind::Container};
    std::uint32_t censusCount = 1;
    const auto append = [&](const PreparedPlayableInstance& original, PlayableKind kind) noexcept {
        if (!original.Valid() || censusCount == census.size()) return false;
        for (std::uint32_t index = 0; index < topology.nodeCount; ++index)
            if (topology.nodes[index].handle == original.Handle()) return false;
        auto& node = topology.nodes[topology.nodeCount++];
        node.handle = original.Handle();
        node.parent = original.Parent();
        node.epoch = original.ScheduleEpoch();
        node.kind = kind;
        census[censusCount++] = {&original, kind};
        return true;
    };
    for (std::uint32_t index = 0; index < scratch.variableControlChildCount; ++index)
        if (!append(scratch.variableControlChildren[index], scratch.variableControlChildKinds[index])) return false;
    topology.structuralCount = topology.nodeCount;
    for (std::uint32_t index = 0; index < scratch.variableControlLeafChildCount; ++index)
        if (!append(scratch.variableControlLeafChildren[index], PlayableKind::Sound)) return false;
    if (!playableInstances.MatchesPreparedOriginalNodeCensus(links, {census.data(), censusCount})) return false;
    topology.topCount = row.variableControlChildCount;
    topology.leafCount = scratch.voiceStartCount;
    for (std::uint32_t index = 0; index < topology.topCount; ++index) {
        const auto& node = topology.nodes[index];
        if (node.parent != row.ownerInstance || node.handle != row.variableControlChildInstances[index] ||
            node.epoch != row.variableControlChildEpochs[index] || node.kind != row.variableControlChildKinds[index]) return false;
        topology.topNodes[index] = index;
    }
    for (std::uint32_t index = 0; index < topology.leafCount; ++index) {
        std::uint32_t found = UINT32_MAX, top = UINT32_MAX;
        for (std::uint32_t node = 0; node < topology.nodeCount; ++node)
            if (topology.nodes[node].handle == row.variableControlLeafInstances[index]) found = node;
        if (found == UINT32_MAX || topology.nodes[found].kind != PlayableKind::Sound ||
            topology.nodes[found].epoch != row.variableControlLeafEpochs[index] ||
            scratch.voiceStarts[index].armPreparation.programGeneration != topology.nodes[found].handle) return false;
        for (std::uint32_t prior = 0; prior < index; ++prior)
            if (topology.leafNodes[prior] == found) return false;
        for (std::uint32_t root = 0; root < topology.topCount; ++root) {
            if (!playableInstances.MatchesPreparedOriginalAncestry(links,
                    topology.nodes[found].handle, topology.nodes[topology.topNodes[root]].handle)) continue;
            if (top != UINT32_MAX) return false;
            top = root;
        }
        if (top == UINT32_MAX) return false;
        topology.leafNodes[index] = found;
        topology.leafTops[index] = top;
    }
    for (std::uint32_t index = 0; index < topology.nodeCount; ++index) {
        const auto& node = topology.nodes[index];
        if (!playableInstances.MatchesPreparedOriginalAncestry(links, node.handle, row.ownerInstance)) return false;
        std::uint32_t descendants = 0;
        for (std::uint32_t leaf = 0; leaf < topology.leafCount; ++leaf)
            descendants += playableInstances.MatchesPreparedOriginalAncestry(links,
                topology.nodes[topology.leafNodes[leaf]].handle, node.handle);
        if (node.kind == PlayableKind::Sound && descendants != 1) return false;
    }
    for (std::uint32_t index = 0; index < topology.nodeCount; ++index) {
        auto& node = topology.nodes[index];
        auto* original = ResolveOriginalPlayableBaseline(this, playableInstances, node.handle);
        if (original == nullptr || !original->Borrow(&node.loan) ||
            node.loan.OriginalParent() != node.parent || node.loan.OriginalScheduleEpoch() != node.epoch) return false;
    }
    topology.sealed = scratch.queueFutureAttemptCount == 0;
    group.topology_ = std::move(topology);
    return true;
}

bool Engine::CapturePendingVariableGroupFutureNodes(EngineActionPlayScratch& scratch,
    const PlayableInstanceTable::PreparedParentLinksProof& links,
    OriginalPendingVariableGroupHolder& group) noexcept {
    if (group.engine != this || scratch.row == nullptr || group.futureNodeCount != 0 ||
        scratch.queueFutureAttemptCount > scratch.storage.queueFutureAttempts.size() ||
        scratch.queueFutureAttemptCount > scratch.storage.queueFutureOwners.size()) return false;
    std::size_t total = 0;
    const auto parentSlot = actionPlayScratch.IndexOf(scratch);
    // Future trees have their own commit census, while the arranging Queue belongs to links.
    for (std::uint32_t index = 0; index < scratch.queueFutureAttemptCount; ++index) {
        const auto token = scratch.storage.queueFutureAttempts[index];
        const auto& owner = scratch.storage.queueFutureOwners[index];
        const auto* future = FindFrontierAttempt(*this, token);
        if (future == nullptr || future->row == nullptr || !future->queueFutureExecution || !future->prepared ||
            !future->frontierOwnerLedgerComplete || future->storage.phase != EngineFrontierAttemptPhase::Preparing ||
            owner.engine != this || owner.committed || owner.parent.slot != parentSlot ||
            owner.parent.generation != scratch.storage.generation || owner.child.slot != token.slot ||
            owner.child.generation != token.generation || future->queueFutureParent.slot != parentSlot ||
            future->queueFutureParent.generation != scratch.storage.generation ||
            ResolvePlayableService(future->continuationService) != future->row ||
            future->continuationPartition.slot != future->row->partition.slot ||
            future->continuationPartition.generation != future->row->partition.generation ||
            future->row->invocation != scratch.row->invocation ||
            future->row->invocationGeneration != scratch.row->invocationGeneration ||
            !playableInstances.MatchesPreparedOriginalAncestry(links, future->row->ownerInstance,
                scratch.row->ownerInstance)) return false;
        const auto queueNode = std::find_if(group.topology_.nodes.begin(),
            group.topology_.nodes.begin() + group.topology_.nodeCount, [&](const auto& node) {
                return node.handle == future->row->ownerInstance && node.epoch == future->row->ownerEpoch &&
                    node.kind == PlayableKind::Container;
            });
        if (queueNode == group.topology_.nodes.begin() + group.topology_.nodeCount) return false;
        if (future->row->QueueFiling().queueSameProgramKey) {
            if (future->variableControlNestedQueueSuccessor.Handle() != 0 ||
                future->queueSuccessorVoiceStartCount != 0) return false;
            continue;
        }
        const auto& tree = future->playableTreeExecutor;
        const auto count = tree.PreparedInstanceCensusCount();
        if (owner.originalParentLinks != &links || !tree.InstanceCommitProofsHeld() || !tree.Validate() ||
            count == 0 || count > UINT32_MAX - total ||
            future->queueSuccessorVoiceStartCount > future->queueSuccessorVoiceStarts.size() ||
            future->queueFuturePreparedQueue == nullptr || !future->queueFuturePreparedQueue->Valid() ||
            future->queueFuturePreparedQueue->Token().slot != future->row->queueInstance.slot ||
            future->queueFuturePreparedQueue->Token().generation != future->row->queueInstance.generation ||
            !future->variableControlNestedQueueSuccessor.Valid() ||
            future->variableControlNestedQueueSuccessor.Parent() != future->row->ownerInstance) return false;
        const auto root = future->variableControlNestedQueueSuccessor.Handle();
        std::uint32_t rootCount = 0, sounds = 0;
        for (std::size_t node = 0; node < count; ++node) {
            const auto* original = tree.PreparedInstanceCensusToken(node);
            auto* baseline = original == nullptr ? nullptr :
                ResolveOriginalPlayableBaseline(this, playableInstances, original->Handle());
            PlayableKind kind{};
            if (baseline == nullptr || !playableInstances.CaptureOriginalPreparedNodeKind(*original, *baseline, &kind) ||
                std::any_of(group.topology_.nodes.begin(), group.topology_.nodes.begin() + group.topology_.nodeCount,
                    [&](const auto& current) { return current.handle == original->Handle(); })) return false;
            rootCount += original->Handle() == root;
            sounds += kind == PlayableKind::Sound;
            for (std::uint32_t priorFuture = 0; priorFuture <= index; ++priorFuture) {
                const auto* prior = FindFrontierAttempt(*this, scratch.storage.queueFutureAttempts[priorFuture]);
                if (prior == nullptr) return false;
                const auto limit = priorFuture == index ? node : prior->playableTreeExecutor.PreparedInstanceCensusCount();
                for (std::size_t previous = 0; previous < limit; ++previous) {
                    const auto* other = prior->playableTreeExecutor.PreparedInstanceCensusToken(previous);
                    if (other == nullptr || other->Handle() == original->Handle()) return false;
                }
            }
            auto cursor = original->Handle();
            bool reached = false;
            for (std::size_t depth = 0; depth < count; ++depth) {
                const PreparedPlayableInstance* actual = nullptr;
                for (std::size_t candidate = 0; candidate < count; ++candidate) {
                    const auto* entry = tree.PreparedInstanceCensusToken(candidate);
                    if (entry != nullptr && entry->Handle() == cursor) actual = entry;
                }
                if (actual == nullptr) return false;
                if (actual->Handle() == root) {
                    reached = actual->Parent() == future->row->ownerInstance;
                    break;
                }
                cursor = actual->Parent();
            }
            if (!reached) return false;
            if (kind == PlayableKind::Sound) {
                std::uint32_t voices = 0;
                for (std::uint32_t voice = 0; voice < future->queueSuccessorVoiceStartCount; ++voice)
                    voices += future->queueSuccessorVoiceStarts[voice].armPreparation.programGeneration == original->Handle();
                if (voices != 1) return false;
                for (std::size_t child = 0; child < count; ++child) {
                    const auto* candidate = tree.PreparedInstanceCensusToken(child);
                    if (candidate == nullptr || candidate->Parent() == original->Handle()) return false;
                }
            }
        }
        if (rootCount != 1 || sounds != future->queueSuccessorVoiceStartCount) return false;
        total += count;
    }
    const auto occupied = UnavailableRows(pendingVariableFutureNodes,
        [](const auto& node) noexcept { return node.Empty(); });
    if (total > UINT32_MAX - occupied ||
        !pendingVariableFutureNodes.ConstructThrough(occupied + static_cast<std::uint32_t>(total))) return false;
    // All capacity, factory identities and closed parent paths have passed before saving records.
    for (std::uint32_t index = 0; index < scratch.queueFutureAttemptCount; ++index) {
        const auto token = scratch.storage.queueFutureAttempts[index];
        const auto& future = *FindFrontierAttempt(*this, token);
        if (future.row->QueueFiling().queueSameProgramKey) continue;
        const auto& tree = future.playableTreeExecutor;
        for (std::size_t node = 0; node < tree.PreparedInstanceCensusCount(); ++node) {
            const auto& original = *tree.PreparedInstanceCensusToken(node);
            const auto* baseline = ResolveOriginalPlayableBaseline(this, playableInstances, original.Handle());
            PlayableKind kind{};
            const bool captured = playableInstances.CaptureOriginalPreparedNodeKind(original, *baseline, &kind);
            assert(captured);
            (void)captured;
            auto found = std::find_if(pendingVariableFutureNodes.begin(), pendingVariableFutureNodes.end(),
                [](const auto& entry) { return entry.Empty(); });
            assert(found != pendingVariableFutureNodes.end());
            *found = {&group, future.continuationService, future.continuationPartition,
                future.queueFuturePreparedQueue->Token(), token, original.Handle(), original.Parent(),
                future.variableControlNestedQueueSuccessor.Handle(), original.ScheduleEpoch(), kind,
                group.futureNodeCount++, false};
        }
    }
    group.topology_.sealed = true;
    return true;
}

bool Engine::MatchesPendingVariableGroupFutureNodes(const OriginalPendingVariableGroupHolder& group,
    bool retiredSources) const noexcept {
    if (group.engine != this || group.futureNodeCount > pendingVariableFutureNodes.size()) return false;
    std::uint32_t count = 0;
    for (const auto& node : pendingVariableFutureNodes) {
        if (node.group != &group) continue;
        if (++count > group.futureNodeCount || node.ordinal >= group.futureNodeCount ||
            !node.service.Valid() || !node.partition.Valid() || !node.queue.Valid() || !node.preparation.Valid() ||
            node.handle == 0 || node.parent == 0 || node.futureRoot == 0 || node.epoch == 0) return false;
        for (const auto& other : pendingVariableFutureNodes)
            if (&other != &node && other.group == &group &&
                (other.ordinal == node.ordinal || other.handle == node.handle)) return false;
        auto cursor = node.handle;
        bool reached = false;
        for (std::uint32_t depth = 0; depth < group.futureNodeCount; ++depth) {
            const OriginalPendingVariableFutureNode* actual = nullptr;
            for (const auto& candidate : pendingVariableFutureNodes)
                if (candidate.group == &group && candidate.handle == cursor &&
                    candidate.preparation.slot == node.preparation.slot &&
                    candidate.preparation.generation == node.preparation.generation &&
                    SameSelectionServiceReference(candidate.service, node.service) && candidate.futureRoot == node.futureRoot)
                    actual = &candidate;
            if (actual == nullptr) return false;
            if (actual->handle == node.futureRoot) {
                reached = actual->parent == node.service.owner;
                break;
            }
            cursor = actual->parent;
        }
        if (!reached) return false;
        if (node.disposed) {
            if (!retiredSources) return false;
            continue;
        }
        const auto* service = const_cast<Engine*>(this)->ResolvePlayableService(node.service);
        if (service == nullptr || service->partition.slot != node.partition.slot ||
            service->partition.generation != node.partition.generation ||
            service->queueInstance.slot != node.queue.slot || service->queueInstance.generation != node.queue.generation)
            return false;
        const auto* baseline = ResolveOriginalPlayableBaseline(const_cast<Engine*>(this),
            const_cast<PlayableInstanceTable&>(playableInstances), node.handle);
        if (baseline == nullptr || !playableInstances.IsOriginalLifetimeCurrent(*baseline) ||
            baseline->OriginalParent() != node.parent || baseline->OriginalScheduleEpoch() != node.epoch) return false;
        const auto actual = playableInstances.Classify(node.handle);
        if (!actual.live) continue;
        if (actual.parent != node.parent || actual.scheduleEpoch != node.epoch || actual.kind != node.kind) return false;
        std::uint32_t children = 0;
        for (auto child = actual.firstChild; child != 0; child = playableInstances.NextSibling(child)) {
            if (++children > group.futureNodeCount || std::count_if(pendingVariableFutureNodes.begin(),
                    pendingVariableFutureNodes.end(), [&](const auto& candidate) {
                        return candidate.group == &group && candidate.parent == node.handle && candidate.handle == child;
                    }) != 1) return false;
        }
        const auto expected = std::count_if(pendingVariableFutureNodes.begin(), pendingVariableFutureNodes.end(),
            [&](const auto& candidate) { return candidate.group == &group && candidate.parent == node.handle &&
                playableInstances.Classify(candidate.handle).live; });
        if (children != expected || (node.kind == PlayableKind::Sound && children != 0)) return false;
    }
    return count == group.futureNodeCount;
}

bool Engine::MatchesPendingVariableGroupTopology(const OriginalPendingVariableGroupHolder& group,
    const EnginePlayableServiceRow& row, bool retiredSources) noexcept {
    const auto& topology = group.topology_;
    if (group.engine != this || !topology.sealed || topology.topCount != row.variableControlChildCount ||
        topology.leafCount != group.leafCount || topology.leafCount != row.scheduleLeafCount ||
        topology.structuralCount != row.variableControlNestedChildCount ||
        !MatchesPendingVariableGroupFutureNodes(group, retiredSources)) return false;
    if (retiredSources && group.leafRetirement != OriginalPendingVariableGroupHolder::LeafRetirement::Settled) return false;
    for (std::uint32_t index = 0; index < topology.structuralCount; ++index) {
        const auto& node = topology.nodes[index];
        if (node.handle != row.variableControlChildInstances[index] || node.epoch != row.variableControlChildEpochs[index] ||
            node.kind != row.variableControlChildKinds[index]) return false;
    }
    for (std::uint32_t leaf = 0; leaf < topology.leafCount; ++leaf) {
        const auto& node = topology.nodes[topology.leafNodes[leaf]];
        if (node.handle != row.variableControlLeafInstances[leaf] || node.epoch != row.variableControlLeafEpochs[leaf]) return false;
        if (retiredSources && !originalSourceSubmissions.PendingInstalledSourceRetirementSettled(
                group.leafRetirementReceipts[leaf], group.leafArms[leaf])) return false;
    }
    for (std::uint32_t top = 0; top < topology.topCount; ++top) {
        const auto& node = topology.nodes[topology.topNodes[top]];
        if (node.handle != row.variableControlChildInstances[top] || node.epoch != row.variableControlChildEpochs[top] ||
            node.kind != row.variableControlChildKinds[top]) return false;
    }
    for (std::uint32_t index = 0; index < topology.nodeCount; ++index) {
        const auto& node = topology.nodes[index];
        const auto actual = playableInstances.Classify(node.handle);
        if (!actual.live) {
            if (!retiredSources || !node.nativeDisposition) return false;
            continue;
        }
        if (actual.parent != node.parent || actual.scheduleEpoch != node.epoch || actual.kind != node.kind ||
            (!node.nativeDisposition && (!playableInstances.IsOriginalLifetimePinFor(node.loan, node.handle) ||
                !playableInstances.IsOriginalLifetimeCurrent(node.loan)))) return false;
        std::uint32_t children = 0;
        for (auto child = actual.firstChild; child != 0; child = playableInstances.NextSibling(child)) {
            if (++children > topology.nodeCount + group.futureNodeCount || std::count_if(topology.nodes.begin(),
                    topology.nodes.begin() + topology.nodeCount, [&](const auto& sealed) {
                        return sealed.handle == child && sealed.parent == node.handle;
                    }) + std::count_if(pendingVariableFutureNodes.begin(), pendingVariableFutureNodes.end(),
                        [&](const auto& sealed) { return sealed.group == &group && sealed.handle == child &&
                            sealed.parent == node.handle; }) != 1) return false;
        }
        const auto expected = std::count_if(topology.nodes.begin(), topology.nodes.begin() + topology.nodeCount,
            [&](const auto& sealed) { return sealed.parent == node.handle && playableInstances.Classify(sealed.handle).live; }) +
            std::count_if(pendingVariableFutureNodes.begin(), pendingVariableFutureNodes.end(), [&](const auto& sealed) {
                return sealed.group == &group && sealed.parent == node.handle && playableInstances.Classify(sealed.handle).live;
            });
        if (children != expected || (node.kind == PlayableKind::Sound && children != 0)) return false;
    }
    const auto root = playableInstances.Classify(row.ownerInstance);
    if (!root.live || root.scheduleEpoch != row.ownerEpoch) return false;
    std::uint32_t children = 0;
    for (auto child = root.firstChild; child != 0; child = playableInstances.NextSibling(child)) {
        if (++children > topology.topCount || std::count_if(topology.topNodes.begin(),
                topology.topNodes.begin() + topology.topCount, [&](auto index) {
                    return topology.nodes[index].handle == child;
                }) != 1) return false;
    }
    return children == std::count_if(topology.topNodes.begin(), topology.topNodes.begin() + topology.topCount,
        [&](auto index) { return playableInstances.Classify(topology.nodes[index].handle).live; });
}

bool Engine::CapturePendingVariableGroupRetiredMemberStorage(OriginalPendingVariableGroupHolder& group,
    EnginePlayableServiceRow& row) noexcept {
    if (group.engine != this || group.reprepare_.engine != nullptr || group.leafCount != row.scheduleLeafCount ||
        group.leafCount > group.reprepare_.members.size() || !MatchesPendingVariableGroupTopology(group, row,
            group.leafRetirement == OriginalPendingVariableGroupHolder::LeafRetirement::Settled) ||
        row.variableControlChildCount > kMaxKnownScheduleLeaves ||
        row.variableControlChildCount > group.reprepare_.children.size()) return false;
    group.reprepare_.membersCaptured = false;
    std::array<OriginalPendingVariableGroupHolder::InitialReprepare::MemberStorage,
        kMaxKnownScheduleLeaves> members{};
    for (std::uint32_t index = 0; index < group.leafCount; ++index) {
        auto& member = members[index];
        EnginePlayableServiceRow* owner = nullptr;
        std::size_t resolvedSlot = 0;
        if (!ResolveImmediateInitialMemberSlots(*this, row, index, &member.logicalSlot, &member.physicalSlot) ||
            !CapturePlayableMemberReference(row, member.logicalSlot, &member.reference) ||
            !ResolvePlayableMember(member.reference, &owner, &resolvedSlot) ||
            !IsPlayableServiceDescendant(*this, *owner, row) ||
            resolvedSlot != member.physicalSlot || member.reference.leaf != row.variableControlLeafInstances[index] ||
            member.reference.leafEpoch != row.variableControlLeafEpochs[index] ||
            member.reference.memberOffset >= playableStorage.currentEventStride ||
            member.reference.memberOffset >= playableStorage.initialProgramStride) return false;
        const auto slot = member.physicalSlot;
        member.arm = ReadPlayableMember(slot).arm;
        member.render = ReadPlayableMember(slot).render;
        member.release = ReadPlayableMember(slot).release;
        member.source = ReadPlayableMember(slot).completion.source;
        const auto* record = ResolveMemberProgram(member.reference);
        if (record == nullptr) return false;
        member.program = owner->memberPrograms[member.reference.memberOffset];
        const auto& schedule = record->schedule;
        if (!SameOriginalSingleArm(member.arm, group.leafArms[index]) || member.render == 0 ||
            !member.release.Valid() || schedule.ownerInstance != member.reference.leaf ||
            schedule.ownerInstanceScheduleEpoch != member.reference.leafEpoch ||
            schedule.runtimeProgram.program != &record->runtime)
            return false;
        if (group.leafRetirement == OriginalPendingVariableGroupHolder::LeafRetirement::None) {
            const auto* source = sourceTerminals.Resolve(member.source);
            if (source == nullptr || source->leaf != member.reference.leaf ||
                source->acceptedEpoch != member.reference.leafEpoch || source->render != member.render ||
                source->release.slot != member.release.slot ||
                source->release.targetSequence != member.release.targetSequence || source->controller != owner->rootInstance ||
                ResolveSourceResourceOwner(source->resourceOwner) != owner ||
                ReadPlayableMember(slot).completion.resourcesRetired) return false;
        }
        for (std::uint32_t prior = 0; prior < index; ++prior)
            if (members[prior].logicalSlot == member.logicalSlot || members[prior].physicalSlot == slot) return false;
    }
    std::copy_n(members.begin(), group.leafCount, group.reprepare_.members.begin());
    group.reprepare_.childCount = row.variableControlChildCount;
    std::copy_n(row.variableControlChildInstances.begin(), row.variableControlChildCount,
        group.reprepare_.children.begin());
    std::copy_n(row.variableControlChildEpochs.begin(), row.variableControlChildCount,
        group.reprepare_.childEpochs.begin());
    group.reprepare_.membersCaptured = true;
    return true;
}

bool Engine::MatchesPendingVariableGroupRetiredMemberStorage(const OriginalPendingVariableGroupHolder& group,
    EnginePlayableServiceRow& row, std::uint32_t index) noexcept {
    const auto& issued = group.reprepare_;
    if (!issued.membersCaptured || index >= group.leafCount || !group.topology_.sealed ||
        issued.engine != this || issued.cut != group.cut || !variables.CanReleaseReadCut(group.cut)) return false;
    const auto& original = issued.members[index];
    EnginePlayableServiceRow* owner = nullptr;
    std::size_t slot = 0;
    if (!original.source.Valid() || original.logicalSlot >= PlayableMemberCount() ||
        original.reference.memberOffset >= playableStorage.currentEventStride ||
        original.reference.memberOffset >= playableStorage.initialProgramStride ||
        !ResolvePlayableMember(original.reference, &owner, &slot) ||
        !IsPlayableServiceDescendant(*this, *owner, row) || slot != original.physicalSlot)
        return false;
    const auto& reference = ReadPlayableMemberReference(original.logicalSlot);
    const auto& member = ReadPlayableMember(slot).completion;
    const auto offset = original.reference.memberOffset;
    const auto* record = ResolveMemberProgram(original.reference);
    if (record == nullptr || owner->memberPrograms[offset] != original.program) return false;
    const auto& runtime = record->runtime;
    const auto& schedule = record->schedule;
    return reference.service.token == original.reference.service.token &&
        reference.service.owner == original.reference.service.owner && reference.service.epoch == original.reference.service.epoch &&
        reference.service.invocationGeneration == original.reference.service.invocationGeneration &&
        reference.partitionGeneration == original.reference.partitionGeneration && reference.memberOffset == offset &&
        reference.leaf == original.reference.leaf && reference.leafEpoch == original.reference.leafEpoch &&
        reference.authoredChildOrdinal == original.reference.authoredChildOrdinal &&
        group.topology_.leafTops[index] < issued.childCount &&
        issued.children[group.topology_.leafTops[index]] ==
            group.topology_.nodes[group.topology_.topNodes[group.topology_.leafTops[index]]].handle &&
        issued.childEpochs[group.topology_.leafTops[index]] ==
            group.topology_.nodes[group.topology_.topNodes[group.topology_.leafTops[index]]].epoch &&
        group.topology_.nodes[group.topology_.leafNodes[index]].handle == original.reference.leaf &&
        group.topology_.nodes[group.topology_.leafNodes[index]].epoch == original.reference.leafEpoch &&
        SameOriginalSingleArm(ReadPlayableMember(slot).arm, original.arm) &&
        SameOriginalSingleArm(original.arm, group.leafArms[index]) &&
        ReadPlayableMember(slot).render == original.render &&
        ReadPlayableMember(slot).release.slot == original.release.slot &&
        ReadPlayableMember(slot).release.targetSequence == original.release.targetSequence &&
        schedule.ownerInstance == original.reference.leaf && schedule.ownerInstanceScheduleEpoch == original.reference.leafEpoch &&
        schedule.runtimeProgram.program == &runtime && schedule.runtimeProgram.programGeneration == runtime.generation &&
        runtime.generation == original.reference.leaf && runtime.payloadCount == 1 &&
        runtime.payloads == record->payloads.data() &&
        schedule.events == record->events.data() && schedule.eventCount == 1 &&
        SameOriginalSingleArm(schedule.armToken, original.arm) &&
        !member.source.Valid() && member.resourcesRetired && member.completedSource.kind != SourceTerminalKind::None &&
        member.completedSource.kind != SourceTerminalKind::ProducerFailure &&
        member.completedSource.kind != SourceTerminalKind::IntegrityAbort &&
        member.sourceRender == original.render && SameOriginalSingleArm(member.sourceStartArm, original.arm) &&
        member.sourceStartedBlockSequence == 0 && member.sourceReleaseSequence != 0 &&
        mixer.BlocksRendered() > member.sourceReleaseSequence && sourceTerminals.Resolve(original.source) == nullptr &&
        voices.ReleaseObserved(original.release);
}

bool PendingVariableReplacementEmptyCensus(const EngineActionPlayScratch& child) noexcept {
    return child.voiceStartCount == 0 && child.frontierCurrentVoiceOwnerCount == 0 &&
        child.variableControlChildCount == 0 && child.variableControlLeafChildCount == 0 &&
        child.pendingVariableReplacementTopCount == 0 && child.pendingVariableReplacementLeafCount == 0 &&
        child.pendingVariableReplacementCommandCount == 0 && child.instance.Handle() == 0 &&
        child.playableTreeExecutor.InstanceReservationCount() == 0 &&
        child.playableTreeExecutor.ContainerReservationCount() == 0 &&
        child.playableTreeExecutor.OwnerTokenCount() == 0 && !child.playableTreeExecutor.ParentLinkProofHeld() &&
        child.storage.ownerLedger.Empty();
}

bool Engine::CapturePendingVariableReplacementTopology(EngineActionPlayScratch& child,
    std::span<const PendingVariableGroupChild> leaves) noexcept {
    auto& topology = child.pendingVariableReplacementTopology;
    if (topology.sealed || topology.nodeCount != 0 || child.row == nullptr ||
        child.variableControlChildCount < child.pendingVariableReplacementTopCount ||
        child.variableControlChildCount > kMaxKnownScheduleLeaves || leaves.size() != child.voiceStartCount ||
        leaves.size() > topology.leafNodes.size()) return false;
    if (child.variableControlChildCount == 0) {
        if (!PendingVariableReplacementEmptyCensus(child)) return false;
        topology.sealed = true;
        return true;
    }
    const auto* links = child.playableTreeExecutor.OriginalPreparedParentLinks(playableInstances);
    if (links == nullptr) return false;
    std::array<PlayableInstanceTable::PreparedNodeCensusEntry, 2u * kMaxKnownScheduleLeaves> census{};
    const auto append = [&](const PreparedPlayableInstance& original, PlayableKind kind) noexcept {
        if (!original.Valid() || topology.nodeCount == topology.nodes.size()) return false;
        for (std::uint32_t index = 0; index < topology.nodeCount; ++index)
            if (topology.nodes[index].handle == original.Handle()) return false;
        auto& node = topology.nodes[topology.nodeCount];
        node.handle = original.Handle();
        node.parent = original.Parent();
        node.epoch = original.ScheduleEpoch();
        node.kind = kind;
        census[topology.nodeCount++] = {&original, kind};
        return true;
    };
    for (std::uint32_t top = 0; top < child.variableControlChildCount; ++top) {
        if (!append(child.variableControlChildren[top], child.variableControlChildKinds[top]) ||
            (top < child.pendingVariableReplacementTopCount &&
             topology.nodes[top].parent != child.row->ownerInstance)) return false;
    }
    for (std::uint32_t leaf = 0; leaf < child.variableControlLeafChildCount; ++leaf)
        if (!append(child.variableControlLeafChildren[leaf], PlayableKind::Sound)) return false;
    if (!playableInstances.MatchesPreparedOriginalNodeCensus(*links, {census.data(), topology.nodeCount}) ||
        !IssueOriginalPlayableLifetimes(*links)) return false;
    for (std::uint32_t index = 0; index < leaves.size(); ++index) {
        const auto top = leaves[index].topIndex == UINT32_MAX ? index : leaves[index].topIndex;
        if (top >= child.pendingVariableReplacementTopCount) return false;
        std::uint32_t found = UINT32_MAX;
        for (std::uint32_t node = 0; node < topology.nodeCount; ++node)
            if (topology.nodes[node].handle == child.variableControlLeafHandles[index]) found = node;
        if (found == UINT32_MAX || topology.nodes[found].kind != PlayableKind::Sound ||
            topology.nodes[found].epoch != child.variableControlLeafEpochs[index] ||
            !playableInstances.MatchesPreparedOriginalAncestry(*links,
                topology.nodes[found].handle, topology.nodes[top].handle)) return false;
        for (std::uint32_t prior = 0; prior < index; ++prior)
            if (topology.leafNodes[prior] == found) return false;
        topology.leafNodes[index] = found;
        topology.leafTops[index] = top;
    }
    for (std::uint32_t node = 0; node < topology.nodeCount; ++node) {
        auto& original = topology.nodes[node];
        if (!playableInstances.MatchesPreparedOriginalAncestry(*links, original.handle, child.row->ownerInstance))
            return false;
        if (original.kind == PlayableKind::Sound && std::count(topology.leafNodes.begin(),
                topology.leafNodes.begin() + leaves.size(), node) != 1) return false;
        auto* baseline = ResolveOriginalPlayableBaseline(this, playableInstances, original.handle);
        if (baseline == nullptr || !baseline->Borrow(&original.original) ||
            original.original.OriginalParent() != original.parent ||
            original.original.OriginalScheduleEpoch() != original.epoch) return false;
    }
    topology.sealed = true;
    return true;
}

bool Engine::MatchesPendingVariableReplacementLeafOrigin(const EngineActionPlayScratch& child,
    std::uint32_t index) noexcept {
    const auto& topology = child.pendingVariableReplacementTopology;
    if (!topology.sealed || index >= child.voiceStartCount || index >= topology.leafNodes.size() ||
        topology.leafNodes[index] >= topology.nodeCount || topology.leafTops[index] >= child.variableControlChildCount)
        return false;
    const auto& leaf = topology.nodes[topology.leafNodes[index]];
    const auto& top = topology.nodes[topology.leafTops[index]];
    bool belongsToTop = leaf.handle == top.handle;
    auto parent = leaf.parent;
    for (std::uint32_t depth = 0; !belongsToTop && parent != 0 && depth < topology.nodeCount; ++depth) {
        belongsToTop = parent == top.handle;
        if (belongsToTop) break;
        const auto found = std::find_if(topology.nodes.begin(), topology.nodes.begin() + topology.nodeCount,
            [parent](const auto& node) { return node.handle == parent; });
        if (found == topology.nodes.begin() + topology.nodeCount) break;
        parent = found->parent;
    }
    return leaf.kind == PlayableKind::Sound && leaf.handle == child.variableControlLeafHandles[index] &&
        leaf.epoch == child.variableControlLeafEpochs[index] &&
        belongsToTop && (leaf.handle != top.handle || top.kind == PlayableKind::Sound) &&
        playableInstances.IsOriginalLifetimePinFor(leaf.original, leaf.handle) &&
        playableInstances.IsOriginalLifetimeCurrent(leaf.original) &&
        leaf.original.OriginalParent() == leaf.parent && leaf.original.OriginalScheduleEpoch() == leaf.epoch &&
        playableInstances.IsOriginalLifetimePinFor(top.original, top.handle) &&
        playableInstances.IsOriginalLifetimeCurrent(top.original);
}

bool Engine::CapturePendingVariableReplacementFutureTopology(EngineActionPlayScratch& child) noexcept {
    const auto& current = child.pendingVariableReplacementTopology;
    const auto* links = child.playableTreeExecutor.OriginalPreparedParentLinks(playableInstances);
    if (!current.sealed || child.row == nullptr || child.queueFutureAttemptCount > child.storage.queueFutureAttempts.size() ||
        child.queueFutureAttemptCount > child.storage.queueFutureOwners.size() ||
        (child.queueFutureAttemptCount != 0 && links == nullptr)) return false;
    for (std::uint32_t index = 0; index < child.queueFutureAttemptCount; ++index) {
        const auto token = child.storage.queueFutureAttempts[index];
        const auto& owner = child.storage.queueFutureOwners[index];
        auto* future = FindFrontierAttempt(*this, token);
        if (future == nullptr || future->row == nullptr || !future->queueFutureExecution || !future->prepared ||
            !future->frontierOwnerLedgerComplete || future->storage.phase != EngineFrontierAttemptPhase::Preparing ||
            owner.engine != this || owner.committed || owner.rootLinkDeferred ||
            FindFrontierAttempt(*this, owner.parent) != &child || owner.parent.generation != child.storage.generation ||
            owner.child.slot != token.slot || owner.child.generation != token.generation ||
            future->queueFutureParent.slot != owner.parent.slot || future->queueFutureParent.generation != owner.parent.generation ||
            ResolvePlayableService(future->continuationService) != future->row ||
            future->continuationPartition.slot != future->row->partition.slot ||
            future->continuationPartition.generation != future->row->partition.generation ||
            future->row->invocation != child.row->invocation ||
            future->row->invocationGeneration != child.row->invocationGeneration) return false;
        auto& topology = future->pendingVariableReplacementTopology;
        if (topology.sealed || topology.nodeCount != 0 ||
            std::count_if(current.nodes.begin(), current.nodes.begin() + current.nodeCount, [&](const auto& node) {
                return node.handle == future->row->ownerInstance && node.epoch == future->row->ownerEpoch &&
                    node.kind == PlayableKind::Container;
            }) != 1) return false;
        topology.futureParent = owner.parent;
        topology.futurePreparation = token;
        topology.futureService = future->continuationService;
        topology.futurePartition = future->continuationPartition;
        topology.futureQueue = future->row->queueInstance;
        topology.futureRoot = future->variableControlNestedQueueSuccessor.Handle();
        if (future->row->QueueFiling().queueSameProgramKey) {
            if (topology.futureRoot != 0 || future->queueSuccessorVoiceStartCount != 0) return false;
            topology.sealed = true;
            continue;
        }
        const auto& tree = future->playableTreeExecutor;
        const auto count = tree.PreparedInstanceCensusCount();
        if (count == 0 || count > topology.nodes.size() || !tree.InstanceCommitProofsHeld() || !tree.Validate() ||
            owner.originalParentLinks != links || !future->variableControlNestedQueueSuccessor.Valid() ||
            future->variableControlNestedQueueSuccessor.Parent() != future->row->ownerInstance ||
            future->queueSuccessorVoiceStartCount > future->queueSuccessorVoiceStarts.size()) return false;
        std::uint32_t roots = 0, sounds = 0;
        for (std::size_t node = 0; node < count; ++node) {
            const auto* original = tree.PreparedInstanceCensusToken(node);
            auto* baseline = original == nullptr ? nullptr :
                ResolveOriginalPlayableBaseline(this, playableInstances, original->Handle());
            PlayableKind kind{};
            if (baseline == nullptr || !playableInstances.CaptureOriginalPreparedNodeKind(*original, *baseline, &kind) ||
                std::any_of(current.nodes.begin(), current.nodes.begin() + current.nodeCount,
                    [&](const auto& other) { return other.handle == original->Handle(); })) return false;
            for (std::uint32_t priorFuture = 0; priorFuture <= index; ++priorFuture) {
                const auto* prior = FindFrontierAttempt(*this, child.storage.queueFutureAttempts[priorFuture]);
                if (prior == nullptr) return false;
                const auto& priorTopology = prior->pendingVariableReplacementTopology;
                if (std::any_of(priorTopology.nodes.begin(), priorTopology.nodes.begin() + priorTopology.nodeCount,
                        [&](const auto& other) { return other.handle == original->Handle(); })) return false;
            }
            auto cursor = original->Handle();
            bool reached = false;
            for (std::size_t depth = 0; depth < count; ++depth) {
                const PreparedPlayableInstance* entry = nullptr;
                for (std::size_t candidate = 0; candidate < count; ++candidate) {
                    const auto* actual = tree.PreparedInstanceCensusToken(candidate);
                    if (actual != nullptr && actual->Handle() == cursor) entry = actual;
                }
                if (entry == nullptr) return false;
                if (entry->Handle() == topology.futureRoot) {
                    reached = entry->Parent() == future->row->ownerInstance;
                    break;
                }
                cursor = entry->Parent();
            }
            if (!reached) return false;
            roots += original->Handle() == topology.futureRoot;
            if (kind == PlayableKind::Sound) {
                ++sounds;
                std::uint32_t voices = 0;
                for (std::uint32_t voice = 0; voice < future->queueSuccessorVoiceStartCount; ++voice)
                    voices += future->queueSuccessorVoiceStarts[voice].armPreparation.programGeneration == original->Handle();
                if (voices != 1) return false;
                for (std::size_t descendant = 0; descendant < count; ++descendant) {
                    const auto* actual = tree.PreparedInstanceCensusToken(descendant);
                    if (actual == nullptr || actual->Parent() == original->Handle()) return false;
                }
            }
            auto& saved = topology.nodes[topology.nodeCount++];
            saved.handle = original->Handle();
            saved.parent = original->Parent();
            saved.epoch = original->ScheduleEpoch();
            saved.kind = kind;
            if (!baseline->Borrow(&saved.original) || saved.original.OriginalParent() != saved.parent ||
                saved.original.OriginalScheduleEpoch() != saved.epoch) return false;
        }
        if (roots != 1 || sounds != future->queueSuccessorVoiceStartCount) return false;
        topology.sealed = true;
    }
    return true;
}

bool Engine::MatchesPendingVariableReplacementFutureTopology(const EngineActionPlayScratch& child,
    bool committed) noexcept {
    if (child.row == nullptr || child.queueFutureAttemptCount > child.storage.queueFutureAttempts.size() ||
        child.queueFutureAttemptCount > child.storage.queueFutureOwners.size()) return false;
    for (std::uint32_t index = 0; index < child.queueFutureAttemptCount; ++index) {
        const auto token = child.storage.queueFutureAttempts[index];
        const auto& owner = child.storage.queueFutureOwners[index];
        const auto* future = FindFrontierAttempt(*this, token);
        if (future == nullptr || future->row == nullptr || !future->queueFutureExecution ||
            owner.engine != this || owner.committed != committed || owner.rootLinkDeferred ||
            FindFrontierAttempt(*this, owner.parent) != &child || owner.parent.generation != child.storage.generation ||
            owner.child.slot != token.slot || owner.child.generation != token.generation ||
            future->queueFutureParent.slot != owner.parent.slot || future->queueFutureParent.generation != owner.parent.generation ||
            ResolvePlayableService(future->continuationService) != future->row ||
            future->row->invocation != child.row->invocation ||
            future->row->invocationGeneration != child.row->invocationGeneration) return false;
        const auto& saved = future->pendingVariableReplacementTopology;
        const auto& tree = future->playableTreeExecutor;
        if (!saved.sealed || saved.nodeCount > saved.nodes.size() ||
            saved.futureParent.slot != owner.parent.slot || saved.futureParent.generation != owner.parent.generation ||
            saved.futurePreparation.slot != token.slot || saved.futurePreparation.generation != token.generation ||
            !SameSelectionServiceReference(saved.futureService, future->continuationService) ||
            saved.futurePartition.slot != future->continuationPartition.slot ||
            saved.futurePartition.generation != future->continuationPartition.generation ||
            saved.futurePartition.slot != future->row->partition.slot || saved.futurePartition.generation != future->row->partition.generation ||
            saved.futureQueue.slot != future->row->queueInstance.slot || saved.futureQueue.generation != future->row->queueInstance.generation ||
            saved.futureRoot != future->variableControlNestedQueueSuccessor.Handle()) return false;
        if (future->row->QueueFiling().queueSameProgramKey) {
            if (saved.nodeCount != 0 || saved.futureRoot != 0 || future->queueSuccessorVoiceStartCount != 0) return false;
            continue;
        }
        const auto* links = child.playableTreeExecutor.OriginalPreparedParentLinks(playableInstances);
        if (saved.nodeCount == 0 || tree.PreparedInstanceCensusCount() != saved.nodeCount ||
            (committed ? !tree.Committed() || future->storage.phase != EngineFrontierAttemptPhase::PrivateCommitted ||
                owner.originalParentLinks != nullptr : !tree.InstanceCommitProofsHeld() || !tree.Validate() ||
                future->storage.phase != EngineFrontierAttemptPhase::Preparing || links == nullptr || owner.originalParentLinks != links))
            return false;
        for (std::uint32_t node = 0; node < saved.nodeCount; ++node) {
            const auto& record = saved.nodes[node];
            const auto* original = tree.PreparedInstanceCensusToken(node);
            if (original == nullptr || original->Handle() != record.handle || original->Parent() != record.parent ||
                original->ScheduleEpoch() != record.epoch || !playableInstances.IsOriginalLifetimePinFor(record.original, record.handle) ||
                !playableInstances.IsOriginalLifetimeCurrent(record.original) || record.original.OriginalParent() != record.parent ||
                record.original.OriginalScheduleEpoch() != record.epoch) return false;
        }
    }
    return true;
}

bool Engine::MatchesPendingVariableReplacementTopology(const EngineActionPlayScratch& child,
    bool committed) noexcept {
    const auto& topology = child.pendingVariableReplacementTopology;
    if (!topology.sealed || child.row == nullptr ||
        child.variableControlChildCount < child.pendingVariableReplacementTopCount ||
        child.variableControlChildCount > kMaxKnownScheduleLeaves ||
        child.variableControlLeafChildCount > child.variableControlLeafChildren.size() ||
        topology.nodeCount != child.variableControlChildCount + child.variableControlLeafChildCount ||
        topology.nodeCount > topology.nodes.size() || !MatchesPendingVariableReplacementFutureTopology(child, committed)) return false;
    if (topology.nodeCount == 0) return PendingVariableReplacementEmptyCensus(child);
    const auto visitNodes = [&](auto&& visitor) noexcept {
        for (std::uint32_t index = 0; index < topology.nodeCount; ++index)
            if (!visitor(topology.nodes[index])) return false;
        for (std::uint32_t index = 0; index < child.queueFutureAttemptCount; ++index) {
            const auto& saved = FindFrontierAttempt(*this, child.storage.queueFutureAttempts[index])->pendingVariableReplacementTopology;
            for (std::uint32_t node = 0; node < saved.nodeCount; ++node)
                if (!visitor(saved.nodes[node])) return false;
        }
        return true;
    };
    std::uint32_t allCount = 0;
    visitNodes([&](const auto&) noexcept { ++allCount; return true; });
    const auto matchesCommittedNode = [&](const auto& node) noexcept {
        const auto actual = playableInstances.Classify(node.handle);
        if (!actual.live || actual.kind != node.kind || actual.parent != node.parent || actual.scheduleEpoch != node.epoch)
            return false;
        std::uint32_t children = 0, expected = 0;
        visitNodes([&](const auto& candidate) noexcept { expected += candidate.parent == node.handle; return true; });
        for (auto descendant = actual.firstChild; descendant != 0; descendant = playableInstances.NextSibling(descendant)) {
            std::uint32_t matches = 0;
            visitNodes([&](const auto& candidate) noexcept {
                matches += candidate.handle == descendant && candidate.parent == node.handle;
                return true;
            });
            if (++children > allCount || matches != 1) return false;
        }
        return children == expected && (node.kind != PlayableKind::Sound || children == 0);
    };
    std::array<PlayableInstanceTable::PreparedNodeCensusEntry, 2u * kMaxKnownScheduleLeaves> census{};
    for (std::uint32_t index = 0; index < topology.nodeCount; ++index) {
        const auto& node = topology.nodes[index];
        if (!playableInstances.IsOriginalLifetimePinFor(node.original, node.handle) ||
            !playableInstances.IsOriginalLifetimeCurrent(node.original) ||
            node.original.OriginalParent() != node.parent || node.original.OriginalScheduleEpoch() != node.epoch)
            return false;
        if (index < child.variableControlChildCount) {
            if ((index < child.pendingVariableReplacementTopCount && node.parent != child.row->ownerInstance) ||
                node.kind != child.variableControlChildKinds[index] ||
                node.handle != child.variableControlChildren[index].Handle() ||
                node.epoch != child.variableControlChildren[index].ScheduleEpoch()) return false;
            census[index] = {&child.variableControlChildren[index], node.kind};
        } else census[index] = {&child.variableControlLeafChildren[index - child.variableControlChildCount], PlayableKind::Sound};
        if (committed && !matchesCommittedNode(node)) return false;
    }
    for (std::uint32_t index = 0; index < child.voiceStartCount; ++index)
        if (!MatchesPendingVariableReplacementLeafOrigin(child, index)) return false;
    if (!committed) {
        const auto* links = child.playableTreeExecutor.OriginalPreparedParentLinks(playableInstances);
        return links != nullptr && playableInstances.MatchesPreparedOriginalNodeCensus(*links,
            {census.data(), topology.nodeCount});
    }
    if (!visitNodes(matchesCommittedNode)) return false;
    const auto root = playableInstances.Classify(child.row->ownerInstance);
    if (!root.live || root.scheduleEpoch != child.row->ownerEpoch) return false;
    std::uint32_t roots = 0;
    for (auto top = root.firstChild; top != 0; top = playableInstances.NextSibling(top))
        if (++roots > child.pendingVariableReplacementTopCount || std::count_if(topology.nodes.begin(),
                topology.nodes.begin() + child.pendingVariableReplacementTopCount,
                [&](const auto& original) { return original.handle == top; }) != 1) return false;
    return roots == child.pendingVariableReplacementTopCount;
}

EngineActionPlayScratch* Engine::PreparePendingVariableGroupFactory(EngineActionPlayScratch& producer,
    const EngineImmediateEntryAttempt& attempt, std::uint64_t anchor, bool replaceSelection) noexcept {
    auto* group = OriginalPendingVariableGroupForReprepare(producer, attempt);
    if (group == nullptr || !group->ReprepareReady() || anchor == UINT64_MAX) return nullptr;
    if (group->reprepare_.replacementChildren.Valid()) {
        auto* child = FindFrontierAttempt(*this, group->reprepare_.replacementChildren);
        return child != nullptr && !child->prepared && child->row == producer.row &&
            child->storage.phase == EngineFrontierAttemptPhase::PendingVariableChildren &&
            child->pendingVariableReplacementAnchorFrame == anchor &&
            child->pendingVariableReplacementCut == group->cut &&
            MatchesPendingVariableReplacementProducer(*child, producer, attempt) &&
            AdoptPendingVariableQueueRoles(*child) ? child : nullptr;
    }
    EngineFrontierAttemptToken token;
    auto* child = AcquireFrontierAttempt(*this, &token);
    if (child == nullptr) return nullptr;
    group->reprepare_.replacementChildren = token;
    child->storage.phase = EngineFrontierAttemptPhase::PendingVariableChildren;
    child->row = producer.row;
    child->pendingVariableReplacementService = group->reference;
    child->pendingVariableReplacementProducer = {
        actionPlayScratch.IndexOf(producer), producer.storage.generation};
    child->pendingVariableReplacementEntryGeneration = attempt.generation;
    child->pendingVariableReplacementCut = group->cut;
    child->pendingVariableReplacementAnchorFrame = anchor;
    if (!AdoptPendingVariableQueueRoles(*child)) {
        (void)CancelPendingVariableGroupChildren(*group);
        return nullptr;
    }
    child->packLeaseBorrowed = !producer.row->variableControlWorldUsesCurrentAuthority &&
        producer.row->Invocation().packLease.leaseToken != 0;
    child->packLease = producer.row->Invocation().packLease;
    child->packPlaybackView = producer.row->Invocation().packPlaybackView;
    auto& context = child->storage.initialSelection;
    context = producer.storage.initialSelection;
    context.attemptGeneration = child->storage.generation;
    context.executeFrame = anchor;
    context.materializedOrdinals = {};
    if (replaceSelection && !group->initialSelectionBatch.Empty()) {
        if (!producer.storage.initialSelection.BoundFor(producer.storage.generation) ||
            !group->initialSelectionBatch.MatchesOwner(&selectionMemory, context.identity) ||
            group->initialSelectionBatch.BeginReplacement() != SelectionMemoryStatusV1::Ok) {
            (void)CancelPendingVariableGroupChildren(*group);
            return nullptr;
        }
        context.preparation = {EngineSelectionPreparationMode::PendingReplacement, &group->initialSelectionBatch};
    } else context.preparation = {};
    return child;
}

bool Engine::PreparePendingVariableGroupChildren(EngineActionPlayScratch& producer,
    const EngineImmediateEntryAttempt& attempt, std::uint64_t anchor,
    std::span<const PendingVariableGroupChild> leaves) noexcept {
    std::array<PendingVariableGroupTop, kMaxKnownScheduleLeaves> tops{};
    if (leaves.size() > tops.size()) return false;
    for (std::uint32_t index = 0; index < leaves.size(); ++index) {
        tops[index].root = leaves[index].leaf;
        tops[index].authoredChildOrdinal = leaves[index].authoredChildOrdinal;
        tops[index].side = leaves[index].side;
        tops[index].weight = leaves[index].weight;
    }
    return PreparePendingVariableGroupChildren(producer, attempt, anchor, leaves, {tops.data(), leaves.size()});
}

bool Engine::PreparePendingVariableGroupChildren(EngineActionPlayScratch& producer,
    const EngineImmediateEntryAttempt& attempt, std::uint64_t anchor,
    std::span<const PendingVariableGroupChild> leaves, std::span<const PendingVariableGroupTop> tops) noexcept {
    const auto* scope = activePendingVariableGroupReplacement_;
    auto* group = OriginalPendingVariableGroupForReprepare(producer, attempt);
    if (!pendingVariableGroupReplacementActive || scope == nullptr || group == nullptr ||
        scope->group_ != group || scope->producer_ != &producer || scope->attempt_ != &attempt ||
        scope->producerGeneration_ != producer.storage.generation || scope->attemptGeneration_ != attempt.generation ||
        scope->cut_ != group->cut || !group->ReprepareReady() ||
        leaves.size() > kMaxKnownScheduleLeaves || tops.size() > kMaxKnownScheduleLeaves ||
        preparedVoiceCommandBatchProof.Valid()) return false;
    for (std::uint32_t side = 0; side < scope->sides_.size(); ++side) {
        if (!scope->sides_[side]) continue;
        if (!(*scope->held_)[side].Valid() || !scope->next_[side].Valid() ||
            !(*scope->proofs_)[side].Valid() ||
            !SameCanonicalDecision((*scope->proofs_)[side].Token(), scope->next_[side]) ||
            (*scope->proofs_)[side].Sequence() != producer.row->ticket) return false;
    }
    std::array<std::uint16_t, 2> members{};
    for (const auto& leaf : leaves) {
        if (leaf.side != VariableControlSide::Discrete && leaf.side != VariableControlSide::Continuous) return false;
        const auto side = leaf.side == VariableControlSide::Discrete ? 0u : 1u;
        const auto& proof = (*scope->proofs_)[side];
        if (!scope->sides_[side] || !(*scope->held_)[side].Valid() || !scope->next_[side].Valid() ||
            !proof.Valid() || !SameCanonicalDecision(proof.Token(), scope->next_[side]) ||
            proof.Sequence() != producer.row->ticket || leaf.authoredOffset > INT64_MAX ||
            leaf.authoredOffset > UINT64_MAX - anchor || members[side] == UINT16_MAX) return false;
        ++members[side];
    }
    VariableReadCutReader reader;
    if (!variables.BeginPendingVariableGroupReprepare(*this, producer, attempt, anchor, &reader)) return false;
    auto* child = PreparePendingVariableGroupFactory(producer, attempt, anchor, true);
    if (child == nullptr) return false;
    const auto refuse = [&]() noexcept {
        (void)CancelPendingVariableGroupChildren(*group);
        return false;
    };
    if (tops.size() > child->variableControlChildren.size() ||
        leaves.size() > child->variableControlLeafChildren.size()) return refuse();
    if (!PrepareNativeVoiceSide(*child, false, static_cast<std::uint32_t>(leaves.size()))) return refuse();
    auto& row = *producer.row;
    const VariablePlaybackOrder order{anchor, row.ticket, row.Invocation().actionExecutionOrdinal};
    for (std::uint32_t index = 0; index < tops.size(); ++index) {
        const auto& top = tops[index];
        if (top.side != VariableControlSide::Discrete && top.side != VariableControlSide::Continuous) return refuse();
        const auto side = top.side == VariableControlSide::Discrete ? 0u : 1u;
        if (!scope->sides_[side] || (top.hasLogicalCompletion && top.logicalCompletionOffset > UINT64_MAX - anchor))
            return refuse();
        const auto kind = top.root.kind == PlayableKindV1::Sound ? PlayableKind::Sound
            : top.root.kind == PlayableKindV1::Track ? PlayableKind::Track
            : top.root.kind == PlayableKindV1::Container ? PlayableKind::Container : PlayableKind::Segment;
        if (top.root.kind != PlayableKindV1::Sound && top.root.kind != PlayableKindV1::Track &&
            top.root.kind != PlayableKindV1::Segment && top.root.kind != PlayableKindV1::Container) return refuse();
        child->variableControlChildCount = child->pendingVariableReplacementTopCount = index + 1u;
        child->variableControlChildKinds[index] = kind;
        child->pendingVariableReplacementTops[index] = top;
        child->pendingVariableReplacementTops[index].weight.decision = scope->next_[side];
        auto& instance = child->variableControlChildren[index];
        if (!playableInstances.PrepareAcquire(kind, row.ownerInstance, &instance) ||
            !child->playableTreeExecutor.AdoptPreparedInstanceReservation(&instance)) return refuse();
        ObservePreparedContent(*this, instance, MonitorVariableControlContentFor(*this, row, top.root));
    }
    const auto authority = !row.variableControlWorldUsesCurrentAuthority && row.Invocation().packLease.leaseToken != 0
        ? PlayableExecutionAuthority::Pack(row.Invocation().packPlaybackView)
        : PlayableExecutionAuthority::Current(row.variableControlWorldUsesCurrentAuthority
            ? variables.CurrentPlayableWorld() : row.VariableControlWorld());
    for (std::uint32_t policyIndex = 0; policyIndex < child->frontierPolicyCount; ++policyIndex) {
        auto& node = child->storage.frontierPolicies[policyIndex];
        std::uint32_t tokenIndex = UINT32_MAX;
        if (node.parentIndex == UINT32_MAX) {
            for (std::uint32_t top = 0; top < tops.size(); ++top)
                if (tops[top].frontierPolicyIndex == policyIndex) { tokenIndex = top; break; }
            node.parent = row.ownerInstance;
            node.parentEpoch = row.ownerEpoch;
        } else {
            if (node.parentIndex >= policyIndex) return refuse();
            const auto& parent = child->storage.frontierPolicies[node.parentIndex];
            node.parent = parent.instance;
            node.parentEpoch = parent.instanceEpoch;
            tokenIndex = child->variableControlChildCount;
            const auto kind = node.authored.kind == PlayableKindV1::Container ? PlayableKind::Container
                : node.authored.kind == PlayableKindV1::Track ? PlayableKind::Track
                : node.authored.kind == PlayableKindV1::Segment ? PlayableKind::Segment : PlayableKind::Sound;
            if (tokenIndex >= child->variableControlChildren.size()) return refuse();
            auto& instance = child->variableControlChildren[tokenIndex];
            child->variableControlChildKinds[tokenIndex] = kind;
            ++child->variableControlChildCount;
            if (!playableInstances.PrepareAcquire(kind, node.parent, &instance) ||
                !child->playableTreeExecutor.AdoptPreparedInstanceReservation(&instance)) return refuse();
        }
        if (tokenIndex >= child->variableControlChildCount) return refuse();
        node.instance = child->variableControlChildren[tokenIndex].Handle();
        node.instanceEpoch = child->variableControlChildren[tokenIndex].ScheduleEpoch();
        ObservePreparedContent(*this, child->variableControlChildren[tokenIndex],
            MonitorVariableControlContentFor(*this, row, node.authored));
        if (node.authored.kind != PlayableKindV1::Container) continue;
        const ContainerProgramViewV3* program = nullptr;
        const bool resolved = !row.variableControlWorldUsesCurrentAuthority && row.Invocation().packLease.leaseToken != 0
            ? ResolveSharedContainerProgram(authority, row.Invocation().packPlaybackView, node.authored, &program)
            : ResolveSharedContainerProgram(authority, row.variableControlWorldUsesCurrentAuthority
                ? variables.CurrentPlayableWorld() : row.VariableControlWorld(), node.authored, &program);
        if (!resolved || program == nullptr ||
            (program->mode != ContainerModeV1::Random && program->mode != ContainerModeV1::Sequence &&
             program->mode != ContainerModeV1::VariableControl && program->mode != ContainerModeV1::SequenceQueue &&
             program->mode != ContainerModeV1::RandomQueue) ||
            child->variableControlContainerRowCount >= child->variableControlContainerRows.size() ||
            child->variableControlNestedFrontierCount >= child->variableControlNestedParentIndices.size()) return refuse();
        auto& container = child->variableControlContainerRows[child->variableControlContainerRowCount++];
        const auto loopLimit = !row.variableControlWorldUsesCurrentAuthority && row.Invocation().packLease.leaseToken != 0
            ? ReadPlayableLoopCount(row.Invocation().packPlaybackView, program->containerStableId)
            : ReadPlayableLoopCount(row.variableControlWorldUsesCurrentAuthority
                ? variables.CurrentPlayableWorld() : row.VariableControlWorld(), program->containerStableId);
        if (!containerPlayback.Prepare(playableInstances, node.instance, node.instanceEpoch,
                program->containerStableId, program->programSemanticFingerprint, static_cast<std::uint8_t>(program->mode),
                loopLimit, &container) || !child->playableTreeExecutor.AdoptPreparedContainerReservation(&container)) return refuse();
        const auto nested = child->variableControlNestedFrontierCount++;
        child->variableControlNestedParentIndices[nested] = static_cast<std::uint16_t>(tokenIndex);
        child->variableControlNestedPathOrdinals[nested] = node.occurrenceOrdinal;
        child->variableControlNestedModes[nested] = static_cast<std::uint8_t>(program->mode);
        auto* parent = &row;
        for (auto policy = node.parentIndex; policy != UINT32_MAX;
             policy = child->storage.frontierPolicies[policy].parentIndex) {
            const auto& ancestor = child->storage.frontierPolicies[policy];
            if (!ancestor.service.Valid()) continue;
            parent = ResolvePlayableService(ancestor.service);
            break;
        }
        if (parent == nullptr) return refuse();
        if (program->mode == ContainerModeV1::VariableControl) {
            if (!node.controlBank.Valid() || !PrepareNestedVariableControlInitialResources(*this,
                    *child, *parent, node.instance, program, row.Invocation().worldGeneration,
                    node.controlBank, node.controlBank)) return refuse();
            auto* service = ResolvePlayableService(child->variableControlNestedServices[
                child->variableControlNestedVariableControlCount - 1u]);
            if (service == nullptr || !ConfigureNestedVariableControlInitialPolicy(*service, row,
                    *child, policyIndex, *program, row.variableControlEmitter, anchor, row.ticket)) return refuse();
            continue;
        }
        auto* service = PrepareFrontierPathService(*this, *child, *parent,
            node.instance, node.instanceEpoch, *program);
        if (service == nullptr) return refuse();
        node.service = PlayableServiceReference(*service);
        service->parentChildOrdinal = node.occurrenceOrdinal;
        service->startFrame = anchor;
        service->ticket = row.ticket;
        service->activeLeafInstance = 0;
        service->frontierChildService = {};
        if (!SetNestedVariableControlPropertyPath(*service, row, child->storage.frontierPolicies,
                child->frontierPolicyCount, policyIndex, true)) return refuse();
        if (program->mode == ContainerModeV1::SequenceQueue || program->mode == ContainerModeV1::RandomQueue) {
            SharedInitialFrontier frontier{};
            const auto fingerprint = !row.variableControlWorldUsesCurrentAuthority && row.Invocation().packLease.leaseToken != 0
                ? row.Invocation().packPlaybackView.WorldSemanticFingerprint()
                : (row.variableControlWorldUsesCurrentAuthority
                    ? variables.CurrentPlayableWorld() : row.VariableControlWorld()).identity.runtimeSemanticFingerprint;
            const SharedInitialFrontierRequest request{
                {row.Invocation().worldGeneration, fingerprint, row.root.stableId,
                 row.Invocation().invocationEmitter, child->storage.initialSelection.identity.callerSeed, row.ticket},
                service->selectedChildOrdinals.data(), service->selectionCount - 1u, config.mixRate.SampleRate(),
                config.maxKnownScheduleLeaves, kSelectionPathNodeCapacity};
            const auto status = !row.variableControlWorldUsesCurrentAuthority && row.Invocation().packLease.leaseToken != 0
                ? PrepareSharedInitialFrontier(*this, row.Invocation().packPlaybackView, node.authored, program,
                    nullptr, request, &frontier)
                : PrepareSharedInitialFrontier(*this, row.variableControlWorldUsesCurrentAuthority
                    ? variables.CurrentPlayableWorld() : row.VariableControlWorld(), node.authored, program,
                    nullptr, request, &frontier);
            if ((status != SharedInitialFrontierStatus::Ok && status != SharedInitialFrontierStatus::ZeroWork) ||
                frontier.authoredChild == nullptr ||
                frontier.queue.frontier.initial.currentChildOrdinal != node.selectedOrdinal ||
                !PrepareFrontierQueueMode(*this, *child, *service, *program, frontier.queue.frontier.initial,
                    frontier.queue.frontier.resetInitial, frontier.queue.frontier.next, frontier.queue.randomSeed,
                    frontier.queue.frontier.status == QueueSequenceStepStatus::Successor)) return refuse();
            service->queueInitialCohortEntryFrame = anchor;
        }
        if (parent != &row && !parent->variableControlInstance.Valid())
            parent->frontierChildService = node.service;
    }
    const auto resolveNested = [&](const PlayableRefV1& ref) noexcept -> const ContainerProgramViewV3* {
        const ContainerProgramViewV3* program = nullptr;
        const bool resolved = !row.variableControlWorldUsesCurrentAuthority && row.Invocation().packLease.leaseToken != 0
            ? ResolveSharedContainerProgram(authority, row.Invocation().packPlaybackView, ref, &program)
            : ResolveSharedContainerProgram(authority, row.variableControlWorldUsesCurrentAuthority
                ? variables.CurrentPlayableWorld() : row.VariableControlWorld(), ref, &program);
        return resolved ? program : nullptr;
    };
    if (!PopulateNestedVariableControlInitialChildren(*this, *child, anchor, resolveNested) ||
        !RegisterNestedVariableControlInitialOwners(*this, *child, nullptr)) return refuse();
    if (pendingVariableGroupPoliciesPreparedHookForTest != nullptr)
        pendingVariableGroupPoliciesPreparedHookForTest(*this, *child,
            pendingVariableGroupPoliciesPreparedContextForTest);
    // Root indices retain the outer logical mapping; nested indices name native side owners.
    if (child->pendingVariableReplacementControls.size() < 2u || child->pendingVariableReplacementGroups.size() < 3u)
        return refuse();
    child->pendingVariableReplacementControlCount = 2;
    for (std::uint32_t side = 0; side < 2; ++side) {
        auto& control = child->pendingVariableReplacementControls[side];
        control.service = PlayableServiceReference(row);
        control.instance = row.variableControlInstance;
        control.side = side == 0 ? VariableControlSide::Discrete : VariableControlSide::Continuous;
        control.decision = scope->next_[side];
        control.bank = side == 0 ? row.variableControlDiscreteBank : row.variableControlContinuousBank;
        control.input = group->initialDecisionInputs[side];
    }
    for (std::uint32_t index = 0; index < child->variableControlNestedVariableControlCount; ++index) {
        auto* service = ResolvePlayableService(child->variableControlNestedServices[index]);
        if (service == nullptr) return refuse();
        for (const auto side : {VariableControlSide::Discrete, VariableControlSide::Continuous}) {
            auto& reservation = side == VariableControlSide::Continuous &&
                    !child->variableControlNestedDecisionContinuous[index]
                ? child->storage.nestedContinuousDecisions[index] : child->variableControlNestedDecisions[index];
            const auto decision = side == VariableControlSide::Discrete
                ? service->variableControlDiscreteDecision : service->variableControlContinuousDecision;
            if (!decision.Valid()) continue;
            const auto slot = child->pendingVariableReplacementControlCount;
            if (slot >= child->pendingVariableReplacementControls.size() || !reservation.Valid() ||
                !SameCanonicalDecision(reservation.Token(), decision)) return refuse();
            auto& control = child->pendingVariableReplacementControls[slot];
            control.service = child->variableControlNestedServices[index];
            control.instance = service->variableControlInstance;
            control.side = side;
            control.decision = decision;
            control.bank = side == VariableControlSide::Discrete
                ? service->variableControlDiscreteBank : service->variableControlContinuousBank;
            control.input = reservation.OriginalRequest();
            control.preparationIndex = index;
            if (!variableControlInstances.IssueOriginalInitialSideReceipt(
                    child->variableControlNestedVariableControls[index], side, &control.original)) return refuse();
            const auto* baseline = ResolveOriginalSingleDecisionBaseline(this, decisions, decision);
            if (baseline == nullptr || !decisions.MatchesOriginalDecisionFactory(*baseline, control.input)) return refuse();
            ++child->pendingVariableReplacementControlCount;
        }
    }
    for (std::uint32_t policy = 0; policy < child->frontierPolicyCount; ++policy) {
        const auto& node = child->storage.frontierPolicies[policy];
        if (node.authored.kind != PlayableKindV1::Track && node.authored.kind != PlayableKindV1::Segment) continue;
        auto* resource = ResolvePreparedResourceService(*this, row, node.instance,
            child->variableControlChildren, child->variableControlLeafChildren);
        if (resource == nullptr) return refuse();
        if (resource == &row) continue;
        resource->activeLeafInstance = node.instance;
        MaterializedScheduleSet materialized{};
        const auto status = !row.variableControlWorldUsesCurrentAuthority && row.Invocation().packLease.leaseToken != 0
            ? MaterializeSchedule(row.Invocation().packPlaybackView, node.authored, config.mixRate.SampleRate(),
                config.maxKnownScheduleLeaves, kSelectionPathNodeCapacity, &materialized)
            : MaterializeSchedule(row.variableControlWorldUsesCurrentAuthority
                ? variables.CurrentPlayableWorld() : row.VariableControlWorld(), node.authored,
                config.mixRate.SampleRate(), &materialized);
        if (status == ScheduleMaterializeStatus::ZeroWork) {
            if (materialized.zeroWorkCompletionOffsetFrames > UINT64_MAX - anchor) return refuse();
            resource->hasZeroWorkCompletion = true;
            resource->zeroWorkCompletionFrame = anchor + materialized.zeroWorkCompletionOffsetFrames;
            resource->zeroWorkMarker = true;
            resource->startFrame = resource->zeroWorkCompletionFrame;
            resource->pendingFutureCount = 1;
        } else if (status != ScheduleMaterializeStatus::Ok) return refuse();
    }
    members = {};
    std::array<std::uint16_t, EngineActionPlayScratch::kPendingVariableReplacementControlCapacity> nativeMembers{};
    for (std::uint32_t index = 0; index < leaves.size(); ++index) {
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
        if (harken::detail::RefusePendingVariablePrepareForTest(*this, *child,
                harken::detail::PendingVariablePrepareStageForTest::VoiceInstall, index)) return refuse();
#endif
        const auto& leaf = leaves[index];
        const auto side = leaf.side == VariableControlSide::Discrete ? 0u : 1u;
        const auto top = leaf.topIndex == UINT32_MAX ? index : leaf.topIndex;
        if (top >= tops.size() || leaf.side != tops[top].side ||
            leaf.authoredChildOrdinal != tops[top].authoredChildOrdinal) return refuse();
        auto* instance = &child->variableControlChildren[top];
        auto kind = child->variableControlChildKinds[top];
        if (leaf.frontierPolicyIndex != UINT32_MAX) {
            if (leaf.frontierPolicyIndex >= child->frontierPolicyCount) return refuse();
            const auto& node = child->storage.frontierPolicies[leaf.frontierPolicyIndex];
            const auto found = std::find_if(child->variableControlChildren.begin(),
                child->variableControlChildren.begin() + child->variableControlChildCount,
                [&](const auto& candidate) { return candidate.Handle() == node.instance; });
            if (found == child->variableControlChildren.begin() + child->variableControlChildCount) return refuse();
            instance = &*found;
            kind = child->variableControlChildKinds[static_cast<std::size_t>(found - child->variableControlChildren.begin())];
        }
        if (kind != PlayableKind::Sound) {
            const auto slot = child->variableControlLeafChildCount++;
            if (slot >= child->variableControlLeafChildren.size()) return refuse();
            const auto parent = instance->Handle();
            instance = &child->variableControlLeafChildren[slot];
            if (!playableInstances.PrepareAcquire(PlayableKind::Sound, parent, instance) ||
                !child->playableTreeExecutor.AdoptPreparedInstanceReservation(instance)) return refuse();
        }
        ObservePreparedContent(*this, *instance, MonitorVariableControlContentFor(*this, row, leaf.leaf));
        child->variableControlLeafHandles[index] = instance->Handle();
        child->variableControlLeafEpochs[index] = instance->ScheduleEpoch();
        auto& start = child->voiceStarts[index];
        child->voiceStartCount = index + 1u;
        auto cut = group->cut;
        const bool ownedWeight = leaf.side == VariableControlSide::Continuous &&
            row.variableControlIndependentFrontier;
        PreparedVariableControlLeafBinding binding{};
        if (!ResolveVariableControlLeafBinding(*this, child->storage.frontierPolicies,
                child->frontierPolicyCount, leaf.frontierPolicyIndex, anchor, &binding)) return refuse();
        auto controlIndex = side;
        auto controlOrdinal = leaf.authoredChildOrdinal;
        if (binding.memberCount != 0) {
            const auto& member = binding.members[0];
            const auto actualSide = member.discrete ? VariableControlSide::Discrete : VariableControlSide::Continuous;
            controlIndex = UINT32_MAX;
            for (std::uint32_t control = 2; control < child->pendingVariableReplacementControlCount; ++control) {
                const auto& candidate = child->pendingVariableReplacementControls[control];
                if (candidate.side == actualSide && ResolvePlayableService(candidate.service) == member.owner) {
                    if (controlIndex != UINT32_MAX) return refuse();
                    controlIndex = control;
                }
            }
            if (controlIndex == UINT32_MAX) return refuse();
            controlOrdinal = member.ordinal;
        }
        if (ownedWeight) {
            if (binding.weightCount >= binding.weights.size()) return refuse();
            auto& weight = binding.weights[binding.weightCount++];
            weight.owner = {row.ownerInstance, row.ownerEpoch, 1};
            weight.segment = leaf.weight;
            weight.segment.decision = scope->next_[side];
        }
        const auto& control = child->pendingVariableReplacementControls[controlIndex];
        const auto nativeMember = nativeMembers[controlIndex]++;
        auto& mirror = child->pendingVariableReplacementLeaves[index];
        mirror.side = leaf.side;
        mirror.memberOrdinal = members[side]++;
        mirror.controlIndex = controlIndex;
        mirror.controlChildOrdinal = controlOrdinal;
        mirror.frontierPolicyIndex = leaf.frontierPolicyIndex;
        mirror.nativeMemberOrdinal = nativeMember;
        mirror.authoredOffset = leaf.authoredOffset;
        auto* resource = ResolvePreparedResourceService(*this, *producer.row, instance->Handle(),
            child->variableControlChildren, child->variableControlLeafChildren);
        if (resource == nullptr) return refuse();
        std::size_t memberSlot = 0;
        if (!PreparePlayableMemberStorage(*this, *resource,
                StorageBasesForRow(*this, *producer.row).member + index,
                instance->Handle(), instance->ScheduleEpoch(), &memberSlot, &mirror.storageReference)) return refuse();
        auto* memberProgram = AcquireMemberProgram(*resource, mirror.storageReference);
        if (memberProgram == nullptr) return refuse();
        mirror.program = {instance->Handle(), &memberProgram->runtime};
        if (resource != producer.row) {
            auto terminal = instance->Parent();
            resource->activeLeafInstance = kind == PlayableKind::Sound ? instance->Handle() : terminal;
        }
        auto captures = child->voiceStarts.Captures();
        if (index >= captures.size() ||
            CaptureTimelineVoiceInstall(leaf.voice, &captures[index].voice, true) != PlayableStartStatus::Accepted)
            return refuse();
        const auto installed = InstallTimelineVoiceStart(*this, captures[index].voice.Input(), instance->Handle(),
            anchor + leaf.authoredOffset, row.ownerInstance, row.rootInstance, nullptr, nullptr,
            {control.decision}, nativeMember, ownedWeight || binding.weightCount != 0 ? nullptr : &leaf.weight,
            &start, nullptr, resource,
            nullptr, true, false, false, true, &cut, order, true, leaf.authoredOffset);
        if (start.prepared && !RegisterCurrentFrontierVoiceOwners(*this, *child)) return refuse();
        if (installed.status != VN_OK || !start.prepared) return refuse();
        if (binding.weightCount != 0 &&
            !voices.PrepareVariableWeightControls(installed.renderHandle, binding.weights.data(), binding.weightCount))
            return refuse();
    }
    members = {};
    // Queue completion preparation reads the physical storage and changes voice facts.
    // Finish it before capturing voice/ledger proofs or the command batch.
    for (std::uint32_t index = 0; index < child->voiceStartCount; ++index) {
        const auto& leaf = leaves[index];
        const auto side = leaf.side == VariableControlSide::Discrete ? 0u : 1u;
        const auto instance = child->variableControlLeafHandles[index];
        const auto epoch = child->variableControlLeafEpochs[index];
        const auto& start = child->voiceStarts[index];
        auto& mirror = child->pendingVariableReplacementLeaves[index];
        mirror.leaf = leaf.leaf;
        mirror.authoredChildOrdinal = leaf.authoredChildOrdinal;
        mirror.weight = leaf.weight;
        mirror.side = leaf.side;
        mirror.memberOrdinal = members[side]++;
        mirror.authoredOffset = leaf.authoredOffset;
        std::size_t slot = 0;
        EnginePlayableServiceRow* resource = nullptr;
        if (!ResolvePlayableMember(mirror.storageReference, &resource, &slot)) return refuse();
        const auto storageBases = StorageBasesForRow(*this, *resource);
        auto* record = ResolveMemberProgram(mirror.storageReference);
        if (record == nullptr || mirror.program.program != &record->runtime) return refuse();
        auto& payload = record->payloads[0];
        auto& event = record->events[0];
        auto& runtime = record->runtime;
        auto& schedule = record->schedule;
        mirror.target = leaf.voice.target;
        mirror.sequence = (*scope->proofs_)[side].Sequence();
        mirror.program = {instance, &runtime};
        payload = {};
        payload.kind = TimelineEventKind::Start;
        payload.target = mirror.target;
        payload.reserved = kTimelineEventTransientStartArm;
        event = {};
        event.logicCommitSequence = mirror.sequence;
        event.executionOrdinal = row.Invocation().actionExecutionOrdinal;
        event.eventIndex = index;
        event.transactionOrdinal = index;
        event.subeventPhase = 20;
        event.frameOffsetFromEntry = static_cast<std::int64_t>(leaf.authoredOffset);
        event.armToken = start.arm;
        runtime = {};
        runtime.readFence = &record->readFence;
        runtime.generation = instance;
        runtime.payloads = &payload;
        runtime.payloadCount = 1;
        schedule = {};
        schedule.ownerInstance = instance;
        schedule.ownerInstanceScheduleEpoch = epoch;
        schedule.transactionId = mirror.sequence;
        schedule.entryAnchorFrame = anchor;
        schedule.events = &event;
        schedule.eventCount = 1;
        schedule.runtimeProgram = mirror.program;
        schedule.armToken = start.arm;
        child->voiceStarts.Captures()[index].Stage(MutablePlayableMember(slot).voice);
        MutablePlayableMember(slot).leaf = mirror.leaf;
        MutablePlayableMember(slot).arm = start.arm;
        MutablePlayableMember(slot).render = start.renderHandle;
        MutablePlayableMember(slot).release = start.releaseObserver;
        MutablePlayableMember(slot).startFrame = anchor + leaf.authoredOffset;
        SetPlayableMemberCompletion(slot, {instance, epoch, start.sourceTerminal});
        MutablePlayableMember(slot).monitorSelection = start.monitorSelection;
        MutablePlayableMember(slot).dynamic = 0;
        if (resource != producer.row && !resource->variableControlIndependentFrontier) {
            const auto member = resource->scheduleLeafCount;
            if (member >= playableStorage.memberStride) return refuse();
            if (member == 0) {
                resource->leaf = leaf.leaf;
                resource->arm = start.arm;
                resource->renderHandle = start.renderHandle;
                resource->releaseObserver = start.releaseObserver;
                resource->schedule = schedule;
            }
            if (!SetPlayableMemberReference(storageBases.member + member, mirror.storageReference)) return refuse();
            ++resource->scheduleLeafCount;
            ++resource->pendingFutureCount;
        }
    }
    child->pendingVariableReplacementLeafCount = child->voiceStartCount;
    VnResult queueResult = VN_OK;
    bool queueProgramCapacityRefused = false;
    if (!PreparePendingVariableReplacementQueueFutures(producer, attempt, *child,
            queueResult, queueProgramCapacityRefused)) return refuse();
    auto* nativeAttempt = FindImmediateEntryAttempt(*this, attempt.root);
    if (nativeAttempt != &attempt) return refuse();
    for (std::uint32_t index = 2; index < child->pendingVariableReplacementControlCount; ++index) {
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
        if (harken::detail::RefusePendingVariablePrepareForTest(*this, *child,
                harken::detail::PendingVariablePrepareStageForTest::NestedGroupReserve, index)) return refuse();
#endif
        auto& control = child->pendingVariableReplacementControls[index];
        std::array<TimelineArmToken, kMaxKnownScheduleLeaves> arms{};
        std::uint16_t count = 0;
        for (std::uint32_t leafIndex = 0; leafIndex < child->voiceStartCount; ++leafIndex) {
            const auto& leaf = child->pendingVariableReplacementLeaves[leafIndex];
            if (leaf.controlIndex != index) continue;
            const auto& start = child->voiceStarts[leafIndex];
            if (!start.prepared || count >= arms.size() || leaf.nativeMemberOrdinal != count ||
                !SameCanonicalDecision(start.armPreparation.parentGroup.decision, control.decision) ||
                start.armPreparation.memberIndex != count) return refuse();
            arms[count++] = start.arm;
        }
        if (count != nativeMembers[index] || !variableControlInstances.MatchesOriginalInitialSideReceipt(
                control.original, control.instance, control.side, control.decision, control.bank) ||
            decisions.PrepareFrontierControlProgram(control.decision, producer.storage.generation) == nullptr)
            return refuse();
        ScheduleGroupSliceInput input{};
        input.executeFrame = anchor;
        input.decision = control.decision;
        input.immediateEntry = {&nativeAttempt->gate, attempt.generation};
        input.members = arms.data();
        input.memberCount = count;
        if (!ReserveOriginalQueueLaneGroup(attempt.root, anchor, input, timelineArms,
                &child->pendingVariableReplacementGroups[index + 1u])) return refuse();
        control.nativeMemberCount = count;
        if (!armGroups.Reserve(control.decision, arms.data(), count, &control.armGroup)) return refuse();
    }
    if (pendingVariableGroupVoicesPreparedHookForTest != nullptr)
        pendingVariableGroupVoicesPreparedHookForTest(*this, *child, pendingVariableGroupVoicesPreparedContextForTest);
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
    if (detail::RefusePendingVariablePrepareForTest(*this, *child,
            detail::PendingVariablePrepareStageForTest::PreparedGroups, 0)) return refuse();
#endif
    child->frontierOwnerLedgerComplete = true;
    if (child->selectionPlayCount != 0 &&
        child->storage.initialSelection.preparation.mode == EngineSelectionPreparationMode::Legacy &&
        !RegisterInitialSelectionOwners(*this, *child)) return refuse();
    if (!child->playableTreeExecutor.ProveInstanceCommits()) return refuse();
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
    if (detail::RefusePendingVariablePrepareForTest(*this, *child,
            detail::PendingVariablePrepareStageForTest::InstanceProofs, 0)) return refuse();
#endif
    if (!tops.empty() && !child->playableTreeExecutor.ProveParentLinks(playableInstances)) return refuse();
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
    if (detail::RefusePendingVariablePrepareForTest(*this, *child,
            detail::PendingVariablePrepareStageForTest::ParentProofs, 0)) return refuse();
#endif
    if (!leaves.empty() && !ProvePreparedFrontierVoiceCommits(*this, *child)) return refuse();
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
    if (detail::RefusePendingVariablePrepareForTest(*this, *child,
            detail::PendingVariablePrepareStageForTest::VoiceProofs, 0)) return refuse();
#endif
    if (!CapturePendingVariableReplacementTopology(*child, leaves)) return refuse();
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
    if (detail::RefusePendingVariablePrepareForTest(*this, *child,
            detail::PendingVariablePrepareStageForTest::TopologyCaptured, 0)) return refuse();
#endif
    if (child->variableControlContainerRowCount != 0 &&
        !child->playableTreeExecutor.ProveContainerCommits(&containerPlayback,
            &child->variableControlContainerRows[0])) return refuse();
    const auto* links = child->playableTreeExecutor.OriginalPreparedParentLinks(playableInstances);
    if (tops.empty() ? !PendingVariableReplacementEmptyCensus(*child) : links == nullptr)
        return refuse();
    if (links != nullptr) {
        if (!PrepareQueueFutureFactoryOutputs(*this, *child, *links)) return refuse();
        for (std::uint32_t queueIndex = 0; queueIndex < child->frontierQueueCount; ++queueIndex) {
            const auto& queue = child->storage.frontierQueues[queueIndex];
            if (!MatchesPendingVariableReplacementQueueIssuer(*child, queue, attempt.root, attempt.generation) ||
                (queue.prepared.Valid() && !JoinOriginalQueueFactoryLifetime(queue.prepared, *links))) return refuse();
        }
    }
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
    if (detail::RefusePendingVariablePrepareForTest(*this, *child,
            detail::PendingVariablePrepareStageForTest::ContainerProofs, 0)) return refuse();
#endif
    if (!CapturePendingVariableReplacementFutureTopology(*child)) return refuse();
    std::uint32_t commandCount = 0;
    for (std::uint32_t index = 0; index < child->voiceStartCount; ++index) {
        const auto& voice = child->voiceStarts[index];
        if (voice.commandCount > actionPlayCommandScratch.size() - commandCount) return refuse();
        std::copy_n(voice.commands.begin(), voice.commandCount, actionPlayCommandScratch.begin() + commandCount);
        commandCount += voice.commandCount;
    }
    if (!AppendPreparedQueueFutureCommands(*this, *child, commandCount)) return refuse();
    child->pendingVariableReplacementCommandCount = commandCount;
    const bool registered = group->reprepare_.cohortHead != nullptr;
    if (commandCount == 0 && child->voiceStartCount != 0) return refuse();
    if (!registered && commandCount != 0) {
        if (!AdmitCommandBatch(*this, commandCount) ||
            !commands.ReserveBatch(commandCount, &child->directCommandReservation)) return refuse();
        child->directCommandsReserved = true;
        if (!PrepareVoiceCommandBatch(*this, &child->directCommandReservation,
                {actionPlayCommandScratch.data(), commandCount})) {
            child->directCommandsReserved = false;
            return refuse();
        }
    } else if (registered) {
        for (std::uint32_t side = 0; side < scope->sides_.size(); ++side) {
            if (!scope->sides_[side]) continue;
            const auto* baseline = ResolveOriginalSingleDecisionBaseline(this, decisions, scope->next_[side]);
            if (baseline == nullptr || !baseline->Borrow(&child->pendingVariableReplacementSideLifetimes[side]))
                return refuse();
        }
    }
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
    if (detail::RefusePendingVariablePrepareForTest(*this, *child,
            detail::PendingVariablePrepareStageForTest::CommandBatchPrepared, 0)) return refuse();
#endif
    if (!registered && !PreparePendingReplacementQueueCurrentFactoryOutputs(*this, *child, producer, attempt))
        return refuse();
    members = {};
    nativeMembers = {};
    for (std::uint32_t index = 0; index < child->voiceStartCount; ++index) {
        const auto& leaf = leaves[index];
        const auto side = leaf.side == VariableControlSide::Discrete ? 0u : 1u;
        const auto& start = child->voiceStarts[index];
        const auto& owner = child->voiceStarts.Owners()[index];
        const auto& mirror = child->pendingVariableReplacementLeaves[index];
        if (!MatchesPendingVariableReplacementControl(*child, *group, mirror.controlIndex)) return refuse();
        const auto& control = child->pendingVariableReplacementControls[mirror.controlIndex];
        if (start.arm.slot >= pendingVariableLeafSources.size()) return refuse();
        const auto& source = pendingVariableLeafSources[start.arm.slot];
        if (source.group != nullptr || source.cut.Valid() || source.parent != row.ownerInstance ||
            start.ledgerPreparation.parent.internalToken != row.ownerInstance ||
            start.ledgerPreparation.parent.previewHandle != 0 ||
            source.programGeneration != child->variableControlLeafHandles[index] ||
            start.armPreparation.programGeneration != source.programGeneration ||
            source.preparedStartFrame != anchor + leaf.authoredOffset ||
            !OriginalSourceSubmissionRegistry::SameToken(source.arm, start.arm) ||
            source.physicalRelease.slot != start.releaseObserver.slot ||
            source.physicalRelease.targetSequence != start.releaseObserver.targetSequence ||
            mirror.memberOrdinal != members[side]++ ||
            mirror.nativeMemberOrdinal != nativeMembers[mirror.controlIndex]++ ||
            !SameCanonicalDecision(start.armPreparation.parentGroup.decision, control.decision) ||
            start.armPreparation.memberIndex != mirror.nativeMemberOrdinal ||
            !playableInstances.MatchesPreparedOriginalAncestry(*links, source.programGeneration, row.ownerInstance) ||
            !variables.MatchesPreparedTimelineReadUse(start.initialVariableReadUse, group->cut,
                start.renderHandle, owner.armCommitProof, originalSourceSubmissions, leaf.authoredOffset) ||
            (!registered && !originalSourceSubmissions.MatchesPreparedInitialGroupSourcePair(source.source, source.body,
                owner.armCommitProof, owner.voiceCommitProof, start.voicePreparation,
                preparedVoiceCommandBatchProof, start.arm, source.sourceIdentity))) return refuse();
        const auto nativeUse = voices.TimelineVariableSourceRead(start.arm.renderSlot, start.arm.renderGeneration);
        if (nativeUse.slot != start.initialVariableReadUse.slot ||
            nativeUse.generation != start.initialVariableReadUse.generation) return refuse();
        for (std::uint32_t previous = 0; previous < index; ++previous)
            if (child->voiceStarts[previous].arm.slot == start.arm.slot ||
                child->voiceStarts[previous].renderHandle == start.renderHandle ||
                (child->voiceStarts[previous].initialVariableReadUse.slot == start.initialVariableReadUse.slot &&
                 child->voiceStarts[previous].initialVariableReadUse.generation == start.initialVariableReadUse.generation)) return refuse();
    }
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
    if (detail::RefusePendingVariablePrepareForTest(*this, *child,
            detail::PendingVariablePrepareStageForTest::SourcePairsPrepared, 0)) return refuse();
#endif
    if (child->storage.initialSelection.preparation.mode == EngineSelectionPreparationMode::PendingReplacement) {
        auto& batch = group->initialSelectionBatch;
        if (batch.SealReplacement(anchor, child->storage.initialSelection.materializedOrdinals.data(),
                child->selectionPlayCount) != SelectionMemoryStatusV1::Ok ||
            batch.CanInstallReplacement() != SelectionMemoryStatusV1::Ok ||
            batch.InstallReplacement() != SelectionMemoryStatusV1::Ok) return refuse();
    }
    child->prepared = true;
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
    if (detail::RefusePendingVariablePrepareForTest(*this, *child,
            detail::PendingVariablePrepareStageForTest::ReplacementPrepared, 0)) return refuse();
#endif
    return true;
}

bool Engine::MatchesPendingVariableReplacementControl(const EngineActionPlayScratch& child,
    const OriginalPendingVariableGroupHolder& group, std::uint32_t index) noexcept {
    if (index >= child.pendingVariableReplacementControlCount ||
        child.pendingVariableReplacementControlCount > child.pendingVariableReplacementControls.size() ||
        child.pendingVariableReplacementService.token != group.reference.token ||
        child.pendingVariableReplacementCut != group.cut) return false;
    const auto& control = child.pendingVariableReplacementControls[index];
    const auto* service = ResolvePlayableService(control.service);
    const auto* root = ResolvePlayableService(child.pendingVariableReplacementService);
    if (service == nullptr || root == nullptr ||
        (control.side != VariableControlSide::Discrete && control.side != VariableControlSide::Continuous) ||
        control.instance.slot != service->variableControlInstance.slot ||
        control.instance.generation != service->variableControlInstance.generation ||
        !control.decision.Valid() || !control.bank.Valid()) return false;
    const auto bank = control.side == VariableControlSide::Discrete
        ? service->variableControlDiscreteBank : service->variableControlContinuousBank;
    if (control.bank.slot != bank.slot || control.bank.generation != bank.generation) return false;
    if (index < 2u) {
        if (service != root || control.preparationIndex != UINT32_MAX ||
            control.side != (index == 0 ? VariableControlSide::Discrete : VariableControlSide::Continuous)) return false;
        const auto* scope = activePendingVariableGroupReplacement_;
        if (scope != nullptr) {
            return pendingVariableGroupReplacementActive && scope->group_ == &group &&
                scope->cut_ == group.cut && scope->sides_[index] && (*scope->held_)[index].Valid() &&
                (*scope->proofs_)[index].Valid() && (*scope->proofs_)[index].Sequence() == root->ticket &&
                SameCanonicalDecision(scope->next_[index], control.decision) &&
                SameCanonicalDecision((*scope->proofs_)[index].Token(), control.decision) &&
                scope->producer_ != nullptr && scope->attempt_ != nullptr &&
                MatchesPendingVariableReplacementProducer(child, *scope->producer_, *scope->attempt_);
        }
        return SameCanonicalDecision(control.decision, control.side == VariableControlSide::Discrete
                ? service->variableControlDiscreteDecision : service->variableControlContinuousDecision) &&
            variableControlInstances.MatchesOriginalInitialSideReceipt(group.initialSides[index],
                control.instance, control.side, control.decision, control.bank);
    }
    const auto nested = control.preparationIndex;
    if (nested >= child.variableControlNestedVariableControlCount ||
        ResolvePlayableService(child.variableControlNestedServices[nested]) != service ||
        !SameCanonicalDecision(control.decision, control.side == VariableControlSide::Discrete
            ? service->variableControlDiscreteDecision : service->variableControlContinuousDecision) ||
        !IsPlayableServiceDescendant(*this, *service, *root) ||
        &service->Invocation() != &root->Invocation()) return false;
    const auto* baseline = ResolveOriginalSingleDecisionBaseline(this, decisions, control.decision);
    return baseline != nullptr && decisions.MatchesOriginalDecisionFactory(*baseline, control.input) &&
        variableControlInstances.MatchesOriginalInitialSideReceipt(control.original,
            control.instance, control.side, control.decision, control.bank);
}

bool Engine::CapturePendingVariableReplacementControlOwner(const EngineActionPlayScratch& child,
    std::uint32_t index, FrontierOwnerIdentity* out) noexcept {
    if (out == nullptr || index >= child.pendingVariableReplacementControlCount ||
        child.pendingVariableReplacementControlCount > child.pendingVariableReplacementControls.size()) return false;
    const auto* service = ResolvePlayableService(child.pendingVariableReplacementControls[index].service);
    const auto* root = ResolvePlayableService(child.pendingVariableReplacementService);
    if (service == nullptr || root == nullptr) return false;
    const auto invocation = playableInstances.Classify(root->rootInstance);
    if (!invocation.live) return false;
    PlayableInstanceHandle parent = 0;
    std::uint64_t parentEpoch = 0;
    if (index < 2u) {
        const auto owner = playableInstances.Classify(service->ownerInstance);
        if (service != root || !owner.live || owner.scheduleEpoch != service->ownerEpoch) return false;
        parent = owner.parent;
        const auto view = playableInstances.Classify(parent);
        if (parent != 0 && !view.live) return false;
        parentEpoch = parent == 0 ? 0 : view.scheduleEpoch;
    } else {
        const auto& topology = child.pendingVariableReplacementTopology;
        if (!topology.sealed || topology.nodeCount > topology.nodes.size()) return false;
        const auto end = topology.nodes.begin() + topology.nodeCount;
        const auto owner = std::find_if(topology.nodes.begin(), end,
            [&](const auto& node) { return node.handle == service->ownerInstance; });
        if (owner == end || owner->epoch != service->ownerEpoch || owner->kind != PlayableKind::Container ||
            !playableInstances.IsOriginalLifetimeCurrent(owner->original)) return false;
        parent = owner->parent;
        if (parent == root->ownerInstance) parentEpoch = root->ownerEpoch;
        else {
            const auto ancestor = std::find_if(topology.nodes.begin(), end,
                [parent](const auto& node) { return node.handle == parent; });
            if (ancestor == end || !playableInstances.IsOriginalLifetimeCurrent(ancestor->original)) return false;
            parentEpoch = ancestor->epoch;
        }
    }
    const FrontierOwnerIdentity identity{service->ownerInstance, service->ownerEpoch, parent, parentEpoch,
        root->rootInstance, invocation.scheduleEpoch, service->identity.slot, service->identity.generation};
    if (!identity.Valid()) return false;
    *out = identity;
    return true;
}

bool Engine::MatchesPendingVariableReplacementBoundSide(const EngineActionPlayScratch& child,
    const OriginalPendingVariableGroupHolder& group, std::uint32_t index,
    const FrontierGroupBinding& binding) noexcept {
    if (!MatchesPendingVariableReplacementControl(child, group, index)) return false;
    const auto& control = child.pendingVariableReplacementControls[index];
    FrontierOwnerIdentity owner{};
    VariableControlActivationProof proof{};
    SchedulePageGroupView native{};
    if (!CapturePendingVariableReplacementControlOwner(child, index, &owner) ||
        !binding.Valid() || binding.role != FrontierGroupRole::EntryMember ||
        binding.operation.kind != FrontierOperationKind::Entry || binding.operation.owner != owner ||
        binding.entry != child.frontierDescriptor.entry || binding.primary != child.frontierDescriptor.primary ||
        binding.operation.group != child.pendingVariableReplacementGroups[index + 1u] ||
        binding.operation.world != child.frontierDescriptor.worldGeneration ||
        binding.operation.transport != timelinePool.Epoch() ||
        binding.transition.Valid() || binding.queueInitial.Valid() || binding.queueConditional.Valid() ||
        !binding.queueDescendant.Empty() || binding.prerequisite.Valid() || binding.prerequisiteMember.Valid() ||
        binding.initialVariables.Valid() ||
        !timelinePool.ResolveScheduleGroupSliceProducer(binding.operation.group, &native) || native.frontier != &binding ||
        native.lease == nullptr || native.lease->Capture().state != AudioSliceState::Ready ||
        !timelinePool.PrivateImmediateLaneFrontierRollbackReady(binding.operation.group) ||
        !variableControlInstances.ProveActivation(control.instance, control.decision, &proof)) return false;
    const FrontierVariableSideIdentity expected{proof.instance.slot, proof.instance.generation,
        static_cast<std::uint8_t>(proof.side), proof.sideGeneration, proof.bank.slot, proof.bank.generation};
    if (binding.variableSide != expected) return false;
    if (index < 2u) return variableControlInstances.MatchesPrivateInitialFrontierSide(
        group.initialSides[index], binding, timelinePool, decisions);
    const auto* service = ResolvePlayableService(control.service);
    VariableControlInstanceSnapshot snapshot{};
    return service != nullptr && variableControlInstances.Capture(control.instance, &snapshot) &&
        snapshot.world == binding.operation.world && snapshot.rootInstance == owner.child &&
        snapshot.containerStableId == service->root.stableId &&
        snapshot.programSemanticFingerprint == service->root.expectedProgramSemanticFingerprint;
}

bool Engine::MatchesPendingVariableReplacementMemberStorage(const EngineActionPlayScratch& child,
    std::uint32_t index) noexcept {
    if (index >= child.voiceStartCount ||
        index >= child.pendingVariableReplacementLeaves.size()) return false;
    const auto& leaf = child.pendingVariableReplacementLeaves[index];
    const auto& start = child.voiceStarts[index];
    EnginePlayableServiceRow* owner = nullptr;
    std::size_t slot = 0;
    auto* controller = ResolvePlayableService(child.pendingVariableReplacementService);
    if (!ResolvePlayableMember(leaf.storageReference, &owner, &slot) ||
        controller == nullptr || !IsPlayableServiceDescendant(*this, *owner, *controller) ||
        ResolvePreparedResourceService(*this, *controller, leaf.storageReference.leaf,
            child.variableControlChildren, child.variableControlLeafChildren) != owner ||
        leaf.storageReference.memberOffset >= playableStorage.currentEventStride ||
        leaf.storageReference.memberOffset >= playableStorage.initialProgramStride) return false;
    const auto* record = ResolveMemberProgram(leaf.storageReference);
    if (record == nullptr) return false;
    const auto& payload = record->payloads[0];
    const auto& event = record->events[0];
    const auto& runtime = record->runtime;
    const auto& schedule = record->schedule;
    const auto& completion = ReadPlayableMember(slot).completion;
    return leaf.program.program == &runtime && leaf.program.programGeneration == leaf.storageReference.leaf &&
        runtime.payloads == &payload && runtime.payloadCount == 1 &&
        runtime.generation == leaf.storageReference.leaf &&
        schedule.events == &event && schedule.eventCount == 1 &&
        schedule.runtimeProgram.program == &runtime &&
        schedule.runtimeProgram.programGeneration == runtime.generation &&
        schedule.ownerInstance == leaf.storageReference.leaf &&
        schedule.ownerInstanceScheduleEpoch == leaf.storageReference.leafEpoch &&
        schedule.entryAnchorFrame == child.pendingVariableReplacementAnchorFrame &&
        schedule.transactionId == leaf.sequence &&
        SameOriginalSingleArm(schedule.armToken, start.arm) &&
        SameOriginalSingleArm(event.armToken, start.arm) &&
        SameOriginalSingleArm(ReadPlayableMember(slot).arm, start.arm) &&
        event.logicCommitSequence == leaf.sequence &&
        event.executionOrdinal == controller->Invocation().actionExecutionOrdinal && event.eventIndex == index &&
        event.transactionOrdinal == index && event.subeventPhase == 20 &&
        event.frameOffsetFromEntry == static_cast<std::int64_t>(leaf.authoredOffset) && event.payload == 0 &&
        payload.kind == TimelineEventKind::Start && payload.reserved == kTimelineEventTransientStartArm &&
        payload.target == leaf.target &&
        ReadPlayableMember(slot).voice.Facts().target == leaf.target &&
        ReadPlayableMember(slot).voice.Facts().soundId == leaf.leaf.stableId &&
        ReadPlayableMember(slot).render == start.renderHandle &&
        ReadPlayableMember(slot).release.slot == start.releaseObserver.slot &&
        ReadPlayableMember(slot).release.targetSequence == start.releaseObserver.targetSequence &&
        completion.source.slot == start.sourceTerminal.slot &&
        completion.source.generation == start.sourceTerminal.generation && !completion.resourcesRetired;
}

bool Engine::MatchesPendingVariableReplacementProducer(const EngineActionPlayScratch& child,
    const EngineActionPlayScratch& producer, const EngineImmediateEntryAttempt& attempt) noexcept {
    const auto token = child.pendingVariableReplacementProducer;
    return actionPlayScratch.IsConstructed(token.slot) && &actionPlayScratch[token.slot] == &producer &&
        token.generation == producer.storage.generation &&
        child.pendingVariableReplacementEntryGeneration == attempt.generation;
}

bool Engine::MatchesPendingVariableReplacementQueueIssuer(EngineActionPlayScratch& child,
    const EngineFrontierQueueOwnerContext& queue, ActionFiringHandle root,
    std::uint64_t attemptGeneration) noexcept {
    auto* producer = FindFrontierAttempt(*this, child.pendingVariableReplacementProducer);
    const auto* attempt = FindImmediateEntryAttempt(*this, root);
    if (producer == nullptr || attempt == nullptr || !attempt->active || attempt->generation != attemptGeneration ||
        child.pendingVariableReplacementEntryGeneration != attemptGeneration ||
        !MatchesPendingVariableReplacementProducer(child, *producer, *attempt)) return false;
    const auto reference = child.pendingVariableReplacementService;
    if (!reference.Valid() || (reference.token.slot >= acceptedPendingVariableGroups.size())) return false;
    auto* group = &acceptedPendingVariableGroups[reference.token.slot];
    const auto& issued = group->reprepare_;
    const auto& retention = producer->storage.originalPendingVariableProducer;
    if (group->engine != this || !group->accepted || !group->producer.Valid() ||
        group->producer.original_ != &retention || group->producer.marker_ != retention.marker_ ||
        retention.engine_ != this || retention.storage_ != &producer->storage ||
        retention.storageGeneration_ != producer->storage.generation ||
        issued.engine != this || issued.storage != &producer->storage || issued.attempt != attempt ||
        issued.storageGeneration != producer->storage.generation || issued.attemptGeneration != attemptGeneration ||
        issued.producerMarker != retention.marker_ || issued.cut != group->cut ||
        issued.phase == OriginalPendingVariableGroupHolder::InitialReprepare::Phase::None ||
        !MatchesOriginalPlayableServiceLifetime(group->service) ||
        FindFrontierAttempt(*this, issued.replacementChildren) != &child ||
        child.pendingVariableReplacementCut != group->cut ||
        !SameVariableControlRollbackService(child.pendingVariableReplacementService, group->reference) ||
        child.pendingVariableReplacementAnchorFrame == UINT64_MAX ||
        (child.storage.phase != EngineFrontierAttemptPhase::PendingVariableChildren &&
         child.storage.phase != EngineFrontierAttemptPhase::PendingVariableChildrenSourcesCommitting &&
         child.storage.phase != EngineFrontierAttemptPhase::PendingVariableChildrenSourcesPrivateCommitted &&
         child.storage.phase != EngineFrontierAttemptPhase::PendingVariableChildrenCancelPending) ||
        child.frontierQueueCount > child.storage.frontierQueues.size()) return false;
    std::uint32_t matches = 0;
    for (std::uint32_t index = 0; index < child.frontierQueueCount; ++index)
        matches += &child.storage.frontierQueues[index] == &queue;
    const auto* service = ResolvePlayableService(queue.service);
    const auto* original = ResolvePlayableService(group->reference);
    const auto queueToken = queue.prepared.Valid() ? queue.prepared.Token()
        : queue.committed && service != nullptr ? service->queueInstance : QueueInstanceToken{};
    return matches == 1 && queue.engine == this && queue.program != nullptr && service != nullptr &&
        original != nullptr && service->InvocationValid() && original->InvocationValid() &&
        service->invocation == original->invocation &&
        service->invocationGeneration == original->invocationGeneration &&
        service->Invocation().actionFiring == root && service->PendingImmediateCohortRoot() == root &&
        service->queueInitialCohortEntryFrame == child.pendingVariableReplacementAnchorFrame &&
        playablePartitions.Owns(service->partition, service->identity) && queueToken.Valid() &&
        queueToken.slot == service->queueInstance.slot && queueToken.generation == service->queueInstance.generation;
}

bool Engine::MatchesFinishedPendingVariableCohortSides(const EngineActionPlayScratch& child,
    EngineActionPlayScratch& producer, const EngineImmediateEntryAttempt& attempt, bool requireOpen) noexcept {
    auto* group = OriginalPendingVariableGroupForReprepare(producer, attempt);
    if (pendingVariableGroupReplacementActive || group == nullptr || !group->ReprepareReady() ||
        !MatchesRegisteredPendingVariableCohortReprepare(producer, attempt) ||
        FindFrontierAttempt(*this, group->reprepare_.replacementChildren) != &child ||
        !child.prepared || child.row != producer.row ||
        !MatchesPendingVariableReplacementProducer(child, producer, attempt) ||
        child.pendingVariableReplacementCut != group->cut ||
        child.pendingVariableReplacementService.token != group->reference.token ||
        child.pendingVariableReplacementService.owner != group->reference.owner ||
        child.pendingVariableReplacementService.epoch != group->reference.epoch ||
        child.pendingVariableReplacementService.invocationGeneration != group->reference.invocationGeneration)
        return false;
    const auto& row = *producer.row;
    const std::array<DecisionToken, 2> sides{row.variableControlDiscreteDecision, row.variableControlContinuousDecision};
    const std::array<BankVersionToken, 2> banks{row.variableControlDiscreteBank, row.variableControlContinuousBank};
    for (std::uint32_t side = 0; side < sides.size(); ++side) {
        const auto& lifetime = child.pendingVariableReplacementSideLifetimes[side];
        if (!sides[side].Valid()) {
            if (banks[side].Valid() || lifetime.Valid()) return false;
            continue;
        }
        auto input = group->initialDecisionInputs[side];
        input.ticket.sequence = row.ticket;
        TimelineTransactionProgramRef control{};
        if (!variableControlInstances.MatchesOriginalInitialSideReceipt(group->initialSides[side],
                row.variableControlInstance, side == 0 ? VariableControlSide::Discrete : VariableControlSide::Continuous,
                sides[side], banks[side]) || !decisions.IsOriginalDecisionLifetimePinFor(lifetime, sides[side]) ||
            !decisions.MatchesOriginalDecisionFactory(lifetime, group->initialDecisionInputs[side]) ||
            (requireOpen && !decisions.MatchesOpenReservation(sides[side], input)) ||
            !decisions.CaptureFrontierControlProgram(sides[side], &control) ||
            control.programGeneration != producer.storage.generation) return false;
    }
    return true;
}

} // namespace harken
