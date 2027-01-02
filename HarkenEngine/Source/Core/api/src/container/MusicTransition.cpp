#include "MusicTransition.h"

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
#include "../action/ActionPublication.h"
#include "../action/ActionSelection.h"
#include "../action/ActionStop.h"
#include "../action/EntryOwnership.h"
#include "../action/GuardedVoiceStop.h"
#include "../action/ImmediatePlan.h"
#include "../control/VoiceControl.h"
#include "../playback/ChildHandoff.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/InitialAttempts.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/PreparationContracts.h"
#include "../playback/ServicePreparation.h"
#include "../playback/SharedStart.h"
#include "../playback/StartPublication.h"
#include "../playback/VoiceInstallPlan.h"
#include "../playback/VoicePublication.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializedSchedule.h"
#include "../schedule/NativeTransition.h"
#include "CompositeSelection.h"
#include "ContainerEntry.h"
#include "ContainerSelection.h"
#include "FrontierPath.h"
#include "MusicCandidate.h"
#include "MusicPlayback.h"
#include "NestedVariableFrontier.h"
#include "OrdinarySuccessor.h"
#include "PreparationContext.h"
#include "QueueContinuation.h"
#include "QueuePreparation.h"
#include "QueueResources.h"
#include "QueueResourcesVisit.h"
#include "SingleLeafPreparation.h"
#include "TrackPlayback.h"
#include "TraversalPlan.h"
#include "VariableControlPlayback.h"

#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/media/PackLogicImage.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <new>
#include <tuple>
#include <utility>
#include <vector>

using namespace harken_api;

