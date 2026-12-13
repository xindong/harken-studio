#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"
#include "../container/OrdinarySuccessor.h"
#include "PlaybackOperations.h"
#include "PlaybackTypes.h"

namespace harken_api {

template <typename AuthorityView>
bool ResolveSharedContainerProgram(
    const harken::PlayableExecutionAuthority& authority,
    const AuthorityView& view, const harken::PlayableRefV1& parent,
    const harken::ContainerProgramViewV3** programOut,
    harken::PlayableRefV1* canonicalParent = nullptr) noexcept;

template <typename AuthorityView>
bool ResolveSharedContainerChild(
    const harken::PlayableExecutionAuthority& authority,
    const AuthorityView& view, const harken::PlayableRefV1& parent,
    std::uint32_t childOrdinal,
    const harken::ContainerProgramViewV3** programOut,
    const harken::ContainerChildProgramViewV2** childOut,
    harken::PlayableRefV1* canonicalParent = nullptr,
    harken::PlayableRefV1* canonicalChild = nullptr) noexcept;

// Resolve one authored Container edge through the same authority and
// identity gate used by every playback entry.  Queue state is supplied by the
// caller, while program and child lookup remain owned by this runtime seam.
template <typename AuthorityView>
bool ResolveSharedContainerProgram(
    const harken::PlayableExecutionAuthority& authority,
    const AuthorityView& view, const harken::PlayableRefV1& parent,
    const harken::ContainerProgramViewV3** programOut,
    harken::PlayableRefV1* canonicalParent) noexcept {
    if (programOut == nullptr || parent.kind !=
        harken::PlayableKindV1::Container) {
        return false;
    }
    *programOut = nullptr;
    const auto resolvedParent =
        harken::ResolvePlayableExecutionEntry(authority, {parent});
    if (resolvedParent.status !=
            harken::PlayableExecutionResolveStatus::Ok ||
        resolvedParent.root.kind != harken::PlayableKindV1::Container) {
        return false;
    }
    const auto* program = [&]() noexcept
        -> const harken::ContainerProgramViewV3* {
        if constexpr (std::is_same_v<AuthorityView,
                                     harken::PackPlaybackView>) {
            return view.ResolveContainer(
                resolvedParent.root.stableId,
                resolvedParent.root.expectedProgramSemanticFingerprint).programView;
        } else {
            for (std::uint32_t index = 0; index < view.containerCount;
                 ++index) {
                const auto& candidate = view.containers[index];
                if (candidate.containerStableId ==
                        resolvedParent.root.stableId &&
                    candidate.programSemanticFingerprint ==
                        resolvedParent.root.expectedProgramSemanticFingerprint) {
                    return &candidate;
                }
            }
            return nullptr;
        }
    }();
    if (program == nullptr) return false;
    if (canonicalParent != nullptr) *canonicalParent = resolvedParent.root;
    *programOut = program;
    return true;
}

template <typename AuthorityView>
bool ResolveSharedContainerChild(
    const harken::PlayableExecutionAuthority& authority,
    const AuthorityView& view, const harken::PlayableRefV1& parent,
    std::uint32_t childOrdinal,
    const harken::ContainerProgramViewV3** programOut,
    const harken::ContainerChildProgramViewV2** childOut,
    harken::PlayableRefV1* canonicalParent,
    harken::PlayableRefV1* canonicalChild) noexcept {
    if (programOut == nullptr || childOut == nullptr) return false;
    if (!ResolveSharedContainerProgram(
            authority, view, parent, programOut, canonicalParent)) {
        return false;
    }
    const auto* program = *programOut;
    const auto* child = FindQueueChild(*program, childOrdinal);
    if (child == nullptr) return false;
    const auto resolvedChild =
        harken::ResolvePlayableExecutionEntry(authority,
                                              {child->playable});
    if (resolvedChild.status != harken::PlayableExecutionResolveStatus::Ok) {
        return false;
    }
    if (canonicalChild != nullptr) *canonicalChild = resolvedChild.root;
    *childOut = child;
    return true;
}

// Shared resolver entry for one authored Container step.  Playback adapters
// provide only authority/view data; canonical parent and child identities are
// resolved together at this runtime seam.
template <typename AuthorityView>
bool ResolveSharedContainerStep(
    const harken::PlayableExecutionAuthority& authority,
    const AuthorityView& view, const harken::PlayableRefV1& parent,
    std::uint32_t childOrdinal,
    const harken::ContainerProgramViewV3** programOut,
    const harken::ContainerChildProgramViewV2** childOut,
    harken::PlayableRefV1* canonicalParent,
    harken::PlayableRefV1* canonicalChild) noexcept {
    return ResolveSharedContainerChild(
        authority, view, parent, childOrdinal, programOut, childOut,
        canonicalParent, canonicalChild);
}

template <typename Context>
bool RegisterFrontierPreparedOwner(harken::EngineActionPlayScratch& scratch, Context* context,
    harken::PlayableTreeExecutor::OwnerValidateFn validate,
    harken::PlayableTreeExecutor::OwnerCommitFn commit,
    harken::PlayableTreeExecutor::OwnerCancelFn cancel) noexcept {
    using Scratch = harken::EngineActionPlayScratch;
    using Kind = harken::FrontierOwnerKind;
    using Commit = harken::FrontierOwnerCommitPhase;
    using Cancel = harken::FrontierOwnerCancelPhase;
    Kind kind{};
    Commit commitPhase{};
    Cancel cancelPhase{};
    if constexpr (std::is_same_v<Context, harken::EngineFrontierServiceOwnerContext>) {
        kind = Kind::Service; commitPhase = Commit::Mode; cancelPhase = Cancel::Mode;
    } else if constexpr (std::is_same_v<Context, harken::EngineFrontierQueueCurrentOwnerContext>) {
        kind = Kind::Occurrence; commitPhase = Commit::Completion; cancelPhase = Cancel::Completion;
    } else if constexpr (std::is_same_v<Context, harken::EngineFrontierQueueInitialDecisionContext>) {
        kind = Kind::Decision; commitPhase = Commit::Resource; cancelPhase = Cancel::InitialDecision;
    } else if constexpr (std::is_same_v<Context, harken::EngineFrontierQueueEntryDecisionOwnerContext>) {
        kind = Kind::Decision; commitPhase = Commit::Resource; cancelPhase = Cancel::Exposure;
    } else if constexpr (std::is_same_v<Context, harken::EngineFrontierQueueBindingOwnerContext>) {
        kind = Kind::Timeline; commitPhase = Commit::Resource; cancelPhase = Cancel::Exposure;
    } else if constexpr (std::is_same_v<Context, harken::EngineFrontierQueueOwnerContext>) {
        kind = Kind::Mode; commitPhase = Commit::Mode; cancelPhase = Cancel::Mode;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedSelectionOwnerContext>) {
        kind = Kind::Selection; commitPhase = Commit::Selection; cancelPhase = Cancel::Selection;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedPendingSelectionOwnerContext>) {
        kind = Kind::Selection; commitPhase = Commit::Selection; cancelPhase = Cancel::Selection;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedDirectSelectionOwnerContext>) {
        kind = Kind::Selection; commitPhase = Commit::Selection; cancelPhase = Cancel::Selection;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedDecisionOwnerContext>) {
        kind = Kind::Decision; commitPhase = Commit::Decision; cancelPhase = Cancel::Mode;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedOccurrenceOwnerContext>) {
        kind = Kind::Occurrence; commitPhase = Commit::Completion; cancelPhase = Cancel::Completion;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedCompositeOwnerContext>) {
        kind = Kind::Composite; commitPhase = Commit::Completion; cancelPhase = Cancel::Completion;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedTimelineVoiceOwnerContext>) {
        kind = Kind::Voice; commitPhase = Commit::Voice; cancelPhase = Cancel::Voice;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedActionResourceOwnerContext>) {
        kind = Kind::Timeline; commitPhase = Commit::Resource; cancelPhase = Cancel::Exposure;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedVariableControlExposureOwnerContext>) {
        kind = Kind::Group; commitPhase = Commit::Resource; cancelPhase = Cancel::FrontierBinding;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedDirectExposureOwnerContext>) {
        kind = Kind::Timeline; commitPhase = Commit::Resource; cancelPhase = Cancel::Exposure;
    } else if constexpr (std::is_same_v<Context, harken::EngineQueueFutureAttemptOwnerContext> ||
                         std::is_same_v<Context, harken::EngineScheduleChildAttemptOwnerContext>) {
        kind = Kind::Timeline; commitPhase = Commit::Resource; cancelPhase = Cancel::Exposure;
    } else {
        static_assert(std::is_same_v<Context, Scratch::PreparedQueueInstanceOwnerContext> ||
            std::is_same_v<Context, Scratch::PreparedVariableControlOwnerContext>);
        kind = Kind::Mode; commitPhase = Commit::Mode; cancelPhase = Cancel::Mode;
    }
    auto& storage = scratch.storage;
    auto& ledger = storage.ownerLedger;
    // Prepare only the next actual owner for lightweight attempts. Ledger
    // entries do not own the stable callback contexts and are not borrowed.
    if (!ledger.PrepareNextOwner(storage.generation)) return false;
    if (!scratch.frontierOwnerBatchRegistered) {
        if (!scratch.playableTreeExecutor.EnablePreparedOwnerRollbackRetention() ||
            !scratch.playableTreeExecutor.AdoptPreparedOwnerToken(&storage.ownerBatch,
                harken::EngineFrontierOwnerBatch::Validate,
                harken::EngineFrontierOwnerBatch::Commit,
                harken::EngineFrontierOwnerBatch::Cancel)) return false;
        scratch.frontierOwnerBatchRegistered = true;
        scratch.authorityOwnerContext.dependencies = &ledger;
    }
    const harken::FrontierOwnerRef identity = [&]() noexcept {
        if constexpr (std::is_same_v<Context, harken::EngineQueueFutureAttemptOwnerContext> ||
                      std::is_same_v<Context, harken::EngineScheduleChildAttemptOwnerContext>) {
            return harken::FrontierOwnerRef{kind, context->child.slot,
                                           context->child.generation};
        }
        return harken::FrontierOwnerRef{kind, ledger.NextContextSlot(kind),
                                       storage.generation};
    }();
    return ledger.Add(storage.generation, identity, context,
        commitPhase, cancelPhase, validate, commit, cancel);
}

template<class Source>
harken::PlayableStartStatus PrepareNativeVoiceCapture(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch, bool successor,
    std::uint32_t index, const Source& source,
    harken::EngineActionPlayScratch::NativeVoiceSide::CapturedInput** out) noexcept {
    if (out == nullptr) return harken::PlayableStartStatus::InvalidInput;
    *out = nullptr;
    auto& side = successor ? scratch.queueSuccessorVoiceStarts : scratch.voiceStarts;
    if (index >= side.size()) return harken::PlayableStartStatus::Capacity;
    const bool borrowed = successor ? scratch.successorNativeBorrowed : scratch.currentNativeBorrowed;
    if (!side.ConstructCaptures([&]() noexcept {
            return !borrowed && engine.AllowNativeBackingAllocation();
        })) return harken::PlayableStartStatus::Backpressure;
    auto captures = side.Captures();
    const auto status = CaptureTimelineVoiceInstall(source, &captures[index].voice, borrowed);
    if (status == harken::PlayableStartStatus::Accepted) *out = &captures[index];
    return status;
}

template <typename... PreparedRanges>
harken::EnginePlayableServiceRow* ResolvePreparedResourceService(
    harken::Engine& engine, harken::EnginePlayableServiceRow& parent,
    harken::PlayableInstanceHandle leaf, const PreparedRanges&... preparedRanges) noexcept {
    for (std::uint32_t depth = 0; leaf != 0 && depth < engine.playableInstances.Capacity(); ++depth) {
        const auto live = engine.playableInstances.Classify(leaf);
        auto epoch = live.scheduleEpoch;
        auto next = live.parent;
        const auto findPrepared = [&](const auto& prepared) {
            const auto found = std::find_if(prepared.begin(), prepared.end(), [leaf](const auto& candidate) {
                return candidate.Valid() && candidate.Handle() == leaf;
            });
            if (found != prepared.end()) {
                next = found->Parent();
                epoch = found->ScheduleEpoch();
            }
        };
        (findPrepared(preparedRanges), ...);
        const auto service = std::find_if(engine.playableServices.begin(), engine.playableServices.end(),
            [leaf](const auto& candidate) {
                return candidate.ownerInstance == leaf && candidate.partition.Valid();
            });
        if (service != engine.playableServices.end()) {
            auto* resolved = engine.ResolvePlayableService(service->identity, leaf, epoch);
            return resolved != nullptr && &resolved->Invocation() == &parent.Invocation() ? resolved : nullptr;
        }
        leaf = next;
    }
    return nullptr;
}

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

template <typename AuthorityView>
SharedInitialFrontierStatus MaterializeSharedInitialFrontierSchedule(
    const AuthorityView& view, const harken::PlayableRefV1& current,
    const harken::ContainerProgramViewV3* queueProgram,
    std::uint32_t queueChildOrdinal,
    const SharedInitialFrontierRequest& request,
    MaterializedScheduleSet* out, bool* dynamic = nullptr) noexcept {
    if (dynamic != nullptr) *dynamic = false;
    ScheduleMaterializeStatus status = ScheduleMaterializeStatus::Invalid;
    if (queueProgram != nullptr) {
        if constexpr (std::is_same_v<AuthorityView,
                                     harken::PackPlaybackView>) {
            status = MaterializeContainerChildSchedule(
                view, *queueProgram, queueChildOrdinal, request.sampleRate,
                request.maxKnownScheduleLeaves,
                request.maxTrackSegmentScheduleDepth, out);
        } else {
            status = MaterializeContainerChildSchedule(
                view, *queueProgram, queueChildOrdinal, request.sampleRate,
                out);
        }
    } else if constexpr (std::is_same_v<AuthorityView,
                                        harken::PackPlaybackView>) {
        status = MaterializeSchedule(
            view, current, request.sampleRate,
            request.maxKnownScheduleLeaves,
            request.maxTrackSegmentScheduleDepth, out);
    } else {
        status = MaterializeSchedule(view, current, request.sampleRate, out);
    }
    if (dynamic != nullptr) *dynamic = status == ScheduleMaterializeStatus::Dynamic;
    if (status == ScheduleMaterializeStatus::Capacity) {
        return SharedInitialFrontierStatus::Capacity;
    }
    if (status == ScheduleMaterializeStatus::Invalid) {
        return SharedInitialFrontierStatus::Invalid;
    }
    if ((status == ScheduleMaterializeStatus::Ok || status == ScheduleMaterializeStatus::ZeroWork) && out != nullptr) {
        LimitInitialScheduleToClipEnd(*out, request.scheduleEndOffsetFrames);
        if (out->leafCount == 0 && out->hasZeroWorkCompletion) return SharedInitialFrontierStatus::ZeroWork;
    }
    if (status == ScheduleMaterializeStatus::ZeroWork) {
        return SharedInitialFrontierStatus::ZeroWork;
    }
    if (status != ScheduleMaterializeStatus::Ok || out == nullptr ||
        out->leafCount == 0 ||
        out->leafCount > request.maxKnownScheduleLeaves) {
        return SharedInitialFrontierStatus::CapabilityUnavailable;
    }
    return SharedInitialFrontierStatus::Ok;
}

template <typename AuthorityView>
SharedInitialFrontierStatus PrepareSharedInitialFrontier(
    harken::Engine& engine, const AuthorityView& view,
    const harken::PlayableRefV1& current,
    const harken::ContainerProgramViewV3* queueProgram,
    const harken::ContainerChildProgramViewV2* authoredChild,
    const SharedInitialFrontierRequest& request,
    SharedInitialFrontier* out) noexcept {
    if (out == nullptr || request.sampleRate == 0 ||
        request.maxKnownScheduleLeaves == 0 ||
        request.maxKnownScheduleLeaves > harken::kMaxKnownScheduleLeaves ||
        request.maxTrackSegmentScheduleDepth == 0 ||
        request.maxTrackSegmentScheduleDepth >
            harken::kSelectionPathNodeCapacity ||
        request.selectionPrefixCount > harken::kSelectionPathNodeCapacity ||
        (request.selectionPrefixCount != 0 &&
         request.selectionPrefix == nullptr)) {
        return SharedInitialFrontierStatus::CapabilityUnavailable;
    }
    std::memset(out, 0, sizeof(*out));
    out->status = SharedInitialFrontierStatus::CapabilityUnavailable;
    out->current = current;
    out->authoredChild = authoredChild;
    out->selectionCount = request.selectionPrefixCount;
    if (request.selectionPrefixCount != 0) {
        std::copy_n(request.selectionPrefix, request.selectionPrefixCount,
                    out->selectedOrdinals.begin());
    }

    if (queueProgram != nullptr) {
        const QueueRootPlanStatus queueStatus = PrepareContainerMusicQueueRootPlan(
            engine, *queueProgram, request.queue, request.musicContext, request.musicScratch,
            {request.selectionPrefix, request.selectionPrefixCount}, &out->queue);
        if (queueStatus != QueueRootPlanStatus::Ok) {
            out->status = queueStatus == QueueRootPlanStatus::Capacity
                ? SharedInitialFrontierStatus::Capacity
                : queueStatus == QueueRootPlanStatus::EmitterRequired
                    ? SharedInitialFrontierStatus::EmitterRequired
                    : queueStatus ==
                              QueueRootPlanStatus::RuntimeRecreateRequired
                          ? SharedInitialFrontierStatus::
                                RuntimeRecreateRequired
                          : SharedInitialFrontierStatus::
                                CapabilityUnavailable;
            return out->status;
        }
        out->authoredChild = out->queue.frontier.selected;
        if (out->authoredChild == nullptr ||
            out->selectionCount >= out->selectedOrdinals.size()) {
            out->status = out->authoredChild == nullptr
                ? SharedInitialFrontierStatus::CapabilityUnavailable
                : SharedInitialFrontierStatus::Capacity;
            return out->status;
        }
        out->queueSelected = true;
        out->current = out->authoredChild->playable;
        out->selectedOrdinals[out->selectionCount++] =
            out->authoredChild->stableChildOrdinal;
    }
    if (out->authoredChild != nullptr) {
        const auto& timingHint = out->authoredChild->timingHint;
        if (timingHint.kind ==
            harken::ChildTimingHintKindV2::ScheduleReference) {
            std::uint64_t scheduleFingerprint = 0;
            if ((out->current.kind != harken::PlayableKindV1::Track &&
                 out->current.kind != harken::PlayableKindV1::Segment) ||
                !ResolveScheduleFingerprint(
                    view, out->current, &scheduleFingerprint) ||
                !SameScheduleKey(timingHint.payload.schedule, out->current,
                                 scheduleFingerprint)) {
                out->status =
                    SharedInitialFrontierStatus::CapabilityUnavailable;
                return out->status;
            }
        } else if (timingHint.kind ==
                   harken::ChildTimingHintKindV2::InlineSound) {
            if (out->current.kind != harken::PlayableKindV1::Sound) {
                out->status =
                    SharedInitialFrontierStatus::CapabilityUnavailable;
                return out->status;
            }
        } else if (timingHint.kind ==
                   harken::ChildTimingHintKindV2::Unknown) {
            if (queueProgram != nullptr) {
                if (queueProgram->queueSplice ==
                    harken::QueueSpliceV1::MarkerAligned) {
                    out->status =
                        SharedInitialFrontierStatus::CapabilityUnavailable;
                    return out->status;
                }
                out->signalOnlyNoOverlap = true;
            }
        } else {
            out->status = SharedInitialFrontierStatus::CapabilityUnavailable;
            return out->status;
        }
    }

    if (out->current.kind == harken::PlayableKindV1::Track ||
        out->current.kind == harken::PlayableKindV1::Segment) {
        out->status = MaterializeSharedInitialFrontierSchedule(
            view, out->current, queueProgram,
            out->queueSelected ? out->authoredChild->stableChildOrdinal : 0,
            request, &out->schedule, &out->dynamicSchedule);
        if (out->status == SharedInitialFrontierStatus::ZeroWork && out->schedule.hasZeroWorkCompletion)
            out->hasSchedule = true;
        if (out->status != SharedInitialFrontierStatus::Ok) {
            return out->status;
        }
        const std::uint32_t materializedPrefixCount =
            queueProgram != nullptr ? request.selectionPrefixCount
                                    : out->selectionCount;
        for (std::uint32_t index = 0; index < out->schedule.leafCount;
             ++index) {
            auto& leaf = out->schedule.leaves[index];
            if (materializedPrefixCount + leaf.selectionCount >
                leaf.selectedOrdinals.size()) {
                out->status = SharedInitialFrontierStatus::Capacity;
                return out->status;
            }
            std::move_backward(
                leaf.selectedOrdinals.begin(),
                leaf.selectedOrdinals.begin() + leaf.selectionCount,
                leaf.selectedOrdinals.begin() + leaf.selectionCount +
                    materializedPrefixCount);
            std::move_backward(
                leaf.pathTrackIds.begin(),
                leaf.pathTrackIds.begin() + leaf.selectionCount,
                leaf.pathTrackIds.begin() + leaf.selectionCount +
                    materializedPrefixCount);
            std::fill_n(leaf.pathTrackIds.begin(), materializedPrefixCount, VnObjectId{});
            if (materializedPrefixCount != 0) {
                std::copy_n(request.selectionPrefix,
                            materializedPrefixCount,
                            leaf.selectedOrdinals.begin());
            }
            leaf.selectionCount += materializedPrefixCount;
        }
        out->hasSchedule = true;
    } else if (out->current.kind != harken::PlayableKindV1::Sound &&
               out->current.kind != harken::PlayableKindV1::Container) {
        out->status = SharedInitialFrontierStatus::CapabilityUnavailable;
        return out->status;
    }
    out->status = SharedInitialFrontierStatus::Ok;
    return out->status;
}

template<class BorrowLeaf, class EffectsFor>
harken::PlayableStartStatus PreflightScheduleLeafStartsImpl(
    harken::Engine& engine, const BorrowLeaf& borrowLeaf, const EffectsFor& effectsFor,
    std::uint32_t leafCount,
    std::uint64_t baseStartFrame,
    std::uint32_t leafCapacity,
    bool useImmediateLane) noexcept {
    if (leafCapacity == 0) {
        leafCapacity = engine.config.maxKnownScheduleLeaves;
    }
    if (leafCount == 0 ||
        leafCount > 2u * harken::kMaxKnownScheduleLeaves ||
        leafCount > leafCapacity ||
        leafCount > engine.ledger.AvailableEntryCount() ||
        leafCount > engine.voices.AvailableSlotCount() ||
        !engine.timelineArms.PrepareAvailable(leafCount)) {
        return harken::PlayableStartStatus::Capacity;
    }
    std::uint32_t commandCount = 0;
    std::uint32_t currentFrameCount = 0;
    std::uint32_t futureFrameCount = 0;
    std::array<std::uint64_t, 2u * harken::kMaxKnownScheduleLeaves>
        transactionFrames{};
    bool initialTransportEligible = leafCount == 1u;
    for (std::uint32_t index = 0; index < leafCount; ++index) {
        const auto leaf = borrowLeaf(index);
        if (leaf.startOffsetFrames > UINT64_MAX - baseStartFrame ||
            leaf.startOffsetFrames > INT64_MAX) {
            return harken::PlayableStartStatus::CapabilityUnavailable;
        }
        if (leaf.endOffsetFrames != UINT64_MAX &&
            leaf.endOffsetFrames > UINT64_MAX - baseStartFrame) {
            return harken::PlayableStartStatus::CapabilityUnavailable;
        }
        const std::uint64_t frame =
            baseStartFrame + leaf.startOffsetFrames;
        if (frame < engine.timelinePool.WindowEndFrame()) {
            transactionFrames[currentFrameCount++] = frame;
        } else {
            ++futureFrameCount;
        }
        if (leaf.voice.Status() != VN_OK) return harken::PlayableStartStatus::InvalidInput;
        const VnResult physical =
            PreflightTimelineVoiceStart(engine, leaf.voice.Input());
        if (physical != VN_OK) {
            return physical == VN_NO_VOICE
                       ? harken::PlayableStartStatus::Capacity
                       : physical == VN_BACKPRESSURE
                             ? harken::PlayableStartStatus::Backpressure
                             : harken::PlayableStartStatus::InvalidInput;
        }
        std::uint32_t demand = 0;
        if (TimelineVoiceStartCommandBudget(leaf.voice.Input(), &demand) != VN_OK) {
            return harken::PlayableStartStatus::InvalidInput;
        }
        demand += static_cast<std::uint32_t>(leaf.hasVariableWeight);
        initialTransportEligible = initialTransportEligible && !leaf.hasVariableWeight &&
            InitialSourceInputEligible(leaf.voice.Input());
        if (demand > UINT32_MAX - commandCount) {
            return harken::PlayableStartStatus::Capacity;
        }
        commandCount += demand;
    }

    if (!useImmediateLane && !engine.timelineDeferred.PrepareAvailable(futureFrameCount))
        return harken::PlayableStartStatus::OutOfMemory;
    if ((!useImmediateLane && currentFrameCount != 0 &&
         engine.timelinePool.PreflightSingleEventTransactionBatch(
             transactionFrames.data(), currentFrameCount,
             engine.timelinePool.PublishCutoffFrame()) !=
             harken::ReserveRefusal::None) ||
        !AtomicBatchFitsCapacities(engine, commandCount) ||
        (!(initialTransportEligible && engine.commands.HasInitialSourceRoom()) &&
         !AdmitCommandBatch(engine, commandCount))) {
        return harken::PlayableStartStatus::Backpressure;
    }
    for (std::uint32_t index = 0; index < leafCount; ++index) {
        const auto effects = effectsFor(index);
        for (std::size_t effect = 0; effect < effects.size(); ++effect) {
            const std::uint32_t type = effects[effect].type;
            std::uint32_t demand = 0;
            for (std::uint32_t priorLeaf = 0;
                 priorLeaf <= index; ++priorLeaf) {
                const auto allPriorEffects = effectsFor(priorLeaf);
                const auto priorEffects = allPriorEffects.first(
                    priorLeaf == index ? effect + 1u : allPriorEffects.size());
                for (const auto& priorEffect : priorEffects) {
                    if (priorEffect.type == type) {
                        ++demand;
                    }
                }
            }
            if (!engine.effectBank.EnsureAvailable(type, demand)) {
                return harken::PlayableStartStatus::Backpressure;
            }
        }
    }
    return harken::PlayableStartStatus::Accepted;
}

template <typename WorldView>
bool ResolveVariableControlOuterPropertyRoot(const WorldView& world,
    const harken::EngineActionPlayScratch& scratch, harken::PlayableRefV1& cursor) noexcept {
    cursor = {};
    cursor.kind = harken::PlayableKindV1::Container;
    cursor.stableId = scratch.variableControlOuterRootMetadata.definitionStableId;
    cursor.expectedProgramSemanticFingerprint = scratch.variableControlOuterRootMetadata.programSemanticFingerprint;
    const auto* rootProperty = [&]() -> const harken::PlayablePropertyProgramViewV1* {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) {
            return world.ResolveProperty(harken::playableproperties::ContentPropertyKindV1::Container,
                cursor.stableId);
        } else {
            for (std::uint32_t index = 0; index < world.propertyCount; ++index) {
                const auto& property = world.properties[index];
                if (property.stableId == cursor.stableId &&
                    property.programSemanticFingerprint == cursor.expectedProgramSemanticFingerprint &&
                    property.contentPropertyKind == harken::playableproperties::ContentPropertyKindV1::Container)
                    return &property;
            }
            return nullptr;
        }
    }();
    if (rootProperty == nullptr || rootProperty->programSemanticFingerprint != cursor.expectedProgramSemanticFingerprint) return false;
    cursor.contentRevision = rootProperty->contentRevision;
    cursor.routeStableId = rootProperty->routeStableId;
    cursor.compatibilityFingerprint = rootProperty->compatibilityFingerprint;
    return true;
}

