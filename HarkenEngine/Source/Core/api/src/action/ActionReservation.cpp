#include "ActionReservation.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../EngineNativeBackingEnvelope.h"
#include "../HarkenApiInternal.h"
#include "../PrivateVcPageCohortFaultForTest.h"
#include "../TopologySlotPlan.h"
#include "../container/ContainerEntry.h"
#include "../container/MusicPlanService.h"
#include "../container/ContainerSelection.h"
#include "../container/QueuePreparation.h"
#include "../container/QueueResources.h"
#include "../container/TraversalPlan.h"
#include "../container/VariableControlInitial.h"
#include "../control/VoiceControl.h"
#include "../playback/ChildHandoff.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/InitialAttempts.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/PreparationContracts.h"
#include "../playback/ServicePreparation.h"
#include "../playback/StartPublication.h"
#include "../playback/VoiceInstallPlan.h"
#include "../schedule/LeafPreparation.h"
#include "ActionAdmissionPlan.h"
#include "ActionPublication.h"
#include "ActionSelection.h"
#include "ActionStop.h"
#include "EntryOwnership.h"
#include "ImmediatePlan.h"

#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/MonitorLifecycleSink.h"
#include "harken/core/PackComposition.h"
#include "harken/core/PackReadinessContract.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/core/PlayablePropertyRuntime.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/media/PackLogicImage.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <memory>
#include <new>
#include <optional>
#include <utility>
#include <vector>

