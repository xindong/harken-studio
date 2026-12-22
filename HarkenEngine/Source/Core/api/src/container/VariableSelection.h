#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/PreparationContracts.h"
#include "../schedule/MaterializedSchedule.h"
#include "TraversalPlan.h"

namespace harken_api {

struct SharedVariableControlDecisionPlan {
    std::array<VnVariableId, 64> variableIds{};
    std::array<VnVariableId, 64> uniqueVariableIds{};
    std::array<harken::ContinuousGridWeight, 64> weights{};
    harken::DiscreteGridSelection discrete{};
    std::uint32_t variableCount = 0;
    std::uint32_t uniqueVariableCount = 0;
    std::uint32_t weightCount = 0;
    bool discreteMatched = false;
};

harken::GridEvaluationStatus CollectSharedVariableControlInputs(
    const harken::ContainerProgramViewV3& program,
    SharedVariableControlDecisionPlan* out) noexcept;

template <typename WorldView>
harken::GridEvaluationStatus PrepareSharedVariableControlDecision(
    harken::Engine& engine, const WorldView& world,
    const harken::ContainerProgramViewV3& program,
    const float* values, std::uint32_t valueCount,
    SharedVariableControlDecisionPlan* out) noexcept {
    if (CollectSharedVariableControlInputs(program, out) !=
        harken::GridEvaluationStatus::Ok) {
        return harken::GridEvaluationStatus::Invalid;
    }
    if (values == nullptr || valueCount != out->variableCount) {
        return harken::GridEvaluationStatus::Invalid;
    }
    const bool discretePresent = program.discreteRowCount != 0;
    const bool continuousPresent = program.continuousRowCount != 0;
    if (discretePresent) {
        const auto status = harken::EvaluateDiscreteGrid(
            program, values, program.discreteAxisCount, &out->discrete);
        if (status != harken::GridEvaluationStatus::Ok) return status;
        out->discreteMatched = out->discrete.matched;
    }
    if (continuousPresent) {
        const auto status = harken::EvaluateContinuousGrid(
            program, values + program.discreteAxisCount,
            program.continuousAxisCount, out->weights.data(),
            std::min<std::uint32_t>(
                static_cast<std::uint32_t>(out->weights.size()),
                engine.config.maxVariableControlActiveRows),
            &out->weightCount);
        if (status != harken::GridEvaluationStatus::Ok) return status;
    }
    const auto validateChild = [&](std::uint32_t ordinal) noexcept {
        const auto* child = FindQueueChild(program, ordinal);
        if (child == nullptr) return false;
        if (child->playable.kind == harken::PlayableKindV1::Sound ||
            child->playable.kind == harken::PlayableKindV1::Container) {
            return true;
        }
        if (child->playable.kind != harken::PlayableKindV1::Track &&
            child->playable.kind != harken::PlayableKindV1::Segment) {
            return false;
        }
        std::uint64_t fingerprint = 0;
        return ResolveScheduleFingerprint(world, child->playable,
                                          &fingerprint) &&
               fingerprint != 0;
    };
    if (out->discreteMatched &&
        !validateChild(out->discrete.childStableOrdinal)) {
        return harken::GridEvaluationStatus::Invalid;
    }
    for (std::uint32_t index = 0; index < out->weightCount; ++index) {
        if (!std::isfinite(out->weights[index].weight) ||
            out->weights[index].weight < 0.0f ||
            !validateChild(out->weights[index].childStableOrdinal)) {
            return harken::GridEvaluationStatus::Invalid;
        }
    }
    return harken::GridEvaluationStatus::Ok;
}

template <typename WorldView, typename Scratch>
bool PrepareVariableControlFrontierSelection(
    harken::Engine& engine, const WorldView& world,
    const harken::PlayableStartRequest& request,
    const harken::ContainerProgramViewV3& rootProgram,
    std::uint32_t rootOrdinal, std::uint64_t ticket,
    Scratch& scratch, std::uint32_t eventBase,
    MaterializedScheduleSet& result,
    const harken::VariableReadCutReader* initialVariables = nullptr,
    bool continuousRoot = false) noexcept {
    auto& workspace = engine.frontierExpansion;
    if (workspace.occupied) return false;
    workspace.occupied = true;
    workspace.count = 0;
    struct ReleaseWorkspace {
        harken::EngineFrontierExpansionScratch& workspace;
        ~ReleaseWorkspace() { workspace.count = 0; workspace.occupied = false; }
    } release{workspace};
    const auto authority = [&]() {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>)
            return harken::PlayableExecutionAuthority::Pack(world);
        else return harken::PlayableExecutionAuthority::Current(world);
    }();
    const auto generation = [&]() {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) return world.CompositeGeneration();
        else return world.generation;
    }();
    const auto fingerprint = [&]() {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) return world.WorldSemanticFingerprint();
        else return world.identity.runtimeSemanticFingerprint;
    }();
    VnObjectId selectionRoot = request.root.stableId;
    std::uint64_t selectionCallerSeed = request.callerSeed;
    std::uint64_t selectionExecuteFrame = 0;
    const harken::SelectionPathNodeV1* selectionPrefix = nullptr;
    std::uint32_t selectionPrefixCount = 0;
    harken::EngineSelectionPreparation selectionPreparation{};
    if constexpr (std::is_same_v<Scratch, harken::EngineActionPlayScratch>) {
        const auto& context = scratch.storage.initialSelection;
        if (context.attemptGeneration != 0) {
            if (!context.BoundFor(scratch.storage.generation) || !context.prefixSealed ||
                context.identity.world != generation || context.identity.worldSemanticFingerprint != fingerprint ||
                context.identity.ticket != ticket || context.identity.eventBegin != eventBase ||
                context.identity.callerSeed != request.callerSeed) return false;
            selectionRoot = context.identity.rootStableId;
            selectionCallerSeed = context.identity.callerSeed;
            selectionExecuteFrame = context.executeFrame;
            selectionPrefix = context.prefix.data();
            selectionPrefixCount = context.prefixCount;
            selectionPreparation = context.preparation;
        }
    }
    const auto append = [&](std::uint32_t parent, const harken::ContainerProgramViewV3& program,
                            std::uint32_t ordinal, bool continuous, float weight) {
        const auto* child = FindQueueChild(program, ordinal);
        if (child == nullptr || workspace.count == UINT32_MAX ||
            !workspace.nodes.ConstructThrough(workspace.count + 1u)) return false;
        auto& next = workspace.nodes[workspace.count++];
        next = {};
        next.authored = child->playable;
        next.parentIndex = parent;
        next.depth = parent == UINT32_MAX ? 1u : workspace.nodes[parent].depth + 1u;
        next.occurrenceOrdinal = ordinal;
        next.continuousMember = continuous;
        next.controlWeight = weight;
        return next.depth <= harken::kSelectionPathNodeCapacity;
    };
    if (!append(UINT32_MAX, rootProgram, rootOrdinal, continuousRoot, 1.0f)) return false;
    const auto policyBase = scratch.frontierPolicyCount;
    for (std::uint32_t index = 0; index < workspace.count; ++index) {
        auto& node = workspace.nodes[index];
        std::array<std::uint32_t, harken::kSelectionPathNodeCapacity> ordinals{};
        std::array<harken::SelectionPathNodeV1, harken::kSelectionPathNodeCapacity> path{};
        auto cursor = index;
        for (std::uint32_t depth = node.depth; depth != 0; --depth) {
            if (cursor == UINT32_MAX || cursor >= workspace.count) return false;
            const auto& ancestor = workspace.nodes[cursor];
            ordinals[depth - 1u] = ancestor.occurrenceOrdinal;
            const auto parentId = ancestor.parentIndex == UINT32_MAX ? rootProgram.containerStableId
                : workspace.nodes[ancestor.parentIndex].authored.stableId;
            path[depth - 1u] = MakeContainerSelectionPathNode(parentId, ancestor.occurrenceOrdinal);
            cursor = ancestor.parentIndex;
        }
        if (node.authored.kind != harken::PlayableKindV1::Container) {
            MaterializedScheduleSet materialized{};
            if (node.authored.kind == harken::PlayableKindV1::Sound) {
                materialized.leafCount = 1;
                materialized.leaves[0].leaf = node.authored;
            } else {
                const auto status = [&]() {
                    if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>)
                        return MaterializeSchedule(world, node.authored, engine.config.mixRate.SampleRate(),
                            engine.config.maxKnownScheduleLeaves, harken::kSelectionPathNodeCapacity, &materialized);
                    else return MaterializeSchedule(world, node.authored, engine.config.mixRate.SampleRate(), &materialized);
                }();
                if (status != ScheduleMaterializeStatus::Ok &&
                    status != ScheduleMaterializeStatus::ZeroWork) {
                    return false;
                }
            }
            if (materialized.hasZeroWorkCompletion) {
                RecordZeroWorkCompletion(
                    &result, materialized.zeroWorkCompletionOffsetFrames);
            }
            if (materialized.leafCount > result.leaves.size() - result.leafCount) return false;
            for (std::uint32_t leafIndex = 0; leafIndex < materialized.leafCount; ++leafIndex) {
                auto leaf = materialized.leaves[leafIndex];
                if (leaf.selectionCount > leaf.selectedOrdinals.size() - node.depth) return false;
                std::move_backward(leaf.selectedOrdinals.begin(),
                    leaf.selectedOrdinals.begin() + leaf.selectionCount,
                    leaf.selectedOrdinals.begin() + leaf.selectionCount + node.depth);
                std::move_backward(leaf.pathTrackIds.begin(),
                    leaf.pathTrackIds.begin() + leaf.selectionCount,
                    leaf.pathTrackIds.begin() + leaf.selectionCount + node.depth);
                std::fill_n(leaf.pathTrackIds.begin(), node.depth, VnObjectId{});
                std::copy_n(ordinals.begin(), node.depth, leaf.selectedOrdinals.begin());
                leaf.selectionCount += node.depth;
                leaf.frontierPolicyIndex = policyBase + index;
                result.leaves[result.leafCount++] = leaf;
            }
            continue;
        }
        const harken::ContainerProgramViewV3* program = nullptr;
        if (node.depth >= harken::kSelectionPathNodeCapacity ||
            !ResolveSharedContainerProgram(authority, world, node.authored, &program) || program == nullptr) return false;
        if (program->mode == harken::ContainerModeV1::VariableControl) {
            SharedVariableControlDecisionPlan decision{};
            std::array<float, 64> values{};
            if (CollectSharedVariableControlInputs(*program, &decision) != harken::GridEvaluationStatus::Ok)
                return false;
            if (initialVariables != nullptr) {
                if (!engine.variables.CaptureCurrentBank(request.emitter, nullptr, 0, nullptr, &node.controlBank))
                    return false;
                for (std::uint32_t input = 0; input < decision.variableCount; ++input)
                    if (initialVariables->Read(decision.variableIds[input], &values[input]) !=
                        harken::VariableReadCutValueStatus::Value) return false;
            } else if (engine.variables.HasPendingBankWrite(request.emitter, decision.uniqueVariableIds.data(),
                    decision.uniqueVariableCount) ||
                !engine.variables.CaptureCurrentBank(request.emitter, decision.variableIds.data(),
                    decision.variableCount, values.data(), &node.controlBank)) return false;
            if (PrepareSharedVariableControlDecision(engine, world, *program, values.data(),
                    decision.variableCount, &decision) != harken::GridEvaluationStatus::Ok) return false;
            if (decision.discreteMatched &&
                !append(index, *program, decision.discrete.childStableOrdinal, false, 1.0f)) return false;
            for (std::uint32_t member = 0; member < decision.weightCount; ++member)
                if (!append(index, *program, decision.weights[member].childStableOrdinal,
                        true, decision.weights[member].weight)) return false;
            continue;
        }
        if (program->mode == harken::ContainerModeV1::SequenceQueue ||
            program->mode == harken::ContainerModeV1::RandomQueue) {
            scratch.frontierSelectedQueue = true;
            QueueRootPlan plan{};
            const QueueRootPlanRequest input{generation, fingerprint, request.root.stableId,
                request.emitter, request.callerSeed, ticket};
            if (PrepareSharedQueueRootPlan(engine, *program, input, &plan) != QueueRootPlanStatus::Ok) return false;
            node.selectedOrdinal = plan.frontier.initial.currentChildOrdinal;
        } else {
            if ((program->mode != harken::ContainerModeV1::Random && program->mode != harken::ContainerModeV1::Sequence) ||
                scratch.selectionPlayCount >= scratch.selectionPlays.size()) return false;
            harken::SelectionMemoryKeyV1 key{};
            key.world = generation;
            key.containerStableId = program->containerStableId;
            key.programSemanticFingerprint = program->programSemanticFingerprint;
            key.memoryScope = program->memoryScope;
            if (program->memoryScope == harken::MemoryScopeV1::Emitter) {
                if (request.emitter == 0) return false;
                key.emitterSlot = static_cast<std::uint32_t>(request.emitter);
                key.emitterGeneration = static_cast<std::uint32_t>(request.emitter >> 32);
            } else if (program->memoryScope == harken::MemoryScopeV1::Global) key.emitterSlot = UINT32_MAX;
            else return false;
            // Seed provenance spans the outer path; topology remains local to this frontier.
            std::array<harken::SelectionPathNodeV1, harken::kSelectionPathNodeCapacity> fullPath{};
            if (selectionPrefixCount > fullPath.size() - node.depth) return false;
            if (selectionPrefixCount != 0)
                std::copy_n(selectionPrefix, selectionPrefixCount, fullPath.begin());
            std::copy_n(path.begin(), node.depth, fullPath.begin() + selectionPrefixCount);
            harken::EngineActionPlayScratch* producer = nullptr;
            if constexpr (std::is_same_v<Scratch, harken::EngineActionPlayScratch>) {
                if (scratch.storage.selectionProducer.Valid() || scratch.storage.musicSelection.enabled) {
                    producer = ResolveSelectionProducer(engine, scratch);
                    if (producer == nullptr || !producer->storage.initialSelectionBatch.Empty()) return false;
                }
            }
            if (producer != nullptr) {
                auto& choices = producer->storage.musicSelection;
                const auto& domain = producer->storage.initialSelection;
                if (!choices.PrepareNext() || PrepareSharedSelectionPlay(engine, key, program,
                        domain.identity.worldSemanticFingerprint, domain.identity.rootStableId,
                        domain.identity.callerSeed, domain.identity.acceptedPostOrdinal,
                        selectionPrefixCount + node.depth, fullPath.data(), node.occurrenceOrdinal,
                        domain.identity.ticket, domain.identity.eventBegin, selectionExecuteFrame,
                        &choices.prepared[choices.count], &node.selectedOrdinal, 0, domain.preparation, choices.count) !=
                        harken::SelectionMemoryStatusV1::Ok) return false;
                choices.ordinals[choices.count] = node.selectedOrdinal;
                choices.frames[choices.count++] = selectionExecuteFrame;
            } else {
                if (PrepareSharedSelectionPlay(engine, key, program, fingerprint, selectionRoot,
                        selectionCallerSeed, ticket, selectionPrefixCount + node.depth, fullPath.data(), node.occurrenceOrdinal,
                        ticket, eventBase + scratch.selectionPlayCount, selectionExecuteFrame,
                        &scratch.selectionPlays[scratch.selectionPlayCount], &node.selectedOrdinal, 0,
                        selectionPreparation) != harken::SelectionMemoryStatusV1::Ok) return false;
                if constexpr (std::is_same_v<Scratch, harken::EngineActionPlayScratch>)
                    scratch.storage.initialSelection.materializedOrdinals[scratch.selectionPlayCount] = node.selectedOrdinal;
                ++scratch.selectionPlayCount;
            }
        }
        if (!append(index, *program, node.selectedOrdinal, false, 1.0f)) return false;
    }
    if (workspace.count > UINT32_MAX - policyBase) return false;
    auto& policies = scratch.storage.frontierPolicies;
    const auto required = policyBase + workspace.count;
    if (required > policies.size()) {
        if (engine.actionPlayScratch.PreparedUseActive() || harken::memguard::IsAudioTagged()) return false;
        try {
            harken::detail::CheckedGrow(policies, required, harken::detail::LogicAllocSite::ActionPlayContainerStorage);
            policies.resize(required);
        } catch (...) {
            harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ActionPlayContainerStorage);
            return false;
        }
    }
    for (std::uint32_t index = 0; index < workspace.count; ++index) {
        auto node = workspace.nodes[index];
        if (node.parentIndex != UINT32_MAX) node.parentIndex += policyBase;
        scratch.storage.frontierPolicies[policyBase + index] = node;
    }
    scratch.frontierPolicyCount += workspace.count;
    std::sort(result.leaves.begin(), result.leaves.begin() + result.leafCount, SchedulePathLess);
    return true;
}

bool PrefixNestedQueueSchedule(const harken::EnginePlayableServiceRow& row,
    MaterializedScheduleSet& materialized) noexcept;

ScheduleMaterializeStatus MaterializeContainerChildSchedule(
    const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal, std::uint64_t sampleRate,
    MaterializedScheduleSet* out) noexcept;

ScheduleMaterializeStatus MaterializeContainerChildSchedule(
    const harken::PackPlaybackView& world,
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal, std::uint64_t sampleRate,
    std::uint32_t maxKnownScheduleLeaves,
    std::uint32_t maxTrackSegmentScheduleDepth,
    MaterializedScheduleSet* out) noexcept;

} // namespace harken_api
