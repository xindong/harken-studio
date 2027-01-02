#include "VariableControlReplacement.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../EngineNativeBackingEnvelope.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../action/ActionSelection.h"
#include "../action/ImmediatePlan.h"
#include "../container/RandomSequencePlayback.h"
#include "../playback/ChildHandoff.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/InitialAttempts.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/PreparationContracts.h"
#include "../playback/PreparedTimelineStarts.h"
#include "../playback/ServicePreparation.h"
#include "../playback/StartPublication.h"
#include "../playback/VoiceInstallPlan.h"
#include "../playback/VoicePublication.h"
#include "../schedule/LeafCapture.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializeSchedule.h"
#include "../schedule/MaterializedSchedule.h"
#include "../schedule/NativeTransition.h"
#include "CompositeSelection.h"
#include "ContainerSelection.h"
#include "FrontierPath.h"
#include "MusicTransition.h"
#include "OrdinarySuccessor.h"
#include "QueueContinuation.h"
#include "QueuePreparation.h"
#include "QueuePlayback.h"
#include "QueueResources.h"
#include "TraversalPlan.h"
#include "VariableControlPlayback.h"
#include "VariableFrontier.h"
#include "VariableRetargetPlan.h"

#include "harken/core/AllocGuard.h"
#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/PackReadinessContract.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/core/VariableControlGrid.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/media/PackLogicImage.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <memory>
#include <new>
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace harken_api {

static bool BindRetargetQueueSound(harken::Engine& engine,
    harken::EnginePlayableServiceRow& owner, const MaterializedScheduleLeaf& source,
    const harken::CapturedTimelineVoiceInstall& captured, harken::EnginePreparedTimelineVoiceStart* voice,
    std::size_t slot, std::uint64_t startFrame) noexcept {
    if (!owner.queueMode || owner.queueNaturalEnd) return true;
    auto& tree = engine.VariableControlRetargetScratch();
    std::uint32_t index = 0;
    while (index < tree.containerCount && tree.containerInstances[index] != owner.ownerInstance) ++index;
    if (index == tree.containerCount || tree.containerPrograms[index] == nullptr ||
        source.selectionCount == 0 || voice == nullptr || slot > UINT32_MAX) return false;
    const auto ordinal = source.selectedOrdinals[source.selectionCount - 1];
    const auto* child = FindQueueChild(*tree.containerPrograms[index], ordinal);
    if (child == nullptr || child->playable.kind != harken::PlayableKindV1::Sound) return true;
    if (owner.scheduleLeafCount != 1 || child->playable.stableId != source.leaf.stableId) return false;
    const auto& lease = owner.Invocation().packLease;
    harken::KnownCompletionFactsV1 facts{};
    if (!ResolveLeafCompletionFacts(engine, captured, source.leaf.stableId,
            lease.leaseToken != 0 ? &lease : nullptr, facts)) return false;
    std::uint64_t duration = 0;
    const auto predictability = harken::ResolveKnownCompletionDuration(facts, &duration);
    if (predictability == harken::CompletionPredictability::SignalOnly) return true;
    if (predictability != harken::CompletionPredictability::KnownFinite) return false;
    auto& queue = tree.containerQueues[index];
    if (!PrepareRetargetQueueCurrent(engine, queue, owner, source.leaf.stableId, ordinal)) return false;
    const auto& current = queue.current;
    auto& payload = owner.QueuePayload();
    payload.queueCurrentScheduleBase = static_cast<std::uint32_t>(slot);
    payload.queueCurrentScheduleLeafCount = 1;
    facts.occurrence = current.occurrence;
    facts.renderGeneration = static_cast<std::uint32_t>(voice->renderHandle >> 32);
    facts.absoluteLogicalStartFrame = startFrame;
    facts.progressBaselineCompletedThroughBlockSequence = engine.mixer.BlocksRendered();
    facts.playbackFactsRevision = engine.timelineOccurrences.ScheduleEpochOf(current.occurrence);
    facts.program = {harken::PlayableKindV1::Sound, source.leaf.stableId,
        owner.Invocation().worldGeneration, source.leaf.expectedProgramSemanticFingerprint};
    harken::KnownCompletionPredicateV1 predicate{};
    if (harken::MaterializeKnownCompletion(facts, &predicate) != harken::CompletionPredictability::KnownFinite ||
        !BindPreparedQueueLeafCompletionProgress(engine, *voice, current.occurrence, facts, predicate)) return false;
    const auto binding = harken::CompletionOwnerRef::Single(current.decision.Token(), predicate.playbackFactsRevision);
    harken::KnownCompletionPredicateV1 bound{};
    if (!harken::BindKnownCompletionPredicate(predicate, facts.program, binding, &bound) ||
        !engine.timelineOccurrences.TryPinCompletionOwner(current.occurrence, binding)) return false;
    payload.queueCurrentCompletion = bound;
    if (!engine.ledger.BindPreparedSingleCompletionMutation(
            &voice->ledgerPreparation, {current.occurrence, binding})) return false;
    payload.queueCompletionFrame = predicate.absoluteLogicalCompleteFrame;
    owner.queueDeferredNeedsFullPreparation = true;
    // The queue owns the scalar completion now. Generic schedule retirement
    // must not consume its source arm before the first handoff.
    owner.scheduleLeafCount = 0;
    return true;
}

void RestorePreparedVariableSide(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::VariableControlSide side, harken::DecisionToken attempted, harken::DecisionToken prior,
    bool& prepared) noexcept {
    if (!prepared) return;
    if (!engine.variableControlInstances.CancelPreparedSideAndRestoreCommitted(
            row.variableControlInstance, side, attempted, prior))
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    prepared = false;
}

VariableRetargetPrepareStatus FatalRetarget(VnRuntimeFaultCategory category) noexcept {
    if (category == VN_RUNTIME_FAULT_CAPACITY) return VariableRetargetPrepareStatus::FatalCapacity;
    if (category == VN_RUNTIME_FAULT_GENERATION_EXHAUSTED)
        return VariableRetargetPrepareStatus::FatalGenerationExhausted;
    return VariableRetargetPrepareStatus::Fatal;
}

bool IsFatalRetarget(VariableRetargetPrepareStatus status) noexcept {
    return status == VariableRetargetPrepareStatus::Fatal ||
        status == VariableRetargetPrepareStatus::FatalCapacity ||
        status == VariableRetargetPrepareStatus::FatalGenerationExhausted;
}

VnRuntimeFaultCategory RetargetFailureCategory(VariableRetargetPrepareStatus status) noexcept {
    if (status == VariableRetargetPrepareStatus::FatalCapacity) return VN_RUNTIME_FAULT_CAPACITY;
    if (status == VariableRetargetPrepareStatus::FatalGenerationExhausted)
        return VN_RUNTIME_FAULT_GENERATION_EXHAUSTED;
    return VN_RUNTIME_FAULT_INTERNAL_STATE;
}

bool PrepareDiscreteRetargetStorage(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    std::uint32_t sourcePrograms, std::uint32_t sourceEvents,
    std::uint32_t enteringPrograms, std::uint32_t enteringEvents,
    const VariableControlRetargetTreeScratch* incoming = nullptr,
    std::uint32_t incomingLeafCount = 0) noexcept {
    if (harken::memguard::IsAudioTagged() || row.variableControlDiscreteRetargetPrepared ||
        sourcePrograms > harken::kMaxKnownScheduleLeaves ||
        enteringPrograms > harken::kMaxKnownScheduleLeaves ||
        sourceEvents > 2u * sourcePrograms || enteringEvents > 2u * enteringPrograms) return false;
    if (incoming != nullptr && (incomingLeafCount > row.variableControlLeafInstances.size() ||
        incoming->nestedCount > row.variableControlChildInstances.size() ||
        incoming->selectionCount > row.selectionPath.size() ||
        incoming->nestedCount > incoming->nestedInstances.size() ||
        incoming->nestedVariableControlCount > incoming->nestedServices.size() ||
        incoming->containerCount > incoming->containerInstances.size() ||
        incoming->selectionCount > incoming->selectionPath.size())) return false;
    try {
        const auto prepare = [&](auto& column, std::uint32_t count) {
            if (count > column.capacity() && !engine.AllowNativeBackingAllocation()) return false;
            column.resize(count);
            using Value = typename std::remove_reference_t<decltype(column)>::value_type;
            std::fill(column.begin(), column.end(), Value{});
            return true;
        };
        if (!(prepare(row.DiscreteRetargetStorage().groupArms, sourcePrograms + enteringPrograms) &&
            prepare(row.DiscreteRetargetStorage().payloads, sourceEvents) &&
            prepare(row.DiscreteRetargetStorage().events, sourceEvents) &&
            prepare(row.DiscreteRetargetStorage().runtimePrograms, sourcePrograms) &&
            prepare(row.DiscreteRetargetStorage().schedules, sourcePrograms) &&
            prepare(row.DiscreteRetargetStorage().enteringPayloads, enteringEvents) &&
            prepare(row.DiscreteRetargetStorage().enteringEvents, enteringEvents) &&
            prepare(row.DiscreteRetargetStorage().enteringRuntimePrograms, enteringPrograms) &&
            prepare(row.DiscreteRetargetStorage().enteringSchedules, enteringPrograms))) return false;
        if (incoming == nullptr) return true;
        auto& storage = row.VariableControlRetargetIncoming();
        const auto prepareIncoming = [&](auto& column, std::uint32_t count) {
            harken::detail::CheckedGrow(column, count, harken::detail::LogicAllocSite::RetargetIncomingStorage);
            return prepare(column, count);
        };
        // Promotion also transfers the retained continuous branches. Reserve
        // their maximum contribution while the new decision is still private.
        const bool mixed = row.variableControlChildWeightCount != 0;
        const auto controllers = mixed ? row.variableControlNestedVariableControlCount : 0u;
        const auto containers = mixed ? row.variableControlNestedContainerCount : 0u;
        if (row.variableControlContinuousMemberCount > row.variableControlLeafInstances.size() - incomingLeafCount ||
            (row.variableControlChildCount == row.variableControlChildWeightCount &&
             row.variableControlChildCount == row.variableControlChildInstances.size())) return false;
        return prepareIncoming(storage.leaves, incomingLeafCount) &&
            prepareIncoming(storage.nestedInstances, incoming->nestedCount) &&
            prepareIncoming(storage.controllers, incoming->nestedVariableControlCount + controllers) &&
            prepareIncoming(storage.containers, incoming->containerCount + containers) &&
            prepareIncoming(storage.selectionPath, incoming->selectionCount);
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return false;
    }
}

VariableRetargetPrepareStatus PrepareVariableControlDiscreteReplacement(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& program,
    const harken::DiscreteGridSelection& selected,
    harken::BankVersionToken bank,
    harken::DecisionToken supersededDecision,
    std::uint64_t observedAudioSequence) noexcept;

// Physical members can be held by ordinary containers below a controller.
// Only the nearest independent controller has a current view of those members.
const harken::EnginePlayableServiceRow* MemberController(harken::Engine& engine,
    const harken::EnginePlayableMemberReference& reference) noexcept {
    auto* service = engine.ResolvePlayableService(reference.service);
    for (std::size_t depth = 0; depth < engine.playableServices.size() && service != nullptr; ++depth) {
        if (service->variableControlIndependentFrontier) return service;
        service = engine.ResolvePlayableService(service->parentService);
    }
    return nullptr;
}

template<class Visitor>
bool VisitOwnedVariableMembers(harken::Engine& engine, const harken::EnginePlayableServiceRow& service,
    Visitor&& visit) noexcept {
    // Neither a stop nor a weight update may snapshot the old members
    // while a nested match is still exchanging them for its incoming leaves.
    if (service.variableControlDiscreteRetargetPrepared && !service.variableControlDiscreteRetargetSourceExited)
        return false;
    const auto base = StorageBasesForRow(engine, service).member;
    for (std::uint32_t index = 0; index < service.scheduleLeafCount; ++index) {
        const auto offset = index < service.variableControlDiscreteMemberCount ? index
            : service.variableControlContinuousMemberOffset + index - service.variableControlDiscreteMemberCount;
        if (offset >= engine.playableStorage.memberStride) return false;
        const auto reference = engine.ReadPlayableMemberReference(base + offset);
        // Descendant controllers contribute their own members, not their ancestors' aliases.
        if (MemberController(engine, reference) != &service) continue;
        if (!visit(reference)) return false;
    }
    return true;
}

// A nested match may switch or become silent without changing this controller's
// selection. Refresh the outgoing side before deriving stop commands from it.
bool RefreshDiscreteSourceMembers(harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept {
    if (row.variableControlChildCount <= row.variableControlChildWeightCount ||
        row.variableControlChildKinds[0] != harken::PlayableKind::Container) return true;
    const auto root = row.variableControlChildInstances[0];
    std::array<harken::EnginePlayableMemberReference, harken::kMaxKnownScheduleLeaves> sources{};
    std::uint32_t count = 0;
    bool nested = false;
    for (std::uint32_t cursor = 0; auto* service = engine.NextOccupiedPlayableService(&cursor);) {
        if (!service->variableControlIndependentFrontier || service->partitionRetiring) continue;
        const auto* branch = FindVariableControlBranch(engine, row, *service);
        if (branch == nullptr || branch->ownerInstance != root ||
            branch->ownerEpoch != row.variableControlChildEpochs[0]) continue;
        nested = true;
        if (!VisitOwnedVariableMembers(engine, *service, [&](auto reference) noexcept {
                harken::EnginePlayableServiceRow* owner = nullptr;
                std::size_t slot = 0;
                if (!engine.ResolvePlayableMember(reference, &owner, &slot)) return false;
                if (engine.ReadPlayableMember(slot).completion.resourcesRetired) return true;
                if (count == sources.size()) return false;
                reference.authoredChildOrdinal = row.variableControlDiscreteCurrentChildOrdinal;
                sources[count++] = reference;
                return true;
            })) return false;
    }
    if (!nested) return true;
    const auto previous = row.variableControlDiscreteMemberCount;
    if (count > engine.config.maxKnownScheduleLeaves || count > row.variableControlLeafInstances.size() ||
        row.variableControlContinuousMemberCount > row.variableControlLeafInstances.size() - count) return false;
    harken::StableStoragePreparation backing;
    if (count > previous && !engine.PrepareMemberRelationWrite(count - previous, &backing)) return false;
    const auto use = backing.Use();
    for (std::uint32_t index = 0; index < count; ++index) {
        if (!engine.SetPlayableMemberReference(row.scheduleStorageBase + index, sources[index])) return false;
        row.variableControlLeafInstances[index] = sources[index].leaf;
        row.variableControlLeafEpochs[index] = sources[index].leafEpoch;
    }
    if (count < previous) engine.ClearPlayableMemberReferences(row.scheduleStorageBase + count, previous - count);
    UpdateDiscreteMemberCount(engine, row, count);
    return true;
}

VariableRetargetPrepareStatus PrepareVariableControlDiscreteExit(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& program,
    std::uint64_t observedAudioSequence) noexcept {
    if (program.discreteTiming != 1 ||
        row.variableControlDiscreteMemberCount >
            engine.config.maxKnownScheduleLeaves ||
        row.variableControlDiscreteSilent ||
        program.discreteAxisCount == 0 || program.discreteAxisCount > 32) {
        return VariableRetargetPrepareStatus::Retry;
    }
    std::array<VnVariableId, 32> variableIds{};
    std::array<float, 32> values{};
    for (std::uint32_t axis = 0; axis < program.discreteAxisCount; ++axis) {
        variableIds[axis] = program.discreteAxes[axis].variableId;
    }
    harken::BankVersionToken bank{};
    if (!engine.variables.CaptureCurrentBank(
            row.variableControlEmitter, variableIds.data(),
            program.discreteAxisCount, values.data(), &bank)) {
        return VariableRetargetPrepareStatus::Retry;
    }
    harken::VariableControlInstanceSnapshot control{};
    if (!engine.variableControlInstances.Capture(
            row.variableControlInstance, &control) ||
        control.discrete.state !=
            harken::VariableControlSideState::Committed ||
        !control.discrete.lastApplied.Valid()) {
        return VariableRetargetPrepareStatus::Retry;
    }
    if (bank.slot == control.discrete.lastApplied.slot &&
        bank.generation == control.discrete.lastApplied.generation) {
        return VariableRetargetPrepareStatus::NoChange;
    }
    if (bank.slot != control.discrete.lastApplied.slot ||
        bank.generation < control.discrete.lastApplied.generation) {
        return VariableRetargetPrepareStatus::Fatal;
    }
    harken::DiscreteGridSelection selected{};
    if (harken::EvaluateDiscreteGrid(
            program, values.data(), program.discreteAxisCount,
            &selected) != harken::GridEvaluationStatus::Ok) {
        return VariableRetargetPrepareStatus::Fatal;
    }
    if ((!selected.matched || selected.childStableOrdinal != row.variableControlDiscreteCurrentChildOrdinal) &&
        !RefreshDiscreteSourceMembers(engine, row)) return VariableRetargetPrepareStatus::Retry;
    const std::size_t base = row.scheduleStorageBase;
    // Stop a running subtree through its owner after the cut. The captured
    // leaf may already have been replaced by a different queue member.
    bool exitSubtree = false;
    if (!selected.matched && row.variableControlChildCount > row.variableControlChildWeightCount &&
        row.variableControlChildKinds[0] == harken::PlayableKind::Container) {
        for (std::uint32_t cursor = 0; auto* service = engine.NextOccupiedPlayableService(&cursor);) {
            if (service->ownerInstance == row.variableControlChildInstances[0] &&
                service->ownerEpoch == row.variableControlChildEpochs[0] &&
                service->invocation == row.invocation && service->invocationGeneration == row.invocationGeneration &&
                engine.ResolvePlayableService(service->parentService) == &row &&
                OwnsRetargetSubtree(*service)) {
                exitSubtree = true;
                break;
            }
        }
    }
    const std::uint32_t sourceMemberCount = exitSubtree ? 0u : row.variableControlDiscreteMemberCount;
    std::array<std::size_t, harken::kMaxKnownScheduleLeaves> sourceSlots{};
    if (!engine.ResolvePlayableMemberSlots(base, sourceMemberCount, sourceSlots))
        return VariableRetargetPrepareStatus::Fatal;
    if (base + sourceMemberCount > engine.PlayableMemberCount()) {
        return VariableRetargetPrepareStatus::Fatal;
    }
    const std::uint32_t currentOrdinal =
        row.variableControlDiscreteCurrentChildOrdinal;
    if (selected.matched) {
        if (selected.childStableOrdinal == currentOrdinal) {
            const harken::VariableControlInstanceStatus advanced =
                engine.variableControlInstances.AdvanceCommittedSideBank(
                    row.variableControlInstance,
                    harken::VariableControlSide::Discrete,
                    control.discrete.lastApplied, bank);
            return advanced == harken::VariableControlInstanceStatus::Ok
                ? VariableRetargetPrepareStatus::NoChange
                : advanced == harken::VariableControlInstanceStatus::Stale
                    ? VariableRetargetPrepareStatus::Retry
                    : VariableRetargetPrepareStatus::Fatal;
        }
        return PrepareVariableControlDiscreteReplacement(
            engine, row, program, selected, bank,
            control.discrete.decision, observedAudioSequence);
    }
    const bool sourceAudioRetired = std::all_of(
        sourceSlots.begin(), sourceSlots.begin() + sourceMemberCount,
        [&](const auto slot) { return engine.ReadPlayableMember(slot).completion.resourcesRetired; });
    if (!exitSubtree && sourceAudioRetired) {
        const auto advanced = engine.variableControlInstances.AdvanceCommittedSideBank(
            row.variableControlInstance, harken::VariableControlSide::Discrete,
            control.discrete.lastApplied, bank);
        if (advanced != harken::VariableControlInstanceStatus::Ok)
            return VariableRetargetPrepareStatus::Retry;
        engine.ClearPlayableMemberReferences(base, row.variableControlDiscreteMemberCount);
        UpdateDiscreteMemberCount(engine, row, 0);
        row.variableControlDiscreteCurrentChildOrdinal = 0;
        row.variableControlDiscreteSilent = true;
        row.variableControlDiscreteHasZeroWorkCompletion = false;
        row.variableControlDiscreteZeroWorkCompletionFrame = 0;
        RefreshVariableControlZeroWorkCompletion(row);
        return VariableRetargetPrepareStatus::NoChange;
    }
    std::array<VnVoiceHandle, harken::kMaxKnownScheduleLeaves>
        exitingHandles{};
    if (currentOrdinal == 0) {
        return VariableRetargetPrepareStatus::Retry;
    }
    for (std::uint32_t index = 0; index < sourceMemberCount; ++index) {
        exitingHandles[index] =
            engine.ReadPlayableMember(sourceSlots[index]).render;
        if (engine.voices.Resolve(exitingHandles[index]) == nullptr) {
            return VariableRetargetPrepareStatus::Retry;
        }
    }

    const std::uint64_t blockFrames = engine.config.blockFrames;
    const std::uint64_t observedFrame =
        observedAudioSequence > UINT64_MAX / blockFrames
            ? UINT64_MAX
            : observedAudioSequence * blockFrames;
    const std::uint64_t configuredLead =
        engine.timelinePool.PublishLeadQuanta();
    const std::uint64_t consumerFrontier =
        engine.timelinePool.ConsumerFrontier().load(
            std::memory_order_acquire);
    const std::uint64_t catchUpBacklog =
        observedAudioSequence > consumerFrontier
            ? observedAudioSequence - consumerFrontier
            : 0;
    const std::uint64_t configuredRunway = configuredLead == UINT64_MAX
        ? UINT64_MAX
        : std::max<std::uint64_t>(4u, configuredLead + 2u);
    const std::uint64_t leadQuanta =
        configuredRunway == UINT64_MAX ||
                catchUpBacklog > UINT64_MAX - configuredRunway
            ? UINT64_MAX
            : configuredRunway + catchUpBacklog;
    const std::uint64_t leadFrames =
        leadQuanta > UINT64_MAX / blockFrames
            ? UINT64_MAX
            : leadQuanta * blockFrames;
    const std::uint64_t firstOpen =
        observedFrame > UINT64_MAX - leadFrames
            ? UINT64_MAX
            : std::max(engine.timelinePool.PublishCutoffFrame(),
                       observedFrame + leadFrames);
    const std::uint64_t cadenceFloor = std::max(
        firstOpen, row.variableControlDiscreteNextEvaluationFrame);
    std::uint64_t decisionFrame = 0;
    if (!harken::ResolveVariableControlCadenceFrame(
            row.startFrame, program.evaluationPeriodFrames,
            cadenceFloor, &decisionFrame)) {
        return VariableRetargetPrepareStatus::Fatal;
    }
    std::uint64_t clipDuration = UINT64_MAX;
    const auto clipStatus = LimitInheritedNaturalClipDuration(engine, &row, row.ownerInstance,
        decisionFrame, &clipDuration);
    if (clipStatus == harken::NaturalClipStartStatus::Invalid) return VariableRetargetPrepareStatus::Fatal;
    if (clipStatus == harken::NaturalClipStartStatus::Ended) return VariableRetargetPrepareStatus::NoChange;
    std::array<harken::ScheduledEventInput,
               harken::kMaxKnownScheduleLeaves> preflightEvents{};
    std::array<harken::TransactionRequest,
               harken::kMaxKnownScheduleLeaves> preflightTransactions{};
    for (std::uint32_t index = 0; index < sourceMemberCount; ++index) {
        preflightEvents[index].executeFrame = decisionFrame;
        preflightTransactions[index].transactionId = index + 1u;
        preflightTransactions[index].transportEpoch =
            engine.timelinePool.Epoch();
        preflightTransactions[index].events = &preflightEvents[index];
        preflightTransactions[index].eventCount = 1;
    }
    if (decisionFrame >= engine.timelinePool.WindowEndFrame() ||
        engine.timelinePool.PreflightScheduleGroupSlices(decisionFrame, 1) !=
            harken::ScheduleGroupReserveStatus::Committed ||
        (sourceMemberCount != 0 && engine.timelinePool.PreflightTransactionBatch(
            preflightTransactions.data(), sourceMemberCount,
            engine.timelinePool.PublishCutoffFrame()) !=
            harken::ReserveRefusal::None) ||
        sourceMemberCount > engine.config.maxArmsPerGroup ||
        !engine.timelineArms.PrepareAvailable(sourceMemberCount) ||
        !engine.armGroups.PrepareAvailable(1u) ||
        !AtomicBatchFitsCapacities(engine, sourceMemberCount) ||
        !AdmitCommandBatch(engine, sourceMemberCount)) {
        return VariableRetargetPrepareStatus::Retry;
    }

    if (!PrepareDiscreteRetargetStorage(engine, row, sourceMemberCount, sourceMemberCount, 0, 0))
        return VariableRetargetPrepareStatus::Retry;

    PreparedTimelineStarts starts(engine);
    harken::DecisionToken decision{};
    harken::LogicCommitSequence ticket = 0;
    std::array<harken::TimelineArmToken, harken::kMaxKnownScheduleLeaves>
        exitingArms{};
    std::uint32_t exitingArmCount = 0;
    harken::ArmGroupToken group{};
    bool sidePrepared = false;
    const auto rollback = [&]() {
        starts.Cancel();
        RestorePreparedVariableSide(engine, row, harken::VariableControlSide::Discrete,
            decision, control.discrete.decision, sidePrepared);
        if (decision.Valid()) {
            (void)engine.decisions.Cancel(decision);
            (void)engine.decisions.ReclaimCancelled(decision);
        }
    };
    if (!ReserveQueueDecision(engine, row, &decision, &ticket)) {
        rollback();
        return VariableRetargetPrepareStatus::Retry;
    }
    if (!starts.PrepareDecision(row.rootInstance, decisionFrame, decision)) {
        rollback();
        return VariableRetargetPrepareStatus::Retry;
    }
    const harken::PlayableInstanceView instance =
        engine.playableInstances.Classify(row.rootInstance);
    const std::uint64_t armDeadline =
        (decisionFrame / blockFrames) * blockFrames;
    if (!instance.live) {
        rollback();
        return VariableRetargetPrepareStatus::Retry;
    }
    for (; exitingArmCount < sourceMemberCount; ++exitingArmCount) {
        const VnVoiceHandle render = exitingHandles[exitingArmCount];
        if (!starts.PrepareControlArm(
                static_cast<std::uint32_t>(render),
                static_cast<std::uint32_t>(render >> 32), decisionFrame,
                armDeadline, row.rootInstance,
                engine.ReadPlayableMember(
                    sourceSlots[exitingArmCount]).voice.Facts().target,
                harken::ParentAudioGroupRef{decision},
                static_cast<std::uint16_t>(exitingArmCount),
                &exitingArms[exitingArmCount])) {
            rollback();
            return VariableRetargetPrepareStatus::Retry;
        }
    }
    if (!starts.PrepareArmGroup(
            decision, exitingArms.data(),
            static_cast<std::uint16_t>(sourceMemberCount), &group)) {
        rollback();
        return VariableRetargetPrepareStatus::Retry;
    }
    harken::DecisionToken superseded{};
    const auto prepareStatus =
        engine.variableControlInstances.PrepareNewerSide(
            row.variableControlInstance,
            harken::VariableControlSide::Discrete, decision, bank,
            &superseded);
    sidePrepared = prepareStatus == harken::VariableControlInstanceStatus::Ok;
    if (!sidePrepared ||
        superseded.slot != control.discrete.decision.slot ||
        superseded.generation != control.discrete.decision.generation) {
        rollback();
        return prepareStatus == harken::VariableControlInstanceStatus::Capacity
            ? VariableRetargetPrepareStatus::FatalGenerationExhausted : VariableRetargetPrepareStatus::Fatal;
    }

    for (std::uint32_t index = 0; index < sourceMemberCount; ++index) {
        auto& stop = row.DiscreteRetargetStorage().payloads[index];
        stop.kind = harken::TimelineEventKind::Stop;
        stop.reserved = harken::kTimelineEventTransientControlArm;
        stop.target = engine.ReadPlayableMember(sourceSlots[index]).voice.Facts().target;
        stop.envelopeEndFrame = decisionFrame;
        auto& event = row.DiscreteRetargetStorage().events[index];
        event.logicCommitSequence = ticket;
        event.eventIndex = index;
        event.transactionOrdinal = index;
        event.subeventPhase = 50;
        event.armToken = exitingArms[index];
        auto& runtime =
            row.DiscreteRetargetStorage().runtimePrograms[index];
        runtime.generation = row.rootInstance;
        runtime.payloads =
            row.DiscreteRetargetStorage().payloads.data() + index;
        runtime.payloadCount = 1;
        auto& schedule =
            row.DiscreteRetargetStorage().schedules[index];
        schedule.ownerInstance = row.rootInstance;
        schedule.ownerInstanceScheduleEpoch = instance.scheduleEpoch;
        schedule.transactionId = ticket;
        schedule.entryAnchorFrame = decisionFrame;
        schedule.events =
            row.DiscreteRetargetStorage().events.data() + index;
        schedule.eventCount = 1;
        schedule.runtimeProgram = {row.rootInstance, &runtime};
        schedule.armToken = exitingArms[index];
    }
    row.VariableControlDiscreteRetargetRuntimeProgram() = {};
    row.VariableControlDiscreteRetargetRuntimeProgram().generation =
        row.rootInstance;
    row.VariableControlDiscreteRetargetRuntimeProgram().payloads =
        row.DiscreteRetargetStorage().payloads.data();
    row.VariableControlDiscreteRetargetRuntimeProgram().payloadCount =
        sourceMemberCount;
    row.VariableControlDiscreteRetargetSchedule() = {};
    row.VariableControlDiscreteRetargetSchedule().ownerInstance =
        row.rootInstance;
    row.VariableControlDiscreteRetargetSchedule().
        ownerInstanceScheduleEpoch = instance.scheduleEpoch;
    row.VariableControlDiscreteRetargetSchedule().transactionId = ticket;
    row.VariableControlDiscreteRetargetSchedule().entryAnchorFrame =
        decisionFrame;
    row.VariableControlDiscreteRetargetSchedule().events =
        row.DiscreteRetargetStorage().events.data();
    row.VariableControlDiscreteRetargetSchedule().eventCount =
        sourceMemberCount;
    row.VariableControlDiscreteRetargetSchedule().runtimeProgram = {
        row.rootInstance,
        &row.VariableControlDiscreteRetargetRuntimeProgram()};
    row.VariableControlDiscreteRetargetSchedule().armToken = exitingArms[0];
    bool postedAll = true;
    for (std::uint32_t index = 0; index < sourceMemberCount; ++index) {
        postedAll = postedAll && starts.PrepareProgram(
            row.DiscreteRetargetStorage().schedules[index]);
    }
    harken::ScheduleGroupSliceInput slice{};
    slice.executeFrame = decisionFrame;
    slice.decision = decision;
    slice.members = exitingArms.data();
    slice.memberCount = static_cast<std::uint16_t>(sourceMemberCount);
    slice.sourceControlCount =
        static_cast<std::uint16_t>(sourceMemberCount);
    if (!postedAll ||
        !starts.PrepareGroup(slice)) {
        rollback();
        return starts.PermanentFailure() ? FatalRetarget(starts.FailureCategory())
                                         : VariableRetargetPrepareStatus::Retry;
    }
    std::uint32_t page = 0;
    const harken::HorizonPageHeader* header = nullptr;
    if (!engine.timelinePool.PageForFrame(decisionFrame, &page) ||
        page == UINT32_MAX ||
        (header = engine.timelinePool.Page(page)) == nullptr ||
        header->pageGeneration == 0 ||
        header->pageGeneration > UINT32_MAX) {
engine.RequireRecreation(header != nullptr && header->pageGeneration > UINT32_MAX ? VN_RUNTIME_FAULT_GENERATION_EXHAUSTED : VN_RUNTIME_FAULT_INTERNAL_STATE);
        rollback();
        return VariableRetargetPrepareStatus::Fatal;
    }
    std::array<harken::CommandRecord, harken::kMaxKnownScheduleLeaves>
        commands{};
    for (std::uint32_t index = 0; index < sourceMemberCount; ++index) {
        harken::CommandRecord& command = commands[index];
        const harken::TimelineArmToken arm = exitingArms[index];
        const VnVoiceHandle render = exitingHandles[index];
        command.opcode = harken::kOpcodePlay;
        command.payload.play.batch.batchVersion =
            harken::kPlayLedBatchVersion;
        command.payload.play.batch.batchKind =
            harken::PlayLedBatchKind::TimelineControlArm;
        command.payload.play.batch.batchCommandCount = 1;
        command.payload.play.batch.armToken =
            (static_cast<std::uint64_t>(arm.generation) << 32) |
            arm.slot;
        command.payload.play.handle = render;
        command.payload.play.sourceIdentity = render;
    }
    for (std::uint32_t index = 0; index < sourceMemberCount; ++index) {
        if (!starts.AddCommand(commands[index])) {
            rollback();
            return VariableRetargetPrepareStatus::Retry;
        }
    }
    if (!starts.ReserveCommands()) {
        rollback();
        return VariableRetargetPrepareStatus::Retry;
    }
    if (!starts.PrepareServiceFrontier(row, decision, ticket) || !starts.Commit(ticket)) {
        rollback();
engine.RequireRecreation(starts.FailureCategory());
        return VariableRetargetPrepareStatus::Fatal;
    }

    row.VariablePayload().variableControlDiscreteRetargetDecision = decision;
    row.VariablePayload().variableControlDiscreteRetargetTransition = {};
    row.VariablePayload().variableControlDiscreteRetargetTicket = ticket;
    row.VariablePayload().variableControlDiscreteRetargetBank = bank;
    row.VariablePayload().variableControlDiscreteRetargetArm = exitingArms[0];
    row.VariablePayload().variableControlDiscreteRetargetEnteringArm = {};
    std::ranges::fill(row.DiscreteRetargetStorage().groupArms, harken::TimelineArmToken{});
    for (std::uint32_t index = 0; index < sourceMemberCount; ++index) {
        row.DiscreteRetargetStorage().groupArms[index] =
            exitingArms[index];
    }
    row.VariablePayload().variableControlDiscreteRetargetGroupMemberCount = sourceMemberCount;
    row.VariablePayload().variableControlDiscreteRetargetSourceMemberCount = sourceMemberCount;
    row.VariablePayload().variableControlDiscreteRetargetTargetMemberCount = 0;
    row.VariablePayload().variableControlDiscreteRetargetDesiredChildOrdinal = 0;
    row.VariablePayload().variableControlDiscreteRetargetArmGroup = group;
    row.VariablePayload().variableControlDiscreteRetargetPages = {
        page + 1u,
        static_cast<std::uint32_t>(header->pageGeneration)};
    row.VariableControlDiscreteRetargetSlice() = {
        decisionFrame / engine.config.blockFrames,
        header->pageGeneration, decision, 0};
    row.VariablePayload().variableControlDiscreteRetargetFrame = decisionFrame;
    row.VariablePayload().variableControlDiscreteRetargetEndFrame = decisionFrame;
    row.variableControlDiscreteRetargetHasZeroWorkCompletion = false;
    row.VariablePayload().variableControlDiscreteRetargetZeroWorkCompletionFrame = 0;
    row.variableControlDiscreteRetargetPrepared = true;
    row.variableControlDiscreteRetargetDecisionCommitted = false;
    row.variableControlDiscreteRetargetApplied = false;
    row.variableControlDiscreteRetargetCleanupStarted = false;
    row.variableControlDiscreteRetargetSourceExited = false;
    row.variableControlDiscreteRetargetEntering = false;
    row.variableControlDiscreteRetargetReplacement = false;
    return VariableRetargetPrepareStatus::Prepared;
}

std::uint64_t VariableControlTargetFirstOpen(harken::Engine& engine,
    const harken::PackPartitionLease& lease, const MaterializedScheduleSet& target,
    std::uint64_t firstOpen) noexcept {
    if (lease.leaseToken == 0) return firstOpen;
    for (std::uint32_t i = 0; i < target.leafCount; ++i) {
        const auto& leaf = target.leaves[i].leaf;
        harken::PCMRegistry::PackReference media;
        if (leaf.kind == harken::PlayableKindV1::Sound &&
            engine.packs.LookupExactClosureReference(lease.resourceClosureToken, leaf.stableId,
                engine.registry, &media) == VN_OK && media.Range())
            return StreamPreparationFloor(engine, firstOpen);
    }
    return firstOpen;
}

VariableRetargetPrepareStatus PrepareVariableControlDiscreteEntry(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& program,
    std::uint64_t observedAudioSequence) noexcept {
    if (program.discreteTiming != 1 ||
        row.variableControlDiscreteMemberCount != 0 ||
        !row.variableControlDiscreteSilent ||
        program.discreteAxisCount == 0 || program.discreteAxisCount > 32) {
        return VariableRetargetPrepareStatus::Retry;
    }
    std::array<VnVariableId, 32> variableIds{};
    std::array<float, 32> values{};
    for (std::uint32_t axis = 0; axis < program.discreteAxisCount; ++axis) {
        variableIds[axis] = program.discreteAxes[axis].variableId;
    }
    harken::BankVersionToken bank{};
    if (!engine.variables.CaptureCurrentBank(
            row.variableControlEmitter, variableIds.data(),
            program.discreteAxisCount, values.data(), &bank)) {
        return VariableRetargetPrepareStatus::Retry;
    }
    harken::VariableControlInstanceSnapshot control{};
    if (!engine.variableControlInstances.Capture(
            row.variableControlInstance, &control) ||
        control.discrete.state !=
            harken::VariableControlSideState::Committed ||
        !control.discrete.lastApplied.Valid()) {
        return VariableRetargetPrepareStatus::Retry;
    }
    if (bank.slot == control.discrete.lastApplied.slot &&
        bank.generation == control.discrete.lastApplied.generation) {
        return VariableRetargetPrepareStatus::NoChange;
    }
    if (bank.slot != control.discrete.lastApplied.slot ||
        bank.generation < control.discrete.lastApplied.generation) {
        return VariableRetargetPrepareStatus::Fatal;
    }
    harken::DiscreteGridSelection selected{};
    if (harken::EvaluateDiscreteGrid(
            program, values.data(), program.discreteAxisCount,
            &selected) != harken::GridEvaluationStatus::Ok) {
        return VariableRetargetPrepareStatus::Fatal;
    }
    if (!selected.matched) {
        const harken::VariableControlInstanceStatus advanced =
            engine.variableControlInstances.AdvanceCommittedSideBank(
                row.variableControlInstance,
                harken::VariableControlSide::Discrete,
                control.discrete.lastApplied, bank);
        return advanced == harken::VariableControlInstanceStatus::Ok
            ? VariableRetargetPrepareStatus::NoChange
            : advanced == harken::VariableControlInstanceStatus::Stale
                ? VariableRetargetPrepareStatus::Retry
                : VariableRetargetPrepareStatus::Fatal;
    }

    MaterializedScheduleSet targetSchedule{};
    auto preparation = BorrowServicePreparation(engine);
    if (!preparation) return VariableRetargetPrepareStatus::Retry;
    std::array<harken::CapturedTimelineVoiceInstall, harken::kMaxKnownScheduleLeaves> capturedTargets{};
    harken::DecisionToken decision{};
    harken::LogicCommitSequence ticket = 0;
    auto& incomingTree = engine.VariableControlRetargetScratch();
    incomingTree.Reset();
    VariableControlRetargetTreeResetGuard treeGuard{&incomingTree};
    VariableControlRetargetDecisionGuard decisionGuard{
        &engine, &decision, &incomingTree};
    bool nestedTargets = false;
    bool targetReady = MaterializeVariableControlDiscreteLeafSchedule(
        engine, row, program, selected.childStableOrdinal, &targetSchedule,
        static_cast<std::uint32_t>(capturedTargets.size()));
    if (!targetReady) {
        const auto* desired =
            FindQueueChild(program, selected.childStableOrdinal);
        if (desired == nullptr ||
            desired->playable.kind != harken::PlayableKindV1::Container ||
            engine.logicCommits.TryIssue(&ticket) !=
                harken::LogicCommitCoordinator::IssueStatus::Issued) {
            return VariableRetargetPrepareStatus::Retry;
        }
        nestedTargets = true;
        if (row.Invocation().packLease.leaseToken != 0) {
            targetReady = PrepareVariableControlRetargetSelection(
                engine, row.Invocation().packPlaybackView, row, program,
                selected.childStableOrdinal, ticket, &targetSchedule, &incomingTree);
        } else {
            const auto nestedWorld =
                row.variableControlWorldUsesCurrentAuthority
                    ? engine.variables.CurrentPlayableWorld()
                    : row.VariableControlWorld();
            targetReady = PrepareVariableControlRetargetSelection(
                engine, nestedWorld, row, program,
                selected.childStableOrdinal, ticket, &targetSchedule, &incomingTree);
        }
        if (!targetReady) return VariableRetargetPrepareStatus::Retry;
    }
    const std::uint64_t blockFrames = engine.config.blockFrames;
    const std::uint64_t observedFrame =
        observedAudioSequence > UINT64_MAX / blockFrames
            ? UINT64_MAX
            : observedAudioSequence * blockFrames;
    const std::uint64_t configuredLead =
        engine.timelinePool.PublishLeadQuanta();
    const std::uint64_t consumerFrontier =
        engine.timelinePool.ConsumerFrontier().load(
            std::memory_order_acquire);
    const std::uint64_t catchUpBacklog =
        observedAudioSequence > consumerFrontier
            ? observedAudioSequence - consumerFrontier
            : 0;
    const std::uint64_t configuredRunway = configuredLead == UINT64_MAX
        ? UINT64_MAX
        : std::max<std::uint64_t>(4u, configuredLead + 2u);
    const std::uint64_t leadQuanta =
        configuredRunway == UINT64_MAX ||
                catchUpBacklog > UINT64_MAX - configuredRunway
            ? UINT64_MAX
            : configuredRunway + catchUpBacklog;
    const std::uint64_t leadFrames =
        leadQuanta > UINT64_MAX / blockFrames
            ? UINT64_MAX
            : leadQuanta * blockFrames;
    const std::uint64_t firstOpen =
        observedFrame > UINT64_MAX - leadFrames
            ? UINT64_MAX
            : std::max(engine.timelinePool.PublishCutoffFrame(),
                       observedFrame + leadFrames);
    const std::uint64_t cadenceFloor = std::max(
        targetReady && (nestedTargets || !row.variableControlWorldUsesCurrentAuthority)
            ? VariableControlTargetFirstOpen(engine, row.Invocation().packLease, targetSchedule, firstOpen)
            : firstOpen, row.variableControlDiscreteNextEvaluationFrame);
    std::uint64_t decisionFrame = 0;
    if (!harken::ResolveVariableControlCadenceFrame(
            row.startFrame, program.evaluationPeriodFrames,
            cadenceFloor, &decisionFrame)) {
        return VariableRetargetPrepareStatus::Fatal;
    }
    const auto clipStatus = BoundScheduleToNaturalClip(engine, row, decisionFrame, targetSchedule);
    if (clipStatus == harken::NaturalClipStartStatus::Invalid) return VariableRetargetPrepareStatus::Fatal;
    if (clipStatus == harken::NaturalClipStartStatus::Ended) return VariableRetargetPrepareStatus::NoChange;
    if (targetSchedule.leafCount > capturedTargets.size()) return VariableRetargetPrepareStatus::Retry;
    const auto captureSpan = std::span{capturedTargets}.first(targetSchedule.leafCount);
    const bool packTargets = row.Invocation().packLease.leaseToken != 0 &&
        (nestedTargets || !row.variableControlWorldUsesCurrentAuthority);
    const auto targetWorld = row.variableControlWorldUsesCurrentAuthority
        ? engine.variables.CurrentPlayableWorld() : row.VariableControlWorld();
    const auto captureStatus = packTargets
        ? CaptureVariableControlRetargetLeafStarts(engine, row.Invocation().packPlaybackView,
            row, program, targetSchedule, captureSpan, decisionFrame)
        : CaptureVariableControlRetargetLeafStarts(engine, targetWorld,
            row, program, targetSchedule, captureSpan, decisionFrame);
    if (captureStatus != harken::PlayableStartStatus::Accepted)
        return captureStatus == harken::PlayableStartStatus::InvalidInput
            ? VariableRetargetPrepareStatus::Fatal : VariableRetargetPrepareStatus::Retry;
    std::uint32_t enteringCommandCount = 0;
    for (std::uint32_t index = 0; index < targetSchedule.leafCount;
         ++index) {
        std::uint32_t demand = 0;
        if (TimelineVoiceStartCommandBudget(capturedTargets[index].Input(), &demand) != VN_OK) {
            return VariableRetargetPrepareStatus::Fatal;
        }
        if (demand > UINT32_MAX - enteringCommandCount) {
            return VariableRetargetPrepareStatus::Fatal;
        }
        enteringCommandCount += demand;
    }

    std::uint64_t targetZeroWorkCompletionFrame = 0;
    if (!ResolveZeroWorkCompletionFrame(
            targetSchedule, decisionFrame,
            &targetZeroWorkCompletionFrame)) {
        return VariableRetargetPrepareStatus::Fatal;
    }
    for (std::uint32_t index = 0; index < targetSchedule.leafCount;
         ++index) {
        if (targetSchedule.leaves[index].startOffsetFrames >
            UINT64_MAX - decisionFrame) {
            return VariableRetargetPrepareStatus::Fatal;
        }
    }
    if (decisionFrame >= engine.timelinePool.WindowEndFrame() ||
        engine.timelinePool.PreflightScheduleGroupSlices(decisionFrame, 1) !=
            harken::ScheduleGroupReserveStatus::Committed ||
        targetSchedule.leafCount > engine.config.maxArmsPerGroup ||
        !engine.timelineArms.PrepareAvailable(targetSchedule.leafCount) ||
        !engine.armGroups.PrepareAvailable(1u) ||
        (targetSchedule.leafCount != 0 && PreflightCapturedScheduleLeafStarts(
            engine, targetSchedule, captureSpan,
            decisionFrame, false) != harken::PlayableStartStatus::Accepted) ||
        !AdmitCommandBatch(engine, enteringCommandCount)) {
        return VariableRetargetPrepareStatus::Retry;
    }
    std::array<harken::ScheduledEventInput,
               harken::kMaxKnownScheduleLeaves> preflightEvents{};
    std::array<harken::TransactionRequest,
               harken::kMaxKnownScheduleLeaves> preflightTransactions{};
    for (std::uint32_t index = 0; index < targetSchedule.leafCount;
         ++index) {
        preflightEvents[index].executeFrame =
            decisionFrame + targetSchedule.leaves[index].startOffsetFrames;
        preflightTransactions[index].transactionId = index + 1u;
        preflightTransactions[index].transportEpoch =
            engine.timelinePool.Epoch();
        preflightTransactions[index].events = &preflightEvents[index];
        preflightTransactions[index].eventCount = 1;
    }
    if (engine.timelinePool.PreflightTransactionBatch(
            preflightTransactions.data(), targetSchedule.leafCount,
            engine.timelinePool.PublishCutoffFrame()) !=
        harken::ReserveRefusal::None) {
        return VariableRetargetPrepareStatus::Retry;
    }

    if (!decision.Valid() &&
        !ReserveQueueDecision(engine, row, &decision, &ticket, {}, 1,
                              ticket)) {
        return VariableRetargetPrepareStatus::Retry;
    }
    decisionGuard.Release();
    PreparedTimelineStarts starts(engine);
    const harken::PlayableInstanceView instance =
        engine.playableInstances.Classify(row.rootInstance);
    harken::PreparedPlayableInstance incomingChildPrepared{};
    std::array<harken::PreparedPlayableInstance,
               harken::kMaxKnownScheduleLeaves> incomingLeafPrepared{};
    std::array<harken::PlayableInstanceHandle,
               harken::kMaxKnownScheduleLeaves> incomingLeaves{};
    harken::PlayableInstanceHandle incomingChild = 0;
    std::uint64_t incomingChildEpoch = 0;
    std::array<std::uint64_t, harken::kMaxKnownScheduleLeaves>
        incomingLeafEpochs{};
    std::uint32_t incomingLeafCount = targetSchedule.leafCount;
    std::uint32_t incomingLeafCommittedCount = 0;
    bool incomingChildCommitted = false;
    bool sidePrepared = false;
    std::array<std::size_t, harken::kMaxKnownScheduleLeaves> targetSlots{};
    std::array<harken::EnginePlayableServiceRow*, harken::kMaxKnownScheduleLeaves> targetOwners{};
    std::array<harken::EnginePlayableMemberReference, harken::kMaxKnownScheduleLeaves> priorReferences{};
    std::array<harken::ProgramView*, harken::kMaxKnownScheduleLeaves> targetPrograms{};
    std::uint32_t targetStorageCount = 0;
    const auto cancelIncomingPrepared = [&]() noexcept {
        starts.Cancel();
        if (!CancelPreparedMemberStorage(engine, row.scheduleStorageBase, targetStorageCount,
                targetSlots, priorReferences)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return;
        }
        targetStorageCount = 0;
        if (incomingChildCommitted && incomingChild != 0) {
            RetirePlayableInstanceTree(
                engine, incomingChild,
                harken::PlayableTerminalKind::ParentCancellation);
            incomingChildCommitted = false;
        }
        if (!CancelVariableControlRetargetSubtree(
                engine, &incomingTree, incomingLeafPrepared)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return;
        }
        for (std::uint32_t index = incomingLeafCount; index-- > 0;) {
            if (incomingLeafPrepared[index].Valid()) {
                (void)engine.playableInstances.CancelPrepared(
                    &incomingLeafPrepared[index]);
            }
        }
        for (std::uint32_t index = incomingLeafCommittedCount; index-- > 0;) {
            RetirePlayableInstanceTree(
                engine, incomingLeaves[index],
                harken::PlayableTerminalKind::ParentCancellation);
        }
        if (incomingTree.queueSuccessor.Valid()) {
            (void)engine.playableInstances.CancelPrepared(
                &incomingTree.queueSuccessor);
        }
        for (std::uint32_t index = incomingTree.selectionPlayCount;
             index-- > 0;) {
            if (incomingTree.selectionPlays[index].Valid()) {
                (void)engine.selectionMemory.CancelPreparedPlay(
                    &incomingTree.selectionPlays[index]);
            }
        }
        incomingTree.selectionPlayCount = 0;
        if (incomingChildPrepared.Valid()) {
            (void)engine.playableInstances.CancelPrepared(
                &incomingChildPrepared);
        }
        RestorePreparedVariableSide(engine, row, harken::VariableControlSide::Discrete,
            decision, control.discrete.decision, sidePrepared);
    };
    std::array<TimelineVoiceInstallResult,
               harken::kMaxKnownScheduleLeaves> installedTargets{};
    std::uint32_t installedTargetCount = 0;
    const auto* desired = FindQueueChild(program, selected.childStableOrdinal);
    if (!instance.live || desired == nullptr) {
        cancelIncomingPrepared();
        starts.Cancel();
        (void)engine.decisions.Cancel(decision);
        (void)engine.decisions.ReclaimCancelled(decision);
        return VariableRetargetPrepareStatus::Retry;
    }
    const harken::PlayableKind desiredKind =
        desired->playable.kind == harken::PlayableKindV1::Track
            ? harken::PlayableKind::Track
            : desired->playable.kind == harken::PlayableKindV1::Segment
                  ? harken::PlayableKind::Segment
                  : desired->playable.kind == harken::PlayableKindV1::Container
                        ? harken::PlayableKind::Container
                        : harken::PlayableKind::Sound;
    if (!engine.playableInstances.PrepareAcquire(
            desiredKind, row.rootInstance, &incomingChildPrepared)) {
        starts.Cancel();
        (void)engine.decisions.Cancel(decision);
        (void)engine.decisions.ReclaimCancelled(decision);
        return VariableRetargetPrepareStatus::Retry;
    }
    ObservePreparedContent(engine, incomingChildPrepared,
        MonitorVariableControlContentFor(engine, row, desired->playable));
    incomingChild = incomingChildPrepared.Handle();
    incomingChildEpoch = incomingChildPrepared.ScheduleEpoch();
    if (desiredKind == harken::PlayableKind::Container) {
        bool prepared = false;
        if (row.Invocation().packLease.leaseToken != 0) {
            prepared = PrepareVariableControlRetargetSubtree(
                engine, row, row.Invocation().packPlaybackView, program, *desired,
                targetSchedule, incomingChildPrepared, incomingLeafPrepared,
                0, bank, decisionFrame, &incomingTree);
        } else {
            const auto nestedWorld = row.variableControlWorldUsesCurrentAuthority
                ? engine.variables.CurrentPlayableWorld()
                : row.VariableControlWorld();
            prepared = PrepareVariableControlRetargetSubtree(
                engine, row, nestedWorld, program, *desired, targetSchedule,
                incomingChildPrepared, incomingLeafPrepared, 0, bank,
                decisionFrame, &incomingTree);
        }
        if (!prepared) {
            cancelIncomingPrepared();
            starts.Cancel();
        (void)engine.decisions.Cancel(decision);
            (void)engine.decisions.ReclaimCancelled(decision);
            return VariableRetargetPrepareStatus::Retry;
        }
        for (std::uint32_t index = 0; index < incomingLeafCount; ++index) {
            if (!incomingLeafPrepared[index].Valid()) {
                cancelIncomingPrepared();
                starts.Cancel();
        (void)engine.decisions.Cancel(decision);
                (void)engine.decisions.ReclaimCancelled(decision);
                return VariableRetargetPrepareStatus::Retry;
            }
            incomingLeaves[index] = incomingLeafPrepared[index].Handle();
            incomingLeafEpochs[index] =
                incomingLeafPrepared[index].ScheduleEpoch();
        }
    } else {
      for (std::uint32_t index = 0; index < incomingLeafCount; ++index) {
        if (desiredKind == harken::PlayableKind::Track ||
            desiredKind == harken::PlayableKind::Segment) {
            if (!engine.playableInstances.PrepareAcquire(
                    harken::PlayableKind::Sound,
                    incomingChildPrepared.Handle(),
                    &incomingLeafPrepared[index])) {
                cancelIncomingPrepared();
                starts.Cancel();
        (void)engine.decisions.Cancel(decision);
                (void)engine.decisions.ReclaimCancelled(decision);
                return VariableRetargetPrepareStatus::Retry;
            }
            ObservePreparedContent(engine, incomingLeafPrepared[index],
                MonitorVariableControlContentFor(engine, row, targetSchedule.leaves[index].leaf));
            incomingLeaves[index] = incomingLeafPrepared[index].Handle();
            incomingLeafEpochs[index] = incomingLeafPrepared[index].ScheduleEpoch();
        } else {
            incomingLeaves[index] = incomingChildPrepared.Handle();
            incomingLeafEpochs[index] = incomingChildEpoch;
        }
      }
    }
    if (!PrepareDiscreteRetargetStorage(engine, row, targetSchedule.leafCount,
            targetSchedule.leafCount, 0, 0, &incomingTree, incomingLeafCount)) {
        cancelIncomingPrepared();
        (void)engine.decisions.Cancel(decision);
        (void)engine.decisions.ReclaimCancelled(decision);
        return VariableRetargetPrepareStatus::Retry;
    }
    if (instance.live) {
        for (; installedTargetCount < targetSchedule.leafCount;
             ++installedTargetCount) {
            const auto index = installedTargetCount;
            const auto logicalSlot = row.scheduleStorageBase + index;
            priorReferences[index] = engine.ReadPlayableMemberReference(logicalSlot);
            auto* resourceOwner = ResolvePreparedResourceService(engine, row, incomingLeaves[index],
                incomingLeafPrepared, std::array{incomingChildPrepared}, incomingTree.nestedInstances);
            if (resourceOwner == nullptr || !PreparePlayableMemberStorage(engine, *resourceOwner,
                    logicalSlot, incomingLeaves[index], incomingLeafEpochs[index], &targetSlots[index])) break;
            targetOwners[index] = resourceOwner;
            ++targetStorageCount;
            installedTargets[installedTargetCount] =
                InstallTimelineVoiceStart(
                    engine, capturedTargets[installedTargetCount].Input(),
                    incomingLeaves[installedTargetCount],
                    decisionFrame +
                        targetSchedule.leaves[installedTargetCount].startOffsetFrames,
                    row.rootInstance, row.rootInstance, nullptr, nullptr,
                    harken::ParentAudioGroupRef{decision},
                    static_cast<std::uint16_t>(installedTargetCount),
                    nullptr, starts.At(installedTargetCount), nullptr, resourceOwner);
            if (installedTargets[installedTargetCount].status != VN_OK) {
                break;
            }
        }
    }
    harken::ArmGroupToken group{};
    std::array<harken::TimelineArmToken,
               harken::kMaxKnownScheduleLeaves> groupArms{};
    for (std::uint32_t index = 0; index < installedTargetCount; ++index) {
        groupArms[index] = installedTargets[index].armToken;
    }
    if (!instance.live ||
        installedTargetCount != targetSchedule.leafCount ||
        !starts.PrepareArmGroup(
            decision, groupArms.data(),
            static_cast<std::uint16_t>(targetSchedule.leafCount),
            &group)) {
        starts.Cancel();
        (void)engine.decisions.Cancel(decision);
        (void)engine.decisions.ReclaimCancelled(decision);
        cancelIncomingPrepared();
        return VariableRetargetPrepareStatus::Retry;
    }
    harken::DecisionToken superseded{};
    const auto prepareStatus =
        engine.variableControlInstances.PrepareNewerSide(
            row.variableControlInstance,
            harken::VariableControlSide::Discrete, decision, bank,
            &superseded);
    sidePrepared = prepareStatus == harken::VariableControlInstanceStatus::Ok;
    if (!sidePrepared ||
        (control.discrete.decision.Valid()
             ? superseded.slot != control.discrete.decision.slot ||
                   superseded.generation !=
                       control.discrete.decision.generation
             : superseded.Valid())) {
engine.RequireRecreation(prepareStatus == harken::VariableControlInstanceStatus::Capacity
    ? VN_RUNTIME_FAULT_GENERATION_EXHAUSTED : VN_RUNTIME_FAULT_INTERNAL_STATE);
        cancelIncomingPrepared();
        starts.Cancel();
        (void)engine.decisions.Cancel(decision);
        (void)engine.decisions.ReclaimCancelled(decision);
        return VariableRetargetPrepareStatus::Fatal;
    }

    for (std::uint32_t index = 0; index < targetSchedule.leafCount;
         ++index) {
        auto& owner = *targetOwners[index];
        auto* record = &owner == &row ? nullptr : engine.AcquireMemberProgram(owner,
            engine.ReadPlayableMemberReference(row.scheduleStorageBase + index));
        if (&owner != &row && record == nullptr) {
            cancelIncomingPrepared();
            (void)engine.decisions.Cancel(decision);
            (void)engine.decisions.ReclaimCancelled(decision);
            return VariableRetargetPrepareStatus::Retry;
        }
        auto& payload = &owner == &row ? row.DiscreteRetargetStorage().payloads[index]
            : record->payloads[0];
        payload = {};
        payload.kind = harken::TimelineEventKind::Start;
        payload.reserved = harken::kTimelineEventTransientStartArm;
        payload.target = capturedTargets[index].Facts().target;
        auto& event = &owner == &row ? row.DiscreteRetargetStorage().events[index]
            : record->events[0];
        event = {};
        event.logicCommitSequence = ticket;
        event.eventIndex = index;
        event.transactionOrdinal = index;
        event.subeventPhase = 20;
        event.armToken = installedTargets[index].armToken;
        auto& runtime = &owner == &row ? row.DiscreteRetargetStorage().runtimePrograms[index]
            : record->runtime;
        runtime = {};
        if (record != nullptr) runtime.readFence = &record->readFence;
        runtime.generation = incomingLeaves[index];
        runtime.payloads = &payload;
        runtime.payloadCount = 1;
        auto& schedule = &owner == &row ? row.DiscreteRetargetStorage().schedules[index]
            : record->schedule;
        schedule = {};
        targetPrograms[index] = &schedule;
        schedule.ownerInstance = incomingLeaves[index];
        schedule.ownerInstanceScheduleEpoch = incomingLeafEpochs[index];
        schedule.transactionId = ticket;
        schedule.entryAnchorFrame =
            decisionFrame + targetSchedule.leaves[index].startOffsetFrames;
        schedule.events = &event;
        schedule.eventCount = 1;
        schedule.runtimeProgram = {schedule.ownerInstance, &runtime};
        schedule.armToken = installedTargets[index].armToken;
        if (!BindVariableControlRetargetFrontierLeaf(engine, row, owner, targetSchedule.leaves[index], installedTargets[index],
                schedule, row.scheduleStorageBase + index) ||
            !BindRetargetQueueSound(engine, owner, targetSchedule.leaves[index], capturedTargets[index],
                starts.At(index), targetSlots[index], schedule.entryAnchorFrame)) {
            starts.Cancel();
            cancelIncomingPrepared();
            (void)engine.decisions.Cancel(decision);
            (void)engine.decisions.ReclaimCancelled(decision);
            return VariableRetargetPrepareStatus::Retry;
        }
    }
    row.VariableControlDiscreteRetargetRuntimeProgram() = {};
    row.VariableControlDiscreteRetargetRuntimeProgram().generation =
        row.rootInstance;
    row.VariableControlDiscreteRetargetRuntimeProgram().payloads =
        row.DiscreteRetargetStorage().payloads.data();
    row.VariableControlDiscreteRetargetRuntimeProgram().payloadCount =
        targetSchedule.leafCount;
    row.VariableControlDiscreteRetargetSchedule() = {};
    row.VariableControlDiscreteRetargetSchedule().ownerInstance =
        row.rootInstance;
    row.VariableControlDiscreteRetargetSchedule().
        ownerInstanceScheduleEpoch = instance.scheduleEpoch;
    row.VariableControlDiscreteRetargetSchedule().transactionId = ticket;
    row.VariableControlDiscreteRetargetSchedule().entryAnchorFrame =
        decisionFrame;
    row.VariableControlDiscreteRetargetSchedule().events =
        row.DiscreteRetargetStorage().events.data();
    row.VariableControlDiscreteRetargetSchedule().eventCount =
        targetSchedule.leafCount;
    row.VariableControlDiscreteRetargetSchedule().runtimeProgram = {
        row.rootInstance,
        &row.VariableControlDiscreteRetargetRuntimeProgram()};
    row.VariableControlDiscreteRetargetSchedule().armToken =
        targetSchedule.leafCount == 0
            ? harken::TimelineArmToken{}
            : installedTargets[0].armToken;
    bool postedAll = true;
    for (std::uint32_t index = 0; index < targetSchedule.leafCount; ++index) {
        postedAll = postedAll && starts.PrepareProgram(*targetPrograms[index]);
    }
    harken::ScheduleGroupSliceInput slice{};
    slice.executeFrame = decisionFrame;
    slice.decision = decision;
    slice.members = groupArms.data();
    slice.memberCount =
        static_cast<std::uint16_t>(targetSchedule.leafCount);
    if (!postedAll ||
        !starts.PrepareGroup(slice) ||
        !PrepareRetargetNestedDecisions(starts, row.rootInstance, decisionFrame, incomingTree) ||
        !starts.PrepareServiceFrontier(row, decision, ticket) ||
        !starts.ReserveCommands()) {
        cancelIncomingPrepared();
        (void)engine.decisions.Cancel(decision);
        (void)engine.decisions.ReclaimCancelled(decision);
        return starts.PermanentFailure() ? FatalRetarget(starts.FailureCategory())
                                         : VariableRetargetPrepareStatus::Retry;
    }
    std::uint32_t page = 0;
    const harken::HorizonPageHeader* header = nullptr;
    if (!engine.timelinePool.PageForFrame(decisionFrame, &page) ||
        page == UINT32_MAX ||
        (header = engine.timelinePool.Page(page)) == nullptr ||
        header->pageGeneration == 0 ||
        header->pageGeneration > UINT32_MAX) {
engine.RequireRecreation(header != nullptr && header->pageGeneration > UINT32_MAX ? VN_RUNTIME_FAULT_GENERATION_EXHAUSTED : VN_RUNTIME_FAULT_INTERNAL_STATE);
        cancelIncomingPrepared();
        starts.Cancel();
        (void)engine.decisions.Cancel(decision);
        (void)engine.decisions.ReclaimCancelled(decision);
        return VariableRetargetPrepareStatus::Fatal;
    }

    if (!engine.playableInstances.CommitPrepared(&incomingChildPrepared)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        cancelIncomingPrepared();
        starts.Cancel();
        (void)engine.decisions.Cancel(decision);
        (void)engine.decisions.ReclaimCancelled(decision);
        return VariableRetargetPrepareStatus::Fatal;
    }
    incomingChildCommitted = true;
    if (desiredKind == harken::PlayableKind::Container) {
        if (!CommitVariableControlRetargetSubtree(
                engine, &incomingTree, incomingLeafPrepared, ticket, starts)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            cancelIncomingPrepared();
            starts.Cancel();
        (void)engine.decisions.Cancel(decision);
            (void)engine.decisions.ReclaimCancelled(decision);
            return VariableRetargetPrepareStatus::Fatal;
        }
    } else {
        for (std::uint32_t index = 0; index < incomingLeafCount; ++index) {
            if (incomingLeafPrepared[index].Valid() &&
                !engine.playableInstances.CommitPrepared(
                    &incomingLeafPrepared[index])) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                cancelIncomingPrepared();
                starts.Cancel();
        (void)engine.decisions.Cancel(decision);
                (void)engine.decisions.ReclaimCancelled(decision);
                return VariableRetargetPrepareStatus::Fatal;
            }
            ++incomingLeafCommittedCount;
        }
    }
    if (!starts.Commit(ticket)) {
        cancelIncomingPrepared();
        (void)engine.decisions.Cancel(decision);
        (void)engine.decisions.ReclaimCancelled(decision);
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return VariableRetargetPrepareStatus::Fatal;
    }
    const std::size_t base = row.scheduleStorageBase;
    for (std::uint32_t index = 0; index < targetSchedule.leafCount;
         ++index) {
        const std::size_t slot = targetSlots[index];
        engine.MutablePlayableMember(slot).voice = std::move(capturedTargets[index]);
        engine.MutablePlayableMember(slot).leaf = targetSchedule.leaves[index].leaf;
        engine.MutablePlayableMember(slot).arm = installedTargets[index].armToken;
        engine.MutablePlayableMember(slot).release = installedTargets[index].releaseObserver;
        engine.SetPlayableMemberCompletion(slot,
            {incomingLeaves[index], incomingLeafEpochs[index], installedTargets[index].sourceTerminal});
        engine.MutablePlayableMember(slot).monitorSelection = installedTargets[index].monitorSelection;
        engine.MutablePlayableMember(slot).render =
            installedTargets[index].renderHandle;
        engine.MutablePlayableMember(slot).startFrame =
            decisionFrame + targetSchedule.leaves[index].startOffsetFrames;
        engine.MutablePlayableMember(slot).dynamic = 1;
    }
    row.scheduleLeafCount =
        targetSchedule.leafCount + row.variableControlContinuousMemberCount;

    row.VariablePayload().variableControlDiscreteRetargetIncomingChild = incomingChild;
    row.VariablePayload().variableControlDiscreteRetargetIncomingChildEpoch = incomingChildEpoch;
    row.VariablePayload().variableControlDiscreteRetargetIncomingLeafCount = incomingLeafCount;
    for (std::uint32_t index = 0; index < incomingLeafCount; ++index) {
        row.VariableControlRetargetIncoming().leaves[index].handle =
            incomingLeaves[index];
        row.VariableControlRetargetIncoming().leaves[index].epoch =
            incomingLeafEpochs[index];
    }
    row.VariablePayload().variableControlDiscreteRetargetIncomingNestedCount =
        incomingTree.nestedCount;
    row.VariablePayload().variableControlDiscreteRetargetIncomingNestedVariableControlCount =
        incomingTree.nestedVariableControlCount;
    row.VariablePayload().variableControlDiscreteRetargetIncomingContainerCount =
        incomingTree.containerCount;
    for (std::uint32_t index = 0; index < incomingTree.nestedCount; ++index) {
        row.VariableControlRetargetIncoming().nestedInstances[index] =
            incomingTree.nestedInstances[index].Handle();
    }
    for (std::uint32_t index = 0; index < incomingTree.containerCount;
         ++index) {
        row.VariableControlRetargetIncoming().containers[index].handle =
            incomingTree.containerInstances[index];
        row.VariableControlRetargetIncoming().containers[index].epoch =
            engine.playableInstances.Classify(
                incomingTree.containerInstances[index]).scheduleEpoch;
    }
    for (std::uint32_t index = 0;
         index < incomingTree.nestedVariableControlCount; ++index) {
        row.VariableControlRetargetIncoming().controllers[index].instance = incomingTree.committedNestedVariableControls[index];
        row.VariableControlRetargetIncoming().controllers[index].service = incomingTree.nestedServices[index];
        row.VariableControlRetargetIncoming().controllers[index].decision = incomingTree.committedNestedVariableControlDecisions[index];
        row.VariableControlRetargetIncoming().controllers[index].continuous = incomingTree.nestedVariableControlDecisionContinuous[index];
        row.VariableControlRetargetIncoming().controllers[index].selectedOrdinal = incomingTree.nestedVariableControlSelectedChildOrdinals[index];
        row.VariableControlRetargetIncoming().controllers[index].continuationOrdinal = incomingTree.nestedVariableControlContinuationOrdinals[index];
    }
    PublishPlayableServiceOwnership(engine, &row);
    row.VariablePayload().variableControlDiscreteRetargetIncomingQueueSuccessorInstance =
        incomingTree.queueSuccessor.Valid()
            ? incomingTree.queueSuccessor.Handle()
            : 0;
    row.VariablePayload().variableControlDiscreteRetargetIncomingQueueSuccessorEpoch =
        incomingTree.queueSuccessor.Valid()
            ? incomingTree.queueSuccessor.ScheduleEpoch()
            : 0;
    row.VariablePayload().variableControlDiscreteRetargetIncomingQueueSuccessorOrdinal =
        incomingTree.queueSuccessorOrdinal;
    row.VariablePayload().variableControlDiscreteRetargetIncomingQueueOwnerInstance =
        incomingTree.queueSuccessorOwner;
    row.VariablePayload().variableControlDiscreteRetargetIncomingQueueOwnerEpoch =
        incomingTree.queueSuccessorOwnerEpoch;
    row.VariablePayload().variableControlDiscreteRetargetIncomingQueueOwnerIndex =
        incomingTree.queueOwnerContainerIndex;
    std::ranges::fill(row.VariableControlRetargetIncoming().selectionPath, harken::SelectionPathNodeV1{});
    row.VariablePayload().variableControlDiscreteRetargetIncomingSelectionCount = incomingTree.selectionCount;
    for (std::uint32_t index = 0;
         index < row.VariablePayload().variableControlDiscreteRetargetIncomingSelectionCount;
         ++index) {
        row.VariableControlRetargetIncoming().selectionPath[index] =
            incomingTree.selectionPath[index];
    }
    incomingChildCommitted = false;
    row.VariablePayload().variableControlDiscreteRetargetDecision = decision;
    row.VariablePayload().variableControlDiscreteRetargetTicket = ticket;
    row.VariablePayload().variableControlDiscreteRetargetBank = bank;
    row.VariablePayload().variableControlDiscreteRetargetArm =
        targetSchedule.leafCount == 0
            ? harken::TimelineArmToken{}
            : installedTargets[0].armToken;
    row.VariablePayload().variableControlDiscreteRetargetEnteringArm =
        row.VariablePayload().variableControlDiscreteRetargetArm;
    std::ranges::fill(row.DiscreteRetargetStorage().groupArms, harken::TimelineArmToken{});
    for (std::uint32_t index = 0; index < targetSchedule.leafCount;
         ++index) {
        row.DiscreteRetargetStorage().groupArms[index] =
            installedTargets[index].armToken;
    }
    row.VariablePayload().variableControlDiscreteRetargetGroupMemberCount =
        targetSchedule.leafCount;
    row.VariablePayload().variableControlDiscreteRetargetSourceMemberCount = 0;
    row.VariablePayload().variableControlDiscreteRetargetTargetMemberCount =
        targetSchedule.leafCount;
    row.VariablePayload().variableControlDiscreteRetargetDesiredChildOrdinal =
        selected.childStableOrdinal;
    row.VariablePayload().variableControlDiscreteRetargetArmGroup = group;
    row.VariablePayload().variableControlDiscreteRetargetPages = {
        page + 1u,
        static_cast<std::uint32_t>(header->pageGeneration)};
    row.VariableControlDiscreteRetargetSlice() = {
        decisionFrame / engine.config.blockFrames,
        header->pageGeneration, decision, 0};
    row.VariablePayload().variableControlDiscreteRetargetFrame = decisionFrame;
    row.VariablePayload().variableControlDiscreteRetargetEndFrame = decisionFrame;
    row.variableControlDiscreteRetargetHasZeroWorkCompletion =
        targetSchedule.hasZeroWorkCompletion;
    row.VariablePayload().variableControlDiscreteRetargetZeroWorkCompletionFrame =
        targetZeroWorkCompletionFrame;
    row.variableControlDiscreteRetargetPrepared = true;
    row.variableControlDiscreteRetargetDecisionCommitted = false;
    row.variableControlDiscreteRetargetApplied = false;
    row.variableControlDiscreteRetargetCleanupStarted = false;
    row.variableControlDiscreteRetargetSourceExited = false;
    row.variableControlDiscreteRetargetEntering = true;
    row.variableControlDiscreteRetargetReplacement = false;
    return VariableRetargetPrepareStatus::Prepared;
}

NativeScheduleTransitionPreparation::~NativeScheduleTransitionPreparation() {
    if (engine == nullptr || published) return;
    // Once attached, the timeline owner must return all of its originals first.
    // A failed return keeps the native owner intact for engine recreation.
    if ((cancellationDelegated && scratch != nullptr) || !Cancel()) {
        if (decisionGuard != nullptr) decisionGuard->Release();
        return;
    }
    if (transition != nullptr && transition->Valid()) {
        if (!engine->transitionInstances.CancelBeforePublication(*transition)) engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        *transition = {};
    }
}

bool NativeScheduleTransitionPreparation::Cancel() noexcept {
    if (engine == nullptr || published || scratch == nullptr) return true;
    if (FindFrontierAttempt(*engine, attempt) == scratch &&
        !ReleaseImmediateActionPlay(*engine, scratch, nullptr)) {
        engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return false;
    }
    scratch = nullptr;
    return true;
}

bool CancelNativeScheduleTransition(NativeScheduleTransitionPreparation& native) noexcept {
    return native.Cancel();
}

void DelegateNativeScheduleTransitionCancellation(NativeScheduleTransitionPreparation& native) noexcept {
    native.cancellationDelegated = true;
}

bool NativeScheduleTransitionCancellationComplete(const NativeScheduleTransitionPreparation& native) noexcept {
    return native.published || native.scratch == nullptr;
}

VariableRetargetPrepareStatus PrepareVariableControlDiscreteReplacement(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& program,
    const harken::DiscreteGridSelection& selected,
    harken::BankVersionToken bank,
    harken::DecisionToken supersededDecision,
    std::uint64_t observedAudioSequence) noexcept {
    const std::size_t base = row.scheduleStorageBase;
    std::uint32_t sourceMemberCount = row.variableControlDiscreteMemberCount;
    std::array<std::size_t, harken::kMaxKnownScheduleLeaves> sourceSlots{};
    if (!engine.ResolvePlayableMemberSlots(base, sourceMemberCount, sourceSlots))
        return VariableRetargetPrepareStatus::Fatal;
    if (row.VariablePayload().variableControlDiscreteMissedBank.slot == bank.slot &&
        row.VariablePayload().variableControlDiscreteMissedBank.generation == bank.generation &&
        row.VariablePayload().variableControlDiscreteMissedOrdinal == row.variableControlDiscreteCurrentChildOrdinal &&
        sourceMemberCount != 0 &&
        row.VariablePayload().variableControlDiscreteMissedSource == engine.ReadPlayableMember(sourceSlots[0]).completion.leafInstance)
        return VariableRetargetPrepareStatus::Retry;
    if (program.discreteTiming != 1 || !selected.matched ||
        sourceMemberCount > engine.config.maxKnownScheduleLeaves ||
        row.variableControlDiscreteSilent ||
        base + sourceMemberCount > engine.PlayableMemberCount()) {
        return VariableRetargetPrepareStatus::Retry;
    }
    std::array<VnVoiceHandle, harken::kMaxKnownScheduleLeaves>
        exitingHandles{};

    const bool deferredSchedule = [&]() noexcept {
        if (!row.variableControlWorldUsesCurrentAuthority && row.Invocation().packLease.leaseToken != 0) return false;
        const auto* selectedChild = FindQueueChild(program, selected.childStableOrdinal);
        if (selectedChild == nullptr || selectedChild->playable.kind != harken::PlayableKindV1::Segment) return false;
        const auto world = row.variableControlWorldUsesCurrentAuthority
            ? engine.variables.CurrentPlayableWorld() : row.VariableControlWorld();
        const auto segment = FindSegmentSchedule(world, selectedChild->playable);
        return segment != nullptr && UsesMusicTimeline(world, *segment);
    }();
    std::optional<MaterializedScheduleSet> scheduleStorage;
    if (!deferredSchedule) scheduleStorage.emplace();
    auto preparation = BorrowServicePreparation(engine);
    if (!preparation) return VariableRetargetPrepareStatus::Retry;
    std::optional<std::array<harken::CapturedTimelineVoiceInstall, harken::kMaxKnownScheduleLeaves>> capturedTargetStorage;
    harken::DecisionToken decision{};
    harken::LogicCommitSequence ticket = 0;
    auto& incomingTree = engine.VariableControlRetargetScratch();
    incomingTree.Reset();
    VariableControlRetargetTreeResetGuard treeGuard{&incomingTree};
    harken::TransitionInstanceToken transition{};
    VariableControlRetargetDecisionGuard decisionGuard{
        &engine, &decision, &incomingTree};
    NativeScheduleTransitionPreparation native;
    native.decisionGuard = &decisionGuard;
    bool nestedTargets = false;
    bool nativeTargets = false;
    bool targetReady = !deferredSchedule && MaterializeVariableControlDiscreteLeafSchedule(
        engine, row, program, selected.childStableOrdinal, &*scheduleStorage,
        harken::kMaxKnownScheduleLeaves);
    if (!targetReady) {
        const auto* desired =
            FindQueueChild(program, selected.childStableOrdinal);
        if (desired == nullptr) return VariableRetargetPrepareStatus::Retry;
        nativeTargets = desired->playable.kind == harken::PlayableKindV1::Track ||
            desired->playable.kind == harken::PlayableKindV1::Segment;
        if (desired->playable.kind == harken::PlayableKindV1::Container) {
            const auto needsNative = [&](const auto& world, const auto& authority) noexcept {
                const harken::ContainerProgramViewV3* wrapper = nullptr;
                return ResolveSharedContainerProgram(authority, world, desired->playable, &wrapper) && wrapper != nullptr &&
                    (wrapper->mode == harken::ContainerModeV1::Random || wrapper->mode == harken::ContainerModeV1::Sequence) &&
                    ReadPlayableLoopCount(world, desired->playable.stableId) == 1 &&
                    ContainsCompositeSelection(engine, authority, world, *wrapper);
            };
            const bool pack = !row.variableControlWorldUsesCurrentAuthority && row.Invocation().packLease.leaseToken != 0;
            const auto world = row.variableControlWorldUsesCurrentAuthority
                ? engine.variables.CurrentPlayableWorld() : row.VariableControlWorld();
            nativeTargets = pack
                ? needsNative(row.Invocation().packPlaybackView, harken::PlayableExecutionAuthority::Pack(row.Invocation().packPlaybackView))
                : needsNative(world, row.variableControlWorldUsesCurrentAuthority
                    ? harken::PlayableExecutionAuthority::Current(world) : harken::PlayableExecutionAuthority::Frozen(world));
        }
        if (nativeTargets) {
            native.engine = &engine;
            native.transition = &transition;
            if (engine.logicCommits.PrepareIssue(&native.issue) !=
                    harken::LogicCommitCoordinator::IssueStatus::Issued) return VariableRetargetPrepareStatus::Retry;
            ticket = native.issue.Sequence();
            targetReady = true;
        } else {
        if (desired->playable.kind != harken::PlayableKindV1::Container ||
            engine.logicCommits.TryIssue(&ticket) != harken::LogicCommitCoordinator::IssueStatus::Issued)
            return VariableRetargetPrepareStatus::Retry;
        nestedTargets = true;
        if (row.Invocation().packLease.leaseToken != 0) {
            targetReady = PrepareVariableControlRetargetSelection(
                engine, row.Invocation().packPlaybackView, row, program,
                selected.childStableOrdinal, ticket, &*scheduleStorage, &incomingTree);
        } else {
            const auto nestedWorld =
                row.variableControlWorldUsesCurrentAuthority
                    ? engine.variables.CurrentPlayableWorld()
                    : row.VariableControlWorld();
            targetReady = PrepareVariableControlRetargetSelection(
                engine, nestedWorld, row, program,
                selected.childStableOrdinal, ticket, &*scheduleStorage, &incomingTree);
        }
        if (!targetReady) return VariableRetargetPrepareStatus::Retry;
        }
    }
    if (base + row.variableControlDiscreteTransitionOffset +
            (scheduleStorage ? scheduleStorage->leafCount : 0u) >
            engine.PlayableMemberCount() ||
        base + row.variableControlDiscreteTransitionOffset +
            (scheduleStorage ? scheduleStorage->leafCount : 0u) >
            engine.PlayableMemberCount()) {
        return VariableRetargetPrepareStatus::Retry;
    }
    const harken::TransitionRuleViewV1* transitionRule = nullptr;
    if (program.transitionProgramIndex != UINT32_MAX) {
        const harken::PlayableWorldViewV1 world =
            row.variableControlWorldUsesCurrentAuthority
                ? engine.variables.CurrentPlayableWorld()
                : row.VariableControlWorld();
        const std::uint32_t currentOrdinal =
            row.variableControlDiscreteCurrentChildOrdinal;
        const harken::ContainerChildProgramViewV2* currentChild =
            FindQueueChild(program, currentOrdinal);
        const harken::ContainerChildProgramViewV2* desiredChild =
            FindQueueChild(program, selected.childStableOrdinal);
        if (currentChild == nullptr || desiredChild == nullptr) {
            return VariableRetargetPrepareStatus::Fatal;
        }
        const auto* transition = row.Invocation().packLease.leaseToken != 0
            ? row.Invocation().packPlaybackView.ResolveTransition(program.containerStableId)
            : program.transitionProgramIndex < world.transitionCount
                ? &world.transitions[program.transitionProgramIndex] : nullptr;
        if (transition != nullptr && (harken::ClassifyTransitionProgramV1(*transition) ==
                harken::TransitionProgramClassV1::Basic ||
                harken::SupportsNativeMusicTransitionProgramV1(*transition, program)))
            transitionRule = harken::ResolveTransitionRuleV1(*transition, currentChild->playable, desiredChild->playable);
        if (transitionRule == nullptr ||
            transitionRule->targetEntry !=
                harken::TransitionTargetEntryV1::FromEntryMarker) {
            return VariableRetargetPrepareStatus::Fatal;
        }
    }

    // The selected native owner, not the first pass's leaf snapshot, owns
    // music completion. Resolve its exact service generation and parent link.
    harken::EnginePlayableServiceRow* musicSource = nullptr;
    harken::EnginePlayableServiceRow* musicSourceRoot = nullptr;
    std::unique_ptr<harken::EngineSourceExit> musicSourceFade;
    const bool musicEarlyStop = transitionRule != nullptr &&
        transitionRule->sourceExit > harken::TransitionSourceExitV1::NaturalEnd;
    const bool musicImmediateStop = transitionRule == nullptr ||
        transitionRule->sourceExit == harken::TransitionSourceExitV1::Immediate;
    if (row.variableControlChildCount != 0) {
        const auto* child = FindDirectScheduleAggregateChild(row,
            row.variableControlChildInstances[0], row.variableControlChildEpochs[0]);
        if (child != nullptr && child->lifecycleOwned && !child->resourcesReleased) {
            auto* source = engine.ResolvePlayableService(child->service);
            if (source == nullptr || !harken::Engine::SameSelectionServiceReference(
                    source->parentService, PlayableServiceReference(row))) return VariableRetargetPrepareStatus::Retry;
            const auto actual = engine.playableInstances.Classify(source->ownerInstance);
            if (!actual.live || actual.scheduleEpoch != source->ownerEpoch || actual.parent != row.ownerInstance ||
                source->invocation != row.invocation || source->invocationGeneration != row.invocationGeneration)
                return VariableRetargetPrepareStatus::Retry;
            musicSourceRoot = source;
            bool stale = false;
            musicSource = ResolveTransparentMusicSource(engine, *source, !musicEarlyStop && !musicImmediateStop, &stale);
            if (stale) return VariableRetargetPrepareStatus::Retry;
        }
    }
    std::optional<harken::EngineScheduleAggregateChild> outgoingServiceRecord;
    if (musicImmediateStop && musicSourceRoot == nullptr && row.variableControlChildCount != 0 &&
        row.frontierLifetimeEntry.Valid()) {
        const auto root = row.variableControlChildInstances[0];
        const auto epoch = row.variableControlChildEpochs[0];
        for (std::uint32_t cursor = 0; auto* source = engine.NextOccupiedPlayableService(&cursor);) {
            if (source->ownerInstance != root || source->ownerEpoch != epoch ||
                !OwnsRetargetSubtree(*source) || engine.ResolvePlayableService(source->parentService) != &row ||
                source->invocation != row.invocation || source->invocationGeneration != row.invocationGeneration) continue;
            const auto live = engine.playableInstances.Classify(root);
            if (!live.live || live.parent != row.ownerInstance || live.scheduleEpoch != epoch) break;
            musicSourceRoot = source;
            if (FindDirectScheduleAggregateChild(row, root, epoch) == nullptr) {
                const auto* selected = FindQueueChild(program, row.variableControlDiscreteCurrentChildOrdinal);
                if (selected == nullptr) return VariableRetargetPrepareStatus::Retry;
                auto& record = outgoingServiceRecord.emplace();
                record.content = selected->playable;
                record.service = PlayableServiceReference(*source);
                record.lifecycleOwned = true;
                record.variableControlSide = harken::VariableControlSide::Discrete;
                record.stableLeafOrdinal = row.variableControlDiscreteCurrentChildOrdinal;
            }
            break;
        }
    }
    const bool immediateSubtreeExit = musicImmediateStop && musicSourceRoot != nullptr && musicSource == nullptr &&
        OwnsRetargetSubtree(*musicSourceRoot);
    bool incompleteNativeSource = false;
    if (musicSourceRoot != nullptr && musicSource == nullptr) {
        // Repeated Tracks may still have unpublished rounds. Their initial
        // leaf aliases cannot prove the complete owner's natural boundary.
        // Keep the existing finite one-pass native boundary/fade path.
        for (std::uint32_t cursor = 0; auto* candidate = engine.NextOccupiedPlayableService(&cursor);) {
            if (candidate != musicSourceRoot && !IsPlayableServiceDescendant(engine, *candidate, *musicSourceRoot)) continue;
            if (candidate->scheduleAggregate != nullptr)
                incompleteNativeSource = candidate->scheduleAggregate->trackRepeat != nullptr ||
                    !candidate->scheduleAggregate->VisitChildren([](const auto& child) { return !child.pendingEntry; });
            if (incompleteNativeSource) break;
        }
        if (incompleteNativeSource && transitionRule != nullptr &&
            transitionRule->sourceExit == harken::TransitionSourceExitV1::NaturalEnd) {
            if (transitionRule->sourceFade.active != 0) return VariableRetargetPrepareStatus::Retry;
            const auto* selected = FindDirectScheduleAggregateChild(row, musicSourceRoot->ownerInstance, musicSourceRoot->ownerEpoch);
            if (selected == nullptr || !selected->logicalComplete ||
                selected->outcome.kind != harken::PlayableTerminalKind::NaturalCompletion)
                return VariableRetargetPrepareStatus::Retry;
            sourceMemberCount = 0;
            musicSourceRoot = nullptr;
        }
    }

    if (musicSourceRoot != nullptr && musicSource == nullptr) {
        for (std::uint32_t cursor = 0; auto* candidate = engine.NextOccupiedPlayableService(&cursor);) {
            if (candidate->scheduleAggregate != nullptr && candidate->scheduleAggregate->music != nullptr &&
                IsPlayableServiceDescendant(engine, *candidate, *musicSourceRoot))
                return VariableRetargetPrepareStatus::Retry;
        }
    }
    if (musicEarlyStop && musicSource == nullptr)
        return incompleteNativeSource ? VariableRetargetPrepareStatus::Retry : VariableRetargetPrepareStatus::Fatal;
    if (musicSource != nullptr || immediateSubtreeExit) {
        sourceMemberCount = 0;
    } else {
        const bool sourceAudioRetired = std::all_of(
            sourceSlots.begin(), sourceSlots.begin() + sourceMemberCount,
            [&](const auto slot) { return engine.ReadPlayableMember(slot).completion.resourcesRetired; });
        if (sourceAudioRetired) {
            // A first or newer request after source retirement cannot recreate
            // the audible prelude. Do not silently downgrade it to no fade.
            if (transitionRule != nullptr && transitionRule->sourceExit == harken::TransitionSourceExitV1::NaturalEnd &&
                transitionRule->sourceFade.active != 0) return VariableRetargetPrepareStatus::Retry;
            sourceMemberCount = 0;
        }
        for (std::uint32_t index = 0; index < sourceMemberCount; ++index) {
            exitingHandles[index] = engine.ReadPlayableMember(sourceSlots[index]).render;
            if (engine.voices.Resolve(exitingHandles[index]) == nullptr) return VariableRetargetPrepareStatus::Retry;
        }
    }

    const std::uint64_t blockFrames = engine.config.blockFrames;
    const std::uint64_t observedFrame =
        observedAudioSequence > UINT64_MAX / blockFrames
            ? UINT64_MAX
            : observedAudioSequence * blockFrames;
    const std::uint64_t configuredLead =
        engine.timelinePool.PublishLeadQuanta();
    const std::uint64_t consumerFrontier =
        engine.timelinePool.ConsumerFrontier().load(
            std::memory_order_acquire);
    const std::uint64_t catchUpBacklog =
        observedAudioSequence > consumerFrontier
            ? observedAudioSequence - consumerFrontier
            : 0;
    const std::uint64_t configuredRunway = configuredLead == UINT64_MAX
        ? UINT64_MAX
        : std::max<std::uint64_t>(4u, configuredLead + 2u);
    const std::uint64_t leadQuanta =
        configuredRunway == UINT64_MAX ||
                catchUpBacklog > UINT64_MAX - configuredRunway
            ? UINT64_MAX
            : configuredRunway + catchUpBacklog;
    const std::uint64_t leadFrames =
        leadQuanta > UINT64_MAX / blockFrames
            ? UINT64_MAX
            : leadQuanta * blockFrames;
    const std::uint64_t firstOpen =
        observedFrame > UINT64_MAX - leadFrames
            ? UINT64_MAX
            : std::max(engine.timelinePool.PublishCutoffFrame(),
                       observedFrame + leadFrames);
    const std::uint64_t cadenceFloor = std::max(
        targetReady && scheduleStorage && (nestedTargets || !row.variableControlWorldUsesCurrentAuthority)
            ? VariableControlTargetFirstOpen(engine, row.Invocation().packLease, *scheduleStorage, firstOpen)
            : firstOpen, row.variableControlDiscreteNextEvaluationFrame);
    std::uint64_t decisionFrame = 0;
    if (!harken::ResolveVariableControlCadenceFrame(
            row.startFrame, program.evaluationPeriodFrames,
            cadenceFloor, &decisionFrame)) {
        return VariableRetargetPrepareStatus::Fatal;
    }
    const std::uint32_t sourceFadeFrames =
        (sourceMemberCount != 0 || musicSource != nullptr || immediateSubtreeExit) && transitionRule != nullptr && transitionRule->sourceFade.active != 0
            ? transitionRule->sourceFade.durationFrames
            : 0;
    const std::uint32_t targetFadeFrames =
        transitionRule != nullptr && transitionRule->targetFade.active != 0
            ? transitionRule->targetFade.durationFrames
            : 0;
    const bool sourceFadeActive =
        (sourceMemberCount != 0 || musicSource != nullptr || immediateSubtreeExit) && transitionRule != nullptr && transitionRule->sourceFade.active != 0;
    const bool targetFadeActive =
        transitionRule != nullptr && transitionRule->targetFade.active != 0;
    const bool musicSourceExitRequired = (musicSource != nullptr || immediateSubtreeExit) && (sourceFadeActive || musicEarlyStop || musicImmediateStop);
    const bool needsTransition = transitionRule != nullptr || musicSourceExitRequired;
    const auto* sourceCurve = sourceFadeActive
        ? FindContainerCurve(program, transitionRule->sourceFade.curveLocalId) : nullptr;
    const auto* targetCurve = targetFadeActive
        ? FindContainerCurve(program, transitionRule->targetFade.curveLocalId) : nullptr;
    if ((sourceFadeActive && sourceCurve == nullptr) ||
        (targetFadeActive && targetCurve == nullptr)) return VariableRetargetPrepareStatus::Fatal;
    const auto bakeFades = [&]() noexcept {
        if (sourceCurve != nullptr) row.TransitionSourceFadeCurve().Bake(sourceCurve->curve);
        if (targetCurve != nullptr) {
            // Reuse only this call's exact result; the two reader owners stay separate.
            if (sourceCurve != nullptr && SameCurveDefinitionBits(sourceCurve->curve, targetCurve->curve))
                row.TransitionTargetFadeCurve() = row.TransitionSourceFadeCurve();
            else row.TransitionTargetFadeCurve().Bake(targetCurve->curve);
        }
    };
    if (!nativeTargets) bakeFades();
    std::uint64_t audibleFrame = decisionFrame;
    std::uint64_t sourceStopFrame = 0;
    std::uint64_t targetStartFrame = decisionFrame;
    const bool sourceBoundary = (sourceMemberCount != 0 || musicSource != nullptr) && transitionRule != nullptr &&
        (transitionRule->sourceExit == harken::TransitionSourceExitV1::NaturalEnd || musicEarlyStop);
    if (sourceBoundary) {
        sourceStopFrame = 0;
        for (std::uint32_t index = 0; index < sourceMemberCount; ++index) {
            const auto& member = engine.ReadPlayableMember(sourceSlots[index]);
            const auto& currentVoice = member.voice.Facts();
            std::uint64_t currentStartFrame = member.startFrame;
            std::uint64_t frameCount = currentVoice.streamFrameCount;
            std::uint32_t sampleRate = currentVoice.streamSampleRate;
            if (currentVoice.streamed) {
                currentStartFrame = member.completion.sourceActualStartFrame;
                if (currentStartFrame == UINT64_MAX) return VariableRetargetPrepareStatus::Retry;
            } else {
                auto media = currentVoice.capturedMedia;
                if (!media.Valid()) {
                    bool explicitMediaReference = false;
                    const auto& lease = row.Invocation().packLease;
                    if (lease.leaseToken != 0) {
                        harken::PCMRegistry::PackReference reference;
                        if (engine.packs.LookupExactClosureReference(lease.resourceClosureToken,
                                member.leaf.stableId, engine.registry, &reference, nullptr, nullptr,
                                &explicitMediaReference) != VN_OK) return VariableRetargetPrepareStatus::Retry;
                        media = reference.View();
                    } else media = engine.registry.Lookup(currentVoice.soundId);
                    if (!media.Valid() || (!explicitMediaReference && media.contentRevision != member.leaf.contentRevision))
                        return VariableRetargetPrepareStatus::Retry;
                }
                frameCount = media.frames;
                sampleRate = media.sampleRate;
            }
            if (frameCount == 0 || sampleRate != engine.config.mixRate.SampleRate() ||
                currentVoice.pitchRatio != 1.0f || currentVoice.loopCount != 1u ||
                currentVoice.sourceStartFrame > frameCount || engine.voices.RenderWorkerCount() != 0) {
                return VariableRetargetPrepareStatus::Retry;
            }
            const std::uint64_t remainingFrames = frameCount - currentVoice.sourceStartFrame;
            if (remainingFrames > UINT64_MAX - currentStartFrame) {
                return VariableRetargetPrepareStatus::Fatal;
            }
            sourceStopFrame = std::max(
                sourceStopFrame, currentStartFrame + remainingFrames);
        }
        if (musicSource != nullptr) {
            const auto& music = *musicSource->scheduleAggregate->music;
            const auto toElapsed = [&](std::uint64_t frame, std::uint64_t& elapsed) noexcept {
                const auto age = frame > musicSource->startFrame ? frame - musicSource->startFrame : 0;
                if (age > UINT64_MAX - music.sourceOffsetFrames) return false;
                elapsed = music.sourceOffsetFrames + age;
                return true;
            };
            std::uint64_t current = 0, floor = 0;
            if (!toElapsed(observedFrame, current) || !toElapsed(decisionFrame, floor))
                return VariableRetargetPrepareStatus::Fatal;
            auto kind = harken::MusicBoundaryKind::NaturalEnd;
            if (musicEarlyStop) {
                const auto segment = row.Invocation().packLease.leaseToken != 0
                    ? FindSegmentSchedule(row.Invocation().packPlaybackView, musicSource->root)
                    : FindSegmentSchedule(row.variableControlWorldUsesCurrentAuthority
                        ? engine.variables.CurrentPlayableWorld() : row.VariableControlWorld(), musicSource->root);
                if (segment == nullptr || !harken::NativeMusicTransitionSourceCompatibleV1(*transitionRule, *segment))
                    return VariableRetargetPrepareStatus::Fatal;
                kind = transitionRule->sourceExit == harken::TransitionSourceExitV1::NextBeat
                    ? harken::MusicBoundaryKind::NextBeat : transitionRule->sourceExit == harken::TransitionSourceExitV1::NextBar
                    ? harken::MusicBoundaryKind::NextBar : harken::MusicBoundaryKind::ExitCue;
                if (sourceFadeFrames > UINT64_MAX - floor) return VariableRetargetPrepareStatus::Fatal;
                floor += sourceFadeFrames;
            }
            const auto boundary = harken::ResolveMusicPlaybackBoundary(music.timeline, music.clock, music.markers,
                kind, 0, current, floor);
            if (boundary.status != harken::MusicTimelineStatus::Ok)
                return boundary.status == harken::MusicTimelineStatus::NoCandidate ||
                    boundary.status == harken::MusicTimelineStatus::Missed
                    ? VariableRetargetPrepareStatus::Retry : VariableRetargetPrepareStatus::Fatal;
            if (boundary.frame < music.sourceOffsetFrames) return VariableRetargetPrepareStatus::Fatal;
            const auto offset = boundary.frame - music.sourceOffsetFrames;
            if (offset > music.inheritedEndOffsetFrames) return VariableRetargetPrepareStatus::Retry;
            if (offset > UINT64_MAX - musicSource->startFrame) return VariableRetargetPrepareStatus::Fatal;
            sourceStopFrame = musicSource->startFrame + offset;
            if (!MusicBoundaryFitsWrappers(engine, *musicSourceRoot, *musicSource, sourceStopFrame, !musicEarlyStop))
                return VariableRetargetPrepareStatus::Retry;
        }
        targetStartFrame = sourceStopFrame;
        if (sourceFadeActive) {
            if (sourceFadeFrames > sourceStopFrame) {
                return VariableRetargetPrepareStatus::Retry;
            }
            audibleFrame = sourceStopFrame - sourceFadeFrames;
        } else {
            audibleFrame = sourceStopFrame;
        }
        if (audibleFrame < decisionFrame || audibleFrame < firstOpen) {
            row.VariablePayload().variableControlDiscreteMissedBank = bank;
            row.VariablePayload().variableControlDiscreteMissedSource = engine.ReadPlayableMember(sourceSlots[0]).completion.leafInstance;
            row.VariablePayload().variableControlDiscreteMissedOrdinal = row.variableControlDiscreteCurrentChildOrdinal;
            return VariableRetargetPrepareStatus::Retry;
        }
    } else {
        if (sourceFadeFrames > UINT64_MAX - decisionFrame) {
            return VariableRetargetPrepareStatus::Fatal;
        }
        sourceStopFrame = decisionFrame + sourceFadeFrames;
    }
    if (targetFadeFrames > UINT64_MAX - targetStartFrame) {
        return VariableRetargetPrepareStatus::Fatal;
    }
    harken::TimelineEventPayload nativeTargetFade{};
    if (nativeTargets && targetFadeActive) {
        nativeTargetFade.kind = harken::TimelineEventKind::Envelope;
        nativeTargetFade.envelopeDirection = harken::TimelineEnvelopeDirection::FadeIn;
        nativeTargetFade.envelopeStartFrame = targetStartFrame;
        nativeTargetFade.envelopeEndFrame = targetStartFrame + targetFadeFrames;
        nativeTargetFade.envelopeCurve = &row.TransitionTargetFadeCurve();
    }
    if (nativeTargets) {
        std::uint64_t duration = UINT64_MAX;
        const auto clip = LimitInheritedNaturalClipDuration(engine, &row, row.ownerInstance, targetStartFrame, &duration);
        if (clip == harken::NaturalClipStartStatus::Invalid) return VariableRetargetPrepareStatus::Fatal;
        if (clip == harken::NaturalClipStartStatus::Ended) return VariableRetargetPrepareStatus::NoChange;
        // Defer out-of-window targets before constructing and rolling back their tree.
        // Keep evaluating the source boundary so newer variable writes remain visible.
        if (audibleFrame >= engine.timelinePool.WindowEndFrame() ||
            sourceStopFrame >= engine.timelinePool.WindowEndFrame() ||
            targetStartFrame >= engine.timelinePool.WindowEndFrame())
            return VariableRetargetPrepareStatus::Retry;
        // The native attempt captures its own inputs. Its nested queues need
        // the preparation lease that the leaf materialization path did not use.
        preparation.reset();
        // No new reader can consume these curves until native preparation captures them.
        bakeFades();
        if (needsTransition && !engine.transitionInstances.Acquire(
                {audibleFrame, audibleFrame / blockFrames, engine.CaptureMonitorOwner(row.ownerInstance)}, &transition))
            return VariableRetargetPrepareStatus::Retry;
        if (!scheduleStorage) scheduleStorage.emplace();
        const auto* desired = FindQueueChild(program, selected.childStableOrdinal);
        if (desired == nullptr || !ReserveQueueDecision(engine, row, &decision, &ticket, transition,
                sourceBoundary && audibleFrame < sourceStopFrame ? 2u : 1u, ticket) ||
            !PrepareNativeScheduleTransition(engine, row, program, *desired, selected.childStableOrdinal,
                sourceMemberCount, targetStartFrame, decision, transitionRule != nullptr &&
                    transitionRule->targetEntry == harken::TransitionTargetEntryV1::FromEntryMarker,
                targetFadeActive ? &nativeTargetFade : nullptr, &*scheduleStorage, native))
            return VariableRetargetPrepareStatus::Retry;
    } else {
        const auto clipStatus = BoundScheduleToNaturalClip(engine, row, targetStartFrame, *scheduleStorage);
        if (clipStatus == harken::NaturalClipStartStatus::Invalid) return VariableRetargetPrepareStatus::Fatal;
        if (clipStatus == harken::NaturalClipStartStatus::Ended) return VariableRetargetPrepareStatus::NoChange;
    }
    auto& targetSchedule = *scheduleStorage;
    if (targetSchedule.leafCount > harken::kMaxKnownScheduleLeaves ||
        row.variableControlDiscreteTransitionOffset > engine.playableStorage.memberStride ||
        targetSchedule.leafCount > engine.playableStorage.memberStride - row.variableControlDiscreteTransitionOffset)
        return VariableRetargetPrepareStatus::Retry;
    auto& capturedTargets = capturedTargetStorage.emplace();
    const auto captureSpan = std::span{capturedTargets}.first(targetSchedule.leafCount);
    const bool packTargets = row.Invocation().packLease.leaseToken != 0 &&
        (nestedTargets || !row.variableControlWorldUsesCurrentAuthority);
    const auto targetWorld = row.variableControlWorldUsesCurrentAuthority
        ? engine.variables.CurrentPlayableWorld() : row.VariableControlWorld();
    const auto captureStatus = nativeTargets ? harken::PlayableStartStatus::Accepted : packTargets
        ? CaptureVariableControlRetargetLeafStarts(engine, row.Invocation().packPlaybackView,
            row, program, targetSchedule, captureSpan, targetStartFrame)
        : CaptureVariableControlRetargetLeafStarts(engine, targetWorld,
            row, program, targetSchedule, captureSpan, targetStartFrame);
    if (captureStatus != harken::PlayableStartStatus::Accepted)
        return captureStatus == harken::PlayableStartStatus::InvalidInput
            ? VariableRetargetPrepareStatus::Fatal : VariableRetargetPrepareStatus::Retry;
    std::uint64_t targetZeroWorkCompletionFrame = 0;
    if (!ResolveZeroWorkCompletionFrame(
            targetSchedule, targetStartFrame,
            &targetZeroWorkCompletionFrame)) {
        return VariableRetargetPrepareStatus::Fatal;
    }
    std::uint64_t targetFadeEndFrame = nativeTargets ? targetStartFrame + targetFadeFrames : targetStartFrame;
    std::uint64_t latestTargetStartFrame = targetStartFrame;
    std::uint32_t enteringCommandCount = nativeTargets ? native.commands : 0u;
    for (std::uint32_t index = 0; index < targetSchedule.leafCount;
         ++index) {
        if (targetSchedule.leaves[index].startOffsetFrames > UINT64_MAX - targetStartFrame ||
            (!nativeTargets && targetFadeFrames > UINT64_MAX - targetStartFrame -
                    targetSchedule.leaves[index].startOffsetFrames)) {
            return VariableRetargetPrepareStatus::Fatal;
        }
        latestTargetStartFrame = std::max(latestTargetStartFrame,
            targetStartFrame + targetSchedule.leaves[index].startOffsetFrames);
        if (nativeTargets) continue;
        targetFadeEndFrame = std::max(targetFadeEndFrame, latestTargetStartFrame + targetFadeFrames);
        std::uint32_t demand = 0;
        if (TimelineVoiceStartCommandBudget(capturedTargets[index].Input(), &demand) != VN_OK) {
            return VariableRetargetPrepareStatus::Fatal;
        }
        if (demand > UINT32_MAX - enteringCommandCount) {
            return VariableRetargetPrepareStatus::Fatal;
        }
        enteringCommandCount += demand;
    }
    const std::uint64_t publicationEndFrame =
        std::max({sourceStopFrame, targetFadeEndFrame, latestTargetStartFrame});
    const std::uint32_t groupMemberCount =
        sourceMemberCount + targetSchedule.leafCount;
    const bool sourceBoundaryPrelude =
        sourceBoundary && audibleFrame < sourceStopFrame;
    const auto groupPreflight = [&]() {
        if (!sourceBoundaryPrelude) {
            return engine.timelinePool.PreflightScheduleGroupSlices(
                audibleFrame, 1);
        }
        if (audibleFrame / blockFrames == sourceStopFrame / blockFrames) {
            return engine.timelinePool.PreflightScheduleGroupSlices(
                audibleFrame, 2);
        }
        const harken::ScheduleGroupReserveStatus first =
            engine.timelinePool.PreflightScheduleGroupSlices(
                audibleFrame, 1);
        return first != harken::ScheduleGroupReserveStatus::Committed
            ? first
            : engine.timelinePool.PreflightScheduleGroupSlices(
                  sourceStopFrame, 1);
    }();
    const harken::PlayableStartStatus leafPreflight =
        nativeTargets || targetSchedule.leafCount == 0 ? harken::PlayableStartStatus::Accepted : PreflightCapturedScheduleLeafStarts(
            engine, targetSchedule, captureSpan,
            targetStartFrame, false);
    const bool sourceBatchFits =
        AtomicBatchFitsCapacities(engine, sourceMemberCount);
    const bool commandsAdmitted =
        AdmitCommandBatch(
            engine, enteringCommandCount + sourceMemberCount);
    if (audibleFrame >= engine.timelinePool.WindowEndFrame() ||
        sourceStopFrame >= engine.timelinePool.WindowEndFrame() ||
        targetStartFrame >= engine.timelinePool.WindowEndFrame() ||
        groupPreflight != harken::ScheduleGroupReserveStatus::Committed ||
        groupMemberCount > engine.config.maxArmsPerGroup ||
        !engine.timelineArms.PrepareAvailable(nativeTargets ? sourceMemberCount : groupMemberCount) ||
        !engine.armGroups.PrepareAvailable(1u) ||
        (needsTransition && !transition.Valid() &&
         !engine.transitionInstances.PrepareAvailable(1)) ||
        leafPreflight != harken::PlayableStartStatus::Accepted ||
        !sourceBatchFits || !commandsAdmitted) {
        return VariableRetargetPrepareStatus::Retry;
    }
    std::array<std::array<harken::ScheduledEventInput, 2>,
               harken::kMaxKnownScheduleLeaves> enteringPreflightEvents{};
    std::array<std::array<harken::ScheduledEventInput, 2>,
               harken::kMaxKnownScheduleLeaves> exitingPreflightEvents{};
    std::array<harken::TransactionRequest,
               2u * harken::kMaxKnownScheduleLeaves + 2u>
        transitionTransactions{};
    for (std::uint32_t index = 0; index < targetSchedule.leafCount;
         ++index) {
        const std::uint64_t executeFrame =
            targetStartFrame + targetSchedule.leaves[index].startOffsetFrames;
        enteringPreflightEvents[index][0].executeFrame = executeFrame;
        std::size_t eventCount = 1;
        if (targetFadeActive) {
            enteringPreflightEvents[index][eventCount++].executeFrame =
                executeFrame;
        }
        transitionTransactions[index].transactionId = index + 1u;
        transitionTransactions[index].transportEpoch =
            engine.timelinePool.Epoch();
        transitionTransactions[index].events =
            enteringPreflightEvents[index].data();
        transitionTransactions[index].eventCount = eventCount;
    }
    for (std::uint32_t index = 0; index < sourceMemberCount; ++index) {
        std::size_t eventCount = 0;
        if (sourceFadeActive) {
            exitingPreflightEvents[index][eventCount++].executeFrame =
                audibleFrame;
        }
        if (!sourceBoundaryPrelude) {
            exitingPreflightEvents[index][eventCount++].executeFrame =
                sourceStopFrame;
        }
        harken::TransactionRequest& exitingTransaction =
            transitionTransactions[targetSchedule.leafCount + index];
        exitingTransaction.transactionId =
            targetSchedule.leafCount + index + 1u;
        exitingTransaction.transportEpoch = engine.timelinePool.Epoch();
        exitingTransaction.events = exitingPreflightEvents[index].data();
        exitingTransaction.eventCount = eventCount;
    }
    std::array<harken::ScheduledEventInput, 2> frontierPreflightEvents{};
    std::uint32_t transactionCount = targetSchedule.leafCount + sourceMemberCount;
    if (row.frontierLifetimeEntry.Valid()) {
        const std::uint32_t frontierCount = sourceBoundaryPrelude ? 2u : 1u;
        for (std::uint32_t index = 0; index < frontierCount; ++index) {
            frontierPreflightEvents[index].executeFrame = index == 0 ? audibleFrame : sourceStopFrame;
            auto& transaction = transitionTransactions[transactionCount];
            transaction.transactionId = ++transactionCount;
            transaction.transportEpoch = engine.timelinePool.Epoch();
            transaction.events = &frontierPreflightEvents[index];
            transaction.eventCount = 1;
        }
    }
    if (engine.timelinePool.PreflightTransactionBatch(
            transitionTransactions.data(), transactionCount,
            engine.timelinePool.PublishCutoffFrame()) !=
        harken::ReserveRefusal::None) {
        return VariableRetargetPrepareStatus::Retry;
    }

    const auto sourceEventCount = sourceMemberCount *
        (static_cast<std::uint32_t>(sourceFadeActive) + static_cast<std::uint32_t>(!sourceBoundaryPrelude));
    const auto targetEventCount = targetSchedule.leafCount * (targetFadeActive ? 2u : 1u);
    std::array<harken::TimelineArmToken, harken::kMaxKnownScheduleLeaves>
        exitingArms{};
    std::uint32_t exitingArmCount = 0;
    harken::ArmGroupToken group{};
    harken::PreparedPlayableInstance incomingChildPrepared{};
    std::array<harken::PreparedPlayableInstance,
               harken::kMaxKnownScheduleLeaves> incomingLeafPrepared{};
    harken::PlayableInstanceHandle incomingChild = 0;
    std::array<harken::PlayableInstanceHandle,
               harken::kMaxKnownScheduleLeaves> incomingLeaves{};
    std::array<std::uint64_t, harken::kMaxKnownScheduleLeaves>
        incomingLeafEpochs{};
    std::uint32_t incomingLeafCount = 0;
    std::uint32_t incomingLeafCommittedCount = 0;
    bool incomingChildCommitted = false;
    std::array<std::size_t, harken::kMaxKnownScheduleLeaves> targetSlots{};
    std::array<harken::EnginePlayableServiceRow*, harken::kMaxKnownScheduleLeaves> targetOwners{};
    std::array<harken::EnginePlayableMemberReference, harken::kMaxKnownScheduleLeaves> priorReferences{};
    std::array<harken::ProgramView*, harken::kMaxKnownScheduleLeaves> targetPrograms{};
    std::uint32_t targetStorageCount = 0;
    const auto rollbackTransition = [&]() {
        if (transition.Valid() && !engine.transitionInstances.CancelBeforePublication(transition))
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        transition = {};
    };
    bool sidePrepared = false;
    PreparedTimelineStarts starts(engine);
    if (nativeTargets) starts.AttachNativeSchedule(native);
    const auto rollbackBeforeInstall = [&]() {
        if (nativeTargets && native.published) return;
        if (!nativeTargets) starts.Cancel();
        bool membersRestored = true;
        if (nativeTargets) {
            while (targetStorageCount != 0) {
                const auto index = --targetStorageCount;
                membersRestored = engine.SetPlayableMemberReference(
                    base + row.variableControlDiscreteTransitionOffset + index, priorReferences[index]) && membersRestored;
            }
        } else membersRestored = CancelPreparedMemberStorage(engine, base + row.variableControlDiscreteTransitionOffset,
            targetStorageCount, targetSlots, priorReferences);
        if (!membersRestored) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return;
        }
        targetStorageCount = 0;
        if (nativeTargets) {
            starts.Cancel();
            if (native.scratch != nullptr) return;
        }
        if (decision.Valid()) {
            (void)engine.decisions.Cancel(decision);
            (void)engine.decisions.ReclaimCancelled(decision);
        }
        rollbackTransition();
        if (incomingChildCommitted && incomingChild != 0) {
            RetirePlayableInstanceTree(
                engine, incomingChild,
                harken::PlayableTerminalKind::ParentCancellation);
            incomingChildCommitted = false;
        }
        if (!CancelVariableControlRetargetSubtree(
                engine, &incomingTree, incomingLeafPrepared)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return;
        }
        for (std::uint32_t index = incomingLeafCount; index-- > 0;) {
            if (incomingLeafPrepared[index].Valid()) {
                (void)engine.playableInstances.CancelPrepared(
                    &incomingLeafPrepared[index]);
            }
        }
        for (std::uint32_t index = incomingLeafCommittedCount; index-- > 0;) {
            if (incomingLeaves[index] != 0) {
                RetirePlayableInstanceTree(
                    engine, incomingLeaves[index],
                    harken::PlayableTerminalKind::ParentCancellation);
            }
        }
        if (incomingChildPrepared.Valid()) {
            (void)engine.playableInstances.CancelPrepared(
                &incomingChildPrepared);
        } else if (!nativeTargets && incomingChild != 0) {
            RetirePlayableInstanceTree(
                engine, incomingChild,
                harken::PlayableTerminalKind::ParentCancellation);
        }
        incomingChild = 0;
        incomingLeafCount = 0;
        RestorePreparedVariableSide(engine, row, harken::VariableControlSide::Discrete,
            decision, supersededDecision, sidePrepared);
    };
    if (needsTransition && !transition.Valid() &&
        !engine.transitionInstances.Acquire(
            {audibleFrame, audibleFrame / blockFrames,
             engine.CaptureMonitorOwner(row.ownerInstance)}, &transition)) {
        return VariableRetargetPrepareStatus::Retry;
    }
    if (!decision.Valid() &&
        !ReserveQueueDecision(
            engine, row, &decision, &ticket, transition,
            sourceBoundaryPrelude ? 2u : 1u, ticket)) {
        rollbackBeforeInstall();
        return VariableRetargetPrepareStatus::Retry;
    }
    decisionGuard.Release();
    const harken::PlayableInstanceView instance =
        engine.playableInstances.Classify(row.rootInstance);
    const std::uint64_t armDeadline =
        (audibleFrame / blockFrames) * blockFrames;
    if (!instance.live) {
        rollbackBeforeInstall();
        return VariableRetargetPrepareStatus::Retry;
    }
    const auto* desired = FindQueueChild(program, selected.childStableOrdinal);
    if (desired == nullptr) {
        rollbackBeforeInstall();
        return VariableRetargetPrepareStatus::Fatal;
    }
    const harken::PlayableKind desiredKind =
        desired->playable.kind == harken::PlayableKindV1::Track
            ? harken::PlayableKind::Track
            : desired->playable.kind == harken::PlayableKindV1::Segment
                  ? harken::PlayableKind::Segment
                  : desired->playable.kind == harken::PlayableKindV1::Container
                        ? harken::PlayableKind::Container
                        : harken::PlayableKind::Sound;
    if (!nativeTargets && !engine.playableInstances.PrepareAcquire(
            desiredKind, row.rootInstance, &incomingChildPrepared)) {
        rollbackBeforeInstall();
        return VariableRetargetPrepareStatus::Retry;
    }
    if (!nativeTargets) ObservePreparedContent(engine, incomingChildPrepared,
        MonitorVariableControlContentFor(engine, row, desired->playable));
    incomingChild = nativeTargets ? native.scratch->row->ownerInstance : incomingChildPrepared.Handle();
    const std::uint64_t incomingChildEpoch = nativeTargets
        ? native.scratch->row->ownerEpoch : incomingChildPrepared.ScheduleEpoch();
    incomingLeafCount = targetSchedule.leafCount;
    if (nativeTargets) {
        for (std::uint32_t index = 0; index < incomingLeafCount; ++index) {
            incomingLeaves[index] = native.members[index].leaf;
            incomingLeafEpochs[index] = native.members[index].leafEpoch;
        }
    } else if (desiredKind == harken::PlayableKind::Container) {
        bool prepared = false;
        if (row.Invocation().packLease.leaseToken != 0) {
            prepared = PrepareVariableControlRetargetSubtree(
                engine, row, row.Invocation().packPlaybackView, program, *desired,
                targetSchedule, incomingChildPrepared, incomingLeafPrepared,
                0, bank, targetStartFrame, &incomingTree);
        } else {
            const auto nestedWorld = row.variableControlWorldUsesCurrentAuthority
                ? engine.variables.CurrentPlayableWorld()
                : row.VariableControlWorld();
            prepared = PrepareVariableControlRetargetSubtree(
                engine, row, nestedWorld, program, *desired, targetSchedule,
                incomingChildPrepared, incomingLeafPrepared, 0, bank,
                targetStartFrame, &incomingTree);
        }
        if (!prepared) {
            rollbackBeforeInstall();
            return VariableRetargetPrepareStatus::Retry;
        }
        for (std::uint32_t index = 0; index < incomingLeafCount; ++index) {
            if (!incomingLeafPrepared[index].Valid()) {
                rollbackBeforeInstall();
                return VariableRetargetPrepareStatus::Retry;
            }
            incomingLeaves[index] = incomingLeafPrepared[index].Handle();
            incomingLeafEpochs[index] =
                incomingLeafPrepared[index].ScheduleEpoch();
        }
    } else {
      for (std::uint32_t index = 0; index < incomingLeafCount; ++index) {
        if (desiredKind == harken::PlayableKind::Track ||
            desiredKind == harken::PlayableKind::Segment) {
            if (!engine.playableInstances.PrepareAcquire(
                    harken::PlayableKind::Sound, incomingChild,
                    &incomingLeafPrepared[index])) {
                rollbackBeforeInstall();
                return VariableRetargetPrepareStatus::Retry;
            }
            ObservePreparedContent(engine, incomingLeafPrepared[index],
                MonitorVariableControlContentFor(engine, row, targetSchedule.leaves[index].leaf));
            incomingLeaves[index] = incomingLeafPrepared[index].Handle();
            incomingLeafEpochs[index] = incomingLeafPrepared[index].ScheduleEpoch();
        } else {
            incomingLeaves[index] = incomingChild;
            incomingLeafEpochs[index] = incomingChildEpoch;
        }
      }
    }
    if (!PrepareDiscreteRetargetStorage(engine, row, sourceMemberCount, sourceEventCount,
            targetSchedule.leafCount, targetEventCount, &incomingTree, incomingLeafCount)) {
        rollbackBeforeInstall();
        return VariableRetargetPrepareStatus::Retry;
    }
    for (; exitingArmCount < sourceMemberCount; ++exitingArmCount) {
        const VnVoiceHandle exiting = exitingHandles[exitingArmCount];
        if (!starts.PrepareControlArm(
                static_cast<std::uint32_t>(exiting),
                static_cast<std::uint32_t>(exiting >> 32), audibleFrame,
                armDeadline, row.rootInstance,
                engine.ReadPlayableMember(
                    sourceSlots[exitingArmCount]).voice.Facts().target,
                harken::ParentAudioGroupRef{decision},
                static_cast<std::uint16_t>(exitingArmCount),
                &exitingArms[exitingArmCount])) {
            rollbackBeforeInstall();
            return VariableRetargetPrepareStatus::Retry;
        }
    }
    std::array<TimelineVoiceInstallResult,
               harken::kMaxKnownScheduleLeaves> installedTargets{};
    std::uint32_t installedTargetCount = 0;
    harken::StableStoragePreparation nativeRelations;
    if (nativeTargets && !engine.PrepareMemberRelationWrite(incomingLeafCount, &nativeRelations)) {
        rollbackBeforeInstall();
        return VariableRetargetPrepareStatus::Retry;
    }
    const auto nativeRelationUse = nativeRelations.Use();
    for (; installedTargetCount < targetSchedule.leafCount;
         ++installedTargetCount) {
        const auto index = installedTargetCount;
        const auto logicalSlot = base + row.variableControlDiscreteTransitionOffset + index;
        priorReferences[index] = engine.ReadPlayableMemberReference(logicalSlot);
        if (nativeTargets) {
            if (!engine.ResolvePlayableMember(native.members[index], &targetOwners[index], &targetSlots[index]) ||
                !engine.SetPlayableMemberReference(logicalSlot, native.members[index])) break;
            ++targetStorageCount;
            installedTargets[index] = (*native.installed)[index];
            continue;
        }
        auto* resourceOwner = ResolvePreparedResourceService(engine, row, incomingLeaves[index],
            incomingLeafPrepared, std::array{incomingChildPrepared}, incomingTree.nestedInstances);
        if (resourceOwner == nullptr || !PreparePlayableMemberStorage(engine, *resourceOwner,
                logicalSlot, incomingLeaves[index], incomingLeafEpochs[index], &targetSlots[index])) break;
        targetOwners[index] = resourceOwner;
        ++targetStorageCount;
        installedTargets[installedTargetCount] = InstallTimelineVoiceStart(
            engine, capturedTargets[installedTargetCount].Input(),
            incomingLeaves[installedTargetCount],
            targetStartFrame +
                targetSchedule.leaves[installedTargetCount].startOffsetFrames,
            row.rootInstance, row.rootInstance, nullptr, nullptr,
            harken::ParentAudioGroupRef{decision},
            static_cast<std::uint16_t>(
                sourceMemberCount + installedTargetCount), nullptr,
            starts.At(installedTargetCount), nullptr, resourceOwner);
        if (installedTargets[installedTargetCount].status != VN_OK) break;
    }
    if (installedTargetCount != targetSchedule.leafCount) {
        rollbackBeforeInstall();
        return VariableRetargetPrepareStatus::Retry;
    }
    std::ranges::fill(row.DiscreteRetargetStorage().groupArms, harken::TimelineArmToken{});
    for (std::uint32_t index = 0; index < sourceMemberCount; ++index) {
        row.DiscreteRetargetStorage().groupArms[index] =
            exitingArms[index];
    }
    for (std::uint32_t index = 0; index < targetSchedule.leafCount;
         ++index) {
        row.DiscreteRetargetStorage().groupArms[
            sourceMemberCount + index] =
            installedTargets[index].armToken;
    }
    if (!starts.PrepareArmGroup(
            decision,
            row.DiscreteRetargetStorage().groupArms.data(),
            static_cast<std::uint16_t>(groupMemberCount),
            &group)) {
        rollbackBeforeInstall();
        return VariableRetargetPrepareStatus::Retry;
    }
    harken::DecisionToken superseded{};
    const auto prepareStatus =
        engine.variableControlInstances.PrepareNewerSide(
            row.variableControlInstance,
            harken::VariableControlSide::Discrete, decision, bank,
            &superseded);
    sidePrepared = prepareStatus == harken::VariableControlInstanceStatus::Ok;
    if (!sidePrepared ||
        superseded.slot != supersededDecision.slot ||
        superseded.generation != supersededDecision.generation) {
engine.RequireRecreation(prepareStatus == harken::VariableControlInstanceStatus::Capacity
    ? VN_RUNTIME_FAULT_GENERATION_EXHAUSTED : VN_RUNTIME_FAULT_INTERNAL_STATE);
        rollbackBeforeInstall();
        return VariableRetargetPrepareStatus::Fatal;
    }

    const std::uint32_t enteringEventsPerTarget =
        targetFadeActive ? 2u : 1u;
    const std::uint32_t enteringEventCount =
        enteringEventsPerTarget * targetSchedule.leafCount;
    for (std::uint32_t index = 0; index < targetSchedule.leafCount;
         ++index) {
        const std::size_t enteringSlot = targetSlots[index];
        const std::uint32_t eventBase = enteringEventsPerTarget * index;
        const std::uint64_t leafStartFrame =
            targetStartFrame + targetSchedule.leaves[index].startOffsetFrames;
        const TimelineVoiceInstallResult& installed =
            installedTargets[index];
        if (!nativeTargets) engine.MutablePlayableMember(enteringSlot).voice =
            std::move(capturedTargets[index]);
        engine.MutablePlayableMember(enteringSlot).leaf =
            targetSchedule.leaves[index].leaf;
        engine.MutablePlayableMember(enteringSlot).arm = installed.armToken;
        engine.MutablePlayableMember(enteringSlot).release = installed.releaseObserver;
        engine.SetPlayableMemberCompletion(enteringSlot,
            {incomingLeaves[index], incomingLeafEpochs[index], installed.sourceTerminal});
        engine.MutablePlayableMember(enteringSlot).monitorSelection = installed.monitorSelection;
        engine.MutablePlayableMember(enteringSlot).render =
            installed.renderHandle;
        engine.MutablePlayableMember(enteringSlot).startFrame =
            leafStartFrame;
        engine.MutablePlayableMember(enteringSlot).dynamic = 1;

        auto& resourceOwner = *targetOwners[index];
        auto* record = &resourceOwner == &row ? nullptr : engine.AcquireMemberProgram(resourceOwner,
            engine.ReadPlayableMemberReference(base + row.variableControlDiscreteTransitionOffset + index));
        if (&resourceOwner != &row && record == nullptr) {
            rollbackBeforeInstall();
            return VariableRetargetPrepareStatus::Retry;
        }
        auto* payloads = &resourceOwner == &row
            ? row.DiscreteRetargetStorage().enteringPayloads.data() + eventBase
            : record->payloads.data();
        auto* events = &resourceOwner == &row
            ? row.DiscreteRetargetStorage().enteringEvents.data() + eventBase
            : record->events.data();
        auto& start = payloads[0];
        start = {};
        start.kind = harken::TimelineEventKind::Start;
        start.reserved = harken::kTimelineEventTransientStartArm;
        start.target = engine.ReadPlayableMember(enteringSlot).voice.Facts().target;
        auto& startEvent = events[0];
        startEvent = {};
        startEvent.logicCommitSequence = ticket;
        startEvent.eventIndex = eventBase;
        startEvent.transactionOrdinal = index;
        startEvent.subeventPhase = 20;
        startEvent.armToken = installed.armToken;
        if (targetFadeActive) {
            auto& fade = payloads[1];
            fade = {};
            fade.kind = harken::TimelineEventKind::Envelope;
            fade.envelopeDirection =
                harken::TimelineEnvelopeDirection::FadeIn;
            fade.reserved = harken::kTimelineEventTransientStartArm;
            fade.envelopeIndex = 0;
            fade.target = engine.ReadPlayableMember(enteringSlot).voice.Facts().target;
            fade.envelopeStartFrame = nativeTargets ? targetStartFrame : leafStartFrame;
            fade.envelopeEndFrame = fade.envelopeStartFrame + targetFadeFrames;
            fade.envelopeCurve = nativeTargets ? &native.scratch->continuationScheduleChild->targetFade->curve
                : &row.TransitionTargetFadeCurve();
            auto& fadeEvent = events[1];
            fadeEvent = {};
            fadeEvent.logicCommitSequence = ticket;
            fadeEvent.eventIndex = eventBase + 1u;
            fadeEvent.transactionOrdinal = index;
            fadeEvent.subeventPhase = 30;
            fadeEvent.payload = 1;
            fadeEvent.armToken = installed.armToken;
        }
        auto& runtime = &resourceOwner == &row
            ? row.DiscreteRetargetStorage().enteringRuntimePrograms[index]
            : record->runtime;
        runtime = {};
        if (record != nullptr) runtime.readFence = &record->readFence;
        runtime.generation = incomingLeaves[index];
        runtime.payloads = payloads;
        runtime.payloadCount = enteringEventsPerTarget;
        auto& schedule = &resourceOwner == &row
            ? row.DiscreteRetargetStorage().enteringSchedules[index]
            : record->schedule;
        schedule = {};
        targetPrograms[index] = &schedule;
        if (nativeTargets) schedule.occurrence = native.occurrences[index];
        schedule.ownerInstance = incomingLeaves[index];
        schedule.ownerInstanceScheduleEpoch = incomingLeafEpochs[index];
        schedule.transactionId = ticket;
        schedule.entryAnchorFrame = leafStartFrame;
        schedule.events = events;
        schedule.eventCount = enteringEventsPerTarget;
        schedule.runtimeProgram = {schedule.ownerInstance, &runtime};
        schedule.armToken = installed.armToken;
        if (!nativeTargets && (!BindVariableControlRetargetFrontierLeaf(engine, row, resourceOwner, targetSchedule.leaves[index], installed,
                schedule, base + row.variableControlDiscreteTransitionOffset + index) ||
            !BindRetargetQueueSound(engine, resourceOwner, targetSchedule.leaves[index], engine.ReadPlayableMember(enteringSlot).voice,
                starts.At(index), enteringSlot, schedule.entryAnchorFrame))) {
            rollbackBeforeInstall();
            return VariableRetargetPrepareStatus::Retry;
        }
    }
    row.scheduleLeafCount = row.variableControlDiscreteMemberCount +
        row.variableControlContinuousMemberCount;
    row.VariableControlDiscreteRetargetEnteringRuntimeProgram() = {};
    row.VariableControlDiscreteRetargetEnteringRuntimeProgram().generation =
        row.rootInstance;
    row.VariableControlDiscreteRetargetEnteringRuntimeProgram().payloads =
        row.DiscreteRetargetStorage().enteringPayloads.data();
    row.VariableControlDiscreteRetargetEnteringRuntimeProgram().payloadCount =
        enteringEventCount;
    row.VariableControlDiscreteRetargetEnteringSchedule() = {};
    row.VariableControlDiscreteRetargetEnteringSchedule().ownerInstance =
        row.rootInstance;
    row.VariableControlDiscreteRetargetEnteringSchedule().
        ownerInstanceScheduleEpoch = instance.scheduleEpoch;
    row.VariableControlDiscreteRetargetEnteringSchedule().transactionId = ticket;
    row.VariableControlDiscreteRetargetEnteringSchedule().entryAnchorFrame =
        targetStartFrame;
    row.VariableControlDiscreteRetargetEnteringSchedule().events =
        row.DiscreteRetargetStorage().enteringEvents.data();
    row.VariableControlDiscreteRetargetEnteringSchedule().eventCount =
        enteringEventCount;
    row.VariableControlDiscreteRetargetEnteringSchedule().runtimeProgram = {
        row.rootInstance,
        &row.VariableControlDiscreteRetargetEnteringRuntimeProgram()};
    row.VariableControlDiscreteRetargetEnteringSchedule().armToken =
        targetSchedule.leafCount == 0
            ? harken::TimelineArmToken{}
            : installedTargets[0].armToken;

    std::uint32_t exitingEventCount = 0;
    for (std::uint32_t sourceIndex = 0;
         sourceIndex < sourceMemberCount; ++sourceIndex) {
        const std::uint32_t sourceEventBase = exitingEventCount;
        const harken::TimelineArmToken arm = exitingArms[sourceIndex];
        const harken::TimelineSemanticTarget& sourceTarget =
            engine.ReadPlayableMember(sourceSlots[sourceIndex]).voice.Facts().target;
        if (sourceFadeActive) {
            const std::uint32_t fadeIndex = exitingEventCount++;
            auto& fade =
                row.DiscreteRetargetStorage().payloads[fadeIndex];
            fade.kind = harken::TimelineEventKind::Envelope;
            fade.envelopeDirection =
                harken::TimelineEnvelopeDirection::FadeOut;
            fade.reserved = harken::kTimelineEventTransientControlArm;
            fade.envelopeIndex = 1;
            fade.target = sourceTarget;
            fade.envelopeStartFrame = audibleFrame;
            fade.envelopeEndFrame = sourceStopFrame;
            fade.envelopeCurve = &row.TransitionSourceFadeCurve();
            fade.authoredFadeOutCandidate = true;
            auto& fadeEvent =
                row.DiscreteRetargetStorage().events[fadeIndex];
            fadeEvent.logicCommitSequence = ticket;
            fadeEvent.eventIndex = fadeIndex;
            fadeEvent.transactionOrdinal = sourceIndex;
            fadeEvent.subeventPhase = 30;
            fadeEvent.payload = fadeIndex - sourceEventBase;
            fadeEvent.armToken = arm;
            fadeEvent.authoredFadeOutCandidate = true;
        }
        if (!sourceBoundaryPrelude) {
            const std::uint32_t stopIndex = exitingEventCount++;
            auto& stop =
                row.DiscreteRetargetStorage().payloads[stopIndex];
            stop.kind = harken::TimelineEventKind::Stop;
            stop.reserved = harken::kTimelineEventTransientControlArm;
            stop.target = sourceTarget;
            stop.envelopeEndFrame = sourceStopFrame;
            stop.authoredFadeOutCandidate = sourceFadeActive;
            auto& stopEvent =
                row.DiscreteRetargetStorage().events[stopIndex];
            stopEvent.frameOffsetFromEntry =
                sourceStopFrame - audibleFrame;
            stopEvent.logicCommitSequence = ticket;
            stopEvent.eventIndex = stopIndex;
            stopEvent.transactionOrdinal = sourceIndex;
            stopEvent.subeventPhase = 50;
            stopEvent.payload = stopIndex - sourceEventBase;
            stopEvent.authoredFadeOutCandidate = sourceFadeActive;
            stopEvent.armToken = arm;
        }

        auto& runtime =
            row.DiscreteRetargetStorage().runtimePrograms[sourceIndex];
        runtime.generation = row.rootInstance;
        runtime.payloads =
            row.DiscreteRetargetStorage().payloads.data() +
            sourceEventBase;
        runtime.payloadCount = exitingEventCount - sourceEventBase;
        auto& schedule =
            row.DiscreteRetargetStorage().schedules[sourceIndex];
        schedule.ownerInstance = row.rootInstance;
        schedule.ownerInstanceScheduleEpoch = instance.scheduleEpoch;
        schedule.transactionId = ticket;
        schedule.entryAnchorFrame = audibleFrame;
        schedule.events = row.DiscreteRetargetStorage().events.data() +
            sourceEventBase;
        schedule.eventCount = exitingEventCount - sourceEventBase;
        schedule.runtimeProgram = {row.rootInstance, &runtime};
        schedule.armToken = arm;
    }
    row.VariableControlDiscreteRetargetRuntimeProgram() = {};
    row.VariableControlDiscreteRetargetRuntimeProgram().generation =
        row.rootInstance;
    row.VariableControlDiscreteRetargetRuntimeProgram().payloads =
        row.DiscreteRetargetStorage().payloads.data();
    row.VariableControlDiscreteRetargetRuntimeProgram().payloadCount =
        exitingEventCount;
    row.VariableControlDiscreteRetargetSchedule() = {};
    row.VariableControlDiscreteRetargetSchedule().ownerInstance =
        row.rootInstance;
    row.VariableControlDiscreteRetargetSchedule().
        ownerInstanceScheduleEpoch = instance.scheduleEpoch;
    row.VariableControlDiscreteRetargetSchedule().transactionId = ticket;
    row.VariableControlDiscreteRetargetSchedule().entryAnchorFrame =
        audibleFrame;
    row.VariableControlDiscreteRetargetSchedule().events =
        row.DiscreteRetargetStorage().events.data();
    row.VariableControlDiscreteRetargetSchedule().eventCount =
        exitingEventCount;
    row.VariableControlDiscreteRetargetSchedule().runtimeProgram = {
        row.rootInstance, &row.VariableControlDiscreteRetargetRuntimeProgram()};
    row.VariableControlDiscreteRetargetSchedule().armToken = exitingArms[0];

    bool enteringPosted = true;
    for (std::uint32_t index = 0; index < targetSchedule.leafCount; ++index) {
        enteringPosted = enteringPosted && starts.PrepareProgram(*targetPrograms[index]);
    }
    bool exitingPosted = true;
    for (std::uint32_t index = 0; index < sourceMemberCount; ++index) {
        exitingPosted = exitingPosted && starts.PrepareProgram(
            row.DiscreteRetargetStorage().schedules[index]);
    }
    harken::ScheduleGroupSliceInput slice{};
    slice.executeFrame = audibleFrame;
    slice.decision = decision;
    slice.members =
        row.DiscreteRetargetStorage().groupArms.data();
    slice.memberCount = static_cast<std::uint16_t>(groupMemberCount);
    slice.sourceControlCount =
        static_cast<std::uint16_t>(sourceMemberCount);
    if (!enteringPosted ||
        !exitingPosted ||
        !starts.PrepareGroup(slice) ||
        !PrepareRetargetNestedDecisions(starts, row.rootInstance, targetStartFrame, incomingTree)) {
        rollbackBeforeInstall();
        return starts.PermanentFailure() ? FatalRetarget(starts.FailureCategory())
                                         : VariableRetargetPrepareStatus::Retry;
    }
    if (sourceBoundaryPrelude) {
        harken::ScheduleGroupSliceInput completion = slice;
        completion.executeFrame = sourceStopFrame;
        completion.sliceIndex = 1;
        if (!starts.PrepareGroup(completion)) {
            rollbackBeforeInstall();
            return starts.PermanentFailure() ? FatalRetarget(starts.FailureCategory())
                                             : VariableRetargetPrepareStatus::Retry;
        }
    }
    std::uint32_t page = 0;
    const harken::HorizonPageHeader* header = nullptr;
    if (!engine.timelinePool.PageForFrame(audibleFrame, &page) ||
        page == UINT32_MAX ||
        (header = engine.timelinePool.Page(page)) == nullptr ||
        header->pageGeneration == 0 ||
        header->pageGeneration > UINT32_MAX) {
engine.RequireRecreation(header != nullptr && header->pageGeneration > UINT32_MAX ? VN_RUNTIME_FAULT_GENERATION_EXHAUSTED : VN_RUNTIME_FAULT_INTERNAL_STATE);
        rollbackBeforeInstall();
        return VariableRetargetPrepareStatus::Fatal;
    }

    std::array<harken::CommandRecord, harken::kMaxKnownScheduleLeaves>
        commands{};
    for (std::uint32_t index = 0; index < sourceMemberCount; ++index) {
        harken::CommandRecord& command = commands[index];
        const harken::TimelineArmToken arm = exitingArms[index];
        const VnVoiceHandle exiting = exitingHandles[index];
        command.opcode = harken::kOpcodePlay;
        command.payload.play.batch.batchVersion =
            harken::kPlayLedBatchVersion;
        command.payload.play.batch.batchKind =
            harken::PlayLedBatchKind::TimelineControlArm;
        command.payload.play.batch.batchCommandCount = 1;
        command.payload.play.batch.armToken =
            (static_cast<std::uint64_t>(arm.generation) << 32) |
            arm.slot;
        command.payload.play.handle = exiting;
        command.payload.play.sourceIdentity = exiting;
    }
    for (std::uint32_t index = 0; index < sourceMemberCount; ++index) {
        if (!starts.AddCommand(commands[index])) {
            rollbackBeforeInstall();
            return VariableRetargetPrepareStatus::Retry;
        }
    }
    if (nativeTargets) for (const auto& command : native.preparedCommands) {
        if (!starts.AddCommand(command)) {
            rollbackBeforeInstall();
            return VariableRetargetPrepareStatus::Retry;
        }
    }
    if (musicSourceExitRequired) {
        auto* child = FindDirectScheduleAggregateChild(row, musicSourceRoot->ownerInstance, musicSourceRoot->ownerEpoch);
        if (outgoingServiceRecord) {
            try {
                if (row.scheduleVariableChildren == nullptr)
                    row.scheduleVariableChildren = std::make_unique<std::vector<harken::EngineScheduleAggregateChild>>();
                row.scheduleVariableChildren->reserve(row.scheduleVariableChildren->size() + 2u);
            } catch (const std::bad_alloc&) {
                rollbackBeforeInstall();
                return VariableRetargetPrepareStatus::Retry;
            }
            child = &*outgoingServiceRecord;
        }
        if (child == nullptr || !PrepareMusicSourceFade(engine, *musicSourceRoot, row, audibleFrame, sourceStopFrame,
                row.TransitionSourceFadeCurve(), sourceFadeActive, musicEarlyStop || musicImmediateStop, musicSourceFade)) {
            rollbackBeforeInstall();
            return VariableRetargetPrepareStatus::Retry;
        }
        try { child->sourceExits.reserve(child->sourceExits.size() + 1u); }
        catch (const std::bad_alloc&) { rollbackBeforeInstall(); return VariableRetargetPrepareStatus::Retry; }
    }
    if (!starts.PrepareServiceFrontier(row, decision, ticket, transition, musicSourceFade.get()) ||
        !starts.ReserveCommands()) {
        rollbackBeforeInstall();
        return starts.PermanentFailure() ? FatalRetarget(starts.FailureCategory())
                                         : VariableRetargetPrepareStatus::Retry;
    }
    // Publish the prepared playable subtree only after every transition,
    // timeline, and horizon reservation has succeeded. The source command
    // batch remains reserved until the incoming ownership tree is complete.
    if (nativeTargets) {
        if (!CommitNativeScheduleTransition(native, ticket)) {
            rollbackBeforeInstall();
            return VariableRetargetPrepareStatus::Retry;
        }
        starts.AttachNativeSchedule(native);
    } else if (!engine.playableInstances.CommitPrepared(&incomingChildPrepared)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        rollbackBeforeInstall();
        return VariableRetargetPrepareStatus::Fatal;
    }
    incomingChildCommitted = !nativeTargets;
    if (!nativeTargets && desiredKind == harken::PlayableKind::Container) {
        if (!CommitVariableControlRetargetSubtree(
                engine, &incomingTree, incomingLeafPrepared, ticket, starts)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            rollbackBeforeInstall();
            return VariableRetargetPrepareStatus::Fatal;
        }
    } else if (!nativeTargets) {
        for (std::uint32_t index = 0; index < incomingLeafCount; ++index) {
            if (incomingLeafPrepared[index].Valid() &&
                !engine.playableInstances.CommitPrepared(
                    &incomingLeafPrepared[index])) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                rollbackBeforeInstall();
                return VariableRetargetPrepareStatus::Fatal;
            }
            ++incomingLeafCommittedCount;
        }
    }
    // Retain the descriptor before Commit can publish any consumer pointer.
    // A fatal publication failure must not destroy borrowed audio state.
    if (musicSourceFade != nullptr) {
        if (outgoingServiceRecord)
            row.scheduleVariableChildren->push_back(std::move(*outgoingServiceRecord));
        auto* child = FindDirectScheduleAggregateChild(row, musicSourceRoot->ownerInstance, musicSourceRoot->ownerEpoch);
        assert(child != nullptr && child->sourceExits.capacity() > child->sourceExits.size());
        child->sourceExits.push_back(std::move(musicSourceFade));
        engine.SetPlayableServiceSourceExits(row, true);
    }
    if (!starts.Commit(ticket)) {
        rollbackBeforeInstall();
        if (nativeTargets && !native.published && native.scratch == nullptr && !engine.runtimeRecreateRequired)
            return VariableRetargetPrepareStatus::Retry;
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return VariableRetargetPrepareStatus::Fatal;
    }
    row.VariablePayload().variableControlDiscreteRetargetIncomingChild = incomingChild;
    row.VariablePayload().variableControlDiscreteRetargetIncomingChildEpoch =
        incomingChildEpoch;
    row.VariablePayload().variableControlDiscreteRetargetIncomingLeafCount = incomingLeafCount;
    for (std::uint32_t index = 0; index < incomingLeafCount; ++index) {
        row.VariableControlRetargetIncoming().leaves[index].handle =
            incomingLeaves[index];
        row.VariableControlRetargetIncoming().leaves[index].epoch =
            incomingLeafEpochs[index] != 0
                ? incomingLeafEpochs[index]
                : incomingChildEpoch;
    }
    row.VariablePayload().variableControlDiscreteRetargetIncomingNestedCount =
        incomingTree.nestedCount;
    row.VariablePayload().variableControlDiscreteRetargetIncomingNestedVariableControlCount =
        incomingTree.nestedVariableControlCount;
    row.VariablePayload().variableControlDiscreteRetargetIncomingContainerCount =
        incomingTree.containerCount;
    for (std::uint32_t index = 0; index < incomingTree.nestedCount; ++index) {
        row.VariableControlRetargetIncoming().nestedInstances[index] =
            incomingTree.nestedInstances[index].Handle();
    }
    for (std::uint32_t index = 0; index < incomingTree.containerCount;
         ++index) {
        row.VariableControlRetargetIncoming().containers[index].handle =
            incomingTree.containerInstances[index];
        row.VariableControlRetargetIncoming().containers[index].epoch =
            engine.playableInstances.Classify(
                incomingTree.containerInstances[index]).scheduleEpoch;
    }
    for (std::uint32_t index = 0;
         index < incomingTree.nestedVariableControlCount; ++index) {
        row.VariableControlRetargetIncoming().controllers[index].instance = incomingTree.committedNestedVariableControls[index];
        row.VariableControlRetargetIncoming().controllers[index].service = incomingTree.nestedServices[index];
        row.VariableControlRetargetIncoming().controllers[index].decision = incomingTree.committedNestedVariableControlDecisions[index];
        row.VariableControlRetargetIncoming().controllers[index].continuous = incomingTree.nestedVariableControlDecisionContinuous[index];
        row.VariableControlRetargetIncoming().controllers[index].selectedOrdinal = incomingTree.nestedVariableControlSelectedChildOrdinals[index];
        row.VariableControlRetargetIncoming().controllers[index].continuationOrdinal = incomingTree.nestedVariableControlContinuationOrdinals[index];
    }
    PublishPlayableServiceOwnership(engine, &row);
    row.VariablePayload().variableControlDiscreteRetargetIncomingQueueSuccessorInstance =
        incomingTree.queueSuccessor.Valid()
            ? incomingTree.queueSuccessor.Handle()
            : 0;
    row.VariablePayload().variableControlDiscreteRetargetIncomingQueueSuccessorEpoch =
        incomingTree.queueSuccessor.Valid()
            ? incomingTree.queueSuccessor.ScheduleEpoch()
            : 0;
    row.VariablePayload().variableControlDiscreteRetargetIncomingQueueSuccessorOrdinal =
        incomingTree.queueSuccessorOrdinal;
    row.VariablePayload().variableControlDiscreteRetargetIncomingQueueOwnerInstance =
        incomingTree.queueSuccessorOwner;
    row.VariablePayload().variableControlDiscreteRetargetIncomingQueueOwnerEpoch =
        incomingTree.queueSuccessorOwnerEpoch;
    row.VariablePayload().variableControlDiscreteRetargetIncomingQueueOwnerIndex =
        incomingTree.queueOwnerContainerIndex;
    std::ranges::fill(row.VariableControlRetargetIncoming().selectionPath, harken::SelectionPathNodeV1{});
    row.VariablePayload().variableControlDiscreteRetargetIncomingSelectionCount = incomingTree.selectionCount;
    for (std::uint32_t index = 0;
         index < row.VariablePayload().variableControlDiscreteRetargetIncomingSelectionCount;
         ++index) {
        row.VariableControlRetargetIncoming().selectionPath[index] =
            incomingTree.selectionPath[index];
    }
    incomingChildCommitted = false;

    row.VariablePayload().variableControlDiscreteRetargetDecision = decision;
    row.VariablePayload().variableControlDiscreteRetargetTransition = transition;
    row.VariablePayload().variableControlDiscreteRetargetTicket = ticket;
    row.VariablePayload().variableControlDiscreteRetargetBank = bank;
    row.VariablePayload().variableControlDiscreteRetargetArm =
        sourceMemberCount == 0
            ? harken::TimelineArmToken{}
            : exitingArms[0];
    row.VariablePayload().variableControlDiscreteRetargetEnteringArm =
        targetSchedule.leafCount == 0
            ? harken::TimelineArmToken{}
            : installedTargets[0].armToken;
    row.VariablePayload().variableControlDiscreteRetargetGroupMemberCount = groupMemberCount;
    row.VariablePayload().variableControlDiscreteRetargetSourceMemberCount =
        sourceMemberCount;
    row.VariablePayload().variableControlDiscreteRetargetTargetMemberCount =
        targetSchedule.leafCount;
    row.VariablePayload().variableControlDiscreteRetargetDesiredChildOrdinal =
        selected.childStableOrdinal;
    row.VariablePayload().variableControlDiscreteRetargetArmGroup = group;
    row.VariablePayload().variableControlDiscreteRetargetPages = {
        page + 1u,
        static_cast<std::uint32_t>(header->pageGeneration)};
    row.VariableControlDiscreteRetargetSlice() = {
        audibleFrame / engine.config.blockFrames,
        header->pageGeneration, decision, 0};
    row.VariablePayload().variableControlDiscreteRetargetFrame = audibleFrame;
    row.VariablePayload().variableControlDiscreteRetargetEndFrame = publicationEndFrame;
    row.variableControlDiscreteRetargetHasZeroWorkCompletion =
        targetSchedule.hasZeroWorkCompletion;
    row.VariablePayload().variableControlDiscreteRetargetZeroWorkCompletionFrame =
        targetZeroWorkCompletionFrame;
    row.variableControlDiscreteRetargetPrepared = true;
    row.variableControlDiscreteRetargetDecisionCommitted = false;
    row.variableControlDiscreteRetargetApplied = false;
    row.variableControlDiscreteRetargetCleanupStarted = false;
    row.variableControlDiscreteRetargetSourceExited = false;
    row.variableControlDiscreteRetargetEntering = true;
    row.variableControlDiscreteRetargetReplacement = true;
    return VariableRetargetPrepareStatus::Prepared;
}

