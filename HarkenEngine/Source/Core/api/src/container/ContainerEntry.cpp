#include "ContainerEntry.h"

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
#include "../action/ActionReservation.h"
#include "../action/ActionSelection.h"
#include "../action/EntryOwnership.h"
#include "../action/ImmediatePlan.h"
#include "../control/VoiceControl.h"
#include "../playback/ChildHandoff.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/InitialAttempts.h"
#include "../playback/InitialFrontier.h"
#include "../playback/PlaybackControl.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PreparationContracts.h"
#include "../playback/ServicePreparation.h"
#include "../playback/SharedStart.h"
#include "../playback/StartPublication.h"
#include "../playback/VoiceInstallPlan.h"
#include "../playback/VoicePublication.h"
#include "../schedule/LeafCapture.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializeSchedule.h"
#include "../schedule/MaterializedSchedule.h"
#include "CompositeSelection.h"
#include "ContainerExecution.h"
#include "ContainerSelection.h"
#include "FrontierPath.h"
#include "MusicPlayback.h"
#include "MusicPlanService.h"
#include "OrdinarySoundTree.h"
#include "PendingSelectionProof.h"
#include "PreparationContext.h"
#include "QueueContinuation.h"
#include "QueuePreparation.h"
#include "QueueRootPreparation.h"
#include "QueueResources.h"
#include "QueueResourcesVisit.h"
#include "QueueSuccessorPlan.h"
#include "SingleLeafPreparation.h"
#include "TrackPlayback.h"
#include "TraversalPlan.h"
#include "VariableControlInitial.h"
#include "VariableControlPlayback.h"
#include "VariableFrontier.h"

#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/PackComposition.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/core/PlayablePropertyRuntime.h"
#include "harken/core/detail/CurrentWorldValidation.h"
#include "harken/media/PackLogicImage.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

