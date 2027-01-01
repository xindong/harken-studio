#include "ActionAdmissionPlan.h"
#include "harken/media/DeferredStreamBatch.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../ActionAdmission.h"
#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../EngineNativeBackingEnvelope.h"
#include "../HarkenApiInternal.h"
#include "../MonitorRequestObservation.h"
#include "../PlayableRuntime.h"
#include "../PrivateVcPageCohortFaultForTest.h"
#include "../container/ContainerEntry.h"
#include "../container/QueueSuccessorPlan.h"
#include "../container/TraversalPlan.h"
#include "../container/VariableSelection.h"
#include "../control/VoiceControl.h"
#include "../playback/ChildHandoff.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/PreparationContracts.h"
#include "../playback/ServicePreparation.h"
#include "../playback/StartPublication.h"
#include "../playback/StopCommands.h"
#include "../playback/StreamPreparation.h"
#include "../playback/VoiceInstallPlan.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializedSchedule.h"
#include "ActionPublication.h"
#include "ActionQueueReset.h"
#include "ActionReservation.h"
#include "../container/MusicActionHistory.h"
#include "../container/MusicPlanService.h"
#include "ActionSelection.h"
#include "ActionStop.h"
#include "DeferredClaims.h"
#include "EntryOwnership.h"
#include "ImmediatePlan.h"

#include "harken/core/AllocGuard.h"
#include "harken/core/ClockKernel.h"
#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/MediaContentRevision.h"
#include "harken/core/PackComposition.h"
#include "harken/core/PackReadinessContract.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/core/PlayablePropertyRuntime.h"
#include "harken/core/ResamplerAdvance.h"
#include "harken/core/VariableControlGrid.h"
#include "harken/media/PackLogicImage.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <map>
#include <memory>
#include <new>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

namespace harken_api {

VnResult ImmediateActionPlan::AcquirePackLease(VnObjectId target, harken::PackLeaseSlice slice,
    harken::PackIdentityLookup* lookup, harken::EngineOriginalPackIdentityLease* original,
    const harken::PackPartitionLease& caller) noexcept {
    const auto acquire = [&]() noexcept {
        return engine->AcquirePackIdentityLease(target, slice, lookup, original, 0, &caller);
    };
    if (!materializingDeferred || deferredParentFiring == 0) return acquire();

    // Attribute a physical allocation failure only to this acquisition, not
    // to an earlier operation in the same timeline service pass.
    harken::detail::LogicAllocCallScope attempt;
    const VnResult acquired = acquire();
    if (acquired == VN_OK || acquired == VN_RUNTIME_RECREATE_REQUIRED) return acquired;
    if (attempt.Failure().site != harken::detail::LogicAllocSite::None) return VN_OUT_OF_MEMORY;
    deferredPackLeaseRefused = true;
    return acquired;
}

harken::EngineActionStepPlanRow* FindQueueInitializationReset(
    const QueueActionInitialization& view, const harken::QueueCheckpointKey& key, bool before) noexcept {
    if (view.plan == nullptr || view.plan->engine == nullptr) return nullptr;
    auto& plan = *view.plan;
    auto& engine = *plan.engine;
    harken::EngineActionStepPlanRow* match = nullptr;
    for (std::uint32_t index = 0; index < plan.stepCount; ++index) {
        auto& step = engine.actionStepPlanScratch[index];
        if (step.step == nullptr || step.deferred || step.suppressed ||
            step.step->opcode != harken::ActionOpcodeV1::Reset || step.step->scope != harken::ActionScopeV1::Emitter ||
            step.container == nullptr || step.firingIndex >= plan.firingCount ||
            step.step->target.stableId != key.containerStableId ||
            step.step->target.expectedProgramSemanticFingerprint != key.programSemanticFingerprint ||
            static_cast<std::uint32_t>(plan.emitter) != key.emitterSlot ||
            static_cast<std::uint32_t>(plan.emitter >> 32) != key.emitterGeneration ||
            key.resetEpoch != engine.transportEpochOwner.Current()) continue;
        const auto& owner = engine.actionFiringPlanScratch[step.firingIndex].owner;
        const auto world = owner.kind == harken::ActionFiringOwnerKind::Pack ? owner.pack.compositeGeneration : owner.worldGeneration;
        if (world != key.world) continue;
        const auto frame = step.deferredFrame != 0 ? step.deferredFrame : plan.admittedImmediateFrame;
        // Cross-frame Reset remains owned by its existing deferred materializer.
        if (frame != view.frame || (before ? step.executionOrdinal >= view.executionOrdinal : step.executionOrdinal <= view.executionOrdinal))
            continue;
        if (match == nullptr || (before ? step.executionOrdinal > match->executionOrdinal : step.executionOrdinal < match->executionOrdinal))
            match = &step;
    }
    return match;
}

bool PrepareQueueInitializationReset(const QueueActionInitialization& view,
    const harken::QueueInstanceCreateRequest& create, harken::PreparedQueueInstanceV1& prepared) noexcept {
    const harken::QueueCheckpointKey key{create.world, create.containerStableId, create.programSemanticFingerprint,
        create.resetEpoch, create.emitterSlot, create.emitterGeneration};
    auto* reset = FindQueueInitializationReset(view, key, false);
    if (reset == nullptr) return true;
    auto& plan = *view.plan;
    auto& engine = *plan.engine;
    const auto& firing = engine.actionFiringPlanScratch[reset->firingIndex];
    const harken::PreparedQueueReplacementOrder order = plan.materializingDeferred
        ? harken::PreparedQueueReplacementOrder(engine.actionFiringPlanScratch[0].prepared)
        : harken::PreparedQueueReplacementOrder(plan.originalSingleIssue);
    if (!engine.queueInstances.PrepareInitialReset(prepared, order, view.frame, reset->executionOrdinal,
            harken::MakeMonitorControlCause(plan.playbackRequest, firing.handle, 0, reset->executionOrdinal))) return false;
    harken::ActionFiringStepResult result{};
    result.state = harken::ActionStepState::Succeeded;
    result.result = VN_OK;
    result.opcode = static_cast<std::uint32_t>(harken::ActionOpcodeV1::Reset);
    result.ownerActionId = firing.action->actionStableId;
    result.targetStableId = reset->step->target.stableId;
    result.authoredEventIndex = reset->step->authoredEventIndex;
    result.executionOrdinal = reset->executionOrdinal;
    result.depth = reset->depth;
    result.targetKind = static_cast<std::uint32_t>(reset->step->target.kind);
#if HARKEN_ENGINE_DEV
    result.monitorExecutionOnCommit = true;
#endif
    if (!engine.actionFirings.SetPreparedStep(firing.prepared, reset->step->authoredEventIndex, result)) return false;
    reset->initialQueueResetApplied = true;
    return true;
}

harken::EngineActionPlayScratch* FindImmediateActionPlay(
    const ImmediateActionPlan& plan, std::uint32_t index) noexcept {
    if (plan.engine == nullptr || index >= plan.preparedPlayCount ||
        index >= plan.engine->actionPlayAttemptTokens.size()) return nullptr;
    const auto token = plan.engine->actionPlayAttemptTokens[index];
    if (!token.Valid() || !plan.engine->actionPlayScratch.IsConstructed(token.slot)) return nullptr;
    auto& scratch = plan.engine->actionPlayScratch[token.slot];
    const auto& storage = scratch.storage;
    return storage.generation == token.generation &&
        storage.phase != harken::EngineFrontierAttemptPhase::Free &&
        storage.phase != harken::EngineFrontierAttemptPhase::Quarantined ? &scratch : nullptr;
}

bool WithdrawUnpublishedActionFrontierSources(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, std::size_t depth) noexcept {
    if (depth >= engine.actionPlayScratch.size() ||
        scratch.queueFutureAttemptCount > scratch.storage.queueFutureAttempts.size() ||
        scratch.queueFutureAttemptCount > scratch.storage.queueFutureOwners.size()) return false;
    for (std::uint32_t index = 0; index < scratch.queueFutureAttemptCount; ++index) {
        const auto token = scratch.storage.queueFutureAttempts[index];
        if (!token.Valid()) continue;
        const auto& owner = scratch.storage.queueFutureOwners[index];
        auto* child = FindFrontierAttempt(engine, token);
        if (owner.engine != &engine || FindFrontierAttempt(engine, owner.parent) != &scratch ||
            owner.child.slot != token.slot || owner.child.generation != token.generation ||
            child == nullptr || child == &scratch ||
            (scratch.row != nullptr && child->row != nullptr &&
                (scratch.row->invocation != child->row->invocation ||
                 scratch.row->invocationGeneration != child->row->invocationGeneration)) ||
            !WithdrawUnpublishedActionFrontierSources(engine, *child, depth + 1u)) return false;
    }
    return WithdrawUnpublishedSourceLoansBeforeExposure(engine, scratch);
}

bool WithdrawUnpublishedImmediateActionSources(ImmediateActionPlan& plan) noexcept {
    if (plan.engine == nullptr) return false;
    for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
        auto* scratch = FindImmediateActionPlay(plan, index);
        if (scratch != nullptr && !WithdrawUnpublishedActionFrontierSources(*plan.engine, *scratch, 0))
            return false;
    }
    return true;
}

void ResetActionFiringInfo(VnActionFiringInfo* outInfo) noexcept {
    const std::uint32_t structSize = outInfo->structSize;
    *outInfo = {};
    outInfo->structSize = structSize;
}

void ResetActionStepResult(VnActionStepResult* outResult) noexcept {
    const std::uint32_t structSize = outResult->structSize;
    *outResult = {};
    outResult->structSize = structSize;
}

harken::ActionProgramHandleV1 FindCanonicalActionProgram(
    const harken::Engine& engine, VnActionId actionId) noexcept {
    return FindCanonicalActionProgram(engine, actionId, nullptr);
}

harken::ActionProgramHandleV1 FindCanonicalActionProgram(
    const harken::Engine& engine, VnActionId actionId,
    const harken::PackComposition::PublishedView* pinned) noexcept {
    if (engine.packComposition.Authority() ==
        harken::PackAuthorityMode::Pack) {
        if (pinned != nullptr) {
            return engine.packComposition.FindActionIn(*pinned, actionId);
        }
        return engine.packComposition.ResolveAction(actionId);
    }
    const harken::VariableServiceV1& variables = engine.variables;
    std::uint32_t first = 0;
    std::uint32_t last = variables.ActionProgramCount();
    while (first < last) {
        const std::uint32_t middle = first + (last - first) / 2u;
        const auto& candidate = variables.ActionProgramAt(middle);
        if (candidate.actionStableId < actionId) {
            first = middle + 1u;
        } else {
            last = middle;
        }
    }
    if (first == variables.ActionProgramCount()) {
        return {};
    }
    const auto& candidate = variables.ActionProgramAt(first);
    if (candidate.actionStableId != actionId) return {};
    return {harken::ProgramKindV1::Action, actionId, candidate.programSemanticFingerprint,
            variables.CurrentPlayableWorld().ProgramSource(), 0, &candidate};
}

const harken::ContainerProgramViewV3* FindCanonicalContainerProgram(
    const harken::Engine& engine, VnObjectId containerStableId) noexcept {
    return FindCanonicalContainerProgram(engine, containerStableId, nullptr);
}

const harken::ContainerProgramViewV3* FindCanonicalContainerProgram(
    const harken::Engine& engine, VnObjectId containerStableId,
    const harken::PackPartitionLease* leaseOrNull) noexcept {
    if (leaseOrNull != nullptr && leaseOrNull->leaseToken != 0) {
        return engine.packComposition.FindContainerAtLease(
            *leaseOrNull, containerStableId);
    }
    if (engine.packComposition.Authority() ==
        harken::PackAuthorityMode::Pack) {
        return engine.packComposition.FindContainer(containerStableId);
    }
    const harken::VariableServiceV1& variables = engine.variables;
    std::uint32_t first = 0;
    std::uint32_t last = variables.ContainerProgramCount();
    while (first < last) {
        const std::uint32_t middle = first + (last - first) / 2u;
        const auto& candidate = variables.ContainerProgramAt(middle);
        if (candidate.containerStableId < containerStableId) {
            first = middle + 1u;
        } else {
            last = middle;
        }
    }
    if (first == variables.ContainerProgramCount()) {
        return nullptr;
    }
    const auto& candidate = variables.ContainerProgramAt(first);
    return candidate.containerStableId == containerStableId ? &candidate
                                                             : nullptr;
}

bool ResolveImmediateActionPlayableKind(
    harken::ActionTargetKindV1 targetKind,
    harken::PlayableKindV1* outDefinitionKind,
    harken::PlayableKind* outInstanceKind) noexcept {
    if (outDefinitionKind == nullptr || outInstanceKind == nullptr) {
        return false;
    }
    switch (targetKind) {
    case harken::ActionTargetKindV1::Sound:
        *outDefinitionKind = harken::PlayableKindV1::Sound;
        *outInstanceKind = harken::PlayableKind::Sound;
        return true;
    case harken::ActionTargetKindV1::Container:
        *outDefinitionKind = harken::PlayableKindV1::Container;
        *outInstanceKind = harken::PlayableKind::Container;
        return true;
    case harken::ActionTargetKindV1::Track:
        *outDefinitionKind = harken::PlayableKindV1::Track;
        *outInstanceKind = harken::PlayableKind::Track;
        return true;
    case harken::ActionTargetKindV1::Segment:
        *outDefinitionKind = harken::PlayableKindV1::Segment;
        *outInstanceKind = harken::PlayableKind::Segment;
        return true;
    default:
        return false;
    }
}

bool ResolveImmediateActionStopFadeFrames(
    const harken::AuthoredTimeRationalV1& fade,
    std::uint32_t sampleRate, std::uint32_t* outFrames) noexcept {
    if (outFrames == nullptr || sampleRate == 0 ||
        fade.domain != harken::AuthoredTimeDomainV1::AbsoluteNanoseconds ||
        fade.numerator < 0 || fade.denominator != 1) {
        return false;
    }
    *outFrames = 0;
    const std::uint64_t nanoseconds =
        static_cast<std::uint64_t>(fade.numerator);
    constexpr std::uint64_t kNanosecondsPerSecond = UINT64_C(1000000000);
    const std::uint64_t wholeSeconds =
        nanoseconds / kNanosecondsPerSecond;
    if (wholeSeconds > UINT32_MAX / sampleRate) {
        return false;
    }
    const std::uint64_t wholeFrames = wholeSeconds * sampleRate;
    const std::uint64_t remainderProduct =
        (nanoseconds % kNanosecondsPerSecond) * sampleRate;
    const std::uint64_t remainderFrames =
        (remainderProduct + kNanosecondsPerSecond - 1u) /
        kNanosecondsPerSecond;
    if (wholeFrames > UINT32_MAX - remainderFrames) {
        return false;
    }
    *outFrames =
        static_cast<std::uint32_t>(wholeFrames + remainderFrames);
    return true;
}

bool ResolveActionDelayFrames(
    const harken::AuthoredTimeRationalV1& delay, std::uint32_t sampleRate,
    std::uint64_t* outFrames) noexcept {
    if (outFrames == nullptr || sampleRate == 0 ||
        delay.domain != harken::AuthoredTimeDomainV1::AbsoluteNanoseconds ||
        delay.numerator < 0 || delay.denominator != 1) {
        return false;
    }
    const std::uint64_t nanoseconds =
        static_cast<std::uint64_t>(delay.numerator);
    constexpr std::uint64_t kNanosecondsPerSecond = 1000000000ull;
    const std::uint64_t wholeSeconds = nanoseconds / kNanosecondsPerSecond;
    if (wholeSeconds > UINT64_MAX / sampleRate) {
        return false;
    }
    const std::uint64_t wholeFrames = wholeSeconds * sampleRate;
    const std::uint64_t remainderProduct =
        (nanoseconds % kNanosecondsPerSecond) * sampleRate;
    const std::uint64_t remainderFrames =
        (remainderProduct + kNanosecondsPerSecond - 1u) /
        kNanosecondsPerSecond;
    if (wholeFrames > UINT64_MAX - remainderFrames) {
        return false;
    }
    *outFrames = wholeFrames + remainderFrames;
    return true;
}

std::uint64_t SaturatingAddFrames(std::uint64_t left,
                                  std::uint64_t right) noexcept {
    return left > UINT64_MAX - right ? UINT64_MAX : left + right;
}

bool HasImmediateContainerWithDelayedPlay(const harken::ActionProgramViewV1& action) noexcept {
    bool container = false;
    bool delayed = false;
    for (std::uint32_t i = 0; i < action.stepCount; ++i) {
        const auto& step = action.steps[i];
        if (step.opcode != harken::ActionOpcodeV1::Play ||
            step.quantizeTiming != harken::ActionQuantizeTimingV1::Immediate) return false;
        delayed |= step.delay.numerator > 0;
        container |= step.delay.numerator == 0 && step.target.kind != harken::ActionTargetKindV1::Sound;
    }
    return container && delayed;
}

bool ResolveActionDelayedFrame(ImmediateActionPlan& plan,
                               const harken::AuthoredTimeRationalV1& delay,
                               std::uint64_t* outFrame,
                               std::uint64_t baseFrame = 0) noexcept {
    if (outFrame == nullptr) {
        return false;
    }
    const auto& engine = *plan.engine;
    std::uint64_t delayFrames = 0;
    if (!ResolveActionDelayFrames(delay, engine.config.mixRate.SampleRate(),
                                  &delayFrames)) {
        return false;
    }
    if (baseFrame != 0) {
        *outFrame = SaturatingAddFrames(baseFrame, delayFrames);
        return *outFrame != UINT64_MAX;
    }
    if (delayFrames == 0) {
        *outFrame = 0;
        return true;
    }
    // All positive offsets in one post share a clock, even if the mixer
    // renders another block while the control thread expands the Action.
    if (plan.delayOriginFrame == 0) {
        auto base = std::max(ObserveVariableCall(engine).requestedEffectiveFrame,
                             ActionImmediateStartFrame(engine));
        const auto block = engine.config.blockFrames;
        if (block == 0) return false;
        // An offset becomes fixed during expansion. Budget device installation
        // and the following publication pass before freezing that shared clock.
        if (!engine.config.nullDevice && !engine.gameOutputStartup.Opening() &&
            !plan.materializingDeferred && plan.firingCount != 0 &&
            HasImmediateContainerWithDelayedPlay(*engine.actionFiringPlanScratch[0].action)) {
            const auto installed = engine.device.EarliestAcknowledgedStartQuantum();
            if (installed != 0) {
                const auto origin = SaturatingAddFrames(installed, engine.timelinePool.PublishLeadQuanta());
                if (origin > UINT64_MAX / block) return false;
                base = std::max(base, origin * block);
            }
        }
        if (base > UINT64_MAX - (block - 1u)) return false;
        plan.delayOriginFrame = ((base + block - 1u) / block) * block;
    }
    *outFrame = SaturatingAddFrames(plan.delayOriginFrame, delayFrames);
    return *outFrame != UINT64_MAX;
}

static bool UsesAsyncPackMedia(const ImmediateActionPlan& plan,
    const harken::ActionFiringOwnerStamp& owner) noexcept {
    const auto& engine = *plan.engine;
    return !plan.materializingDeferred && owner.kind == harken::ActionFiringOwnerKind::Pack &&
        !engine.callerOwnsTimeline && harken::detail::HasTimelineWorker(engine);
}

static bool NeedsAsyncMediaOpen(const harken::Engine& engine,
    const harken::ActionFiringOwnerStamp& owner, VnSoundId sound,
    std::shared_ptr<const harken::PackMediaRange>& hotLease) noexcept {
    harken::PCMRegistry::PackReference reference;
    if (engine.packs.LookupExactClosureReference(owner.pack.resourceClosureToken,
            sound, engine.registry, &reference) != VN_OK) return false;
    return engine.streams.NeedsAsyncOpen(reference.Range(), hotLease);
}

bool NeedsAsyncSoundOpen(const ImmediateActionPlan& plan,
    const harken::ActionFiringOwnerStamp& owner, const harken::EngineActionStepPlanRow& step,
    std::shared_ptr<const harken::PackMediaRange>& hotLease) noexcept {
    return step.step && step.step->opcode == harken::ActionOpcodeV1::Play &&
        step.step->target.kind == harken::ActionTargetKindV1::Sound && UsesAsyncPackMedia(plan, owner) &&
        NeedsAsyncMediaOpen(*plan.engine, owner, step.step->target.stableId, hotLease);
}

// Inspect authored references only. Drawing a Random choice or reading a
// variable here would duplicate the real selection and its rollback state.
// The timeline opens only the leaves reached by that selection.
static VnResult ClassifyCompositeMedia(ImmediateActionPlan& plan,
    const harken::ActionFiringOwnerStamp& owner, const harken::ActionObjectRefV1& target,
    bool& cold) noexcept try {
    using Kind = harken::PlayableKindV1;
    if (!UsesAsyncPackMedia(plan, owner)) return VN_OK;
    harken::PackPlaybackView view;
    if (!plan.engine->packComposition.PlaybackViewAtLease(owner.pack, &view)) return VN_BAD_PACK;
    Kind root{};
    harken::PlayableKind instance{};
    if (!ResolveImmediateActionPlayableKind(target.kind, &root, &instance)) return VN_CAPABILITY_UNAVAILABLE;
    harken::music::ResolvedNode music;
    const auto resolved = ResolveActionMusicTarget(view, target, music);
    if (resolved == VN_OK) {
        // The selected closure is resolved on the timeline. Never visit or
        // open every candidate of an interactive tree on the caller thread.
        cold = music.demand.hasStreams;
        return VN_OK;
    }
    if (resolved != VN_UNKNOWN_ID) return resolved;
    std::array<const void*, harken::kSelectionPathNodeCapacity> visited{};
    std::size_t count = 0;
    std::unordered_set<const void*> overflow;
    const auto first = [&](const void* program) {
        if (!program || std::find(visited.begin(), visited.begin() + count, program) != visited.begin() + count)
            return false;
        if (count == visited.size()) return overflow.insert(program).second;
        visited[count++] = program;
        return true;
    };
    const auto visit = [&](auto&& self, Kind kind, VnObjectId id, std::uint32_t depth) -> bool {
        if (kind == Kind::Sound) {
            std::shared_ptr<const harken::PackMediaRange> pin;
            if (NeedsAsyncMediaOpen(*plan.engine, owner, id, pin)) return true;
            if (pin && pin != plan.hotLease) {
                if (!plan.hotLease) plan.hotLease = std::move(pin);
                else if (std::find(plan.additionalHotLeases.begin(), plan.additionalHotLeases.end(), pin)
                         == plan.additionalHotLeases.end()) plan.additionalHotLeases.push_back(std::move(pin));
            }
            return false;
        }
        if (depth >= harken::kSelectionPathNodeCapacity) return true;
        const auto child = [&](const harken::PlayableRefV1& ref) {
            return self(self, ref.kind, ref.stableId, depth + 1);
        };
        if (kind == Kind::Container) {
            const auto node = view.ResolveContainer(id, 0);
            if (!first(node.programView)) return false;
            for (std::uint32_t i = 0; i < node->childCount; ++i)
                if (child(node->children[i].playable)) return true;
        } else if (kind == Kind::Track) {
            const auto node = view.ResolveTrack(id, 0);
            if (!first(node.programView)) return false;
            for (std::uint32_t i = 0; i < node->placementCount; ++i)
                if (child(node->placements[i].content)) return true;
        } else if (kind == Kind::Segment) {
            const auto node = view.ResolveSegment(id, 0);
            if (!first(node.programView)) return false;
            for (std::uint32_t i = 0; i < node->trackRefCount; ++i)
                if (child(node->trackRefs[i].trackDefinition)) return true;
        }
        return false;
    };
    cold = visit(visit, root, target.stableId, 0);
    return VN_OK;
} catch (...) {
    return VN_OUT_OF_MEMORY;
}

