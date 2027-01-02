#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../action/ImmediatePlan.h"
#include "../playback/ChildHandoff.h"
#include "../playback/InitialFrontier.h"
#include "../playback/PreparationContracts.h"
#include "../playback/VoiceInstallPlan.h"
#include "../schedule/MaterializedSchedule.h"
#include "../schedule/NativeTransition.h"
#include "FrontierPath.h"
#include "PreparationContext.h"
#include "TraversalPlan.h"
#include "VariableFrontier.h"

namespace harken_api {

template <typename World>
bool NeedsQueueChildService(const World&, const harken::PlayableRefV1&, const harken::Engine&) noexcept;

template <typename World>
bool NeedsQueueChildService(const World& world, const harken::PlayableRefV1& child,
    const harken::Engine& engine) noexcept {
    auto terminal = child;
    if (terminal.kind == harken::PlayableKindV1::Container &&
        !ResolveStaticQueueChildTerminal(world, terminal, &terminal)) {
        const auto* program = FindVariableControlNestedContainer(world, child);
        return program && program->mode != harken::ContainerModeV1::VariableControl &&
            ReadPlayableLoopCount(world, child.stableId) == 1;
    }
    if (terminal.kind != harken::PlayableKindV1::Track && terminal.kind != harken::PlayableKindV1::Segment)
        return false;
    auto singleTrack = terminal;
    if (singleTrack.kind == harken::PlayableKindV1::Segment) {
        const auto segment = FindSegmentSchedule(world, singleTrack);
        if (segment != nullptr && segment->trackRefCount == 1) singleTrack = segment->trackRefs[0].trackDefinition;
    }
    if (singleTrack.kind == harken::PlayableKindV1::Track) {
        const auto track = FindTrackSchedule(world, singleTrack);
        if (track != nullptr && track->placementCount == 1 && track->placements[0].content.kind == harken::PlayableKindV1::Container) {
            const auto* inner = FindVariableControlNestedContainer(world, track->placements[0].content);
            if (inner && (inner->childCount == 1 || inner->mode == harken::ContainerModeV1::VariableControl)) return false;
        }
    }
    auto& schedule = g_queueShapeProbe;
    if constexpr (std::is_same_v<World, harken::PackPlaybackView>)
        return MaterializeSchedule(world, terminal, engine.config.mixRate.SampleRate(),
            engine.config.maxKnownScheduleLeaves, harken::kSelectionPathNodeCapacity, &schedule) ==
            ScheduleMaterializeStatus::Dynamic;
    else
        return MaterializeSchedule(world, terminal, engine.config.mixRate.SampleRate(), &schedule) ==
            ScheduleMaterializeStatus::Dynamic;
}

enum class SingleLeafTree { Prepare, Reuse, StaticQueuePath };

bool PrepareVariableInitialNativeForest(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool PrepareVariableScheduleBranches(ContainerPreparationContext& context,
    harken::EngineActionPlayScratch& scratch,
    const harken::ContainerProgramViewV3& program,
    std::span<const std::uint8_t> dynamic,
    std::span<const std::uint32_t> ordinals,
    std::uint64_t startFrame, std::uint64_t endFrame,
    harken::VariablePlaybackOrder originalOrder, bool haveDiscrete) noexcept;

bool BindVariableScheduleMembers(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent) noexcept;

template <typename World>
bool RequiresDynamicCompositeSelection(const harken::Engine& engine, const World& world,
    const harken::PlayableRefV1& root, bool includeDistantLeaves = true) noexcept {
    auto& schedule = g_actionMaterialization.schedule;
    const auto status = [&] {
        if constexpr (std::is_same_v<World, harken::PackPlaybackView>)
            return MaterializeSchedule(world, root, engine.config.mixRate.SampleRate(),
                engine.config.maxKnownScheduleLeaves, harken::WorldCapacitySummaryV1{}.maxTrackSegmentScheduleDepth, &schedule);
        else return MaterializeSchedule(world, root, engine.config.mixRate.SampleRate(), &schedule);
    }();
    return status == ScheduleMaterializeStatus::Dynamic ||
        (includeDistantLeaves && status == ScheduleMaterializeStatus::Ok && std::any_of(schedule.leaves.begin(), schedule.leaves.begin() + schedule.leafCount,
            [&](const auto& leaf) { return leaf.startOffsetFrames >= engine.timelinePool.WindowEndFrame() - engine.timelinePool.WindowStartFrame(); }));
}

template <typename World>
bool ContainsCompositeSelection(const harken::Engine& engine, const harken::PlayableExecutionAuthority& authority, const World& world,
    const harken::ContainerProgramViewV3& program, std::uint32_t depth) noexcept {
    if (depth >= harken::kSelectionPathNodeCapacity) return false;
    for (std::uint32_t index = 0; index < program.childCount; ++index) {
        const auto& child = program.children[index].playable;
        if ((program.mode == harken::ContainerModeV1::SequenceQueue || program.mode == harken::ContainerModeV1::RandomQueue) &&
            child.kind == harken::PlayableKindV1::Container && NeedsQueueChildService(world, child, engine)) return true;
        if ((child.kind == harken::PlayableKindV1::Track || child.kind == harken::PlayableKindV1::Segment) &&
            RequiresDynamicCompositeSelection(engine, world, child)) return true;
        const harken::ContainerProgramViewV3* nested = nullptr;
        if (child.kind != harken::PlayableKindV1::Container ||
            !ResolveSharedContainerProgram(authority, world, child, &nested) || !nested) continue;
        // A variable entry needs a schedulable child when it can be a successor.
        // Keep the original admission of a control used only at the first entry.
        if (nested->mode == harken::ContainerModeV1::VariableControl && program.transitionProgramIndex == UINT32_MAX &&
            ((program.mode == harken::ContainerModeV1::SequenceQueue && (index || program.queueCycle == harken::QueueCycleV1::Loop)) ||
             (program.mode == harken::ContainerModeV1::RandomQueue && (program.childCount > 1 || program.queueCycle == harken::QueueCycleV1::Loop))))
            return true;
        if (ContainsCompositeSelection(engine, authority, world, *nested, depth + 1u)) return true;
    }
    return false;
}

bool CanPublishNativeScheduleTransition(NativeScheduleTransitionPreparation& native) noexcept;

bool PublishNativeScheduleTransition(NativeScheduleTransitionPreparation& native) noexcept;

bool PrepareOriginalSingleNonVariableOwners(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::LogicCommitSequence sequence) noexcept;

} // namespace harken_api
