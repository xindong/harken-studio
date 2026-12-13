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

#include "../action/ActionAdmissionPlan.h"
#include "../action/ActionReservation.h"
#include "ContainerSelection.h"
#include "MusicPlayback.h"
#include "VariableControlInitial.h"
#include "VariableControlPlayback.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackTemplates.h"
#include "../playback/PlaybackTypes.h"

namespace harken_api {

bool ReleaseUnpublishedSourceTerminal(
    harken::Engine& engine, harken::SourceTerminalToken& token) noexcept {
    if (!token.Valid()) return true;
    const auto* source = engine.sourceTerminals.Resolve(token);
    if (source == nullptr || !engine.voices.ReleaseObserved(source->release) ||
        !engine.playableInstances.ReleaseSourceRetirementHold(source->leaf)) return false;
    if (!engine.sourceTerminals.Release(token)) return false;
    token = {};
    return true;
}

bool ValidatePreparedSelectionOwner(void* opaque) noexcept {
    const auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedSelectionOwnerContext*>(opaque);
    return context != nullptr && context->table != nullptr &&
           context->token != nullptr && context->token->Valid();
}

bool CommitPreparedSelectionOwner(void* opaque,
                                  std::uint64_t ticket) noexcept {
    auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedSelectionOwnerContext*>(opaque);
    if (context == nullptr || context->table == nullptr ||
        context->token == nullptr || !context->token->Valid()) {
        return true;
    }
    const bool committed =
        context->table->CommitPreparedPlayTransactional(
            context->token, ticket) == harken::SelectionMemoryStatusV1::Ok;
    context->committed = committed;
    return committed;
}

bool CancelPreparedSelectionOwner(void* opaque) noexcept {
    auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedSelectionOwnerContext*>(opaque);
    if (context == nullptr || context->table == nullptr ||
        context->token == nullptr) {
        return true;
    }
    if (context->committed) {
        const bool rolledBack =
            context->table->RollbackCommittedPlay(context->token) ==
            harken::SelectionMemoryStatusV1::Ok;
        if (rolledBack) context->committed = false;
        return rolledBack;
    }
    if (!context->token->Valid()) {
        return true;
    }
    return context->table->CancelPreparedPlay(context->token) ==
           harken::SelectionMemoryStatusV1::Ok;
}

bool ValidatePreparedOccurrenceOwner(void* opaque) noexcept {
    const auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedOccurrenceOwnerContext*>(opaque);
    return context != nullptr && context->pool != nullptr &&
           context->token != nullptr && context->token->generation != 0 &&
           (context->prepared == nullptr || *context->prepared);
}

bool CommitPreparedOccurrenceOwner(void* opaque,
                                   std::uint64_t) noexcept {
    auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedOccurrenceOwnerContext*>(opaque);
    if (!ValidatePreparedOccurrenceOwner(context)) return false;
    if (!context->pool->CommitPreparedAcquire(*context->token)) return false;
    if (context->prepared != nullptr) *context->prepared = false;
    return true;
}

harken::MonitorContentIdentity MonitorContentFor(
    const harken::PlayableWorldViewV1& view, const harken::PlayableRefV1& content) noexcept {
    return harken::MakeMonitorContentIdentity(view.identity.projectId, view.generation, content);
}

harken::MonitorContentIdentity MonitorContentFor(
    const harken::PackPlaybackView& view, const harken::PlayableRefV1& content) noexcept {
    return harken::MakeMonitorContentIdentity(view.ProjectId(), view.CompositeGeneration(), content);
}

void ObservePreparedContent(harken::Engine& engine,
    harken::PlayableTreeExecutor& tree, harken::PlayableInstanceHandle instance,
    const harken::MonitorContentIdentity& identity) noexcept {
    (void)tree.SetPreparedContentIdentity(engine.playableInstances, instance, identity);
}

void ObservePreparedContent(harken::Engine& engine,
    const harken::PreparedPlayableInstance& instance,
    const harken::MonitorContentIdentity& identity) noexcept {
    (void)engine.playableInstances.SetPreparedContentIdentity(instance, identity);
}

harken::MonitorContentIdentity MonitorVariableControlContentFor(
    const harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    const harken::PlayableRefV1& content) noexcept {
    if (!row.variableControlWorldUsesCurrentAuthority && row.Invocation().packLease.leaseToken != 0) {
        return MonitorContentFor(row.Invocation().packPlaybackView, content);
    }
    return MonitorContentFor(row.variableControlWorldUsesCurrentAuthority
        ? engine.variables.CurrentPlayableWorld() : row.VariableControlWorld(), content);
}

harken::SelectionPathNodeV1 MakeContainerSelectionPathNode(
    VnObjectId containerStableId,
    std::uint32_t childOrdinal) noexcept {
    harken::SelectionPathNodeV1 out{};
    out.kind = harken::PlayableKindV1::Container;
    out.objectId = containerStableId;
    out.childOrdinal = childOrdinal;
    return out;
}

// Resolve one queue frontier through the shared runtime decision surface.
// Entry adapters provide the authored program, seed, and current state; this
// helper owns permutation materialization, reset state, successor resolution,
// and selected-child lookup for every entry path.
bool ResolveSharedQueueFrontier(
    harken::Engine& engine, const harken::ContainerProgramViewV3& program,
    const harken::RandomQueueSeedContext& seed, bool randomQueue,
    harken::EffectiveQueueState* initial,
    harken::EffectiveQueueState* resetInitial,
    harken::EffectiveQueueState* next,
    const harken::ContainerChildProgramViewV2** selected,
    harken::QueueSequenceStepStatus* step, bool initializeSequenceChild) noexcept {
    if (initial == nullptr || resetInitial == nullptr || next == nullptr ||
        selected == nullptr || step == nullptr || program.childCount == 0 ||
        program.childCount > engine.queueSelectionChildScratch.size() ||
        program.childCount > engine.queueRemainingScratch.size() ||
        program.childCount > engine.queuePermutationScratch.size()) {
        return false;
    }
    const auto buildPermutation = [&](harken::EffectiveQueueState& state) {
        return !randomQueue ||
               harken::BuildRandomQueuePermutationV1(
                   program, seed, state,
                   engine.queueSelectionChildScratch.data(),
                   engine.queueRemainingScratch.data(),
                   engine.queuePermutationScratch.data(),
                   static_cast<std::uint32_t>(
                       engine.queuePermutationScratch.size())) ==
                   harken::SelectionStatusV1::Ok;
    };
    std::span<const std::uint32_t> sequenceOrder;
    if (!randomQueue) {
        sequenceOrder = harken::BuildSequenceQueueOrder(program, engine.queuePermutationScratch);
        if (initial->cursor >= sequenceOrder.size() || program.initialSequenceCursor >= sequenceOrder.size())
            return false;
        if (initializeSequenceChild) initial->currentChildOrdinal = sequenceOrder[initial->cursor];
    }
    if (engine.queueInputHookForTest != nullptr)
        engine.queueInputHookForTest(program, seed, *initial, engine.selectionInputContextForTest);
    if (!buildPermutation(*initial)) {
        return false;
    }
    if (initial->cursor >= program.childCount) {
        return false;
    }
    if (randomQueue) {
        if (initial->currentChildOrdinal == 0) {
            initial->currentChildOrdinal =
                engine.queuePermutationScratch[initial->cursor];
        }
        if (engine.queuePermutationScratch[initial->cursor] !=
            initial->currentChildOrdinal) {
            return false;
        }
    } else if (sequenceOrder[initial->cursor] != initial->currentChildOrdinal) {
        return false;
    }

    resetInitial->version = 1;
    resetInitial->cursor = randomQueue ? 0u : program.initialSequenceCursor;
    resetInitial->selectionOrdinal = 1;
    if (!randomQueue) {
        resetInitial->currentChildOrdinal = sequenceOrder[resetInitial->cursor];
    } else {
        if (!buildPermutation(*resetInitial)) {
            return false;
        }
        resetInitial->currentChildOrdinal = engine.queuePermutationScratch[0];
    }

    *selected = FindQueueChild(program, initial->currentChildOrdinal);
    if (*selected == nullptr) {
        return false;
    }
    *step = randomQueue ? ResolveQueueStep(engine, program, seed, *initial, next)
                        : harken::ResolveSequenceQueueStep(program, sequenceOrder, *initial, next);
    if (*step == harken::QueueSequenceStepStatus::Invalid) {
        return false;
    }
    return true;
}

QueueRootPlanStatus ResolveQueueEmitterIdentity(
    harken::ContainerModeV1 mode, harken::MemoryScopeV1 memoryScope,
    bool resumePosition, std::uint64_t emitter,
    QueueEmitterIdentity* out) noexcept {
    if (out == nullptr) {
        return QueueRootPlanStatus::CapabilityUnavailable;
    }
    *out = {};
    if (mode == harken::ContainerModeV1::SequenceQueue &&
        memoryScope == harken::MemoryScopeV1::Global) {
        return QueueRootPlanStatus::Ok;
    }
    if (mode == harken::ContainerModeV1::SequenceQueue &&
        memoryScope == harken::MemoryScopeV1::Emitter && emitter == 0 &&
        !resumePosition) {
        return QueueRootPlanStatus::Ok;
    }
    if ((mode != harken::ContainerModeV1::SequenceQueue &&
         mode != harken::ContainerModeV1::RandomQueue) ||
        memoryScope != harken::MemoryScopeV1::Emitter) {
        return QueueRootPlanStatus::CapabilityUnavailable;
    }
    if (emitter == 0) {
        return QueueRootPlanStatus::EmitterRequired;
    }
    out->slot = static_cast<std::uint32_t>(emitter);
    out->generation = static_cast<std::uint32_t>(emitter >> 32);
    return QueueRootPlanStatus::Ok;
}

bool PrepareSharedQueueFrontierPlan(
    harken::Engine& engine, const harken::ContainerProgramViewV3& program,
    const harken::RandomQueueSeedContext& seed, bool randomQueue,
    const harken::EffectiveQueueState& initial,
    QueueFrontierPlan* out, bool initializeSequenceChild) noexcept {
    if (out == nullptr) return false;
    *out = {};
    out->initial = initial;
    return ResolveSharedQueueFrontier(
        engine, program, seed, randomQueue, &out->initial,
        &out->resetInitial, &out->next, &out->selected, &out->status, initializeSequenceChild);
}

QueueRootPlanStatus ApplyQueueInitializationReset(const QueueRootPlanRequest& request,
    QueueRootPlan* out) noexcept {
    if (FindQueueInitializationReset(request.action, out->checkpointKey, false) != nullptr) {
        if (out->frontier.initial.version == UINT64_MAX) {
            out->failureCategory = VN_RUNTIME_FAULT_GENERATION_EXHAUSTED;
            return QueueRootPlanStatus::RuntimeRecreateRequired;
        }
        out->frontier.next = out->frontier.resetInitial;
        out->frontier.next.version = out->frontier.initial.version + 1u;
        out->frontier.status = harken::QueueSequenceStepStatus::Successor;
    }
    return QueueRootPlanStatus::Ok;
}

QueueRootPlanStatus PrepareSharedQueueRootPlan(
    harken::Engine& engine, const harken::ContainerProgramViewV3& program,
    const QueueRootPlanRequest& request, QueueRootPlan* out) noexcept {
    if (out == nullptr) {
        return QueueRootPlanStatus::CapabilityUnavailable;
    }
    *out = {};
    out->randomQueue =
        program.mode == harken::ContainerModeV1::RandomQueue;
    if ((!out->randomQueue &&
         program.mode != harken::ContainerModeV1::SequenceQueue) ||
        program.childCount == 0 ||
        (program.queueSplice != harken::QueueSpliceV1::Butt &&
         program.queueSplice != harken::QueueSpliceV1::MarkerAligned) ||
        (!out->randomQueue &&
         program.initialSequenceCursor >= program.childCount)) {
        return QueueRootPlanStatus::CapabilityUnavailable;
    }
    QueueEmitterIdentity emitterIdentity{};
    const QueueRootPlanStatus identityStatus = ResolveQueueEmitterIdentity(
        program.mode, program.memoryScope, program.resumePosition != 0,
        request.emitter, &emitterIdentity);
    if (identityStatus != QueueRootPlanStatus::Ok) {
        return identityStatus;
    }

    out->checkpointKey.world = request.worldGeneration;
    out->checkpointKey.containerStableId = program.containerStableId;
    out->checkpointKey.programSemanticFingerprint =
        program.programSemanticFingerprint;
    out->checkpointKey.resetEpoch = engine.transportEpochOwner.Current();
    out->checkpointKey.emitterSlot = emitterIdentity.slot;
    out->checkpointKey.emitterGeneration = emitterIdentity.generation;
    if (out->randomQueue) {
        out->randomSeed.worldSemanticFingerprint =
            request.worldSemanticFingerprint;
        out->randomSeed.rootStableId = request.rootStableId;
        out->randomSeed.callerSeed = request.callerSeed;
        out->randomSeed.acceptedPostOrdinal = request.acceptedPostOrdinal;
        out->randomSeed.emitterSlot = out->checkpointKey.emitterSlot;
        out->randomSeed.emitterGeneration = engine.selectionMemory.SeedEmitterGeneration(
            out->checkpointKey.emitterSlot, out->checkpointKey.emitterGeneration);
        out->randomSeed.resetEpoch = out->checkpointKey.resetEpoch;
    }

    harken::EffectiveQueueState initial{};
    harken::QueueCheckpointImage checkpoint{};
    if (program.resumePosition != 0 && FindQueueInitializationReset(request.action, out->checkpointKey, true) == nullptr) {
        out->checkpointLoaded = engine.queueCheckpoints.Load(
            out->checkpointKey, &checkpoint);
        if (out->checkpointLoaded) {
            if (out->randomQueue) {
                if (!checkpoint.randomSeedValid ||
                    checkpoint.randomSeed.worldSemanticFingerprint !=
                        out->randomSeed.worldSemanticFingerprint ||
                    checkpoint.randomSeed.rootStableId !=
                        out->randomSeed.rootStableId ||
                    checkpoint.randomSeed.emitterSlot !=
                        out->randomSeed.emitterSlot ||
                    checkpoint.randomSeed.emitterGeneration !=
                        out->randomSeed.emitterGeneration ||
                    checkpoint.randomSeed.resetEpoch !=
                        out->randomSeed.resetEpoch) {
                    return QueueRootPlanStatus::RuntimeRecreateRequired;
                }
                out->randomSeed = checkpoint.randomSeed;
            }
            if (!checkpoint.replayCurrent ||
                checkpoint.effective.cursor >= program.childCount) {
                return QueueRootPlanStatus::RuntimeRecreateRequired;
            }
            initial = checkpoint.effective;
        }
    }
    if (!out->checkpointLoaded) {
        initial.version = 1;
        initial.cursor = out->randomQueue
            ? 0u : program.initialSequenceCursor;
        initial.selectionOrdinal = 1;
    }
    if (!PrepareSharedQueueFrontierPlan(
            engine, program, out->randomSeed, out->randomQueue, initial,
            &out->frontier, !out->checkpointLoaded)) {
        if (initial.version == UINT64_MAX || initial.selectionOrdinal == UINT64_MAX)
            out->failureCategory = VN_RUNTIME_FAULT_GENERATION_EXHAUSTED;
        return QueueRootPlanStatus::RuntimeRecreateRequired;
    }
    return ApplyQueueInitializationReset(request, out);
}

bool ResolveSharedContainerChild(
    const harken::PlayableExecutionAuthority& authority,
    const harken::ContainerProgramViewV3& program, std::uint32_t childOrdinal,
    const harken::ContainerChildProgramViewV2** childOut,
    harken::PlayableRefV1* canonicalChild) noexcept {
    if (childOut == nullptr) return false;
    *childOut = FindQueueChild(program, childOrdinal);
    if (*childOut == nullptr) return false;
    const auto resolved = harken::ResolvePlayableExecutionEntry(
        authority, {(*childOut)->playable});
    if (resolved.status != harken::PlayableExecutionResolveStatus::Ok) {
        *childOut = nullptr;
        return false;
    }
    if (canonicalChild != nullptr) *canonicalChild = resolved.root;
    return true;
}

bool CancelPreparedOccurrenceOwner(void* opaque) noexcept {
    auto* context = static_cast<harken::EngineActionPlayScratch::
        PreparedOccurrenceOwnerContext*>(opaque);
    if (context == nullptr || context->pool == nullptr ||
        context->token == nullptr || context->token->generation == 0) {
        return true;
    }
    // A failed voice rollback retains this exact progress record for retry.
    // Keep both owner callbacks until the dependent voice has unbound it.
    if (context->pool->CompletionProgressOf(*context->token) != nullptr) {
        return false;
    }
    if (context->prepared != nullptr && *context->prepared) {
        const bool cancelled =
            context->pool->CancelPreparedAcquire(*context->token);
        if (cancelled) {
            *context->prepared = false;
            *context->token = {};
            if (context->completionOwner != nullptr) {
                *context->completionOwner = {};
            }
            return true;
        }
        // A prepared occurrence with owner/fence state still follows the
        // exact rollback path below after all dependent voices are unbound.
    }
    auto& pool = *context->pool;
    const auto token = *context->token;
    harken::CompletionOwnerRef capturedOwner{};
    if (context->completionOwner != nullptr) {
        if (pool.CaptureCompletionOwner(token, &capturedOwner) &&
            capturedOwner.kind != harken::CompletionOwnerKind::None &&
            !pool.RollbackCompletionOwnerPinExact(token,
                                                   *context->completionOwner)) {
            return false;
        }
    } else if (pool.CaptureCompletionOwner(token, &capturedOwner) &&
               capturedOwner.kind != harken::CompletionOwnerKind::None) {
        if (!pool.RollbackCompletionOwnerPinExact(token, capturedOwner)) {
            return false;
        }
    }
    if (pool.StageOf(token) == harken::OccurrenceStage::Preparing)
        (void)pool.Advance(token, harken::OccurrenceStage::Active);
    if (pool.StageOf(token) == harken::OccurrenceStage::Active)
        (void)pool.Advance(token, harken::OccurrenceStage::LogicalDone);
    if (pool.StageOf(token) == harken::OccurrenceStage::LogicalDone)
        (void)pool.Advance(token, harken::OccurrenceStage::AwaitingEventFence);
    const bool released = pool.ReleaseAfterFence(
        token, context->observedCompletionBlockSequence);
    if (released) {
        *context->token = {};
        if (context->prepared != nullptr) {
            *context->prepared = false;
        }
        if (context->completionOwner != nullptr) {
            *context->completionOwner = {};
        }
    }
    return released;
}

bool ValidatePreparedServiceOwner(harken::Engine* engine,
                                  const harken::EnginePlayableServiceRow* row) noexcept {
    return row == nullptr || (engine != nullptr && row->InvocationValid() &&
        engine->ResolvePlayableService(row->identity, row->ownerInstance, row->ownerEpoch) == row);
}

bool ValidatePreparedServiceCommitRouting(harken::Engine* engine,
                                harken::EnginePlayableServiceRow* row) noexcept {
    if (row == nullptr) return true;
    if (!ValidatePreparedServiceOwner(engine, row)) return false;
    const auto owner = engine->playableInstances.Classify(row->ownerInstance);
    if (!owner.live || owner.scheduleEpoch != row->ownerEpoch) return false;
    if (row->variableControlInstance.Valid() || row->queueMode) {
        harken::ContainerPlaybackRow container{};
        if (owner.kind != harken::PlayableKind::Container ||
            !engine->containerPlayback.Capture(row->ownerInstance, &container) ||
            container.expectedScheduleEpoch != row->ownerEpoch) return false;
    }
    return true;
}

// These materialization sets are too large for the default Windows stack.
// The singleton engine uses them only on its logic thread.
SharedInitialFrontier g_directMaterialization;

SharedInitialFrontier g_actionQueueFrontier;

SharedInitialFrontier g_actionNestedQueueFrontier;

SharedInitialFrontier g_actionTerminalFrontier;

SharedInitialFrontier g_actionMaterialization;

MaterializedScheduleSet g_queueShapeProbe;

ScheduleMaterializeStatus MaterializeVariableControlSoundChildSchedule(
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal,
    MaterializedScheduleSet* out) noexcept {
    if (out == nullptr) return ScheduleMaterializeStatus::Invalid;
    const harken::ContainerChildProgramViewV2* child =
        FindQueueChild(program, childStableOrdinal);
    if (child == nullptr) return ScheduleMaterializeStatus::Invalid;
    if (child->playable.kind != harken::PlayableKindV1::Sound) {
        return ScheduleMaterializeStatus::Dynamic;
    }
    MaterializedScheduleSet direct{};
    direct.leafCount = 1;
    direct.leaves[0].leaf = child->playable;
    direct.leaves[0].selectionCount = 1;
    direct.leaves[0].selectedOrdinals[0] = childStableOrdinal;
    direct.leaves[0].stableLeafOrdinal = 1;
    *out = direct;
    return ScheduleMaterializeStatus::Ok;
}

ScheduleMaterializeStatus MaterializeVariableControlSoundChildSchedule(
    const harken::PackPlaybackView& world,
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal, std::uint64_t sampleRate,
    MaterializedScheduleSet* out) noexcept {
    const auto* child = FindQueueChild(program, childStableOrdinal);
    if (child == nullptr) return ScheduleMaterializeStatus::Invalid;
    if (child->playable.kind == harken::PlayableKindV1::Container) {
        return MaterializeVariableControlNestedSchedule(
            world, program, childStableOrdinal, sampleRate, out);
    }
    if (child->playable.kind == harken::PlayableKindV1::Track ||
        child->playable.kind == harken::PlayableKindV1::Segment) {
        // Pack VariableControl rows may own a composite Track/Segment child.
        // Reuse the pack-aware composite materializer instead of routing
        // every non-Sound child through the Dynamic fallback.
        return MaterializeContainerChildSchedule(
            world, program, childStableOrdinal, sampleRate,
            harken::kMaxKnownScheduleLeaves,
            harken::kSelectionPathNodeCapacity, out);
    }
    return MaterializeVariableControlSoundChildSchedule(
        program, childStableOrdinal, out);
}

const harken::ContainerProgramViewV3* FindVariableControlNestedContainer(
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& ref) noexcept {
    for (std::uint32_t index = 0; index < world.containerCount; ++index) {
        const auto& candidate = world.containers[index];
        if (candidate.containerStableId == ref.stableId &&
            candidate.programSemanticFingerprint ==
                ref.expectedProgramSemanticFingerprint) {
            return &candidate;
        }
    }
    return nullptr;
}

const harken::ContainerProgramViewV3* FindVariableControlNestedContainer(
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& ref) noexcept {
    return world.ResolveContainer(
        ref.stableId, ref.expectedProgramSemanticFingerprint).programView;
}

bool PrepareFrontierCoordinator(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch,
    const harken::FrontierOwnerIdentity& owner, std::uint64_t world,
    std::uint64_t fingerprint, std::uint64_t frame, harken::LogicCommitSequence ticket,
    bool immediateLane, VnRuntimeFaultCategory* failure) noexcept {
    if (failure != nullptr) *failure = VN_RUNTIME_FAULT_INTERNAL_STATE;
    harken::DecisionReserveRequest reserve{};
    reserve.ticket.sequence = ticket;
    reserve.world = world;
    reserve.transport = scratch.continuationTransportEpoch;
    reserve.expectedContinuationGeneration = scratch.storage.generation;
    reserve.sliceCount = 1;
    auto& privatePages = scratch.privateInitialVcPageCohort;
    const bool privatelyReserved = privatePages.sequence != 0;
    if (privatelyReserved) {
        harken::ArmGroupSnapshot group{};
        const bool laneBacking = privatePages.backing ==
            harken::EngineActionPlayScratch::PrivateInitialVcPageCohort::Backing::ImmediateLane;
        if (immediateLane != laneBacking || privatePages.sequence != ticket ||
            privatePages.frame != frame ||
            privatePages.attemptGeneration != scratch.storage.generation ||
            privatePages.coordinator.slot != scratch.frontierCoordinator.slot ||
            privatePages.coordinator.generation != scratch.frontierCoordinator.generation ||
            privatePages.coordinatorGroup.slot != scratch.frontierCoordinatorGroup.slot ||
            privatePages.coordinatorGroup.generation != scratch.frontierCoordinatorGroup.generation ||
            !engine.decisions.MatchesOpenReservation(scratch.frontierCoordinator, reserve) ||
            !engine.armGroups.Capture(scratch.frontierCoordinatorGroup, &group) ||
            group.parent.slot != scratch.frontierCoordinator.slot ||
            group.parent.generation != scratch.frontierCoordinator.generation ||
            group.memberCount != 0 ||
            (laneBacking ? !privatePages.lanePrimary.Exact() : !scratch.frontierPreparedPrimary.Valid())) return false;
    } else if (privatePages.pageTransferRequired ||
        privatePages.backing == harken::EngineActionPlayScratch::PrivateInitialVcPageCohort::Backing::ImmediateLane) {
        return false;
    } else if (!engine.decisions.Reserve(reserve, &scratch.frontierCoordinator) ||
               !engine.armGroups.Reserve(scratch.frontierCoordinator, nullptr, 0,
                   &scratch.frontierCoordinatorGroup)) {
        if (failure != nullptr) *failure = VN_RUNTIME_FAULT_CAPACITY;
        return false;
    }
    harken::ScheduleGroupSliceInput primary{};
    primary.executeFrame = frame;
    primary.decision = scratch.frontierCoordinator;
    auto& descriptor = scratch.frontierDescriptor;
    descriptor.entry = {scratch.frontierCoordinator, scratch.storage.generation, owner};
    descriptor.initialMediaWaitAllowed = scratch.initialMediaWaitAllowed;
    descriptor.worldGeneration = world;
    descriptor.worldSemanticFingerprint = fingerprint;
    descriptor.programGeneration = scratch.storage.generation;
    if (immediateLane && privatelyReserved) {
        if (scratch.row == nullptr || descriptor.primary.Valid() ||
            privatePages.cohortRoot != scratch.row->Invocation().actionFiring ||
            std::any_of(privatePages.laneSides.begin(), privatePages.laneSides.end(),
                [](const auto& side) noexcept { return side.Exact(); }) ||
            (!privatePages.laneTransferRequired &&
             !ValidatePrivateInitialVcLaneGroup(engine, privatePages.cohortRoot,
                privatePages.lanePrimary, primary))) return false;
        descriptor.primary = privatePages.laneTransferRequired
            ? engine.ConsumeOriginalQueueLaneGroup(
                std::move(privatePages.laneTransferProofs[2]))
            : privatePages.lanePrimary;
        if (!descriptor.primary.Exact()) return false;
        privatePages.lanePrimary = {};
        privatePages.sequence = 0;
        return true;
    }
    if (immediateLane) {
        return scratch.row != nullptr &&
            engine.ReserveOriginalQueueLaneGroup(
                scratch.row->Invocation().actionFiring, frame, primary,
                engine.timelineArms, &descriptor.primary);
    }
    if (privatelyReserved && privatePages.pageTransferRequired) {
        if (scratch.frontierPrimary.Valid() || descriptor.primary.Valid() ||
            scratch.variableControlInitialCommittedSliceCount != 2 ||
            std::any_of(privatePages.sides.begin(), privatePages.sides.end(),
                [](const auto& side) noexcept { return side.Valid(); }) ||
            !privatePages.pageTransferProofs[2].MatchesOriginalScope(scratch.frontierPreparedPrimary,
                privatePages.pageTransferScope, primary, engine.timelineArms)) return false;
        for (std::size_t side = 0; side < privatePages.sides.size(); ++side) {
            if (privatePages.pageTransferProofs[side].Valid() ||
                !(privatePages.pageConsumedSideIdentities[side] == privatePages.pageProspectiveIdentities[side]))
                return false;
            std::size_t ownerCount = 0;
            for (std::size_t committed = 0; committed < scratch.variableControlInitialCommittedSliceCount; ++committed)
                ownerCount += engine.timelinePool.MatchesCommittedScheduleGroupSlice(
                    scratch.variableControlInitialCommittedSlices[committed],
                    privatePages.pageConsumedSideIdentities[side]) ? 1u : 0u;
            if (ownerCount != 1) return false;
        }
        auto consumed = harken::ScheduledTransactionPool::ConsumePreparedPageGroupTransfer(
            std::move(privatePages.pageTransferProofs[2]));
        scratch.frontierPrimary = std::move(consumed.owner);
        descriptor.primary = consumed.identity;
        privatePages.sequence = 0;
        return true;
    }
    if ((!privatelyReserved && engine.timelinePool.PrepareScheduleGroupSlice(primary, engine.timelineArms,
            &scratch.frontierPreparedPrimary) != harken::ScheduleGroupReserveStatus::Committed ||
        !engine.timelinePool.CommitPreparedScheduleGroupSlice(&scratch.frontierPreparedPrimary,
            &scratch.frontierPrimary, true))) return false;
    auto& groups = engine.timelineGroupCaptureScratch;
    const auto count = engine.timelinePool.CaptureLiveScheduleGroups(groups.data(), groups.size());
    if (count > groups.size()) return false;
    for (std::size_t index = 0; index < count; ++index) {
        const auto& identity = groups[index].identity;
        if (identity.decision.slot == scratch.frontierCoordinator.slot &&
            identity.decision.generation == scratch.frontierCoordinator.generation &&
            identity.sliceIndex == 0) {
            descriptor.primary = identity;
            break;
        }
    }
    if (!descriptor.primary.Exact()) return false;
    if (privatelyReserved) {
        if (std::any_of(privatePages.sides.begin(), privatePages.sides.end(),
                [](const auto& side) noexcept { return side.Valid(); })) return false;
        privatePages.sequence = 0;
    }
    return true;
}

bool ResolveNativeEntryPublicIdentity(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row,
    harken::PlayableInstanceHandle* instance, std::uint64_t* epoch) noexcept {
    if (instance == nullptr || epoch == nullptr || !row.InvocationValid()) return false;
    const auto* ancestor = &row;
    for (std::size_t depth = 0; ancestor->parentService.Valid(); ++depth) {
        if (depth >= engine.playableServices.size()) return false;
        const auto* parent = engine.ResolvePlayableService(ancestor->parentService);
        if (parent == nullptr || parent == ancestor || parent->invocation != row.invocation ||
            parent->invocationGeneration != row.invocationGeneration) return false;
        ancestor = parent;
    }
    *instance = PublicPlayableInstance(*ancestor);
    const auto live = engine.playableInstances.Classify(*instance);
    *epoch = live.live ? live.scheduleEpoch
        : *instance == ancestor->ownerInstance ? ancestor->ownerEpoch
        : row.Invocation().schedulePublicRoot == *instance ? row.Invocation().schedulePublicRootEpoch
        : row.Invocation().variableControlOuterRootInstance == *instance ? row.Invocation().variableControlOuterRootEpoch : 0;
    return *instance != 0 && *epoch != 0;
}

bool OwnsScheduledSelectionReadCut(const harken::EngineActionPlayScratch& scratch) noexcept {
    // Direct ordinary loops also capture initial pitch for their scheduled
    // Sound. Their selection is committed on onset instead of as a music batch.
    return scratch.storage.initialVariableCut.Valid() &&
        (scratch.storage.musicSelection.enabled || DefersOrdinarySelection(scratch.row)) &&
        !scratch.variableControl && !scratch.variableControlCommitted &&
        scratch.row != nullptr && !scratch.row->pendingImmediateEntry;
}

bool PrepareQueueSignalEntryDependencies(harken::Engine& engine,
    harken::EngineActionPlayScratch& root) noexcept {
    auto* signal = root.initialQueueSignalAdmission.get();
    auto* parent = signal == nullptr ? nullptr : engine.ResolvePlayableService(signal->service);
    if (parent == nullptr || root.row == nullptr || !root.frontierDescriptor.entry.Valid() ||
        !root.frontierDescriptor.primary.Exact() || !signal->group.Exact() ||
        root.initialForestCancellationSealed) return false;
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
            const bool native = &row == attempt.row && &attempt != &root &&
                (attempt.variableControl || !attempt.initialSourceAdmissions.empty());
            if (!native && !HasPendingNativeScheduleChildren(row)) return true;
            if (row.nativeEntryDependency != nullptr) return false;
            try {
                row.nativeEntryDependency = std::make_unique<harken::EngineNativeEntryDependency>();
            } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
            auto& owned = *row.nativeEntryDependency;
            owned.parentService = signal->service;
            owned.parentPartition = parent->partition;
            owned.invocationGeneration = parent->invocationGeneration;
            owned.entry = root.frontierDescriptor.entry;
            owned.primary = root.frontierDescriptor.primary;
            owned.member = signal->group;
            return engine.decisions.AcquireFuturePin(owned.entry.coordinator, &owned.coordinatorPin) &&
                engine.timelinePool.AcquireScheduleGroupReader(owned.primary, &owned.primaryPin) &&
                engine.timelinePool.AcquireScheduleGroupReader(owned.member, &owned.memberPin) &&
                MatchesNativeEntryDependency(engine, owned, row);
        });
    });
}