static void CapturePendingMediaStops(ImmediateActionPlan& plan) {
    auto& engine = *plan.engine;
    auto& steps = engine.actionStepPlanScratch;
    const auto capture = [&](const harken::ActionStepProgramViewV1& play, std::uint32_t first,
                             const harken::EngineActionStepPlanRow* local) {
        std::uint32_t selected = UINT32_MAX;
        for (std::uint32_t j = first; j < plan.stepCount; ++j) {
            const auto& stop = steps[j];
            if (!stop.step || stop.suppressed ||
                stop.step->opcode != harken::ActionOpcodeV1::Stop ||
                stop.step->target.kind != play.target.kind || stop.step->target.stableId != play.target.stableId ||
                stop.step->target.expectedProgramSemanticFingerprint != play.target.expectedProgramSemanticFingerprint)
                continue;
            if (ActionStopTimingIsLocal(*stop.step) && (!local || local->deferredFrame ||
                stop.deferred || stop.firingIndex != local->firingIndex)) continue;
            // A live root is reserved by the first in-window Stop in authored
            // order. Outside the window, the earliest scheduled Stop wins.
            if (selected == UINT32_MAX || !stop.deferred || stop.deferredFrame < steps[selected].deferredFrame)
                selected = j;
            if (!stop.deferred) break;
        }
        if (selected != UINT32_MAX) {
            auto& stop = steps[selected];
            ++stop.deferredPlayCaptures;
            if (!stop.deferred && !stop.stopHasFarLeaves && !ActionStopTimingIsLocal(*stop.step) &&
                (!local || stop.deferredFrame || local->deferredFrame || local->firingIndex != stop.firingIndex)) {
                stop.stopHasFarLeaves = true;
                ++plan.deferredCount;
            }
        }
        return selected;
    };
    for (std::uint32_t i = 0; i < plan.stepCount; ++i) {
        auto& row = steps[i];
        if (row.deferred && row.step && row.step->opcode == harken::ActionOpcodeV1::Play &&
            !row.suppressed)
            row.followingStopIndex = capture(*row.step, i + 1, &row);
    }
    if (!engine.actionDeferredRecords.LiveCount()) return;
    for (std::uint32_t i = 0; i < engine.actionDeferredRecords.Capacity(); ++i) {
        harken::ActionDeferredRecordToken token{};
        harken::ActionDeferredRecord record{};
        harken::ActionDeferredRecordState state{};
        if (!engine.actionDeferredRecords.CaptureAt(i, &token, &record, &state) ||
            state != harken::ActionDeferredRecordState::Held || !record.pendingMediaEntry ||
            record.emitter != plan.emitter || engine.OriginalDeferredHeldCancellationPending(token)) continue;
        const auto firstTarget = plan.pendingStopTargets.size();
        const auto visit = [&](const harken::ActionStepProgramViewV1& play) {
            harken::ActionFiringStepResult result{};
            if (!engine.actionFirings.CaptureStep(record.firing, play.authoredEventIndex, &result) ||
                result.state != harken::ActionStepState::AwaitingMaterialization) return;
            const auto index = capture(play, 0, nullptr);
            if (index != UINT32_MAX) plan.pendingStopTargets.push_back({index, token, play.authoredEventIndex});
        };
        if (record.soundGroup) {
            for (const auto& member : *record.soundGroup) visit(member.step);
        } else visit(record.step);
        if (plan.pendingStopTargets.size() != firstTarget && (!record.playInputs || !record.playInputs->prebuffer)) {
            // Prepare a single private batch for the group. An abandoned
            // Stop must leave the already accepted Play unchanged.
            auto inputs = record.playInputs ? std::make_shared<harken::DeferredPlayInputs>(*record.playInputs)
                                            : std::make_shared<harken::DeferredPlayInputs>();
            inputs->prebuffer = std::make_shared<harken::DeferredStreamBatch>(engine.streams);
            plan.pendingStopTargets[firstTarget].inputs = std::move(inputs);
        }
    }
}

// Only a Sound can be stopped by the command batch which starts it. Any other
// playback has to be installed first, so its Stop follows as a step of its own.
static void PostponeStopsOfOwnPlayback(ImmediateActionPlan& plan) noexcept {
    auto& steps = plan.engine->actionStepPlanScratch;
    for (std::uint32_t index = 0; index < plan.stepCount; ++index) {
        auto& stop = steps[index];
        if (stop.deferred || stop.suppressed ||
            stop.step->opcode != harken::ActionOpcodeV1::Stop ||
            stop.step->target.kind == harken::ActionTargetKindV1::Sound ||
            ActionStopTimingIsLocal(*stop.step)) continue;
        for (std::uint32_t earlier = 0; earlier < index; ++earlier) {
            const auto& play = steps[earlier];
            if (play.suppressed ||
                play.step->opcode != harken::ActionOpcodeV1::Play ||
                play.step->target.kind != stop.step->target.kind ||
                play.step->target.stableId != stop.step->target.stableId) continue;
            stop.deferred = true;
            --plan.stopCount;
            ++plan.deferredCount;
            break;
        }
    }
}

// The caller can release a hot source as soon as Post returns. Keep its
// generation pinned until the normal reservation has taken ownership.
static VnResult PrepareExpandedActionMedia(ImmediateActionPlan& plan) noexcept try {
    auto& engine = *plan.engine;
    auto& steps = engine.actionStepPlanScratch;
    if (plan.materializingDeferred || plan.stepCount < 2) {
        // A delayed Post selects Stop targets when its child expands.
        // Its own media preparation already runs on the timeline.
        PostponeStopsOfOwnPlayback(plan);
        for (std::uint32_t i = 0; i < plan.stepCount; ++i) {
            if (steps[i].step->opcode != harken::ActionOpcodeV1::Stop) continue;
            CapturePendingMediaStops(plan);
            break;
        }
        return VN_OK;
    }
    const auto audible = [](const auto& row) {
        return row.step && row.step->opcode == harken::ActionOpcodeV1::Play &&
            !row.suppressed;
    };
    using Key = std::pair<std::uint32_t, std::uint64_t>;
    std::map<Key, std::vector<std::uint32_t>> cold;
    bool hasStop = false;
    for (std::uint32_t i = 0; i < plan.stepCount; ++i) {
        auto& row = steps[i];
        hasStop |= row.step && row.step->opcode == harken::ActionOpcodeV1::Stop;
        if (!audible(row)) continue;
        const auto& owner = engine.actionFiringPlanScratch[row.firingIndex].owner;
        if (row.step->target.kind != harken::ActionTargetKindV1::Sound) {
            bool pending = false;
            const auto status = ClassifyCompositeMedia(plan, owner, row.step->target, pending);
            if (status != VN_OK) return status;
            if (pending) cold.try_emplace(Key{row.firingIndex, row.deferredFrame});
            continue;
        }
        std::shared_ptr<const harken::PackMediaRange> pin;
        if (NeedsAsyncSoundOpen(plan, owner, row, pin)) {
            cold.try_emplace(Key{row.firingIndex, row.deferredFrame});
        } else if (pin && !row.deferred) {
            if (!plan.hotLease) plan.hotLease = std::move(pin);
            else plan.additionalHotLeases.push_back(std::move(pin));
        }
    }
    // Every deferred step carries the dependencies of its entire firing.
    // Staggered starts may still share a target with another action.
    if (plan.firingCount == 1 && (!cold.empty() || plan.deferredCount > 0)) {
        bool pure = true;
        for (std::uint32_t i = 0; i < plan.stepCount; ++i) {
            const auto& row = steps[i];
            if (row.suppressed) continue;
            if (row.firingIndex != 0 || !row.step || row.step->opcode != harken::ActionOpcodeV1::Play ||
                row.step->target.kind != harken::ActionTargetKindV1::Sound) {
                pure = false;
                break;
            }
        }
        if (pure) {
            auto sounds = std::make_shared<std::vector<VnObjectId>>();
            sounds->reserve(plan.stepCount);
            for (std::uint32_t i = 0; i < plan.stepCount; ++i) {
                if (!steps[i].suppressed) sounds->push_back(steps[i].step->target.stableId);
            }
            std::sort(sounds->begin(), sounds->end());
            sounds->erase(std::unique(sounds->begin(), sounds->end()), sounds->end());
            plan.independentSounds = std::move(sounds);
        }
    }
    if (cold.empty()) {
        PostponeStopsOfOwnPlayback(plan);
        if (hasStop) CapturePendingMediaStops(plan);
        return VN_OK;
    }

    // A fixed sibling at another frame retains its own deadline. Members
    // sharing a firing and boundary reserve and publish as one group.
    for (std::uint32_t i = 0; i < plan.stepCount; ++i) {
        const auto& row = steps[i];
        if (!audible(row)) continue;
        auto found = cold.find({row.firingIndex, row.deferredFrame});
        if (found != cold.end()) found->second.push_back(i);
    }
    for (const auto& [key, members] : cold) {
        std::shared_ptr<harken::DeferredSoundGroup> group;
        if (members.size() > 1) {
            // A composite can resolve to zero, one or several real voices.
            // Deferred probability draws have not yet established a voice requirement.
            const auto minimum = std::count_if(members.begin(), members.end(), [&](auto i) {
                const auto& row = steps[i];
                return row.step->target.kind == harken::ActionTargetKindV1::Sound &&
                    (!row.deferred || row.step->playSkipPercent == 0);
            });
            if (static_cast<std::size_t>(minimum) > engine.voices.Capacity()) return VN_NO_VOICE;
            group = std::make_shared<harken::DeferredSoundGroup>();
            group->reserve(members.size());
        }
        for (const auto i : members) {
            auto& row = steps[i];
            if (!row.deferred) {
                row.deferred = true;
                row.pendingMediaEntry = true;
                --plan.playCount;
                ++plan.deferredCount;
            }
            if (group) {
                row.deferredSoundGroup = static_cast<std::uint32_t>(plan.soundGroups.size());
                row.deferredSoundFollower = i != members.front();
                group->push_back({*row.step, row.executionOrdinal});
            }
        }
        if (group) plan.soundGroups.push_back(std::move(group));
    }
    PostponeStopsOfOwnPlayback(plan);
    if (hasStop) CapturePendingMediaStops(plan);
    return VN_OK;
} catch (const std::bad_alloc&) {
    harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
    return VN_OUT_OF_MEMORY;
}

bool ActionDelayedFrameIsFar(const harken::Engine& engine,
                             std::uint64_t delayedFrame) noexcept {
    return delayedFrame != 0 &&
           delayedFrame >= engine.timelinePool.WindowEndFrame();
}

std::uint64_t ActionImmediateStartFrame(const harken::Engine& engine) noexcept {
    const std::uint64_t cutoff = engine.timelinePool.PublishCutoffFrame();
    const std::uint64_t quantum = engine.config.blockFrames;
    const std::uint64_t leadQuanta =
        std::max<std::uint64_t>(1u, engine.timelinePool.PublishLeadQuanta());
    const std::uint64_t lead =
        quantum == 0 || leadQuanta > UINT64_MAX / quantum
            ? UINT64_MAX
            : leadQuanta * quantum;
    const std::uint64_t observed = engine.mixer.BlocksRendered() >
                                           UINT64_MAX / std::max<std::uint64_t>(1u, quantum)
        ? UINT64_MAX
        : engine.mixer.BlocksRendered() * quantum;
    return std::max(cutoff, SaturatingAddFrames(observed, lead));
}

// One transaction cannot hold a long fade. An ordinary Stop command begins it once its first frame is due.
static std::uint64_t StopLeadFrames(const harken::Engine& engine, std::uint64_t begin, std::uint64_t silence) noexcept {
    return silence - begin > engine.timelinePool.MaxTransactionSpanFrames() ? silence - begin : 0;
}

bool ActionStopWaits(const harken::Engine& engine, const harken::EngineActionStepPlanRow& stop,
                     std::uint64_t silence) noexcept {
    const auto begin = std::max(stop.quantizeBaseFrame, silence - std::min<std::uint64_t>(silence, stop.fadeFrames));
    return begin > ActionImmediateStartFrame(engine) &&
        (ActionDelayedFrameIsFar(engine, silence) || StopLeadFrames(engine, begin, silence) != 0);
}

static void ReclaimIdleStartPages(harken::Engine& engine, std::uint64_t needFrame) noexcept {
    if (engine.runtimeTransportResetActive || engine.timelineStartScratch.retryCleanup.active ||
        engine.timelinePlanner.HasDeferredMaintenance() ||
        engine.actionDeferredRecords.LiveCount() || engine.actionDeferredRecords.PreparedCount() ||
        engine.playableInstances.LiveCount() || engine.activeImmediateEntryAttemptCount ||
        engine.timelineArms.LiveCount() || engine.ledger.AvailableEntryCount() != engine.ledger.Capacity())
        return;
    for (const auto& row : engine.playableServices)
        if (row.phase != harken::EnginePlayableStartPhase::Free) return;
    for (const auto& attempt : engine.actionPlayStorage) {
        if (attempt.phase != harken::EngineFrontierAttemptPhase::Free ||
            attempt.ordinaryDeferredRollback.active || attempt.deferredContainerOwner.active) return;
    }

    // A device burst can put the start beyond the normal silent lead.
    // Only recycle completed pages, leaving earlier starts writable.
    auto& pool = engine.timelinePool;
    const auto block = pool.QuantumFrames();
    const auto missing = needFrame / block - pool.WindowEndFrame() / block + 1;
    const auto start = pool.WindowStartQuantum();
    const auto limit = std::min({pool.ConsumerFrontier().load(std::memory_order_acquire),
        pool.PublishCutoffFrame() / block, engine.mixer.BlocksRendered()});
    if (missing > pool.PageCount() || limit <= start || missing > limit - start) return;

    for (auto remaining = missing; remaining && pool.WindowEndFrame() <= needFrame; --remaining) {
        if (!engine.timelinePlanner.ReclaimConsumedQuantum()) break;
    }
    if (!pool.Valid()) {
        engine.RequireRecreation(pool.TerminalGenerationExhausted()
            ? VN_RUNTIME_FAULT_GENERATION_EXHAUSTED : VN_RUNTIME_FAULT_INTERNAL_STATE);
    }
}

bool EnsurePlayableTimelineWindowAtFrame(harken::Engine& engine,
    std::uint64_t needFrame, std::uint64_t* admittedFrame,
    bool actionRecheck, bool allowIdleReclaim) noexcept {
    auto& pool = engine.timelinePool;
    if (!pool.Valid() || engine.config.blockFrames == 0 ||
        pool.QuantumFrames() != engine.config.blockFrames) return false;
    const auto epoch = pool.Epoch();
    if (pool.WindowEndFrame() <= needFrame) {
        ReclaimSilentStartOccupancy(engine);
        if (allowIdleReclaim && pool.Valid() && pool.Epoch() == epoch &&
            pool.QuantumFrames() == engine.config.blockFrames &&
            pool.WindowEndFrame() <= needFrame && pool.WindowEndFrame() > ActionImmediateStartFrame(engine))
            ReclaimIdleStartPages(engine, needFrame);
    }
    const auto validWindow = [&] {
        return pool.Valid() && engine.config.blockFrames != 0 &&
            pool.QuantumFrames() == engine.config.blockFrames &&
            pool.Epoch() == epoch && pool.WindowEndFrame() > needFrame;
    };
    if (!validWindow()) return false;
    const auto target = needFrame / engine.config.blockFrames;
    const auto canReach = [&](std::uint64_t frontier, std::uint64_t rendered) {
        return harken::detail::ActionConsumerCanReachImmediateQuantum(
            target, pool.PublishedEmptyPrefixEnd(frontier, rendered), rendered, pool.PageCount(),
            engine.mixer.EffectiveCurrentSliceCapacity(), pool.MaxCurrentSlicesPerQuantum(),
            pool.PreparedCurrentSliceRowCount());
    };
    const auto frontier = pool.ConsumerFrontier().load(std::memory_order_acquire);
    const auto rendered = engine.mixer.BlocksRendered();
    if (!canReach(frontier, rendered)) return false;
    for (auto page = frontier; page < rendered; ++page) {
        if (pool.PageStamp(page) != page) return false;
    }
#if defined(HARKEN_TEST_CORE_INJECTION) && !defined(HARKEN_RT_QUALIFICATION)
    if (actionRecheck && engine.actionAdmissionRecheckHookForTest != nullptr)
        engine.actionAdmissionRecheckHookForTest(engine, engine.actionAdmissionRecheckContextForTest);
#else
    (void)actionRecheck;
#endif
    // Do not count an in-flight block or a newly unscanned debt interval as
    // guaranteed progress. The original target stays fixed across this read.
    const auto freshFrontier = pool.ConsumerFrontier().load(std::memory_order_acquire);
    const auto freshRendered = engine.mixer.BlocksRendered();
    if (!validWindow() || freshFrontier < frontier || freshRendered < rendered ||
        (freshRendered != rendered && freshFrontier < freshRendered)) return false;
    if (!canReach(freshFrontier, freshRendered)) return false;
    *admittedFrame = needFrame;
    return true;
}

bool EnsureImmediatePlayableTimelineWindow(harken::Engine& engine,
    std::uint64_t* admittedFrame, bool actionRecheck) noexcept {
    return EnsurePlayableTimelineWindowAtFrame(
        engine, ActionImmediateStartFrame(engine), admittedFrame,
        actionRecheck);
}

bool CheckedAddFrames(std::uint64_t left, std::uint64_t right,
                      std::uint64_t* out) noexcept {
    if (out == nullptr || left > UINT64_MAX - right) {
        return false;
    }
    *out = left + right;
    return true;
}

bool ComputeStopFadeWindows(
    std::uint64_t silenceFrame, std::uint32_t fadeFrames,
    std::uint64_t delayedFrame, std::uint64_t frontier,
    std::uint64_t* fadeStart, std::uint32_t* effectiveFade) noexcept {
    if (fadeStart == nullptr || effectiveFade == nullptr) {
        return false;
    }
    const std::uint64_t rawFadeStart =
        silenceFrame >= fadeFrames ? silenceFrame - fadeFrames : 0;
    const std::uint64_t nominal =
        std::max(delayedFrame, rawFadeStart);
    *fadeStart = std::max(nominal, frontier);
    if (*fadeStart > silenceFrame) {
        return false;
    }
    *effectiveFade = static_cast<std::uint32_t>(silenceFrame - *fadeStart);
    return true;
}

bool ActionStopMatchesRow(
    const ImmediateActionPlan& plan,
    const harken::EngineActionStepPlanRow& planned,
    const harken::EnginePlayableServiceRow& row,
    harken::PlayableKindV1 definitionKind) noexcept {
    return !((row.phase == harken::EnginePlayableStartPhase::Free &&
              !row.actionPrepared) ||
             row.Invocation().actionFiring == 0 ||
             row.Invocation().invocationEmitter != plan.emitter ||
             row.root.kind != definitionKind ||
             row.root.stableId != planned.step->target.stableId ||
             row.root.expectedProgramSemanticFingerprint !=
                 planned.step->target.expectedProgramSemanticFingerprint ||
             (row.actionPrepared &&
              row.Invocation().actionExecutionOrdinal >= planned.executionOrdinal) ||
             (row.controlLifecycle !=
                  harken::PlayableControlLifecycle::Preparing &&
              row.controlLifecycle !=
                  harken::PlayableControlLifecycle::Active) ||
             plan.engine->playableInstances.HasCancellationClaim(
                 row.rootInstance));
}

const harken::SegmentScheduleProgramViewV1* FindSegmentScheduleForStop(
    const harken::Engine& engine, VnObjectId stableId) noexcept {
    const harken::ContainerWorldInstallViewV1 world =
        engine.variables.CurrentWorldInstallView();
    for (std::uint32_t index = 0; index < world.segmentScheduleCount; ++index) {
        if (world.segmentSchedules[index].rootDefinition.stableId == stableId) {
            return &world.segmentSchedules[index];
        }
    }
    return nullptr;
}

void FillStopLeafExitMarker(const harken::Engine& engine,
                         const harken::EnginePlayableServiceRow& row,
                         harken::ResamplerAdvanceState* advance) noexcept {
    if (advance == nullptr || advance->hasExitMarker) {
        return;
    }
    harken::EngineTimelineVoiceInstallIdentity installation{};
    if (engine.CaptureTimelineVoiceInstallIdentity(row.renderHandle, &installation)) {
        advance->hasExitMarker = installation.hasExitMarker;
        advance->exitMarkerSourceFrame = installation.exitMarkerSourceFrame;
        return;
    }
    const std::uint32_t slot = static_cast<std::uint32_t>(row.renderHandle);
    if (row.renderHandle != 0 && slot < engine.voicePlayFacts.size() &&
        engine.voicePlayFacts[slot].valid &&
        engine.voicePlayFacts[slot].hasExitMarker) {
        advance->hasExitMarker = true;
        advance->exitMarkerSourceFrame =
            engine.voicePlayFacts[slot].exitMarkerSourceFrame;
        return;
    }
    const VnObjectId segmentId =
        row.root.kind == harken::PlayableKindV1::Segment ? row.root.stableId : VnObjectId{};
    if (segmentId == VnObjectId{}) {
        return;
    }
    const harken::SegmentScheduleProgramViewV1* segment =
        FindSegmentScheduleForStop(engine, segmentId);
    if (segment == nullptr) {
        return;
    }
    harken::TempoSegment tempo{};
    harken::ClockKernel clock{};
    harken::MarkerIndex markerIndex{};
    if (!ActionQuantizeClockFromSegment(
            *segment, static_cast<std::int64_t>(engine.config.mixRate.SampleRate()),
            &tempo, &clock, &markerIndex)) {
        return;
    }
    const harken::MarkerLookup exit = markerIndex.ExitMarker();
    if (!exit.present || exit.frame.value < 0) {
        return;
    }
    const std::uint64_t markerOutput =
        static_cast<std::uint64_t>(exit.frame.value);
    const double ratio = advance->currentRatio > 0.0 ? advance->currentRatio : 1.0;
    const double sourceDelta =
        static_cast<double>(markerOutput) * ratio +
        static_cast<double>(advance->sourceStartFrame);
    if (!std::isfinite(sourceDelta) || sourceDelta < 0.0 ||
        sourceDelta >= static_cast<double>(UINT64_MAX)) {
        return;
    }
    advance->hasExitMarker = true;
    advance->exitMarkerSourceFrame = static_cast<std::uint64_t>(sourceDelta);
}

