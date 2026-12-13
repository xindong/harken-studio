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

#include "ActionAdmissionPlan.h"
#include "ActionPublication.h"
#include "EntryOwnership.h"
#include "PendingActions.h"
#include "../container/PendingVariableControl.h"
#include "../container/QueuePlayback.h"
#include "../container/QueueResources.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackControl.h"
#include "../playback/PlaybackOperations.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/PlaybackTypes.h"
#include "../playback/StartPublication.h"
#include "../playback/VoicePublication.h"
#include "../schedule/SchedulePublication.h"

namespace harken_api {

void ServicePendingImmediateEntries(
    harken::Engine& engine,
    std::uint64_t* requiredPublicationFrame, std::uint64_t* blockingFrame,
    harken::EnginePlayableServiceRow* preparedSound, bool useAdmittedFrame) noexcept {
    const std::uint64_t blockFrames = engine.config.blockFrames;
    if (blockFrames == 0) return;
    const auto serviceByToken = [&](harken::EnginePlayableServiceToken token)
        -> harken::EnginePlayableServiceRow* {
        if (token.slot >= engine.playableServices.size()) return nullptr;
        auto& service = engine.playableServices[token.slot];
        return service.identity == token ? &service : nullptr;
    };
    const auto findOccupiedService = [&](harken::ActionFiringHandle root, const auto& matches)
        -> harken::EnginePlayableServiceRow* {
        for (harken::Engine::PlayableCohortCursor cursor{};
             auto* service = engine.NextOccupiedPlayableCohortService(root, &cursor);)
            if (matches(*service)) return service;
        return nullptr;
    };
    const auto leafCount = [&](const harken::EnginePlayableServiceRow& member) {
        if (member.variableControlIndependentFrontier) return member.scheduleLeafCount;
        if (!member.variableControlIndependentFrontier && member.scheduleLeafCount <= 1u &&
            member.frontierChildService.Valid() && !member.arm.Valid() && member.renderHandle == 0 &&
            member.activeLeafInstance == 0 && member.pendingImmediateEntry) {
            if (ResolvePlainInitialForwardedResource(engine, member, true, true) != nullptr)
                return 0u;
        }
        return std::max(1u, member.scheduleLeafCount);
    };
    const auto leafProgram = [&](harken::EnginePlayableServiceRow& member,
                                  std::uint32_t leaf) -> harken::ProgramView* {
        if (member.variableControlIndependentFrontier) {
            std::size_t logicalSlot = 0;
            std::size_t physicalSlot = 0;
            if (!ResolveImmediateInitialMemberSlots(
                    engine, member, leaf, &logicalSlot, &physicalSlot))
                return nullptr;
            return ResolveInitialMemberProgram(engine, logicalSlot);
        }
        if (member.HasFeatureArrays() && member.QueuePayload().queueCurrentProgramBank != nullptr)
            return ResolveQueueCurrentProgram(member, leaf);
        if (member.scheduleLeafCount <= 1u &&
            (!member.HasFeatureArrays() || !member.QueuePayload().queueCurrentCompositeOwner.Valid()))
            return leaf == 0 ? &member.schedule : nullptr;
        if (leaf >= member.scheduleLeafCount) return nullptr;
        const auto bases = StorageBasesForRow(engine, member);
        return ResolveInitialMemberProgram(engine, bases.member + leaf);
    };
    for (std::uint32_t serviceCursor = 0;
         auto* service = preparedSound != nullptr ? (serviceCursor++ == 0 ? preparedSound : nullptr)
                                                 : NextPendingImmediateEntryService(engine, &serviceCursor);) {
        auto& row = *service;
        // A completed entry can leave this conservative work set until the next service.
        if (!row.pendingImmediateEntry) {
            if (!row.queueTimingPending) SetPendingImmediateEntryWork(engine, row, false);
            continue;
        }
        if (row.phase != harken::EnginePlayableStartPhase::PendingImmediateEntry) continue;
        const auto root = row.PendingImmediateCohortRoot();
        bool timedPlay = false;
        if (auto* original = FindImmediateEntryAttempt(engine, root); original != nullptr) {
            timedPlay = original->hasTimedPlaySibling;
            if (original->privateVcProducerCount != 0 && row.identity != original->initialService) continue;
            if (original->QueueCoordinators().initialQueueCoordinator.Valid() &&
                original->producerSlot == UINT32_MAX && !original->plainSelected &&
                !engine.HasInitialSoundQueueCohort(*original) &&
                row.identity == original->initialService && row.queueMode &&
                row.scheduleLeafCount == 0 && !row.variableControlInstance.Valid()) {
                auto* resource = ResolvePlainInitialForwardedResource(engine, row, true);
                if (resource != nullptr && resource->HasFeatureArrays() && resource->queueMode &&
                    resource->queueFirstContinuationLane &&
                    resource->QueuePayload().queueUnplacedGroupCount == 2u &&
                    resource->scheduleLeafCount == 1u) {
                    original->initialService = resource->identity;
                    original->initialInvocationGeneration = resource->invocationGeneration;
                }
            }
            if ((engine.HasInitialSoundQueueCohort(*original) ||
                 original->QueueCoordinators().initialQueueCoordinator.Valid()) &&
                row.identity != original->initialService) continue;
            if (original->plainSelected) {
                ServiceOriginalPlainEntry(engine, *original);
                continue;
            }
            bool stopCaptureWaiting = false;
            for (harken::Engine::PlayableCohortCursor occupiedCursor{};
                 auto* occupiedService = engine.NextOccupiedPlayableCohortService(root, &occupiedCursor);) {
                auto& member = *occupiedService;
                if (member.phase == harken::EnginePlayableStartPhase::Free ||
                    member.PendingImmediateCohortRoot() != root || !member.pendingRegisteredStopCapture) continue;
                const auto status = harken::ServiceRegisteredStopCapture(engine, member.rootInstance, member.pendingCancellationFadeMs, member.pendingControlCause);
                stopCaptureWaiting |= status != harken::PlayableControlStatus::Ok || member.pendingRegisteredStopCapture;
            }
            if (stopCaptureWaiting) continue;
            if (engine.RegisteredPendingVariableCohortRepreparePending(*original)) {
                if (!original->producerAbortPending && engine.ServiceRegisteredPendingVariableCohortReprepare(*original) &&
                    !engine.deferRegisteredPendingVariableSelectionReplacementForTest &&
                    ServiceRegisteredPendingVariableGroupSelectionReplacement(engine, *original) ==
                        PendingVariableGroupSelectionResult::Refused && original->privateVcProducerCount != 0 &&
                    !engine.runtimeRecreateRequired) {
                    original->producerAbortPending = true;
                    original->producerFailureCapacity = false;
                    (void)ServiceAbortingVariableControlProducer(engine, *original, engine.mixer.BlocksRendered());
                }
                continue;
            }
        }
        bool cancellationPending = false;
        for (harken::Engine::PlayableCohortCursor occupiedCursor{};
             auto* occupiedService = engine.NextOccupiedPlayableCohortService(root, &occupiedCursor);) {
            auto& member = *occupiedService;
            if (member.phase != harken::EnginePlayableStartPhase::PendingImmediateEntry ||
                !member.pendingImmediateEntry ||
                member.PendingImmediateCohortRoot() != root) continue;
            if (PrivateImmediateEntryStopPending(member)) continue;
            if (!CompleteDeferredPlayableCancellation(
                    engine, member, engine.mixer.BlocksRendered()) ||
                (member.pendingCancellationIntent != 0 &&
                 !harken::ResumePendingPlayableCancellation(engine, member))) {
                cancellationPending = true;
            }
        }
        if (cancellationPending ||
            row.phase != harken::EnginePlayableStartPhase::PendingImmediateEntry ||
            !row.pendingImmediateEntry) continue;
        if (auto* active = FindImmediateEntryAttempt(engine, root)) {
            if (active->producerAbortPending) continue;
            harken::ImmediateLaneObservation observation{};
            if (engine.immediateActionLane.Observe(active->lane, &observation) &&
                observation.committed) continue;
            const harken::EngineFrontierAttemptToken token{active->producerSlot, active->producerGeneration};
            auto* producer = FindFrontierAttempt(engine, token);
            if (producer != nullptr && producer->row != nullptr &&
                (producer->row->identity.slot < engine.acceptedPendingVariableGroups.size()) &&
                engine.acceptedPendingVariableGroups[producer->row->identity.slot].leafRetirement !=
                    harken::Engine::OriginalPendingVariableGroupHolder::LeafRetirement::None) {
                if (producer->row != &row) continue;
                auto& group = engine.acceptedPendingVariableGroups[row.identity.slot];
                if (group.RepreparePending()) {
                    // Native Source observations finish through the ordinary Update.
                    // A returned Lane must not be filed with the old child layout.
                    const bool ready = group.ReprepareReady() || engine.ServicePendingVariableGroupReprepare(*producer, *active);
                    if (ready && group.reselectionRequested &&
                        ServicePendingVariableGroupSelectionReplacement(engine, *producer, *active) ==
                            PendingVariableGroupSelectionResult::Refused) {
                        active->producerAbortPending = true;
                        active->producerFailureCapacity = false;
                        (void)ServiceAbortingVariableControlProducer(engine, *active, engine.mixer.BlocksRendered());
                    }
                    continue;
                }
                auto anchor = ActionImmediateStartFrame(engine);
                bool sourceWaiting = false;
                const bool prepared = producer->variableControlCommitted &&
                    producer->storage.phase == harken::EngineFrontierAttemptPhase::PrivateCommitted &&
                    FilePendingVariableControlLane(engine, row, *producer, *active, anchor, &anchor, 0, 0, 0, 0, &sourceWaiting);
                if (!prepared && !sourceWaiting) {
                    active->producerAbortPending = true;
                    active->producerFailureCapacity = false;
                    (void)ServiceAbortingVariableControlProducer(engine, *active, engine.mixer.BlocksRendered());
                }
                continue;
            }
        }
        if (HasFixedImmediateSoundCohort(engine, root) &&
            findOccupiedService(root,
                [&](const auto& member) {
                    return member.PendingImmediateCohortRoot() == root && member.pendingImmediateRetry;
                }) != nullptr) {
            // A fixed-containing bank cannot replace its original installed sources.
            for (harken::Engine::PlayableCohortCursor occupiedCursor{};
                 auto* occupiedService = engine.NextOccupiedPlayableCohortService(root, &occupiedCursor);) {
                auto& member = *occupiedService;
                if (member.phase != harken::EnginePlayableStartPhase::PendingImmediateEntry ||
                    member.PendingImmediateCohortRoot() != root) continue;
                (void)AbortTimelineArm(engine, member.arm);
                member.pendingImmediateRetry = false;
                member.pendingImmediateEntry = false;
                member.phase = harken::EnginePlayableStartPhase::Cancelling;
                if (member.controlReason == harken::PlayableControlReason::None) {
                    member.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
                    member.controlReason = harken::PlayableControlReason::Deadline;
                    member.Invocation().actionTerminalResult = VN_BACKPRESSURE;
                    member.Invocation().actionTerminalReason = harken::ActionTerminalReason::Deadline;
                }
            }
            continue;
        }
        // Reselection owns its retiring source before generic cached-voice checks.
        if (auto* pending = FindImmediateEntryAttempt(engine, root)) {
            const bool ordinary = engine.HasPendingOrdinarySelection(*pending);
            if (ordinary) {
                const auto admitted = ActionImmediateStartFrame(engine);
                if (admitted > UINT64_MAX - (blockFrames - 1u)) continue;
                const auto anchor = ((admitted + blockFrames - 1u) / blockFrames) * blockFrames;
                VnRuntimeFaultCategory selectionFailure = VN_RUNTIME_FAULT_INTERNAL_STATE;
                const auto selected = engine.ServicePendingOrdinarySelections(*pending, anchor, &selectionFailure);
                if (selected == harken::Engine::PendingOrdinarySelectionResult::Rejected) {
                    if (!engine.immediateActionLane.Cancel(pending->lane) ||
                        !engine.RetireOriginalImmediateEntryLane(*pending, engine.mixer.BlocksRendered()))
                        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    else pending->lane = {};
                    continue;
                }
                if (selected == harken::Engine::PendingOrdinarySelectionResult::Waiting) continue;
                std::uint32_t inputs = 0;
                if (selected != harken::Engine::PendingOrdinarySelectionResult::Ready ||
                    !engine.PreparePendingSelectionCensusCommitInputs(*pending, &inputs)) {
                    engine.RequireRecreation(selectionFailure);
                    continue;
                }
                const auto ready = engine.selectionMemory.CanCommitPendingBatches(
                    pending->selectionCommitInputs.data(), inputs);
                if (ready == harken::SelectionMemoryStatusV1::NotHead) {
                    YieldSpeculativeLoopSelections(engine, pending->selectionCommitInputs.data(), inputs, anchor);
                    continue;
                }
                if (ready != harken::SelectionMemoryStatusV1::Ok) {
                    engine.RequireRecreation(ready == harken::SelectionMemoryStatusV1::RuntimeRecreateRequired
                        ? VN_RUNTIME_FAULT_GENERATION_EXHAUSTED : VN_RUNTIME_FAULT_INTERNAL_STATE);
                    continue;
                }
            }
        }
        bool retryPending = false;
        bool oldGenerationLive = false;
        for (harken::Engine::PlayableCohortCursor occupiedCursor{};
             auto* occupiedService = engine.NextOccupiedPlayableCohortService(root, &occupiedCursor);) {
            auto& member = *occupiedService;
            if (member.phase != harken::EnginePlayableStartPhase::PendingImmediateEntry ||
                member.PendingImmediateCohortRoot() != root ||
                !member.pendingImmediateRetry) continue;
            retryPending = true;
            const auto bases = StorageBasesForRow(engine, member);
            const auto renderAt = [&](std::uint32_t leaf) {
                return member.scheduleLeafCount > 1u
                    ? engine.ReadPlayableMember(bases.member + leaf).render
                    : member.renderHandle;
            };
            if (!member.pendingImmediateRetryStopIssued) {
                bool allIssued = true;
                for (std::uint32_t leaf = 0; leaf < leafCount(member); ++leaf) {
                    const auto render = renderAt(leaf);
                    if (!engine.voices.IsAlive(render) ||
                        engine.ledger.IsTerminating(render)) continue;
                    harken::CommandRecord stop{};
                    stop.opcode = harken::kOpcodeStop;
                    stop.payload.stop.handle = render;
                    if (engine.commands.TryPush(stop)) {
                        engine.ledger.MarkTerminating(render);
                    } else allIssued = false;
                }
                member.pendingImmediateRetryStopIssued = allIssued;
            }
            bool memberGenerationLive = !member.pendingImmediateRetryStopIssued;
            for (std::uint32_t leaf = 0; leaf < leafCount(member); ++leaf) {
                const auto render = renderAt(leaf);
                const auto observer = member.scheduleLeafCount > 1u
                    ? engine.ReadPlayableMember(bases.member + leaf).release
                    : member.releaseObserver;
                memberGenerationLive =
                    engine.voices.IsAlive(render) ||
                    !engine.voices.ReleaseObserved(observer) ||
                    memberGenerationLive;
                for (std::uint32_t sourceIndex = 0;
                     sourceIndex < engine.sourceTerminals.Capacity(); ++sourceIndex) {
                    const auto* source = engine.sourceTerminals.At(sourceIndex);
                    if (source->occupied && source->render == render)
                        memberGenerationLive = true;
                }
            }
            if (memberGenerationLive) {
                oldGenerationLive = true;
            }
        }
        if (oldGenerationLive) continue;
        if (retryPending) {
            for (harken::Engine::PlayableCohortCursor occupiedCursor{};
                 const auto* occupiedService = engine.NextOccupiedPlayableCohortService(root, &occupiedCursor);) {
                const auto& member = *occupiedService;
                if (member.phase != harken::EnginePlayableStartPhase::PendingImmediateEntry ||
                    member.PendingImmediateCohortRoot() != root || !member.pendingImmediateRetry ||
                    !member.queueNaturalEnd || member.queueSignalOnlyNoOverlap || !member.HasFeatureArrays() ||
                    member.QueuePayload().queueCurrentScheduleLeafCount != 1 ||
                    !harken::IsBoundKnownCompletionPredicate(member.QueuePayload().queueCurrentCompletion)) continue;
                const auto token = member.QueuePayload().queueCurrentOccurrence;
                if (token.slot >= engine.originalSingleOccurrenceBaselines.size()) continue;
                const auto& original = engine.originalSingleOccurrenceBaselines[token.slot];
                if (original.Valid() && !engine.timelineOccurrences.CanWithdrawOriginalSingleCompletionForRebind(
                        original, token, member.QueuePayload().queueCurrentCompletion.owner,
                        engine.timelineOccurrences.CompletionProgressOf(token),
                        member.QueuePayload().queueCurrentCompletion.renderGeneration,
                        engine.timelineOccurrences.ScheduleEpochOf(token))) oldGenerationLive = true;
            }
            // Actual foreign storage keeps this old episode intact. A later normal
            // Update retries only after its genuine Return; no new command is issued.
            if (oldGenerationLive) continue;
            for (harken::Engine::PlayableCohortCursor occupiedCursor{};
                 auto* occupiedService = engine.NextOccupiedPlayableCohortService(root, &occupiedCursor);) {
                auto& member = *occupiedService;
                if (member.phase != harken::EnginePlayableStartPhase::PendingImmediateEntry ||
                    member.PendingImmediateCohortRoot() != root ||
                    !member.pendingImmediateRetry) continue;
                const auto bases = StorageBasesForRow(engine, member);
                for (std::uint32_t leaf = 0; leaf < leafCount(member); ++leaf) {
                    const auto arm = member.scheduleLeafCount > 1u
                        ? engine.ReadPlayableMember(bases.member + leaf).arm
                        : member.arm;
                    const auto render = member.scheduleLeafCount > 1u
                        ? engine.ReadPlayableMember(bases.member + leaf).render
                        : member.renderHandle;
                    if (member.HasFeatureArrays() && member.queueNaturalEnd && !member.queueSignalOnlyNoOverlap &&
                        member.QueuePayload().queueCurrentScheduleLeafCount == 1 && member.frontierArmPin.Valid()) continue;
                    if (!DropTimelineArm(engine, arm,
                                         std::max<std::uint64_t>(
                                             1u, engine.mixer.BlocksRendered())))
                        oldGenerationLive = true;
                    (void)engine.ClearTimelineVoiceInstallIdentity(render);
                }
            }
            if (oldGenerationLive) continue;
            bool replaced = true;
            std::uint32_t replacementCount = 0;
            {
                PreparedTimelineStarts starts(engine);
                const auto storedSingle = [&](const harken::EnginePlayableServiceRow& service) {
                    return service.HasFeatureArrays() && !service.queueMode && !service.variableControlInstance.Valid() &&
                        service.scheduleLeafCount <= 1 && service.QueuePayload().queueCurrentPrograms.count == 1
                        ? engine.FindQueueProgramMember(service.QueuePayload().queueCurrentProgramBank, service.QueuePayload().queueCurrentPrograms.first)
                        : nullptr;
                };
                std::uint32_t singleCount = 0;
                for (harken::Engine::PlayableCohortCursor cursor{}; const auto* service = engine.NextOccupiedPlayableCohortService(root, &cursor);)
                    if (service->phase == harken::EnginePlayableStartPhase::PendingImmediateEntry &&
                        service->PendingImmediateCohortRoot() == root && service->pendingImmediateRetry &&
                        storedSingle(*service) != nullptr) ++singleCount;
                if (singleCount != 0) replaced = starts.ReserveQueuePrograms(row, {singleCount, singleCount});
                struct RetryCompletionWithdrawal {
                    harken::EnginePlayableServiceRow* row = nullptr;
                    std::uint32_t preparationIndex = 0;
                    harken::SourceTerminalToken source{};
                    harken::VoiceReleaseObserver release{};
                    VnVoiceHandle render = 0;
                    bool newPinGranted = false;
                    bool mutationBound = false;
                    bool ownerWithdrawn = false;
                };
                std::array<RetryCompletionWithdrawal, harken::kMaxKnownScheduleLeaves> withdrawals{};
                std::size_t withdrawalCount = 0;
                for (harken::Engine::PlayableCohortCursor occupiedCursor{};
                     auto* occupiedService = engine.NextOccupiedPlayableCohortService(root, &occupiedCursor);) {
                    if (!replaced) break;
                    auto& member = *occupiedService;
                    if (member.phase != harken::EnginePlayableStartPhase::PendingImmediateEntry ||
                        member.PendingImmediateCohortRoot() != root ||
                        !member.pendingImmediateRetry) continue;
                    const auto bases = StorageBasesForRow(engine, member);
                    for (std::uint32_t leaf = 0;
                         leaf < leafCount(member); ++leaf) {
                        auto* prepared = starts.At(replacementCount);
                        const auto slot = bases.member + leaf;
                        const RetainedTimelineVoiceInstallBorrow voice{engine, member,
                            !member.usesCapturedScheduleVoices && member.scheduleLeafCount > 1u
                                ? &engine.ReadPlayableMember(slot).voice : nullptr, leaf};
                        if (voice.Status() != VN_OK) {
                            replaced = false;
                            break;
                        }
                        const bool terminalCurrent = member.HasFeatureArrays() && member.queueNaturalEnd &&
                            !member.queueSignalOnlyNoOverlap && member.QueuePayload().queueCurrentScheduleLeafCount == 1 &&
                            harken::IsBoundKnownCompletionPredicate(member.QueuePayload().queueCurrentCompletion);
                        const auto physicalSlot = terminalCurrent ? member.QueuePayload().queueCurrentScheduleBase : slot;
                        const auto leafInstance = member.scheduleLeafCount > 1u || terminalCurrent
                            ? engine.ReadPlayableMember(physicalSlot).completion.leafInstance : 0;
                        auto* publicRoot = serviceByToken(member.Invocation().rootService);
                        if (publicRoot != nullptr &&
                            (publicRoot->invocation != member.invocation ||
                             publicRoot->invocationGeneration != member.invocationGeneration))
                            publicRoot = nullptr;
                        const auto completionProgram = member.HasFeatureArrays()
                            ? member.QueuePayload().queueCurrentCompletion.program : harken::PlayableProgramKey{};
                        const auto oldOccurrence = member.HasFeatureArrays()
                            ? member.QueuePayload().queueCurrentOccurrence : harken::OccurrenceToken{};
                        auto* retiringOriginal = terminalCurrent &&
                            oldOccurrence.slot < engine.originalSingleOccurrenceBaselines.size() &&
                            engine.originalSingleOccurrenceBaselines[oldOccurrence.slot].Valid()
                            ? &engine.originalSingleOccurrenceBaselines[oldOccurrence.slot] : nullptr;
                        const auto* retiringProgress = terminalCurrent
                            ? engine.timelineOccurrences.CompletionProgressOf(oldOccurrence) : nullptr;
                        const auto retiringRenderGeneration = member.HasFeatureArrays()
                            ? member.QueuePayload().queueCurrentCompletion.renderGeneration : 0u;
                        const auto retiringScheduleEpoch = engine.timelineOccurrences.ScheduleEpochOf(oldOccurrence);
                        harken::TimelineArmObservation originalArm{};
                        const auto& retired = member.plainInitialRetryRetirement;
                        std::uint32_t cohortLeaves = 0;
                        if (terminalCurrent) {
                            for (harken::Engine::PlayableCohortCursor candidateCursor{};
                                 const auto* service = engine.NextOccupiedPlayableCohortService(root, &candidateCursor);) {
                                const auto& candidate = *service;
                                if (candidate.phase == harken::EnginePlayableStartPhase::PendingImmediateEntry &&
                                    candidate.PendingImmediateCohortRoot() == root && candidate.pendingImmediateRetry)
                                    cohortLeaves += leafCount(candidate);
                            }
                        }
                        const bool uniquePlainRetry = terminalCurrent && replacementCount == 0 && cohortLeaves == 1 &&
                            retired.lane.Valid() && retired.cohort == root && publicRoot != nullptr &&
                            engine.ResolvePlayableService(retired.root) == publicRoot &&
                            engine.ResolvePlayableService(retired.resource) == &member &&
                            retired.arm.slot == member.arm.slot && retired.arm.generation == member.arm.generation &&
                            retired.arm.renderSlot == member.arm.renderSlot &&
                            retired.arm.renderGeneration == member.arm.renderGeneration &&
                            retired.occurrence.slot == member.QueuePayload().queueCurrentOccurrence.slot &&
                            retired.occurrence.generation == member.QueuePayload().queueCurrentOccurrence.generation &&
                            retired.source.slot == engine.ReadPlayableMember(physicalSlot).completion.source.slot &&
                            retired.source.generation == engine.ReadPlayableMember(physicalSlot).completion.source.generation &&
                            harken::SameCompletionOwner(retired.owner, member.QueuePayload().queueCurrentCompletion.owner) &&
                            harken::SamePlayableProgramKey(retired.program, member.QueuePayload().queueCurrentCompletion.program);
                        if (terminalCurrent && (!uniquePlainRetry || (publicRoot == nullptr || member.immediateLane.Valid() ||
                                !member.frontierArmPin.Valid() ||
                                !engine.timelineArms.Observe(member.arm, &originalArm) ||
                                originalArm.startedBlockSequence != 0 ||
                                originalArm.state != harken::ArmState::Tombstoned ||
                                ResolvePlainInitialForwardedResource(engine, *publicRoot, true, true) != &member ||
                                !engine.timelineOccurrences.RollbackCompletionOwnerPinExact(
                                    member.QueuePayload().queueCurrentOccurrence, member.QueuePayload().queueCurrentCompletion.owner)))) {
                            replaced = false;
                            break;
                        }
                        RetryCompletionWithdrawal* withdrawal = nullptr;
                        if (terminalCurrent) {
                            if (withdrawalCount == withdrawals.size()) {
                                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                                replaced = false;
                                break;
                            }
                            withdrawal = &withdrawals[withdrawalCount++];
                            withdrawal->row = &member;
                            withdrawal->preparationIndex = replacementCount;
                            withdrawal->ownerWithdrawn = true;
                        }
                        if (terminalCurrent &&
                            (!engine.timelineOccurrences.UnbindCompletionProgress(member.QueuePayload().queueCurrentOccurrence,
                                member.QueuePayload().queueCurrentCompletion.renderGeneration) ||
                             !member.frontierArmPin.Release(engine.mixer.BlocksRendered()) ||
                             !DropTimelineArm(engine, member.arm, engine.mixer.BlocksRendered()))) {
                            replaced = false;
                            break;
                        }
                        if (retiringOriginal != nullptr &&
                            !engine.timelineOccurrences.ReturnWithdrawnOriginalSingleCompletionForRebind(
                                *retiringOriginal, oldOccurrence, member.QueuePayload().queueCurrentCompletion.owner,
                                retiringProgress, retiringRenderGeneration, retiringScheduleEpoch)) {
                            replaced = false;
                            break;
                        }
                        const auto* currentProgram = leafProgram(member, leaf);
                        auto* oldSingle = storedSingle(member);
                        const auto generation = leafInstance != 0 ? leafInstance
                            : currentProgram != nullptr ? currentProgram->runtimeProgram.programGeneration : 0;
                        if (prepared == nullptr || generation == 0) {
                            replaced = false;
                            break;
                        }
                        const auto installed = InstallTimelineVoiceStart(
                                engine, voice.Input(), generation, terminalCurrent ? member.startFrame : 0,
                                terminalCurrent ? publicRoot->rootInstance : member.rootInstance,
                                terminalCurrent ? publicRoot->rootInstance : member.rootInstance,
                                terminalCurrent ? &member.QueuePayload().queueCurrentOccurrence : nullptr,
                                terminalCurrent ? &completionProgram : nullptr, {}, UINT16_MAX,
                                nullptr, prepared, nullptr, terminalCurrent || oldSingle != nullptr ? &member : nullptr, nullptr,
                                true, false, terminalCurrent, false, nullptr, {}, false, 0);
                        if (installed.status != VN_OK) {
                            replaced = false;
                            break;
                        }
                        if (oldSingle != nullptr) {
                            auto& bank = *starts.QueueBank();
                            const auto programIndex = bank.programCount;
                            auto* replacement = engine.AcquireQueueProgramMember(bank, programIndex);
                            if (replacement == nullptr ||
                                !engine.PreparePlayableMemberBinding(member, 0, bank.members[programIndex])) {
                                replaced = false;
                                break;
                            }
                            CaptureQueueProgramMember(engine, *replacement, oldSingle->voice.Share(), oldSingle->leaf,
                                installed, oldSingle->startFrame, oldSingle->occurrence);
                            engine.SetPlayableMemberCompletion(*replacement, {oldSingle->completion.leafInstance,
                                oldSingle->completion.leafEpoch, installed.sourceTerminal});
                            auto schedule = *currentProgram;
                            auto event = schedule.events[0];
                            event.armToken = installed.armToken;
                            schedule.events = &event;
                            schedule.armToken = installed.armToken;
                            if (FreezeQueueProgram(engine, bank, schedule) == nullptr) {
                                replaced = false;
                                break;
                            }
                        }
                        if (withdrawal != nullptr) {
                            withdrawal->source = prepared->sourceTerminal;
                            withdrawal->release = prepared->releaseObserver;
                            withdrawal->render = prepared->renderHandle;
                            withdrawal->newPinGranted =
                                prepared->completionPredictability == harken::CompletionPredictability::KnownFinite &&
                                (retiringOriginal != nullptr
                                    ? engine.PinOriginalSingleCompletionOwner(member.QueuePayload().queueCurrentOccurrence,
                                        member.QueuePayload().queueCurrentCompletion.owner)
                                    : engine.timelineOccurrences.TryPinCompletionOwner(member.QueuePayload().queueCurrentOccurrence,
                                        member.QueuePayload().queueCurrentCompletion.owner));
                            withdrawal->ownerWithdrawn = !withdrawal->newPinGranted;
                            withdrawal->mutationBound = withdrawal->newPinGranted &&
                                engine.ledger.BindCompletionMutation(prepared->ledgerSlot,
                                    {member.QueuePayload().queueCurrentOccurrence, member.QueuePayload().queueCurrentCompletion.owner});
                            if (!withdrawal->mutationBound) {
                                replaced = false;
                                break;
                            }
                        }
                        ++replacementCount;
                    }
                    if (!replaced) break;
                }
                harken::StableStoragePreparation relationBacking;
                if (replaced)
                    replaced = engine.PrepareMemberRelationWrite(replacementCount, &relationBacking);
                const auto relationUse = relationBacking.Use();
                if (replaced)
                    replaced = starts.ReserveCommands() &&
                        starts.Commit(row.ticket, true);
                if (!replaced) {
                    // This retry has no transaction/group publications; its owner cancels before any command head.
                    for (std::size_t index = 0; index < withdrawalCount; ++index) {
                        auto& proof = withdrawals[index];
                        auto* installed = starts.At(proof.preparationIndex);
                        if (installed != nullptr && installed->renderHandle != 0) {
                            proof.source = installed->sourceTerminal;
                            proof.release = installed->releaseObserver;
                            proof.render = installed->renderHandle;
                        }
                        if (proof.mutationBound &&
                            (installed == nullptr ||
                             !engine.ledger.ClearCompletionMutationExact(installed->ledgerSlot,
                                {proof.row->QueuePayload().queueCurrentOccurrence, proof.row->QueuePayload().queueCurrentCompletion.owner}))) {
                            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                            continue;
                        }
                        proof.mutationBound = false;
                        if (proof.newPinGranted) {
                            proof.ownerWithdrawn = engine.timelineOccurrences.RollbackCompletionOwnerPinExact(
                                proof.row->QueuePayload().queueCurrentOccurrence, proof.row->QueuePayload().queueCurrentCompletion.owner);
                            if (!proof.ownerWithdrawn) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                            else proof.newPinGranted = false;
                        }
                    }
                    starts.Cancel(withdrawalCount == 1);
                    for (std::size_t index = 0; index < withdrawalCount; ++index) {
                        const auto& proof = withdrawals[index];
                        harken::EngineImmediateRetryCleanup held{};
                        held.service = PlayableServiceReference(*proof.row);
                        held.cohort = root;
                        held.occurrence = proof.row->QueuePayload().queueCurrentOccurrence;
                        held.owner = proof.row->QueuePayload().queueCurrentCompletion.owner;
                        held.program = proof.row->QueuePayload().queueCurrentCompletion.program;
                        held.source = proof.source;
                        held.release = proof.release;
                        held.render = proof.render;
                        const auto* installed = starts.At(proof.preparationIndex);
                        held.ledgerSlot = installed != nullptr ? installed->ledgerSlot : UINT32_MAX;
                        held.newPinGranted = proof.newPinGranted;
                        held.mutationBound = proof.mutationBound;
                        held.ownerWithdrawn = proof.ownerWithdrawn;
                        held.sourceReleased = ObserveRetiredRetrySource(engine, held, *proof.row);
                        harken::CompletionOwnerRef actualOwner{};
                        if (!held.ownerWithdrawn || !held.sourceReleased ||
                            engine.timelineOccurrences.CaptureCompletionOwner(held.occurrence, &actualOwner) ||
                            engine.timelineOccurrences.CompletionProgressOf(held.occurrence) != nullptr ||
                            (held.render != 0 && (engine.voices.IsAlive(held.render) ||
                                engine.ledger.OwnerForRender(held.render).live)) ||
                            (installed != nullptr && installed->renderHandle != 0)) {
                            starts.RetainRetryCleanup(held);
                            continue;
                        }
                        proof.row->QueuePayload().queueCurrentCompletion = {};
                    }
                }
                if (replaced) {
                    std::uint32_t index = 0;
                    std::uint32_t singleProgramIndex = 0;
                    for (harken::Engine::PlayableCohortCursor occupiedCursor{};
                         auto* occupiedService = engine.NextOccupiedPlayableCohortService(root, &occupiedCursor);) {
                        auto& member = *occupiedService;
                        if (member.phase != harken::EnginePlayableStartPhase::PendingImmediateEntry ||
                            member.PendingImmediateCohortRoot() != root ||
                            !member.pendingImmediateRetry) continue;
                        const auto bases = StorageBasesForRow(engine, member);
                        for (std::uint32_t leaf = 0;
                             leaf < leafCount(member); ++leaf) {
                            const auto* installed = starts.At(index++);
                            if (storedSingle(member) != nullptr) {
                                if (!BindSinglePlayableProgram(engine, member, *starts.QueueBank(), singleProgramIndex++))
                                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                                continue;
                            }
                            if (member.scheduleLeafCount > 1u || member.usesCapturedScheduleVoices) {
                                const auto slot = bases.member + leaf;
                                engine.MutablePlayableMember(slot).arm =
                                    installed->arm;
                                engine.MutablePlayableMember(slot).render =
                                    installed->renderHandle;
                                engine.MutablePlayableMember(slot).release =
                                    installed->releaseObserver;
                                engine.MutablePlayableMember(slot).monitorSelection = installed->monitorSelection;
                            }
                            if (auto* program = leafProgram(member, leaf)) {
                                program->armToken = installed->arm;
                                if (program->events != nullptr)
                                    const_cast<harken::EventTemplate*>(program->events)[0].armToken = installed->arm;
                                if (member.HasFeatureArrays() && member.QueuePayload().queueCurrentProgramBank != nullptr) {
                                    auto& bank = *member.QueuePayload().queueCurrentProgramBank;
                                    const auto programIndex = member.QueuePayload().queueCurrentPrograms.first + leaf;
                                    assert(programIndex < bank.programCount);
                                    bank.releaseObservers[programIndex] = installed->releaseObserver;
                                }
                            }
                            if (member.HasFeatureArrays() && leaf == 0 && member.queueNaturalEnd &&
                                !member.queueSignalOnlyNoOverlap && member.QueuePayload().queueCurrentScheduleLeafCount == 1 &&
                                harken::IsBoundKnownCompletionPredicate(member.QueuePayload().queueCurrentCompletion)) {
                                harken::KnownCompletionPredicateV1 rebound{};
                                if (!harken::BindKnownCompletionPredicate(installed->completionPredicate,
                                        member.QueuePayload().queueCurrentCompletion.program, member.QueuePayload().queueCurrentCompletion.owner,
                                        &rebound)) {
                                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                                    continue;
                                }
                                member.QueuePayload().queueCurrentCompletion = rebound;
                                const auto slot = member.QueuePayload().queueCurrentScheduleBase;
                                engine.SetPlayableMemberSource(engine.MutablePlayableMember(slot), installed->sourceTerminal);
                                engine.MutablePlayableMember(slot).monitorSelection = installed->monitorSelection;
                                engine.RefreshPlayableMemberOnset(slot);
                                engine.MutablePlayableMember(slot).arm = installed->arm;
                                engine.MutablePlayableMember(slot).render = installed->renderHandle;
                                engine.MutablePlayableMember(slot).release = installed->releaseObserver;
                            }
                            if (leaf == 0) {
                                member.arm = installed->arm;
                                member.renderHandle = installed->renderHandle;
                                member.releaseObserver = installed->releaseObserver;
                                member.monitorSelection = installed->monitorSelection;
                                member.event.armToken = installed->arm;
                                member.schedule.armToken = installed->arm;
                            }
                        }
                        member.plainInitialRetryRetirement = {};
                        member.pendingImmediateRetry = false;
                        member.pendingImmediateRetryStopIssued = false;
                    }
                }
            }
            if (!replaced) {
                for (harken::Engine::PlayableCohortCursor occupiedCursor{};
                     auto* occupiedService = engine.NextOccupiedPlayableCohortService(root, &occupiedCursor);) {
                    auto& member = *occupiedService;
                    if (member.phase != harken::EnginePlayableStartPhase::PendingImmediateEntry ||
                        member.PendingImmediateCohortRoot() != root) continue;
                    member.pendingImmediateEntry = false;
                    member.pendingImmediateRetry = false;
                    member.phase = harken::EnginePlayableStartPhase::Cancelling;
                    member.controlLifecycle =
                        harken::PlayableControlLifecycle::FailingSourceActive;
                    member.controlReason = harken::PlayableControlReason::StartRefused;
                    member.Invocation().actionTerminalResult = VN_BACKPRESSURE;
                    member.Invocation().actionTerminalReason =
                        harken::ActionTerminalReason::Capacity;
                }
            }
            if (engine.timelineStartScratch.retryCleanup.active) return;
            continue;
        }
        bool awaitingApply = false;
        bool awaitingMedia = false;
        bool invalidArm = false;
        bool nestedSelection = false;
        bool relativeLeaves = true;
#if defined(_WIN32) && defined(HARKEN_WINDOWS_GAME_LOW_LATENCY)
        bool onlyRelativeSounds = engine.gameOutputStartup.Opening() || engine.device.UsesGameOutput();
#endif
        for (harken::Engine::PlayableCohortCursor occupiedCursor{};
             auto* occupiedService = engine.NextOccupiedPlayableCohortService(root, &occupiedCursor);) {
            auto& member = *occupiedService;
            if (member.phase != harken::EnginePlayableStartPhase::PendingImmediateEntry ||
                !member.pendingImmediateEntry ||
                member.PendingImmediateCohortRoot() != root) continue;
#if defined(_WIN32) && defined(HARKEN_WINDOWS_GAME_LOW_LATENCY)
            onlyRelativeSounds &= IsIndependentRelativeSound(member);
#endif
            const bool ordinary = IsOrdinaryContainerStart(member);
            nestedSelection |= ordinary && member.selectionCount > 1u;
            relativeLeaves &= (ordinary || member.root.kind == harken::PlayableKindV1::Sound) &&
                member.pendingImmediateTimeDomain == harken::ImmediateLaneTimeDomain::RelativeToAnchor &&
                member.startFrame == row.startFrame;
            for (std::uint32_t leaf = 0; leaf < leafCount(member); ++leaf) {
                const auto* program = leafProgram(member, leaf);
                harken::TimelineArmObservation arm{};
                if (program == nullptr ||
                    !engine.timelineArms.Observe(program->armToken, &arm) ||
                    (arm.state != harken::ArmState::Armed &&
                     arm.state != harken::ArmState::PendingApply)) {
                    invalidArm = true;
                } else if (arm.state == harken::ArmState::PendingApply) {
                    awaitingApply = true;
                }
                if (program != nullptr && program->eventCount == 1 && program->events != nullptr &&
                    program->events[0].frameOffsetFromEntry == 0 &&
                    member.pendingImmediateTimeDomain == harken::ImmediateLaneTimeDomain::RelativeToAnchor &&
                    !member.pendingCancellationIntent) {
                    const auto& token = program->armToken;
                    const auto render = (static_cast<std::uint64_t>(token.renderGeneration) << 32) | token.renderSlot;
                    harken::EngineTimelineVoiceInstallIdentity installed{};
                    if (engine.CaptureTimelineVoiceInstallIdentity(render, &installed) && installed.streamed) {
                        const auto media = engine.CapturedTimelineStreamStartStatus(installed);
                        awaitingMedia |= media == harken::VariableReadCutStatus::Waiting;
                        invalidArm |= media == harken::VariableReadCutStatus::Failed;
                    }
                }
            }
        }
        if (awaitingApply && preparedSound == nullptr) {
            // A slow game frame can publish well beyond the normal lead for
            // deferred steps. Leave the common start writable until the device
            // acknowledges the relative members or the anchor has passed.
            if (timedPlay && blockingFrame != nullptr &&
                row.pendingImmediateTimeDomain == harken::ImmediateLaneTimeDomain::RelativeToAnchor &&
                row.startFrame / blockFrames > engine.mixer.BlocksRendered())
                *blockingFrame = std::min(*blockingFrame, row.startFrame);
            continue;
        }
        if (invalidArm) {
            for (harken::Engine::PlayableCohortCursor occupiedCursor{};
                 auto* occupiedService = engine.NextOccupiedPlayableCohortService(root, &occupiedCursor);) {
                auto& member = *occupiedService;
                if (member.phase != harken::EnginePlayableStartPhase::PendingImmediateEntry ||
                    member.PendingImmediateCohortRoot() != root) continue;
                member.pendingImmediateEntry = false;
                member.phase = harken::EnginePlayableStartPhase::Cancelling;
                member.controlLifecycle =
                    harken::PlayableControlLifecycle::FailingSourceActive;
                member.controlReason = harken::PlayableControlReason::StartRefused;
            }
            continue;
        }
        std::uint64_t admittedFrame = ActionImmediateStartFrame(engine);
        // Early device acknowledgement must not advance the relative members
        // ahead of the clock already used for their fixed siblings.
        if (timedPlay && row.pendingImmediateTimeDomain == harken::ImmediateLaneTimeDomain::RelativeToAnchor)
            admittedFrame = std::max(admittedFrame, row.startFrame);
        // Keep a reachable anchor after the sources acknowledge. Moving it
        // would shift nested selections or shorten an authored sibling delay.
        if (((nestedSelection && relativeLeaves) || timedPlay) && row.startFrame < admittedFrame &&
            row.startFrame >= engine.timelinePool.PublishCutoffFrame() && blockFrames != 0 &&
            row.startFrame / blockFrames > engine.mixer.BlocksRendered()) {
            (void)EnsurePlayableTimelineWindowAtFrame(engine, row.startFrame, &admittedFrame, false);
        }
#if defined(_WIN32) && defined(HARKEN_WINDOWS_GAME_LOW_LATENCY)
        // These arms have already been applied. Only advance a relative Sound
        // cohort if the next block clears the published cutoff and the consumer
        // can reach it. Keep the ordinary admission when the recheck fails.
        if (onlyRelativeSounds && blockFrames != 0) {
            const auto rendered = engine.mixer.BlocksRendered();
            if (rendered < UINT64_MAX / blockFrames) {
                const auto earliest = std::max(engine.timelinePool.PublishCutoffFrame(),
                    (rendered + 1u) * blockFrames);
                if (earliest < admittedFrame)
                    (void)EnsurePlayableTimelineWindowAtFrame(engine, earliest, &admittedFrame, false);
            }
        }
#endif
        if (preparedSound != nullptr) {
            const auto rendered = engine.mixer.BlocksRendered();
            if (rendered > UINT64_MAX / blockFrames) continue;
            admittedFrame = rendered * blockFrames;
            if (useAdmittedFrame) admittedFrame = std::max(admittedFrame, row.startFrame);
        }
        if (admittedFrame > UINT64_MAX - (blockFrames - 1u)) continue;
        std::uint64_t startFrame =
            ((admittedFrame + blockFrames - 1u) / blockFrames) * blockFrames;
        const auto earliestSafeFrame = startFrame;
        const bool fixedSoundCohort = HasFixedImmediateSoundCohort(engine, root);
        bool fixedDeadlineExpired = false;
        bool arithmeticOverflow = false;
        bool invalidTiming = false;
        std::uint64_t lastResolvedDue = startFrame;
        const auto validateCohortTiming = [&](std::uint64_t anchor) {
            for (harken::Engine::PlayableCohortCursor occupiedCursor{};
                 auto* occupiedService = engine.NextOccupiedPlayableCohortService(root, &occupiedCursor);) {
                auto& member = *occupiedService;
                if (member.phase != harken::EnginePlayableStartPhase::PendingImmediateEntry ||
                    member.PendingImmediateCohortRoot() != root) continue;
                const auto bases = StorageBasesForRow(engine, member);
                for (std::uint32_t leaf = 0; leaf < leafCount(member); ++leaf) {
                    const auto* program = leafProgram(member, leaf);
                    std::uint64_t base = 0, actual = 0;
                    bool overflow = false;
                    if (program == nullptr ||
                        !ResolvePendingImmediateLeafFrame(member, *program, anchor, &base, &actual, &overflow)) {
                        arithmeticOverflow |= overflow;
                        invalidTiming = true;
                        break;
                    }
                    fixedDeadlineExpired |= member.pendingImmediateTimeDomain ==
                        harken::ImmediateLaneTimeDomain::FixedAbsoluteFrame && actual < earliestSafeFrame;
                    lastResolvedDue = std::max(lastResolvedDue, actual);
                    std::size_t physicalSlot = 0, logicalSlot = 0;
                    const bool memberSlot = member.variableControlIndependentFrontier &&
                        ResolveImmediateInitialMemberSlots(engine, member, leaf, &logicalSlot, &physicalSlot);
                    const RetainedTimelineVoiceInstallBorrow voice{engine, member,
                        member.usesCapturedScheduleVoices ? nullptr :
                            memberSlot ? &engine.ReadPlayableMember(physicalSlot).voice :
                            member.scheduleLeafCount > 1u
                                ? &engine.ReadPlayableMember(bases.member + leaf).voice : nullptr, leaf};
                    if (voice.Status() != VN_OK) {
                        invalidTiming = true;
                        break;
                    }
                    const auto duration = voice.Input().facts->authoredDurationFrames;
                    if (duration != UINT64_MAX && duration > UINT64_MAX - actual) {
                        arithmeticOverflow = true;
                        invalidTiming = true;
                        break;
                    }
                }
            }
            return !fixedDeadlineExpired && !invalidTiming;
        };
        // A dry relative Sound can wait only while every fixed member still has a legal start.
        if (awaitingMedia && !fixedSoundCohort) continue;
        bool filingFailed = !validateCohortTiming(startFrame);
        if (awaitingMedia && !filingFailed) continue;
        if (filingFailed && !fixedSoundCohort) continue;
        bool privatePinGroupsFailed = false;
        bool privateInitialCleanupOwned = false;
        std::uint32_t eventCount = 0;
        std::uint64_t lastQuantum = startFrame / blockFrames;
        const std::uint64_t provisionalQueueAnchor = startFrame;
        auto* attempt = FindImmediateEntryAttempt(engine, root);
        if (attempt == nullptr) {
            attempt = AcquireImmediateEntryAttempt(engine, root);
            const auto* resource = ResolvePlainInitialForwardedResource(engine, row, true);
            if (attempt != nullptr && resource != nullptr && resource->HasFeatureArrays() && resource->queueNaturalEnd &&
                !resource->queueSignalOnlyNoOverlap && resource->QueuePayload().queueCurrentScheduleLeafCount == 1 &&
                harken::IsBoundKnownCompletionPredicate(resource->QueuePayload().queueCurrentCompletion)) {
                attempt->initialService = row.identity;
                attempt->initialInvocationGeneration = row.invocationGeneration;
                attempt->initialEntryFrame = row.queueInitialCohortEntryFrame;
                attempt->originalLaneDemand.events = 1;
                attempt->originalLaneDemand.buckets = 1;
            }
        }
        const bool ordinarySelection = attempt != nullptr && engine.HasPendingOrdinarySelection(*attempt);
        std::size_t queueMemberCount = 0;
        std::size_t queueProgramCount = 0;
        std::size_t queueEventCount = 0;
        std::size_t queueLeafCount = 0;
        std::size_t queueGroupCount = 0;
        std::size_t queueHolderCount = 0;
        const bool hasQueueTimingBank = attempt != nullptr &&
            (attempt->QueueCoordinators().initialQueueCoordinator.Valid() ||
             attempt->queueContinuationCount != 0 ||
             findOccupiedService(root,
                 [&](const auto& holder) {
                     return holder.queueTimingPending &&
                         holder.PendingImmediateCohortRoot() == root;
                 }) != nullptr);
        bool queueManifestReady = attempt != nullptr &&
            (!hasQueueTimingBank ||
             CollectInitialQueueTimingMembers(
                 engine, *attempt, startFrame, &queueMemberCount,
                 &queueProgramCount, &queueEventCount, &queueLeafCount,
                 &queueGroupCount, &queueHolderCount));
        harken::DecisionCommittedSnapshot initialCoordinator{};
        const bool independentCoordinator = attempt != nullptr &&
            attempt->producerSlot == UINT32_MAX && attempt->QueueCoordinators().initialQueueCoordinator.Valid();
        if (independentCoordinator && !engine.decisions.CaptureCommitted(
                attempt->QueueCoordinators().initialQueueCoordinator, &initialCoordinator)) continue;
        if (independentCoordinator) {
            harken::ArmGroupSnapshot arms{};
            auto& groups = engine.initialQueueLaneGroupsScratch;
            const auto count = engine.timelinePool.CaptureImmediateLaneCohortGroups(
                attempt->root, groups.data(), groups.size());
            std::size_t primaryMatches = 0;
            for (std::size_t index = 0; index < std::min<std::size_t>(count, groups.size()); ++index)
                primaryMatches += groups[index].identity == attempt->QueueCoordinators().initialQueuePrimaryGroup;
            if (initialCoordinator.continuationGeneration != attempt->generation ||
                initialCoordinator.ticket.sequence != row.ticket ||
                initialCoordinator.world != row.Invocation().worldGeneration ||
                initialCoordinator.transport != engine.timelinePool.Epoch() ||
                initialCoordinator.pages.slot != attempt->QueueCoordinators().initialQueuePrimaryGroup.committedRow ||
                initialCoordinator.pages.generation != attempt->QueueCoordinators().initialQueuePrimaryGroup.rowClaimGeneration ||
                initialCoordinator.armGroup.slot != attempt->QueueCoordinators().initialQueueCoordinatorArmGroup.slot ||
                initialCoordinator.armGroup.generation != attempt->QueueCoordinators().initialQueueCoordinatorArmGroup.generation ||
                !engine.armGroups.Capture(attempt->QueueCoordinators().initialQueueCoordinatorArmGroup, &arms) ||
                arms.parent.slot != attempt->QueueCoordinators().initialQueueCoordinator.slot ||
                arms.parent.generation != attempt->QueueCoordinators().initialQueueCoordinator.generation ||
                count > groups.size() || primaryMatches != 1) continue;
        }
        const bool rootCurrentOnly = independentCoordinator && initialCoordinator.participantCount == 0;
        if (rootCurrentOnly) {
            harken::ArmGroupSnapshot arms{};
            harken::ScheduleImmediateLaneGroupDescriptor group{};
            harken::CompletionMutationBinding mutation{}, expectedMutation{};
            const auto count = engine.timelinePool.CaptureImmediateLaneCohortGroups(
                attempt->root, &group, 1);
            queueManifestReady = queueManifestReady && attempt->root == root &&
                attempt->initialService == row.identity &&
                attempt->initialInvocationGeneration == row.invocationGeneration &&
                initialCoordinator.world == row.Invocation().worldGeneration &&
                initialCoordinator.transport == engine.timelinePool.Epoch() &&
                initialCoordinator.continuationGeneration == attempt->generation &&
                initialCoordinator.sliceCount == 1 && initialCoordinator.consumedSlices == 0 &&
                initialCoordinator.pages.slot == attempt->QueueCoordinators().initialQueuePrimaryGroup.committedRow &&
                initialCoordinator.pages.generation == attempt->QueueCoordinators().initialQueuePrimaryGroup.rowClaimGeneration &&
                initialCoordinator.armGroup.slot == attempt->QueueCoordinators().initialQueueCoordinatorArmGroup.slot &&
                initialCoordinator.armGroup.generation == attempt->QueueCoordinators().initialQueueCoordinatorArmGroup.generation &&
                engine.armGroups.Capture(attempt->QueueCoordinators().initialQueueCoordinatorArmGroup, &arms) &&
                arms.parent.slot == attempt->QueueCoordinators().initialQueueCoordinator.slot &&
                arms.parent.generation == attempt->QueueCoordinators().initialQueueCoordinator.generation &&
                arms.memberCount == 0 && count == 1 &&
                group.identity == attempt->QueueCoordinators().initialQueuePrimaryGroup &&
                !attempt->QueueCoordinators().queueContinuationCoordinator.Valid() &&
                attempt->queueContinuationCount == 0 && attempt->queueFutureCount == 0 &&
                ValidateInitialRootQueueCurrent(engine, row) &&
                row.schedule.transactionId == row.ticket && row.schedule.events != nullptr &&
                row.schedule.eventCount == 1 && row.schedule.events[0].logicCommitSequence == row.ticket &&
                CaptureInitialRootQueueCurrentMutation(engine, row, &expectedMutation) &&
                engine.ledger.CaptureCompletionMutationForRender(row.renderHandle, &mutation) &&
                harken::SameCompletionMutationBinding(mutation, expectedMutation);
            if (!queueManifestReady) continue;
        }
        if (queueManifestReady && hasQueueTimingBank) {
            std::size_t expectedTimingMembers = 0;
            std::size_t expectedFutureHolders = 0;
            for (harken::Engine::PlayableCohortCursor occupiedCursor{};
                 const auto* occupiedService = engine.NextOccupiedPlayableCohortService(root, &occupiedCursor);) {
                const auto& holder = *occupiedService;
                if (!holder.queueTimingPending ||
                    holder.PendingImmediateCohortRoot() != root) continue;
                ++expectedTimingMembers;
                expectedFutureHolders +=
                    !IsInitialQueueTimingOnlyCurrent(holder);
                std::size_t matches = 0;
                for (std::size_t candidate = 0;
                     candidate < queueMemberCount; ++candidate)
                    matches += engine.initialQueueTimingMembersScratch[
                        candidate].service == holder.identity;
                if (matches != 1) queueManifestReady = false;
            }
            queueManifestReady = queueManifestReady &&
                queueMemberCount == expectedTimingMembers &&
                queueHolderCount == expectedFutureHolders;
            if (queueManifestReady && attempt->QueueCoordinators().initialQueueCoordinator.Valid() &&
                attempt->producerSlot == UINT32_MAX) {
                auto& captured = engine.initialQueueLaneGroupsScratch;
                const auto capturedCount =
                    engine.timelinePool.CaptureImmediateLaneCohortGroups(
                        root, captured.data(), captured.size());
                queueManifestReady =
                    capturedCount == queueGroupCount + 1u +
                        static_cast<std::size_t>(
                            attempt->QueueCoordinators().queueContinuationCoordinator.Valid()) &&
                    capturedCount <= captured.size() &&
                    attempt->QueueCoordinators().initialQueuePrimaryGroup.Exact();
                std::size_t primaryMatches = 0;
                for (std::size_t index = 0;
                     queueManifestReady && index < capturedCount; ++index)
                    primaryMatches += captured[index].identity ==
                        attempt->QueueCoordinators().initialQueuePrimaryGroup;
                queueManifestReady = queueManifestReady &&
                    primaryMatches == 1;
                if (attempt->QueueCoordinators().queueContinuationCoordinator.Valid()) {
                    std::size_t continuationMatches = 0;
                    for (std::size_t index = 0;
                         queueManifestReady && index < capturedCount; ++index)
                        continuationMatches += captured[index].identity ==
                            attempt->QueueCoordinators().queueContinuationPrimaryGroup;
                    queueManifestReady = queueManifestReady &&
                        continuationMatches == 1;
                }
                for (std::size_t groupIndex = 0;
                     queueManifestReady && groupIndex < queueGroupCount;
                     ++groupIndex) {
                    const auto& expected =
                        engine.initialQueueTimingGroupsScratch[groupIndex];
                    std::size_t matches = 0;
                    for (std::size_t index = 0; index < capturedCount;
                         ++index) {
                        const auto& identity = captured[index].identity;
                        matches += identity.decision.slot ==
                                expected.decision.slot &&
                            identity.decision.generation ==
                                expected.decision.generation &&
                            identity.sliceIndex == expected.sliceIndex;
                    }
                    queueManifestReady = matches == 1;
                }
            }
        }
        if (attempt != nullptr && attempt->producerSlot != UINT32_MAX) {
            const harken::EngineFrontierAttemptToken token{
                attempt->producerSlot, attempt->producerGeneration};
            auto* producer = FindFrontierAttempt(engine, token);
            const bool validProducer = producer != nullptr &&
                (attempt->privateVcProducerCount == 0 ||
                    MatchesPrivateImmediateVcProducerChain(engine, *attempt, true)) &&
                producer->storage.phase ==
                    harken::EngineFrontierAttemptPhase::PrivateCommitted &&
                producer->row == &row && producer->variableControlCommitted &&
                attempt->lane.Valid();
            bool registeredSourceWaiting = false;
            const auto traceRegistered = [&](std::uint32_t stage) {
                if (validProducer && attempt->privateVcProducerCount != 0 && engine.privateInitialVcLaneTransferHookForTest != nullptr)
                    engine.privateInitialVcLaneTransferHookForTest(engine, *producer, stage,
                        engine.privateInitialVcLaneTransferContextForTest);
            };
            traceRegistered(90);
            bool prepared = validProducer && queueManifestReady &&
                (attempt->privateVcProducerCount != 0
                    ? FileRegisteredPrivateVcRoot(engine, *attempt, startFrame, &startFrame, &registeredSourceWaiting)
                    : FilePendingVariableControlLane(engine, row, *producer, *attempt, startFrame,
                        &startFrame, queueMemberCount, queueProgramCount, queueEventCount, queueGroupCount,
                        &registeredSourceWaiting));
            traceRegistered(prepared ? 91u : registeredSourceWaiting ? 92u : 93u);
            if (!prepared && registeredSourceWaiting) continue;
            if (prepared && validProducer && (row.identity.slot < engine.acceptedPendingVariableGroups.size()) &&
                engine.acceptedPendingVariableGroups[row.identity.slot].leafRetirement !=
                    harken::Engine::OriginalPendingVariableGroupHolder::LeafRetirement::None &&
                engine.acceptedPendingVariableGroups[row.identity.slot].leafRetirement !=
                    harken::Engine::OriginalPendingVariableGroupHolder::LeafRetirement::Failed)
                continue;
            if (prepared && startFrame != provisionalQueueAnchor &&
                hasQueueTimingBank)
                prepared = CollectInitialQueueTimingMembers(
                    engine, *attempt, startFrame, &queueMemberCount,
                    &queueProgramCount, &queueEventCount, &queueLeafCount,
                    &queueGroupCount, &queueHolderCount);
            const bool filed = prepared &&
                BindPendingVariableControlLane(engine, row, *producer,
                    *attempt, startFrame, queueMemberCount,
                    queueProgramCount, queueGroupCount);
            traceRegistered(filed ? 94u : 95u);
            if (!filed) {
                attempt->producerAbortPending = true;
                attempt->producerFailureCapacity = !prepared;
                (void)ServiceAbortingVariableControlProducer(
                    engine, *attempt, engine.mixer.BlocksRendered());
            }
            continue;
        }
        harken::ReserveRefusal refusal = harken::ReserveRefusal::None;
        filingFailed = filingFailed || !queueManifestReady;
        for (harken::Engine::PlayableCohortCursor occupiedCursor{};
             auto* occupiedService = engine.NextOccupiedPlayableCohortService(root, &occupiedCursor);) {
            auto& member = *occupiedService;
            if (filingFailed) break;
            if (member.phase != harken::EnginePlayableStartPhase::PendingImmediateEntry ||
                member.PendingImmediateCohortRoot() != root) continue;
            if (member.ticket != row.ticket) { filingFailed = true; break; }
            for (std::uint32_t leaf = 0; leaf < leafCount(member); ++leaf) {
                const auto* program = leafProgram(member, leaf);
                if (program == nullptr || program->events == nullptr || program->eventCount != 1 ||
                    program->events[0].frameOffsetFromEntry < 0 ||
                    eventCount >= engine.pendingImmediateLaneEventsScratch.size()) {
                    filingFailed = true;
                    break;
                }
                const auto& source = program->events[0];
                auto& laneEvent = engine.pendingImmediateLaneEventsScratch[eventCount++];
                laneEvent = {};
                laneEvent.timeDomain = member.pendingImmediateTimeDomain;
                if (laneEvent.timeDomain == harken::ImmediateLaneTimeDomain::FixedAbsoluteFrame) {
                    std::uint64_t base = 0;
                    if (!ResolvePendingImmediateLeafFrame(member, *program, startFrame,
                            &base, &laneEvent.fixedFrame)) { filingFailed = true; break; }
                } else laneEvent.relativeFrame = static_cast<std::uint64_t>(source.frameOffsetFromEntry);
                auto& event = laneEvent.event;
                event.logicCommitSequence = member.ticket;
                event.executionOrdinal = source.executionOrdinal;
                event.eventIndex = source.eventIndex;
                event.transactionOrdinal = source.transactionOrdinal;
                event.subeventPhase = source.subeventPhase;
                event.payload = source.payload;
                event.authoredFadeOutCandidate = source.authoredFadeOutCandidate;
                event.armToken = source.armToken;
                event.frontier = source.frontier;
                event.transactionId = member.ticket;
                event.program = program->runtimeProgram;
                event.ownerInstanceHandle = program->ownerInstance;
                event.ownerInstanceScheduleEpoch = program->ownerInstanceScheduleEpoch;
                event.frozenTxnValid = true;
            }
            if (filingFailed) break;
        }
        const auto ownerIdentity = [&](const harken::EnginePlayableServiceRow& service) {
            const auto view = engine.playableInstances.Classify(service.ownerInstance);
            const auto parent = engine.playableInstances.Classify(view.parent);
            const auto invocation = engine.playableInstances.Classify(row.rootInstance);
            return harken::FrontierOwnerIdentity{
                service.ownerInstance, service.ownerEpoch,
                view.parent, view.parent == 0 ? 0 : parent.scheduleEpoch,
                row.rootInstance, invocation.scheduleEpoch,
                service.identity.slot, service.identity.generation};
        };
        const auto groupIdentity = [&](harken::DecisionToken decision,
                                       std::uint16_t slice) {
            harken::ScheduleGroupSliceIdentity result{};
            std::size_t matches = 0;
            for (std::size_t index = 0;
                 index < queueGroupCount + 1u +
                     static_cast<std::size_t>(attempt->QueueCoordinators().queueContinuationCoordinator.Valid());
                 ++index) {
                const auto& candidate = engine.initialQueueLaneGroupsScratch[index].identity;
                if (candidate.decision.slot == decision.slot &&
                    candidate.decision.generation == decision.generation &&
                    candidate.sliceIndex == slice) {
                    result = candidate;
                    ++matches;
                }
            }
            return matches == 1u ? result : harken::ScheduleGroupSliceIdentity{};
        };

        struct OriginalDelayedCurrent {
            harken::EnginePlayableServiceRow* holder = nullptr;
            std::uint32_t leaf = UINT32_MAX;
            std::uint64_t physicalGeneration = 0;
        };
        const auto sameArm = [](harken::TimelineArmToken a, harken::TimelineArmToken b) {
            return a.slot == b.slot && a.generation == b.generation &&
                a.renderSlot == b.renderSlot && a.renderGeneration == b.renderGeneration;
        };
        const auto originalDelayedCurrent = [&](const harken::ImmediateLaneEvent& lane) {
            OriginalDelayedCurrent result{};
            std::uint32_t matches = 0;
            for (harken::Engine::PlayableCohortCursor occupiedCursor{};
                 auto* occupiedService = engine.NextOccupiedPlayableCohortService(root, &occupiedCursor);) {
                auto& holder = *occupiedService;
                if (holder.phase != harken::EnginePlayableStartPhase::PendingImmediateEntry ||
                    holder.PendingImmediateCohortRoot() != root || !holder.HasFeatureArrays() ||
                    holder.QueuePayload().queueInitialCurrentDelayedCount == 0u) continue;
                const auto bases = StorageBasesForRow(engine, holder);
                if (holder.QueuePayload().queueInitialCurrentMemberLeafCount != leafCount(holder) ||
                    bases.member + holder.QueuePayload().queueInitialCurrentMemberLeafCount >
                        engine.PlayableMemberCount()) continue;
                for (std::uint32_t leaf = 0;
                     leaf < holder.QueuePayload().queueInitialCurrentMemberLeafCount; ++leaf) {
                    const auto ordinal = holder.QueuePayload().queueInitialCurrentMemberIndices[leaf];
                    if (ordinal == UINT16_MAX || ordinal >= holder.QueuePayload().queueInitialCurrentDelayedCount)
                        continue;
                    const auto* program = leafProgram(holder, leaf);
                    if (program == nullptr || program->events == nullptr || program->eventCount != 1u ||
                        !sameArm(program->events[0].armToken, lane.event.armToken) ||
                        !sameArm(holder.QueuePayload().queueInitialCurrentDelayedArms[ordinal], lane.event.armToken) ||
                        program->runtimeProgram.program != lane.event.program.program ||
                        program->runtimeProgram.programGeneration != lane.event.program.programGeneration ||
                        program->ownerInstance != lane.event.ownerInstanceHandle ||
                        program->ownerInstanceScheduleEpoch != lane.event.ownerInstanceScheduleEpoch ||
                        program->events[0].eventIndex != lane.event.eventIndex) continue;
                    const auto& physical = engine.ReadPlayableMember(bases.member + leaf).completion;
                    if (physical.leafInstance == 0 || physical.leafEpoch == 0) continue;
                    result = {&holder, leaf, physical.leafInstance};
                    ++matches;
                }
            }
            return matches == 1u ? result : OriginalDelayedCurrent{};
        };
        const std::uint32_t originalCurrentEventCount = eventCount;
        std::uint32_t initialEntryStarts = eventCount;
        for (std::uint32_t index = 0; !filingFailed && index < originalCurrentEventCount; ++index) {
            auto& lane = engine.pendingImmediateLaneEventsScratch[index];
            const auto issued = originalDelayedCurrent(lane);
            if (issued.holder == nullptr) continue;
            if (rootCurrentOnly || lane.timeDomain != harken::ImmediateLaneTimeDomain::RelativeToAnchor ||
                lane.relativeFrame == 0u ||
                lane.event.program.program == nullptr || lane.event.program.program->payloads == nullptr ||
                lane.event.payload >= lane.event.program.program->payloadCount) {
                filingFailed = true;
                break;
            }
            const auto& payload = lane.event.program.program->payloads[lane.event.payload];
            if (payload.kind != harken::TimelineEventKind::Start ||
                payload.reserved != harken::kTimelineEventTransientStartArm || initialEntryStarts == 0u) {
                filingFailed = true;
                break;
            }
            lane.futureGroupedStart = true;
            lane.armProgramGeneration = issued.physicalGeneration;
            --initialEntryStarts;
        }

        if (!filingFailed && attempt != nullptr &&
            attempt->QueueCoordinators().initialQueueCoordinator.Valid()) {
            auto& descriptor = attempt->PreparedQueueCoordinators().initialQueueDescriptor;
            const auto* control = engine.decisions.PrepareFrontierControlProgram(
                attempt->QueueCoordinators().initialQueueCoordinator, attempt->generation);
            if (control == nullptr ||
                eventCount >= engine.pendingImmediateLaneEventsScratch.size() ||
                queueHolderCount > UINT32_MAX) {
                filingFailed = true;
            } else {
                descriptor = {};
                descriptor.initialMediaWaitAllowed = attempt->initialMediaWaitAllowed;
                descriptor.entry = {attempt->QueueCoordinators().initialQueueCoordinator,
                    attempt->generation, ownerIdentity(row)};
                descriptor.primary = attempt->QueueCoordinators().initialQueuePrimaryGroup;
                descriptor.worldGeneration = row.Invocation().worldGeneration;
                descriptor.worldSemanticFingerprint =
                    row.root.expectedProgramSemanticFingerprint;
                descriptor.programGeneration = control->generation;
                descriptor.expectedMemberCount =
                    static_cast<std::uint32_t>(queueHolderCount);
                descriptor.expectedEntryEventCount = rootCurrentOnly ? 1u : initialEntryStarts + 1u;
                descriptor.order = {startFrame, row.ticket,
                    row.Invocation().actionExecutionOrdinal, 0, 0, 10, 1};
                if (!descriptor.Valid()) {  filingFailed = true; }
                std::uint32_t entryOrdinal = 0u;
                for (std::uint32_t index = 0;
                     !filingFailed && !rootCurrentOnly && index < originalCurrentEventCount; ++index) {
                    auto& lane = engine.pendingImmediateLaneEventsScratch[index];
                    if (lane.futureGroupedStart) {
                        const auto issued = originalDelayedCurrent(lane);
                        if (issued.holder == nullptr || lane.armProgramGeneration != issued.physicalGeneration) {
                            filingFailed = true;
                            break;
                        }
                        const auto identity = groupIdentity(issued.holder->initialQueueEntryDecision, 0u);
                        if (!identity.Exact()) { filingFailed = true; break; }
                        lane.event.frontier.kind = harken::FrontierOperationKind::Dependent;
                        lane.event.frontier.entry = descriptor.entry;
                        lane.event.frontier.owner = ownerIdentity(*issued.holder);
                        lane.event.frontier.group = identity;
                        lane.event.frontier.transport = engine.timelinePool.Epoch();
                        lane.event.frontier.world = descriptor.worldGeneration;
                        lane.event.frontier.operationEventCount = 1u;
                        lane.event.frontier.entryEventOrdinal = 0u;
                    } else {
                        lane.event.frontier.kind = harken::FrontierOperationKind::Entry;
                        lane.event.frontier.entry = descriptor.entry;
                        lane.event.frontier.owner = descriptor.entry.owner;
                        lane.event.frontier.group = descriptor.primary;
                        lane.event.frontier.transport = engine.timelinePool.Epoch();
                        lane.event.frontier.world = descriptor.worldGeneration;
                        lane.event.frontier.operationEventCount = descriptor.expectedEntryEventCount;
                        lane.event.frontier.entryEventOrdinal = entryOrdinal++;
                    }
                }
                if (!rootCurrentOnly && entryOrdinal != initialEntryStarts) filingFailed = true;
                if (!filingFailed) {
                    auto& lane =
                        engine.pendingImmediateLaneEventsScratch[eventCount];
                    lane = {};
                    auto& event = lane.event;
                    event.logicCommitSequence = row.ticket;
                    event.executionOrdinal =
                        row.Invocation().actionExecutionOrdinal;
                    event.eventIndex = 0;
                    event.transactionOrdinal = 0;
                    event.subeventPhase = 10;
                    event.rowSequence = 1;
                    event.frontier.kind =
                        harken::FrontierOperationKind::Entry;
                    event.frontier.entry = descriptor.entry;
                    event.frontier.owner = descriptor.entry.owner;
                    event.frontier.group = descriptor.primary;
                    event.frontier.transport =
                        engine.timelinePool.Epoch();
                    event.frontier.world = descriptor.worldGeneration;
                    event.frontier.operationEventCount =
                        descriptor.expectedEntryEventCount;
                    event.frontier.entryEventOrdinal = rootCurrentOnly ? 0u : initialEntryStarts;
                    event.transactionId = row.ticket;
                    event.program = {control->generation, control};
                    event.ownerInstanceHandle = row.ownerInstance;
                    event.ownerInstanceScheduleEpoch = row.ownerEpoch;
                    event.frozenTxnValid = true;
                    ++eventCount;
                }
            }
        }
        if (!filingFailed && attempt != nullptr &&
            attempt->QueueCoordinators().queueContinuationCoordinator.Valid()) {
            auto* holder = serviceByToken(attempt->queueContinuationService);
            if (holder != nullptr && holder->PendingImmediateCohortRoot() != root)
                holder = nullptr;
            const auto timing = std::find_if(
                engine.initialQueueTimingMembersScratch.begin(),
                engine.initialQueueTimingMembersScratch.begin() +
                    queueMemberCount, [&](const auto& candidate) {
                    return candidate.service ==
                        attempt->queueContinuationService;
                });
            auto& descriptor = attempt->PreparedQueueCoordinators().queueContinuationDescriptor;
            const auto* control = engine.decisions.PrepareFrontierControlProgram(
                attempt->QueueCoordinators().queueContinuationCoordinator,
                attempt->generation);
            if (holder == nullptr ||
                timing == engine.initialQueueTimingMembersScratch.begin() +
                    queueMemberCount || !holder->queueFirstContinuationLane ||
                control == nullptr ||
                eventCount >= engine.pendingImmediateLaneEventsScratch.size() ||
                timing->newGroupFrames[1] < startFrame) {
                filingFailed = true;
            } else {
                descriptor = {};
                descriptor.entry = {
                    attempt->QueueCoordinators().queueContinuationCoordinator,
                    attempt->generation, ownerIdentity(*holder)};
                descriptor.primary = attempt->QueueCoordinators().queueContinuationPrimaryGroup;
                descriptor.worldGeneration =
                    holder->Invocation().worldGeneration;
                descriptor.worldSemanticFingerprint =
                    holder->root.expectedProgramSemanticFingerprint;
                descriptor.programGeneration = control->generation;
                descriptor.expectedMemberCount = 1;
                std::uint32_t transitionEvents = 0;
                if (engine.InitialQueueFilingFuture(*holder).queueTransition.Valid()) {
                    for (std::size_t eventIndex = 0; eventIndex < queueEventCount; ++eventIndex)
                        transitionEvents += engine.initialQueueTimingEventsScratch[eventIndex].holder == holder->identity &&
                            engine.initialQueueTimingEventsScratch[eventIndex].newExecuteFrame == timing->newGroupFrames[1];
                }
                descriptor.expectedEntryEventCount = 1u + transitionEvents;
                descriptor.order = {timing->newGroupFrames[1], row.ticket,
                    row.Invocation().actionExecutionOrdinal, 0, 0, 10,
                    static_cast<std::uint32_t>(eventCount + 1u)};
                if (!descriptor.Valid()) filingFailed = true;
                if (!filingFailed) {
                    auto& lane =
                        engine.pendingImmediateLaneEventsScratch[eventCount];
                    lane = {};
                    lane.relativeFrame =
                        timing->newGroupFrames[1] - startFrame;
                    auto& event = lane.event;
                    event.logicCommitSequence = row.ticket;
                    event.executionOrdinal =
                        row.Invocation().actionExecutionOrdinal;
                    event.subeventPhase = 10;
                    event.rowSequence = eventCount + 1u;
                    event.frontier.kind =
                        harken::FrontierOperationKind::Entry;
                    event.frontier.entry = descriptor.entry;
                    event.frontier.owner = descriptor.entry.owner;
                    event.frontier.group = descriptor.primary;
                    event.frontier.transport = engine.timelinePool.Epoch();
                    event.frontier.world = descriptor.worldGeneration;
                    event.frontier.operationEventCount = descriptor.expectedEntryEventCount;
                    event.frontier.entryEventOrdinal = 0;
                    event.transactionId = row.ticket;
                    event.program = {control->generation, control};
                    event.ownerInstanceHandle = holder->ownerInstance;
                    event.ownerInstanceScheduleEpoch = holder->ownerEpoch;
                    event.frozenTxnValid = true;
                    ++eventCount;
                }
            }
        }
        if (attempt == nullptr || eventCount == 0 ||
            queueEventCount >
                engine.pendingImmediateLaneEventsScratch.size() - eventCount)
            filingFailed = true;
        if (!filingFailed && attempt->QueueCoordinators().initialQueueCoordinator.Valid()) {
            for (std::size_t index = 0;
                 !filingFailed && index < queueGroupCount + 1u +
                    static_cast<std::size_t>(
                        attempt->QueueCoordinators().queueContinuationCoordinator.Valid());
                 ++index) {
                const auto identity = engine.
                    initialQueueLaneGroupsScratch[index].identity;
                std::uint64_t relative = 0;
                if (identity == attempt->QueueCoordinators().queueContinuationPrimaryGroup) {
                    const auto timing = std::find_if(
                        engine.initialQueueTimingMembersScratch.begin(),
                        engine.initialQueueTimingMembersScratch.begin() +
                            queueMemberCount,
                        [&](const auto& candidate) {
                            return candidate.service ==
                                attempt->queueContinuationService;
                        });
                    if (timing ==
                            engine.initialQueueTimingMembersScratch.begin() +
                                queueMemberCount ||
                        timing->newGroupFrames[1] < startFrame) {
                        filingFailed = true;
                        break;
                    }
                    relative = timing->newGroupFrames[1] - startFrame;
                } else if (!(identity == attempt->QueueCoordinators().initialQueuePrimaryGroup)) {
                    bool matched = false;
                    for (std::size_t group = 0;
                         group < queueGroupCount; ++group) {
                        const auto& expected = engine.
                            initialQueueTimingGroupsScratch[group];
                        if (expected.decision.slot !=
                                identity.decision.slot ||
                            expected.decision.generation !=
                                identity.decision.generation ||
                            expected.sliceIndex != identity.sliceIndex ||
                            expected.executeFrame < startFrame)
                            continue;
                        relative = expected.executeFrame - startFrame;
                        matched = true;
                        break;
                    }
                    if (!matched) {  filingFailed = true; break; }
                }
                filingFailed = !(engine.OriginalQueueOwnsUnpublishedGroup(*attempt, identity) ||
                    engine.timelinePool.BindImmediateLaneGroupOwner(
                        identity, engine.immediateActionLane, root,
                        attempt->lane.slot, attempt->lane.generation)) ||
                    !engine.immediateActionLane.DeclareGroup(
                        attempt->lane, {identity, relative});
            }
            for (std::uint32_t index = 0;
                 !filingFailed && index < originalCurrentEventCount; ++index) {
                const auto& lane = engine.pendingImmediateLaneEventsScratch[index];
                if (!lane.futureGroupedStart) continue;
                const auto issued = originalDelayedCurrent(lane);
                if (issued.holder == nullptr || lane.event.program.program == nullptr ||
                    lane.event.program.program->payloads == nullptr ||
                    lane.event.payload >= lane.event.program.program->payloadCount) {
                    filingFailed = true;
                    break;
                }
                const auto& payload = lane.event.program.program->payloads[lane.event.payload];
                harken::ImmediateLaneMemberManifest member{};
                member.group = lane.event.frontier.group;
                member.arm = lane.event.armToken;
                member.kind = harken::ImmediateLaneMemberKind::SingleEvent;
                member.future = true;
                member.relativeFrame = lane.relativeFrame;
                member.timeDomain = lane.timeDomain;
                member.fixedFrame = lane.fixedFrame;
                member.programGeneration = lane.event.program.programGeneration;
                member.target = payload.target;
                member.ownerInstance = lane.event.ownerInstanceHandle;
                member.ownerEpoch = lane.event.ownerInstanceScheduleEpoch;
                if (!engine.immediateActionLane.DeclareMember(attempt->lane, member))
                    filingFailed = true;
            }
            for (std::size_t index = 0;
                 !filingFailed && index < queueEventCount; ++index) {
                const auto& staged = engine.initialQueueTimingEventsScratch[index];
                const auto& program = engine.initialQueueTimingProgramsScratch[
                    staged.programIndex];
                auto* holder = serviceByToken(staged.holder);
                if (holder != nullptr &&
                    (!holder->queueTimingPending || holder->PendingImmediateCohortRoot() != root))
                    holder = nullptr;
                if (holder == nullptr ||
                    staged.frozen == nullptr ||
                    staged.payload == nullptr || program.frozen == nullptr ||
                    staged.newExecuteFrame < startFrame) {
                    filingFailed = true;
                    break;
                }
                std::size_t matchingGroup = queueGroupCount;
                std::uint64_t latestFrame = 0;
                for (std::size_t group = 0; group < queueGroupCount; ++group) {
                    const auto& candidate = engine.
                        initialQueueTimingGroupsScratch[group];
                    const auto expectedDecision =
                        holder->queueFirstContinuationLane
                            ? engine.InitialQueueFilingFuture(*holder).queueDecision
                            : holder->initialQueueEntryDecision;
                    if (candidate.decision.slot !=
                            expectedDecision.slot ||
                        candidate.decision.generation !=
                            expectedDecision.generation ||
                        candidate.executeFrame > staged.newExecuteFrame)
                        continue;
                    for (std::uint16_t arm = 0;
                         arm < candidate.memberCount; ++arm) {
                        const auto member = candidate.members[arm];
                        if (member.slot == staged.frozen->armToken.slot &&
                            member.generation ==
                                staged.frozen->armToken.generation &&
                            (matchingGroup == queueGroupCount ||
                             candidate.executeFrame >= latestFrame)) {
                            matchingGroup = group;
                            latestFrame = candidate.executeFrame;
                        }
                    }
                }
                if (matchingGroup == queueGroupCount) {
                    filingFailed = true;
                    break;
                }
                const auto& group = engine.initialQueueTimingGroupsScratch[
                    matchingGroup];
                const auto identity = groupIdentity(
                    group.decision, group.sliceIndex);
                if (!identity.Exact()) {
                    filingFailed = true;
                    break;
                }
                const bool futureStart =
                    staged.payload->kind == harken::TimelineEventKind::Start &&
                    (staged.newExecuteFrame > group.executeFrame ||
                     group.executeFrame > startFrame);
                if (futureStart &&
                    !(holder->queueFirstContinuationLane && engine.InitialQueueFilingFuture(*holder).queueTransition.Valid())) {
                    auto* bank = engine.InitialQueueFilingFuture(*holder).queueSuccessorProgramBank;
                    harken::TimelineEventPayload* ownedPayload = nullptr;
                    if (bank != nullptr && bank->occupied && !bank->published) {
                        for (std::uint32_t payload = 0;
                             payload < bank->eventCount; ++payload)
                            if (&bank->payloads[payload] == staged.payload)
                                ownedPayload = &bank->payloads[payload];
                    }
                    if (ownedPayload == nullptr ||
                        (ownedPayload->reserved != 0 &&
                         ownedPayload->reserved !=
                             harken::kTimelineEventTransientStartArm)) {
                        filingFailed = true;
                        break;
                    }
                    ownedPayload->reserved =
                        harken::kTimelineEventTransientStartArm;
                }
                auto& lane = engine.pendingImmediateLaneEventsScratch[
                    eventCount];
                lane = {};
                lane.relativeFrame = staged.relativeFrame;
                lane.futureGroupedStart = futureStart;
                auto& event = lane.event;
                event.logicCommitSequence = row.ticket;
                event.executionOrdinal = staged.frozen->executionOrdinal;
                event.eventIndex = staged.frozen->eventIndex;
                event.transactionOrdinal =
                    staged.frozen->transactionOrdinal;
                event.subeventPhase = staged.frozen->subeventPhase;
                event.rowSequence = eventCount + 1u;
                event.payload = staged.frozen->payload;
                event.authoredFadeOutCandidate =
                    staged.frozen->authoredFadeOutCandidate;
                event.armToken = staged.frozen->armToken;
                const bool conditionalTransition = holder->queueFirstContinuationLane && engine.InitialQueueFilingFuture(*holder).queueTransition.Valid();
                event.frontier.kind = futureStart || conditionalTransition
                    ? harken::FrontierOperationKind::Dependent
                    : harken::FrontierOperationKind::Entry;
                event.frontier.entry =
                    holder->queueFirstContinuationLane
                        ? attempt->QueueCoordinators().queueContinuationDescriptor.entry
                        : attempt->QueueCoordinators().initialQueueDescriptor.entry;
                event.frontier.owner = ownerIdentity(*holder);
                event.frontier.group = identity;
                event.frontier.transport = engine.timelinePool.Epoch();
                event.frontier.world =
                    holder->queueFirstContinuationLane
                        ? attempt->QueueCoordinators().queueContinuationDescriptor.worldGeneration
                        : attempt->QueueCoordinators().initialQueueDescriptor.worldGeneration;
                const bool naturalTarget = conditionalTransition && holder->QueuePayload().queueUnplacedGroupCount == 3u &&
                    group.sliceIndex == 1u;
                std::uint32_t targetEvents = 0;
                if (naturalTarget)
                    for (std::size_t targetIndex = 0; targetIndex < queueEventCount; ++targetIndex)
                        targetEvents += engine.initialQueueTimingEventsScratch[targetIndex].holder == holder->identity &&
                            engine.initialQueueTimingEventsScratch[targetIndex].newExecuteFrame == group.executeFrame;
                event.frontier.operationEventCount = conditionalTransition
                    ? naturalTarget ? targetEvents
                                    : attempt->QueueCoordinators().queueContinuationDescriptor.expectedEntryEventCount
                    : 1u;
                std::uint32_t transitionOrdinal = naturalTarget ? 0u : 1u;
                if (conditionalTransition)
                    for (std::size_t prior = 0; prior < index; ++prior)
                        transitionOrdinal += engine.initialQueueTimingEventsScratch[prior].holder == holder->identity &&
                            engine.initialQueueTimingEventsScratch[prior].newExecuteFrame == staged.newExecuteFrame;
                event.frontier.entryEventOrdinal = conditionalTransition ? transitionOrdinal : eventCount;
                event.transactionId = program.frozen->transactionId;
                event.program = program.frozen->runtimeProgram;
                event.ownerInstanceHandle = program.frozen->ownerInstance;
                event.ownerInstanceScheduleEpoch =
                    program.frozen->ownerInstanceScheduleEpoch;
                event.frozenTxnValid = true;
                if (futureStart) {
                    harken::ImmediateLaneMemberManifest member{};
                    member.group = identity;
                    member.arm = event.armToken;
                    if (conditionalTransition) {
                        if ((program.frozen->eventCount != 1u && program.frozen->eventCount != 2u) ||
                            (program.frozen->eventCount == 2u &&
                             (index + 1u >= queueEventCount ||
                              engine.initialQueueTimingEventsScratch[index + 1u].programIndex != staged.programIndex ||
                              engine.initialQueueTimingEventsScratch[index + 1u].payload == nullptr ||
                              engine.initialQueueTimingEventsScratch[index + 1u].payload->kind != harken::TimelineEventKind::Envelope ||
                              engine.initialQueueTimingEventsScratch[index + 1u].newExecuteFrame != staged.newExecuteFrame))) {
                            filingFailed = true;
                            break;
                        }
                        member.kind = harken::ImmediateLaneMemberKind::CurrentEventSpan;
                        member.eventSpanCount = static_cast<std::uint16_t>(program.frozen->eventCount);
                    }
                    member.future = !conditionalTransition;
                    member.relativeFrame = staged.relativeFrame;
                    member.programGeneration =
                        event.program.programGeneration;
                    member.target = staged.payload->target;
                    member.ownerInstance = event.ownerInstanceHandle;
                    member.ownerEpoch =
                        event.ownerInstanceScheduleEpoch;
                    if (!engine.immediateActionLane.DeclareMember(
                            attempt->lane, member)) {  filingFailed = true; }
                }
                ++eventCount;
            }
        }
        if (!filingFailed && attempt->QueueCoordinators().queueContinuationCoordinator.Valid()) {
            const auto& continuationOwner = attempt->QueueCoordinators().queueContinuationDescriptor.entry.owner;
            auto* holder = engine.ResolvePlayableService(attempt->queueContinuationService,
                continuationOwner.child, continuationOwner.childEpoch);
            if (holder != nullptr && holder->HasFeatureArrays() && holder->queueFirstContinuationLane &&
                holder->QueuePayload().queueUnplacedGroupCount == 3u) {
                harken::ScheduleGroupSliceIdentity sourceGroup{}, targetGroup{};
                for (std::size_t index = 0; index < queueGroupCount + 2u; ++index) {
                    const auto identity = engine.initialQueueLaneGroupsScratch[index].identity;
                    if (identity.decision.slot != engine.InitialQueueFilingFuture(*holder).queueDecision.slot ||
                        identity.decision.generation != engine.InitialQueueFilingFuture(*holder).queueDecision.generation) continue;
                    if (identity.sliceIndex == 0u) sourceGroup = identity;
                    else if (identity.sliceIndex == 1u) targetGroup = identity;
                }
                const harken::EngineInitialQueueTimingEvent* sourceEvent = nullptr;
                for (std::size_t index = 0; index < queueEventCount; ++index) {
                    const auto& staged = engine.initialQueueTimingEventsScratch[index];
                    if (staged.holder != holder->identity || staged.frozen == nullptr || staged.payload == nullptr ||
                        staged.payload->kind != harken::TimelineEventKind::Envelope ||
                        staged.frozen->armToken.slot != engine.InitialQueueFilingFuture(*holder).queueTransitionGroupArms[0].slot ||
                        staged.frozen->armToken.generation != engine.InitialQueueFilingFuture(*holder).queueTransitionGroupArms[0].generation) continue;
                    if (sourceEvent != nullptr) { filingFailed = true; break; }
                    sourceEvent = &staged;
                }
                const auto declare = [&](harken::ImmediateLaneMemberKind kind,
                    harken::ScheduleGroupSliceIdentity group, harken::ScheduleGroupSliceIdentity related,
                    const harken::EngineInitialQueueTimingEvent& staged, std::uint16_t span) {
                    const auto& program = engine.initialQueueTimingProgramsScratch[staged.programIndex];
                    harken::ImmediateLaneMemberManifest member{};
                    member.kind = kind;
                    member.group = group;
                    member.relatedGroup = related;
                    member.arm = staged.frozen->armToken;
                    member.eventSpanCount = span;
                    member.relativeFrame = staged.relativeFrame;
                    member.programGeneration = program.frozen->runtimeProgram.programGeneration;
                    member.target = staged.payload->target;
                    member.ownerInstance = program.frozen->ownerInstance;
                    member.ownerEpoch = program.frozen->ownerInstanceScheduleEpoch;
                    return engine.immediateActionLane.DeclareMember(attempt->lane, member);
                };
                if (!sourceGroup.Exact() || !targetGroup.Exact() || sourceEvent == nullptr ||
                    !declare(harken::ImmediateLaneMemberKind::CurrentEventSpan, sourceGroup, {}, *sourceEvent, 1u) ||
                    !declare(harken::ImmediateLaneMemberKind::HistoricalSourceCompletion, targetGroup, sourceGroup, *sourceEvent, 1u))
                    filingFailed = true;
                for (std::size_t index = 0; !filingFailed && index < queueEventCount; ++index) {
                    const auto& staged = engine.initialQueueTimingEventsScratch[index];
                    if (staged.holder != holder->identity || staged.payload == nullptr ||
                        staged.payload->kind != harken::TimelineEventKind::Start) continue;
                    if (!declare(harken::ImmediateLaneMemberKind::FrozenFutureTarget, sourceGroup, targetGroup, staged,
                            static_cast<std::uint16_t>(engine.initialQueueTimingProgramsScratch[staged.programIndex].frozen->eventCount)))
                        filingFailed = true;
                }
            }
        }
        if (!filingFailed && !attempt->lane.Valid()) {
            filingFailed = !engine.ReserveOriginalImmediateEntryLane(*attempt, eventCount);
        }
        if (!filingFailed &&
            engine.forceImmediateLaneFutureEventFaultForTest != 0) {
            std::uint32_t futureIndex = eventCount;
            for (std::uint32_t index = 0; index < eventCount; ++index)
                if (engine.pendingImmediateLaneEventsScratch[index].
                        futureGroupedStart) {
                    futureIndex = index;
                    break;
                }
            if (futureIndex != eventCount) {
                const auto fault =
                    engine.forceImmediateLaneFutureEventFaultForTest;
                engine.forceImmediateLaneFutureEventFaultForTest = 0;
                if (fault == 1u) {
                    for (std::uint32_t index = futureIndex;
                         index + 1u < eventCount; ++index)
                        engine.pendingImmediateLaneEventsScratch[index] =
                            engine.pendingImmediateLaneEventsScratch[index + 1u];
                    --eventCount;
                } else if (fault == 2u) {
                    if (eventCount ==
                        engine.pendingImmediateLaneEventsScratch.size())
                        filingFailed = true;
                    else
                        engine.pendingImmediateLaneEventsScratch[eventCount++] =
                            engine.pendingImmediateLaneEventsScratch[futureIndex];
                } else if (fault == 3u) {
                    auto& generation = engine.pendingImmediateLaneEventsScratch[
                        futureIndex].event.program.programGeneration;
                    generation = generation == UINT64_MAX ? generation - 1u
                                                           : generation + 1u;
                } else filingFailed = true;
            }
        }
        harken::PrivateImmediateLanePlacementProof originalC0Placement;
        const bool originalC0Requested = attempt != nullptr &&
            engine.OriginalInitialC0FactoryRequested(*attempt);
        const bool originalQueueClockRequested = attempt != nullptr &&
            engine.HasOriginalQueueClockPlacement(*attempt);
        if (!filingFailed) {
            filingFailed = !engine.immediateActionLane.Prepare(attempt->lane,
                engine.pendingImmediateLaneEventsScratch.data(), eventCount) ||
                !engine.immediateActionLane.TryPlace(attempt->lane, startFrame,
                    std::max(1u, engine.config.publishLeadQuanta), &startFrame, &originalC0Placement);
        }
        if (ordinarySelection) {
            VnRuntimeFaultCategory selectionFailure = VN_RUNTIME_FAULT_INTERNAL_STATE;
            const auto selected = filingFailed ? harken::Engine::PendingOrdinarySelectionResult::Waiting
                : engine.ServicePendingOrdinarySelections(*attempt, startFrame, &selectionFailure);
            if (selected != harken::Engine::PendingOrdinarySelectionResult::Ready) {
                originalC0Placement.Release();
                if (!engine.immediateActionLane.Cancel(attempt->lane) ||
                    !engine.RetireOriginalImmediateEntryLane(*attempt, engine.mixer.BlocksRendered())) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    continue;
                }
                attempt->lane = {};
                if (selected == harken::Engine::PendingOrdinarySelectionResult::Refused ||
                    (selected != harken::Engine::PendingOrdinarySelectionResult::Rejected &&
                     !engine.ReserveOriginalImmediateEntryLane(*attempt, attempt->originalLaneDemand)))
                    engine.RequireRecreation(selectionFailure);
                continue;
            }
        }
        std::optional<PendingSelectionCensusPublication> selectionPublication;
        if (ordinarySelection) selectionPublication.emplace(engine, *attempt);
        if (!filingFailed && ordinarySelection && !selectionPublication->Prepare()) filingFailed = true;
        if (filingFailed && !fixedDeadlineExpired && !invalidTiming)
            refusal = harken::ReserveRefusal::PoolFull;
        // Capacity placement can move the relative anchor. Check every real due
        // and duration again before the first binding or program/onset mutation.
        if (!filingFailed && fixedSoundCohort)
            filingFailed = !validateCohortTiming(startFrame);
        if (!filingFailed &&
            !engine.immediateActionLane.CapturePrivatePlacedLastQuantum(
                attempt->lane, &lastQuantum))
            filingFailed = true;
        bool originalCurrentBound = false;
        const auto bindOriginalCurrentStarts = [&]() {
            if (originalCurrentBound) return !filingFailed;
            originalCurrentBound = true;
            for (harken::Engine::PlayableCohortCursor occupiedCursor{};
                 auto* occupiedService = engine.NextOccupiedPlayableCohortService(root, &occupiedCursor);) {
                auto& member = *occupiedService;
                if (filingFailed) break;
                if (member.phase != harken::EnginePlayableStartPhase::PendingImmediateEntry ||
                    member.PendingImmediateCohortRoot() != root) continue;
                const auto bases = StorageBasesForRow(engine, member);
                for (std::uint32_t leaf = 0; leaf < leafCount(member); ++leaf) {
                    auto* program = leafProgram(member, leaf);
                    if (program == nullptr || program->events == nullptr ||
                        program->eventCount != 1) {
                        filingFailed = true;
                        break;
                    }
                    std::uint64_t memberBase = 0, actual = 0;
                    if (!ResolvePendingImmediateLeafFrame(member, *program, startFrame,
                            &memberBase, &actual)) { filingFailed = true; break; }
                    if (!engine.timelineArms.BindPendingImmediateStart(
                            program->armToken, actual, actual, preparedSound != nullptr)) {
                        filingFailed = true;
                        break;
                    }
                    harken::EngineTimelineVoiceInstallIdentity installation{};
                    const auto render = static_cast<std::uint64_t>(program->armToken.renderSlot) |
                        (static_cast<std::uint64_t>(program->armToken.renderGeneration) << 32);
                    if (!engine.CaptureTimelineVoiceInstallIdentity(render, &installation) ||
                        installation.startArm.slot != program->armToken.slot ||
                        installation.startArm.generation != program->armToken.generation) {
                        filingFailed = true;
                        break;
                    }
                    engine.timelineVoiceInstallIdentities[program->armToken.renderSlot].onsetFrame = actual;
                    const bool initialDelayed = member.HasFeatureArrays() &&
                        member.QueuePayload().queueInitialCurrentDelayedCount != 0u &&
                        leaf < member.QueuePayload().queueInitialCurrentMemberLeafCount &&
                        member.QueuePayload().queueInitialCurrentMemberIndices[leaf] != UINT16_MAX;
                    if (attempt->QueueCoordinators().initialQueueCoordinator.Valid() && !rootCurrentOnly &&
                        !initialDelayed) {
                        harken::SchedulePageGroupView primary{};
                        const auto arm = program->armToken;
                        if (arm.slot >= engine.initialFrontierArmPins.size() ||
                            !engine.timelinePool.ResolveScheduleGroupSliceProducer(
                                attempt->QueueCoordinators().initialQueuePrimaryGroup, &primary) ||
                            primary.frontier == nullptr || primary.lease == nullptr) {
                            filingFailed = true;
                            break;
                        }
                        auto& owned = engine.initialFrontierArmPins[arm.slot];
                        if (owned.pin.Valid() ||
                            !engine.timelineArms.PinFrontierReader(arm, &owned.pin) ||
                            !engine.timelineArms.BindFrontierAdmission(
                                arm, *primary.frontier, *primary.lease)) {
                            filingFailed = true;
                            break;
                        }
                        owned.arm = arm;
                        owned.entry = attempt->QueueCoordinators().initialQueueDescriptor.entry;
                    }
                    program->entryAnchorFrame = memberBase;
                    if (rootCurrentOnly) {
                        auto& frozen = member.QueuePayload().queueCurrentProgramBank->schedules[0];
                        frozen.entryAnchorFrame = startFrame;
                        frozen.occurrence = program->occurrence;
                        frozen.immediateEntry = program->immediateEntry;
                    }
                    if (member.scheduleLeafCount > 1u ||
                        (member.HasFeatureArrays() && member.QueuePayload().queueCurrentCompositeOwner.Valid())) {
                        engine.MutablePlayableMember(bases.member + leaf).startFrame =
                            actual;
                    } else if (member.HasFeatureArrays()) {
                        if (auto* current = engine.FindQueueProgramMember(member.QueuePayload().queueCurrentProgramBank,
                                member.QueuePayload().queueCurrentPrograms.first + leaf)) {
                            current->startFrame = actual;
                        }
                    }
                }
                if (filingFailed) break;
                member.startFrame = member.pendingImmediateTimeDomain ==
                    harken::ImmediateLaneTimeDomain::FixedAbsoluteFrame
                        ? member.pendingImmediateFixedEntryFrame : startFrame;
                member.schedule.entryAnchorFrame = member.startFrame;
            }
            return !filingFailed;
        };
        if (!filingFailed && attempt->QueueCoordinators().initialQueueCoordinator.Valid()) {
            if (startFrame != provisionalQueueAnchor)
                filingFailed = !CollectInitialQueueTimingMembers(
                    engine, *attempt, startFrame, &queueMemberCount,
                    &queueProgramCount, &queueEventCount, &queueLeafCount,
                    &queueGroupCount, &queueHolderCount);
            for (std::size_t index = 0;
                 !filingFailed && index < queueMemberCount; ++index) {
                const auto& timing = engine.initialQueueTimingMembersScratch[index];
                auto* holder = serviceByToken(timing.service);
                if (holder == nullptr || !holder->queueTimingPending ||
                    holder->PendingImmediateCohortRoot() != root) {
                    filingFailed = true;
                    break;
                }
                auto& conditional = engine.
                    initialQueueConditionalTimingProofsScratch[index];
                auto& current = engine.
                    initialQueueCurrentCompositeProofsScratch[index];
                auto& successor = engine.
                    initialQueueSuccessorCompositeProofsScratch[index];
                conditional = {};
                current = {};
                successor = {};
                auto& transition = engine.initialQueueTransitionTimingProofsScratch[index];
                transition = {};
                if (timing.privateTimingTransition.Valid() &&
                    (engine.InitialQueueFilingFuture(*holder).queueTransition.slot != timing.privateTimingTransition.slot ||
                     engine.InitialQueueFilingFuture(*holder).queueTransition.generation != timing.privateTimingTransition.generation ||
                     holder->QueuePayload().initialQueueEntryAttemptGeneration != attempt->generation ||
                     !engine.transitionInstances.ProvePrivateTimingBeforePublication(
                         timing.privateTimingTransition, engine.immediateActionLane,
                         attempt->lane, root, timing.oldTransitionAudibleFrame,
                         timing.oldTransitionLockBlock, timing.newTransitionAudibleFrame,
                         timing.newTransitionLockBlock, &transition)))
                    filingFailed = true;
                if (!filingFailed && timing.conditional.Valid()) {
                    const auto* original = engine.OriginalQueueInitialFilingFor(*holder);
                    const bool proved = original != nullptr
                        ? engine.queueInstances.ProveRetainedOriginalConditionalTimingBeforePublication(
                            original->baseline, engine.originalQueueLifetimeHolders[timing.queue.slot],
                            timing.queue, timing.conditional, timing.decision, timing.currentOccurrence,
                            timing.conditionalLogicalStartFrame, timing.conditionalLogicalCompletionFrame, &conditional)
                        : engine.queueInstances.ProvePrivateConditionalTimingBeforePublication(
                            timing.queue, timing.conditional, timing.decision, timing.currentOccurrence,
                            timing.conditionalLogicalStartFrame, timing.conditionalLogicalCompletionFrame, &conditional);
                    if (!proved) filingFailed = true;
                }
                if (!filingFailed && timing.currentLeafCount != 0 &&
                    !engine.compositeCompletionOwners.
                        ProvePrivateUniformReanchorBeforePublication(
                            holder->QueuePayload().queueCurrentCompositeOwner,
                            timing.oldEntryFrame, timing.newEntryFrame,
                            engine.timelineOccurrences, &current))
                    filingFailed = true;
                if (!filingFailed && timing.successorLeafCount != 0 &&
                    !engine.compositeCompletionOwners.
                        ProvePrivateUniformReanchorBeforePublication(
                            engine.InitialQueueFilingFuture(*holder).queueSuccessorCompositeOwner,
                            timing.oldEntryFrame, timing.newEntryFrame,
                            engine.timelineOccurrences, &successor))
                    filingFailed = true;
            }
            if (!filingFailed)
                filingFailed = !StageInitialQueueSuccessorStartMirrors(
                    engine, row, *attempt, queueProgramCount, false);
            if (!filingFailed) {
                for (std::size_t index = 0; index < queueMemberCount; ++index) {
                    const auto& conditional = engine.
                        initialQueueConditionalTimingProofsScratch[index];
                    const auto& current = engine.
                        initialQueueCurrentCompositeProofsScratch[index];
                    const auto& successor = engine.
                        initialQueueSuccessorCompositeProofsScratch[index];
                    const auto& transition = engine.initialQueueTransitionTimingProofsScratch[index];
                    if (transition.Valid())
                        engine.transitionInstances.ApplyPrivateTimingBeforePublication(transition);
                    if (conditional.Valid())
                        engine.queueInstances.
                            ApplyPrivateConditionalTimingBeforePublication(
                                conditional);
                    if (current.Valid())
                        engine.compositeCompletionOwners.
                            ApplyPrivateReanchorBeforePublication(current);
                    if (successor.Valid())
                        engine.compositeCompletionOwners.
                            ApplyPrivateReanchorBeforePublication(successor);
                }
            }
            for (std::size_t index = 0; index < queueMemberCount; ++index)
                engine.initialQueueTransitionTimingProofsScratch[index].Release();
            if (!filingFailed)
                filingFailed = !engine.timelinePool.
                    RebaseImmediateLaneGroups(root, startFrame);
            if (!filingFailed &&
                attempt->QueueCoordinators().initialQueueCoordinator.Valid()) {
                auto& descriptor = attempt->PreparedQueueCoordinators().initialQueueDescriptor;
                descriptor.order.executeFrame = startFrame;
                filingFailed = !engine.decisions.PrepareFrontierActivation(
                    attempt->QueueCoordinators().initialQueueCoordinator, descriptor,
                    engine.timelinePool);
                harken::FrontierGroupBinding coordinator{};
                coordinator.role = harken::FrontierGroupRole::Coordinator;
                coordinator.entry = descriptor.entry;
                coordinator.primary = descriptor.primary;
                coordinator.operation.kind =
                    harken::FrontierOperationKind::Entry;
                coordinator.operation.owner = descriptor.entry.owner;
                coordinator.operation.order = descriptor.order;
                coordinator.operation.group = descriptor.primary;
                coordinator.operation.transport =
                    engine.timelinePool.Epoch();
                coordinator.operation.world = descriptor.worldGeneration;
                if (!filingFailed)
                    filingFailed = !engine.timelinePool.
                        BindScheduleGroupFrontier(
                            descriptor.primary, coordinator);
                if (!filingFailed &&
                    attempt->QueueCoordinators().queueContinuationCoordinator.Valid()) {
                    auto& next = attempt->QueueCoordinators().queueContinuationDescriptor;
                    auto* holder = serviceByToken(attempt->queueContinuationService);
                    harken::ScheduleGroupSliceIdentity prerequisiteMember{};
                    std::size_t prerequisiteCount = 0;
                    if (holder != nullptr && holder->queueFirstContinuationLane &&
                        holder->PendingImmediateCohortRoot() == root) {
                        const auto capturedCount = queueGroupCount + 1u +
                            static_cast<std::size_t>(
                                attempt->QueueCoordinators().queueContinuationCoordinator.Valid());
                        for (std::size_t index = 0;
                             index < capturedCount; ++index) {
                            const auto identity = engine.
                                initialQueueLaneGroupsScratch[index].identity;
                            if (identity.decision.slot !=
                                    holder->initialQueueEntryDecision.slot ||
                                identity.decision.generation !=
                                    holder->initialQueueEntryDecision.generation ||
                                identity.sliceIndex != 0u) continue;
                            prerequisiteMember = identity;
                            ++prerequisiteCount;
                        }
                    }
                    filingFailed = prerequisiteCount != 1u ||
                        !prerequisiteMember.Exact() ||
                        !engine.decisions.PrepareFrontierActivation(
                            attempt->QueueCoordinators().queueContinuationCoordinator, next,
                            engine.timelinePool);
                    harken::FrontierGroupBinding nextCoordinator{};
                    nextCoordinator.role =
                        harken::FrontierGroupRole::Coordinator;
                    nextCoordinator.entry = next.entry;
                    nextCoordinator.prerequisite = descriptor.entry;
                    nextCoordinator.prerequisiteMember = prerequisiteMember;
                    nextCoordinator.primary = next.primary;
                    nextCoordinator.operation.kind =
                        harken::FrontierOperationKind::Entry;
                    nextCoordinator.operation.owner = next.entry.owner;
                    nextCoordinator.operation.order = next.order;
                    nextCoordinator.operation.group = next.primary;
                    nextCoordinator.operation.transport =
                        engine.timelinePool.Epoch();
                    nextCoordinator.operation.world = next.worldGeneration;
                    if (!filingFailed)
                        filingFailed = !engine.timelinePool.
                            BindScheduleGroupFrontier(
                                next.primary, nextCoordinator);
                }
                if (!filingFailed) filingFailed = !bindOriginalCurrentStarts();
                for (std::size_t index = 0;
                     !filingFailed && index < queueGroupCount; ++index) {
                    const auto& staged = engine.
                        initialQueueTimingGroupsScratch[index];
                    auto* holder = findOccupiedService(root,
                        [&](const auto& candidate) {
                            return ((candidate.initialQueueEntryDecision.slot ==
                                        staged.decision.slot &&
                                    candidate.initialQueueEntryDecision.generation ==
                                        staged.decision.generation) ||
                                (candidate.queueFirstContinuationLane &&
                                    engine.InitialQueueFilingFuture(candidate).queueDecision.slot ==
                                        staged.decision.slot &&
                                    engine.InitialQueueFilingFuture(candidate).queueDecision.generation ==
                                        staged.decision.generation)) &&
                                candidate.queueTimingPending &&
                                candidate.PendingImmediateCohortRoot() == root;
                        });
                    if (holder == nullptr) {
                        filingFailed = true;
                        break;
                    }
                    harken::ScheduleGroupSliceIdentity identity{};
                    for (std::size_t candidate = 0;
                         candidate < queueGroupCount + 1u +
                            static_cast<std::size_t>(
                                attempt->QueueCoordinators().queueContinuationCoordinator.Valid());
                         ++candidate) {
                        const auto& group = engine.
                            initialQueueLaneGroupsScratch[candidate].identity;
                        if (group.decision.slot == staged.decision.slot &&
                            group.decision.generation ==
                                staged.decision.generation &&
                            group.sliceIndex == staged.sliceIndex)
                            identity = group;
                    }
                    harken::QueueInstanceSnapshot queue{};
                    if (!identity.Exact() || !holder->queueInstance.Valid() ||
                        !engine.queueInstances.Capture(
                            holder->queueInstance, &queue)) {
                        filingFailed = true;
                        break;
                    }
                    harken::FrontierGroupBinding binding{};
                    const bool conditional = holder->queueFirstContinuationLane &&
                        staged.decision.slot == engine.InitialQueueFilingFuture(*holder).queueDecision.slot &&
                        staged.decision.generation ==
                            engine.InitialQueueFilingFuture(*holder).queueDecision.generation;
                    const auto& memberDescriptor = conditional
                        ? attempt->QueueCoordinators().queueContinuationDescriptor : descriptor;
                    const bool naturalConditional = conditional && holder->QueuePayload().queueUnplacedGroupCount == 3u &&
                        engine.InitialQueueFilingFuture(*holder).queueSourceSchedule.eventCount == 1u && engine.InitialQueueFilingFuture(*holder).queueSourceControlArmCount == 1u && engine.InitialQueueFilingFuture(*holder).queueTransition.Valid();
                    binding.role = naturalConditional && staged.sliceIndex == 1u
                        ? harken::FrontierGroupRole::Future : harken::FrontierGroupRole::EntryMember;
                    binding.entry = memberDescriptor.entry;
                    binding.primary = memberDescriptor.primary;
                    binding.operation.kind =
                        !conditional && staged.executeFrame == startFrame
                        ? harken::FrontierOperationKind::Entry
                        : harken::FrontierOperationKind::Dependent;
                    binding.operation.owner = ownerIdentity(*holder);
                    binding.operation.order = {staged.executeFrame,
                        row.ticket, row.Invocation().actionExecutionOrdinal,
                        static_cast<std::uint32_t>(index + 1u),
                        static_cast<std::uint32_t>(index + 1u),
                        conditional ? 11u : 10u,
                        static_cast<std::uint32_t>(index + 2u)};
                    binding.operation.group = identity;
                    binding.operation.transport =
                        engine.timelinePool.Epoch();
                    binding.operation.world =
                        memberDescriptor.worldGeneration;
                    if (conditional) {
                        binding.queueConditional = {
                            holder->queueInstance.slot,
                            holder->queueInstance.generation,
                            queue.logicMirror.version,
                            engine.InitialQueueFilingFuture(*holder).queueConditional.version,
                            holder->QueuePayload().queueCurrentOccurrence,
                            engine.InitialQueueFilingFuture(*holder).queueSameProgramKey
                                ? holder->QueuePayload().queueCurrentOccurrence
                                : engine.InitialQueueFilingFuture(*holder).queueSuccessorOccurrence};
                        attempt->queueContinuationVersion =
                            engine.InitialQueueFilingFuture(*holder).queueConditional;
                    } else {
                        binding.queueInitial = {holder->queueInstance.slot,
                            holder->queueInstance.generation,
                            queue.logicMirror.version,
                            queue.programSemanticFingerprint};
                    }
                    if (conditional && engine.InitialQueueFilingFuture(*holder).queueTransition.Valid()) {
                        harken::TransitionInstanceSnapshot gate{};
                        if (!engine.transitionInstances.Capture(engine.InitialQueueFilingFuture(*holder).queueTransition, &gate)) {
                            filingFailed = true;
                            break;
                        }
                        binding.transition = {engine.InitialQueueFilingFuture(*holder).queueTransition.slot, engine.InitialQueueFilingFuture(*holder).queueTransition.generation, gate.audibleFrame};
                    }
                    harken::SchedulePageGroupView group{};
                    const bool boundGroup = engine.timelinePool.BindScheduleGroupFrontier(
                        identity, binding);
                    const bool resolvedGroup = boundGroup &&
                        engine.timelinePool.ResolveScheduleGroupSliceProducer(identity, &group) &&
                        group.frontier != nullptr && group.lease != nullptr;
                    const bool boundQueue = resolvedGroup &&
                        (conditional
                            ? engine.BindInitialQueueFilingConditional(*holder, *group.frontier)
                            : engine.queueInstances.BindFrontierInitial(
                                holder->queueInstance, *group.frontier,
                                engine.timelinePool));
                    const bool boundTransition = boundQueue && (!binding.transition.Valid() ||
                        engine.transitionInstances.BindFrontier(engine.InitialQueueFilingFuture(*holder).queueTransition, *group.frontier, engine.timelinePool));
                    const bool boundDecision = boundTransition &&
                        engine.decisions.BindFrontierDecision(
                            staged.decision, *group.frontier, engine.timelinePool);
                    if (!boundDecision) {
                        filingFailed = true;
                        break;
                    }
                    for (std::uint16_t member = 0;
                         !filingFailed && member < group.memberCount;
                         ++member) {
                        harken::TimelineArmObservation observation{};
                        const auto arm = group.members[member];
                        if (naturalConditional &&
                            (staged.sliceIndex == 0u ? member >= group.sourceControlCount : member < group.sourceControlCount))
                            continue;
                        for (std::size_t programIndex = 0;
                             !filingFailed && programIndex < queueProgramCount;
                             ++programIndex) {
                            const auto& stagedProgram = engine.
                                initialQueueTimingProgramsScratch[programIndex];
                            if (stagedProgram.arm.slot != arm.slot ||
                                stagedProgram.arm.generation != arm.generation)
                                continue;
                            filingFailed = !engine.timelineArms.
                                BindPendingImmediateStart(arm,
                                    stagedProgram.newArmStartFrame,
                                    stagedProgram.newArmDeadline);
                        }
                        if (filingFailed) break;
                        const bool observed = engine.timelineArms.Observe(
                                arm, &observation);
                        const bool acknowledged = observed &&
                            observation.state == harken::ArmState::Armed &&
                            observation.armedCompletionSequence != 0 &&
                            engine.armGroups.Acknowledge(
                                conditional ? engine.InitialQueueFilingFuture(*holder).queueArmGroup :
                                    holder->queueFirstContinuationLane
                                        ? holder->QueuePayload().queueInitialLaneArmGroup
                                        : engine.InitialQueueFilingFuture(*holder).queueArmGroup,
                                arm,
                                observation.armedCompletionSequence);
                        const bool pinSlot = arm.slot <
                            engine.initialFrontierArmPins.size();
                        auto* owned = pinSlot
                            ? &engine.initialFrontierArmPins[arm.slot] : nullptr;
                        const bool pinnedArm = acknowledged && owned != nullptr &&
                            !owned->pin.Valid() &&
                            engine.timelineArms.PinFrontierReader(arm, &owned->pin);
                        if (pinnedArm) {
                            owned->arm = arm;
                            owned->entry = memberDescriptor.entry;
                        }
                        const bool boundArm = pinnedArm &&
                            engine.timelineArms.BindFrontierAdmission(
                                arm, *group.frontier, *group.lease);
                        filingFailed = !boundArm;
                    }
                    if (naturalConditional && staged.sliceIndex == 0u) continue;
                    harken::ArmGroupSnapshot snapshot{};
                    const auto memberArmGroup = conditional
                        ? engine.InitialQueueFilingFuture(*holder).queueArmGroup :
                        holder->queueFirstContinuationLane
                            ? holder->QueuePayload().queueInitialLaneArmGroup
                            : engine.InitialQueueFilingFuture(*holder).queueArmGroup;
                    if (!filingFailed &&
                        (!engine.armGroups.Capture(memberArmGroup,
                             &snapshot) ||
                         snapshot.state != harken::ArmGroupState::Ready))
                        filingFailed = true;
                    harken::DecisionParticipantRef participant{};
                    participant.kind =
                        harken::DecisionParticipantKind::QueueInstance;
                    participant.slot = holder->queueInstance.slot;
                    participant.generation =
                        holder->queueInstance.generation;
                    harken::DecisionCommitPayload commit{};
                    commit.participants = &participant;
                    commit.participantCount = 1;
                    commit.pages = {
                        static_cast<std::uint32_t>(identity.committedRow),
                        identity.rowClaimGeneration};
                    commit.armGroup = memberArmGroup;
                    if (!filingFailed)
                        filingFailed = !engine.decisions.Commit(
                            staged.decision, commit);
                    if (!filingFailed && conditional) {
                        engine.InitialQueueFilingFuture(*holder).queueDecisionCommitted = true;
                        engine.ReflectOriginalQueueFiling(*holder);
                    }
                    if (!filingFailed && !conditional &&
                        !holder->frontierLifetimePin.Valid()) {
                        filingFailed = !engine.decisions.AcquireFuturePin(
                            descriptor.entry.coordinator,
                            &holder->frontierLifetimePin);
                        if (!filingFailed)
                            holder->frontierLifetimeEntry =
                                descriptor.entry;
                    }
                }
            }
            if (filingFailed && refusal == harken::ReserveRefusal::None)
                refusal = harken::ReserveRefusal::PoolFull;
        }
        for (std::size_t index = 0;
             !filingFailed && index < queueProgramCount; ++index) {
            const auto& staged = engine.initialQueueTimingProgramsScratch[index];
            if (staged.frozen == nullptr || !staged.arm.Valid()) {
                filingFailed = true;
                break;
            }
            auto* program = const_cast<harken::ProgramView*>(staged.frozen);
            program->entryAnchorFrame = staged.newEntryFrame;
            for (std::uint32_t event = 0;
                 event < staged.eventCount; ++event) {
                const auto& timing = engine.initialQueueTimingEventsScratch[
                    staged.firstEvent + event];
                if (timing.frozen == nullptr || timing.payload == nullptr ||
                    timing.newExecuteFrame < staged.newEntryFrame ||
                    timing.newExecuteFrame - staged.newEntryFrame >
                        static_cast<std::uint64_t>(INT64_MAX)) {
                    filingFailed = true;
                    break;
                }
                auto* frozen = const_cast<harken::EventTemplate*>(
                    timing.frozen);
                frozen->frameOffsetFromEntry =
                    static_cast<std::int64_t>(
                        timing.newExecuteFrame - staged.newEntryFrame);
                auto* payload = const_cast<harken::TimelineEventPayload*>(
                    timing.payload);
                if (payload->kind == harken::TimelineEventKind::Envelope) {
                    payload->envelopeStartFrame =
                        timing.newEnvelopeStartFrame;
                    payload->envelopeEndFrame =
                        timing.newEnvelopeEndFrame;
                } else if (payload->kind ==
                    harken::TimelineEventKind::Stop) {
                    payload->envelopeEndFrame =
                        timing.newEnvelopeEndFrame;
                }
            }
        }
        if (!filingFailed) filingFailed = !bindOriginalCurrentStarts();
        bool successorMirrorsApplied = false;
        bool successorMirrorsExposed = false;
        std::uint32_t armPublishIndexForTest = 0;
        const auto publishOriginalArm = [&](harken::TimelineArmToken token) {
            if (engine.forceImmediateQueueArmPublishFailureAtForTest ==
                    armPublishIndexForTest++) {
                engine.forceImmediateQueueArmPublishFailureAtForTest = UINT32_MAX;
                return false;
            }
            return preparedSound != nullptr || engine.timelineArms.Publish(token);
        };
        if (!filingFailed) {
            ApplyInitialQueueSuccessorStartMirrors(engine, *attempt,
                queueProgramCount, false);
            for (std::size_t index = 0; index < queueMemberCount; ++index) {
                const auto& timing = engine.initialQueueTimingMembersScratch[index];
                auto* holder = serviceByToken(timing.service);
                if (holder != nullptr && holder->PendingImmediateCohortRoot() == root &&
                    timing.successorHasZeroWorkCompletion)
                    engine.InitialQueueFilingFuture(*holder).queueSuccessorZeroWorkCompletionFrame =
                        timing.newSuccessorZeroWorkCompletionFrame;
            }
            successorMirrorsApplied = true;
        }
        if (!filingFailed && attempt->QueueCoordinators().initialQueueCoordinator.Valid() &&
            !engine.immediateActionLane.PinGroups(attempt->lane,
                engine.timelinePool, engine.decisions,
                engine.config.maxScheduleGroupHeadersPerPage)) {
            filingFailed = true;
            privatePinGroupsFailed = true;
        }
        if (!filingFailed && !engine.immediateActionLane.PinArms(attempt->lane,
                engine.timelineArms)) filingFailed = true;
        // PinArms supplies the genuine leaf Arm generation used by private placement validation.
        for (harken::Engine::PlayableCohortCursor occupiedCursor{};
             auto* occupiedService = engine.NextOccupiedPlayableCohortService(root, &occupiedCursor);) {
            auto& member = *occupiedService;
            if (filingFailed) break;
            if (member.phase != harken::EnginePlayableStartPhase::PendingImmediateEntry ||
                member.PendingImmediateCohortRoot() != root) continue;
            for (std::uint32_t leaf = 0; leaf < leafCount(member); ++leaf) {
                const auto* program = leafProgram(member, leaf);
                if (program == nullptr || !FinalizePendingTimelineVariableInitializer(engine,
                        (std::uint64_t{program->armToken.renderGeneration} << 32) | program->armToken.renderSlot,
                        originalC0Placement)) { filingFailed = true; break; }
            }
        }
        if (!filingFailed && originalC0Requested &&
            !engine.BindOriginalInitialC0SourceFromActualPlacement(*attempt, &originalC0Placement))
            filingFailed = true;
        if (!filingFailed && originalQueueClockRequested &&
            !engine.BindOriginalQueueClocksFromActualPlacement(*attempt, &originalC0Placement))
            filingFailed = true;
        // No native private placement/clock gate crosses publication or cleanup.
        originalC0Placement.Release();
        if (!filingFailed) {
            for (std::size_t index = 0;
                 index < queueProgramCount; ++index)
                if (!publishOriginalArm(
                        engine.initialQueueTimingProgramsScratch[index].arm)) {
                    filingFailed = true;
                    break;
                } else successorMirrorsExposed = true;
        }
        if (!filingFailed) {
            for (harken::Engine::PlayableCohortCursor occupiedCursor{};
                 auto* occupiedService = engine.NextOccupiedPlayableCohortService(root, &occupiedCursor);) {
                auto& member = *occupiedService;
                if (member.phase != harken::EnginePlayableStartPhase::PendingImmediateEntry ||
                    member.PendingImmediateCohortRoot() != root) continue;
                for (std::uint32_t leaf = 0; leaf < leafCount(member); ++leaf) {
                    const auto* program = leafProgram(member, leaf);
                    const bool plainTerminal = eventCount == 1 &&
                        attempt->originalLaneDemand.groups == 0 && attempt->originalLaneDemand.members == 0 &&
                        !attempt->QueueCoordinators().initialQueueCoordinator.Valid() && member.HasFeatureArrays() && member.queueNaturalEnd &&
                        !member.queueSignalOnlyNoOverlap && member.QueuePayload().queueCurrentScheduleLeafCount == 1 &&
                        IsInitialQueueTimingOnlyCurrent(member);
                    if (program == nullptr ||
                        (plainTerminal && !member.frontierArmPin.Valid() &&
                         !engine.timelineArms.PinFrontierReader(program->armToken, &member.frontierArmPin)) ||
                        !publishOriginalArm(program->armToken)) {
                        filingFailed = true;
                        break;
                    }
                    successorMirrorsExposed = true;
                }
                if (filingFailed) break;
            }
        }
        if (!filingFailed && (!attempt->gate.Finalize(attempt->generation) ||
                !attempt->gate.Commit(attempt->generation) ||
                (attempt->QueueCoordinators().initialQueueCoordinator.Valid() &&
                 (!engine.timelinePool.PublishImmediateLaneGroups(root) ||
                  !engine.decisions.PublishFrontierActivation(
                      attempt->QueueCoordinators().initialQueueCoordinator)))))
            filingFailed = true;
        if (!filingFailed && attempt->QueueCoordinators().initialQueueCoordinator.Valid() &&
            engine.immediateQueuePostC0PublishHookForTest != nullptr)
            engine.immediateQueuePostC0PublishHookForTest(engine, *attempt,
                engine.immediateQueuePostC0PublishContextForTest);
        if (!filingFailed && attempt->QueueCoordinators().queueContinuationCoordinator.Valid()) {
            if (engine.forceImmediateQueuePostC0PublishFailureForTest == 1u) {
                engine.forceImmediateQueuePostC0PublishFailureForTest = 0;
                filingFailed = true;
            } else if (!engine.decisions.PublishFrontierActivation(
                    attempt->QueueCoordinators().queueContinuationCoordinator))
                filingFailed = true;
        }
        if (!filingFailed) {
            if (engine.forceImmediateQueuePostC0PublishFailureForTest == 2u) {
                engine.forceImmediateQueuePostC0PublishFailureForTest = 0;
                filingFailed = true;
            } else if (!engine.immediateActionLane.Publish(attempt->lane, preparedSound != nullptr))
                filingFailed = true;
        }
        if (!filingFailed && ordinarySelection && !selectionPublication->Apply()) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            filingFailed = true;
        }
        if (!filingFailed && ordinarySelection) PublishMonitorPendingCensusSelections(engine, *attempt);
        if (!filingFailed && !ordinarySelection) {
            for (harken::Engine::PlayableCohortCursor occupiedCursor{};
                 auto* occupiedService = engine.NextOccupiedPlayableCohortService(root, &occupiedCursor);) {
                auto& member = *occupiedService;
                if (member.phase != harken::EnginePlayableStartPhase::PendingImmediateEntry ||
                    !member.pendingImmediateEntry || member.PendingImmediateCohortRoot() != root ||
                    member.ticket != row.ticket || !member.InvocationValid() ||
                    !engine.playablePartitions.Owns(member.partition, member.identity) ||
                    member.variableControlIndependentFrontier) continue;
                const auto cause = MonitorInitialSelectionCause(member, true);
                const auto bases = StorageBasesForRow(engine, member);
                for (std::uint32_t leaf = 0; leaf < leafCount(member); ++leaf) {
                    const auto* program = leafProgram(member, leaf);
                    if (program == nullptr || program->events == nullptr || program->eventCount != 1u)
                        continue;
                    const auto arm = program->events[0].armToken;
                    bool wasCurrent = false;
                    for (std::uint32_t index = 0; index < originalCurrentEventCount; ++index) {
                        const auto& event = engine.pendingImmediateLaneEventsScratch[index].event;
                        if (sameArm(arm, event.armToken) &&
                            program->runtimeProgram.program == event.program.program &&
                            program->runtimeProgram.programGeneration == event.program.programGeneration &&
                            program->ownerInstance == event.ownerInstanceHandle &&
                            program->ownerInstanceScheduleEpoch == event.ownerInstanceScheduleEpoch) {
                            wasCurrent = true;
                            break;
                        }
                    }
                    if (!wasCurrent) continue;
                    if (member.scheduleLeafCount <= 1u &&
                        (!member.HasFeatureArrays() || !member.QueuePayload().queueCurrentCompositeOwner.Valid())) {
                        PublishMonitorSelection(engine, member.monitorSelection, arm, member.renderHandle, cause);
                    } else {
                        const auto slot = bases.member + leaf;
                        if (slot >= engine.PlayableMemberCount()) continue;
                        if (auto* memberRecord = engine.FindPlayableMember(slot))
                            PublishMonitorSelection(engine, memberRecord->monitorSelection,
                                arm, memberRecord->render, cause);
                    }
                }
            }
        }
        if (filingFailed) {
            if (successorMirrorsApplied && !successorMirrorsExposed) {
                ApplyInitialQueueSuccessorStartMirrors(engine, *attempt,
                    queueProgramCount, true);
                for (std::size_t index = 0; index < queueMemberCount; ++index) {
                    const auto& timing = engine.initialQueueTimingMembersScratch[index];
                    auto* holder = serviceByToken(timing.service);
                    if (holder != nullptr && holder->PendingImmediateCohortRoot() == root &&
                        timing.successorHasZeroWorkCompletion)
                        engine.InitialQueueFilingFuture(*holder).queueSuccessorZeroWorkCompletionFrame =
                            timing.oldSuccessorZeroWorkCompletionFrame;
                }
            }
            if (attempt != nullptr &&
                engine.initialQueuePartialPublishAbortHookForTest != nullptr)
                engine.initialQueuePartialPublishAbortHookForTest(engine, *attempt,
                    engine.initialQueuePartialPublishAbortContextForTest);
            if (attempt != nullptr) {
                const auto* activation = rootCurrentOnly
                    ? engine.decisions.ResolveFrontierActivation(attempt->QueueCoordinators().initialQueueCoordinator)
                    : nullptr;
                if (activation != nullptr &&
                    (activation->State() == harken::FrontierReceiptState::Prepared ||
                     activation->State() == harken::FrontierReceiptState::Pending))
                    attempt->queueContinuationFailed = true;
                const auto preparedActivationMatches = [&](harken::DecisionToken token,
                    const harken::FrontierActivationDescriptor& expected) noexcept {
                    auto* actual = engine.decisions.ResolveFrontierActivation(token);
                    if (actual == nullptr || !expected.Valid() ||
                        actual->State() != harken::FrontierReceiptState::Prepared) return false;
                    const auto& descriptor = actual->Descriptor();
                    return descriptor.entry == expected.entry &&
                        descriptor.primary == expected.primary && descriptor.order == expected.order &&
                        descriptor.worldGeneration == expected.worldGeneration &&
                        descriptor.worldSemanticFingerprint == expected.worldSemanticFingerprint &&
                        descriptor.programGeneration == expected.programGeneration &&
                        descriptor.expectedMemberCount == expected.expectedMemberCount &&
                        descriptor.expectedEntryEventCount == expected.expectedEntryEventCount;
                };
                const auto ownPreparedManifest = [&]() noexcept {
                    const auto groupCount = engine.immediateActionLane.PrivatePinGroupCount(attempt->lane);
                    if (groupCount == 0 || groupCount > engine.config.maxScheduleGroupHeadersPerPage)
                        return false;
                    std::uint32_t coordinators = 0;
                    std::uint32_t members = 0;
                    for (std::uint32_t index = 0; index < groupCount; ++index) {
                        harken::ScheduleGroupSliceIdentity identity{};
                        harken::SchedulePageGroupView native{};
                        if (!engine.immediateActionLane.CapturePrivatePinGroup(attempt->lane,index,&identity) ||
                            !engine.timelinePool.PrivateImmediateLaneFrontierRollbackReady(identity) ||
                            !engine.timelinePool.ResolveScheduleGroupSliceProducer(identity,&native) ||
                            native.frontier == nullptr || native.lease == nullptr)
                            return false;
                        const auto* descriptor = native.frontier->entry == attempt->QueueCoordinators().initialQueueDescriptor.entry
                            ? &attempt->QueueCoordinators().initialQueueDescriptor
                            : (attempt->QueueCoordinators().queueContinuationCoordinator.Valid() &&
                                native.frontier->entry == attempt->QueueCoordinators().queueContinuationDescriptor.entry
                                ? &attempt->QueueCoordinators().queueContinuationDescriptor : nullptr);
                        if (descriptor == nullptr ||
                            !InitialQueueNativeManifestOwnerMatches(engine, *attempt, *native.frontier, *descriptor) ||
                            !(native.frontier->primary == descriptor->primary) ||
                            !(native.frontier->operation.group == identity)) return false;
                        if (native.frontier->role == harken::FrontierGroupRole::Coordinator) {
                            if (!(identity == descriptor->primary) || native.memberCount != 0) return false;
                            ++coordinators;
                        } else if (native.frontier->role == harken::FrontierGroupRole::EntryMember) {
                            ++members;
                        } else return false;
                    }
                    return members != 0 && coordinators ==
                        (attempt->QueueCoordinators().queueContinuationCoordinator.Valid() ? 2u : 1u) &&
                        engine.immediateActionLane.PrivateInstalledInitialStartsRollbackShape(
                            attempt->lane,root,engine.timelineArms,engine.timelinePool);
                };
                const bool installedPreparedInitial = attempt->active &&
                    attempt->producerSlot == UINT32_MAX &&
                    attempt->privateVcProducerCount == 0 &&
                    attempt->queueContinuationCount == 0 && attempt->queueFutureCount == 0 &&
                    attempt->QueueCoordinators().initialQueueDescriptor.expectedMemberCount != 0 &&
                    ownPreparedManifest() &&
                    attempt->gate.Observe(attempt->generation) ==
                        harken::ImmediateEntryAttemptState::Preparing &&
                    engine.immediateActionLane.OwnsNeverCommitted(attempt->lane, root) &&
                    preparedActivationMatches(attempt->QueueCoordinators().initialQueueCoordinator,
                        attempt->QueueCoordinators().initialQueueDescriptor) &&
                    (!attempt->QueueCoordinators().queueContinuationCoordinator.Valid() ||
                        preparedActivationMatches(attempt->QueueCoordinators().queueContinuationCoordinator,
                            attempt->QueueCoordinators().queueContinuationDescriptor));
                if ((privatePinGroupsFailed || installedPreparedInitial) &&
                    engine.immediateActionLane.PrivatePinGroupCount(
                        attempt->lane) != 0) {
                    privateInitialCleanupOwned = true;
                    attempt->privateCleanupPhase =
                        harken::InitialQueuePrivateCleanupPhase::Prove;
                    (void)ServicePrivateInitialQueuePinGroupCleanup(
                        engine, *attempt);
                } else {
                    (void)engine.immediateActionLane.Cancel(attempt->lane);
                    if (engine.RetireOriginalImmediateEntryLane(*attempt, engine.mixer.BlocksRendered())) {
                        attempt->lane = {};
                        (void)attempt->gate.Abort(attempt->generation);
                        // Keep cancellation authority until the coordinator and its groups retire.
                    }
                }
                // Keep the cohort owner until its pinned lane groups retire.
            }
            for (harken::Engine::PlayableCohortCursor occupiedCursor{};
                 auto* occupiedService = engine.NextOccupiedPlayableCohortService(root, &occupiedCursor);) {
                auto& member = *occupiedService;
                if (member.PendingImmediateCohortRoot() != root ||
                    (member.phase != harken::EnginePlayableStartPhase::PendingImmediateEntry &&
                     member.phase != harken::EnginePlayableStartPhase::AwaitingArmAck)) continue;
                for (std::uint32_t leaf = 0; leaf < leafCount(member); ++leaf) {
                    const auto* program = leafProgram(member, leaf);
                    if (program != nullptr && !privatePinGroupsFailed &&
                        !privateInitialCleanupOwned)
                        (void)AbortTimelineArm(engine, program->armToken);
                }
                member.pendingImmediateEntry = false;
                member.phase = harken::EnginePlayableStartPhase::Cancelling;
                if ((fixedDeadlineExpired || arithmeticOverflow) && fixedSoundCohort &&
                    member.controlReason == harken::PlayableControlReason::None) {
                    // Every unstarted member lost its original cohort publication right.
                    member.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
                    member.controlReason = harken::PlayableControlReason::Deadline;
                    member.Invocation().actionTerminalResult = VN_BACKPRESSURE;
                    member.Invocation().actionTerminalReason = harken::ActionTerminalReason::Deadline;
                } else if (member.controlReason == harken::PlayableControlReason::None) {
                    member.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
                    member.controlReason = harken::PlayableControlReason::StartRefused;
                }
                if (harken::IsTransientReserveRefusal(refusal) &&
                    member.Invocation().actionTerminalReason == harken::ActionTerminalReason::None) {
                    member.Invocation().actionTerminalResult = VN_BACKPRESSURE;
                    member.Invocation().actionTerminalReason =
                        harken::ActionTerminalReason::Capacity;
                }
            }
        } else {
            attempt->entryQuantum = startFrame / blockFrames;
            attempt->lastQuantum = lastQuantum;
            attempt->entryEventCount = eventCount;
            if (attempt->QueueCoordinators().initialQueueCoordinator.Valid()) {
                row.frontierEntry = attempt->QueueCoordinators().initialQueueDescriptor.entry;
                row.frontierCoordinatorGroup =
                    attempt->QueueCoordinators().initialQueueCoordinatorArmGroup;
            }
            if (rootCurrentOnly) PublishInitialQueuePrograms(row);
            for (std::size_t index = 0; index < queueMemberCount; ++index) {
                const auto& timing =
                    engine.initialQueueTimingMembersScratch[index];
                auto* holder = serviceByToken(timing.service);
                if (holder == nullptr || !holder->queueTimingPending ||
                    holder->PendingImmediateCohortRoot() != root ||
                    engine.InitialQueueFilingFuture(*holder).queueSuccessorProgramBank != timing.successorBank) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    continue;
                }
                holder->startFrame = timing.newEntryFrame;
                holder->queueInitialCohortEntryFrame = startFrame;
                holder->QueuePayload().queueCompletionFrame = timing.newCompletionFrame;
                // The exact retained bank became visible with this native Lane.
                // Retirement must now wait for a later completed callback.
                if (timing.successorBank != nullptr) timing.successorBank->published = true;
                if (holder->hasZeroWorkCompletion)
                    holder->zeroWorkCompletionFrame =
                        timing.newZeroWorkCompletionFrame;
                if (engine.InitialQueueFilingFuture(*holder).queueTransitionEndFrame != 0)
                    engine.InitialQueueFilingFuture(*holder).queueTransitionEndFrame =
                        timing.newTransitionEndFrame;
                for (std::uint32_t group = 0;
                     group < timing.groupCount; ++group)
                    holder->QueuePayload().queueUnplacedGroupFrames[group] =
                        timing.newGroupFrames[group];
                if (timing.currentCompletionBound)
                    holder->QueuePayload().queueCurrentCompletion =
                        timing.currentCompletion;
                if (timing.successorCompletionBound)
                    engine.InitialQueueFilingFuture(*holder).queueSuccessorCompletion =
                        timing.successorCompletion;
                if (holder->QueuePayload().queueUnplacedCredit.Valid() &&
                    engine.timelinePool.CancelUnplacedBatchCredit(
                        &holder->QueuePayload().queueUnplacedCredit)) {
                    holder->QueuePayload().queueUnplacedDemandCredit = {};
                    holder->QueuePayload().queueUnplacedDemand = {};
                    holder->QueuePayload().queueUnplacedGroupCount = 0;
                    holder->QueuePayload().queueUnplacedTransactionCount = 0;
                } else if (holder->QueuePayload().queueUnplacedCredit.Valid()) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                }
            }
            for (harken::Engine::PlayableCohortCursor occupiedCursor{};
                 auto* occupiedService = engine.NextOccupiedPlayableCohortService(root, &occupiedCursor);) {
                auto& member = *occupiedService;
                if (member.phase != harken::EnginePlayableStartPhase::PendingImmediateEntry ||
                    member.PendingImmediateCohortRoot() != root) continue;
                engine.ReflectOriginalQueueFiling(member);
                member.immediateLane = attempt->lane;
                member.queueInitialCohortEntryFrame = startFrame;
                if (preparedSound == nullptr) {
                    member.pendingImmediateEntry = false;
                    member.phase = harken::EnginePlayableStartPhase::Filed;
                    RebasePendingImmediateStopIntents(engine, member);
                }
            }
        }
    }
    if (preparedSound == nullptr) DischargeInitialQueueTimingGates(engine);
}