bool MatchesNativeEntryCoordinatorReservation(harken::Engine& engine,
    harken::EngineActionPlayScratch& root,
    const harken::DecisionReserveRequest& request) noexcept {
    const auto* signal = root.initialQueueSignalAdmission.get();
    if (IsScheduleSourceNativeForest(engine, root)) {
        const auto* dependency = root.row == nullptr ? nullptr : root.row->nativeEntryDependency.get();
        return signal == nullptr && dependency != nullptr &&
            dependency->kind == harken::FrontierEntryPrerequisiteKind::SourceCohortChild &&
            dependency->member == root.frontierDescriptor.primary &&
            MatchesNativeEntryDependency(engine, *dependency, *root.row) &&
            SameCanonicalDecision(root.frontierDescriptor.entry.coordinator, root.frontierCoordinator) &&
            engine.decisions.MatchesOpenReservation(root.frontierCoordinator, request);
    }
    if (signal == nullptr || !root.initialNativeForestOwner.Valid() ||
        FindFrontierAttempt(engine, root.initialNativeForestOwner) != &root ||
        !SameCanonicalDecision(root.frontierDescriptor.entry.coordinator, root.frontierCoordinator)) return false;
    const harken::DecisionFuturePin* dependencyPin = nullptr;
    if (!VisitInitialScheduleAttempts(engine, root, [&](auto& attempt) noexcept {
        if (attempt.row == nullptr || attempt.initialForestCancellationSealed ||
            attempt.initialNativeForestOwner.slot != root.initialNativeForestOwner.slot ||
            attempt.initialNativeForestOwner.generation != root.initialNativeForestOwner.generation) return false;
        return VisitInitialAttemptServices(engine, attempt, [&](auto& row) noexcept {
            const auto* owned = row.nativeEntryDependency.get();
            if (owned == nullptr) return true;
            if (!(owned->entry == root.frontierDescriptor.entry) ||
                !(owned->primary == root.frontierDescriptor.primary) || !(owned->member == signal->group) ||
                !harken::Engine::SameSelectionServiceReference(owned->parentService, signal->service) ||
                !MatchesNativeEntryDependency(engine, *owned, row) ||
                owned->coordinatorPin.Owner() != &engine.decisions ||
                !SameCanonicalDecision(owned->coordinatorPin.Token(), root.frontierCoordinator)) return false;
            if (dependencyPin == nullptr) dependencyPin = &owned->coordinatorPin;
            return true;
        });
    })) return false;
    // Native children already retain the parent through their original pins.
    // The no-child path keeps the existing zero-loan reservation requirement.
    return dependencyPin != nullptr
        ? engine.decisions.MatchesPinnedOpenReservation(root.frontierCoordinator, request, *dependencyPin)
        : engine.decisions.MatchesOpenReservation(root.frontierCoordinator, request);
}