VnResult ResolveStopLeafSilence(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    const harken::EngineActionStepPlanRow& planned,
    std::uint64_t delayedFrame, std::uint32_t fadeFrames,
    std::uint64_t* outSilence, bool* outMissing) noexcept {
    if (outSilence == nullptr || outMissing == nullptr ||
        planned.step == nullptr) {
        return VN_CAPABILITY_UNAVAILABLE;
    }
    *outMissing = false;
    *outSilence = 0;
    const auto timing = planned.step->quantizeTiming;
    const std::uint64_t delayBase =
        ActionQuantizeBaseFrame(engine, delayedFrame);
    if (timing == harken::ActionQuantizeTimingV1::Immediate) {
        return CheckedAddFrames(delayBase, fadeFrames, outSilence)
            ? VN_OK : VN_CAPABILITY_UNAVAILABLE;
    }
    if (!ActionStopTimingIsLocal(*planned.step)) {
        *outSilence = planned.deferredFrame != 0 ? planned.deferredFrame
                                                 : delayBase;
        return *outSilence != UINT64_MAX ? VN_OK : VN_CAPABILITY_UNAVAILABLE;
    }
    harken::ResamplerAdvanceState advance{};
    const bool queueProgress = row.HasFeatureArrays() &&
        row.QueuePayload().queueCurrentOccurrence.generation != 0;
    if (!queueProgress) {
        const RetainedTimelineVoiceInstallBorrow install{engine, row};
        if (install.Status() != VN_OK) return VN_CAPABILITY_UNAVAILABLE;
        if (install.Input().facts->streamed) {
            // Local stream boundaries retain the existing ifSilent policy.
            *outMissing = true;
            return VN_OK;
        }
    }
    if (!queueProgress && !row.actionPrepared &&
        !OrdinaryStartIsUnpublished(engine, row)) {
        // Accepted commands do not move this captured boundary. Cover commands
        // already consumed, including Seek applied before block-end publication.
        const auto consumedCut = engine.commands.ConsumedCount();
        harken::SourceCursorMirror::Row cursor{};
        harken::SourceCursorMirror::Publication publication{};
        if (!engine.sourceCursors.CaptureRow(
                static_cast<std::uint32_t>(row.renderHandle), &cursor, &publication) ||
            publication.consumedCommands < consumedCut) return VN_BACKPRESSURE;
        if (!cursor.active || cursor.renderGeneration !=
                static_cast<std::uint32_t>(row.renderHandle >> 32u)) {
            if (engine.voices.IsAlive(row.renderHandle)) return VN_BACKPRESSURE;
            *outMissing = true;
            return VN_OK;
        }
        if (!cursor.exactTimingValid) return VN_CAPABILITY_UNAVAILABLE;
        harken::EngineTimelineVoiceInstallIdentity installation{};
        if (!engine.CaptureTimelineVoiceInstallIdentity(row.renderHandle, &installation))
            return VN_BACKPRESSURE;
        const auto& progress = cursor.progress;
        advance.pcmFrameCount = installation.sourceFrameCount;
        advance.loopStartFrame = installation.loopStartFrame;
        advance.loopEndFrame = installation.loopEndFrame;
        advance.sourceStartFrame = progress.sourceStartFrame;
        advance.sourcePhase = progress.sourcePhase;
        advance.currentRatio = progress.currentRatio;
        advance.targetRatio = progress.targetRatio;
        advance.rampStep = progress.rampStep;
        advance.rampRemaining = progress.rampRemaining;
        SetResamplerConsumedPosition(&advance, progress.sourceStartFrame,
            progress.activationLoopsRemaining,
            progress.sourceReadFrame > harken::kResampleHistoryPad
                ? progress.sourceReadFrame - harken::kResampleHistoryPad : 0);
        advance.loopInfinite = cursor.loopInfinite;
        advance.hasExitMarker = cursor.hasExitMarker;
        advance.exitMarkerSourceFrame = installation.exitMarkerSourceFrame;
        advance.absoluteStartFrame = publication.outputFrame;
        if (cursor.awaitingStart) {
            if (!harken::Engine::SameOriginalSingleArm(installation.startArm, row.arm) ||
                installation.rootInstance != row.rootInstance) return VN_BACKPRESSURE;
            harken::TimelineArmObservation observation{};
            if (!engine.timelineArms.Observe(row.arm, &observation) ||
                observation.state != harken::ArmState::Published ||
                observation.startedBlockSequence != 0) return VN_BACKPRESSURE;
            advance.absoluteStartFrame = installation.onsetFrame;
        }
    } else {
        harken::EngineTimelineVoiceInstallIdentity installation{};
        const bool installed = engine.CaptureTimelineVoiceInstallIdentity(row.renderHandle, &installation);
        const auto sound = row.leaf.stableId != VnObjectId{} ? row.leaf.stableId : row.root.stableId;
        harken::PCMView media;
        const auto& lease = row.Invocation().packLease;
        if (lease.leaseToken != 0) {
            if (engine.packs.LookupExactClosure(lease.resourceClosureToken, sound, engine.registry, &media) != VN_OK)
                return VN_CAPABILITY_UNAVAILABLE;
        } else media = engine.registry.Lookup(sound);
        if ((!installed && (media.frames == 0 || media.sampleRate == 0)) ||
            engine.config.mixRate.SampleRate() == 0) {
            *outMissing = true;
            return VN_OK;
        }
        const RetainedTimelineVoiceInstallBorrow install{engine, row};
        if (install.Status() != VN_OK) return VN_CAPABILITY_UNAVAILABLE;
        const auto& voice = *install.Input().facts;
        advance.sourceIntegerFrame = voice.sourceStartFrame;
        advance.sourceStartFrame = voice.sourceStartFrame;
        advance.sourcePhase = voice.sourcePhase;
        advance.pcmFrameCount = media.frames;
        advance.loopStartFrame = media.loop.startFrame;
        advance.loopEndFrame = media.LoopEndFrame();
        advance.loopsRemaining = voice.loopCount;
        advance.loopInfinite = voice.loopCount == 0;
        advance.absoluteStartFrame =
            row.startFrame != 0 ? row.startFrame : delayBase;
        const std::uint32_t slot =
            static_cast<std::uint32_t>(row.renderHandle);
        if (row.renderHandle != 0 && slot < engine.voicePlayFacts.size() &&
            engine.voicePlayFacts[slot].valid &&
            engine.voicePlayFacts[slot].loopEndFrame >
                engine.voicePlayFacts[slot].loopStartFrame) {
            const auto& facts = engine.voicePlayFacts[slot];
            advance.loopStartFrame = facts.loopStartFrame;
            advance.loopEndFrame = facts.loopEndFrame;
            if (facts.sourceFrameCount != 0) {
                advance.pcmFrameCount = facts.sourceFrameCount;
            }
        }
        double ratio = voice.pitchRatio > 0.0f ? voice.pitchRatio : 1.0;
        ratio *= static_cast<double>(media.sampleRate) /
                 static_cast<double>(engine.config.mixRate.SampleRate());
        advance.currentRatio = ratio;
        advance.targetRatio = ratio;
        if (voice.sourceOutputOffsetFrames != 0 && !installed) return VN_BACKPRESSURE;
        if (installed) {
            advance.pcmFrameCount = installation.sourceFrameCount;
            advance.loopStartFrame = installation.loopStartFrame;
            advance.loopEndFrame = installation.loopEndFrame;
            advance.hasExitMarker = installation.hasExitMarker;
            advance.exitMarkerSourceFrame = installation.exitMarkerSourceFrame;
            advance.sourceIntegerFrame = installation.sourceStartFrame;
            advance.sourceStartFrame = installation.sourceStartFrame;
            advance.sourcePhase = installation.sourcePhase;
            advance.loopsRemaining = installation.sourceLoopCount;
            advance.loopInfinite = installation.sourceLoopCount == 0;
            advance.currentRatio = installation.initialSourceRatio;
            advance.targetRatio = installation.initialSourceRatio;
        }
        const auto activationLoops = advance.loopsRemaining;
        if (row.HasFeatureArrays() && row.QueuePayload().queueCurrentOccurrence.generation != 0) {
            const harken::CompletionProgressRow* progress =
                engine.timelineOccurrences.CompletionProgressOf(
                    row.QueuePayload().queueCurrentOccurrence);
            harken::CompletionProgressSnapshot snapshot{};
            if (progress == nullptr ||
                !harken::CaptureCompletionProgress(*progress, &snapshot) ||
                snapshot.occurrence.generation !=
                    row.QueuePayload().queueCurrentOccurrence.generation) {
                *outMissing = true;
                return VN_OK;
            }
            // Binding creates an identity-only snapshot. Legacy's actual read head
            // starts at the history pad, including a callback with zero output.
            // Until that state arrives, retain the frozen initial playback facts.
            if (snapshot.resamplerSourceFrame >= harken::kResampleHistoryPad) {
                advance.sourcePhase = {snapshot.resamplerPhaseHigh, snapshot.resamplerPhaseLow};
                if (std::isfinite(snapshot.currentRatio) &&
                    snapshot.currentRatio > 0.0) {
                    advance.currentRatio = snapshot.currentRatio;
                    advance.targetRatio = snapshot.targetRatio;
                    advance.rampStep = snapshot.rampStep;
                    advance.rampRemaining = snapshot.rampRemaining;
                }
                advance.loopInfinite = snapshot.loopInfinite != 0;
                if (snapshot.loopEndFrame > snapshot.loopStartFrame) {
                    advance.loopStartFrame = snapshot.loopStartFrame;
                    advance.loopEndFrame = snapshot.loopEndFrame;
                }
                harken::SetResamplerConsumedPosition(&advance, advance.sourceStartFrame, activationLoops,
                    snapshot.resamplerSourceFrame > harken::kResampleHistoryPad
                        ? snapshot.resamplerSourceFrame - harken::kResampleHistoryPad : 0);
                advance.logicalOutputFramesProduced =
                    snapshot.logicalOutputFramesProduced;
                advance.hasExitMarker = snapshot.hasExitMarker != 0;
            }
        }
    }
    FillStopLeafExitMarker(engine, row, &advance);
    harken::ResamplerBoundaryKind kind =
        harken::ResamplerBoundaryKind::NaturalEnd;
    if (timing == harken::ActionQuantizeTimingV1::CurrentLoopEnd) {
        kind = harken::ResamplerBoundaryKind::CurrentLoopEnd;
    } else if (timing == harken::ActionQuantizeTimingV1::ExitMarker) {
        kind = harken::ResamplerBoundaryKind::ExitMarker;
    }
    harken::ResamplerBoundaryResult resolved{};
    if (!harken::ResolveResamplerBoundary(advance, kind, delayedFrame,
                                         &resolved)) {
        return VN_CAPABILITY_UNAVAILABLE;
    }
    if (!resolved.available) {
        *outMissing = true;
        return VN_OK;
    }
    *outSilence = resolved.outputFrame;
    return VN_OK;
}

std::uint64_t ActionQuantizeBaseFrame(const harken::Engine& engine,
                                      std::uint64_t delayedFrame) noexcept {
    return delayedFrame != 0 ? delayedFrame
                             : ActionImmediateStartFrame(engine);
}

bool ActionQuantizeOpcodeSupported(
    harken::ActionOpcodeV1 opcode) noexcept {
    return opcode == harken::ActionOpcodeV1::Play ||
           opcode == harken::ActionOpcodeV1::Stop ||
           opcode == harken::ActionOpcodeV1::PostAction;
}

bool ActionStopTimingIsLocal(
    const harken::ActionStepProgramViewV1& step) noexcept {
    return step.quantizeTiming == harken::ActionQuantizeTimingV1::NaturalEnd ||
           step.quantizeTiming == harken::ActionQuantizeTimingV1::CurrentLoopEnd ||
           (step.quantizeTiming == harken::ActionQuantizeTimingV1::ExitMarker &&
            step.quantizeReference.stableId == VnObjectId{});
}

void SettleHeldPendingImmediateStopIntent(
    harken::Engine& engine, harken::ActionDeferredRecordToken token,
    const harken::ActionDeferredRecord& record, VnResult result,
    harken::ActionTerminalReason reason) noexcept {
    harken::DeferredIntentToken poolToken{};
    if (!engine.actionFirings.SettleDeferredStopLeaf(
            record.firing, record.stepIndex, false, result, reason) ||
        engine.actionDeferredRecords.RequestCancel(token) !=
            harken::ActionDeferredCancelOwnership::Canceller ||
        !engine.actionDeferredRecords.PoolToken(token, &poolToken) ||
        !engine.timelineDeferred.Cancel(poolToken)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return;
    }
    engine.MarkOriginalDeferredHeldCancellation(token);
    if (!harken::ReleaseActionDeferredTargetLease(engine, token, record) ||
        !engine.actionDeferredRecords.FinalizeHeld(token)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return;
    }
    engine.ForgetFinalizedOriginalDeferredPack(token);
    if (!engine.actionFirings.ReleaseDeferred(record.firing))
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
}

void RebasePendingImmediateStopIntent(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    harken::ActionDeferredRecordToken token,
    const harken::ActionDeferredRecord& record) noexcept {
    const auto settle = [&](VnResult result,
                            harken::ActionTerminalReason reason) noexcept {
        SettleHeldPendingImmediateStopIntent(
            engine, token, record, result, reason);
    };

    if (!engine.playableInstances.ValidateStamp(
            row.rootInstance, record.rootScheduleEpoch)) {
        settle(VN_UNKNOWN_ID, harken::ActionTerminalReason::TargetGone);
        return;
    }
    harken::EngineActionStepPlanRow planned{};
    planned.step = &record.step;
    planned.deferredFrame = record.authoredExecutionFrame;
    planned.quantizeBaseFrame = record.authoredQuantizeBaseFrame;
    std::uint32_t fadeFrames = 0;
    std::uint64_t silence = 0;
    bool missing = false;
    if (!ResolveImmediateActionStopFadeFrames(
            record.step.fade, engine.config.mixRate.SampleRate(), &fadeFrames)) {
        settle(VN_CAPABILITY_UNAVAILABLE,
               harken::ActionTerminalReason::CapabilityUnavailable);
        return;
    }
    const auto resolved = ResolveStopLeafSilence(
        engine, row, planned, record.authoredExecutionFrame, fadeFrames,
        &silence, &missing);
    if (resolved == VN_BACKPRESSURE) return;
    if (resolved != VN_OK) {
        settle(resolved, harken::ActionTerminalReason::CapabilityUnavailable);
        return;
    }
    if (missing) {
        if (record.step.ifSilent == harken::ActionIfSilentV1::Drop) {
            settle(VN_OK, harken::ActionTerminalReason::None);
            return;
        }
        silence = ActionQuantizeBaseFrame(
            engine, record.authoredExecutionFrame);
    }
    std::uint64_t fadeStart = 0;
    std::uint32_t effectiveFade = 0;
    if (!ComputeStopFadeWindows(
            silence, fadeFrames, record.authoredQuantizeBaseFrame,
            engine.timelinePool.PublishCutoffFrame(), &fadeStart,
            &effectiveFade)) {
        settle(VN_BACKPRESSURE,
               harken::ActionTerminalReason::Deadline);
        return;
    }
    if (!engine.actionDeferredRecords.RebaseHeldPendingStop(
            token, &engine.timelineDeferred, fadeStart, silence, StopLeadFrames(engine, fadeStart, silence)))
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
}

void ServicePendingImmediateStopIntents(
    harken::Engine& engine) noexcept {
    if (engine.actionDeferredRecords.LiveCount() == 0) return;
    for (std::uint32_t slot = 0;
         slot < engine.actionDeferredRecords.Capacity(); ++slot) {
        harken::ActionDeferredRecordToken token{};
        harken::ActionDeferredRecord record{};
        harken::ActionDeferredRecordState state{};
        if (!engine.actionDeferredRecords.CaptureAt(
                slot, &token, &record, &state) ||
            state != harken::ActionDeferredRecordState::Held ||
            !record.waitingForImmediateEntry ||
            engine.OriginalDeferredHeldCancellationPending(token)) continue;
        const bool cancelled =
            !engine.playableInstances.ValidateStamp(
                record.rootPlayable, record.rootScheduleEpoch) ||
            engine.playableInstances.HasCancellationClaim(
                record.rootPlayable);
        if (cancelled) {
            SettleHeldPendingImmediateStopIntent(
                engine, token, record, VN_UNKNOWN_ID,
                harken::ActionTerminalReason::TargetGone);
            continue;
        }
        std::uint32_t cursor = 0;
        while (const auto* row = engine.NextOccupiedPlayableService(&cursor)) {
            if (row->rootInstance != record.rootPlayable || !row->InvocationValid() ||
                row->phase == harken::EnginePlayableStartPhase::Free ||
                row->phase == harken::EnginePlayableStartPhase::PendingImmediateEntry)
                continue;
            RebasePendingImmediateStopIntent(engine, *row, token, record);
            break;
        }
    }
}

void RebasePendingImmediateStopIntents(
    harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept {
    for (std::uint32_t slot = 0;
         slot < engine.actionDeferredRecords.Capacity(); ++slot) {
        harken::ActionDeferredRecordToken token{};
        harken::ActionDeferredRecord record{};
        harken::ActionDeferredRecordState state{};
        if (!engine.actionDeferredRecords.CaptureAt(
                slot, &token, &record, &state) ||
            state != harken::ActionDeferredRecordState::Held ||
            !record.waitingForImmediateEntry ||
            engine.OriginalDeferredHeldCancellationPending(token) ||
            record.rootPlayable != row.rootInstance) continue;

        RebasePendingImmediateStopIntent(engine, row, token, record);
    }
}

bool ActionQuantizeTimingSupported(
    harken::ActionOpcodeV1 opcode,
    harken::ActionQuantizeTimingV1 timing) noexcept {
    const auto value = static_cast<std::uint32_t>(timing);
    if (opcode == harken::ActionOpcodeV1::Stop) {
        return value <=
               static_cast<std::uint32_t>(
                   harken::ActionQuantizeTimingV1::ExitMarker);
    }
    return value <=
           static_cast<std::uint32_t>(harken::ActionQuantizeTimingV1::NextMarker);
}

bool ActionQuantizeBoundaryType(
    harken::ActionQuantizeTimingV1 timing,
    harken::BoundaryType* outType) noexcept {
    if (outType == nullptr) {
        return false;
    }
    switch (timing) {
    case harken::ActionQuantizeTimingV1::NextBeat:
        *outType = harken::BoundaryType::Beat;
        return true;
    case harken::ActionQuantizeTimingV1::NextBar:
        *outType = harken::BoundaryType::Bar;
        return true;
    case harken::ActionQuantizeTimingV1::NextMarker:
        *outType = harken::BoundaryType::Marker;
        return true;
    default:
        return false;
    }
}

bool ActionQuantizeReferenceKind(
    harken::ActionTargetKindV1 kind,
    harken::PlayableKindV1* outKind) noexcept {
    if (outKind == nullptr) {
        return false;
    }
    switch (kind) {
    case harken::ActionTargetKindV1::Sound:
        *outKind = harken::PlayableKindV1::Sound;
        return true;
    case harken::ActionTargetKindV1::Container:
        *outKind = harken::PlayableKindV1::Container;
        return true;
    case harken::ActionTargetKindV1::Track:
        *outKind = harken::PlayableKindV1::Track;
        return true;
    case harken::ActionTargetKindV1::Segment:
        *outKind = harken::PlayableKindV1::Segment;
        return true;
    default:
        return false;
    }
}

bool ActionQuantizeReferenceBetter(
    const harken::EnginePlayableServiceRow& candidate,
    const harken::EnginePlayableServiceRow& current) noexcept {
    if (candidate.ticket != current.ticket) {
        return candidate.ticket > current.ticket;
    }
    if (candidate.Invocation().actionExecutionOrdinal != current.Invocation().actionExecutionOrdinal) {
        return candidate.Invocation().actionExecutionOrdinal > current.Invocation().actionExecutionOrdinal;
    }
    return candidate.rootInstance > current.rootInstance;
}

bool ActionQuantizeReferenceUsable(
    const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row,
    harken::PlayableKindV1 expectedKind,
    const harken::ActionObjectRefV1& reference) noexcept {
    if (row.phase == harken::EnginePlayableStartPhase::Free ||
        row.rootInstance == 0 ||
        row.root.kind != expectedKind ||
        row.root.stableId != reference.stableId ||
        row.root.expectedProgramSemanticFingerprint !=
            reference.expectedProgramSemanticFingerprint) {
        return false;
    }
    if (row.controlLifecycle != harken::PlayableControlLifecycle::Preparing &&
        row.controlLifecycle != harken::PlayableControlLifecycle::Active) {
        return false;
    }
    const auto view = engine.playableInstances.Classify(row.rootInstance);
    if (!view.live ||
        (view.lifecycle != harken::PlayableLifecycle::Active &&
         view.lifecycle != harken::PlayableLifecycle::LogicalComplete)) {
        return false;
    }
    harken::PlayableRootMetadata metadata{};
    if (!engine.playableInstances.CaptureRootMetadata(row.rootInstance,
                                                      &metadata)) {
        return false;
    }
    return metadata.definitionStableId == reference.stableId &&
           metadata.programSemanticFingerprint ==
               reference.expectedProgramSemanticFingerprint;
}

const harken::EnginePlayableServiceRow* SelectActionQuantizeReference(
    const harken::Engine& engine, harken::PlayableKindV1 expectedKind,
    const harken::ActionObjectRefV1& reference) noexcept {
    const harken::EnginePlayableServiceRow* selected = nullptr;
    for (const harken::EnginePlayableServiceRow& row : engine.playableServices) {
        if (!ActionQuantizeReferenceUsable(engine, row, expectedKind,
                                           reference)) {
            continue;
        }
        if (selected == nullptr ||
            ActionQuantizeReferenceBetter(row, *selected)) {
            selected = &row;
        }
    }
    return selected;
}

bool ActionQuantizeClockFromSegment(
    const harken::SegmentScheduleProgramViewV1& segment, std::int64_t sampleRate,
    harken::TempoSegment* outTempo, harken::ClockKernel* outClock,
    harken::MarkerIndex* outIndex) noexcept try {
    if (outTempo == nullptr || outClock == nullptr || outIndex == nullptr ||
        sampleRate <= 0 || harken::memguard::IsAudioTagged() ||
        (segment.markerCount != 0 && segment.markers == nullptr)) {
        return false;
    }
    harken::SegmentTimeType timeType = harken::SegmentTimeType::Absolute;
    if (segment.timeKind == harken::ScheduleTimeKindV1::MusicalTicks) {
        timeType = harken::SegmentTimeType::Musical;
        outTempo->startTick = harken::MusicalTick{0};
        outTempo->microsPerQuarter = segment.microsPerQuarter;
    } else if (segment.timeKind == harken::ScheduleTimeKindV1::AbsoluteNanoseconds) {
        outTempo->startTick = harken::MusicalTick{0};
        outTempo->microsPerQuarter = INT64_C(60000000000);
    } else {
        return false;
    }
    if (!outClock->Reset(sampleRate, outTempo, 1)) {
        return false;
    }
    harken::MeterSignature meter{
        static_cast<std::int32_t>(segment.meterNumerator),
        static_cast<std::int32_t>(segment.meterDenominator)};
    std::vector<harken::MarkerPoint> markers(segment.markerCount);
    for (std::uint32_t index = 0; index < segment.markerCount; ++index) {
        const auto& authored = segment.markers[index];
        markers[index].id = authored.stableMarkerId;
        markers[index].kind = authored.markerKind == 1 ? harken::MarkerKind::Exit
                                                 : harken::MarkerKind::Custom;
        markers[index].position = authored.position;
    }
    return outIndex->Reset(timeType, outClock, meter, markers.data(),
                           segment.markerCount,
                           std::max<std::size_t>(1, segment.markerCount));
} catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
    return false;
}