bool CaptureCurrentContinuousMembers(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::array<harken::EnginePlayableMemberReference, 64>& references,
    std::array<harken::WeightSegmentV1, 64>& weights, std::uint32_t* count) noexcept {
    if (count == nullptr) return false;
    *count = 0;
    const auto bases = StorageBasesForRow(engine, row);
    const auto append = [&](harken::EnginePlayableMemberReference reference, std::uint32_t ordinal,
                            const harken::WeightSegmentV1& weight) noexcept {
        harken::EnginePlayableServiceRow* owner = nullptr;
        std::size_t physical = 0;
        if (!engine.ResolvePlayableMember(reference, &owner, &physical)) return false;
        for (std::uint32_t index = 0; index < *count; ++index)
            if (references[index].leaf == reference.leaf && references[index].leafEpoch == reference.leafEpoch)
                return references[index].authoredChildOrdinal == ordinal;
        if (*count >= references.size() || *count >= engine.config.maxVariableControlLiveRows) return false;
        reference.authoredChildOrdinal = ordinal;
        references[*count] = reference;
        weights[(*count)++] = weight;
        return true;
    };
    if (row.variableControlContinuousMemberCount > row.VariablePayload().variableControlMemberWeights.size()) return false;
    for (std::uint32_t index = 0; index < row.variableControlContinuousMemberCount; ++index) {
        const auto offset = row.variableControlContinuousMemberOffset + index;
        const auto logical = bases.member + offset;
        auto reference = engine.ReadPlayableMemberReference(logical);
        const auto* owner = MemberController(engine, reference);
        const auto weight = row.VariablePayload().variableControlMemberWeights[index];
        std::uint32_t ordinal = reference.authoredChildOrdinal;
        // An independent controller may have replaced its entire subtree
        // since this alias was captured. Read its active members below.
        if (owner != nullptr && owner != &row) continue;
        if (!engine.CapturePlayableMemberReference(row, logical, &reference)) return false;
        if (ordinal == 0) {
            std::size_t physical = 0;
            if (!engine.ResolvePlayableMemberSlot(logical, &physical)) return false;
            ordinal = engine.ReadPlayableMember(physical).voice.Facts().target.occurrenceOrdinal;
        }
        if (!append(reference, ordinal, weight)) return false;
    }
    for (std::uint32_t cursor = 0; auto* service = engine.NextOccupiedPlayableService(&cursor);) {
        if ((!service->queueMode && !service->variableControlIndependentFrontier) ||
            !service->parentService.Valid() || service->partitionRetiring) continue;
        const auto* branch = FindVariableControlBranch(engine, row, *service);
        harken::WeightSegmentV1 weight{};
        if (branch == nullptr || !CaptureVariableBranchWeight(row, *branch, &weight)) continue;
        if (!service->queueMode) {
            if (!VisitOwnedVariableMembers(engine, *service, [&](const auto& reference) noexcept {
                    return append(reference, branch->parentChildOrdinal, weight);
                })) return false;
            continue;
        }
        const auto& queue = *service;
        const auto currentBase = StorageBasesForRow(engine, queue).member;
        const auto currentCount = std::max(1u, queue.scheduleLeafCount);
        if (currentBase + currentCount > engine.PlayableMemberCount()) return false;
        for (std::uint32_t index = 0; index < currentCount; ++index) {
            const auto& reference = engine.ReadPlayableMemberReference(currentBase + index);
            if (!reference.service.Valid()) continue;
            if (!append(reference, branch->parentChildOrdinal, weight)) return false;
        }
        if (!queue.QueueFiling().queueSuccessorArm.Valid() && queue.QueueFiling().queueSuccessorScheduleLeafCount == 0) continue;
        const auto futureBase = currentBase + currentCount;
        const auto futureCount = std::max(1u, queue.QueueFiling().queueSuccessorScheduleLeafCount);
        if (futureBase + futureCount > engine.PlayableMemberCount()) return false;
        for (std::uint32_t index = 0; index < futureCount; ++index) {
            const auto& reference = engine.ReadPlayableMemberReference(futureBase + index);
            if (!reference.service.Valid()) continue;
            if (!append(reference, branch->parentChildOrdinal, weight)) return false;
        }
    }
    return true;
}

} // namespace harken_api
