#include "SharedStart.h"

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
#include "../action/ActionAdmissionPlan.h"
#include "../action/ActionPublication.h"
#include "../action/ActionSelection.h"
#include "../action/EntryOwnership.h"
#include "../action/ImmediatePlan.h"
#include "../container/ContainerEntry.h"
#include "../container/ContainerSelection.h"
#include "../container/FrontierPath.h"
#include "../container/MusicPlayback.h"
#include "../container/MusicOperation.h"
#include "../container/MusicPlanService.h"
#include "../container/NestedVariableFrontier.h"
#include "../container/OrdinarySoundTree.h"
#include "../container/OrdinarySuccessor.h"
#include "../container/PendingSelectionProof.h"
#include "../container/PreparationContext.h"
#include "../container/QueueContinuation.h"
#include "../container/QueueResources.h"
#include "../container/QueueResourcesVisit.h"
#include "../container/RandomSequencePlayback.h"
#include "../container/SingleLeafPreparation.h"
#include "../container/TrackPlayback.h"
#include "../container/TraversalPlan.h"
#include "../container/VariableControlInitial.h"
#include "../container/VariableControlPlayback.h"
#include "../control/VoiceControl.h"
#include "../playback/ChildHandoff.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializedSchedule.h"
#include "../schedule/NativeTransition.h"
#include "../schedule/SchedulePublication.h"
#include "FrontierOwnership.h"
#include "InitialAttempts.h"
#include "PlaybackCancellation.h"
#include "PlaybackControl.h"
#include "PlaybackPreparation.h"
#include "PlaybackRetirement.h"
#include "PreparationContracts.h"
#include "ServicePreparation.h"
#include "StartPublication.h"
#include "VoiceInstallPlan.h"
#include "VoicePublication.h"

#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/media/PackLogicImage.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <new>
#include <tuple>
#include <utility>
#include <vector>