bool ResolveActionQuantizeBoundaryFrame(
    const harken::Engine& engine, const harken::ActionStepProgramViewV1& step,
    std::uint64_t delayedFrame, std::uint64_t* outFrame,
    bool* outMissing) noexcept {
    if (outFrame == nullptr || outMissing == nullptr) {
        return false;
    }
    *outMissing = false;
    *outFrame = delayedFrame;
    if (step.quantizeTiming == harken::ActionQuantizeTimingV1::Immediate) {
        return true;
    }
    if (!ActionQuantizeOpcodeSupported(step.opcode) ||
        !ActionQuantizeTimingSupported(step.opcode, step.quantizeTiming)) {
        return false;
    }
    const bool exitMarker =
        step.quantizeTiming == harken::ActionQuantizeTimingV1::ExitMarker;
    harken::BoundaryType boundaryType{};
    if (!exitMarker &&
        !ActionQuantizeBoundaryType(step.quantizeTiming, &boundaryType)) {
        return false;
    }
    harken::PlayableKindV1 expectedKind{};
    if (step.quantizeReference.stableId == VnObjectId{} ||
        !ActionQuantizeReferenceKind(step.quantizeReference.kind,
                                     &expectedKind)) {
        *outMissing = true;
        return true;
    }
    const harken::EnginePlayableServiceRow* selected =
        SelectActionQuantizeReference(engine, expectedKind,
                                      step.quantizeReference);
    if (selected == nullptr) {
        *outMissing = true;
        return true;
    }
    harken::SegmentProgramHandleV1 segment{};
    if (selected->root.kind == harken::PlayableKindV1::Segment) {
        if (selected->scheduleAggregate && selected->scheduleAggregate->musicTree) {
            const auto boundary = MusicSegmentBoundary(*selected, engine.config.mixRate.SampleRate(),
                                                       step.quantizeTiming, delayedFrame);
            if (boundary) *outFrame = *boundary;
            else *outMissing = true;
            return true;
        }
        if (selected->Invocation().packLease.leaseToken != 0) {
            segment = FindSegmentSchedule(selected->Invocation().packPlaybackView,
                                      selected->root);
        } else {
            const harken::PlayableWorldViewV1 world =
                engine.variables.CurrentPlayableWorld();
            segment = FindSegmentSchedule(world, selected->root);
        }
    }
    if (segment == nullptr) {
        *outMissing = true;
        return true;
    }
    harken::TempoSegment tempo{};
    harken::ClockKernel clock;
    harken::MarkerIndex markerIndex;
    if (!ActionQuantizeClockFromSegment(
            *segment, static_cast<std::int64_t>(
                        engine.config.mixRate.SampleRate()),
            &tempo, &clock, &markerIndex)) {
        *outMissing = true;
        return true;
    }
    const std::uint64_t entry = selected->startFrame;
    std::int64_t fromPosition = 0;
    if (delayedFrame > entry) {
        const std::uint64_t delta = delayedFrame - entry;
        if (delta > static_cast<std::uint64_t>(INT64_MAX)) {
            *outMissing = true;
            return true;
        }
        fromPosition = segment->timeKind == harken::ScheduleTimeKindV1::MusicalTicks
                           ? clock.FrameToTick(harken::SampleFrame{
                                 static_cast<std::int64_t>(delta)})
                                 .value
                           : clock.FrameToTime(harken::SampleFrame{
                                 static_cast<std::int64_t>(delta)})
                                 .value;
    } else if (delayedFrame < entry) {
        const std::uint64_t delta = entry - delayedFrame;
        if (delta > static_cast<std::uint64_t>(INT64_MAX)) {
            *outMissing = true;
            return true;
        }
        const std::int64_t relative = -static_cast<std::int64_t>(delta);
        fromPosition = segment->timeKind == harken::ScheduleTimeKindV1::MusicalTicks
                           ? clock.FrameToTick(harken::SampleFrame{relative}).value
                           : clock.FrameToTime(harken::SampleFrame{relative}).value;
    }
    std::int64_t relativeFrame = -1;
    if (exitMarker) {
        const harken::MarkerLookup exit = markerIndex.ExitMarker();
        if (!exit.present || exit.position <= fromPosition) {
            *outMissing = true;
            return true;
        }
        relativeFrame = exit.frame.value;
    } else {
        const harken::BoundaryCandidate next =
            markerIndex.NextBoundary(fromPosition, boundaryType);
        if (!next.hasCandidate) {
            *outMissing = true;
            return true;
        }
        relativeFrame = next.frame.value;
    }
    if (relativeFrame < 0) {
        *outMissing = true;
        return true;
    }
    const std::uint64_t relative =
        static_cast<std::uint64_t>(relativeFrame);
    *outFrame = SaturatingAddFrames(entry, relative);
    return *outFrame != UINT64_MAX;
}

bool ResolveActionQuantizeExecutionFrame(
    ImmediateActionPlan& plan, harken::EngineActionStepPlanRow& planned,
    std::uint64_t delayedFrame) noexcept {
    if (planned.step == nullptr) {
        plan.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    const auto& step = *planned.step;
    const std::uint64_t baseFrame =
        ActionQuantizeBaseFrame(*plan.engine, delayedFrame);
    planned.quantizeBaseFrame = baseFrame;
    if (!ActionQuantizeOpcodeSupported(step.opcode) ||
        step.quantizeTiming == harken::ActionQuantizeTimingV1::Immediate ||
        (step.opcode == harken::ActionOpcodeV1::Stop &&
         ActionStopTimingIsLocal(step))) {
        planned.deferredFrame = delayedFrame;
        return true;
    }
    std::uint64_t resolved = baseFrame;
    bool missing = false;
    if (!ResolveActionQuantizeBoundaryFrame(*plan.engine, step, baseFrame,
                                            &resolved, &missing)) {
        plan.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    if (missing) {
        if (step.ifSilent == harken::ActionIfSilentV1::Drop) {
            planned.suppressed = true;
            planned.deferredFrame = delayedFrame;
            return true;
        }
        if (step.ifSilent != harken::ActionIfSilentV1::Immediate) {
            plan.result = VN_CAPABILITY_UNAVAILABLE;
            return false;
        }
        planned.deferredFrame = delayedFrame;
        return true;
    }
    planned.deferredFrame = resolved;
    return true;
}

bool ActionCooldownFrames(const harken::AuthoredTimeRationalV1& authored,
                          std::uint32_t sampleRate,
                          std::uint64_t* outFrames) noexcept {
    if (outFrames == nullptr || sampleRate == 0 || authored.numerator < 0 ||
        authored.denominator <= 0 ||
        authored.domain != harken::AuthoredTimeDomainV1::AbsoluteNanoseconds) {
        return false;
    }
    if (authored.denominator != 1) return false;
    return ResolveActionDelayFrames(authored, sampleRate, outFrames);
}

harken::ActionDefinitionOwnerStamp CooldownOwner(
    const harken::ActionFiringOwnerStamp& owner) noexcept {
    harken::ActionDefinitionOwnerStamp result{};
    if (owner.kind == harken::ActionFiringOwnerKind::DirectWorld) {
        result.kind = harken::ActionDefinitionOwnerKind::World;
        result.revision = owner.worldGeneration;
    } else {
        result.kind = harken::ActionDefinitionOwnerKind::Pack;
        result.stableId = owner.pack.packStableId;
        result.revision = owner.pack.contentRevision;
        result.slotGeneration = owner.pack.slotGeneration;
        result.partitionRevision = owner.pack.partitionRevision;
    }
    return result;
}

bool PrepareActionCooldown(ImmediateActionPlan& plan,
                           harken::EngineActionStepPlanRow& planned,
                           const harken::ActionFiringOwnerStamp& owner) noexcept {
    if (planned.step == nullptr ||
        (planned.step->opcode != harken::ActionOpcodeV1::Play &&
         planned.step->opcode != harken::ActionOpcodeV1::Stop &&
         planned.step->opcode != harken::ActionOpcodeV1::PostAction) ||
        planned.step->cooldown.numerator == 0) {
        return true;
    }
    std::uint64_t durationFrames = 0;
    if (!ActionCooldownFrames(planned.step->cooldown,
                              plan.engine->config.mixRate.SampleRate(),
                              &durationFrames) ||
        durationFrames == 0) {
        plan.result = VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    const std::uint64_t block = plan.engine->config.blockFrames;
    const std::uint64_t blocks = plan.engine->mixer.BlocksRendered();
    const std::uint64_t observed = blocks > UINT64_MAX / block
                                       ? UINT64_MAX
                                       : blocks * block;
    if (observed == UINT64_MAX || durationFrames > UINT64_MAX - observed) {
        plan.result = VN_RUNTIME_RECREATE_REQUIRED;
        return false;
    }
    harken::ActionCooldownKey key{};
    key.owner = CooldownOwner(owner);
    key.actionStableId = plan.engine->actionFiringPlanScratch[
                              planned.firingIndex].action->actionStableId;
    key.programSemanticFingerprint =
        plan.engine->actionFiringPlanScratch[planned.firingIndex]
            .action->programSemanticFingerprint;
    key.authoredEventIndex = planned.step->authoredEventIndex;
    key.scope = planned.step->cooldownScope;
    key.emitter = key.scope == harken::ActionCooldownScopeV1::PerEmitter
                      ? plan.emitter
                      : 0;
    const auto prepared = plan.engine->actionCooldowns.Prepare(
        key, observed, observed + durationFrames);
    if (prepared.status == harken::ActionCooldownPrepareStatus::Suppressed) {
        planned.suppressed = true;
        return true;
    }
    if (prepared.status != harken::ActionCooldownPrepareStatus::Prepared) {
        plan.result = prepared.status == harken::ActionCooldownPrepareStatus::Capacity
                          ? VN_OUT_OF_MEMORY
                          : VN_CAPABILITY_UNAVAILABLE;
        return false;
    }
    planned.cooldownToken = prepared.token;
    ++plan.cooldownCount;
    return true;
}

bool AbandonPreparedActionCooldowns(ImmediateActionPlan& plan) noexcept {
    if (plan.engine == nullptr ||
        plan.stepCount > plan.engine->actionStepPlanScratch.size()) {
        return false;
    }
    bool abandoned = true;
    for (std::uint32_t index = 0; index < plan.stepCount; ++index) {
        auto& token = plan.engine->actionStepPlanScratch[index].cooldownToken;
        if (token.Valid() && !plan.engine->actionCooldowns.Abandon(&token)) {
            abandoned = false;
        }
    }
    return abandoned;
}

std::uint64_t DeriveImmediateActionPlayCallerSeed(
    const ImmediateActionPlan& plan,
    std::uint32_t executionOrdinal) noexcept {
    static constexpr char kDomain[] =
        "HARKEN-ACTION-PLAY-OCCURRENCE-V1";
    harken::MediaContentRevisionHasherV1 hash(kDomain, sizeof(kDomain));
    hash.AddU64(plan.callerSeed);
    hash.AddObjectId(plan.rootActionStableId);
    hash.AddU64(plan.rootActionProgramSemanticFingerprint);
    hash.AddU32(executionOrdinal);
    harken::SplitMix64 stream(hash.Finish());
    return stream.Next();
}

harken::LogicCommitSequence ActionPlanCommitSequence(
    const ImmediateActionPlan& plan,
    harken::LogicCommitSequence currentSequence) noexcept {
    return plan.materializationSequence != 0
               ? plan.materializationSequence
               : currentSequence + 1u;
}

bool SkipActionPlay(const ImmediateActionPlan& plan, std::uint32_t executionOrdinal,
                    std::uint32_t skipPercent) noexcept {
    if (skipPercent == 0) return false;
    if (skipPercent == 100u) return true;

    // Address a single draw by occurrence. Retrying a reservation cannot
    // reroll it or consume a choice from the target container.
    static constexpr char kDomain[] = "HARKEN-ACTION-PLAY-PROBABILITY-V1";
    harken::MediaContentRevisionHasherV1 hash(kDomain, sizeof(kDomain));
    hash.AddU64(plan.engine->config.randomSeed);
    hash.AddU64(plan.callerSeed);
    hash.AddObjectId(plan.rootActionStableId);
    hash.AddU64(plan.materializingDeferred ? plan.materializationSequence : plan.postDrawSequence);
    hash.AddU32(executionOrdinal);
    harken::SplitMix64 stream(hash.Finish());
    return stream.Bounded(100u) < skipPercent;
}

harken::LogicCommitSequence ResolveInitialActionPreparationSequence(ImmediateActionPlan& plan,
    const harken::EngineActionStepPlanRow& planned, VnObjectId targetStableId) noexcept {
    if (plan.engine == nullptr || planned.firingIndex >= plan.firingCount) return 0;
    auto& engine = *plan.engine;
    harken::LogicCommitSequence ticket = 0;
    if (engine.logicCommits.IsOriginalPreparedIssueFor(plan.originalSingleIssue)) {
        ticket = plan.originalSingleIssue.Sequence();
    } else if (engine.actionFirings.IsPreparedChildActive(plan.deferredChildIdentity)) {
        ticket = plan.deferredChildIdentity.Sequence();
    } else if (plan.materializingDeferred) {
        harken::ActionDeferredRecord record{};
        harken::ActionFiringSnapshot firing{};
        harken::DeferredIntentToken pool{};
        harken::ActionDeferredPairState pair{};
        if (!engine.actionDeferredRecords.Capture(plan.deferredRecordToken, &record) ||
            !engine.actionDeferredRecords.PoolToken(plan.deferredRecordToken, &pool) ||
            !engine.actionDeferredRecords.InspectPair(engine.timelineDeferred, pool, plan.deferredRecordToken, &pair) ||
            pair.recordToken.generation != plan.deferredRecordToken.generation ||
            pair.poolToken.generation != pool.generation ||
            pair.recordState != harken::ActionDeferredRecordState::Claimed ||
            pair.poolState != harken::DeferredIntentEntryState::Claimed ||
            record.firing != engine.actionFiringPlanScratch[planned.firingIndex].handle ||
            record.emitter != plan.emitter ||
            record.intendedBoundaryFrame != planned.deferredFrame ||
            record.callerSeed != plan.callerSeed || record.rootActionStableId != plan.rootActionStableId ||
            record.rootActionProgramSemanticFingerprint != plan.rootActionProgramSemanticFingerprint ||
            record.step.opcode != harken::ActionOpcodeV1::Play ||
            (record.soundGroup
                ? std::none_of(record.soundGroup->begin(), record.soundGroup->end(), [&](const auto& member) {
                    return member.executionOrdinal == planned.executionOrdinal && &member.step == planned.step &&
                        member.step.target.stableId == targetStableId;
                })
                : (record.executionOrdinal != planned.executionOrdinal || record.step.target.stableId != targetStableId)) ||
            !engine.actionFirings.Capture(record.firing, &firing) ||
            firing.state != harken::ActionFiringState::Active ||
            firing.cancellationEpoch != record.ownerCancellationEpoch || !harken::ActionDeferredOwnerCurrent(engine, record) ||
            firing.acceptedLogicSequence != plan.materializationSequence) return 0;
        ticket = firing.acceptedLogicSequence;
    }
    return ticket;
}

bool BindInitialActionSelectionContext(ImmediateActionPlan& plan,
    const harken::EngineActionStepPlanRow& planned, harken::EngineActionPlayScratch& scratch,
    const harken::PlayableRefV1& root, harken::WorldGeneration world,
    std::uint64_t fingerprint) noexcept {
    if (plan.engine == nullptr || scratch.storage.generation == 0 ||
        scratch.storage.initialSelection.attemptGeneration != 0 || planned.firingIndex >= plan.firingCount)
        return false;
    const auto ticket = ResolveInitialActionPreparationSequence(plan, planned, root.stableId);
    std::uint32_t eventBegin = 0;
    if (ticket == 0 || world == 0 || fingerprint == 0 ||
        !harken::EngineActionPlayStorage::InitialSelectionContext::EventBegin(planned.executionOrdinal, &eventBegin))
        return false;
    auto& context = scratch.storage.initialSelection;
    context.identity = {world, fingerprint, root.stableId,
        DeriveImmediateActionPlayCallerSeed(plan, planned.executionOrdinal), ticket, ticket,
        plan.emitter == 0 ? UINT32_MAX : static_cast<std::uint32_t>(plan.emitter),
        static_cast<std::uint32_t>(plan.emitter >> 32), eventBegin, harken::kSelectionPathNodeCapacity};
    context.attemptGeneration = scratch.storage.generation;
    context.executeFrame = planned.deferredFrame;
    if (plan.nativeFixedSelection || plan.nativeMusicSelection)
        context.preparation.mode = harken::EngineSelectionPreparationMode::PendingInitial;
    if (plan.nativeMusicSelection) {
        context.identity.eventCount = 1;
        context.identity.operationIndexed = true;
        context.identity.perOperationFrames = true;
        scratch.storage.musicSelection.enabled = true;
        scratch.storage.selectionProducer = {plan.engine->actionPlayStorage.IndexOf(scratch.storage), scratch.storage.generation};
    }
    return true;
}

harken::ActionFiringStepResult MakeImmediateActionStepResult(
    const ImmediateActionPlan& plan,
    const harken::EngineActionStepPlanRow& planned,
    harken::ActionStepState state) noexcept {
    const auto& authored = *planned.step;
    const auto& firing =
        plan.engine->actionFiringPlanScratch[planned.firingIndex];
    harken::ActionFiringStepResult result{};
#if HARKEN_ENGINE_DEV
    result.monitorExecutionOnCommit = !planned.deferred &&
        !planned.suppressed;
#endif
    result.state = state;
    result.result = VN_OK;
    result.opcode = static_cast<std::uint32_t>(authored.opcode);
    result.ownerActionId = firing.action->actionStableId;
    result.targetStableId = authored.target.stableId;
    result.authoredEventIndex = authored.authoredEventIndex;
    result.executionOrdinal = planned.executionOrdinal;
    result.depth = planned.depth;
    result.targetKind = static_cast<std::uint32_t>(authored.target.kind);
    if (planned.childFiringIndex != UINT32_MAX) {
        result.childFiring =
            plan.engine->actionFiringPlanScratch[planned.childFiringIndex]
                .handle;
    }
    return result;
}

harken::ActionFiringStepResult MakeDeferredActionStepResult(
    const ImmediateActionPlan& plan,
    const harken::EngineActionStepPlanRow& planned) noexcept {
    harken::ActionFiringStepResult result = MakeImmediateActionStepResult(
        plan, planned, harken::ActionStepState::AwaitingMaterialization);
    result.result = VN_OK;
    result.childFiring = 0;
    return result;
}

bool ExpandImmediateAction(ImmediateActionPlan* plan,
                           const harken::ActionProgramHandleV1& action,
                           const harken::ActionFiringOwnerStamp& owner,
                           bool ownerLeaseHeld,
                           std::uint32_t parentIndex,
                           std::uint32_t depth,
                           std::uint32_t* outFiringIndex,
                           harken::EngineOriginalPackIdentityLease* original,
                           std::uint64_t baseFrame,
                           std::uint32_t firstOrdinal) noexcept {
    if (plan == nullptr || plan->engine == nullptr || action == nullptr ||
        !owner.Valid() || outFiringIndex == nullptr || depth == 0 ||
        depth > plan->engine->config.maxTriggerDepth ||
        plan->firingCount >=
            plan->engine->actionFiringPlanScratch.size()) {
        if (plan != nullptr) {
            plan->result = VN_CAPABILITY_UNAVAILABLE;
        }
        return false;
    }
    for (std::uint32_t ancestor = parentIndex; ancestor != UINT32_MAX;
         ancestor =
             plan->engine->actionFiringPlanScratch[ancestor].parentIndex) {
        if (plan->engine->actionFiringPlanScratch[ancestor]
                .action->actionStableId == action->actionStableId) {
            plan->result = VN_BAD_CURRENT_WORLD;
            return false;
        }
    }

    auto& firing = plan->engine->actionFiringPlanScratch[plan->firingCount];
    if (firing.originalPackLease.Valid() ||
        (original != nullptr && !plan->engine->OriginalPackIdentityLeaseMatches(*original, owner.pack))) {
        plan->engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        plan->result = VN_RUNTIME_RECREATE_REQUIRED;
        return false;
    }
    const std::uint32_t firingIndex = plan->firingCount++;
    firing = {};
    if (original != nullptr) firing.originalPackLease = std::move(*original);
    firing.action = action;
    firing.owner = owner;
    firing.ownerLeaseHeld = ownerLeaseHeld || firing.originalPackLease.Valid();
    firing.parentIndex = parentIndex;
    firing.depth = depth;
    if (parentIndex == UINT32_MAX && !plan->materializingDeferred) {
        plan->rootActionStableId = action->actionStableId;
        plan->rootActionProgramSemanticFingerprint =
            action->programSemanticFingerprint;
    }
    *outFiringIndex = firingIndex;

    // Keep authored positions stable across page windows and suppression.
    // Scratch storage remains dense even when an entire subtree is skipped.
    if (action->expandedStepOccurrenceCount > UINT32_MAX - firstOrdinal) {
        plan->result = VN_BAD_CURRENT_WORLD;
        return false;
    }
    auto nextOrdinal = firstOrdinal;
    for (std::uint32_t index = 0; index < action->stepCount; ++index) {
        if (plan->stepCount >= plan->engine->actionStepPlanScratch.size()) {
            plan->result = VN_CAPABILITY_UNAVAILABLE;
            return false;
        }
        const std::uint32_t stepIndex = plan->stepCount++;
        auto& step = plan->engine->actionStepPlanScratch[stepIndex];
        step = {};
        step.step = &action->steps[index];
        step.firingIndex = firingIndex;
        step.executionOrdinal = nextOrdinal++;
        step.depth = depth;
        if (step.step->opcode == harken::ActionOpcodeV1::SetVariable) {
            if (step.step->scope == harken::ActionScopeV1::Emitter &&
                plan->emitter == 0) {
                plan->result = VN_INVALID_ARG;
                return false;
            }
            if (step.step->scope != harken::ActionScopeV1::Global &&
                step.step->scope != harken::ActionScopeV1::Emitter) {
                plan->result = VN_CAPABILITY_UNAVAILABLE;
                return false;
            }
            if (!ResolveActionDelayedFrame(*plan, step.step->delay,
                                            &step.deferredFrame, baseFrame)) {
                plan->result = VN_CAPABILITY_UNAVAILABLE;
                return false;
            }
            step.deferred = ActionDelayedFrameIsFar(*plan->engine,
                                                    step.deferredFrame);
            if (step.deferred) {
                ++plan->deferredCount;
            } else {
                ++plan->variableWriteCount;
            }
            continue;
        }
        std::uint64_t delayedFrame = 0;
        if (!ResolveActionDelayedFrame(*plan, step.step->delay,
                                       &delayedFrame, baseFrame)) {
            plan->result = VN_CAPABILITY_UNAVAILABLE;
            return false;
        }
        if (step.step->opcode == harken::ActionOpcodeV1::Reset) {
            if (step.step->target.kind !=
                harken::ActionTargetKindV1::Container) {
                plan->result = VN_BAD_CURRENT_WORLD;
                return false;
            }
            const auto music = MusicResetKey(*plan->engine, owner.pack, *step.step, plan->emitter);
            if (music == VN_OK) {
                step.deferredFrame = delayedFrame;
                step.deferred = ActionDelayedFrameIsFar(*plan->engine, delayedFrame);
                if (step.deferred) ++plan->deferredCount;
                else ++plan->musicResetCount;
                continue;
            }
            if (music != VN_UNKNOWN_ID) {
                plan->result = music;
                return false;
            }
            step.container = FindCanonicalContainerProgram(
                *plan->engine, step.step->target.stableId);
            if (step.container == nullptr) {
                plan->result = VN_UNKNOWN_ID;
                return false;
            }
            if (step.container->programSemanticFingerprint !=
                step.step->target.expectedProgramSemanticFingerprint) {
                plan->result = VN_BAD_CURRENT_WORLD;
                return false;
            }
            if (step.step->scope == harken::ActionScopeV1::Emitter &&
                plan->emitter == 0) {
                plan->result = VN_INVALID_ARG;
                return false;
            }
            if (step.step->scope != harken::ActionScopeV1::Global &&
                step.step->scope != harken::ActionScopeV1::Emitter) {
                plan->result = VN_BAD_CURRENT_WORLD;
                return false;
            }
            if ((step.container->mode ==
                     harken::ContainerModeV1::RandomQueue ||
                 step.container->mode ==
                     harken::ContainerModeV1::SequenceQueue) &&
                step.step->scope != harken::ActionScopeV1::Emitter) {
                plan->result = VN_BAD_CURRENT_WORLD;
                return false;
            }
            if (step.container->mode != harken::ContainerModeV1::Random &&
                step.container->mode != harken::ContainerModeV1::Sequence &&
                step.container->mode !=
                    harken::ContainerModeV1::RandomQueue &&
                step.container->mode !=
                    harken::ContainerModeV1::SequenceQueue &&
                step.container->mode !=
                    harken::ContainerModeV1::VariableControl) {
                plan->result = VN_CAPABILITY_UNAVAILABLE;
                return false;
            }
            step.deferredFrame = delayedFrame;
            step.deferred = ActionDelayedFrameIsFar(*plan->engine, delayedFrame);
            if (step.deferred) {
                ++plan->deferredCount;
                continue;
            }
            if (step.container->mode == harken::ContainerModeV1::Random ||
                step.container->mode == harken::ContainerModeV1::Sequence) {
                ++plan->selectionResetCount;
            } else if (step.container->mode ==
                           harken::ContainerModeV1::RandomQueue ||
                       step.container->mode ==
                           harken::ContainerModeV1::SequenceQueue) {
                ++plan->queueResetCount;
            }
            continue;
        }
        if (step.step->opcode == harken::ActionOpcodeV1::Play) {
            if (step.step->ifSilent !=
                    harken::ActionIfSilentV1::Immediate &&
                step.step->ifSilent != harken::ActionIfSilentV1::Drop) {
                plan->result = VN_CAPABILITY_UNAVAILABLE;
                return false;
            }
            if (step.step->cooldownScope ==
                    harken::ActionCooldownScopeV1::PerEmitter &&
                plan->emitter == 0) {
                plan->result = VN_INVALID_ARG;
                return false;
            }
            if (!PrepareActionCooldown(*plan, step, owner)) {
                return false;
            }
            if (step.suppressed) {
                continue;
            }
            if (!ResolveActionQuantizeExecutionFrame(*plan, step,
                                                     delayedFrame)) {
                return false;
            }
            if (step.suppressed) {
                continue;
            }
            bool defer = ActionDelayedFrameIsFar(*plan->engine, step.deferredFrame);
            if (!defer && SkipActionPlay(*plan, step.executionOrdinal, step.step->playSkipPercent)) {
                step.suppressed = true;
                continue;
            }
            if (!defer && depth == 1 && action->stepCount == 1) {
                if (step.step->target.kind == harken::ActionTargetKindV1::Sound) {
                    defer = NeedsAsyncSoundOpen(*plan, owner, step, plan->hotLease);
                    step.pendingMediaEntry = defer;
                }
            }
            if (defer) {
                step.deferred = true;
                ++plan->deferredCount;
                continue;
            }
            ++plan->playCount;
            continue;
        }
        if (step.step->opcode == harken::ActionOpcodeV1::Stop) {
            harken::PlayableKindV1 definitionKind{};
            harken::PlayableKind instanceKind{};
            if (!ResolveImmediateActionPlayableKind(
                    step.step->target.kind, &definitionKind,
                    &instanceKind) ||
                !ResolveImmediateActionStopFadeFrames(
                    step.step->fade,
                    plan->engine->config.mixRate.SampleRate(),
                    &step.fadeFrames)) {
                plan->result = VN_CAPABILITY_UNAVAILABLE;
                return false;
            }
            if (step.step->ifSilent !=
                    harken::ActionIfSilentV1::Immediate &&
                step.step->ifSilent != harken::ActionIfSilentV1::Drop) {
                plan->result = VN_CAPABILITY_UNAVAILABLE;
                return false;
            }
            if (step.step->cooldownScope ==
                    harken::ActionCooldownScopeV1::PerEmitter &&
                plan->emitter == 0) {
                plan->result = VN_INVALID_ARG;
                return false;
            }
            if (!PrepareActionCooldown(*plan, step, owner)) {
                return false;
            }
            if (step.suppressed) {
                continue;
            }
            if (!ResolveActionQuantizeExecutionFrame(*plan, step,
                                                     delayedFrame)) {
                return false;
            }
            if (step.suppressed) {
                continue;
            }
            if (ActionStopTimingIsLocal(*step.step)) {
                harken::PlayableKindV1 stopKind{};
                harken::PlayableKind stopInstanceKind{};
                if (!ResolveImmediateActionPlayableKind(
                        step.step->target.kind, &stopKind,
                        &stopInstanceKind)) {
                    plan->result = VN_CAPABILITY_UNAVAILABLE;
                    return false;
                }
                std::uint32_t nearLeaves = 0;
                std::uint32_t farLeaves = 0;
                std::uint32_t pendingLeaves = 0;
                for (const harken::EnginePlayableServiceRow& row :
                     plan->engine->playableServices) {
                    if (!ActionStopMatchesRow(*plan, step, row, stopKind)) {
                        continue;
                    }
                    if (row.phase ==
                            harken::EnginePlayableStartPhase::PendingImmediateEntry) {
                        ++pendingLeaves;
                        continue;
                    }
                    std::uint64_t silence = 0;
                    bool missing = false;
                    const auto resolved = ResolveStopLeafSilence(
                        *plan->engine, row, step, delayedFrame,
                        step.fadeFrames, &silence, &missing);
                    if (resolved != VN_OK) {
                        plan->result = resolved;
                        return false;
                    }
                    if (missing) {
                        if (step.step->ifSilent ==
                            harken::ActionIfSilentV1::Drop) {
                            continue;
                        }
                        silence = ActionQuantizeBaseFrame(*plan->engine,
                                                          delayedFrame);
                    }
                    if (ActionStopWaits(*plan->engine, step, silence)) {
                        ++farLeaves;
                    } else {
                        ++nearLeaves;
                    }
                }
                step.stopHasFarLeaves = farLeaves != 0 || pendingLeaves != 0;
                if ((farLeaves != 0 || pendingLeaves != 0) && nearLeaves == 0) {
                    step.deferred = true;
                    ++plan->deferredCount;
                    continue;
                }
                if (farLeaves != 0 || pendingLeaves != 0) {
                    ++plan->deferredCount;
                }
                ++plan->stopCount;
                continue;
            }
            const auto end = step.deferredFrame != 0 ? step.deferredFrame : step.quantizeBaseFrame;
            if (ActionStopWaits(*plan->engine, step,
                    step.step->quantizeTiming == harken::ActionQuantizeTimingV1::Immediate
                        ? SaturatingAddFrames(end, step.fadeFrames) : end)) {
                step.deferred = true;
                ++plan->deferredCount;
                continue;
            }
            ++plan->stopCount;
            continue;
        }
        if (step.step->opcode != harken::ActionOpcodeV1::PostAction) {
            plan->result = VN_CAPABILITY_UNAVAILABLE;
            return false;
        }
        if (step.step->ifSilent !=
                harken::ActionIfSilentV1::Immediate &&
            step.step->ifSilent != harken::ActionIfSilentV1::Drop) {
            plan->result = VN_CAPABILITY_UNAVAILABLE;
            return false;
        }
        if (step.step->cooldownScope ==
                harken::ActionCooldownScopeV1::PerEmitter &&
            plan->emitter == 0) {
            plan->result = VN_INVALID_ARG;
            return false;
        }
        if (!PrepareActionCooldown(*plan, step, owner)) {
            return false;
        }
        if (!step.suppressed &&
            !ResolveActionQuantizeExecutionFrame(*plan, step, delayedFrame)) return false;
        if (step.suppressed || ActionDelayedFrameIsFar(*plan->engine, step.deferredFrame)) {
            const auto id = step.step->target.stableId;
            const auto* definition = [&]() -> const harken::ActionProgramViewV1* {
                if (owner.kind == harken::ActionFiringOwnerKind::Pack) {
                    harken::PackPlaybackView view{};
                    return plan->engine->packComposition.PlaybackViewAtLease(owner.pack, &view)
                        ? view.ResolveActionDefinition(id) : nullptr;
                }
                const auto action = FindCanonicalActionProgram(*plan->engine, id, plan->pinnedPublished);
                return action ? action.operator->() : nullptr;
            }();
            if (!definition || definition->programSemanticFingerprint !=
                    step.step->target.expectedProgramSemanticFingerprint ||
                definition->expandedStepOccurrenceCount > UINT32_MAX - nextOrdinal) {
                plan->result = VN_BAD_CURRENT_WORLD;
                return false;
            }
            nextOrdinal += definition->expandedStepOccurrenceCount;
            if (!step.suppressed) {
                step.deferred = true;
                ++plan->deferredCount;
            }
            continue;
        }
        harken::ActionProgramHandleV1 child{};
        harken::ActionFiringOwnerStamp childOwner = owner;
        bool childLeaseHeld = false;
        if (plan->engine->packComposition.Authority() ==
            harken::PackAuthorityMode::Pack) {
            harken::PackIdentityLookup found;
            const VnResult acquired =
                plan->AcquirePackLease(
                    step.step->target.stableId, harken::PackLeaseSlice::SharedActionAndDeferred,
                    &found, &plan->engine->originalActionFiringPreparation, owner.pack);
            if (acquired != VN_OK) {
                plan->result = acquired;
                return false;
            }
            child = plan->engine->packComposition.FindActionAtLease(
                found.lease, step.step->target.stableId);
            childOwner = harken::ActionFiringOwnerStamp::Pack(found.lease,
                plan->engine->packComposition.ProjectIdAtLease(found.lease));
            childLeaseHeld = true;
        } else {
            child = FindCanonicalActionProgram(
                *plan->engine, step.step->target.stableId,
                plan->pinnedPublished);
        }
        const auto releaseUnconsumedChildLease = [&]() noexcept {
            if (!childLeaseHeld) {
                return true;
            }
            const VnResult released = plan->engine->originalActionFiringPreparation.Valid()
                ? plan->engine->ReleaseOriginalPackIdentityLease(plan->engine->originalActionFiringPreparation)
                : plan->engine->ReleasePackIdentityLease(childOwner.pack);
            if (released == VN_OK) childLeaseHeld = false;
            else plan->engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            if (released != VN_OK) {
                plan->result = released;
                return false;
            }
            return true;
        };
        if (child == nullptr) {
            plan->result = VN_UNKNOWN_ID;
            (void)releaseUnconsumedChildLease();
            return false;
        }
        if (child->programSemanticFingerprint !=
            step.step->target.expectedProgramSemanticFingerprint) {
            plan->result = VN_BAD_CURRENT_WORLD;
            (void)releaseUnconsumedChildLease();
            return false;
        }
        if ((child->transitiveFeatureMask & ~15u) != 0) {
            plan->result = VN_CAPABILITY_UNAVAILABLE;
            (void)releaseUnconsumedChildLease();
            return false;
        }
        const std::uint32_t childFiringStart = plan->firingCount;
        const bool expanded = ExpandImmediateAction(
            plan, child, childOwner, childLeaseHeld, firingIndex,
            depth + 1u, &step.childFiringIndex,
            childLeaseHeld ? &plan->engine->originalActionFiringPreparation : nullptr,
            step.deferredFrame, nextOrdinal);
        if (expanded) nextOrdinal += child->expandedStepOccurrenceCount;
        if (plan->firingCount != childFiringStart) {
            childLeaseHeld = false;
        }
        if (!expanded) {
            (void)releaseUnconsumedChildLease();
            return false;
        }
    }
    // Capture once, after all siblings in this expansion are known.
    if (parentIndex != UINT32_MAX) return true;
    plan->result = PrepareExpandedActionMedia(*plan);
    return plan->result == VN_OK;
}

bool ReserveImmediateActionCooldown(void* opaque,
                                    std::uint32_t count) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    return plan != nullptr && plan->engine != nullptr &&
           count == plan->cooldownCount;
}

void ReleaseImmediateActionCooldown(void* opaque,
                                    std::uint32_t count) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->cooldownCount) {
        return;
    }
    if (!AbandonPreparedActionCooldowns(*plan)) {
        plan->engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    }
}