bool PrepareNativeEntrySeedDependencies(harken::Engine& engine,
    harken::EngineActionPlayScratch& root, harken::EnginePlayableServiceRow& seed) noexcept {
    if (!root.nativeEntryForestRoot || root.nativeEntrySeedService.owner != seed.ownerInstance ||
        engine.ResolvePlayableService(root.nativeEntrySeedService) != &seed ||
        !MatchesPendingScheduleEntryParent(engine, root, seed) || seed.nativeEntryDependency == nullptr ||
        root.initialForestCancellationSealed) return false;
    return VisitInitialScheduleAttempts(engine, root, [&](auto& attempt) noexcept {
        if (attempt.row == nullptr || attempt.initialForestCancellationSealed ||
            attempt.initialNativeForestOwner.slot != root.initialNativeForestOwner.slot ||
            attempt.initialNativeForestOwner.generation != root.initialNativeForestOwner.generation) return false;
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
            if (!(&row == attempt.row && attempt.nativeEntryDomain) &&
                !HasPendingNativeScheduleChildren(row)) return true;
            return CloneNativeEntryDependency(engine, *seed.nativeEntryDependency, row);
        });
    });
}

bool BindNativeEntryPrerequisite(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::FrontierGroupBinding& binding) noexcept {
    if (!scratch.nativeEntryDomain) return true;
    auto* owned = scratch.row == nullptr ? nullptr : scratch.row->nativeEntryDependency.get();
    if (owned == nullptr) return !scratch.nativeEntryDomain;
    if (!MatchesNativeEntryDependency(engine, *owned, *scratch.row) || owned->entryBound ||
        !(binding.entry == scratch.frontierDescriptor.entry)) return false;
    binding.prerequisite = owned->entry;
    binding.prerequisiteMember = owned->member;
    binding.prerequisiteKind = owned->kind;
    binding.appliedPrerequisite = owned->appliedSignal.get();
    return true;
}