bool InitialVariableCohortMayPublishPending(harken::Engine& engine,
    const harken::FrontierEntryReceiptRef& entry) noexcept {
    const auto* activation = engine.decisions.ResolveFrontierActivation(entry.coordinator);
    harken::SchedulePageGroupView primary{};
    harken::DecisionCommittedSnapshot coordinator{};
    if (!entry.Valid() || activation == nullptr || activation->State() != harken::FrontierReceiptState::Pending)
        return false;
    const auto& descriptor = activation->Descriptor();
    if (!(descriptor.entry == entry) ||
        (!descriptor.initialVariables.Valid() && !descriptor.initialMediaWaitAllowed) ||
        descriptor.primary.backing != harken::ScheduleGroupBacking::Page ||
        descriptor.primary.transportEpoch != engine.timelinePool.Epoch() ||
        engine.variables.FrontierEntrySourcesStatus(descriptor) == harken::VariableReadCutStatus::Failed ||
        !engine.decisions.CaptureCommitted(entry.coordinator, &coordinator) ||
        coordinator.audioState != harken::AudioGroupState::Pending || coordinator.consumedSlices != 0 ||
        coordinator.world != descriptor.worldGeneration || coordinator.transport != descriptor.primary.transportEpoch ||
        !engine.timelinePool.ResolveScheduleGroupSliceProducer(descriptor.primary, &primary) ||
        primary.frontier == nullptr || primary.frontier->role != harken::FrontierGroupRole::Coordinator ||
        !(primary.frontier->entry == entry) || !(primary.frontier->initialVariables == descriptor.initialVariables) ||
        !(primary.frontier->operation.order == descriptor.order) ||
        primary.memberCount != 0 || primary.sourceControlCount != 0 ||
        primary.lease == nullptr || primary.lease->Capture().state != harken::AudioSliceState::Ready) return false;
    if (auto* signalOwner = ResolveQueueSignalReceiptOwner(engine, entry)) {
        QueueSignalEntryPublication signal{};
        return CaptureQueueSignalEntryPublication(engine, *signalOwner, &signal) && signal.activation == activation;
    }
    const auto participantCount = coordinator.participantCount;
    if (participantCount != descriptor.expectedMemberCount) return false;
    auto& groups = engine.timelineGroupCaptureScratch;
    const auto groupCount = engine.timelinePool.CaptureLiveScheduleGroups(groups.data(), groups.size());
    if (groupCount > groups.size()) return false;
    std::uint32_t memberCount = 0;
    for (std::size_t i = 0; i < groupCount; ++i) {
        const auto& member = groups[i];
        if (member.frontier == nullptr || member.frontier->role != harken::FrontierGroupRole::EntryMember ||
            !(member.frontier->entry == entry)) continue;
        ++memberCount;
        const auto& binding = *member.frontier;
        harken::DecisionCommittedSnapshot decision{};
        if (!binding.Valid() || !binding.variableSide.Valid() || binding.queueInitial.Valid() ||
            binding.queueConditional.Valid() || binding.transition.Valid() ||
            !(binding.primary == descriptor.primary) || !(binding.operation.group == member.identity) ||
            binding.operation.kind != harken::FrontierOperationKind::Entry ||
            binding.operation.order.executeFrame != descriptor.order.executeFrame ||
            binding.operation.world != descriptor.worldGeneration ||
            binding.operation.transport != descriptor.primary.transportEpoch ||
            member.lease != primary.lease ||
            !engine.decisions.CaptureCommitted(member.identity.decision, &decision) ||
            decision.audioState != harken::AudioGroupState::Pending || decision.consumedSlices != 0 ||
            decision.world != descriptor.worldGeneration || decision.transport != descriptor.primary.transportEpoch)
            return false;
    }
    if (memberCount != participantCount) return false;
    for (std::uint32_t p = 0; p < participantCount; ++p) {
        harken::DecisionParticipantRef participant{};
        if (!engine.decisions.CaptureCommittedParticipant(entry.coordinator, p, &participant) ||
            participant.kind != harken::DecisionParticipantKind::Subdecision) return false;
        for (std::uint32_t prior = 0; prior < p; ++prior) {
            harken::DecisionParticipantRef previous{};
            if (!engine.decisions.CaptureCommittedParticipant(entry.coordinator, prior, &previous) ||
                (previous.slot == participant.slot && previous.generation == participant.generation)) return false;
        }
        std::uint32_t matches = 0;
        for (std::size_t i = 0; i < groupCount; ++i) {
            const auto& member = groups[i];
            matches += member.frontier != nullptr &&
                member.frontier->role == harken::FrontierGroupRole::EntryMember &&
                member.frontier->entry == entry && member.identity.decision.slot == participant.slot &&
                member.identity.decision.generation == participant.generation;
        }
        if (matches != 1) return false;
    }
    return true;
}