void CommitImmediateActionCooldown(
    void* opaque, std::uint32_t count,
    harken::LogicCommitSequence) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->cooldownCount) {
        return;
    }
    for (std::uint32_t index = 0; index < plan->stepCount; ++index) {
        auto& planned = plan->engine->actionStepPlanScratch[index];
        if (planned.cooldownToken.Valid() &&
            !plan->engine->actionCooldowns.Commit(
                &planned.cooldownToken)) {
            plan->engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
    }
}

VnResult ReleaseImmediateActionPlanOwnerLeases(
    ImmediateActionPlan& plan) noexcept {
    if (plan.engine == nullptr ||
        plan.firingCount > plan.engine->actionFiringPlanScratch.size()) {
        return VN_DEVICE_ERROR;
    }
    VnResult result = VN_OK;
    if (plan.engine->originalActionFiringPreparation.Valid()) {
        result = plan.engine->ReleaseOriginalPackIdentityLease(plan.engine->originalActionFiringPreparation);
        if (result != VN_OK) plan.engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    }
    for (std::uint32_t index = 0; index < plan.firingCount; ++index) {
        auto& row = plan.engine->actionFiringPlanScratch[index];
        if (row.originalPackLease.Valid()) {
            const auto released = plan.engine->ReleaseOriginalPackIdentityLease(row.originalPackLease);
            if (released == VN_OK) row.ownerLeaseHeld = false;
            else { plan.engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); if (result == VN_OK) result = released; }
            continue;
        }
        if (!row.ownerLeaseHeld) {
            continue;
        }
        const VnResult released = plan.engine->ReleasePackIdentityLease(row.owner.pack);
        if (released == VN_OK) row.ownerLeaseHeld = false;
        if (result == VN_OK && released != VN_OK) {
            result = released;
        }
    }
    return result;
}

void TransferImmediateActionPlanOwnerLeases(
    ImmediateActionPlan& plan) noexcept {
    for (std::uint32_t index = 0; index < plan.firingCount; ++index) {
        auto& firing = plan.engine->actionFiringPlanScratch[index];
        if (firing.originalPackLease.Valid()) plan.engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        else firing.ownerLeaseHeld = false;
    }
    if (plan.playCommitSucceeded) {
        for (std::uint32_t index = 0; index < plan.playCount; ++index) {
            auto* scratch = FindImmediateActionPlay(plan, index);
            if (scratch == nullptr || !TransferFrontierAttempt(*plan.engine, *scratch))
                plan.engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
    }
}

std::uint32_t CountActionOperations(const ImmediateActionPlan& plan,
    const harken::ActionStepProgramViewV1& step, harken::ActionOpcodeV1 opcode,
    std::uint32_t depth, std::uint32_t limit) noexcept {
    if (step.opcode == opcode) return 1;
    if (step.opcode != harken::ActionOpcodeV1::PostAction) return 0;
    const auto child = FindCanonicalActionProgram(
        *plan.engine, step.target.stableId, plan.pinnedPublished);
    // Unresolved descendants and long deferred chains retain the full allowance.
    // Storage accounting must not introduce a new Action acceptance restriction.
    if (child == nullptr || child->programSemanticFingerprint != step.target.expectedProgramSemanticFingerprint ||
        depth >= plan.engine->config.maxTriggerDepth ||
        (child->stepCount != 0 && child->steps == nullptr)) return limit;
    std::uint32_t count = 0;
    for (std::uint32_t index = 0; index < child->stepCount && count < limit; ++index)
        count += std::min(limit - count,
            CountActionOperations(plan, child->steps[index], opcode, depth + 1u, limit));
    return count;
}

bool ImmediateActionHasOnlyIndependentSounds(const ImmediateActionPlan& plan) noexcept {
    if (plan.engine == nullptr || plan.materializingDeferred || plan.deferredParentFiring != 0 ||
        plan.firingCount != 1 || plan.stepCount == 0 ||
        plan.engine->actionFiringPlanScratch[0].parentIndex != UINT32_MAX) return false;
    for (std::uint32_t index = 0; index < plan.stepCount; ++index) {
        const auto& planned = plan.engine->actionStepPlanScratch[index];
        if (planned.step == nullptr || planned.depth != 1 || planned.firingIndex != 0 ||
            planned.deferred || planned.deferredFrame != 0 ||
            planned.suppressed ||
            planned.step->opcode != harken::ActionOpcodeV1::Play ||
            planned.step->target.kind != harken::ActionTargetKindV1::Sound) return false;
    }
    return true;
}

bool ImmediateActionNeedsContainerState(const ImmediateActionPlan& plan) noexcept {
    // A cohort retry can replace every independent root in this transaction.
    // Larger or unresolved shapes retain the original complete preparation.
    return !ImmediateActionHasOnlyIndependentSounds(plan) ||
        plan.playCount > plan.engine->timelineStartScratch.starts.Capacity() ||
        plan.playCount > plan.engine->immediateActionLane.EventsPerAttempt();
}

bool ReserveImmediateActionFirings(void* opaque,
                                   std::uint32_t count) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->firingCount || count == 0) {
        return false;
    }
    auto& engine = *plan->engine;
    if (plan->deferredParentFiring == 0) {
        bool needsPlayableStorage = false;
        bool needsStopStorage = false;
        for (std::uint32_t index = 0; index < plan->stepCount; ++index) {
            const auto& planned = engine.actionStepPlanScratch[index];
            if (planned.step == nullptr || planned.suppressed) continue;
            needsPlayableStorage |= planned.step->opcode == harken::ActionOpcodeV1::Play ||
                planned.step->opcode == harken::ActionOpcodeV1::PostAction;
            if (!needsStopStorage && engine.authoredStopResources.size() < engine.authoredStopResources.Capacity())
                needsStopStorage = CountActionOperations(*plan, *planned.step,
                    harken::ActionOpcodeV1::Stop, planned.depth, 1) != 0;
        }
        const bool needsContainerState = ImmediateActionNeedsContainerState(*plan);
        // Deferred children and later successors reuse this backing without growth.
        if ((needsPlayableStorage && !engine.PreparePlayableStateStorage(needsContainerState, plan->playCount)) ||
            (needsStopStorage && !engine.authoredStopResources.ConstructThrough(engine.authoredStopResources.Capacity()))) {
            plan->result = VN_BACKPRESSURE;
            return false;
        }
    }
    bool hasImmediatePlay = false;
    bool hasRelativePlay = false;
    bool needsScheduleAck = false;
    bool relativeSchedule = false;
    std::uint64_t earliestPlay = UINT64_MAX;
    for (std::uint32_t stepIndex = 0; stepIndex < plan->stepCount; ++stepIndex) {
        const auto& planned = engine.actionStepPlanScratch[stepIndex];
        if (!planned.deferred && planned.step != nullptr &&
            planned.step->opcode == harken::ActionOpcodeV1::Play &&
            !planned.suppressed) {
            hasImmediatePlay = true;
            hasRelativePlay |= planned.deferredFrame == 0;
            relativeSchedule |= !planned.deferredFrame &&
                planned.step->target.kind != harken::ActionTargetKindV1::Sound;
            if (!planned.deferredFrame && !needsScheduleAck &&
                (!engine.controlUpdateQuanta || engine.controlUpdateQuanta >= engine.timelinePool.PublishLeadQuanta()))
                needsScheduleAck = NeedsRelativeScheduleAck(*plan, planned);
            earliestPlay = std::min(earliestPlay, planned.deferredFrame);
        }
    }
    if (hasImmediatePlay) {
        plan->admittedImmediateFrame = !hasRelativePlay
            ? earliestPlay : ActionImmediateStartFrame(engine);
        if (hasRelativePlay && plan->delayOriginFrame && plan->delayOriginFrame >= engine.timelinePool.PublishCutoffFrame() &&
            plan->delayOriginFrame / engine.config.blockFrames > engine.mixer.BlocksRendered())
            plan->admittedImmediateFrame = plan->delayOriginFrame;
        // A relative composite needs a control update after audio has armed
        // its sources. Keep a common anchor for all relative Play steps.
        if (needsScheduleAck) {
            const auto block = static_cast<std::uint64_t>(engine.config.blockFrames);
            const auto lead = static_cast<std::uint64_t>(engine.timelinePool.PublishLeadQuanta());
            const auto runway = engine.controlUpdateQuanta ? engine.controlUpdateQuanta + 1 : 2 * lead;
            const auto frame = SaturatingAddFrames(engine.mixer.BlocksRendered(), runway);
            if (!block || frame > UINT64_MAX / block) {
                plan->result = VN_BACKPRESSURE;
                return false;
            }
            plan->admittedImmediateFrame = std::max(plan->admittedImmediateFrame, frame * block);
        }
        const bool deviceSchedule = relativeSchedule && !plan->delayOriginFrame &&
            !engine.config.nullDevice && !engine.gameOutputStartup.Opening();
        if (deviceSchedule) {
            const auto earliest = engine.device.EarliestAcknowledgedStartQuantum();
            const auto block = engine.config.blockFrames;
            if (earliest <= UINT64_MAX / block)
                plan->admittedImmediateFrame = std::max(plan->admittedImmediateFrame, earliest * block);
        }
        plan->pageWindowAdmitted = hasRelativePlay
            ? EnsurePlayableTimelineWindowAtFrame(engine, plan->admittedImmediateFrame, &plan->admittedImmediateFrame,
                true, deviceSchedule && !engine.config.hostDevice && !plan->materializingDeferred && !plan->deferredCount)
            : engine.timelinePool.PublishCutoffFrame() <= earliestPlay &&
                EnsurePlayableTimelineWindowAtFrame(engine, earliestPlay, &plan->admittedImmediateFrame, true);
    }
    for (std::uint32_t index = 0; index < plan->firingCount; ++index) {
        auto& row = plan->engine->actionFiringPlanScratch[index];
        bool prepared = false;
        if (row.parentIndex == UINT32_MAX) {
            if (plan->deferredParentFiring != 0) {
                prepared = plan->engine->actionFirings.PrepareChild(
                    plan->deferredParentFiring, row.action->actionStableId,
                    row.owner, row.action->stepCount, &row.prepared);
            } else {
                prepared = plan->engine->actionFirings.PrepareRoot(
                    row.action->actionStableId, row.owner,
                    row.action->stepCount, &row.prepared, plan->playbackRequest, plan->emitterOrigin);
            }
        } else {
            prepared = plan->engine->actionFirings.PrepareChild(
                plan->engine->actionFiringPlanScratch[row.parentIndex]
                    .prepared,
                row.action->actionStableId, row.owner,
                row.action->stepCount, &row.prepared);
        }
        if (!prepared || !plan->engine->actionFirings.SetPreparedProgramFingerprint(
                row.prepared, row.action->programSemanticFingerprint)) {
            if (plan->engine->actionFiringPlanScratch[0].prepared.Valid()) {
                (void)plan->engine->actionFirings.Abandon(
                    &plan->engine->actionFiringPlanScratch[0].prepared);
            }
            plan->result = VN_NO_ACTION;
            return false;
        }
        row.handle = row.prepared.Handle();
    }
    std::uint32_t originalCount = plan->originalDeferredPostRecord.Valid() ? 1u : 0u;
    for (std::uint32_t index = 0; index < plan->firingCount; ++index)
        originalCount += plan->engine->actionFiringPlanScratch[index].originalPackLease.Valid() ? 1u : 0u;
    if (!plan->engine->PrepareActionFiringOwners(originalCount)) {
        (void)plan->engine->actionFirings.Abandon(&plan->engine->actionFiringPlanScratch[0].prepared);
        plan->result = VN_BACKPRESSURE;
        return false;
    }
    for (std::uint32_t index = 0; index < plan->stepCount; ++index) {
        const auto& planned = plan->engine->actionStepPlanScratch[index];
        const auto& firing =
            plan->engine->actionFiringPlanScratch[planned.firingIndex];
        const harken::ActionFiringStepResult result =
            planned.suppressed
                ? MakeImmediateActionStepResult(
                      *plan, planned, harken::ActionStepState::Suppressed)
                : planned.deferred
                ? MakeDeferredActionStepResult(*plan, planned)
                : MakeImmediateActionStepResult(
                      *plan, planned, harken::ActionStepState::Succeeded);
        if (!plan->engine->actionFirings.SetPreparedStep(
                firing.prepared, planned.step->authoredEventIndex, result)) {
            (void)plan->engine->actionFirings.Abandon(
                &plan->engine->actionFiringPlanScratch[0].prepared);
            plan->result = VN_DEVICE_ERROR;
            return false;
        }
    }
    plan->rootHandle =
        plan->engine->actionFiringPlanScratch[0].prepared.Handle();
    if (plan->deferredParentFiring != 0) {
        if (!plan->engine->actionFirings.CapturePreparedChildIdentity(
                plan->engine->actionFiringPlanScratch[0].prepared,
                plan->deferredOwnerCancellationEpoch, &plan->deferredChildIdentity)) {
            (void)plan->engine->actionFirings.Abandon(
                &plan->engine->actionFiringPlanScratch[0].prepared);
            plan->result = VN_STALE_HANDLE;
            return false;
        }
    } else if (!plan->originalSingleIssue.Valid() &&
        plan->engine->logicCommits.PrepareIssue(&plan->originalSingleIssue) !=
            harken::LogicCommitCoordinator::IssueStatus::Issued) {
        (void)plan->engine->actionFirings.Abandon(
            &plan->engine->actionFiringPlanScratch[0].prepared);
        plan->result = plan->engine->logicCommits.Exhausted()
            ? VN_RUNTIME_RECREATE_REQUIRED : VN_BACKPRESSURE;
        return false;
    }
    plan->result = VN_OK;
    return true;
}

