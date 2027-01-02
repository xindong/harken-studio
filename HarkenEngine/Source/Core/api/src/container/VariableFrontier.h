#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/ServicePreparation.h"
#include "../playback/VoiceInstallPlan.h"
#include "../schedule/LeafPreparation.h"
#include "TraversalPlan.h"

namespace harken_api {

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

bool PrepareNestedVariableControlInitialResources(
    harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& parentService,
    harken::PlayableInstanceHandle owner,
    const harken::ContainerProgramViewV3* nestedProgram,
    std::uint64_t worldGeneration,
    harken::BankVersionToken fallbackBank,
    harken::BankVersionToken ownBank = {}) noexcept;

bool ConfigureNestedVariableControlInitialPolicy(
    harken::EnginePlayableServiceRow& service,
    const harken::EnginePlayableServiceRow& propertyRoot,
    harken::EngineActionPlayScratch& scratch, std::uint32_t policyIndex,
    const harken::ContainerProgramViewV3& program, VnEmitterHandle emitter,
    std::uint64_t startFrame, harken::LogicCommitSequence ticket) noexcept;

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
        } else {
            controller->variableControlDiscreteCurrentChildOrdinal = node.occurrenceOrdinal;
            controller->variableControlDiscreteSilent = false;
        }
    }
    return true;
}

struct ScheduleContainerInitialContext {
    harken::EnginePlayableServiceRow* parent = nullptr;
    harken::PlayableRefV1 propertyRoot{};
    std::span<const std::uint32_t> ordinals{};
    std::span<const VnObjectId> trackIds{};
    std::uint64_t startFrame = 0;
    std::uint64_t endFrame = UINT64_MAX;
    harken::EngineScheduleAggregateChild* child = nullptr;
    std::uint32_t parentChildOrdinal = 0;
    std::uint64_t sourceOffsetFrames = 0;
    harken::PreparedPlayableInstance* preparedRoot = nullptr;
    std::uint8_t* preparedRootOwnedFlag = nullptr;
};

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

} // namespace harken_api