bool PendingVariableGroupOwnsNestedService(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, const harken::EngineImmediateEntryAttempt& attempt) noexcept {
    const bool registered = attempt.privateVcProducerCount != 0;
    auto token = registered ? attempt.privateVcProducerHead
        : harken::EngineFrontierAttemptToken{attempt.producerSlot, attempt.producerGeneration};
    const auto count = registered ? attempt.privateVcProducerCount : 1u;
    for (std::uint32_t index = 0; index < count; ++index) {
        auto* producer = FindFrontierAttempt(engine, token);
        if (producer == nullptr) return false;
        auto* group = engine.OriginalPendingVariableGroupForProducer(*producer, attempt);
        if (group != nullptr) {
            for (std::uint32_t side = 0; side < group->nestedInitialSideCount; ++side) {
                const auto& original = group->nestedInitialSides[side];
                if (original.service.token == row.identity && original.service.owner == row.ownerInstance &&
                    original.service.epoch == row.ownerEpoch &&
                    original.service.invocationGeneration == row.invocationGeneration &&
                    engine.ResolvePlayableService(original.service) == &row &&
                    &row.Invocation() == &producer->row->Invocation()) return true;
            }
        }
        token = producer->privateInitialVcPageCohort.rootProducerNext;
    }
    return false;
}