static VnResult CaptureDeferredPlayInputs(ImmediateActionPlan& plan, std::uint32_t leader,
                                        harken::ActionDeferredRecord& record) noexcept try {
    if (record.step.opcode != harken::ActionOpcodeV1::Play) return VN_OK;
    auto& engine = *plan.engine;
    const auto& steps = engine.actionStepPlanScratch;
    std::shared_ptr<harken::DeferredPlayInputs> inputs;
    // A timed composite has the same deadline even if it selects just one
    // voice. Keep the selected streams private until their first samples
    // are ready. This does not make the selection independent of a Set.
    const bool timedComposite = steps[leader].deferredFrame != 0 &&
        record.step.target.kind != harken::ActionTargetKindV1::Sound && UsesAsyncPackMedia(plan, record.owner);
    const bool mixedGroup = record.soundGroup &&
        std::any_of(record.soundGroup->begin(), record.soundGroup->end(), [](const auto& member) {
            return member.step.target.kind != harken::ActionTargetKindV1::Sound;
        });
    bool musicRoot = false;
    if (!timedComposite && !mixedGroup && record.step.target.kind != harken::ActionTargetKindV1::Sound &&
        UsesAsyncPackMedia(plan, record.owner)) {
        harken::PackPlaybackView view;
        if (!engine.packComposition.PlaybackViewAtLease(record.owner.pack, &view)) return VN_BAD_PACK;
        harken::music::ResolvedNode node;
        const auto status = ResolveActionMusicTarget(view, record.step.target, node);
        if (status != VN_OK && status != VN_UNKNOWN_ID) return status;
        musicRoot = status == VN_OK;
    }
    // A single relative music root can contain multiple time-aligned streams.
    // Publish none of its initial voices until every required window is full.
    if (timedComposite || mixedGroup || musicRoot) {
        inputs = std::make_shared<harken::DeferredPlayInputs>();
        inputs->prebuffer = std::make_shared<harken::DeferredStreamBatch>(engine.streams);
    }
    // Cold media retries must rebuild the same initial cursor, including
    // an explicit zero which skips the pickup.
    if (plan.startPosition) {
        if (!inputs) inputs = std::make_shared<harken::DeferredPlayInputs>();
        inputs->startPosition = plan.startPosition;
    }
    if ((steps[leader].deferredFrame || plan.variableWriteCount == 0) &&
        !record.soundGroup && steps[leader].followingStopIndex == UINT32_MAX) {
        record.playInputs = std::move(inputs);
        return VN_OK;
    }
    for (std::uint32_t index = leader; index < plan.stepCount; ++index) {
        const auto& play = steps[index];
        if (index != leader && (!record.soundGroup ||
            play.deferredSoundGroup != steps[leader].deferredSoundGroup)) continue;
        if (play.followingStopIndex != UINT32_MAX) {
            const auto& stop = steps[play.followingStopIndex];
            if (!inputs) inputs = std::make_shared<harken::DeferredPlayInputs>();
            // A fixed Stop needs either a controllable root or a still
            // cancellable request, never a half-published cold start.
            const bool scheduled = stop.deferred || (stop.stopHasFarLeaves && !ActionStopTimingIsLocal(*stop.step));
            if (scheduled && !inputs->prebuffer)
                inputs->prebuffer = std::make_shared<harken::DeferredStreamBatch>(engine.streams);
            inputs->stops.push_back({play.executionOrdinal, *stop.step, stop.executionOrdinal,
                                     stop.fadeFrames, stop.deferredFrame, stop.quantizeBaseFrame,
                                     scheduled});
        }
        if (play.deferredFrame || plan.variableWriteCount == 0 ||
            play.step->target.kind == harken::ActionTargetKindV1::Sound) continue;
        // A slow open can span the commit of a later Set. Freeze only the
        // variables touched by this request, before any selection is drawn.
        const auto sequence = ActionPlanCommitSequence(plan, engine.logicCommits.Current());
        const auto frame = ObserveVariableCall(engine).requestedEffectiveFrame;
        for (std::uint32_t j = 0; j < plan.stepCount; ++j) {
            const auto& write = steps[j];
            if (!write.step || write.deferred || write.suppressed ||
                write.step->opcode != harken::ActionOpcodeV1::SetVariable) continue;
            const auto id = write.step->target.stableId;
            if (!inputs) inputs = std::make_shared<harken::DeferredPlayInputs>();
            if (std::any_of(inputs->variables.begin(), inputs->variables.end(), [&](const auto& existing) {
                    return existing.playOrdinal == play.executionOrdinal && existing.id == id;
                })) continue;
            harken::BankVersionToken bank{};
            float value{};
            if (!engine.variables.CaptureCurrentBankWithPreparedOverlay(
                    plan.emitter, &id, 1, frame, sequence, play.executionOrdinal, &value, &bank))
                return VN_BACKPRESSURE;
            inputs->variables.push_back({play.executionOrdinal, id, value});
        }
    }
    record.playInputs = std::move(inputs);
    return VN_OK;
} catch (const std::bad_alloc&) {
    harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
    return VN_OUT_OF_MEMORY;
}

bool ReserveImmediateActionDeferred(void* opaque,
                                    std::uint32_t count) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->deferredCount) {
        return false;
    }
    auto& engine = *plan->engine;
    if (engine.originalDeferredTargetPreparation.Valid()) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        plan->result = VN_RUNTIME_RECREATE_REQUIRED;
        return false;
    }
    std::unique_ptr<harken::Engine::DeferredTreeBacking> futureTrees;
    plan->deferredPreparedCount = 0;
    const auto abandonPrepared = [&]() noexcept {
        if (engine.originalDeferredTargetPreparation.Valid() &&
            engine.ReleaseOriginalPackIdentityLease(engine.originalDeferredTargetPreparation) != VN_OK)
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        for (std::uint32_t index = plan->deferredPreparedCount;
             index-- > 0;) {
            auto& scratch = engine.actionDeferredScratch[index];
            scratch.pairCommitProof.Release();
            if (scratch.originalPackLease.Valid()) {
                if (engine.ReleaseOriginalPackIdentityLease(scratch.originalPackLease) != VN_OK) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    continue;
                }
                scratch.targetPackLease = {};
            }
            if (scratch.poolToken.Valid()) {
                (void)engine.timelineDeferred.AbandonPrepared(
                    scratch.poolToken);
                scratch.poolToken = {};
            }
            if (scratch.recordToken.Valid()) {
                (void)engine.actionDeferredRecords.Abandon(
                    &scratch.recordToken);
            }
            if (scratch.targetPackLease.leaseToken != 0) {
                if (engine.ReleasePackIdentityLease(
                        scratch.targetPackLease) != VN_OK) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                }
                scratch.targetPackLease = {};
            }
            if (scratch.ownershipHeld &&
                scratch.plannedStepIndex < plan->stepCount) {
                const auto& planned = engine.actionStepPlanScratch[
                    scratch.plannedStepIndex];
                (void)engine.actionFirings.ReleaseDeferred(
                    engine.actionFiringPlanScratch[planned.firingIndex]
                        .prepared.Handle());
                scratch.ownershipHeld = false;
            }
            scratch = {};
        }
        plan->deferredPreparedCount = 0;
    };
    for (std::uint32_t index = 0; index < plan->stepCount; ++index) {
        auto& planned = engine.actionStepPlanScratch[index];
        if (planned.deferredSoundFollower || (!planned.deferred && !planned.stopHasFarLeaves)) {
            continue;
        }
        const auto& firing = engine.actionFiringPlanScratch[planned.firingIndex];
        const std::uint32_t recordStart = plan->deferredPreparedCount;
        const bool nativeTarget = planned.step->opcode == harken::ActionOpcodeV1::Reset ||
            planned.step->opcode == harken::ActionOpcodeV1::PostAction;
        if (planned.step->opcode == harken::ActionOpcodeV1::Play) {
            if (plan->deferredPreparedCount == UINT32_MAX ||
                !engine.actionDeferredScratch.ConstructThrough(plan->deferredPreparedCount + 1u)) {
                plan->result = VN_BACKPRESSURE; abandonPrepared(); return false;
            }
            auto& scratch = engine.actionDeferredScratch[plan->deferredPreparedCount++];
            if (scratch.originalPackLease.Valid()) {
                plan->result = VN_RUNTIME_RECREATE_REQUIRED;
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); abandonPrepared(); return false;
            }
            scratch = {};
            scratch.plannedStepIndex = index;
        }
        harken::PackPartitionLease targetPackLease{};
        if (engine.packComposition.Authority() ==
                harken::PackAuthorityMode::Pack &&
            (planned.step->opcode == harken::ActionOpcodeV1::Reset ||
             planned.step->opcode == harken::ActionOpcodeV1::Play ||
             planned.step->opcode == harken::ActionOpcodeV1::PostAction)) {
            harken::PackIdentityLookup target{};
            const VnResult acquired = plan->AcquirePackLease(
                planned.step->target.stableId, harken::PackLeaseSlice::SharedActionAndDeferred, &target,
                planned.step->opcode == harken::ActionOpcodeV1::Play
                    ? &engine.actionDeferredScratch[recordStart].originalPackLease
                    : nativeTarget ? &engine.originalDeferredTargetPreparation : nullptr, firing.owner.pack);
            if (acquired != VN_OK ||
                target.readiness != harken::PackIdentityReadiness::Active) {
                plan->result = acquired == VN_OK ? VN_UNKNOWN_ID : acquired;
                abandonPrepared();
                return false;
            }
            targetPackLease = target.lease;
        }
        std::uint32_t recordCount = 1;
        if (planned.step->opcode == harken::ActionOpcodeV1::Stop) {
            // The in-window path has already counted these observers next
            // to its live captures. Do not replace that result a second time.
            const bool counted = !planned.deferred && planned.deferredPlayCaptures &&
                !ActionStopTimingIsLocal(*planned.step);
            if (!CaptureDeferredActionStopRoots(*plan, index, &recordCount, futureTrees) ||
                (!counted && !engine.actionFirings.SetPreparedDeferredStopCount(
                    firing.prepared, planned.step->authoredEventIndex,
                    recordCount))) {
                abandonPrepared();
                return false;
            }
            if (recordCount == 0) {
                if (plan->deferredPreparedCount == UINT32_MAX ||
                !engine.actionDeferredScratch.ConstructThrough(plan->deferredPreparedCount + 1u)) {
                    plan->result = VN_BACKPRESSURE;
                    abandonPrepared();
                    return false;
                }
                auto& scratch = engine.actionDeferredScratch[
                    plan->deferredPreparedCount++];
                scratch = {};
                scratch.plannedStepIndex = index;
                recordCount = 1;
            }
        } else if (planned.step->opcode == harken::ActionOpcodeV1::Play) {
            engine.actionDeferredScratch[recordStart].targetPackLease = targetPackLease;
            targetPackLease = {};
        } else {
            if (plan->deferredPreparedCount == UINT32_MAX ||
                !engine.actionDeferredScratch.ConstructThrough(plan->deferredPreparedCount + 1u)) {
                plan->result = VN_BACKPRESSURE;
                if (!nativeTarget && targetPackLease.leaseToken != 0 &&
                    engine.ReleasePackIdentityLease(targetPackLease) != VN_OK)
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                abandonPrepared();
                return false;
            }
            auto& scratch = engine.actionDeferredScratch[
                plan->deferredPreparedCount++];
            scratch = {};
            scratch.plannedStepIndex = index;
        }

        for (std::uint32_t recordIndex = recordStart;
             recordIndex < recordStart + recordCount; ++recordIndex) {
            auto& scratch = engine.actionDeferredScratch[recordIndex];
            harken::ActionDeferredRecord record{};
            record.step = *planned.step;
            if (planned.deferredSoundGroup != UINT32_MAX)
                record.soundGroup = plan->soundGroups[planned.deferredSoundGroup];
            record.firing = firing.prepared.Handle();
            record.stepIndex = planned.step->authoredEventIndex;
            record.executionOrdinal = planned.executionOrdinal;
            record.depth = planned.depth;
            record.ownerActionStableId = firing.action->actionStableId;
            record.rootActionStableId = plan->rootActionStableId;
            record.rootActionProgramSemanticFingerprint =
                plan->rootActionProgramSemanticFingerprint;
            record.callerSeed = plan->callerSeed;
            record.emitter = plan->emitter;
            record.ownerCancellationEpoch = 1;
            record.owner = firing.owner;
            if (scratch.targetPackLease.leaseToken == 0 &&
                engine.packComposition.Authority() ==
                    harken::PackAuthorityMode::Pack &&
                (planned.step->opcode == harken::ActionOpcodeV1::Play ||
                 planned.step->opcode == harken::ActionOpcodeV1::Reset ||
                 planned.step->opcode == harken::ActionOpcodeV1::PostAction)) {
                if (targetPackLease.leaseToken != 0) {
                    if (nativeTarget) {
                        if (scratch.originalPackLease.Valid() ||
                            !engine.OriginalPackIdentityLeaseMatches(
                                engine.originalDeferredTargetPreparation, targetPackLease)) {
                            plan->result = VN_RUNTIME_RECREATE_REQUIRED;
                            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                            abandonPrepared();
                            return false;
                        }
                        scratch.originalPackLease = std::move(engine.originalDeferredTargetPreparation);
                    }
                    scratch.targetPackLease = targetPackLease;
                    targetPackLease = {};
                } else {
                    harken::PackIdentityLookup extra{};
                    const VnResult extraAcquired = plan->AcquirePackLease(
                        planned.step->target.stableId, harken::PackLeaseSlice::SharedActionAndDeferred,
                        &extra, nativeTarget ? &scratch.originalPackLease : nullptr, firing.owner.pack);
                    if (extraAcquired != VN_OK ||
                        extra.readiness != harken::PackIdentityReadiness::Active) {
                        plan->result =
                            extraAcquired == VN_OK ? VN_UNKNOWN_ID : extraAcquired;
                        abandonPrepared();
                        return false;
                    }
                    scratch.targetPackLease = extra.lease;
                }
            }
            record.targetPackLease = scratch.targetPackLease;
            record.firstRowFrame = scratch.fadeStartFrame != 0
                                       ? scratch.fadeStartFrame
                                       : planned.deferredFrame;
            record.lastRowFrame = scratch.silenceFrame != 0
                                      ? scratch.silenceFrame
                                      : planned.deferredFrame;
            record.intendedBoundaryFrame = record.lastRowFrame;
            record.deadlineFrame = record.lastRowFrame != 0
                                       ? record.lastRowFrame
                                       : UINT64_MAX;
            record.rootPlayable = scratch.rootPlayable;
            record.rootScheduleEpoch = scratch.rootScheduleEpoch;
            record.pendingMediaEntry = planned.pendingMediaEntry;
            record.pendingPlayFiring = scratch.pendingPlayFiring;
            record.pendingPlayStepIndex = scratch.pendingPlayStepIndex;
            record.authoredExecutionFrame = planned.deferredFrame;
            record.authoredQuantizeBaseFrame = planned.quantizeBaseFrame;
            record.waitingForImmediateEntry =
                scratch.rootPlayable != 0 &&
                scratch.silenceFrame == UINT64_MAX;
            const auto captured = CaptureDeferredPlayInputs(*plan, index, record);
            if (captured != VN_OK) {
                plan->result = captured;
                abandonPrepared();
                return false;
            }
            const auto prepared = engine.actionDeferredRecords.Prepare(record);
            if (prepared.status !=
                harken::ActionDeferredRecordPrepareStatus::Prepared) {
                plan->result = prepared.status ==
                                       harken::ActionDeferredRecordPrepareStatus::Capacity
                                   ? VN_OUT_OF_MEMORY
                                   : VN_DEVICE_ERROR;
                abandonPrepared();
                return false;
            }
            scratch.recordToken = prepared.token;
            if (plan->stepCount == 1 && planned.pendingMediaEntry && planned.deferredFrame)
                plan->coldEntry = prepared.token;
            harken::DeferredIntent intent{};
            intent.ownerDomain = harken::DeferredIntentOwnerDomain::Action;
            intent.ownerHandle = record.firing;
            intent.ownerEpoch = record.ownerCancellationEpoch;
            intent.dueFrame = record.lastRowFrame;
            intent.payload = scratch.recordToken.slot;
            intent.commitSequence =
                ActionPlanCommitSequence(*plan, engine.logicCommits.Current());
            intent.executionOrdinal = planned.executionOrdinal;
            if (record.step.opcode == harken::ActionOpcodeV1::Stop) {
                intent.soundTiming = harken::DeferredSoundTiming::Relative;
                intent.leadFrames = StopLeadFrames(engine, record.firstRowFrame, record.lastRowFrame);
            }
            if (record.step.opcode == harken::ActionOpcodeV1::Play) {
                intent.soundTiming = record.intendedBoundaryFrame
                    ? harken::DeferredSoundTiming::Fixed
                    : harken::DeferredSoundTiming::Relative;
                if (record.step.target.kind == harken::ActionTargetKindV1::Sound &&
                    (plan->stepCount == 1 || plan->independentSounds) &&
                    plan->firingCount == 1 && !plan->materializingDeferred) {
                    intent.independentSound = record.step.target.stableId;
                    intent.soundSet = plan->independentSounds;
                }
            }
            const auto added = engine.timelineDeferred.AddPrepared(intent);
            if (added.status != harken::DeferredIntentRefusal::None) {
                plan->result = added.status == harken::DeferredIntentRefusal::OutOfMemory ? VN_OUT_OF_MEMORY :
                    added.status == harken::DeferredIntentRefusal::PoolFull ||
                            added.status ==
                                harken::DeferredIntentRefusal::OwnerCapReached
                        ? VN_BACKPRESSURE
                        : VN_RUNTIME_RECREATE_REQUIRED;
                abandonPrepared();
                return false;
            }
            scratch.poolToken = added.token;
            if (!engine.actionFirings.AcquireDeferred(record.firing)) {
                plan->result = VN_DEVICE_ERROR;
                abandonPrepared();
                return false;
            }
            scratch.ownershipHeld = true;
            if (!engine.actionDeferredRecords.ProvePreparedPair(scratch.recordToken,
                    engine.timelineDeferred, scratch.poolToken, &scratch.pairCommitProof) ||
                !engine.PrepareOriginalDeferredPackCommit(scratch)) {
                plan->result = engine.actionDeferredRecords.PreparedPairIssuerExhausted()
                    ? VN_RUNTIME_RECREATE_REQUIRED : VN_BACKPRESSURE;
                abandonPrepared();
                return false;
            }
        }
    }
    if (plan->deferredParentFiring == 0) {
        constexpr auto limit = UINT32_MAX;
        std::uint32_t futureWrites = 0;
        std::uint32_t futurePlays = 0;
        for (std::uint32_t index = 0;
             index < plan->stepCount; ++index) {
            const auto& planned = engine.actionStepPlanScratch[index];
            if (planned.deferred) {
                if (futureWrites < limit)
                    futureWrites += CountActionOperations(*plan, *planned.step,
                        harken::ActionOpcodeV1::SetVariable, planned.depth, limit - futureWrites);
            }
        }
        // Far playback chooses its render slots at materialization. Prepare their
        // full shared scratch allowance now without claiming any voice identity.
        for (std::uint32_t i = 0; i < plan->deferredPreparedCount; ++i) {
            const auto& deferred = engine.actionDeferredScratch[i];
            const auto& planned = engine.actionStepPlanScratch[deferred.plannedStepIndex];
            if (planned.step->opcode == harken::ActionOpcodeV1::Stop) continue;
            auto counted = CountDeferredInstanceRows(*plan, *planned.step, deferred.targetPackLease,
                planned.depth, futurePlays, futureTrees, false);
            if (planned.deferredSoundGroup != UINT32_MAX) {
                const auto& members = *plan->soundGroups[planned.deferredSoundGroup];
                for (std::size_t j = 1; counted == VN_OK && j < members.size(); ++j)
                    counted = CountDeferredInstanceRows(*plan, members[j].step, deferred.targetPackLease,
                        planned.depth, futurePlays, futureTrees, false);
            }
            if (counted != VN_OK) {
                plan->result = counted;
                abandonPrepared();
                return false;
            }
        }
        harken::StableStoragePreparation futureInstances;
        // Each delayed Play reuses the same batch workspace. Prepare it for the
        // largest retained tree, independently of other pending Play steps.
        const auto futureWidth = futureTrees ? futureTrees->Width() : 0u;
        const auto futureEvents = futureWidth ? 2ull * futureWidth - 1u : 0u;
        if ((futurePlays != 0 || futureTrees) && ((futureTrees && (futureEvents > UINT32_MAX ||
                !engine.PrepareInitialFrontierStorage(static_cast<std::uint32_t>(futureEvents)) ||
                !engine.PrepareDeferredTrees(*futureTrees))) ||
                !engine.playableInstances.PrepareFutureAcquisitions(futurePlays, &futureInstances) ||
                !engine.containerPlayback.PrepareStorage(engine.playableInstances.ConstructedEntryCount()) ||
                !engine.PrepareOriginalSingleCurrentStorage() ||
                !engine.actionFirings.AdoptPreparedPlayableBacking(engine.actionFiringPlanScratch[0].prepared,
                    std::move(futureInstances), std::move(futureTrees)))) {
            plan->result = VN_BACKPRESSURE;
            abandonPrepared();
            return false;
        }
        if (futureWrites != 0) {
            std::unique_ptr<harken::ActionVariableResultBacking> backing{
                new (std::nothrow) harken::ActionVariableResultBacking};
            if (!backing) harken::detail::RecordLogicAllocFailure(harken::detail::LogicAllocSite::VariableValueStorage);
            if (backing == nullptr || !engine.variables.PrepareActionResultBacking(futureWrites, backing.get()) ||
                !engine.actionFirings.AdoptPreparedVariableResultBacking(
                    engine.actionFiringPlanScratch[0].prepared, std::move(backing))) {
                plan->result = VN_BACKPRESSURE;
                abandonPrepared();
                return false;
            }
        }
    }
    plan->result = VN_OK;
    return true;
}