template <typename WorldView>
bool PrepareVariableControlOuterFrontier(harken::Engine& engine, const WorldView& world,
    const harken::PlayableStartRequest& request, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& control, std::uint64_t ticket,
    const harken::EnginePlayableServiceRow* scheduleParent = nullptr) noexcept {
    if (!scratch.variableControlNested || scratch.variableControlNestedPrefixCount == 0) return true;
    const auto authority = [&]() {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) return harken::PlayableExecutionAuthority::Pack(world);
        else return harken::PlayableExecutionAuthority::Current(world);
    }();
    const auto fingerprint = [&]() {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) return world.WorldSemanticFingerprint();
        else return world.identity.runtimeSemanticFingerprint;
    }();
    harken::PlayableRefV1 cursor{};
    if (!ResolveVariableControlOuterPropertyRoot(world, scratch, cursor)) return false;
    auto* previous = &control;
    harken::EnginePlayableServiceRow* first = nullptr;
    for (std::uint32_t depth = 0; depth < scratch.variableControlNestedPrefixCount; ++depth) {
        const harken::ContainerProgramViewV3* program = nullptr;
        const harken::ContainerChildProgramViewV2* child = nullptr;
        const auto ordinal = scratch.variableControlNestedPrefixOrdinals[depth];
        if (!ResolveSharedContainerStep(authority, world, cursor, ordinal, &program, &child, nullptr, nullptr) ||
            program == nullptr || child == nullptr) return false;
        const auto& token = depth == 0 ? scratch.variableControlOuterRoot
            : scratch.variableControlOuterPathChildren[depth - 1u];
        auto* service = PrepareFrontierPathService(engine, scratch, *previous,
            token.Handle(), token.ScheduleEpoch(), *program);
        if (service == nullptr) return false;
        if (first == nullptr) {
            first = service;
            service->parentService = scheduleParent == nullptr
                ? decltype(service->parentService){} : PlayableServiceReference(*scheduleParent);
            service->root = cursor;
            service->selectionCount = 0;
            service->containerInstanceCount = 0;
        } else previous->frontierChildService = PlayableServiceReference(*service);
        service->phase = harken::EnginePlayableStartPhase::AwaitingArmAck;
        service->controlLifecycle = harken::PlayableControlLifecycle::Preparing;
        service->selectionPath[depth] = MakeContainerSelectionPathNode(program->containerStableId, ordinal);
        service->selectedChildOrdinals[depth] = ordinal;
        service->selectionCount = depth + 1u;
        service->containerInstances[depth] = token.Handle();
        service->containerInstanceCount = depth + 1u;
        service->activeLeafInstance = depth + 1u == scratch.variableControlNestedPrefixCount ? control.ownerInstance
            : scratch.variableControlOuterPathChildren[depth].Handle();
        if (program->mode == harken::ContainerModeV1::SequenceQueue || program->mode == harken::ContainerModeV1::RandomQueue) {
            QueueRootPlan plan{};
            const QueueRootPlanRequest input{control.Invocation().worldGeneration, fingerprint,
                first->root.stableId, request.emitter, request.callerSeed, ticket};
            if (PrepareSharedQueueRootPlan(engine, *program, input, &plan) != QueueRootPlanStatus::Ok ||
                plan.frontier.initial.currentChildOrdinal != ordinal ||
                !PrepareFrontierQueueMode(engine, scratch, *service, *program, plan.frontier.initial,
                    plan.frontier.resetInitial, plan.frontier.next, plan.randomSeed,
                    plan.frontier.status == harken::QueueSequenceStepStatus::Successor)) return false;
        }
        previous = service;
        cursor = child->playable;
    }
    previous->frontierChildService = PlayableServiceReference(control);
    control.parentService = PlayableServiceReference(*previous);
    return true;
}

template <typename ResolveProgram>
bool PopulateNestedVariableControlInitialChildren(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, std::uint64_t startFrame,
    const ResolveProgram& resolveProgram) noexcept {
    for (std::uint32_t policyIndex = 0; policyIndex < scratch.frontierPolicyCount; ++policyIndex) {
        const auto& node = scratch.storage.frontierPolicies[policyIndex];
        if (node.parentIndex == UINT32_MAX) continue;
        if (node.parentIndex >= policyIndex) return false;
        const auto& parentNode = scratch.storage.frontierPolicies[node.parentIndex];
        if (!parentNode.controlBank.Valid()) continue;
        auto* controller = engine.ResolvePlayableService(parentNode.service);
        if (controller == nullptr ||
            controller->variableControlChildCount >= controller->variableControlChildInstances.size()) return false;
        const auto slot = controller->variableControlChildCount++;
        controller->variableControlChildInstances[slot] = node.instance;
        controller->variableControlChildEpochs[slot] = node.instanceEpoch;
        controller->variableControlChildKinds[slot] = node.authored.kind == harken::PlayableKindV1::Container
            ? harken::PlayableKind::Container : node.authored.kind == harken::PlayableKindV1::Track
            ? harken::PlayableKind::Track : node.authored.kind == harken::PlayableKindV1::Segment
            ? harken::PlayableKind::Segment : harken::PlayableKind::Sound;
        if (node.continuousMember) {
            const auto* program = resolveProgram(parentNode.authored);
            if (program == nullptr || !AddVariableControlChildWeight(*controller,
                    node.occurrenceOrdinal, node.controlWeight, *program, startFrame, parentNode.controlBank)) return false;
        } else controller->variableControlDiscreteCurrentChildOrdinal = node.occurrenceOrdinal;
    }
    return true;
}

template <typename World>
bool ContainsCompositeSelection(const harken::Engine&, const harken::PlayableExecutionAuthority&, const World&,
    const harken::ContainerProgramViewV3&, std::uint32_t depth = 0) noexcept;

template <typename WorldView>
bool VariableControlHasDynamicScheduleChildren(harken::Engine& engine,
    const WorldView& world, const harken::ContainerProgramViewV3& program) noexcept {
    if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>)
        return ContainsCompositeSelection(engine, harken::PlayableExecutionAuthority::Pack(world), world, program);
    else return ContainsCompositeSelection(engine, harken::PlayableExecutionAuthority::Current(world), world, program);
}