namespace harken_api {

bool ResolveContainerInitialAdmission(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch, harken::EnginePlayableServiceRow& resource,
    harken::ParentAudioGroupRef nativeGroup, std::uint16_t nativeMember,
    harken::ParentAudioGroupRef* outGroup, std::uint16_t* outMember, bool* queueRouted) noexcept {
    if (outGroup == nullptr || outMember == nullptr || queueRouted == nullptr ||
        context.initialAdmissionGroup.Valid() != (context.initialAdmissionMemberCursor != nullptr))
        return false;
    *outGroup = nativeGroup;
    *outMember = nativeMember;
    *queueRouted = false;
    if (scratch.initialExternalAdmission.Valid() &&
        (!context.initialAdmissionGroup.Valid() ||
         !SameCanonicalDecision(scratch.initialExternalAdmission.decision, context.initialAdmissionGroup.decision)))
        return false;
    if (context.engine == nullptr || !ResolveInitialSourceAdmission(*context.engine,
            scratch, resource, outGroup, outMember, queueRouted)) return false;
    if (!*queueRouted && !outGroup->Valid() && !context.initialAdmissionGroup.Valid() &&
        ScheduleSourceNativeForestOwner(*context.engine, scratch) != nullptr) {
        if (!ReserveInitialSourceAdmission(*context.engine, scratch, resource, context.startFrame,
                InitialSourceAdmission::Kind::ScheduleSource)) return false;
        auto* admission = FindInitialSourceAdmission(scratch, PlayableServiceReference(resource));
        if (admission == nullptr || !MatchesInitialSourceAdmissionOwner(*context.engine, scratch, *admission, resource) ||
            admission->memberCount >= admission->members.size() || admission->memberCount >= UINT16_MAX) return false;
        *outGroup = {admission->decision};
        *outMember = static_cast<std::uint16_t>(admission->memberCount++);
        *queueRouted = true;
    }
    if (*queueRouted || !context.initialAdmissionGroup.Valid()) return true;
    // Admission belongs to the original arm factory, never a later rebind.
    // Controllers with their own native group require a separate domain.
    if (context.engine == nullptr || nativeGroup.Valid() || nativeMember != UINT16_MAX ||
        ((context.fixedGroupSource == nullptr || context.fixedGroupSource->memberIndex == UINT16_MAX) &&
         (*context.initialAdmissionMemberCursor >= UINT16_MAX ||
          *context.initialAdmissionMemberCursor >= context.engine->config.maxArmsPerGroup)))
        return false;
    *outGroup = context.initialAdmissionGroup;
    if (context.fixedGroupSource != nullptr && context.fixedGroupSource->memberIndex != UINT16_MAX) {
        if (context.fixedGroupSource->memberIndex >= *context.initialAdmissionMemberCursor) return false;
        *outMember = context.fixedGroupSource->memberIndex;
    } else {
        *outMember = static_cast<std::uint16_t>((*context.initialAdmissionMemberCursor)++);
        if (context.fixedGroupSource != nullptr) context.fixedGroupSource->memberIndex = *outMember;
    }
    return true;
}

bool BorrowInitialForestReadCut(ContainerPreparationContext& context,
    ScopedActionVariableReadCut& borrowed) noexcept {
    auto* owner = context.initialForestReadCutOwner;
    if (context.engine == nullptr || owner == nullptr || borrowed.ref.Valid() ||
        !context.originalReadFrame.has_value()) return false;
    auto& engine = *context.engine;
    if (!owner->initialVariableCut.Valid()) {
        if (owner->initialVariableService != nullptr) return false;
        const bool captured = context.claimedResetOrder.Valid()
            ? engine.variables.CaptureReadCut(context.emitter, *context.originalReadFrame,
                context.claimedResetOrder.Sequence(), context.entry.executionOrdinal, &owner->initialVariableCut)
            : context.deferredParentFiring != 0
            ? engine.variables.CaptureActionReadCut(engine, context.emitter, *context.originalReadFrame,
                context.deferredChildIdentity, context.entry.executionOrdinal, &owner->initialVariableCut)
            : engine.variables.CaptureActionReadCut(context.emitter, *context.originalReadFrame,
                context.originalSingleIssue, context.entry.executionOrdinal, &owner->initialVariableCut);
        if (!captured) return false;
        owner->initialVariableService = &engine.variables;
    }
    if (owner->initialVariableService != &engine.variables) return false;
    borrowed.ref = owner->initialVariableCut;
    borrowed.borrowed = true;
    return true;
}

ContainerPreparationContext MakeActionContainerPreparationContext(
    ImmediateActionPlan& plan, std::uint32_t stepIndex) noexcept {
    ContainerPreparationContext context{plan.originalSingleIssue, plan.deferredChildIdentity,
        plan.result, plan.queueProgramCapacityRefused};
    const auto& planned = plan.engine->actionStepPlanScratch[stepIndex];
    context.admittedImmediateFrame = plan.admittedImmediateFrame;
    context.actionQueueInitialization = {&plan, planned.executionOrdinal,
        planned.deferredFrame != 0 ? planned.deferredFrame : plan.admittedImmediateFrame};
    context.deferredCount = plan.deferredCount;
    context.deferredParentFiring = plan.deferredParentFiring;
    context.emitter = plan.emitter;
    context.emitterOrigin = plan.emitterOrigin;
    context.engine = plan.engine;
    context.initialSoundSequenceQueueRoute = plan.initialSoundSequenceQueueRoute;
    context.materializationSequence = plan.materializationSequence;
    // Relative starts wait for media before choosing a common page.
    // Fixed groups retain a separate set of arms for each boundary.
    const bool relativePlay = (plan.stepCount == 1 || plan.materializingSoundGroup) &&
        !planned.deferredFrame && planned.step && planned.step->opcode == harken::ActionOpcodeV1::Play;
    context.materializingDeferred = plan.materializingDeferred && !relativePlay;
    context.initialMediaWaitAllowed = !context.materializingDeferred && !planned.deferred && planned.deferredFrame == 0;
    if (plan.materializingDeferred && planned.step != nullptr) {
        context.preparedDeferredSequence = ResolveInitialActionPreparationSequence(
            plan, planned, planned.step->target.stableId);
        context.preparedDeferredRoot = planned.step->target.stableId;
    }
    context.multiVariableControlImmediateLane = plan.multiVariableControlImmediateLane &&
        planned.deferredFrame == 0 && !planned.deferred;
    context.multiVariableControlPendingSelection = plan.multiVariableControlPendingSelection;
    context.nativeFixedSelection = plan.nativeFixedSelection || plan.nativeMusicSelection;
    context.mixedBlendStarts = plan.relativeVariableRoots != 0 &&
        planned.deferredFrame == 0 && !planned.deferred;
    context.relativeSoundTreeBatch = plan.relativeSoundTreeBatch;
    context.originalPlainSoundRoute = plan.originalPlainSoundRoute;
    context.playCount = plan.playCount;
    context.playbackRequest = plan.playbackRequest;
    context.queueReplacementCount = plan.queueReplacementCount;
    context.queueResetCount = plan.queueResetCount;
    context.rootHandle = plan.rootHandle;
    context.selectionResetCount = plan.selectionResetCount;
    context.stopCount = plan.stopCount;
    context.targetPackLease = plan.targetPackLease;
    context.variableWriteCount = plan.variableWriteCount;
    context.entry.deferred = planned.deferred;
    context.entry.deferredFrame = planned.deferredFrame;
    context.entry.executionOrdinal = planned.executionOrdinal;
    context.entry.initialVcSelectionBank = planned.initialVcSelectionBank;
    context.entry.initialVcSelectionCached = planned.initialVcSelectionCached;
    context.entry.initialVcSelectionExecutionOrdinal = planned.initialVcSelectionExecutionOrdinal;
    context.entry.initialVcSelectionFingerprint = planned.initialVcSelectionFingerprint;
    context.entry.initialVcSelectionPackAuthority = planned.initialVcSelectionPackAuthority;
    context.entry.initialVcSelectionSequence = planned.initialVcSelectionSequence;
    context.entry.initialVcSelectionValueCount = planned.initialVcSelectionValueCount;
    context.entry.initialVcSelectionValues = planned.initialVcSelectionValues;
    context.entry.initialVcSelectionWorldGeneration = planned.initialVcSelectionWorldGeneration;
    context.startFrame = planned.deferredFrame != 0 ? planned.deferredFrame : plan.admittedImmediateFrame;
    context.originalReadFrame = context.startFrame;
    context.world = ImmediateActionPlayableWorld(plan);
    context.callerSeed = DeriveImmediateActionPlayCallerSeed(plan, planned.executionOrdinal);
    context.prepareMixedTerminal = PrepareContainerMixedScheduleTerminal;
    context.actionFiring = plan.engine->actionFiringPlanScratch[planned.firingIndex].handle;
    context.initialVcUsesImmediateLane = context.mixedBlendStarts ||
        (!plan.nativeMusicSelection && InitialVariableControlUsesImmediateLane(
            plan, planned.deferredFrame, planned.deferred));
    for (std::uint32_t index = 0; index < plan.stepCount; ++index) {
        const auto& member = plan.engine->actionStepPlanScratch[index];
        if (member.step == nullptr) {
            context.containerBatchCompatible = context.soundBatchCompatible =
                context.mixedSoundBatchCompatible = false;
            continue;
        }
        if (member.step->opcode != harken::ActionOpcodeV1::Play ||
            member.suppressed) continue;
        const bool sound = member.step->target.kind == harken::ActionTargetKindV1::Sound;
        const bool container = member.step->target.kind == harken::ActionTargetKindV1::Container;
        context.hasRelativeSoundMember |= sound && member.deferredFrame == 0 && !member.deferred;
        context.containerBatchCompatible &= container && member.deferredFrame == 0 && !member.deferred;
        context.soundBatchCompatible &= sound && member.deferredFrame == 0 && !member.deferred;
        context.mixedSoundBatchCompatible &= sound && !member.deferred;
    }
    return context;
}

template <typename World>
bool HasTransparentMusicSchedule(const harken::PlayableExecutionAuthority& authority,
    const World& world, const harken::PlayableRefV1& root) noexcept {
    harken::TransitionRuleViewV1 shape{};
    shape.sourceExit = harken::TransitionSourceExitV1::NaturalEnd;
    return harken::detail::TransparentMusicSourceShapeV1(root, shape, [&](const auto& ref) noexcept {
        harken::detail::MusicSourceNodeV1 node{};
        node.maxDepth = harken::kSelectionPathNodeCapacity;
        node.maxChildren = UINT32_MAX;
        if (ref.kind == harken::PlayableKindV1::Segment) {
            const auto segment = FindSegmentSchedule(world, ref);
            node.segment = segment.programView;
            node.vintage = segment.source.sourceBodyVintage;
        } else if (ref.kind == harken::PlayableKindV1::Track || ref.kind == harken::PlayableKindV1::Container) {
            if constexpr (std::is_same_v<World, harken::PackPlaybackView>)
                node.loopCount = ReadPlayableLoopCount(world, ref.stableId, ref.kind == harken::PlayableKindV1::Track
                    ? harken::playableproperties::ContentPropertyKindV1::Track : harken::playableproperties::ContentPropertyKindV1::Container);
            else node.loopCount = ReadPlayableLoopCount(world, ref.stableId);
            if (ref.kind == harken::PlayableKindV1::Track) node.track = FindTrackSchedule(world, ref).programView;
            else if (!ResolveSharedContainerProgram(authority, world, ref, &node.container)) node.container = nullptr;
        }
        return node;
    });
}

// Inspect authored children only. Choosing a later sibling here would mutate
// selection history before the active branch has completed.
template <typename World>
bool HasDirectControlChild(const World& world, const harken::ContainerProgramViewV3& program) noexcept {
    return std::any_of(program.children, program.children + program.childCount, [&](const auto& item) {
        if (item.playable.kind != harken::PlayableKindV1::Container) return false;
        const auto* nested = FindVariableControlNestedContainer(world, item.playable);
        return nested && nested->mode == harken::ContainerModeV1::VariableControl;
    });
}

template <typename World>
bool NeedsQueueEntryPublication(const World& world, const harken::Engine& engine,
    const harken::PlayableExecutionAuthority& authority, const harken::ContainerProgramViewV3& program,
    const harken::PlayableRefV1& selected) noexcept {
    if (program.transitionProgramIndex != UINT32_MAX) return true;
    return selected.kind == harken::PlayableKindV1::Sound || selected.kind == harken::PlayableKindV1::Container ||
           HasTransparentMusicSchedule(authority, world, selected) || HasDirectControlChild(world, program) ||
           std::any_of(program.children, program.children + program.childCount,
               [&](const auto& item) { return NeedsQueueChildService(world, item.playable, engine); });
}

ContainerMixedTerminalResult PrepareContainerMixedScheduleTerminal(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch, const ContainerMixedTerminalRequest& selected) noexcept {
    if (context.engine == nullptr || selected.count == 0 ||
        selected.count > harken::kSelectionPathNodeCapacity || scratch.instance.Valid() ||
        scratch.row != nullptr || scratch.prepared) { return ContainerMixedTerminalResult::Failed; }
    auto& engine = *context.engine;
    if (selected.sharedSelectedTerminal &&
        (context.scheduleSourceCohort == nullptr || context.scheduleChild == nullptr ||
         context.scheduleChild->sourceCohort != context.scheduleSourceCohort))
        return ContainerMixedTerminalResult::Failed;
    if (selected.pendingNativeEntry &&
        (!scratch.initialForestPublication || selected.terminal.kind != harken::PlayableKindV1::Container ||
         (!context.initialNativeForestOwner.Valid() && !context.queueSignalEntryOwner.Valid())))
        { return ContainerMixedTerminalResult::Failed; }
    const bool pack = scratch.packLeaseOwned || scratch.packLeaseBorrowed;
    const auto authority = pack ? harken::PlayableExecutionAuthority::Pack(scratch.packPlaybackView)
        : context.WorldAuthority();
    const auto ticket = context.materializationSequence != 0 ? context.materializationSequence
        : context.originalSingleIssue.Sequence();
    if (ticket == 0 || (!engine.logicCommits.IsOriginalPreparedIssueFor(context.originalSingleIssue) &&
        !engine.actionFirings.IsPreparedChildActive(context.deferredChildIdentity)))
        { return ContainerMixedTerminalResult::Failed; }
    const auto fail = [&](VnResult result) noexcept {
        context.result = result;
        { return ContainerMixedTerminalResult::Failed; }
    };
    ScheduleContainerPreparationOperations childOperations{context, engine};
    childOperations.activeScratch = &scratch;
    const auto rootLoopCount = pack ? ReadPlayableLoopCount(scratch.packPlaybackView, selected.outerRoot.stableId)
        : ReadPlayableLoopCount(context.world, selected.outerRoot.stableId);
    if (context.sourceOffsetFrames != 0 && rootLoopCount != 1) {
        // Ordinary successors use observed completion and publication runway.
        // Only the first selection has a position independent of service cadence.
        if (selected.count != 1 || selected.terminal.kind != harken::PlayableKindV1::Sound ||
            selected.parentProgram == nullptr ||
            selected.parentProgram->containerStableId != selected.outerRoot.stableId ||
            std::any_of(selected.parentProgram->children,
                selected.parentProgram->children + selected.parentProgram->childCount,
                [](const auto& child) { return child.playable.kind != harken::PlayableKindV1::Sound; }))
            return fail(VN_CAPABILITY_UNAVAILABLE);
        const auto cutStatus = pack
            ? childOperations.ResolveProperties(scratch.packPlaybackView, selected.outerRoot,
                selected.ordinals.data(), selected.count)
            : childOperations.ResolveProperties(context.world, selected.outerRoot,
                selected.ordinals.data(), selected.count);
        if (cutStatus != harken::ResolvedPlayablePropertyCutStatusV1::Ok) return fail(VN_CAPABILITY_UNAVAILABLE);
        harken::CapturedTimelineVoiceInstall captured;
        if (CaptureTimelineVoiceInstallFromCut(engine, engine.playablePropertyCutScratch.View(),
                pack ? &scratch.packLease : nullptr, false, {}, &captured) != harken::PlayableStartStatus::Accepted)
            return fail(VN_CAPABILITY_UNAVAILABLE);
        const auto facts = CompletionFactsForVoice(engine, captured.Input(),
            pack ? harken::PCMView{} : engine.registry.Lookup(captured.Facts().soundId));
        std::uint64_t duration = 0;
        if (facts.loopCount != 0 &&
            (harken::ResolveFixedSourceDuration(facts, &duration) != harken::CompletionPredictability::KnownFinite ||
             context.sourceOffsetFrames >= duration)) return fail(VN_CAPABILITY_UNAVAILABLE);
    }
    const bool parented = context.parentInstance != 0;
    auto* rootService = engine.PrepareFreePlayableService(true);
    if (rootService == nullptr || !(parented || context.directRoot
            ? childOperations.PrepareRoot(harken::PlayableKind::Container, context.playbackRequest, context.emitterOrigin, scratch)
            : PreparePlayableExecution(engine, &scratch, harken::PlayableKind::Container,
                context.playbackRequest, context.emitterOrigin))) return fail(VN_NO_VOICE);
    auto& preparedRoot = scratch.storage.schedulePreparedRoot != nullptr
        ? *scratch.storage.schedulePreparedRoot : scratch.instance;
    harken::PlayableRootMetadata metadata{};
    metadata.projectId = pack ? scratch.packPlaybackView.ProjectId() : context.world.identity.projectId;
    metadata.definitionKind = harken::PlayableKind::Container;
    metadata.definitionStableId = selected.outerRoot.stableId;
    metadata.programSemanticFingerprint = selected.outerRoot.expectedProgramSemanticFingerprint;
    metadata.worldGeneration = pack ? scratch.packLease.compositeGeneration : context.world.generation;
    metadata.invocationEmitter = context.emitter;
    metadata.actionFiring = context.actionFiring;
    metadata.actionExecutionOrdinal = context.entry.executionOrdinal;
    if (!scratch.playableTreeExecutor.SetPreparedRootMetadata(engine.playableInstances,
            PreparedServiceMetadata(metadata, engine.ResolvePlayableService(context.parentService))))
        return fail(VN_NO_VOICE);
    const bool serviceReady = parented || context.directRoot
        ? childOperations.PrepareService(engine, *rootService, preparedRoot.Handle(),
            preparedRoot.ScheduleEpoch(), nullptr, nullptr, &scratch.storage)
        : PreparePlayableServiceRow(engine, *rootService, preparedRoot.Handle(),
            preparedRoot.ScheduleEpoch(), nullptr, nullptr, &scratch.storage);
    if (!serviceReady) return fail(VN_NO_VOICE);
    scratch.row = rootService;
    scratch.authorityOwnerContext.service = rootService;
    rootService->actionPrepared = true;
    rootService->root = selected.outerRoot;
    rootService->leaf = selected.terminal;

    rootService->rootInstance = preparedRoot.Handle();
    rootService->ticket = ticket;
    rootService->startFrame = context.startFrame;
    rootService->containerLoopAuthorityKind = pack ? harken::PlayableExecutionAuthorityKind::Pack
        : context.worldAuthority;
    rootService->ContainerLoopWorld() = pack ? harken::PlayableWorldViewV1{} : context.world;
    auto& invocation = rootService->Invocation();
    invocation.scheduleCallerSeed = context.callerSeed;
    invocation.playbackRequest = context.playbackRequest;
    invocation.emitterOrigin = context.emitterOrigin;
    invocation.invocationEmitter = context.emitter;
    invocation.actionFiring = context.actionFiring;
    if (!rootService->parentService.Valid())
        invocation.actionExecutionOrdinal = context.entry.executionOrdinal;
    invocation.projectId = metadata.projectId;
    invocation.worldGeneration = metadata.worldGeneration;
    if (!parented && invocation.schedulePublicRoot == 0) {
        invocation.schedulePublicRoot = rootService->ownerInstance;
        invocation.schedulePublicRootEpoch = rootService->ownerEpoch;
    }
    std::array<harken::EnginePlayableServiceRow*, harken::kSelectionPathNodeCapacity> services{};
    std::array<harken::PlayableInstanceHandle, harken::kSelectionPathNodeCapacity> instances{};
    auto cursor = selected.outerRoot;
    auto* service = rootService;
    auto owner = preparedRoot.Handle();
    auto epoch = preparedRoot.ScheduleEpoch();
    const auto preparePath = [&](const auto& world) noexcept {
        ObservePreparedContent(engine, preparedRoot, MonitorContentFor(world, selected.outerRoot));
        for (std::uint32_t index = 0; index < selected.count; ++index) {
            const harken::ContainerProgramViewV3* program = nullptr;
            const harken::ContainerChildProgramViewV2* child = nullptr;
            if (!ResolveSharedContainerStep(authority, world, cursor, selected.ordinals[index],
                    &program, &child, nullptr, nullptr) || program == nullptr || child == nullptr ||
                selected.path[index].objectId != program->containerStableId ||
                selected.path[index].childOrdinal != selected.ordinals[index] ||
                program->mode == harken::ContainerModeV1::VariableControl ||
                (selected.pendingNativeEntry && program->mode != harken::ContainerModeV1::Random &&
                 program->mode != harken::ContainerModeV1::Sequence)) { return false; }
            if (context.sourceOffsetFrames != 0 &&
                ((program->mode != harken::ContainerModeV1::Random && program->mode != harken::ContainerModeV1::Sequence &&
                  program->mode != harken::ContainerModeV1::SequenceQueue && program->mode != harken::ContainerModeV1::RandomQueue) ||
                 (ReadPlayableLoopCount(world, program->containerStableId) != 1 &&
                  (selected.count != 1 || selected.terminal.kind != harken::PlayableKindV1::Sound)))) { return false; }
            if (index != 0) {
                service = PrepareFrontierPathService(engine, scratch, *services[index - 1u], owner, epoch, *program);
                if (service == nullptr) { return false; }
                services[index - 1u]->frontierChildService = PlayableServiceReference(*service);
            }
            services[index] = service;
            instances[index] = owner;
            if (!scratch.playableTreeExecutor.PrepareContainer(engine.playableInstances, engine.containerPlayback,
                    owner, epoch, program->containerStableId, program->programSemanticFingerprint,
                    static_cast<std::uint8_t>(program->mode), ReadPlayableLoopCount(world, program->containerStableId)))
                { return false; }
            service->root = selected.outerRoot;
            service->rootInstance = owner;
            service->ticket = ticket;
            service->startFrame = context.startFrame;
            service->ordinaryLifecycleOwned = true;
            service->controlLifecycle = harken::PlayableControlLifecycle::Preparing;
            service->selectionCount = index + 1u;
            service->containerInstanceCount = index + 1u;
            std::copy_n(selected.path.begin(), index + 1u, service->selectionPath.begin());
            std::copy_n(selected.ordinals.begin(), index + 1u, service->selectedChildOrdinals.begin());
            std::copy_n(instances.begin(), index + 1u, service->containerInstances.begin());
            if (program->mode == harken::ContainerModeV1::SequenceQueue || program->mode == harken::ContainerModeV1::RandomQueue) {
                if ((!scratch.continuationExecution || scratch.pendingScheduleChild != nullptr) &&
                    (scratch.scheduleParentOwner != nullptr || scratch.pendingScheduleChild != nullptr || (!context.parentService.Valid() &&
                     (scratch.directExecution || service->Invocation().actionFiring != 0))) &&
                    !scratch.initialForestPublication &&
                    NeedsQueueEntryPublication(world, engine, authority, *program, child->playable) &&
                    !context.initialNativeForestOwner.Valid() && !context.queueSignalEntryOwner.Valid() &&
                    service->nativeEntryDependency == nullptr) {
                    // Transition consumers need the original entry before any descendant Source is prepared.
                    scratch.initialForestPublication = true;
                    scratch.initialNativeForestOwner = {engine.actionPlayStorage.IndexOf(scratch.storage),
                        scratch.storage.generation};
                    scratch.initialReadCutOwner = scratch.initialNativeForestOwner;
                    context.initialNativeForestOwner = scratch.initialNativeForestOwner;
                    context.initialForestReadCutOwner = &scratch.storage;
                    if (!scratch.directExecution) {
                        scratch.directExposureOwnerContext = {&engine, &scratch};
                        if (!RegisterFrontierPreparedOwner(scratch, &scratch.directExposureOwnerContext,
                                ValidatePreparedDirectExposureOwner, CommitPreparedDirectExposureOwner,
                                CancelPreparedDirectExposureOwner)) return false;
                    }
                }
                QueueRootPlan queue{};
                const auto fingerprint = pack ? scratch.packPlaybackView.WorldSemanticFingerprint()
                    : context.world.identity.runtimeSemanticFingerprint;
                const QueueRootPlanRequest input{metadata.worldGeneration, fingerprint, selected.outerRoot.stableId,
                    context.emitter, context.callerSeed, ticket};
                if (PrepareContainerMusicQueueRootPlan(engine, *program, input, &context, &scratch,
                        {selected.ordinals.data(), index}, &queue) != QueueRootPlanStatus::Ok ||
                    queue.frontier.initial.currentChildOrdinal != selected.ordinals[index] ||
                    !PrepareFrontierQueueMode(engine, scratch, *service, *program, queue.frontier.initial,
                        queue.frontier.resetInitial, queue.frontier.next, queue.randomSeed,
                        queue.frontier.status == harken::QueueSequenceStepStatus::Successor,
                        context.actionQueueInitialization)) { return false; }
            }
            if (index + 1u == selected.count) {
                if (child->playable.kind != selected.terminal.kind || child->playable.stableId != selected.terminal.stableId ||
                    child->playable.expectedProgramSemanticFingerprint != selected.terminal.expectedProgramSemanticFingerprint)
                    { return false; }
                break;
            }
            if (child->playable.kind != harken::PlayableKindV1::Container ||
                !scratch.playableTreeExecutor.PrepareInstance(engine.playableInstances, harken::PlayableKind::Container, owner))
                { return false; }
            const auto slot = scratch.playableTreeExecutor.InstanceReservationCount() - 1u;
            owner = scratch.playableTreeExecutor.PreparedInstanceHandle(slot);
            epoch = scratch.playableTreeExecutor.PreparedInstanceEpoch(slot);
            service->activeLeafInstance = owner;
            ObservePreparedContent(engine, scratch.playableTreeExecutor, owner, MonitorContentFor(world, child->playable));
            cursor = child->playable;
        }
        return true;
    };
    if (!(pack ? preparePath(scratch.packPlaybackView) : preparePath(context.world))) return fail(VN_NO_VOICE);
    auto* terminalParent = services[selected.count - 1u];
    if (terminalParent == nullptr || terminalParent->scheduleTerminalChild != nullptr ||
        context.prefixOrdinals.size() != context.prefixTrackIds.size() ||
        context.prefixOrdinals.size() != context.typedPrefix.size() ||
        context.prefixOrdinals.size() > harken::kSelectionPathNodeCapacity - selected.count)
        return fail(VN_CAPABILITY_UNAVAILABLE);
    try {
        harken::detail::LogicAllocCheckpoint(harken::detail::LogicAllocSite::ActionPlayContainerStorage);
        terminalParent->scheduleTerminalChild = std::make_unique<harken::EngineScheduleAggregateChild>();
        auto& property = terminalParent->scheduleTerminalChild->properties;
        property.propertyRoot = context.propertyRoot.stableId == VnObjectId{} ? selected.outerRoot : context.propertyRoot;
        const auto count = context.prefixOrdinals.size() + selected.count;
        harken::detail::CheckedGrow(property.ordinals, count, harken::detail::LogicAllocSite::ActionPlayContainerStorage);
        harken::detail::CheckedGrow(property.trackIds, count, harken::detail::LogicAllocSite::ActionPlayContainerStorage);
        harken::detail::CheckedGrow(property.typedPrefix, count, harken::detail::LogicAllocSite::ActionPlayContainerStorage);
        property.ordinals.assign(context.prefixOrdinals.begin(), context.prefixOrdinals.end());
        property.trackIds.assign(context.prefixTrackIds.begin(), context.prefixTrackIds.end());
        property.typedPrefix.assign(context.typedPrefix.begin(), context.typedPrefix.end());
        property.ordinals.insert(property.ordinals.end(), selected.ordinals.begin(), selected.ordinals.begin() + selected.count);
        property.trackIds.resize(count);
        property.typedPrefix.insert(property.typedPrefix.end(), selected.path.begin(), selected.path.begin() + selected.count);
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return fail(VN_BACKPRESSURE); }
    auto& record = *terminalParent->scheduleTerminalChild;
    record.content = selected.terminal;
    record.stableLeafOrdinal = selected.ordinals[selected.count - 1u];
    for (std::uint32_t index = 0; index < scratch.frontierQueueCount; ++index) {
        const auto& queue = scratch.storage.frontierQueues[index];
        if (harken::Engine::SameSelectionServiceReference(queue.service, PlayableServiceReference(*terminalParent)))
            record.queueSelectionVersion = queue.initial.version;
    }
    record.sourceOffsetFrames = context.sourceOffsetFrames;
    record.musicFromEntry = context.musicFromEntry;
    if (!CaptureScheduleTargetFade(record, context.scheduleTargetFade)) return fail(VN_BACKPRESSURE);
    if (selected.sharedSelectedTerminal && !ReplaceScheduleSourceMember(context, scratch, *terminalParent, record))
        return fail(VN_BACKPRESSURE);
    if (scratch.selectionPlayCount != 0 && scratch.selectionPlays[0].Valid())
        rootService->selectionSeedProbe = engine.selectionMemory.PreparedPlaySeedProbe(scratch.selectionPlays[0]);
    if (selected.pendingNativeEntry || (selected.sharedSelectedTerminal &&
            (selected.terminal.kind == harken::PlayableKindV1::Sound ||
             selected.terminal.kind == harken::PlayableKindV1::Container))) {
        if (context.endFrame != UINT64_MAX && context.endFrame <= context.startFrame)
            return fail(VN_CAPABILITY_UNAVAILABLE);
        record.endOffsetFrames = context.endFrame == UINT64_MAX ? UINT64_MAX : context.endFrame - context.startFrame;
        record.pendingEntry = true;
        terminalParent->activeLeafInstance = 0;
        if (scratch.selectionPlayCount != 0 && scratch.selectionPlays[0].Valid())
            rootService->selectionSeedProbe = engine.selectionMemory.PreparedPlaySeedProbe(scratch.selectionPlays[0]);
        scratch.prepared = true;
        return ContainerMixedTerminalResult::Prepared;
    }
    auto childContext = context;
    BindScheduleChildPreparation(childContext, *terminalParent, record);
    childContext.preparedScheduleRoot = nullptr;
    childContext.preparedScheduleRootOwnedFlag = nullptr;
    childContext.selectionEventBegin = UINT32_MAX;
    if (!PrepareScheduleChildAttempt(context, scratch, childContext, record)) return ContainerMixedTerminalResult::Failed;
    auto* child = engine.ResolvePlayableService(record.service);
    if (child == nullptr || !harken::Engine::SameSelectionServiceReference(
            child->parentService, PlayableServiceReference(*terminalParent))) return fail(VN_REVISION_CONFLICT);
    terminalParent->frontierChildService = record.service;
    terminalParent->activeLeafInstance = child->ownerInstance;
    if (child->pendingDirectStartBinding && !scratch.initialForestPublication &&
        !context.initialNativeForestOwner.Valid() && context.actionFiring == 0) {
        for (std::uint32_t index = 0; index < selected.count; ++index) {
            services[index]->pendingDirectStartBinding = true;
            services[index]->pendingDirectEntryFrame = context.startFrame;
        }
    }
    scratch.prepared = true;
    return ContainerMixedTerminalResult::Prepared;
}

bool UsesInitialScheduleTerminal(const harken::EngineActionPlayScratch& scratch,
    const SharedInitialFrontier& frontier) noexcept {
    if (frontier.dynamicSchedule) return true;
    if (!scratch.initialForestPublication || !frontier.hasSchedule) return false;
    // The external owner has already admitted this Queue's continuation.
    if (frontier.queueSelected && scratch.initialExternalAdmission.Valid() &&
        frontier.queue.frontier.status == harken::QueueSequenceStepStatus::Successor) return false;
    return frontier.status == SharedInitialFrontierStatus::Ok ||
           frontier.status == SharedInitialFrontierStatus::ZeroWork;
}

bool DelegatesInitialQueueChild(const ContainerPreparationContext& context,
    const harken::EngineActionPlayScratch& scratch, const SharedInitialFrontier& frontier,
    const harken::ContainerProgramViewV3* program, bool directStaticSound) noexcept {
    if (frontier.status != SharedInitialFrontierStatus::Ok || program == nullptr || context.engine == nullptr) return false;
    const bool pack = scratch.packLeaseOwned || scratch.packLeaseBorrowed;
    if (program->transitionProgramIndex == UINT32_MAX) {
        if (!frontier.queueSelected) return false;
        if (frontier.queue.frontier.status != harken::QueueSequenceStepStatus::Successor &&
            !scratch.initialForestPublication && !context.parentService.Valid()) return false;
        const bool directSound = frontier.current.kind == harken::PlayableKindV1::Sound;
        if ((frontier.hasSchedule || (directSound && !context.directRoot)) &&
            !scratch.initialExternalAdmission.Valid() &&
            (pack ? HasDirectControlChild(scratch.packPlaybackView, *program)
                  : HasDirectControlChild(context.world, *program))) return true;
        if (context.parentService.Valid() &&
            frontier.current.kind == harken::PlayableKindV1::Sound) {
            const auto* parent = context.engine->ResolvePlayableService(context.parentService);
            if (parent && parent->variableControlInstance.Valid() && context.queueSignalEntryOwner.Valid()) return true;
        }
        if (frontier.current.kind == harken::PlayableKindV1::Sound && scratch.initialExternalAdmission.Valid() &&
            std::all_of(program->children, program->children + program->childCount, [&](const auto& child) {
                if (child.playable.kind == harken::PlayableKindV1::Sound) return true;
                return pack ? HasTransparentMusicSchedule(harken::PlayableExecutionAuthority::Pack(scratch.packPlaybackView),
                    scratch.packPlaybackView, child.playable) :
                    HasTransparentMusicSchedule(context.WorldAuthority(), context.world, child.playable);
            })) return false;
        if (frontier.current.kind == harken::PlayableKindV1::Container && !directStaticSound) {
            const auto* selected = pack ? FindVariableControlNestedContainer(scratch.packPlaybackView, frontier.current)
                                       : FindVariableControlNestedContainer(context.world, frontier.current);
            if (!selected) return false;
            if (scratch.initialExternalAdmission.Valid() || context.parentService.Valid()) return true;
            if (selected->mode == harken::ContainerModeV1::VariableControl)
                return frontier.queue.frontier.status == harken::QueueSequenceStepStatus::Successor ||
                    std::any_of(selected->children, selected->children + selected->childCount,
                    [](const auto& item) { return item.playable.kind != harken::PlayableKindV1::Sound; }) ||
                    std::any_of(program->children, program->children + program->childCount,
                    [](const auto& item) { return item.playable.kind != harken::PlayableKindV1::Container; });
            if (program->queueCycle == harken::QueueCycleV1::Loop) return false;
            const bool nestedQueue = selected->mode == harken::ContainerModeV1::SequenceQueue ||
                selected->mode == harken::ContainerModeV1::RandomQueue;
            if (!nestedQueue && (pack ? ReadPlayableLoopCount(scratch.packPlaybackView, selected->containerStableId)
                      : ReadPlayableLoopCount(context.world, selected->containerStableId)) != 1) return false;
            if (std::all_of(selected->children, selected->children + selected->childCount,
                    [](const auto& child) { return child.playable.kind == harken::PlayableKindV1::Sound; }) &&
                std::all_of(program->children, program->children + program->childCount, [&](const auto& item) {
                    return &item == frontier.authoredChild || item.playable.kind == harken::PlayableKindV1::Sound;
                }) && (!nestedQueue || (!pack && context.allowImmediateLane))) return false;
            return true;
        }
        // Decisions about later branches do not belong to this selection.
        // Classify their authored shapes without drawing or mutating history.
        return std::any_of(program->children, program->children + program->childCount, [&](const auto& item) {
            return pack ? NeedsQueueChildService(scratch.packPlaybackView, item.playable, *context.engine)
                        : NeedsQueueChildService(context.world, item.playable, *context.engine);
        });
    }
    if (frontier.current.kind == harken::PlayableKindV1::Sound && frontier.queueSelected) {
        const auto* next = FindQueueChild(*program, frontier.queue.frontier.next.currentChildOrdinal);
        if (!next) return false;
        const auto* rule = pack ? ResolveBasicTransitionRule(scratch.packPlaybackView, *program, frontier.current, next->playable)
            : ResolveBasicTransitionRule(context.world, *program, frontier.current, next->playable);
        if (!rule || rule->sourceExit != harken::TransitionSourceExitV1::NaturalEnd || rule->sourceFade.active == 0)
            return false;
        // Existing Queue preparation handles static targets and native targets
        // without an outgoing prelude. Retain a real Source child only when a
        // native target must be prepared before the current Sound finishes.
        auto terminal = next->playable;
        if (terminal.kind == harken::PlayableKindV1::Container &&
            !(pack ? ResolveStaticQueueChildTerminal(scratch.packPlaybackView, terminal, &terminal)
                   : ResolveStaticQueueChildTerminal(context.world, terminal, &terminal))) return true;
        if (terminal.kind != harken::PlayableKindV1::Segment && terminal.kind != harken::PlayableKindV1::Track)
            return false;
        MaterializedScheduleSet materialized{};
        const auto status = pack ? MaterializeSchedule(scratch.packPlaybackView, terminal,
            context.engine->config.mixRate.SampleRate(), context.engine->config.maxKnownScheduleLeaves,
            harken::kSelectionPathNodeCapacity, &materialized)
            : MaterializeSchedule(context.world, terminal, context.engine->config.mixRate.SampleRate(), &materialized);
        return status == ScheduleMaterializeStatus::Dynamic;
    }
    if (frontier.current.kind != harken::PlayableKindV1::Container) return false;
    const auto authority = pack ? harken::PlayableExecutionAuthority::Pack(scratch.packPlaybackView) : context.WorldAuthority();
    return pack ? HasTransparentMusicSchedule(authority, scratch.packPlaybackView, frontier.current)
                : HasTransparentMusicSchedule(authority, context.world, frontier.current);
}

ContainerMixedTerminalResult TryPrepareContainerMixedTerminal(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch, const harken::PlayableRefV1& root,
    const SharedInitialFrontier& frontier, const harken::SelectionPathNodeV1* path,
    std::uint32_t pathCount, const harken::ContainerProgramViewV3* parentProgram,
    const harken::ContainerChildProgramViewV2* authoredChild, bool delegateContainer) noexcept {
    if ((!UsesInitialScheduleTerminal(scratch, frontier) && !delegateContainer) || context.prepareMixedTerminal == nullptr)
        return ContainerMixedTerminalResult::NotHandled;
    if ((frontier.current.kind != harken::PlayableKindV1::Track &&
         frontier.current.kind != harken::PlayableKindV1::Segment &&
         !(delegateContainer && (frontier.current.kind == harken::PlayableKindV1::Container ||
             frontier.current.kind == harken::PlayableKindV1::Sound))) ||
        frontier.selectionCount > harken::kSelectionPathNodeCapacity ||
        pathCount > frontier.selectionCount || (pathCount != 0 && path == nullptr))
        return ContainerMixedTerminalResult::Failed;
    ContainerMixedTerminalRequest request{};
    request.outerRoot = root;
    request.terminal = frontier.current;
    request.count = frontier.selectionCount;
    std::copy_n(frontier.selectedOrdinals.begin(), request.count, request.ordinals.begin());
    if (pathCount != 0) std::copy_n(path, pathCount, request.path.begin());
    if (pathCount != request.count) {
        if (!frontier.queueSelected || parentProgram == nullptr || pathCount + 1u != request.count)
            return ContainerMixedTerminalResult::Failed;
        request.path[pathCount] = MakeContainerSelectionPathNode(parentProgram->containerStableId,
            request.ordinals[pathCount]);
    }
    request.parentProgram = parentProgram;
    request.authoredChild = authoredChild;
    request.queue = frontier.queue;
    request.queueSelected = frontier.queueSelected;
    // Copy frontier identity before recursion can reuse the global materialization workspace.
    return context.prepareMixedTerminal(context, scratch, request);
}

bool ResolveScheduleVariableAncestor(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& service, bool* found) noexcept {
    *found = false;
    auto parent = service.parentService;
    for (std::size_t depth = 0; parent.Valid(); ++depth) {
        if (depth >= engine.playableServices.size()) return false;
        const auto* ancestor = engine.ResolvePlayableService(parent);
        if (ancestor == nullptr) return false;
        *found = *found || ancestor->variableControlInstance.Valid();
        parent = ancestor->parentService;
    }
    return true;
}

static bool HasDirectForwardedSoundQueue(const harken::EngineActionPlayScratch& scratch) noexcept {
    if (scratch.row == nullptr || scratch.voiceStartCount != 1 || !scratch.frontierResourceService.Valid())
        return false;
    // Terminal wrappers add queue instances without adding a handoff.
    // Only the selected Sound's own queue may prepare the single successor.
    const harken::EngineFrontierQueueOwnerContext* owner = nullptr;
    for (std::uint32_t index = 0; index < scratch.frontierQueueCount; ++index) {
        const auto& queue = scratch.storage.frontierQueues[index];
        if (!queue.hasSuccessor) continue;
        if (owner != nullptr || !harken::Engine::SameSelectionServiceReference(
                queue.service, scratch.frontierResourceService)) return false;
        owner = &queue;
    }
    if (owner == nullptr || owner->program == nullptr || owner->program->transitionProgramIndex != UINT32_MAX)
        return false;
    const auto* child = FindQueueChild(*owner->program, owner->initial.currentChildOrdinal);
    return CanResolveQueueSoundTiming(child) && SamePlayableRef(child->playable, scratch.row->leaf);
}

bool PrepareScheduleContainerQueueResources(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch) noexcept {
    if (context.engine == nullptr) return false;
    if (context.directRoot && !scratch.variableControl &&
        (context.engine->voices.RenderCapacity() == 1 || !HasDirectForwardedSoundQueue(scratch))) {
        for (std::uint32_t index = 0; index < scratch.frontierQueueCount; ++index) {
            auto& queue = scratch.storage.frontierQueues[index];
            if (queue.hasSuccessor && !PrepareGenericQueueCurrent(*context.engine, scratch, queue, true))
                return false;
        }
        return true;
    }
    auto* parent = context.engine->ResolvePlayableService(context.parentService);
    ScheduleContainerPreparationOperations operations{context, *context.engine};
    operations.activeScratch = &scratch;
    if (!operations.HasPreparationAuthority(&scratch)) return false;
    ScheduleQueuePreparation schedule{context.engine, &scratch, parent, context.rootHandle,
        context.startFrame, &context.result, &context.queueProgramCapacityRefused, context.privateScheduleOwner};
    QueuePreparationEntry entry(schedule);
    if (scratch.frontierQueueCount != 0 && !RegisterCurrentFrontierVoiceOwners(*context.engine, scratch))
        return false;
    return PrepareQueueFuturesCore(entry, scratch);
}

bool PrepareVariableInitialNativeForest(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch) noexcept {
    if (context.engine == nullptr || scratch.row == nullptr || !scratch.row->InvocationValid() ||
        !scratch.row->variableControlIndependentFrontier) return false;
    if (!context.directRoot || context.initialNativeForestOwner.Valid() ||
        scratch.packLeaseOwned || scratch.packLeaseBorrowed || scratch.row->pendingImmediateEntry) return true;
    auto& engine = *context.engine;
    if (!scratch.directExecution || scratch.continuationExecution || scratch.row->parentService.Valid() ||
        scratch.storage.phase != harken::EngineFrontierAttemptPhase::Preparing) return false;
    scratch.initialForestPublication = true;
    scratch.initialNativeForestOwner = {engine.actionPlayStorage.IndexOf(scratch.storage), scratch.storage.generation};
    scratch.initialReadCutOwner = scratch.initialNativeForestOwner;
    scratch.initialNativePlacementPending = true;
    context.initialNativeForestOwner = scratch.initialNativeForestOwner;
    context.initialForestReadCutOwner = &scratch.storage;
    return IsInitialQueueRootForest(engine, scratch);
}

bool NeedsRelativeScheduleAck(const ImmediateActionPlan& plan,
    const harken::EngineActionStepPlanRow& planned) noexcept {
    const auto& target = planned.step->target;
    if (target.kind == harken::ActionTargetKindV1::Sound) return false;
    const auto& engine = *plan.engine;
    const bool pack = engine.packComposition.Authority() == harken::PackAuthorityMode::Pack;
    harken::PackPlaybackView view{};
    if (pack && (plan.postedActionLease == nullptr ||
        !engine.packComposition.PlaybackViewAtLease(*plan.postedActionLease, &view))) return false;
    const auto world = ImmediateActionPlayableWorld(plan);
    if (target.kind == harken::ActionTargetKindV1::Container) {
        const auto* root = FindCanonicalContainerProgram(engine, target.stableId, plan.postedActionLease);
        if (!root) return false;
        if (root->transitionProgramIndex != UINT32_MAX) return false;
        const auto authority = pack ? harken::PlayableExecutionAuthority::Pack(view)
                                    : harken::PlayableExecutionAuthority::Current(world);
        const auto needsAck = [&](const auto& source) {
            const auto* terminal = root;
            for (std::size_t depth = 0; depth < harken::kSelectionPathNodeCapacity; ++depth) {
                const bool queue = terminal->mode == harken::ContainerModeV1::RandomQueue ||
                                   terminal->mode == harken::ContainerModeV1::SequenceQueue;
                if (queue) {
                    if (terminal != root || plan.playCount > 1 || HasDirectControlChild(source, *terminal)) return true;
                    if (terminal->mode == harken::ContainerModeV1::RandomQueue &&
                        std::any_of(terminal->children, terminal->children + terminal->childCount,
                            [](const auto& child) { return child.playable.kind != harken::PlayableKindV1::Sound; }))
                        return true;
                    break;
                }
                // An Action writing variables fixes its selection clock at admission.
                // Leave time to arm selected children before their first interval.
                if (plan.variableWriteCount != 0 && terminal->mode == harken::ContainerModeV1::VariableControl &&
                    !HasOnlySoundChildren(*terminal)) return true;
                if (terminal->mode == harken::ContainerModeV1::VariableControl || terminal->childCount != 1 ||
                    !terminal->children || terminal->children->playable.kind != harken::PlayableKindV1::Container) break;
                terminal = FindVariableControlNestedContainer(source, terminal->children->playable);
                if (!terminal) return false;
            }
            return ContainsCompositeSelection(engine, authority, source, *root);
        };
        return pack ? needsAck(view) : needsAck(world);
    }
    const auto* property = pack ? view.ResolveProperty(ImmediateActionTargetPropertyKind(target.kind), target.stableId)
                                : FindImmediateActionPlayableProperty(world, target);
    if (!property) return false;
    const auto root = MakeImmediateActionPlayableRef(*property, target.kind == harken::ActionTargetKindV1::Track
        ? harken::PlayableKindV1::Track : harken::PlayableKindV1::Segment);
    // A single fixed Track retains its original onset. Multiple Play
    // steps share one publication when later clips need additional pages.
    return pack ? RequiresDynamicCompositeSelection(engine, view, root, plan.playCount > 1)
                : RequiresDynamicCompositeSelection(engine, world, root, plan.playCount > 1);
}

bool ActionNeedsMusicSelection(const ImmediateActionPlan& plan) noexcept {
    if (plan.playCount < 2 && plan.selectionResetCount == 0 && plan.queueResetCount == 0) return false;
    const auto& engine = *plan.engine;
    const bool pack = engine.packComposition.Authority() == harken::PackAuthorityMode::Pack;
    harken::PackPlaybackView packView{};
    if (pack && (plan.postedActionLease == nullptr ||
        !engine.packComposition.PlaybackViewAtLease(*plan.postedActionLease, &packView))) return false;
    const auto world = ImmediateActionPlayableWorld(plan);
    const auto authority = pack ? harken::PlayableExecutionAuthority::Pack(packView)
        : harken::PlayableExecutionAuthority::Current(world);
    for (std::uint32_t index = 0; index < plan.stepCount; ++index) {
        const auto& step = engine.actionStepPlanScratch[index];
        if (step.deferred || step.suppressed || step.step->opcode != harken::ActionOpcodeV1::Play) continue;
        if (step.step->target.kind == harken::ActionTargetKindV1::Track ||
            step.step->target.kind == harken::ActionTargetKindV1::Segment) {
            const auto& target = step.step->target;
            const auto* property = pack ? packView.ResolveProperty(ImmediateActionTargetPropertyKind(target.kind), target.stableId)
                : FindImmediateActionPlayableProperty(world, target);
            if (property == nullptr) continue;
            const auto root = MakeImmediateActionPlayableRef(*property, target.kind == harken::ActionTargetKindV1::Track
                ? harken::PlayableKindV1::Track : harken::PlayableKindV1::Segment);
            if (pack ? RequiresDynamicCompositeSelection(engine, packView, root)
                     : RequiresDynamicCompositeSelection(engine, world, root)) return true;
        }
        if (step.step->target.kind == harken::ActionTargetKindV1::Container) {
            const auto& target = step.step->target;
            const auto* property = pack ? packView.ResolveProperty(ImmediateActionTargetPropertyKind(target.kind), target.stableId)
                : FindImmediateActionPlayableProperty(world, target);
            if (property == nullptr) continue;
            const auto root = MakeImmediateActionPlayableRef(*property, harken::PlayableKindV1::Container);
            const harken::ContainerProgramViewV3* program = nullptr;
            const bool resolved = pack ? ResolveSharedContainerProgram(authority, packView, root, &program)
                : ResolveSharedContainerProgram(authority, world, root, &program);
            if (resolved && program != nullptr && (pack ? ContainsCompositeSelection(engine, authority, packView, *program)
                : ContainsCompositeSelection(engine, authority, world, *program))) return true;
        }
    }
    return false;
}

bool PrepareImmediateActionContainerPlay(
    ImmediateActionPlan& plan, std::uint32_t plannedStepIndex,
    harken::EngineActionPlayScratch* scratch) noexcept {
    if (scratch == nullptr || plan.engine == nullptr ||
        plannedStepIndex >= plan.stepCount) {
        return false;
    }
    harken::Engine& engine = *plan.engine;
    const auto& planned =
        engine.actionStepPlanScratch[plannedStepIndex];
    const auto& authored = *planned.step;
    if (authored.opcode != harken::ActionOpcodeV1::Play ||
        authored.target.kind != harken::ActionTargetKindV1::Container) {
        plan.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    if (!AcquireImmediateActionPlayableAnchor(plan, scratch, authored.target, plannedStepIndex)) {
        return false;
    }
    const auto world = scratch->packLeaseOwned
        ? harken::PlayableWorldViewV1{} : ImmediateActionPlayableWorld(plan);
    const auto* property =
        scratch->packLeaseOwned
            ? scratch->packPlaybackView.ResolveProperty(
                  harken::playableproperties::ContentPropertyKindV1::Container,
                  authored.target.stableId)
            : FindImmediateActionPlayableProperty(world, authored.target);
    if (property == nullptr) {
        if (scratch->packLeaseOwned) {
            (void)ReleaseImmediateActionPlayableLease(engine, scratch, &plan);
            plan.result = VN_BAD_PACK;
            return false;
        }
        plan.result = VN_UNKNOWN_ID;
        return false;
    }
    harken::PlayableRefV1 root = MakeImmediateActionPlayableRef(
        *property, harken::PlayableKindV1::Container);
    VnResult resolveFailure = VN_OK;
    if (!ResolveImmediateActionPlayableRef(
            plan, *scratch, root, &root, &resolveFailure)) {
        (void)ReleaseImmediateActionPlayableLease(engine, scratch, &plan);
        plan.result = resolveFailure;
        return false;
    }
    auto context = MakeActionContainerPreparationContext(plan, plannedStepIndex);
    context.root = root;
    ActionContainerPreparationOperations operations{plan, plannedStepIndex, context};
    return PrepareContainerExecution(context, operations, scratch);
}

bool CollectInitialScheduleTransport(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, std::uint32_t& commandCount,
    std::uint32_t& frameCount, bool& hasPagePlay) noexcept {
    return VisitInitialScheduleAttempts(engine, root, [&](auto& scratch) noexcept {
        if (scratch.row == nullptr) return false;
        const bool page = !scratch.row->pendingImmediateEntry && !scratch.row->HasFixedQueueStart();
        hasPagePlay = hasPagePlay || page;
        scratch.initialCommandBase = commandCount;
        for (std::uint32_t leaf = 0; leaf < scratch.voiceStartCount; ++leaf) {
            const auto& voice = scratch.voiceStarts[leaf];
            if (!harken::ValidatePreparedTimelineVoiceStartRoutingV1(engine, voice) ||
                (page && frameCount >= engine.actionPlayFrameScratch.size()) ||
                commandCount > engine.actionPlayCommandScratch.size() ||
                voice.commandCount > engine.actionPlayCommandScratch.size() - commandCount) return false;
            std::copy_n(voice.commands.begin(), voice.commandCount,
                engine.actionPlayCommandScratch.begin() + commandCount);
            commandCount += voice.commandCount;
            if (page) {
                const auto& row = *scratch.row;
                engine.actionPlayFrameScratch[frameCount++] = row.scheduleLeafCount > 1
                    ? engine.ReadPlayableMember(row.scheduleStorageBase + leaf).startFrame : row.startFrame;
            }
        }
        scratch.initialCommandCount = commandCount - scratch.initialCommandBase;
        return AppendPreparedQueueFutureCommands(engine, scratch, commandCount);
    });
}

bool PrepareInitialScheduleOwners(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, harken::LogicCommitSequence sequence) noexcept {
    return VisitInitialScheduleAttempts(engine, root, [&](auto& scratch) noexcept {
        if (scratch.row == nullptr || !scratch.prepared) return false;
        return scratch.frontierOwnerLedgerComplete || (scratch.variableControl
            ? PrepareInitialVariableControlOwners(engine, &scratch)
            : PrepareOriginalSingleNonVariableOwners(engine, scratch, sequence));
    });
}

bool PrepareMixedScheduleExecution(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch) noexcept {
    const bool music = scratch.storage.scheduleAggregatePlan && scratch.storage.scheduleAggregatePlan->musicTree;
    if (context.engine == nullptr ||
        (context.root.kind != harken::PlayableKindV1::Track &&
         context.root.kind != harken::PlayableKindV1::Segment &&
         !(context.root.kind == harken::PlayableKindV1::Container && scratch.storage.scheduleAggregatePlan != nullptr &&
           (scratch.storage.scheduleAggregatePlan->ordinary != nullptr || music)))) return false;
    auto& engine = *context.engine;
    const bool pack = scratch.packLeaseOwned || scratch.packLeaseBorrowed;
    if (!music && context.root.kind != harken::PlayableKindV1::Container) {
    harken::EngineScheduleChildPropertyContext prefix;
    try {
        prefix.propertyRoot = context.propertyRoot.stableId != VnObjectId{} ? context.propertyRoot : context.root;
        prefix.ordinals.assign(context.prefixOrdinals.begin(), context.prefixOrdinals.end());
        prefix.trackIds.assign(context.prefixTrackIds.begin(), context.prefixTrackIds.end());
        prefix.typedPrefix.assign(context.typedPrefix.begin(), context.typedPrefix.end());
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); context.result = VN_BACKPRESSURE; return false; }
    const auto status = [&] {
        if (context.musicQueueExhausted) {
            try {
                scratch.storage.scheduleAggregatePlan = std::make_unique<harken::EngineScheduleAggregateState>();
                scratch.storage.scheduleAggregatePlan->hasZeroWorkCompletion = true;
                return ScheduleMaterializeStatus::ZeroWork;
            } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return ScheduleMaterializeStatus::Capacity; }
        }
        return pack
        ? PrepareMixedSchedulePlan(scratch.packPlaybackView, context.root, engine.config.mixRate.SampleRate(),
            engine.config.maxKnownScheduleLeaves, harken::WorldCapacitySummaryV1{}.maxTrackSegmentScheduleDepth,
            scratch, &prefix, context.sourceOffsetFrames, context.musicFromEntry, context.scheduleChild)
        : PrepareMixedSchedulePlan(context.world, context.root, engine.config.mixRate.SampleRate(),
            engine.config.maxKnownScheduleLeaves, harken::WorldCapacitySummaryV1{}.maxTrackSegmentScheduleDepth,
            scratch, &prefix, context.sourceOffsetFrames, context.musicFromEntry, context.scheduleChild);
    }();
    if ((status != ScheduleMaterializeStatus::Ok && status != ScheduleMaterializeStatus::ZeroWork) ||
        scratch.storage.scheduleAggregatePlan == nullptr) {
        context.result = status == ScheduleMaterializeStatus::Capacity ? VN_BACKPRESSURE : VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    if (!PrepareTrackRepeat(scratch)) {
        context.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    if (context.root.kind == harken::PlayableKindV1::Segment) context.musicFromEntry = false;
    if (context.endFrame != UINT64_MAX) {
        auto& plan = *scratch.storage.scheduleAggregatePlan;
        const auto duration = context.endFrame > context.startFrame
            ? context.endFrame - context.startFrame : 0;
        if (plan.music != nullptr) {
            plan.music->inheritedEndOffsetFrames = duration;
            plan.music->finalEndOffsetFrames = std::min(plan.music->finalEndOffsetFrames, duration);
            if (plan.music->nextPassOffsetFrames >= duration)
                plan.music->finalPassMaterialized = true;
        }
        if (plan.trackRepeat != nullptr) {
            auto& repeat = *plan.trackRepeat;
            repeat.inheritedEndOffsetFrames = duration;
            repeat.finalEndOffsetFrames = std::min(repeat.finalEndOffsetFrames, duration);
        }
        const auto before = plan.children.size();
        std::erase_if(plan.children, [&](const auto& child) noexcept {
            return child.startOffsetFrames >= duration;
        });
        for (auto& child : plan.children)
            child.endOffsetFrames = std::min(child.endOffsetFrames, duration);
        if (before != plan.children.size()) {
            plan.hasZeroWorkCompletion = true;
            plan.zeroWorkCompletionOffsetFrames = duration;
        } else if (plan.hasZeroWorkCompletion) {
            plan.zeroWorkCompletionOffsetFrames = std::min(plan.zeroWorkCompletionOffsetFrames, duration);
        }
    }
    }
    const auto& plan = *scratch.storage.scheduleAggregatePlan;
    if (plan.music != nullptr && plan.music->timeline.playCount != 0 &&
        plan.music->finalEndOffsetFrames > UINT64_MAX - context.startFrame) {
        context.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    const bool needsFeatureArrays = context.root.kind == harken::PlayableKindV1::Container ||
        scratch.initialForestPublication || scratch.initialExternalAdmission.Valid() ||
        scratch.nativeEntryDomain || scratch.nativeEntryForestRoot ||
        scratch.initialNativeForestOwner.Valid() || scratch.queueSignalEntryOwner.Valid();
    auto* row = engine.PrepareFreePlayableService(needsFeatureArrays);
    const auto kind = context.root.kind == harken::PlayableKindV1::Track
        ? harken::PlayableKind::Track : context.root.kind == harken::PlayableKindV1::Container
            ? harken::PlayableKind::Container : harken::PlayableKind::Segment;
    ScheduleContainerPreparationOperations operations{context, engine};
    operations.activeScratch = &scratch;
    if (row == nullptr) {
        context.result = VN_NO_VOICE;
        return false;
    }
    if (!(context.parentInstance != 0 || context.directRoot
            ? operations.PrepareRoot(kind, context.playbackRequest, context.emitterOrigin, scratch)
            : PreparePlayableExecution(engine, &scratch, kind, context.playbackRequest, context.emitterOrigin))) {
        context.result = VN_NO_VOICE;
        return false;
    }
    if (scratch.storage.schedulePreparedRoot == nullptr)
        scratch.storage.schedulePreparedRoot = &scratch.instance;
    const auto& preparedRoot = *scratch.storage.schedulePreparedRoot;
    harken::PlayableRootMetadata metadata{};
    metadata.projectId = pack ? scratch.packPlaybackView.ProjectId() : context.world.identity.projectId;
    metadata.definitionKind = kind;
    metadata.definitionStableId = context.root.stableId;
    metadata.programSemanticFingerprint = context.root.expectedProgramSemanticFingerprint;
    metadata.worldGeneration = pack ? scratch.packLease.compositeGeneration : context.world.generation;
    metadata.invocationEmitter = context.emitter;
    metadata.actionFiring = context.actionFiring;
    metadata.actionExecutionOrdinal = context.entry.executionOrdinal;
    if (!scratch.playableTreeExecutor.SetPreparedRootMetadata(engine.playableInstances,
            PreparedServiceMetadata(metadata, engine.ResolvePlayableService(context.parentService)))) return false;
    ObservePreparedContent(engine, scratch.playableTreeExecutor, preparedRoot.Handle(),
        pack ? MonitorContentFor(scratch.packPlaybackView, context.root) : MonitorContentFor(context.world, context.root));
    const bool serviceReady = context.parentInstance == 0
        ? PreparePlayableServiceRow(engine, *row, preparedRoot.Handle(), preparedRoot.ScheduleEpoch(),
            nullptr, nullptr, &scratch.storage, nullptr, needsFeatureArrays)
        : operations.PrepareService(engine, *row, preparedRoot.Handle(), preparedRoot.ScheduleEpoch(),
            nullptr, nullptr, &scratch.storage, nullptr, needsFeatureArrays);
    if (!serviceReady) { context.result = VN_BACKPRESSURE; return false; }
    scratch.row = row;
    row->parentChildOrdinal = context.parentChildOrdinal;
    scratch.prepared = true;
    scratch.authorityOwnerContext.service = row;
    row->actionPrepared = true;
    row->rootInstance = preparedRoot.Handle();
    row->root = context.root;
    row->leaf = context.root;
    row->ticket = context.materializationSequence != 0 ? context.materializationSequence
        : context.originalSingleIssue.Valid() ? context.originalSingleIssue.Sequence()
        : context.deferredChildIdentity.Sequence();
    row->startFrame = context.startFrame;
    row->pendingDirectStartBinding = false;
    row->pendingDirectEntryFrame = 0;
    row->schedule.ownerInstance = row->rootInstance;
    row->schedule.ownerInstanceScheduleEpoch = row->ownerEpoch;
    row->schedule.transactionId = row->ticket;
    row->Invocation().playbackRequest = context.playbackRequest;
    row->Invocation().emitterOrigin = context.emitterOrigin;
    row->Invocation().invocationEmitter = context.emitter;
    row->Invocation().scheduleCallerSeed = context.callerSeed;
    row->Invocation().actionFiring = context.actionFiring;
    if (!row->parentService.Valid())
        row->Invocation().actionExecutionOrdinal = context.entry.executionOrdinal;
    row->Invocation().worldGeneration = metadata.worldGeneration;
    row->Invocation().projectId = metadata.projectId;
    if (context.parentInstance == 0 && row->Invocation().schedulePublicRoot == 0) {
        row->Invocation().schedulePublicRoot = row->rootInstance;
        row->Invocation().schedulePublicRootEpoch = row->ownerEpoch;
    }
    row->scheduleAggregate = std::move(scratch.storage.scheduleAggregatePlan);
    if (context.scheduleChild != nullptr) context.scheduleChild->service = PlayableServiceReference(*row);
    auto& aggregate = *row->scheduleAggregate;
    if (!music && !PrepareScheduleSourceCohortMetadata(context, *row, pack)) return false;
    if (!ReserveScheduleAttemptChildren(scratch, aggregate.children.size())) {
        context.result = VN_BACKPRESSURE;
        return false;
    }
    if (!music && context.initialSelectionEventCursor == nullptr) {
        const std::uint64_t domain = static_cast<std::uint64_t>(engine.actionPlayScratch.size()) *
            harken::kSelectionPathNodeCapacity;
        const std::uint64_t base = 0x80000000ull + domain * context.entry.executionOrdinal;
        if (base > UINT32_MAX || domain > UINT32_MAX - base) {
            context.result = VN_BACKPRESSURE;
            return false;
        }
        scratch.storage.scheduleChildren->selectionEventNext = static_cast<std::uint32_t>(base);
        context.initialSelectionEventCursor = &scratch.storage.scheduleChildren->selectionEventNext;
    }
    for (auto& record : aggregate.children) {
        if (music && record.pendingEntry) continue;
        record.musicFromEntry = context.musicFromEntry;
        ContainerPreparationContext childContext = context;
        BindScheduleChildPreparation(childContext, *row, record);
        childContext.preparedScheduleRoot = nullptr;
        childContext.preparedScheduleRootOwnedFlag = nullptr;
        if (!ResolveScheduleAggregateChildFrames(record, context.startFrame,
                &childContext.startFrame, &childContext.endFrame)) return false;
        childContext.endFrame = std::min(childContext.endFrame, context.endFrame);
        if ((context.initialAdmissionGroup.Valid() || context.queueSignalEntryOwner.Valid() || context.initialNativeForestOwner.Valid()) &&
            childContext.startFrame > context.startFrame && childContext.startFrame >= engine.timelinePool.WindowEndFrame() &&
            record.content.kind == harken::PlayableKindV1::Sound) {
            record.pendingEntry = true;
            continue;
        }
        if (record.content.kind == harken::PlayableKindV1::Sound && row->scheduleSourceSyncOwner.Valid()) {
            std::uint64_t initialFrame = 0;
            if (!ResolveSharedScheduleInitialBoundary(engine, scratch.initialNativeForestOwner, *row, &initialFrame)) return false;
            if (childContext.startFrame > initialFrame) {
                record.pendingEntry = true;
                continue;
            }
        }
        if (record.sourceCohort != nullptr) {
            if (record.content.kind == harken::PlayableKindV1::Sound &&
                (row->scheduleSourceSyncOwner.Valid() || InitialNativePlacementOwner(engine, scratch) != nullptr)) {
                record.pendingEntry = true;
                continue;
            }
        }
        const auto earliestNativeEntry = QueueEarliestContinuationFrame(engine);
        const auto entryBlock = static_cast<std::uint64_t>(engine.config.blockFrames);
        const auto* owner = FindFrontierAttempt(engine, context.initialNativeForestOwner);
        const bool sharesEntry = owner && owner->row && owner->row->InvocationValid() &&
            owner->row->Invocation().actionFiring != 0 && owner->row->startFrame == childContext.startFrame;
        const bool canWaitForOwnEntry = !sharesEntry && entryBlock != 0 && earliestNativeEntry <= UINT64_MAX - entryBlock &&
            childContext.startFrame >= earliestNativeEntry + entryBlock;
        if (((context.queueSignalEntryOwner.Valid() || context.initialNativeForestOwner.Valid() || context.initialAdmissionGroup.Valid()) ? canWaitForOwnEntry
                : !scratch.initialForestPublication && context.initialForestReadCutOwner == nullptr &&
                    childContext.startFrame > context.ReadFrame(context.startFrame)) &&
            record.content.kind == harken::PlayableKindV1::Container) {
            const harken::ContainerProgramViewV3* control = nullptr;
            const auto authority = pack ? harken::PlayableExecutionAuthority::Pack(scratch.packPlaybackView)
                : harken::PlayableExecutionAuthority::Current(context.world);
            const bool resolved = pack
                ? ResolveSharedContainerProgram(authority, scratch.packPlaybackView, record.content, &control)
                : ResolveSharedContainerProgram(authority, context.world, record.content, &control);
            if (!resolved || control == nullptr) return false;
            const bool nativeQueue = (context.initialNativeForestOwner.Valid() ||
                context.queueSignalEntryOwner.Valid() || (context.initialAdmissionGroup.Valid() && childContext.startFrame >= engine.timelinePool.WindowEndFrame()) || record.sourceCohort != nullptr) &&
                (control->mode == harken::ContainerModeV1::SequenceQueue ||
                 control->mode == harken::ContainerModeV1::RandomQueue);
            if (control->mode == harken::ContainerModeV1::VariableControl || nativeQueue || (childContext.startFrame > context.startFrame && childContext.startFrame >= engine.timelinePool.WindowEndFrame() &&
                (pack ? IsOrdinarySoundTree(authority, scratch.packPlaybackView, record.content)
                      : IsOrdinarySoundTree(authority, context.world, record.content)))) {
                record.pendingEntry = true;
                continue;
            }
        }
        if (!PrepareScheduleChildAttempt(context, scratch, childContext, record)) return false;
    }
    if (aggregate.hasZeroWorkCompletion) {
        if (aggregate.zeroWorkCompletionOffsetFrames > UINT64_MAX - context.startFrame) return false;
        row->hasZeroWorkCompletion = true;
        row->zeroWorkCompletionFrame = std::min(context.endFrame,
            context.startFrame + aggregate.zeroWorkCompletionOffsetFrames);
    }
    if (aggregate.trackRepeat != nullptr && aggregate.trackRepeat->sourceOffsetFrames != 0 &&
        !aggregate.trackRepeat->finalPassMaterialized && context.endFrame > context.startFrame) {
        bool firstRoundStillActive = false;
        if (!VisitInitialScheduleAttempts(engine, scratch, [&](const auto& child) noexcept {
                if (!child.prepared || child.row == nullptr) return false;
                firstRoundStillActive |= child.voiceStartCount != 0 ||
                    (child.row->hasZeroWorkCompletion && child.row->zeroWorkCompletionFrame > context.startFrame);
                if (child.row->scheduleAggregate != nullptr) {
                    // Deferred descendants retain their real authored onset even
                    // before their own selection and voice preparation are due.
                    child.row->scheduleAggregate->VisitChildren([&](const auto& entry) noexcept {
                        firstRoundStillActive |= child.row->startFrame > context.startFrame ||
                            entry.startOffsetFrames > context.startFrame - child.row->startFrame;
                        return true;
                    });
                }
                return true;
            })) return false;
        if (!firstRoundStillActive) {
            // An empty first-round crop cannot identify a later natural round.
            // The original private forest owns rollback of all prepared children.
            context.result = VN_CAPABILITY_UNAVAILABLE;
            return false;
        }
    }
    return true;
}

template <typename Operations>
bool PrepareStaticScheduleExecution(
    ContainerPreparationContext& context, Operations& operations,
    harken::EngineActionPlayScratch* scratch,
    const MaterializedScheduleSet& materialized, bool markerOnly) noexcept {
    if (scratch == nullptr || context.engine == nullptr) return false;
    auto& engine = *context.engine;
    const auto& planned = context.entry;
    const auto& root = context.root;
    const auto rootKind = root.kind;
    const auto world = context.world;
    std::vector<harken::CapturedTimelineVoiceInstall> captures;
    if (!scratch->playableTreeExecutor.PrepareReservationCount(materialized.leafCount) ||
        !scratch->storage.ownerLedger.PrepareDomain(harken::FrontierOwnerKind::Voice, materialized.leafCount)) {
        (void)operations.ReleaseLease(scratch);
        context.result = VN_BACKPRESSURE;
        return false;
    }
    bool allocationRefused = false;
#if defined(HARKEN_TEST_CORE_INJECTION)
    allocationRefused = materialized.leafCount != 0 && engine.forcePreparedScheduleAllocationFailureForTest;
#endif
    if (!allocationRefused) {
        try {
            harken::detail::CheckedGrow(captures, materialized.leafCount,
                harken::detail::LogicAllocSite::CapturedScheduleVoices);
            captures.resize(materialized.leafCount);
        } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
            allocationRefused = true;
        }
    }
    if (allocationRefused) {
        if (context.directFailure != nullptr) *context.directFailure = harken::PlayableStartStatus::Capacity;
        if (scratch->packLeaseOwned) {
            (void)operations.ReleaseLease(scratch);
        }
        context.result = VN_BACKPRESSURE;
        return false;
    }
    for (std::uint32_t index = 0;
         index < materialized.leafCount; ++index) {
        const harken::PlayableStartStatus status =
            scratch->packLeaseOwned
                ? CaptureScheduleLeafStart(
                      engine, scratch->packPlaybackView, root,
                      materialized.leaves[index], &scratch->packLease,
                      &captures[index])
                : CaptureScheduleLeafStart(
                      engine, world, root, materialized.leaves[index],
                      nullptr, &captures[index]);
        if (status != harken::PlayableStartStatus::Accepted) {
            if (context.directFailure != nullptr) *context.directFailure = status;
            if (scratch->packLeaseOwned) {
                (void)operations.ReleaseLease(scratch);
                context.result =
                    status == harken::PlayableStartStatus::Capacity
                        ? VN_NO_VOICE
                        : (status == harken::PlayableStartStatus::MediaMismatch ||
                           status == harken::PlayableStartStatus::InvalidInput)
                              ? VN_BAD_PACK
                              : MapImmediateActionPlayStatus(status);
                return false;
            }
            context.result = MapImmediateActionPlayStatus(status);
            return false;
        }
    }

    const std::uint64_t baseStartFrame =
        context.startFrame;
    std::uint64_t zeroWorkCompletionFrame = 0;
    if (!ResolveZeroWorkCompletionFrame(
            materialized, baseStartFrame, &zeroWorkCompletionFrame)) {
        (void)operations.ReleaseLease(scratch);
        context.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    const bool pendingImmediateEntry = operations.AllowsSingleImmediateEntry() && !markerOnly &&
        !materialized.hasZeroWorkCompletion &&
        PendingImmediateOffsetsFit(engine, materialized);
    const harken::PlayableStartStatus preflight = markerOnly
        ? harken::PlayableStartStatus::Accepted
        : PreflightCapturedScheduleLeafStarts(
              engine, materialized, captures, baseStartFrame, pendingImmediateEntry);
    if (preflight != harken::PlayableStartStatus::Accepted) {
        if (context.directFailure != nullptr) *context.directFailure = preflight;
        (void)operations.ReleaseLease(scratch);
        context.result = MapImmediateActionPlayStatus(preflight);
        return false;
    }

    auto* row = engine.PrepareFreePlayableService();
    const harken::PlayableKind instanceKind =
        rootKind == harken::PlayableKindV1::Track
            ? harken::PlayableKind::Track
            : harken::PlayableKind::Segment;
    if (row == nullptr ||
        !operations.PrepareRoot(
            instanceKind, context.playbackRequest, context.emitterOrigin, *scratch)) {
        (void)operations.ReleaseLease(scratch);
        context.result = VN_NO_VOICE;
        return false;
    }
    harken::PlayableRootMetadata rootMetadata{};
    rootMetadata.projectId = scratch->packLeaseOwned
        ? scratch->packPlaybackView.ProjectId() : world.identity.projectId;
    rootMetadata.definitionKind = instanceKind;
    rootMetadata.definitionStableId = root.stableId;
    rootMetadata.programSemanticFingerprint =
        root.expectedProgramSemanticFingerprint;
    rootMetadata.worldGeneration = scratch->packLeaseOwned
        ? scratch->packLease.compositeGeneration : world.generation;
    rootMetadata.invocationEmitter = context.emitter;
    rootMetadata.actionFiring =
        context.actionFiring;
    rootMetadata.actionExecutionOrdinal = planned.executionOrdinal;
    if (!scratch->playableTreeExecutor.SetPreparedRootMetadata(
            engine.playableInstances, PreparedServiceMetadata(rootMetadata,
                engine.ResolvePlayableService(context.parentService)))) {
        scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        (void)operations.ReleaseLease(scratch);
        context.result = VN_DEVICE_ERROR;
        return false;
    }
    ObservePreparedContent(engine, scratch->playableTreeExecutor, scratch->instance.Handle(),
        scratch->packLeaseOwned ? MonitorContentFor(scratch->packPlaybackView, root)
                                : MonitorContentFor(world, root));
    for (std::uint32_t index = 0; index < materialized.leafCount; ++index) {
        if (!scratch->playableTreeExecutor.PrepareInstance(engine.playableInstances,
                harken::PlayableKind::Sound, scratch->instance.Handle())) {
            (void)scratch->playableTreeExecutor.Cancel(engine.playableInstances);
            (void)operations.ReleaseLease(scratch);
            context.result = VN_NO_VOICE;
            return false;
        }
        const auto leafInstance = scratch->playableTreeExecutor.PreparedInstanceHandle(index);
        ObservePreparedContent(engine, scratch->playableTreeExecutor, leafInstance,
            scratch->packLeaseOwned ? MonitorContentFor(scratch->packPlaybackView, materialized.leaves[index].leaf)
                                    : MonitorContentFor(world, materialized.leaves[index].leaf));
    }

    if (!operations.PrepareService(engine, *row, scratch->instance.Handle(),
                                  scratch->instance.ScheduleEpoch(), nullptr, nullptr, &scratch->storage)) {
        (void)scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        (void)operations.ReleaseLease(scratch);
        context.result = VN_NO_VOICE;
        return false;
    }
    scratch->authorityOwnerContext.service = row;
    const PlayableStorageBases bases =
        StorageBasesForRow(engine, *row);
    const std::size_t memberBase = bases.member;
    if (memberBase > UINT32_MAX ||
        captures.size() != materialized.leafCount ||
        materialized.leafCount > harken::kMaxKnownScheduleLeaves ||
        memberBase + materialized.leafCount >
            engine.PlayableMemberCount()) {
        scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        const auto reset = ResetPlayableStartRow(engine, *row);
        if (reset == PlayableStartResetResult::Released)
            (void)operations.ReleaseLease(scratch);
        else
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        context.result = reset == PlayableStartResetResult::Released
            ? VN_DEVICE_ERROR : VN_RUNTIME_RECREATE_REQUIRED;
        return false;
    }
    const harken::LogicCommitSequence currentSequence =
        engine.logicCommits.Current();
    if (currentSequence == UINT64_MAX) {
        scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        if (ResetPlayableStartRow(engine, *row) ==
            PlayableStartResetResult::Released)
            (void)operations.ReleaseLease(scratch);
        else
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        context.result = VN_RUNTIME_RECREATE_REQUIRED;
        return false;
    }
    const harken::LogicCommitSequence provisionalSequence =
        operations.CommitSequence(currentSequence);
    row->actionPrepared = true;
    row->rootInstance = scratch->instance.Handle();
    row->Invocation().playbackRequest = context.playbackRequest;
    row->Invocation().emitterOrigin = context.emitterOrigin;
    row->Invocation().invocationEmitter = context.emitter;
    row->Invocation().actionFiring =
        context.actionFiring;
    if (!row->parentService.Valid())
        row->Invocation().actionExecutionOrdinal = planned.executionOrdinal;
    row->ticket = provisionalSequence;
    row->Invocation().projectId = rootMetadata.projectId;
    row->Invocation().worldGeneration =
        scratch->packLeaseOwned ? scratch->packLease.compositeGeneration
                                : world.generation;
    row->root = root;
    row->scheduleStorageBase = static_cast<std::uint32_t>(memberBase);
    row->scheduleLeafCount = materialized.leafCount;
    row->usesCapturedScheduleVoices = true;
    row->capturedScheduleVoices = std::move(captures);
    row->pendingDirectStartBinding = context.directRoot && !markerOnly;
    row->pendingDirectEntryFrame = row->pendingDirectStartBinding ? baseStartFrame : 0;
    row->pendingImmediateEntry = pendingImmediateEntry;
    if (pendingImmediateEntry) engine.SetPlayableServiceCohortRoot(*row, context.rootHandle);
    SetPendingImmediateEntryWork(engine, *row, pendingImmediateEntry || row->queueTimingPending);
    row->pendingFutureCount = markerOnly ? 1u : materialized.leafCount;
    row->startFrame = markerOnly
        ? zeroWorkCompletionFrame
        : baseStartFrame + materialized.leaves[0].startOffsetFrames;
    row->zeroWorkMarker = markerOnly;
    row->hasZeroWorkCompletion =
        !markerOnly && materialized.hasZeroWorkCompletion;
    row->zeroWorkCompletionFrame =
        markerOnly ? 0 : zeroWorkCompletionFrame;
    row->runtimeProgram.generation = row->rootInstance;
    row->runtimeProgram.payloads = &row->payload;
    row->runtimeProgram.payloadCount = materialized.leafCount;
    row->schedule.ownerInstance = row->rootInstance;
    row->schedule.ownerInstanceScheduleEpoch =
        scratch->instance.ScheduleEpoch();
    row->schedule.transactionId = provisionalSequence;
    row->schedule.entryAnchorFrame = row->startFrame;
    row->schedule.events = &row->event;
    row->schedule.eventCount = materialized.leafCount;
    row->schedule.runtimeProgram = {row->rootInstance,
                                    &row->runtimeProgram};
    scratch->row = row;
    operations.BindAttemptOrigin(*scratch);
    scratch->prepared = true;

    if (!engine.PrepareNativeVoiceSide(*scratch, false, materialized.leafCount)) {
        context.result = VN_BACKPRESSURE;
        (void)operations.Release(scratch);
        return false;
    }
    if (materialized.leafCount > 1u) {
        row->QueuePayload().queueCurrentProgramBank = ReserveQueueProgramBank(engine,
            {materialized.leafCount, materialized.leafCount});
        if (row->QueuePayload().queueCurrentProgramBank == nullptr) {
            context.result = VN_BACKPRESSURE;
            (void)operations.Release(scratch);
            return false;
        }
        row->QueuePayload().queueCurrentPrograms = {0, materialized.leafCount};
    }
    auto* const currentBank = row->QueuePayload().queueCurrentProgramBank;
    auto* const payloads = currentBank != nullptr ? currentBank->payloads.data()
        : &row->payload;
    auto* const events = currentBank != nullptr ? currentBank->events.data()
        : &row->event;
    auto* const runtimes = currentBank != nullptr ? currentBank->runtimes.data()
        : &row->runtimeProgram;
    auto* const schedules = currentBank != nullptr ? currentBank->schedules.data()
        : &row->schedule;
    row->runtimeProgram.payloads = payloads;
    row->schedule.events = events;
    harken::StableStoragePreparation relationBacking;
    if (!engine.PrepareMemberRelationWrite(materialized.leafCount, &relationBacking)) {
        context.result = VN_BACKPRESSURE;
        (void)operations.Release(scratch);
        return false;
    }
    const auto relationUse = relationBacking.Use();
    for (std::uint32_t index = 0;
         index < materialized.leafCount; ++index) {
        const std::size_t memberSlot = memberBase + index;
        const auto& source = materialized.leaves[index];
        const auto voice = row->capturedScheduleVoices[index].Input();
        const auto leafInstance = scratch->playableTreeExecutor.PreparedInstanceHandle(index);
        const auto leafEpoch = scratch->playableTreeExecutor.PreparedInstanceEpoch(index);
        std::size_t physicalSlot = 0;
        if (!PreparePlayableMemberStorage(engine, *row, memberSlot,
                leafInstance, leafEpoch, &physicalSlot) || physicalSlot != memberSlot) {
            context.result = VN_NO_VOICE;
            (void)operations.Release(scratch);
            return false;
        }
        const std::uint64_t startFrame =
            baseStartFrame + source.startOffsetFrames;
        const TimelineVoiceInstallResult installed =
            InstallTimelineVoiceStart(
                engine, voice, leafInstance, startFrame,
                row->rootInstance, row->rootInstance, nullptr, nullptr, {}, UINT16_MAX,
                nullptr, &scratch->voiceStarts[index], nullptr, row,
                nullptr, row->pendingImmediateEntry || row->pendingDirectStartBinding,
                row->pendingDirectStartBinding && voice.facts->streamed, false, false,
                nullptr, {}, false, 0);
        if (scratch->voiceStarts[index].prepared) scratch->voiceStartCount = index + 1u;
        if (installed.status != VN_OK) {
            context.result = installed.status;
            (void)operations.Release(scratch);
            return false;
        }
        engine.MutablePlayableMember(memberSlot).voice = row->capturedScheduleVoices[index].Share();
        engine.MutablePlayableMember(memberSlot).leaf = source.leaf;
        engine.MutablePlayableMember(memberSlot).arm = installed.armToken;
        engine.MutablePlayableMember(memberSlot).render =
            installed.renderHandle;
        engine.MutablePlayableMember(memberSlot).startFrame = startFrame;
        engine.MutablePlayableMember(memberSlot).release = installed.releaseObserver;
        engine.SetPlayableMemberCompletion(memberSlot,
            {leafInstance, leafEpoch, installed.sourceTerminal});
        engine.MutablePlayableMember(memberSlot).monitorSelection = installed.monitorSelection;
        auto& payload = payloads[index];
        payload = {};
        payload.kind = harken::TimelineEventKind::Start;
        payload.target = voice.facts->target;
        auto& event = events[index];
        event = {};
        event.frameOffsetFromEntry = static_cast<std::int64_t>(
            startFrame - row->startFrame);
        event.logicCommitSequence = provisionalSequence;
        event.executionOrdinal = planned.executionOrdinal;
        event.eventIndex = index;
        event.transactionOrdinal = planned.executionOrdinal;
        event.subeventPhase = 20;
        event.armToken = installed.armToken;
        auto& runtime = runtimes[index];
        runtime = {};
        runtime.generation = row->rootInstance;
        runtime.payloads = &payload;
        runtime.payloadCount = 1;
        auto& schedule = schedules[index];
        schedule = {};
        schedule.ownerInstance = row->rootInstance;
        schedule.ownerInstanceScheduleEpoch =
            scratch->instance.ScheduleEpoch();
        schedule.transactionId = provisionalSequence;
        schedule.entryAnchorFrame = row->startFrame;
        schedule.events = &event;
        schedule.eventCount = 1;
        schedule.runtimeProgram = {row->rootInstance, &runtime};
        schedule.armToken = installed.armToken;
        if (currentBank != nullptr &&
            (RetainQueueProgramMemberAt(engine, *currentBank, currentBank->programCount, *row, memberSlot) == nullptr ||
             FreezeQueueProgram(engine, *currentBank, schedule) == nullptr)) {
            context.result = VN_DEVICE_ERROR;
            (void)operations.Release(scratch);
            return false;
        }
    }
    if (currentBank != nullptr &&
        !FreezeQueueAggregate(*currentBank, row->schedule, 0, materialized.leafCount)) {
        context.result = VN_DEVICE_ERROR;
        (void)operations.Release(scratch);
        return false;
    }
    if (!markerOnly) {
        row->activeLeafInstance = scratch->playableTreeExecutor.PreparedInstanceHandle(0);
        row->leaf = engine.ReadPlayableMember(memberBase).leaf;
        row->arm = engine.ReadPlayableMember(memberBase).arm;
        if (materialized.leafCount == 1u) {
            row->schedule.armToken = row->arm;
        }
        row->renderHandle =
            engine.ReadPlayableMember(memberBase).render;
        row->releaseObserver =
            engine.ReadPlayableMember(memberBase).release;
        row->monitorSelection = engine.ReadPlayableMember(memberBase).monitorSelection;
    } else {
        row->leaf = root;
        row->activeLeafInstance = row->rootInstance;
    }
    if (!operations.RecordStep(*row)) {
        (void)operations.Release(scratch);
        context.result = VN_DEVICE_ERROR;
        return false;
    }
    return true;
}

// A fixed Direct queue needs the same audio-clock transport for its
// initial sound and its already prepared conditional successor.
static bool PrepareDirectQueueLane(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::LogicCommitSequence sequence) noexcept {
    const auto& program = FrozenInitialQueueProgram(row, 0, row.schedule);
    harken::ImmediateLaneEvent event{};
    std::uint32_t count = 0;
    if (!AppendQueueLaneProgram(program, {&event, 1}, count) || count != 1) return false;
    event.armProgramGeneration = program.runtimeProgram.programGeneration;
    event.event.logicCommitSequence = sequence;
    event.event.transactionId = sequence;
    try {
        row.sourceStartLanes.push_back(std::make_unique<harken::EngineSourceStartLane>());
    } catch (...) {
        harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return false;
    }
    auto& held = *row.sourceStartLanes.back();
    held.onset = event.fixedFrame;
    if (!engine.immediateActionLane.Reserve(row.rootInstance, {1, 0, 0, 1}, &held.lane, &held.original)) {
        row.sourceStartLanes.pop_back();
        return false;
    }
    if (!engine.immediateActionLane.Prepare(held.lane, &event, 1) ||
        !engine.immediateActionLane.TryPlaceExactPrivate(held.lane, held.onset)) {
        ServiceSourceStartLanes(engine, row, true);
        return false;
    }
    return true;
}

harken::PlayableStartResult PrepareDirectPlayableStart(
    harken::Engine& engine, const harken::PlayableWorldViewV1& world,
    const harken::PlayableStartRequest& request, std::uint64_t admittedFrame) noexcept {
    using Status = harken::PlayableStartStatus;
    harken::PlayableStartResult result{};
    harken::LogicCommitCoordinator::PreparedIssue issue;
    harken::ActionFiringTable::PreparedChildIdentity noChild;
    VnResult failure = VN_OK;
    Status directFailure = Status::Accepted;
    bool queueCapacity = false;
    harken::EngineFrontierAttemptToken token{};
    const bool scheduleRoot = request.root.kind == harken::PlayableKindV1::Track ||
        request.root.kind == harken::PlayableKindV1::Segment;
    auto* scratch = AcquireFrontierAttempt(engine, &token, true, !scheduleRoot);
    if (scratch == nullptr) { result.status = Status::Backpressure; return result; }
    scratch->directExecution = true;
    scratch->directExposureOwnerContext = {&engine, scratch};
    for (std::uint32_t index = 0; index < scratch->selectionOwnerContexts.size(); ++index)
        scratch->selectionOwnerContexts[index] = {&engine.selectionMemory, &scratch->selectionPlays[index], false};
    const auto fail = [&](VnResult reason, bool committed = false) noexcept {
        if (scratch->directCommandsReserved) {
            engine.commands.CancelReservedBatch(&scratch->directCommandReservation);
            scratch->directCommandsReserved = false;
        }
        if (scratch->row != nullptr && !scratch->row->sourceStartLanes.empty())
            ServiceSourceStartLanes(engine, *scratch->row, true);
        // A nested adapter can already have completed this exact private rollback.
        const bool alreadyReleased = scratch->storage.generation == token.generation &&
            scratch->storage.phase == harken::EngineFrontierAttemptPhase::Free &&
            scratch->storage.ownerLedger.Empty() && scratch->row == nullptr &&
            !scratch->instance.Valid() && !scratch->packLeaseOwned && !scratch->packLeaseBorrowed;
        const bool released = alreadyReleased || ReleaseImmediateActionPlay(engine, scratch, nullptr);
        if (!released || committed)
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        result.status = engine.runtimeRecreateRequired ? Status::RuntimeRecreateRequired
            : directFailure != Status::Accepted ? directFailure
            : reason == VN_BACKPRESSURE ? Status::Backpressure
            : reason == VN_OUT_OF_MEMORY ? Status::OutOfMemory
            : reason == VN_NO_VOICE ? Status::Capacity
            : reason == VN_CAPABILITY_UNAVAILABLE ? Status::CapabilityUnavailable
            : reason == VN_REVISION_CONFLICT ? Status::GenerationConflict : Status::InvalidInput;
        return result;
    };
    if (engine.logicCommits.PrepareIssue(&issue) != harken::LogicCommitCoordinator::IssueStatus::Issued)
        return fail(VN_BACKPRESSURE);
    const auto targetKind = request.root.kind == harken::PlayableKindV1::Track
        ? harken::ActionTargetKindV1::Track : request.root.kind == harken::PlayableKindV1::Segment
        ? harken::ActionTargetKindV1::Segment : request.root.kind == harken::PlayableKindV1::Sound
        ? harken::ActionTargetKindV1::Sound : harken::ActionTargetKindV1::Container;
    if (!engine.RecordOriginalWorldNoPackPreparation(*scratch,
            {targetKind, 0, request.root.stableId, request.root.expectedProgramSemanticFingerprint}, world))
        return fail(VN_REVISION_CONFLICT);
    ContainerPreparationContext context{issue, noChild, failure, queueCapacity};
    context.engine = &engine;
    context.world = world;
    context.worldAuthority = harken::UsesCurrentPlayableWorld(engine, world)
        ? harken::PlayableExecutionAuthorityKind::CurrentWorld
        : harken::PlayableExecutionAuthorityKind::FrozenWorld;
    context.directFailure = &directFailure;
    context.root = request.root;
    context.soundStartFrame = request.soundStartFrame;
    context.propertyRoot = request.root;
    context.directRoot = true;
    context.initialMediaWaitAllowed = true;
    context.playCount = 1;
    context.allowImmediateLane = false;
    context.playbackRequest = request.playbackRequest;
    context.emitterOrigin = request.emitterOrigin;
    context.emitter = request.emitter;
    context.callerSeed = request.callerSeed;
    context.materializationSequence = issue.Sequence();
    context.prepareMixedTerminal = PrepareContainerMixedScheduleTerminal;
    const auto observed = engine.mixer.BlocksRendered();
    const auto lead = std::max<std::uint64_t>(1u, engine.timelinePool.PublishLeadQuanta());
    if (observed > UINT64_MAX - lead || observed + lead > UINT64_MAX / engine.config.blockFrames)
        return fail(VN_BACKPRESSURE);
    context.startFrame = std::max({admittedFrame, engine.timelinePool.PublishCutoffFrame(),
        (observed + lead) * engine.config.blockFrames});
    context.originalReadFrame = context.startFrame;
    context.admittedImmediateFrame = context.startFrame;
    std::uint32_t selectionEventCursor = 0x80000000u;
    context.selectionEventBegin = 0;
    if (request.root.kind == harken::PlayableKindV1::Container) {
        context.selectionEventBegin = 0;
        context.initialSelectionEventCursor = &selectionEventCursor;
    }
    bool prepared = false;
    if (request.root.kind == harken::PlayableKindV1::Container) {
        prepared = PrepareScheduleContainerExecution(context, *scratch) &&
            PrepareScheduleContainerQueueResources(context, *scratch);
    } else if (request.root.kind == harken::PlayableKindV1::Sound) {
        ScheduleContainerPreparationOperations operations{context, engine};
        operations.activeScratch = scratch;
        prepared = PrepareContainerSingleLeaf(context, operations, scratch, request.root,
            nullptr, 0, harken::PlayableKind::Sound);
    } else {
        auto& materialization = g_directMaterialization;
        std::memset(&materialization, 0, sizeof(materialization));
        const SharedInitialFrontierRequest frontierRequest{
            {}, nullptr, 0, engine.config.mixRate.SampleRate(),
            world.maxKnownScheduleLeaves, world.maxTrackSegmentScheduleDepth};
        const auto status = PrepareSharedInitialFrontier(engine, world, request.root,
            nullptr, nullptr, frontierRequest, &materialization);
        if (materialization.dynamicSchedule) {
            prepared = PrepareMixedScheduleExecution(context, *scratch);
        } else {
            // Static trees retain their original full preparation. Native
            // aggregates own separately prepared children and need no such arrays.
            if (!engine.EnsureActionPlaySlot(token.slot, true)) return fail(VN_BACKPRESSURE);
            const auto& materialized = materialization.schedule;
            const bool marker = status == SharedInitialFrontierStatus::ZeroWork &&
                materialized.leafCount == 0 && materialized.hasZeroWorkCompletion;
            if ((status != SharedInitialFrontierStatus::Ok && !marker) ||
                (materialized.leafCount == 0 && !marker)) {
                directFailure = status == SharedInitialFrontierStatus::Capacity
                    ? Status::Capacity : Status::CapabilityUnavailable;
                return fail(VN_CAPABILITY_UNAVAILABLE);
            }
            if (materialized.leafCount == 1u) {
                const auto& leaf = materialized.leaves[0];
                const auto baseFrame = context.startFrame;
                if (leaf.startOffsetFrames > UINT64_MAX - baseFrame ||
                    (leaf.endOffsetFrames != UINT64_MAX && leaf.endOffsetFrames > UINT64_MAX - baseFrame) ||
                    (materialized.hasZeroWorkCompletion && materialized.zeroWorkCompletionOffsetFrames > UINT64_MAX - baseFrame)) {
                    directFailure = Status::CapabilityUnavailable;
                    return fail(VN_CAPABILITY_UNAVAILABLE);
                }
                context.prefixOrdinals = {leaf.selectedOrdinals.data(), leaf.selectionCount};
                context.prefixTrackIds = {leaf.pathTrackIds.data(), leaf.selectionCount};
                context.startFrame += leaf.startOffsetFrames;
                if (context.startFrame >= engine.timelinePool.WindowEndFrame() &&
                    !engine.timelineDeferred.PrepareAvailable(1))
                    return fail(VN_OUT_OF_MEMORY);
                context.endFrame = leaf.endOffsetFrames == UINT64_MAX ? UINT64_MAX : baseFrame + leaf.endOffsetFrames;
                ScheduleContainerPreparationOperations operations{context, engine};
                operations.activeScratch = scratch;
                prepared = PrepareContainerSingleLeaf(context, operations, scratch, request.root, nullptr, 0,
                    request.root.kind == harken::PlayableKindV1::Track ? harken::PlayableKind::Track : harken::PlayableKind::Segment);
                if (prepared && scratch->row != nullptr) {
                    scratch->row->pendingDirectEntryFrame = baseFrame;
                    scratch->row->hasZeroWorkCompletion = materialized.hasZeroWorkCompletion;
                    scratch->row->zeroWorkCompletionFrame = materialized.hasZeroWorkCompletion
                        ? baseFrame + materialized.zeroWorkCompletionOffsetFrames : 0;
                }
            } else {
                ScheduleContainerPreparationOperations operations{context, engine};
                operations.activeScratch = scratch;
                prepared = PrepareStaticScheduleExecution(context, operations, scratch, materialized, marker);
            }
        }
    }
    if (!prepared || scratch->row == nullptr) return fail(failure == VN_OK ? VN_BACKPRESSURE : failure);
    scratch->row->selectionDeltaCount = scratch->directSelectionOwnerCount;
    for (std::uint32_t index = 0; index < scratch->directSelectionOwnerCount; ++index)
        scratch->row->selectionDeltas[index] = scratch->directSelectionOwnerContexts[index].delta;
    if (!PrepareInitialScheduleReadCuts(engine, *scratch, issue) ||
        (!scratch->initialNativeForestOwner.Valid() && !CanCommitInitialScheduleReadUses(engine, *scratch))) return fail(VN_BACKPRESSURE);
    const bool privateNativePlacement = InitialNativePlacementOwner(engine, *scratch) == scratch;
    if (!(privateNativePlacement ? PrepareInitialSourceArmGroups(engine, *scratch)
            : PrepareInitialSourceGroups(engine, *scratch))) return fail(VN_BACKPRESSURE);
    if (!privateNativePlacement && !VisitInitialScheduleAttempts(engine, *scratch, [&](auto& child) noexcept {
            return child.row != nullptr && FreezeInitialQueuePrograms(engine, *child.row);
        })) return fail(VN_BACKPRESSURE);
    // Reserve while the attempt is still private and fully reversible.
    const bool directQueueLane = context.directQueueFixedStart && !privateNativePlacement &&
        scratch->queueHasContinuation && scratch->row->queueMode && scratch->voiceStartCount == 1 &&
        harken::IsBoundKnownCompletionPredicate(scratch->row->QueuePayload().queueCurrentCompletion);
    if (directQueueLane && !PrepareDirectQueueLane(engine, *scratch->row, issue.Sequence()))
        return fail(VN_BACKPRESSURE);
    std::uint32_t commandCount = 0, frameCount = 0;
    bool page = false;
    if (!CollectInitialScheduleTransport(engine, *scratch, commandCount, frameCount, page))
        return fail(VN_BACKPRESSURE);
    std::uint32_t current = 0, future = 0;
    for (std::uint32_t index = 0; index < frameCount; ++index) {
        const auto frame = engine.actionPlayFrameScratch[index];
        if (frame < engine.timelinePool.WindowEndFrame()) engine.actionPlayFrameScratch[current++] = frame;
        else ++future;
    }
    if (!engine.timelineDeferred.PrepareAvailable(future)) return fail(VN_OUT_OF_MEMORY);
    if ((current != 0 && engine.timelinePool.PreflightSingleEventTransactionBatch(
            engine.actionPlayFrameScratch.data(), current, engine.timelinePool.PublishCutoffFrame()) !=
                harken::ReserveRefusal::None) ||
        !AtomicBatchFitsCapacities(engine, commandCount)) return fail(VN_BACKPRESSURE);
    if (commandCount != 0) {
        if (!ReserveVoiceCommandTransport(engine, commandCount, &scratch->directCommandReservation,
                scratch->voiceStartCount == 1u ? &scratch->voiceStarts[0] : nullptr))
            return fail(VN_BACKPRESSURE);
        scratch->directCommandsReserved = true;
        if (!PrepareVoiceCommandBatch(engine, &scratch->directCommandReservation,
                {engine.actionPlayCommandScratch.data(), commandCount})) return fail(VN_BACKPRESSURE);
    }
    if (!PrepareInitialScheduleOwners(engine, *scratch, issue.Sequence()) ||
        !VisitInitialScheduleAttempts(engine, *scratch, [&](auto& child) noexcept {
            return PrepareOriginalInitialAttemptProducer(engine, child, issue, nullptr);
        }) || !PrepareScheduleChildGraphProofs(engine, *scratch) ||
        !scratch->playableTreeExecutor.Validate()) return fail(VN_BACKPRESSURE);
    const auto root = PublicPlayableInstance(*scratch->row);
    const auto ticket = issue.Sequence();
    auto consumed = engine.logicCommits.ConsumePreparedIssue(std::move(issue));
    if (!CommitInitialPlayableAttempt(engine, *scratch, ticket, 0, false, nullptr)) return fail(VN_DEVICE_ERROR, true);
    const auto nativePlacement = privateNativePlacement
        ? PreparePrivateInitialNativePlacement(engine, *scratch) : DirectPendingStartResult::Filed;
    if (nativePlacement == DirectPendingStartResult::Refused) return fail(VN_DEVICE_ERROR, true);
    const bool heldNativePlacement = privateNativePlacement && nativePlacement == DirectPendingStartResult::Waiting;
    if (heldNativePlacement && !VisitInitialScheduleAttempts(engine, *scratch, [&](auto& attempt) noexcept {
            return VisitInitialAttemptServices(engine, attempt, [&](auto& row) noexcept {
                row.pendingDirectStartBinding = true;
                row.pendingDirectEntryFrame = row.startFrame;
                return true;
            });
        })) return fail(VN_DEVICE_ERROR, true);
    if (!heldNativePlacement && (!CanTransferScheduleChildResponsibilities(engine, *scratch) ||
        !CanPublishInitialScheduleFrontiers(engine, *scratch))) return fail(VN_DEVICE_ERROR, true);
    if (privateNativePlacement && !heldNativePlacement &&
        !PublishPrivateInitialNativePlacement(engine, *scratch, false)) return fail(VN_DEVICE_ERROR, true);
    const bool heldScheduleAnchor = heldNativePlacement || (scratch->row->pendingDirectStartBinding &&
        (scratch->row->scheduleAggregate != nullptr || IsScheduleSourceAnchorWrapper(*scratch->row)));
    if (!heldScheduleAnchor) scratch->storage.phase = harken::EngineFrontierAttemptPhase::Published;
    if (!heldScheduleAnchor && !privateNativePlacement && (!CommitInitialScheduleReadUses(engine, *scratch) ||
        !PublishInitialScheduleFrontiers(engine, *scratch))) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        result.status = Status::RuntimeRecreateRequired;
        return result;
    }
    if (commandCount != 0) {
        PublishVoiceCommandBatch(engine, &scratch->directCommandReservation,
            {engine.actionPlayCommandScratch.data(), commandCount});
        scratch->directCommandsReserved = false;
        if (heldNativePlacement) scratch->initialNativeSourcesPublished = true;
    }
    if (directQueueLane) {
        auto& held = *scratch->row->sourceStartLanes.back();
        if (!engine.immediateActionLane.PinArms(held.lane, engine.timelineArms) ||
            !engine.immediateActionLane.Publish(held.lane)) return fail(VN_DEVICE_ERROR, true);
    }
    PublishInitialScheduleMonitorSelections(engine, *scratch);
    if (scratch->row->queueMode && scratch->queueHasContinuation && scratch->queueProgram != nullptr) {
        auto& row = *scratch->row;
        // A duration discovered after Direct admission has no promised
        // control lead. Bind its successor when the first page is filed.
        if (context.directQueueSignalOnlyNoOverlap && scratch->queueProgram->transitionProgramIndex == UINT32_MAX &&
            row.HasFeatureArrays() && harken::IsBoundKnownCompletionPredicate(row.QueuePayload().queueCurrentCompletion)) {
            row.queueDeferredNeedsFullPreparation = true;
            row.queueSignalOnlyNoOverlap = true;
        } else {
            const auto successor = PrepareQueueContinuation(engine, world, *scratch->queueProgram, row);
            if (successor == QueueContinuationPrepareStatus::Failed) {
                (void)engine.queueInstances.FailContainerBeforeConditional(row.queueInstance,
                    harken::QueueFailureReason::TargetPreparationFailed, row.startFrame);
                row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
                row.controlReason = harken::PlayableControlReason::StartRefused;
            } else if (successor == QueueContinuationPrepareStatus::Deferred) {
                row.queueSignalOnlyNoOverlap = true;
            } else if (successor == QueueContinuationPrepareStatus::NaturalEnd) {
                row.queueNaturalEnd = true;
            } else if (directQueueLane && row.queueContinuationPrepared && row.QueueFiling().queueDecisionCommitted) {
                PrepareQueueLookahead(engine, row, world, *scratch->queueProgram);
            }
        }
    }
    if (!heldScheduleAnchor && !TransferFrontierAttempt(engine, *scratch)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        result.status = Status::RuntimeRecreateRequired;
        return result;
    }
    if (!heldScheduleAnchor && privateNativePlacement) scratch->initialNativePlacementPending = false;
    engine.AcceptSourceCommandPublications();
    result.status = Status::Accepted;
    result.instance = root;
    result.ticket = ticket;
    return result;
}

bool PrepareImmediateActionCompositePlay(
    ImmediateActionPlan& plan, std::uint32_t plannedStepIndex,
    harken::EngineActionPlayScratch* scratch) noexcept {
    if (scratch == nullptr || plan.engine == nullptr ||
        plannedStepIndex >= plan.stepCount) {
        return false;
    }
    harken::Engine& engine = *plan.engine;
    const auto& planned =
        engine.actionStepPlanScratch[plannedStepIndex];
    const auto& authored = *planned.step;
    if (authored.opcode != harken::ActionOpcodeV1::Play ||
        (authored.target.kind != harken::ActionTargetKindV1::Track &&
         authored.target.kind != harken::ActionTargetKindV1::Segment)) {
        plan.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    if (!AcquireImmediateActionPlayableAnchor(plan, scratch, authored.target, plannedStepIndex)) {
        return false;
    }
    const harken::PlayableKindV1 rootKind =
        authored.target.kind == harken::ActionTargetKindV1::Track
            ? harken::PlayableKindV1::Track
            : harken::PlayableKindV1::Segment;
    harken::PlayableRefV1 root{};
    VnResult resolveFailure = VN_OK;
    if (!ResolveImmediateActionCompositeRef(
            plan, *scratch, authored.target, rootKind, &root,
            &resolveFailure)) {
        (void)ReleaseImmediateActionPlayableLease(engine, scratch, &plan);
        plan.result = resolveFailure;
        return false;
    }
    const harken::PlayableWorldViewV1 world =
        scratch->packLeaseOwned ? harken::PlayableWorldViewV1{}
                                : ImmediateActionPlayableWorld(plan);
    if (plan.nativeMusicSelection && !BindInitialActionSelectionContext(plan, planned, *scratch, root,
            scratch->packLeaseOwned ? scratch->packPlaybackView.CompositeGeneration() : world.generation,
            scratch->packLeaseOwned ? scratch->packPlaybackView.WorldSemanticFingerprint() : world.identity.runtimeSemanticFingerprint))
        return false;
    SharedInitialFrontier& materialization = g_actionMaterialization;
    std::memset(&materialization, 0, sizeof(materialization));
    materialization.status = SharedInitialFrontierStatus::CapabilityUnavailable;
    const SharedInitialFrontierRequest frontierRequest{
        {}, nullptr, 0, engine.config.mixRate.SampleRate(),
        engine.config.maxKnownScheduleLeaves,
        harken::WorldCapacitySummaryV1{}.maxTrackSegmentScheduleDepth};
    const auto materializationStatus = scratch->packLeaseOwned
        ? PrepareSharedInitialFrontier(
              engine, scratch->packPlaybackView, root, nullptr, nullptr,
              frontierRequest, &materialization)
        : PrepareSharedInitialFrontier(
              engine, world, root, nullptr, nullptr, frontierRequest,
              &materialization);
    if (materialization.dynamicSchedule) {
        if (!PrepareImmediateActionVariablePrefix(plan, planned.executionOrdinal)) return false;
        auto context = MakeActionContainerPreparationContext(plan, plannedStepIndex);
        context.root = root;
        context.propertyRoot = root;
        context.allowImmediateLane = false;
        scratch->plannedStepIndex = plannedStepIndex;
        context.selectionProducer = scratch->storage.selectionProducer;
        if (!PrepareMixedScheduleExecution(context, *scratch)) return false;
        ActionContainerPreparationOperations operations{plan, plannedStepIndex, context};
        return operations.RecordStep(*scratch->row);
    }
    const MaterializedScheduleSet& materialized = materialization.schedule;
    const bool markerOnly =
        materializationStatus == SharedInitialFrontierStatus::ZeroWork &&
        materialized.leafCount == 0 &&
        materialized.hasZeroWorkCompletion;
    if ((materializationStatus != SharedInitialFrontierStatus::Ok &&
         !markerOnly) ||
        (materialized.leafCount == 0 && !markerOnly) ||
        materialized.leafCount > harken::kMaxKnownScheduleLeaves) {
        if (scratch->packLeaseOwned) {
            (void)ReleaseImmediateActionPlayableLease(engine, scratch, &plan);
            if (materializationStatus == SharedInitialFrontierStatus::Capacity ||
                materialized.leafCount > harken::kMaxKnownScheduleLeaves) {
                plan.result = VN_NO_VOICE;
            } else if (materializationStatus ==
                       SharedInitialFrontierStatus::Invalid) {
                plan.result = VN_BAD_PACK;
            } else {
                plan.result = VN_CAPABILITY_UNAVAILABLE;
            }
            return false;
        }
        plan.result =
            materializationStatus == SharedInitialFrontierStatus::Capacity
                ? VN_NO_VOICE
                : VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    auto context = MakeActionContainerPreparationContext(plan, plannedStepIndex);
    context.root = root;
    context.propertyRoot = root;
    ActionContainerPreparationOperations operations{plan, plannedStepIndex, context};
    return PrepareStaticScheduleExecution(context, operations, scratch, materialized, markerOnly);
}

static bool PrepareActionMusicPlay(ImmediateActionPlan& plan, std::uint32_t index,
    harken::EngineActionPlayScratch& scratch, const harken::music::ResolvedNode& node) noexcept {
    const auto& planned = plan.engine->actionStepPlanScratch[index];
    if (!PrepareImmediateActionVariablePrefix(plan, planned.executionOrdinal)) return false;
    auto context = MakeActionContainerPreparationContext(plan, index);
    context.root = context.propertyRoot = node.handle->self;
    // Relative music still uses the accepted Action's deferred identity.
    // Its leaf group waits privately, then publishes at a common new origin.
    context.materializingDeferred = plan.materializingDeferred;
    context.allowImmediateLane = false;
    scratch.plannedStepIndex = index;
    context.selectionProducer = scratch.storage.selectionProducer;
    const auto status = PrepareMusicTree(context, node, scratch);
    if (status != VN_OK || !PrepareMixedScheduleExecution(context, scratch)) {
        plan.result = status != VN_OK ? status : context.result != VN_OK ? context.result : VN_BACKPRESSURE;
        return false;
    }
    ActionContainerPreparationOperations operations{plan, index, context};
    return operations.RecordStep(*scratch.row);
}

bool PrepareImmediateActionPlay(
    ImmediateActionPlan& plan, std::uint32_t plannedStepIndex,
    harken::EngineActionPlayScratch* scratch) noexcept {
    if (plan.engine == nullptr) {
        plan.result = VN_NOT_INITIALIZED;
        return false;
    }
    if (plan.targetPackLease.leaseToken == 0) {
        const harken::PlayableWorldViewV1 world =
            ImmediateActionPlayableWorld(plan);
        switch (harken::CheckPlayableWorldBusAdmissionV1(*plan.engine, world)) {
        case harken::BusAdmissionVerdict::Admit:
        case harken::BusAdmissionVerdict::NotAuthored:
            break;
        case harken::BusAdmissionVerdict::Backpressure:
            plan.result = VN_BACKPRESSURE;
            return false;
        case harken::BusAdmissionVerdict::GenerationConflict:
            plan.result = VN_REVISION_CONFLICT;
            return false;
        }
    }
    const auto& authored =
        *plan.engine->actionStepPlanScratch[plannedStepIndex].step;
    bool prepared = false;
    harken::music::ResolvedNode music;
    if (authored.target.kind != harken::ActionTargetKindV1::Sound &&
        plan.engine->packComposition.Authority() == harken::PackAuthorityMode::Pack) {
        if (!AcquireImmediateActionPlayableAnchor(plan, scratch, authored.target, plannedStepIndex)) return false;
        const auto resolved = ResolveActionMusicTarget(scratch->packPlaybackView, authored.target, music);
        if (resolved != VN_OK && resolved != VN_UNKNOWN_ID) {
            (void)ReleaseImmediateActionPlayableLease(*plan.engine, scratch, &plan);
            plan.result = resolved;
            return false;
        }
    }
    if (plan.startPosition && !music && authored.target.kind != harken::ActionTargetKindV1::Sound) {
        (void)ReleaseImmediateActionPlayableLease(*plan.engine, scratch, &plan);
        plan.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    if (music) {
        prepared = PrepareActionMusicPlay(plan, plannedStepIndex, *scratch, music);
    } else switch (authored.target.kind) {
    case harken::ActionTargetKindV1::Sound:
        prepared = PrepareImmediateActionSoundPlay(
            plan, plannedStepIndex, scratch);
        break;
    case harken::ActionTargetKindV1::Container:
        prepared = PrepareImmediateActionContainerPlay(
            plan, plannedStepIndex, scratch);
        break;
    default:
        prepared = PrepareImmediateActionCompositePlay(
            plan, plannedStepIndex, scratch);
        break;
    }
    if (!prepared || scratch->row == nullptr) return prepared;
    if (FreezeInitialQueuePrograms(*plan.engine, *scratch->row)) return true;
    plan.queueProgramCapacityRefused = true;
    plan.result = VN_BACKPRESSURE;
    (void)ReleaseImmediateActionPlay(*plan.engine, scratch, &plan);
    return false;
}

bool ReleaseImmediateActionStops(ImmediateActionPlan& plan) noexcept {
    if (plan.engine == nullptr) {
        return false;
    }
    bool released = true;
    for (std::uint32_t index = plan.stopCaptureCount; index-- > 0;) {
        auto& scratch = plan.engine->actionStopScratch[index];
        if (scratch.authoredStop.operationSlot != UINT32_MAX) {
            if (!CancelPreparedAuthoredStop(*plan.engine, scratch.authoredStop)) {
                auto& root = plan.engine->authoredStopRoots[scratch.authoredStop.operationSlot];
                bool selected = false;
                auto slot = scratch.authoredStop.firstResource;
                for (std::uint32_t count = 0; count < scratch.authoredStop.resourceCount; ++count) {
                    if (slot >= plan.engine->authoredStopResources.size()) break;
                    const auto& resource = plan.engine->authoredStopResources[slot];
                    selected |= resource.originalPlainSelected;
                    slot = resource.nextResource;
                }
                if (!selected || root.retainedPreparation.operationSlot != UINT32_MAX) {
                    released = false;
                    continue;
                }
                root.retainedPreparation = scratch.authoredStop;
                scratch.authoredStop = {};
            }
        }
        if (scratch.prepared && scratch.cancellation.Valid()) {
            released = plan.engine->playableInstances.
                           CancelPreparedCancellation(
                               &scratch.cancellation) &&
                       released;
        }
        scratch = {};
    }
    plan.stopCaptureCount = 0;
    return released;
}

} // namespace harken_api
