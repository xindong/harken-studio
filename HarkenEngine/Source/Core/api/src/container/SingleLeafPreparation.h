#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../action/ActionAdmissionPlan.h"
#include "../action/ActionSelection.h"
#include "../action/DeferredAction.h"
#include "../action/ImmediatePlan.h"
#include "../playback/ChildHandoff.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/InitialAttempts.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PreparationContracts.h"
#include "../playback/ServicePreparation.h"
#include "../playback/StartPublication.h"
#include "../playback/VoiceInstallPlan.h"
#include "../playback/VoicePublication.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializedSchedule.h"
#include "CompositeSelection.h"
#include "MusicPlanService.h"
#include "ContainerEntry.h"
#include "FrontierPath.h"
#include "PreparationContext.h"
#include "QueueResourcesVisit.h"
#include "TraversalPlan.h"

#include "harken/core/MonitorVocabulary.h"

namespace harken_api {

template <typename Operations>
bool PrepareContainerSingleLeaf(
    ContainerPreparationContext& context, Operations& operations,
    harken::EngineActionPlayScratch* scratch,
    const harken::PlayableRefV1& root,
    const std::uint32_t* selectedOrdinals,
    std::uint32_t selectionCount,
    harken::PlayableKind instanceKind,
    bool enablePendingImmediate = false,
    bool retainOriginalQueueCurrentSource = false,
    SingleLeafTree tree = SingleLeafTree::Prepare) noexcept {
    if (scratch == nullptr || context.engine == nullptr) {
        return false;
    }
    const bool reusePreparedTree = tree == SingleLeafTree::Reuse;
    const bool directQueueSource = context.directRoot && retainOriginalQueueCurrentSource;
    retainOriginalQueueCurrentSource = retainOriginalQueueCurrentSource && context.allowImmediateLane;
    const bool scheduleTargetFade = context.scheduleTargetFade != nullptr;
    const bool directScheduleLeaf = context.directRoot &&
        (instanceKind == harken::PlayableKind::Track || instanceKind == harken::PlayableKind::Segment || reusePreparedTree);
    harken::Engine& engine = *context.engine;
    const auto& planned = context.entry;
    harken::PlayableWorldViewV1 world{};
    if (!(scratch->packLeaseOwned || scratch->packLeaseBorrowed)) {
        world = context.world;
    }
    auto* const music = context.scheduleChild ? context.scheduleChild->musicLeaf : nullptr;
    const auto* const musicPath = music ? PreparedMusicPath(*music, root) : nullptr;
    const auto cutStatus = music
        ? (musicPath ? harken::ResolvedPlayablePropertyCutStatusV1::Ok :
            harken::ResolvedPlayablePropertyCutStatusV1::PathMismatch)
        :
        (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? operations.ResolveProperties(
                  scratch->packPlaybackView, root, selectedOrdinals,
                  selectionCount)
            : operations.ResolveProperties(
                  world, root, selectedOrdinals, selectionCount);
    if (cutStatus !=
        harken::ResolvedPlayablePropertyCutStatusV1::Ok) {
        if ((scratch->packLeaseOwned || scratch->packLeaseBorrowed)) {
            (void)operations.ReleaseLease(scratch);
            context.result =
                cutStatus == harken::ResolvedPlayablePropertyCutStatusV1::Capacity
                    ? VN_NO_VOICE
                    : VN_BAD_PACK;
            return false;
        }
        context.result = cutStatus ==
                              harken::ResolvedPlayablePropertyCutStatusV1::
                                  Capacity
                          ? VN_NO_VOICE
                          : VN_BAD_CURRENT_WORLD;
        return false;
    }
    const auto& cut = musicPath ? musicPath->View() : engine.playablePropertyCutScratch.View();
    harken::TimelineSemanticTarget finalTarget{};
    finalTarget.programSemanticFingerprint = root.expectedProgramSemanticFingerprint;
    finalTarget.subjectId = cut.leaf.stableId;
    if (context.scheduleChild != nullptr)
        finalTarget.loopIteration = context.scheduleChild->loopIteration;
    finalTarget.occurrenceOrdinal = selectionCount != 0 ? selectedOrdinals[selectionCount - 1u]
        : directScheduleLeaf && !context.prefixOrdinals.empty() ? context.prefixOrdinals.back() : 0;
    harken::CapturedTimelineVoiceInstall capturedVoice;
    const harken::PackPartitionLease* voiceLease =
        (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? &scratch->packLease
            : (context.targetPackLease.leaseToken != 0 ? &context.targetPackLease
                                                    : nullptr);
    std::optional<harken::music::MusicInstallScope> musicInstall;
    if (music) BindMusicInstallation(*music, finalTarget, musicInstall);
    const harken::PlayableStartStatus voiceStatus = CaptureTimelineVoiceInstallFromCut(
        engine, cut, voiceLease, true, finalTarget, &capturedVoice,
        music || context.endFrame == UINT64_MAX ? UINT64_MAX :
            context.endFrame > context.startFrame ? context.endFrame - context.startFrame : 0,
        context.sourceOffsetFrames, false, music, context.soundStartFrame);
    if (voiceStatus != harken::PlayableStartStatus::Accepted) {
        if (context.directFailure != nullptr) *context.directFailure = voiceStatus;
        if ((scratch->packLeaseOwned || scratch->packLeaseBorrowed)) {
            (void)operations.ReleaseLease(scratch);
            context.result =
                voiceStatus == harken::PlayableStartStatus::MediaMismatch
                    ? VN_BAD_PACK
                    : MapImmediateActionPlayStatus(voiceStatus);
            return false;
        }
        context.result = MapImmediateActionPlayStatus(voiceStatus);
        return false;
    }
    const RetainedTimelineVoiceInstallBorrow voiceBorrow{&capturedVoice, nullptr};
    assert(voiceBorrow.Status() == VN_OK);
    const auto& voice = voiceBorrow.Input();

    if (context.directRoot && capturedVoice.Facts().streamed &&
        instanceKind == harken::PlayableKind::Container && !scratch->initialForestPublication) {
        const harken::ContainerProgramViewV3* initialProgram = nullptr;
        if (ResolveSharedContainerProgram(context.WorldAuthority(), world, root, &initialProgram) &&
            (initialProgram->mode == harken::ContainerModeV1::SequenceQueue ||
             initialProgram->mode == harken::ContainerModeV1::RandomQueue)) {
            // Keep the real Queue entry as the owner of its initial media wait.
            scratch->initialForestPublication = true;
            scratch->initialNativeForestOwner = {engine.actionPlayStorage.IndexOf(scratch->storage),
                scratch->storage.generation};
            scratch->initialReadCutOwner = scratch->initialNativeForestOwner;
            context.initialNativeForestOwner = scratch->initialNativeForestOwner;
            context.initialForestReadCutOwner = &scratch->storage;
        }
    }

    auto& preparedRoot = context.preparedScheduleRoot != nullptr ? *context.preparedScheduleRoot : scratch->instance;
    auto* row = engine.PrepareFreePlayableService(instanceKind != harken::PlayableKind::Sound || scheduleTargetFade);
    if (row == nullptr ||
        (reusePreparedTree ? !preparedRoot.Valid() :
            !operations.PrepareRoot(instanceKind, context.playbackRequest, context.emitterOrigin, *scratch))) {
        (void)operations.ReleaseLease(scratch);
        context.result = VN_NO_VOICE;
        return false;
    }
    harken::PlayableRootMetadata rootMetadata{};
    rootMetadata.projectId = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
        ? scratch->packPlaybackView.ProjectId() : world.identity.projectId;
    rootMetadata.definitionKind = instanceKind;
    rootMetadata.definitionStableId = root.stableId;
    rootMetadata.programSemanticFingerprint =
        root.expectedProgramSemanticFingerprint;
    rootMetadata.worldGeneration = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
        ? scratch->packLease.compositeGeneration : world.generation;
    rootMetadata.invocationEmitter = context.emitter;
    rootMetadata.actionFiring =
        context.actionFiring;
    rootMetadata.actionExecutionOrdinal = planned.executionOrdinal;
    if (!scratch->playableTreeExecutor.SetPreparedRootMetadata(
            engine.playableInstances, PreparedServiceMetadata(rootMetadata,
                engine.ResolvePlayableService(context.parentService)))) {
        CancelPlayableExecution(engine, scratch);
        (void)operations.ReleaseLease(scratch);
        context.result = VN_DEVICE_ERROR;
        return false;
    }
    ObservePreparedContent(engine, scratch->playableTreeExecutor, preparedRoot.Handle(),
        (scratch->packLeaseOwned || scratch->packLeaseBorrowed) ? MonitorContentFor(scratch->packPlaybackView, root)
                                : MonitorContentFor(world, root));

    if (directScheduleLeaf && !reusePreparedTree) {
        if (!scratch->playableTreeExecutor.PrepareInstance(engine.playableInstances,
                harken::PlayableKind::Sound, preparedRoot.Handle())) {
            (void)scratch->playableTreeExecutor.Cancel(engine.playableInstances);
            context.result = VN_NO_VOICE;
            return false;
        }
        ObservePreparedContent(engine, scratch->playableTreeExecutor,
            scratch->playableTreeExecutor.PreparedInstanceHandle(0), MonitorContentFor(world, cut.leaf));
    }

    // A direct Sound still owns its original, empty initial-selection domain.
    if (instanceKind == harken::PlayableKind::Sound &&
        !scratch->storage.initialSelection.BoundFor(scratch->storage.generation) &&
        !operations.BindSelection(*scratch, root,
            rootMetadata.worldGeneration,
            (scratch->packLeaseOwned || scratch->packLeaseBorrowed) ? scratch->packPlaybackView.WorldSemanticFingerprint() :
                world.identity.runtimeSemanticFingerprint)) {
        CancelPlayableExecution(engine, scratch);
        (void)operations.ReleaseLease(scratch);
        context.result = VN_REVISION_CONFLICT;
        return false;
    }

    // Materialize every authored Container edge in the executor transaction.
    // Schedule ownership remains on the public root; these instances and rows
    // provide the runtime parent topology used by lifecycle service.
    if (!reusePreparedTree && instanceKind == harken::PlayableKind::Container &&
        selectionCount != 0 && cut.leaf.kind == harken::PlayableKindV1::Sound) {
        const auto loopLimitFor = [&](VnObjectId stableId) noexcept {
            return (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                       ? ReadPlayableLoopCount(scratch->packPlaybackView,
                                                stableId)
                                             : ReadPlayableLoopCount(world, stableId);
        };
        const bool prepared = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? PrepareSharedPlayableFrontier(
                  engine, scratch->playableTreeExecutor,
                  harken::PlayableExecutionAuthority::Pack(
                      scratch->packPlaybackView),
                  scratch->packPlaybackView, root, selectedOrdinals,
                  selectionCount, preparedRoot.Handle(),
                  preparedRoot.ScheduleEpoch(), loopLimitFor)
            : PrepareSharedPlayableFrontier(
                  engine, scratch->playableTreeExecutor,
                  context.WorldAuthority(), world,
                  root, selectedOrdinals, selectionCount,
                  preparedRoot.Handle(), preparedRoot.ScheduleEpoch(),
                  loopLimitFor);
        if (!prepared) {
            scratch->playableTreeExecutor.Cancel(engine.playableInstances);
            (void)operations.ReleaseLease(scratch);
            context.result = VN_NO_VOICE;
            return false;
        }
    }

    // Bind display provenance to the exact leased media, never the current registry by ID.
#if HARKEN_ENGINE_DEV
    if (voiceLease != nullptr && voiceLease->leaseToken != 0 && !voice.facts->streamed &&
        (scratch->packLeaseOwned || scratch->packLeaseBorrowed) && selectionCount <= 1 &&
        cut.root.kind == root.kind && cut.root.stableId == root.stableId &&
        cut.root.expectedProgramSemanticFingerprint == root.expectedProgramSemanticFingerprint) {
        harken::MonitorPlayableProvenance provenance{};
        provenance.rootPlayableId = root.stableId;
        provenance.rootProgramFingerprint = root.expectedProgramSemanticFingerprint;
        provenance.childOrdinal = UINT32_MAX;
        const harken::ResolvedPlayablePathRowV1* occurrence = nullptr;
        std::uint32_t occurrenceCount = 0;
        for (std::uint32_t i = 0; i < cut.pathCount; ++i) {
            if (cut.path[i].rowKind == harken::ResolvedPlayablePathRowKindV1::Occurrence) {
                occurrence = &cut.path[i];
                ++occurrenceCount;
            }
        }
        bool supported = instanceKind == harken::PlayableKind::Sound && selectionCount == 0 &&
            occurrenceCount == 0 && cut.leaf.kind == harken::PlayableKindV1::Sound;
        auto instance = preparedRoot.Handle();
        if (instanceKind == harken::PlayableKind::Container && selectionCount == 1) {
            const auto program = scratch->packPlaybackView.ResolveContainer(root.stableId, root.expectedProgramSemanticFingerprint);
            supported = program != nullptr && program->mode == harken::ContainerModeV1::Random &&
                occurrenceCount == 1 && occurrence != nullptr &&
                occurrence->contentPropertyKind == harken::playableproperties::ContentPropertyKindV1::Container &&
                occurrence->stableId == root.stableId &&
                occurrence->stableOccurrenceOrdinal == selectedOrdinals[0] &&
                cut.leaf.kind == harken::PlayableKindV1::Sound;
            if (supported) {
                provenance.childOrdinal = selectedOrdinals[0];
                provenance.occurrenceFingerprint = occurrence->programSemanticFingerprint;
                instance = scratch->playableTreeExecutor.PreparedInstanceHandle(0);
            }
        }
        harken::PCMView media{};
        bool checksumKnown = false;
        if (supported && engine.packs.LookupExactClosure(voiceLease->resourceClosureToken,
                cut.leaf.stableId, engine.registry, &media, &provenance.mediaChecksum, &checksumKnown) == VN_OK &&
            checksumKnown && media.contentRevision == voice.facts->capturedMedia.contentRevision &&
            media.frames == voice.facts->capturedMedia.frames && media.sampleRate == voice.facts->capturedMedia.sampleRate &&
            media.channelCount == voice.facts->capturedMedia.channelCount) {
            provenance.knownFlags = harken::monitor::kPlayableProvenanceKnown;
            (void)scratch->playableTreeExecutor.SetPreparedProvenance(engine.playableInstances, instance, provenance);
        }
    }
#endif

    const std::uint64_t startFrame =
        context.startFrame;
    const bool hasRelativeSoundMember = context.hasRelativeSoundMember;
    const bool mixedSoundTiming = instanceKind == harken::PlayableKind::Sound &&
        context.playCount > 1u && hasRelativeSoundMember;
    // Ordinary leaf batches share placement after all source acknowledgements.
    // Queue and variable-control cohorts retain their own publication owners.
    bool pendingImmediateEntry =
        context.allowImmediateLane && enablePendingImmediate &&
        (instanceKind == harken::PlayableKind::Sound ||
         (instanceKind == harken::PlayableKind::Container &&
          (context.playCount == 1u || context.initialSoundSequenceQueueRoute ||
           context.relativeSoundTreeBatch))) &&
        context.playCount != 0 &&
        ((context.stopCount == 0 && context.variableWriteCount == 0) ||
         (instanceKind == harken::PlayableKind::Sound && context.originalPlainSoundRoute)) &&
        (context.deferredCount == 0 || context.relativeSoundTreeBatch) &&
        context.selectionResetCount == 0 && context.queueResetCount == 0 &&
        context.queueReplacementCount == 0 &&
        (planned.deferredFrame == 0 || mixedSoundTiming) && !planned.deferred &&
        !context.materializingDeferred;
    if (pendingImmediateEntry && !context.initialSoundSequenceQueueRoute &&
        (!context.relativeSoundTreeBatch || planned.deferredFrame != 0)) {
        pendingImmediateEntry = instanceKind == harken::PlayableKind::Container
            ? context.containerBatchCompatible
            : mixedSoundTiming ? context.mixedSoundBatchCompatible : context.soundBatchCompatible;
    }
    const harken::LogicCommitSequence currentSequence =
        engine.logicCommits.Current();
    if (currentSequence == UINT64_MAX) {
        (void)scratch->playableTreeExecutor.Cancel(
            engine.playableInstances);
        (void)operations.ReleaseLease(scratch);
        context.result = VN_RUNTIME_RECREATE_REQUIRED;
        return false;
    }
    const harken::LogicCommitSequence provisionalSequence =
        operations.CommitSequence(currentSequence);

    const bool retainOrdinaryVariables = pendingImmediateEntry &&
        scratch->storage.initialSelection.preparation.mode == harken::EngineSelectionPreparationMode::PendingInitial;
    ScopedActionVariableReadCut initialVariables{engine.variables};
    const bool captureVariables = !context.directRoot && (!voice.bindings.empty() || retainOrdinaryVariables) &&
        (!retainOriginalQueueCurrentSource || pendingImmediateEntry) &&
        (context.originalSingleIssue.Valid() || context.deferredChildIdentity.HasPreparation() || context.claimedResetOrder.Valid());
    if (captureVariables) {
        const bool captured = context.initialForestReadCutOwner != nullptr
            ? BorrowInitialForestReadCut(context, initialVariables)
            : context.claimedResetOrder.Valid()
            ? engine.variables.CaptureReadCut(context.emitter, context.ReadFrame(startFrame),
                context.claimedResetOrder.Sequence(), planned.executionOrdinal, &initialVariables.ref)
            : context.deferredParentFiring != 0
            ? engine.variables.CaptureActionReadCut(engine, context.emitter, context.ReadFrame(startFrame),
                context.deferredChildIdentity, planned.executionOrdinal, &initialVariables.ref, pendingImmediateEntry)
            : engine.variables.CaptureActionReadCut(context.emitter, context.ReadFrame(startFrame),
                context.originalSingleIssue, planned.executionOrdinal, &initialVariables.ref, pendingImmediateEntry);
        if (captured && context.initialForestReadCutOwner != nullptr)
            scratch->initialReadCutOwner = {engine.actionPlayStorage.IndexOf(*context.initialForestReadCutOwner),
                context.initialForestReadCutOwner->generation};
        bool inputsReady = captured;
        const auto reader = engine.variables.ReadCutReader(initialVariables.ref);
        for (std::size_t index = 0; inputsReady && index < voice.bindings.size(); ++index) {
            float value = 0.0f;
            inputsReady = reader.Read(voice.bindings[index].variableId, &value) !=
                harken::VariableReadCutValueStatus::Failed;
        }
        const bool sourcesReady = inputsReady && (context.initialForestReadCutOwner != nullptr ||
            (context.claimedResetOrder.Valid()
                ? engine.variables.PrepareReadCutSources(engine, initialVariables.ref)
                : context.deferredParentFiring != 0
                ? engine.variables.PrepareActionReadCutSources(engine, initialVariables.ref, context.deferredChildIdentity)
                : engine.variables.PrepareActionReadCutSources(engine, initialVariables.ref, context.originalSingleIssue)));
        if (!sourcesReady) {
            (void)scratch->playableTreeExecutor.Cancel(engine.playableInstances);
            (void)operations.ReleaseLease(scratch);
            context.result = VN_BACKPRESSURE;
            return false;
        }
    }

    if (!operations.PrepareService(engine, *row, preparedRoot.Handle(),
                                  preparedRoot.ScheduleEpoch(), nullptr, nullptr, &scratch->storage, nullptr,
                                  instanceKind != harken::PlayableKind::Sound || scheduleTargetFade)) {
        (void)scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        (void)operations.ReleaseLease(scratch);
        context.result = VN_NO_VOICE;
        return false;
    }
    scratch->authorityOwnerContext.service = row;
    scratch->row = row;
    row->actionPrepared = true;
    row->scheduleSourceCohort = context.scheduleSourceCohort;
    row->scheduleCohortSource = context.fixedGroupSource;
    if (context.fixedGroupSource != nullptr) {
        try { context.fixedGroupSource->retention = std::make_unique<harken::EngineScheduleSourceRetention>(); }
        catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); context.result = VN_BACKPRESSURE; return false; }
        if (!engine.originalPlayableServiceLifetimeHolders[row->identity.slot].Borrow(
                &context.fixedGroupSource->retention->service)) return false;
    }
    row->rootInstance = preparedRoot.Handle();
    row->Invocation().scheduleCallerSeed = context.callerSeed;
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
        (scratch->packLeaseOwned || scratch->packLeaseBorrowed) ? scratch->packLease.compositeGeneration
                                : world.generation;
    row->root = root;
    if (instanceKind == harken::PlayableKind::Container) {
        row->containerLoopAuthorityKind = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? harken::PlayableExecutionAuthorityKind::Pack : context.worldAuthority;
        row->ContainerLoopWorld() = world;
    }
    row->leaf = cut.leaf;
    if (instanceKind == harken::PlayableKind::Sound && (context.directRoot || context.parentService.Valid()))
        row->activeLeafInstance = row->rootInstance;
    row->usesCapturedVoice = true;
    row->capturedVoice = std::move(capturedVoice);
    row->startFrame = startFrame;
    const harken::ContainerProgramViewV3* directContainer = nullptr;
    const bool directOrdinaryStream = context.directRoot &&
        instanceKind == harken::PlayableKind::Container && row->capturedVoice.Facts().streamed &&
        !(scratch->packLeaseOwned || scratch->packLeaseBorrowed) &&
        ResolveSharedContainerProgram(context.WorldAuthority(), world, root, &directContainer) &&
        (directContainer->mode == harken::ContainerModeV1::Random ||
         directContainer->mode == harken::ContainerModeV1::Sequence);
    row->pendingDirectStartBinding = (context.mixedBlendStarts && !pendingImmediateEntry) || (context.directRoot &&
        (instanceKind != harken::PlayableKind::Container || directOrdinaryStream));
    row->pendingDirectEntryFrame = row->pendingDirectStartBinding ? startFrame : 0;
    row->pendingImmediateEntry = pendingImmediateEntry;
    SetPendingImmediateEntryWork(engine, *row, pendingImmediateEntry || row->queueTimingPending);
    if (pendingImmediateEntry) {
        row->pendingImmediateTimeDomain = planned.deferredFrame == 0
            ? harken::ImmediateLaneTimeDomain::RelativeToAnchor
            : harken::ImmediateLaneTimeDomain::FixedAbsoluteFrame;
        row->pendingImmediateFixedEntryFrame = planned.deferredFrame;
        row->queueInitialCohortEntryFrame = startFrame;
        engine.SetPlayableServiceCohortRoot(*row, context.rootHandle);
    }
    if (scratch->initialForestPublication && instanceKind == harken::PlayableKind::Container) {
        const auto authority = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? harken::PlayableExecutionAuthority::Pack(scratch->packPlaybackView)
            : context.WorldAuthority();
        const harken::ContainerProgramViewV3* nativeProgram = nullptr;
        const bool resolved = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? ResolveSharedContainerProgram(authority, scratch->packPlaybackView, root, &nativeProgram)
            : ResolveSharedContainerProgram(authority, world, root, &nativeProgram);
        if (!resolved || nativeProgram == nullptr ||
            ((nativeProgram->mode == harken::ContainerModeV1::SequenceQueue ||
              nativeProgram->mode == harken::ContainerModeV1::RandomQueue) &&
             !ReserveInitialSourceAdmission(engine, *scratch, *row, context.startFrame))) {
            context.result = VN_BACKPRESSURE;
            (void)operations.Release(scratch);
            return false;
        }
    }
    harken::EnginePlayableServiceRow* frontierChild = nullptr;
    if (instanceKind == harken::PlayableKind::Container && selectionCount > 1u) {
        const auto authority = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? harken::PlayableExecutionAuthority::Pack(scratch->packPlaybackView)
            : context.WorldAuthority();
        const harken::ContainerProgramViewV3* rootProgram = nullptr;
        const harken::ContainerChildProgramViewV2* firstChild = nullptr;
        const bool resolved = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? ResolveSharedContainerStep(authority, scratch->packPlaybackView, root, selectedOrdinals[0], &rootProgram, &firstChild, nullptr, nullptr)
            : ResolveSharedContainerStep(authority, world, root, selectedOrdinals[0], &rootProgram, &firstChild, nullptr, nullptr);
        if (resolved && firstChild != nullptr && rootProgram != nullptr &&
            (rootProgram->mode == harken::ContainerModeV1::SequenceQueue ||
             rootProgram->mode == harken::ContainerModeV1::RandomQueue ||
             rootProgram->mode == harken::ContainerModeV1::Sequence ||
             rootProgram->mode == harken::ContainerModeV1::Random)) {
            const harken::ContainerProgramViewV3* childProgram = nullptr;
            const bool childResolved = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                ? ResolveSharedContainerProgram(authority, scratch->packPlaybackView, firstChild->playable, &childProgram)
                : ResolveSharedContainerProgram(authority, world, firstChild->playable, &childProgram);
            const bool parentQueue = rootProgram->mode == harken::ContainerModeV1::SequenceQueue ||
                rootProgram->mode == harken::ContainerModeV1::RandomQueue;
            const bool childQueue = childProgram != nullptr &&
                (childProgram->mode == harken::ContainerModeV1::SequenceQueue ||
                 childProgram->mode == harken::ContainerModeV1::RandomQueue);
            if (childResolved && childProgram != nullptr &&
                (childQueue || childProgram->mode == harken::ContainerModeV1::Sequence ||
                 childProgram->mode == harken::ContainerModeV1::Random)) {
                row->selectionCount = selectionCount;
                row->containerInstanceCount = selectionCount;
                row->activeLeafInstance = scratch->playableTreeExecutor.PreparedInstanceHandle(selectionCount - 1u);
                row->containerLoopAuthorityKind = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                    ? harken::PlayableExecutionAuthorityKind::Pack : context.worldAuthority;
                auto cursor = root;
                for (std::uint32_t index = 0; index < selectionCount; ++index) {
                    const harken::ContainerProgramViewV3* program = nullptr;
                    const harken::ContainerChildProgramViewV2* child = nullptr;
                    const bool stepResolved = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                        ? ResolveSharedContainerStep(authority, scratch->packPlaybackView, cursor, selectedOrdinals[index], &program, &child, nullptr, nullptr)
                        : ResolveSharedContainerStep(authority, world, cursor, selectedOrdinals[index], &program, &child, nullptr, nullptr);
                    if (!stepResolved || child == nullptr || program == nullptr) {
                        context.result = VN_BAD_CURRENT_WORLD;
                        (void)operations.Release(scratch);
                        return false;
                    }
                    row->containerInstances[index] = index == 0 ? preparedRoot.Handle()
                        : scratch->playableTreeExecutor.PreparedInstanceHandle(index - 1u);
                    row->selectionPath[index] = MakeContainerSelectionPathNode(program->containerStableId, selectedOrdinals[index]);
                    row->selectedChildOrdinals[index] = selectedOrdinals[index];
                    cursor = child->playable;
                }
                row->ContainerLoopWorld() = (scratch->packLeaseOwned || scratch->packLeaseBorrowed) ? harken::PlayableWorldViewV1{} : world;
                if (tree != SingleLeafTree::StaticQueuePath) {
                    const auto seed = context.callerSeed;
                    const bool servicesPrepared = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                        ? PrepareInitialFrontierPathServices(engine, *scratch, *row, authority, scratch->packPlaybackView,
                            scratch->packPlaybackView.WorldSemanticFingerprint(), seed, provisionalSequence, startFrame, context.actionQueueInitialization)
                        : PrepareInitialFrontierPathServices(engine, *scratch, *row, authority, world,
                            world.identity.runtimeSemanticFingerprint, seed, provisionalSequence, startFrame, context.actionQueueInitialization);
                    if (!servicesPrepared) {
                        context.result = VN_NO_VOICE;
                        (void)operations.Release(scratch);
                        return false;
                    }
                    frontierChild = engine.ResolvePlayableService(scratch->frontierResourceService);
                }
            }
        }
    }
    row->payload.kind = harken::TimelineEventKind::Start;
    row->payload.target = finalTarget;
    row->runtimeProgram.generation = row->rootInstance;
    row->runtimeProgram.payloads = &row->payload;
    row->runtimeProgram.payloadCount = 1;
    row->event.logicCommitSequence = provisionalSequence;
    row->event.executionOrdinal = planned.executionOrdinal;
    row->event.eventIndex = 0;
    row->event.transactionOrdinal = planned.executionOrdinal;
    row->event.subeventPhase = 20;
    row->event.payload = 0;
    row->schedule.ownerInstance = row->rootInstance;
    row->schedule.ownerInstanceScheduleEpoch =
        preparedRoot.ScheduleEpoch();
    row->schedule.transactionId = provisionalSequence;
    row->schedule.entryAnchorFrame = startFrame;
    row->schedule.events = &row->event;
    row->schedule.eventCount = 1;
    row->schedule.runtimeProgram = {row->rootInstance,
                                    &row->runtimeProgram};
    row->pendingFutureCount = 1;

    scratch->row = row;
    if (instanceKind == harken::PlayableKind::Container && selectionCount != 0) {
        row->activeLeafInstance = scratch->playableTreeExecutor.PreparedInstanceHandle(selectionCount - 1u);
        row->runtimeProgram.generation = row->activeLeafInstance;
        row->schedule.runtimeProgram = {row->runtimeProgram.generation, &row->runtimeProgram};
    }
    if (directScheduleLeaf) {
        const auto leafIndex = scratch->playableTreeExecutor.InstanceReservationCount() - 1u;
        row->activeLeafInstance = scratch->playableTreeExecutor.PreparedInstanceHandle(leafIndex);
        row->runtimeProgram.generation = row->activeLeafInstance;
        row->schedule.ownerInstance = row->activeLeafInstance;
        row->schedule.ownerInstanceScheduleEpoch = scratch->playableTreeExecutor.PreparedInstanceEpoch(leafIndex);
        row->schedule.runtimeProgram = {row->activeLeafInstance, &row->runtimeProgram};
    }
    if (frontierChild != nullptr) {
        row->runtimeProgram.generation = row->activeLeafInstance;
        row->schedule.ownerInstance = row->activeLeafInstance;
        row->schedule.ownerInstanceScheduleEpoch = scratch->playableTreeExecutor.PreparedInstanceEpoch(selectionCount - 1u);
        row->schedule.runtimeProgram = {row->runtimeProgram.generation, &row->runtimeProgram};
    }
    if (retainOrdinaryVariables) {
        if (!captureVariables || scratch->storage.initialVariableCut.Valid() ||
            scratch->storage.initialVariableService != nullptr) {
            (void)operations.Release(scratch);
            context.result = VN_BACKPRESSURE;
            return false;
        }
        scratch->storage.initialVariableService = &engine.variables;
        scratch->storage.initialVariableCut = std::exchange(initialVariables.ref, {});
    }
    if (!engine.PrepareNativeVoiceSide(*scratch, false, 1)) {
        (void)operations.Release(scratch);
        context.result = VN_BACKPRESSURE;
        return false;
    }
    const RetainedTimelineVoiceInstallBorrow retainedVoice{engine, *row};
    if (retainedVoice.Status() != VN_OK) {
        (void)operations.Release(scratch);
        context.result = retainedVoice.Status();
        return false;
    }
    const bool ordinarySingle = instanceKind == harken::PlayableKind::Container &&
        !directQueueSource && !retainOriginalQueueCurrentSource && (frontierChild == nullptr || !frontierChild->queueMode);
    bool variableAncestor = false;
    if (context.parentService.Valid() &&
        !ResolveScheduleVariableAncestor(engine, *row, &variableAncestor)) {
        (void)operations.Release(scratch);
        context.result = VN_BACKPRESSURE;
        return false;
    }
    const auto* musicParent = engine.ResolvePlayableService(context.parentService);
    // Scheduled Sounds can finish before logic observes their retired Start arm.
    // Keep their native Source receipt through completion and physical release.
    const bool retainedSound = instanceKind == harken::PlayableKind::Sound &&
        (variableAncestor || (context.privateScheduleOwner != nullptr && context.initialAdmissionGroup.Valid()) ||
            (musicParent != nullptr && (context.scheduleChild != nullptr || HasMusicScheduleAncestor(engine, *musicParent) ||
                (musicParent->queueMode && musicParent->scheduleTerminalChild != nullptr &&
                 musicParent->scheduleTerminalChild->content.kind == harken::PlayableKindV1::Sound))));
    auto* const resourceService = frontierChild != nullptr ? frontierChild
        : ordinarySingle || directQueueSource || retainOriginalQueueCurrentSource || retainedSound || scheduleTargetFade ? row : nullptr;
    const bool retainedNativeQueueSource = directQueueSource && scratch->initialForestPublication &&
        frontierChild == nullptr;
    auto* const memberService = frontierChild != nullptr && !context.directRoot ? frontierChild
        : retainedSound || retainedNativeQueueSource ? row : nullptr;
    harken::CapturedTimelineVoiceInstall memberVoice;
    if (memberService != nullptr) memberVoice = row->capturedVoice.Share();
    const auto memberLeaf = retainedSound ? preparedRoot.Handle() : row->activeLeafInstance;
    const auto memberEpoch = retainedSound ? preparedRoot.ScheduleEpoch() :
        frontierChild == nullptr && !retainedNativeQueueSource ? 0u
            : scratch->playableTreeExecutor.PreparedInstanceEpoch(selectionCount - 1u);
    const auto memberLogicalSlot = memberService == nullptr ? 0u :
        engine.playableStorage.MemberBase(memberService->partition.slot);
    std::size_t memberSlot = 0;
    harken::StableStoragePreparation memberRelations;
    if (memberService != nullptr && !engine.PrepareMemberRelationWrite(1, &memberRelations)) {
        (void)operations.Release(scratch);
        context.result = VN_BACKPRESSURE;
        return false;
    }
    const auto memberRelationUse = memberRelations.Use();
    if (memberService != nullptr && !PreparePlayableMemberStorage(engine, *memberService,
            memberLogicalSlot, memberLeaf, memberEpoch, &memberSlot)) {
        (void)operations.Release(scratch);
        context.result = VN_BACKPRESSURE;
        return false;
    }
    harken::ParentAudioGroupRef admissionGroup{};
    std::uint16_t admissionMember = UINT16_MAX;
    bool queueAdmission = false;
    if (!ResolveContainerInitialAdmission(context, *scratch,
            resourceService != nullptr ? *resourceService : *row, {}, UINT16_MAX,
            &admissionGroup, &admissionMember, &queueAdmission)) {
        context.result = VN_INVALID_ARG;
        (void)operations.Release(scratch);
        return false;
    }
    const auto currentBlock = engine.mixer.BlocksRendered();
    const auto startBlock = startFrame / engine.config.blockFrames;
    const bool tightStart = startBlock >= currentBlock &&
        startBlock - currentBlock <= engine.timelinePool.PublishLeadQuanta() + 1u;
    const bool ordinaryHandoff = tightStart && resourceService != nullptr &&
        context.privateScheduleOwner != nullptr && musicParent != nullptr &&
        musicParent->ordinaryChildHandoff && context.privateScheduleOwner->pendingScheduleChild ==
            &musicParent->ordinaryChildHandoff->entry;
    const bool scheduledHandoff = context.privateScheduleOwner != nullptr && musicParent != nullptr &&
        (ordinaryHandoff || HasMusicScheduleAncestor(engine, *musicParent) ||
         (musicParent->scheduleAggregate != nullptr && musicParent->scheduleAggregate->ordinary != nullptr));
    // A fixed resident start must be ready when the audio clock reaches
    // its lane, even if no control update has filed a timeline page.
    if (directQueueSource && retainedVoice.Input().facts->streamed) context.directQueueFixedStart = false;
    const bool directResident = directQueueSource && !retainedVoice.Input().facts->streamed &&
        (context.directQueueSignalOnlyNoOverlap || context.directQueueFixedStart);
    // The music gate already owns the fixed onset. Publish its prepared
    // leaf on installation so a sparse control tick cannot miss that onset.
    const bool publishOnInstallation = (music || scheduledHandoff || directResident) && !admissionGroup.Valid() &&
        !pendingImmediateEntry && !row->pendingDirectStartBinding && !retainOriginalQueueCurrentSource;
    // The native Queue entry owns only the Start operation; SourceTerminal
    // retains the Sound lifetime after that entry releases its timeline page.
    const auto* signalOwner = FindFrontierAttempt(engine, context.queueSignalEntryOwner);
    const bool signalAdmission = signalOwner != nullptr && signalOwner->initialQueueSignalAdmission != nullptr &&
        admissionGroup.Valid() && SameCanonicalDecision(admissionGroup.decision,
            signalOwner->initialQueueSignalAdmission->decision);
    if (queueAdmission || signalAdmission || (variableAncestor && resourceService && admissionGroup.Valid() &&
        (context.queueSignalEntryOwner.Valid() || (context.initialNativeForestOwner.Valid() &&
            musicParent && !HasMusicScheduleAncestor(engine, *musicParent)))))
        row->payload.reserved |= harken::kTimelineEventTransientStartArm;
    const bool pendingNativeSource = !retainOriginalQueueCurrentSource && admissionGroup.Valid() &&
        (InitialNativePlacementOwner(engine, *scratch) != nullptr ||
         ScheduleSourceNativeForestOwner(engine, *scratch) != nullptr);
    const TimelineVoiceInstallResult installed = context.musicQueueExhausted
        ? [] { TimelineVoiceInstallResult empty{}; empty.status = VN_OK; empty.emptySource = true; return empty; }()
        : InstallTimelineVoiceStart(
            engine, retainedVoice.Input(), row->runtimeProgram.generation, startFrame,
            row->rootInstance, row->rootInstance, nullptr, nullptr, admissionGroup, admissionMember,
            nullptr, &scratch->voiceStarts[0], nullptr, resourceService,
            context.parentService.Valid() ? (resourceService != nullptr ? resourceService : row) : nullptr,
            pendingImmediateEntry || row->pendingDirectStartBinding || pendingNativeSource,
            pendingNativeSource || (row->pendingDirectStartBinding && retainedVoice.Input().facts->streamed) ||
                (pendingImmediateEntry && (retainOriginalQueueCurrentSource ||
                scratch->storage.initialSelection.preparation.mode == harken::EngineSelectionPreparationMode::PendingInitial)),
            retainOriginalQueueCurrentSource, false,
            retainOrdinaryVariables ? &scratch->storage.initialVariableCut :
                captureVariables ? &initialVariables.ref : nullptr,
            {context.ReadFrame(startFrame), provisionalSequence, planned.executionOrdinal},
            retainOrdinaryVariables || context.initialForestReadCutOwner != nullptr,
            pendingImmediateEntry ? context.AuthoredOffset(startFrame, 0) : 0u, nullptr,
            publishOnInstallation ? TimelineVoiceInstallPublication::OnInstallation : TimelineVoiceInstallPublication::Default,
            instanceKind == harken::PlayableKind::Sound && !context.directRoot ? row : nullptr, context.privateScheduleOwner,
            context.fixedGroupSource, pendingNativeSource ? scratch : nullptr);
    // A later preparation refusal can retain this real fixed-slot owner.
    if (scratch->voiceStarts[0].prepared) scratch->voiceStartCount = 1;
    if (installed.status != VN_OK) {
        (void)operations.Release(scratch);
        context.result = installed.status;
        return false;
    }
    if (installed.emptySource) {
        // Empty media still owns a real Sound occurrence, but no Source hold.
        bool released = instanceKind == harken::PlayableKind::Sound;
        if (released && queueAdmission) {
            auto* forest = ResolveInitialNativeQueueForest(engine, *scratch);
            InitialSourceAdmission* admission = nullptr;
            released = forest != nullptr && VisitInitialScheduleAttempts(engine, *forest,
                [&](auto& attempt) noexcept {
                    for (auto& owned : attempt.initialSourceAdmissions) {
                        if (owned == nullptr || owned->decision.slot != admissionGroup.decision.slot ||
                            owned->decision.generation != admissionGroup.decision.generation) continue;
                        if (admission != nullptr) return false;
                        admission = owned.get();
                    }
                    return true;
                });
            released = released && admission != nullptr && !admission->prepared.Valid() &&
                !admission->committed.Valid() && admission->memberCount == admissionMember + 1u;
            if (released) --admission->memberCount;
        } else if (released && context.initialAdmissionGroup.Valid()) {
            released = context.initialAdmissionMemberCursor != nullptr &&
                *context.initialAdmissionMemberCursor == admissionMember + 1u;
            if (released) {
                --*context.initialAdmissionMemberCursor;
                if (context.fixedGroupSource != nullptr) context.fixedGroupSource->memberIndex = UINT16_MAX;
            }
        }
        if (released && memberService != nullptr) {
            const auto reference = engine.ReadPlayableMemberReference(memberLogicalSlot);
            harken::EnginePlayableServiceRow* owner = nullptr;
            std::size_t physicalSlot = 0;
            released = engine.ResolvePlayableMember(reference, &owner, &physicalSlot) &&
                owner == memberService && physicalSlot == memberSlot;
            if (released) {
                engine.ClearPlayableMemberReferences(memberLogicalSlot, 1);
                released = engine.ReleasePlayableMember(*memberService,
                    static_cast<std::uint32_t>(memberSlot - engine.playableStorage.MemberBase(memberService->partition.slot)));
            }
        }
        if (!released) {
            (void)operations.Release(scratch);
            context.result = VN_BACKPRESSURE;
            return false;
        }
        if (row->scheduleCohortSource != nullptr) {
            auto& source = *row->scheduleCohortSource;
            if (source.source.Valid() || source.body.Valid() || source.arm.Valid() || source.sourceIdentity != 0) {
                (void)operations.Release(scratch);
                context.result = VN_BACKPRESSURE;
                return false;
            }
            if (source.retention != nullptr) source.retention->service.Return();
            row->scheduleCohortSource = nullptr;
            row->scheduleSourceCohort = nullptr;
        }
        scratch->voiceStartCount = 0;
        row->scheduleLeafCount = 0;
        row->pendingDirectStartBinding = false;
        row->pendingDirectEntryFrame = 0;
        row->pendingImmediateEntry = false;
        SetPendingImmediateEntryWork(engine, *row, row->queueTimingPending);
        row->zeroWorkMarker = true;
        row->pendingFutureCount = 1;
        row->hasZeroWorkCompletion = false;
        row->zeroWorkCompletionFrame = 0;
        row->runtimeProgram.payloadCount = 0;
        row->schedule.eventCount = 0;
    } else {
        scratch->voiceStartCount = 1;
        row->arm = installed.armToken;
        row->renderHandle = installed.renderHandle;
        row->releaseObserver = installed.releaseObserver;
        row->monitorSelection = installed.monitorSelection;
        row->event.armToken = installed.armToken;
        row->schedule.armToken = installed.armToken;
        if (memberService != nullptr) {
            const auto* source = engine.sourceTerminals.Resolve(installed.sourceTerminal);
            const auto epoch = memberEpoch;
            const auto logicalSlot = memberLogicalSlot;
            const auto slot = memberSlot;
            if (source == nullptr || engine.ResolveSourceResourceOwner(source->resourceOwner) != memberService) {
                (void)operations.Release(scratch);
                context.result = VN_NO_VOICE;
                return false;
            }
            // Record the original prepared leaf in its actual Source owner partition.
            engine.MutablePlayableMember(slot).voice = std::move(memberVoice);
            engine.MutablePlayableMember(slot).leaf = row->leaf;
            engine.MutablePlayableMember(slot).arm = installed.armToken;
            engine.MutablePlayableMember(slot).render = installed.renderHandle;
            engine.MutablePlayableMember(slot).release = installed.releaseObserver;
            engine.MutablePlayableMember(slot).startFrame = startFrame;
            engine.SetPlayableMemberCompletion(slot, {memberLeaf, epoch, installed.sourceTerminal});
            engine.MutablePlayableMember(slot).monitorSelection = installed.monitorSelection;
            engine.MutablePlayableMember(slot).dynamic = 0;
            memberService->scheduleStorageBase = static_cast<std::uint32_t>(logicalSlot);
            if (frontierChild != nullptr) frontierChild->scheduleLeafCount = 1;
            // A Sound keeps its existing single-voice lifecycle. This native member
            // retains its source/epoch receipt independently of the Start arm.
            engine.MutablePlayableMember(slot).postSourceTailFrames = installed.postSourceTailFrames;
        }
        if ((ordinarySingle || scheduleTargetFade) && !FreezeInitialOrdinaryProgram(engine, *row, *resourceService, installed,
                row->activeLeafInstance, instanceKind == harken::PlayableKind::Sound ? preparedRoot.ScheduleEpoch()
                    : scratch->playableTreeExecutor.PreparedInstanceEpoch(reusePreparedTree ?
                        scratch->playableTreeExecutor.InstanceReservationCount() - 1u : selectionCount - 1u), context.scheduleTargetFade)) {
            (void)operations.Release(scratch);
            context.result = VN_BACKPRESSURE;
            return false;
        }
    }
    scratch->row = row;
    operations.BindAttemptOrigin(*scratch);
    scratch->prepared = true;

    if (!operations.RecordStep(*row)) {
            (void)operations.Release(scratch);
            context.result = VN_DEVICE_ERROR;
            return false;
        }
    return true;
}

} // namespace harken_api