namespace harken_api {

bool ReleaseImmediateActionPlayableLease(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    const ImmediateActionPlan* plan) noexcept {
    const bool releasePackLease =
        plan == nullptr || !plan->BorrowsDeferredPlayLease();
    return ReleaseImmediateActionPlayableLease(engine, scratch,
                                               releasePackLease);
}

bool ReleaseImmediateActionPlayableLease(
    harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch) noexcept {
    return ReleaseImmediateActionPlayableLease(engine, scratch, true);
}

bool AcquireImmediateActionPlayableAnchor(
    ImmediateActionPlan& plan,
    harken::EngineActionPlayScratch* scratch,
    const harken::ActionObjectRefV1& target, std::uint32_t plannedStepIndex) noexcept {
    if (scratch == nullptr || plan.engine == nullptr) {
        return false;
    }
    if (plan.engine->packComposition.Authority() !=
            harken::PackAuthorityMode::Pack) {
        if (plan.targetPackLease.leaseToken != 0) return true;
        if (!plan.engine->RecordOriginalWorldNoPackPreparation(*scratch, target)) {
            plan.result = VN_BAD_CURRENT_WORLD;
            return false;
        }
        return true;
    }
    if (plan.BorrowsDeferredPlayLease()) {
        if (scratch->packLeaseOwned) {
            return true;
        }
        if (plan.targetPackLease.leaseToken == 0) {
            return true;
        }
        if (!plan.engine->BindOriginalDeferredPlayAttempt(scratch->storage,
                plan.deferredRecordToken, plan.targetPackLease)) {
            plan.result = VN_RUNTIME_RECREATE_REQUIRED;
            plan.engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        scratch->packLease = plan.targetPackLease;
        scratch->packLeaseOwned = true;
        scratch->packLeaseProvenance =
            harken::EngineActionPlayScratch::PackLeaseProvenance::DeferredRecordBorrowed;
        scratch->packLeaseOrigin = scratch->packLeaseProvenance;
        if (!plan.engine->packComposition.PlaybackViewAtLease(
                scratch->packLease, &scratch->packPlaybackView)) {
            scratch->packLeaseOwned = false;
            scratch->packLease = {};
            scratch->packPlaybackView = {};
            scratch->packLeaseProvenance =
                harken::EngineActionPlayScratch::PackLeaseProvenance::None;
            scratch->packLeaseOrigin = scratch->packLeaseProvenance;
            plan.result = VN_DEVICE_ERROR;
            return false;
        }
        const auto* property = scratch->packPlaybackView.ResolveProperty(
            ImmediateActionTargetPropertyKind(target.kind), target.stableId);
        if (property == nullptr ||
            property->programSemanticFingerprint !=
                target.expectedProgramSemanticFingerprint) {
            scratch->packLeaseOwned = false;
            scratch->packLease = {};
            scratch->packPlaybackView = {};
            scratch->packLeaseProvenance =
                harken::EngineActionPlayScratch::PackLeaseProvenance::None;
            scratch->packLeaseOrigin = scratch->packLeaseProvenance;
            plan.result = VN_BAD_PACK;
            return false;
        }
        return true;
    }
    if (scratch->packLeaseOwned) {
        return true;
    }
    harken::PackIdentityLookup found;
    const VnResult acquired = plan.AcquirePackLease(
        target.stableId, harken::PackLeaseSlice::Playable, &found,
        &scratch->storage.originalPackLease,
        plan.engine->actionFiringPlanScratch[plan.engine->actionStepPlanScratch[plannedStepIndex].firingIndex].owner.pack);
    if (acquired != VN_OK) {
        plan.result = acquired;
        return false;
    }
    scratch->storage.originalPackLeaseGeneration = scratch->storage.generation;
    scratch->packLease = found.lease;
    scratch->packLeaseOwned = true;
    scratch->packLeaseProvenance =
        harken::EngineActionPlayScratch::PackLeaseProvenance::ScratchAcquired;
    scratch->packLeaseOrigin = scratch->packLeaseProvenance;
    if (!plan.engine->packComposition.PlaybackViewAtLease(
            scratch->packLease, &scratch->packPlaybackView)) {
        (void)ReleaseImmediateActionPlayableLease(*plan.engine, scratch, &plan);
        plan.result = VN_DEVICE_ERROR;
        return false;
    }
    const auto* property = scratch->packPlaybackView.ResolveProperty(
        ImmediateActionTargetPropertyKind(target.kind), target.stableId);
    if (property == nullptr ||
        property->programSemanticFingerprint !=
            target.expectedProgramSemanticFingerprint) {
        (void)ReleaseImmediateActionPlayableLease(*plan.engine, scratch, &plan);
        plan.result = VN_BAD_PACK;
        return false;
    }
    if (target.kind == harken::ActionTargetKindV1::Container) {
        harken::music::ResolvedNode music;
        const auto result = ResolveActionMusicTarget(scratch->packPlaybackView, target, music);
        if (result != VN_OK && (result != VN_UNKNOWN_ID ||
            !scratch->packPlaybackView.ResolveContainer(target.stableId, target.expectedProgramSemanticFingerprint))) {
            (void)ReleaseImmediateActionPlayableLease(*plan.engine, scratch, &plan);
            plan.result = VN_BAD_PACK;
            return false;
        }
    }
    return true;
}

const harken::PlayablePropertyProgramViewV1*
FindImmediateActionPlayableProperty(
    const harken::PlayableWorldViewV1& world,
    const harken::ActionObjectRefV1& target) noexcept {
    harken::playableproperties::ContentPropertyKindV1 propertyKind{};
    switch (target.kind) {
    case harken::ActionTargetKindV1::Container:
        propertyKind =
            harken::playableproperties::ContentPropertyKindV1::Container;
        break;
    case harken::ActionTargetKindV1::Sound:
        propertyKind =
            harken::playableproperties::ContentPropertyKindV1::Sound;
        break;
    case harken::ActionTargetKindV1::Track:
        propertyKind =
            harken::playableproperties::ContentPropertyKindV1::Track;
        break;
    case harken::ActionTargetKindV1::Segment:
        propertyKind =
            harken::playableproperties::ContentPropertyKindV1::Segment;
        break;
    default:
        return nullptr;
    }
    for (std::uint32_t index = 0; index < world.propertyCount; ++index) {
        const auto& property = world.properties[index];
        if (property.contentPropertyKind == propertyKind &&
            property.stableId == target.stableId &&
            property.programSemanticFingerprint ==
                target.expectedProgramSemanticFingerprint) {
            return &property;
        }
    }
    return nullptr;
}

harken::PlayableRefV1 MakeImmediateActionPlayableRef(
    const harken::PlayablePropertyProgramViewV1& property,
    harken::PlayableKindV1 kind) noexcept {
    harken::PlayableRefV1 root{};
    root.kind = kind;
    root.stableId = property.stableId;
    root.expectedProgramSemanticFingerprint =
        property.programSemanticFingerprint;
    root.contentRevision = property.contentRevision;
    root.routeStableId = property.routeStableId;
    root.compatibilityFingerprint = property.compatibilityFingerprint;
    return root;
}

VnResult ResolveActionMusicTarget(const harken::PackPlaybackView& view,
    const harken::ActionObjectRefV1& target, harken::music::ResolvedNode& out) noexcept {
    out = {};
    harken::PlayableKindV1 kind{};
    harken::PlayableKind instance{};
    if (target.kind == harken::ActionTargetKindV1::Sound ||
        !ResolveImmediateActionPlayableKind(target.kind, &kind, &instance)) return VN_UNKNOWN_ID;
    const auto* property = view.ResolveProperty(ImmediateActionTargetPropertyKind(target.kind), target.stableId);
    if (!property) return VN_UNKNOWN_ID;
    const auto result = harken::music::ResolveMusicNode(view, MakeImmediateActionPlayableRef(*property, kind), &out);
    if (result == VN_OK && property->programSemanticFingerprint != target.expectedProgramSemanticFingerprint)
        return VN_BAD_PACK;
    return result;
}

VnResult CountDeferredInstanceRows(const ImmediateActionPlan& plan,
    const harken::ActionStepProgramViewV1& step, const harken::PackPartitionLease& lease,
    std::uint32_t depth, std::uint32_t& rows,
    std::unique_ptr<harken::Engine::DeferredTreeBacking>& trees, bool capturedStop) noexcept {
    namespace backing = harken::native_backing;
    auto& engine = *plan.engine;
    if (step.opcode == harken::ActionOpcodeV1::PostAction) {
        const auto child = lease.leaseToken != 0
            ? engine.packComposition.FindActionAtLease(lease, step.target.stableId)
            : FindCanonicalActionProgram(engine, step.target.stableId, plan.pinnedPublished);
        if (!child || child->programSemanticFingerprint != step.target.expectedProgramSemanticFingerprint ||
            depth >= engine.config.maxTriggerDepth) return VN_OK;
        for (std::uint32_t i = 0; i < child->stepCount; ++i) {
            const auto rc = CountDeferredInstanceRows(plan, child->steps[i], lease, depth + 1u, rows, trees, false);
            if (rc != VN_OK) return rc;
        }
        return VN_OK;
    }
    const bool stop = step.opcode == harken::ActionOpcodeV1::Stop;
    if (stop && !capturedStop) {
        // The child chooses targets at execution. Each scheduled control arm
        // also occupies an authored Stop resource until that control retires.
        try {
            if (!trees) trees = std::make_unique<harken::Engine::DeferredTreeBacking>();
        } catch (const std::bad_alloc&) {
            harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
            return VN_OUT_OF_MEMORY;
        }
        const auto controls = std::min(engine.config.voiceCapacity.Render(), engine.authoredStopResources.Capacity());
        return trees->AddArms(controls) ? VN_OK : VN_BACKPRESSURE;
    }
    if (!stop && step.opcode != harken::ActionOpcodeV1::Play) return VN_OK;
    if (rows == UINT32_MAX) return VN_OUT_OF_MEMORY;
    if (step.target.kind == harken::ActionTargetKindV1::Sound) {
        try {
            if (!trees) trees = std::make_unique<harken::Engine::DeferredTreeBacking>();
        } catch (...) {
            harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
            return VN_OUT_OF_MEMORY;
        }
        if (!trees->AddArms(1u) || (!stop && !trees->AddRenderScratch(1u))) return VN_OUT_OF_MEMORY;
        if (!stop) ++rows;
        return VN_OK;
    }
    harken::PlayableKindV1 kind{};
    harken::PlayableKind instanceKind{};
    if (!ResolveImmediateActionPlayableKind(step.target.kind, &kind, &instanceKind)) return VN_INVALID_ARG;
    harken::PackPlaybackView view{};
    const bool pack = lease.leaseToken != 0;
    if (pack && !engine.packComposition.PlaybackViewAtLease(lease, &view)) return VN_BAD_PACK;
    if (pack) {
        harken::music::ResolvedNode music;
        const auto resolved = ResolveActionMusicTarget(view, step.target, music);
        if (resolved == VN_OK) {
            // All starts in the preparation window need distinct records,
            // even when two consecutive clips never sound at the same time.
            // The actual branch is still chosen at materialization.
            const auto leaves = std::min(music.demand.preparationVoices, engine.config.voiceCapacity.Render());
            if (leaves != 0) {
                try {
                    if (!trees) trees = std::make_unique<harken::Engine::DeferredTreeBacking>();
                } catch (const std::bad_alloc&) {
                    harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
                    return VN_OUT_OF_MEMORY;
                }
                if (!trees->AddArms(leaves) || (!stop && !trees->AddRenderScratch(leaves))) return VN_OUT_OF_MEMORY;
            }
            if (stop) return VN_OK;
            if (leaves >= UINT32_MAX - rows) return VN_OUT_OF_MEMORY;
            rows += 1u + static_cast<std::uint32_t>(leaves);
            return VN_OK;
        }
        if (resolved != VN_UNKNOWN_ID) return resolved;
    }
    const auto world = pack ? harken::PlayableWorldViewV1{} : ImmediateActionPlayableWorld(plan);
    harken::PlayableRefV1 root{};
    if (kind == harken::PlayableKindV1::Container) {
        const auto* property = pack ? view.ResolveProperty(ImmediateActionTargetPropertyKind(step.target.kind), step.target.stableId)
                                    : FindImmediateActionPlayableProperty(world, step.target);
        if (property == nullptr) return pack ? VN_BAD_PACK : VN_UNKNOWN_ID;
        root = MakeImmediateActionPlayableRef(*property, kind);
    } else if (kind == harken::PlayableKindV1::Track) {
        if (pack) {
            const auto schedule = view.ResolveTrack(step.target.stableId, 0);
            if (schedule) root = schedule->rootDefinition;
        } else for (std::uint32_t i = 0; i < world.trackScheduleCount; ++i) {
            if (world.trackSchedules[i].rootDefinition.stableId == step.target.stableId)
                root = world.trackSchedules[i].rootDefinition;
        }
    } else {
        if (pack) {
            const auto schedule = view.ResolveSegment(step.target.stableId, 0);
            if (schedule) root = schedule->rootDefinition;
        } else for (std::uint32_t i = 0; i < world.segmentScheduleCount; ++i) {
            if (world.segmentSchedules[i].rootDefinition.stableId == step.target.stableId)
                root = world.segmentSchedules[i].rootDefinition;
        }
    }
    backing::Limits limits{};
    limits.currentScheduleDepth = limits.directFutureScheduleDepth = backing::kPathCapacity;
    limits.includeDynamicInstanceRows = true;
    limits.queueRoleCapacity = limits.immediateFutureSides = UINT32_MAX;
    try {
        std::vector<backing::MemoEntry> entries;
        for (;;) {
            backing::MemoWorkspace memo(entries.data(), entries.size());
            const auto count = [&](const auto& content) {
                return backing::Counter(content, limits, memo).Count(root, content.Authority());
            };
            const auto result = pack ? count(backing::PackContent(view)) : count(backing::WorldContent(world));
            if (result.status == backing::Status::WorkspaceExhausted) {
                if (entries.size() > entries.max_size() / 2u) return VN_OUT_OF_MEMORY;
                entries.resize(entries.empty() ? 8u : entries.size() * 2u);
                continue;
            }
            if (!result) return pack ? VN_BAD_PACK : VN_BAD_CURRENT_WORLD;
            const auto leaves = backing::ReservedRows(result.profile);
            const auto arms = stop ? std::min<std::uint64_t>(leaves, engine.config.voiceCapacity.Render())
                                   : std::max(leaves + result.profile.Q, backing::DeferredArmMembers(result.profile));
            if (arms) {
                if (!trees) trees = std::make_unique<harken::Engine::DeferredTreeBacking>();
                if (!trees->AddArms(arms) || (!stop && !trees->AddRenderScratch(leaves))) return VN_OUT_OF_MEMORY;
            }
            if (stop) return VN_OK;
            if (result.profile.instanceRows > UINT32_MAX - rows) return VN_OUT_OF_MEMORY;
            rows += result.profile.instanceRows;
            // A multi-leaf Track or Segment also needs a bank for its own events.
            if ((kind == harken::PlayableKindV1::Track || kind == harken::PlayableKindV1::Segment) &&
                result.profile.current > 1u) {
                if (!trees) trees = std::make_unique<harken::Engine::DeferredTreeBacking>();
                if (!trees->AddQueueBanks(1u, 0u, {result.profile.current, result.profile.current}))
                    return VN_OUT_OF_MEMORY;
            }
            if (result.profile.scheduleBankRows != 0) {
                if (!trees) trees = std::make_unique<harken::Engine::DeferredTreeBacking>();
                if (!trees->AddQueueBanks(result.profile.scheduleBankRows, 0u,
                        {result.profile.queue.programs, result.profile.queue.events})) return VN_OUT_OF_MEMORY;
            }
            if (result.profile.queueRows != 0) {
                if (!trees) trees = std::make_unique<harken::Engine::DeferredTreeBacking>();
                if (!trees->AddQueueBanks(result.profile.queueRows, result.profile.conditionalRows,
                        {result.profile.queue.programs, result.profile.queue.events})) return VN_OUT_OF_MEMORY;
            }
            if (result.profile.preparationTrees != 0) {
                const auto width = 2ull * result.profile.instanceRows + 1u;
                if (width > UINT32_MAX) return VN_OUT_OF_MEMORY;
                if (!trees) trees = std::make_unique<harken::Engine::DeferredTreeBacking>();
                if (!backing::AppendCompositeWidths(result.profile, trees->completionWidths)) return VN_OUT_OF_MEMORY;
                if (!trees->Include(result.profile.preparationTrees, static_cast<std::uint32_t>(width),
                        result.profile.variableControls, result.profile.queueRows, result.profile.conditionalRows,
                        backing::DeferredArmGroups(result.profile), backing::DeferredArmMembers(result.profile)))
                    return VN_BACKPRESSURE;
            }
            return VN_OK;
        }
    } catch (const std::bad_alloc&) {
        harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_OUT_OF_MEMORY;
    }
}

bool ResolveImmediateActionPlayableRef(
    const ImmediateActionPlan& plan,
    const harken::EngineActionPlayScratch& scratch,
    const harken::PlayableRefV1& requested,
    harken::PlayableRefV1* canonical,
    VnResult* failure) noexcept {
    if (plan.engine == nullptr || canonical == nullptr) {
        if (failure != nullptr) *failure = VN_INVALID_ARG;
        return false;
    }
    harken::PlayableExecutionCanonicalResult resolved{};
    if (scratch.packLeaseOwned) {
        resolved = harken::ResolvePlayableExecutionEntry(
            harken::PlayableExecutionAuthority::Pack(scratch.packPlaybackView),
            {requested});
    } else {
        const auto world = ImmediateActionPlayableWorld(plan);
        if (world.generation == 0) {
            if (failure != nullptr) *failure = VN_BAD_CURRENT_WORLD;
            return false;
        }
        resolved = harken::ResolvePlayableExecutionEntry(
            harken::PlayableExecutionAuthority::Current(world), {requested});
    }
    if (resolved.status != harken::PlayableExecutionResolveStatus::Ok) {
        if (failure != nullptr) {
            *failure = scratch.packLeaseOwned
                ? (resolved.status ==
                           harken::PlayableExecutionResolveStatus::InvalidRequest
                       ? VN_INVALID_ARG
                       : VN_BAD_PACK)
                : (resolved.status ==
                           harken::PlayableExecutionResolveStatus::InvalidRequest
                       ? VN_INVALID_ARG
                       : VN_UNKNOWN_ID);
        }
        return false;
    }
    *canonical = resolved.root;
    return true;
}

const harken::ContainerProgramViewV3* ResolveImmediateActionContainerProgram(
    const ImmediateActionPlan& plan,
    const harken::EngineActionPlayScratch& scratch,
    const harken::PlayableRefV1& requested,
    harken::PlayableRefV1* canonical = nullptr,
    VnResult* failure = nullptr) noexcept {
    harken::PlayableRefV1 resolved{};
    VnResult resolveFailure = VN_OK;
    if (!ResolveImmediateActionPlayableRef(
            plan, scratch, requested, &resolved, &resolveFailure) ||
        resolved.kind != harken::PlayableKindV1::Container) {
        if (failure != nullptr) {
            *failure = resolveFailure == VN_OK
                ? (scratch.packLeaseOwned ? VN_BAD_PACK : VN_UNKNOWN_ID)
                : resolveFailure;
        }
        return nullptr;
    }
    const harken::ContainerProgramViewV3* program = nullptr;
    const auto currentWorld = ImmediateActionPlayableWorld(plan);
    const auto authority = scratch.packLeaseOwned
        ? harken::PlayableExecutionAuthority::Pack(scratch.packPlaybackView)
        : harken::PlayableExecutionAuthority::Current(currentWorld);
    const bool found = scratch.packLeaseOwned
        ? ResolveSharedContainerProgram(
              authority, scratch.packPlaybackView, resolved, &program)
        : ResolveSharedContainerProgram(
              authority, currentWorld, resolved, &program);
    if (!found || program == nullptr) {
        if (failure != nullptr) {
            *failure = scratch.packLeaseOwned ? VN_BAD_PACK : VN_UNKNOWN_ID;
        }
        return nullptr;
    }
    if (canonical != nullptr) {
        *canonical = resolved;
    }
    return program;
}

// Schedule roots do not have a property row carrying their complete
// PlayableRef identity. Seed the request from the authority's schedule view,
// then send that identity through the same canonical resolver used by leaf
// and container Action targets.
bool ResolveImmediateActionCompositeRef(
    const ImmediateActionPlan& plan,
    const harken::EngineActionPlayScratch& scratch,
    const harken::ActionObjectRefV1& target,
    harken::PlayableKindV1 kind,
    harken::PlayableRefV1* canonical,
    VnResult* failure) noexcept {
    if (canonical == nullptr || plan.engine == nullptr) {
        if (failure != nullptr) *failure = VN_INVALID_ARG;
        return false;
    }
    harken::PlayableRefV1 requested{};
    const auto seedFromWorld = [&](const harken::PlayableWorldViewV1& world)
        noexcept -> bool {
        if (kind == harken::PlayableKindV1::Track) {
            for (std::uint32_t index = 0; index < world.trackScheduleCount;
                 ++index) {
                const auto& candidate = world.trackSchedules[index];
                if (candidate.rootDefinition.stableId == target.stableId) {
                    requested = candidate.rootDefinition;
                    return true;
                }
            }
        } else if (kind == harken::PlayableKindV1::Segment) {
            for (std::uint32_t index = 0; index < world.segmentScheduleCount;
                 ++index) {
                const auto& candidate = world.segmentSchedules[index];
                if (candidate.rootDefinition.stableId == target.stableId) {
                    requested = candidate.rootDefinition;
                    return true;
                }
            }
        }
        return false;
    };
    bool found = false;
    if (scratch.packLeaseOwned) {
        if (kind == harken::PlayableKindV1::Track) {
            if (const auto schedule =
                    scratch.packPlaybackView.ResolveTrack(target.stableId, 0)) {
                requested = schedule->rootDefinition;
                found = true;
            }
        } else if (kind == harken::PlayableKindV1::Segment) {
            if (const auto schedule =
                    scratch.packPlaybackView.ResolveSegment(target.stableId, 0)) {
                requested = schedule->rootDefinition;
                found = true;
            }
        }
    } else {
        const harken::PlayableWorldViewV1 world = ImmediateActionPlayableWorld(plan);
        if (world.generation == 0) {
            if (failure != nullptr) *failure = VN_BAD_CURRENT_WORLD;
            return false;
        }
        found = seedFromWorld(world);
    }
    if (!found) {
        if (failure != nullptr) {
            *failure = scratch.packLeaseOwned ? VN_BAD_PACK : VN_UNKNOWN_ID;
        }
        return false;
    }
    // Preserve the authored target fingerprint while retaining the authority
    // supplied revision/route/compatibility identity for exact validation.
    requested.kind = kind;
    requested.expectedProgramSemanticFingerprint =
        target.expectedProgramSemanticFingerprint;
    return ResolveImmediateActionPlayableRef(
        plan, scratch, requested, canonical, failure);
}

bool PrepareImmediateActionVariableWrite(
    ImmediateActionPlan& plan, std::uint32_t stepIndex) noexcept {
    if (plan.engine == nullptr || stepIndex >= plan.stepCount) return false;
    const auto& planned = plan.engine->actionStepPlanScratch[stepIndex];
    if (planned.step->opcode != harken::ActionOpcodeV1::SetVariable) {
        return true;
    }
    if (planned.deferred) {
        return true;
    }
    auto& token = plan.engine->actionVariableWriteScratch[stepIndex];
    if (token.Valid()) return true;
    const auto* backing = plan.deferredParentFiring == 0 ? nullptr :
        plan.engine->actionFirings.VariableResultBackingFor(plan.deferredParentFiring);
    if (plan.deferredParentFiring != 0 && backing == nullptr) {
        plan.result = VN_STALE_HANDLE;
        return false;
    }
    auto outcomes = backing == nullptr ? harken::StableStoragePreparedUse{} : backing->outcomes.Use();
    auto queries = backing == nullptr ? harken::StableStoragePreparedUse{} : backing->queries.Use();
    auto expired = backing == nullptr ? harken::StableStoragePreparedUse{} : backing->expired.Use();
    harken::VariableCallObservation observed =
        ObserveVariableCall(*plan.engine);
    if (planned.deferredFrame != 0) {
        observed.requestedEffectiveFrame = planned.deferredFrame;
    }
    const auto accepted =
        planned.step->scope == harken::ActionScopeV1::Global
            ? plan.engine->variables.PrepareGlobalWrite(
                  planned.step->target.stableId,
                  std::bit_cast<float>(planned.step->valueBits), observed,
                  planned.executionOrdinal, &token,
                  harken::VariableWriterIdentityV1::Action)
            : plan.engine->variables.PrepareEmitterWrite(
                  plan.emitter, planned.step->target.stableId,
                  std::bit_cast<float>(planned.step->valueBits), observed,
                  planned.executionOrdinal, plan.engine->emitters, &token,
                  harken::VariableWriterIdentityV1::Action);
    if (accepted.result != VN_OK) {
        plan.result = accepted.result;
#if HARKEN_ENGINE_DEV
        harken::MonitorVariableResultFacts facts{};
        facts.request = plan.playbackRequest;
        facts.emitterOrigin = plan.emitterOrigin;
        facts.projectId = plan.engine->actionFiringPlanScratch[planned.firingIndex].owner.projectId;
        facts.variableId = planned.step->target.stableId;
        facts.worldGeneration = observed.world;
        facts.actionFiring = plan.engine->actionFiringPlanScratch[planned.firingIndex].handle;
        facts.executionOrdinal = planned.executionOrdinal;
        facts.result = accepted.result;
        facts.value = std::bit_cast<float>(planned.step->valueBits);
        facts.emitterScope = planned.step->scope == harken::ActionScopeV1::Emitter;
        harken::ObserveMonitorVariableResult(facts);
#endif
        return false;
    }
    plan.engine->variables.BindPreparedMonitorRequest(token, plan.playbackRequest,
        plan.emitterOrigin, plan.engine->actionFiringPlanScratch[planned.firingIndex].handle,
        plan.engine->actionFiringPlanScratch[planned.firingIndex].owner.projectId);
    const bool bound = plan.deferredParentFiring != 0
        ? plan.engine->variables.BindPreparedActionWriteOrder(token, *plan.engine, plan.deferredChildIdentity)
        : plan.engine->variables.BindPreparedActionWriteOrder(token, plan.originalSingleIssue);
    if (!bound) {
        plan.engine->variables.CancelPreparedWrite(&token);
        plan.result = VN_STALE_HANDLE;
        return false;
    }
    return true;
}

bool PrepareImmediateActionVariablePrefix(
    ImmediateActionPlan& plan,
    std::uint32_t executionOrdinalExclusive) noexcept {
    for (std::uint32_t index = 0;
         index < plan.stepCount &&
         plan.engine->actionStepPlanScratch[index].executionOrdinal <
             executionOrdinalExclusive;
         ++index) {
        if (!PrepareImmediateActionVariableWrite(plan, index)) return false;
    }
    return true;
}

void CancelImmediateActionPreparedVariables(
    ImmediateActionPlan& plan) noexcept {
    if (plan.engine == nullptr) return;
    for (std::uint32_t index = plan.stepCount; index-- > 0;) {
        plan.engine->variables.CancelPreparedWrite(
            &plan.engine->actionVariableWriteScratch[index]);
    }
}

bool SealImmediateActionVariableSources(ImmediateActionPlan& plan) noexcept {
    if (plan.engine == nullptr) return false;
    auto& engine = *plan.engine;
    const bool sealed = plan.deferredParentFiring != 0
        ? engine.variables.SealPreparedActionSources(engine, plan.deferredChildIdentity)
        : engine.variables.SealPreparedActionSources(plan.originalSingleIssue);
    if (!sealed) { plan.result = VN_STALE_HANDLE; return false; }
    bool ready = true;
    if (plan.playCommandsReserved) {
        ready = harken::PrepareBusActivityWake(engine, plan.playCommands,
            {engine.actionPlayCommandScratch.data(), plan.playCommandCount}, engine.preparedVoiceCommandBatchProof);
    } else if (plan.queueReplacementCommandsReserved) {
        ready = harken::PrepareBusActivityWake(engine, plan.queueReplacementCommands,
            {engine.playLedBatchScratch.data(), plan.queueReplacementCommandCount}, engine.preparedVoiceCommandBatchProof);
    } else {
        plan.busWake.emplace(engine);
        ready = plan.busWake->PrepareWake();
    }
    if (!ready) plan.result = VN_BACKPRESSURE;
    return ready;
}

bool FinishOrdinaryDeferredRollback(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch) noexcept {
    auto& owner = scratch.storage.ordinaryDeferredRollback;
    if (!owner.active || !owner.rowReleased ||
        !owner.allowFinalization || owner.fault) return false;
    if (!owner.leaseReleased) {
        if (owner.recordOwnsLease && owner.targetLease.leaseToken != 0 &&
            engine.ReleaseOriginalDeferredPack(owner.recordToken, owner.targetLease) != VN_OK) {
            owner.fault = true;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        owner.leaseReleased = true;
    }
    if (!owner.poolReleased) {
        if (!engine.timelineDeferred.Release(owner.poolToken)) {
            owner.fault = true;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        owner.poolReleased = true;
    }
    if (!owner.recordFinalized) {
        if (!engine.actionDeferredRecords.FinalizeClaim(owner.recordToken)) {
            owner.fault = true;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        engine.ForgetFinalizedOriginalDeferredPack(owner.recordToken);
        owner.recordFinalized = true;
    }
    if (!owner.firingCountDischarged) {
        harken::ActionFiringSnapshot before{};
        if (!engine.actionFirings.Capture(owner.firing, &before) ||
            engine.actionFirings.OwnedDeferredCount(owner.firing) == 0) {
            owner.fault = true;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        const auto countBefore =
            engine.actionFirings.OwnedDeferredCount(owner.firing);
        const bool completed = engine.actionFirings.ReleaseDeferred(owner.firing);
        harken::ActionFiringSnapshot after{};
        const bool sameFiring =
            engine.actionFirings.Capture(owner.firing, &after);
        const auto countAfter = sameFiring
            ? engine.actionFirings.OwnedDeferredCount(owner.firing)
            : UINT32_MAX;
        if (!sameFiring || countAfter != countBefore - 1u) {
            owner.fault = true;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        owner.firingCountDischarged = true;
        if (!completed) {
            owner.fault = true;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
    }
    owner.active = false;
    return ResetImmediateActionPlayScratch(engine, &scratch);
}

// This receipt classifies retained cleanup only. Native cancellation below
// still consumes the actual prepared voice output and its factory owners.
bool HasOriginalQueueSuccessorCancelDependency(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept {
    const auto* row = scratch.row;
    const auto next = scratch.storage.rollbackSuccessor;
    const auto* later = FindFrontierAttempt(engine, next);
    if (row == nullptr || later == nullptr || later == &scratch ||
        later->row == nullptr || !row->InvocationValid() ||
        !later->row->InvocationValid() ||
        scratch.storage.phase != harken::EngineFrontierAttemptPhase::CancelPending ||
        !InitialQueueOriginalScratchRetryRetained(engine, *later) ||
        later->initialOriginalGroupRoot == 0 ||
        later->initialOriginalCohortService != row->identity ||
        later->initialOriginalCohortInvocationGeneration != row->invocationGeneration ||
        later->initialOriginalGroupRoot != row->PendingImmediateCohortRoot() ||
        later->row->Invocation().actionFiring != row->Invocation().actionFiring)
        return false;
    return true;
}

bool CancelPreparedOrdinarySoundNativePrefix(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    auto* row = scratch.row;
    // The bounded prefix has no shared Frontier exposure or published Page.
    // Selection, tree, authority, partition and storage return stay ordered.
    if (row == nullptr || !scratch.prepared || scratch.directExecution ||
        scratch.queueFutureExecution || scratch.variableControl ||
        scratch.variableControlCommitted || scratch.frontierQueueCount != 0 ||
        scratch.frontierServiceCount != 0 || scratch.selectionPlayCount != 0 ||
        scratch.queueFutureAttemptCount != 0 || scratch.voiceStartCount != 1u ||
        scratch.queueSuccessorVoiceStartCount != 0 || row->queueMode ||
        row->variableControlInstance.Valid() || row->ordinaryStartCancelFault ||
        row->ordinaryStartTransaction.Valid() || row->lastAppliedBlockSequence != 0 ||
        row->root.kind != harken::PlayableKindV1::Sound ||
        row->leaf.kind != harken::PlayableKindV1::Sound || !row->arm.Valid() ||
        row->renderHandle == 0 || !row->releaseObserver.Valid() ||
        engine.ResolvePlayableService(row->identity, row->ownerInstance, row->ownerEpoch) != row)
        return false;
    auto& voice = scratch.voiceStarts[0];
    auto& context = scratch.voiceStarts.Owners()[0];
    // Reserve can fail before owner registration. A null context is not a
    // success proof; use the actual voice factory output in that case.
    if (context.committed ||
        ((context.engine != nullptr || context.token != nullptr) &&
         (context.engine != &engine || context.token != &voice))) return false;
    if (voice.prepared) {
        if (voice.renderHandle != row->renderHandle ||
            voice.arm.slot != row->arm.slot || voice.arm.generation != row->arm.generation ||
            voice.arm.renderSlot != row->arm.renderSlot ||
            voice.arm.renderGeneration != row->arm.renderGeneration) return false;
        if (context.engine == &engine && context.token == &voice)
            context.ReleaseCommitProofs();
        if (!CancelPreparedTimelineVoiceStart(engine, &voice)) return false;
    }
    // Reentry accepts only the same row's actual complete native exit. The
    // false Arm-reader prefix leaves its real prepared/ownership flags held.
    if (voice.prepared || voice.renderHandle != 0 || voice.arm.Valid() ||
        voice.sourceTerminal.Valid() || voice.ledgerSlot != UINT32_MAX ||
        voice.voiceOwnershipHeld || voice.ledgerOwnershipHeld || voice.armOwnershipHeld ||
        voice.completionProgressBound || voice.inheritedStopCommitted ||
        voice.inheritedStop.resourceCount != 0) return false;
    for (const auto held : voice.effectOwnershipHeld) if (held) return false;
    harken::ArmState state = harken::ArmState::Free;
    return !engine.timelineArms.State(row->arm, &state) &&
        engine.voices.ReleaseObserved(row->releaseObserver) &&
        !engine.originalSourceSubmissions.HasOriginalVoice(row->arm);
}

namespace {
// Reservations stay in place because their address is registered elsewhere.
void TrimInitialQueueEntryDecisionOwners(harken::Engine& engine) noexcept {
    auto& count = engine.initialQueueEntryDecisionOwnerCount;
    while (count != 0 && engine.initialQueueEntryDecisionOwnersScratch[count - 1u].root == 0) --count;
}

bool ReleaseBorrowedInitialQueueEntry(harken::Engine& engine,
    harken::EngineInitialQueueEntryDecisionOwner& owner,
    harken::EngineActionPlayStorage* storage) noexcept {
    const bool resolved = storage != nullptr &&
        ResolveBorrowedInitialQueueCurrent(engine, owner) != nullptr;
    owner = {};
    if (resolved) return true;
    // The record no longer matches its entry. Keep its memory and drop the entry,
    // so later cleanup cannot follow either one.
    if (storage != nullptr) storage->phase = harken::EngineFrontierAttemptPhase::Quarantined;
    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    return false;
}

bool WithdrawInitialQueueEntryBorrows(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    bool withdrawn = true;
    for (std::uint32_t index = engine.initialQueueEntryDecisionOwnerCount; index-- > 0;) {
        auto& owner = engine.initialQueueEntryDecisionOwnersScratch[index];
        if (owner.transferred || !BorrowsInitialQueueCurrentFrom(owner, scratch.storage)) continue;
        withdrawn = ReleaseBorrowedInitialQueueEntry(engine, owner, &scratch.storage) && withdrawn;
    }
    TrimInitialQueueEntryDecisionOwners(engine);
    return withdrawn;
}
} // namespace

bool ReleaseImmediateActionPlay(
    harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
    const ImmediateActionPlan* plan,
    ImmediateActionReleaseWait* wait) noexcept {
    if (wait != nullptr) *wait = ImmediateActionReleaseWait::None;
    if (scratch == nullptr) {
        return false;
    }
    if (scratch->storage.phase == harken::EngineFrontierAttemptPhase::PublishedGroupReclaim) return false;
    scratch->storage.originalInvocationStorage.ClearObservedWait();
    struct ObserveStorageWaitOnExit {
        harken::Engine& engine;
        harken::EngineActionPlayScratch& scratch;
        ImmediateActionReleaseWait* wait;
        ~ObserveStorageWaitOnExit() noexcept {
            if (wait == nullptr || engine.runtimeRecreateRequired) return;
            if (*wait == ImmediateActionReleaseWait::None) {
                if (engine.HasObservedOriginalPreparingStorageWait(scratch.storage))
                    *wait = ImmediateActionReleaseWait::OriginalPackStorage;
                return;
            }
            if (*wait != ImmediateActionReleaseWait::DeferredContainerCleanup) return;
            *wait = ImmediateActionReleaseWait::None;
            const auto& owner = scratch.storage.deferredContainerOwner;
            if ((!scratch.variableControl && !scratch.variableControlCommitted) ||
                !owner.active || owner.fault || owner.attemptGeneration == 0 ||
                owner.attemptGeneration != scratch.storage.generation ||
                scratch.storage.phase != harken::EngineFrontierAttemptPhase::CancelPending)
                return;
            harken::ActionDeferredPairState pair{};
            harken::ActionDeferredRecordToken recordToken{};
            harken::ActionDeferredRecord record{};
            harken::ActionDeferredRecordState state{};
            harken::DeferredIntentToken poolToken{};
            if (!engine.actionDeferredRecords.InspectPair(engine.timelineDeferred,
                    owner.poolToken, owner.recordToken, &pair) ||
                !engine.actionDeferredRecords.CaptureAt(owner.recordToken.slot, &recordToken, &record, &state) ||
                recordToken.generation != owner.recordToken.generation ||
                !engine.actionDeferredRecords.PoolToken(recordToken, &poolToken) ||
                poolToken.slot != owner.poolToken.slot ||
                poolToken.generation != owner.poolToken.generation ||
                pair.poolToken.slot != poolToken.slot ||
                pair.poolToken.generation != poolToken.generation ||
                record.firing != owner.firing || record.stepIndex != owner.stepIndex ||
                pair.poolState != harken::DeferredIntentEntryState::Claimed ||
                (pair.recordState != harken::ActionDeferredRecordState::Claimed &&
                 pair.recordState != harken::ActionDeferredRecordState::CancelRequested) ||
                pair.targetPackLease.leaseToken != owner.targetLease.leaseToken)
                return;
            // The exact claimant still owns rollback and its retry. Pending
            // native cleanup must not poison subsequent Source acceptance.
            *wait = ImmediateActionReleaseWait::DeferredContainerCleanup;
        }
    } observeStorageWait{engine, *scratch, wait};
    if (scratch->row != nullptr && scratch->row->ordinaryStartCancelFault)
        return false;
    if ((scratch->queueCurrentCompositeOwnerPrepared &&
         !engine.ReleaseOriginalCompositeLeafPreparationProofs(scratch->queueCurrentCompositeOwner)) ||
        (scratch->queueSuccessorCompositeOwnerPrepared &&
         !engine.ReleaseOriginalCompositeLeafPreparationProofs(scratch->queueSuccessorCompositeOwner))) return false;
    bool originalSinglePrepared = false;
    for (std::uint32_t i = 0; i < scratch->voiceStartCount; ++i) {
        originalSinglePrepared = originalSinglePrepared ||
            engine.HasOriginalSinglePreparationAssociation(scratch->voiceStarts[i]);
        if (!engine.ReleaseOriginalQueuePreparationProofs(scratch->voiceStarts[i])) return false;
    }
    if (originalSinglePrepared) ReleasePreparedTimelineVoiceProofs(*scratch);
    auto& deferredOwner = scratch->storage.ordinaryDeferredRollback;
    if (deferredOwner.active && deferredOwner.rowReleased)
        return FinishOrdinaryDeferredRollback(engine, *scratch);
    harken::MonitorControlCause acceptedCause{};
    if (scratch->cancellationCauseAccepted)
        RecordPreparedControlCause(engine, *scratch, scratch->cancellationCause);
    else if (scratch->row != nullptr && CaptureServiceControlCause(engine, *scratch->row, &acceptedCause))
        RecordPreparedControlCause(engine, *scratch, acceptedCause);
    // The linked parent owns cancellation after successor contexts are initialized.
    if (scratch->queueFutureExecution) return false;
    if (scratch->directExecution && !scratch->variableControl && !scratch->variableControlCommitted)
        return CancelDirectFrontierAttempt(engine, *scratch);
    if (!BeginCancellingFrontierAttempt(engine, *scratch)) {
        if (HasOriginalQueueSuccessorCancelDependency(engine, *scratch) &&
            CancelPreparedOrdinarySoundNativePrefix(engine, *scratch) && wait != nullptr)
            *wait = ImmediateActionReleaseWait::OriginalQueueSuccessor;
        return false;
    }
    // Entries borrow this record's queues and must go before the queues are torn down.
    if (!WithdrawInitialQueueEntryBorrows(engine, *scratch)) return false;
    // Original Action Queue forests own admissions before the complete ledger exists.
    // Seal their exposure before releasing any member, selection, or Queue owner.
    if (IsInitialQueueRootForest(engine, *scratch) &&
        !CancelPreparedDirectExposureOwner(&scratch->directExposureOwnerContext)) return false;
    if (scratch->initialOriginalConditionalVersion.Valid()) {
        if (scratch->row == nullptr || !engine.AbortIssuedOriginalQueueConditional(
                scratch->queueConditional, &scratch->queueInstance,
                scratch->initialOriginalConditional, scratch->initialOriginalConditionalQueue,
                scratch->initialOriginalConditionalVersion,
                scratch->row->QueueFiling().queueDecision, scratch->queueCurrentOccurrence)) return false;
        if (scratch->row->QueueFiling().queueConditional.version == scratch->initialOriginalConditionalVersion.version)
            scratch->row->QueueFiling().queueConditional = {};
        if (scratch->actionResourceOwnerContext.conditionalVersion.version ==
                scratch->initialOriginalConditionalVersion.version)
            scratch->actionResourceOwnerContext.conditionalCommitted = false;
        if (!RetireInitialQueueOriginalGroupPrefix(engine, *scratch)) return false;
    }
    if ((scratch->variableControl || scratch->variableControlCommitted) &&
        scratch->packLeaseOrigin ==
            harken::EngineActionPlayScratch::PackLeaseProvenance::DeferredRecordBorrowed &&
        !scratch->storage.deferredContainerOwner.active) {
        if (!BeginVariableControlPrivateRollback(engine, *scratch)) return false;
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    if (scratch->row != nullptr && !scratch->row->queueMode &&
        !scratch->row->variableControlInstance.Valid() &&
        scratch->row->ordinaryStartTransaction.Valid() &&
        !scratch->row->ordinaryStartPageRemoved) {
        auto& row = *scratch->row;
        if (deferredOwner.active &&
            (row.identity != deferredOwner.service ||
             row.partition.slot != deferredOwner.partition.slot ||
             row.partition.generation != deferredOwner.partition.generation ||
             row.invocationGeneration != deferredOwner.invocationGeneration ||
             row.startFrame != deferredOwner.startFrame ||
             row.privateOrdinaryDeferredRollbackGeneration !=
                 scratch->storage.generation)) {
            deferredOwner.fault = true;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        const auto program = row.schedule.runtimeProgram;
        if ((engine.timelinePool.HasProgramReference(program) ||
             engine.timelinePlanner.HasProgramReference(program)) &&
            !CaptureOrdinaryUnpublishedStartProof(engine, row)) return false;
        if (!ServiceOrdinaryUnpublishedStartExit(engine, row)) return false;
    }
    if (deferredOwner.active && deferredOwner.recordOwnsLease &&
        scratch->row != nullptr && engine.OriginalPreparingInvocationStorageReady(scratch->storage)) {
        auto& alias = scratch->row->Invocation().packLease;
        if (alias.leaseToken != 0 &&
            alias.leaseToken != deferredOwner.targetLease.leaseToken) {
            deferredOwner.fault = true;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        alias = {};
        scratch->row->Invocation().packPlaybackView = {};
    }
    if (scratch->variableControlCommitted) {
        return RollbackCommittedVariableControlInitial(engine, scratch, plan, wait);
    }
    if (scratch->variableControl) {
        if (scratch->playableTreeExecutor.Committed()) {
            return RollbackCommittedVariableControlInitial(
                engine, scratch, plan, wait);
        }
        return CancelPreparedVariableControlInitial(engine, scratch, plan, wait);
    }
    if (scratch->frontierOwnerLedgerComplete) {
        if (!scratch->storage.ownerLedger.Cancel(scratch->storage.generation) ||
            !scratch->playableTreeExecutor.RollbackCommitted(engine.playableInstances)) return false;
        if (!ReleaseCancelledFrontierServices(engine, *scratch)) return false;
        if (scratch->row != nullptr &&
            scratch->row->phase != harken::EnginePlayableStartPhase::Free &&
            scratch->row->queueMode && !ReleaseQueueStopOccupancy(
                engine, *scratch->row, engine.mixer.BlocksRendered())) return false;
        if (scratch->row != nullptr &&
            ResetPlayableStartRow(engine, *scratch->row,
                                  deferredOwner.active ? scratch : nullptr) !=
                PlayableStartResetResult::Released) return false;
        if (!ReleaseImmediateActionPlayableLease(engine, scratch, plan)) return false;
        if (deferredOwner.active) {
            scratch->row = nullptr;
            deferredOwner.rowReleased = true;
            return FinishOrdinaryDeferredRollback(engine, *scratch);
        }
        return ResetImmediateActionPlayScratch(engine, scratch);
    }
    const bool committedTree = scratch->playableTreeExecutor.Committed();
    const bool hadReservation =
        scratch->prepared || scratch->selectionPlayCount != 0 ||
        scratch->instance.Valid() || scratch->voiceStartCount != 0 ||
        (scratch->row != nullptr &&
         scratch->row->phase != harken::EnginePlayableStartPhase::Free) ||
        scratch->queueInstance.Valid() || scratch->queueDecision.Valid() ||
        scratch->queueParentInstance.Valid() ||
        scratch->queueSuccessorDecision.Valid() ||
        scratch->queueCurrentOccurrencePrepared ||
        scratch->queueCurrentLeafOccurrenceCount != 0 ||
        scratch->queueCurrentCompositeOwnerPrepared ||
        scratch->queueSuccessorOccurrencePrepared ||
        scratch->queueSuccessorVoiceStartCount != 0 ||
         scratch->queueTransactions.Valid() ||
         scratch->queueConditional.Valid() ||
         scratch->queueGroupSliceCount != 0 ||
         scratch->queueArmGroupPrepared ||
         scratch->queueSourceControlArmCount != 0 ||
         scratch->queueTransitionPrepared;
    if (scratch->frontierOwnerBatchRegistered &&
        !scratch->storage.ownerLedger.Cancel(scratch->storage.generation)) return false;
    bool released = true;
    const bool executorOwnsVoiceOwners =
        scratch->playableTreeExecutor.OwnerTokenCount() != 0;
    const auto clearCompletionMutation =
        [&](const harken::EnginePreparedTimelineVoiceStart& voice,
            const harken::CompletionMutationBinding& binding) noexcept {
            return voice.ledgerSlot == UINT32_MAX ||
                   engine.ledger.ClearCompletionMutationExact(
                       voice.ledgerSlot, binding);
        };
    if (scratch->queueConditional.Valid()) {
        released = engine.queueInstances.CancelPreparedConditional(
                       &scratch->queueConditional) &&
                   released;
    }
    if (scratch->row != nullptr && scratch->row->HasFeatureArrays() &&
        scratch->row->QueueFiling().queueConditional.Valid()) {
        const harken::QueueInstanceToken queue =
            scratch->queueInstanceCommitted.Valid()
                ? scratch->queueInstanceCommitted
                : scratch->row->queueInstance;
        harken::QueueInstanceSnapshot snapshot{};
        const bool queueLive =
            queue.Valid() && engine.queueInstances.Capture(queue, &snapshot);
        const bool retired =
            !queueLive ||
            (scratch->row->QueueFiling().queueDecision.Valid() &&
             engine.queueInstances.RetireConditionalForAbort(
                 queue, scratch->row->QueueFiling().queueConditional,
                 scratch->row->QueueFiling().queueDecision));
        if (retired) scratch->row->QueueFiling().queueConditional = {};
        released = retired && released;
    }
    // A later action sub-commit may fail after voice ownership is committed;
    // release voice resources independently of the tree marker.
    for (std::uint32_t index = scratch->queueSuccessorVoiceStartCount;
         index-- > 0;) {
        const bool rolledBack = RollbackCommittedTimelineVoiceStart(
            engine, &scratch->queueSuccessorVoiceStarts[index]);
        released = (rolledBack || executorOwnsVoiceOwners) && released;
    }
    for (std::uint32_t index = scratch->voiceStartCount; index-- > 0;) {
        const bool rolledBack = RollbackCommittedTimelineVoiceStart(
            engine, &scratch->voiceStarts[index]);
        released = (rolledBack || executorOwnsVoiceOwners) && released;
    }
    const bool retainedExecutorOwners =
        scratch->playableTreeExecutor.OwnerTokenCount() != 0;
    const bool executorRollbackRequired =
        committedTree || retainedExecutorOwners;
    bool executorResolved = true;
    bool queueStopOccupancyReleased = false;
    if (executorRollbackRequired) {
        executorResolved = scratch->playableTreeExecutor.RollbackCommitted(
            engine.playableInstances);
        if (committedTree && executorResolved && scratch->row != nullptr &&
            scratch->row->queueMode) {
            queueStopOccupancyReleased = ReleaseQueueStopOccupancy(
                engine, *scratch->row, engine.mixer.BlocksRendered());
            released = queueStopOccupancyReleased && released;
        }
    }
    auto& groupOwner = scratch->actionResourceOwnerContext;
    while (groupOwner.groupSlicesCommitted != 0) {
        const std::uint32_t index = groupOwner.groupSlicesCommitted - 1u;
        if (!engine.timelinePool.RollbackCommittedScheduleGroupSlice(
                &scratch->queueCommittedGroupSlices[index])) {
            released = false;
            break;
        }
        --groupOwner.groupSlicesCommitted;
    }
    bool preparedGroupsResolved = true;
    for (std::uint32_t index = scratch->queueGroupSliceCount;
         index-- > groupOwner.groupSlicesCommitted;) {
        if (!scratch->queueGroupSlices[index].Valid()) {
            continue;
        }
        preparedGroupsResolved =
            engine.timelinePool.CancelPreparedScheduleGroupSlice(
                &scratch->queueGroupSlices[index]) &&
            preparedGroupsResolved;
    }
    if (groupOwner.groupSlicesCommitted == 0 && preparedGroupsResolved) {
        scratch->queueGroupSliceCount = 0;
    } else {
        released = false;
    }
    if (scratch->queueTransactions.Valid()) {
        released = engine.timelinePool.CancelPreparedTransactionBatch(
                       &scratch->queueTransactions) &&
                   released;
    }
    if (scratch->queueArmGroupPrepared) {
        released = engine.armGroups.CancelPrepared(
                       scratch->queueArmGroup) &&
                   released;
        scratch->queueArmGroupPrepared = false;
        scratch->queueArmGroup = {};
    }
    if (scratch->queueInitialLaneArmGroupPrepared) {
        const bool cancelled = engine.armGroups.CancelPrepared(
            scratch->queueInitialLaneArmGroup);
        released = cancelled && released;
        if (cancelled) {
            scratch->queueInitialLaneArmGroupPrepared = false;
            scratch->queueInitialLaneArmGroup = {};
            if (scratch->row != nullptr)
                scratch->row->QueuePayload().queueInitialLaneArmGroup = {};
        }
    }
    if (scratch->row != nullptr) {
        auto& row = *scratch->row;
        const std::uint64_t observed = engine.mixer.BlocksRendered();
        bool sourceArmsResolved = true;
        harken::TimelineArmToken firstRemaining{};
        const std::uint32_t sourceArmCount = row.HasFeatureArrays() ? std::min(
            scratch->queueSourceControlArmCount,
            static_cast<std::uint32_t>(row.QueueFiling().queueTransitionGroupArms.size())) : 0u;
        for (std::uint32_t index = sourceArmCount; index-- > 0;) {
            auto& token = row.QueueFiling().queueTransitionGroupArms[index];
            if (!token.Valid()) {
                continue;
            }
            // ReserveGrouped creates PendingApply arms, so CancelPrepared
            // alone cannot release them after a continuation refusal.
            bool armResolved = engine.timelineArms.CancelPrepared(token);
            if (!armResolved) {
                armResolved = DropTimelineArm(engine, token, observed);
            }
            if (armResolved) {
                token = {};
            } else {
                sourceArmsResolved = false;
                firstRemaining = token;
            }
        }
        if (sourceArmsResolved) {
            if (row.HasFeatureArrays()) row.QueuePayload().queueSourceArm = {};
            if (row.HasFeatureArrays()) row.QueueFiling().queueSourceControlArmCount = 0;
            row.ClearQueueSourcePrograms();
            scratch->queueSourceControlArmCount = 0;
        } else {
            row.QueuePayload().queueSourceArm = firstRemaining;
            row.QueueFiling().queueSourceControlArmCount = sourceArmCount;
            scratch->queueSourceControlArmCount = sourceArmCount;
            released = false;
        }
        // A continuation can fail while materializing the successor group,
        // before its voice-start bookkeeping count is published.  Sweep any
        // remaining producer-only group arms so a partially built row cannot
        // retain a Prepared token outside the source-arm count.
        const std::uint32_t groupArmCount = row.HasFeatureArrays() ? std::min(
            row.QueueFiling().queueTransitionGroupArmCount,
            static_cast<std::uint32_t>(row.QueueFiling().queueTransitionGroupArms.size())) : 0u;
        for (std::uint32_t index = sourceArmCount; index < groupArmCount;
             ++index) {
            auto& token = row.QueueFiling().queueTransitionGroupArms[index];
            if (!token.Valid()) continue;
            harken::ArmState state = harken::ArmState::Free;
            if (!engine.timelineArms.State(token, &state)) {
                token = {};
                continue;
            }
            if (state == harken::ArmState::Prepared &&
                engine.timelineArms.CancelPrepared(token)) {
                token = {};
            }
        }
    } else {
        scratch->queueSourceControlArmCount = 0;
    }
    scratch->queueSourceCommandCount = 0;
    if (scratch->queueTransitionPrepared) {
        released = engine.transitionInstances.CancelPreparedAcquire(
                       scratch->queueTransition) &&
                   released;
        scratch->queueTransitionPrepared = false;
        scratch->queueTransition = {};
    }
    if (scratch->queueSuccessorCompletionMutationCount != 0) {
        if (scratch->queueSuccessorCompositeOwnerPrepared) {
            for (std::uint32_t index =
                     scratch->queueSuccessorCompletionMutationCount;
                 index-- > 0;) {
                harken::KnownScheduleLeafV1 leaf{};
                released = engine.compositeCompletionOwners.
                               CapturePreparedLeaf(
                                   scratch->queueSuccessorCompositeOwner,
                                   index, &leaf) &&
                           (clearCompletionMutation(
                               scratch->queueSuccessorVoiceStarts[index],
                               {leaf.occurrence,
                                 leaf.predicate.owner}) ||
                            executorOwnsVoiceOwners) &&
                           released;
            }
        } else if (scratch->queueSuccessorCompletionMutationCount == 1 &&
                   scratch->queueSuccessorVoiceStartCount != 0) {
            released = (clearCompletionMutation(
                           scratch->queueSuccessorVoiceStarts[0],
                           {scratch->queueSuccessorOccurrence,
                             scratch->queueSuccessorOwner}) ||
                        executorOwnsVoiceOwners) &&
                        released;
        } else {
            released = false;
        }
        scratch->queueSuccessorCompletionMutationCount = 0;
    }
    if (scratch->queueSuccessorCompletionOwnerPinned) {
        released = (engine.timelineOccurrences.RollbackCompletionOwnerPinExact(
                       scratch->queueSuccessorOccurrence,
                       scratch->queueSuccessorOwner) ||
                     executorOwnsVoiceOwners) &&
                    released;
        scratch->queueSuccessorCompletionOwnerPinned = false;
    }
    if (scratch->queueSuccessorCompositeOwnerPrepared) {
        released = engine.compositeCompletionOwners.CancelPrepared(
                       scratch->queueSuccessorCompositeOwner) &&
                   released;
        scratch->queueSuccessorCompositeOwnerPrepared = false;
        scratch->queueSuccessorCompositeOwner = {};
    }
    for (std::uint32_t index =
             scratch->queueSuccessorVoiceStartCount;
         index-- > 0;) {
        if (scratch->queueSuccessorVoiceStarts[index].prepared) {
            released = CancelPreparedTimelineVoiceStart(
                           engine,
                           &scratch->queueSuccessorVoiceStarts[index]) &&
                       released;
        }
    }
    scratch->queueSuccessorVoiceStartCount = 0;
    for (std::uint32_t index =
             scratch->queueSuccessorLeafOccurrenceCount;
         index-- > 0;) {
        auto& token = scratch->queueSuccessorLeafOccurrences[index];
        if (scratch->queueSuccessorLeafOccurrencesPrepared[index]) {
            released = engine.timelineOccurrences.CancelPreparedAcquire(token) && released;
            scratch->queueSuccessorLeafOccurrencesPrepared[index] = false;
        } else if (token.generation != 0) {
            auto context = harken::EngineActionPlayScratch::PreparedOccurrenceOwnerContext{
                &engine.timelineOccurrences, &token, nullptr};
            released = CancelPreparedOccurrenceOwner(&context) && released;
        }
    }
    scratch->queueSuccessorLeafOccurrenceCount = 0;
    if (scratch->queueSuccessorOccurrencePrepared ||
        scratch->queueSuccessorOccurrence.generation != 0) {
        auto context = harken::EngineActionPlayScratch::PreparedOccurrenceOwnerContext{
            &engine.timelineOccurrences, &scratch->queueSuccessorOccurrence,
            &scratch->queueSuccessorOccurrencePrepared,
            scratch->queueSuccessorCompletionOwnerPinned ? &scratch->queueSuccessorOwner
                                                        : nullptr,
            engine.mixer.BlocksRendered()};
        const bool occurrenceReleased = CancelPreparedOccurrenceOwner(&context);
        released = occurrenceReleased && released;
        if (occurrenceReleased) scratch->queueSuccessorCompletionOwnerPinned = false;
    }
    if (scratch->queueSuccessorDecision.Valid()) {
        released = engine.decisions.CancelPreparedReservation(
                       &scratch->queueSuccessorDecision) &&
                   released;
    }
    if (scratch->queueCompletionMutationCount != 0) {
        if (scratch->queueCurrentCompositeOwnerPrepared) {
            for (std::uint32_t index =
                     scratch->queueCompletionMutationCount;
                 index-- > 0;) {
                harken::KnownScheduleLeafV1 leaf{};
                released = engine.compositeCompletionOwners.
                               CapturePreparedLeaf(
                                   scratch->queueCurrentCompositeOwner,
                                   index, &leaf) &&
                           (clearCompletionMutation(
                               scratch->voiceStarts[index],
                               {leaf.occurrence, leaf.predicate.owner}) ||
                            executorOwnsVoiceOwners) &&
                           released;
            }
        } else if (scratch->queueCompletionMutationCount == 1 &&
                   scratch->voiceStartCount != 0) {
            released = (clearCompletionMutation(
                           scratch->voiceStarts[0],
                           {scratch->queueCurrentOccurrence,
                             scratch->queueCurrentOwner}) ||
                        executorOwnsVoiceOwners) &&
                       released;
        } else {
            released = false;
        }
        scratch->queueCompletionMutationCount = 0;
    }
    if (scratch->queueCompletionOwnerPinned) {
        harken::CompletionOwnerRef currentOwner{};
        const bool ownerPresent = engine.timelineOccurrences.CaptureCompletionOwner(
            scratch->queueCurrentOccurrence, &currentOwner) &&
            currentOwner.kind != harken::CompletionOwnerKind::None;
        const bool unpinned =
            !ownerPresent ||
            engine.timelineOccurrences.RollbackCompletionOwnerPinExact(
                scratch->queueCurrentOccurrence,
                scratch->queueCurrentOwner) || executorOwnsVoiceOwners;
        released = unpinned && released;
        if (unpinned) scratch->queueCompletionOwnerPinned = false;
    }
    if (scratch->queueCurrentCompositeOwnerPrepared) {
        released = engine.compositeCompletionOwners.CancelPrepared(
                       scratch->queueCurrentCompositeOwner) &&
                   released;
        scratch->queueCurrentCompositeOwnerPrepared = false;
        scratch->queueCurrentCompositeOwner = {};
    }
    for (std::uint32_t index = scratch->voiceStartCount;
         index-- > 0;) {
        if (scratch->voiceStarts[index].prepared) {
            released = CancelPreparedTimelineVoiceStart(
                           engine, &scratch->voiceStarts[index]) &&
                       released;
        }
    }
    for (std::uint32_t index =
             scratch->queueCurrentLeafOccurrenceCount;
         index-- > 0;) {
        auto& token = scratch->queueCurrentLeafOccurrences[index];
        if (scratch->queueCurrentLeafOccurrencesPrepared[index]) {
            released = engine.timelineOccurrences.CancelPreparedAcquire(token) && released;
            scratch->queueCurrentLeafOccurrencesPrepared[index] = false;
        } else if (token.generation != 0) {
            auto context = harken::EngineActionPlayScratch::PreparedOccurrenceOwnerContext{
                &engine.timelineOccurrences, &token, nullptr};
            released = CancelPreparedOccurrenceOwner(&context) && released;
        }
    }
    scratch->queueCurrentLeafOccurrenceCount = 0;
    const bool executorHasTreeState =
        scratch->playableTreeExecutor.Committed() ||
        scratch->playableTreeExecutor.OwnerTokenCount() != 0 ||
        scratch->playableTreeExecutor.InstanceReservationCount() != 0 ||
        scratch->playableTreeExecutor.ContainerReservationCount() != 0;
    if (executorHasTreeState) {
        released = scratch->playableTreeExecutor.Cancel(
                       engine.playableInstances) &&
                   released;
    }
    if (scratch->queueCurrentOccurrencePrepared) {
        auto context = harken::EngineActionPlayScratch::PreparedOccurrenceOwnerContext{
            &engine.timelineOccurrences, &scratch->queueCurrentOccurrence,
            &scratch->queueCurrentOccurrencePrepared,
            scratch->queueCompletionOwnerPinned ? &scratch->queueCurrentOwner
                                                : nullptr,
            engine.mixer.BlocksRendered()};
        const bool occurrenceReleased = CancelPreparedOccurrenceOwner(&context);
        released = occurrenceReleased && released;
        if (occurrenceReleased) scratch->queueCompletionOwnerPinned = false;
    } else if (scratch->queueCurrentOccurrence.generation != 0) {
        auto context = harken::EngineActionPlayScratch::PreparedOccurrenceOwnerContext{
            &engine.timelineOccurrences, &scratch->queueCurrentOccurrence,
            nullptr,
            scratch->queueCompletionOwnerPinned ? &scratch->queueCurrentOwner
                                                : nullptr,
            engine.mixer.BlocksRendered()};
        const bool occurrenceReleased = CancelPreparedOccurrenceOwner(&context);
        released = occurrenceReleased && released;
        if (released) scratch->queueCompletionOwnerPinned = false;
    }
    if (scratch->queueDecision.Valid()) {
        const bool cancelled = engine.decisions.CancelPreparedReservation(
            &scratch->queueDecision);
        bool resolved = cancelled;
        if (!resolved && scratch->row != nullptr && scratch->row->HasFeatureArrays() &&
            scratch->row->QueueFiling().queueDecision.Valid()) {
            const auto token = scratch->row->QueueFiling().queueDecision;
            resolved = TransferDecisionRetirement(engine, token, !scratch->row->QueueFiling().queueDecisionCommitted);
            if (resolved) scratch->row->QueueFiling().queueDecision = {};
        }
        released = resolved && released;
    }
    if (scratch->queueInstance.Valid()) {
        released = engine.CancelOriginalQueueAcquire(
                       &scratch->queueInstance) &&
                   released;
    }
    if (scratch->queueInstanceCommitted.Valid()) {
        released = engine.ReleaseOriginalQueue(
                       scratch->queueInstanceCommitted) &&
                   released;
        if (released) scratch->queueInstanceCommitted = {};
    }
    if (scratch->queueParentInstance.Valid()) {
        released = engine.CancelOriginalQueueAcquire(
                       &scratch->queueParentInstance) &&
                   released;
    }
    if (scratch->queueParentInstanceCommitted.Valid()) {
        released = engine.ReleaseOriginalQueue(
                       scratch->queueParentInstanceCommitted) &&
                   released;
        if (released) scratch->queueParentInstanceCommitted = {};
    }
    for (std::uint32_t index = scratch->selectionPlayCount;
         index-- > 0;) {
        if (scratch->selectionPlays[index].Valid()) {
            released = engine.selectionMemory.CancelPreparedPlay(
                           &scratch->selectionPlays[index]) ==
                           harken::SelectionMemoryStatusV1::Ok &&
                       released;
        }
    }
    released = scratch->storage.musicSelection.CancelPrepared(engine.selectionMemory) && released;
    if (!executorResolved ||
        scratch->playableTreeExecutor.OwnerTokenCount() != 0) {
        executorResolved =
            scratch->playableTreeExecutor.RollbackCommitted(
                engine.playableInstances);
        if (executorResolved && executorRollbackRequired &&
            !queueStopOccupancyReleased && scratch->row != nullptr &&
            scratch->row->queueMode) {
            queueStopOccupancyReleased = ReleaseQueueStopOccupancy(
                engine, *scratch->row, engine.mixer.BlocksRendered());
            released = queueStopOccupancyReleased && released;
        }
    }
    released = executorResolved && released;
    if (!released ||
        scratch->playableTreeExecutor.OwnerTokenCount() != 0) {
        if (!deferredOwner.active && scratch->row != nullptr &&
            scratch->row->phase == harken::EnginePlayableStartPhase::Free &&
            (!scratch->row->HasFeatureArrays() || !scratch->row->QueueFiling().queueDecision.Valid()) &&
            (!scratch->row->HasFeatureArrays() || scratch->row->QueuePayload().queueCurrentOccurrence.generation == 0 ||
             engine.timelineOccurrences.StageOf(
                 scratch->row->QueuePayload().queueCurrentOccurrence) ==
                 harken::OccurrenceStage::Free)) {
            if (ResetPlayableStartRow(engine, *scratch->row) ==
                PlayableStartResetResult::Fault)
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
        return false;
    }
    if (!ReleaseCancelledFrontierServices(engine, *scratch)) return false;
    if (scratch->row != nullptr) {
        if (ResetPlayableStartRow(engine, *scratch->row,
                                  deferredOwner.active ? scratch : nullptr) !=
            PlayableStartResetResult::Released) return false;
    }
    if (!ReleaseImmediateActionPlayableLease(engine, scratch, plan)) return false;
    if (deferredOwner.active) {
        scratch->row = nullptr;
        deferredOwner.rowReleased = true;
        return FinishOrdinaryDeferredRollback(engine, *scratch);
    }
    return ResetImmediateActionPlayScratch(engine, scratch) && hadReservation;
}

bool ReleaseImmediateActionPlay(
    harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch) noexcept {
    return ReleaseImmediateActionPlay(engine, scratch, nullptr);
}

bool ValidatePreparedNestedQueueCurrent(
    ImmediateActionPlan& plan, std::uint32_t preparedCount,
    const harken::EnginePlayableServiceRow& row) noexcept {
    auto& engine = *plan.engine;
    if (!row.actionPrepared || !row.parentService.Valid() || !IsInitialQueueTimingOnlyCurrent(row) ||
        row.PendingImmediateCohortRoot() != plan.rootHandle ||
        row.queueInitialCohortEntryFrame != plan.admittedImmediateFrame ||
        !engine.playablePartitions.Owns(row.partition, row.identity)) return false;
    const harken::EngineActionPlayScratch* source = nullptr;
    const harken::EngineFrontierQueueOwnerContext* queue = nullptr;
    for (std::uint32_t playIndex = 0; playIndex < preparedCount; ++playIndex) {
        const auto* candidate = FindImmediateActionPlay(plan, playIndex);
        if (candidate == nullptr) return false;
        for (std::uint32_t index = 0; index < candidate->frontierQueueCount; ++index) {
            const auto& context = candidate->storage.frontierQueues[index];
            if (engine.ResolvePlayableService(context.service) != &row) continue;
            if (queue != nullptr) return false;
            queue = &context;
            source = candidate;
        }
    }
    if (queue == nullptr || source == nullptr || source->row == nullptr ||
        queue->engine != &engine || queue->hasSuccessor != row.queueSignalOnlyNoOverlap || !queue->prepared.Valid() ||
        queue->prepared.Token().slot != row.queueInstance.slot ||
        queue->prepared.Token().generation != row.queueInstance.generation ||
        source->row->invocation != row.invocation ||
        source->row->invocationGeneration != row.invocationGeneration ||
        !source->row->pendingImmediateEntry) return false;
    const auto& current = queue->current;
    if (current.engine != &engine || engine.ResolvePlayableService(current.service) != &row ||
        !current.decision.Valid() || current.decisionCommitted || current.canonicalInitial ||
        current.decision.Token().slot != row.QueueFiling().queueDecision.slot ||
        current.decision.Token().generation != row.QueueFiling().queueDecision.generation ||
        !current.occurrencePrepared || current.occurrence.slot != row.QueuePayload().queueCurrentOccurrence.slot ||
        current.occurrence.generation != row.QueuePayload().queueCurrentOccurrence.generation ||
        current.leafCount != 1 || current.mutationCount != 1 || !current.ownerPinned ||
        current.compositePrepared || current.composite.Valid() ||
        !harken::SameCompletionOwner(current.owner, row.QueuePayload().queueCurrentCompletion.owner)) return false;
    const harken::EnginePreparedTimelineVoiceStart* prepared = nullptr;
    for (std::uint32_t index = 0; index < source->voiceStartCount; ++index)
        if (current.voices[0] == &source->voiceStarts[index]) {
            if (prepared != nullptr) return false;
            prepared = &source->voiceStarts[index];
        }
    if (prepared == nullptr || !prepared->prepared || !prepared->voiceOwnershipHeld ||
        !prepared->ledgerOwnershipHeld || !prepared->armOwnershipHeld ||
        !prepared->completionProgressBound ||
        prepared->progressOccurrence.slot != current.occurrence.slot ||
        prepared->progressOccurrence.generation != current.occurrence.generation ||
        !prepared->arm.Valid() || prepared->renderHandle == 0) return false;
    const auto slot = row.QueuePayload().queueCurrentScheduleBase;
    const auto base = engine.playableStorage.MemberBase(row.partition.slot);
    if (slot < base || slot - base >= engine.playableStorage.memberStride) return false;
    const auto& physical = engine.ReadPlayableMember(slot).completion;
    const auto* terminal = engine.sourceTerminals.Resolve(physical.source);
    const auto* arm = engine.timelineArms.Resolve(prepared->arm);
    const auto* voice = engine.voices.Resolve(prepared->renderHandle);
    const auto* progress = engine.timelineOccurrences.CompletionProgressOf(current.occurrence);
    const auto sameArm = [&](harken::TimelineArmToken token) {
        return token.slot == prepared->arm.slot && token.generation == prepared->arm.generation &&
            token.renderSlot == prepared->arm.renderSlot &&
            token.renderGeneration == prepared->arm.renderGeneration;
    };
    harken::EngineTimelineVoiceInstallIdentity installation{};
    harken::CompletionMutationBinding mutation{};
    harken::CompletionOwnerRef owner{};
    harken::CompletionProgressSnapshot snapshot{};
    if (terminal == nullptr || terminal->render != prepared->renderHandle ||
        terminal->leaf != physical.leafInstance || terminal->acceptedEpoch != physical.leafEpoch ||
        terminal->controller != row.rootInstance ||
        engine.ResolveSourceResourceOwner(terminal->resourceOwner) != &row ||
        physical.source.slot != prepared->sourceTerminal.slot ||
        physical.source.generation != prepared->sourceTerminal.generation ||
        engine.ReadPlayableMember(slot).render != prepared->renderHandle ||
        !sameArm(engine.ReadPlayableMember(slot).arm) ||
        terminal->release.slot != prepared->releaseObserver.slot ||
        terminal->release.targetSequence != prepared->releaseObserver.targetSequence ||
        arm == nullptr || arm->programGeneration != physical.leafInstance ||
        arm->target != prepared->armPreparation.target ||
        !engine.CaptureTimelineVoiceInstallIdentity(prepared->renderHandle, &installation) ||
        installation.rootInstance != source->row->rootInstance ||
        !sameArm(installation.startArm) || installation.target != arm->target ||
        !engine.ledger.CaptureCompletionMutationForSlot(prepared->ledgerSlot, &mutation) ||
        !harken::SameCompletionMutationBinding(mutation, {current.occurrence, current.owner}) ||
        !engine.timelineOccurrences.CaptureCompletionOwner(current.occurrence, &owner) ||
        !harken::SameCompletionOwner(owner, current.owner) || progress == nullptr || voice == nullptr ||
        voice->completionProgress != progress || prepared->voicePreparation.completionProgress != progress ||
        voice->completionOccurrence.slot != current.occurrence.slot ||
        voice->completionOccurrence.generation != current.occurrence.generation ||
        voice->completionRenderGeneration != prepared->arm.renderGeneration ||
        !harken::CaptureCompletionProgressExact(*progress, current.occurrence,
            prepared->arm.renderGeneration, &snapshot) ||
        snapshot.logicalOutputFramesProduced != row.QueuePayload().queueCurrentCompletion.progressBaselineOutputFrames ||
        snapshot.playbackFactsRevision != row.QueuePayload().queueCurrentCompletion.playbackFactsRevision) return false;
    const auto* instance = source->playableTreeExecutor.FindPreparedInstanceToken(
        physical.leafInstance);
    if (instance == nullptr || !instance->Valid() ||
        instance->Parent() != row.ownerInstance ||
        instance->ScheduleEpoch() != physical.leafEpoch) return false;
    const auto* key = engine.timelineOccurrences.KeyOf(current.occurrence);
    return key != nullptr && key->arrangingInstance == row.ownerInstance &&
        row.QueuePayload().queueCurrentCompletion.occurrence.slot == current.occurrence.slot &&
        row.QueuePayload().queueCurrentCompletion.occurrence.generation == current.occurrence.generation &&
        row.QueuePayload().queueCurrentCompletion.renderGeneration == prepared->arm.renderGeneration &&
        row.QueuePayload().queueCurrentCompletion.absoluteLogicalStartFrame == row.startFrame &&
        row.QueuePayload().queueCurrentCompletion.absoluteLogicalCompleteFrame == row.QueuePayload().queueCompletionFrame;
}

// Keep every Play for commit and rollback. Only the entry lane excludes
// new sources already claimed by an immediate Stop in this firing.
std::uint32_t SelectInitialActionEntries(ImmediateActionPlan& plan) noexcept {
    auto count = plan.preparedPlayCount;
    if (!plan.originalPlainSoundRoute || plan.stopCaptureCount == 0) return count;
    for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
        auto* play = FindImmediateActionPlay(plan, index);
        if (!play || !play->prepared || !play->row || !play->row->actionPrepared ||
            !play->row->pendingImmediateEntry || !play->row->InvocationValid() ||
            play->row->Invocation().actionFiring != plan.rootHandle ||
            play->row->PendingImmediateCohortRoot() != plan.rootHandle) continue;
        for (std::uint32_t capture = 0; capture < plan.stopCaptureCount; ++capture) {
            const auto& stop = plan.engine->actionStopScratch[capture];
            if (stop.prepared && !stop.scheduledControl && stop.row == play->row &&
                play->plannedStepIndex < stop.plannedStepIndex) {
                play->plainStartCancelled = true;
                --count;
                break;
            }
        }
    }
    return count;
}

bool ComputeInitialActionLaneDemand(
    ImmediateActionPlan& plan, std::uint32_t preparedCount,
    harken::ImmediateLaneDemand* out) noexcept {
    if (plan.engine == nullptr || out == nullptr ||
        plan.engine->config.blockFrames == 0) return false;
    auto& engine = *plan.engine;
    auto& eventQuanta = engine.initialLaneDemandEventQuantaScratch;
    auto& groupQuanta = engine.initialLaneDemandGroupQuantaScratch;
    std::uint32_t eventCount = 0;
    std::uint32_t groupCount = 0;
    std::uint32_t memberCount = 0;
    bool hasFrontierCoordinator = false;
    const auto addEvent = [&](std::uint64_t frame,
            harken::ImmediateLaneTimeDomain domain = harken::ImmediateLaneTimeDomain::RelativeToAnchor) {
        if (frame == UINT64_MAX || eventCount >= eventQuanta.size())
            return false;
        eventQuanta[eventCount++] = {domain, frame / engine.config.blockFrames};
        return true;
    };
    const auto addGroup = [&](std::uint64_t relativeFrame) {
        if (relativeFrame == UINT64_MAX || groupCount >= groupQuanta.size())
            return false;
        groupQuanta[groupCount++] = {harken::ImmediateLaneTimeDomain::RelativeToAnchor,
            relativeFrame / engine.config.blockFrames};
        return true;
    };
    for (std::uint32_t index = 0; index < preparedCount; ++index) {
        auto* play = FindImmediateActionPlay(plan, index);
        if (play == nullptr || play->row == nullptr ||
            !play->row->pendingImmediateEntry || play->plainStartCancelled) continue;
        auto& row = *play->row;
        const auto firstEvent = eventCount;
        const auto firstGroup = groupCount;
        const auto leaves = row.variableControlIndependentFrontier
            ? row.scheduleLeafCount : std::max(1u, row.scheduleLeafCount);
        for (std::uint32_t leaf = 0; leaf < leaves; ++leaf) {
            const harken::ProgramView* program = nullptr;
            if (row.variableControlIndependentFrontier) {
                std::size_t logicalSlot = 0;
                std::size_t physicalSlot = 0;
                if (!ResolveImmediateInitialMemberSlots(engine, row, leaf,
                        &logicalSlot, &physicalSlot)) return false;
                program = ResolveInitialMemberProgram(engine, logicalSlot);
            } else if (row.HasFeatureArrays() && row.QueuePayload().queueCurrentProgramBank != nullptr) {
                program = ResolveQueueCurrentProgram(row, leaf);
                if (program == nullptr) return false;
            } else if (row.scheduleLeafCount <= 1u) {
                program = &row.schedule;
            } else {
                const auto bases = StorageBasesForRow(engine, row);
                program = ResolveInitialMemberProgram(engine, bases.member + leaf);
            }
            std::uint64_t base = 0, due = 0;
            if (program == nullptr || !ResolvePendingImmediateLeafFrame(row, *program, 0, &base, &due) ||
                !addEvent(due, row.pendingImmediateTimeDomain)) return false;
        }
        if (play->variableControlCommitted || play->variableControl) {
            hasFrontierCoordinator = true;
            std::uint32_t controls = 1u +
                static_cast<std::uint32_t>(
                    play->variableControlDiscreteDecision.Valid()) +
                static_cast<std::uint32_t>(
                    play->variableControlContinuousDecision.Valid());
            for (std::uint32_t side = 0;
                 side < play->variableControlNestedVariableControlCount;
                 ++side)
                controls += static_cast<std::uint32_t>(
                    play->variableControlNestedDecisions[side].Valid()) +
                    static_cast<std::uint32_t>(
                        play->storage.nestedContinuousDecisions[side].Valid());
            for (std::uint32_t control = 0; control < controls; ++control)
                if (!addEvent(0) || !addGroup(0)) return false;
            if (leaves > eventQuanta.size() - memberCount) return false;
            memberCount += leaves;
            auto& receiver = row.privateImmediateEntry;
            const auto resultCount = static_cast<std::uint64_t>(eventCount - firstEvent) + groupCount - firstGroup;
            if (receiver.Valid() || !receiver.results.empty() || resultCount > UINT32_MAX) return false;
            receiver.shape.capacity = static_cast<std::uint32_t>(resultCount);
        }
    }
    bool hasInitialQueueHolder = false;
    for (const auto& holder : engine.playableServices) {
        if (!holder.queueTimingPending ||
            holder.PendingImmediateCohortRoot() != plan.rootHandle) continue;
        if (IsInitialRootQueueTimingOnlyCurrent(holder)) {
            const auto* source = preparedCount == 1 ? FindImmediateActionPlay(plan, 0) : nullptr;
            harken::CompletionMutationBinding mutation{}, expectedMutation{};
            harken::PlayableInstanceHandle currentLeaf = 0;
            if (!CaptureInitialRootQueueCurrentMutation(engine, holder, &expectedMutation, &currentLeaf) ||
                source == nullptr || source->row != &holder || source->voiceStartCount != 1 ||
                !source->voiceStarts[0].prepared || !source->voiceStarts[0].ledgerOwnershipHeld ||
                !source->voiceStarts[0].voiceOwnershipHeld || !source->voiceStarts[0].armOwnershipHeld ||
                !ValidateInitialRootQueueCurrent(engine, holder) ||
                !engine.ledger.CaptureCompletionMutationForSlot(source->voiceStarts[0].ledgerSlot, &mutation) ||
                !harken::SameCompletionMutationBinding(mutation, expectedMutation)) return false;
            std::uint32_t sourceInstances = 0;
            for (std::uint32_t instance = 0;
                 instance < source->playableTreeExecutor.InstanceReservationCount(); ++instance)
                sourceInstances += source->playableTreeExecutor.PreparedInstanceHandle(instance) == currentLeaf &&
                    source->playableTreeExecutor.PreparedInstanceEpoch(instance) != 0;
            if (sourceInstances != 1 || source->instance.Handle() != holder.ownerInstance ||
                source->instance.ScheduleEpoch() != holder.ownerEpoch) return false;
            hasInitialQueueHolder = true;
            continue;
        }
        if (IsInitialQueueTimingOnlyCurrent(holder)) {
            if ((holder.queueNaturalEnd || !holder.arm.Valid()) &&
                !ValidatePreparedNestedQueueCurrent(plan, preparedCount, holder)) return false;
            continue;
        }
        hasInitialQueueHolder = true;
        if (!holder.BelongsToImmediateCohort(plan.rootHandle) ||
            holder.queueInitialCohortEntryFrame !=
                plan.admittedImmediateFrame ||
            !holder.QueuePayload().queueUnplacedCredit.Valid() ||
            holder.QueuePayload().queueUnplacedDemand.groupHeaders !=
                holder.QueuePayload().queueUnplacedGroupCount ||
            holder.QueuePayload().queueUnplacedDemand.transactions !=
                holder.QueuePayload().queueUnplacedTransactionCount ||
            holder.QueuePayload().queueUnplacedGroupCount >
                holder.QueuePayload().queueUnplacedGroupFrames.size()) return false;
        const auto* bank = holder.QueueFiling().queueSuccessorProgramBank;
        if (holder.QueuePayload().queueUnplacedTransactionCount != 0 &&
            (bank == nullptr || bank->published ||
             bank->programCount != holder.QueuePayload().queueUnplacedTransactionCount))
            return false;
        const auto firstEvent = eventCount;
        const auto firstGroup = groupCount;
        std::uint32_t holderEvents = 0;
        for (std::uint32_t programIndex = 0;
             programIndex < holder.QueuePayload().queueUnplacedTransactionCount;
             ++programIndex) {
            const auto& program = bank->schedules[programIndex];
            if (program.events == nullptr || program.eventCount == 0)
                return false;
            for (std::uint32_t event = 0; event < program.eventCount;
                 ++event) {
                const auto offset = program.events[event].frameOffsetFromEntry;
                if (offset < 0 || static_cast<std::uint64_t>(offset) >
                        UINT64_MAX - program.entryAnchorFrame)
                    return false;
                const auto frame = program.entryAnchorFrame +
                    static_cast<std::uint64_t>(offset);
                if (frame < plan.admittedImmediateFrame ||
                    !addEvent(frame - plan.admittedImmediateFrame))
                    return false;
                ++holderEvents;
            }
        }
        if (holderEvents != holder.QueuePayload().queueUnplacedDemand.events)
            return false;
        for (std::uint32_t group = 0;
             group < holder.QueuePayload().queueUnplacedGroupCount; ++group) {
            const auto frame = holder.QueuePayload().queueUnplacedGroupFrames[group];
            const auto actualMembers = holder.queueFirstContinuationLane && group == 0u
                ? holder.QueuePayload().queueInitialCurrentDelayedCount : holder.QueueFiling().queueTransitionGroupArmCount;
            if (frame < plan.admittedImmediateFrame ||
                !addGroup(frame - plan.admittedImmediateFrame) ||
                actualMembers > eventQuanta.size() - memberCount) return false;
            memberCount += actualMembers;
        }
        if (holder.queueFirstContinuationLane) {
            const auto continuationFrame = holder.QueuePayload().queueUnplacedGroupFrames[1];
            if (continuationFrame < plan.admittedImmediateFrame ||
                !addEvent(continuationFrame - plan.admittedImmediateFrame) ||
                !addGroup(continuationFrame - plan.admittedImmediateFrame)) return false;
        } else if (plan.playCount != 0) {
            const auto* root = FindImmediateActionPlay(plan, 0);
            if (root != nullptr && root->row != nullptr &&
                root->row->variableControlIndependentFrontier) {
                const auto frame = holder.QueuePayload().queueUnplacedGroupFrames[0];
                if (frame < plan.admittedImmediateFrame ||
                    !addEvent(frame - plan.admittedImmediateFrame) ||
                    !addGroup(frame - plan.admittedImmediateFrame))
                    return false;
            }
        }
        bool receiverFound = false;
        for (std::uint32_t index = 0; index < preparedCount; ++index) {
            auto* play = FindImmediateActionPlay(plan, index);
            if (play == nullptr || play->row == nullptr || !play->row->pendingImmediateEntry ||
                (!play->variableControlCommitted && !play->variableControl) ||
                !MatchesPrivateVcProducerService(engine, holder, *play->row)) continue;
            auto& receiver = play->row->privateImmediateEntry;
            const auto resultCount = static_cast<std::uint64_t>(receiver.shape.capacity) +
                eventCount - firstEvent + groupCount - firstGroup;
            if (receiverFound || resultCount > UINT32_MAX) return false;
            receiver.shape.capacity = static_cast<std::uint32_t>(resultCount);
            receiverFound = true;
        }
    }
    if (plan.originalPlainSoundRoute) {
        if (hasInitialQueueHolder || hasFrontierCoordinator || groupCount != 0 || memberCount != 0)
            return false;
        for (std::uint32_t capture = 0; capture < plan.stopCaptureCount; ++capture) {
            const auto& stop = engine.actionStopScratch[capture].authoredStop;
            auto slot = stop.firstResource;
            for (std::uint32_t count = 0; count < stop.resourceCount; ++count) {
                if (slot >= engine.authoredStopResources.size()) return false;
                const auto& resource = engine.authoredStopResources[slot];
                if (resource.originalPlainSelected) {
                    if (resource.originalPlainCohort != plan.rootHandle ||
                        resource.originalPlainEventCapacity > eventQuanta.size() - eventCount) return false;
                    eventCount += resource.originalPlainEventCapacity;
                }
                slot = resource.nextResource;
            }
        }
        if (eventCount == 0 || eventCount > engine.immediateActionLane.EventsPerAttempt()) return false;
        *out = {eventCount, 0, 0, eventCount};
        return true;
    }
    if (hasInitialQueueHolder && !hasFrontierCoordinator &&
        (!addEvent(0) || !addGroup(0))) return false;
    if (eventCount == 0) return false;
    std::uint32_t bucketCount = 0;
    for (std::uint32_t event = 0; event < eventCount; ++event) {
        const auto quantum = eventQuanta[event];
        bool prior = false;
        for (std::uint32_t earlier = 0; earlier < event; ++earlier)
            prior = prior || eventQuanta[earlier] == quantum;
        if (prior) continue;
        std::uint32_t sameEvents = 0;
        std::uint32_t sameGroups = 0;
        for (std::uint32_t item = 0; item < eventCount; ++item)
            sameEvents += eventQuanta[item] == quantum;
        for (std::uint32_t item = 0; item < groupCount; ++item)
            sameGroups += groupQuanta[item] == quantum;
        if (sameEvents > engine.immediateActionLane.MaxEventsPerQuantum() ||
            sameGroups > engine.config.maxScheduleGroupHeadersPerPage)
            return false;
        ++bucketCount;
    }
    for (std::uint32_t group = 0; group < groupCount; ++group) {
        const auto quantum = groupQuanta[group];
        bool prior = false;
        for (std::uint32_t item = 0; item < eventCount; ++item)
            prior = prior || eventQuanta[item] == quantum;
        for (std::uint32_t item = 0; item < group; ++item)
            prior = prior || groupQuanta[item] == quantum;
        if (prior) continue;
        std::uint32_t sameGroups = 0;
        for (std::uint32_t item = 0; item < groupCount; ++item)
            sameGroups += groupQuanta[item] == quantum;
        if (sameGroups > engine.config.maxScheduleGroupHeadersPerPage)
            return false;
        ++bucketCount;
    }
    // Entry results outlive the lane. Reserve only the entry's actual event/group
    // bound before acceptance; every bucket needs one of those owned records.
    for (std::uint32_t index = 0; index < preparedCount; ++index) {
        auto* play = FindImmediateActionPlay(plan, index);
        if (play == nullptr || play->row == nullptr || !play->row->pendingImmediateEntry ||
            (!play->variableControlCommitted && !play->variableControl)) continue;
        auto& receiver = play->row->privateImmediateEntry;
        const auto capacity = std::min(receiver.shape.capacity, bucketCount);
        if (capacity == 0 || !engine.AllowNativeBackingAllocation()) return false;
        try { receiver.results.resize(capacity); }
        catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
        receiver.shape.cells = receiver.results.data();
        receiver.shape.capacity = capacity;
    }
    *out = {eventCount, groupCount, memberCount, bucketCount};
    return true;
}

bool ComputeImmediateEntryStorageDemand(const ImmediateActionPlan& plan, std::uint32_t entryCount,
    harken::EngineImmediateEntryStorageDemand* out) noexcept {
    auto& engine = *plan.engine;
    *out = {};
    out->selectionProducers = entryCount;
    out->queueCoordinators = std::any_of(engine.playableServices.begin(), engine.playableServices.end(),
        [&](const auto& holder) {
            return holder.queueTimingPending && holder.PendingImmediateCohortRoot() == plan.rootHandle &&
                (!IsInitialQueueTimingOnlyCurrent(holder) || IsInitialRootQueueTimingOnlyCurrent(holder));
        });
    if (!plan.originalPlainSoundRoute) {
        // Cleanup retains this entry's original current and prepared future sources.
        // Shared references cannot increase the physical voice bound.
        const auto addVoices = [&](std::uint32_t count) {
            out->privateVoices += std::min(count, engine.voices.Capacity() - out->privateVoices);
        };
        for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
            const auto* play = FindImmediateActionPlay(plan, index);
            if (play == nullptr || !play->prepared ||
                play->voiceStartCount > play->voiceStarts.size() ||
                play->queueSuccessorVoiceStartCount > play->queueSuccessorVoiceStarts.size() ||
                play->queueFutureAttemptCount > play->storage.queueFutureAttempts.size()) return false;
            addVoices(play->voiceStartCount);
            addVoices(play->queueSuccessorVoiceStartCount);
            const auto parentSlot = engine.actionPlayScratch.IndexOf(*play);
            for (std::uint32_t futureIndex = 0; futureIndex < play->queueFutureAttemptCount; ++futureIndex) {
                const auto* future = FindFrontierAttempt(engine, play->storage.queueFutureAttempts[futureIndex]);
                if (future == nullptr || !future->queueFutureExecution ||
                    future->queueFutureParent.slot != parentSlot ||
                    future->queueFutureParent.generation != play->storage.generation ||
                    future->queueSuccessorVoiceStartCount > future->queueSuccessorVoiceStarts.size()) return false;
                addVoices(future->queueSuccessorVoiceStartCount);
            }
        }
        return true;
    }
    out->plainSources = entryCount;
    for (std::uint32_t capture = 0; capture < plan.stopCaptureCount; ++capture) {
        const auto& prepared = engine.actionStopScratch[capture].authoredStop;
        auto slot = prepared.firstResource;
        for (std::uint32_t count = 0; count < prepared.resourceCount; ++count) {
            if (slot >= engine.authoredStopResources.size()) return false;
            const auto& resource = engine.authoredStopResources[slot];
            if (resource.originalPlainSelected) {
                if (out->plainStops == UINT32_MAX) return false;
                ++out->plainStops;
            }
            slot = resource.nextResource;
        }
    }
    return true;
}

bool CaptureOriginalPlainActionManifest(ImmediateActionPlan& plan, std::uint32_t entryCount,
    harken::EngineImmediateEntryAttempt& attempt) noexcept {
    auto& engine = *plan.engine;
    if (!plan.originalPlainSoundRoute || !attempt.active || attempt.root != plan.rootHandle ||
        !attempt.lane.Valid() || attempt.originalLaneDemand.groups != 0 ||
        attempt.originalLaneDemand.members != 0 || attempt.plainSourceCount != 0 ||
        attempt.plainStopCount != 0) return false;
    attempt.plainSelected = true;
    for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
        const auto* play = FindImmediateActionPlay(plan, index);
        if (play != nullptr && play->plainStartCancelled) continue;
        if (play == nullptr || play->row == nullptr || !play->prepared ||
            play->voiceStartCount != 1 || attempt.plainSourceCount >= attempt.plainSources.size()) return false;
        auto& row = *play->row;
        const auto& start = play->voiceStarts[0];
        const auto* submission = engine.originalSourceSubmissions.Find(start.arm);
        if (!row.actionPrepared || !row.pendingImmediateEntry || row.queueMode || row.parentService.Valid() ||
            row.variableControlIndependentFrontier || !row.InvocationValid() || !row.identity.Valid() ||
            !row.partition.Valid() || row.PendingImmediateCohortRoot() != plan.rootHandle ||
            row.Invocation().actionFiring != plan.rootHandle || !start.prepared || !start.voiceOwnershipHeld ||
            !start.armOwnershipHeld || !start.ledgerOwnershipHeld || submission == nullptr ||
            !engine.originalSourceSubmissions.HasOriginalVoice(start.arm) ||
            !engine.playablePartitions.Owns(row.partition, row.identity) ||
            !harken::OriginalSourceSubmissionRegistry::SameToken(start.arm, row.schedule.armToken) ||
            row.schedule.events != &row.event || row.schedule.eventCount != 1 ||
            row.event.frameOffsetFromEntry < 0 || row.event.frontier.Present() ||
            row.schedule.runtimeProgram.program != &row.runtimeProgram) return false;
        auto& saved = attempt.plainSources[attempt.plainSourceCount];
        if (saved.bindingReader.Valid()) return false;
        saved = {};
        saved.service = row.identity;
        saved.partition = row.partition;
        saved.invocationGeneration = row.invocationGeneration;
        saved.owner = row.ownerInstance;
        saved.ownerEpoch = row.ownerEpoch;
        saved.schedule = &row.schedule;
        saved.submission = submission;
        if (!engine.CaptureTimelineVoiceInstallIdentity(start.renderHandle, &saved.installation) ||
            !harken::OriginalSourceSubmissionRegistry::SameToken(saved.installation.startArm, start.arm) ||
            saved.installation.releaseObserver.slot != start.releaseObserver.slot ||
            saved.installation.releaseObserver.targetSequence != start.releaseObserver.targetSequence) return false;
        auto& original = saved.original;
        original.timeDomain = row.pendingImmediateTimeDomain;
        original.relativeFrame = static_cast<std::uint64_t>(row.event.frameOffsetFromEntry);
        if (original.timeDomain == harken::ImmediateLaneTimeDomain::FixedAbsoluteFrame) {
            if (row.pendingImmediateFixedEntryFrame > UINT64_MAX - original.relativeFrame) return false;
            original.fixedFrame = row.pendingImmediateFixedEntryFrame + original.relativeFrame;
        }
        original.armProgramGeneration = row.runtimeProgram.generation;
        auto& event = original.event;
        event.logicCommitSequence = row.ticket;
        event.executionOrdinal = row.event.executionOrdinal;
        event.eventIndex = row.event.eventIndex;
        event.transactionOrdinal = row.event.transactionOrdinal;
        event.subeventPhase = row.event.subeventPhase;
        event.rowSequence = attempt.plainSourceCount + 1u;
        event.payload = row.event.payload;
        event.armToken = start.arm;
        event.program = row.schedule.runtimeProgram;
        event.transactionId = row.ticket;
        event.ownerInstanceHandle = row.schedule.ownerInstance;
        event.ownerInstanceScheduleEpoch = row.schedule.ownerInstanceScheduleEpoch;
        event.frozenTxnValid = true;
        ++attempt.plainSourceCount;
    }
    const auto attemptSlot = engine.immediateEntryAttempts.IndexOf(&attempt);
    for (std::uint32_t capture = 0; capture < plan.stopCaptureCount; ++capture) {
        const auto& prepared = engine.actionStopScratch[capture].authoredStop;
        auto slot = prepared.firstResource;
        for (std::uint32_t count = 0; count < prepared.resourceCount; ++count) {
            if (slot >= engine.authoredStopResources.size()) return false;
            auto& resource = engine.authoredStopResources[slot];
            if (resource.originalPlainSelected) {
                if (attempt.plainStopCount >= attempt.plainStops.size() ||
                    resource.originalPlainCohort != attempt.root || resource.originalPlainAttemptGeneration != 0 ||
                    resource.operationSlot >= engine.authoredStopRoots.size() ||
                    !engine.authoredStopRoots[resource.operationSlot].operation) return false;
                std::uint32_t matches = 0;
                for (std::uint32_t source = 0; source < attempt.plainSourceCount; ++source) {
                    const auto& original = attempt.plainSources[source];
                    matches += original.service == resource.originalPlainService &&
                        original.partition.slot == resource.originalPlainPartition.slot &&
                        original.partition.generation == resource.originalPlainPartition.generation &&
                        original.invocationGeneration == resource.originalPlainInvocation &&
                        original.owner == resource.originalPlainOwner && original.ownerEpoch == resource.originalPlainOwnerEpoch &&
                        original.submission == resource.originalPlainSubmission &&
                        harken::OriginalSourceSubmissionRegistry::SameToken(
                            original.original.event.armToken, resource.originalPlainSource);
                }
                if (matches != 1 || (resource.arm.Valid() &&
                    resource.originalControlHeader.State() != harken::CommandQueue::OriginalRangeState::Prepared)) return false;
                resource.originalPlainLane = attempt.lane;
                resource.originalPlainAttemptSlot = attemptSlot;
                resource.originalPlainAttemptGeneration = attempt.generation;
                attempt.plainStops[attempt.plainStopCount++] = {slot, resource.generation};
            }
            slot = resource.nextResource;
        }
    }
    attempt.plainSelected = true;
    for (std::uint32_t source = 0; source < attempt.plainSourceCount; ++source) {
        auto* row = engine.ResolvePlayableService(attempt.plainSources[source].service,
            attempt.plainSources[source].owner, attempt.plainSources[source].ownerEpoch);
        if (row == nullptr) return false;
        row->immediateLane = attempt.lane;
    }
    return attempt.plainSourceCount == entryCount;
}

bool OriginalInitialSingleQueueOriginRouteEligible(ImmediateActionPlan& plan,
    std::uint32_t preparedCount) noexcept {
    if (plan.engine == nullptr || !plan.engine->originalInitialSingleQueueOriginProducerEnabled ||
        !plan.engine->queueInstances.SupportsOriginalConditionals() || plan.materializingDeferred ||
        plan.stopCount != 0 || plan.variableWriteCount != 0 || plan.deferredCount != 0 ||
        plan.selectionResetCount != 0 || plan.queueResetCount != 0 || plan.queueReplacementCount != 0)
        return false;
    const bool mixed = plan.initialSoundSequenceQueueRoute;
    if (mixed ? (preparedCount != 2 || plan.playCount != 2) :
        (preparedCount != 1 || plan.playCount != 1)) return false;
    auto* actual = FindImmediateActionPlay(plan, mixed ? 1u : 0u);
    if (actual == nullptr || !actual->prepared || actual->row == nullptr || actual->variableControl ||
        actual->initialOriginalConditional == nullptr || !actual->initialOriginalConditionalVersion.Valid() ||
        !actual->queueConditional.Valid() || actual->voiceStartCount != 1 ||
        !plan.engine->HasOriginalSingleLedgerCommit(actual->voiceStarts[0])) return false;
    const auto& row = *actual->row;
    const auto& voice = actual->voiceStarts[0];
    return row.actionPrepared && row.InvocationValid() && row.Invocation().actionFiring == plan.rootHandle &&
        row.pendingImmediateEntry && row.PendingImmediateCohortRoot() == plan.rootHandle &&
        row.queueFirstContinuationLane && row.queueTimingPending && row.QueuePayload().queueUnplacedGroupCount == 2 &&
        plan.engine->MatchesOriginalInitialSingleQueueCurrentGeometry(*actual) &&
        row.QueuePayload().queueInitialCurrentDelayedCount == 0 &&
        row.ownerInstance == actual->instance.Handle() && row.rootInstance == actual->instance.Handle() &&
        !row.variableControlIndependentFrontier && row.QueuePayload().queueCurrentProgramBank != nullptr &&
        row.QueuePayload().queueCurrentProgramBank->programCount == 1 && voice.prepared &&
        voice.armPreparation.pendingImmediateStart && !voice.armPreparation.parentGroup.Valid() &&
        voice.armPreparation.memberIndex == UINT16_MAX &&
        row.pendingImmediateTimeDomain == harken::ImmediateLaneTimeDomain::RelativeToAnchor &&
        row.pendingImmediateFixedEntryFrame == 0;
}

// A nested Random/Sequence selection still produces one relative Sound.
// Inspect definitions only. No choice or variable read is consumed here.
bool IsRelativeSoundTree(const harken::Engine& engine,
    const harken::ContainerProgramViewV3& root) noexcept {
    using Mode = harken::ContainerModeV1;
    if (root.mode == Mode::SequenceQueue || root.mode == Mode::RandomQueue)
        return root.queueCycle == harken::QueueCycleV1::Once && root.childCount == 1 &&
            root.children != nullptr && root.children[0].playable.kind == harken::PlayableKindV1::Sound;

    // Shared subtrees can have many paths. Visit each program once and
    // keep the same bounded scratch shape as the initial selection census.
    std::array<const harken::ContainerProgramViewV3*, harken::kSelectionPathNodeCapacity> programs{&root};
    std::uint32_t count = 1;
    for (std::uint32_t index = 0; index < count; ++index) {
        const auto& program = *programs[index];
        if ((program.mode != Mode::Random && program.mode != Mode::Sequence) ||
            program.childCount == 0 || program.children == nullptr) return false;
        for (std::uint32_t child = 0; child < program.childCount; ++child) {
            const auto& ref = program.children[child].playable;
            if (ref.kind == harken::PlayableKindV1::Sound) continue;
            if (ref.kind != harken::PlayableKindV1::Container) return false;
            const auto* nested = FindCanonicalContainerProgram(engine, ref.stableId);
            if (nested == nullptr || nested->programSemanticFingerprint != ref.expectedProgramSemanticFingerprint)
                return false;
            if (std::find(programs.begin(), programs.begin() + count, nested) != programs.begin() + count) continue;
            if (count == programs.size()) return false;
            programs[count++] = nested;
        }
    }
    return true;
}

void ClassifyRelativeActionStarts(ImmediateActionPlan& plan) noexcept {
    plan.relativeSoundTreeBatch = false;
    plan.relativeVariableRoots = 0;
    if (plan.engine == nullptr || plan.playCount == 0 || plan.stopCount != 0 ||
        plan.variableWriteCount != 0 || plan.selectionResetCount != 0 ||
        plan.queueResetCount != 0 || plan.queueReplacementCount != 0 ||
        (plan.materializingDeferred && !plan.materializingSoundGroup &&
            (plan.stepCount != 1 || plan.engine->actionStepPlanScratch[0].deferredFrame)) ||
        plan.nativeFixedSelection || plan.nativeMusicSelection) return;
    std::uint32_t blends = 0;
    bool fixed = false;
    for (std::uint32_t index = 0; index < plan.stepCount; ++index) {
        const auto& member = plan.engine->actionStepPlanScratch[index];
        if (member.step == nullptr) return;
        if (member.cooldownSuppressed || member.quantizeSuppressed) continue;
        if (member.step->opcode != harken::ActionOpcodeV1::Play) {
            if (member.deferred) return;
            continue;
        }
        // Authored deadlines belong to their own steps. A delayed sibling
        // must not turn an immediate start into an absolute deadline.
        if (member.deferred || member.deferredFrame != 0) {
            fixed = true;
            continue;
        }
        const auto& target = member.step->target;
        if (target.kind == harken::ActionTargetKindV1::Sound) continue;
        if (target.kind != harken::ActionTargetKindV1::Container) return;
        // Expanded Actions can resolve their targets in different Packs.
        const auto* program = FindCanonicalContainerProgram(*plan.engine, target.stableId);
        if (program == nullptr || program->programSemanticFingerprint != target.expectedProgramSemanticFingerprint)
            return;
        if (IsRelativeSoundTree(*plan.engine, *program)) continue;
        if (program->mode != harken::ContainerModeV1::VariableControl ||
            program->discreteRowCount != 0 || program->continuousRowCount == 0 ||
            !HasOnlySoundChildren(*program)) return;
        ++blends;
    }

    // A homogeneous variable-control Action has its own selection census.
    // With mixed siblings only variable roots own groups. Other Sources bind
    // after their own ACK using the same publication lead.
    plan.relativeSoundTreeBatch = blends == 0;
    if (blends != 0 && (blends < plan.playCount || fixed) && plan.firingCount == 1 &&
        (blends == 1 || plan.deferredCount == 0)) plan.relativeVariableRoots = blends;
}

bool InitialSoundSequenceQueueRouteEligible(const ImmediateActionPlan& plan) noexcept {
    if (plan.engine == nullptr || !plan.engine->queueInstances.SupportsOriginalConditionals() ||
        plan.engine->packComposition.Authority() == harken::PackAuthorityMode::Pack ||
        plan.targetPackLease.leaseToken != 0 || plan.postedActionLease != nullptr ||
        plan.stepCount != 2 || plan.playCount != 2 || plan.firingCount != 1 ||
        plan.stopCount != 0 || plan.variableWriteCount != 0 || plan.deferredCount != 0 ||
        plan.selectionResetCount != 0 || plan.queueResetCount != 0 ||
        plan.queueReplacementCount != 0 || plan.materializingDeferred) return false;
    for (std::uint32_t i = 0; i < 2; ++i) {
        const auto& actual = plan.engine->actionStepPlanScratch[i];
        if (actual.step == nullptr || actual.step->opcode != harken::ActionOpcodeV1::Play ||
            actual.firingIndex != 0 || actual.deferred || actual.deferredFrame != 0 ||
            actual.cooldownSuppressed || actual.quantizeSuppressed ||
            actual.step->target.kind != (i == 0 ? harken::ActionTargetKindV1::Sound :
                harken::ActionTargetKindV1::Container)) return false;
    }
    const auto& target = plan.engine->actionStepPlanScratch[1].step->target;
    const auto world = ImmediateActionPlayableWorld(plan);
    const auto* property = FindImmediateActionPlayableProperty(world, target);
    if (property == nullptr || property->programSemanticFingerprint !=
        target.expectedProgramSemanticFingerprint) return false;
    const harken::ContainerProgramViewV3* program = nullptr;
    if (!ResolveSharedContainerProgram(harken::PlayableExecutionAuthority::Current(world), world,
            MakeImmediateActionPlayableRef(*property, harken::PlayableKindV1::Container), &program) ||
        program == nullptr || program->mode != harken::ContainerModeV1::SequenceQueue ||
        program->childCount != 2 || program->children == nullptr) return false;
    for (std::uint32_t i = 0; i < program->childCount; ++i)
        if (program->children[i].playable.kind != harken::PlayableKindV1::Sound) return false;
    return true;
}

namespace {
bool IsDeferredMusicPlay(const ImmediateActionPlan& plan, const harken::EngineActionStepPlanRow& step) noexcept {
    const auto& target = step.step->target;
    if (!plan.materializingDeferred || target.kind == harken::ActionTargetKindV1::Sound ||
        plan.engine->packComposition.Authority() != harken::PackAuthorityMode::Pack) return false;
    const auto& lease = plan.BorrowsDeferredPlayLease() ? plan.targetPackLease
        : plan.engine->actionFiringPlanScratch[step.firingIndex].owner.pack;
    harken::PackPlaybackView view{};
    harken::music::ResolvedNode music;
    return lease.leaseToken != 0 && plan.engine->packComposition.PlaybackViewAtLease(lease, &view) &&
        ResolveActionMusicTarget(view, target, music) == VN_OK;
}

// Music builds its own initial voices. Other steps' tree reservations must
// neither limit this preparation nor follow the music into later segments.
struct DeferredMusicSlots {
    harken::Engine& engine;
    decltype(engine.actionPlayScratch)::SuspendedPreparedUse suspended;
    const std::uint32_t width;
    const harken::ActionFiringHandle owner;

    explicit DeferredMusicSlots(harken::Engine& e) noexcept
        : engine(e), suspended(e.actionPlayScratch), width(std::exchange(e.borrowedTreeWidth, 0u)),
          owner(std::exchange(e.preparingDeferredTreeOwner, 0)) {}
    ~DeferredMusicSlots() {
        engine.preparingDeferredTreeOwner = owner;
        engine.borrowedTreeWidth = width;
    }
};
} // namespace

bool ReserveImmediateActionPlaysImpl(void* opaque,
                                     std::uint32_t count) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->playCount + plan->stopCount) {
        return false;
    }
    harken::Engine& engine = *plan->engine;
    if (engine.initialQueueEntryDecisionOwnerCount != 0) {
        plan->result = VN_RUNTIME_RECREATE_REQUIRED;
        return false;
    }
    // A delayed child owns backing for its Play steps. Queue replacements prepare
    // their own rows from the live queue at materialization.
    auto trees = engine.UseDeferredTrees(plan->deferredParentFiring, plan->deferredParentFiring);
    auto playableUse = plan->deferredParentFiring != 0 && plan->playCount != 0
        ? engine.actionFirings.UsePlayableBacking(plan->deferredParentFiring)
        : harken::StableStoragePreparedUse{};
    plan->playCommandCount = 0;
    plan->playFrameCount = 0;
    plan->playCommandsReserved = false;
    plan->playCommandsCancelledUnpublished = false;
    plan->stopCaptureCount = 0;
    bool hasPagePlay = false;
    if (count == 0) {
        plan->result = VN_OK;
        return true;
    }
    if (plan->queueReplacementCommandCount >
        engine.actionPlayCommandScratch.size()) {
        plan->result = VN_BACKPRESSURE;
        return false;
    }
    // Preserve privately prepared QueueReset commands in the outer batch.
    std::copy_n(engine.playLedBatchScratch.begin(),
                plan->queueReplacementCommandCount,
                engine.actionPlayCommandScratch.begin());
    plan->playCommandCount = plan->queueReplacementCommandCount;
    plan->preparedPlayCount = 0;
    plan->originalPlainSoundRoute = plan->playCount != 0 &&
        (plan->stopCount != 0 || plan->variableWriteCount != 0) &&
        plan->deferredCount == 0 && plan->selectionResetCount == 0 &&
        plan->queueResetCount == 0 && plan->queueReplacementCount == 0 &&
        !plan->materializingDeferred;
    bool hasRelativePlainPlay = false;
    for (std::uint32_t index = 0; index < plan->stepCount; ++index) {
        const auto& step = engine.actionStepPlanScratch[index];
        if (step.step == nullptr || step.firingIndex != 0 || step.deferred) {
            plan->originalPlainSoundRoute = false;
            continue;
        }
        if (step.cooldownSuppressed || step.quantizeSuppressed) continue;
        if (step.step->opcode == harken::ActionOpcodeV1::Play) {
            plan->originalPlainSoundRoute &= step.step->target.kind == harken::ActionTargetKindV1::Sound;
            hasRelativePlainPlay |= step.deferredFrame == 0;
        } else if (step.step->opcode == harken::ActionOpcodeV1::Stop) {
            plan->originalPlainSoundRoute &= step.step->target.kind == harken::ActionTargetKindV1::Sound &&
                !ActionStopTimingIsLocal(*step.step);
        }
    }
    plan->originalPlainSoundRoute &= hasRelativePlainPlay;
    ClassifyRelativeActionStarts(*plan);
    plan->initialSoundSequenceQueueRoute = InitialSoundSequenceQueueRouteEligible(*plan);
    if (!PrepareImmediateActionMultiVcSelection(*plan)) return false;
    // Multiple independent Sound steps keep the same per-attempt storage shape.
    const bool needsAttemptContainerState = !ImmediateActionHasOnlyIndependentSounds(*plan);
    std::uint32_t preparedCount = 0;
    std::uint32_t preparedStopCount = 0;
    for (std::uint32_t stepIndex = 0;
         stepIndex < plan->stepCount; ++stepIndex) {
        const auto& planned = engine.actionStepPlanScratch[stepIndex];
        if (planned.deferred) {
            continue;
        }
        const harken::ActionOpcodeV1 opcode = planned.step->opcode;
        if (opcode == harken::ActionOpcodeV1::Stop) {
            if (planned.cooldownSuppressed || planned.quantizeSuppressed) {
                continue;
            }
            if (!PrepareImmediateActionStop(*plan, stepIndex)) {
                (void)ReleaseImmediateActionStops(*plan);
                for (std::uint32_t prior = preparedCount; prior-- > 0;) {
                    (void)ReleaseImmediateActionPlay(
                        engine, FindImmediateActionPlay(*plan, prior), plan);
                }
                CancelImmediateActionPreparedVariables(*plan);
                return false;
            }
            ++preparedStopCount;
            continue;
        }
        if (opcode != harken::ActionOpcodeV1::Play) {
            continue;
        }
        if (planned.cooldownSuppressed || planned.quantizeSuppressed) {
            continue;
        }
        harken::EngineFrontierAttemptToken attemptToken{};
        std::optional<DeferredMusicSlots> musicSlots;
        VnResult failure = VN_BACKPRESSURE;
        harken::EngineActionPlayScratch* attempt = nullptr;
        if (preparedCount < engine.actionPlayAttemptTokens.size()) {
            if (IsDeferredMusicPlay(*plan, planned)) {
                musicSlots.emplace(engine);
                attempt = AcquireDeferredMusicAttempt(engine, attemptToken, false, failure);
            } else {
                attempt = AcquireFrontierAttempt(engine, &attemptToken, false, needsAttemptContainerState);
            }
        }
        if (attempt == nullptr) {
            musicSlots.reset();
            (void)ReleaseImmediateActionStops(*plan);
            for (std::uint32_t prior = preparedCount;
                 prior-- > 0;) {
                (void)ReleaseImmediateActionPlay(
                    engine, FindImmediateActionPlay(*plan, prior), plan);
            }
            CancelImmediateActionPreparedVariables(*plan);
            plan->result = failure;
            return false;
        }
        engine.actionPlayAttemptTokens[preparedCount] = attemptToken;
        plan->preparedPlayCount = preparedCount + 1u;
        if (plan->deferredContainerOwnerRequested) {
            auto& owner = attempt->storage.deferredContainerOwner;
            owner = {};
            owner.poolToken = plan->deferredPoolToken;
            owner.recordToken = plan->deferredRecordToken;
            owner.firing = plan->deferredFiring;
            owner.stepIndex = plan->deferredStepIndex;
            owner.targetLease = plan->targetPackLease;
            owner.attemptGeneration = attempt->storage.generation;
        }
        if (preparedCount != 0) {
            auto* previous = FindImmediateActionPlay(*plan, preparedCount - 1u);
            if (previous == nullptr || previous->storage.rollbackSuccessor.Valid()) {
                musicSlots.reset();
                (void)ReleaseImmediateActionPlay(engine, attempt, plan);
                (void)ReleaseImmediateActionStops(*plan);
                for (std::uint32_t prior = preparedCount; prior-- > 0;) {
                    (void)ReleaseImmediateActionPlay(
                        engine, FindImmediateActionPlay(*plan, prior), plan);
                }
                CancelImmediateActionPreparedVariables(*plan);
                plan->result = VN_DEVICE_ERROR;
                return false;
            }
            previous->storage.rollbackSuccessor = attemptToken;
        }
        auto& nextScratch = *attempt;
        const bool prepared = PrepareImmediateActionPlay(*plan, stepIndex, &nextScratch);
        musicSlots.reset();
        if (!prepared ||
            (nextScratch.row != nullptr && nextScratch.row->pendingImmediateEntry &&
             (!nextScratch.row->InvocationValid() ||
              nextScratch.row->Invocation().actionFiring != engine.actionFiringPlanScratch[planned.firingIndex].handle ||
              nextScratch.row->PendingImmediateCohortRoot() != plan->rootHandle || plan->rootHandle == 0)) ||
            !PrepareInitialNestedQueueActionResources(*plan, nextScratch)) {
            (void)ReleaseImmediateActionPlay(engine, &nextScratch, plan);
            (void)ReleaseImmediateActionStops(*plan);
            for (std::uint32_t prior = preparedCount;
                 prior-- > 0;) {
                (void)ReleaseImmediateActionPlay(
                    engine, FindImmediateActionPlay(*plan, prior), plan);
            }
            CancelImmediateActionPreparedVariables(*plan);
            if (plan->result == VN_OK) plan->result = VN_NO_VOICE;
            return false;
        }
        if (!VisitInitialScheduleAttempts(engine, nextScratch, [&](auto& child) noexcept {
                return child.row != nullptr && FreezeInitialQueuePrograms(engine, *child.row);
            }) || !CollectInitialScheduleTransport(engine, nextScratch,
                plan->playCommandCount, plan->playFrameCount, hasPagePlay)) {
            (void)ReleaseImmediateActionPlay(engine, &nextScratch, plan);
            (void)ReleaseImmediateActionStops(*plan);
            for (std::uint32_t prior = preparedCount; prior-- > 0;)
                (void)ReleaseImmediateActionPlay(engine, FindImmediateActionPlay(*plan, prior), plan);
            CancelImmediateActionPreparedVariables(*plan);
            plan->result = VN_BACKPRESSURE;
            return false;
        }
        ++preparedCount;
    }
    std::uint32_t currentFrameCount = 0;
    std::uint32_t futureFrameCount = 0;
    for (std::uint32_t index = 0; index < plan->playFrameCount; ++index) {
        const std::uint64_t frame = engine.actionPlayFrameScratch[index];
        if (frame < engine.timelinePool.WindowEndFrame()) {
            engine.actionPlayFrameScratch[currentFrameCount++] = frame;
        } else {
            ++futureFrameCount;
        }
    }
    const bool deferredReady = engine.timelineDeferred.PrepareAvailable(futureFrameCount);
    std::uint32_t privateLaneEntries = 0;
    for (std::uint32_t index = 0; index < preparedCount; ++index) {
        const auto* play = FindImmediateActionPlay(*plan, index);
        if (play != nullptr && play->row != nullptr && play->variableControl &&
            play->row->pendingImmediateEntry) ++privateLaneEntries;
    }
    const auto* singlePlay = preparedCount == 1u ? FindImmediateActionPlay(*plan, 0) : nullptr;
    const auto* singleSource = singlePlay != nullptr && singlePlay->voiceStartCount == 1u
        ? &singlePlay->voiceStarts[0] : nullptr;
    if (preparedCount != plan->playCount ||
        preparedStopCount != plan->stopCount ||
        (hasPagePlay && !plan->pageWindowAdmitted) ||
        (privateLaneEntries != 0 &&
         (!engine.queueContinuationRecords.ConstructThrough(engine.queueContinuationRecords.Capacity()) ||
          !engine.immediateActionLane.PreparePrivateEntryBacking(
              privateLaneEntries, &plan->privateLaneEntryBacking))) ||
        (currentFrameCount != 0 &&
         engine.timelinePool.PreflightSingleEventTransactionBatch(
             engine.actionPlayFrameScratch.data(), currentFrameCount,
             engine.timelinePool.PublishCutoffFrame()) !=
              harken::ReserveRefusal::None) ||
        !deferredReady ||
        (plan->playCommandCount != 0 && !plan->nativeMusicResetPlaysFirst &&
         (!ReserveVoiceCommandTransport(engine, plan->playCommandCount, &plan->playCommands,
              singleSource) ||
          !PrepareVoiceCommandBatch(engine, &plan->playCommands,
              {engine.actionPlayCommandScratch.data(), plan->playCommandCount},
              &plan->playCommandsDisposition, !plan->prepareActivityAfterSources)))) {
        (void)ReleaseImmediateActionStops(*plan);
        for (std::uint32_t prior = preparedCount;
             prior-- > 0;) {
            (void)ReleaseImmediateActionPlay(
                engine, FindImmediateActionPlay(*plan, prior), plan);
        }
        CancelImmediateActionPreparedVariables(*plan);
        plan->playCommandCount = 0;
        plan->playFrameCount = 0;
        plan->result = deferredReady ? VN_BACKPRESSURE : VN_OUT_OF_MEMORY;
        return false;
    }
    plan->playCommandsReserved = plan->playCommandCount != 0 && !plan->nativeMusicResetPlaysFirst;
    harken::ImmediateLaneDemand laneDemand{};
    harken::EngineImmediateEntryStorageDemand entryStorageDemand{};
    const auto entryCount = SelectInitialActionEntries(*plan);
    bool laneDemandComputed = false;
    for (std::uint32_t index = 0; index < preparedCount; ++index) {
        auto* play = FindImmediateActionPlay(*plan, index);
        if (play == nullptr || play->row == nullptr ||
            !play->row->pendingImmediateEntry || play->plainStartCancelled) continue;
        if (!laneDemandComputed) {
            if (!ComputeInitialActionLaneDemand(*plan, preparedCount, &laneDemand) ||
                !ComputeImmediateEntryStorageDemand(*plan, entryCount, &entryStorageDemand)) {
                ReleaseImmediateActionPlays(plan, count);
                plan->result = VN_BACKPRESSURE;
                return false;
            }
            if (engine.forceImmediateLaneFutureEventFaultForTest == 2u)
                ++laneDemand.events;
            laneDemandComputed = true;
        }
        plan->reservedCohortAttempt = AcquireImmediateEntryAttempt(
            engine, plan->rootHandle, entryStorageDemand);
        if (plan->reservedCohortAttempt != nullptr) {
            plan->reservedCohortAttempt->initialService = play->row->identity;
            plan->reservedCohortAttempt->initialInvocationGeneration =
                play->row->invocationGeneration;
            plan->reservedCohortAttempt->initialEntryFrame =
                plan->admittedImmediateFrame;
            plan->reservedCohortAttempt->hasTimedPlaySibling = plan->delayOriginFrame != 0 &&
                (plan->relativeSoundTreeBatch || plan->relativeVariableRoots != 0);
        }
        const bool issueOriginalC0 = OriginalInitialSingleQueueOriginRouteEligible(*plan, preparedCount);
        if (plan->reservedCohortAttempt == nullptr ||
            !engine.ReserveOriginalImmediateEntryLane(
                *plan->reservedCohortAttempt, laneDemand, true) ||
            (issueOriginalC0 && !engine.BeginOriginalInitialC0Factory(*plan->reservedCohortAttempt))) {
            ReleaseImmediateActionPlays(plan, count);
            plan->result = VN_BACKPRESSURE;
            return false;
        }
        plan->reservedCohortAttempt->originalLaneDemand = laneDemand;
        if (plan->initialSoundSequenceQueueRoute) {
            auto* sound = FindImmediateActionPlay(*plan, 0);
            auto* queue = FindImmediateActionPlay(*plan, 1);
            if (preparedCount != 2 || sound == nullptr || queue == nullptr ||
                !engine.RecordInitialSoundQueueCohortFromPreparedFactories(
                    *plan->reservedCohortAttempt, *sound, *queue)) {
                ReleaseImmediateActionPlays(plan, count);
                plan->result = VN_BACKPRESSURE;
                return false;
            }
        }
        if (plan->originalPlainSoundRoute &&
            !CaptureOriginalPlainActionManifest(*plan, entryCount, *plan->reservedCohortAttempt)) {
            ReleaseImmediateActionPlays(plan, count);
            plan->result = VN_BACKPRESSURE;
            return false;
        }
        const bool hasInitialQueueHolder = entryStorageDemand.queueCoordinators;
        if (hasInitialQueueHolder) {
            const bool rootCurrentOnly = preparedCount == 1 && plan->playCount == 1 &&
                IsInitialRootQueueTimingOnlyCurrent(*play->row) &&
                ValidateInitialRootQueueCurrent(engine, *play->row);
            if (engine.initialQueueEntryDecisionOwnerCount == 0 && !rootCurrentOnly) {
                ReleaseImmediateActionPlays(plan, count);
                plan->result = VN_BACKPRESSURE;
                return false;
            }
            const auto& owners = engine.initialQueueEntryDecisionOwnersScratch;
            std::uint32_t matchedHolders = 0;
            bool initialMediaWaitAllowed = rootCurrentOnly && play->initialMediaWaitAllowed;
            for (const auto& holder : engine.playableServices) {
                if (!holder.queueTimingPending ||
                    holder.PendingImmediateCohortRoot() != plan->rootHandle)
                    continue;
                if (IsInitialQueueTimingOnlyCurrent(holder)) continue;
                std::uint32_t vcProducers = 0;
                if (plan->multiVariableControlImmediateLane) {
                    for (std::uint32_t producer = 0; producer < plan->preparedPlayCount; ++producer) {
                        const auto* candidate = FindImmediateActionPlay(*plan, producer);
                        if (candidate == nullptr || candidate->row == nullptr) {
                            ReleaseImmediateActionPlays(plan, count);
                            plan->result = VN_BACKPRESSURE;
                            return false;
                        }
                        vcProducers += candidate->variableControl && candidate->row->pendingImmediateEntry &&
                            MatchesPrivateVcProducerService(engine, holder, *candidate->row);
                    }
                    if (vcProducers != 1) {
                        ReleaseImmediateActionPlays(plan, count);
                        plan->result = VN_BACKPRESSURE;
                        return false;
                    }
                }
                if (!holder.identity.Valid() || !holder.BelongsToImmediateCohort(plan->rootHandle) ||
                    (holder.invocationGeneration !=
                         plan->reservedCohortAttempt->initialInvocationGeneration && vcProducers != 1 &&
                     !engine.MatchesInitialSoundQueueParticipant(
                         *plan->reservedCohortAttempt, holder, true)) ||
                    holder.QueuePayload().queueUnplacedGroupCount == 0 ||
                    (holder.QueuePayload().queueUnplacedGroupCount > 2 &&
                     !(holder.QueuePayload().queueUnplacedGroupCount == 3u &&
                       holder.queueFirstContinuationLane &&
                       holder.QueueFiling().queueTransition.Valid() && holder.QueueFiling().queueSourceSchedule.eventCount == 1u &&
                       holder.QueueFiling().queueSourceControlArmCount == 1u &&
                       holder.QueuePayload().queueUnplacedGroupFrames[1] > holder.startFrame &&
                       holder.QueuePayload().queueUnplacedGroupFrames[1] < holder.QueuePayload().queueCompletionFrame))) {
                    ReleaseImmediateActionPlays(plan, count);
                    plan->result = VN_BACKPRESSURE;
                    return false;
                }
                std::uint32_t exactOwners = 0;
                for (std::uint32_t ownerIndex = 0;
                     ownerIndex < engine.initialQueueEntryDecisionOwnerCount;
                     ++ownerIndex) {
                    const auto& owner = owners[ownerIndex];
                    exactOwners += owner.root == plan->rootHandle &&
                        owner.service == holder.identity &&
                        owner.owner == holder.ownerInstance &&
                        owner.ownerEpoch == holder.ownerEpoch &&
                        owner.invocationGeneration ==
                            holder.invocationGeneration &&
                        !owner.transferred && InitialQueueOwnerToken(engine, owner).Valid() &&
                        SameCanonicalDecision(InitialQueueOwnerToken(engine, owner), holder.initialQueueEntryDecision);
                }
                if (exactOwners != 1) {
                    ReleaseImmediateActionPlays(plan, count);
                    plan->result = VN_BACKPRESSURE;
                    return false;
                }
                bool holderMediaWaitAllowed = false;
                for (std::uint32_t producer = 0; producer < plan->preparedPlayCount; ++producer) {
                    const auto* candidate = FindImmediateActionPlay(*plan, producer);
                    if (candidate != nullptr && candidate->row != nullptr &&
                        (candidate->row == &holder ||
                         (candidate->variableControl && candidate->row->pendingImmediateEntry &&
                          MatchesPrivateVcProducerService(engine, holder, *candidate->row))))
                        holderMediaWaitAllowed |= candidate->initialMediaWaitAllowed;
                }
                initialMediaWaitAllowed = matchedHolders == 0 ? holderMediaWaitAllowed
                    : initialMediaWaitAllowed && holderMediaWaitAllowed;
                ++matchedHolders;
            }
            if (matchedHolders !=
                engine.initialQueueEntryDecisionOwnerCount) {
                ReleaseImmediateActionPlays(plan, count);
                plan->result = VN_BACKPRESSURE;
                return false;
            }
            auto& attempt = *plan->reservedCohortAttempt;
            attempt.initialMediaWaitAllowed = initialMediaWaitAllowed;
            if (!play->variableControl &&
                !play->variableControlCommitted) {
                harken::DecisionReserveRequest coordinator{};
                coordinator.world = play->row->Invocation().worldGeneration;
                coordinator.transport = engine.timelinePool.Epoch();
                coordinator.expectedContinuationGeneration =
                    attempt.generation;
                coordinator.sliceCount = 1;
                harken::ScheduleGroupSliceInput primary{};
                primary.executeFrame = plan->admittedImmediateFrame;
                if (!engine.PrepareOriginalQueueDecisionReservation(
                        coordinator,
                        &attempt.PreparedQueueCoordinators().initialQueueCoordinatorReservation)) {
                    ReleaseImmediateActionPlays(plan, count);
                    plan->result = VN_BACKPRESSURE;
                    return false;
                }
                primary.decision =
                    attempt.QueueCoordinators().initialQueueCoordinatorReservation.Token();
                if (!engine.armGroups.Prepare(
                        primary.decision, nullptr, 0,
                        &attempt.PreparedQueueCoordinators().initialQueueCoordinatorArmGroup)) {
                    ReleaseImmediateActionPlays(plan, count);
                    plan->result = VN_BACKPRESSURE;
                    return false;
                }
                attempt.PreparedQueueCoordinators().initialQueueCoordinatorArmGroupPrepared = true;
                if (!engine.ReserveInitialSoundQueueCompanionPrimary(attempt, false,
                        plan->admittedImmediateFrame, primary,
                        &attempt.PreparedQueueCoordinators().initialQueuePrimaryGroup)) {
                    ReleaseImmediateActionPlays(plan, count);
                    plan->result = VN_BACKPRESSURE;
                    return false;
                }
            }
            for (const auto& holder : engine.playableServices) {
                if (!holder.queueFirstContinuationLane ||
                    holder.PendingImmediateCohortRoot() != plan->rootHandle)
                    continue;
                const bool vcChild =
                    play->row->variableControlIndependentFrontier;
                if ((!vcChild &&
                        attempt.queueContinuationService.Valid()) ||
                    !holder.QueueFiling().queueDecision.Valid() ||
                    (holder.QueuePayload().queueUnplacedGroupCount != 2u &&
                     !(holder.QueuePayload().queueUnplacedGroupCount == 3u && holder.QueueFiling().queueTransition.Valid() &&
                       holder.QueueFiling().queueSourceSchedule.eventCount == 1u && holder.QueueFiling().queueSourceControlArmCount == 1u))) {
                    ReleaseImmediateActionPlays(plan, count);
                    plan->result = VN_BACKPRESSURE;
                    return false;
                }
                auto* record = vcChild
                    ? AcquireQueueContinuationRecord(engine, attempt, holder)
                    : nullptr;
                if (vcChild && record == nullptr) {
                    ReleaseImmediateActionPlays(plan, count);
                    plan->result = VN_BACKPRESSURE;
                    return false;
                }
                auto& coordinatorReservation = vcChild
                    ? record->coordinatorReservation
                    : attempt.PreparedQueueCoordinators().queueContinuationCoordinatorReservation;
                auto& coordinatorArmGroup = vcChild
                    ? record->coordinatorArmGroup
                    : attempt.PreparedQueueCoordinators().queueContinuationCoordinatorArmGroup;
                auto& coordinatorArmGroupPrepared = vcChild
                    ? record->coordinatorArmGroupPrepared
                    : attempt.PreparedQueueCoordinators().queueContinuationCoordinatorArmGroupPrepared;
                auto& primaryGroup = vcChild
                    ? record->primaryGroup
                    : attempt.PreparedQueueCoordinators().queueContinuationPrimaryGroup;
                harken::DecisionReserveRequest request{};
                request.world = holder.Invocation().worldGeneration;
                request.transport = engine.timelinePool.Epoch();
                request.expectedContinuationGeneration = attempt.generation;
                request.sliceCount = 1;
                if (!engine.PrepareOriginalQueueDecisionReservation(
                        request,
                        &coordinatorReservation)) {
                    ReleaseImmediateActionPlays(plan, count);
                    plan->result = VN_BACKPRESSURE;
                    return false;
                }
                harken::ScheduleGroupSliceInput primary{};
                primary.executeFrame = holder.QueuePayload().queueUnplacedGroupFrames[1];
                primary.decision =
                    coordinatorReservation.Token();
                if (!engine.armGroups.Prepare(primary.decision, nullptr, 0,
                        &coordinatorArmGroup)) {
                    ReleaseImmediateActionPlays(plan, count);
                    plan->result = VN_BACKPRESSURE;
                    return false;
                }
                coordinatorArmGroupPrepared = true;
                if (!((engine.HasInitialSoundQueueCohort(attempt) ||
                        engine.OriginalInitialC0FactoryRequested(attempt))
                        ? engine.ReserveInitialSoundQueueCompanionPrimary(attempt, true,
                            plan->admittedImmediateFrame, primary, &primaryGroup)
                        : engine.ReserveOriginalQueueLaneGroup(
                            plan->rootHandle, plan->admittedImmediateFrame, primary,
                            engine.timelineArms, &primaryGroup))) {
                    ReleaseImmediateActionPlays(plan, count);
                    plan->result = VN_BACKPRESSURE;
                    return false;
                }
                if (!vcChild) {
                    attempt.queueContinuationService = holder.identity;
                    attempt.queueContinuationQueue = holder.queueInstance;
                    attempt.queueContinuationMemberDecision =
                        holder.QueueFiling().queueDecision;
                }
            }
            if (play->row->variableControlIndependentFrontier) {
                for (const auto& holder : engine.playableServices) {
                    if (!holder.queueTimingPending ||
                        holder.queueFirstContinuationLane ||
                        holder.PendingImmediateCohortRoot() != plan->rootHandle)
                        continue;
                    if (IsInitialQueueTimingOnlyCurrent(holder)) continue;
                    if (holder.QueuePayload().queueUnplacedGroupCount != 2u ||
                        !holder.initialQueueEntryDecision.Valid()) {
                        ReleaseImmediateActionPlays(plan, count);
                        plan->result = VN_BACKPRESSURE;
                        return false;
                    }
                    auto* record = AcquireQueueFutureRecord(engine, attempt,
                        holder);
                    if (record == nullptr) {
                        ReleaseImmediateActionPlays(plan, count);
                        plan->result = VN_BACKPRESSURE;
                        return false;
                    }
                    harken::DecisionReserveRequest request{};
                    request.world = holder.Invocation().worldGeneration;
                    request.transport = engine.timelinePool.Epoch();
                    request.expectedContinuationGeneration =
                        attempt.generation;
                    request.sliceCount = 1;
                    harken::ScheduleGroupSliceInput primary{};
                    primary.executeFrame = holder.QueuePayload().queueUnplacedGroupFrames[0];
                    if (!engine.PrepareOriginalQueueDecisionReservation(request,
                            &record->coordinatorReservation)) {
                        ReleaseImmediateActionPlays(plan, count);
                        plan->result = VN_BACKPRESSURE;
                        return false;
                    }
                    primary.decision = record->coordinatorReservation.Token();
                    if (!engine.armGroups.Prepare(primary.decision, nullptr, 0,
                            &record->coordinatorArmGroup)) {
                        ReleaseImmediateActionPlays(plan, count);
                        plan->result = VN_BACKPRESSURE;
                        return false;
                    }
                    record->coordinatorArmGroupPrepared = true;
                    if (!engine.ReserveOriginalQueueLaneGroup(
                            plan->rootHandle, plan->admittedImmediateFrame,
                            primary, engine.timelineArms,
                            &record->primaryGroup)) {
                        ReleaseImmediateActionPlays(plan, count);
                        plan->result = VN_BACKPRESSURE;
                        return false;
                    }
                }
            }
            for (const auto& holder : engine.playableServices) {
                if (!holder.queueTimingPending ||
                    holder.PendingImmediateCohortRoot() != plan->rootHandle)
                    continue;
                if (IsInitialQueueTimingOnlyCurrent(holder)) continue;
                if (holder.QueueFiling().queueTransitionGroupArmCount > UINT16_MAX) {
                    ReleaseImmediateActionPlays(plan, count);
                    plan->result = VN_BACKPRESSURE;
                    return false;
                }
                harken::EngineActionPlayScratch* originalScratch = nullptr;
                std::array<harken::OriginalQueueFutureGroupRegistration*, 2> issuedMembers{};
                for (std::uint32_t preparedIndex = 0;
                     preparedIndex < plan->preparedPlayCount; ++preparedIndex) {
                    auto* candidate = FindImmediateActionPlay(*plan, preparedIndex);
                    if (candidate == nullptr || candidate->row != &holder ||
                        candidate->initialOriginalConditional == nullptr) continue;
                    if (originalScratch != nullptr || !holder.queueFirstContinuationLane ||
                        holder.QueuePayload().queueUnplacedGroupCount != 2u ||
                        play->row->variableControlIndependentFrontier) {
                        ReleaseImmediateActionPlays(plan, count);
                        plan->result = VN_BACKPRESSURE;
                        return false;
                    }
                    originalScratch = candidate;
                }
                for (std::uint32_t slice = 0;
                     slice < holder.QueuePayload().queueUnplacedGroupCount; ++slice) {
                    harken::ScheduleGroupSliceInput group{};
                    group.executeFrame =
                        holder.QueuePayload().queueUnplacedGroupFrames[slice];
                    const bool initial = holder.queueFirstContinuationLane &&
                        slice == 0u;
                    group.decision = holder.queueFirstContinuationLane &&
                        !initial ? holder.QueueFiling().queueDecision :
                        holder.initialQueueEntryDecision;
                    group.sliceIndex = holder.queueFirstContinuationLane
                        ? static_cast<std::uint16_t>(initial ? 0u : slice - 1u)
                        : static_cast<std::uint16_t>(slice);
                    group.members = initial
                        ? (holder.QueuePayload().queueInitialCurrentDelayedCount == 0u ? nullptr
                            : holder.QueuePayload().queueInitialCurrentDelayedArms.data())
                        : (holder.QueueFiling().queueTransitionGroupArmCount == 0u ? nullptr
                            : holder.QueueFiling().queueTransitionGroupArms.data());
                    group.memberCount = initial ? holder.QueuePayload().queueInitialCurrentDelayedCount :
                        static_cast<std::uint16_t>(
                            holder.QueueFiling().queueTransitionGroupArmCount);
                    group.sourceControlCount = initial ? 0u :
                        static_cast<std::uint16_t>(
                            holder.QueueFiling().queueSourceControlArmCount);
                    harken::ScheduleGroupSliceIdentity identity{};
                    const bool originalC0Member = engine.OriginalInitialC0FactoryRequested(attempt) &&
                        originalScratch != nullptr;
                    if (!(originalC0Member
                            ? engine.ReserveOriginalInitialC0MemberGroup(attempt, !initial,
                                plan->admittedImmediateFrame, group, &identity, &issuedMembers[slice])
                            : engine.ReserveOriginalQueueLaneGroup(plan->rootHandle,
                                plan->admittedImmediateFrame, group, engine.timelineArms, &identity, nullptr,
                                originalScratch == nullptr ? nullptr : &issuedMembers[slice]))) {
                        ReleaseImmediateActionPlays(plan, count);
                        plan->result = VN_BACKPRESSURE;
                        return false;
                    }
                    if (originalScratch != nullptr) {
                        originalScratch->initialOriginalGroupRoot = plan->rootHandle;

                        originalScratch->initialOriginalGroupAttemptGeneration = attempt.generation;
                        originalScratch->initialOriginalCohortService = attempt.initialService;
                        originalScratch->initialOriginalCohortInvocationGeneration =
                            attempt.initialInvocationGeneration;
                    }
                    if (play->row->variableControlIndependentFrontier &&
                        holder.queueFirstContinuationLane) {
                        harken::EngineQueueContinuationRecord* record = nullptr;
                        auto recordIndex = attempt.queueContinuationHead;
                        for (std::uint32_t candidate = 0;
                             candidate < attempt.queueContinuationCount;
                             ++candidate) {
                            if (recordIndex >=
                                engine.queueContinuationRecords.size()) break;
                            auto& current =
                                engine.queueContinuationRecords[recordIndex];
                            if (current.occupied &&
                                current.service == holder.identity &&
                                current.queue.slot ==
                                    holder.queueInstance.slot &&
                                current.queue.generation ==
                                    holder.queueInstance.generation) {
                                record = &current;
                                break;
                            }
                            recordIndex = current.next;
                        }
                        if (record == nullptr ||
                            (initial && record->prerequisiteMember.Exact()) ||
                            (slice == 1u && record->conditionalMember.Exact()) ||
                            (slice == 2u && record->targetMember.Exact())) {
                            ReleaseImmediateActionPlays(plan, count);
                            plan->result = VN_BACKPRESSURE;
                            return false;
                        }
                        if (initial) {
                            record->prerequisiteMember = identity;
                            if (!engine.timelinePool.AcquireScheduleGroupReader(
                                    identity,
                                    &record->prerequisiteMemberPin)) {
                                ReleaseImmediateActionPlays(plan, count);
                                plan->result = VN_BACKPRESSURE;
                                return false;
                            }
                        } else (slice == 1u ? record->conditionalMember : record->targetMember) = identity;
                    } else if (play->row->variableControlIndependentFrontier &&
                               !holder.queueFirstContinuationLane) {
                        harken::EngineQueueFutureRecord* record = nullptr;
                        auto recordIndex = attempt.queueFutureHead;
                        for (std::uint32_t candidate = 0;
                             candidate < attempt.queueFutureCount; ++candidate) {
                            if (recordIndex >= engine.queueFutureRecords.size())
                                break;
                            auto& current = engine.queueFutureRecords[recordIndex];
                            if (current.occupied &&
                                current.service == holder.identity &&
                                current.queue.slot ==
                                    holder.queueInstance.slot &&
                                current.queue.generation ==
                                    holder.queueInstance.generation) {
                                record = &current;
                                break;
                            }
                            recordIndex = current.next;
                        }
                        if (record == nullptr ||
                            (slice == 0u && record->sourceMember.Exact()) ||
                            (slice == 1u && record->targetMember.Exact())) {
                            ReleaseImmediateActionPlays(plan, count);
                            plan->result = VN_BACKPRESSURE;
                            return false;
                        }
                        (slice == 0u ? record->sourceMember :
                            record->targetMember) = identity;
                    }
                }
                if (engine.HasInitialSoundQueueCohort(attempt) &&
                    (originalScratch == nullptr || issuedMembers[0] == nullptr || issuedMembers[1] == nullptr ||
                     !engine.DeclareInitialSoundQueueCompanionFromFactoryOutputs(attempt,
                         *originalScratch, *issuedMembers[0], *issuedMembers[1]))) {
                    ReleaseImmediateActionPlays(plan, count);
                    plan->result = VN_BACKPRESSURE;
                    return false;
                }
                if (originalScratch != nullptr &&
                    (issuedMembers[0] == nullptr || issuedMembers[1] == nullptr ||
                     !engine.PrepareIssuedOriginalQueueConditionalClock(
                         *originalScratch->initialOriginalConditional,
                         *issuedMembers[0], *issuedMembers[1]))) {
                    ReleaseImmediateActionPlays(plan, count);
                    plan->result = VN_BACKPRESSURE;
                    return false;
                }
            }
        }
        if (engine.immediateLaneReservedHookForTest != nullptr)
            engine.immediateLaneReservedHookForTest(
                engine, engine.immediateLaneReservedContextForTest);
        if (engine.forceImmediateLaneReservationFailureForTest) {
            engine.forceImmediateLaneReservationFailureForTest = false;
            ReleaseImmediateActionPlays(plan, count);
            plan->result = VN_BACKPRESSURE;
            return false;
        }
        break;
    }
    if (plan->materializingDeferred && !PrepareDeferredInitialScheduleProducers(*plan)) {
        ReleaseImmediateActionPlays(plan, count);
        plan->result = VN_BACKPRESSURE;
        return false;
    }
    plan->result = VN_OK;
    return true;
}

bool ReleaseQueueEntryDecisionOwner(harken::Engine& engine,
    harken::EngineInitialQueueEntryDecisionOwner& owner) noexcept {
    bool resolved = true;
    if (owner.borrowedCurrent != nullptr) {
        resolved = ResolveBorrowedInitialQueueCurrent(engine, owner) != nullptr;
        if (resolved) owner = {};
        return resolved;
    }
    if (owner.transferred) {
        auto* holder = engine.ResolvePlayableService(
            owner.service, owner.owner, owner.ownerEpoch);
        const bool exact = holder != nullptr &&
            holder->invocationGeneration == owner.invocationGeneration &&
            holder->initialQueueEntryDecision.slot == owner.committed.slot &&
            holder->initialQueueEntryDecision.generation ==
                owner.committed.generation;
        resolved = exact && TransferDecisionRetirement(
            engine, owner.committed, true);
        if (resolved) holder->initialQueueEntryDecision = {};
    } else if (owner.reservation.Valid()) {
        const auto token = owner.reservation.Token();
        resolved = engine.decisions.CancelPreparedReservation(
            &owner.reservation);
        if (resolved) {
            auto* holder = engine.ResolvePlayableService(
                owner.service, owner.owner, owner.ownerEpoch);
            if (holder != nullptr &&
                holder->invocationGeneration ==
                    owner.invocationGeneration &&
                holder->initialQueueEntryDecision.slot ==
                    token.slot &&
                holder->initialQueueEntryDecision.generation ==
                    token.generation)
                holder->initialQueueEntryDecision = {};
        }
    }
    if (resolved) owner = {};
    return resolved;
}

bool ValidateQueueEntryDecisionOwner(harken::Engine& engine,
    const harken::EngineInitialQueueEntryDecisionOwner& owner,
    harken::ActionFiringHandle root) noexcept {
    const auto* holder = engine.ResolvePlayableService(
        owner.service, owner.owner, owner.ownerEpoch);
    const auto ownerToken = InitialQueueOwnerToken(engine, owner);
    return holder != nullptr && ownerToken.Valid() &&
        !owner.transferred && SameCanonicalDecision(holder->initialQueueEntryDecision, ownerToken) &&
        holder->invocationGeneration == owner.invocationGeneration &&
        holder->PendingImmediateCohortRoot() == root && holder->queueTimingPending;
}

bool CommitQueueEntryDecisionOwner(harken::Engine& engine,
    harken::EngineInitialQueueEntryDecisionOwner& owner,
    harken::LogicCommitSequence sequence, std::uint64_t attemptGeneration) noexcept {
    auto* holder = engine.ResolvePlayableService(
        owner.service, owner.owner, owner.ownerEpoch);
    harken::DecisionToken committed{};
    bool committedOk = false;
    if (owner.borrowedCurrent != nullptr) {
        auto* current = ResolveBorrowedInitialQueueCurrent(engine, owner);
        committedOk = current != nullptr && holder != nullptr &&
            current->canonicalProgress == harken::EngineInitialQueueDecisionProgress::PrivateOpen &&
            current->decisionCommitted && !current->decision.Valid() &&
            current->canonicalTicket == sequence && holder->QueuePayload().queueTicket == sequence &&
            SameCanonicalDecision(holder->QueueFiling().queueDecision, current->canonicalDecision) &&
            holder->QueuePayload().privateInitialQueueCurrent == current &&
            engine.decisions.MatchesOpenReservation(current->canonicalDecision,
                current->canonicalRequest);
        if (committedOk) committed = current->canonicalDecision;
    } else if (holder != nullptr) committedOk = engine.decisions.CommitPreparedReservation(
        &owner.reservation, sequence, &committed);
    if (!committedOk) return false;
    holder->initialQueueEntryDecision = committed;
    holder->QueuePayload().initialQueueEntryAttemptGeneration = attemptGeneration;
    owner.committed = committed;
    owner.transferred = true;
    return true;
}

bool ReleaseInitialQueueEntryDecisionOwners(
    harken::Engine& engine, harken::ActionFiringHandle root) noexcept {
    auto& owners = engine.initialQueueEntryDecisionOwnersScratch;
    bool released = true;
    for (std::uint32_t index = engine.initialQueueEntryDecisionOwnerCount;
         index-- > 0;) {
        auto& owner = owners[index];
        if (owner.root == 0) continue;
        if (owner.root != root) {
            released = false;
            continue;
        }
        if (owner.borrowedCurrent != nullptr) {
            const auto storage = std::find_if(engine.actionPlayStorage.begin(), engine.actionPlayStorage.end(),
                [&owner](const auto& candidate) noexcept {
                    return BorrowsInitialQueueCurrentFrom(owner, candidate);
                });
            released = ReleaseBorrowedInitialQueueEntry(engine, owner,
                storage != engine.actionPlayStorage.end() ? &*storage : nullptr) && released;
        } else {
            released = ReleaseQueueEntryDecisionOwner(engine, owner) && released;
        }
    }
    TrimInitialQueueEntryDecisionOwners(engine);
    return released;
}

bool HasInitialQueueEntryDecisionOwners(
    const harken::Engine& engine, harken::ActionFiringHandle root) noexcept {
    for (std::uint32_t index = 0; index < engine.initialQueueEntryDecisionOwnerCount; ++index) {
        const auto owner = engine.initialQueueEntryDecisionOwnersScratch[index].root;
        if (owner != 0) return owner == root;
    }
    return false;
}

bool ReleaseInitialQueueEntryDecisionOwners(
    ImmediateActionPlan& plan) noexcept {
    return ReleaseInitialQueueEntryDecisionOwners(*plan.engine,
                                                 plan.rootHandle);
}

bool ReserveImmediateActionPlays(void* opaque,
                                 std::uint32_t count) noexcept {
    const bool reserved = ReserveImmediateActionPlaysImpl(opaque, count);
    if (opaque == nullptr) return reserved;
    auto& plan = *static_cast<ImmediateActionPlan*>(opaque);
    if (reserved) {
        const auto status = ReserveInitialMusicAudio(plan);
        if (status == VN_OK) return true;
        plan.result = status;
        ReleaseImmediateActionPlays(opaque, count);
        return false;
    }
    const auto* attempt = plan.engine == nullptr ? nullptr :
        FindImmediateEntryAttempt(*plan.engine, plan.rootHandle);
    if (attempt != nullptr && attempt->lane.Valid()) return false;
    if (plan.engine != nullptr &&
        HasInitialQueueEntryDecisionOwners(*plan.engine, plan.rootHandle) &&
        !ReleaseInitialQueueEntryDecisionOwners(plan))
        plan.engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    return false;
}

bool OriginalUnpublishedImmediateEntryStorageRetained(
    const harken::Engine& engine,
    const harken::EngineImmediateEntryAttempt& attempt,
    std::uint64_t completedAudioSequence) noexcept {
    if (!engine.OwnsImmediateEntryAttemptStorage(attempt) || !attempt.active ||
        attempt.root == 0 || attempt.generation == 0 || !attempt.lane.Valid() ||
        attempt.originalLaneFactoryRoot != attempt.root ||
        attempt.originalLaneFactoryAttemptGeneration != attempt.generation ||
        !engine.immediateActionLane.IsOriginalAttemptLifetimePinFor(
            attempt.originalLaneLifetime, attempt.lane, attempt.root)) return false;
    return engine.immediateActionLane.ObserveOriginalUnpublishedStorageOnlyRetention(
        attempt.originalLaneLifetime, attempt.lane, attempt.root,
        completedAudioSequence);
}

void ReleaseImmediateActionPlays(void* opaque,
                                 std::uint32_t count) noexcept {
    auto* plan = static_cast<ImmediateActionPlan*>(opaque);
    if (plan == nullptr || plan->engine == nullptr ||
        count != plan->playCount + plan->stopCount) {
        return;
    }
    plan->initialMusic.reset();
    plan->musicHistory.reset();
    if (plan->playCommandsReserved) {
        plan->playCommandsCancelledUnpublished =
            plan->playCommandsDisposition.CancelledUnpublishedFrom(plan->engine->commands) ||
            plan->engine->commands.CancelReservedBatchExact(&plan->playCommands);
        if (!plan->playCommandsCancelledUnpublished) {
            plan->engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return;
        }
        plan->playCommandsReserved = false;
    }
    // Return real unpublished Source borrows before their groups and Decisions.
    if (!WithdrawUnpublishedImmediateActionSources(*plan)) {
        plan->engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return;
    }
    bool laneRetired = true;
    for (std::uint32_t index = 0; index < plan->preparedPlayCount; ++index) {
        auto* scratch = FindImmediateActionPlay(*plan, index);
        if (scratch != nullptr && !CancelPrivateInitialVcPageCohort(*plan->engine, *scratch)) {
            plan->engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return;
        }
    }
    bool originalInitialCleanup = false;
    if (!AbortInitialQueueConditionalOriginals(*plan, &originalInitialCleanup)) return;
    if (plan->reservedCohortAttempt != nullptr) {
        auto& attempt = *plan->reservedCohortAttempt;
        const auto completed = plan->engine->mixer.BlocksRendered();
        const bool continuationReadersReleased =
            ReleaseQueueContinuationReaderPins(*plan->engine, attempt, completed);
        const bool futureReadersReleased =
            ReleaseQueueFutureReaderPins(*plan->engine, attempt, completed);
        if (!continuationReadersReleased || !futureReadersReleased)
            plan->engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        const bool groupsCancelled =
            plan->engine->CancelOriginalQueueLaneGroups(
                plan->rootHandle, plan->engine->mixer.BlocksRendered());
        if (!groupsCancelled && !InitialQueueOriginalAttemptRetryRetained(*plan, attempt))
            plan->engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        bool groupsDisposed = groupsCancelled;
        if (groupsCancelled) {
            for (std::uint32_t index = 0; index < plan->preparedPlayCount; ++index) {
                auto* original = FindImmediateActionPlay(*plan, index);
                if (original != nullptr && original->initialOriginalGroupRoot == plan->rootHandle &&
                    original->initialOriginalGroupAttemptGeneration == attempt.generation) {
                    original->initialOriginalGroupsDisposed = true;
                }
            }
            attempt.ClearQueuePrimaryGroups();
            groupsDisposed = MarkQueueContinuationGroupsCancelled(*plan->engine, attempt);
            groupsDisposed = MarkQueueFutureGroupsCancelled(*plan->engine, attempt) && groupsDisposed;
            if (!groupsDisposed) plan->engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
        bool retired = true;
        bool coordinatorReleased = false;
        bool storagePrefixReleased = false;
        if (attempt.plainSelected) attempt.plainLayout = {};
        if (attempt.lane.Valid()) {
            const bool cancelled = plan->engine->immediateActionLane.Cancel(attempt.lane);
            const bool storageRetained = continuationReadersReleased && futureReadersReleased &&
                groupsCancelled && groupsDisposed && cancelled &&
                OriginalUnpublishedImmediateEntryStorageRetained(*plan->engine, attempt, completed);
            if (storageRetained) {
                // A foreign storage loan cannot retain real prepared coordinator owners.
                coordinatorReleased = ReleaseInitialQueueCoordinator(*plan->engine, attempt);
                const bool entryOwnersReleased = ReleaseInitialQueueEntryDecisionOwners(*plan);
                storagePrefixReleased = coordinatorReleased && entryOwnersReleased;
                if (!storagePrefixReleased && !InitialQueueOriginalAttemptRetryRetained(*plan, attempt))
                    plan->engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            }
            retired = plan->engine->RetireOriginalImmediateEntryLane(attempt, completed);
            if (retired) {
                MarkOriginalPlainLaneRetired(*plan->engine, attempt);
                attempt.lane = {};
            }
        }
        laneRetired = retired || storagePrefixReleased;
        if (retired && groupsCancelled &&
            (coordinatorReleased || ReleaseInitialQueueCoordinator(*plan->engine, attempt))) {
            (void)attempt.gate.Abort(attempt.generation);
            (void)attempt.gate.Retire(attempt.generation);
            plan->engine->SetImmediateEntryAttemptActive(attempt, false);
            attempt.root = 0;
            ClearPrivateImmediateVcProducerChain(attempt);
        } else if (retired && groupsCancelled &&
                   !InitialQueueOriginalAttemptRetryRetained(*plan, attempt)) {
            plan->engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
        plan->reservedCohortAttempt = nullptr;
    }
    if (laneRetired &&
        !ReleaseInitialQueueEntryDecisionOwners(*plan))
        plan->engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    if (plan->playCommandsReserved) {
        plan->engine->commands.CancelReservedBatch(
            &plan->playCommands);
        plan->playCommandsReserved = false;
    }
    if (!ReleaseImmediateActionStops(*plan)) {
        plan->engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    }
    for (std::uint32_t index = plan->playCount; index-- > 0;) {
        auto* attempt = FindImmediateActionPlay(*plan, index);
        if (attempt == nullptr) continue;
        auto& scratch = *attempt;
        const bool rollbackStart =
            scratch.prepared ||
            (plan->materializingDeferred && scratch.row != nullptr &&
             (scratch.row->phase != harken::EnginePlayableStartPhase::Free ||
              scratch.row->rootInstance != 0 ||
              scratch.row->Invocation().packLease.leaseToken != 0));
        ImmediateActionReleaseWait wait = ImmediateActionReleaseWait::None;
        if (rollbackStart &&
            !ReleaseImmediateActionPlay(*plan->engine, &scratch, plan, &wait) &&
            wait != ImmediateActionReleaseWait::OriginalQueueSuccessor &&
            wait != ImmediateActionReleaseWait::OriginalPackStorage &&
            wait != ImmediateActionReleaseWait::DeferredContainerCleanup &&
            !InitialQueueOriginalScratchRetryRetained(*plan->engine, scratch)) {
            plan->engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
    }
    CancelImmediateActionPreparedVariables(*plan);
    plan->playCommandCount = 0;
    plan->playFrameCount = 0;
}

bool FailCommittedImmediateActionPlaySteps(
    ImmediateActionPlan& plan) noexcept {
    if (plan.engine == nullptr || plan.materializingDeferred) {
        return true;
    }
    bool failed = true;
    for (std::uint32_t index = 0; index < plan.stepCount; ++index) {
        const auto& planned = plan.engine->actionStepPlanScratch[index];
        if (planned.step == nullptr || planned.deferred ||
            planned.cooldownSuppressed || planned.quantizeSuppressed ||
            planned.step->opcode != harken::ActionOpcodeV1::Play) {
            continue;
        }
        harken::ActionFiringStepResult result =
            MakeImmediateActionStepResult(
                plan, planned, harken::ActionStepState::Failed);
        result.result = VN_RUNTIME_RECREATE_REQUIRED;
        result.terminalReason =
            harken::ActionTerminalReason::GenerationExhausted;
        const auto handle =
            plan.engine->actionFiringPlanScratch[planned.firingIndex].handle;
        failed = plan.engine->actionFirings.TransitionStep(
                     handle, planned.step->authoredEventIndex,
                     harken::ActionStepState::Active, result) &&
                 failed;
    }
    return failed;
}

bool DeclarePrivateInitialVcLaneMembers(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    auto& held = scratch.privateInitialVcPageCohort;
    if (held.backing != harken::EngineActionPlayScratch::PrivateInitialVcPageCohort::Backing::ImmediateLane)
        return !held.laneTransferRequired;
    const auto* attempt = FindImmediateEntryAttempt(engine, held.cohortRoot);
    if (attempt == nullptr || !attempt->lane.Valid() || scratch.row == nullptr)
        return false;
    if (!held.originalLane.Valid()) {
        if (held.laneTransferRequired || held.laneMembersDeclared ||
            held.laneFirstMemberOrdinal != UINT32_MAX ||
            held.laneEntryOrdinal != UINT32_MAX ||
            held.originalLane.slot != UINT32_MAX || held.originalLane.generation != 0 ||
            held.originalLaneDemand.events != 0 || held.originalLaneDemand.groups != 0 ||
            held.originalLaneDemand.members != 0 || held.originalLaneDemand.buckets != 0)
            return false;
        held.originalLane = attempt->lane;
        held.originalLaneDemand = attempt->originalLaneDemand;
    }
    if (held.originalLane.slot != attempt->lane.slot ||
        held.originalLane.generation != attempt->lane.generation ||
        held.originalLaneDemand.events != attempt->originalLaneDemand.events ||
        held.originalLaneDemand.groups != attempt->originalLaneDemand.groups ||
        held.originalLaneDemand.members != attempt->originalLaneDemand.members ||
        held.originalLaneDemand.buckets != attempt->originalLaneDemand.buckets)
        return false;
    if (held.laneMembersDeclared)
        return held.laneFirstMemberOrdinal != UINT32_MAX && held.laneMemberCount != 0;
    if (held.laneFirstMemberOrdinal != UINT32_MAX || held.laneMemberCount != 0) return false;
    std::uint32_t memberCount = 0;
    for (std::uint32_t side = 0; side < held.laneSides.size(); ++side) {
        const auto& input = held.descriptors[side];
        if (input.members == nullptr || input.memberCount == 0 ||
            input.memberCount > held.laneMemberManifests.size() - memberCount) return false;
        for (std::uint32_t member = 0; member < input.memberCount; ++member) {
            std::uint32_t ordinal = UINT32_MAX;
            auto& manifest = held.laneMemberManifests[memberCount];
            if (!BuildInitialVcLaneMemberManifest(engine, *scratch.row, held.laneSides[side],
                    input.members[member], &manifest) ||
                !engine.immediateActionLane.DeclareMember(held.originalLane, manifest, &ordinal)) return false;
            if (memberCount == 0) held.laneFirstMemberOrdinal = ordinal;
            if (static_cast<std::uint64_t>(ordinal) !=
                static_cast<std::uint64_t>(held.laneFirstMemberOrdinal) + memberCount) return false;
            ++memberCount;
        }
    }
    if (memberCount != scratch.row->scheduleLeafCount) return false;
    held.laneMemberCount = memberCount;
    held.laneMembersDeclared = true;
    return true;
}

bool ProvePrivateInitialVcLaneTransfer(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    auto& held = scratch.privateInitialVcPageCohort;
    if (held.backing != harken::EngineActionPlayScratch::PrivateInitialVcPageCohort::Backing::ImmediateLane)
        return !held.laneTransferRequired;
    // An already acquired participant is never replaced by another request.
    if (held.LaneTransferHeld()) return false;
    const auto refuse = [&]() noexcept {
        ReleasePreparedTimelineVoiceProofs(scratch);
        return false;
    };
    if (!DeclarePrivateInitialVcLaneMembers(engine, scratch)) return refuse();
    // Declaration records original metadata; this acquisition selects the right.
    held.laneTransferRequired = true;
    if (!engine.immediateActionLane.MatchesReservedMemberSpan(held.originalLane,
            held.cohortRoot, held.originalLaneDemand, held.laneFirstMemberOrdinal,
            held.laneMemberManifests.data(), held.laneMemberCount)) return refuse();
    for (std::uint32_t position = 0; position < held.laneTransferProofs.size(); ++position) {
        if (engine.privateInitialVcLaneTransferHookForTest != nullptr)
            engine.privateInitialVcLaneTransferHookForTest(engine, scratch, position,
                engine.privateInitialVcLaneTransferContextForTest);
        harken::ScheduleGroupSliceInput primary{};
        primary.executeFrame = held.frame;
        primary.decision = held.coordinator;
        const auto& descriptor = position < 2 ? held.descriptors[position] : primary;
        if (!engine.timelinePool.ProvePrivateImmediateLaneGroupTransfer(
                held.laneOriginals[position], held.cohortRoot, held.frame, descriptor,
                engine.timelineArms, &held.laneTransferProofs[position])) return refuse();
    }
    harken::ImmediateLanePrivateVariableControlEntryScope entryScope{};
    if (!BuildPrivateInitialVcLaneEntryScope(engine, scratch, &entryScope)) return refuse();
    if (held.laneEntryOrdinal == UINT32_MAX) {
        if (!engine.immediateActionLane.DeclarePrivateVariableControlEntry(held.originalLane,
                held.cohortRoot, held.originalLaneDemand, entryScope, engine.timelinePool,
                engine.timelineArms, engine.decisions, held.laneOriginals,
                held.laneTransferProofs, &held.laneEntryOrdinal)) return refuse();
    } else if (!engine.immediateActionLane.MatchesPrivateVariableControlEntry(held.originalLane,
            held.cohortRoot, held.originalLaneDemand, held.laneEntryOrdinal, entryScope,
            engine.timelinePool, engine.timelineArms, engine.decisions,
            held.laneOriginals, held.laneTransferProofs)) return refuse();
    held.laneEntry = entryScope.entry;
    if (engine.privateInitialVcLaneTransferHookForTest != nullptr)
        engine.privateInitialVcLaneTransferHookForTest(engine, scratch, 3,
            engine.privateInitialVcLaneTransferContextForTest);
    if (!ValidatePrivateInitialVcLaneTransfer(engine, scratch)) return refuse();
    return true;
}

bool ProvePrivateInitialVcPageTransfer(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    auto& held = scratch.privateInitialVcPageCohort;
    // Refuse reentry without releasing the original acquired participants.
    if (held.PageTransferHeld(scratch.frontierPreparedPrimary)) return false;
    if (!held.pageTransferRequired)
        return held.backing != harken::EngineActionPlayScratch::PrivateInitialVcPageCohort::Backing::Page;
    const auto refuse = [&held]() noexcept { held.ReleasePageTransferProofs(); return false; };
    if (held.backing != harken::EngineActionPlayScratch::PrivateInitialVcPageCohort::Backing::Page ||
        scratch.row == nullptr || held.sequence == 0 ||
        held.pageTransferScope.sequence != held.sequence ||
        held.pageTransferScope.cohortRoot != scratch.row->Invocation().actionFiring ||
        held.pageTransferScope.world != scratch.row->Invocation().worldGeneration ||
        held.pageTransferScope.attemptGeneration != scratch.storage.generation ||
        held.frame != scratch.row->startFrame) return refuse();
    harken::ScheduleGroupSliceInput primary{};
    primary.executeFrame = held.frame;
    primary.decision = held.coordinator;
    for (std::size_t position = 0; position < held.pageTransferProofs.size(); ++position) {
        auto& original = position < 2 ? held.sides[position] : scratch.frontierPreparedPrimary;
        const auto& input = position < 2 ? held.descriptors[position] : primary;
        harken::ScheduleGroupSliceIdentity prospective{};
        if (!original.CaptureProspectiveIdentity(&prospective) ||
            !(prospective == held.pageProspectiveIdentities[position]) ||
            !engine.timelinePool.ProvePreparedPageGroupTransfer(original, held.pageTransferScope,
                input, engine.timelineArms, &held.pageTransferProofs[position])) return refuse();
        if (engine.privateInitialVcPageTransferHookForTest != nullptr)
            engine.privateInitialVcPageTransferHookForTest(engine, scratch,
                static_cast<std::uint32_t>(position), engine.privateInitialVcPageTransferContextForTest);
    }
    if (engine.privateInitialVcPageTransferHookForTest != nullptr)
        engine.privateInitialVcPageTransferHookForTest(engine, scratch, 3,
            engine.privateInitialVcPageTransferContextForTest);
    if (!ValidatePrivateInitialVcPageTransfer(engine, scratch)) return refuse();
    return true;
}

bool CapturePrivateInitialVcPreparedOwner(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch, harken::FrontierOwnerIdentity* out) noexcept {
    if (out == nullptr || scratch.row == nullptr) return false;
    struct Identity { harken::PlayableInstanceHandle parent = 0; std::uint64_t epoch = 0; };
    const auto capture = [&](harken::PlayableInstanceHandle handle, Identity* identity) noexcept {
        if (handle == 0 || identity == nullptr) return false;
        if (scratch.instance.Valid() && scratch.instance.Handle() == handle) {
            *identity = {scratch.instance.Parent(), scratch.instance.ScheduleEpoch()};
            return identity->epoch != 0;
        }
        const harken::PreparedPlayableInstance* found = nullptr;
        for (std::uint32_t index = 0; index < scratch.playableTreeExecutor.InstanceReservationCount(); ++index) {
            const auto* token = scratch.playableTreeExecutor.PreparedInstanceToken(index);
            if (token == nullptr || !token->Valid() || token->Handle() != handle) continue;
            if (found != nullptr) return false;
            found = token;
        }
        if (found != nullptr) {
            *identity = {found->Parent(), found->ScheduleEpoch()};
            return identity->epoch != 0;
        }
        const auto live = engine.playableInstances.Classify(handle);
        if (!live.live || live.scheduleEpoch == 0) return false;
        *identity = {live.parent, live.scheduleEpoch};
        return true;
    };
    const auto& row = *scratch.row;
    Identity child{}, parent{}, invocation{};
    if (!capture(row.ownerInstance, &child) || child.epoch != row.ownerEpoch ||
        !capture(row.rootInstance, &invocation) ||
        (child.parent != 0 && !capture(child.parent, &parent))) return false;
    const harken::FrontierOwnerIdentity owner{row.ownerInstance, child.epoch, child.parent,
        child.parent == 0 ? 0 : parent.epoch, row.rootInstance, invocation.epoch,
        row.identity.slot, row.identity.generation};
    if (!owner.Valid()) return false;
    *out = owner;
    return true;
}

bool ProvePrivateInitialVcPageBatchTransfer(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept {
    auto& held = scratch.privateInitialVcPageCohort;
    if (held.pageBatchTransferProof.Valid() || scratch.queueTransactions.Held()) return false;
    if (!held.pageBatchSelected) return !held.pageTransferRequired;
    const auto refuse = [&held]() noexcept { held.ReleasePageTransferProofs(); return false; };
    if (!ValidatePrivateInitialVcPageTransfer(engine, scratch) ||
        held.sequence == 0 || held.pageTransferScope.sequence != held.sequence) return refuse();
    harken::FrontierOwnerIdentity actualOwner{};
    if (!CapturePrivateInitialVcPreparedOwner(engine, scratch, &actualOwner)) return refuse();
    const std::array<std::size_t, 5> placement{2, 0, 1, 0, 1};
    for (std::size_t index = 0; index < placement.size(); ++index) {
        const auto& binding = held.pageBatchPlannedBindings[index];
        if (!(binding.owner == actualOwner) || !(binding.entry.owner == actualOwner) ||
            binding.entry.coordinator.slot != held.coordinator.slot ||
            binding.entry.coordinator.generation != held.coordinator.generation ||
            !(binding.group == held.pageProspectiveIdentities[placement[index]])) return refuse();
    }
    if (!engine.timelinePool.ProvePreparedPageBatchTransfer(scratch.queueTransactions,
            held.pageTransferScope, held.pageBatchOriginalEvents, held.pageBatchPlannedBindings,
            &held.pageBatchTransferProof)) return refuse();
    if (engine.privateInitialVcPageBatchHookForTest != nullptr)
        engine.privateInitialVcPageBatchHookForTest(engine, scratch, 2,
            engine.privateInitialVcPageBatchContextForTest);
    return ValidatePrivateInitialVcPageBatch(engine, scratch) || refuse();
}

} // namespace harken_api