void ReleaseImmediateActionDeferred(void* opaque,
                                    std::uint32_t count) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->deferredCount) {
        return;
    }
    auto& engine = *plan->engine;
    if (engine.originalDeferredTargetPreparation.Valid() &&
        engine.ReleaseOriginalPackIdentityLease(engine.originalDeferredTargetPreparation) != VN_OK)
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    for (std::uint32_t index = plan->deferredPreparedCount;
         index-- > 0;) {
        auto& scratch = engine.actionDeferredScratch[index];
        scratch.pairCommitProof.Release();
        if (scratch.originalPackLease.Valid()) {
            if (engine.ReleaseOriginalPackIdentityLease(scratch.originalPackLease) != VN_OK) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                continue;
            }
            scratch.targetPackLease = {};
        }
        if (scratch.poolToken.Valid()) {
            (void)engine.timelineDeferred.AbandonPrepared(
                scratch.poolToken);
            scratch.poolToken = {};
        }
        if (scratch.recordToken.Valid()) {
            (void)engine.actionDeferredRecords.Abandon(
                &scratch.recordToken);
        }
        if (scratch.targetPackLease.leaseToken != 0) {
            if (engine.ReleasePackIdentityLease(
                    scratch.targetPackLease) != VN_OK) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            }
            scratch.targetPackLease = {};
        }
        if (scratch.ownershipHeld &&
            scratch.plannedStepIndex < plan->stepCount) {
            const auto& planned = engine.actionStepPlanScratch[
                scratch.plannedStepIndex];
            const auto& firing =
                engine.actionFiringPlanScratch[planned.firingIndex];
            (void)engine.actionFirings.ReleaseDeferred(
                firing.prepared.Handle());
            scratch.ownershipHeld = false;
        }
        scratch = {};
    }
    plan->deferredPreparedCount = 0;
}

void CommitImmediateActionDeferred(void* opaque, std::uint32_t count,
                                   harken::LogicCommitSequence sequence) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->deferredCount || sequence == 0) {
        return;
    }
    auto& engine = *plan->engine;

    for (std::uint32_t index = 0;
         index < plan->deferredPreparedCount; ++index) {
        auto& scratch = engine.actionDeferredScratch[index];
        engine.ConsumeOriginalDeferredPackPreparation(scratch);
        if (scratch.originalPackLease.Valid() || scratch.pairCommitProof.Valid()) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            continue;
        }
        scratch.recordToken = {};
        scratch.ownershipHeld = false;
        scratch.targetPackLease = {};
    }
    for (auto& target : plan->pendingStopTargets) {
        if (target.inputs && !engine.actionDeferredRecords.InstallObservedPlayInputs(target.play, std::move(target.inputs)))
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    }
}

void ReleaseImmediateActionFirings(void* opaque,
                                   std::uint32_t count) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan != nullptr && plan->engine != nullptr &&
        count == plan->firingCount &&
        plan->engine->actionFiringPlanScratch[0].prepared.Valid()) {
        (void)plan->engine->actionFirings.Abandon(
            &plan->engine->actionFiringPlanScratch[0].prepared);
    }
}

void CommitImmediateActionFirings(
    void* opaque, std::uint32_t count,
    harken::LogicCommitSequence sequence) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->firingCount) {
        return;
    }
    auto& engine = *plan->engine;
    const bool committed = plan->deferredParentFiring != 0
        ? engine.actionFirings.CommitPreparedChild(&engine.actionFiringPlanScratch[0].prepared,
            &plan->deferredChildActivation)
        : engine.actionFirings.Commit(&engine.actionFiringPlanScratch[0].prepared, sequence);
    plan->originalActionFiringFactoryCommitted = committed;
    plan->originalActionFiringCommitSucceeded = committed;
    if (!committed) { engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); return; }
    for (std::uint32_t index = 0; index < plan->firingCount; ++index) {
        auto& row = engine.actionFiringPlanScratch[index];
        bool transferred = true;
        if (index == 0 && plan->originalDeferredPostRecord.Valid())
            transferred = engine.TransferOriginalDeferredPostActionPack(plan->originalDeferredPostRecord, row.handle, row.owner);
        else if (row.originalPackLease.Valid())
            transferred = engine.AdoptOriginalActionFiringPack(row.handle, row.originalPackLease, row.owner);
        if (!transferred) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            plan->originalActionFiringCommitSucceeded = false;
            return;
        }
        if (!row.originalPackLease.Valid()) row.ownerLeaseHeld = false;
    }
}

VnResult MapImmediateActionPlayStatus(
    harken::PlayableStartStatus status) noexcept {
    switch (status) {
    case harken::PlayableStartStatus::Accepted:
        return VN_OK;
    case harken::PlayableStartStatus::OutOfMemory:
        return VN_OUT_OF_MEMORY;
    case harken::PlayableStartStatus::Capacity:
        return VN_NO_VOICE;
    case harken::PlayableStartStatus::Backpressure:
        return VN_BACKPRESSURE;
    case harken::PlayableStartStatus::UnknownPlayable:
        return VN_UNKNOWN_ID;
    case harken::PlayableStartStatus::MediaMismatch:
        return VN_BAD_CURRENT_WORLD;
    case harken::PlayableStartStatus::CapabilityUnavailable:
        return VN_CAPABILITY_UNAVAILABLE;
    case harken::PlayableStartStatus::RuntimeRecreateRequired:
        return VN_RUNTIME_RECREATE_REQUIRED;
    case harken::PlayableStartStatus::NotInitialized:
        return VN_NOT_INITIALIZED;
    case harken::PlayableStartStatus::GenerationConflict:
        return VN_REVISION_CONFLICT;
    case harken::PlayableStartStatus::InvalidInput:
    default:
        return VN_INVALID_ARG;
    }
}

harken::PlayableWorldViewV1 ImmediateActionPlayableWorld(
    const ImmediateActionPlan& plan) noexcept {
    if (plan.engine == nullptr) {
        return {};
    }
    if (plan.targetPackLease.leaseToken != 0) {
        harken::PlayableWorldViewV1 world{};
        if (!plan.engine->packComposition.PlayableWorldAtLease(
                plan.targetPackLease, &world)) {
            return {};
        }
        return world;
    }
    return plan.engine->variables.CurrentPlayableWorld();
}

harken::playableproperties::ContentPropertyKindV1
ImmediateActionTargetPropertyKind(
    harken::ActionTargetKindV1 kind) noexcept {
    switch (kind) {
    case harken::ActionTargetKindV1::Container:
        return harken::playableproperties::ContentPropertyKindV1::Container;
    case harken::ActionTargetKindV1::Sound:
        return harken::playableproperties::ContentPropertyKindV1::Sound;
    case harken::ActionTargetKindV1::Track:
        return harken::playableproperties::ContentPropertyKindV1::Track;
    case harken::ActionTargetKindV1::Segment:
        return harken::playableproperties::ContentPropertyKindV1::Segment;
    default:
        return harken::playableproperties::ContentPropertyKindV1::Sound;
    }
}