namespace harken_api {

bool PrepareNativeScheduleTransition(harken::Engine& engine,
    harken::EnginePlayableServiceRow& parent, const harken::ContainerProgramViewV3& program,
    const harken::ContainerChildProgramViewV2& desired, std::uint32_t ordinal,
    std::uint32_t firstMember, std::uint64_t startFrame, harken::DecisionToken decision, bool fromEntry,
    const harken::TimelineEventPayload* targetFade,
    MaterializedScheduleSet* schedule, NativeScheduleTransitionPreparation& native,
    bool* deferSelectedControl) noexcept {
    native.engine = &engine;
    if (!native.HasPreparationAuthority() || !decision.Valid() ||
        native.scratch != nullptr || (!parent.variableControlInstance.Valid() && !parent.queueMode)) return false;
    // Out-of-window candidates never need installation receipts or their owners.
    native.installed.emplace();
    const bool nativeQueue = parent.queueMode && !parent.variableControlInstance.Valid();
    native.engine = &engine;
    native.parent = &parent;
    native.scratch = AcquireFrontierAttempt(engine, &native.attempt, true);
    if (native.scratch == nullptr) return false;
    auto& scratch = *native.scratch;
    scratch.directExecution = true;
    scratch.continuationExecution = true;
    scratch.initialForestPublication = true;
    scratch.initialExternalAdmission = {decision};
    scratch.continuationScheduleAttempt = native.attempt;
    scratch.continuationService = PlayableServiceReference(parent);
    scratch.continuationPartition = parent.partition;
    scratch.continuationTransportEpoch = engine.timelinePool.Epoch();
    scratch.continuationOrder = {startFrame, native.Sequence(), 0, 0, 0, 20, 0};
    if (!engine.containerPlayback.Capture(parent.ownerInstance, &scratch.continuationParentSnapshot) ||
        !scratch.continuationParentSnapshot.live ||
        scratch.continuationParentSnapshot.expectedScheduleEpoch != parent.ownerEpoch) return false;
    scratch.directExposureOwnerContext = {&engine, &scratch};
    if (!RegisterFrontierPreparedOwner(scratch, &scratch.directExposureOwnerContext,
            ValidatePreparedDirectExposureOwner, CommitPreparedDirectExposureOwner,
            CancelPreparedDirectExposureOwner)) return false;
    const bool currentAuthority = nativeQueue ? parent.queueWorldUsesCurrentAuthority : parent.variableControlWorldUsesCurrentAuthority;
    const auto world = currentAuthority ? engine.variables.CurrentPlayableWorld()
        : nativeQueue ? parent.QueueWorld() : parent.VariableControlWorld();
    const bool pack = !currentAuthority && parent.Invocation().packLease.leaseToken != 0;
    if (pack) {
        scratch.packLeaseBorrowed = true;
        scratch.packLease = parent.Invocation().packLease;
        scratch.packPlaybackView = parent.Invocation().packPlaybackView;
    } else if (!engine.RecordOriginalWorldNoPackPreparation(scratch,
        {desired.playable.kind == harken::PlayableKindV1::Track ? harken::ActionTargetKindV1::Track
            : desired.playable.kind == harken::PlayableKindV1::Container ? harken::ActionTargetKindV1::Container
            : desired.playable.kind == harken::PlayableKindV1::Segment ? harken::ActionTargetKindV1::Segment
            : harken::ActionTargetKindV1::Sound, 0, desired.playable.stableId,
            desired.playable.expectedProgramSemanticFingerprint}, world)) return false;
    try {
        if (parent.scheduleVariableChildren == nullptr)
            parent.scheduleVariableChildren = std::make_unique<std::vector<harken::EngineScheduleAggregateChild>>();
        parent.scheduleVariableChildren->reserve(parent.scheduleVariableChildren->size() + 1u);
        scratch.continuationScheduleChild = std::make_unique<harken::EngineScheduleAggregateChild>();
        auto& record = *scratch.continuationScheduleChild;
        record.content = desired.playable;
        record.musicFromEntry = fromEntry;
        if (!nativeQueue) record.variableControlSide = harken::VariableControlSide::Discrete;
        record.stableLeafOrdinal = ordinal;
        auto& prefix = record.properties;
        if (nativeQueue) {
            if (parent.scheduleTerminalChild == nullptr) return false;
            prefix = parent.scheduleTerminalChild->properties;
            if (prefix.ordinals.empty() || prefix.ordinals.size() != prefix.trackIds.size() ||
                prefix.ordinals.size() != prefix.typedPrefix.size() ||
                prefix.typedPrefix.back().objectId != program.containerStableId) return false;
            prefix.ordinals.back() = ordinal;
            prefix.typedPrefix.back() = MakeContainerSelectionPathNode(program.containerStableId, ordinal);
        } else {
        const bool inherited = parent.VariableControlPropertyRoot().stableId != VnObjectId{};
        prefix.propertyRoot = inherited ? parent.VariableControlPropertyRoot() : parent.root;
        const auto count = inherited ? parent.selectionCount : 0u;
        if (count >= harken::kSelectionPathNodeCapacity || count > parent.selectionPath.size()) return false;
        for (std::uint32_t index = 0; index < count; ++index) {
            prefix.ordinals.push_back(parent.selectedChildOrdinals[index]);
            prefix.trackIds.push_back(parent.selectionPath[index].trackId);
            prefix.typedPrefix.push_back(parent.selectionPath[index]);
        }
        prefix.ordinals.push_back(ordinal);
        prefix.trackIds.push_back({});
        prefix.typedPrefix.push_back(MakeContainerSelectionPathNode(program.containerStableId, ordinal));
        }
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
    auto& record = *scratch.continuationScheduleChild;
    if (!CaptureScheduleTargetFade(record, targetFade)) return false;
    harken::ActionFiringTable::PreparedChildIdentity noChild;
    VnResult failure = VN_OK;
    bool queueCapacity = false;
    auto context = MakeScheduleContinuationPreparationContext(
        engine, world, native.Issue(), native.borrowedChild != nullptr ? *native.borrowedChild : noChild,
        failure, queueCapacity, parent, record, startFrame);
    if (native.Borrowed()) context.entry.executionOrdinal = native.readExecutionOrdinal;
    context.materializationSequence = native.Sequence();
    context.materializingDeferred = native.borrowedChild != nullptr || native.borrowedReset.Valid();
    context.claimedResetOrder = native.borrowedReset;
    context.deferredParentFiring = native.deferredParent;
    context.privateScheduleOwner = &scratch;
    context.deferSelectedControl = deferSelectedControl;
    context.initialForestReadCutOwner = &scratch.storage;
    context.initialAdmissionGroup = harken::ParentAudioGroupRef{decision};
    auto memberCursor = firstMember;
    context.initialAdmissionMemberCursor = &memberCursor;
    std::uint64_t duration = UINT64_MAX;
    const auto clip = LimitInheritedNaturalClipDuration(engine, &parent, parent.ownerInstance, startFrame, &duration);
    if (clip == harken::NaturalClipStartStatus::Invalid || clip == harken::NaturalClipStartStatus::Ended) return false;
    if (duration != UINT64_MAX) {
        if (duration > UINT64_MAX - startFrame) return false;
        context.endFrame = startFrame + duration;
    }
    std::uint32_t localSelectionCursor = 0;
    auto& selectionCursor = native.selectionEventCursor != nullptr ? *native.selectionEventCursor : localSelectionCursor;
    if (native.selectionEventCursor != nullptr) context.initialSelectionEventCursor = &selectionCursor;
    if (desired.playable.kind == harken::PlayableKindV1::Container || desired.playable.kind == harken::PlayableKindV1::Sound) {
        // Keep the invocation seed when a natural queue handoff moves
        // between advance preparation and a signal-driven start.
        if (!nativeQueue || program.transitionProgramIndex != UINT32_MAX) context.callerSeed = native.Sequence();
        context.selectionEventBegin = selectionCursor;
        selectionCursor += harken::kSelectionPathNodeCapacity;
        context.initialSelectionEventCursor = &selectionCursor;
    }
    bool prepared = false;
    if (desired.playable.kind == harken::PlayableKindV1::Container) {
        prepared = PrepareScheduleContainerExecution(context, scratch) && PrepareScheduleContainerQueueResources(context, scratch);
    } else if (desired.playable.kind == harken::PlayableKindV1::Sound) {
        ScheduleContainerPreparationOperations operations{context, engine};
        operations.activeScratch = &scratch;
        prepared = PrepareContainerSingleLeaf(context, operations, &scratch, context.root,
            nullptr, 0, harken::PlayableKind::Sound, false, false);
    } else prepared = PrepareMixedScheduleExecution(context, scratch);
    if (!prepared || scratch.row == nullptr) return false;
    const bool collected = VisitInitialScheduleAttempts(engine, scratch, [&](auto& attempt) noexcept {
        if (attempt.row == nullptr || attempt.variableControl ||
            !SameCanonicalDecision(attempt.initialExternalAdmission.decision, decision) ||
            attempt.row->pendingImmediateEntry || !FreezeInitialQueuePrograms(engine, *attempt.row)) return false;
        for (std::uint32_t index = 0; index < attempt.voiceStartCount; ++index) {
            const auto& voice = attempt.voiceStarts[index];
            harken::TimelineArmObservation arm{};
            if (native.count >= native.members.size() || !voice.prepared ||
                !engine.timelineArms.Observe(voice.arm, &arm) ||
                arm.parentGroup.decision.slot != decision.slot || arm.parentGroup.decision.generation != decision.generation ||
                arm.memberIndex != firstMember + native.count) return false;
            const auto* source = engine.sourceTerminals.Resolve(voice.sourceTerminal);
            auto* resource = source == nullptr ? nullptr : engine.ResolveSourceResourceOwner(source->resourceOwner);
            if (resource == nullptr) return false;
            const harken::EnginePlayableMemberRecord* found = nullptr;
            std::uint32_t offset = 0;
            for (; offset < resource->members.size(); ++offset) {
                const auto* candidate = engine.FindPlayableMember(*resource, offset);
                if (candidate != nullptr && candidate->render == voice.renderHandle &&
                    harken::Engine::SameOriginalSingleArm(candidate->arm, voice.arm)) { found = candidate; break; }
            }
            if (found == nullptr || found->startFrame < startFrame || found->completion.leafInstance == 0 ||
                found->completion.leafEpoch == 0 || voice.commandCount > UINT32_MAX - native.commands) return false;
            const auto member = native.count++;
            native.members[member] = {PlayableServiceReference(*resource), resource->partition.generation, offset,
                found->completion.leafInstance, found->completion.leafEpoch, ordinal};
            (*native.installed)[member] = {found->monitorSelection, VN_OK, found->render, found->completion.source,
                found->release, found->arm, found->postSourceTailFrames};
            if (schedule) {
                auto& leaf = schedule->leaves[member];
                leaf = {};
                leaf.leaf = found->leaf;
                leaf.startOffsetFrames = found->startFrame - startFrame;
            }
            // Queue roots attach their current occurrence after single-leaf
            // freezing. Preserve that original occurrence on the common Start.
            const auto& mirror = attempt.row->schedule;
            const auto* original = harken::Engine::SameOriginalSingleArm(mirror.armToken, voice.arm)
                ? &mirror : ResolveInitialMemberProgram(engine, resource->scheduleStorageBase + offset);
            if (original != nullptr && harken::Engine::SameOriginalSingleArm(original->armToken, voice.arm))
                native.occurrences[member] = original->occurrence;
        }
        return true;
    });
    if (!collected || memberCursor != firstMember + native.count) return false;
    // A borrowed Action preparation already owns the global transport scratch.
    // Collect this target's real commands without changing that outer batch.
    const auto append = [&](const harken::CommandRecord& command) noexcept {
        if (native.preparedCommands.size() >= engine.actionPlayCommandScratch.size()) return false;
        try { native.preparedCommands.push_back(command); }
        catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
        return true;
    };
    if (!VisitInitialScheduleAttempts(engine, scratch, [&](auto& attempt) noexcept {
        for (std::uint32_t i = 0; i < attempt.voiceStartCount; ++i) {
            const auto& voice = attempt.voiceStarts[i];
            if (!harken::ValidatePreparedTimelineVoiceStartRoutingV1(engine, voice)) return false;
            for (std::uint32_t c = 0; c < voice.commandCount; ++c)
                if (!append(voice.commands[c])) return false;
        }
        return VisitPreparedQueueFutureCommands(engine, attempt, append);
    })) return false;
    native.commands = static_cast<std::uint32_t>(native.preparedCommands.size());
    if (schedule) {
        schedule->leafCount = native.count;
        schedule->hasZeroWorkCompletion = scratch.row->hasZeroWorkCompletion;
        schedule->zeroWorkCompletionOffsetFrames = schedule->hasZeroWorkCompletion
            ? scratch.row->zeroWorkCompletionFrame - startFrame : 0;
    }
    if (!native.Borrowed() && scratch.storage.initialVariableCut.Valid() &&
        (!engine.variables.PrepareActionReadCutSources(engine, scratch.storage.initialVariableCut, native.Issue()) ||
         engine.variables.PublishReadCut(scratch.storage.initialVariableCut, startFrame) ==
            harken::VariableReadCutStatus::Failed)) return false;
    return true;
}

bool CommitNativeScheduleTransition(NativeScheduleTransitionPreparation& native,
    harken::LogicCommitSequence sequence) noexcept {
    if (native.engine == nullptr || native.scratch == nullptr || native.parent == nullptr ||
        !native.HasPreparationAuthority() || native.Sequence() != sequence) return false;
    auto& engine = *native.engine;
    auto& scratch = *native.scratch;
    if (native.Borrowed() && scratch.storage.initialVariableCut.Valid() &&
        (!(native.borrowedReset.Valid()
            ? engine.variables.PrepareReadCutSources(engine, scratch.storage.initialVariableCut)
            : native.borrowedChild != nullptr
            ? engine.variables.PrepareActionReadCutSources(engine, scratch.storage.initialVariableCut, *native.borrowedChild)
            : engine.variables.PrepareActionReadCutSources(engine, scratch.storage.initialVariableCut, native.Issue())) ||
         engine.variables.PublishReadCut(scratch.storage.initialVariableCut, scratch.continuationOrder.executeFrame) ==
            harken::VariableReadCutStatus::Failed)) return false;
    if (!PrepareInitialScheduleOwners(engine, scratch, sequence) ||
        !VisitInitialScheduleAttempts(engine, scratch, [&](auto& attempt) noexcept {
            return native.borrowedChild != nullptr || native.borrowedReset.Valid()
                ? PrepareInitialAttemptProducer(engine, attempt, sequence, nullptr, nullptr)
                : PrepareOriginalInitialAttemptProducer(engine, attempt, native.Issue(), nullptr);
        }) || !PrepareScheduleChildGraphProofs(engine, scratch) ||
        !scratch.playableTreeExecutor.Validate()) return false;
    if (!native.Borrowed()) {
        auto consumed = engine.logicCommits.ConsumePreparedIssue(std::move(native.issue));
        (void)consumed;
    }
    if (!CommitInitialPlayableAttempt(engine, scratch, sequence, 0, true, nullptr)) return false;
    // The executor commits its external root without publishing that root's
    // parent link. This private continuation owns the link until publication.
    if (!engine.playableInstances.PublishPreparedLink(scratch.row->ownerInstance)) return false;
    scratch.continuationChildRoot = scratch.row->ownerInstance;
    scratch.continuationParentLinked = true;
    return CanTransferScheduleChildResponsibilities(engine, scratch) &&
        CanTransferFrontierQueueResponsibilities(engine, scratch) &&
        CanCommitQueueScheduleReadUses(engine, scratch) &&
        (!scratch.storage.initialVariableCut.Valid() ||
         engine.variables.CanTransferReadCutToTimelineUses(scratch.storage.initialVariableCut)) &&
        engine.PrepareNativeBackingReturn(scratch, &native.backing) &&
        scratch.playableTreeExecutor.CanReleasePublishedOwnership() &&
        scratch.storage.ownerLedger.CanTransfer(scratch.storage.generation);
}

bool CanPublishNativeScheduleTransition(NativeScheduleTransitionPreparation& native) noexcept {
    if (native.engine == nullptr || native.scratch == nullptr || native.parent == nullptr || native.published) return false;
    auto& engine = *native.engine;
    auto& scratch = *native.scratch;
    auto& parent = *native.parent;
    if (scratch.storage.phase != harken::EngineFrontierAttemptPhase::PrivateCommitted ||
        !scratch.continuationParentLinked || scratch.row == nullptr ||
        scratch.continuationChildRoot != scratch.row->ownerInstance ||
        scratch.continuationScheduleChild == nullptr || parent.scheduleVariableChildren == nullptr ||
        parent.scheduleVariableChildren->size() >= parent.scheduleVariableChildren->capacity()) return false;
    if (FindFrontierAttempt(engine, native.attempt) != &scratch ||
        engine.ResolvePlayableService(scratch.continuationService) != &parent ||
        !CanTransferScheduleChildResponsibilities(engine, scratch) ||
        !CanCommitQueueScheduleReadUses(engine, scratch) ||
        (scratch.storage.initialVariableCut.Valid() &&
         !engine.variables.CanTransferReadCutToTimelineUses(scratch.storage.initialVariableCut))) return false;
    if (!native.publicationPrepared && !native.Borrowed() &&
        !PrepareMusicSelectionPublication(engine, scratch)) return false;
    const bool ready = VisitInitialScheduleAttempts(engine, scratch, [&](auto& attempt) noexcept {
        harken::Engine::NativeBackingReturnPlan backing;
        if (attempt.row == nullptr || attempt.variableControl ||
            attempt.row->pendingImmediateEntry || attempt.packLeaseOwned ||
            (!attempt.storage.initialSelectionBatch.Empty() && !attempt.storage.musicSelection.enabled) || !attempt.storage.initialSelectionCensus.Empty() ||
            !attempt.storage.originalPendingVariableProducer.ReclaimReady() ||
            !CanTransferFrontierQueueResponsibilities(engine, attempt) ||
            !attempt.playableTreeExecutor.CanReleasePublishedOwnership() ||
            !attempt.storage.ownerLedger.CanTransfer(attempt.storage.generation) ||
            !engine.PrepareNativeBackingReturn(attempt, &backing)) return false;
        for (std::uint32_t index = 0; index < attempt.frontierServiceCount; ++index) {
            const auto* service = engine.ResolvePlayableService(attempt.storage.frontierServices[index].service);
            if (service == nullptr || !engine.playablePartitions.PrivateCommitted(service->partition, service->identity))
                return false;
        }
        return true;
    });
    // A delegated Queue needs the original admission after this conditional
    // handoff, while the enclosing service may already have retired.
    if (ready && parent.frontierLifetimePin.Valid() &&
        !VisitInitialScheduleAttempts(engine, scratch, [&](auto& attempt) noexcept {
            auto* child = attempt.row;
            if (!child->queueMode || child->queueNaturalEnd || !child->scheduleTerminalChild ||
                child->frontierLifetimePin.Valid()) return true;
            if (!engine.decisions.CloneFuturePin(parent.frontierLifetimePin, &child->frontierLifetimePin)) return false;
            child->frontierLifetimeEntry = parent.frontierLifetimeEntry;
            child->QueuePayload().inheritedTransitionLifetime = true;
            return true;
        })) return false;
    native.publicationPrepared = ready && VisitNativeTransitionQueueResources(engine, scratch, [&](auto& attempt) noexcept {
        if (attempt.queueTransactions.Valid() &&
            (!attempt.actionResourceOwnerContext.transactionsCommitted ||
             !engine.timelinePool.CanReleasePreparedTransactionPublication(attempt.queueTransactions))) return false;
        for (std::uint32_t i = 0; i < attempt.actionResourceOwnerContext.groupSlicesCommitted; ++i)
            if (!engine.timelinePool.CanReleaseCommittedScheduleGroupSliceOwnership(attempt.queueCommittedGroupSlices[i])) return false;
        return true;
    });
    return native.publicationPrepared;
}

bool PublishNativeScheduleTransition(NativeScheduleTransitionPreparation& native) noexcept {
    // The caller has completed the private preflight immediately before this handoff.
    auto& engine = *native.engine;
    auto& scratch = *native.scratch;
    auto& parent = *native.parent;
    if (!CommitMusicSelectionPublication(engine, scratch) ||
        !VisitNativeTransitionQueueResources(engine, scratch, [&](auto& attempt) noexcept {
            if (attempt.queueTransactions.Valid() &&
                !engine.timelinePool.ReleasePreparedTransactionPublication(&attempt.queueTransactions)) return false;
            attempt.actionResourceOwnerContext.transactionsCommitted = false;
            while (attempt.actionResourceOwnerContext.groupSlicesCommitted != 0) {
                auto& count = attempt.actionResourceOwnerContext.groupSlicesCommitted;
                if (!engine.timelinePool.ReleaseCommittedScheduleGroupSliceOwnership(&attempt.queueCommittedGroupSlices[count - 1u])) return false;
                --count;
            }
            attempt.queueGroupSliceCount = 0;
            return true;
        })) return false;
    scratch.storage.phase = harken::EngineFrontierAttemptPhase::Published;
    native.published = true;
    if (!CommitInitialScheduleReadUses(engine, scratch)) return false;
    if (scratch.storage.initialVariableCut.Valid()) {
        if (!engine.variables.TransferReadCutToTimelineUses(scratch.storage.initialVariableCut)) return false;
        scratch.storage.initialVariableCut = {};
        scratch.storage.initialVariableService = nullptr;
    }
    parent.scheduleVariableChildren->push_back(std::move(*scratch.continuationScheduleChild));
    scratch.continuationScheduleChild.reset();
    auto& record = parent.scheduleVariableChildren->back();
    if (!TransferFrontierAttempt(engine, scratch)) return false;
    record.lifecycleOwned = true;
    if (!engine.CommitNativeBackingTransferEnd(scratch, native.backing) ||
        (scratch.packLeaseBorrowed && !ReleaseImmediateActionPlayableLease(engine, &scratch, true)) ||
        !ResetImmediateActionPlayScratch(engine, &scratch)) return false;
    native.scratch = nullptr;
    return true;
}

// A scheduled Sound keeps its real Source service while its Queue owns the
// composed occurrence. The existing scratch ledger owns preparation rollback.
bool PrepareQueueSoundTargetCompletion(harken::Engine& engine,
    NativeScheduleTransitionPreparation& native, harken::OccurrenceToken composed) noexcept {
    auto& scratch = *native.scratch;
    if (scratch.row == nullptr || scratch.continuationScheduleChild == nullptr ||
        scratch.voiceStartCount != 1 || native.count != 1 || composed.generation == 0 ||
        scratch.queueCurrentCompositeOwner.Valid() || scratch.queueCurrentLeafOccurrenceCount != 0) return false;
    harken::EnginePlayableServiceRow* owner = nullptr;
    std::size_t slot = 0;
    if (!engine.ResolvePlayableMember(native.members[0], &owner, &slot) || owner != scratch.row) return false;
    auto& member = engine.MutablePlayableMember(slot);
    auto& voice = scratch.voiceStarts[0];
    const auto* lease = scratch.packLeaseOwned || scratch.packLeaseBorrowed ? &scratch.packLease : nullptr;
    harken::KnownCompletionFactsV1 facts{};
    if (member.render != voice.renderHandle || !ResolveQueueCompletionFacts(engine, member, lease, facts)) return false;
    std::uint64_t duration = 0;
    const auto predictability = harken::ResolveKnownCompletionDuration(facts, &duration);
    if (predictability == harken::CompletionPredictability::SignalOnly) return true;
    if (predictability != harken::CompletionPredictability::KnownFinite ||
        !scratch.storage.PrepareContainerStorage()) return false;
    scratch.PrepareQueueScratchArrays();
    auto& occurrence = scratch.queueCurrentLeafOccurrences[0];
    harken::OccurrenceKey key{};
    key.arrangingInstance = owner->ownerInstance;
    key.clipId = member.leaf.stableId;
    if (!engine.PrepareOriginalOccurrence(key, &occurrence)) return false;
    scratch.queueCurrentLeafOccurrenceCount = 1;
    scratch.queueCurrentLeafOccurrencesPrepared[0] = true;
    scratch.queueCurrentLeafOccurrenceOwnerContexts[0] = {
        &engine.timelineOccurrences, &occurrence, &scratch.queueCurrentLeafOccurrencesPrepared[0]};
    facts.occurrence = occurrence;
    facts.renderGeneration = static_cast<std::uint32_t>(voice.renderHandle >> 32);
    facts.absoluteLogicalStartFrame = member.startFrame;
    facts.progressBaselineCompletedThroughBlockSequence = engine.mixer.BlocksRendered();
    facts.playbackFactsRevision = engine.timelineOccurrences.ScheduleEpochOf(occurrence);
    facts.program = {harken::PlayableKindV1::Sound, member.leaf.stableId,
        owner->Invocation().worldGeneration, member.leaf.expectedProgramSemanticFingerprint};
    harken::KnownCompletionPredicateV1 predicate{};
    if (harken::MaterializeKnownCompletion(facts, &predicate) != harken::CompletionPredictability::KnownFinite ||
        !BindPreparedQueueLeafCompletionProgress(engine, voice, occurrence, facts, predicate)) return false;
    harken::KnownScheduleLeafV1 leaf{};
    leaf.stableLeafOrdinal = 1;
    leaf.authoredOffset.domain = harken::AuthoredTimeDomainV1::SourceFrames;
    leaf.authoredOffset.denominator = 1;
    leaf.occurrence = occurrence;
    leaf.renderGeneration = facts.renderGeneration;
    leaf.absoluteLeafStartFrame = member.startFrame;
    leaf.predicate = predicate;
    if (engine.PrepareOriginalCompositeCompletion(composed, 1, &leaf, 1,
            engine.timelineOccurrences, &scratch.queueCurrentCompositeOwner, &scratch.queueCurrentOriginalComposite) !=
        harken::CompositeCompletionAcquireStatus::Ok) return false;
    scratch.queueCurrentCompositeOwnerPrepared = true;
    scratch.queueCurrentCompositeOwnerContext = {&engine.compositeCompletionOwners,
        &scratch.queueCurrentCompositeOwner, &engine.timelineOccurrences, &scratch.queueCurrentCompositeOwnerPrepared, false};
    if (!engine.compositeCompletionOwners.CapturePreparedLeaf(scratch.queueCurrentCompositeOwner, 0, &leaf) ||
        !engine.BindOriginalCompositeLedgerPreparation(voice, scratch.queueCurrentOriginalComposite, 0)) return false;
    scratch.queueCompletionMutationCount = 1;
    member.occurrence = occurrence;
    member.nativeCompletion = leaf.predicate;
    member.postSourceTailFrames = voice.postSourceTailFrames;
    if (!engine.PrepareOriginalCompositeLeafCompletionCommits(scratch.queueCurrentOriginalComposite)) return false;
    auto& record = *scratch.continuationScheduleChild;
    record.queueCompletionOwner = scratch.queueCurrentCompositeOwner;
    record.queueCompletionLeaf = occurrence;
    record.queueLeafCompletion = leaf.predicate;
    record.queueCompletionRender = voice.renderHandle;
    return true;
}

harken::EngineScheduleAggregateChild* FindNativeQueueMusicChild(harken::EnginePlayableServiceRow& row,
    const harken::EnginePlayableServiceReference& service) noexcept {
    if (row.scheduleTerminalChild != nullptr &&
        harken::Engine::SameSelectionServiceReference(row.scheduleTerminalChild->service, service))
        return row.scheduleTerminalChild.get();
    if (row.scheduleVariableChildren != nullptr)
        for (auto& child : *row.scheduleVariableChildren)
            if (harken::Engine::SameSelectionServiceReference(child.service, service)) return &child;
    return nullptr;
}

bool PrepareNativeQueueMusicCandidate(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, const harken::ContainerProgramViewV3& program,
    const harken::PlayableWorldViewV1& world, harken::EnginePlayableServiceRow& source,
    harken::EngineNativeQueueMusicCandidate& candidate, bool replacement) noexcept {
    auto& payload = row.QueuePayload();
    const bool following = candidate.predecessor != nullptr;
    auto* sourceChild = FindNativeQueueMusicChild(row, PlayableServiceReference(source));
    if ((!following && ((!replacement && (payload.nativeTransitionPending || row.QueueFiling().queueDecisionCommitted ||
            row.QueueFiling().queueConditional.Valid())) ||
            harken::IsBoundKnownCompletionPredicate(payload.queueCurrentCompletion) ||
            payload.queueCurrentScheduleLeafCount != 0 || row.queueNaturalEnd ||
            sourceChild != row.scheduleTerminalChild.get())) ||
        (following && (replacement || !candidate.predecessor->queueChain.original.Valid() ||
            !candidate.predecessor->queueChain.recorded ||
            sourceChild == nullptr || sourceChild->queueSelectionVersion != candidate.predecessor->queueChain.next.version)) ||
        !engine.playablePartitions.Published(source.partition, source.identity) ||
        !engine.playablePartitions.Published(row.partition, row.identity) ||
        sourceChild == nullptr || !sourceChild->lifecycleOwned || sourceChild->pendingEntry ||
        sourceChild->logicalComplete || sourceChild->resourcesReleased ||
        !row.frontierLifetimeEntry.Valid() || !row.frontierLifetimePin.Valid()) return false;
    candidate.sourceService = PlayableServiceReference(source);
    const auto sourceComposite = sourceChild->queueCompletionOwner;
    const auto sourceCompletion = sourceChild->queueLeafCompletion;
    const auto actual = engine.playableInstances.Classify(source.ownerInstance);
    if (!actual.live || actual.scheduleEpoch != source.ownerEpoch || actual.parent != row.ownerInstance ||
        source.invocation != row.invocation || source.invocationGeneration != row.invocationGeneration ||
        !harken::Engine::SameSelectionServiceReference(source.parentService, PlayableServiceReference(row))) return false;
    candidate.row = &row;
    candidate.replacement = replacement;
    auto& native = candidate.native;
    auto& starts = candidate.starts;
    auto& exit = candidate.exit;
    if (!native.Borrowed() &&
        engine.logicCommits.PrepareIssue(&native.issue) != harken::LogicCommitCoordinator::IssueStatus::Issued) return false;
    auto ticket = native.Sequence();
    candidate.sequence = ticket;
    starts.AttachNativeSchedule(native);
    const auto floor = std::max(replacement ? QueueEarliestContinuationFrame(engine)
        : NativeQueueMusicPreparationFloor(engine), candidate.effectiveResetFrame);
    harken::EffectiveQueueState current{}, next{}, resetInitial{}, afterNext{};
    harken::MonitorQueueResetObservation resetObservation{};
    std::uint64_t resetIntent = 0;
    if (following) current = candidate.predecessor->queueChain.next;
    else if (replacement) {
        if (!engine.queueInstances.ResolveResetSelection(row.queueInstance, &current, &next)) return false;
    } else if (!engine.queueInstances.ResolveNextSelection(row.queueInstance, {floor, ticket, 0},
            &current, &next, &resetIntent, &resetObservation)) return false;
    const harken::ContainerChildProgramViewV2* ignored = nullptr;
    harken::QueueSequenceStepStatus step{};
    if (!replacement && resetIntent == 0 && (!ResolveSharedQueueFrontier(engine, program, row.QueueRandomSeed(),
            program.mode == harken::ContainerModeV1::RandomQueue, &current, &resetInitial, &next, &ignored, &step) ||
            step != harken::QueueSequenceStepStatus::Successor)) return false;
    const auto* desired = FindQueueChild(program, next.currentChildOrdinal);
    const auto* previous = FindQueueChild(program, current.currentChildOrdinal);
    if (desired == nullptr || previous == nullptr ||
        (desired->playable.kind != harken::PlayableKindV1::Segment &&
         desired->playable.kind != harken::PlayableKindV1::Track && desired->playable.kind != harken::PlayableKindV1::Container &&
         desired->playable.kind != harken::PlayableKindV1::Sound)) return false;
    const bool pack = !row.queueWorldUsesCurrentAuthority && row.Invocation().packLease.leaseToken != 0;
    const auto* transitionProgram = pack ? row.Invocation().packPlaybackView.ResolveTransition(program.containerStableId)
        : program.transitionProgramIndex < world.transitionCount ? &world.transitions[program.transitionProgramIndex] : nullptr;
    const auto* rule = transitionProgram == nullptr ? nullptr
        : harken::ResolveTransitionRuleV1(*transitionProgram, previous->playable, desired->playable);
    const bool defaultNatural = transitionProgram == nullptr && program.transitionProgramIndex == UINT32_MAX;
    harken::TransitionRuleViewV1 naturalRule{};
    naturalRule.sourceExit = harken::TransitionSourceExitV1::NaturalEnd;
    if (defaultNatural) rule = &naturalRule;
    if (rule == nullptr || rule->sourceExit < harken::TransitionSourceExitV1::NaturalEnd ||
        rule->sourceExit == harken::TransitionSourceExitV1::NextMarker) return false;
    auto* musicSource = ResolveTransparentMusicSource(engine, source,
        rule->sourceExit == harken::TransitionSourceExitV1::NaturalEnd);
    std::uint64_t boundaryFrame = 0;
    const auto deferControl = [&]() noexcept {
        // Read the control at the upcoming entry. Keep the outgoing service
        // active until the audio thread acknowledges the replacement.
        if (!following && !replacement && !resetIntent && !row.frontierAcceptedSignal.Valid() &&
            row.scheduleTerminalChild && !row.scheduleTerminalChild->logicalComplete &&
            ResolveQueueSignalSourceEnd(engine, row, source, boundaryFrame)) {
            candidate.signalBoundary = boundaryFrame;
            candidate.signalOrdinal = next.currentChildOrdinal;
        }
    };
    const auto nestedControl = [&]() noexcept {
        auto* nested = &source;
        while (nested && nested->queueMode && nested->scheduleTerminalChild) {
            if (nested->frontierAcceptedSignal.Valid() || !nested->QueuePayload().stagedSignals.empty()) return true;
            nested = engine.ResolvePlayableService(nested->scheduleTerminalChild->service);
        }
        return nested && nested->variableControlInstance.Valid();
    };
    if (defaultNatural && source.queueMode && desired->playable.kind == harken::PlayableKindV1::Container &&
        nestedControl()) {
        deferControl();
        return false;
    }
    if (defaultNatural && (pack ? QueueTargetEntersControl(row.Invocation().packPlaybackView, desired->playable)
                                : QueueTargetEntersControl(world, desired->playable))) {
        deferControl();
        return false;
    }
    if (defaultNatural && source.root.kind == harken::PlayableKindV1::Container && !source.queueMode && !source.variableControlInstance.Valid() &&
        (pack ? ReadPlayableLoopCount(row.Invocation().packPlaybackView, source.root.stableId) : ReadPlayableLoopCount(world, source.root.stableId)) != 1) return false;
    if (defaultNatural && musicSource == nullptr && !sourceComposite.Valid() &&
        (!ResolvePreparedChildEnd(engine, source, boundaryFrame, 0, following && source.queueMode) ||
         boundaryFrame <= source.startFrame)) return false;
    const bool soundSource = source.root.kind == harken::PlayableKindV1::Sound && sourceComposite.Valid();
    if (musicSource == nullptr && !soundSource && !boundaryFrame) return false;
    if (soundSource && rule->sourceExit != harken::TransitionSourceExitV1::NaturalEnd) return false;
    const auto* music = musicSource == nullptr ? nullptr : musicSource->scheduleAggregate->music.get();
    const bool early = rule->sourceExit > harken::TransitionSourceExitV1::NaturalEnd;
    const auto sourceFadeFrames = rule->sourceFade.active != 0 ? rule->sourceFade.durationFrames : 0u;
    auto kind = harken::MusicBoundaryKind::NaturalEnd;
    std::uint64_t currentFrame = music == nullptr ? 0 : music->sourceOffsetFrames, boundaryFloor = currentFrame;
    if (early) {
        const auto segment = pack ? FindSegmentSchedule(row.Invocation().packPlaybackView, musicSource->root)
            : FindSegmentSchedule(world, musicSource->root);
        if (segment == nullptr || !harken::NativeMusicTransitionSourceCompatibleV1(*rule, *segment)) return false;
        kind = rule->sourceExit == harken::TransitionSourceExitV1::NextBeat ? harken::MusicBoundaryKind::NextBeat
            : rule->sourceExit == harken::TransitionSourceExitV1::NextBar ? harken::MusicBoundaryKind::NextBar
            : harken::MusicBoundaryKind::ExitCue;
        const auto sequence = engine.mixer.BlocksRendered();
        if (engine.config.blockFrames == 0 || sequence > UINT64_MAX / engine.config.blockFrames) return false;
        const auto observed = sequence * engine.config.blockFrames;
        const auto age = observed > musicSource->startFrame ? observed - musicSource->startFrame : 0;
        const auto lead = floor > musicSource->startFrame ? floor - musicSource->startFrame : 0;
        if (age > UINT64_MAX - currentFrame || lead > UINT64_MAX - boundaryFloor ||
            sourceFadeFrames > UINT64_MAX - boundaryFloor - lead) return false;
        currentFrame += age;
        boundaryFloor += lead + sourceFadeFrames;
    }
    std::uint64_t targetFrame = soundSource ? sourceCompletion.absoluteLogicalCompleteFrame : boundaryFrame != 0 ? boundaryFrame : payload.queueCompletionFrame;
    if (music != nullptr) {
        const auto boundary = harken::ResolveMusicPlaybackBoundary(music->timeline, music->clock, music->markers,
            kind, 0, currentFrame, boundaryFloor);
        if (boundary.status != harken::MusicTimelineStatus::Ok || boundary.frame < music->sourceOffsetFrames) return false;
        const auto offset = boundary.frame - music->sourceOffsetFrames;
        if (offset > music->inheritedEndOffsetFrames || offset > UINT64_MAX - musicSource->startFrame) return false;
        targetFrame = musicSource->startFrame + offset;
        if (!MusicBoundaryFitsWrappers(engine, source, *musicSource, targetFrame, !early)) return false;
    }
    const auto targetFadeFrames = rule->targetFade.active != 0 ? rule->targetFade.durationFrames : 0u;
    if (targetFrame < source.startFrame || targetFadeFrames > UINT64_MAX - targetFrame) return false;
    const auto sourceFadeRemaining = std::min<std::uint64_t>(sourceFadeFrames, targetFrame - source.startFrame);
    const auto sourceFadeElapsed = sourceFadeFrames - sourceFadeRemaining;
    const auto audible = targetFrame - sourceFadeRemaining;
    if (audible < floor || targetFrame >= engine.timelinePool.WindowEndFrame() ||
        (rule->sourceFade.active != 0 && !BakeTransitionFadeCurve(program, rule->sourceFade, &candidate.sourceCurve)) ||
        (rule->targetFade.active != 0 && !BakeTransitionFadeCurve(program, rule->targetFade, &candidate.targetCurve))) return false;
    harken::TimelineEventPayload targetFade{};
    targetFade.kind = harken::TimelineEventKind::Envelope;
    targetFade.envelopeDirection = harken::TimelineEnvelopeDirection::FadeIn;
    targetFade.envelopeStartFrame = targetFrame;
    targetFade.envelopeEndFrame = targetFrame + targetFadeFrames;
    targetFade.envelopeCurve = &candidate.targetCurve;
    const bool prelude = audible < targetFrame;
    if (!ResolveSharedQueueFrontier(engine, program, row.QueueRandomSeed(),
            program.mode == harken::ContainerModeV1::RandomQueue, &next, &resetInitial, &afterNext, &ignored, &step)) return false;
    candidate.targetFrame = targetFrame;
    candidate.next = next;
    candidate.successorHasContinuation = step == harken::QueueSequenceStepStatus::Successor;
    candidate.currentOccurrence = following ? candidate.predecessor->queueChain.occurrence : payload.queueCurrentOccurrence;
    if (!engine.transitionInstances.Acquire({audible, audible / engine.config.blockFrames,
            engine.CaptureMonitorOwner(row.ownerInstance)}, &candidate.transition) ||
        !ReserveQueueDecision(engine, row, &candidate.decision, &ticket, candidate.transition,
            prelude ? 2u : 1u, ticket)) return false;
    if (candidate.currentOccurrence.generation == 0) {
        harken::OccurrenceKey key{};
        key.arrangingInstance = row.ownerInstance;
        key.clipId = previous->playable.stableId;
        key.occurrenceOrdinal = current.currentChildOrdinal;
        if (!engine.PrepareOriginalOccurrence(key, &candidate.currentOccurrence)) return false;
        candidate.acquiredCurrent = true;
    }
    harken::OccurrenceKey key{};
    key.arrangingInstance = row.ownerInstance;
    key.clipId = desired->playable.stableId;
    key.occurrenceOrdinal = next.currentChildOrdinal;
    if (!engine.PrepareOriginalOccurrence(key, &candidate.successorOccurrence)) return false;
    bool selectedControl = false;
    if (!PrepareNativeScheduleTransition(engine, row, program, *desired, next.currentChildOrdinal, 0,
            targetFrame, candidate.decision, !defaultNatural && rule->targetEntry == harken::TransitionTargetEntryV1::FromEntryMarker,
            rule->targetFade.active != 0 ? &targetFade : nullptr, nullptr, native,
            defaultNatural ? &selectedControl : nullptr)) {
        if (selectedControl) deferControl();
        return false;
    }
    if (desired->playable.kind == harken::PlayableKindV1::Sound && candidate.successorHasContinuation &&
        !PrepareQueueSoundTargetCompletion(engine, native, candidate.successorOccurrence)) return false;
    native.scratch->continuationScheduleChild->queueSelectionVersion = next.version;
    if ((native.count == 0 && !native.scratch->row->hasZeroWorkCompletion) || native.count > engine.config.maxArmsPerGroup ||
        !candidate.PrepareStorage(native.count, native.commands)) return false;
    for (std::uint32_t i = 0; i < native.count; ++i) {
        harken::EnginePlayableServiceRow* owner = nullptr;
        std::size_t slot = 0;
        if (!engine.ResolvePlayableMember(native.members[i], &owner, &slot)) return false;
        auto* record = engine.AcquireMemberProgram(*owner, native.members[i]);
        if (record == nullptr) return false;
        const auto& member = engine.ReadPlayableMember(slot);
        record->payloads[0] = {};
        record->payloads[0].kind = harken::TimelineEventKind::Start;
        record->payloads[0].reserved = harken::kTimelineEventTransientStartArm;
        record->payloads[0].target = member.voice.Facts().target;
        record->events[0] = {};
        record->events[0].logicCommitSequence = ticket;
        record->events[0].eventIndex = i;
        record->events[0].transactionOrdinal = i;
        record->events[0].subeventPhase = 20;
        record->events[0].armToken = member.arm;
        const bool fading = rule->targetFade.active != 0 && member.startFrame < targetFade.envelopeEndFrame;
        if (fading) {
            record->payloads[1] = native.scratch->continuationScheduleChild->targetFade->payload;
            record->payloads[1].reserved = harken::kTimelineEventTransientStartArm;
            record->payloads[1].target = record->payloads[0].target;
            record->events[1] = record->events[0];
            record->events[1].eventIndex = native.count + i;
            record->events[1].payload = 1;
            record->events[1].subeventPhase = 30;
        }
        record->runtime = {};
        record->runtime.readFence = &record->readFence;
        record->runtime.generation = native.members[i].leaf;
        record->runtime.payloads = record->payloads.data();
        record->runtime.payloadCount = fading ? 2u : 1u;
        record->schedule = {};
        record->schedule.ownerInstance = native.members[i].leaf;
        record->schedule.ownerInstanceScheduleEpoch = native.members[i].leafEpoch;
        record->schedule.transactionId = ticket;
        record->schedule.entryAnchorFrame = member.startFrame;
        record->schedule.events = record->events.data();
        record->schedule.eventCount = record->runtime.payloadCount;
        record->schedule.runtimeProgram = {native.members[i].leaf, &record->runtime};
        record->schedule.armToken = member.arm;
        record->schedule.occurrence = native.occurrences[i];
        candidate.arms[i] = member.arm;
        if (!starts.PrepareProgram(record->schedule)) return false;
    }
    if (!starts.PrepareArmGroup(candidate.decision, candidate.arms.data(),
            static_cast<std::uint16_t>(native.count), &candidate.armGroup) ||
        !starts.PrepareDecision(row.rootInstance, audible, candidate.decision)) return false;
    harken::ScheduleGroupSliceInput slice{};
    slice.executeFrame = audible;
    slice.decision = candidate.decision;
    slice.members = candidate.arms.data();
    slice.memberCount = static_cast<std::uint16_t>(native.count);
    if (!starts.PrepareGroup(slice)) return false;
    if (prelude) {
        slice.executeFrame = targetFrame;
        slice.sliceIndex = 1;
        if (!starts.PrepareGroup(slice)) return false;
    }
    for (const auto& command : native.preparedCommands)
        if (!starts.AddCommand(command)) return false;
    if (!PrepareMusicSourceFade(engine, source, row, audible, targetFrame,
            candidate.sourceCurve, rule->sourceFade.active != 0, early, exit, sourceFadeElapsed)) return false;
    sourceChild = FindNativeQueueMusicChild(row, candidate.sourceService);
    if (sourceChild == nullptr) return false;
    try {
        sourceChild->sourceExits.reserve(sourceChild->sourceExits.size() + 1u);
        if (following) exit->queueFollowingFiling = std::make_unique<harken::EngineOwnedQueueFutureFiling>();
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
    if (!starts.PrepareServiceFrontier(row, candidate.decision, ticket, candidate.transition, exit.get()) ||
        (!replacement && !starts.ReserveCommands())) return false;
    std::uint32_t page = 0;
    if (!engine.timelinePool.PageForFrame(audible, &page)) return false;
    const auto* header = engine.timelinePool.Page(page);
    if (header == nullptr || header->pageGeneration == 0 || header->pageGeneration > UINT32_MAX) return false;
    candidate.pages = {page + 1u, static_cast<std::uint32_t>(header->pageGeneration)};
    if (candidate.acquiredCurrent) {
        if (!engine.timelineOccurrences.CommitPreparedAcquire(candidate.currentOccurrence)) return false;
        candidate.currentCommitted = true;
    }
    if (!engine.timelineOccurrences.CommitPreparedAcquire(candidate.successorOccurrence)) return false;
    candidate.successorCommitted = true;
    harken::ConditionalQueuePrepareRequest request{};
    request.expectedCurrentVersion = current.version;
    request.rootDecision = candidate.decision;
    request.expectedCurrentOccurrence = candidate.currentOccurrence;
    request.successorOccurrence = candidate.successorOccurrence;
    if (soundSource) {
        if (following) request.completionOwner = harken::CompletionOwnerRef::Composite(sourceComposite, 1);
        else AttachQueueCurrentCompletion(row, {}, harken::CompletionOwnerRef::Composite(sourceComposite, 1), request);
    } else {
        request.completionIsLogicalBoundary = true;
        request.logicalCompletionFrame = targetFrame;
    }
    request.next = next;
    AttachQueueProjection(engine, request);
    candidate.request = request;
    if (replacement) {
        candidate.request.projectedStates = &candidate.next;
        candidate.request.projectedStateCount = 1;
    }
    return true;
}

bool PrepareNativeQueueMusicPublication(harken::EngineNativeQueueMusicCandidate& candidate,
    harken::ConditionalQueueVersionToken conditional) noexcept {
    auto& engine = candidate.engine;
    auto& row = *candidate.row;
    auto* source = FindNativeQueueMusicChild(row, candidate.sourceService);
    if (candidate.exit == nullptr || source == nullptr || source->sourceExits.size() >= source->sourceExits.capacity()) return false;
    if (candidate.exit->queueReceiver.MatchesConditional(engine.queueInstances, row.queueInstance,
            conditional, candidate.decision)) return true;
    harken::QueueInstanceTable::OriginalLifetimePin queueLifetime;
    return engine.BorrowOriginalQueueLifetime(PlayableServiceReference(row), &queueLifetime) &&
        candidate.exit->queueReceiver.Initialize(engine.queueInstances, queueLifetime, row.queueInstance,
            conditional, candidate.decision);
}

bool PublishNativeQueueMusicCandidate(harken::EngineNativeQueueMusicCandidate& candidate,
    harken::ConditionalQueueVersionToken conditional) noexcept {
    if (!PrepareNativeQueueMusicPublication(candidate, conditional)) return false;
    auto& engine = candidate.engine;
    auto& row = *candidate.row;
    const bool following = candidate.predecessor != nullptr;
    auto* source = FindNativeQueueMusicChild(row, candidate.sourceService);
    if (source == nullptr || (following && candidate.exit->queueFollowingFiling == nullptr)) return false;
    auto& filing = following ? *candidate.exit->queueFollowingFiling : row.QueueFiling();
    auto& payload = row.QueuePayload();
    filing.queueTransition = candidate.transition;
    filing.queueDecision = candidate.decision;
    filing.queueDecisionCommitted = false;
    filing.queueConditional = conditional;
    filing.queueSuccessorOccurrence = candidate.successorOccurrence;
    filing.queueArmGroup = candidate.armGroup;
    filing.queueTransitionGroupArmCount = candidate.native.count;
    for (std::uint32_t i = 0; i < candidate.native.count; ++i) filing.queueTransitionGroupArms[i] = candidate.arms[i];
    if (!following) {
        payload.queueCurrentOccurrence = candidate.currentOccurrence;
        payload.queuePreparedPages = candidate.pages;
    }
    candidate.starts.SetNativeQueueConditional({row.queueInstance.slot, row.queueInstance.generation,
        candidate.request.expectedCurrentVersion, conditional.version, candidate.currentOccurrence, candidate.successorOccurrence});
    if (!candidate.CommitPrivate()) return false;
    // Freezing private transactions does not freeze the audio clock. Ordinary
    // continuations can still roll back before their first publication here.
    if (!candidate.replacement && candidate.exit->control.fadeStartFrame <
        NativeQueueMusicPreparationFloor(engine)) return false;
    auto& chain = candidate.exit->queueChain;
    chain.conditional = conditional;
    chain.decision = candidate.decision;
    chain.occurrence = candidate.successorOccurrence;
    chain.group = candidate.armGroup;
    chain.pages = candidate.pages;
    chain.next = candidate.next;
    chain.ticket = candidate.sequence;
    chain.transitionEnd = candidate.targetFrame;
    chain.recorded = true;
    source->sourceExits.push_back(std::move(candidate.exit));
    engine.SetPlayableServiceSourceExits(row, true);
    if (!candidate.starts.Commit(candidate.sequence)) return false;
    candidate.adopted = true;
    filing.queueTransitionEndFrame = candidate.targetFrame;
    filing.queueSuccessorSignalOnlyNoOverlap = candidate.successorHasContinuation;
    if (!following) {
        row.QueueNextState() = candidate.next;
        payload.queueTicket = candidate.sequence;
        payload.nativeTransitionPending = true;
        payload.nativeTransitionApplied = false;
    }
    return true;
}

bool PrepareNativeQueueMusicTransition(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, const harken::ContainerProgramViewV3& program,
    const harken::PlayableWorldViewV1& world, harken::EnginePlayableServiceRow& source,
    std::uint64_t& boundary, std::uint32_t& ordinal) noexcept {
    harken::EngineNativeQueueMusicCandidate candidate(engine);
    if (!PrepareNativeQueueMusicCandidate(engine, row, program, world, source, candidate, false)) {
        boundary = candidate.signalBoundary;
        ordinal = candidate.signalOrdinal;
        return false;
    }
    auto& filing = row.QueueFiling();
    // The signal-only initial child has no finite completion grant.
    if (filing.queueDecision.Valid() && (!engine.decisions.Cancel(filing.queueDecision) ||
        !TransferDecisionRetirement(engine, filing.queueDecision, true))) return false;
    filing.queueDecision = {};
    harken::PreparedQueueConditionalV1 prepared;
    harken::ConditionalQueueVersionToken conditional;
    auto queueUse = engine.UseDeferredQueueRows(&row);
    if (!engine.queueInstances.PrepareConditional(row.queueInstance, candidate.request, &prepared,
        engine.originalQueueLifetimeHolders[row.queueInstance.slot], &candidate.exit->queueChain.original)) return false;
    if (!engine.queueInstances.CommitPreparedConditional(&prepared, &conditional)) {
        if (!engine.queueInstances.CancelPreparedConditional(&prepared)) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    if (PublishNativeQueueMusicCandidate(candidate, conditional)) return true;
    if (candidate.native.published) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    else if (!engine.queueInstances.RetireConditionalForAbort(row.queueInstance, conditional, candidate.decision))
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    filing.queueConditional = {};
    filing.queueDecision = {};
    filing.queueTransition = {};
    filing.queueArmGroup = {};
    filing.queueSuccessorOccurrence = {};
    if (candidate.acquiredCurrent) row.QueuePayload().queueCurrentOccurrence = {};
    filing.queueTransitionGroupArmCount = 0;
    return false;
}

bool PrepareFollowingNativeQueueMusicTransition(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, harken::EngineSourceExit& predecessor,
    const harken::ContainerProgramViewV3& program, const harken::PlayableWorldViewV1& world,
    harken::EnginePlayableServiceRow& source) noexcept {
    harken::EngineNativeQueueMusicCandidate candidate(engine);
    candidate.predecessor = &predecessor;
    if (!PrepareNativeQueueMusicCandidate(engine, row, program, world, source, candidate, false)) return false;
    harken::QueueInstanceTable::ContinuationSourceBinding proof;
    // An earlier handoff can already be frozen. Clone the exact admission
    // reader when it is also the source slice, preserving its audio fence.
    if (!engine.decisions.AcquireFuturePin(predecessor.lifetime.Token(), &candidate.exit->sourceAdmissionLifetime) ||
        !(predecessor.reader.Identity() == predecessor.targetAdmission
            ? engine.timelinePool.CloneScheduleGroupReader(predecessor.reader, &candidate.exit->sourceAdmissionReader)
            : engine.timelinePool.AcquireScheduleGroupReader(predecessor.targetAdmission, &candidate.exit->sourceAdmissionReader)) ||
        !engine.queueInstances.ProveFollowingPageSource(predecessor.queueChain.original, engine.decisions,
            candidate.exit->sourceAdmissionLifetime, candidate.exit->sourceAdmissionReader, engine.timelinePool,
            candidate.exit->control.source, &proof)) return false;
    auto* exit = candidate.exit.get();
    harken::PreparedQueueConditionalV1 prepared;
    harken::ConditionalQueueVersionToken conditional;
    auto queueUse = engine.UseDeferredQueueRows(&row);
    if (!engine.queueInstances.PrepareFollowingConditional(row.queueInstance, candidate.request,
            predecessor.queueChain.original, proof, &prepared,
            engine.originalQueueLifetimeHolders[row.queueInstance.slot], &exit->queueChain.original)) return false;
    if (!engine.queueInstances.CommitPreparedConditional(&prepared, &conditional)) {
        if (!engine.queueInstances.CancelPreparedConditional(&prepared)) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    if (PublishNativeQueueMusicCandidate(candidate, conditional)) return true;
    candidate.starts.Cancel();
    if (candidate.native.published ||
        !engine.queueInstances.RollbackUnpublishedConditional(exit->queueChain.original, engine.decisions)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    exit->queueFollowingFiling.reset();
    exit->queueChain.original.Release();
    if (!candidate.Cancel()) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    return false;
}

bool PrepareQueueSignalNativeGroup(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    auto& signal = *scratch.initialQueueSignalAdmission;
    std::uint32_t count = 0;
    if (!VisitInitialScheduleAttempts(engine, scratch, [&](auto& attempt) noexcept {
        if (attempt.row == nullptr || attempt.row->pendingImmediateEntry ||
            attempt.initialForestCancellationSealed) return false;
        for (std::uint32_t index = 0; index < attempt.voiceStartCount; ++index) {
            harken::TimelineArmObservation arm{};
            const auto token = attempt.voiceStarts[index].arm;
            if (!engine.timelineArms.Observe(token, &arm)) return false;
            if (!SameCanonicalDecision(arm.parentGroup.decision, signal.decision)) {
                if (!IsInitialNativeAdmissionDecision(engine, scratch, arm.parentGroup.decision)) return false;
                continue;
            }
            if (arm.memberIndex >= signal.memberCount || arm.memberIndex >= signal.members.size() ||
                signal.members[arm.memberIndex].Valid()) return false;
            signal.members[arm.memberIndex] = token;
            ++count;
        }
        return FreezeInitialQueuePrograms(engine, *attempt.row);
    }) || count != signal.memberCount) return false;
    // An empty signal still advances its actual Queue and guards native children.
    if (count > UINT16_MAX || !engine.armGroups.Reserve(signal.decision, signal.members.data(),
            static_cast<std::uint16_t>(count), &signal.armGroup)) return false;
    harken::ScheduleGroupSliceInput group{};
    group.executeFrame = scratch.continuationOrder.executeFrame;
    group.decision = signal.decision;
    group.members = signal.members.data();
    group.memberCount = static_cast<std::uint16_t>(count);
    if (engine.timelinePool.PrepareScheduleGroupSlice(group, engine.timelineArms, &signal.prepared) !=
        harken::ScheduleGroupReserveStatus::Committed ||
        !engine.timelinePool.CommitPreparedScheduleGroupSlice(&signal.prepared, &signal.committed, true)) return false;
    // A normal group receives its exact row identity only at commit. Keep the
    // original owner and publication hold in scratch throughout this check.
    auto& groups = engine.timelineGroupCaptureScratch;
    const auto groupCount = engine.timelinePool.CaptureLiveScheduleGroups(groups.data(), groups.size());
    if (groupCount > groups.size()) return false;
    harken::ScheduleGroupSliceIdentity identity{};
    for (std::size_t index = 0; index < groupCount; ++index) {
        const auto& actual = groups[index];
        if (!engine.timelinePool.MatchesCommittedScheduleGroupSlice(signal.committed, actual.identity)) continue;
        if (identity.Exact() || !SameCanonicalDecision(actual.identity.decision, signal.decision) ||
            actual.identity.sliceIndex != group.sliceIndex || actual.memberCount != group.memberCount ||
            actual.sourceControlCount != group.sourceControlCount ||
            (count != 0 && actual.members == nullptr)) return false;
        for (std::uint32_t member = 0; member < count; ++member)
            if (!harken::Engine::SameOriginalSingleArm(actual.members[member], signal.members[member])) return false;
        identity = actual.identity;
    }
    if (!identity.Exact()) return false;
    signal.group = identity;
    auto* parent = engine.ResolvePlayableService(signal.service);
    if (parent == nullptr || scratch.row == nullptr || scratch.nativeEntryCoordinatorReserved ||
        !harken::Engine::SameSelectionServiceReference(scratch.row->parentService, signal.service)) return false;
    harken::PlayableInstanceHandle publicRoot = 0;
    std::uint64_t publicEpoch = 0;
    if (!ResolveNativeEntryPublicIdentity(engine, *parent, &publicRoot, &publicEpoch)) return false;
    auto& row = *scratch.row;
    const harken::FrontierOwnerIdentity owner{row.ownerInstance, row.ownerEpoch,
        parent->ownerInstance, parent->ownerEpoch, publicRoot, publicEpoch, row.identity.slot, row.identity.generation};
    if (!PrepareFrontierCoordinator(engine, scratch, owner, row.Invocation().worldGeneration,
            row.root.expectedProgramSemanticFingerprint, row.startFrame,
            scratch.continuationOrder.logicCommitSequence)) return false;
    scratch.nativeEntryCoordinatorReserved = true;
    return true;
}

QueueContinuationPrepareStatus PrepareQueueScheduleSuccessor(
    harken::Engine& engine, const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    harken::EnginePlayableServiceRow& parent, harken::EngineActionPlayScratch& scratch,
    harken::LogicCommitCoordinator::PreparedIssue& issue,
    const harken::ContainerChildProgramViewV2& child,
    const harken::EffectiveQueueState& current, const harken::EffectiveQueueState& next,
    harken::QueueSequenceStepStatus afterNextStatus, const harken::QueueExecutionOrderV1& order,
    std::uint64_t resetIntent, std::span<const std::uint32_t> selectedOrdinals,
    std::span<const harken::SelectionPathNodeV1> selectedPath,
    const harken::TimelineEventPayload* targetFade, bool fromEntry,
    OrdinaryRetirementReservation* retiring, bool staged) noexcept {
    using Status = QueueContinuationPrepareStatus;
    if (!engine.logicCommits.IsOriginalPreparedIssueFor(issue) || !scratch.continuationExecution ||
        scratch.row != nullptr || !parent.queueMode ||
        ((parent.scheduleLeafCount != 0 || parent.arm.Valid() || parent.renderHandle != 0) &&
         (retiring == nullptr || retiring->slot == UINT32_MAX ||
          engine.ordinaryRetiringSources[retiring->slot].queueCurrent == nullptr)) ||
        (!staged && (parent.frontierEntry.Valid() || !parent.QueuePayload().stagedSignals.empty())) ||
        scratch.continuationParentSnapshot.instance != parent.ownerInstance ||
        scratch.continuationParentSnapshot.expectedScheduleEpoch != parent.ownerEpoch ||
        selectedOrdinals.empty() || selectedOrdinals.size() != selectedPath.size() ||
        engine.initialFrontierWorkspaceOccupied)
        return Status::Failed;
    if (parent.scheduleTerminalChild == nullptr && parent.frontierChildService.Valid()) {
        const auto previous = parent.frontierChildService;
        const auto& playback = scratch.continuationParentSnapshot;
        if (previous.token.slot >= engine.playableServices.size() ||
            playback.lastConsumedChild != previous.owner || playback.lastConsumedChildEpoch != previous.epoch ||
            playback.lastConsumedOutcomeOrdinal == 0) return Status::Failed;
        const auto view = engine.playableInstances.Classify(previous.owner);
        if (const auto* source = engine.ResolvePlayableService(previous)) {
            if (engine.ResolvePlayableService(source->parentService) != &parent ||
                (view.live && (view.scheduleEpoch != previous.epoch || view.parent != parent.ownerInstance)))
                return Status::Failed;
            // The first aggregate record must not hide an ordinary child still retiring.
            return Status::Deferred;
        }
        if (engine.playableServices[previous.token.slot].identity.generation <= previous.token.generation ||
            view.live) return Status::Failed;
    }
    scratch.initialForestPublication = true;
    scratch.queueSignalEntryOwner = scratch.continuationScheduleAttempt;
    scratch.initialNativeForestOwner = scratch.continuationScheduleAttempt;
    scratch.initialReadCutOwner = scratch.continuationScheduleAttempt;
    const auto ticket = issue.Sequence();
    const auto startFrame = scratch.continuationOrder.executeFrame;
    const bool pack = parent.Invocation().packLease.leaseToken != 0;
    if (pack) {
        scratch.packLeaseBorrowed = true;
        scratch.packLease = parent.Invocation().packLease;
        scratch.packPlaybackView = parent.Invocation().packPlaybackView;
    } else if (!engine.RecordOriginalWorldNoPackPreparation(scratch,
        {child.playable.kind == harken::PlayableKindV1::Container ? harken::ActionTargetKindV1::Container
            : child.playable.kind == harken::PlayableKindV1::Track ? harken::ActionTargetKindV1::Track
            : harken::ActionTargetKindV1::Segment, 0, child.playable.stableId,
            child.playable.expectedProgramSemanticFingerprint}, world)) return Status::Failed;

    if (scratch.continuationScheduleChild != nullptr ||
        FindFrontierAttempt(engine, scratch.continuationScheduleAttempt) != &scratch) return Status::Failed;
    auto& preparedRecord = scratch.continuationScheduleChild;
    try {
        preparedRecord = std::make_unique<harken::EngineScheduleAggregateChild>();
        auto& properties = preparedRecord->properties;
        if (staged) {
            if (!parent.scheduleVariableChildren)
                parent.scheduleVariableChildren = std::make_unique<std::vector<harken::EngineScheduleAggregateChild>>();
            auto& signals = parent.QueuePayload().stagedSignals;
            if (signals.size() == signals.capacity()) signals.reserve(std::max<std::size_t>(1, signals.size() * 2u));
            auto& records = *parent.scheduleVariableChildren;
            if (records.size() == records.capacity()) records.reserve(std::max<std::size_t>(1, records.size() * 2u));
        }
        if (parent.scheduleTerminalChild != nullptr) {
            const auto& previous = *parent.scheduleTerminalChild;
            if (!staged && (!previous.logicalComplete || !previous.resourcesReleased ||
                !previous.naturalClipDeadline.Empty() || !previous.sourceExits.empty() ||
                previous.outcome.kind != harken::PlayableTerminalKind::NaturalCompletion))
                return Status::Failed;
            properties = previous.properties;
            if (properties.ordinals.empty() || properties.ordinals.size() != properties.trackIds.size() ||
                properties.ordinals.size() != properties.typedPrefix.size() ||
                properties.typedPrefix.back().objectId != program.containerStableId)
                return Status::Failed;
            properties.ordinals.back() = next.currentChildOrdinal;
            properties.typedPrefix.back() = MakeContainerSelectionPathNode(
                program.containerStableId, next.currentChildOrdinal);
        } else {
            properties.propertyRoot = parent.root;
            properties.ordinals.assign(selectedOrdinals.begin(), selectedOrdinals.end());
            properties.trackIds.resize(selectedOrdinals.size());
            properties.typedPrefix.assign(selectedPath.begin(), selectedPath.end());
        }
    } catch (const std::bad_alloc&) { return Status::Deferred; }
    auto& record = *preparedRecord;
    record.content = child.playable;
    record.stableLeafOrdinal = next.currentChildOrdinal;
    record.queueSelectionVersion = next.version;
    record.musicFromEntry = fromEntry;
    if (!CaptureScheduleTargetFade(record, targetFade)) return Status::Deferred;
    harken::ActionFiringTable::PreparedChildIdentity noChild;
    VnResult failure = VN_OK;
    bool queueCapacity = false;
    auto context = MakeScheduleContinuationPreparationContext(
        engine, world, issue, noChild, failure, queueCapacity, parent, record, startFrame);
    context.initialForestReadCutOwner = &scratch.storage;
    context.queueSignalEntryOwner = scratch.queueSignalEntryOwner;
    context.initialNativeForestOwner = scratch.initialNativeForestOwner;
    context.privateScheduleOwner = &scratch;
    try {
        scratch.initialQueueSignalAdmission = std::make_unique<harken::EngineActionPlayScratch::InitialQueueSignalAdmission>(
            engine.config.maxArmsPerGroup);
    } catch (const std::bad_alloc&) { return Status::Deferred; }
    auto& signal = *scratch.initialQueueSignalAdmission;
    signal.service = PlayableServiceReference(parent);
    signal.staged = staged;
    harken::DecisionReserveRequest admission{};
    admission.ticket.sequence = ticket;
    admission.world = parent.Invocation().worldGeneration;
    admission.transport = scratch.continuationTransportEpoch;
    admission.expectedContinuationGeneration = scratch.storage.generation;
    admission.sliceCount = 1;
    if (!engine.decisions.Reserve(admission, &signal.decision)) return Status::Deferred;
    auto& signals = parent.QueuePayload().stagedSignals;
    const auto& predecessor = signals.empty() ? parent.frontierAcceptedSignal : signals.back().accepted;
    const auto reserved = staged && predecessor.Valid()
        ? engine.queueInstances.PrepareFollowingSignalAdvance(predecessor, current, next, order, &scratch.frontierSignal)
        : engine.queueInstances.PrepareSignalAdvance(parent.queueInstance, current, next, order, resetIntent,
            &scratch.frontierSignal);
    if (reserved != harken::QueueSignalStatusV1::Ok) return Status::Deferred;
    context.initialAdmissionGroup = {signal.decision};
    context.initialAdmissionMemberCursor = &signal.memberCount;
    std::uint64_t duration = UINT64_MAX;
    const auto clip = LimitInheritedNaturalClipDuration(engine, &parent, parent.ownerInstance,
        startFrame, &duration);
    if (clip == harken::NaturalClipStartStatus::Invalid) return Status::Failed;
    if (clip == harken::NaturalClipStartStatus::Ended) return Status::NaturalEnd;
    if (duration != UINT64_MAX) {
        if (duration > UINT64_MAX - startFrame) return Status::Failed;
        context.endFrame = startFrame + duration;
    }
    std::uint32_t selectionEventCursor = 0x80000000u;
    if (child.playable.kind == harken::PlayableKindV1::Container) {
        context.selectionEventBegin = selectionEventCursor;
        selectionEventCursor += harken::kSelectionPathNodeCapacity;
        context.initialSelectionEventCursor = &selectionEventCursor;
    }
    const bool prepared = child.playable.kind == harken::PlayableKindV1::Container
        ? PrepareScheduleContainerExecution(context, scratch) &&
            PrepareScheduleContainerQueueResources(context, scratch)
        : PrepareMixedScheduleExecution(context, scratch);
    if (!prepared || scratch.row == nullptr)
        return failure == VN_BACKPRESSURE || failure == VN_NO_VOICE ? Status::Deferred : Status::Failed;
    auto& entry = *scratch.row;
    if (!PrepareInitialSourceGroups(engine, scratch) ||
        !PrepareQueueSignalNativeGroup(engine, scratch)) return Status::Failed;
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (engine.queueContinuationFinalOnsetHookForTest != nullptr)
        engine.queueContinuationFinalOnsetHookForTest(engine, parent.rootInstance);
#endif
    const auto finalOnset = QueueEarliestContinuationFrame(engine);
    const auto stopSlot = FindAuthoredStopOperation(engine, parent.rootInstance);
    if (stopSlot != UINT32_MAX && finalOnset >=
            engine.authoredStopRoots[stopSlot].operation->Identity().stopFrame)
        return Status::NaturalEnd;
    if (startFrame < finalOnset || startFrame >= engine.timelinePool.WindowEndFrame()) return Status::Deferred;
    if (!PrepareInitialScheduleReadCuts(engine, scratch, issue)) return Status::Deferred;
    std::uint32_t commandCount = 0, frameCount = 0;
    bool page = false;
    if (!CollectInitialScheduleTransport(engine, scratch, commandCount, frameCount, page) ||
        !AtomicBatchFitsCapacities(engine, commandCount)) return Status::Deferred;
    if (commandCount != 0) {
        if (!ReserveVoiceCommandTransport(engine, commandCount, &scratch.directCommandReservation))
            return Status::Deferred;
        scratch.directCommandsReserved = true;
        if (!PrepareVoiceCommandBatch(engine, &scratch.directCommandReservation,
                {engine.actionPlayCommandScratch.data(), commandCount})) return Status::Failed;
    }
    if (!PrepareInitialScheduleOwners(engine, scratch, ticket) ||
        !VisitInitialScheduleAttempts(engine, scratch, [&](auto& attempt) noexcept {
            return PrepareOriginalInitialAttemptProducer(engine, attempt, issue, nullptr);
        }) || !PrepareScheduleChildGraphProofs(engine, scratch) ||
        !PrepareQueueSignalEntryDependencies(engine, scratch)) return Status::Failed;

    if (!ValidatePreparedDirectExposureOwner(&scratch.directExposureOwnerContext) ||
        !scratch.playableTreeExecutor.Validate()) return Status::Failed;
    const auto consumed = engine.logicCommits.ConsumePreparedIssue(std::move(issue));
    (void)consumed;
    if (!CommitInitialPlayableAttempt(engine, scratch, ticket, 0, true, nullptr) ||
        !CanTransferScheduleChildResponsibilities(engine, scratch) ||
        !engine.queueInstances.ValidatePreparedSignalAdvance(scratch.frontierSignal)) return Status::Failed;
    // The executor leaves its external root link to this continuation owner.
    if (!engine.playableInstances.PublishPreparedLink(entry.ownerInstance)) return Status::Failed;
    scratch.continuationChildRoot = entry.ownerInstance;
    scratch.continuationParentLinked = true;
    const auto admissionStatus = PrepareInitialVariableControlFrontier(engine, scratch, ticket);
    if (admissionStatus != InitialFrontierPrepareStatus::Ready)
        return admissionStatus == InitialFrontierPrepareStatus::TransientAdmission ? Status::Deferred : Status::Failed;
    if (scratch.storage.initialVariableCut.Valid() &&
        (!engine.variables.PrepareFrontierEntryReadUse(scratch.storage.initialVariableCut,
            engine.decisions, engine.timelinePool, scratch.frontierDescriptor) ||
         !engine.variables.CommitFrontierEntryReadUse(scratch.storage.initialVariableCut))) return Status::Failed;
    harken::Engine::NativeBackingReturnPlan nativeTransfer;
    if (!engine.PrepareNativeBackingReturn(scratch, &nativeTransfer) ||
        !scratch.playableTreeExecutor.CanReleasePublishedOwnership() ||
        !scratch.storage.ownerLedger.CanTransfer(scratch.storage.generation) ||
        !CanPublishInitialScheduleFrontiers(engine, scratch) ||
        (retiring == nullptr &&
         !ClearQueueCompletionOwner(engine, parent.renderHandle, parent.QueuePayload().queueCurrentCompletion)))
        return Status::Failed;
    if (retiring == nullptr && parent.QueueFiling().queueDecision.Valid() && !parent.QueueFiling().queueDecisionCommitted) {
        if (!engine.decisions.Cancel(parent.QueueFiling().queueDecision) ||
            !TransferDecisionRetirement(engine, parent.QueueFiling().queueDecision, true)) return Status::Failed;
        parent.QueueFiling().queueDecision = {};
    }
    if ((!staged && parent.frontierAcceptedSignal.Valid()) || scratch.initialForestCancellationSealed ||
        !engine.queueInstances.ValidatePreparedSignalAdvance(scratch.frontierSignal) ||
        !CanCommitQueueScheduleReadUses(engine, scratch) ||
        !CanPublishInitialScheduleFrontiers(engine, scratch)) return Status::Failed;
    // Entry uses remain cancellable against their private activations.
    // The shared publication step commits leaf uses and transfers every cut.
    if (!staged && !harken::PlayableTreeExecutor::ServiceActiveChild(engine.playableInstances, engine.containerPlayback,
            parent.ownerInstance, entry.ownerInstance)) return Status::Failed;
    harken::AcceptedQueueSignalAdvanceV1 accepted{};
    if (!engine.queueInstances.PublishPreparedSignalAdvance(&scratch.frontierSignal, &accepted)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return Status::Failed;
    }
    if (retiring != nullptr && !CommitQueueMixedCurrentRetirement(engine, parent, *retiring)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return Status::Failed;
    }
    if (!staged) {
        parent.ordinaryLifecycleOwned = true;
        parent.scheduleTerminalChild = std::move(preparedRecord);
        parent.frontierChildService = record.service;
        parent.activeLeafInstance = entry.ownerInstance;
        parent.ticket = ticket;
        parent.startFrame = startFrame;
    }
    parent.QueuePayload().queueCurrentCompletion = {};
    if (staged) {
        signals.push_back({{}, {}, accepted, next, afterNextStatus != harken::QueueSequenceStepStatus::NaturalEnd});
    } else {
        parent.frontierAcceptedSignal = accepted;
        parent.QueueNextState() = next;
        parent.queueNaturalEnd = afterNextStatus == harken::QueueSequenceStepStatus::NaturalEnd;
        parent.queueSignalOnlyNoOverlap = !parent.queueNaturalEnd;
    }
    parent.queueDeferredNeedsFullPreparation = false;
    parent.queueFinalSourceTombstoned = false;
    parent.terminalObserved = false;
    parent.pendingFutureCount = 1;
    parent.phase = harken::EnginePlayableStartPhase::Started;
    parent.controlLifecycle = harken::PlayableControlLifecycle::Active;
    parent.selectionCount = static_cast<std::uint32_t>(selectedPath.size());
    std::copy(selectedPath.begin(), selectedPath.end(), parent.selectionPath.begin());
    std::copy(selectedOrdinals.begin(), selectedOrdinals.end(), parent.selectedChildOrdinals.begin());
    scratch.storage.phase = harken::EngineFrontierAttemptPhase::Published;
    if (!CommitInitialScheduleReadUses(engine, scratch)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return Status::Failed;
    }
    if (commandCount != 0) {
        PublishVoiceCommandBatch(engine, &scratch.directCommandReservation,
            {engine.actionPlayCommandScratch.data(), commandCount});
        scratch.directCommandsReserved = false;
    }
    if (!PublishInitialScheduleFrontiers(engine, scratch)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return Status::Failed;
    }
    PublishInitialScheduleMonitorSelections(engine, scratch);
    if (signal.committed.Valid() &&
        !engine.timelinePool.ReleaseCommittedScheduleGroupSliceOwnership(&signal.committed)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return Status::Failed;
    }
    scratch.initialQueueSignalAdmission.reset();
    if (!TransferFrontierAttempt(engine, scratch)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return Status::Failed;
    }
    record.lifecycleOwned = true;
    if (staged) {
        parent.scheduleVariableChildren->push_back(std::move(record));
        preparedRecord.reset();
    }
    if (!engine.CommitNativeBackingTransferEnd(scratch, nativeTransfer) ||
        (scratch.packLeaseBorrowed && !ReleaseImmediateActionPlayableLease(engine, &scratch, true)) ||
        !ResetImmediateActionPlayScratch(engine, &scratch)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return Status::Failed;
    }
    engine.AcceptSourceCommandPublications();
    return Status::Prepared;
}

} // namespace harken_api

namespace harken {
void EngineNativeQueueMusicCandidateDeleter::operator()(EngineNativeQueueMusicCandidate* candidate) const noexcept {
    delete candidate;
}
} // namespace harken
