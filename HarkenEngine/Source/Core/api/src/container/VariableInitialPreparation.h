#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../action/ImmediatePlan.h"
#include "../playback/ChildHandoff.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/InitialFrontier.h"
#include "../playback/PreparationContracts.h"
#include "../playback/ServicePreparation.h"
#include "../playback/VoiceInstallPlan.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializedSchedule.h"
#include "VariableFrontier.h"
#include "VariableSelection.h"

namespace harken_api {

VnActionFiringHandle VariableImmediateRoot(const ContainerPreparationContext* context,
    VnActionFiringHandle stepFiring) noexcept;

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
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (engine.forcePreparedScheduleAllocationFailureForTest) {
        result.status = harken::PlayableStartStatus::Capacity;
        return result;
    }
#endif
    auto materialization = std::unique_ptr<MaterializationWorkspace>(
        new (std::nothrow) MaterializationWorkspace{});
    if (!materialization) {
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
    const auto laneRoot = laneEntry ? VariableImmediateRoot(schedulePreparation, rootMetadata.actionFiring) : 0;
    if (laneEntry && laneRoot == 0) {
        result.status = harken::PlayableStartStatus::InvalidInput;
        return result;
    }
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
    scratch->BeginVariableControlOwnership();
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
    if (laneEntry) engine.SetPlayableServiceCohortRoot(row, laneRoot);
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

#if defined(HARKEN_TEST_CORE_INJECTION)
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
#endif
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

} // namespace harken_api