template <typename WorldView>
harken::PlayableStartResult PrepareVariableControlInitialImpl(
    harken::Engine& engine,
    const WorldView& world,
    const harken::PackPartitionLease* packLease,
    const harken::PlayableStartRequest& request,
    const harken::ContainerProgramViewV3& program,
    const harken::DiscreteGridSelection* discrete,
    const harken::ContinuousGridWeight* continuous,
    std::uint32_t continuousCount,
    harken::BankVersionToken bank,
    harken::EnginePlayableServiceRow& row,
    harken::LogicCommitSequence provisionalTicket,
    const harken::PlayableRootMetadata& rootMetadata,
    harken::EngineActionPlayScratch* scratch,
    std::uint64_t admittedStartFrame,
    harken::EnginePlayableServiceRow* continuationParent = nullptr,
    const std::uint32_t* continuationPath = nullptr, std::uint32_t continuationPathCount = 0,
    bool pendingImmediateLane = false,
    harken::VariableReadCutRef* initialVariableCut = nullptr,
    harken::VariablePlaybackOrder initialVariableOrder = {},
    const harken::SelectionPathNodeV1* continuationNodes = nullptr,
    const harken::PlayableInstanceHandle* continuationInstances = nullptr,
    const ScheduleContainerInitialContext* schedule = nullptr,
    ContainerPreparationContext* schedulePreparation = nullptr,
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr) noexcept {
    harken::PlayableStartResult result{};
    if (schedule != nullptr && (schedule->parent == nullptr ||
        !schedule->parent->InvocationValid() || continuationParent != nullptr ||
        scratch == nullptr ||
        schedule->ordinals.size() != schedule->trackIds.size() ||
        schedule->ordinals.size() > harken::kSelectionPathNodeCapacity ||
        schedule->propertyRoot.stableId == VnObjectId{})) {
        result.status = harken::PlayableStartStatus::InvalidInput;
        return result;
    }
    const bool discreteSidePresent = program.discreteRowCount != 0;
    const bool continuousSidePresent = program.continuousRowCount != 0;
    const bool haveDiscrete = discrete != nullptr && discrete->matched;
    const auto capturedReader = initialVariableCut != nullptr && initialVariableCut->Valid()
        ? engine.variables.ReadCutReader(*initialVariableCut) : harken::VariableReadCutReader{};
    const auto* initialVariables = capturedReader.read != nullptr ? &capturedReader : nullptr;
    if (scratch == nullptr || scratch->prepared || !bank.Valid() ||
        (!discreteSidePresent && !continuousSidePresent) ||
        continuousCount > program.maxActiveRows ||
        program.maxActiveRows >
            engine.config.maxVariableControlActiveRows ||
        program.maxLiveRows > engine.config.maxVariableControlLiveRows) {
        result.status = continuousCount > program.maxActiveRows ||
                                program.maxActiveRows >
                                    engine.config.
                                        maxVariableControlActiveRows ||
                                program.maxLiveRows >
                                    engine.config.maxVariableControlLiveRows
            ? harken::PlayableStartStatus::Capacity
            : harken::PlayableStartStatus::InvalidInput;
        return result;
    }

    // Preparation runs on the control thread. Recursive Track/VC children must
    // own separate temporary frontiers without stacking full leaf/path arrays.
    struct MaterializationWorkspace {
        MaterializedScheduleSet discrete;
        MaterializedScheduleSet current;
        std::array<MaterializedScheduleLeaf, harken::kMaxKnownScheduleLeaves> continuous;
    };
    auto materialization = engine.forcePreparedScheduleAllocationFailureForTest
        ? std::unique_ptr<MaterializationWorkspace>{}
        : std::unique_ptr<MaterializationWorkspace>(new (std::nothrow) MaterializationWorkspace{});
    if (!materialization) {
        if (!engine.forcePreparedScheduleAllocationFailureForTest)
            harken::detail::RecordLogicAllocFailure(harken::detail::LogicAllocSite::CapturedScheduleVoices);
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }

    if (schedule != nullptr && !scratch->variableControlNested) {
        scratch->variableControlParentInstance = schedule->parent->ownerInstance;
        scratch->variableControlParentEpoch = schedule->parent->ownerEpoch;
        scratch->variableControlExternalRootOwned = true;
    }
    // Own only selections acquired here until the complete VC rollback takes
    // over. Outer continuation trees retain their existing cancellation owner.
    struct EarlySelectionGuard {
        harken::Engine& engine;
        harken::EngineActionPlayScratch& scratch;
        std::uint32_t initialCount;
        std::uint64_t generation;
        bool transferred = false;
        ~EarlySelectionGuard() {
            if (transferred || scratch.storage.generation != generation ||
                scratch.storage.phase == harken::EngineFrontierAttemptPhase::Free) return;
            while (scratch.selectionPlayCount > initialCount) {
                auto& selection = scratch.selectionPlays[scratch.selectionPlayCount - 1u];
                if (selection.Valid() && engine.selectionMemory.CancelPreparedPlay(&selection) !=
                        harken::SelectionMemoryStatusV1::Ok) {
                    scratch.storage.phase = harken::EngineFrontierAttemptPhase::Quarantined;
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    return;
                }
                --scratch.selectionPlayCount;
            }
        }
    } earlySelections{engine, *scratch, scratch->selectionPlayCount, scratch->storage.generation};
    harken::PlayableRefV1 propertyRoot = request.root;
    const std::uint32_t* propertyPrefix = continuationPath;
    std::uint32_t propertyPrefixCount = continuationPathCount;
    if (continuationParent != nullptr) propertyRoot = continuationParent->root;
    else if (scratch->variableControlNested) {
        if (!ResolveVariableControlOuterPropertyRoot(world, *scratch, propertyRoot)) {
            result.status = harken::PlayableStartStatus::InvalidInput;
            return result;
        }
        propertyPrefix = scratch->variableControlNestedPrefixOrdinals.data();
        propertyPrefixCount = scratch->variableControlNestedPrefixCount;
    }
    if (propertyPrefixCount > row.selectedChildOrdinals.Capacity() ||
        (propertyPrefixCount != 0 && (propertyPrefix == nullptr ||
            (continuationParent != nullptr && (continuationNodes == nullptr || continuationInstances == nullptr))))) {
        result.status = harken::PlayableStartStatus::InvalidInput;
        return result;
    }
    const std::uint64_t cutoff = engine.timelinePool.PublishCutoffFrame();
    const std::uint64_t observedFrame =
        engine.mixer.BlocksRendered() >
                UINT64_MAX / engine.config.blockFrames
            ? UINT64_MAX
            : engine.mixer.BlocksRendered() * engine.config.blockFrames;
    const std::uint64_t leadQuanta = std::max<std::uint64_t>(
        1u, engine.timelinePool.PublishLeadQuanta());
    const std::uint64_t leadFrames =
        leadQuanta > UINT64_MAX / engine.config.blockFrames
            ? UINT64_MAX
            : leadQuanta * engine.config.blockFrames;
    const std::uint64_t futureFrame =
        observedFrame > UINT64_MAX - leadFrames
            ? UINT64_MAX
            : observedFrame + leadFrames;
    const std::uint64_t startFrame = admittedStartFrame != 0
        ? admittedStartFrame : std::max(cutoff, futureFrame);
    std::uint64_t initialEndFrame = schedule == nullptr ? UINT64_MAX : schedule->endFrame;
    if (continuationParent != nullptr) {
        harken::EngineNaturalClipDeadline inherited{};
        if (!CaptureInheritedNaturalClipDeadline(engine, continuationParent,
                continuationParent->ownerInstance, &inherited)) {
            result.status = harken::PlayableStartStatus::InvalidInput;
            return result;
        }
        if (!inherited.Empty()) initialEndFrame = std::min(initialEndFrame, inherited.frame);
    }
    const std::uint64_t initialEndOffset = initialEndFrame == UINT64_MAX ? UINT64_MAX
        : initialEndFrame > startFrame ? initialEndFrame - startFrame : 0;
    std::array<std::uint8_t, 65> dynamicScheduleChildren{};
    std::array<std::uint32_t, 65> dynamicScheduleOrdinals{};
    auto& discreteSchedule = materialization->discrete;
    MaterializedScheduleCompletion logicalCompletion{};
    std::array<std::uint64_t, 64> continuousLogicalOffsets{};
    std::array<bool, 64> continuousHasLogicalCompletion{};
    const bool nativeSelectionDomain = schedulePreparation != nullptr &&
        scratch->storage.initialSelection.attemptGeneration != 0;
    const std::uint64_t selectionEventBase64 = schedule != nullptr || nativeSelectionDomain
        ? scratch->storage.initialSelection.identity.eventBegin
        : rootMetadata.actionFiring == 0 ? 0 :
            static_cast<std::uint64_t>(rootMetadata.actionExecutionOrdinal) * scratch->selectionPlays.size();
    if (selectionEventBase64 > UINT32_MAX - scratch->selectionPlays.size()) {
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    auto selectionEventBase = static_cast<std::uint32_t>(selectionEventBase64);
    if (scratch->storage.initialSelection.attemptGeneration != 0) {
        const auto& context = scratch->storage.initialSelection;
        if (!context.BoundFor(scratch->storage.generation) || !context.prefixSealed ||
            context.identity.ticket != provisionalTicket || context.identity.eventBegin != selectionEventBase) {
            result.status = harken::PlayableStartStatus::InvalidInput;
            return result;
        }
        selectionEventBase = context.identity.eventBegin;
    }
    const auto isNestedContainer = [&](std::uint32_t ordinal) {
        const auto* child = FindQueueChild(program, ordinal);
        return child != nullptr && child->playable.kind == harken::PlayableKindV1::Container;
    };
    const bool sharedNestedPaths = static_cast<std::uint32_t>(haveDiscrete) + continuousCount > 1u ||
        (haveDiscrete && isNestedContainer(discrete->childStableOrdinal)) ||
        (continuousCount != 0 && std::any_of(continuous, continuous + continuousCount,
            [&](const auto& selected) { return isNestedContainer(selected.childStableOrdinal); }));
    const bool croppedNativeChildren = schedule != nullptr && schedule->sourceOffsetFrames != 0 &&
        schedulePreparation != nullptr && !pendingImmediateLane;
    const auto nativeContainerPathSupported = [&](auto&& self,
        const harken::PlayableRefV1& ref, std::uint32_t depth) noexcept -> bool {
        const auto* nested = FindVariableControlNestedContainer(world, ref);
        if (depth >= harken::kSelectionPathNodeCapacity || nested == nullptr) return false;
        if (nested->mode == harken::ContainerModeV1::VariableControl) return true;
        if (nested->mode == harken::ContainerModeV1::SequenceQueue ||
            nested->mode == harken::ContainerModeV1::RandomQueue) {
            if ((schedule != nullptr && schedule->parent &&
                (((schedule->parent->queueMode || scratch->queueSignalEntryOwner.Valid()) &&
                  schedule->parent->Invocation().actionFiring != 0) ||
                 (schedule->parent->scheduleAggregate && std::any_of(nested->children,
                     nested->children + nested->childCount, [](const auto& item) {
                         return item.playable.kind == harken::PlayableKindV1::Container;
                     })))) ||
                VariableControlHasDynamicScheduleChildren(engine, world, *nested)) return true;
        }
        if (schedule != nullptr && HasMusicScheduleAncestor(engine, *schedule->parent) &&
            (nested->mode == harken::ContainerModeV1::SequenceQueue ||
             nested->mode == harken::ContainerModeV1::RandomQueue)) return true;
        if (nested->mode != harken::ContainerModeV1::Random && nested->mode != harken::ContainerModeV1::Sequence)
            return false;
        if (ReadPlayableLoopCount(world, nested->containerStableId) != 1 &&
            (depth != 0 || std::any_of(nested->children, nested->children + nested->childCount,
                [](const auto& child) { return child.playable.kind != harken::PlayableKindV1::Sound; }))) return false;
        for (std::uint32_t index = 0; index < nested->childCount; ++index) {
            const auto& child = nested->children[index].playable;
            if (child.kind == harken::PlayableKindV1::Container && !self(self, child, depth + 1u)) return false;
        }
        return true;
    };
    const auto needsRollingSchedule = [&](const MaterializedScheduleSet& set) noexcept {
        const auto horizon = engine.timelinePool.WindowEndFrame();
        return std::any_of(set.leaves.begin(), set.leaves.begin() + set.leafCount, [&](const auto& leaf) {
            return leaf.startOffsetFrames && (admittedStartFrame >= horizon || leaf.startOffsetFrames >= horizon - admittedStartFrame);
        });
    };
    const auto nativeContainerSupported = [&](const harken::PlayableRefV1& ref) noexcept {
        // Queue paths retain their existing zero-offset frontier transaction
        // until clip-local positioning can preserve its current/retiring owners.
        return nativeContainerPathSupported(nativeContainerPathSupported, ref, 0);
    };
    if (haveDiscrete) {
        const auto* selected =
            FindQueueChild(program, discrete->childStableOrdinal);
        const bool nestedContainer =
            selected != nullptr &&
            selected->playable.kind == harken::PlayableKindV1::Container;
        if (croppedNativeChildren && nestedContainer && !nativeContainerSupported(selected->playable)) {
            result.status = harken::PlayableStartStatus::CapabilityUnavailable;
            return result;
        }
        const auto hasComposite = [&]() noexcept {
            const auto* nested = nestedContainer ? FindVariableControlNestedContainer(world, selected->playable) : nullptr;
            if (nested == nullptr) return false;
            if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>)
                return ContainsCompositeSelection(engine, harken::PlayableExecutionAuthority::Pack(world), world, *nested);
            else return ContainsCompositeSelection(engine, harken::PlayableExecutionAuthority::Current(world), world, *nested);
        };
        const bool nativeContainer = nestedContainer && schedulePreparation != nullptr &&
            (schedule != nullptr || hasComposite()) && !pendingImmediateLane && nativeContainerSupported(selected->playable);
        const bool preparedNested = nestedContainer && !croppedNativeChildren && !nativeContainer &&
            PrepareVariableControlFrontierSelection(
                engine, world, request, program, discrete->childStableOrdinal,
                provisionalTicket, *scratch, selectionEventBase, discreteSchedule, initialVariables);
        const ScheduleMaterializeStatus status = croppedNativeChildren || nativeContainer
            ? ScheduleMaterializeStatus::Dynamic : nestedContainer
            ? (preparedNested ? ScheduleMaterializeStatus::Ok
                              : ScheduleMaterializeStatus::Dynamic)
            : MaterializeVariableControlDiscreteSchedule(
                  world, program, discrete->childStableOrdinal,
                  engine.config.mixRate.SampleRate(), &discreteSchedule);
        const bool dynamicSchedule = (status == ScheduleMaterializeStatus::Dynamic ||
            (status == ScheduleMaterializeStatus::Ok && !nestedContainer && needsRollingSchedule(discreteSchedule))) &&
            schedulePreparation != nullptr && !pendingImmediateLane && selected != nullptr &&
            (selected->playable.kind == harken::PlayableKindV1::Sound ||
             selected->playable.kind == harken::PlayableKindV1::Track ||
             selected->playable.kind == harken::PlayableKindV1::Segment ||
             (nativeContainer && selected->playable.kind == harken::PlayableKindV1::Container));
        if (dynamicSchedule) {
            discreteSchedule.leafCount = 0;
            discreteSchedule.hasZeroWorkCompletion = false;
            discreteSchedule.zeroWorkCompletionOffsetFrames = 0;
            dynamicScheduleChildren[0] = 1;
            dynamicScheduleOrdinals[0] = discrete->childStableOrdinal;
        }
        if (!dynamicSchedule && status != ScheduleMaterializeStatus::Ok &&
            status != ScheduleMaterializeStatus::ZeroWork) {
            result.status = status == ScheduleMaterializeStatus::Capacity
                ? harken::PlayableStartStatus::Capacity
                : harken::PlayableStartStatus::CapabilityUnavailable;
            return result;
        }
        if (initialEndOffset != UINT64_MAX)
            LimitInitialScheduleToClipEnd(discreteSchedule, initialEndOffset);
        if (discreteSchedule.hasZeroWorkCompletion) {
            RecordZeroWorkCompletion(
                &logicalCompletion,
                discreteSchedule.zeroWorkCompletionOffsetFrames);
        }
    }
    const std::uint32_t discreteCount = discreteSchedule.leafCount;
    // Continuous rows own one top-level child each, but a Track/Segment child
    // contributes every materialized Sound leaf to the VariableControl side.
    // Keep the top-level row count separate from the flattened member count so
    // lifecycle ownership and weight matching retain the authored row shape.
    // Keep only the flattened continuous frontier. Materializing one full
    // schedule set per authored row creates a multi-megabyte stack frame
    // because each set reserves the complete leaf/path capacity.
    auto& continuousLeaves = materialization->continuous;
    std::array<std::uint32_t, 64> continuousLeafOffsets{};
    std::array<std::uint32_t, 64> continuousLeafCounts{};
    std::array<std::uint32_t, harken::kMaxKnownScheduleLeaves>
        leafChildIndices{};
    std::uint32_t continuousLeafCount = 0;
    for (std::uint32_t rowIndex = 0; rowIndex < continuousCount;
         ++rowIndex) {
        const auto* selected = FindQueueChild(
            program, continuous[rowIndex].childStableOrdinal);
        if (selected == nullptr) {
            result.status = harken::PlayableStartStatus::InvalidInput;
            return result;
        }
        auto& materialized = materialization->current;
        materialized.leafCount = 0;
        materialized.hasZeroWorkCompletion = false;
        materialized.zeroWorkCompletionOffsetFrames = 0;
        for (auto& leaf : materialized.leaves) leaf = {};
        ScheduleMaterializeStatus status = ScheduleMaterializeStatus::Invalid;
        const bool nativeContainer = selected->playable.kind == harken::PlayableKindV1::Container &&
            (schedule != nullptr || VariableControlHasDynamicScheduleChildren(engine, world, program)) &&
            schedulePreparation != nullptr && !pendingImmediateLane && nativeContainerSupported(selected->playable);
        if (croppedNativeChildren || nativeContainer) {
            if (selected->playable.kind == harken::PlayableKindV1::Container &&
                !nativeContainerSupported(selected->playable)) {
                result.status = harken::PlayableStartStatus::CapabilityUnavailable;
                return result;
            }
            status = ScheduleMaterializeStatus::Dynamic;
        } else if (selected->playable.kind == harken::PlayableKindV1::Sound) {
            status = MaterializeVariableControlSoundChildSchedule(
                program, continuous[rowIndex].childStableOrdinal,
                &materialized);
        } else if (selected->playable.kind ==
                   harken::PlayableKindV1::Container) {
            status = PrepareVariableControlFrontierSelection(
                         engine, world, request, program, continuous[rowIndex].childStableOrdinal,
                         provisionalTicket, *scratch, selectionEventBase, materialized, initialVariables, true)
                         ? ScheduleMaterializeStatus::Ok
                         : ScheduleMaterializeStatus::Dynamic;
        } else {
            if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) {
                status = MaterializeContainerChildSchedule(
                    world, program, continuous[rowIndex].childStableOrdinal,
                    engine.config.mixRate.SampleRate(),
                    engine.config.maxKnownScheduleLeaves,
                    harken::kSelectionPathNodeCapacity,
                    &materialized);
            } else {
                status = MaterializeContainerChildSchedule(
                    world, program, continuous[rowIndex].childStableOrdinal,
                    engine.config.mixRate.SampleRate(),
                    &materialized);
            }
        }
        if (initialEndOffset != UINT64_MAX &&
            (status == ScheduleMaterializeStatus::Ok || status == ScheduleMaterializeStatus::ZeroWork))
            LimitInitialScheduleToClipEnd(materialized, initialEndOffset);
        const bool dynamicSchedule = (status == ScheduleMaterializeStatus::Dynamic ||
            (status == ScheduleMaterializeStatus::Ok && selected->playable.kind != harken::PlayableKindV1::Container &&
             needsRollingSchedule(materialized))) &&
            schedulePreparation != nullptr && !pendingImmediateLane &&
            (selected->playable.kind == harken::PlayableKindV1::Sound ||
             selected->playable.kind == harken::PlayableKindV1::Track ||
             selected->playable.kind == harken::PlayableKindV1::Segment ||
             (nativeContainer && selected->playable.kind == harken::PlayableKindV1::Container));
        if (dynamicSchedule) {
            materialized.leafCount = 0;
            materialized.hasZeroWorkCompletion = false;
            materialized.zeroWorkCompletionOffsetFrames = 0;
            const auto top = static_cast<std::uint32_t>(haveDiscrete) + rowIndex;
            dynamicScheduleChildren[top] = 1;
            dynamicScheduleOrdinals[top] = continuous[rowIndex].childStableOrdinal;
        }
        if ((!dynamicSchedule && status != ScheduleMaterializeStatus::Ok &&
             status != ScheduleMaterializeStatus::ZeroWork) ||
            (materialized.leafCount == 0 && !dynamicSchedule &&
             !materialized.hasZeroWorkCompletion &&
             !(sharedNestedPaths &&
               selected->playable.kind == harken::PlayableKindV1::Container)) ||
            continuousLeafCount >
                harken::kMaxKnownScheduleLeaves -
                    materialized.leafCount ||
            continuousLeafCount + materialized.leafCount >
                harken::kMaxKnownScheduleLeaves) {
            result.status = status == ScheduleMaterializeStatus::Capacity ||
                                    continuousLeafCount +
                                            materialized.leafCount >
                                        engine.config
                                            .maxVariableControlLiveRows
                                ? harken::PlayableStartStatus::Capacity
                                : harken::PlayableStartStatus::CapabilityUnavailable;
            return result;
        }
        if (materialized.hasZeroWorkCompletion) {
            RecordZeroWorkCompletion(
                &logicalCompletion,
                materialized.zeroWorkCompletionOffsetFrames);
            continuousHasLogicalCompletion[rowIndex] = true;
            continuousLogicalOffsets[rowIndex] =
                materialized.zeroWorkCompletionOffsetFrames;
        }
        continuousLeafOffsets[rowIndex] = continuousLeafCount;
        continuousLeafCounts[rowIndex] = materialized.leafCount;
        std::copy_n(materialized.leaves.begin(), materialized.leafCount,
                    continuousLeaves.begin() + continuousLeafCount);
        for (std::uint32_t leaf = 0; leaf < materialized.leafCount; ++leaf) {
            leafChildIndices[discreteCount + continuousLeafCount + leaf] =
                static_cast<std::uint32_t>(haveDiscrete) + rowIndex;
        }
        continuousLeafCount += materialized.leafCount;
    }
    const std::uint32_t memberCount = discreteCount + continuousLeafCount;
    if (memberCount > harken::kMaxKnownScheduleLeaves) {
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    if (!engine.PrepareNativeVoiceSide(*scratch, false, memberCount)) {
        result.status = harken::PlayableStartStatus::Backpressure;
        return result;
    }
    // Materialized composite children may contribute several leaves, but one
    // VariableControl decision still owns one selected playable subtree.
    const std::uint32_t childCount =
        static_cast<std::uint32_t>(haveDiscrete) + continuousCount;
    // Count the selected children and their materialized paths before any
    // child token address is handed to an owner or to the tree executor.
    std::uint64_t treeRows = childCount + static_cast<std::uint64_t>(scratch->frontierPolicyCount);
    for (std::uint32_t index = 0; index < memberCount; ++index) {
        const auto& leaf = index < discreteCount ? discreteSchedule.leaves[index]
            : continuousLeaves[index - discreteCount];
        if (leaf.frontierPolicyIndex != UINT32_MAX || leaf.selectionCount == 0) continue;
        const auto* selected = FindQueueChild(program, leaf.selectedOrdinals[0]);
        if (selected != nullptr && selected->playable.kind == harken::PlayableKindV1::Container)
            treeRows += leaf.selectionCount;
    }
    treeRows += memberCount + 1u;
    if (treeRows > UINT32_MAX ||
        (engine.actionPlayScratch.PreparedUseActive() &&
            (!scratch->storage.FitsControlTree(static_cast<std::uint32_t>(treeRows)) ||
             scratch->storage.ownerLedger.DomainCapacity(harken::FrontierOwnerKind::Voice) < memberCount)) ||
        !scratch->storage.ownerLedger.PrepareDomain(harken::FrontierOwnerKind::Voice, memberCount) ||
        !scratch->storage.PrepareControlChildren(static_cast<std::uint32_t>(treeRows)) ||
        !scratch->playableTreeExecutor.PrepareReservationCount(static_cast<std::uint32_t>(treeRows)) ||
        !scratch->storage.ownerLedger.PrepareDomain(harken::FrontierOwnerKind::Mode,
            static_cast<std::uint32_t>(treeRows))) {
        result.status = harken::PlayableStartStatus::Backpressure;
        return result;
    }
    for (std::uint32_t index = 0; index < memberCount; ++index) {
        MaterializedScheduleLeaf materialized{};
        std::uint32_t continuousRowIndex = UINT32_MAX;
        if (index < discreteCount) {
            materialized = discreteSchedule.leaves[index];
        } else {
            const std::uint32_t childIndex = leafChildIndices[index];
            continuousRowIndex = childIndex -
                static_cast<std::uint32_t>(haveDiscrete);
            const std::uint32_t offset =
                continuousLeafOffsets[continuousRowIndex];
            const std::uint32_t leafIndex =
                index - discreteCount - offset;
            if (leafIndex >= continuousLeafCounts[continuousRowIndex]) {
                result.status = harken::PlayableStartStatus::InvalidInput;
                return result;
            }
            materialized = continuousLeaves[offset + leafIndex];
        }
        if (propertyPrefixCount != 0) {
            if (propertyPrefix == nullptr || propertyPrefixCount >
                    materialized.selectedOrdinals.size() - materialized.selectionCount) {
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
            std::move_backward(materialized.selectedOrdinals.begin(),
                materialized.selectedOrdinals.begin() + materialized.selectionCount,
                materialized.selectedOrdinals.begin() + materialized.selectionCount + propertyPrefixCount);
            std::move_backward(materialized.pathTrackIds.begin(),
                materialized.pathTrackIds.begin() + materialized.selectionCount,
                materialized.pathTrackIds.begin() + materialized.selectionCount + propertyPrefixCount);
            std::fill_n(materialized.pathTrackIds.begin(), propertyPrefixCount, VnObjectId{});
            std::copy_n(propertyPrefix, propertyPrefixCount, materialized.selectedOrdinals.begin());
            materialized.selectionCount += propertyPrefixCount;
        }
        if (schedule != nullptr && schedule->endFrame != UINT64_MAX) {
            const auto available = schedule->endFrame > schedule->startFrame
                ? schedule->endFrame - schedule->startFrame : 0;
            if (materialized.startOffsetFrames >= available) {
                result.status = harken::PlayableStartStatus::InvalidInput;
                return result;
            }
            materialized.endOffsetFrames = std::min(materialized.endOffsetFrames, available);
        }
        const auto leafPropertyRoot = schedule == nullptr ? propertyRoot : schedule->propertyRoot;
        if (schedule != nullptr && !schedule->ordinals.empty()) {
            const auto prefixCount = schedule->ordinals.size();
            if (prefixCount > materialized.selectedOrdinals.size() - materialized.selectionCount) {
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
            std::move_backward(materialized.selectedOrdinals.begin(),
                materialized.selectedOrdinals.begin() + materialized.selectionCount,
                materialized.selectedOrdinals.begin() + materialized.selectionCount + prefixCount);
            std::move_backward(materialized.pathTrackIds.begin(),
                materialized.pathTrackIds.begin() + materialized.selectionCount,
                materialized.pathTrackIds.begin() + materialized.selectionCount + prefixCount);
            std::copy(schedule->ordinals.begin(), schedule->ordinals.end(), materialized.selectedOrdinals.begin());
            std::copy(schedule->trackIds.begin(), schedule->trackIds.end(), materialized.pathTrackIds.begin());
            materialized.selectionCount += static_cast<std::uint32_t>(prefixCount);
        }
        PreparedScheduleLeafStart source{};
        harken::PlayableStartStatus status = harken::PlayableStartStatus::InvalidInput;
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) {
            if (packLease == nullptr) {
                result.status = harken::PlayableStartStatus::InvalidInput;
                return result;
            }
            status = BuildScheduleLeafStart(
                engine, world, leafPropertyRoot, materialized, *packLease,
                &source, true);
        } else {
            status = BuildScheduleLeafStart(
                engine, world, leafPropertyRoot, materialized, &source, true);
        }
        if (status != harken::PlayableStartStatus::Accepted) {
            result.status = status;
            return result;
        }
        if (index >= discreteCount) {
            const float weight = continuous[continuousRowIndex].weight;
            if (!std::isfinite(weight) || weight < 0.0f) {
                result.status = harken::PlayableStartStatus::InvalidInput;
                return result;
            }
            // All leaves from one authored continuous row participate in the
            // same weight group during retarget matching.
            source.occurrenceOrdinal =
                continuous[continuousRowIndex].childStableOrdinal;
        }
        source.voice.target.programSemanticFingerprint = program.programSemanticFingerprint;
        source.voice.target.subjectId = source.leaf.stableId;
        source.voice.target.occurrenceOrdinal = source.occurrenceOrdinal;
        harken::EngineActionPlayScratch::NativeVoiceSide::CapturedInput* captured = nullptr;
        result.status = PrepareNativeVoiceCapture(engine, *scratch, false, index, source.voice, &captured);
        if (result.status != harken::PlayableStartStatus::Accepted) return result;
    }

    std::uint64_t zeroWorkCompletionFrame = 0;
    std::uint64_t discreteZeroWorkCompletionFrame = 0;
    if (!ResolveZeroWorkCompletionFrame(
            logicalCompletion, startFrame, &zeroWorkCompletionFrame) ||
        !ResolveZeroWorkCompletionFrame(
            discreteSchedule, startFrame,
            &discreteZeroWorkCompletionFrame)) {
        result.status = harken::PlayableStartStatus::CapabilityUnavailable;
        return result;
    }
    const std::uint32_t initialEnvelopeFrames =
        program.envelopeFrames == 0 ? 2u : program.envelopeFrames;
    const bool hasCadencedSide = (continuousSidePresent && program.continuousAxisCount != 0 && program.continuousTiming == 1) ||
        (discreteSidePresent && program.discreteTiming == 1);
    if (hasCadencedSide &&
        (initialEnvelopeFrames < 2u ||
         startFrame > UINT64_MAX - initialEnvelopeFrames ||
         program.evaluationPeriodFrames == 0 ||
         startFrame > UINT64_MAX - program.evaluationPeriodFrames)) {
        result.status = harken::PlayableStartStatus::InvalidInput;
        return result;
    }
    const bool laneEntry = pendingImmediateLane;
    const std::uint32_t groupCount =
        static_cast<std::uint32_t>(haveDiscrete) +
        static_cast<std::uint32_t>(continuousCount != 0);
    if (memberCount != 0) {
        if (!laneEntry && engine.timelinePool.PreflightSingleEventTransactions(
                startFrame, memberCount + groupCount + 1u,
                engine.timelinePool.PublishCutoffFrame()) !=
            harken::ReserveRefusal::None) {
            result.status = harken::PlayableStartStatus::Backpressure;
            return result;
        }
        const auto captures = scratch->voiceStarts.Captures();
        result.status = PreflightScheduleLeafStartsImpl(engine,
            [&](std::uint32_t index) {
                const auto& leaf = index < discreteCount ? discreteSchedule.leaves[index]
                    : continuousLeaves[index - discreteCount];
                return ScheduleLeafStartBorrow{leaf.startOffsetFrames, leaf.endOffsetFrames,
                    index >= discreteCount, captures[index].voice};
            }, [&](std::uint32_t index) { return captures[index].voice.Input().effects; },
            memberCount, startFrame,
            engine.config.maxKnownScheduleLeaves +
                engine.config.maxVariableControlActiveRows,
            laneEntry);
        if (result.status != harken::PlayableStartStatus::Accepted) {
            return result;
        }
    }
    if (!engine.armGroups.PrepareAvailable(groupCount)) {
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    if (!laneEntry && groupCount != 0 &&
        engine.timelinePool.PreflightScheduleGroupSlices(
            startFrame, groupCount) !=
            harken::ScheduleGroupReserveStatus::Committed) {
        result.status = harken::PlayableStartStatus::Backpressure;
        return result;
    }

    const bool executorOwnsRoot = (scratch->variableControlParentInstance == 0 || scratch->variableControlExternalRootOwned);
    auto* borrowedRoot = schedule == nullptr ? nullptr : schedule->preparedRoot;
    auto& preparedRoot = borrowedRoot != nullptr ? *borrowedRoot : scratch->instance;
    const auto parentInstance = scratch->variableControlNested ? scratch->variableControlParentInstance :
        schedule != nullptr ? schedule->parent->ownerInstance : scratch->variableControlParentInstance;
    if (borrowedRoot != nullptr && (!executorOwnsRoot || schedule->preparedRootOwnedFlag == nullptr ||
            *schedule->preparedRootOwnedFlag != 0 || !preparedRoot.Valid() ||
            preparedRoot.Parent() != parentInstance || !engine.playableInstances.IsPrepared(preparedRoot.Handle()))) {
        result.status = harken::PlayableStartStatus::InvalidInput;
        return result;
    }

    const auto cancelPreparedRoot = [&]() noexcept {
        if (scratch->variableControlControllerRow.Valid() &&
            !engine.containerPlayback.Cancel(&scratch->variableControlControllerRow)) return false;
        if (executorOwnsRoot) return scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        return engine.playableInstances.CancelPrepared(&preparedRoot);
    };
    if (borrowedRoot == nullptr && !engine.playableInstances.PrepareAcquire(
            harken::PlayableKind::Container, parentInstance, &preparedRoot,
            request.playbackRequest, request.emitterOrigin)) {
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    if (executorOwnsRoot) {
        if (!scratch->playableTreeExecutor.AdoptPreparedInstance(engine.playableInstances, &preparedRoot)) {
            if (borrowedRoot == nullptr) (void)engine.playableInstances.CancelPrepared(&preparedRoot);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        if (borrowedRoot != nullptr) {
            scratch->storage.schedulePreparedRoot = borrowedRoot;
            *schedule->preparedRootOwnedFlag = 1;
        }
    }
    auto* serviceParent = schedule == nullptr ? continuationParent : schedule->parent;
    const auto serviceMetadata = PreparedServiceMetadata(rootMetadata, serviceParent);
    if (!(executorOwnsRoot ? scratch->playableTreeExecutor.SetPreparedRootMetadata(engine.playableInstances, serviceMetadata)
                         : engine.playableInstances.SetPreparedRootMetadata(preparedRoot, serviceMetadata))) {
        (void)cancelPreparedRoot();
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    ObservePreparedContent(engine, preparedRoot, MonitorContentFor(world, request.root));
    const harken::PlayableInstanceHandle instance = preparedRoot.Handle();
    if (!engine.containerPlayback.Prepare(engine.playableInstances,
            instance, preparedRoot.ScheduleEpoch(), program.containerStableId,
            program.programSemanticFingerprint, static_cast<std::uint8_t>(program.mode),
            1u, &scratch->variableControlControllerRow)) {
        (void)cancelPreparedRoot();
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    if (childCount > scratch->variableControlChildren.size()) {
        (void)cancelPreparedRoot();
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    if (!PreparePlayableServiceRow(engine, row, instance, preparedRoot.ScheduleEpoch(),
            serviceParent == nullptr ? nullptr : &serviceParent->Invocation(),
            &scratch->variableControlOwnerContext, &scratch->storage, serviceParent)) {
        (void)cancelPreparedRoot();
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    scratch->row = &row;
    scratch->variableControl = true;
    earlySelections.transferred = true;
    row.root = request.root;
    if (serviceParent != nullptr) {
        row.parentService = PlayableServiceReference(*serviceParent);
    }
    if (propertyPrefixCount != 0) {
        row.VariableControlPropertyRoot() = propertyRoot;
        row.selectionCount = propertyPrefixCount;
        std::copy_n(propertyPrefix, propertyPrefixCount, row.selectedChildOrdinals.begin());
        row.containerInstanceCount = propertyPrefixCount;
        if (continuationParent != nullptr) {
            std::copy_n(continuationNodes, propertyPrefixCount, row.selectionPath.begin());
            std::copy_n(continuationInstances, propertyPrefixCount, row.containerInstances.begin());
        } else {
            std::copy_n(scratch->variableControlNestedPrefixPath.begin(), propertyPrefixCount, row.selectionPath.begin());
            for (std::uint32_t index = 0; index < propertyPrefixCount; ++index)
                row.containerInstances[index] = index == 0 ? scratch->variableControlOuterRoot.Handle()
                    : scratch->variableControlOuterPathChildren[index - 1u].Handle();
        }
    }
    row.rootInstance = instance;
    row.startFrame = startFrame;
    row.pendingImmediateEntry = laneEntry;
    SetPendingImmediateEntryWork(engine, row, laneEntry || row.queueTimingPending);
    row.hasZeroWorkCompletion = logicalCompletion.hasZeroWorkCompletion;
    row.zeroWorkCompletionFrame = zeroWorkCompletionFrame;
    row.variableControlDiscreteHasZeroWorkCompletion =
        discreteSchedule.hasZeroWorkCompletion;
    row.variableControlDiscreteZeroWorkCompletionFrame =
        discreteZeroWorkCompletionFrame;
    for (std::uint32_t index = 0; index < continuousCount; ++index) {
        if (!continuousHasLogicalCompletion[index]) continue;
        if (continuousLogicalOffsets[index] > UINT64_MAX - startFrame ||
            row.variableControlContinuousLogicalCount >=
                row.variableControlContinuousLogicalOrdinals.size()) {
            scratch->row = &row;
            scratch->variableControl = true;
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::CapabilityUnavailable;
            return result;
        }
        const std::uint32_t marker =
            row.variableControlContinuousLogicalCount++;
        row.variableControlContinuousLogicalOrdinals[marker] =
            continuous[index].childStableOrdinal;
        row.variableControlContinuousLogicalCompletionFrames[marker] =
            startFrame + continuousLogicalOffsets[index];
    }
    RefreshVariableControlZeroWorkCompletion(row);
    row.Invocation().worldGeneration = VariableControlWorldGeneration(world, packLease);
    row.Invocation().projectId = PlayableWorldProjectId(world);
    row.Invocation().playbackRequest = request.playbackRequest;
    row.Invocation().emitterOrigin = request.emitterOrigin;
    row.Invocation().invocationEmitter = request.emitter;
    row.Invocation().actionFiring = rootMetadata.actionFiring;
    if (!row.parentService.Valid())
        row.Invocation().actionExecutionOrdinal = rootMetadata.actionExecutionOrdinal;
    row.variableControlEmitter = request.emitter;
    BindVariableControlWorldAuthority(engine, row, world);
    for (std::uint32_t index = 0; index < childCount; ++index) {
        const std::uint32_t selectedOrdinal =
            (haveDiscrete && index == 0)
                ? discrete->childStableOrdinal
                : continuous[index - static_cast<std::uint32_t>(haveDiscrete)]
                      .childStableOrdinal;
        const harken::ContainerChildProgramViewV2* selectedChild =
            FindQueueChild(program, selectedOrdinal);
        if (selectedChild == nullptr) {
            scratch->row = &row;
            scratch->variableControl = true;
            scratch->variableControlChildCount = index;
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::InvalidInput;
            return result;
        }
        scratch->variableControlChildKinds[index] =
            selectedChild->playable.kind == harken::PlayableKindV1::Container
                ? harken::PlayableKind::Container
                : selectedChild->playable.kind == harken::PlayableKindV1::Track
                      ? harken::PlayableKind::Track
                      : selectedChild->playable.kind == harken::PlayableKindV1::Segment
                            ? harken::PlayableKind::Segment
                            : harken::PlayableKind::Sound;
        if (!engine.playableInstances.PrepareAcquire(
                scratch->variableControlChildKinds[index], instance,
                &scratch->variableControlChildren[index])) {
            scratch->variableControlChildCount = index;
            scratch->row = &row;
            scratch->variableControl = true;
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        ObservePreparedContent(engine, scratch->variableControlChildren[index],
            MonitorContentFor(world, selectedChild->playable));
        scratch->variableControlChildCount = index + 1u;
    }
    // Materialized nested Container paths become real parented instances.
    // U3 admits only a one-child nested Container here; multi-child nested
    // selection remains owned by the shared executor introduced in U4.
    const auto resolveNested = [&](const harken::PlayableRefV1& ref) noexcept
        -> const harken::ContainerProgramViewV3* {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) {
            return world.ResolveContainer(
                ref.stableId, ref.expectedProgramSemanticFingerprint).programView;
        } else {
            return FindVariableControlNestedContainer(world, ref);
        }
    };
    const auto loopLimitFor = [&](VnObjectId stableId) noexcept {
        return ReadPlayableLoopCount(world, stableId);
    };
    const auto prepareNestedVariableControl =
        [&](const harken::PlayableInstanceHandle owner,
            const harken::ContainerProgramViewV3* nestedProgram,
            harken::BankVersionToken ownBank = {}) noexcept {
            return PrepareNestedVariableControlInitialResources(engine, *scratch, row, owner,
                nestedProgram, VariableControlWorldGeneration(world, packLease), bank, ownBank);
        };
    for (std::uint32_t policyIndex = 0; policyIndex < scratch->frontierPolicyCount; ++policyIndex) {
        auto& node = scratch->storage.frontierPolicies[policyIndex];
        std::uint32_t tokenIndex = UINT32_MAX;
        if (node.parentIndex == UINT32_MAX) {
            for (std::uint32_t childIndex = 0; childIndex < childCount; ++childIndex) {
                const auto ordinal = haveDiscrete && childIndex == 0 ? discrete->childStableOrdinal
                    : continuous[childIndex - static_cast<std::uint32_t>(haveDiscrete)].childStableOrdinal;
                if (ordinal == node.occurrenceOrdinal && node.continuousMember == !(haveDiscrete && childIndex == 0)) {
                    tokenIndex = childIndex; break;
                }
            }
            node.parent = instance;
            node.parentEpoch = preparedRoot.ScheduleEpoch();
        } else {
            if (node.parentIndex >= policyIndex) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::InvalidInput;
                return result;
            }
            const auto& parentNode = scratch->storage.frontierPolicies[node.parentIndex];
            node.parent = parentNode.instance;
            node.parentEpoch = parentNode.instanceEpoch;
            tokenIndex = scratch->variableControlChildCount;
            const auto kind = node.authored.kind == harken::PlayableKindV1::Container ? harken::PlayableKind::Container
                : node.authored.kind == harken::PlayableKindV1::Track ? harken::PlayableKind::Track
                : node.authored.kind == harken::PlayableKindV1::Segment ? harken::PlayableKind::Segment : harken::PlayableKind::Sound;
            if (tokenIndex >= scratch->variableControlChildren.size() ||
                !engine.playableInstances.PrepareAcquire(kind, node.parent, &scratch->variableControlChildren[tokenIndex])) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
            scratch->variableControlChildKinds[tokenIndex] = kind;
            ++scratch->variableControlChildCount;
        }
        if (tokenIndex >= scratch->variableControlChildCount) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::InvalidInput;
            return result;
        }
        node.instance = scratch->variableControlChildren[tokenIndex].Handle();
        node.instanceEpoch = scratch->variableControlChildren[tokenIndex].ScheduleEpoch();
        ObservePreparedContent(engine, scratch->variableControlChildren[tokenIndex],
            MonitorContentFor(world, node.authored));
        if (node.authored.kind != harken::PlayableKindV1::Container) continue;
        const auto* nestedProgram = resolveNested(node.authored);
        if (nestedProgram == nullptr ||
            scratch->variableControlContainerRowCount >= scratch->variableControlContainerRows.size() ||
            !engine.containerPlayback.Prepare(engine.playableInstances, node.instance, node.instanceEpoch,
                nestedProgram->containerStableId, nestedProgram->programSemanticFingerprint,
                static_cast<std::uint8_t>(nestedProgram->mode), loopLimitFor(nestedProgram->containerStableId),
                &scratch->variableControlContainerRows[scratch->variableControlContainerRowCount])) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        ++scratch->variableControlContainerRowCount;
        if (!prepareNestedVariableControl(node.instance, nestedProgram, node.controlBank)) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        const auto nestedIndex = scratch->variableControlNestedFrontierCount++;
        scratch->variableControlNestedParentIndices[nestedIndex] = static_cast<std::uint16_t>(tokenIndex);
        scratch->variableControlNestedPathOrdinals[nestedIndex] = node.occurrenceOrdinal;
        scratch->variableControlNestedModes[nestedIndex] = static_cast<std::uint8_t>(nestedProgram->mode);
        if (node.controlBank.Valid()) {
            auto* service = engine.ResolvePlayableService(scratch->variableControlNestedServices[
                scratch->variableControlNestedVariableControlCount - 1u]);
            if (service == nullptr || !ConfigureNestedVariableControlInitialPolicy(*service, row,
                    *scratch, policyIndex, *nestedProgram, request.emitter, startFrame, provisionalTicket)) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
            BindVariableControlWorldAuthority(engine, *service, world);
        }
    }
    if (!PopulateNestedVariableControlInitialChildren(engine, *scratch, startFrame, resolveNested)) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    for (std::uint32_t leafIndex = 0; leafIndex < memberCount; ++leafIndex) {
        const auto& leaf = leafIndex < discreteCount ? discreteSchedule.leaves[leafIndex]
            : continuousLeaves[leafIndex - discreteCount];
        if (leaf.frontierPolicyIndex == UINT32_MAX) continue;
        const auto& node = scratch->storage.frontierPolicies[leaf.frontierPolicyIndex];
        if (node.authored.kind == harken::PlayableKindV1::Sound) {
            scratch->variableControlLeafHandles[leafIndex] = node.instance;
            scratch->variableControlLeafEpochs[leafIndex] = node.instanceEpoch;
        } else {
            const auto slot = scratch->variableControlLeafChildCount;
            if (slot >= scratch->variableControlLeafChildren.size() ||
                !engine.playableInstances.PrepareAcquire(harken::PlayableKind::Sound, node.instance,
                    &scratch->variableControlLeafChildren[slot])) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
            ObservePreparedContent(engine, scratch->variableControlLeafChildren[slot],
                MonitorContentFor(world, leaf.leaf));
            ++scratch->variableControlLeafChildCount;
            scratch->variableControlLeafHandles[leafIndex] = scratch->variableControlLeafChildren[slot].Handle();
            scratch->variableControlLeafEpochs[leafIndex] = scratch->variableControlLeafChildren[slot].ScheduleEpoch();
        }
    }
    for (std::uint32_t childIndex = 0; childIndex < childCount;
         ++childIndex) {
        if (dynamicScheduleChildren[childIndex] != 0) continue;
        const std::uint32_t selectedOrdinal =
            (haveDiscrete && childIndex == 0)
                ? discrete->childStableOrdinal
                : continuous[childIndex - static_cast<std::uint32_t>(haveDiscrete)]
                      .childStableOrdinal;
        const auto* selectedChild = FindQueueChild(program, selectedOrdinal);
        if (selectedChild == nullptr ||
            selectedChild->playable.kind != harken::PlayableKindV1::Container) {
            continue;
        }
        const bool discreteChild = haveDiscrete && childIndex == 0;
        const std::uint32_t continuousRowIndex =
            childIndex - static_cast<std::uint32_t>(haveDiscrete);
        const std::uint32_t nestedLeafBase = discreteChild
            ? 0u
            : continuousLeafOffsets[continuousRowIndex];
        const std::uint32_t nestedLeafCount = discreteChild
            ? discreteSchedule.leafCount
            : (continuousRowIndex < continuousCount
                   ? continuousLeafCounts[continuousRowIndex]
                   : 0u);
        if (std::any_of(scratch->storage.frontierPolicies.begin(),
                scratch->storage.frontierPolicies.begin() + scratch->frontierPolicyCount,
                [selectedOrdinal, discreteChild](const auto& node) {
                    return node.parentIndex == UINT32_MAX && node.occurrenceOrdinal == selectedOrdinal &&
                        node.continuousMember == !discreteChild;
                }))
            continue;
        if (nestedLeafCount != 1u) {
            scratch->row = &row;
            scratch->variableControl = true;
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::CapabilityUnavailable;
            return result;
        }
        const auto& pathLeaf = discreteChild
            ? discreteSchedule.leaves[0]
            : continuousLeaves[nestedLeafBase];
        if (pathLeaf.selectionCount < 2u ||
            pathLeaf.selectedOrdinals[0] != selectedOrdinal) {
            scratch->row = &row;
            scratch->variableControl = true;
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::CapabilityUnavailable;
            return result;
        }
        auto* currentProgram = resolveNested(selectedChild->playable);
        if (currentProgram == nullptr) {
            scratch->row = &row;
            scratch->variableControl = true;
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::CapabilityUnavailable;
            return result;
        }
        auto parent = scratch->variableControlChildren[childIndex].Handle();
        auto parentEpoch = scratch->variableControlChildren[childIndex].ScheduleEpoch();
        if (scratch->variableControlContainerRowCount >=
                scratch->variableControlContainerRows.size() ||
            !engine.containerPlayback.Prepare(engine.playableInstances, parent, parentEpoch, currentProgram->containerStableId,
                currentProgram->programSemanticFingerprint,
                static_cast<std::uint8_t>(currentProgram->mode),
                loopLimitFor(currentProgram->containerStableId),
                &scratch->variableControlContainerRows[
                    scratch->variableControlContainerRowCount])) {
            scratch->row = &row;
            scratch->variableControl = true;
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        if (!prepareNestedVariableControl(parent, currentProgram)) {
            scratch->row = &row;
            scratch->variableControl = true;
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        ++scratch->variableControlContainerRowCount;
        scratch->variableControlNestedParentIndices[
            scratch->variableControlNestedFrontierCount] =
            static_cast<std::uint16_t>(childIndex);
        scratch->variableControlNestedPathOrdinals[
            scratch->variableControlNestedFrontierCount] = selectedOrdinal;
        scratch->variableControlNestedModes[
            scratch->variableControlNestedFrontierCount] =
            static_cast<std::uint8_t>(currentProgram->mode);
        ++scratch->variableControlNestedFrontierCount;
        for (std::uint32_t pathIndex = 1;
             pathIndex + 1u < pathLeaf.selectionCount; ++pathIndex) {
            const auto* nestedChild = FindQueueChild(
                *currentProgram, pathLeaf.selectedOrdinals[pathIndex]);
            if (nestedChild == nullptr ||
                nestedChild->playable.kind != harken::PlayableKindV1::Container) {
                scratch->row = &row;
                scratch->variableControl = true;
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::CapabilityUnavailable;
                return result;
            }
            currentProgram = resolveNested(nestedChild->playable);
            if (currentProgram == nullptr ||
                scratch->variableControlChildCount >=
                    scratch->variableControlChildren.size() ||
                scratch->variableControlContainerRowCount >=
                    scratch->variableControlContainerRows.size() ||
                !engine.playableInstances.PrepareAcquire(
                    harken::PlayableKind::Container, parent,
                    &scratch->variableControlChildren[
                        scratch->variableControlChildCount])) {
                scratch->row = &row;
                scratch->variableControl = true;
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
            ObservePreparedContent(engine,
                scratch->variableControlChildren[scratch->variableControlChildCount],
                MonitorContentFor(world, nestedChild->playable));
            scratch->variableControlChildKinds[
                scratch->variableControlChildCount] =
                harken::PlayableKind::Container;
            parent = scratch->variableControlChildren[
                         scratch->variableControlChildCount]
                         .Handle();
            parentEpoch = scratch->variableControlChildren[
                              scratch->variableControlChildCount]
                              .ScheduleEpoch();
            ++scratch->variableControlChildCount;
            if (!engine.containerPlayback.Prepare(engine.playableInstances, parent, parentEpoch, currentProgram->containerStableId,
                    currentProgram->programSemanticFingerprint,
                    static_cast<std::uint8_t>(currentProgram->mode),
                    loopLimitFor(currentProgram->containerStableId),
                    &scratch->variableControlContainerRows[
                        scratch->variableControlContainerRowCount])) {
                scratch->row = &row;
                scratch->variableControl = true;
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
            if (!prepareNestedVariableControl(parent, currentProgram)) {
                scratch->row = &row;
                scratch->variableControl = true;
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
            ++scratch->variableControlContainerRowCount;
            scratch->variableControlNestedParentIndices[
                scratch->variableControlNestedFrontierCount] =
                static_cast<std::uint16_t>(
                    scratch->variableControlChildCount - 1u);
            scratch->variableControlNestedPathOrdinals[
                scratch->variableControlNestedFrontierCount] =
                pathLeaf.selectedOrdinals[pathIndex];
            scratch->variableControlNestedModes[
                scratch->variableControlNestedFrontierCount] =
                static_cast<std::uint8_t>(currentProgram->mode);
            ++scratch->variableControlNestedFrontierCount;
        }
        const auto* finalChild = FindQueueChild(
            *currentProgram,
            pathLeaf.selectedOrdinals[pathLeaf.selectionCount - 1u]);
        if (finalChild == nullptr) {
            scratch->row = &row;
            scratch->variableControl = true;
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::CapabilityUnavailable;
            return result;
        }
        harken::PlayableKind finalKind =
            finalChild->playable.kind == harken::PlayableKindV1::Track
                ? harken::PlayableKind::Track
                : finalChild->playable.kind == harken::PlayableKindV1::Segment
                      ? harken::PlayableKind::Segment
                      : harken::PlayableKind::Sound;
        if (scratch->variableControlChildCount >=
                scratch->variableControlChildren.size() ||
            !engine.playableInstances.PrepareAcquire(
                finalKind, parent,
                &scratch->variableControlChildren[
                    scratch->variableControlChildCount])) {
            scratch->row = &row;
            scratch->variableControl = true;
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        ObservePreparedContent(engine,
            scratch->variableControlChildren[scratch->variableControlChildCount],
            MonitorContentFor(world, finalChild->playable));
        scratch->variableControlChildKinds[
            scratch->variableControlChildCount] = finalKind;
        const auto finalInstance = scratch->variableControlChildren[
            scratch->variableControlChildCount].Handle();
        ++scratch->variableControlChildCount;
        if (finalKind == harken::PlayableKind::Track ||
            finalKind == harken::PlayableKind::Segment) {
            if (scratch->variableControlLeafChildCount >=
                    scratch->variableControlLeafChildren.size() ||
                !engine.playableInstances.PrepareAcquire(
                    harken::PlayableKind::Sound, finalInstance,
                    &scratch->variableControlLeafChildren[
                        scratch->variableControlLeafChildCount])) {
                scratch->row = &row;
                scratch->variableControl = true;
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
            const std::uint32_t preparedLeaf =
                scratch->variableControlLeafChildCount++;
            ObservePreparedContent(engine, scratch->variableControlLeafChildren[preparedLeaf],
                MonitorContentFor(world, pathLeaf.leaf));
            scratch->variableControlLeafHandles[nestedLeafBase] =
                scratch->variableControlLeafChildren[preparedLeaf].Handle();
            scratch->variableControlLeafEpochs[nestedLeafBase] =
                scratch->variableControlLeafChildren[preparedLeaf]
                    .ScheduleEpoch();
        } else {
            scratch->variableControlLeafHandles[nestedLeafBase] = finalInstance;
            scratch->variableControlLeafEpochs[nestedLeafBase] =
                scratch->variableControlChildren[
                    scratch->variableControlChildCount - 1u]
                    .ScheduleEpoch();
        }
    }
    for (std::uint32_t leafIndex = 0; leafIndex < memberCount;
         ++leafIndex) {
        const std::uint32_t childIndex = leafChildIndices[leafIndex];
        const harken::PlayableInstanceHandle selectedChild =
            scratch->variableControlChildren[childIndex].Handle();
        const harken::PlayableKind selectedKind =
            scratch->variableControlChildKinds[childIndex];
        if (scratch->variableControlLeafHandles[leafIndex] != 0) {
            continue;
        }
        if (selectedKind != harken::PlayableKind::Track &&
            selectedKind != harken::PlayableKind::Segment) {
            scratch->variableControlLeafHandles[leafIndex] = selectedChild;
            scratch->variableControlLeafEpochs[leafIndex] =
                scratch->variableControlChildren[childIndex].ScheduleEpoch();
            continue;
        }
        if (scratch->variableControlLeafChildCount >=
            scratch->variableControlLeafChildren.size() ||
            !engine.playableInstances.PrepareAcquire(
                harken::PlayableKind::Sound, selectedChild,
                &scratch->variableControlLeafChildren[
                    scratch->variableControlLeafChildCount])) {
            scratch->row = &row;
            scratch->variableControl = true;
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        const std::uint32_t preparedLeaf =
            scratch->variableControlLeafChildCount++;
        const auto& leaf = leafIndex < discreteCount ? discreteSchedule.leaves[leafIndex]
            : continuousLeaves[leafIndex - discreteCount];
        ObservePreparedContent(engine, scratch->variableControlLeafChildren[preparedLeaf],
            MonitorContentFor(world, leaf.leaf));
        scratch->variableControlLeafHandles[leafIndex] =
            scratch->variableControlLeafChildren[preparedLeaf].Handle();
        scratch->variableControlLeafEpochs[leafIndex] =
            scratch->variableControlLeafChildren[preparedLeaf].ScheduleEpoch();
    }
    const PlayableStorageBases bases =
        StorageBasesForRow(engine, row);
    const std::size_t base = bases.member;
    if (base > UINT32_MAX ||
        base + engine.playableStorage.memberStride >
            engine.PlayableMemberCount()) {
        for (std::uint32_t index = scratch->variableControlChildCount;
             index-- > 0;) {
            (void)engine.playableInstances.CancelPrepared(
                &scratch->variableControlChildren[index]);
        }
        scratch->variableControlChildCount = 0;
        (void)cancelPreparedRoot();
        if (ResetPlayableStartRow(engine, row) !=
            PlayableStartResetResult::Released) {
            scratch->row = &row;
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            result.status = harken::PlayableStartStatus::RuntimeRecreateRequired;
            return result;
        }
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }

    if (engine.forceActionVariableControlBeforeMemberFailureForTest &&
        (scratch->variableControlNestedVariableControlCount != 0 ||
         scratch->storage.deferredContainerOwner.active)) {
        engine.forceActionVariableControlBeforeMemberFailureForTest = false;
        scratch->row = &row;
        scratch->variableControl = true;
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        result.status = harken::PlayableStartStatus::RuntimeRecreateRequired;
        return result;
    }
    if (!engine.PrepareVariableControlOwners(row, scratch->variableControlNestedVariableControlCount,
            scratch->variableControlContainerRowCount)) {
        scratch->row = &row;
        scratch->variableControl = true;
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::Backpressure;
        return result;
    }
    row.actionPrepared = true;
    row.rootInstance = instance;
    scratch->authorityOwnerContext.service = &row;
    if (schedule == nullptr && scratch->variableControlNested &&
        scratch->variableControlOuterRoot.Valid()) {
        row.Invocation().variableControlOuterRootInstance =
            scratch->variableControlOuterRoot.Handle();
        row.Invocation().variableControlOuterRootEpoch =
            scratch->variableControlOuterRoot.ScheduleEpoch();
    }
    row.Invocation().playbackRequest = request.playbackRequest;
    row.Invocation().emitterOrigin = request.emitterOrigin;
    row.Invocation().invocationEmitter = request.emitter;
    row.ticket = provisionalTicket;
    row.Invocation().worldGeneration = VariableControlWorldGeneration(world, packLease);
    row.Invocation().projectId = PlayableWorldProjectId(world);
    row.root = request.root;
    if (discreteCount != 0) {
        row.leaf = discreteSchedule.leaves[0].leaf;
    }
    row.scheduleStorageBase = static_cast<std::uint32_t>(base);
    row.scheduleLeafCount = memberCount;
    row.pendingFutureCount = memberCount;
    row.startFrame = startFrame;
    row.variableControlDiscreteMemberCount = discreteCount;
    row.variableControlInitialDiscreteMemberCount = 0;
    row.variableControlChildCount = childCount;
    row.variableControlNestedChildCount = scratch->variableControlChildCount;
    if (scratch->variableControlNestedQueueSuccessor.Valid()) {
        row.variableControlNestedQueueSuccessorInstance =
            scratch->variableControlNestedQueueSuccessor.Handle();
        row.variableControlNestedQueueSuccessorEpoch =
            scratch->variableControlNestedQueueSuccessor.ScheduleEpoch();
        row.variableControlNestedQueueSuccessorOrdinal =
            scratch->variableControlNestedQueueSuccessorOrdinal;
    }
    for (std::uint32_t index = 0; index < childCount; ++index) {
        row.variableControlChildInstances[index] =
            scratch->variableControlChildren[index].Handle();
        row.variableControlChildKinds[index] =
            scratch->variableControlChildKinds[index];
        row.variableControlChildEpochs[index] =
            scratch->variableControlChildren[index].ScheduleEpoch();
    }
    for (std::uint32_t index = childCount;
         index < scratch->variableControlChildCount; ++index) {
        if (index >= row.variableControlChildInstances.size()) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        row.variableControlChildInstances[index] =
            scratch->variableControlChildren[index].Handle();
        row.variableControlChildKinds[index] =
            scratch->variableControlChildKinds[index];
        row.variableControlChildEpochs[index] =
            scratch->variableControlChildren[index].ScheduleEpoch();
    }
    row.variableControlNestedContainerCount =
        scratch->variableControlContainerRowCount;
    for (std::uint32_t index = 0;
         index < scratch->variableControlContainerRowCount; ++index) {
        row.variableControlContainers[index].handle =
            scratch->variableControlContainerRows[index].Instance();
        row.variableControlContainers[index].epoch = 0;
        for (std::uint32_t childIndex = 0;
             childIndex < scratch->variableControlChildCount; ++childIndex) {
            if (scratch->variableControlChildren[childIndex].Handle() ==
                row.variableControlContainers[index].handle) {
                row.variableControlContainers[index].epoch =
                    scratch->variableControlChildren[childIndex].ScheduleEpoch();
                break;
            }
        }
    }
    for (std::uint32_t index = 0; index < memberCount; ++index) {
        row.variableControlLeafInstances[index] =
            scratch->variableControlLeafHandles[index];
        row.variableControlLeafEpochs[index] =
            scratch->variableControlLeafEpochs[index];
    }
    row.variableControlDiscreteCurrentChildOrdinal = haveDiscrete
        ? discrete->childStableOrdinal
        : 0;
    row.variableControlContinuousMemberOffset =
        engine.config.maxKnownScheduleLeaves;
    row.variableControlDiscreteTransitionOffset =
        row.variableControlContinuousMemberOffset +
        engine.config.maxVariableControlLiveRows;
    row.variableControlContinuousMemberCount = continuousLeafCount;
    row.variableControlInitialContinuousMemberCount = 0;
    row.variableControlIndependentFrontier = true;
    BindVariableControlWorldAuthority(engine, row, world);
    row.variableControlEmitter = request.emitter;
    row.variableControlDiscreteNextEvaluationFrame =
        discreteSidePresent && program.discreteTiming == 1
        ? startFrame + program.evaluationPeriodFrames
        : 0;
    row.VariablePayload().variableControlNextEvaluationFrame = continuousSidePresent && program.continuousAxisCount != 0 && program.continuousTiming == 1
        ? startFrame + program.evaluationPeriodFrames
        : 0;
    row.variableControlDiscreteSilent =
        discreteSidePresent && !haveDiscrete;
    row.runtimeProgram = {};
    row.schedule.ownerInstance = instance;
    row.schedule.ownerInstanceScheduleEpoch = preparedRoot.ScheduleEpoch();
    row.schedule.transactionId = provisionalTicket;
    row.schedule.entryAnchorFrame = startFrame;
    row.schedule.events = nullptr;
    row.schedule.eventCount = 0;
    row.schedule.runtimeProgram = {};

    if (schedule != nullptr && scratch->selectionPlayCount != 0 && scratch->selectionPlays[0].Valid())
        row.selectionSeedProbe = engine.selectionMemory.PreparedPlaySeedProbe(scratch->selectionPlays[0]);
    scratch->row = &row;
    scratch->variableControl = true;
    row.containerLoopAuthorityKind = packLease != nullptr
        ? harken::PlayableExecutionAuthorityKind::Pack : harken::PlayableExecutionAuthorityKind::CurrentWorld;
    if constexpr (!std::is_same_v<WorldView, harken::PackPlaybackView>) row.ContainerLoopWorld() = world;
    if (!engine.PrepareVariableControlMemberWeights(row, continuousLeafCount) ||
        !engine.PrepareVariableControlChildWeights(row, continuousCount)) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    if (!PrepareVariableControlOuterFrontier(engine, world, request, *scratch, row, provisionalTicket,
            schedule == nullptr ? nullptr : schedule->parent)) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    if (schedule != nullptr && schedule->child != nullptr) {
        auto* boundary = &row;
        std::uint32_t depth = 0;
        while (engine.ResolvePlayableService(boundary->parentService) != schedule->parent) {
            if (++depth > harken::kSelectionPathNodeCapacity ||
                (boundary = engine.ResolvePlayableService(boundary->parentService)) == nullptr) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::InvalidInput;
                return result;
            }
        }
        boundary->parentChildOrdinal = schedule->parentChildOrdinal;
        schedule->child->service = PlayableServiceReference(*boundary);
    }
    if (sharedNestedPaths) {
        for (std::uint32_t index = 0; index < memberCount; ++index) {
            const auto& pathLeaf = index < discreteCount ? discreteSchedule.leaves[index]
                : continuousLeaves[index - discreteCount];
            if (pathLeaf.selectionCount <= 1u) continue;
            const auto* selected = FindQueueChild(program, pathLeaf.selectedOrdinals[0]);
            if (selected == nullptr) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::InvalidInput;
                return result;
            }
            if (selected->playable.kind != harken::PlayableKindV1::Container) continue;
            if (!PrepareVariableControlChildFrontier(engine, world, request, program, *scratch, row,
                    pathLeaf, scratch->variableControlLeafHandles[index], provisionalTicket, startFrame)) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
        }
        for (std::uint32_t policyIndex = 0; policyIndex < scratch->frontierPolicyCount; ++policyIndex) {
            const auto& node = scratch->storage.frontierPolicies[policyIndex];
            if (node.parentIndex == UINT32_MAX ||
                (node.authored.kind != harken::PlayableKindV1::Track && node.authored.kind != harken::PlayableKindV1::Segment)) continue;
            bool hasPhysicalMembers = false;
            for (std::uint32_t index = 0; index < memberCount; ++index) {
                const auto& leaf = index < discreteCount ? discreteSchedule.leaves[index]
                    : continuousLeaves[index - discreteCount];
                hasPhysicalMembers = hasPhysicalMembers || leaf.frontierPolicyIndex == policyIndex;
            }
            if (hasPhysicalMembers) continue;
            MaterializedScheduleLeaf path{};
            path.leaf = node.authored;
            path.selectionCount = node.depth;
            path.frontierPolicyIndex = policyIndex;
            auto cursor = policyIndex;
            for (std::uint32_t depth = node.depth; depth != 0; --depth) {
                if (cursor >= scratch->frontierPolicyCount) {
                    (void)CancelPreparedVariableControlInitial(engine, scratch);
                    result.status = harken::PlayableStartStatus::InvalidInput;
                    return result;
                }
                const auto& ancestor = scratch->storage.frontierPolicies[cursor];
                path.selectedOrdinals[depth - 1u] = ancestor.occurrenceOrdinal;
                cursor = ancestor.parentIndex;
            }
            if (!PrepareVariableControlChildFrontier(engine, world, request, program, *scratch, row,
                    path, node.instance, provisionalTicket, startFrame)) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
        }
    }

    harken::VariableControlInstanceCreateRequest create{};
    create.world = row.Invocation().worldGeneration;
    create.rootInstance = instance;
    create.containerStableId = program.containerStableId;
    create.programSemanticFingerprint = program.programSemanticFingerprint;
    if (engine.PrepareVariableControlInstance(row, create, &scratch->variableControlInstance) !=
        harken::VariableControlInstanceStatus::Ok) {
        scratch->row = &row;
        scratch->variableControl = true;
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    row.variableControlInstance = scratch->variableControlInstance.Token();
    row.variableControlAcceptedEpoch = preparedRoot.ScheduleEpoch();
    scratch->continuationTransportEpoch = engine.timelinePool.Epoch();
    const auto prepareDecision = [&](
        harken::PreparedDecisionReservation* preparedDecision,
        harken::DecisionToken* outDecision,
        harken::LogicCommitSequence* outTicket) noexcept {
        harken::DecisionReserveRequest decision{};
        decision.world = row.Invocation().worldGeneration;
        decision.transport = scratch->continuationTransportEpoch;
        decision.expectedContinuationGeneration =
            preparedRoot.ScheduleEpoch();
        decision.sliceCount = 1;
        if (!engine.PrepareOriginalDecisionReservation(decision, preparedDecision)) {
            return false;
        }
        *outDecision = preparedDecision->Token();
        *outTicket = provisionalTicket;
        return true;
    };
    if (discreteSidePresent) {
        const bool prepared = haveDiscrete
            ? prepareDecision(
                  &scratch->variableControlDiscreteDecision,
                  &row.variableControlDiscreteDecision,
                  &row.variableControlDiscreteTicket) &&
                  engine.variableControlInstances.PrepareSide(
                      scratch->variableControlInstance,
                      harken::VariableControlSide::Discrete,
                      row.variableControlDiscreteDecision, bank) ==
                      harken::VariableControlInstanceStatus::Ok
            : engine.variableControlInstances.CommitSilentSide(
                  scratch->variableControlInstance,
                  harken::VariableControlSide::Discrete, bank) ==
                  harken::VariableControlInstanceStatus::Ok;
        if (!prepared) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
    }
    row.variableControlDiscreteBank = discreteSidePresent
        ? bank
        : harken::BankVersionToken{};
    if (continuousSidePresent) {
        const bool prepared = continuousCount != 0
            ? prepareDecision(
                  &scratch->variableControlContinuousDecision,
                  &row.variableControlContinuousDecision,
                  &row.variableControlContinuousTicket) &&
                  engine.variableControlInstances.PrepareSide(
                      scratch->variableControlInstance,
                      harken::VariableControlSide::Continuous,
                      row.variableControlContinuousDecision, bank) ==
                      harken::VariableControlInstanceStatus::Ok
            : engine.variableControlInstances.CommitSilentSide(
                  scratch->variableControlInstance,
                  harken::VariableControlSide::Continuous, bank) ==
                  harken::VariableControlInstanceStatus::Ok;
        if (!prepared) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
    }
    row.variableControlContinuousBank = continuousSidePresent
        ? bank
        : harken::BankVersionToken{};

    for (std::uint32_t index = 0; index < continuousCount; ++index) {
        if (!AddVariableControlChildWeight(row, continuous[index].childStableOrdinal,
                continuous[index].weight, program, startFrame, bank)) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
    }

    if (schedulePreparation != nullptr && !laneEntry &&
        std::any_of(dynamicScheduleChildren.begin(), dynamicScheduleChildren.begin() + childCount,
            [](std::uint8_t value) noexcept { return value != 0; }) &&
        !PrepareVariableInitialNativeForest(*schedulePreparation, *scratch)) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::InvalidInput;
        return result;
    }
    if (schedulePreparation != nullptr &&
        !PrepareVariableScheduleBranches(*schedulePreparation, *scratch, program,
            {dynamicScheduleChildren.data(), childCount},
            {dynamicScheduleOrdinals.data(), childCount}, startFrame, initialEndFrame,
            initialVariableOrder, haveDiscrete)) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::Backpressure;
        return result;
    }

    const harken::PackPlaybackView* preparingBindingPack = nullptr;
    if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) preparingBindingPack = &world;
    struct InitialArmCounts {
        harken::EnginePlayableServiceRow* owner = nullptr;
        std::uint32_t discrete = 0;
        std::uint32_t continuous = 0;
    };
    std::array<InitialArmCounts, harken::kMaxActionVariableControlOwnerTokens + 1u> initialArmCounts{};
    initialArmCounts[0].owner = &row;
    initialArmCounts[0].discrete = row.variableControlInitialDiscreteMemberCount;
    initialArmCounts[0].continuous = row.variableControlInitialContinuousMemberCount;
    std::uint32_t initialOwnerCount = 1;
    std::uint32_t relationCount = memberCount;
    for (std::uint32_t index = 0; index < memberCount; ++index) {
        const auto& leaf = index < discreteCount ? discreteSchedule.leaves[index]
            : continuousLeaves[index - discreteCount];
        PreparedVariableControlLeafBinding binding{};
        auto* resource = ResolvePreparedResourceService(engine, row,
            row.variableControlLeafInstances[index], scratch->variableControlChildren,
            scratch->variableControlLeafChildren, std::array{preparedRoot});
        if (resource == nullptr || !ResolveVariableControlLeafBinding(engine, scratch->storage.frontierPolicies,
                scratch->frontierPolicyCount, leaf.frontierPolicyIndex, startFrame, &binding, preparingBindingPack)) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        if (binding.memberCount != 0 && binding.members[0].owner != &row) ++relationCount;
        if (resource->queueMode || IsOrdinaryContainerStart(*resource)) ++relationCount;
        auto* owner = binding.memberCount == 0 ? &row : binding.members[0].owner;
        const bool discreteArm = binding.memberCount == 0 ? index < discreteCount : binding.members[0].discrete;
        auto counts = std::find_if(initialArmCounts.begin(), initialArmCounts.begin() + initialOwnerCount,
            [&](const auto& candidate) { return candidate.owner == owner; });
        if (counts == initialArmCounts.begin() + initialOwnerCount) {
            if (initialOwnerCount == initialArmCounts.size()) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
            counts = initialArmCounts.begin() + initialOwnerCount++;
            counts->owner = owner;
        }
        if (discreteArm) ++counts->discrete;
        else ++counts->continuous;
    }
    for (std::uint32_t index = 0; index < initialOwnerCount; ++index) {
        const auto& counts = initialArmCounts[index];
        if (!engine.PrepareVariableControlInitialArms(*counts.owner, counts.discrete + counts.continuous)) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Backpressure;
            return result;
        }
        counts.owner->variableControlInitialArms.continuousOffset = counts.discrete;
    }
    if (!CollectVariableScheduleInitialArms(engine, *scratch)) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::InvalidInput;
        return result;
    }
    harken::StableStoragePreparation relationBacking;
    if (!engine.PrepareMemberRelationWrite(relationCount, &relationBacking)) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::Backpressure;
        return result;
    }
    auto installFailure = harken::PlayableStartStatus::Capacity;
    std::uint32_t installedCount = 0;
    {
    const auto relationUse = relationBacking.Use();
    for (; installedCount < memberCount; ++installedCount) {
        const bool discreteMember = installedCount < discreteCount;
        auto* controlOwner = &row;
        bool controlDiscrete = discreteMember;
        std::uint32_t controlOrdinal = discreteMember ? discrete->childStableOrdinal
            : continuous[leafChildIndices[installedCount] - static_cast<std::uint32_t>(haveDiscrete)].childStableOrdinal;
        std::array<harken::VariableWeightControlBinding, harken::kSelectionPathNodeCapacity> inheritedWeights{};
        std::uint32_t inheritedWeightCount = 0;
        const auto& materializedLeaf = discreteMember ? discreteSchedule.leaves[installedCount]
            : continuousLeaves[installedCount - discreteCount];
        harken::WeightSegmentV1 variableWeight{};
        if (!discreteMember) {
            const auto& selected = continuous[leafChildIndices[installedCount] -
                static_cast<std::uint32_t>(haveDiscrete)];
            variableWeight.startWeight = program.envelopeFrames != 0 ? 0.0f : selected.weight;
            variableWeight.endWeight = selected.weight;
            variableWeight.startFrame = startFrame;
            variableWeight.endFrame = startFrame + initialEnvelopeFrames;
            variableWeight.segmentGeneration = 1;
            variableWeight.decision = row.variableControlContinuousDecision;
            variableWeight.bank = bank;
        }
        auto* captured = &scratch->voiceStarts.Captures()[installedCount];
        const auto capturedInput = captured->voice.Input();
        if (row.variableControlIndependentFrontier) {
            PreparedVariableControlLeafBinding binding{};
            if (!ResolveVariableControlLeafBinding(engine, scratch->storage.frontierPolicies,
                    scratch->frontierPolicyCount, materializedLeaf.frontierPolicyIndex, startFrame, &binding,
                    preparingBindingPack)) break;
            if (binding.memberCount != 0) {
                controlOwner = binding.members[0].owner;
                controlDiscrete = binding.members[0].discrete;
                controlOrdinal = binding.members[0].ordinal;
            }
            inheritedWeights = binding.weights;
            inheritedWeightCount = binding.weightCount;
            if (!discreteMember) {
                if (inheritedWeightCount >= inheritedWeights.size()) break;
                auto& binding = inheritedWeights[inheritedWeightCount++];
                binding.owner = {row.ownerInstance, row.ownerEpoch, 1};
                binding.segment = variableWeight;
            }
        }
        if (schedulePreparation != nullptr) {
            const auto* branch = &row;
            std::size_t depth = 0;
            bool validAncestors = true;
            while (branch->parentService.Valid()) {
                if (++depth > engine.playableServices.size()) { validAncestors = false; break; }
                const auto* ancestor = engine.ResolvePlayableService(branch->parentService);
                if (ancestor == nullptr) { validAncestors = false; break; }
                harken::WeightSegmentV1 ancestorWeight{};
                if (CaptureVariableBranchWeight(*ancestor, *branch, &ancestorWeight)) {
                    if (inheritedWeightCount >= inheritedWeights.size()) { validAncestors = false; break; }
                    inheritedWeights[inheritedWeightCount++] =
                        {{ancestor->ownerInstance, ancestor->ownerEpoch, 1}, ancestorWeight};
                }
                branch = ancestor;
            }
            if (!validAncestors) break;
        }
        if (controlOwner != &row && !controlDiscrete &&
            !engine.PrepareVariableControlMemberWeights(*controlOwner,
                controlOwner->variableControlContinuousMemberCount + 1u)) break;
        const harken::DecisionToken parent = controlDiscrete
            ? controlOwner->variableControlDiscreteDecision : controlOwner->variableControlContinuousDecision;
        const auto controlBases = StorageBasesForRow(engine, *controlOwner);
        const std::uint16_t memberIndex = row.variableControlIndependentFrontier
            ? static_cast<std::uint16_t>(controlDiscrete ? controlOwner->variableControlInitialDiscreteMemberCount
                                                       : controlOwner->variableControlInitialContinuousMemberCount)
            : discreteMember ? static_cast<std::uint16_t>(installedCount)
                             : static_cast<std::uint16_t>(installedCount - discreteCount);
        const auto& source = materializedLeaf;
        const std::uint32_t childIndex = leafChildIndices[installedCount];
        const harken::PlayableInstanceHandle childInstance =
            row.variableControlLeafInstances[installedCount];
        const std::size_t logicalOffset = discreteMember
            ? installedCount
            : row.variableControlContinuousMemberOffset + installedCount - discreteCount;
        const std::size_t logicalSlot = base + logicalOffset;
        auto* resourceService = ResolvePreparedResourceService(engine, row, childInstance,
            scratch->variableControlChildren, scratch->variableControlLeafChildren,
            std::array{preparedRoot});
        std::size_t slot = 0;
        if (resourceService == nullptr || !PreparePlayableMemberStorage(engine, *resourceService,
                logicalSlot, childInstance, row.variableControlLeafEpochs[installedCount], &slot)) break;
        engine.SetPlayableMemberOrdinal(logicalSlot, capturedInput.facts->target.occurrenceOrdinal);
        const auto resourceBases = StorageBasesForRow(engine, *resourceService);
        const auto resourceOffset = slot - resourceBases.member;
        if (resourceOffset >= engine.playableStorage.initialProgramStride) break;
        auto* memberProgram = engine.AcquireMemberProgram(*resourceService,
            engine.ReadPlayableMemberReference(logicalSlot));
        if (memberProgram == nullptr) break;
        harken::PlayableProgramKey queueCompletionProgram{};
        const harken::OccurrenceToken* queueProgressOccurrence = nullptr;
        const harken::PlayableProgramKey* queueCompletionProgramPtr = nullptr;
        if (resourceService->queueMode && installedCount == 0 &&
            resourceService->QueuePayload().queueCurrentOccurrence.generation != 0) {
            queueCompletionProgram.kind = harken::PlayableKindV1::Sound;
            queueCompletionProgram.stableId = source.leaf.stableId;
            queueCompletionProgram.world = row.Invocation().worldGeneration;
            queueCompletionProgram.runtimeSemanticFingerprint =
                source.leaf.expectedProgramSemanticFingerprint;
            queueProgressOccurrence = &resourceService->QueuePayload().queueCurrentOccurrence;
            queueCompletionProgramPtr = &queueCompletionProgram;
        }
        const std::uint64_t leafStartFrame = startFrame + source.startOffsetFrames;
        // Preserve the original leaf onset when the fresh read cut is already later.
        if (laneEntry && initialVariableCut != nullptr && initialVariableCut->Valid() &&
            initialVariableOrder.frame > leafStartFrame) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Backpressure;
            return result;
        }
        harken::ParentAudioGroupRef nativeAdmission{parent};
        std::uint16_t nativeMember = memberIndex;
        bool queueAdmission = false;
        if (resourceService == nullptr || !ResolveInitialSourceAdmission(engine, *scratch,
                *resourceService, &nativeAdmission, &nativeMember, &queueAdmission)) break;
        const bool privateNativeSource = InitialNativePlacementOwner(engine, *scratch) != nullptr ||
            ScheduleSourceNativeForestOwner(engine, *scratch) != nullptr;
        const TimelineVoiceInstallResult installed =
            InstallTimelineVoiceStart(
                engine, capturedInput, childInstance, leafStartFrame, instance, row.rootInstance,
                queueProgressOccurrence, queueCompletionProgramPtr,
                nativeAdmission,
                nativeMember,
                !discreteMember && !row.variableControlIndependentFrontier ? &variableWeight : nullptr,
                &scratch->voiceStarts[installedCount], nullptr,
                resourceService, nullptr, laneEntry || privateNativeSource,
                privateNativeSource, false, false,
                initialVariableCut, initialVariableOrder, true,
                laneEntry
                    ? schedule != nullptr && leafStartFrame >= initialVariableOrder.frame
                        ? leafStartFrame - initialVariableOrder.frame
                        : source.startOffsetFrames
                    : 0u,
                nullptr, TimelineVoiceInstallPublication::Default, nullptr, privateScheduleOwner, nullptr,
                privateNativeSource ? scratch : nullptr);
        if (installed.status != VN_OK) {
            if (installed.status == VN_BACKPRESSURE)
                installFailure = harken::PlayableStartStatus::Backpressure;
            break;
        }
        scratch->voiceStartCount = installedCount + 1u;
        if (inheritedWeightCount != 0 &&
            !engine.voices.PrepareVariableWeightControls(installed.renderHandle,
                inheritedWeights.data(), inheritedWeightCount)) break;
        captured->Stage(engine.MutablePlayableMember(slot).voice);
        engine.MutablePlayableMember(slot).leaf = source.leaf;
        engine.MutablePlayableMember(slot).arm = installed.armToken;
        engine.MutablePlayableMember(slot).release = installed.releaseObserver;
        engine.SetPlayableMemberCompletion(slot,
            {childInstance, row.variableControlLeafEpochs[installedCount], installed.sourceTerminal});
        engine.MutablePlayableMember(slot).monitorSelection = installed.monitorSelection;
        engine.MutablePlayableMember(slot).dynamic = 0;
        if (!queueAdmission) {
            if (controlDiscrete) {
                controlOwner->variableControlInitialArms.Discrete()[memberIndex] = installed.armToken;
            } else {
                controlOwner->variableControlInitialArms.Continuous()[memberIndex] = installed.armToken;
            }
            if (row.variableControlIndependentFrontier) {
                if (controlDiscrete) ++controlOwner->variableControlInitialDiscreteMemberCount;
                else ++controlOwner->variableControlInitialContinuousMemberCount;
            }
        }
        if (controlOwner != &row) {
            const auto offset = controlDiscrete ? controlOwner->variableControlDiscreteMemberCount++
                : controlOwner->variableControlContinuousMemberOffset + controlOwner->variableControlContinuousMemberCount++;
            if (!engine.SetPlayableMemberReference(controlBases.member + offset,
                    engine.ReadPlayableMemberReference(logicalSlot))) break;
            engine.SetPlayableMemberOrdinal(controlBases.member + offset, controlOrdinal);
            if (!controlDiscrete && inheritedWeightCount != 0)
                controlOwner->VariablePayload().variableControlMemberWeights[controlOwner->variableControlContinuousMemberCount - 1u] =
                    inheritedWeights[0].segment;
            const auto leafSlot = controlOwner->scheduleLeafCount++;
            controlOwner->variableControlLeafInstances[leafSlot] = childInstance;
            controlOwner->variableControlLeafEpochs[leafSlot] = row.variableControlLeafEpochs[installedCount];
            ++controlOwner->pendingFutureCount;
            if (leafSlot == 0) {
                controlOwner->leaf = source.leaf;
                controlOwner->arm = installed.armToken;
                controlOwner->renderHandle = installed.renderHandle;
            }
        }
        engine.MutablePlayableMember(slot).render =
            installed.renderHandle;
        engine.MutablePlayableMember(slot).startFrame = leafStartFrame;
        if (!discreteMember)
            row.VariablePayload().variableControlMemberWeights[installedCount - discreteCount] = variableWeight;
        harken::TimelineEventPayload& payload =
            memberProgram->payloads[0];
        payload = {};
        payload.kind = harken::TimelineEventKind::Start;
        payload.target = capturedInput.facts->target;
        payload.reserved = harken::kTimelineEventTransientStartArm;
        harken::EventTemplate& event =
            memberProgram->events[0];
        event = {};
        event.logicCommitSequence = discreteMember
            ? row.variableControlDiscreteTicket
            : row.variableControlContinuousTicket;
        if (const auto* sourceRoot = ScheduleSourceNativeForestOwner(engine, *scratch))
            event.executionOrdinal = sourceRoot->continuationOrder.executionOrdinal;
        event.eventIndex = installedCount;
        event.transactionOrdinal = installedCount;
        event.subeventPhase = 20;
        event.frameOffsetFromEntry =
            static_cast<std::int64_t>(source.startOffsetFrames);
        event.payload = 0;
        event.armToken = installed.armToken;
        harken::TimelineProgramView& runtime =
            memberProgram->runtime;
        runtime = {};
        runtime.readFence = &memberProgram->readFence;
        runtime.generation = childInstance;
        runtime.payloads = &payload;
        runtime.payloadCount = 1;
        harken::ProgramView& schedule =
            memberProgram->schedule;
        schedule = {};
        schedule.ownerInstance = childInstance;
        schedule.ownerInstanceScheduleEpoch =
            row.variableControlLeafEpochs[installedCount];
        schedule.transactionId = event.logicCommitSequence;
        schedule.entryAnchorFrame = startFrame;
        schedule.events = &event;
        schedule.eventCount = 1;
        schedule.runtimeProgram = {childInstance, &runtime};
        schedule.armToken = installed.armToken;
        if (resourceService->queueMode || IsOrdinaryContainerStart(*resourceService)) {
            const auto member = resourceService->scheduleLeafCount;
            if (member >= engine.playableStorage.memberStride) break;
            if (member == 0) {
                resourceService->leaf = source.leaf;
                resourceService->arm = installed.armToken;
                resourceService->renderHandle = installed.renderHandle;
                resourceService->releaseObserver = installed.releaseObserver;
                resourceService->schedule = schedule;
            }
            ++resourceService->scheduleLeafCount;
            ++resourceService->pendingFutureCount;
            resourceService->ticket = provisionalTicket;
            if (!engine.SetPlayableMemberReference(resourceBases.member + member,
                    engine.ReadPlayableMemberReference(logicalSlot))) break;
        }
    }
    }
    if (installedCount != memberCount) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = installFailure;
        return result;
    }
    if (!BindVariableScheduleMembers(engine, *scratch)) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::Backpressure;
        return result;
    }
    const auto reserveControlArms = [&](harken::EnginePlayableServiceRow& control) {
        return (!control.variableControlDiscreteDecision.Valid() ||
            engine.armGroups.Reserve(control.variableControlDiscreteDecision,
                control.variableControlInitialArms.Discrete().data(),
                static_cast<std::uint16_t>(control.variableControlInitialDiscreteMemberCount),
                &control.variableControlDiscreteArmGroup)) &&
            (!control.variableControlContinuousDecision.Valid() ||
            engine.armGroups.Reserve(control.variableControlContinuousDecision,
                control.variableControlInitialArms.Continuous().data(),
                static_cast<std::uint16_t>(control.variableControlInitialContinuousMemberCount),
                &control.variableControlContinuousArmGroup));
    };
    bool groupsReady = reserveControlArms(row);
    if (row.variableControlIndependentFrontier) {
        for (std::uint32_t index = 0; index < scratch->variableControlNestedVariableControlCount; ++index) {
            auto* control = engine.ResolvePlayableService(scratch->variableControlNestedServices[index]);
            if (control == nullptr || !reserveControlArms(*control)) groupsReady = false;
        }
    }
    if (!groupsReady) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    if (memberCount != 0) {
        const std::size_t firstLogicalSlot = base +
            (discreteCount != 0
                 ? 0u
                 : row.variableControlContinuousMemberOffset);
        std::size_t firstMemberSlot = 0;
        if (!engine.ResolvePlayableMemberSlot(firstLogicalSlot, &firstMemberSlot)) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        row.leaf = engine.ReadPlayableMember(firstMemberSlot).leaf;
        row.arm = engine.ReadPlayableMember(firstMemberSlot).arm;
        row.renderHandle = engine.ReadPlayableMember(
            firstMemberSlot).render;
    }
    // Transfer every prepared playable/container reservation into the shared
    // executor. Root starts expose their root through the executor's external
    // context; nested Action starts adopt their inner root alongside the
    // already adopted outer path so the complete Action tree has one rollback
    // transaction.
    const bool executorOwnsNestedTree = scratch->variableControlOuterTreeTokensAdopted ||
        continuationParent != nullptr;
    if (executorOwnsRoot || executorOwnsNestedTree) {
        if (executorOwnsNestedTree &&
            !scratch->playableTreeExecutor.AdoptPreparedInstanceReservation(
                &preparedRoot)) {
            (void)scratch->playableTreeExecutor.Cancel(
                engine.playableInstances);
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        for (std::uint32_t index = 0;
             index < scratch->variableControlChildCount; ++index) {
            if (scratch->storage.variableControlScheduleOwned[index] != 0) continue;
            if (!scratch->playableTreeExecutor.AdoptPreparedInstanceReservation(
                    &scratch->variableControlChildren[index])) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
        }
        for (std::uint32_t index = 0;
             index < scratch->variableControlLeafChildCount; ++index) {
            if (!scratch->playableTreeExecutor.AdoptPreparedInstanceReservation(
                    &scratch->variableControlLeafChildren[index])) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
        }
        for (std::uint32_t index = 0;
             index < scratch->variableControlContainerRowCount; ++index) {
            if (!scratch->playableTreeExecutor.AdoptPreparedContainerReservation(
                    &scratch->variableControlContainerRows[index])) {
                (void)CancelPreparedVariableControlInitial(engine, scratch);
                result.status = harken::PlayableStartStatus::Capacity;
                return result;
            }
        }
        if (!scratch->playableTreeExecutor.AdoptPreparedContainerReservation(
                &scratch->variableControlControllerRow)) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        if (scratch->variableControlNestedQueueSuccessor.Valid() &&
            !scratch->playableTreeExecutor.AdoptPreparedInstanceReservation(
                &scratch->variableControlNestedQueueSuccessor)) {
            (void)CancelPreparedVariableControlInitial(engine, scratch);
            result.status = harken::PlayableStartStatus::Capacity;
            return result;
        }
        scratch->variableControlTreeTokensAdopted = true;
    }
    if (!FreezeInitialQueuePrograms(engine, row)) {
        (void)CancelPreparedVariableControlInitial(engine, scratch);
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
    scratch->prepared = true;
    result.status = harken::PlayableStartStatus::Accepted;
    result.instance = instance;
    result.ticket = provisionalTicket;
    return result;
}

template <typename WorldView>
bool PrepareFrontierContainerPath(harken::Engine&, harken::EngineActionPlayScratch&,
    harken::EnginePlayableServiceRow&, const harken::PlayableExecutionAuthority&, const WorldView&,
    const harken::PlayableRefV1&, harken::PlayableInstanceHandle, std::uint64_t, std::uint64_t,
    std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, PreparedFrontierPath&, bool = false,
    QueueActionInitialization = {}) noexcept;

template <typename WorldView>
bool ResolveStaticQueueChildTerminal(const WorldView& world,
    harken::PlayableRefV1 current, harken::PlayableRefV1* terminal,
    std::uint32_t capacity = harken::kSelectionPathNodeCapacity) noexcept {
    for (std::uint32_t depth = 0; current.kind == harken::PlayableKindV1::Container; ++depth) {
        const auto* program = FindVariableControlNestedContainer(world, current);
        if (depth >= capacity || program == nullptr || program->childCount != 1 ||
            program->children == nullptr ||
            (program->mode != harken::ContainerModeV1::Random &&
             program->mode != harken::ContainerModeV1::Sequence) ||
            ReadPlayableLoopCount(world, current.stableId) != 1) return false;
        current = program->children[0].playable;
    }
    *terminal = current;
    return true;
}

// The reusable worklist holds only unpublished expansion metadata. Every owner
// and policy reservation moves directly into stable attempt/service storage.
template <typename WorldView>
bool PrepareFrontierContainerPath(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& parentService,
    const harken::PlayableExecutionAuthority& authority, const WorldView& world,
    const harken::PlayableRefV1& child, harken::PlayableInstanceHandle parent,
    std::uint64_t parentEpoch, std::uint64_t worldFingerprint,
    std::uint64_t callerSeed, std::uint64_t ticket, std::uint64_t startFrame,
    std::uint64_t loopIteration, PreparedFrontierPath& result,
    bool stopBeforeVariableControl, QueueActionInitialization action) noexcept {
    auto& workspace = engine.frontierExpansion;
    const bool adopted = result.adoptedSelectionCount != 0;
    if (workspace.occupied || !workspace.nodes.ConstructThrough(1u) || (!adopted && (parent == 0 || parentEpoch == 0)) ||
        result.selectionCount >= result.path.size()) return false;
    const auto parentView = engine.playableInstances.Classify(parent);
    if (!adopted && (!parentView.live || parentView.scheduleEpoch != parentEpoch)) return false;
    workspace.occupied = true;
    workspace.count = 1;
    struct ReleaseWorkspace {
        harken::EngineFrontierExpansionScratch& value;
        ~ReleaseWorkspace() { value.count = 0; value.occupied = false; }
    } release{workspace};
    workspace.nodes[0] = {};
    workspace.nodes[0].authored = child;
    workspace.nodes[0].parent = parent;
    workspace.nodes[0].parentEpoch = parentEpoch;
    workspace.nodes[0].depth = result.selectionCount;
    workspace.nodes[0].service = PlayableServiceReference(parentService);
    result.firstNewDepth = result.selectionCount;
    for (std::uint32_t index = 0; index < workspace.count; ++index) {
        auto& node = workspace.nodes[index];
        if (node.authored.kind != harken::PlayableKindV1::Container) {
            result.terminal = node.authored;
            result.terminalParent = node.parent;
            result.terminalParentEpoch = node.parentEpoch;
            result.resourceService = node.service;
            break;
        }
        if (node.depth >= result.path.size()) return false;
        const harken::ContainerProgramViewV3* program = nullptr;
        if (!ResolveSharedContainerProgram(authority, world, node.authored, &program) || program == nullptr)
            return false;
        if (!adopted && stopBeforeVariableControl && program->mode == harken::ContainerModeV1::VariableControl) {
            result.terminal = node.authored;
            result.terminalParent = node.parent;
            result.terminalParentEpoch = node.parentEpoch;
            result.resourceService = node.service;
            break;
        }
        const bool queue = program->mode == harken::ContainerModeV1::SequenceQueue ||
            program->mode == harken::ContainerModeV1::RandomQueue;
        const bool control = adopted && program->mode == harken::ContainerModeV1::VariableControl;
        if (!queue && !control && program->mode != harken::ContainerModeV1::Sequence &&
            program->mode != harken::ContainerModeV1::Random) return false;
        auto& tree = scratch.playableTreeExecutor;
        if (adopted) {
            if (node.depth >= result.adoptedSelectionCount) return false;
            node.instance = result.containers[node.depth];
            if (node.depth == 0 && node.instance == parentService.ownerInstance)
                node.instanceEpoch = parentService.ownerEpoch;
            else {
                for (std::size_t slot = 0; slot < tree.PreparedInstanceCensusCount(); ++slot) {
                    const auto* token = tree.PreparedInstanceCensusToken(slot);
                    if (token != nullptr && token->Valid() && token->Handle() == node.instance &&
                        token->Parent() == node.parent) node.instanceEpoch = token->ScheduleEpoch();
                }
                const auto& future = scratch.variableControlNestedQueueSuccessor;
                if (future.Valid() && future.Handle() == node.instance && future.Parent() == node.parent)
                    node.instanceEpoch = future.ScheduleEpoch();
                for (const auto& token : scratch.variableControlChildren)
                    if (token.Valid() && token.Handle() == node.instance && token.Parent() == node.parent)
                        node.instanceEpoch = token.ScheduleEpoch();
            }
            if (node.instance == 0 || node.instanceEpoch == 0) return false;
        } else {
            if (!tree.PrepareInstance(engine.playableInstances, harken::PlayableKind::Container, node.parent)) return false;
            const auto instanceSlot = tree.InstanceReservationCount() - 1u;
            node.instance = tree.PreparedInstanceHandle(instanceSlot);
            node.instanceEpoch = tree.PreparedInstanceEpoch(instanceSlot);
        }
        ObservePreparedContent(engine, tree, node.instance, MonitorContentFor(world, node.authored));
        if (!adopted && !tree.PrepareContainer(engine.playableInstances, engine.containerPlayback,
                node.instance, node.instanceEpoch, program->containerStableId,
                program->programSemanticFingerprint, static_cast<std::uint8_t>(program->mode),
                ReadPlayableLoopCount(world, program->containerStableId))) return false;
        auto* serviceParent = engine.ResolvePlayableService(node.service);
        if (serviceParent == nullptr) return false;
        const bool adoptedRoot = adopted && node.depth == 0 && node.instance == parentService.ownerInstance;
        auto* service = adoptedRoot ? &parentService : nullptr;
        if (!adoptedRoot && adopted) {
            for (auto& existing : engine.playableServices) {
                if (existing.partition.Valid() && existing.ownerInstance == node.instance &&
                    existing.ownerEpoch == node.instanceEpoch && existing.actionPrepared &&
                    existing.invocation == parentService.invocation) {
                    service = &existing;
                    service->parentService = PlayableServiceReference(*serviceParent);
                    break;
                }
            }
        }
        if (service == nullptr) service = PrepareFrontierPathService(engine, scratch, *serviceParent,
            node.instance, node.instanceEpoch, *program);
        if (service == nullptr) return false;
        service->ordinaryLifecycleOwned = !control;
        if (!adoptedRoot && node.depth != 0)
            service->parentChildOrdinal = result.ordinals[node.depth - 1u];
        node.service = PlayableServiceReference(*service);
        if (!adoptedRoot) {
            if (!result.rootService.Valid()) result.rootService = node.service;
            else if (!serviceParent->variableControlInstance.Valid())
                serviceParent->frontierChildService = node.service;
        }
        result.containers[node.depth] = node.instance;
        const harken::ContainerChildProgramViewV2* selected = nullptr;
        if (queue) {
            SharedInitialFrontier frontier{};
            const SharedInitialFrontierRequest request{
                {parentService.Invocation().worldGeneration, worldFingerprint,
                 parentService.root.stableId, parentService.Invocation().invocationEmitter, callerSeed, ticket, action},
                result.ordinals.data(), node.depth, engine.config.mixRate.SampleRate(),
                engine.config.maxKnownScheduleLeaves, harken::kSelectionPathNodeCapacity};
            const auto frontierStatus = PrepareSharedInitialFrontier(
                engine, world, node.authored, program, nullptr, request, &frontier);
            if ((frontierStatus != SharedInitialFrontierStatus::Ok && frontierStatus != SharedInitialFrontierStatus::ZeroWork) ||
                frontier.authoredChild == nullptr ||
                (!service->queueInstance.Valid() && !PrepareFrontierQueueMode(engine, scratch, *service, *program,
                    frontier.queue.frontier.initial, frontier.queue.frontier.resetInitial,
                    frontier.queue.frontier.next, frontier.queue.randomSeed,
                    frontier.queue.frontier.status == harken::QueueSequenceStepStatus::Successor, action))) return false;
            node.selectedOrdinal = frontier.queue.frontier.initial.currentChildOrdinal;
            selected = frontier.authoredChild;
            if (adopted && node.selectedOrdinal != result.ordinals[node.depth]) return false;
        } else if (adopted) {
            node.selectedOrdinal = result.ordinals[node.depth];
            if (!ResolveSharedContainerChild(authority, *program, node.selectedOrdinal, &selected) || selected == nullptr)
                return false;
        } else {
            if (scratch.selectionPlayCount >= scratch.selectionPlays.size()) return false;
            harken::SelectionMemoryKeyV1 key{};
            key.world = parentService.Invocation().worldGeneration;
            key.containerStableId = program->containerStableId;
            key.programSemanticFingerprint = program->programSemanticFingerprint;
            key.memoryScope = program->memoryScope;
            key.emitterSlot = program->memoryScope == harken::MemoryScopeV1::Global
                ? UINT32_MAX : static_cast<std::uint32_t>(parentService.Invocation().invocationEmitter);
            key.emitterGeneration = program->memoryScope == harken::MemoryScopeV1::Global
                ? 0 : static_cast<std::uint32_t>(parentService.Invocation().invocationEmitter >> 32);
            const auto slot = scratch.selectionPlayCount;
            auto& prepared = scratch.selectionPlays[slot];
            OrdinarySuccessorPath selectedPath;
            if (!BuildOrdinarySuccessorPath(engine, parentService, result.ordinals.data(), result.path.data(),
                    node.depth, selectedPath)) return false;
            if (PrepareSharedSelectionPlay(engine, key, program, worldFingerprint,
                    selectedPath.root.stableId,
                    selectedPath.seed == nullptr ? callerSeed : selectedPath.seed->derivedCallerSeed,
                    selectedPath.seed == nullptr ? ticket : selectedPath.seed->acceptedPostOrdinal,
                    selectedPath.count, selectedPath.nodes.data(),
                    node.depth == 0 ? 0 : result.ordinals[node.depth - 1u], ticket, slot,
                    startFrame, &prepared, &node.selectedOrdinal, loopIteration) !=
                    harken::SelectionMemoryStatusV1::Ok) return false;
            ++scratch.selectionPlayCount;
            auto& context = scratch.selectionOwnerContexts[slot];
            context = {&engine.selectionMemory, &prepared, false};
            if ((!stopBeforeVariableControl && !RegisterFrontierPreparedOwner(scratch, &context, ValidatePreparedSelectionOwner,
                    CommitPreparedSelectionOwner, CancelPreparedSelectionOwner)) ||
                !ResolveSharedContainerChild(authority, *program, node.selectedOrdinal, &selected) || selected == nullptr)
                return false;
        }
        result.path[node.depth] = MakeContainerSelectionPathNode(program->containerStableId, node.selectedOrdinal);
        result.ordinals[node.depth] = node.selectedOrdinal;
        result.selectionCount = node.depth + 1u;
        result.terminalChild = selected;
        if (workspace.count == UINT32_MAX || !workspace.nodes.ConstructThrough(workspace.count + 1u)) return false;
        auto& next = workspace.nodes[workspace.count++];
        next = {};
        next.parentIndex = index;
        next.parent = node.instance;
        next.parentEpoch = node.instanceEpoch;
        next.depth = node.depth + 1u;
        next.authored = selected->playable;
        next.service = node.service;
    }
    if (result.terminalParent == 0) return false;
    for (std::uint32_t index = 0; index < workspace.count; ++index) {
        const auto& node = workspace.nodes[index];
        if (node.instance == 0) continue;
        auto* service = engine.ResolvePlayableService(node.service);
        if (service == nullptr) return false;
        service->selectionPath = result.path;
        if (!service->variableControlInstance.Valid()) {
            service->root = parentService.VariableControlPropertyRoot().stableId != VnObjectId{}
                ? parentService.VariableControlPropertyRoot() : parentService.root;
            service->selectedChildOrdinals = result.ordinals;
            service->selectionCount = result.selectionCount;
        }
        service->containerInstances = result.containers;
        service->containerInstanceCount = result.selectionCount;
        if (!adopted || (service != &parentService &&
                service != engine.ResolvePlayableService(result.resourceService)))
            service->activeLeafInstance = 0;
    }
    return true;
}

template <typename WorldView>
bool PrepareVariableControlChildFrontier(harken::Engine& engine, const WorldView& world,
    const harken::PlayableStartRequest& request, const harken::ContainerProgramViewV3& controlProgram,
    harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& row, const MaterializedScheduleLeaf& pathLeaf,
    harken::PlayableInstanceHandle leaf, std::uint64_t ticket, std::uint64_t startFrame) noexcept {
    if (pathLeaf.selectionCount < 2u || pathLeaf.selectionCount > harken::kSelectionPathNodeCapacity) return false;
    const auto authority = [&]() {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) return harken::PlayableExecutionAuthority::Pack(world);
        else return harken::PlayableExecutionAuthority::Current(world);
    }();
    const auto fingerprint = [&]() {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) return world.WorldSemanticFingerprint();
        else return world.identity.runtimeSemanticFingerprint;
    }();
    PreparedFrontierPath path{};
    const auto prefix = row.VariableControlPropertyRoot().stableId != VnObjectId{} ? row.selectionCount : 0u;
    if (prefix > path.path.size() - pathLeaf.selectionCount || prefix > row.containerInstanceCount) return false;
    path.adoptedSelectionCount = prefix + pathLeaf.selectionCount;
    std::copy_n(row.selectionPath.begin(), prefix, path.path.begin());
    std::copy_n(row.selectedChildOrdinals.begin(), prefix, path.ordinals.begin());
    std::copy_n(row.containerInstances.begin(), prefix, path.containers.begin());
    std::copy_n(pathLeaf.selectedOrdinals.begin(), pathLeaf.selectionCount, path.ordinals.begin() + prefix);
    auto current = leaf;
    for (std::uint32_t depth = pathLeaf.selectionCount; depth != 0; --depth) {
        const harken::PreparedPlayableInstance* token = nullptr;
        for (const auto& candidate : scratch.variableControlChildren)
            if (candidate.Valid() && candidate.Handle() == current) token = &candidate;
        if (token == nullptr)
            for (const auto& candidate : scratch.variableControlLeafChildren)
                if (candidate.Valid() && candidate.Handle() == current) token = &candidate;
        if (token == nullptr) return false;
        current = token->Parent();
        path.containers[prefix + depth - 1u] = current;
    }
    if (current != row.ownerInstance) return false;
    const harken::ContainerChildProgramViewV2* selected = nullptr;
    if (!ResolveSharedContainerChild(authority, controlProgram, path.ordinals[prefix], &selected) ||
        selected == nullptr) return false;
    path.path[prefix] = MakeContainerSelectionPathNode(controlProgram.containerStableId, path.ordinals[prefix]);
    path.selectionCount = prefix + 1u;
    if (!PrepareFrontierContainerPath(engine, scratch, row, authority, world, selected->playable,
            row.ownerInstance, row.ownerEpoch, fingerprint, request.callerSeed, ticket, startFrame, 0, path)) return false;
    auto terminalInstance = leaf;
    if (path.terminal.kind == harken::PlayableKindV1::Track || path.terminal.kind == harken::PlayableKindV1::Segment) {
        if (path.selectionCount >= path.containers.size()) return false;
        terminalInstance = pathLeaf.leaf.kind == harken::PlayableKindV1::Sound
            ? path.containers[path.selectionCount] : leaf;
        const auto token = std::find_if(scratch.variableControlChildren.begin(), scratch.variableControlChildren.end(),
            [&](const auto& candidate) { return candidate.Valid() && candidate.Handle() == terminalInstance &&
                candidate.Parent() == path.terminalParent; });
        if (token == scratch.variableControlChildren.end()) return false;
        const auto policy = std::find_if(scratch.storage.frontierPolicies.begin(),
            scratch.storage.frontierPolicies.begin() + scratch.frontierPolicyCount, [&](const auto& node) {
                return node.instance == terminalInstance && node.instanceEpoch == token->ScheduleEpoch() &&
                    node.parent == path.terminalParent && node.authored.kind == path.terminal.kind &&
                    node.authored.stableId == path.terminal.stableId &&
                    node.authored.expectedProgramSemanticFingerprint == path.terminal.expectedProgramSemanticFingerprint;
            });
        if (policy == scratch.storage.frontierPolicies.begin() + scratch.frontierPolicyCount) return false;
    } else if (path.terminal.kind != harken::PlayableKindV1::Sound) return false;
    auto* resource = engine.ResolvePlayableService(path.resourceService);
    if (resource == nullptr) return false;
    resource->activeLeafInstance = terminalInstance;
    if (pathLeaf.leaf.kind == harken::PlayableKindV1::Track || pathLeaf.leaf.kind == harken::PlayableKindV1::Segment) {
        MaterializedScheduleSet materialized{};
        const auto status = [&]() noexcept {
            if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>)
                return MaterializeSchedule(world, path.terminal, engine.config.mixRate.SampleRate(),
                    engine.config.maxKnownScheduleLeaves, harken::kSelectionPathNodeCapacity, &materialized);
            else return MaterializeSchedule(world, path.terminal, engine.config.mixRate.SampleRate(), &materialized);
        }();
        if (status != ScheduleMaterializeStatus::ZeroWork ||
            materialized.zeroWorkCompletionOffsetFrames > UINT64_MAX - startFrame) return false;
        resource->hasZeroWorkCompletion = true;
        resource->zeroWorkCompletionFrame = startFrame + materialized.zeroWorkCompletionOffsetFrames;
        resource->pendingFutureCount = 1;
        if (resource->queueMode) {
            resource->QueuePayload().queueCompletionFrame = resource->zeroWorkCompletionFrame;
            if (resource->queueSignalOnlyNoOverlap && !resource->queueNaturalEnd) {
                harken::EngineFrontierQueueOwnerContext* queue = nullptr;
                for (std::uint32_t index = 0; index < scratch.frontierQueueCount; ++index) {
                    auto& candidate = scratch.storage.frontierQueues[index];
                    if (engine.ResolvePlayableService(candidate.service) != resource) continue;
                    if (queue != nullptr) return false;
                    queue = &candidate;
                }
                if (queue == nullptr || !queue->prepared.Valid()) return false;
                auto& current = queue->current;
                if (current.engine != nullptr || current.decision.Valid() ||
                    current.occurrencePrepared || resource->QueuePayload().queueCurrentOccurrence.generation != 0) return false;
                current.engine = &engine;
                current.service = queue->service;
                queue->binding.current = &current;
                if (!RegisterFrontierPreparedOwner(scratch, &current, ValidateFrontierQueueCurrentOwner,
                        CommitFrontierQueueCurrentOwner, CancelFrontierQueueCurrentOwner) ||
                    !RegisterFrontierPreparedOwner(scratch, &queue->binding, ValidateFrontierQueueBindings,
                        CommitFrontierQueueBindings, CancelFrontierQueueBindings)) return false;
                // Logical currents own a real decision and occurrence without a render source.
                harken::DecisionReserveRequest reserve{};
                reserve.world = resource->Invocation().worldGeneration;
                reserve.transport = engine.timelinePool.Epoch();
                reserve.expectedContinuationGeneration = resource->ownerEpoch;
                reserve.sliceCount = 1;
                if (!engine.PrepareOriginalQueueDecisionReservation(reserve, &current.decision)) return false;
                resource->QueueFiling().queueDecision = current.decision.Token();
                harken::OccurrenceKey key{};
                key.arrangingInstance = resource->ownerInstance;
                key.clipId = path.terminal.stableId;
                key.occurrenceOrdinal = path.ordinals[path.selectionCount - 1u];
                if (!engine.PrepareOriginalOccurrence(key, &current.occurrence)) return false;
                current.occurrencePrepared = true;
                resource->QueuePayload().queueCurrentOccurrence = current.occurrence;
                resource->queueDeferredNeedsFullPreparation = true;
            }
        }
        else {
            resource->zeroWorkMarker = true;
            resource->startFrame = resource->zeroWorkCompletionFrame;
        }
    }
    return true;
}

// A fixed schedule can use the Queue's own program bank. A nested player
// that still has choices to make needs a child service for its entire lifetime.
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
        if (child.kind == harken::PlayableKindV1::Container &&
            ResolveSharedContainerProgram(authority, world, child, &nested) && nested != nullptr &&
            ContainsCompositeSelection(engine, authority, world, *nested, depth + 1u)) return true;
    }
    return false;
}

} // namespace harken_api