int CommitNativeQueueFutureDecision(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::EngineQueueFutureFilingLayout& filing, harken::PreparedGroupToken pages) noexcept {
    if (filing.queueDecisionCommitted) return 1;
    for (std::uint32_t i = 0; i < filing.queueTransitionGroupArmCount; ++i) {
        harken::TimelineArmObservation arm{};
        if (!engine.timelineArms.Observe(filing.queueTransitionGroupArms[i], &arm) ||
            arm.state != harken::ArmState::Armed || arm.armedCompletionSequence == 0) return 0;
        if (!engine.armGroups.Acknowledge(filing.queueArmGroup, filing.queueTransitionGroupArms[i],
            arm.armedCompletionSequence)) return -1;
    }
    for (std::uint32_t i = 0; i < filing.queueTransitionGroupArmCount; ++i)
        if (!engine.timelineArms.Publish(filing.queueTransitionGroupArms[i])) return -1;
    harken::DecisionParticipantRef participant{harken::DecisionParticipantKind::QueueInstance,
        row.queueInstance.slot, row.queueInstance.generation};
    harken::DecisionCommitPayload commit{};
    commit.participants = &participant;
    commit.participantCount = 1;
    commit.pages = pages;
    commit.armGroup = filing.queueArmGroup;
    if (!engine.decisions.Commit(filing.queueDecision, commit)) return -1;
    filing.queueDecisionCommitted = true;
    return 1;
}

} // namespace harken_api