bool ValidateNativeEntryPrerequisite(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept {
    if (!scratch.nativeEntryDomain) return true;
    const auto* owned = scratch.row == nullptr ? nullptr : scratch.row->nativeEntryDependency.get();
    if (owned == nullptr) return !scratch.nativeEntryDomain;
    if (!owned->entryBound || !MatchesNativeEntryDependency(engine, *owned, *scratch.row)) return false;
    if (owned->appliedSignal != nullptr) {
        harken::SchedulePageGroupView child{};
        return engine.timelinePool.ResolveScheduleGroupSliceProducer(scratch.frontierDescriptor.primary, &child) &&
            child.frontier != nullptr && child.frontier->entry == scratch.frontierDescriptor.entry &&
            child.frontier->primary == scratch.frontierDescriptor.primary &&
            (owned->kind == harken::FrontierEntryPrerequisiteKind::SourceCohortChild
                ? engine.decisions.ProveAppliedSourceCohortPrerequisite(*owned->appliedSignal,
                    *child.frontier, engine.mixer.BlocksRendered())
                : engine.decisions.ProveAppliedSignalPrerequisite(*owned->appliedSignal,
                    *child.frontier, engine.mixer.BlocksRendered()));
    }
    const auto* parent = engine.decisions.ResolveFrontierActivation(owned->entry.coordinator);
    harken::SchedulePageGroupView member{};
    harken::SchedulePageGroupView primary{};
    harken::SchedulePageGroupView child{};
    if (owned->kind == harken::FrontierEntryPrerequisiteKind::SourceCohortChild) {
        return parent != nullptr && parent->Descriptor().entry == owned->entry &&
            parent->Descriptor().primary == owned->primary &&
            engine.timelinePool.ResolveScheduleGroupSliceProducer(owned->primary, &primary) &&
            engine.timelinePool.ResolveScheduleGroupSliceProducer(owned->member, &member) &&
            engine.timelinePool.ResolveScheduleGroupSliceProducer(scratch.frontierDescriptor.primary, &child) &&
            primary.frontier != nullptr && member.frontier != nullptr && child.frontier != nullptr &&
            engine.decisions.ValidateSourceCohortPrerequisite(*child.frontier, *primary.frontier, *member.frontier);
    }
    if (parent == nullptr || !(parent->Descriptor().entry == owned->entry) ||
        !(parent->Descriptor().primary == owned->primary) ||
        !engine.timelinePool.ResolveScheduleGroupSliceProducer(owned->primary, &primary) ||
        !engine.timelinePool.ResolveScheduleGroupSliceProducer(owned->member, &member) ||
        !engine.timelinePool.ResolveScheduleGroupSliceProducer(scratch.frontierDescriptor.primary, &child) ||
        primary.frontier == nullptr || member.frontier == nullptr || child.frontier == nullptr ||
        !member.frontier->queueSignal.Valid() || !(member.frontier->entry == owned->entry) ||
        !(member.frontier->primary == owned->primary) ||
        !(child.frontier->prerequisite == owned->entry) || !(child.frontier->prerequisiteMember == owned->member) ||
        !(parent->Descriptor().order < scratch.frontierDescriptor.order) ||
        !(member.frontier->operation.order < scratch.frontierDescriptor.order)) return false;
    return true;
}

bool BindPreparedFrontierCoordinator(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, std::uint32_t entryEventCount) noexcept {
    if (scratch.privateInitialVcPageCohort.pageBatchSelected) {
        if (entryEventCount != 5 || !MatchesPrivateInitialVcPageBatchProof(engine, scratch,
                scratch.continuationOrder.logicCommitSequence)) return false;
    } else if (!engine.timelinePool.FreezePreparedTransactionBatch(scratch.queueTransactions,
            scratch.continuationOrder.logicCommitSequence)) return false;
    harken::ConsumedEvent control{};
    if (!engine.timelinePool.CapturePreparedTransactionEvent(scratch.queueTransactions, 0, 0,
            &control)) return false;
    auto& descriptor = scratch.frontierDescriptor;
    descriptor.order = {control.executeFrame, control.logicCommitSequence, control.executionOrdinal,
        control.eventIndex, control.transactionOrdinal, control.subeventPhase, control.rowSequence};
    descriptor.expectedEntryEventCount = entryEventCount;
    descriptor.initialVariables = scratch.storage.initialVariableCut;
    if (!engine.decisions.PrepareFrontierActivation(scratch.frontierCoordinator, descriptor,
            engine.timelinePool)) return false;
    harken::FrontierGroupBinding binding{};
    binding.role = harken::FrontierGroupRole::Coordinator;
    binding.entry = descriptor.entry;
    binding.primary = descriptor.primary;
    binding.operation.kind = harken::FrontierOperationKind::Entry;
    binding.operation.owner = descriptor.entry.owner;
    binding.operation.order = descriptor.order;
    binding.operation.group = descriptor.primary;
    binding.operation.transport = scratch.continuationTransportEpoch;
    binding.operation.world = descriptor.worldGeneration;
    binding.initialVariables = descriptor.initialVariables;
    if (!BindNativeEntryPrerequisite(engine, scratch, binding) ||
        !engine.timelinePool.BindScheduleGroupFrontier(descriptor.primary, binding)) return false;
    if (scratch.nativeEntryDomain) scratch.row->nativeEntryDependency->entryBound = true;
    return true;
}

bool PrepareImmediateActionSoundPlay(
    ImmediateActionPlan& plan, std::uint32_t plannedStepIndex,
    harken::EngineActionPlayScratch* scratch) noexcept {
    if (scratch == nullptr || plan.engine == nullptr ||
        plannedStepIndex >= plan.stepCount) {
        return false;
    }
    const auto& authored = *plan.engine->actionStepPlanScratch[
                                plannedStepIndex]
                                .step;
    if (authored.opcode != harken::ActionOpcodeV1::Play ||
        authored.target.kind != harken::ActionTargetKindV1::Sound) {
        plan.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    if (!AcquireImmediateActionPlayableAnchor(plan, scratch, authored.target, plannedStepIndex)) {
        return false;
    }
    if (scratch->packLeaseOwned) {
        const auto* property = scratch->packPlaybackView.ResolveProperty(
            harken::playableproperties::ContentPropertyKindV1::Sound,
            authored.target.stableId);
        if (property == nullptr) {
            (void)ReleaseImmediateActionPlayableLease(*plan.engine, scratch, &plan);
            plan.result = VN_BAD_PACK;
            return false;
        }
        harken::PlayableRefV1 root = MakeImmediateActionPlayableRef(
            *property, harken::PlayableKindV1::Sound);
        VnResult resolveFailure = VN_OK;
        if (!ResolveImmediateActionPlayableRef(
                plan, *scratch, root, &root, &resolveFailure)) {
            (void)ReleaseImmediateActionPlayableLease(*plan.engine, scratch,
                                                      &plan);
            plan.result = resolveFailure;
            return false;
        }
        return PrepareImmediateActionSingleLeafPlay(
            plan, plannedStepIndex, scratch, root, nullptr, 0,
            harken::PlayableKind::Sound, true);
    }
    const harken::PlayableWorldViewV1 world = ImmediateActionPlayableWorld(plan);
    const auto* property =
        FindImmediateActionPlayableProperty(world, authored.target);
    if (property == nullptr) {
        plan.result = VN_UNKNOWN_ID;
        return false;
    }
    harken::PlayableRefV1 root = MakeImmediateActionPlayableRef(
        *property, harken::PlayableKindV1::Sound);
    VnResult resolveFailure = VN_OK;
    if (!ResolveImmediateActionPlayableRef(
            plan, *scratch, root, &root, &resolveFailure)) {
        plan.result = resolveFailure;
        return false;
    }
    return PrepareImmediateActionSingleLeafPlay(
        plan, plannedStepIndex, scratch, root, nullptr, 0,
        harken::PlayableKind::Sound, true);
}

} // namespace harken_api
