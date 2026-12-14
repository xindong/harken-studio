#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../playback/PreparationContracts.h"

namespace harken_api {

enum class ContainerTraversalMode : std::uint8_t {
    Selection,
    Queue,
    VariableControl,
};

enum class ContainerTraversalOwnership : std::uint8_t {
    DirectDelta,
    PreparedToken,
};

enum class ContainerTraversalStatus : std::uint8_t {
    Ok,
    UnknownProgram,
    UnsupportedMode,
    EmitterRequired,
    InvalidMemoryScope,
    SelectionFailed,
    ChildResolutionFailed,
};

struct ContainerTraversalRequest {
    std::uint64_t worldGeneration = 0;
    std::uint64_t worldSemanticFingerprint = 0;
    VnObjectId rootStableId{};
    VnEmitterHandle emitter = 0;
    std::uint64_t callerSeed = 0;
    std::uint64_t acceptedPostOrdinal = 0;
    std::uint32_t pathCount = 0;
    const harken::SelectionPathNodeV1* path = nullptr;
    std::uint32_t occurrenceOrdinal = 0;
    std::uint64_t ticket = 0;
    std::uint32_t eventIndex = 0;
    std::uint64_t executeFrame = 0;
    std::uint32_t loopIteration = 0;
    ContainerTraversalOwnership ownership =
        ContainerTraversalOwnership::DirectDelta;
    harken::SelectionDeltaRefV1* delta = nullptr;
    harken::PreparedSelectionPlayV1* prepared = nullptr;
    harken::EngineSelectionPreparation preparation{};
    std::uint32_t* materializedOrdinal = nullptr;
    std::uint32_t operationIndex = 0;
};

struct ContainerTraversalStep {
    ContainerTraversalMode mode = ContainerTraversalMode::Selection;
    ContainerTraversalStatus status = ContainerTraversalStatus::UnknownProgram;
    harken::SelectionMemoryStatusV1 selectionStatus =
        harken::SelectionMemoryStatusV1::InvalidInput;
    const harken::ContainerProgramViewV3* program = nullptr;
    const harken::ContainerChildProgramViewV2* child = nullptr;
    harken::PlayableRefV1 canonicalParent{};
    harken::PlayableRefV1 canonicalChild{};
    harken::SelectionPathNodeV1 pathNode{};
    std::uint32_t selectedChildOrdinal = 0;
};

harken::SelectionPathNodeV1 MakeContainerSelectionPathNode(
    VnObjectId containerStableId,
    std::uint32_t childOrdinal) noexcept;

enum class ContainerTraversalDirective : std::uint8_t {
    Advance,
    Stop,
    Fail,
};

bool ResolveSharedQueueFrontier(
    harken::Engine& engine, const harken::ContainerProgramViewV3& program,
    const harken::RandomQueueSeedContext& seed, bool randomQueue,
    harken::EffectiveQueueState* initial,
    harken::EffectiveQueueState* resetInitial,
    harken::EffectiveQueueState* next,
    const harken::ContainerChildProgramViewV2** selected,
    harken::QueueSequenceStepStatus* step, bool initializeSequenceChild = false) noexcept;

struct QueueFrontierPlan {
    harken::EffectiveQueueState initial{};
    harken::EffectiveQueueState resetInitial{};
    harken::EffectiveQueueState next{};
    const harken::ContainerChildProgramViewV2* selected = nullptr;
    harken::QueueSequenceStepStatus status =
        harken::QueueSequenceStepStatus::Invalid;
};

enum class QueueRootPlanStatus : std::uint8_t {
    Ok,
    Capacity,
    CapabilityUnavailable,
    EmitterRequired,
    RuntimeRecreateRequired,
};

struct QueueEmitterIdentity {
    std::uint32_t slot = UINT32_MAX;
    std::uint32_t generation = 0;
};

struct ImmediateActionPlan;

struct QueueActionInitialization {
    ImmediateActionPlan* plan = nullptr;
    std::uint32_t executionOrdinal = 0;
    std::uint64_t frame = 0;
};

struct QueueRootPlanRequest {
    std::uint64_t worldGeneration = 0;
    std::uint64_t worldSemanticFingerprint = 0;
    VnObjectId rootStableId{};
    VnEmitterHandle emitter = 0;
    std::uint64_t callerSeed = 0;
    std::uint64_t acceptedPostOrdinal = 0;
    QueueActionInitialization action{};
};

struct QueueRootPlan {
    VnRuntimeFaultCategory failureCategory = VN_RUNTIME_FAULT_INTERNAL_STATE;
    QueueFrontierPlan frontier{};
    harken::QueueCheckpointKey checkpointKey{};
    harken::RandomQueueSeedContext randomSeed{};
    bool randomQueue = false;
    bool checkpointLoaded = false;
};

QueueRootPlanStatus PrepareSharedQueueRootPlan(
    harken::Engine& engine, const harken::ContainerProgramViewV3& program,
    const QueueRootPlanRequest& request, QueueRootPlan* out) noexcept;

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

bool ResolveSharedContainerChild(
    const harken::PlayableExecutionAuthority& authority,
    const harken::ContainerProgramViewV3& program, std::uint32_t childOrdinal,
    const harken::ContainerChildProgramViewV2** childOut,
    harken::PlayableRefV1* canonicalChild = nullptr) noexcept;

} // namespace harken_api