bool ReleaseImmediateActionPlayableLease(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    bool releasePackLease) noexcept {
    if (scratch == nullptr) {
        return true;
    }
    if (scratch->packLeaseOwned &&
        !engine.OriginalPreparingInvocationStorageReady(scratch->storage)) return false;
    if (!scratch->packLeaseOwned || scratch->packLease.leaseToken == 0) {
        scratch->packLeaseOwned = false;
        scratch->packLease = {};
        scratch->packPlaybackView = {};
        if (scratch->packLeaseProvenance !=
            harken::EngineActionPlayScratch::PackLeaseProvenance::RowOwned) {
            scratch->packLeaseProvenance =
                harken::EngineActionPlayScratch::PackLeaseProvenance::None;
            scratch->packLeaseOrigin =
                harken::EngineActionPlayScratch::PackLeaseProvenance::None;
        }
        return true;
    }
    if (scratch->storage.originalPackLease.Valid() && !releasePackLease) return false;
    if (releasePackLease) {
        const auto result = scratch->storage.originalPackLease.Valid()
            ? engine.ReleaseOriginalPackIdentityLease(scratch->storage.originalPackLease)
            : scratch->storage.originalDeferredPackRecord.Valid()
                ? engine.ReleaseOriginalDeferredPack(scratch->storage.originalDeferredPackRecord, scratch->packLease)
                : engine.ReleasePackIdentityLease(scratch->packLease);
        if (result != VN_OK) {
            if (result != VN_IN_USE) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        scratch->storage.originalPackLeaseGeneration = 0;
    }
    scratch->packLeaseOwned = false;
    scratch->packLease = {};
    scratch->packPlaybackView = {};
    scratch->packLeaseProvenance =
        harken::EngineActionPlayScratch::PackLeaseProvenance::None;
    scratch->packLeaseOrigin =
        harken::EngineActionPlayScratch::PackLeaseProvenance::None;
    return true;
}

bool PendingImmediateOffsetsFit(
    const harken::Engine& engine,
    const MaterializedScheduleSet& materialized) noexcept {
    if (materialized.leafCount == 0 ||
        materialized.leaves[0].startOffsetFrames != 0) return false;
    const auto pages = engine.timelinePool.PageCount();
    const auto lead = engine.timelinePool.PublishLeadQuanta();
    const auto budget = pages > lead && pages - lead > 2u
        ? pages - lead - 2u : 0u;
    const auto maxOffset = static_cast<std::uint64_t>(budget) *
        engine.config.blockFrames;
    for (std::uint32_t index = 0; index < materialized.leafCount;
         ++index) {
        if (materialized.leaves[index].startOffsetFrames > maxOffset)
            return false;
    }
    return true;
}

bool InitialVariableControlUsesImmediateLane(
    const ImmediateActionPlan& plan, std::uint64_t deferredFrame,
    bool deferred) noexcept {
    return plan.playCount == 1u && plan.stopCount == 0 &&
        plan.variableWriteCount == 0 && plan.deferredCount == 0 &&
        plan.selectionResetCount == 0 && plan.queueResetCount == 0 &&
        plan.queueReplacementCount == 0 && deferredFrame == 0 &&
        !deferred && !plan.materializingDeferred;
}

bool EarlierVariableWritesUseInitialVcLane(const ImmediateActionPlan& plan,
    std::uint32_t playIndex, const harken::ContainerProgramViewV3& program,
    const SharedVariableControlDecisionPlan& selected) noexcept {
    if (plan.engine == nullptr || plan.variableWriteCount == 0 || plan.playCount != 1 ||
        plan.stopCount != 0 || plan.deferredCount != 0 || plan.selectionResetCount != 0 ||
        plan.queueResetCount != 0 || plan.queueReplacementCount != 0 ||
        plan.materializingDeferred || playIndex >= plan.stepCount ||
        !selected.discreteMatched || selected.weightCount == 0 ||
        selected.weightCount > selected.weights.size()) return false;
    const auto& play = plan.engine->actionStepPlanScratch[playIndex];
    if (play.deferred || play.deferredFrame != 0) return false;
    const auto* discrete = FindQueueChild(program, selected.discrete.childStableOrdinal);
    if (discrete == nullptr || discrete->playable.kind != harken::PlayableKindV1::Sound) return false;
    for (std::uint32_t index = 0; index < selected.weightCount; ++index) {
        const auto* continuous = FindQueueChild(program, selected.weights[index].childStableOrdinal);
        if (continuous == nullptr || continuous->playable.kind != harken::PlayableKindV1::Sound) return false;
    }
    std::uint32_t writes = 0;
    for (std::uint32_t index = 0; index < plan.stepCount; ++index) {
        const auto& step = plan.engine->actionStepPlanScratch[index];
        if (step.step == nullptr) return false;
        if (step.step->opcode != harken::ActionOpcodeV1::SetVariable) continue;
        if (index >= playIndex || step.executionOrdinal >= play.executionOrdinal ||
            step.deferred || step.deferredFrame != 0) return false;
        ++writes;
    }
    return writes == plan.variableWriteCount;
}

// A variable controller can select a different child between Post and
// publication. Only a flat tree guarantees that every choice stays a Sound.
bool HasOnlySoundChildren(const harken::ContainerProgramViewV3& program) noexcept {
    if (program.children == nullptr || program.childCount == 0) return false;
    for (std::uint32_t index = 0; index < program.childCount; ++index)
        if (program.children[index].playable.kind != harken::PlayableKindV1::Sound) return false;
    return true;
}

bool CaptureImmediateActionInitialVcSelection(
    ImmediateActionPlan& plan, std::uint32_t stepIndex, bool* eligible,
    bool* staticSelectionTree, bool* hasSelection) noexcept {
    auto& engine = *plan.engine;
    auto& planned = engine.actionStepPlanScratch[stepIndex];
    const auto& target = planned.step->target;
    const bool pack = engine.packComposition.Authority() == harken::PackAuthorityMode::Pack;
    harken::PackPlaybackView packView{};
    *eligible = false;
    *staticSelectionTree = false;
    *hasSelection = false;
    if (pack && (plan.postedActionLease == nullptr ||
        !engine.packComposition.PlaybackViewAtLease(*plan.postedActionLease, &packView))) return true;
    const auto finish = [&](VnResult result) noexcept {
        if (result != VN_OK) plan.result = result;
        return result == VN_OK;
    };
    const auto world = pack ? harken::PlayableWorldViewV1{} : ImmediateActionPlayableWorld(plan);
    const auto* property = pack
        ? packView.ResolveProperty(harken::playableproperties::ContentPropertyKindV1::Container,
            target.stableId)
        : FindImmediateActionPlayableProperty(world, target);
    if (property == nullptr || property->programSemanticFingerprint !=
            target.expectedProgramSemanticFingerprint) return finish(VN_OK);
    const auto authority = pack ? harken::PlayableExecutionAuthority::Pack(packView)
        : harken::PlayableExecutionAuthority::Current(world);
    const auto canonical = harken::ResolvePlayableExecutionEntry(authority,
        {MakeImmediateActionPlayableRef(*property, harken::PlayableKindV1::Container)});
    if (canonical.status != harken::PlayableExecutionResolveStatus::Ok) return finish(VN_OK);
    const harken::ContainerProgramViewV3* program = nullptr;
    const bool resolved = pack
        ? ResolveSharedContainerProgram(authority, packView, canonical.root, &program)
        : ResolveSharedContainerProgram(authority, world, canonical.root, &program);
    if (!resolved || program == nullptr || program->mode != harken::ContainerModeV1::VariableControl)
        return finish(VN_OK);
    std::array<const harken::ContainerProgramViewV3*, harken::kSelectionPathNodeCapacity> programs{};
    programs[0] = program;
    std::uint32_t programCount = 1;
    bool staticTree = true, executableTree = true;
    for (std::uint32_t index = 0; executableTree && index < programCount; ++index) {
        const auto& current = *programs[index];
        if (current.children == nullptr && current.childCount != 0) { executableTree = false; break; }
        for (std::uint32_t member = 0; executableTree && member < current.childCount; ++member) {
            const auto& playable = current.children[member].playable;
            if (playable.kind == harken::PlayableKindV1::Sound ||
                playable.kind == harken::PlayableKindV1::Track ||
                playable.kind == harken::PlayableKindV1::Segment) {
                executableTree = harken::ResolvePlayableExecutionEntry(authority, {playable}).status ==
                    harken::PlayableExecutionResolveStatus::Ok;
                continue;
            }
            const harken::ContainerProgramViewV3* nested = nullptr;
            const bool nestedResolved = playable.kind == harken::PlayableKindV1::Container &&
                (pack ? ResolveSharedContainerProgram(authority, packView, playable, &nested)
                      : ResolveSharedContainerProgram(authority, world, playable, &nested));
            if (!nestedResolved || nested == nullptr) { executableTree = false; break; }
            const bool staticSelection = nested->mode == harken::ContainerModeV1::Random ||
                nested->mode == harken::ContainerModeV1::Sequence;
            if (!staticSelection && nested->mode != harken::ContainerModeV1::RandomQueue &&
                nested->mode != harken::ContainerModeV1::SequenceQueue &&
                nested->mode != harken::ContainerModeV1::VariableControl) {
                executableTree = false;
                break;
            }
            staticTree = staticTree && staticSelection;
            *hasSelection = *hasSelection || staticSelection;
            if (std::find(programs.begin(), programs.begin() + programCount, nested) !=
                programs.begin() + programCount) continue;
            if (programCount == programs.size()) { executableTree = false; break; }
            programs[programCount++] = nested;
        }
    }
    *staticSelectionTree = executableTree && staticTree;
    SharedVariableControlDecisionPlan decision{};
    if (CollectSharedVariableControlInputs(*program, &decision) != harken::GridEvaluationStatus::Ok)
        return finish(VN_CAPABILITY_UNAVAILABLE);
    if (!PrepareImmediateActionVariablePrefix(plan, planned.executionOrdinal))
        return finish(plan.result);
    harken::BankVersionToken bank{};
    std::array<float, 64> values{};
    const auto overlaySequence = ActionPlanCommitSequence(plan, engine.logicCommits.Current());
    const auto overlayFrame = ObserveVariableCall(engine).requestedEffectiveFrame;
    if (!engine.variables.CaptureCurrentBankWithPreparedOverlay(plan.emitter,
            decision.variableIds.data(), decision.variableCount, overlayFrame,
            overlaySequence, planned.executionOrdinal, values.data(), &bank))
        return finish(VN_BACKPRESSURE);
    const auto evaluation = pack
        ? PrepareSharedVariableControlDecision(engine, packView, *program, values.data(),
            decision.variableCount, &decision)
        : PrepareSharedVariableControlDecision(engine, world, *program, values.data(),
            decision.variableCount, &decision);
    if (evaluation != harken::GridEvaluationStatus::Ok)
        return finish(evaluation == harken::GridEvaluationStatus::Capacity
            ? VN_NO_VOICE : VN_CAPABILITY_UNAVAILABLE);
    planned.initialVcSelectionValues = values;
    planned.initialVcSelectionBank = bank;
    planned.initialVcSelectionWorldGeneration = pack ? packView.CompositeGeneration() : world.generation;
    planned.initialVcSelectionFingerprint = program->programSemanticFingerprint;
    planned.initialVcSelectionOverlayFrame = overlayFrame;
    planned.initialVcSelectionSequence = overlaySequence;
    planned.initialVcSelectionExecutionOrdinal = planned.executionOrdinal;
    planned.initialVcSelectionValueCount = decision.variableCount;
    planned.initialVcSelectionPackAuthority = pack;
    planned.initialVcSelectionCached = true;
    if (decision.discreteMatched && decision.weightCount == 1) {
        const auto* discrete = FindQueueChild(*program, decision.discrete.childStableOrdinal);
        const auto* continuous = FindQueueChild(*program, decision.weights[0].childStableOrdinal);
        const auto eligibleChild = [executableTree](const auto* child) noexcept {
            return child != nullptr && (child->playable.kind == harken::PlayableKindV1::Sound ||
                child->playable.kind == harken::PlayableKindV1::Track ||
                child->playable.kind == harken::PlayableKindV1::Segment ||
                (executableTree && child->playable.kind == harken::PlayableKindV1::Container));
        };
        *eligible = eligibleChild(discrete) && eligibleChild(continuous);
    } else if (plan.variableWriteCount == 0 && HasOnlySoundChildren(*program)) {
        *eligible = (program->continuousRowCount == 0 && decision.discreteMatched) ||
            (program->discreteRowCount == 0 && decision.weightCount != 0 &&
             decision.weightCount <= decision.weights.size());
    }
    return finish(VN_OK);
}

bool PrepareImmediateActionMultiVcSelection(ImmediateActionPlan& plan) noexcept {
    plan.multiVariableControlImmediateLane = false;
    plan.multiVariableControlPendingSelection = false;
    if (plan.relativeVariableRoots != 0) {
        plan.multiVariableControlImmediateLane = plan.relativeVariableRoots > 1;
        return true;
    }
    if (plan.playCount < 2 || plan.stopCount != 0 || plan.deferredCount != 0 ||
        plan.selectionResetCount != 0 || plan.queueResetCount != 0 ||
        plan.queueReplacementCount != 0 || plan.materializingDeferred) return true;
    auto& steps = plan.engine->actionStepPlanScratch;
    std::uint32_t plays = 0;
    for (std::uint32_t index = 0; index < plan.stepCount; ++index) {
        const auto& planned = steps[index];
        if (planned.step == nullptr) return true;
        if (planned.step->opcode != harken::ActionOpcodeV1::Play ||
            planned.suppressed) continue;
        if (planned.deferred || planned.deferredFrame != 0 || planned.firingIndex != 0 ||
            planned.step->target.kind != harken::ActionTargetKindV1::Container) return true;
        ++plays;
    }
    if (plays != plan.playCount) return true;
    bool allEligible = true;
    bool allStaticSelectionTrees = true, anySelection = false;
    for (std::uint32_t index = 0; index < plan.stepCount; ++index) {
        const auto& planned = steps[index];
        if (planned.step->opcode != harken::ActionOpcodeV1::Play ||
            planned.suppressed) continue;
        bool eligible = false;
        bool staticSelectionTree = false, hasSelection = false;
        if (!CaptureImmediateActionInitialVcSelection(plan, index, &eligible,
                &staticSelectionTree, &hasSelection)) {
            CancelImmediateActionPreparedVariables(plan);
            return false;
        }
        allEligible = allEligible && eligible;
        allStaticSelectionTrees = allStaticSelectionTrees && staticSelectionTree;
        anySelection = anySelection || hasSelection;
    }
    plan.multiVariableControlImmediateLane = allEligible && !plan.nativeMusicSelection;
    // Every producer needs a real batch, including siblings with no selection members.
    plan.multiVariableControlPendingSelection = plan.multiVariableControlImmediateLane && allStaticSelectionTrees && anySelection;
    return true;
}

bool PromoteInitialVariableControlQueuesToLane(
    ImmediateActionPlan& plan, harken::EngineActionPlayScratch& scratch,
    VnActionFiringHandle firing) noexcept {
    auto* root = scratch.row;
    if (root == nullptr || !root->pendingImmediateEntry ||
        scratch.continuationExecution || scratch.queueFutureExecution ||
        firing == 0) return true;
    if (!root->BelongsToImmediateCohort(plan.rootHandle) ||
        root->Invocation().actionFiring != firing) return false;
    root->queueInitialCohortEntryFrame = plan.admittedImmediateFrame;
    for (std::uint32_t index = 0;
         index < scratch.frontierQueueCount; ++index) {
        auto* queue = plan.engine->ResolvePlayableService(
            scratch.storage.frontierQueues[index].service);
        if (queue == nullptr || !queue->InvocationValid() ||
            queue->invocation != root->invocation ||
            queue->invocationGeneration != root->invocationGeneration)
            return false;
        SetQueueTimingPending(*plan.engine, *queue, true);
        queue->queueInitialCohortEntryFrame = plan.admittedImmediateFrame;
        plan.engine->SetPlayableServiceCohortRoot(*queue, plan.rootHandle);
    }
    return true;
}

bool RelativeActionNeedsFreshWindow(const ImmediateActionPlan& plan, bool reserved,
                                    std::uint64_t renderedBefore) noexcept {
    const auto& engine = *plan.engine;
    if (engine.config.nullDevice || !plan.admittedImmediateFrame || plan.delayOriginFrame ||
        plan.deferredCount || plan.playCount != plan.stepCount) return false;
    const auto rendered = engine.mixer.BlocksRendered();
    if (!reserved) {
        if (plan.result != VN_BACKPRESSURE || plan.pageWindowAdmitted || rendered == renderedBefore)
            return false;
    } else {
        if (!plan.playFrameCount) return false;
        const auto start = plan.admittedImmediateFrame / engine.config.blockFrames;
        if (start >= rendered && start - rendered >= engine.timelinePool.PublishLeadQuanta() &&
            (engine.gameOutputStartup.Opening() || start >= engine.device.EarliestAcknowledgedStartQuantum())) return false;
    }
    for (std::uint32_t i = 0; i < plan.stepCount; ++i) {
        if (engine.actionStepPlanScratch[i].deferredFrame) return false;
    }
    return true;
}

VnResult SubmitImmediateAction(harken::Engine* engine, const VnPostActionDesc* desc,
                               VnActionFiringHandle* outFiring, harken::detail::ActionAdmissionValidator validator,
                               const void* context, const harken::MonitorRequestContext& request,
                               std::uint64_t ownerPackStableId, harken::TraceCallScribe& trace, const std::int64_t* position,
                               harken::monitor::RequestObservation* observation) {
    // Both attempts belong to the same post, even if servicing a new window
    // commits other work before the second reservation.
    const auto postDrawSequence = engine->logicCommits.Current() + 1u;
    bool refresh = false;
    bool deferSelectedMedia = false;
    harken::StreamManager::ReplacementRequest initialRead{};
    const auto attempt = [&](bool first) -> VnResult {
        VnResult result = VN_DEVICE_ERROR;
        harken::PackPartitionLease packLease{};
        bool packLeaseHeld = false;
        bool originalDefinitionAcquired = false;
        ImmediateActionPlan plan{};
        plan.playbackRequest = request;
        plan.engine = engine;
        plan.prepareActivityAfterSources = true;
        plan.emitter = desc->emitter == 0 ? engine->emitters.DefaultState()
                                          : desc->emitter;
        plan.emitterOrigin = engine->monitorEmitters.CaptureOrigin(plan.emitter);
        plan.callerSeed = desc->callerSeed;
        plan.postDrawSequence = postDrawSequence;
        try {
            result = [&]() -> VnResult {
                const auto consumer = engine->timelinePool.ConsumerFrontier().load(std::memory_order_acquire);
                const auto rendered = engine->mixer.BlocksRendered();
                const bool completedQueueArrival = std::any_of(
                    engine->playableServices.begin(), engine->playableServices.end(),
                    [&](const auto& row) {
                        if (!row.queueMode || !row.queueContinuationPrepared ||
                            row.QueueFiling().queueSuccessorProgramBank == nullptr || !row.QueueFiling().queueSuccessorProgramBank->chain.recorded)
                            return false;
                        harken::QueueInstanceSnapshot queue{};
                        return engine->queueInstances.Capture(row.queueInstance, &queue) &&
                            queue.pendingVersion == row.QueueFiling().queueConditional.version &&
                            queue.pendingActivation == harken::ConditionalQueueActivation::Activated &&
                            [&] {
                                harken::DecisionCommittedSnapshot decision{};
                                return engine->decisions.CaptureCommitted(row.QueueFiling().queueDecision, &decision) &&
                                    decision.audioState == harken::AudioGroupState::Admitted &&
                                    decision.consumedSlices == decision.sliceCount && decision.lastAudioSequence != 0 &&
                                    decision.lastAudioSequence <= rendered;
                            }();
                    });
                if (engine->timelineService != nullptr && (completedQueueArrival ||
                    (consumer < rendered &&
                     engine->timelinePool.PublishedEmptyPrefixEnd(consumer, rendered) < rendered))) {
                    // Consume completed Queue arrivals and publication debt before
                    // reserving Action scratch; service can execute deferred Actions.
                    engine->timelineService->Service();
                    if (engine->runtimeRecreateRequired || engine->logicCommits.Exhausted())
                        return VN_RUNTIME_RECREATE_REQUIRED;
                }
                harken::ActionProgramHandleV1 action{};
                std::shared_ptr<const harken::PackComposition::PublishedView>
                    pinnedPublished;
                if (engine->packComposition.Authority() ==
                    harken::PackAuthorityMode::Pack) {
                    harken::PackIdentityLookup found;
                    const VnResult acquired =
                        engine->AcquirePackIdentityLease(desc->actionId,
                            harken::PackLeaseSlice::SharedActionAndDeferred, &found,
                            &engine->originalActionFiringPreparation, ownerPackStableId);
                    if (acquired != VN_OK) {
                        return acquired;
                    }
                    if (found.readiness !=
                        harken::PackIdentityReadiness::Active) {
                        return VN_UNKNOWN_ID;
                    }
                    action = engine->packComposition.FindActionAtLease(found.lease, desc->actionId);
                    packLease = found.lease;
                    packLeaseHeld = true;
                    originalDefinitionAcquired = true;
                    pinnedPublished =
                        engine->packComposition.PublishedHandle();
                } else {
                    action = FindCanonicalActionProgram(*engine, desc->actionId);
                }
                if (action == nullptr) {
                    return VN_UNKNOWN_ID;
                }
                const harken::ActionFiringOwnerStamp owner =
                    packLeaseHeld
                        ? harken::ActionFiringOwnerStamp::Pack(packLease,
                              engine->packComposition.ProjectIdAtLease(packLease))
                        : harken::ActionFiringOwnerStamp::DirectWorld(
                              engine->variables.CurrentWorldGeneration(),
                              engine->variables.CurrentPlayableWorld().identity.projectId);
#if HARKEN_ENGINE_DEV
                // Retain the resolved identity even when admission fails before a firing exists.
                if (observation && observation->Active()) {
                    observation->Content(owner.projectId, desc->actionId, harken::monitor::kContentAction,
                                         owner.worldGeneration, action->programSemanticFingerprint);
                    if (harken::monitor::ValidSubjectHandle(VN_MONITOR_SUBJECT_EMITTER, plan.emitter)) {
                        const auto binding = engine->emitters.Context(plan.emitter);
                        observation->Emitters(plan.emitterOrigin, engine->monitorEmitters.CaptureBinding(
                            plan.emitterOrigin, binding.stateEmitter, binding.spatialEmitter));
                    }
                }
#else
                (void)observation;
#endif
                if (position) {
                    if (action->stepCount != 1) return VN_CAPABILITY_UNAVAILABLE;
                    const auto& step = action->steps[0];
                    if (step.opcode != harken::ActionOpcodeV1::Play || step.delay.numerator ||
                        step.quantizeTiming != harken::ActionQuantizeTimingV1::Immediate ||
                        step.target.kind == harken::ActionTargetKindV1::Container)
                        return VN_CAPABILITY_UNAVAILABLE;
                    if (step.target.kind == harken::ActionTargetKindV1::Sound && *position < 0)
                        return VN_INVALID_ARG;
                    plan.startPosition = *position;
                }
                if ((action->transitiveFeatureMask & ~15u) != 0) {
                    return VN_CAPABILITY_UNAVAILABLE;
                }
                if (desc->emitter != 0 &&
                    !engine->emitters.IsPublicLive(desc->emitter)) {
                    return VN_STALE_HANDLE;
                }
                if (first && validator != nullptr) {
                    const harken::detail::ActionAdmissionView admission{
                        action.programView, pinnedPublished.get(), packLease, packLeaseHeld};
                    const VnResult validated = validator(admission, context);
                    if (validated != VN_OK) {
                        trace.MarkUnreplayable();
                        return validated;
                    }
                }
                plan.pinnedPublished = pinnedPublished.get();
                plan.postedActionLease = packLeaseHeld ? &packLease : nullptr;
                std::uint32_t rootIndex = UINT32_MAX;
                if (!engine->PrepareActionPlanWorkspace(action->expandedStepOccurrenceCount, action->expandedFiringCount))
                    return VN_BACKPRESSURE;
                if (!ExpandImmediateAction(&plan, action, owner, false,
                                           UINT32_MAX, 1, &rootIndex,
                                           originalDefinitionAcquired ? &engine->originalActionFiringPreparation : nullptr)) {
                    return plan.result;
                }
                if (rootIndex != 0) {
                    return VN_BAD_CURRENT_WORLD;
                }
                // A cold successor must not defer an already playable first
                // selection. Let the normal private reservation select once.
                const bool singleComposite = plan.stepCount == 1 && plan.playCount == 1 &&
                    engine->actionStepPlanScratch[0].step->target.kind != harken::ActionTargetKindV1::Sound &&
                    UsesAsyncPackMedia(plan, owner);
                if (deferSelectedMedia && singleComposite) {
                    engine->actionStepPlanScratch[0].deferred = true;
                    engine->actionStepPlanScratch[0].pendingMediaEntry = true;
                    --plan.playCount;
                    ++plan.deferredCount;
                }
                plan.nativeMusicSelection = ActionNeedsMusicSelection(plan);
                plan.nativeFixedSelection = !plan.nativeMusicSelection && plan.selectionResetCount != 0 && plan.playCount != 0 &&
                    plan.deferredCount == 0 && plan.queueResetCount == 0;
                for (std::uint32_t index = 0; plan.nativeFixedSelection && index < plan.stepCount; ++index) {
                    const auto& step = engine->actionStepPlanScratch[index];
                    if (step.step->opcode != harken::ActionOpcodeV1::Play || step.deferred || step.suppressed) continue;
                    if ((step.step->target.kind != harken::ActionTargetKindV1::Sound &&
                         step.step->target.kind != harken::ActionTargetKindV1::Container) ||
                        (step.container != nullptr &&
                         (step.container->mode == harken::ContainerModeV1::RandomQueue ||
                          step.container->mode == harken::ContainerModeV1::SequenceQueue)))
                        plan.nativeFixedSelection = false;
                }
                harken::ActionCommitBundle& bundle =
                    engine->actionCommitBundle;
                if (!bundle.Reset()) {
                    return VN_BACKPRESSURE;
                }
                const harken::CommitParticipant firingParticipant{
                    &plan, ReserveImmediateActionFirings,
                    ReleaseImmediateActionFirings,
                    CommitImmediateActionFirings};
                const harken::CommitParticipant deferredParticipant{
                    &plan, ReserveImmediateActionDeferred,
                    ReleaseImmediateActionDeferred,
                    CommitImmediateActionDeferred};
                const harken::CommitParticipant cooldownParticipant{
                    &plan, ReserveImmediateActionCooldown,
                    ReleaseImmediateActionCooldown,
                    CommitImmediateActionCooldown};
                const harken::CommitParticipant playParticipant{
                    &plan, ReserveImmediateActionPlays,
                    ReleaseImmediateActionPlays,
                    CommitImmediateActionPlays};
                const harken::CommitParticipant variableParticipant{
                    &plan, ReserveImmediateActionVariables,
                    ReleaseImmediateActionVariables,
                    CommitImmediateActionVariables};
                const harken::CommitParticipant commandHeadParticipant{
                    &plan, ReserveImmediateActionCommandHead,
                    ReleaseImmediateActionCommandHead,
                    CommitImmediateActionCommandHead};
                const harken::CommitParticipant selectionParticipant{
                    &plan, ReserveImmediateActionSelectionResets,
                    ReleaseImmediateActionSelectionResets,
                    CommitImmediateActionSelectionResets};
                const harken::CommitParticipant queueParticipant{
                    &plan, ReserveImmediateActionQueueResets,
                    ReleaseImmediateActionQueueResets,
                    CommitImmediateActionQueueResets};
                const harken::CommitParticipant queueReplacementParticipant{
                    &plan, ReserveImmediateActionQueueReplacements,
                    ReleaseImmediateActionQueueReplacements,
                    CommitImmediateActionQueueReplacements};
                const harken::CommitParticipant queueCheckpointParticipant{
                    &plan, ReserveImmediateActionQueueCheckpointResets,
                    ReleaseImmediateActionQueueCheckpointResets,
                    CommitImmediateActionQueueCheckpointResets};
                plan.nativeMusicResetPlaysFirst = PreparePlaysBeforeNativeMusicReset(plan);
                if (!bundle.AddStep(firingParticipant, plan.firingCount) ||
                    !bundle.AddStep(cooldownParticipant, plan.cooldownCount) ||
                    !bundle.AddStep(selectionParticipant, plan.selectionResetCount + plan.musicResetCount) ||
                    !bundle.AddStep(variableParticipant, plan.variableWriteCount) ||
                    (plan.nativeMusicResetPlaysFirst && !bundle.AddStep(playParticipant, plan.playCount + plan.stopCount)) ||
                    !bundle.AddStep(queueReplacementParticipant, plan.queueResetCount) ||
                    !bundle.AddStep(queueParticipant, plan.queueResetCount) ||
                    !bundle.AddStep(queueCheckpointParticipant, plan.queueResetCount) ||
                    (!plan.nativeMusicResetPlaysFirst && !bundle.AddStep(playParticipant, plan.playCount + plan.stopCount)) ||
                    !bundle.AddStep(deferredParticipant,
                                    plan.deferredCount) ||
                    !bundle.AddStep(commandHeadParticipant, 0)) {
                    return VN_DEVICE_ERROR;
                }
                // A real device can consume a whole buffer during reservation.
                // Recheck while the entire batch is still private and reversible,
                // before any producer issues an initial source or selection.
                const bool reserved = [&] {
                    if (!singleComposite || deferSelectedMedia) return bundle.Reserve();
                    harken::detail::ImmediateMediaProbe probe(*engine);
                    if (engine->actionStepPlanScratch[0].deferredFrame) probe.initial = &initialRead;
                    const bool ok = bundle.Reserve();
                    if (!ok && probe.cold && !engine->runtimeRecreateRequired) {
                        deferSelectedMedia = true;
                        refresh = true;
                        plan.result = VN_BACKPRESSURE;
                    }
                    return ok;
                }();
                if (first && RelativeActionNeedsFreshWindow(plan, reserved, rendered)) {
                    if (reserved) bundle.Abandon();
                    refresh = true;
                    return VN_BACKPRESSURE;
                }
                if (!reserved) return plan.result;
                if (plan.nativeMusicSelection) {
                    bool issued = true;
                    for (std::uint32_t index = 0; issued && index < plan.preparedPlayCount; ++index) {
                        auto* root = FindImmediateActionPlay(plan, index);
                        issued = root != nullptr && ResolveSelectionProducer(*engine, *root) == root &&
                            IssueInitialSelectionBatch(*engine, *root);
                    }
                    if (!issued) { bundle.Abandon(); return VN_BACKPRESSURE; }
                }
                if (!PreparePrivateInitialVcPageCohorts(plan)) {
                    bundle.Abandon();
                    return engine->runtimeRecreateRequired
                        ? VN_RUNTIME_RECREATE_REQUIRED : plan.result;
                }
                auto& originalSingleIssue = plan.originalSingleIssue;
                if (!PrepareOriginalSingleCurrentProducers(plan, originalSingleIssue)) {
                    bundle.Abandon();
                    return engine->runtimeRecreateRequired ? VN_RUNTIME_RECREATE_REQUIRED : VN_BACKPRESSURE;
                }
                if (!PreparePendingInitialVariableGroups(plan)) {
                    bundle.Abandon();
                    return engine->runtimeRecreateRequired ? VN_RUNTIME_RECREATE_REQUIRED : VN_BACKPRESSURE;
                }
                if (!FreezePendingInitialSelectionCensus(plan)) {
                    bundle.Abandon();
                    return engine->runtimeRecreateRequired ? VN_RUNTIME_RECREATE_REQUIRED : VN_BACKPRESSURE;
                }
#if defined(HARKEN_TEST_CORE_INJECTION)
                if (plan.variableWriteCount != 0 && plan.playCount == 1 &&
                    plan.stopCount == 0 && !plan.materializingDeferred) {
                    auto* play = FindImmediateActionPlay(plan, 0);
                    if (play != nullptr && play->prepared &&
                        play->variableControl &&
                        (play->variableControlTreeTokensAdopted ||
                         play->variableControlOuterTreeTokensAdopted) &&
                        !CommitPreparedActionFinalOwnerFault(engine, 0)) {
                        bundle.Abandon();
                        engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                        return VN_RUNTIME_RECREATE_REQUIRED;
                    }
                }
#endif
                if (!SealImmediateActionVariableSources(plan)) {
                    bundle.Abandon();
                    return plan.result;
                }
                bool committedOriginalBundle = false;
                if (plan.nativeResetScope.Valid() || plan.continuationResetPrepared) {
                    harken::LogicCommitSequence accepted = 0;
                    if (!AcceptImmediateActionNativeQueueResets(plan, bundle, &accepted)) {
                        bundle.Abandon();
                        return engine->runtimeRecreateRequired ? VN_RUNTIME_RECREATE_REQUIRED : VN_BACKPRESSURE;
                    }
                    committedOriginalBundle = bundle.CommitReserved(accepted);
                    FinishImmediateActionNativeQueueResets(plan);
                } else if (originalSingleIssue.Valid()) {
                    const auto actualSequence = originalSingleIssue.Sequence();
                    plan.consumedIssue = engine->logicCommits.ConsumePreparedIssue(std::move(originalSingleIssue));
                    committedOriginalBundle = bundle.CommitReserved(actualSequence);
                } else {
                    committedOriginalBundle = bundle.Commit(engine->logicCommits);
                }
                if (!committedOriginalBundle) {
                    return engine->logicCommits.Exhausted()
                               ? VN_RUNTIME_RECREATE_REQUIRED
                               : VN_DEVICE_ERROR;
                }
                if (engine->trace && harken::tracing::Active(engine->trace.get())) {
                    for (std::uint32_t i = 0; i < plan.stepCount; ++i) {
                        if (!engine->actionStepPlanScratch[i].pendingMediaEntry) continue;
                        trace.MarkAsyncMedia();
                        break;
                    }
                }
                if (!plan.originalActionFiringCommitSucceeded) {
                    engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    packLeaseHeld = false;
                    return VN_RUNTIME_RECREATE_REQUIRED;
                }
                if (plan.privatePageBatchCommitAttempted &&
                    !plan.playCommitSucceeded) {
                    engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    bool released = true;
                    for (std::uint32_t index = 0;
                         index < plan.preparedPlayCount; ++index) {
                        const auto token = engine->actionPlayAttemptTokens[index];
                        if (!token.Valid() || !engine->actionPlayScratch.IsConstructed(token.slot)) {
                            released = false;
                            continue;
                        }
                        const auto& attempt = engine->actionPlayScratch[token.slot];
                        if (attempt.storage.generation != token.generation ||
                            attempt.storage.phase != harken::EngineFrontierAttemptPhase::Free ||
                            !attempt.storage.ownerLedger.Empty() || attempt.row != nullptr ||
                            attempt.queueTransactions.Valid()) released = false;
                    }
                    const auto packs = engine->OriginalPacksForRelease(plan.rootHandle);
                    if (released &&
                        engine->actionFirings.MarkTreeStopping(
                            plan.rootHandle,
                            harken::ActionTerminalReason::GenerationExhausted) &&
                        harken::CancelActionDeferredTree(*engine, plan.rootHandle) &&
                        engine->ReleaseOriginalActionFiringTree(packs) == VN_OK &&
                        engine->actionFirings.ReleaseRoot(plan.rootHandle)) {
                        engine->ForgetReleasedOriginalActionFiringTree(packs);
                        return VN_RUNTIME_RECREATE_REQUIRED;
                    }
                    // Retained rollback owners keep their real firing leases.
                    TransferImmediateActionPlanOwnerLeases(plan);
                    packLeaseHeld = false;
                    return VN_RUNTIME_RECREATE_REQUIRED;
                }
                TransferImmediateActionPlanOwnerLeases(plan);
                *outFiring = plan.rootHandle;
                return VN_OK;
            }();
        } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
            result = VN_DEVICE_ERROR;
        }
        if (result != VN_OK &&
            !AbandonPreparedActionCooldowns(plan)) {
            engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            result = VN_RUNTIME_RECREATE_REQUIRED;
            *outFiring = 0;
        }
        if (originalDefinitionAcquired) packLeaseHeld = false;
        const VnResult releasedPlanLeases =
            plan.originalActionFiringFactoryCommitted && !plan.originalActionFiringCommitSucceeded
                ? VN_RUNTIME_RECREATE_REQUIRED : ReleaseImmediateActionPlanOwnerLeases(plan);
        if (releasedPlanLeases != VN_OK) {
            result = releasedPlanLeases;
            *outFiring = 0;
        }
        if (packLeaseHeld && result != VN_OK) {
            const VnResult released =
                engine->ReleasePackIdentityLease(packLease);
            if (released != VN_OK) {
                result = released;
                *outFiring = 0;
            }
        }
        // The accepted record owns the silent ring. Its normal reservation
        // rechecks the selection, start frame and admission before transfer.
        if (result == VN_OK && initialRead.sourceGeneration && plan.coldEntry.Valid()) {
            harken::ActionDeferredRecord held{};
            if (engine->actionDeferredRecords.Capture(plan.coldEntry, &held) &&
                held.playInputs && held.playInputs->prebuffer &&
                !EarlierMusicNeedsCapacity(*engine, held.intendedBoundaryFrame, 0, true)) {
                harken::StreamManager::PreparedStream silent{};
                (void)held.playInputs->prebuffer->Borrow(initialRead, &silent);
            }
        }
        return result;
    };
    const auto result = attempt(true);
    if (!refresh || result != VN_BACKPRESSURE) return result;
    if (engine->runtimeRecreateRequired) return VN_RUNTIME_RECREATE_REQUIRED;
    return attempt(false);
}

} // namespace harken_api