namespace harken_api {

PendingScheduleEntryStatus PublishPendingScheduleEntry(harken::Engine& engine,
    harken::EnginePlayableServiceRow& parent, harken::EngineScheduleAggregateChild& pending,
    harken::EngineActionPlayScratch& attempt, std::uint32_t commandCount) noexcept;

bool HasSharedScheduleSourceSettlement(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept {
    if (row.scheduleSourceSyncOwner.Valid()) return true;
    if (!row.pendingDirectStartBinding || row.parentService.Valid()) return false;
    for (std::uint32_t cursor = 0; const auto* child = engine.NextOccupiedPlayableService(&cursor);)
        if (child->scheduleSourceSyncOwner.Valid() && IsPlayableServiceDescendant(engine, *child, row)) return true;
    return false;
}

bool SharedScheduleSourceCompletionPending(const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, std::uint64_t sequence) noexcept {
    return row.scheduleSourceSyncOwner.Valid() &&
        engine.scheduleSourceServicePhase == harken::EngineScheduleSourceServicePhase::Settling &&
        row.phase != harken::EnginePlayableStartPhase::Cancelling &&
        (row.controlReason == harken::PlayableControlReason::None ||
         row.controlReason == harken::PlayableControlReason::Natural) &&
        sequence > engine.scheduleSourceObservedAudioSequence;
}

void PublishSharedScheduleSources(harken::Engine& engine, std::uint64_t* blockingFrame) noexcept {
    const auto ownerCancelling = [&](const auto& row) noexcept {
        const auto* owner = engine.ResolvePlayableService(row.scheduleSourceSyncOwner);
        return owner != nullptr && (owner->phase == harken::EnginePlayableStartPhase::Cancelling ||
            owner->pendingCancellationIntent != 0 ||
            owner->controlLifecycle == harken::PlayableControlLifecycle::FailingSourceActive ||
            owner->controlLifecycle == harken::PlayableControlLifecycle::FailingAudibleRetiring);
    };
    // Census every existing aggregate before any member can seal its onset.
    for (std::size_t index = 0; index < engine.scheduleSourcePublicationWork.size(); ++index) {
        const auto reference = engine.scheduleSourcePublicationWork[index];
        auto* row = engine.ResolvePlayableService(reference);
        if (row != nullptr && row->phase != harken::EnginePlayableStartPhase::Cancelling &&
            row->pendingCancellationIntent == 0 &&
            !ownerCancelling(*row) &&
            !RegisterSharedScheduleSourceCensus(engine, *row)) {
            row->controlReason = engine.variables.CurrentPlayableWorld().generation != row->Invocation().worldGeneration
                ? harken::PlayableControlReason::ContentRevision : harken::PlayableControlReason::StartRefused;
            row->controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
            row->sourceCohortFailureOwner = {};
            (void)harken::StopPlayable(engine, row->rootInstance, 0);
        }
    }
    for (std::size_t index = 0; index < engine.scheduleSourcePublicationWork.size(); ++index) {
        const auto reference = engine.scheduleSourcePublicationWork[index];
        auto* row = engine.ResolvePlayableService(reference);
        if (row == nullptr || row->phase == harken::EnginePlayableStartPhase::Cancelling ||
            row->pendingCancellationIntent != 0 || ownerCancelling(*row)) continue;
        if (auto* native = FindPendingPrivateInitialNativeRoot(engine, *row); native != nullptr) {
            if (native->row != row) continue;
            const auto placement = PreparePrivateInitialNativePlacement(engine, *native);
            if (placement == DirectPendingStartResult::Waiting) continue;
            if (placement == DirectPendingStartResult::Refused ||
                !PublishPrivateInitialNativePlacement(engine, *native)) {
                row = engine.ResolvePlayableService(reference);
                if (row != nullptr) {
                    row->controlReason = harken::PlayableControlReason::StartRefused;
                    row->phase = harken::EnginePlayableStartPhase::Cancelling;
                }
                (void)ReleaseImmediateActionPlay(engine, native, nullptr);
            }
            continue;
        }
        if (row->pendingDirectStartBinding) {
            if (!engine.playablePartitions.Published(row->partition, row->identity) &&
                HasPendingScheduleAnchorAncestor(engine, *row)) continue;
            auto* anchor = FindPendingScheduleAnchorAttempt(engine, *row);
            const auto binding = BindAcknowledgedDirectStart(engine, *row);
            row = engine.ResolvePlayableService(reference);
            if (row == nullptr) continue;
            if (binding == DirectPendingStartResult::Refused && !engine.runtimeRecreateRequired) {
                row->controlReason = harken::PlayableControlReason::StartRefused;
                row->phase = harken::EnginePlayableStartPhase::Cancelling;
                if (anchor != nullptr && RetirePendingScheduleAnchorSources(engine, *anchor))
                    (void)ReleaseImmediateActionPlay(engine, anchor, nullptr);
            }
            if (binding != DirectPendingStartResult::Filed) continue;
        }
        row = engine.ResolvePlayableService(reference);
        if (row == nullptr) continue;
        if (row->scheduleTerminalChild != nullptr &&
            !ServicePendingScheduleChild(engine, *row, *row->scheduleTerminalChild, blockingFrame))
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        if (row->scheduleAggregate == nullptr || !row->scheduleAggregate->committed) continue;
        if (row->scheduleAggregate->ordinary != nullptr) {
            const auto through = OrdinaryLoopPreparationLimit(engine, *row);
            if (!FillMusicOrdinaryFrontiers(engine, *row, through, blockingFrame, 0))
                row->scheduleAggregate->failureReason = harken::PlayableControlReason::StartRefused;
        }
        if (!RegisterSharedScheduleSourceCensus(engine, *row)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            continue;
        }
        if (!row->scheduleAggregate->VisitChildren([&](auto& child) noexcept {
                return ServicePendingScheduleChild(engine, *row, child, blockingFrame);
            })) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    }
    // Factories above explicitly append new services. Each contributes metadata
    // immediately; only the synchronization owner publishes the complete set.
    for (std::size_t index = 0; index < engine.scheduleSourcePublicationWork.size(); ++index) {
        const auto reference = engine.scheduleSourcePublicationWork[index];
        auto* row = engine.ResolvePlayableService(reference);
        if (row != nullptr && row->scheduleAggregate != nullptr)
            (void)ServiceScheduleSourceCohorts(engine, *row,
                row->phase == harken::EnginePlayableStartPhase::Cancelling, blockingFrame);
    }
}

// Unmodified ordinary root Sounds keep their original source arm until retirement.
// Other control work wakes the same dirty index, independent of arm observation.
void WakeRetiringRootSounds(harken::Engine& engine) noexcept {
    const bool independentRoots = engine.activeImmediateEntryAttemptCount == 0 &&
        engine.playableMemberRecords.size() == 0;
    engine.playableServiceWork.VisitCurrent(harken::RuntimeActivitySet::Retiring, [&](std::uint32_t slot) {
        auto* service = engine.playableServices.TryAt(slot);
        if (service == nullptr || !service->partition.Valid() || service->identity.generation == 0) return;
        auto& row = *service;
        if (independentRoots && !row.pendingCancellationIntent && !row.partitionRetiring && !row.pendingImmediateEntry &&
            !row.pendingDirectStartBinding && row.sourceStartLanes.empty() && !row.HasFeatureArrays() &&
            row.phase == harken::EnginePlayableStartPhase::Started &&
            row.controlLifecycle == harken::PlayableControlLifecycle::Active &&
            row.controlReason == harken::PlayableControlReason::None &&
            engine.timelineArms.StartedWithoutLogicalCompletion(row.arm)) return;
        engine.SetRootArmRetirementWatch(row, false);
        engine.SetPlayableServiceNeedsWork(row, true);
    });
}

bool CaptureScheduleTargetFade(harken::EngineScheduleAggregateChild& record,
    const harken::TimelineEventPayload* fade) noexcept {
    if (fade == nullptr) return true;
    if (record.targetFade != nullptr || fade->kind != harken::TimelineEventKind::Envelope ||
        fade->envelopeDirection != harken::TimelineEnvelopeDirection::FadeIn ||
        fade->envelopeCurve == nullptr || fade->envelopeEndFrame < fade->envelopeStartFrame) return false;
    try { record.targetFade = std::make_unique<harken::EngineScheduleTargetFade>(); }
    catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
    record.targetFade->curve = *fade->envelopeCurve;
    record.targetFade->payload = *fade;
    record.targetFade->payload.envelopeCurve = &record.targetFade->curve;
    return true;
}

bool RegisterSharedScheduleSourceMember(harken::Engine& engine, const harken::PlayableWorldViewV1& world,
    harken::EnginePlayableServiceRow& parent, harken::EngineScheduleAggregateChild& child,
    std::uint64_t nativeEntryFrame) noexcept {
    auto* owner = engine.ResolvePlayableService(parent.scheduleSourceSyncOwner);
    if (owner == nullptr || owner->scheduleAggregate == nullptr ||
        !IsPlayableServiceDescendant(engine, parent, *owner) ||
        parent.invocation != owner->invocation || parent.invocationGeneration != owner->invocationGeneration)
        return false;
    std::uint64_t onset = 0, end = UINT64_MAX;
    if (!ResolveScheduleAggregateChildFrames(child, parent.startFrame, &onset, &end)) return false;
    if (onset <= owner->startFrame || child.logicalComplete || child.resourcesReleased) return true;
    if (nativeEntryFrame != 0) {
        if (onset < nativeEntryFrame) return false;
        if (onset == nativeEntryFrame) return true;
    }
    if (child.sourceCohort != nullptr)
        return engine.ResolvePlayableService(child.sourceCohort->owner) == owner &&
            std::count_if(child.sourceCohort->children.begin(), child.sourceCohort->children.end(),
                [&](const auto& member) { return member.child == &child &&
                    engine.ResolvePlayableService(member.parent) == &parent; }) == 1;
    if (child.service.Valid()) return true;
    if (child.content.kind == harken::PlayableKindV1::Sound) {
        const auto& path = child.properties;
        if (engine.playablePropertyCutScratch.Resolve(world, path.propertyRoot,
                path.ordinals.data(), static_cast<std::uint32_t>(path.ordinals.size()), path.trackIds.data()) !=
                harken::ResolvedPlayablePropertyCutStatusV1::Ok ||
            !SamePlayableRef(engine.playablePropertyCutScratch.View().leaf, child.content)) return false;
    }
    const auto capacity = std::min<std::uint32_t>(engine.config.maxArmsPerGroup,
        engine.decisions.MaxParticipantsPerDecision());
    if (capacity == 0) return false;
    try {
        auto& cohorts = owner->scheduleAggregate->sourceCohorts;
        const auto offset = onset - owner->startFrame;
        auto found = std::find_if(cohorts.begin(), cohorts.end(),
            [&](const auto& existing) { return existing->onsetOffset == offset; });
        bool needed = found != cohorts.end() || owner->scheduleAggregate->sourceScopeMayAppend;
        if (!needed && parent.scheduleAggregate != nullptr) {
            std::size_t peers = 0;
            bool native = false;
            if (!parent.scheduleAggregate->VisitChildren([&](const auto& peer) {
                    std::uint64_t peerOnset = 0, peerEnd = UINT64_MAX;
                    if (!ResolveScheduleAggregateChildFrames(peer, parent.startFrame, &peerOnset, &peerEnd)) return false;
                    if (peerOnset == onset) {
                        ++peers;
                        native |= peer.content.kind != harken::PlayableKindV1::Sound;
                    }
                    return true;
                })) return false;
            needed = native && peers > 1u;
        }
        if (!needed) return true;
        harken::DecisionReserveRequest request{};
        request.world = owner->Invocation().worldGeneration;
        request.transport = engine.timelinePool.Epoch();
        request.expectedContinuationGeneration = owner->invocationGeneration;
        request.sliceCount = 1;
        if (found == cohorts.end()) {
            auto cohort = std::make_unique<harken::EngineScheduleSourceCohort>();
            cohort->owner = PlayableServiceReference(*owner);
            cohort->partition = owner->partition;
            cohort->transport = request.transport;
            cohort->sequence = owner->ticket;
            cohort->onsetOffset = offset;
            cohort->onset = onset;
            cohort->retention = std::make_unique<harken::EngineScheduleSourceRetention>();
            if (!engine.originalPlayableServiceLifetimeHolders[owner->identity.slot].Borrow(&cohort->retention->service))
                return false;
            cohorts.reserve(cohorts.size() + 1u);
            if (!engine.decisions.PrepareReservation(request, &cohort->prepared, &cohort->original)) return false;
            cohort->decision = cohort->prepared.Token();
            cohorts.push_back(std::move(cohort));
            found = cohorts.end() - 1;
        }
        auto& cohort = **found;
        if (cohort.sealed || cohort.published || cohort.cancelling || cohort.retired) return false;
        harken::EngineScheduleSourceMember member{&child, PlayableServiceReference(parent), {}};
        if (owner != &parent) {
            member.retention = std::make_unique<harken::EngineScheduleSourceRetention>();
            if (!engine.originalPlayableServiceLifetimeHolders[parent.identity.slot].Borrow(&member.retention->service))
                return false;
        }
        cohort.children.reserve(cohort.children.size() + 1u);
        if (child.content.kind == harken::PlayableKindV1::Sound) {
            const bool canGrow = !cohort.sides.empty() && cohort.sides.back()->children.size() < capacity &&
                cohort.sides.back()->memberCount == 0 &&
                std::all_of(cohort.sides.back()->sources.begin(), cohort.sides.back()->sources.end(),
                    [](const auto& source) { return !source.arm.Valid() && source.retention == nullptr; });
            if (!canGrow) {
                auto side = std::make_unique<harken::EngineScheduleSourceSide>();
                cohort.sides.reserve(cohort.sides.size() + 1u);
                if (!engine.decisions.PrepareReservation(request, &side->prepared, &side->original)) return false;
                side->decision = side->prepared.Token();
                cohort.sides.push_back(std::move(side));
            }
            auto& side = *cohort.sides.back();
            const auto count = side.children.size();
            side.children.reserve(count + 1u);
            side.sources.resize(count + 1u);
            side.members.reserve(count + 1u);
            side.participants.reserve(count + 1u);
            side.children.push_back(&child);
            child.sourceCohortSide = static_cast<std::uint32_t>(cohort.sides.size() - 1u);
            child.sourceCohortMember = static_cast<std::uint16_t>(count);
        }
        cohort.children.push_back(std::move(member));
        child.sourceCohort = &cohort;
        return true;
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
}

bool RegisterSharedScheduleSourceCensus(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, std::uint64_t nativeEntryFrame) noexcept {
    if (!row.scheduleSourceSyncOwner.Valid() || row.scheduleAggregate == nullptr) return true;
    const auto world = engine.variables.CurrentPlayableWorld();
    if (world.generation != row.Invocation().worldGeneration) return false;
    if (!row.scheduleAggregate->VisitChildren([&](auto& child) {
            if (child.content.kind != harken::PlayableKindV1::Sound) return true;
            const auto& path = child.properties;
            if (engine.playablePropertyCutScratch.Resolve(world, path.propertyRoot, path.ordinals.data(),
                    static_cast<std::uint32_t>(path.ordinals.size()), path.trackIds.data()) !=
                    harken::ResolvedPlayablePropertyCutStatusV1::Ok ||
                !SamePlayableRef(engine.playablePropertyCutScratch.View().leaf, child.content)) return false;
            return true;
        })) return false;
    return row.scheduleAggregate->VisitChildren([&](auto& child) noexcept {
        return RegisterSharedScheduleSourceMember(engine, world, row, child, nativeEntryFrame);
    });
}

bool ResolveSharedScheduleInitialBoundary(harken::Engine& engine,
    harken::EngineFrontierAttemptToken forest, const harken::EnginePlayableServiceRow& row,
    std::uint64_t* initialFrame) noexcept {
    const auto* owner = engine.ResolvePlayableService(row.scheduleSourceSyncOwner);
    if (owner == nullptr || initialFrame == nullptr) return false;
    *initialFrame = owner->startFrame;
    const auto* native = FindFrontierAttempt(engine, forest);
    if (native == nullptr || !IsScheduleSourceNativeForest(engine, *native)) return true;
    const auto* cohort = native->pendingScheduleChild->sourceCohort;
    if (cohort == nullptr || engine.ResolvePlayableService(cohort->owner) != owner ||
        native->row == nullptr || !IsPlayableServiceDescendant(engine, row, *native->row) ||
        native->continuationOrder.executeFrame != cohort->onset) return false;
    // The original native entry still owns its simultaneous Sources. Only its
    // later records participate in the surrounding future-source census.
    *initialFrame = native->continuationOrder.executeFrame;
    return true;
}

bool ReplaceScheduleSourceMember(ContainerPreparationContext& context,
    const harken::EngineActionPlayScratch& scratch, harken::EnginePlayableServiceRow& parent,
    harken::EngineScheduleAggregateChild& replacement) noexcept {
    auto* cohort = context.scheduleSourceCohort;
    auto* original = context.scheduleChild;
    if (cohort == nullptr || original == nullptr || original->sourceCohort != cohort ||
        original->content.kind == harken::PlayableKindV1::Sound || context.engine == nullptr ||
        cohort->sealed || cohort->published || cohort->cancelling || replacement.sourceCohort != nullptr)
        return false;
    auto& engine = *context.engine;
    auto* owner = engine.ResolvePlayableService(cohort->owner);
    auto member = std::find_if(cohort->children.begin(), cohort->children.end(),
        [&](const auto& candidate) { return candidate.child == original; });
    if (owner == nullptr || member == cohort->children.end() ||
        engine.ResolvePlayableService(member->parent) != engine.ResolvePlayableService(context.parentService) ||
        !IsPlayableServiceDescendant(engine, parent, *owner) ||
        parent.invocation != owner->invocation || parent.invocationGeneration != owner->invocationGeneration)
        return false;
    try {
        auto retention = std::make_unique<harken::EngineScheduleSourceRetention>();
        if (!engine.originalPlayableServiceLifetimeHolders[parent.identity.slot].Borrow(&retention->service)) return false;
        if (replacement.content.kind == harken::PlayableKindV1::Sound) {
            const auto& property = replacement.properties;
            if (((scratch.packLeaseOwned || scratch.packLeaseBorrowed)
                ? engine.playablePropertyCutScratch.Resolve(scratch.packPlaybackView, property.propertyRoot,
                    property.ordinals.data(), static_cast<std::uint32_t>(property.ordinals.size()), property.trackIds.data())
                : engine.playablePropertyCutScratch.Resolve(context.world, property.propertyRoot,
                    property.ordinals.data(), static_cast<std::uint32_t>(property.ordinals.size()), property.trackIds.data())) != harken::ResolvedPlayablePropertyCutStatusV1::Ok ||
                !SamePlayableRef(engine.playablePropertyCutScratch.View().leaf, replacement.content)) return false;
            auto side = std::make_unique<harken::EngineScheduleSourceSide>();
            side->children.push_back(&replacement);
            side->sources.resize(1);
            side->members.reserve(1);
            side->participants.reserve(1);
            harken::DecisionReserveRequest request{};
            request.world = owner->Invocation().worldGeneration;
            request.transport = cohort->transport;
            request.expectedContinuationGeneration = owner->invocationGeneration;
            request.sliceCount = 1;
            cohort->sides.reserve(cohort->sides.size() + 1u);
            if (!engine.decisions.PrepareReservation(request, &side->prepared, &side->original)) return false;
            side->decision = side->prepared.Token();
            replacement.sourceCohortSide = static_cast<std::uint32_t>(cohort->sides.size());
            replacement.sourceCohortMember = 0;
            cohort->sides.push_back(std::move(side));
        }
        replacement.sourceCohort = cohort;
        member->child = &replacement;
        member->parent = PlayableServiceReference(parent);
        member->retention = std::move(retention);
        original->sourceCohort = nullptr;
        original->sourceCohortSide = UINT32_MAX;
        original->sourceCohortMember = UINT16_MAX;
        return true;
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); context.result = VN_BACKPRESSURE; return false; }
}

void BindScheduleChildPreparation(ContainerPreparationContext& context,
    const harken::EnginePlayableServiceRow& parent,
    harken::EngineScheduleAggregateChild& record) noexcept {
    context.root = record.content;
    context.parentInstance = parent.ownerInstance;
    context.parentEpoch = parent.ownerEpoch;
    context.parentService = PlayableServiceReference(parent);
    context.parentChildOrdinal = record.stableLeafOrdinal;
    context.propertyRoot = record.properties.propertyRoot;
    context.prefixOrdinals = record.properties.ordinals;
    context.prefixTrackIds = record.properties.trackIds;
    context.typedPrefix = record.properties.typedPrefix;
    context.scheduleChild = &record;
    context.initialMediaWaitAllowed = context.initialMediaWaitAllowed && record.startOffsetFrames == 0;
    context.scheduleSourceCohort = record.sourceCohort;
    context.fixedGroupSource = nullptr;
    if (record.sourceCohort != nullptr) {
        context.initialMediaWaitAllowed = false;
        if (record.sourceCohortSide < record.sourceCohort->sides.size()) {
            auto& side = *record.sourceCohort->sides[record.sourceCohortSide];
            if (record.sourceCohortMember < side.sources.size()) {
                context.fixedGroupSource = &side.sources[record.sourceCohortMember];
                context.initialAdmissionGroup = {side.decision};
                context.initialAdmissionMemberCursor = &side.memberCount;
            }
        }
    }
    // Validated transition endpoint trees contain no nested transition controller.
    // Later selections and music passes keep this arriving subtree's absolute interval.
    if (record.targetFade != nullptr) context.scheduleTargetFade = &record.targetFade->payload;
    if (context.scheduleTargetFade == nullptr && context.engine != nullptr) {
        context.scheduleTargetFade = FindInheritedScheduleTargetFade(
            *context.engine, parent, context.privateScheduleOwner);
    }
    context.sourceOffsetFrames = record.sourceOffsetFrames;
    context.musicFromEntry = record.musicFromEntry;
    context.directRoot = false;
}

ContainerPreparationContext MakeScheduleContinuationPreparationContext(
    harken::Engine& engine, const harken::PlayableWorldViewV1& world,
    const harken::LogicCommitCoordinator::PreparedIssue& issue,
    const harken::ActionFiringTable::PreparedChildIdentity& childIdentity,
    VnResult& result, bool& queueCapacity,
    const harken::EnginePlayableServiceRow& parent,
    harken::EngineScheduleAggregateChild& record, std::uint64_t startFrame) noexcept {
    ContainerPreparationContext context{issue, childIdentity, result, queueCapacity};
    context.engine = &engine;
    context.world = world;
    BindScheduleChildPreparation(context, parent, record);
    context.startFrame = startFrame;
    context.originalReadFrame = startFrame;
    context.materializationSequence = issue.Sequence();
    context.playCount = 1;
    context.allowImmediateLane = false;
    const auto& invocation = parent.Invocation();
    context.playbackRequest = invocation.playbackRequest;
    context.emitterOrigin = invocation.emitterOrigin;
    context.emitter = invocation.invocationEmitter;
    context.actionFiring = invocation.actionFiring;
    context.rootHandle = context.actionFiring;
    context.entry.executionOrdinal = context.actionFiring != 0 ? invocation.actionExecutionOrdinal : 0u;
    context.callerSeed = invocation.scheduleCallerSeed;
    context.prepareMixedTerminal = PrepareContainerMixedScheduleTerminal;
    return context;
}

bool CanCommitQueueScheduleReadUses(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept {
    const auto forest = root.initialNativeForestOwner;
    if (forest.Valid() && (FindFrontierAttempt(engine, forest) != &root ||
        root.initialForestCancellationSealed)) return false;
    return VisitInitialScheduleAttempts(engine, root, [&](auto& scratch) noexcept {
        if (forest.Valid()) {
            const auto& storage = scratch.storage;
            if (scratch.initialNativeForestOwner.slot != forest.slot ||
                scratch.initialNativeForestOwner.generation != forest.generation ||
                scratch.initialForestCancellationSealed ||
                (storage.initialVariableService != nullptr) != storage.initialVariableCut.Valid() ||
                (storage.initialVariableCut.Valid() &&
                 (storage.initialVariableService != &engine.variables ||
                  !engine.variables.CanTransferReadCutToTimelineUses(storage.initialVariableCut)))) return false;
        }
        auto* domain = scratch.initialReadCutOwner.Valid()
            ? FindFrontierAttempt(engine, scratch.initialReadCutOwner) : &scratch;
        if (domain == nullptr) return false;
        const auto cut = domain->storage.initialVariableCut.Valid() ? domain->storage.initialVariableCut
            : domain->frontierDescriptor.initialVariables;
        if (domain->storage.initialVariableService != nullptr &&
            domain->storage.initialVariableService != &engine.variables) return false;
        for (std::uint32_t index = 0; index < scratch.voiceStartCount; ++index) {
            const auto& voice = scratch.voiceStarts[index];
            const auto use = voice.initialVariableReadUse;
            const auto native = engine.voices.TimelineVariableSourceRead(
                voice.arm.renderSlot, voice.arm.renderGeneration);
            if (use.slot != native.slot || use.generation != native.generation ||
                (use.Valid() && !engine.variables.CanCommitTimelineReadUse(
                    use, cut, voice.renderHandle, engine.timelineArms, voice.arm))) return false;
        }
        return true;
    });
}

bool CanCommitInitialScheduleReadUses(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept {
    const bool nativeForest = root.initialNativeForestOwner.Valid();
    if (nativeForest && !CanCommitQueueScheduleReadUses(engine, root)) return false;
    const auto transfersCut = [&](const auto& scratch) noexcept {
        return scratch.initialNativeForestOwner.Valid() ? scratch.storage.initialVariableCut.Valid() : OwnsScheduledSelectionReadCut(scratch);
    };
    if (!VisitInitialScheduleAttempts(engine, root, [&](auto& scratch) noexcept {
        if (&scratch != &root && scratch.initialNativeForestOwner.Valid() &&
            FindFrontierAttempt(engine, scratch.initialNativeForestOwner) == &scratch &&
            !CanCommitQueueScheduleReadUses(engine, scratch)) return false;
        if (transfersCut(scratch) && (scratch.storage.initialVariableService != &engine.variables ||
            (!engine.variables.CanTransferReadCutToTimelineUses(scratch.storage.initialVariableCut) &&
             !engine.variables.CanReleaseReadCut(scratch.storage.initialVariableCut)))) return false;
        auto* owner = scratch.initialReadCutOwner.Valid() ? FindFrontierAttempt(engine, scratch.initialReadCutOwner) : &scratch;
        if (owner == nullptr) return false;
        if (!transfersCut(*owner)) return true;
        for (std::uint32_t index = 0; index < scratch.voiceStartCount; ++index) {
            const auto& voice = scratch.voiceStarts[index];
            const auto use = voice.initialVariableReadUse;
            const auto native = engine.voices.TimelineVariableSourceRead(voice.arm.renderSlot, voice.arm.renderGeneration);
            if (use.slot != native.slot || use.generation != native.generation ||
                (use.Valid() && !engine.variables.CanCommitTimelineReadUse(use, owner->storage.initialVariableCut,
                    voice.renderHandle, engine.timelineArms, voice.arm))) return false;
        }
        return true;
    })) return false;
    return true;
}

bool CommitInitialScheduleReadUses(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept {
    if (!CanCommitInitialScheduleReadUses(engine, root)) return false;
    const auto transfersCut = [&](const auto& scratch) noexcept {
        return scratch.initialNativeForestOwner.Valid() ? scratch.storage.initialVariableCut.Valid() : OwnsScheduledSelectionReadCut(scratch);
    };
    if (!VisitInitialScheduleAttempts(engine, root, [&](auto& scratch) noexcept {
        for (std::uint32_t index = 0; index < scratch.voiceStartCount; ++index) {
            auto& use = scratch.voiceStarts[index].initialVariableReadUse;
            if (!use.Valid()) continue;
            if (!engine.variables.CommitTimelineReadUse(use)) return false;
            use = {};
        }
        return true;
    })) return false;
    return VisitInitialScheduleAttempts(engine, root, [&](auto& scratch) noexcept {
        auto& storage = scratch.storage;
        if (!transfersCut(scratch)) return true;
        if (engine.variables.CanTransferReadCutToTimelineUses(storage.initialVariableCut)) {
            if (!engine.variables.TransferReadCutToTimelineUses(storage.initialVariableCut)) return false;
        } else if (!engine.variables.ReleaseReadCut(storage.initialVariableCut)) return false;
        storage.initialVariableCut = {};
        storage.initialVariableService = nullptr;
        return true;
    });
}

void PublishInitialScheduleMonitorSelections(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept {
    if (!VisitInitialScheduleAttempts(engine, root, [&](auto& scratch) noexcept {
            PublishMonitorInitialSelections(engine, scratch);
            return true;
        })) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
}

bool PrepareScheduleChildGraphProofs(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept {
    return VisitInitialScheduleAttempts(engine, root, [&](auto& scratch) noexcept {
        const bool hasChildren = scratch.storage.scheduleChildren != nullptr && scratch.storage.scheduleChildren->count != 0;
        if (!hasChildren && ScheduleSourceNativeForestOwner(engine, scratch) == nullptr) return true;
        auto& tree = scratch.playableTreeExecutor;
        auto* links = tree.OriginalPreparedParentLinks(engine.playableInstances);
        const bool needsLifetimes = links == nullptr;
        if (links == nullptr) {
            if (scratch.variableControl) {
                // Graph-only controllers keep their native owner-ledger commit.
                // The two-side Source proof belongs to original Current producers.
                if (!ProveInitialVariableControlContainerCommits(engine, scratch)) return false;
                if (!ProveInitialVariableControlPlayableInstanceCommits(engine, scratch)) return false;
            } else {
                if (tree.ContainerReservationCount() != 0) {
                    const auto* first = tree.PreparedContainerToken(0);
                    if (first == nullptr || !tree.ProveContainerCommits(&engine.containerPlayback, first)) return false;
                }
                auto* preparedRoot = scratch.storage.schedulePreparedRoot != nullptr
                    ? scratch.storage.schedulePreparedRoot : &scratch.instance;
                if (!tree.ProveInstanceCommits(&engine.playableInstances, preparedRoot)) return false;
                if (!tree.ProveParentLinks(engine.playableInstances, preparedRoot)) return false;
            }
            links = tree.OriginalPreparedParentLinks(engine.playableInstances);
        }
        if (links == nullptr) return false;
        if (needsLifetimes && !engine.IssueOriginalPlayableTreeLifetimes(tree, scratch.row->HasFeatureArrays()))
            return false;
        if (!hasChildren) return true;
        auto& children = *scratch.storage.scheduleChildren;
        if (children.count > children.owners.size()) return false;
        for (std::uint32_t index = 0; index < children.count; ++index) {
            auto& owner = children.owners[index];
            if (!ValidateScheduleChildAttemptOwner(&owner)) return false;
            if (owner.originalParentLinks != nullptr) return false;
            if (!engine.playableInstances.MatchesPreparedOriginalAncestry(*links,
                    owner.parentService.owner, scratch.row->rootInstance)) return false;
            owner.originalParentLinks = links;
        }
        return true;
    });
}

bool CommitPreparedScheduleAggregate(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::LogicCommitSequence sequence,
    bool publishLinks) noexcept {
    auto* row = scratch.row;
    if (row == nullptr || row->scheduleAggregate == nullptr || row->scheduleAggregate->committed ||
        !scratch.frontierOwnerLedgerComplete || scratch.storage.scheduleChildren == nullptr ||
        scratch.storage.scheduleChildren->count > row->scheduleAggregate->children.size()) return false;
    std::size_t pendingCount = 0;
    for (const auto& child : row->scheduleAggregate->children) {
        if (!child.pendingEntry) continue;
        if (child.service.Valid() || child.lifecycleOwned || child.logicalComplete ||
            child.resourcesReleased || !child.naturalClipDeadline.Empty() || !child.sourceExits.empty()) return false;
        ++pendingCount;
    }
    if (scratch.storage.scheduleChildren->count + pendingCount != row->scheduleAggregate->children.size() ||
        !scratch.playableTreeExecutor.Commit(engine.playableInstances, sequence, publishLinks) ||
        (publishLinks && !PublishCommittedScheduleChildLinks(engine, scratch))) return false;
    row->ticket = sequence;
    row->schedule.transactionId = sequence;
    row->phase = harken::EnginePlayableStartPhase::Started;
    row->controlLifecycle = harken::PlayableControlLifecycle::Active;
    row->actionPrepared = false;
    if (scratch.packLeaseOwned) {
        row->Invocation().packLease = scratch.packLease;
        row->Invocation().packPlaybackView = scratch.packPlaybackView;
        engine.TransferOriginalPreparingInvocationStorage(scratch.storage, row->Invocation());
        scratch.packLeaseOwned = false;
        scratch.packLease = {};
        scratch.packPlaybackView = {};
        scratch.packLeaseProvenance = harken::EngineActionPlayScratch::PackLeaseProvenance::RowOwned;
        if (scratch.storage.ordinaryDeferredRollback.active)
            scratch.storage.ordinaryDeferredRollback.recordOwnsLease = false;
    }
    scratch.prepared = false;
    return true;
}

bool ReserveScheduleAttemptChildren(harken::EngineActionPlayScratch& scratch,
    std::size_t count) noexcept {
    if (scratch.storage.scheduleChildren != nullptr) return false;
    try {
        auto children = std::make_unique<harken::EngineScheduleAttemptChildren>();
        children->owners.resize(count);
        scratch.storage.scheduleChildren = std::move(children);
        return true;
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
}

bool PrepareScheduleChildAttempt(ContainerPreparationContext& parentContext,
    harken::EngineActionPlayScratch& parent, ContainerPreparationContext& context,
    harken::EngineScheduleAggregateChild& record) noexcept {
    auto& engine = *context.engine;
    auto* parentService = engine.ResolvePlayableService(context.parentService);
    if (parentService == nullptr || parentService->ownerInstance != context.parentInstance ||
        parentService->ownerEpoch != context.parentEpoch || record.service.Valid()) return false;
    context.directRoot = false;
    context.selectionProducer = parent.storage.selectionProducer;
    if (parent.storage.scheduleChildren == nullptr && !ReserveScheduleAttemptChildren(parent, 1u)) {
        context.result = VN_BACKPRESSURE;
        return false;
    }
    auto* children = parent.storage.scheduleChildren.get();
    if (children == nullptr || children->count >= children->owners.size()) return false;
    if (context.initialSelectionEventCursor == nullptr) {
        const std::uint64_t domain = static_cast<std::uint64_t>(engine.actionPlayScratch.size()) *
            harken::kSelectionPathNodeCapacity;
        const std::uint64_t base = 0x80000000ull + domain * context.entry.executionOrdinal;
        if (base > UINT32_MAX || domain > UINT32_MAX - base) return false;
        children->selectionEventNext = static_cast<std::uint32_t>(base);
        parentContext.initialSelectionEventCursor = &children->selectionEventNext;
        context.initialSelectionEventCursor = parentContext.initialSelectionEventCursor;
    }
    if (
        *context.initialSelectionEventCursor > UINT32_MAX - harken::kSelectionPathNodeCapacity)
        return false;
    const auto signalOwner = context.queueSignalEntryOwner;
    const auto forestOwner = context.initialNativeForestOwner;
    if (forestOwner.Valid()) {
        const auto* original = FindFrontierAttempt(engine, forestOwner);
        const auto* seed = original != nullptr
            ? engine.ResolvePlayableService(original->nativeEntrySeedService) : nullptr;
        const bool originalSignal = original != nullptr && original->initialQueueSignalAdmission != nullptr &&
            signalOwner.slot == forestOwner.slot && signalOwner.generation == forestOwner.generation;
        const bool pendingSeed = original != nullptr && original->nativeEntryForestRoot && seed != nullptr &&
            seed->nativeEntryDependency != nullptr && MatchesPendingScheduleEntryParent(engine, *original, *seed);
        const bool directInitial = original != nullptr && IsInitialQueueRootForest(engine, *original);
        const bool sourceCohort = original != nullptr && IsScheduleSourceNativeForest(engine, *original);
        if (original == nullptr || !original->initialForestPublication ||
            (!original->continuationExecution && !directInitial) ||
            original->initialForestCancellationSealed || (!originalSignal && !pendingSeed && !directInitial && !sourceCohort) ||
            parent.initialNativeForestOwner.slot != forestOwner.slot ||
            parent.initialNativeForestOwner.generation != forestOwner.generation) return false;
    } else if (signalOwner.Valid()) return false;
    harken::EngineFrontierAttemptToken token{};
    const bool deferredMusic = parentContext.materializingDeferred && record.musicLeaf != nullptr;
    auto* child = deferredMusic
        ? AcquireDeferredMusicAttempt(engine, token, true, context.result)
        : AcquireFrontierAttempt(engine, &token, true, context.root.kind != harken::PlayableKindV1::Sound);
    if (child == nullptr) {
        if (!deferredMusic) context.result = VN_BACKPRESSURE;
        return false;
    }
    child->storage.selectionProducer = context.selectionProducer;
    child->initialForestPublication = parent.initialForestPublication;
    child->initialExternalAdmission = parent.initialExternalAdmission;
    child->queueSignalEntryOwner = signalOwner;
    child->initialNativeForestOwner = forestOwner;
    if (const auto* sourceRoot = ScheduleSourceNativeForestOwner(engine, *child))
        context.entry.executionOrdinal = sourceRoot->continuationOrder.executionOrdinal;
    child->nativeEntrySeedService = parent.nativeEntrySeedService;
    child->directExposureOwnerContext = {&engine, child};
    child->initialReadCutOwner = context.initialForestReadCutOwner != nullptr
        ? harken::EngineFrontierAttemptToken{engine.actionPlayStorage.IndexOf(*context.initialForestReadCutOwner),
            context.initialForestReadCutOwner->generation}
        : harken::EngineFrontierAttemptToken{};
    auto& owner = children->owners[children->count++];
    owner.engine = &engine;
    owner.parent = {engine.actionPlayStorage.IndexOf(parent.storage), parent.storage.generation};
    owner.child = token;
    owner.parentService = context.parentService;
    owner.record = &record;
    owner.queueSignalAdmissionOwner = forestOwner;
    if (!RegisterFrontierPreparedOwner(parent, &owner, ValidateScheduleChildAttemptOwner,
            CommitScheduleChildAttemptOwner, CancelScheduleChildAttemptOwner)) {
        (void)CancelScheduleChildAttemptOwner(&owner);
        context.result = VN_BACKPRESSURE;
        return false;
    }
    child->scheduleParentOwner = &owner;
    context.scheduleChild = &record;
    if (record.content.stableId == VnObjectId{}) record.content = context.root;
    context.selectionEventBegin = *context.initialSelectionEventCursor;
    *context.initialSelectionEventCursor += harken::kSelectionPathNodeCapacity;
    if (context.endFrame != UINT64_MAX) {
        if (context.startFrame >= context.endFrame) return false;
        harken::OccurrenceKey key{};
        key.arrangingInstance = parentService->ownerInstance;
        key.occurrenceOrdinal = record.stableLeafOrdinal;
        key.loopIteration = record.loopIteration;
        key.clipId = record.content.stableId;
        for (const auto& node : record.properties.typedPrefix)
            if (node.clipId != VnObjectId{}) key.clipId = node.clipId;
        if (!engine.PrepareOriginalOccurrence(key, &owner.occurrence)) {
            context.result = VN_BACKPRESSURE;
            return false;
        }
        owner.occurrencePrepared = true;
        record.naturalClipDeadline = {owner.occurrence,
            engine.timelineOccurrences.ScheduleEpochOf(owner.occurrence),
            parentService->ownerEpoch, context.endFrame};
    }
    if (parent.packLeaseOwned || parent.packLeaseBorrowed) {
        child->packLeaseBorrowed = true;
        child->packLease = parent.packLease;
        child->packPlaybackView = parent.packPlaybackView;
    } else if (parentService->Invocation().packLease.leaseToken != 0) {
        child->packLeaseBorrowed = true;
        child->packLease = parentService->Invocation().packLease;
        child->packPlaybackView = parentService->Invocation().packPlaybackView;
    } else {
        const harken::ActionObjectRefV1 target{
            context.root.kind == harken::PlayableKindV1::Container ? harken::ActionTargetKindV1::Container
            : context.root.kind == harken::PlayableKindV1::Track ? harken::ActionTargetKindV1::Track
            : context.root.kind == harken::PlayableKindV1::Segment ? harken::ActionTargetKindV1::Segment
            : harken::ActionTargetKindV1::Sound, 0, context.root.stableId,
            context.root.expectedProgramSemanticFingerprint};
        if (!engine.RecordOriginalWorldNoPackPreparation(*child, target, context.world)) return false;
    }
    context.allowImmediateLane = false;
    context.initialVcUsesImmediateLane = false;
    context.multiVariableControlImmediateLane = false;
    context.multiVariableControlPendingSelection = false;
    if (record.preparedOrdinary != nullptr) {
        if (context.root.kind != harken::PlayableKindV1::Container || child->storage.scheduleAggregatePlan != nullptr) return false;
        child->storage.scheduleAggregatePlan = std::move(record.preparedOrdinary);
        context.sourceOffsetFrames = 0;
    }
    if (context.root.kind == harken::PlayableKindV1::Container && !context.selectionProducer.Valid()) {
        auto* source = MusicQueuePositionOwner(engine, parent);
        if (source == nullptr) return false;
        if (!source->storage.musicQueuePositions.empty()) {
            const bool pack = child->packLeaseOwned || child->packLeaseBorrowed;
            const auto authority = pack ? harken::PlayableExecutionAuthority::Pack(child->packPlaybackView) : context.WorldAuthority();
            const harken::ContainerProgramViewV3* program = nullptr;
            const bool resolved = pack ? ResolveSharedContainerProgram(authority, child->packPlaybackView, context.root, &program)
                : ResolveSharedContainerProgram(authority, context.world, context.root, &program);
            if (!resolved || program == nullptr) return false;
            if (program->mode == harken::ContainerModeV1::SequenceQueue || program->mode == harken::ContainerModeV1::RandomQueue) {
                try {
                    harken::EngineMusicQueuePosition key;
                    if (!BuildMusicQueuePositionKey(engine, *program, context, {}, nullptr, key)) return false;
                    const auto& positions = source->storage.musicQueuePositions;
                    const auto found = std::find_if(positions.begin(), positions.end(),
                        [&](const auto& value) { return SameMusicQueuePosition(value, key); });
                    if (found != positions.end()) child->storage.musicQueuePositions.push_back(*found);
                } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); context.result = VN_BACKPRESSURE; return false; }
            }
        }
    }
    bool prepared = false;
    if (context.root.kind == harken::PlayableKindV1::Container) {
        prepared = PrepareScheduleContainerExecution(context, *child) &&
            PrepareScheduleContainerQueueResources(context, *child);
    } else if (context.root.kind == harken::PlayableKindV1::Sound) {
        ScheduleContainerPreparationOperations operations{context, engine};
        operations.activeScratch = child;
        prepared = PrepareContainerSingleLeaf(context, operations, child, context.root,
            nullptr, 0, harken::PlayableKind::Sound, false, false);
    } else {
        prepared = PrepareMixedScheduleExecution(context, *child);
    }
    if (!prepared) {
        // A child adapter may already have completed its exact private rollback.
        if (child->storage.generation == token.generation &&
            child->storage.phase == harken::EngineFrontierAttemptPhase::Free &&
            child->storage.ownerLedger.Empty()) owner.child = {};
        return false;
    }
    if (!record.service.Valid() && child->row != nullptr)
        record.service = PlayableServiceReference(*child->row);
    auto* entry = engine.ResolvePlayableService(record.service);
    return entry != nullptr && harken::Engine::SameSelectionServiceReference(entry->parentService, context.parentService) &&
        engine.playableInstances.IsPrepared(entry->ownerInstance) &&
        entry->ownerEpoch == record.service.epoch &&
        (context.endFrame == UINT64_MAX || BindNaturalClipDeadline(engine, *entry, owner.occurrence, context.endFrame));
}

bool DetachScheduleSourceCohort(harken::Engine& engine, harken::EngineScheduleSourceCohort& cohort,
    std::uint64_t completed) noexcept {
    if (cohort.bindingsReleased) return true;
    for (auto& side : cohort.sides) {
        if (!side->identity.Exact()) continue;
        harken::SchedulePageGroupView group{};
        if (!engine.timelinePool.ResolveScheduleGroupSliceProducer(side->identity, &group)) return false;
        if (cohort.cancelling && !cohort.published && group.lease != nullptr)
            (void)group.lease->Invalidate(harken::AudioSliceInvalidateReason::Cancel);
        for (const auto arm : side->members) {
            auto& owned = engine.initialFrontierArmPins[arm.slot];
            if (!owned.pin.Valid()) continue;
            if (!(owned.entry == cohort.descriptor.entry) || !owned.pin.Release(completed)) return false;
            owned.arm = {};
            owned.entry = {};
        }
        if (group.frontier != nullptr && group.frontier->Valid() &&
            !engine.timelinePool.FrontierMemberBindingDetached(side->identity, cohort.descriptor.entry, completed) &&
            !engine.timelinePool.DetachScheduleGroupFrontier(side->identity, completed)) return false;
        if (engine.decisions.HasFrontierDecisionBinding(side->decision) &&
            !engine.decisions.ReleaseFrontierDecisionBinding(side->decision)) return false;
    }
    auto* activation = engine.decisions.ResolveFrontierActivation(cohort.decision);
    if (cohort.descriptor.primary.Exact()) {
        harken::SchedulePageGroupView primary{};
        if (!engine.timelinePool.ResolveScheduleGroupSliceProducer(cohort.descriptor.primary, &primary)) return false;
        if (cohort.cancelling && !cohort.published && primary.lease != nullptr)
            (void)primary.lease->Invalidate(harken::AudioSliceInvalidateReason::Cancel);
        if (primary.frontier != nullptr && primary.frontier->Valid() &&
            !engine.timelinePool.FrontierMemberBindingDetached(cohort.descriptor.primary, cohort.descriptor.entry, completed) &&
            !engine.timelinePool.DetachScheduleGroupFrontier(cohort.descriptor.primary, completed)) return false;
    }
    if (activation != nullptr) {
        if (activation->State() == harken::FrontierReceiptState::Prepared) {
            if (!engine.decisions.CancelPreparedFrontierActivation(cohort.decision)) return false;
        } else {
            harken::FrontierActivationReceipt receipt{};
            if (!engine.decisions.ReconcileFrontierActivation(cohort.decision, cohort.descriptor.entry, completed, &receipt))
                return false;
        }
    }
    cohort.bindingsReleased = true;
    return true;
}

bool RollbackScheduleSourceCohortPages(harken::Engine& engine,
    harken::EngineScheduleSourceCohort& cohort) noexcept {
    if (cohort.published || !DetachScheduleSourceCohort(engine, cohort, engine.mixer.BlocksRendered())) return false;
    for (auto& side : cohort.sides)
        if (side->page.Valid() && !engine.timelinePool.RollbackCommittedScheduleGroupSlice(&side->page)) return false;
    return !cohort.page.Valid() || engine.timelinePool.RollbackCommittedScheduleGroupSlice(&cohort.page);
}

bool PublishPrivateNativeAttemptLinks(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, std::size_t depth = 0) noexcept {
    if (depth >= engine.actionPlayScratch.size()) return false;
    if (IsEmptySameProgramQueueFuture(scratch))
        return scratch.playableTreeExecutor.CanReleasePublishedOwnership();
    if (!scratch.playableTreeExecutor.PublishCommittedLinks()) return false;
    for (std::uint32_t index = 0; index < scratch.queueFutureAttemptCount; ++index) {
        auto* child = FindFrontierAttempt(engine, scratch.storage.queueFutureAttempts[index]);
        if (child == nullptr || !PublishPrivateNativeAttemptLinks(engine, *child, depth + 1u)) return false;
    }
    if (scratch.storage.scheduleChildren != nullptr) {
        auto& children = *scratch.storage.scheduleChildren;
        if (children.count > children.owners.size()) return false;
        for (std::uint32_t index = 0; index < children.count; ++index) {
            auto* child = FindFrontierAttempt(engine, children.owners[index].child);
            if (child == nullptr || !PublishPrivateNativeAttemptLinks(engine, *child, depth + 1u)) return false;
        }
    }
    return PublishCommittedQueueFutureRootLinks(engine, scratch) && PublishCommittedScheduleChildLinks(engine, scratch);
}

bool CancelScheduleSourceNativeAttempts(harken::Engine& engine,
    harken::EngineScheduleSourceCohort& cohort) noexcept {
    bool returned = true;
    for (auto next = cohort.nativeAttempts.rbegin(); next != cohort.nativeAttempts.rend(); ++next) {
        if (!next->Valid()) continue;
        auto* attempt = FindFrontierAttempt(engine, *next);
        if (attempt == nullptr) {
            if (engine.actionPlayScratch.IsConstructed(next->slot)) {
                const auto& actual = engine.actionPlayScratch[next->slot];
                if (actual.storage.generation > next->generation ||
                    (actual.storage.generation == next->generation &&
                     actual.storage.phase == harken::EngineFrontierAttemptPhase::Free &&
                     actual.row == nullptr && actual.storage.ownerLedger.Empty())) { *next = {}; continue; }
            }
            returned = false;
            continue;
        }
        if (attempt->storage.phase == harken::EngineFrontierAttemptPhase::Free &&
            attempt->row == nullptr && attempt->storage.ownerLedger.Empty()) { *next = {}; continue; }
        (void)ReleaseImmediateActionPlay(engine, attempt, nullptr);
        if (attempt->storage.phase == harken::EngineFrontierAttemptPhase::Free &&
            attempt->row == nullptr && attempt->storage.ownerLedger.Empty()) *next = {};
        else returned = false;
    }
    return returned;
}

bool ReserveSourceCohortNativeCoordinator(harken::Engine& engine,
    harken::EnginePlayableServiceRow& parent, harken::EngineActionPlayScratch& scratch) noexcept {
    if (!IsScheduleSourceNativeForest(engine, scratch) || scratch.row == nullptr ||
        scratch.nativeEntryCoordinatorReserved || !scratch.playableTreeExecutor.ParentLinkProofHeld()) return false;
    auto& row = *scratch.row;
    const harken::PreparedPlayableInstance* root = nullptr;
    for (std::size_t index = 0; index < scratch.playableTreeExecutor.PreparedInstanceCensusCount(); ++index) {
        const auto* original = scratch.playableTreeExecutor.PreparedInstanceCensusToken(index);
        if (original == nullptr || original->Handle() != row.ownerInstance) continue;
        if (root != nullptr || !original->Valid() || original->Parent() != parent.ownerInstance ||
            original->ScheduleEpoch() != row.ownerEpoch) return false;
        root = original;
    }
    harken::PlayableInstanceHandle invocation = 0;
    std::uint64_t epoch = 0;
    if (root == nullptr || !ResolveNativeEntryPublicIdentity(engine, parent, &invocation, &epoch)) return false;
    const harken::FrontierOwnerIdentity owner{row.ownerInstance, row.ownerEpoch, parent.ownerInstance,
        parent.ownerEpoch, invocation, epoch, row.identity.slot, row.identity.generation};
    if (!PrepareFrontierCoordinator(engine, scratch, owner, row.Invocation().worldGeneration,
            row.root.expectedProgramSemanticFingerprint, row.startFrame, scratch.continuationOrder.logicCommitSequence)) return false;
    scratch.nativeEntryCoordinatorReserved = true;
    return true;
}

bool PrepareSourceCohortNativeDependencies(harken::Engine& engine,
    harken::EnginePlayableServiceRow& parent, harken::EngineScheduleSourceCohort& cohort,
    harken::EngineActionPlayScratch& root) noexcept {
    if (!IsScheduleSourceNativeForest(engine, root) || root.pendingScheduleChild->sourceCohort != &cohort ||
        !root.nativeEntryCoordinatorReserved || !cohort.descriptor.sourceCohort || !cohort.descriptor.entry.Valid() ||
        !cohort.descriptor.primary.Exact() || !root.frontierDescriptor.primary.Exact()) return false;
    return VisitInitialScheduleAttempts(engine, root, [&](auto& attempt) noexcept {
        if (attempt.row == nullptr || attempt.initialForestCancellationSealed) return false;
        if (attempt.storage.scheduleChildren != nullptr) {
            const auto& children = *attempt.storage.scheduleChildren;
            for (std::uint32_t index = 0; index < children.count; ++index) {
                const auto& owner = children.owners[index];
                if (owner.originalParentLinks == nullptr ||
                    !engine.playableInstances.MatchesPreparedOriginalAncestry(*owner.originalParentLinks,
                        owner.parentService.owner, attempt.row->rootInstance)) return false;
            }
        }
        return VisitInitialAttemptServices(engine, attempt, [&](auto& row) noexcept {
            if (!(&row == attempt.row && attempt.nativeEntryDomain) && !HasPendingNativeScheduleChildren(row)) return true;
            if (row.nativeEntryDependency != nullptr) return false;
            try { row.nativeEntryDependency = std::make_unique<harken::EngineNativeEntryDependency>(); }
            catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
            auto& owned = *row.nativeEntryDependency;
            owned.kind = harken::FrontierEntryPrerequisiteKind::SourceCohortChild;
            owned.parentService = cohort.owner;
            owned.parentPartition = parent.partition;
            owned.invocationGeneration = parent.invocationGeneration;
            owned.entry = cohort.descriptor.entry;
            owned.primary = cohort.descriptor.primary;
            owned.member = root.frontierDescriptor.primary;
            return engine.decisions.AcquireFuturePin(owned.entry.coordinator, &owned.coordinatorPin) &&
                engine.timelinePool.AcquireScheduleGroupReader(owned.primary, &owned.primaryPin) &&
                engine.timelinePool.AcquireScheduleGroupReader(owned.member, &owned.memberPin) &&
                MatchesNativeEntryDependency(engine, owned, row);
        });
    });
}

bool SealScheduleSourceCohort(harken::Engine& engine, harken::EnginePlayableServiceRow& parent,
    harken::EngineScheduleSourceCohort& cohort) noexcept {
    if (cohort.sealed || cohort.published || cohort.cancelling || cohort.children.empty()) return false;
    const auto owner = parent.InvocationValid() ? parent.Invocation().deferredTreeOwner : 0;
    auto trees = engine.UseDeferredTrees(owner, owner);
    for (auto next = cohort.sides.begin(); next != cohort.sides.end();) {
        auto& side = **next;
        if (side.memberCount != 0) { ++next; continue; }
        for (const auto* child : side.children) {
            const auto* service = engine.ResolvePlayableService(child->service);
            if (service == nullptr || !service->zeroWorkMarker || service->scheduleCohortSource != nullptr)
                return false;
        }
        if (!side.prepared.Valid() || !engine.decisions.CancelPreparedReservation(&side.prepared, &side.original))
            return false;
        for (auto* child : side.children) {
            child->sourceCohortSide = UINT32_MAX;
            child->sourceCohortMember = UINT16_MAX;
        }
        next = cohort.sides.erase(next);
    }
    for (std::uint32_t index = 0; index < cohort.sides.size(); ++index)
        for (auto* child : cohort.sides[index]->children) child->sourceCohortSide = index;
    if (cohort.sides.empty() && std::all_of(cohort.children.begin(), cohort.children.end(),
            [](const auto& member) { return member.child->content.kind == harken::PlayableKindV1::Sound; })) {
        if (!engine.decisions.CancelPreparedReservation(&cohort.prepared, &cohort.original)) return false;
        cohort.decision = {};
        cohort.sealed = true;
        cohort.bindingsReleased = true;
        return true;
    }
    harken::PreparedTransactionBatch transactions;
    harken::LogicCommitCoordinator::PreparedIssue issue;
    harken::EngineActionPlayScratch* commandOwner = nullptr;
    std::uint32_t commandCount = 0, frameCount = 0;
    const auto refuse = [&]() noexcept {
        cohort.cancelling = true;
        cohort.failure = harken::PlayableControlReason::StartRefused;
        if (commandOwner != nullptr && commandOwner->directCommandsReserved) {
            if ((engine.preparedVoiceCommandBatchProof.Valid() &&
                    !engine.commands.PreparedBatchMatches(engine.preparedVoiceCommandBatchProof,
                        &commandOwner->directCommandReservation, commandCount)) ||
                !engine.commands.CancelReservedBatchExact(&commandOwner->directCommandReservation)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            } else {
                engine.preparedVoiceCommandBatchProof.Release();
                commandOwner->directCommandsReserved = false;
            }
        }
        (void)CancelScheduleSourceNativeAttempts(engine, cohort);
        if (transactions.Valid() && !engine.timelinePool.CancelPreparedTransactionBatch(&transactions))
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        (void)RollbackScheduleSourceCohortPages(engine, cohort);
        return false;
    };
    try {
        const auto completed = engine.mixer.BlocksRendered();
        const auto block = static_cast<std::uint64_t>(engine.config.blockFrames);
        if (block == 0 || completed >= UINT64_MAX / block ||
            cohort.onset < std::max(engine.timelinePool.PublishCutoffFrame(), (completed + 1u) * block)) return refuse();
        const auto nativeCount = static_cast<std::size_t>(std::count_if(cohort.children.begin(), cohort.children.end(),
            [](const auto& member) { return member.child->content.kind != harken::PlayableKindV1::Sound; }));
        if (nativeCount != 0) {
            if (nativeCount >= UINT32_MAX || !cohort.nativeAttempts.empty() ||
                engine.logicCommits.PrepareIssue(&issue) != harken::LogicCommitCoordinator::IssueStatus::Issued) return refuse();
            cohort.nativeAttempts.resize(nativeCount);
            cohort.sequence = issue.Sequence();
            std::uint32_t cursor = 0x80000000u, ordinal = 0;
            bool page = false;
            for (const auto& member : cohort.children) {
                auto* child = member.child;
                if (child->content.kind == harken::PlayableKindV1::Sound) continue;
                auto* immediateParent = engine.ResolvePlayableService(member.parent);
                if (immediateParent == nullptr) return refuse();
                auto& token = cohort.nativeAttempts[ordinal];
                auto* attempt = AcquireFrontierAttempt(engine, &token, true);
                if (attempt == nullptr || PreparePendingScheduleVariableEntry(engine, *immediateParent, *child, &issue,
                        attempt, true, ++ordinal, &cursor) != PendingScheduleEntryStatus::Prepared ||
                    !CollectInitialScheduleTransport(engine, *attempt, commandCount, frameCount, page)) return refuse();
                if (commandOwner == nullptr) commandOwner = attempt;
            }
            if (!AtomicBatchFitsCapacities(engine, commandCount)) return refuse();
            if (commandCount != 0) {
                if (!ReserveVoiceCommandTransport(engine, commandCount, &commandOwner->directCommandReservation)) return refuse();
                commandOwner->directCommandsReserved = true;
                if (!PrepareVoiceCommandBatch(engine, &commandOwner->directCommandReservation,
                        {engine.actionPlayCommandScratch.data(), commandCount})) return refuse();
            }
            for (const auto token : cohort.nativeAttempts) {
                auto* attempt = FindFrontierAttempt(engine, token);
                if (attempt == nullptr || !PrepareInitialScheduleOwners(engine, *attempt, cohort.sequence) ||
                    !VisitInitialScheduleAttempts(engine, *attempt, [&](auto& child) noexcept {
                        return PrepareOriginalInitialAttemptProducer(engine, child, issue, nullptr);
                    }) || !PrepareScheduleChildGraphProofs(engine, *attempt) ||
                    engine.ResolvePlayableService(attempt->continuationService) == nullptr ||
                    !ReserveSourceCohortNativeCoordinator(engine,
                        *engine.ResolvePlayableService(attempt->continuationService), *attempt) ||
                    !ValidatePreparedDirectExposureOwner(&attempt->directExposureOwnerContext) ||
                    !attempt->playableTreeExecutor.Validate()) return refuse();
            }
        }
        if (!engine.decisions.CommitPreparedReservation(&cohort.prepared, cohort.sequence, &cohort.decision) ||
            !engine.armGroups.Reserve(cohort.decision, nullptr, 0, &cohort.arms)) return refuse();
        const auto preparePage = [&](harken::DecisionToken decision, const std::vector<harken::TimelineArmToken>& members,
            harken::CommittedScheduleGroupSlice& page, harken::ScheduleGroupSliceIdentity& identity) noexcept {
            harken::ScheduleGroupSliceInput input{};
            input.executeFrame = cohort.onset;
            input.decision = decision;
            input.members = members.data();
            input.memberCount = static_cast<std::uint16_t>(members.size());
            harken::PreparedScheduleGroupSlice prepared;
            if (engine.timelinePool.PrepareScheduleGroupSlice(input, engine.timelineArms, &prepared) !=
                harken::ScheduleGroupReserveStatus::Committed) return false;
            if (!engine.timelinePool.CommitPreparedScheduleGroupSlice(&prepared, &page, true)) {
                if (prepared.Valid()) (void)engine.timelinePool.CancelPreparedScheduleGroupSlice(&prepared);
                return false;
            }
            auto& groups = engine.timelineGroupCaptureScratch;
            const auto count = engine.timelinePool.CaptureLiveScheduleGroups(groups.data(), groups.size());
            if (count > groups.size()) return false;
            for (std::size_t index = 0; index < count; ++index) {
                const auto& candidate = groups[index].identity;
                if (SameCanonicalDecision(candidate.decision, decision) && candidate.sliceIndex == 0 &&
                    engine.timelinePool.MatchesCommittedScheduleGroupSlice(page, candidate)) {
                    identity = candidate;
                    return true;
                }
            }
            return false;
        };
        const std::vector<harken::TimelineArmToken> empty;
        if (!preparePage(cohort.decision, empty, cohort.page, cohort.descriptor.primary)) return refuse();
        std::vector<harken::DecisionParticipantRef> participants;
        for (const auto token : cohort.nativeAttempts) {
            const auto* attempt = FindFrontierAttempt(engine, token);
            if (attempt == nullptr || !attempt->frontierCoordinator.Valid()) return refuse();
            participants.push_back({harken::DecisionParticipantKind::Subdecision,
                attempt->frontierCoordinator.slot, attempt->frontierCoordinator.generation});
        }
        std::size_t eventCount = 1;
        for (auto& owned : cohort.sides) {
            auto& side = *owned;
            side.members.assign(side.memberCount, {});
            for (const auto& source : side.sources) {
                if (!source.arm.Valid()) continue;
                harken::TimelineArmObservation arm{};
                if (!engine.timelineArms.Observe(source.arm, &arm) || arm.state != harken::ArmState::Armed ||
                    !SameCanonicalDecision(arm.parentGroup.decision, side.decision) ||
                    arm.memberIndex >= side.members.size() || side.members[arm.memberIndex].Valid()) return refuse();
                side.members[arm.memberIndex] = source.arm;
            }
            if (side.members.empty() || !engine.decisions.CommitPreparedReservation(&side.prepared,
                    cohort.sequence, &side.decision) || !engine.armGroups.Reserve(side.decision,
                    side.members.data(), static_cast<std::uint16_t>(side.members.size()), &side.arms) ||
                !preparePage(side.decision, side.members, side.page, side.identity)) return refuse();
            side.participants.clear();
            for (const auto arm : side.members) {
                harken::TimelineArmObservation observed{};
                if (!engine.timelineArms.Observe(arm, &observed) ||
                    !engine.armGroups.Acknowledge(side.arms, arm, observed.armedCompletionSequence)) return refuse();
                side.participants.push_back({harken::DecisionParticipantKind::TimelineArm, arm.slot, arm.generation});
            }
            participants.push_back({harken::DecisionParticipantKind::Subdecision, side.decision.slot, side.decision.generation});
            for (const auto* child : side.children) {
                const auto* service = engine.ResolvePlayableService(child->service);
                if (service == nullptr || service->zeroWorkMarker) continue;
                eventCount += service->schedule.eventCount;
            }
        }
        if (participants.empty()) return refuse();
        const auto actual = engine.playableInstances.Classify(parent.ownerInstance);
        const auto ancestor = engine.playableInstances.Classify(actual.parent);
        harken::PlayableInstanceHandle invocation = 0;
        std::uint64_t invocationEpoch = 0;
        if (!ResolveNativeEntryPublicIdentity(engine, parent, &invocation, &invocationEpoch)) return refuse();
        const harken::FrontierOwnerIdentity owner{parent.ownerInstance, parent.ownerEpoch,
            actual.parent, actual.parent == 0 ? 0 : ancestor.scheduleEpoch, invocation, invocationEpoch,
            parent.identity.slot, parent.identity.generation};
        auto& descriptor = cohort.descriptor;
        descriptor.sourceCohort = true;
        descriptor.entry = {cohort.decision, parent.invocationGeneration, owner};
        descriptor.worldGeneration = parent.Invocation().worldGeneration;
        descriptor.worldSemanticFingerprint = engine.variables.CurrentPlayableWorld().identity.runtimeSemanticFingerprint;
        descriptor.programGeneration = parent.invocationGeneration;
        descriptor.expectedMemberCount = static_cast<std::uint32_t>(participants.size());
        descriptor.expectedEntryEventCount = static_cast<std::uint32_t>(eventCount);
        std::vector<harken::ScheduledEventInput> events(eventCount);
        std::vector<harken::TransactionRequest> requests(eventCount);
        std::size_t next = 0;
        const auto addEvent = [&](const harken::ProgramView* program, const harken::EventTemplate* original,
            harken::TimelineTransactionProgramRef runtime, harken::ScheduleGroupSliceIdentity group) {
            auto& event = events[next];
            event.executeFrame = cohort.onset;
            event.logicCommitSequence = cohort.sequence;
            event.subeventPhase = original == nullptr ? 15u : original->subeventPhase;
            if (original != nullptr) {
                event.executionOrdinal = original->executionOrdinal;
                event.eventIndex = original->eventIndex;
                event.transactionOrdinal = original->transactionOrdinal;
                event.payload = original->payload;
                event.armToken = original->armToken;
                event.authoredFadeOutCandidate = original->authoredFadeOutCandidate;
            }
            event.frontier.kind = harken::FrontierOperationKind::Entry;
            event.frontier.entry = descriptor.entry;
            event.frontier.owner = owner;
            event.frontier.group = group;
            event.frontier.transport = cohort.transport;
            event.frontier.world = descriptor.worldGeneration;
            event.frontier.operationEventCount = 1;
            event.frontier.entryEventOrdinal = static_cast<std::uint32_t>(next);
            auto& request = requests[next++];
            request.transactionId = cohort.sequence;
            request.transportEpoch = cohort.transport;
            request.ownerInstanceHandle = program == nullptr ? parent.ownerInstance : program->ownerInstance;
            request.ownerInstanceScheduleEpoch = program == nullptr ? parent.ownerEpoch : program->ownerInstanceScheduleEpoch;
            request.program = runtime;
            request.armToken = event.armToken;
            request.events = &event;
            request.eventCount = 1;
        };
        const auto* control = engine.decisions.PrepareFrontierControlProgram(cohort.decision, descriptor.programGeneration);
        if (control == nullptr) return refuse();
        addEvent(nullptr, nullptr, {control->generation, control}, descriptor.primary);
        for (const auto& side : cohort.sides) for (const auto* child : side->children) {
            const auto* service = engine.ResolvePlayableService(child->service);
            if (service == nullptr || service->zeroWorkMarker) continue;
            const auto& program = service->schedule;
            for (std::uint32_t index = 0; index < program.eventCount; ++index) {
                const auto& source = program.events[index];
                if (harken::AnchoredFrame(program.entryAnchorFrame, source.frameOffsetFromEntry) != cohort.onset)
                    return refuse();
                addEvent(&program, &source, program.runtimeProgram, side->identity);
            }
        }
        if (next != events.size() || engine.timelinePool.PrepareTransactionBatch(requests.data(),
                requests.size(), engine.timelinePool.PublishCutoffFrame(), &transactions) != harken::ReserveRefusal::None ||
            !engine.timelinePool.FreezePreparedTransactionBatch(transactions, cohort.sequence)) return refuse();
        harken::ConsumedEvent controlEvent{};
        if (!engine.timelinePool.CapturePreparedTransactionEvent(transactions, 0, 0, &controlEvent)) return refuse();
        descriptor.order = {controlEvent.executeFrame, controlEvent.logicCommitSequence, controlEvent.executionOrdinal,
            controlEvent.eventIndex, controlEvent.transactionOrdinal, controlEvent.subeventPhase, controlEvent.rowSequence};
        if (!engine.decisions.PrepareFrontierActivation(cohort.decision, descriptor, engine.timelinePool)) return refuse();
        harken::FrontierGroupBinding binding{};
        binding.role = harken::FrontierGroupRole::Coordinator;
        binding.entry = descriptor.entry;
        binding.primary = descriptor.primary;
        binding.operation.kind = harken::FrontierOperationKind::Entry;
        binding.operation.owner = owner;
        binding.operation.order = descriptor.order;
        binding.operation.group = descriptor.primary;
        binding.operation.transport = cohort.transport;
        binding.operation.world = descriptor.worldGeneration;
        if (!engine.timelinePool.BindScheduleGroupFrontier(descriptor.primary, binding)) return refuse();
        std::uint32_t pageIndex = UINT32_MAX;
        if (!engine.timelinePool.PageForFrame(cohort.onset, &pageIndex)) return refuse();
        std::size_t eventIndex = 1;
        for (auto& side : cohort.sides) {
            harken::ConsumedEvent first{};
            if (!engine.timelinePool.CapturePreparedTransactionEvent(transactions, eventIndex, 0, &first)) return refuse();
            binding.role = harken::FrontierGroupRole::EntryMember;
            binding.sourceOnly = true;
            binding.operation.group = side->identity;
            binding.operation.order = {first.executeFrame, first.logicCommitSequence, first.executionOrdinal,
                first.eventIndex, first.transactionOrdinal, first.subeventPhase, first.rowSequence};
            if (!engine.timelinePool.BindScheduleGroupFrontier(side->identity, binding)) return refuse();
            harken::SchedulePageGroupView group{};
            if (!engine.timelinePool.ResolveScheduleGroupSliceProducer(side->identity, &group) ||
                group.frontier == nullptr || group.lease == nullptr ||
                !engine.decisions.BindFrontierDecision(side->decision, *group.frontier, engine.timelinePool)) return refuse();
            for (const auto arm : side->members) {
                auto& held = engine.initialFrontierArmPins[arm.slot];
                if (held.pin.Valid() || !engine.timelineArms.PinFrontierReader(arm, &held.pin)) return refuse();
                held.arm = arm;
                held.entry = descriptor.entry;
                if (!engine.timelineArms.BindFrontierAdmission(arm, *group.frontier, *group.lease)) return refuse();
            }
            harken::DecisionCommitPayload commit{};
            commit.participants = side->participants.data();
            commit.participantCount = static_cast<std::uint32_t>(side->participants.size());
            commit.pages = {pageIndex + 1u, static_cast<std::uint32_t>(side->identity.pageGeneration)};
            commit.armGroup = side->arms;
            if (!engine.decisions.Commit(side->decision, commit)) return refuse();
            for (const auto* child : side->children) {
                const auto* service = engine.ResolvePlayableService(child->service);
                if (service != nullptr && !service->zeroWorkMarker) eventIndex += service->schedule.eventCount;
            }
        }
        harken::DecisionCommitPayload commit{};
        commit.participants = participants.data();
        commit.participantCount = static_cast<std::uint32_t>(participants.size());
        commit.pages = {pageIndex + 1u, static_cast<std::uint32_t>(descriptor.primary.pageGeneration)};
        commit.armGroup = cohort.arms;
        if (!engine.decisions.Commit(cohort.decision, commit) ||
            !engine.timelinePool.CommitPreparedTransactionBatch(&transactions, cohort.sequence, true)) return refuse();
        for (const auto token : cohort.nativeAttempts) {
            auto* attempt = FindFrontierAttempt(engine, token);
            if (attempt == nullptr || !PrepareSourceCohortNativeDependencies(engine, parent, cohort, *attempt)) return refuse();
        }
        if (issue.Valid()) {
            const auto consumed = engine.logicCommits.ConsumePreparedIssue(std::move(issue));
            (void)consumed;
        }
        for (const auto token : cohort.nativeAttempts) {
            auto* attempt = FindFrontierAttempt(engine, token);
            if (attempt == nullptr || !CommitInitialPlayableAttempt(engine, *attempt, cohort.sequence, 0, true, nullptr, false) ||
                (attempt->frontierDescriptor.expectedEntryEventCount == 0 &&
                 PrepareInitialVariableControlFrontier(engine, *attempt, cohort.sequence) != InitialFrontierPrepareStatus::Ready) ||
                (attempt->pendingScheduleOccurrence.generation != 0 &&
                 !engine.timelineOccurrences.Advance(attempt->pendingScheduleOccurrence, harken::OccurrenceStage::Active)))
                return refuse();
        }
        for (const auto token : cohort.nativeAttempts) {
            auto* attempt = FindFrontierAttempt(engine, token);
            harken::Engine::NativeBackingReturnPlan backing;
            if (attempt == nullptr || !attempt->playableTreeExecutor.CanPublishCommittedLinks() ||
                !CanResetImmediateActionPlayScratchResourcesExceptParentLinks(attempt) ||
                !CanTransferScheduleChildResponsibilitiesAfterLinks(engine, *attempt, true, 0) ||
                !CanTransferFrontierQueueResponsibilitiesAfterLinks(engine, *attempt, true) ||
                !CanPublishInitialScheduleFrontiers(engine, *attempt) ||
                !engine.PrepareNativeBackingReturn(*attempt, &backing) ||
                !attempt->storage.ownerLedger.CanTransfer(attempt->storage.generation)) return refuse();
        }
        const auto fresh = engine.mixer.BlocksRendered();
        if (fresh >= UINT64_MAX / block || cohort.onset < std::max(engine.timelinePool.PublishCutoffFrame(),
                (fresh + 1u) * block) || !engine.decisions.CanPublishFrontierActivation(cohort.decision)) return refuse();
        for (const auto& side : cohort.sides) for (const auto arm : side->members)
            if (!engine.timelineArms.Publish(arm)) return refuse();
        for (const auto token : cohort.nativeAttempts) {
            auto* attempt = FindFrontierAttempt(engine, token);
            if (attempt == nullptr || !PublishPrivateNativeAttemptLinks(engine, *attempt) ||
                !engine.playableInstances.PublishPreparedLink(attempt->row->ownerInstance)) return refuse();
            attempt->continuationChildRoot = attempt->row->ownerInstance;
            attempt->continuationParentLinked = true;
        }
        if (commandCount != 0) {
            PublishVoiceCommandBatch(engine, &commandOwner->directCommandReservation,
                {engine.actionPlayCommandScratch.data(), commandCount});
            commandOwner->directCommandsReserved = false;
        }
        for (auto& token : cohort.nativeAttempts) {
            auto* attempt = FindFrontierAttempt(engine, token);
            if (attempt == nullptr || attempt->pendingScheduleChild == nullptr ||
                !CanTransferScheduleChildResponsibilities(engine, *attempt) ||
                engine.ResolvePlayableService(attempt->continuationService) == nullptr ||
                PublishPendingScheduleEntry(engine, *engine.ResolvePlayableService(attempt->continuationService),
                    *attempt->pendingScheduleChild, *attempt, 0) !=
                    PendingScheduleEntryStatus::Published) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
            token = {};
        }
        if (!engine.decisions.PublishFrontierActivation(cohort.decision)) return refuse();
        cohort.sealed = cohort.published = true;
        for (auto& side : cohort.sides)
            if (!engine.timelinePool.ReleaseCommittedScheduleGroupSliceOwnership(&side->page)) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        if (!engine.timelinePool.ReleaseCommittedScheduleGroupSliceOwnership(&cohort.page) ||
            !engine.timelinePool.ReleasePreparedTransactionPublication(&transactions)) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return !engine.runtimeRecreateRequired;
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return refuse(); }
}

bool PrepareScheduleSourceCohortMetadata(ContainerPreparationContext& context,
    harken::EnginePlayableServiceRow& row, bool pack) noexcept {
    auto& engine = *context.engine;
    if (row.scheduleAggregate == nullptr || !row.scheduleAggregate->sourceCohorts.empty()) return false;
    if (pack) return true;
    auto& aggregate = *row.scheduleAggregate;
    for (auto& child : aggregate.children) {
        if (child.content.kind != harken::PlayableKindV1::Sound) continue;
        const auto& path = child.properties;
        if (engine.playablePropertyCutScratch.Resolve(context.world, path.propertyRoot,
                path.ordinals.data(), static_cast<std::uint32_t>(path.ordinals.size()), path.trackIds.data()) !=
                    harken::ResolvedPlayablePropertyCutStatusV1::Ok ||
            !SamePlayableRef(engine.playablePropertyCutScratch.View().leaf, child.content)) return false;
    }
    const auto needsSharedOnset = [&](const auto& child) {
        if (child.startOffsetFrames == 0) return false;
        std::size_t peers = 0;
        bool unresolved = false;
        for (const auto& peer : aggregate.children) {
            if (peer.startOffsetFrames != child.startOffsetFrames) continue;
            ++peers;
            unresolved |= peer.content.kind != harken::PlayableKindV1::Sound;
        }
        return unresolved && peers > 1u;
    };
    const bool needed = std::any_of(aggregate.children.begin(), aggregate.children.end(), needsSharedOnset);
    const bool retainedSchedulePeer = aggregate.children.size() > 1u &&
        std::any_of(aggregate.children.begin(), aggregate.children.end(), [](const auto& child) {
            return child.content.kind == harken::PlayableKindV1::Track ||
                child.content.kind == harken::PlayableKindV1::Segment;
        });
    const bool unresolvedPeer = std::any_of(aggregate.children.begin(), aggregate.children.end(),
        [&](const auto& child) { return child.content.kind != harken::PlayableKindV1::Sound && needsSharedOnset(child); });
    if (!row.scheduleSourceSyncOwner.Valid() && (retainedSchedulePeer || unresolvedPeer))
        row.scheduleSourceSyncOwner = PlayableServiceReference(row);
    if (row.scheduleSourceSyncOwner.Valid()) {
        if (!RegisterScheduleSourcePublicationWork(engine, row)) return false;
        std::size_t depth = 0;
        for (auto parent = row.parentService; parent.Valid(); ++depth) {
            if (depth >= engine.playableServices.size()) return false;
            const auto* ancestor = engine.ResolvePlayableService(parent);
            if (ancestor == nullptr || !RegisterScheduleSourcePublicationWork(engine, *ancestor, true)) return false;
            parent = ancestor->parentService;
        }
        auto* syncOwner = engine.ResolvePlayableService(row.scheduleSourceSyncOwner);
        if (syncOwner == nullptr || syncOwner->scheduleAggregate == nullptr) return false;
        syncOwner->scheduleAggregate->sourceScopeMayAppend |= retainedSchedulePeer ||
            (&row != syncOwner && (aggregate.trackRepeat != nullptr || aggregate.music != nullptr || aggregate.ordinary != nullptr));
        if (context.scheduleSourceCohort != nullptr && context.scheduleChild != nullptr &&
            context.scheduleChild->sourceCohort == context.scheduleSourceCohort &&
            (context.root.kind == harken::PlayableKindV1::Track || context.root.kind == harken::PlayableKindV1::Segment)) {
            auto& cohort = *context.scheduleSourceCohort;
            const auto member = std::find_if(cohort.children.begin(), cohort.children.end(),
                [&](const auto& candidate) { return candidate.child == context.scheduleChild &&
                    harken::Engine::SameSelectionServiceReference(candidate.parent, context.parentService); });
            if (cohort.sealed || cohort.published || member == cohort.children.end() ||
                context.scheduleChild->sourceCohortSide != UINT32_MAX) return false;
            cohort.children.erase(member);
            context.scheduleChild->sourceCohort = nullptr;
        }
        std::uint64_t initialFrame = 0;
        if (!ResolveSharedScheduleInitialBoundary(engine, context.initialNativeForestOwner, row, &initialFrame)) return false;
        return RegisterSharedScheduleSourceCensus(engine, row,
            initialFrame != syncOwner->startFrame ? initialFrame : 0);
    }
    if (!needed) return true;
    const auto capacity = std::min<std::uint32_t>(engine.config.maxArmsPerGroup,
        engine.decisions.MaxParticipantsPerDecision());
    if (capacity == 0) return false;
    try {
        // The metadata census is complete before any Source owns a slot or reads payload.
        for (auto& child : aggregate.children) {
            if (!needsSharedOnset(child)) continue;
            auto found = std::find_if(aggregate.sourceCohorts.begin(), aggregate.sourceCohorts.end(),
                [&](const auto& cohort) { return cohort->onsetOffset == child.startOffsetFrames; });
            if (found == aggregate.sourceCohorts.end()) {
                auto cohort = std::make_unique<harken::EngineScheduleSourceCohort>();
                cohort->owner = PlayableServiceReference(row);
                cohort->partition = row.partition;
                cohort->transport = engine.timelinePool.Epoch();
                cohort->sequence = row.ticket;
                cohort->onsetOffset = child.startOffsetFrames;
                if (child.startOffsetFrames > UINT64_MAX - row.startFrame) return false;
                cohort->onset = row.startFrame + child.startOffsetFrames;
                cohort->retention = std::make_unique<harken::EngineScheduleSourceRetention>();
                if (!engine.originalPlayableServiceLifetimeHolders[row.identity.slot].Borrow(&cohort->retention->service))
                    return false;
                aggregate.sourceCohorts.push_back(std::move(cohort));
                found = aggregate.sourceCohorts.end() - 1;
            }
            auto& cohort = **found;
            cohort.children.push_back({&child, PlayableServiceReference(row), {}});
            child.sourceCohort = &cohort;
            if (child.content.kind != harken::PlayableKindV1::Sound) continue;
            if (cohort.sides.empty() || cohort.sides.back()->children.size() == capacity)
                cohort.sides.push_back(std::make_unique<harken::EngineScheduleSourceSide>());
            auto& side = *cohort.sides.back();
            child.sourceCohortSide = static_cast<std::uint32_t>(cohort.sides.size() - 1u);
            child.sourceCohortMember = static_cast<std::uint16_t>(side.children.size());
            side.children.push_back(&child);
        }
        for (auto& owned : aggregate.sourceCohorts) {
            auto& cohort = *owned;
            const auto nativeCount = std::count_if(cohort.children.begin(), cohort.children.end(),
                [](const auto& member) { return member.child->content.kind != harken::PlayableKindV1::Sound; });
            if (cohort.sides.size() + static_cast<std::size_t>(nativeCount) > engine.decisions.MaxParticipantsPerDecision()) return false;
            harken::DecisionReserveRequest request{};
            request.world = row.Invocation().worldGeneration;
            request.transport = cohort.transport;
            request.expectedContinuationGeneration = row.invocationGeneration;
            request.sliceCount = 1;
            if (!engine.decisions.PrepareReservation(request, &cohort.prepared, &cohort.original)) return false;
            cohort.decision = cohort.prepared.Token();
            for (auto& side : cohort.sides) {
                side->sources.resize(side->children.size());
                side->members.reserve(side->children.size());
                side->participants.reserve(side->children.size());
                if (!engine.decisions.PrepareReservation(request, &side->prepared, &side->original)) return false;
                side->decision = side->prepared.Token();
            }
        }
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); context.result = VN_BACKPRESSURE; return false; }
    return true;
}

bool PrepareTrackRepeat(harken::EngineActionPlayScratch& scratch) noexcept {
    auto& aggregate = *scratch.storage.scheduleAggregatePlan;
    if (aggregate.trackRepeat == nullptr) return true;
    auto& repeat = *aggregate.trackRepeat;
    repeat.finalPassMaterialized = repeat.playCount == 1 || (aggregate.children.empty() &&
        (!aggregate.hasZeroWorkCompletion || aggregate.zeroWorkCompletionOffsetFrames == 0));
    repeat.finalEndOffsetFrames = aggregate.hasZeroWorkCompletion ? aggregate.zeroWorkCompletionOffsetFrames : 0;
    if (repeat.sourceOffsetFrames == 0 || repeat.finalPassMaterialized) return true;
    // Delegate the actual crop to the existing child preparation. Before
    // publication, that prepared forest must prove this is still its first round.
    const auto crop = repeat.sourceOffsetFrames;
    repeat.nextIteration = 1;
    std::erase_if(aggregate.children, [&](const auto& child) noexcept {
        return child.endOffsetFrames <= crop;
    });
    for (auto& child : aggregate.children) {
        if (child.startOffsetFrames < crop) {
            const auto distance = crop - child.startOffsetFrames;
            if (child.sourceOffsetFrames > UINT64_MAX - distance) return false;
            child.sourceOffsetFrames += distance;
            child.startOffsetFrames = 0;
        } else child.startOffsetFrames -= crop;
        if (child.endOffsetFrames != UINT64_MAX) child.endOffsetFrames -= crop;
        child.loopIteration = 0;
    }
    repeat.finalEndOffsetFrames = 0;
    if (aggregate.hasZeroWorkCompletion)
        aggregate.zeroWorkCompletionOffsetFrames = aggregate.zeroWorkCompletionOffsetFrames > crop
            ? aggregate.zeroWorkCompletionOffsetFrames - crop : 0;
    repeat.finalEndOffsetFrames = aggregate.hasZeroWorkCompletion ? aggregate.zeroWorkCompletionOffsetFrames : 0;
    if (aggregate.children.empty()) aggregate.hasZeroWorkCompletion = true;
    return true;
}

bool PreparePendingQueueCurrentStarts(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    auto* row = scratch.row;
    if (row == nullptr) return false;
    if (scratch.initialForestPublication || !row->queueMode || row->scheduleTerminalChild != nullptr ||
        row->zeroWorkMarker || (row->scheduleLeafCount == 0 && row->hasZeroWorkCompletion && scratch.voiceStartCount == 0))
        return true;
    if (scratch.pendingScheduleChild == nullptr || scratch.queueCurrentStartTransactions.Valid() ||
        !scratch.queueCurrentDeferredStarts.empty()) return false;
    try {
        const auto count = std::max(1u, row->scheduleLeafCount);
        std::vector<const harken::ProgramView*> programs(count);
        std::size_t eventCount = 0;
        for (std::uint32_t index = 0; index < count; ++index) {
            programs[index] = count > 1 ? ResolveQueueCurrentProgram(*row, index)
                : &FrozenInitialQueueProgram(*row, 0, row->schedule);
            const auto* program = programs[index];
            if (program == nullptr || program->eventCount == 0 || program->events == nullptr ||
                program->eventCount > SIZE_MAX - eventCount) return false;
            eventCount += program->eventCount;
        }
        std::vector<harken::ScheduledEventInput> events(eventCount);
        std::vector<harken::TransactionRequest> requests(count);
        scratch.queueCurrentDeferredStarts.reserve(count);
        std::size_t offset = 0;
        std::size_t requestCount = 0;
        for (std::uint32_t index = 0; index < count; ++index) {
            const auto& program = *programs[index];
            std::uint64_t lastFrame = 0;
            for (std::size_t event = 0; event < program.eventCount; ++event)
                lastFrame = std::max(lastFrame,
                    harken::AnchoredFrame(program.entryAnchorFrame, program.events[event].frameOffsetFromEntry));
            if (lastFrame >= engine.timelinePool.WindowEndFrame()) {
                harken::PostInput input{};
                input.currentFrame = scratch.continuationOrder.executeFrame;
                input.transportEpoch = scratch.continuationTransportEpoch;
                input.logicCommitSequence = scratch.continuationOrder.logicCommitSequence;
                input.latePolicy = harken::PrePublishLatePolicy::Refuse;
                scratch.queueCurrentDeferredStarts.emplace_back();
                if (engine.timelinePlanner.PrepareDeferredPlay(program, input,
                        &scratch.queueCurrentDeferredStarts.back()).status != harken::PostStatus::Deferred) return false;
                continue;
            }
            auto& request = requests[requestCount++];
            request.transactionId = program.transactionId;
            request.transportEpoch = scratch.continuationTransportEpoch;
            request.ownerInstanceHandle = program.ownerInstance;
            request.ownerInstanceScheduleEpoch = program.ownerInstanceScheduleEpoch;
            request.occurrence = program.occurrence;
            request.program = program.runtimeProgram;
            request.armToken = program.armToken;
            request.immediateEntry = program.immediateEntry;
            request.events = events.data() + offset;
            request.eventCount = program.eventCount;
            for (std::size_t event = 0; event < program.eventCount; ++event) {
                const auto& source = program.events[event];
                auto& target = events[offset++];
                target.executeFrame = harken::AnchoredFrame(program.entryAnchorFrame, source.frameOffsetFromEntry);
                target.logicCommitSequence = source.logicCommitSequence;
                target.executionOrdinal = source.executionOrdinal;
                target.eventIndex = source.eventIndex;
                target.transactionOrdinal = source.transactionOrdinal;
                target.subeventPhase = source.subeventPhase;
                target.payload = source.payload;
                target.authoredFadeOutCandidate = source.authoredFadeOutCandidate;
                target.armToken = source.armToken;
                target.frontier = source.frontier;
            }
        }
        return requestCount == 0 || engine.timelinePool.PrepareTransactionBatch(requests.data(), requestCount,
            engine.timelinePool.PublishCutoffFrame(), &scratch.queueCurrentStartTransactions) == harken::ReserveRefusal::None;
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
}

PendingScheduleEntryStatus PublishPendingScheduleEntry(harken::Engine& engine,
    harken::EnginePlayableServiceRow& parent, harken::EngineScheduleAggregateChild& pending,
    harken::EngineActionPlayScratch& attempt, std::uint32_t commandCount) noexcept {
    using Status = PendingScheduleEntryStatus;
    auto* scratch = &attempt;
    if (scratch->row == nullptr || scratch->continuationScheduleChild == nullptr ||
        scratch->pendingScheduleChild != &pending ||
        !MatchesPendingScheduleEntryParent(engine, *scratch, parent)) return Status::Failed;
    auto& entry = *scratch->row;
    auto& record = *scratch->continuationScheduleChild;
    const bool terminalEntry = parent.scheduleTerminalChild.get() == &pending;
    harken::Engine::NativeBackingReturnPlan transfer;
    if (!engine.PrepareNativeBackingReturn(*scratch, &transfer)) return Status::Failed;
    if (parent.scheduleAggregate != nullptr && parent.scheduleAggregate->ordinary != nullptr) {
        auto& cursor = *parent.scheduleAggregate->ordinary;
        if (cursor.unpublished == &pending) {
            cursor.nextOffsetFrames = cursor.candidateNextOffsetFrames;
            cursor.plannedSelections = cursor.candidatePlannedSelections;
            cursor.awaitingChildEnd = cursor.candidateAwaitingChildEnd;
            cursor.exhausted = cursor.candidateExhausted;
            cursor.tail = &pending;
            cursor.unpublished = nullptr;
        }
    }
    scratch->storage.phase = harken::EngineFrontierAttemptPhase::Published;
    if (!CommitInitialScheduleReadUses(engine, *scratch) || !PublishInitialScheduleFrontiers(engine, *scratch)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return Status::Failed;
    }
    if (commandCount != 0) {
        PublishVoiceCommandBatch(engine, &scratch->directCommandReservation,
            {engine.actionPlayCommandScratch.data(), commandCount});
        scratch->directCommandsReserved = false;
    }
    PublishInitialScheduleMonitorSelections(engine, *scratch);
    if (IsScheduleSourceNativeForest(engine, *scratch) &&
        !FilePublishedInitialVariableControlServices(engine, *scratch)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return Status::Failed;
    }
    if (!TransferFrontierAttempt(engine, *scratch)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return Status::Failed;
    }

    if (terminalEntry) {
        if (!engine.containerPlayback.SetActiveChild(parent.ownerInstance, entry.ownerInstance, entry.ownerEpoch)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return Status::Failed;
        }
        parent.frontierChildService = PlayableServiceReference(entry);
        parent.activeLeafInstance = entry.ownerInstance;
    }
    record.lifecycleOwned = true;
    pending = std::move(record);
    (void)ReleaseUnusedNativeEntrySeed(parent, engine.mixer.BlocksRendered());
    scratch->pendingScheduleChild = nullptr;
    scratch->pendingScheduleOccurrence = {};
    scratch->pendingScheduleOccurrencePrepared = false;
    scratch->pendingScheduleOccurrenceOwnerContext = {};
    if (!engine.CommitNativeBackingTransferEnd(*scratch, transfer) ||
        (scratch->packLeaseBorrowed && !ReleaseImmediateActionPlayableLease(engine, scratch, true)) ||
        !ResetImmediateActionPlayScratch(engine, scratch)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return Status::Failed;
    }
    engine.AcceptSourceCommandPublications();
    return Status::Published;
}

PendingScheduleEntryStatus PreparePendingScheduleVariableEntry(harken::Engine& engine,
    harken::EnginePlayableServiceRow& parent, harken::EngineScheduleAggregateChild& pending,
    harken::LogicCommitCoordinator::PreparedIssue* suppliedIssue,
    harken::EngineActionPlayScratch* suppliedScratch, bool prepareOnly,
    std::uint32_t executionOrdinal, std::uint32_t* sharedSelectionCursor) noexcept {
    using Status = PendingScheduleEntryStatus;
    if (!MatchesPendingScheduleEntryRecord(engine, parent, pending)) return Status::Failed;
    const auto owner = parent.InvocationValid() ? parent.Invocation().deferredTreeOwner : 0;
    auto trees = engine.UseDeferredTrees(owner, owner);
    if (!prepareOnly && pending.sourceCohort != nullptr && pending.content.kind != harken::PlayableKindV1::Sound)
        return pending.sourceCohort->cancelling ? Status::Failed : Status::Waiting;
    const auto retention = RetainAppliedNativeEntryDependency(engine, parent);
    if (retention == NativeEntryRetentionStatus::Waiting) return Status::Waiting;
    if (retention == NativeEntryRetentionStatus::Failed) return Status::Failed;
    const bool ordinaryEntry = parent.ordinaryChildHandoff && &parent.ordinaryChildHandoff->entry == &pending;
    const bool terminalEntry = parent.scheduleTerminalChild.get() == &pending;
    if (terminalEntry) {
        harken::ContainerPlaybackRow playback{};
        if (parent.frontierChildService.Valid() || parent.activeLeafInstance != 0 ||
            !engine.containerPlayback.Capture(parent.ownerInstance, &playback) ||
            playback.phase != harken::ContainerPlaybackPhase::Active ||
            playback.activeChild != 0 || playback.activeChildEpoch != 0 ||
            engine.playableInstances.FirstChild(parent.ownerInstance) != 0) return Status::Failed;
    }
    std::uint64_t start = 0, end = UINT64_MAX;
    if (!ResolveScheduleAggregateChildFrames(pending, parent.startFrame, &start, &end)) return Status::Failed;
    const auto earliest = QueueEarliestContinuationFrame(engine);
    const auto block = static_cast<std::uint64_t>(engine.config.blockFrames);
    if (block == 0 || earliest > UINT64_MAX - block) return Status::Failed;
    if (pending.sourceCohort != nullptr && pending.content.kind == harken::PlayableKindV1::Sound) {
        if (parent.pendingDirectStartBinding || pending.sourceCohort->cancelling) return Status::Waiting;
    } else {
        auto limit = ordinaryEntry ? OrdinaryLoopPreparationLimit(engine, parent) :
            parent.scheduleAggregate && !pending.sourceCohort ? ControlPreparationLimit(engine) : earliest + block;
        if (parent.scheduleAggregate != nullptr) {
            if (parent.scheduleAggregate->ordinary != nullptr) limit = OrdinaryLoopPreparationLimit(engine, parent);
            else if (parent.scheduleAggregate->trackRepeat != nullptr && pending.loopIteration != 0)
                limit = TrackRepeatPreparationLimit(engine);
            if (!parent.scheduleAggregate->ordinary && !parent.scheduleAggregate->music)
                limit = std::max(limit, HandoffPreparationLimit(engine, parent.startFrame));
        }
        // A seek replaces all armed roots together, including one whose
        // original onset is already admitted beyond the rolling lookahead.
        const bool armedMusic = prepareOnly && pending.musicLeaf && start == parent.startFrame;
        if (start >= limit && !armedMusic) return Status::Waiting;
    }
    const bool musicEntry = ordinaryEntry || (parent.scheduleAggregate != nullptr && parent.scheduleAggregate->ordinary != nullptr) ||
        HasMusicScheduleAncestor(engine, parent);
    const auto musicAdmission = [&](bool recheck = false) noexcept {
        const auto missed = [&]() noexcept {
            if (auto* leaf = pending.musicLeaf; leaf && leaf->admissionResult == VN_OK) {
                leaf->admissionResult = VN_BACKPRESSURE;
                leaf->missedAdmission = true;
            }
            return Status::Failed;
        };
        if (start < FirstWritableMusicFrame(engine)) return missed();
        std::uint64_t admitted = 0;
        const bool reachable = EnsurePlayableTimelineWindowAtFrame(engine, start, &admitted, recheck);
        if (start < FirstWritableMusicFrame(engine)) return missed();
        return reachable && admitted == start ? Status::Published : Status::Waiting;
    };
    if (start >= end || (start >= engine.timelinePool.WindowEndFrame() &&
        (pending.sourceCohort == nullptr || pending.content.kind != harken::PlayableKindV1::Sound))) return Status::Failed;
    if (musicEntry && pending.sourceCohort == nullptr) {
        const auto admission = musicAdmission();
        if (admission != Status::Published) return admission;
    } else if (start < earliest) return Status::Failed;
    const auto stop = FindAuthoredStopOperation(engine, PublicPlayableInstance(parent));
    if (stop != UINT32_MAX && start >= engine.authoredStopRoots[stop].operation->Identity().stopFrame)
        return Status::Waiting;
    auto world = engine.variables.CurrentPlayableWorld();
    const bool frozen = ordinaryEntry && parent.containerLoopAuthorityKind == harken::PlayableExecutionAuthorityKind::FrozenWorld;
    if (frozen) {
        const auto* original = ContainerLoopWorld(engine, parent);
        if (!original) return Status::Failed;
        world = *original;
    }
    const bool pack = parent.Invocation().packLease.leaseToken != 0;
    if ((!pack && world.generation != parent.Invocation().worldGeneration) ||
        (pack && engine.packComposition.ValidateLease(parent.Invocation().packLease) != VN_OK)) return Status::Failed;
    if ((suppliedIssue == nullptr) != (suppliedScratch == nullptr)) return Status::Failed;
    const bool musicLeaf = pending.musicLeaf && pending.content.kind == harken::PlayableKindV1::Sound &&
        parent.scheduleAggregate && parent.scheduleAggregate->musicTree;
    if (prepareOnly && (suppliedIssue == nullptr || sharedSelectionCursor == nullptr || executionOrdinal == UINT32_MAX ||
        (!musicLeaf && (pending.sourceCohort == nullptr || pending.content.kind == harken::PlayableKindV1::Sound))))
        return Status::Failed;
    harken::LogicCommitCoordinator::PreparedIssue localIssue;
    auto& issue = suppliedIssue == nullptr ? localIssue : *suppliedIssue;
    if (suppliedIssue == nullptr && engine.logicCommits.PrepareIssue(&issue) !=
        harken::LogicCommitCoordinator::IssueStatus::Issued) return Status::Waiting;
    if (!issue.Valid()) return Status::Failed;
    harken::EngineFrontierAttemptToken token{};
    auto* scratch = suppliedScratch;
    if (scratch == nullptr) scratch = AcquireFrontierAttempt(engine, &token, true,
        pending.content.kind != harken::PlayableKindV1::Sound);
    else token = {engine.actionPlayStorage.IndexOf(scratch->storage), scratch->storage.generation};
    if (scratch == nullptr) return Status::Waiting;
    scratch->directExecution = true;
    scratch->continuationExecution = true;
    scratch->continuationScheduleAttempt = token;
    scratch->continuationService = PlayableServiceReference(parent);
    scratch->continuationPartition = parent.partition;
    scratch->continuationTransportEpoch = engine.timelinePool.Epoch();
    scratch->continuationOrder = {start, issue.Sequence(), executionOrdinal, 0, 0, 20, 0};
    scratch->pendingScheduleChild = &pending;
    if (ordinaryEntry || (parent.scheduleAggregate != nullptr && parent.scheduleAggregate->ordinary != nullptr &&
        parent.scheduleAggregate->ordinary->unpublished == &pending)) {
        scratch->continuationParentSnapshot.instance = parent.ownerInstance;
        scratch->continuationParentSnapshot.expectedScheduleEpoch = parent.ownerEpoch;
    }
    // Applied entry retention above still gates ordinary Sound successors.
    // They publish their own Start and have no new native admission group.
    const auto authority = pack ? harken::PlayableExecutionAuthority::Pack(parent.Invocation().packPlaybackView)
        : harken::PlayableExecutionAuthority::Current(world);
    const bool ordinarySoundTree = pending.content.kind == harken::PlayableKindV1::Container &&
        (pack ? IsOrdinarySoundTree(authority, parent.Invocation().packPlaybackView, pending.content)
              : IsOrdinarySoundTree(authority, world, pending.content));
    if (((parent.nativeEntryDependency != nullptr && !ordinarySoundTree) || prepareOnly) && pending.content.kind != harken::PlayableKindV1::Sound) {
        scratch->initialForestPublication = true;
        scratch->nativeEntryDomain = true;
        scratch->nativeEntryForestRoot = true;
        scratch->initialNativeForestOwner = token;
        scratch->nativeEntrySeedService = PlayableServiceReference(parent);
        scratch->initialReadCutOwner = token;
    }
    scratch->directExposureOwnerContext = {&engine, scratch};
    scratch->authorityOwnerContext.engine = &engine;
    scratch->authorityOwnerContext.worldGeneration = parent.Invocation().worldGeneration;
    scratch->authorityOwnerContext.pack = pack;
    scratch->authorityOwnerContext.frozen = frozen;
    scratch->authorityOwnerContext.packLease = musicLeaf ? pending.musicLeaf->lease : parent.Invocation().packLease;
    if (musicLeaf) scratch->authorityOwnerContext.worldGeneration = pending.musicLeaf->lease.compositeGeneration;
    const auto fail = [&](Status status) noexcept {
        const bool alreadyReleased = scratch->storage.generation == token.generation &&
            scratch->storage.phase == harken::EngineFrontierAttemptPhase::Free &&
            scratch->storage.ownerLedger.Empty() && scratch->row == nullptr;
        const bool released = alreadyReleased || ReleaseImmediateActionPlay(engine, scratch, nullptr);
        const bool reset = scratch->storage.generation == token.generation &&
            scratch->storage.phase == harken::EngineFrontierAttemptPhase::Free &&
            scratch->storage.ownerLedger.Empty() && scratch->row == nullptr &&
            !scratch->instance.Valid() && !scratch->packLeaseOwned && !scratch->packLeaseBorrowed &&
            scratch->pendingScheduleOccurrence.generation == 0 && !scratch->pendingScheduleOccurrencePrepared;
        if (!released && !reset) {
            if (!engine.runtimeRecreateRequired &&
                scratch->storage.phase == harken::EngineFrontierAttemptPhase::CancelPending &&
                scratch->pendingScheduleChild == &pending &&
                FindFrontierAttempt(engine, token) == scratch) {
                if (status == Status::Failed) pending.reason = harken::PlayableControlReason::StartRefused;
                return Status::Waiting;
            }
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return Status::Failed;
        }
        return engine.runtimeRecreateRequired ? Status::Failed : status;
    };
    try {
        if (!pending.sourceExits.empty()) return fail(Status::Failed);
        scratch->continuationScheduleChild = std::make_unique<harken::EngineScheduleAggregateChild>();
        auto& copy = *scratch->continuationScheduleChild;
        copy.musicLeaf = pending.musicLeaf;
        copy.content = pending.content;
        copy.startOffsetFrames = pending.startOffsetFrames;
        copy.endOffsetFrames = pending.endOffsetFrames;
        copy.stableLeafOrdinal = pending.stableLeafOrdinal;
        copy.loopIteration = pending.loopIteration;
        copy.queueSelectionVersion = pending.queueSelectionVersion;
        copy.sourceOffsetFrames = pending.sourceOffsetFrames;
        copy.scheduleTimeKind = pending.scheduleTimeKind;
        copy.scheduleMicrosPerQuarter = pending.scheduleMicrosPerQuarter;
        copy.scheduleEntryPosition = pending.scheduleEntryPosition;
        copy.scheduleMusicWindow = pending.scheduleMusicWindow;
        copy.scheduleMusicIteration = pending.scheduleMusicIteration;
        copy.scheduleMusicSourceOffset = pending.scheduleMusicSourceOffset;
        copy.musicFromEntry = pending.musicFromEntry;
        copy.service = pending.service;
        copy.variableControlSide = pending.variableControlSide;
        copy.properties = pending.properties;
        copy.naturalClipDeadline = pending.naturalClipDeadline;
        copy.outcome = pending.outcome;
        copy.reason = pending.reason;
        copy.logicalComplete = pending.logicalComplete;
        copy.resourcesReleased = pending.resourcesReleased;
        copy.lifecycleOwned = pending.lifecycleOwned;
        copy.pendingEntry = pending.pendingEntry;
        copy.sourceCohort = pending.sourceCohort;
        copy.sourceCohortFailureOwner = pending.sourceCohortFailureOwner;
        copy.sourceCohortSide = pending.sourceCohortSide;
        copy.sourceCohortMember = pending.sourceCohortMember;
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return fail(Status::Waiting); }
    auto& record = *scratch->continuationScheduleChild;
    record.preparedOrdinary = std::move(pending.preparedOrdinary);
    record.pendingEntry = false;
    if (pack) {
        scratch->packLeaseBorrowed = true;
        scratch->packLease = musicLeaf ? pending.musicLeaf->lease : parent.Invocation().packLease;
        scratch->packPlaybackView = musicLeaf ? pending.musicLeaf->view : parent.Invocation().packPlaybackView;
    } else if (!engine.RecordOriginalWorldNoPackPreparation(*scratch,
        {record.content.kind == harken::PlayableKindV1::Sound ? harken::ActionTargetKindV1::Sound
            : record.content.kind == harken::PlayableKindV1::Segment ? harken::ActionTargetKindV1::Segment
            : record.content.kind == harken::PlayableKindV1::Track ? harken::ActionTargetKindV1::Track
            : harken::ActionTargetKindV1::Container, 0, record.content.stableId,
            record.content.expectedProgramSemanticFingerprint}, world)) return fail(Status::Failed);
    if (end != UINT64_MAX) {
        harken::OccurrenceKey key{};
        key.arrangingInstance = parent.ownerInstance;
        key.occurrenceOrdinal = record.stableLeafOrdinal;
        key.loopIteration = record.loopIteration;
        key.clipId = record.content.stableId;
        for (const auto& node : record.properties.typedPrefix)
            if (node.clipId != VnObjectId{}) key.clipId = node.clipId;
        if (!engine.PrepareOriginalOccurrence(key, &scratch->pendingScheduleOccurrence)) return fail(Status::Waiting);
        scratch->pendingScheduleOccurrencePrepared = true;
        record.naturalClipDeadline = {scratch->pendingScheduleOccurrence,
            engine.timelineOccurrences.ScheduleEpochOf(scratch->pendingScheduleOccurrence), parent.ownerEpoch, end};
        scratch->pendingScheduleOccurrenceOwnerContext = {&engine.timelineOccurrences,
            &scratch->pendingScheduleOccurrence, &scratch->pendingScheduleOccurrencePrepared};
        scratch->pendingScheduleOccurrenceOwnerContext.observedCompletionBlockSequence = engine.mixer.BlocksRendered();
        if (!RegisterFrontierPreparedOwner(*scratch, &scratch->pendingScheduleOccurrenceOwnerContext,
                ValidatePreparedOccurrenceOwner, CommitPreparedOccurrenceOwner, CancelPreparedOccurrenceOwner)) {
            (void)CancelPreparedOccurrenceOwner(&scratch->pendingScheduleOccurrenceOwnerContext);
            return fail(Status::Waiting);
        }
    }
    harken::ActionFiringTable::PreparedChildIdentity noChild;
    VnResult failure = VN_OK;
    bool queueCapacity = false;
    auto context = MakeScheduleContinuationPreparationContext(
        engine, world, issue, noChild, failure, queueCapacity, parent, record, start);
    if (ordinaryEntry) {
        context.worldAuthority = parent.containerLoopAuthorityKind;
        context.callerSeed = parent.ordinaryChildHandoff->callerSeed;
        context.ordinaryAcceptedPost = parent.ordinaryChildHandoff->acceptedPostOrdinal;
        if (record.content.kind == harken::PlayableKindV1::Container) {
            const auto authority = pack ? harken::PlayableExecutionAuthority::Pack(parent.Invocation().packPlaybackView)
                : frozen ? harken::PlayableExecutionAuthority::Frozen(world) : harken::PlayableExecutionAuthority::Current(world);
            const harken::ContainerProgramViewV3* program = nullptr;
            const bool resolved = pack
                ? ResolveSharedContainerProgram(authority, parent.Invocation().packPlaybackView, record.content, &program)
                : ResolveSharedContainerProgram(authority, world, record.content, &program);
            harken::SelectionMemoryKeyV1 key{};
            if (resolved && program && harken::MakeSelectionMemoryResetKey(parent.Invocation().worldGeneration,
                    *program, program->memoryScope, context.emitter, &key))
                context.projectOrdinarySelection = engine.selectionMemory.Snapshot(key).pendingCount != 0;
        }
    }
    if (prepareOnly) context.entry.executionOrdinal = executionOrdinal;
    context.privateScheduleOwner = scratch;
    context.initialNativeForestOwner = scratch->initialNativeForestOwner;
    if (scratch->nativeEntryForestRoot || scratch->storage.initialVariableCut.Valid())
        context.initialForestReadCutOwner = &scratch->storage;
    context.endFrame = end;
    context.selectionEventBegin = 0x80000000u;
    std::uint32_t selectionCursor = context.selectionEventBegin + harken::kSelectionPathNodeCapacity;
    context.initialSelectionEventCursor = &selectionCursor;
    if (sharedSelectionCursor != nullptr) {
        if (*sharedSelectionCursor > UINT32_MAX - harken::kSelectionPathNodeCapacity) return fail(Status::Failed);
        context.selectionEventBegin = *sharedSelectionCursor;
        *sharedSelectionCursor += harken::kSelectionPathNodeCapacity;
        context.initialSelectionEventCursor = sharedSelectionCursor;
    }
    if (record.preparedOrdinary != nullptr) {
        scratch->storage.scheduleAggregatePlan = std::move(record.preparedOrdinary);
        context.sourceOffsetFrames = 0;
    }
    bool prepared = false;
    if (record.content.kind == harken::PlayableKindV1::Container) {
        prepared = PrepareScheduleContainerExecution(context, *scratch) &&
            PrepareScheduleContainerQueueResources(context, *scratch);
    } else if (record.content.kind == harken::PlayableKindV1::Sound) {
        ScheduleContainerPreparationOperations operations{context, engine};
        operations.activeScratch = scratch;
        prepared = PrepareContainerSingleLeaf(context, operations, scratch, context.root,
            nullptr, 0, harken::PlayableKind::Sound, false, false);
    } else prepared = PrepareMixedScheduleExecution(context, *scratch);
    if (musicLeaf) pending.musicLeaf->admissionResult = prepared ? VN_OK : failure;
    if (!prepared || scratch->row == nullptr)
        return fail(failure == VN_BACKPRESSURE || failure == VN_NO_VOICE ||
            (pending.sourceCohort != nullptr && failure == VN_NO_STREAM) ? Status::Waiting : Status::Failed);
    // A marker owns its selection at completion, and a live control acquires its
    // variable read cut at activation. Neither has a fixed onset to publish here.
    if (ordinaryEntry && parent.activeLeafInstance && !parent.frontierChildService.Valid() &&
        parent.ordinaryChildHandoff->published.empty() &&
        (scratch->row->variableControlInstance.Valid() || scratch->row->zeroWorkMarker ||
         (scratch->row->hasZeroWorkCompletion && scratch->row->scheduleAggregate &&
          scratch->row->scheduleAggregate->children.empty())))
        return fail(Status::Failed);
    if (ordinaryEntry && !scratch->row->HasFeatureArrays() && !scratch->row->PrepareFeatureArrays())
        return fail(Status::Waiting);
    auto& entry = *scratch->row;
    if (ordinaryEntry && scratch->directSelectionOwnerCount) {
        if (entry.selectionDeltaCount || scratch->directSelectionOwnerCount >= entry.selectionDeltas.size())
            return fail(Status::Failed);
        const auto first = engine.selectionMemory.Delta(scratch->directSelectionOwnerContexts[0].delta);
        entry.selectionSeedProbe = {true, context.callerSeed, context.ordinaryAcceptedPost,
            first.selectionOrdinalAfter, first.resetEpochAfter};
        entry.selectionDeltaCount = scratch->directSelectionOwnerCount;
        for (std::uint32_t i = 0; i < entry.selectionDeltaCount; ++i)
            entry.selectionDeltas[i] = scratch->directSelectionOwnerContexts[i].delta;
    }
    if (!PrepareInitialScheduleReadCuts(engine, *scratch, issue) ||
        (!scratch->initialNativeForestOwner.Valid() && !CanCommitInitialScheduleReadUses(engine, *scratch)) ||
        !PrepareInitialSourceGroups(engine, *scratch))
        return fail(Status::Waiting);
    if (end != UINT64_MAX && !BindNaturalClipDeadline(engine, entry, scratch->pendingScheduleOccurrence, end, scratch))
        return fail(Status::Failed);
    if (!VisitInitialScheduleAttempts(engine, *scratch, [&](auto& child) noexcept {
            if (!child.row || !FreezeInitialQueuePrograms(engine, *child.row)) return false;
            auto& leaf = *child.row;
            if (ordinaryEntry && leaf.schedule.runtimeProgram.program == &leaf.runtimeProgram &&
                leaf.schedule.ownerInstance == leaf.runtimeProgram.generation &&
                leaf.runtimeProgram.payloadCount == 1 && leaf.runtimeProgram.payloads &&
                leaf.runtimeProgram.payloads[0].kind == harken::TimelineEventKind::Start)
                leaf.runtimeProgram.cancelledStartGeneration = &leaf.cancelledStartGeneration;
            return true;
        })) return fail(Status::Waiting);
    if (!PreparePendingQueueCurrentStarts(engine, *scratch)) return fail(Status::Waiting);
    if (prepareOnly) return Status::Prepared;
    std::uint32_t commandCount = 0, frameCount = 0;
    bool page = false;
    if (!CollectInitialScheduleTransport(engine, *scratch, commandCount, frameCount, page) ||
        !AtomicBatchFitsCapacities(engine, commandCount)) return fail(Status::Waiting);
    if (commandCount != 0) {
        if (!ReserveVoiceCommandTransport(engine, commandCount, &scratch->directCommandReservation))
            return fail(Status::Waiting);
        scratch->directCommandsReserved = true;
        if (!PrepareVoiceCommandBatch(engine, &scratch->directCommandReservation,
                {engine.actionPlayCommandScratch.data(), commandCount})) return fail(Status::Waiting);
    }
    const auto ticket = issue.Sequence();
    if (!PrepareInitialScheduleOwners(engine, *scratch, ticket) ||
        !VisitInitialScheduleAttempts(engine, *scratch, [&](auto& child) noexcept {
            return PrepareOriginalInitialAttemptProducer(engine, child, issue, nullptr);
        }) || !PrepareScheduleChildGraphProofs(engine, *scratch) ||
        (scratch->nativeEntryForestRoot && !PrepareNativeEntrySeedDependencies(engine, *scratch, parent)) ||
        !ValidatePreparedDirectExposureOwner(&scratch->directExposureOwnerContext) ||
        !scratch->playableTreeExecutor.Validate()) return fail(Status::Waiting);
    const auto consumed = engine.logicCommits.ConsumePreparedIssue(std::move(issue));
    (void)consumed;
    const bool committed = CommitInitialPlayableAttempt(engine, *scratch, ticket, 0, true, nullptr);
    const bool ordinary = ordinaryEntry || (parent.scheduleAggregate && parent.scheduleAggregate->ordinary);
    if (!committed || (ordinary && std::exchange(engine.forceContainerLoopPostFailureForTest, false))) {
        // A failed post is terminal at its own boundary. Do not select again
        // while the already audible prefix is finishing.
        if (ordinaryEntry) parent.PreparedLoopSound().failure = harken::PlayableControlReason::StartRefused;
        return fail(Status::Failed);
    }
    if (scratch->pendingScheduleOccurrence.generation != 0 &&
        !engine.timelineOccurrences.Advance(scratch->pendingScheduleOccurrence, harken::OccurrenceStage::Active))
        return fail(Status::Failed);
    if (!engine.playableInstances.PublishPreparedLink(entry.ownerInstance)) return fail(Status::Failed);
    scratch->continuationChildRoot = entry.ownerInstance;
    scratch->continuationParentLinked = true;
    harken::Engine::NativeBackingReturnPlan transfer;
    if ((scratch->queueCurrentStartTransactions.Valid() &&
         !engine.timelinePool.CanReleasePreparedTransactionPublication(scratch->queueCurrentStartTransactions)) ||
        !CanTransferScheduleChildResponsibilities(engine, *scratch) ||
        !CanPublishInitialScheduleFrontiers(engine, *scratch) ||
        !engine.PrepareNativeBackingReturn(*scratch, &transfer) ||
        !scratch->playableTreeExecutor.CanReleasePublishedOwnership() ||
        !scratch->storage.ownerLedger.CanTransfer(scratch->storage.generation)) return fail(Status::Failed);
    if (musicEntry && pending.sourceCohort == nullptr) {
        const auto admission = musicAdmission(true);
        if (admission != Status::Published) return fail(admission);
    }
    // Prepared deferred programs retain their original horizon and remain withdrawable
    // until every recoverable check above has succeeded.
    for (auto& post : scratch->queueCurrentDeferredStarts) {
        if (!engine.timelinePlanner.CommitPreparedDeferredPlay(&post)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return Status::Failed;
        }
    }
    scratch->queueCurrentDeferredStarts.clear();
    if (scratch->queueCurrentStartTransactions.Valid() &&
        !engine.timelinePool.ReleasePreparedTransactionPublication(&scratch->queueCurrentStartTransactions)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return Status::Failed;
    }
    return PublishPendingScheduleEntry(engine, parent, pending, *scratch, commandCount);
}

bool ServiceScheduleSourceCohorts(harken::Engine& engine, harken::EnginePlayableServiceRow& parent,
    bool cancel, std::uint64_t* blockingFrame) noexcept {
    if (parent.scheduleAggregate == nullptr) return true;
    cancel = cancel || parent.phase == harken::EnginePlayableStartPhase::Cancelling ||
        parent.pendingCancellationIntent != 0 ||
        parent.controlLifecycle == harken::PlayableControlLifecycle::FailingSourceActive ||
        parent.controlLifecycle == harken::PlayableControlLifecycle::FailingAudibleRetiring;
    bool retired = true;
    const auto completed = engine.mixer.BlocksRendered();
    const auto block = static_cast<std::uint64_t>(engine.config.blockFrames);
    const auto nextAudioFrame = block == 0 || completed >= UINT64_MAX / block ? UINT64_MAX :
        (completed + 1u) * block;
    const auto safeFirst = std::max(engine.timelinePool.PublishCutoffFrame(), nextAudioFrame);
    for (std::size_t cohortIndex = 0; cohortIndex < parent.scheduleAggregate->sourceCohorts.size(); ++cohortIndex) {
        auto& cohort = *parent.scheduleAggregate->sourceCohorts[cohortIndex];
        if (cohort.retired) continue;
        const bool identity = engine.ResolvePlayableService(cohort.owner) == &parent &&
            cohort.retention != nullptr && cohort.retention->service.Valid() &&
            parent.partition.slot == cohort.partition.slot && parent.partition.generation == cohort.partition.generation &&
            cohort.transport == engine.timelinePool.Epoch() &&
            engine.variables.CurrentPlayableWorld().generation == parent.Invocation().worldGeneration;
        if (cancel || !identity) { cohort.cancelling = true; }
        if (!identity) cohort.failure = harken::PlayableControlReason::ContentRevision;
        if (!cohort.cancelling && parent.pendingDirectStartBinding) { retired = false; continue; }
        if (!cohort.cancelling && parent.scheduleSourceSyncOwner.Valid() && !cohort.published &&
            engine.scheduleSourceServicePhase != harken::EngineScheduleSourceServicePhase::Publishing) {
            retired = false;
            continue;
        }
        if (!cohort.cancelling && !cohort.published && !cohort.sealed) {
            if (cohort.onsetOffset > UINT64_MAX - parent.startFrame) { cohort.cancelling = true; }
            else cohort.onset = parent.startFrame + cohort.onsetOffset;
            if (cohort.onset < safeFirst) {
                cohort.cancelling = true;
                cohort.failure = harken::PlayableControlReason::StartRefused;
            }
            bool ready = !cohort.cancelling;
            for (const auto& member : cohort.children) {
                auto* child = member.child;
                if (cohort.cancelling) break;
                auto* immediateParent = engine.ResolvePlayableService(member.parent);
                if (immediateParent == nullptr) {
                    cohort.cancelling = true;
                    cohort.failure = harken::PlayableControlReason::ContentRevision;
                    break;
                }
                if (child->content.kind != harken::PlayableKindV1::Sound) {
                    const auto earliest = QueueEarliestContinuationFrame(engine);
                    ready &= child->pendingEntry && block != 0 && earliest <= UINT64_MAX - block &&
                        cohort.onset >= earliest && cohort.onset < earliest + block;
                    continue;
                }
                if (child->pendingEntry) {
                    const auto status = PreparePendingScheduleVariableEntry(engine, *immediateParent, *child);
                    if (status == PendingScheduleEntryStatus::Failed) {
                        cohort.cancelling = true;
                        cohort.failure = harken::PlayableControlReason::StartRefused;
                    }
                    ready &= status == PendingScheduleEntryStatus::Published;
                }
                auto* service = engine.ResolvePlayableService(child->service);
                if (service == nullptr) { ready = false; continue; }
                if (service->zeroWorkMarker) continue;
                auto* source = service->scheduleCohortSource;
                harken::TimelineArmObservation arm{};
                harken::EngineTimelineVoiceInstallIdentity installation{};
                if (source == nullptr || source->retention == nullptr || !source->retention->service.Valid() ||
                    source->sourceIdentity != service->renderHandle ||
                    !engine.originalSourceSubmissions.IsOriginalSourceLifetimePinFor(source->source, source->arm) ||
                    !engine.voices.IsOriginalSourceBodyLifetimePinFor(source->body, source->arm, source->sourceIdentity) ||
                    !engine.timelineArms.Observe(source->arm, &arm) ||
                    !engine.CaptureTimelineVoiceInstallIdentity(source->sourceIdentity, &installation) ||
                    !harken::Engine::SameOriginalSingleArm(installation.startArm, source->arm) ||
                    installation.onsetFrame != cohort.onset) {
                    cohort.cancelling = true;
                    cohort.failure = harken::PlayableControlReason::StartRefused;
                    break;
                }
                const auto media = engine.CapturedTimelineStreamStartStatus(installation);
                if (media == harken::VariableReadCutStatus::Failed ||
                    (arm.state != harken::ArmState::PendingApply && arm.state != harken::ArmState::Armed)) {
                    cohort.cancelling = true;
                    cohort.failure = harken::PlayableControlReason::StartRefused;
                    break;
                }
                ready &= arm.state == harken::ArmState::Armed && arm.armedCompletionSequence != 0 &&
                    arm.armedCompletionSequence <= completed && media == harken::VariableReadCutStatus::Applied;
            }
            bool covered = true;
            if (parent.scheduleSourceSyncOwner.Valid() && !cohort.cancelling) {
                const auto lead = std::max<std::uint64_t>(1u, engine.timelinePool.PublishLeadQuanta());
                const auto observed = engine.scheduleSourceObservedAudioSequence;
                const auto maximum = UINT64_MAX;
                const bool finite = block != 0 && lead < maximum && observed < maximum - lead &&
                    observed + 1u + lead <= maximum / block;
                const auto limit = finite ? std::max((observed + 1u + lead) * block,
                    engine.timelinePool.PublishCutoffFrame()) : 0;
                covered = finite && cohort.onset < limit;
            }
            if (ready && covered && cohort.onset < engine.timelinePool.WindowEndFrame())
                (void)SealScheduleSourceCohort(engine, parent, cohort);
            // A sub-block Source cannot hold back the whole Page once its next audio consumer is due.
            if (covered && !cohort.published && !cohort.cancelling && !cohort.sealed &&
                (block == 0 || cohort.onset / block * block <= nextAudioFrame)) {
                cohort.cancelling = true;
                cohort.failure = harken::PlayableControlReason::StartRefused;
            }
            if (!cohort.published && !cohort.cancelling && !cohort.sealed && blockingFrame != nullptr)
                *blockingFrame = std::min(*blockingFrame, cohort.onset);
        }
        if (cohort.published && !cohort.bindingsReleased) {
            auto* activation = engine.decisions.ResolveFrontierActivation(cohort.decision);
            if (activation == nullptr) { engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); retired = false; continue; }
            if (cohort.cancelling)
                (void)activation->Cancel(cohort.descriptor.entry, harken::AudioSliceInvalidateReason::Cancel);
            harken::FrontierActivationReceipt receipt{};
            if (activation->Read(cohort.descriptor.entry, completed, &receipt) == harken::FrontierReceiptRead::Ready) {
                if (receipt.outcome == harken::FrontierReceiptOutcome::DefinitivelyNotApplied) {
                    cohort.cancelling = true;
                    cohort.failure = harken::PlayableControlReason::StartRefused;
                    for (const auto& side : cohort.sides) (void)engine.decisions.Invalidate(side->decision);
                    (void)engine.decisions.Invalidate(cohort.decision);
                }
                (void)DetachScheduleSourceCohort(engine, cohort, completed);
            }
        }
        if (cohort.cancelling) {
            if (!CancelScheduleSourceNativeAttempts(engine, cohort)) { retired = false; continue; }
            if (!cohort.published && !RollbackScheduleSourceCohortPages(engine, cohort)) { retired = false; continue; }
            for (const auto& member : cohort.children) {
                auto* child = member.child;
                if (child->reason == harken::PlayableControlReason::None)
                    child->reason = cohort.failure == harken::PlayableControlReason::None
                        ? harken::PlayableControlReason::StopRequested : cohort.failure;
                if (cohort.failure == harken::PlayableControlReason::StartRefused)
                    child->sourceCohortFailureOwner = cohort.owner;
                if (auto* service = engine.ResolvePlayableService(child->service)) {
                    if (service->phase != harken::EnginePlayableStartPhase::Cancelling) {
                        (void)harken::StopPlayable(engine, service->ownerInstance, 0);
                        service->controlReason = child->reason;
                        service->sourceCohortFailureOwner = child->sourceCohortFailureOwner;
                    }
                }
            }
        }
        bool sourcesReturned = true;
        for (auto& side : cohort.sides) for (auto& source : side->sources) {
            if (source.arm.Valid()) (void)engine.ReturnScheduleCohortSourceAfterPhysicalRelease(source.arm);
            sourcesReturned &= !source.source.Valid() && !source.body.Valid();
            if (!source.source.Valid() && !source.body.Valid() && source.retention != nullptr)
                source.retention->service.Return();
        }
        if (!cohort.bindingsReleased || !sourcesReturned) { retired = false; continue; }
        const auto returnDecision = [&](harken::PreparedDecisionReservation& prepared,
            harken::OriginalDecisionLifetimePin& original, harken::DecisionToken& decision, harken::ArmGroupToken& group) {
            if (!decision.Valid()) return true;
            if (group.Valid()) {
                harken::ArmGroupSnapshot captured{};
                if (!engine.armGroups.Capture(group, &captured)) return false;
                if (prepared.Valid()) {
                    if (!cohort.published && captured.ackedCount == 0 && captured.tombstonedCount == 0) {
                        if (!engine.armGroups.CancelBeforePublication(group)) return false;
                    } else if ((captured.state != harken::ArmGroupState::Retiring && !engine.armGroups.BeginRetire(group)) ||
                        !engine.armGroups.Reclaim(group, completed)) return false;
                    group = {};
                } else if (captured.state != harken::ArmGroupState::Retiring &&
                    !engine.armGroups.BeginRetire(group)) return false;
            }
            if (prepared.Valid()) {
                if (!engine.decisions.CancelPreparedReservation(&prepared, &original)) return false;
            } else {
                if (engine.originalSingleDecisionBaselines[decision.slot].Valid()) return false;
                engine.originalSingleDecisionBaselines[decision.slot] = std::move(original);
                harken::DecisionCommittedSnapshot committed{};
                const bool cancelled = !engine.decisions.CaptureCommitted(decision, &committed);
                if (!TransferDecisionRetirement(engine, decision, cancelled, group)) {
                    original = std::move(engine.originalSingleDecisionBaselines[decision.slot]);
                    return false;
                }
                group = {};
            }
            decision = {};
            return true;
        };
        bool returned = true;
        for (auto& side : cohort.sides)
            returned = returnDecision(side->prepared, side->original, side->decision, side->arms) && returned;
        if (returned) returned = returnDecision(cohort.prepared, cohort.original, cohort.decision, cohort.arms);
        if (returned) {
            bool membersReleased = true;
            for (const auto& member : cohort.children) {
                const auto* child = member.child;
                const bool unmaterializedCancellation = child != nullptr && cohort.cancelling &&
                    child->pendingEntry && !child->service.Valid();
                if (child == nullptr || (!unmaterializedCancellation &&
                        (child->pendingEntry || !child->logicalComplete || !child->resourcesReleased)) ||
                    !child->naturalClipDeadline.Empty() ||
                    !child->sourceExits.empty() || !child->QueueCompletionReleased()) {
                    membersReleased = false;
                    continue;
                }
                if (const auto* service = engine.ResolvePlayableService(child->service))
                    membersReleased &= service->scheduleCohortSource == nullptr;
                for (const auto& attempt : engine.actionPlayScratch) {
                    membersReleased &= attempt.pendingScheduleChild != child;
                    if (attempt.storage.scheduleChildren != nullptr)
                        for (const auto& original : attempt.storage.scheduleChildren->owners)
                            membersReleased &= original.record != child;
                }
            }
            if (!membersReleased) { retired = false; continue; }
            for (auto& member : cohort.children) {
                if (member.child != nullptr && member.child->sourceCohort == &cohort) {
                    member.child->sourceCohort = nullptr;
                    member.child->sourceCohortSide = UINT32_MAX;
                    member.child->sourceCohortMember = UINT16_MAX;
                }
                member.child = nullptr;
                if (member.retention != nullptr) member.retention->service.Return();
            }
            cohort.children.clear();
            for (auto& side : cohort.sides) side->children.clear();
            cohort.retention->service.Return();
            cohort.retired = true;
        } else retired = false;
    }
    std::erase_if(parent.scheduleAggregate->sourceCohorts,
        [](const auto& cohort) { return cohort->retired; });
    return retired;
}

// A seek prepares all of its leaves under one control issue. The old tree
// remains playable until every replacement has a render, queue space and an
// immutable audio descriptor. Nothing on this path waits for a decoder.
VnResult PublishMusicReplacement(harken::Engine& engine,
    const std::vector<harken::EngineMusicTree*>& trees,
    std::span<const harken::music::MusicAudioStop> stops, std::uint64_t at) noexcept {
    using Status = PendingScheduleEntryStatus;
    harken::LogicCommitCoordinator::PreparedIssue issue;
    harken::EngineActionPlayScratch* commandOwner = nullptr;
    std::uint32_t commandCount = 0, frameCount = 0;
    harken::music::MusicAudioPublication publication;
    std::vector<harken::music::MusicAudioOperation*> incoming;
    std::vector<harken::EngineFrontierAttemptToken> attempts;
    const auto rollback = [&](VnResult result = VN_BACKPRESSURE) noexcept {
        if (commandOwner && commandOwner->directCommandsReserved) {
            if ((engine.preparedVoiceCommandBatchProof.Valid() &&
                    !engine.commands.PreparedBatchMatches(engine.preparedVoiceCommandBatchProof,
                        &commandOwner->directCommandReservation, commandCount)) ||
                !engine.commands.CancelReservedBatchExact(&commandOwner->directCommandReservation)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            } else {
                engine.preparedVoiceCommandBatchProof.Release();
                commandOwner->directCommandsReserved = false;
            }
        }
        for (auto it = attempts.rbegin(); it != attempts.rend(); ++it) {
            if (!it->Valid()) continue;
            auto* a = FindFrontierAttempt(engine, *it);
            if (a && a->storage.phase != harken::EngineFrontierAttemptPhase::Free)
                (void)ReleaseImmediateActionPlay(engine, a, nullptr);
        }
        return engine.runtimeRecreateRequired ? VN_DEVICE_ERROR : result;
    };
    try {
        auto& audio = engine.voices.MusicAudio();
        std::size_t count = 0;
        for (auto* tree : trees) count += tree->leaves.size();
        if (count >= UINT32_MAX ||
            engine.logicCommits.PrepareIssue(&issue) != harken::LogicCommitCoordinator::IssueStatus::Issued)
            return VN_BACKPRESSURE;
        attempts.reserve(count);
        std::uint32_t ordinal = 0, cursor = 0x80000000u;
        bool page = false;
        for (auto* tree : trees) {
            auto* parent = engine.ResolvePlayableService(tree->service);
            if (!parent) return rollback(VN_STALE_HANDLE);
            for (auto& leaf : tree->leaves) {
                auto* a = AcquireFrontierAttempt(engine, &attempts.emplace_back(), true, false);
                if (!a) return rollback();
                const auto prepared = PreparePendingScheduleVariableEntry(engine, *parent, *leaf->child, &issue,
                    a, true, ++ordinal, &cursor);
                if (prepared != Status::Prepared || !leaf->binding.render ||
                    !CollectInitialScheduleTransport(engine, *a, commandCount, frameCount, page))
                    return rollback(prepared == Status::Failed ? VN_BAD_PACK : VN_BACKPRESSURE);
                if (!commandOwner) commandOwner = a;
            }
            const auto result = StageMusicOperations(*tree, tree->base, incoming);
            if (result != VN_OK) return rollback(result);
        }
        const auto result = audio.PreparePublish(incoming, publication, stops);
        if (result != VN_OK) return rollback(result);
        if (!AtomicBatchFitsCapacities(engine, commandCount)) return rollback();
        if (commandCount) {
            if (!commandOwner || !ReserveVoiceCommandTransport(engine, commandCount, &commandOwner->directCommandReservation))
                return rollback();
            commandOwner->directCommandsReserved = true;
            if (!PrepareVoiceCommandBatch(engine, &commandOwner->directCommandReservation,
                    {engine.actionPlayCommandScratch.data(), commandCount})) return rollback();
        }
        const auto sequence = issue.Sequence();
        for (const auto token : attempts) {
            auto* a = FindFrontierAttempt(engine, token);
            if (!a || !PrepareInitialScheduleOwners(engine, *a, sequence) ||
                !VisitInitialScheduleAttempts(engine, *a, [&](auto& child) noexcept {
                    return PrepareOriginalInitialAttemptProducer(engine, child, issue, nullptr);
                }) || !PrepareScheduleChildGraphProofs(engine, *a) ||
                !ValidatePreparedDirectExposureOwner(&a->directExposureOwnerContext) ||
                !a->playableTreeExecutor.Validate()) return rollback();
        }
        (void)engine.logicCommits.ConsumePreparedIssue(std::move(issue));
        for (const auto token : attempts) {
            auto* a = FindFrontierAttempt(engine, token);
            if (!a || !CommitInitialPlayableAttempt(engine, *a, sequence, 0, true, nullptr) ||
                !engine.playableInstances.PublishPreparedLink(a->row->ownerInstance)) return rollback();
            a->continuationChildRoot = a->row->ownerInstance;
            a->continuationParentLinked = true;
            harken::Engine::NativeBackingReturnPlan transfer;
            if (a->queueCurrentStartTransactions.Valid() || !a->queueCurrentDeferredStarts.empty() ||
                !CanTransferScheduleChildResponsibilities(engine, *a) ||
                !CanPublishInitialScheduleFrontiers(engine, *a) ||
                !engine.PrepareNativeBackingReturn(*a, &transfer) ||
                !a->playableTreeExecutor.CanReleasePublishedOwnership() ||
                !a->storage.ownerLedger.CanTransfer(a->storage.generation)) return rollback();
        }
        const auto fresh = engine.mixer.BlocksRendered();
        if (at < engine.timelinePool.PublishCutoffFrame() || at / engine.config.blockFrames <= fresh ||
            !audio.IsCurrent(publication)) return rollback();
        audio.Commit(std::move(publication));
        if (commandCount) {
            PublishVoiceCommandBatch(engine, &commandOwner->directCommandReservation,
                {engine.actionPlayCommandScratch.data(), commandCount});
            commandOwner->directCommandsReserved = false;
        }
        for (const auto token : attempts) {
            auto* a = FindFrontierAttempt(engine, token);
            auto* parent = a ? engine.ResolvePlayableService(a->continuationService) : nullptr;
            if (!parent || !a->pendingScheduleChild ||
                PublishPendingScheduleEntry(engine, *parent, *a->pendingScheduleChild, *a, 0) != Status::Published) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return VN_DEVICE_ERROR;
            }
        }
        return VN_OK;
    } catch (...) {
        harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return rollback(VN_OUT_OF_MEMORY);
    }
}

} // namespace harken_api
