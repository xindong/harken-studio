#include "EngineSession.h"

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
#include "../MonitorSeam.h"
#include "../PlayableRuntime.h"
#include "../PrivateVcPageCohortFaultForTest.h"
#include "../RealDeviceInitStage.h"
#include "../RemoteSeam.h"
#include "../TimelineCapacityOverrideForTest.h"
#include "../TopologySlotPlan.h"
#include "../action/ActionAdmissionPlan.h"
#if HARKEN_ENGINE_DEV
#include "../action/ActionControl.h"
#include "../container/MusicRuntime.h"
#endif
#include "../action/ActionPublication.h"
#include "../action/ActionQueueReset.h"
#include "../action/ActionReservation.h"
#include "../action/ActionStop.h"
#include "../action/EntryOwnership.h"
#include "../action/ImmediatePlan.h"
#include "../container/ContainerSelection.h"
#include "../container/MusicTransition.h"
#include "../container/QueuePreparation.h"
#include "../container/QueueSuccessorPlan.h"
#include "../container/RandomSequencePlayback.h"
#include "../container/TrackPlayback.h"
#include "../container/TraversalPlan.h"
#include "../playback/ChildHandoff.h"
#include "../playback/CompletionRecords.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/PlaybackControl.h"
#include "../playback/PlaybackOperations.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/PreparationContracts.h"
#include "../playback/ServicePreparation.h"
#include "../playback/StartPublication.h"
#include "../playback/StopCommands.h"
#include "../playback/StreamPreparation.h"
#include "../playback/VoiceInstall.h"
#include "../playback/VoiceInstallPlan.h"
#include "../playback/VoicePublication.h"
#include "../resources/PackAdmission.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializeSchedule.h"
#include "../schedule/SchedulePublication.h"
#include "../schedule/TimelineWorker.h"
#include "../topology/TopologyPublication.h"
#include "Audibility.h"
#include "DiagnosticsSupport.h"
#include "VoiceAdmission.h"
#include "VoiceBindings.h"
#include "VoiceControl.h"

#include "harken/core/AllocGuard.h"
#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/PackReadinessContract.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/dsp/GainRamp.h"
#include "harken/media/ExternalMediaRoot.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

using namespace harken_api;

namespace harken_api {
VnRuntimeFaultCategory RuntimeFaultForReserveRefusal(harken::ReserveRefusal refusal) noexcept {
    if (refusal == harken::ReserveRefusal::CommitSerialExhausted)
        return VN_RUNTIME_FAULT_GENERATION_EXHAUSTED;
    if (refusal == harken::ReserveRefusal::TransactionEventsExceeded ||
        refusal == harken::ReserveRefusal::SpanExceeded || harken::IsTransientReserveRefusal(refusal))
        return VN_RUNTIME_FAULT_CAPACITY;
    return VN_RUNTIME_FAULT_INTERNAL_STATE;
}
VnRuntimeFaultCategory RuntimeFaultForTransportReset(const harken::Engine& engine) noexcept {
    bool deferredGenerationExhausted = false;
    (void)engine.timelineDeferred.CanResetForTransport(&deferredGenerationExhausted);
    return engine.transportEpochOwner.Exhausted() ||
        !engine.variables.CanMintTransportResetBankVersions() ||
        !engine.actionCooldowns.CanClearAll() || deferredGenerationExhausted
        ? VN_RUNTIME_FAULT_GENERATION_EXHAUSTED : VN_RUNTIME_FAULT_INTERNAL_STATE;
}
} // namespace

using harken::detail::BusEffectivelyAudible;
using harken::detail::FinishCaptureTrace;
using harken::detail::PinnedGenerationCount;
using harken::detail::TraceQuery;

#if defined(HARKEN_TEST_PACK_RESOURCE_OBSERVATION)
namespace harken::detail {
namespace {
using VariableRollbackSnapshotHook = void (*)(Engine&, EngineActionPlayScratch&, void*);
thread_local VariableRollbackSnapshotHook variableRollbackSnapshotHookForTest = nullptr;
thread_local void* variableRollbackSnapshotContextForTest = nullptr;
thread_local void (*directStartPublicationHookForTest)(Engine&, EnginePlayableServiceRow&, void*) = nullptr;
thread_local void* directStartPublicationContextForTest = nullptr;
}
void SetDirectStartPublicationHookForTest(
    void (*hook)(Engine&, EnginePlayableServiceRow&, void*), void* context) noexcept {
    directStartPublicationHookForTest = hook;
    directStartPublicationContextForTest = context;
}
void ObserveDirectStartPublicationForTest(Engine& engine, EnginePlayableServiceRow& row) {
    if (const auto hook = std::exchange(directStartPublicationHookForTest, nullptr))
        hook(engine, row, directStartPublicationContextForTest);
}
void SetVariableRollbackSnapshotHookForTest(VariableRollbackSnapshotHook hook, void* context) noexcept {
    variableRollbackSnapshotHookForTest = hook;
    variableRollbackSnapshotContextForTest = context;
}
void ObserveVariableRollbackSnapshotForTest(Engine& engine, EngineActionPlayScratch& scratch) {
    if (variableRollbackSnapshotHookForTest != nullptr)
        variableRollbackSnapshotHookForTest(engine, scratch, variableRollbackSnapshotContextForTest);
}
} // namespace harken::detail
#endif

#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
namespace harken::detail {
namespace {
thread_local bool privateVcSecondSideFailureForTest = false;
thread_local bool privateVcEntryReadUseFailureForTest = false;
thread_local int privateVcArmAdmissionFailureForTest = 0;
thread_local bool (*timelineVoiceOwnerCommitRefusalHook)(Engine&, EnginePreparedTimelineVoiceStart&, void*) = nullptr;
thread_local void* timelineVoiceOwnerCommitRefusalContext = nullptr;
thread_local void (*timelineVoiceOwnerRollbackRefusalHook)(Engine&, EnginePreparedTimelineVoiceStart&, void*) = nullptr;
thread_local void* timelineVoiceOwnerRollbackRefusalContext = nullptr;
thread_local void (*fixedSelectionValidationHook)(Engine&, FixedSelectionValidationStageForTest, void*) = nullptr;
thread_local void* fixedSelectionValidationContext = nullptr;
thread_local bool (*pendingVariablePrepareRefusalHook)(
    Engine&, EngineActionPlayScratch&, PendingVariablePrepareStageForTest, unsigned, void*) = nullptr;
thread_local void* pendingVariablePrepareRefusalContext = nullptr;
}
void SetPendingVariablePrepareRefusalHookForTest(
    bool (*hook)(Engine&, EngineActionPlayScratch&, PendingVariablePrepareStageForTest, unsigned, void*),
    void* context) noexcept {
    pendingVariablePrepareRefusalHook = hook;
    pendingVariablePrepareRefusalContext = context;
}
bool RefusePendingVariablePrepareForTest(
    Engine& engine, EngineActionPlayScratch& scratch, PendingVariablePrepareStageForTest stage, unsigned ordinal) {
    if (pendingVariablePrepareRefusalHook == nullptr ||
        !pendingVariablePrepareRefusalHook(engine, scratch, stage, ordinal, pendingVariablePrepareRefusalContext))
        return false;
    pendingVariablePrepareRefusalHook = nullptr;
    pendingVariablePrepareRefusalContext = nullptr;
    return true;
}
void SetFixedSelectionValidationHookForTest(
    void (*hook)(Engine&, FixedSelectionValidationStageForTest, void*), void* context) noexcept {
    fixedSelectionValidationHook = hook;
    fixedSelectionValidationContext = context;
}
void ObserveFixedSelectionValidationForTest(Engine& engine, FixedSelectionValidationStageForTest stage) {
    if (fixedSelectionValidationHook != nullptr)
        fixedSelectionValidationHook(engine, stage, fixedSelectionValidationContext);
}
void SetTimelineVoiceOwnerCommitRefusalHookForTest(
    bool (*hook)(Engine&, EnginePreparedTimelineVoiceStart&, void*), void* context) noexcept {
    timelineVoiceOwnerCommitRefusalHook = hook;
    timelineVoiceOwnerCommitRefusalContext = context;
}
bool RefuseTimelineVoiceOwnerCommitForTest(Engine& engine, EnginePreparedTimelineVoiceStart& start) {
    if (timelineVoiceOwnerCommitRefusalHook == nullptr ||
        !timelineVoiceOwnerCommitRefusalHook(engine, start, timelineVoiceOwnerCommitRefusalContext)) return false;
    timelineVoiceOwnerCommitRefusalHook = nullptr;
    timelineVoiceOwnerCommitRefusalContext = nullptr;
    return true;
}
void SetTimelineVoiceOwnerRollbackRefusalHookForTest(
    void (*hook)(Engine&, EnginePreparedTimelineVoiceStart&, void*), void* context) noexcept {
    timelineVoiceOwnerRollbackRefusalHook = hook;
    timelineVoiceOwnerRollbackRefusalContext = context;
}
void ObserveTimelineVoiceOwnerRollbackRefusalForTest(
    Engine& engine, EnginePreparedTimelineVoiceStart& start) {
    if (const auto hook = std::exchange(timelineVoiceOwnerRollbackRefusalHook, nullptr))
        hook(engine, start, timelineVoiceOwnerRollbackRefusalContext);
}
void ForcePrivateVcSecondSideConsumeFailureOnceForTest() noexcept {
    privateVcSecondSideFailureForTest = true;
}
bool ConsumePrivateVcSecondSideFailureForTest() noexcept {
    return std::exchange(privateVcSecondSideFailureForTest, false);
}
void ForcePrivateVcEntryReadUseFailureOnceForTest() noexcept {
    privateVcEntryReadUseFailureForTest = true;
}
bool ConsumePrivateVcEntryReadUseFailureForTest() noexcept {
    return std::exchange(privateVcEntryReadUseFailureForTest, false);
}
void ForcePrivateVcArmAdmissionFailureOnceForTest(bool afterPin) noexcept {
    privateVcArmAdmissionFailureForTest = afterPin ? 1 : 2;
}
bool ConsumePrivateVcArmAdmissionFailureForTest(bool afterPin) noexcept {
    if (privateVcArmAdmissionFailureForTest != (afterPin ? 1 : 2)) return false;
    privateVcArmAdmissionFailureForTest = 0;
    return true;
}
} // namespace harken::detail
namespace harken::test {
namespace {
thread_local void (*privateEntryStopPreflightHook)(Engine&, EnginePlayableServiceRow&, void*) = nullptr;
thread_local void* privateEntryStopPreflightContext = nullptr;
}
void SetPrivateEntryStopPreflightHookForTest(
    void (*hook)(Engine&, EnginePlayableServiceRow&, void*), void* context) noexcept {
    privateEntryStopPreflightHook = hook;
    privateEntryStopPreflightContext = context;
}
void ObservePrivateEntryStopPreflightForTest(Engine& engine, EnginePlayableServiceRow& row) {
    if (privateEntryStopPreflightHook != nullptr)
        privateEntryStopPreflightHook(engine, row, privateEntryStopPreflightContext);
}
} // namespace harken::test
#endif

namespace harken {
std::size_t Engine::ActionPlayDynamicBytes() const noexcept {
    const auto column = []<class T>(const std::vector<T>& values) noexcept {
        return values.capacity() * sizeof(T);
    };
    std::size_t bytes = ordinarySingleVoiceBacking.RequestedBytes();
    for (const auto& storage : actionPlayStorage) {
        bytes += column(storage.variableControlRollbackEdges) + column(storage.pendingInitialVcRetirement) +
            column(storage.pendingInitialVcRows) + column(storage.retiredInitialVcArms) +
            column(storage.privateInitialVcLaneMembers) + column(storage.privateInitialVcLaneGroups) +
            column(storage.privateInitialVcArmPreparations) + storage.ownerLedger.StorageBytes() +
            column(storage.frontierServices) + storage.frontierQueues.StorageBytes() +
            column(storage.queueFutureAttempts) + column(storage.queueFutureOwners) + column(storage.frontierPolicies) +
            column(storage.initialControlSlices) + column(storage.initialFrontierSides) +
            column(storage.initialFrontierParticipants) + column(storage.nestedContinuousDecisions) +
            column(storage.nestedContinuousDecisionOwners) + column(storage.variableControlChildren) +
            column(storage.variableControlChildKinds) + column(storage.variableControlLeafChildren) +
            column(storage.variableControlContainerRows) + column(storage.variableControlNestedParentIndices) +
            column(storage.variableControlNestedPathOrdinals) + column(storage.variableControlNestedModes) +
            column(storage.pendingVariableReplacementTops) + column(storage.pendingVariableReplacementLeaves) +
            column(storage.pendingVariableReplacementNodes) + column(storage.pendingVariableReplacementLeafNodes) +
            column(storage.pendingVariableReplacementLeafTops) +
            column(storage.variableControlOuterPathChildren) +
            column(storage.variableControlOuterPathContainerRows) +
            column(storage.variableControlNestedPrefixOrdinals) +
            column(storage.variableControlNestedPrefixPath) +
            column(storage.variableControlNestedVariableControls) +
            column(storage.variableControlNestedServices) +
            column(storage.variableControlNestedDecisions) +
            column(storage.variableControlNestedSelectedChildOrdinals) +
            column(storage.variableControlNestedContinuationOrdinals) +
            column(storage.variableControlLeafHandles) +
            column(storage.variableControlLeafEpochs) +
            column(storage.variableControlNestedDecisionOwnerContexts) +
            column(storage.variableControlNestedOwnerContexts) +
            (storage.playableTreeExecutor ? storage.playableTreeExecutor->StorageBytes() : 0u);
    }
    for (const auto& scratch : actionPlayScratch) {
        bytes += scratch.voiceStarts.RequestedBytes() + scratch.queueSuccessorVoiceStarts.RequestedBytes() +
            column(scratch.pendingVariableReplacementControls) + column(scratch.pendingVariableReplacementGroups) +
            column(scratch.pendingVariableReplacementQueueLanes);
        if (scratch.initialQueueSignalAdmission != nullptr) {
            const auto& signal = *scratch.initialQueueSignalAdmission;
            bytes += sizeof(signal) + column(signal.members) + column(signal.cancellationArms) +
                column(signal.voices) + column(signal.owners) + column(signal.sources);
        }
        bytes += column(scratch.initialSourceAdmissions);
        for (const auto& pointer : scratch.initialSourceAdmissions) {
            if (pointer == nullptr) continue;
            const auto& native = *pointer;
            bytes += sizeof(native) + column(native.members) + column(native.participants) + column(native.cancellationArms) +
                column(native.voices) + column(native.owners) + column(native.sources);
        }
    }
    for (const auto& source : ordinaryRetiringSources)
        if (source.queueCurrent != nullptr) bytes += sizeof(*source.queueCurrent);
    for (const auto& scratch : actionQueueReplacementScratch) {
        bytes += column(scratch.successorMembers) + column(scratch.successorVoices) + column(scratch.successorLeaves) +
            column(scratch.successorStarts) + column(scratch.successorLeafOccurrences) +
            column(scratch.successorLeafCompletions) + column(scratch.successorStartFrames) +
            column(scratch.successorLeafEventCounts) + column(scratch.sourceRenderHandles) +
            column(scratch.sourceTargets) + column(scratch.sourceArms) + column(scratch.sourceCommands) +
            column(scratch.sourceLeafEventCounts) + column(scratch.replacementGroupArms);
    }
    for (const auto& row : playableServices) {
        bytes += row.FeatureArrayStorageBytes() + column(row.memberPrograms) + column(row.members) +
            (row.HasFeatureArrays() ? column(row.VariablePayload().variableControlRetargetMembers) +
                row.VariablePayload().variableControlMemberWeights.StorageBytes() : 0u) +
            row.variableControlInitialArms.StorageBytes() +
            (row.HasFeatureArrays() ? row.VariableControlRetargetIncoming().StorageBytes() : 0u) +
            column(row.variableControlControllers) + column(row.variableControlContainers) +
            (row.HasFeatureArrays() ?
                column(row.DiscreteRetargetStorage().groupArms) +
                column(row.DiscreteRetargetStorage().payloads) +
                column(row.DiscreteRetargetStorage().enteringPayloads) +
                column(row.DiscreteRetargetStorage().events) +
                column(row.DiscreteRetargetStorage().enteringEvents) +
                column(row.DiscreteRetargetStorage().runtimePrograms) +
                column(row.DiscreteRetargetStorage().enteringRuntimePrograms) +
                column(row.DiscreteRetargetStorage().schedules) +
                column(row.DiscreteRetargetStorage().enteringSchedules) : 0u);
    }
    return bytes + memberProgramRecords.RequestedBytes() +
        playableMemberRecords.RequestedBytes() + memberRelations.RequestedBytes() +
        variableControlRetargetPrograms.RequestedBytes();
}

std::size_t Engine::PendingSelectionStorageBytes() const noexcept {
    const auto column = []<class T>(const std::vector<T>& values) noexcept {
        return values.capacity() * sizeof(T);
    };
    auto bytes = pendingOrdinarySelections.RequestedBytes() + pendingOrdinarySelections.DirectoryBytes() +
        preparedPendingVariableGroups.RequestedBytes() + preparedPendingVariableGroups.DirectoryBytes() +
        acceptedPendingVariableGroups.RequestedBytes() +
        pendingVariableLeafSources.RequestedBytes() +
        pendingVariableFutureSources.RequestedBytes() + pendingVariableFutureNodes.RequestedBytes() +
        pendingVariableQueueNativeOrigins.RequestedBytes() + originalPlayableServiceLifetimeHolders.RequestedBytes() +
        PrivateImmediateEntryResultStorageBytes();
    for (const auto& ordinary : pendingOrdinarySelections) bytes += ordinary.nativeReplacement.RequestedBytes();
    const auto addGroups = [&](const auto& groups) noexcept {
        for (const auto& group : groups) {
            bytes += column(group.nestedInitialSides) + column(group.leafArms) + column(group.leafRetained) +
                column(group.leafRetirementReceipts) + column(group.queueNativeMembers) +
                column(group.boundAbort.queues) + column(group.topology_.nodes) + column(group.topology_.topNodes) +
                column(group.topology_.leafNodes) + column(group.topology_.leafTops) + group.reprepare_.StorageBytes() +
                column(group.nativeReplacementSlots) + column(group.queueRoleReservations);
            for (const auto& slot : group.nativeReplacementSlots) bytes += slot.side.RequestedBytes();
            for (const auto& slot : group.queueRoleReservations) {
                bytes += slot.directory.StorageBytes() + column(slot.controls) + column(slot.groups) + column(slot.lanes);
            }
            // Member payload stays charged to its native issuer, including prepared allowances.
            if (group.nativeRuntimeBacking) {
                const auto& backing = *group.nativeRuntimeBacking;
                bytes += sizeof(NativeRuntimeBacking) + backing.groups.DirectoryBytes() +
                    backing.laneGroups.DirectoryBytes() + column(backing.reprepareProducers) +
                    column(backing.reprepareLeaves) +
                    column(backing.selections) + column(backing.publicationProducers) +
                    column(backing.publicationChildren) + column(backing.publicationOwners) +
                    column(backing.rootMemberWeights) + column(backing.memberWeights) +
                    column(backing.rootInitialArms) + column(backing.initialArms);
                const auto addWeights = [&](const EngineVariableMemberWeights& weights) noexcept {
                    if (weights.storage.use_count() == 1) bytes += weights.MemberStorageBytes();
                    if (weights.childStorage.use_count() == 1) bytes += weights.ChildStorageBytes();
                };
                for (const auto& root : backing.rootMemberWeights) addWeights(root.weights);
                for (const auto& weights : backing.memberWeights) addWeights(weights);
                for (const auto& root : backing.rootInitialArms)
                    if (root.arms.storage.use_count() == 1) bytes += root.arms.StorageBytes();
                for (const auto& arms : backing.initialArms)
                    if (arms.storage.use_count() == 1) bytes += arms.StorageBytes();
            }
        }
    };
    addGroups(preparedPendingVariableGroups);
    addGroups(acceptedPendingVariableGroups);
    return bytes;
}

std::size_t Engine::CapturedVoiceStorageBytes() const noexcept {
    if (++capturedVoiceAccountingEpoch == 0) ++capturedVoiceAccountingEpoch;
    const auto charge = [&](const CapturedTimelineVoiceInstall& voice) noexcept {
        return voice.AllocationBytesForAccounting(capturedVoiceAccountingEpoch);
    };
    const auto sideBytes = [&](const auto& side) noexcept {
        std::size_t bytes = 0;
        for (const auto& capture : side.Captures()) bytes += charge(capture.voice);
        return bytes;
    };
    std::size_t bytes = 0;
    for (const auto& set : timelineProgramSets) {
        if (set != nullptr)
            for (const auto& occurrence : set->occurrences) bytes += charge(occurrence.voice);
    }
    for (const auto& service : playableServices) {
        bytes += charge(service.capturedVoice) +
            service.capturedScheduleVoices.capacity() * sizeof(CapturedTimelineVoiceInstall);
        if (service.HasFeatureArrays())
            bytes += charge(service.QueueRuntimeViews().canonicalInitialQueueTargetVoice);
        for (const auto& voice : service.capturedScheduleVoices) bytes += charge(voice);
    }
    for (const auto& member : playableMemberRecords) bytes += charge(member.voice);
    for (const auto& scratch : actionPlayScratch)
        bytes += sideBytes(scratch.voiceStarts) + sideBytes(scratch.queueSuccessorVoiceStarts);
    for (const auto& replacement : actionQueueReplacementScratch) {
        for (const auto& voice : replacement.successorVoices) bytes += charge(voice);
    }
    for (const auto& ordinary : pendingOrdinarySelections)
        bytes += charge(ordinary.replacementVoice) + sideBytes(ordinary.nativeReplacement);
    const auto groupBytes = [&](const auto& groups) noexcept {
        std::size_t result = 0;
        for (const auto& group : groups) {
            for (const auto& slot : group.nativeReplacementSlots) result += sideBytes(slot.side);
            if (group.nativeRuntimeBacking)
                for (const auto& leaf : group.nativeRuntimeBacking->reprepareLeaves) result += charge(leaf.capture);
        }
        return result;
    };
    bytes += groupBytes(preparedPendingVariableGroups) + groupBytes(acceptedPendingVariableGroups);
    return bytes;
}

std::size_t Engine::PreparationStorageBytes() const noexcept {
    const auto column = [](const auto& storage) noexcept {
        return storage.capacity() * sizeof(typename std::decay_t<decltype(storage)>::value_type);
    };
    std::size_t bindingBytes = 0;
    for (const auto& pending : pendingStarts) bindingBytes += column(pending.preparedBindings);
    for (const auto& parked : parkRecords) bindingBytes += column(parked.preparedBindings);
    return ActionPlayStorageBytes() + ActionPlayDirectoryBytes() + ActionPlayDynamicBytes() +
        sourcePlayableMembers.RequestedBytes() +
        column(actionFiringPlanScratch) + column(actionStepPlanScratch) + column(actionVariableWriteScratch) +
        column(actionSelectionResetScratch) + column(actionFixedSelectionCommitInputs) + column(actionQueueResetScratch) +
        column(actionQueueCheckpointResetScratch) + column(actionPlayAttemptTokens) +
        column(initialPendingVariableOwnerScratch) +
        ImmediateEntryAttemptStorageBytes() + PendingSelectionStorageBytes() + CapturedVoiceStorageBytes() +
        queueProgramBanks.RequestedBytes() + originalQueueBankHolders.RequestedBytes() +
        queueScheduleStorage.StorageBytes() + bindingBytes +
        timelineStartScratch.starts.RequestedBytes() + timelineStartScratch.transactions.RequestedBytes() +
        timelineStartScratch.extraCommands.RequestedBytes() + timelineStartScratch.queueEvents.RequestedBytes() +
        originalSourceSubmissions.StorageBytes() + originalSinglePreparationHolders.RequestedBytes() +
        originalSinglePreparationHolders.DirectoryBytes() + originalQueueSourcePreparationHolders.RequestedBytes() +
        originalQueueSourcePreparationHolders.DirectoryBytes();
}

}

namespace harken {

PlayableExecutionCanonicalResult ResolvePlayableExecutionEntry(
    const PlayableExecutionAuthority& authority,
    const PlayableExecutionRequest& request) noexcept {
    return authority.Resolve(request);
}

namespace detail {

bool CommitPreparedVariableControlOwnerForTests(
    EngineActionPlayScratch::PreparedVariableControlOwnerContext* context) noexcept {
    return CommitPreparedVariableControlOwner(context, 0);
}

bool CancelPreparedQueueInstanceOwnerForTests(
    EngineActionPlayScratch::PreparedQueueInstanceOwnerContext* context)
    noexcept {
    return CancelPreparedQueueInstanceOwner(context);
}

bool CancelPreparedTimelineVoiceOwnerForTests(
    EngineActionPlayScratch::PreparedTimelineVoiceOwnerContext* context)
    noexcept {
    return CancelPreparedTimelineVoiceOwner(context);
}

bool CancelPreparedOccurrenceOwnerForTests(
    EngineActionPlayScratch::PreparedOccurrenceOwnerContext* context) noexcept {
    return CancelPreparedOccurrenceOwner(context);
}

} // namespace detail

} // namespace harken

namespace harken::detail {

namespace {
std::recursive_mutex g_timelineControl;
} // namespace

std::recursive_mutex& TimelineControlMutex() noexcept { return g_timelineControl; }

Engine* g_engine = nullptr;
// A replacement engine can reuse the same address. Zero denotes a call
// that began without a session, such as inspection before initialization.
static std::uint64_t g_engineLifetime = 1;

thread_local ApiCallScope* g_apiCall = nullptr;

ApiCallScope::ApiCallScope() noexcept : previous_(g_apiCall) {
    faultedAtEntry = g_engine != nullptr && g_engine->runtimeRecreateRequired;
    faultedInstanceAtEntry = g_engine ? g_engineLifetime : 0;
    g_apiCall = this;
}

ApiCallScope::~ApiCallScope() { g_apiCall = previous_; }

VnResult NormalizeApiResult(VnResult result) noexcept {
    if (result == VN_OK || g_apiCall == nullptr) return result;
    // The operation or a callback may have ended or replaced the engine.
    if (result == VN_RUNTIME_RECREATE_REQUIRED ||
        (g_engine != nullptr && g_engine->runtimeRecreateRequired &&
         (!g_apiCall->faultedAtEntry ||
          g_engineLifetime != g_apiCall->faultedInstanceAtEntry)))
        return VN_RUNTIME_RECREATE_REQUIRED;
    return g_apiCall->Failure().site == LogicAllocSite::None ? result : VN_OUT_OF_MEMORY;
}

VnResult ResolveApiResult(VnResult result, const LogicAllocFailure& failure) noexcept {
    const auto resolved = NormalizeApiResult(result);
    if (result != VN_OK && failure.site != LogicAllocSite::None && g_engine && g_apiCall &&
        g_apiCall->faultedInstanceAtEntry == g_engineLifetime) {
        LogRecord record{};
        record.level = VN_LOG_ERROR;
        record.code = kLogCodeLogicAllocFailure;
        record.arg0 = static_cast<std::uint64_t>(failure.site);
        record.arg1 = failure.object;
        g_engine->logicLogRing.Push(record);
    }
    return resolved;
}

bool CanonicalSetMutationBlocked() noexcept {
    return g_engine != nullptr &&
        (g_engine->canonicalPackSetBusy || g_engine->pendingVariableGroupReplacementActive);
}

namespace {
#if defined(_WIN32)
bool HasFixedOutputFormat(const VnConfig& config) noexcept {
    // The pre-open contract shipped with the scheduling fields. Appending
    // voice options must not demote an existing fixed-format 2.0 caller.
    return config.structSize >= offsetof(VnConfig, maxTransactionSpanFrames) +
               sizeof(VnConfig::maxTransactionSpanFrames) && config.sampleRate != 0 &&
           config.mixChannelLayout != VN_CHANNEL_LAYOUT_DEFAULT &&
           config.deviceChannelLayout != VN_CHANNEL_LAYOUT_DEFAULT;
}

struct PreparedOutputFormat {
    std::uint32_t sampleRate, blockFrames, mixLayout, deviceLayout;

    static PreparedOutputFormat From(const EngineConfig& config) noexcept {
        return {config.mixRate.SampleRate(), config.blockFrames,
                config.mixChannelLayout, config.deviceChannelLayout};
    }
    bool operator==(const PreparedOutputFormat&) const = default;
};

// Like g_engineOwner, a live ticket must be closed before unloading the DLL.
// Destruction may join a WASAPI thread and cannot run under the loader lock.
GameOutputResources* g_reservedOutput = nullptr;
PreparedOutputFormat g_reservedFormat{};
std::uint64_t g_outputGeneration = 0;
thread_local std::uint64_t g_ownedOutputGeneration = 0;

VnResult CheckOutputTicket(std::uint64_t ticket) noexcept {
    if (g_reservedOutput == nullptr || ticket != g_outputGeneration) return VN_STALE_HANDLE;
    return ticket == g_ownedOutputGeneration ? VN_OK : VN_IN_USE;
}

std::unique_ptr<GameOutputResources> TakeOutputReservation() noexcept {
    g_ownedOutputGeneration = 0;
    return std::unique_ptr<GameOutputResources>(std::exchange(g_reservedOutput, nullptr));
}
#endif

struct EnginePageOwner {
    std::unique_ptr<GameOutputResources> openingOutput;
    StablePageReservation pages;
    Engine* instance = nullptr;

    std::unique_ptr<ActionTimelineWorker> timelineWorker;

    bool monitorStarted = false;

    void RevokeAdmission() noexcept;
    ~EnginePageOwner();
};

// Public detachment leaves this owner alive until the existing teardown epilogue.
EnginePageOwner* g_engineOwner = nullptr;

} // namespace

ActionTimelineWorker* TimelineWorkerFor(const Engine& engine) noexcept {
    return g_engineOwner && g_engineOwner->instance == &engine
        ? g_engineOwner->timelineWorker.get() : nullptr;
}

namespace {

// Survives Term/Init so checked tokens cannot revive after reloading the same Packs.
std::uint64_t g_lastPackGeneration = 0;
EngineHandleGenerationFloors g_lastHandleGenerations{};
#if defined(HARKEN_TEST_CORE_INJECTION)
thread_local std::uint32_t g_testPlayableCapacity = 0;
thread_local std::uint32_t g_testModeCapacity = 0;
#endif
// Reinitialization is blocked from detachment through the last owner release,
// including rollback before publication. A callback can request Term, but
// only the outer Update may finish it once every callback frame has returned.
int g_callbackDepth = 0;
bool g_termPending = false;
bool g_callbackExceptionPending = false;
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
struct TestTimelineCapacityState {
    std::uint64_t generation = 0;
    TimelineCapacityOverrideForTest values{};
};
thread_local TestTimelineCapacityState g_testTimelineCapacity{};
std::atomic<std::uint64_t> g_testTimelineCapacityOwner{0};
std::atomic<std::uint64_t> g_testTimelineCapacityNextGeneration{1};
#endif

// Marks one user-callback invocation, so API re-entry (Vn_Term, Vn_Update)
// can tell it is running inside a callback frame.
struct CallbackScope {
    explicit CallbackScope(Engine& engine) : m_engine(engine) {
        engine.CompleteVariableOperation();
        ++g_callbackDepth;
        ++m_engine.callbackDispatchDepth;
    }
    ~CallbackScope() {
        --m_engine.callbackDispatchDepth;
        --g_callbackDepth;
    }

private:
    Engine& m_engine;
};

// Called only by the outer update, with the existing callback lifetime guard.
// A sink is acknowledged after invocation, even if its callback throws.
bool DispatchRuntimeFault(Engine& engine) {
    if (engine.runtimeFault.category == VN_RUNTIME_FAULT_NONE) return true;
    if (!engine.runtimeFaultNotificationDelivered && engine.config.onNotification != nullptr) {
        VnNotification notification{};
        notification.type = VN_NOTIFY_RUNTIME_RECREATE_REQUIRED;
        notification.blockTimestamp = engine.mixer.BlocksRendered();
        {
            CallbackScope callbackScope(engine);
            try {
                engine.config.onNotification(&notification, engine.config.notificationUserData);
            } catch (...) {
                engine.MarkCallbackFatal();
                g_callbackExceptionPending = true;
            }
        }
        engine.runtimeFaultNotificationDelivered = true;
        if (g_termPending || g_callbackExceptionPending) return false;
    }
    if (!engine.runtimeFaultLogDelivered && engine.config.logCallback != nullptr) {
        char text[1024];
        const auto& fault = engine.runtimeFault;
        std::snprintf(text, sizeof(text),
            "Runtime recreation required: category=%u at %s:%u in %s (repeated=%llu)",
            fault.category, fault.file, fault.line, fault.function,
            static_cast<unsigned long long>(fault.repeatCount));
        {
            CallbackScope callbackScope(engine);
            try {
                engine.config.logCallback(engine.config.logUserData, VN_LOG_ERROR,
                    VN_LOG_RUNTIME_RECREATE_REQUIRED, text);
            } catch (...) {
                engine.MarkCallbackFatal();
                g_callbackExceptionPending = true;
            }
        }
        engine.runtimeFaultLogDelivered = true;
        if (g_termPending || g_callbackExceptionPending) return false;
    }
    return true;
}

VnResult StopOutput(Engine& engine) noexcept {
    engine.hostBackend.Revoke();
    if (engine.gameOutputStartup.OwnsDevice()) return engine.gameOutputStartup.Stop();
    // Revoke the public render transaction first. A callback already admitted
    // may finish, while any later callback writes silence. Disable then closes
    // worker batch admission; StopCallback synchronously joins callback exit
    // before workers leave and the context is released.
    engine.device.RevokeRenderAdmission();
    engine.voices.DisableRenderWorkers();
    const VnResult stopResult = engine.device.StopCallback();
    const bool unbound = engine.voices.UnbindRealtimeWorkerDomain();
    engine.device.ReleasePrepared();
    return stopResult == VN_OK && unbound ? VN_OK : VN_DEVICE_ERROR;
}

VnResult StartRealDevice(Engine& engine,
                         const DeviceQueryResult* endpointObservation,
                         std::uint64_t* admissionGeneration) {
    ClearRealDeviceInitStage();
    if (admissionGeneration == nullptr) {
        return VN_DEVICE_ERROR;
    }
    *admissionGeneration = 0;
    if (!engine.voices.EnsureRenderWorkersReady()) {
        return VN_DEVICE_ERROR;
    }
    VnResult result = engine.device.Prepare(
        engine.mixer, engine.config, endpointObservation);
    if (result != VN_OK) {
        return VN_DEVICE_ERROR;
    }

    // The platform callback may begin here to establish its scheduling domain,
    // but DeviceBackend keeps render admission closed. Racing callbacks write
    // silence without consuming staging or advancing the mixer.
    std::uint64_t preparedGeneration = 0;
    result = engine.device.StartPrepared(&preparedGeneration);
    if (result != VN_OK ||
        !engine.device.CallbackRealtimeDomainReady()) {
        return VN_DEVICE_ERROR;
    }

    if (engine.config.renderWorkerCount != 0) {
        const RealtimeWorkerDomain domain = engine.device.WorkerDomain();
        if (!engine.voices.BindRealtimeWorkerDomain(domain) ||
            !engine.voices.EnableRealtimeRenderWorkers()) {
            return VN_DEVICE_ERROR;
        }
    }
    // The caller owns the lifecycle linearization point. No callback can
    // render until it commits this exact open generation after updating the
    // public engine state.
    *admissionGeneration = preparedGeneration;
    ClearRealDeviceInitStage();
    return VN_OK;
}

// Detach now even if a user callback still owns the Update stack. Keep the
// worker and its wake target alive until the final audio callback has left.
void EnginePageOwner::RevokeAdmission() noexcept {
    if (g_termPending) return;
    assert(g_engine == nullptr || g_engine == instance);
    g_termPending = true;
    g_engine = nullptr;
    if (!instance) return;
    instance->InvalidateProjectGenerationReservations();
    if (timelineWorker) timelineWorker->RequestStop();
    if (instance->config.hostDevice) instance->hostBackend.Revoke();
    // A background open has not committed admission and owns its device until
    // the startup thread finishes. Do not race its construction of the backend.
    if (!instance->gameOutputStartup.Opening()) instance->device.RevokeRenderAdmission();
}

EnginePageOwner::~EnginePageOwner() {
    const bool published = g_engineOwner == this;
    assert(published || !g_engineOwner);
    RevokeAdmission();
    g_engineOwner = nullptr;

    // Init rollback and the Term epilogue both own the control gate here.
    // The pending flag excludes reinitialization, and no control borrower
    // can reach this owner. Join and release host resources outside the gate.
    g_timelineControl.unlock();
    if (published) harken::remote::Shutdown(true);
    if (instance) {
        (void)StopOutput(*instance);
        timelineWorker.reset();
        instance->streamSeekHandoffs.CancelAllAfterAudioJoin();
        instance->actionSeeks.CancelAllAfterAudioJoin(VN_NOT_INITIALIZED);
        if (monitorStarted) harken::monitor::OnEngineTeardown(instance);
        instance->voices.DiscardAllStreamParkMailboxes();
        instance->voices.ServiceStreamWaits(instance->streams, true);
        if (instance->trace) tracing::RecordSessionTerminate(instance->trace.get());
        instance->variables.ReleaseOrdinaryReservations(*instance);
        instance->variables.TerminateSession();
        instance->CompleteVariableOperation();
        if (instance->trace) {
            tracing::Stop(instance->trace.get());
            instance->trace.reset();
        }
        std::destroy_at(instance);
    }
    openingOutput.reset();
    g_timelineControl.lock();
    if (published) {
        ++g_engineLifetime;
        if (g_engineLifetime == 0) ++g_engineLifetime;
    }
    g_termPending = false;
    memguard::Uninstall();
}

void TeardownEngine(Engine* engine) noexcept {
    assert(g_engineOwner && g_engineOwner->instance == engine && g_callbackDepth == 0);
    // Only a published session can have issued handles. Its worker has
    // already relinquished mutation rights, so snapshot the floors under control.
    g_lastPackGeneration = std::max(g_lastPackGeneration,
        engine->packComposition.CompositeGeneration());
    g_lastHandleGenerations.voice = std::max(g_lastHandleGenerations.voice,
        engine->ledger.GenerationHighWater());
    g_lastHandleGenerations.emitter = std::max(g_lastHandleGenerations.emitter,
        engine->emitters.GenerationHighWater());
    g_lastHandleGenerations.pack = std::max(g_lastHandleGenerations.pack,
        engine->packs.GenerationHighWater());
    g_lastHandleGenerations.playable = std::max(g_lastHandleGenerations.playable,
        engine->playableInstances.GenerationHighWater());
    delete g_engineOwner;
}
} // namespace

MonitorRequestContext BeginMonitorRequest(
    MonitorRequestOrigin origin, std::uint32_t operation) noexcept {
    return g_engine != nullptr ? g_engine->monitorRequests.Begin(origin, operation)
                               : MakeMonitorRequestContext(origin, operation);
}

std::uint64_t PackPreparationSession(const Engine& engine) noexcept {
    if (!g_apiCall || !g_apiCall->TopLevel() || g_engine != &engine || g_callbackDepth ||
        engine.trace || engine.callerOwnsTimeline || !TimelineWorkerFor(engine)) return 0;
    return g_engineLifetime;
}

TimelineControlScope::TimelineControlScope() noexcept {
    g_timelineControl.lock();
    if (g_engine && g_engine->timelineService)
        g_engine->timelineService->InvalidatePublication();
}
TimelineControlScope::~TimelineControlScope() {
    if (g_engineOwner && g_engineOwner->timelineWorker) g_engineOwner->timelineWorker->PruneOpens();
    g_timelineControl.unlock();
}

Engine* EngineForCurrentOperation() noexcept {
    return g_engine;
}

Engine* ActiveEngine() {
    std::lock_guard lock(g_timelineControl);
    if (g_engine && !g_engine->callerOwnsTimeline) {
        g_engine->callerOwnsTimeline = true;
        if (auto* worker = TimelineWorkerFor(*g_engine)) worker->RequestStop();
    }
    return g_engine;
}

#if HARKEN_ENGINE_DEV
void CaptureMonitorAcceptedRequest(monitor::RequestObservation& observation,
    std::uint32_t subject, std::uint64_t handle) noexcept {
    if (!observation.Active() || g_engine == nullptr) return;
    auto& engine = *g_engine;
    observation.Subject(subject, handle);
    MonitorEmitterOrigin origin{};
    if (subject == harken::monitor::kSubjectAction) {
        ActionFiringSnapshot snapshot{};
        if (!engine.actionFirings.Capture(handle, &snapshot)) return;
        observation.Content(snapshot.owner.projectId, snapshot.actionId, harken::monitor::kContentAction,
            snapshot.worldGeneration, snapshot.programSemanticFingerprint);
        observation.Relations(snapshot.root, handle, snapshot.acceptedLogicSequence);
        origin = snapshot.emitterOrigin;
    } else if (subject == harken::monitor::kSubjectPlayable) {
        MonitorContentIdentity content{};
        const auto view = engine.playableInstances.Classify(handle);
        if (!view.live || !engine.playableInstances.CaptureContentIdentity(handle, &content)) return;
        observation.Content(content.projectId, content.stableId, static_cast<unsigned>(view.kind),
            content.worldGeneration, content.programSemanticFingerprint, content.contentRevision);
        observation.Relations(handle, 0, 0);
        engine.playableInstances.CaptureEmitterOrigin(handle, &origin);
    } else if (subject == harken::monitor::kSubjectLogicalVoice) {
        const auto resolved = engine.ledger.Classify(handle);
        VoiceLedger::MonitorIdentity identity{};
        if (resolved.kind == VoiceLedger::HandleKind::Stale ||
            !engine.ledger.CaptureMonitorIdentity(resolved.ledgerSlot, &identity)) return;
        origin = identity.emitterOrigin;
    } else return;
    const auto context = engine.emitters.Context(origin.emitter);
    observation.Emitters(origin, engine.monitorEmitters.CaptureBinding(origin,
        context.stateEmitter, context.spatialEmitter));
}
#endif

#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
ScopedTimelineCapacityOverrideForTest::ScopedTimelineCapacityOverrideForTest(
    std::uint32_t events, std::uint32_t groups,
    std::uint32_t frameBatches, std::uint32_t originalConditionalRows) noexcept {
    if (g_engine != nullptr || g_termPending ||
        g_testTimelineCapacity.generation != 0) return;
    const auto generation = g_testTimelineCapacityNextGeneration.fetch_add(
        1, std::memory_order_relaxed);
    if (generation == 0) return;
    std::uint64_t empty = 0;
    if (!g_testTimelineCapacityOwner.compare_exchange_strong(empty, generation,
            std::memory_order_acq_rel, std::memory_order_acquire)) return;
    g_testTimelineCapacity = {generation, {events, groups, frameBatches, originalConditionalRows}};
    generation_ = generation;
}

ScopedTimelineCapacityOverrideForTest::~ScopedTimelineCapacityOverrideForTest()
    noexcept {
    if (generation_ == 0) return;
    if (g_testTimelineCapacity.generation != generation_ ||
        g_testTimelineCapacityOwner.load(std::memory_order_acquire) !=
            generation_) {
        assert(false && "Timeline capacity test scope must end on its owner thread");
        return;
    }
    g_testTimelineCapacity = {};
    g_testTimelineCapacityOwner.store(0, std::memory_order_release);
}

TimelineCapacityOverrideReadForTest ReadTimelineCapacityOverrideForTest(
    TimelineCapacityOverrideForTest* out) noexcept {
    const auto active =
        g_testTimelineCapacityOwner.load(std::memory_order_acquire);
    if (active == 0) return TimelineCapacityOverrideReadForTest::None;
    if (g_testTimelineCapacity.generation != active)
        return TimelineCapacityOverrideReadForTest::OtherThread;
    if (out != nullptr) *out = g_testTimelineCapacity.values;
    return TimelineCapacityOverrideReadForTest::CurrentThread;
}
#endif

#if defined(HARKEN_TEST_CORE_INJECTION)
void SetPlayableCapacitiesForTests(std::uint32_t playable, std::uint32_t modes) noexcept {
    g_testPlayableCapacity = playable;
    g_testModeCapacity = modes;
}

#endif

} // namespace harken::detail

namespace harken::detail {
bool HasTimelineWorker(const Engine& engine) noexcept { return TimelineWorkerFor(engine) != nullptr; }
} // namespace harken::detail

namespace harken {
bool native_backing::WorldContent::HasMusicBody(const SegmentScheduleProgramViewV1& segment) const noexcept {
    return HasNativeMusicBody(segment, ReadSegmentPlayCount(view_, segment.rootDefinition.stableId));
}

bool native_backing::PackContent::HasMusicBody(const SegmentScheduleProgramViewV1& segment) const noexcept {
    return HasNativeMusicBody(segment, ReadSegmentPlayCount(view_, segment.rootDefinition.stableId));
}

TimelineArmOperationDisposition WithdrawOrdinarySelection(Engine& engine,
    const EngineOrdinaryChildHandoff& handoff, std::size_t first) noexcept;

} // namespace harken

namespace harken_api {

#if defined(_WIN32) && defined(HARKEN_WINDOWS_GAME_LOW_LATENCY)
#endif

} // namespace

namespace harken::test {

#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
void ServiceImmediateLaneReceiptsAtObservedFenceForTest(
    Engine& engine, std::uint64_t observedAudioSequence) noexcept {
    ServiceImmediateLaneReceipts(engine, observedAudioSequence);
}
#endif

bool CollectInitialQueueTimingMembersForTest(
    Engine& engine, ActionFiringHandle firing,
    std::uint64_t finalEntryFrame, std::size_t* memberCount,
    std::size_t* programCount, std::size_t* eventCount,
    std::size_t* leafCount, std::size_t* groupCount,
    std::size_t* holderCount) noexcept {
    const auto* attempt = FindImmediateEntryAttempt(engine, firing);
    return attempt != nullptr && CollectInitialQueueTimingMembers(
        engine, *attempt, finalEntryFrame, memberCount, programCount,
        eventCount, leafCount, groupCount, holderCount);
}

#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
bool StageInitialQueueSuccessorMirrorsForTest(Engine& engine, ActionFiringHandle firing,
    std::size_t programCount) noexcept {
    const auto* attempt = FindImmediateEntryAttempt(engine, firing);
    if (attempt == nullptr || !attempt->initialService.Valid() ||
        attempt->initialService.slot >= engine.playableServices.size()) return false;
    const auto& candidate = engine.playableServices[attempt->initialService.slot];
    auto* row = engine.ResolvePlayableService(attempt->initialService,
        candidate.ownerInstance, candidate.ownerEpoch);
    return row != nullptr && StageInitialQueueSuccessorStartMirrors(
        engine, *row, *attempt, programCount, false);
}
#endif

PlayableStartStatus BuildTimelineVoiceInstallFromCut(
    Engine& engine, const ResolvedPlayablePropertyCutViewV1& cut,
    TimelineVoiceInstallDesc* out, const PackPartitionLease* leaseOrNull) noexcept {
    return BuildTimelineVoiceInstallFromCutForExport(engine, cut, out,
                                                     leaseOrNull);
}

PlayableStartStatus CaptureTimelineVoiceInstallFromCut(
    Engine& engine, const ResolvedPlayablePropertyCutViewV1& cut,
    TimelineSemanticTarget finalTarget, CapturedTimelineVoiceInstall* out,
    const PackPartitionLease* leaseOrNull) noexcept {
    return CaptureTimelineVoiceInstallFromCutForExport(engine, cut, finalTarget, out, leaseOrNull);
}

TimelineVoiceInstallDesc ProjectTimelineVoiceInstall(
    const CapturedTimelineVoiceInstall& captured) {
    return ProjectLegacyTimelineVoiceInstall(captured);
}

VnResult PreflightTimelineVoiceStart(
    const Engine& engine, const TimelineVoiceInstallDesc& install) noexcept {
    return PreflightTimelineVoiceStartForExport(engine, install);
}

VnResult PreflightTimelineVoiceStart(
    const Engine& engine, const TimelineVoiceInstallInput& input) noexcept {
    return PreflightTimelineVoiceStartForExport(engine, input);
}

TimelineVoiceInstallResult InstallTimelineVoiceStart(
    Engine& engine, const TimelineVoiceInstallDesc& install, ProgramGeneration programGeneration,
    PlayableInstanceHandle parentInstance, PlayableInstanceHandle playableRoot) {
    const auto inner = InstallTimelineVoiceStartForExport(engine, install, programGeneration,
        parentInstance, playableRoot);
    TimelineVoiceInstallResult result;
    result.status = inner.status;
    result.renderHandle = inner.renderHandle;
    result.emptySource = inner.emptySource;
    return result;
}

TimelineVoiceInstallResult InstallTimelineVoiceStart(
    Engine& engine, const TimelineVoiceInstallInput& input, ProgramGeneration programGeneration,
    PlayableInstanceHandle parentInstance, PlayableInstanceHandle playableRoot, bool publishOnInstallation,
    std::uint64_t startFrame) {
    const auto inner = InstallTimelineVoiceStartForExport(engine, input, programGeneration,
        parentInstance, playableRoot, publishOnInstallation, startFrame);
    TimelineVoiceInstallResult result;
    result.status = inner.status;
    result.renderHandle = inner.renderHandle;
    result.emptySource = inner.emptySource;
    return result;
}

} // namespace harken::test

namespace harken::detail {
bool BusEffectivelyAudible(const harken::Engine& engine,
                           std::uint32_t busIndex) {
    return BusEffectivelyAudibleWith(engine, busIndex, harken::kInvalidBusIndex,
                                     0, engine.busSoloActiveCount);
}
} // namespace harken::detail

namespace harken::detail {
std::uint64_t PinnedGenerationCount(harken::Engine& engine) {
    return static_cast<std::uint64_t>(engine.registry.RetiredCount()) +
           static_cast<std::uint64_t>(engine.packs.RetiringCount());
}
} // namespace harken::detail

// The per-call session-trace hook. Tracing OFF costs exactly the recorder
// null test — the one branch per API call the trace contract allows on the
// logic thread; the stateful variant additionally closes the Vn_TraceStart
// gate with an unconditional flag store. Returned by value: the temporary's
// destructor commits the record at the end of the hook expression. Kept
// outside the extern "C" blocks: these return a C++ type and must carry C++
// language linkage.
namespace harken::detail {
harken::TraceCallScribe TraceQuery(harken::Engine* engine,
                                  std::uint16_t callId) noexcept {
    harken::TraceRecorder* recorder =
        (engine->trace != nullptr && harken::tracing::Active(engine->trace.get()))
            ? engine->trace.get()
            : nullptr;
    return harken::TraceCallScribe(recorder, callId);
}

void FinishCaptureTrace(harken::TraceCallScribe& trace, VnResult result,
                        const std::uint32_t* requiredCount) noexcept {
    const std::uint32_t recordedRequired =
        result == VN_OK && requiredCount != nullptr
            ? *requiredCount
            : harken::kTraceRequiredCountUnavailable;
    trace.U32(harken::kTraceCaptureResultFeature)
        .U32(harken::kTraceCaptureResultVintage)
        .U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result)))
        .U32(recordedRequired);
}
} // namespace harken::detail


namespace harken {

bool Engine::PreparePendingVariableReplacementQueueFutures(EngineActionPlayScratch& producer,
    const EngineImmediateEntryAttempt& attempt, EngineActionPlayScratch& child,
    VnResult& result, bool& programCapacityRefused) noexcept {
    const auto* scope = activePendingVariableGroupReplacement_;
    auto* group = OriginalPendingVariableGroupForReprepare(producer, attempt);
    if (!pendingVariableGroupReplacementActive || scope == nullptr || group == nullptr ||
        scope->group_ != group || scope->producer_ != &producer || scope->attempt_ != &attempt ||
        scope->producerGeneration_ != producer.storage.generation || scope->attemptGeneration_ != attempt.generation ||
        scope->cut_ != group->cut || !group->ReprepareReady() ||
        FindFrontierAttempt(*this, group->reprepare_.replacementChildren) != &child ||
        child.row != producer.row || child.prepared ||
        child.storage.phase != EngineFrontierAttemptPhase::PendingVariableChildren ||
        !MatchesPendingVariableReplacementProducer(child, producer, attempt) ||
        child.frontierQueueCount > child.storage.frontierQueues.size()) return false;
    for (std::uint32_t index = 0; index < child.frontierQueueCount; ++index)
        if (!MatchesPendingVariableReplacementQueueIssuer(child, child.storage.frontierQueues[index],
                attempt.root, attempt.generation)) return false;
    QueuePreparationEntry entry(*this, child, attempt, result, programCapacityRefused);
    return PrepareQueueFuturesCore(entry, child);
}

} // namespace harken

#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
namespace harken::test {
bool PrepareNativeQueueResetResourcesForTest(Engine& engine, std::uint32_t serviceSlot,
    std::uint32_t scratchSlot, const QueueInstanceTable::PreparedCatalogResetScope& scope,
    const PreparedQueueReplacementOrder& order) noexcept {
    if (serviceSlot >= engine.playableServices.size() ||
        scratchSlot >= engine.actionQueueReplacementScratch.size()) return false;
    ImmediateActionPlan plan{};
    plan.engine = &engine;
    return PrepareImmediateActionQueueReplacement(plan, engine.playableServices[serviceSlot],
        engine.actionQueueReplacementScratch[scratchSlot], &scope, &order);
}
void AbandonNativeQueueResetResourcesForTest(Engine& engine, std::uint32_t count) noexcept {
    ImmediateActionPlan plan{};
    plan.engine = &engine;
    plan.queueResetCount = 1;
    plan.queueReplacementCount = count;
    plan.nativeResetBatchPrepared = true;
    ReleaseImmediateActionQueueReplacements(&plan, 1);
}
bool CancelNativeQueueResetResourcesForTest(Engine& engine, std::uint32_t scratchSlot) noexcept {
    return scratchSlot < engine.actionQueueReplacementScratch.size() &&
        ReleaseImmediateActionQueueReplacement(engine, engine.actionQueueReplacementScratch[scratchSlot]);
}
}
#endif


namespace harken::detail {

VnResult PlayVoiceRaw(const VnPlayDesc* desc,
                      VnVoiceHandle* outHandle) noexcept {
    return PlayVoiceRaw(desc, outHandle, {});
}

VnResult PlayVoiceRaw(const VnPlayDesc* desc, VnVoiceHandle* outHandle,
                     const MonitorRequestContext& request, monitor::RequestObservation* observation) noexcept {
    TimelineControlScope control;
    harken::monitor::IdentityMutationScope identityMutation;
    if (CanonicalSetMutationBlocked()) {
        return VN_IN_USE;
    }
    try {
        VariableOperationScope variableOperation(detail::EngineForCurrentOperation());
        return PlayImpl(desc, outHandle, request, false, nullptr, observation);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }
}

}

namespace harken {

Engine::~Engine() {
    (void)detail::StopOutput(*this);
    timelineGroupCapturePreparation.Detach();
    timelinePool.DetachImmediateLaneRowStoragePreparation();
    timelinePool.SetImmediateLaneGroupDisposalObserver(nullptr, nullptr);
    InvalidateProjectGenerationReservations();
    for (auto& row : playableServices) {
        for (auto& held : row.sourceStartLanes) {
            held->original.Return();
            const bool returned = !held->sourceArm.Valid() || ReturnSourceStartLane(held->sourceArm, held->source);
            assert(returned);
            (void)returned;
        }
        row.sourceStartLanes.clear();
    }
    for (auto& revision : logicPacks.pending) revision.dynamicBusTapBacking.Release();
    // Private readers are unread loans, distinct from completed audio fences.
    for (std::uint32_t index = 0; index < immediateEntryAttempts.size(); ++index) {
        auto& attempt = immediateEntryAttempts[index];
        attempt.plainLayout = {};
        // This is the Engine's own original structural output. Real joined
        // teardown does not fabricate a capture/ACK or clear foreign loans.
        attempt.originalLaneLifetime.Return();
        attempt.originalLaneFactoryRoot = 0;
        attempt.originalLaneFactoryAttemptGeneration = 0;
        // Owner teardown is joined and foreign caps must already be returned.
        // This clears only the certificate, never a native count or receipt.
        if (attempt.originalC0Factory != nullptr)
            attempt.originalC0Factory->ClearCertificateAfterNativeDisposition();
        for (auto& source : attempt.plainSources) {
            if (!source.bindingReader.Valid()) continue;
            const bool released = source.bindingReader.Release(0);
            assert(released);
            (void)released;
        }
    }
    // Original caps and tables are still alive after callback quiescence.
    ReturnPreparedActionDeferredLoansAfterQuiescence();
    // Child cancellation needs the original unpublished command reservation.
    for (auto& group : acceptedPendingVariableGroups) {
        const bool returned = CancelPendingVariableGroupChildren(group);
        assert(returned);
        (void)returned;
    }
    for (auto& scratch : actionPlayScratch) {
        scratch.privateInitialVcPageCohort.ReleasePageTransferProofs();
        scratch.privateInitialVcPageCohort.ReleaseLaneTransferProofs();
        scratch.variableControlOwnerContext.serviceCommitProof.Release();
        scratch.playableTreeExecutor.ReleaseCommitProofs();
        for (const auto side : scratch.VoiceOwnerContextSides())
            for (auto& owner : side) owner.ReleaseCommitProofs();
        scratch.variableControlDiscreteDecisionOwnerContext.ticketCommitProof.Release();
        scratch.variableControlContinuousDecisionOwnerContext.ticketCommitProof.Release();
        scratch.variableControlOwnerContext.commitProof.Release();
    }
    preparedVoiceCommandBatchProof.Release();
    if (originalQueueReplacementBatch != nullptr) {
        const bool closed = originalQueueReplacementBatch->Close();
        assert(closed);
        (void)closed;
    }
    for (auto& replacement : actionQueueReplacementScratch) {
        // A failed private start can still borrow the action and playable tables.
        // Destroy its cancellation owner while both tables are alive.
        replacement.musicCandidate.reset();
        if (!replacement.nativeReplacement.Valid()) continue;
        const auto* holder = OriginalQueueReplacementFor(replacement);
        if (holder != nullptr && holder->phase >= OriginalQueueReplacementHolder::Phase::Selected) continue;
        const bool returned = CancelOriginalQueueReplacementBody(replacement);
        assert(returned);
        (void)returned;
    }
    for (auto& resource : authoredStopResources) {
        resource.nativeControlCommit.Release();
        resource.nativeStopLaneOwner.Return();
    }
    originalSourceSubmissions.ReturnContinuationPublicationsAfterQuiescence();
    queueInstances.EndOriginalConditionalAssociationsAfterQuiescence();
    for (auto& bank : queueProgramBanks) {
        bank.continuationLane.ReturnAfterQuiescence();
        bank.chain.original.Release();
        const bool sourceReturned = bank.chain.sourceReader.Release(UINT64_MAX);
        assert(sourceReturned);
        (void)sourceReturned;
        bank.chain.following = nullptr;
    }
    if (originalQueueReplacementHolders.size() != 0)
        for (std::uint32_t i = 0; i < originalQueueReplacementHolders.size(); ++i) {
            auto& holder = originalQueueReplacementHolders[i];
            if (holder.phase == OriginalQueueReplacementHolder::Phase::Empty) continue;
            holder.sourceArmCommit.Release();
            holder.sourceVoiceCommit.Release();
            for (auto& proof : holder.sourceEffectCommits) proof.Release();
            holder.calendar.ReturnOwnStorageAfterQuiescence();
            const bool returned = holder.conditionalReader.Release();
            assert(returned);
            (void)returned;
            holder.selected.Release();
            holder.domain.ReturnOwnStorageAfterQuiescence();
            holder.clock.Release();
            holder.current.Release();
            holder.serviceRetention.Return();
            holder.bankRetention.Release();
            holder.oldBankRetention.Release();
        }
    // Joined shutdown withdraws Engine associations before their native
    // baselines. Every foreign borrower must return before Engine death.
    for (auto& current : originalSingleCurrentHolders) {
        current.Dispose();
        current.retirementHold.Release();
    }
    // Callback and workers are joined. Voices still playing keep timeline and
    // entry uses on the group cuts; drop them so each group can close its cut.
    variables.ReleaseReadCutUsesAfterQuiescence();
    // Joined owner teardown ends this observer ledger without claiming native disposal.
    for (auto& original : pendingVariableQueueNativeOrigins) original = {};
    for (auto& original : pendingVariableFutureNodes) original = {};
    for (auto& group : preparedPendingVariableGroups) group.futureNodeCount = 0;
    for (auto& group : acceptedPendingVariableGroups) group.futureNodeCount = 0;
    for (auto& group : preparedPendingVariableGroups) group.queueNativeOriginCount = 0;
    for (auto& group : acceptedPendingVariableGroups) group.queueNativeOriginCount = 0;
    for (auto& group : preparedPendingVariableGroups) {
        const bool closed = group.Close(*this);
        assert(closed);
        (void)closed;
    }
    for (auto& group : acceptedPendingVariableGroups) {
        const bool closed = group.Close(*this);
        assert(closed);
        (void)closed;
    }
    for (auto& source : pendingVariableLeafSources) {
        assert(source.group == nullptr);
        ReturnPendingVariableLeafSource(source);
    }
    for (auto& storage : actionPlayStorage) {
        const bool cancelled = storage.initialSelectionBatch.Cancel();
        assert(cancelled);
        (void)cancelled;
    }
    for (auto& ordinary : pendingOrdinarySelections) {
        const bool closed = ClosePendingOrdinarySelection(ordinary);
        assert(closed);
        (void)closed;
    }
    for (auto& original : originalPlayableLifetimeHolders) original.Release();
    // Actual callback/worker join has completed. Return structural own
    // factory outputs before their Source/Body receivers are shut down.
    for (auto& proof : originalSingleOccurrenceCommitProofs) proof.Release();
    compositeCompletionOwners.ReleaseOriginalPreparedLeafCommitProofsForQuiescentOwnerTeardown();
    originalQueueSourcePreparationHolders.ForEachConstructed([](auto& original) { original.ReturnAfterJoinedTerm(); });
    originalSinglePreparationHolders.ForEachConstructed([](auto& original) { original.ReturnAfterJoinedTerm(); });
    for (auto& original : originalSingleOccurrenceBaselines) original.Release();
    for (auto& original : originalSingleDecisionBaselines) original.Release();
    // Actual callback/worker join permits own structural Return, never a
    // fabricated leaf completion or a forced foreign Return.
    for (auto& original : originalCompositeCompletionPreparations) original.original_.Release();
    for (auto& original : originalOccurrencePreparations) original.original_.Release();
    // Pool backing outlives the genuine conditional group-loan returns.
    queueInstances.EndOriginalConditionalsForQuiescentOwnerTeardown();
    if (originalQueueConditionalHolders.size() != 0)
        for (std::uint32_t index = 0; index < originalQueueConditionalHolders.size(); ++index)
            assert(queueInstances.OriginalConditionalOwnerEmpty(
                originalQueueConditionalHolders[index].baseline,
                originalQueueConditionalHolders[index].clock));
    // These are storage baselines, not fabricated audio completion fences.
    // Every external loan must have returned before the owning Engine dies.
    for (std::size_t index = 0; index < originalQueueGroupHolders.size(); ++index)
        originalQueueGroupHolders[index].Release();
    for (auto& holder : originalQueueLifetimeHolders) holder.Release();
    for (auto& holder : originalQueueBankHolders) {
        holder.baseline.Release();
        holder.reservation.Release();
    }
    // Join every offline/real-time worker before Source registry destruction.
    // Disposed Source records can still have a physical installed Slot loan.
    voices.ShutdownOriginalSourceBodiesAfterQuiescence();
    variables.ShutdownReadCutsAfterQuiescence();
    originalSourceSubmissions.ShutdownAfterQuiescence();
    ReturnScheduleCohortSourceLoansAfterQuiescence();
    mixer.FinishControlHeaderAckAfterQuiescence();
    for (auto& resource : authoredStopResources) {
        auto& range = resource.originalControlHeader;
        if (range.State() == CommandQueue::OriginalRangeState::Published) {
            const bool completed = commands.CompleteOriginalControlHeaderRange(
                range, CommandQueue::OriginalControlDisposition::QuiescedDiscard);
            assert(completed);
            (void)completed;
        }
        // Workers and deferred native ACK have already joined/returned.
        // External origins must return before their owning Engine dies.
        const bool released = resource.ReturnOriginalControlHeaderAfterDisposition();
        assert(released);
        (void)released;
    }
    // Joined Source/Body/control exit precedes our service storage Return.
    for (auto& bank : queueProgramBanks) {
        const bool returned = ReleaseQueueProgramMembers(bank);
        assert(returned);
        (void)returned;
        bank.scheduleStorageLoan.Reset();
    }
    ReturnOriginalPlayableServiceStorageAfterQuiescence();
    ShutdownOriginalPackIdentityLeasesAfterQuiescence();
    // Executors borrow scratch tokens, whose sparse backing is destroyed first.
    for (auto& storage : actionPlayStorage) storage.playableTreeExecutor.reset();
}

void Engine::CompleteVariableOperation() noexcept {
    if (variableOperationDepth != 0 || !variables.HasStagedOutcomes()) return;
    VariableOutcomeRecord outcome{};
    while (variables.PopOutcome(&outcome)) {
        if (trace != nullptr) tracing::RecordVariableOutcome(trace.get(), outcome);
        if (variableOutcomeSink != nullptr) variableOutcomeSink(variableOutcomeSinkContext, outcome);
    }
    variables.MarkOutcomeDeliveryComplete();
    variables.FinishOutcomeDelivery();
}

VariableOperationScope::~VariableOperationScope() noexcept {
    if (engine_ == nullptr || (activeEngine_ && detail::EngineForCurrentOperation() != engine_)) return;
    if (hold_) {
        assert(engine_->variableOperationDepth != 0);
        --engine_->variableOperationDepth;
    }
    engine_->CompleteVariableOperation();
}
}

namespace harken {
bool Engine::IsRegisteredPrivateVcProducerFor(const EngineActionPlayScratch& scratch,
    const EngineImmediateEntryAttempt& attempt, bool requirePreparedLeaves) noexcept {
    if (!MatchesPrivateImmediateVcProducerChain(*this, attempt, true)) return false;
    auto token = attempt.privateVcProducerHead;
    std::uint32_t found = 0;
    for (std::uint32_t index = 0; index < attempt.privateVcProducerCount; ++index) {
        const auto* producer = FindFrontierAttempt(*this, token);
        if (producer == &scratch) ++found;
        token = producer->privateInitialVcPageCohort.rootProducerNext;
    }
    return found == 1 && !token.Valid() &&
        (!requirePreparedLeaves || MatchesPendingInitialVariableLeafMembers(*this, scratch));
}
} // namespace harken

namespace harken::detail {
bool ResetPlayableServiceDeferredForTests(Engine& engine, EnginePlayableServiceRow& row) noexcept {
    return ResetPlayableStartRow(engine, row, nullptr) == PlayableStartResetResult::Deferred;
}
bool ProvePrivateInitialVcPageTransferForTests(Engine& engine, EngineActionPlayScratch& scratch) noexcept {
    return ProvePrivateInitialVcPageTransfer(engine, scratch);
}
bool ProvePrivateInitialVcPageBatchTransferForTests(Engine& engine, EngineActionPlayScratch& scratch) noexcept {
    return ProvePrivateInitialVcPageBatchTransfer(engine, scratch);
}
bool ProvePrivateInitialVcLaneTransferForTests(Engine& engine, EngineActionPlayScratch& scratch) noexcept {
    return ProvePrivateInitialVcLaneTransfer(engine, scratch);
}
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
bool MatchesPrivateImmediateVcProducerChainForTests(Engine& engine,
    const EngineImmediateEntryAttempt& attempt) noexcept {
    return MatchesPrivateImmediateVcProducerChain(engine, attempt, true);
}
#endif
bool CanResetActionPlayScratchForTests(EngineActionPlayScratch& scratch) noexcept {
    Engine::NativeBackingReturnPlan resetPlan;
    return g_engine != nullptr && PrepareImmediateActionPlayScratchReset(*g_engine, &scratch, &resetPlan);
}
} // namespace harken::detail

bool harken::detail::DirectWorldHasActionProgram(VnActionId actionId) noexcept {
    if (harken::IsNull(actionId))
        return false;
    std::lock_guard lock(TimelineControlMutex());
    const auto* engine = EngineForCurrentOperation();
    if (engine == nullptr)
        return false;
    return FindCanonicalActionProgram(*engine, actionId) != nullptr;
}

VnResult harken::detail::PostActionWithValidation(
    const VnPostActionDesc* desc, VnActionFiringHandle* outFiring,
    ActionAdmissionValidator validator, const void* context,
    bool journalCall, const MonitorRequestContext& request, monitor::RequestObservation* observation,
    std::uint64_t ownerPackStableId, const std::int64_t* position) {
    try {
        if (outFiring == nullptr) {
            return VN_INVALID_ARG;
        }
        *outFiring = 0;
        if (desc == nullptr || desc->structSize != sizeof(VnPostActionDesc) ||
            desc->flags != 0 || desc->actionId == VnObjectId{} ||
            desc->reserved0 != 0) {
            return VN_INVALID_ARG;
        }
        if (observation) {
            observation->TargetContent(desc->actionId, harken::monitor::kContentAction);
            observation->Submitted();
        }
        harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr || engine->callbackFatalSticky) {
            return VN_NOT_INITIALIZED;
        }
        if (engine->runtimeRecreateRequired) {
            return VN_RUNTIME_RECREATE_REQUIRED;
        }
        harken::VariableOperationScope variableOperation(engine);
        harken::TraceCallScribe trace =
            journalCall
                ? TraceStateful(engine, harken::kTraceCallPostAction)
                : harken::TraceCallScribe(nullptr, harken::kTraceCallPostAction);
        if (journalCall) {
            trace.U32(ownerPackStableId ? harken::kTracePostActionOwnerVersion : 2u)
                .U32(desc->structSize)
                .U32(desc->flags)
                .ObjectId(desc->actionId)
                .U64(engine->trace != nullptr && harken::tracing::Active(engine->trace.get())
                         ? harken::tracing::RecordedEmitterHandle(engine->trace.get(), desc->emitter)
                         : desc->emitter)
                .U64(desc->callerSeed)
                .U64(desc->reserved0);
            if (ownerPackStableId) trace.U64(ownerPackStableId);
        }

        const harken::VoiceManager::Batch voiceBatch(engine->voiceManager);
        if (position) trace.MarkUnreplayable();
        const auto result = SubmitImmediateAction(engine, desc, outFiring, validator, context,
                                                  request, ownerPackStableId, trace, position, observation);
        if (result == VN_OK && !engine->runtimeRecreateRequired)
            engine->AcceptSourceCommandPublications();
        if (journalCall) {
            trace.U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result)))
                .FiringOutput(result == VN_OK ? *outFiring : 0);
            if (result == VN_OK) {
                trace.U64(engine->actionCommitBundle.Sequence())
                    .U64(engine->variables.CurrentWorldGeneration());
            }
            const auto& token = engine->lastPairedProjectGenerationToken;
            const std::int32_t admission =
                TokenIsPaired(token)
                    ? static_cast<std::int32_t>(engine->lastPreviewBusAdmission)
                    : 3;
            trace.U64(token.projectSessionId)
                .U64(token.runtimeEpoch)
                .U64(token.authoringRevision)
                .U64(token.submissionSerial)
                .U64(engine->lastPairedPublishedBusFingerprint)
                .U64(engine->lastPairedCompileTargetProfileFingerprint)
                .U32(static_cast<std::uint32_t>(admission));
        }
        return result;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }
}

// Keep the public point capacity and scope values synchronized with the
// internal engine vocabulary.
static_assert(harken::kMaxCurvePoints == VN_CURVE_MAX_POINTS,
              "curve point capacity mirror drift");
static_assert(harken::kTargetScopeVoice == VN_TARGET_SCOPE_VOICE &&
                  harken::kTargetScopeBus == VN_TARGET_SCOPE_BUS,
              "target scope mirror drift");

namespace harken_api::EngineSession {

VnResult BeginOutputPreparation(const VnConfig* config, uint64_t* outTicket) {
    harken::detail::TimelineControlScope control;
    if (!outTicket) return VN_INVALID_ARG;
    *outTicket = 0;
#if defined(_WIN32)
    using namespace harken::detail;
    try {
        if (CanonicalSetMutationBlocked()) return VN_IN_USE;
        if (g_engine || g_termPending) return VN_ALREADY_INITIALIZED;
        if (g_reservedOutput || harken::monitor::InitWouldExceedProcessCap()) return VN_IN_USE;
        harken::EngineConfig resolved{};
        const auto result = harken::ResolveConfig(config, &resolved);
        if (result != VN_OK) return result;
        if (config->deviceMode != VN_DEVICE_REAL || resolved.renderWorkerCount != 0 ||
            !HasFixedOutputFormat(*config)) return VN_CAPABILITY_UNAVAILABLE;
        if (g_outputGeneration == UINT64_MAX) return VN_IN_USE;
        auto output = std::make_unique<harken::GameOutputResources>();
        output->startup.Begin(output->device, resolved, nullptr);
        g_reservedFormat = PreparedOutputFormat::From(resolved);
        g_reservedOutput = output.release();
        g_ownedOutputGeneration = ++g_outputGeneration;
        *outTicket = g_outputGeneration;
        return VN_OK;
    } catch (...) { return VN_DEVICE_ERROR; }
#else
    (void)config;
    return VN_CAPABILITY_UNAVAILABLE;
#endif
}

VnResult CancelOutputPreparation(uint64_t ticket) {
    harken::detail::TimelineControlScope control;
#if defined(_WIN32)
    using namespace harken::detail;
    const auto checked = CheckOutputTicket(ticket);
    if (checked != VN_OK) return checked;
    auto output = TakeOutputReservation();
    return output->startup.Stop();
#else
    (void)ticket;
    return VN_CAPABILITY_UNAVAILABLE;
#endif
}

static VnResult InitEngine(const VnConfig* config, uint64_t ticket) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    harken::ClearRealDeviceInitStage();
#if defined(_WIN32)
    if (ticket) {
        const auto checked = harken::detail::CheckOutputTicket(ticket);
        if (checked != VN_OK) return checked;
    } else if (harken::detail::g_reservedOutput) {
        return VN_IN_USE;
    }
#else
    (void)ticket;
#endif
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    if (harken::detail::g_engine != nullptr) {
        return VN_ALREADY_INITIALIZED;
    }
    // A deferred in-callback teardown still owns the detached engine until
    // the outer Vn_Update reaches the epilogue; the session is not over
    // yet, so a re-init inside that window is refused.
    if (harken::detail::g_termPending) {
        return VN_ALREADY_INITIALIZED;
    }

    harken::EngineConfig baseResolution;
    VnResult result = harken::ResolveConfig(config, &baseResolution);
    if (result != VN_OK) {
        return result;
    }

    // Query once for every real-device open. During Init, a concrete result may
    // resolve the legacy DEFAULT layout and sampleRate == 0 request. The second
    // resolver call reruns the same complete validation and derived-budget
    // logic as the fallback pass, so an observed rate cannot bypass capacity
    // checks. Later opens use observations only and never enter this resolver.
    harken::DeviceQueryResult initialDeviceQuery{};
    const harken::DeviceQueryResult* initialEndpointObservation = nullptr;
    bool fixedDeviceFormat = false;
#if defined(_WIN32)
    fixedDeviceFormat = !baseResolution.nullDevice && harken::detail::HasFixedOutputFormat(*config);
    if (ticket && (!fixedDeviceFormat || config->deviceMode != VN_DEVICE_REAL ||
        baseResolution.renderWorkerCount != 0 ||
        harken::detail::PreparedOutputFormat::From(baseResolution) != harken::detail::g_reservedFormat)) {
        return VN_INVALID_CONFIG;
    }
#endif
    if (!baseResolution.nullDevice && !fixedDeviceFormat &&
        harken::QueryDefaultDeviceFormat(&initialDeviceQuery)) {
        initialEndpointObservation = &initialDeviceQuery;
    }
    const std::uint32_t observedChannels =
        initialEndpointObservation != nullptr &&
                (initialDeviceQuery.knownFields &
                 harken::kDeviceQueryChannelsKnown) != 0
            ? initialDeviceQuery.channels
            : 0u;
    const std::uint32_t observedSampleRate =
        initialEndpointObservation != nullptr &&
                (initialDeviceQuery.knownFields &
                 harken::kDeviceQuerySampleRateKnown) != 0
            ? initialDeviceQuery.sampleRate
            : 0u;
    harken::EngineConfig resolved;
    result = harken::ResolveConfigForInitialDevice(
        config, observedChannels, observedSampleRate, &resolved);
    if (result != VN_OK) {
        return result;
    }

#if defined(HARKEN_TEST_CORE_INJECTION)
    if (resolved.nullDevice) {
        if (harken::detail::g_testPlayableCapacity != 0) {
            resolved.maxPlayableInstances = std::min(resolved.maxPlayableInstances,
                harken::detail::g_testPlayableCapacity);
        }
        if (harken::detail::g_testModeCapacity != 0) {
            resolved.maxContainerInstances = std::min(resolved.maxContainerInstances,
                harken::detail::g_testModeCapacity);
        }
    }
#endif
    if (harken::monitor::InitWouldExceedProcessCap()) {
        return VN_IN_USE;
    }
#if defined(_WIN32)
    // Once validated, the local owner closes the reservation on every failed construction path.
    auto preparedOutput = ticket ? harken::detail::TakeOutputReservation() : nullptr;
#endif
    std::unique_ptr<harken::detail::EnginePageOwner> engineOwner;
    harken::Engine* engine = nullptr;
    try {
        // Construction preallocates every pool (voices, buses, effect instance
        // pools, queues) up front. A resolved config that passes the capacity
        // ceilings can still exceed what this machine can actually allocate; a
        // std::bad_alloc — or any construction failure — must become a defined
        // result code here rather than propagating out of the C ABI. On a ctor
        // throw the object is fully unwound and the assignment never ran, so
        // g_engine stays null (it was null on entry).
        // Native Queue replacement retains the original conditional while its
        // Current keeps playing. Reserve that ownership storage at normal Init.
        std::uint32_t originalConditionalRows = UINT32_MAX;
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
        harken::detail::TimelineCapacityOverrideForTest originalCapacity{};
        if (harken::detail::ReadTimelineCapacityOverrideForTest(&originalCapacity) ==
            harken::detail::TimelineCapacityOverrideReadForTest::CurrentThread &&
            originalCapacity.originalConditionalRows != 0)
            originalConditionalRows = originalCapacity.originalConditionalRows;
#endif
        engineOwner = std::make_unique<harken::detail::EnginePageOwner>();
        harken::memguard::Install();
#if defined(_WIN32)
        if (preparedOutput) {
            engineOwner->openingOutput = std::move(preparedOutput);
        } else if (config->deviceMode == VN_DEVICE_REAL_BACKGROUND && resolved.renderWorkerCount == 0) {
            try {
                auto opening = std::make_unique<harken::GameOutputResources>();
                opening->startup.Begin(opening->device, resolved, initialEndpointObservation);
                engineOwner->openingOutput = std::move(opening);
            } catch (...) {
                return VN_DEVICE_ERROR;
            }
        }
#endif
        if (!engineOwner->pages.Reserve(sizeof(harken::Engine), alignof(harken::Engine)) ||
            !engineOwner->pages.CommitThrough(sizeof(harken::Engine))) {
            throw harken::detail::LogicPreparationFailure{};
        }
        engine = std::construct_at(static_cast<harken::Engine*>(engineOwner->pages.Address()),
            resolved, harken::detail::g_lastPackGeneration, originalConditionalRows,
            harken::detail::g_lastHandleGenerations, engineOwner->openingOutput.get());
        engineOwner->instance = engine;
        // Null sessions are explicitly stepped by the caller (including replay).
        if (resolved.hostDevice || !resolved.nullDevice)
            engineOwner->timelineWorker = std::make_unique<harken::detail::ActionTimelineWorker>(*engine);
    } catch (...) {
        harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_INVALID_CONFIG;
    }
    // Store the caller's config at its declared vintage for a later
    // Vn_TraceStart to journal (the trace header records the session's
    // origin, including randomSeed). Callback and user-data pointers are
    // process-local and meaningless to a replay, so the stored copy nulls
    // them; ResolveConfig already validated structSize as a known vintage.
    std::memcpy(&engine->traceOrigin.requested, config, config->structSize);
    engine->traceOrigin.requested.onNotification = nullptr;
    engine->traceOrigin.requested.notificationUserData = nullptr;
    engine->traceOrigin.requested.logCallback = nullptr;
    engine->traceOrigin.requested.logUserData = nullptr;
    engine->traceOrigin.resolvedSampleRate = resolved.mixRate.SampleRate();
    engine->traceOrigin.resolvedDeviceLayout = resolved.deviceChannelLayout;
#if defined(_WIN32)
    if (engineOwner->openingOutput) {
        engine->suspended = config->deviceMode == VN_DEVICE_REAL_BACKGROUND;
        engine->gameOutputStartup.Attach(engine->mixer);
        if (!engine->suspended && engine->gameOutputStartup.Finish(engine->device, true) != VN_OK) {
            return VN_DEVICE_ERROR;
        }
    } else
#endif
    if (!resolved.nullDevice) {
        // Real device: build and start the platform's shared-mode backend.
        // Any failure — including a build with no real backend — unwinds init
        // completely; the engine never silently downgrades to the null device.
        VnResult device = VN_DEVICE_ERROR;
        std::uint64_t admissionGeneration = 0;
        try {
            device = harken::detail::StartRealDevice(
                *engine, initialEndpointObservation,
                &admissionGeneration);
        } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);}
        if (device == VN_OK &&
            !engine->device.CommitRenderAdmission(admissionGeneration)) {
            device = VN_DEVICE_ERROR;
        }
        if (device != VN_OK) {
            return VN_DEVICE_ERROR;
        }
    }
    // Background output publishes a suspended engine for content preparation.
    // Even a refused monitor start may have attached the session to its hub.
    engineOwner->monitorStarted = true;
    const VnResult monitorInit = harken::monitor::OnEngineInit(engine);
    if (monitorInit != VN_OK) return monitorInit;
    harken::detail::g_engineOwner = engineOwner.release();
    harken::detail::g_engine = engine;
    if (resolved.hostDevice) {
        engine->hostBackend.Admit();
    }
    return VN_OK;
    });
}

VnResult Init(const VnConfig* config) {
    return InitEngine(config, 0);
}

VnResult InitWithOutputPreparation(const VnConfig* config, uint64_t ticket) {
#if defined(_WIN32)
    return ticket ? InitEngine(config, ticket) : VN_STALE_HANDLE;
#else
    (void)config;
    (void)ticket;
    return VN_CAPABILITY_UNAVAILABLE;
#endif
}

VnResult Suspend(void) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->suspended) {
        if (engine->gameOutputStartup.Opening()) return engine->gameOutputStartup.Stop();
        return VN_OK;
    }

    // Publish the suspended state before teardown so even a platform stop
    // failure leaves a complete, retryable Engine with no live device.
    engine->suspended = true;
    if (auto* worker = harken::detail::TimelineWorkerFor(*engine)) worker->CancelOpens();
    if (engine->config.nullDevice) {
        engine->hostBackend.Revoke();
        engine->voices.DisableRenderWorkers();
        engine->nullBackend.SetSuspended(true);
        return VN_OK;
    }
    return harken::detail::StopOutput(*engine);
}

VnResult Resume(void) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->gameOutputStartup.Opening()) {
        engine->suspended = false;
        const auto ready = engine->gameOutputStartup.Finish(engine->device);
        if (ready != VN_OK) {
            engine->suspended = true;
            if (ready != VN_IN_USE) engine->gameOutputStartup.Stop();
        }
        return ready;
    }
    if (!engine->suspended) {
        if (engine->config.nullDevice ||
            (engine->device.CallbackRealtimeDomainReady() &&
             engine->device.RenderAdmissionCommitted())) {
            return VN_OK;
        }
        // Device loss can stop callback delivery without passing through
        // Vn_Suspend. Convert that observable stopped state into the ordinary
        // retryable lifecycle before rebuilding.
        engine->suspended = true;
        (void)harken::detail::StopOutput(*engine);
    }
    if (engine->config.nullDevice) {
        if (!engine->voices.EnsureRenderWorkersReady() ||
            !engine->voices.EnableOfflineRenderWorkers()) {
            return VN_DEVICE_ERROR;
        }
        engine->suspended = false;
        engine->nullBackend.SetSuspended(false);
        if (engine->config.hostDevice) {
            engine->hostBackend.Admit();
        }
        return VN_OK;
    }

    harken::DeviceQueryResult deviceQuery{};
    const harken::DeviceQueryResult* endpointObservation = nullptr;
    if (harken::QueryDefaultDeviceFormat(&deviceQuery)) {
        endpointObservation = &deviceQuery;
    }
    VnResult result = VN_DEVICE_ERROR;
    std::uint64_t admissionGeneration = 0;
    try {
        result = harken::detail::StartRealDevice(
            *engine, endpointObservation, &admissionGeneration);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);}
    if (result != VN_OK) {
        // Init rollback has a page owner. Resume retains its suspended session.
        (void)harken::detail::StopOutput(*engine);
        return VN_DEVICE_ERROR;
    }
    // This assignment and the following release-store are the Resume
    // linearization point. Commit is the final non-cleanup operation, so a
    // callback cannot advance while the engine still reports suspended and no
    // later fallible step can turn an admitted Resume into failure.
    engine->suspended = false;
    if (!engine->device.CommitRenderAdmission(admissionGeneration)) {
        engine->suspended = true;
        (void)harken::detail::StopOutput(*engine);
        return VN_DEVICE_ERROR;
    }
    return VN_OK;
}

VnResult SetHostOutputMute(uint32_t mute01, uint32_t fadeMs) {
    harken::detail::TimelineControlScope control;
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr || engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    if (mute01 > 1u) {
        return VN_INVALID_ARG;
    }
    engine->device.SetHostOutputMute(mute01 != 0u, fadeMs);
    return VN_OK;
}

VnResult QueryHostOutputFormat(VnHostOutputFormatV1* outFormat) {
    harken::detail::TimelineControlScope control;
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr || engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    if (outFormat == nullptr ||
        outFormat->structSize < sizeof(VnHostOutputFormatV1)) {
        return VN_INVALID_ARG;
    }
    if (!engine->config.hostDevice) {
        return VN_INVALID_CONFIG;
    }
    outFormat->sampleRate = engine->config.mixRate.SampleRate();
    outFormat->channelCount = engine->config.deviceChannelCount;
    outFormat->channelLayout = engine->config.deviceChannelLayout;
    outFormat->blockFrames = engine->config.blockFrames;
    outFormat->reserved0 = 0;
    return VN_OK;
}

VnResult RenderHostOutput(float* interleavedOut, uint32_t frameCount,
                             uint32_t channelCount) {
    return harken::HostBackend::Render(interleavedOut, frameCount,
                                       channelCount);
}

VnResult Term(void) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    if (harken::detail::g_engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    auto* engine = harken::detail::g_engine;
    harken::detail::g_engineOwner->RevokeAdmission();
    if (!harken::detail::g_callbackDepth) harken::detail::TeardownEngine(engine);
    return VN_OK;
}

VnResult GetRuntimeFaultInfo(VnRuntimeFaultInfoV1* outInfo) {
        if (outInfo == nullptr || outInfo->structSize != sizeof(VnRuntimeFaultInfoV1))
            return VN_INVALID_ARG;
        const harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr) return VN_NOT_INITIALIZED;
        *outInfo = engine->runtimeFault;
        outInfo->structSize = sizeof(VnRuntimeFaultInfoV1);
        return VN_OK;
}

namespace {

std::optional<VnResult> DrainRenderNotifications(harken::Engine* engine) {
    /* Drain completion notifications; the user callback runs here, on the pumping
     * thread, never on the audio thread. Audio-thread notifications carry the
     * internal render-slot handle; before the caller sees one, the owning
     * ledger entry is resolved and the handle is rewritten to the public
     * ledger handle, so a render-slot handle never escapes. A notification that
     * ends its voice (natural end or a fade reaching zero) then reaps the
     * ledger entry, which is what turns the public handle stale. Non-voice
     * notifications (voiceHandle 0, e.g. an arena-overflow degradation)
     * pass through untranslated. */
    VnNotification notification;
    while (engine->notifications.TryPop(notification)) {
        VnVoiceHandle renderHandle = 0;
        bool deliver = true;
        if (notification.voiceHandle != 0) {
            renderHandle = notification.voiceHandle;
            if (notification.type == VN_NOTIFY_VOICE_ENDED ||
                notification.type == VN_NOTIFY_VOICE_STOPPED_BY_FADE ||
                notification.type == VN_NOTIFY_VOICE_STOLEN) {
#if HARKEN_ENGINE_DEV
                const auto owner = engine->ledger.OwnerForRender(renderHandle);
                if (owner.live) CapturePlayablePlaybackEnd(*engine, owner.ledgerSlot);
#endif
            }
            const VnVoiceHandle publicHandle =
                engine->ledger.ToPublic(renderHandle);
            if (publicHandle != 0) {
                notification.voiceHandle = publicHandle;
                // A steal victim's terminal notification surfaces as
                // STOLEN, never a raw ended/stopped-by-fade.
                if ((notification.type == VN_NOTIFY_VOICE_ENDED ||
                     notification.type == VN_NOTIFY_VOICE_STOPPED_BY_FADE) &&
                    engine->ledger.IsStolen(renderHandle)) {
                    notification.type = VN_NOTIFY_VOICE_STOLEN;
                }
            } else {
                // No owning ledger entry: the callback must never see a
                // render-slot handle, so this notification is dropped rather than
                // delivered with an internal handle. Terminal cleanup below
                // still runs against the saved render handle (a no-op if the
                // entry was already reclaimed).
                deliver = false;
            }
        }
        if (deliver && engine->config.onNotification != nullptr) {
            harken::detail::CallbackScope callbackScope(*engine);
            try {
                engine->config.onNotification(
                    &notification, engine->config.notificationUserData);
            } catch (...) {
                engine->MarkCallbackFatal();
                harken::detail::g_callbackExceptionPending = true;
            }
        }
        if (harken::detail::g_callbackExceptionPending) return VN_DEVICE_ERROR;
        if (harken::detail::g_termPending) return VN_OK;
        // Any terminal outcome (including a rewritten STOLEN) ends the ledger
        // entry so its slot and handle are reclaimed.
        if (renderHandle != 0 &&
            (notification.type == VN_NOTIFY_VOICE_ENDED ||
             notification.type == VN_NOTIFY_VOICE_STOPPED_BY_FADE ||
             notification.type == VN_NOTIFY_VOICE_STOLEN)) {
            // The internal stop used to park a voice also reports a terminal
            // render notification. Its binding rows are parked reservations,
            // not ended-voice state, and must survive until return retargets
            // them or EndParkedVoice releases them.
            if (!IsParkedRenderHandle(*engine, renderHandle)) {
                // Reclaim the voice's effect-parameter binding state on the
                // delivered terminal path too. The orphan sweep below only
                // covers voices whose terminal notification was dropped.
                engine->meterProbes.NoteVoiceTerminal(
                    *engine, engine->ledger.ToPublic(renderHandle),
                    renderHandle);
                engine->bindings.RemoveVoiceEffectInstances(renderHandle);
                engine->params.ReleaseVoice(renderHandle);
                engine->effectParamTargets.ClearObject(
                    harken::EffectParamTargetStore::Scope::Voice,
                    static_cast<std::uint64_t>(renderHandle),
                    static_cast<std::uint32_t>(renderHandle >> 32));
            }
            engine->ledger.Reap(renderHandle);
        }
    }
    return std::nullopt;
}

std::optional<VnResult> DrainLogicNotifications(harken::Engine* engine, VnNotification& logicNotification) {
    while (engine->logicNotifications.TryPop(logicNotification)) {
        if (engine->config.onNotification != nullptr) {
            harken::detail::CallbackScope callbackScope(*engine);
            try {
                engine->config.onNotification(
                    &logicNotification, engine->config.notificationUserData);
            } catch (...) {
                engine->MarkCallbackFatal();
                harken::detail::g_callbackExceptionPending = true;
            }
        }
        if (harken::detail::g_callbackExceptionPending) return VN_DEVICE_ERROR;
        if (harken::detail::g_termPending) return VN_OK;
    }
    return std::nullopt;
}

void StageVoiceProperties(harken::Engine* engine, harken::PropertyPublisher& publisher) {
    bool spatialIndicesPrepared = false;
    engine->params.FlushCommits(
        [engine, &publisher, &spatialIndicesPrepared](
            const harken::ParamCommit& commit) -> harken::FlushOutcome {
            // The bank can still precede the captured start until EndService acknowledges it.
            if (engine->variables.HasNativePublicationHold(commit.handle))
                return harken::FlushOutcome::Retry;
            /* Gather-phase defenses, applied before staging so the
             * batch holds only pushable commits. Advisory identity liveness
             * only: no render payload is accessed —
             * the audio side stays the authority and no-ops a handle
             * that dies after this look. */
            if (engine->params.ForeignClaim(commit.handle,
                                            commit.targetId)) {
                return harken::FlushOutcome::Retry;
            }
            if (!engine->voices.IsAlive(commit.handle)) {
                /* Voice ended: the commit is inert. Consumed,
                 * uncounted — benign lifecycle, not degradation. */
                return harken::FlushOutcome::Dropped;
            }
            harken::CommandRecord probe;
            if (!MakeParamCommand(*engine, commit, &probe)) {
                /* Poisoned value: consume, never retry. This drop is a
                 * degradation the host can observe, so it counts — but
                 * it is not a commit; no command reached the audio
                 * thread. */
                ++engine->paramDropCount;
                return harken::FlushOutcome::Dropped;
            }
            harken::PropertyCommit staged;
            staged.scopeKind = harken::kTargetScopeVoice;
            staged.objectId = commit.handle;
            staged.targetId = commit.targetId;
            staged.resolved = commit.resolved;
            staged.pan2d = commit.pan2d;
            // Section 9.3: Variable-driven voice commits carry the
            // tick's aggregated ramp (command construction only — the
            // render-side ramp contract is unchanged).
            staged.rampMs = commit.rampMs;
            bool stagedOk = false;
            if (commit.targetId == harken::kTargetVoicePan ||
                commit.targetId == harken::kTargetVoiceWidth) {
                staged.spatialMask = commit.targetId == harken::kTargetVoicePan
                    ? harken::kSpatialPropertyPan : harken::kSpatialPropertyWidth;
                staged.spatialWidth = commit.targetId == harken::kTargetVoiceWidth
                    ? commit.resolved : 0.0f;
                if (!spatialIndicesPrepared) {
                    std::fill(engine->spatialPropertyGroupIndices.begin(), engine->spatialPropertyGroupIndices.end(), ~0u);
                    spatialIndicesPrepared = true;
                }
                stagedOk = publisher.StageSpatial(staged,
                    engine->spatialPropertyGroupIndices[static_cast<std::uint32_t>(commit.handle)]);
            } else {
                stagedOk = publisher.Stage(staged);
            }
            if (!stagedOk) {
                /* This branch handles graphs whose one-tick dirty set
                 * exceeds the command queue's capacity — a zone the
                 * binding-instance bound cannot govern, because
                 * spatializer-owned contributions dirty targets outside
                 * it. All builds: the staged capacity-sized chunk
                 * publishes whole, the overflow stays dirty and chunks
                 * across successive ticks, so publication converges once
                 * traffic settles; counted and logged. */
                ++engine->paramBatchOverflowCount;
                harken::LogRecord overflow{};
                overflow.level = VN_LOG_ERROR;
                overflow.code = harken::kLogCodePropertyBatchOverflow;
                overflow.arg0 = publisher.StagedCount();
                overflow.arg1 = publisher.BatchCapacity();
                engine->logicLogRing.Push(overflow);
                return harken::FlushOutcome::Retry;
            }
            return harken::FlushOutcome::Staged;
        },
        &engine->emitters);
}

void StageBusProperties(harken::Engine* engine, harken::PropertyPublisher& publisher) {
    /* Bus-target flush (sections 8 / 9.2): stage every dirty bus target's
     * reduced value — neutral base + API-direct slot + Variable slot —
     * into the SAME transactional batch as the voice commits, with the
     * aggregated rampMs (max of changed contributors' transitionMs and a
     * same-tick API-direct rampMs). Staged is not committed: the marks
     * clean only when the whole batch is admitted (MarkCommitted from the
     * publish push), so a deferred batch keeps every bus target dirty and
     * re-stages at current values next tick. Wire defense mirrors the
     * voice gather: a non-finite reduction, or a Bus Volume / Output Volume
     * that cannot convert to a finite non-negative linear gain, is consumed, counted,
     * never retried. The mute floor is applied only at wire time and must
     * not launder an illegal resolved value into a staged commit. */
    engine->busTargets.FlushDirty([engine, &publisher](
                                      std::uint32_t busIndex,
                                      std::uint32_t targetId, float resolved,
                                      std::uint32_t rampMs) -> bool {
        if (engine->busTargets.ForeignClaim(busIndex, targetId)) {
            return false;
        }
        if (!std::isfinite(resolved) ||
            ((targetId == harken::kBusTargetBusVolume ||
              targetId == harken::kBusTargetBusOutputVolume) &&
             !harken::TryVolumeGainFromDb(resolved))) {
            ++engine->paramDropCount;
            engine->busTargets.MarkDropped(busIndex, targetId);
            return false;
        }
        harken::PropertyCommit staged;
        staged.scopeKind = harken::kTargetScopeBus;
        staged.objectId = busIndex; // dense index: commands carry indices
        staged.targetId = targetId;
        staged.resolved = resolved;
        staged.rampMs = rampMs;
        if (!publisher.Stage(staged)) {
            /* Same chunked degradation as the voice branch: the target
             * stays dirty and re-presents next tick. */
            ++engine->paramBatchOverflowCount;
            harken::LogRecord overflow{};
            overflow.level = VN_LOG_ERROR;
            overflow.code = harken::kLogCodePropertyBatchOverflow;
            overflow.arg0 = publisher.StagedCount();
            overflow.arg1 = publisher.BatchCapacity();
            engine->logicLogRing.Push(overflow);
            return false;
        }
        return true;
    });
}

} // namespace

VnResult Update(void) {
    harken::monitor::IdentityMutationScope identityMutation;
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    if (harken::detail::g_callbackDepth > 0) {
        // Nested update from inside a user callback is a benign no-op: the
        // outer update owns this tick's dispatch, and recursing would
        // re-enter the drains mid-iteration.
        return VN_OK;
    }
    // Only the outer Update owns deferred destruction, including callback
    // exceptions and early returns from either notification or log delivery.
    struct FinishPendingTerm {
        harken::Engine* engine;
        ~FinishPendingTerm() {
            if (harken::detail::g_termPending) harken::detail::TeardownEngine(engine);
        }
    } finishPendingTerm{engine};
    const std::uint64_t updateBeginTicks = harken::CpuClockTicks();
    engine->commands.ReclaimGroupStops();

    // Until the first output admission the device only writes silence. Apply
    // queued control at the frozen mixer frame so an immediate sound can be
    // scheduled by this tick without losing its opening samples to a dummy sink.
    if (engine->gameOutputStartup.Opening())
        engine->mixer.DrainQueuedCommands(1);
    harken::detail::g_callbackExceptionPending = false;
    if (!harken::detail::DispatchRuntimeFault(*engine)) {
        return harken::detail::g_callbackExceptionPending ? VN_DEVICE_ERROR : VN_OK;
    }
    harken::VariableOperationScope variableOperation(engine, false);
    struct OrdinaryVariableReservationScope {
        harken::Engine* engine;
        ~OrdinaryVariableReservationScope() {
            if (harken::detail::EngineForCurrentOperation() == engine)
                engine->variables.ReleaseOrdinaryReservations(*engine);
        }
    } ordinaryVariableReservations{engine};
    try {
    /* A streaming thread that has died stops being able to reclaim the slots
     * the audio thread retires, so the logic thread takes that over; and it
     * reports itself once, because a subsystem that dies silently leaves the
     * integrator with nothing but sound that stopped. */
#if HARKEN_ENGINE_DEV
    engine->streams.PublishPlaybackObservations();
#endif
    engine->streams.ReclaimAfterWorkerFailure();
    engine->streams.ServiceTransferredPreparations();
    ServiceStreamResyncs(*engine);
    if (engine->streams.ConsumeWorkerFailureForLog()) {
        harken::LogRecord record{};
        record.level = VN_LOG_ERROR;
        record.code = harken::kLogCodeStreamWorkerFailed;
        engine->logicLogRing.Push(record);
    }
    engine->variables.AcknowledgeFinishedTimelineReadUses(engine->mixer.BlocksRendered());
    harken::RefreshRetainedPackSignals(*engine);
    harken::remote::Pump();
    /* Session-trace barrier: block barriers observed since the last record,
     * then the update-begin marker. Replay pumps those blocks and then
     * re-executes this update at its ordinal. */
    if (engine->trace != nullptr) {
        harken::tracing::UpdateBegin(engine->trace.get());
    }
    // Lifecycle mailboxes are authoritative and non-droppable. Drain them
    // before notifications, pending starts, admissions, and any suspended
    // early return so a published park outcome cannot strand ownership.
    DrainStreamParkMailboxes(*engine);
    (void)harken::DrainProjectGenerationInstallAcksV1(*engine);
    /* Pack revision activation,
     * pinned immediately BEFORE the binding revision install: a staged
     * pack revision applies whole here — media generation swap, registry
     * swaps, live revisions, one topology republish — and any binding
     * replaces it stages are picked up by the install right below, so
     * the entire revision is visible from this tick's first evaluation
     * on. Every lookup before this point saw the OLD revision in full,
     * plays fired in the gap included. */
    harken::ActivatePendingPackRevisions(*engine);
    /* Fixed first phase of the update: install pending binding
     * definition revisions BEFORE
     * anything evaluates, so every reader of this tick — bus attachments,
     * live voice instances, parked and pending-start instances — sees the
     * new revision. Instances read definition storage through pointers,
     * so the install is one copy per replaced definition; the demand mark
     * grows the live census exactly like a Variable write, and the
     * revision bump is what the next evaluation detects. */
    engine->bindings.InstallPendingRevisions(
        [engine](const harken::BindingTable::Definition& definition) {
            const bool variableReady =
                definition.sourceKind !=
                    harken::BindingSourceKind::Variable ||
                !harken::VariableConsumerBlocked(*engine,
                                                 definition.variableId);
            const bool completionReady =
                definition.scopeKind != harken::kTargetScopeVoice ||
                definition.targetId != harken::kTargetVoicePitch ||
                !BindingReplaceTouchesGuardedVoice(*engine, definition.id);
            return variableReady && completionReady;
        },
        [engine](harken::BindingId id) {
            engine->params.NoteDefinitionReplaced(id);
        });
    engine->CompleteVariableOperation();
    engine->variables.BeginService(*engine, engine->mixer.BlocksRendered(),
                                   engine->config.blockFrames);
    const std::uint64_t dueFrame =
        engine->config.blockFrames == 0 ||
                engine->mixer.BlocksRendered() >
                    UINT64_MAX / engine->config.blockFrames
            ? UINT64_MAX
            : engine->mixer.BlocksRendered() * engine->config.blockFrames;
    engine->selectionMemory.ApplyDue(dueFrame);
    const auto selectionStorageFailure = engine->selectionMemory.ConsumeStorageFailure();
    if (selectionStorageFailure.kind != harken::SelectionStorageFailureKind::None) {
        harken::LogRecord record{};
        record.level = VN_LOG_ERROR;
        record.code = harken::kLogCodeSelectionStorageRefused;
        record.arg0 = static_cast<std::uint64_t>(selectionStorageFailure.kind) |
            (static_cast<std::uint64_t>(selectionStorageFailure.resource) << 8);
        record.arg1 = selectionStorageFailure.requestedCount;
        engine->logicLogRing.Push(record);
    }
    engine->queueInstances.ApplyDue(dueFrame);
    engine->meterDetectors.Drain(engine->meterRing);
    const auto exitObservation = engine->mixer.BlocksRendered();
    ServiceDueMusicSourceExits(*engine, exitObservation);
    ObservePlayablePlayback(*engine, exitObservation);
    if (const auto exit = DrainRenderNotifications(engine)) return *exit;
    /* Deferred starts: a voice whose start was deferred — by a steal or by a
     * resolved container onset delay — is serviced when its onset and victim
     * gates are open. An eligible resident PCM can park directly without a
     * Render slot or command batch; the Render fallback additionally requires
     * a free slot and room for its whole start batch. A freed slot — not the
     * (advisory, droppable) victim notification — is the steal trigger, so a
     * deferred start never strands on a lost notification; the frame clock is
     * refreshed first so an onset falls due on the first update at or after its
     * frame. Runs before the
     * logic-notification drain so a start that produces a logic notification
     * (a stream source that
     * vanished while pending) surfaces it in the same pump, and before the
     * spatial/commit passes below so the started voice participates this tick. */
    // Admission itself is deferred to the shared manager pass after the
    // combine flush; refreshing here keeps onset eligibility on the legacy
    // frame boundary.
    engine->timelineService->Service();
    // Only a steal-deferred record carries a victim gate. 0 is not a
        // valid render handle to wait on — the pool's slot 0 in its first
        // generation would alias it — so an onset-deferred record (victim 0)
        // skips the liveness check entirely.
        // The pinned attachment set's resolved initial values ride the
        // SAME batch as the start command (section 5.7): one command per
        // unique pinned target, admitted together — if the whole batch
        // cannot be admitted this tick, the start defers whole.
    RefreshServiceFrameClock(*engine);
    /* Logic-originated notifications travel their own fixed-capacity queue
     * and are delivered after every translated audio-origin notification, so
     * within one pump the caller observes a single merged stream:
     * audio-origin notifications in queue order first, then logic-origin
     * notifications in production order. These already
     * carry public handles (they are produced logic-side). In this engine
     * version they carry cancelled/failed pending-start completions. */
    VnNotification logicNotification;
    if (const auto exit = DrainLogicNotifications(engine, logicNotification)) return *exit;
    /* Identity reclamation independent of notification delivery: a
     * notification is advisory and may be dropped by the reverse queue
     * before this drain, but the render slot still freed, so any ledger
     * entry still Live over a dead render slot is reclaimed here. Delivered
     * terminal notifications already reaped their entry above; this only
     * sweeps the orphans a dropped notification left behind, so the ledger
     * can never leak identity. */
    engine->ledger.SweepEnded([engine](VnVoiceHandle renderHandle) {
        const bool live = engine->voices.IsAlive(renderHandle);
        if (!live) {
#if HARKEN_ENGINE_DEV
            const auto owner = engine->ledger.OwnerForRender(renderHandle);
            if (owner.live) CapturePlayablePlaybackEnd(*engine, owner.ledgerSlot);
#endif
            // The voice ended: drop its effect-parameter binding instances and
            // the store records so a stale base can never leak to the render
            // slot's next occupant.
            engine->meterProbes.NoteVoiceTerminal(
                *engine, engine->ledger.ToPublic(renderHandle),
                renderHandle);
            engine->bindings.RemoveVoiceEffectInstances(renderHandle);
            engine->params.ReleaseVoice(renderHandle);
            engine->effectParamTargets.ClearObject(
                harken::EffectParamTargetStore::Scope::Voice,
                static_cast<std::uint64_t>(renderHandle),
                static_cast<std::uint32_t>(renderHandle >> 32));
        }
        return live;
    });
    ObservePlayablePlayback(*engine);
    /* Reclaim effect instances the audio thread retired (voice end, clear, or
     * in-place replace): the audio thread never frees, so the logic side
     * returns each retired instance to its pool here. */
    engine->effectBank.DrainRetire();
    engine->voices.DrainEffectChainUpdates();
    engine->voices.DrainVoiceSendSets();
    engine->voiceMirror.ReleaseFreeSends(engine->voices);
    engine->buses.DrainPreviewEffectChains();
    if (engine->buses.PendingSleep() != nullptr) {
        harken::detail::LogicAllocCallScope sleepAllocation;
        (void)harken::AcknowledgeBusSleep(*engine);
    }
    engine->buses.DrainActivities();
    /* Hot-reload retirement detection: destroy every old content generation
     * whose last logical voice has drained. The audio thread only ever
     * decrements the shared use counters; all freeing happens here on the
     * logic thread (stream file handles close on the streaming thread it
     * nudges). */
#if HARKEN_ENGINE_DEV
    if (engine->musicSession) {
        std::erase_if(engine->musicSession->auditions, [&](VnActionFiringHandle firing) {
            harken::ActionFiringSnapshot snapshot{};
            if (!engine->actionFirings.Capture(firing, &snapshot)) return true;
            return snapshot.state == harken::ActionFiringState::TerminalRetained &&
                   ActionControl::ReleaseActionFiring(firing) == VN_OK;
        });
    }
#endif
    SweepRetiredGenerations(*engine);
    /* Reclaim topology plans the audio thread retired when it installed a
     * superseded plan: the same logic-constructs/audio-consumes/audio-never-
     * frees handoff. Draining here is what clears a plan-pool shortage, so a
     * structural change refused for lack of a free plan slot succeeds after a
     * pump. */
    engine->topologyPlans.DrainRetire();
    (void)harken::DrainTopologyRetirementsV1(*engine);
    /* Spatial evaluation precedes binding evaluation and the flush: every
     * spatialized voice's distance and azimuth are recomputed here on the
     * logic thread from the listener state and the voice's logic-side
     * position mirror, and the results land in the combine model's
     * attenuation slots so the flush below commits them like any other
     * contribution. */
    engine->spatial.Evaluate(engine->params, engine->emitters);
    engine->variables.PrepareClaimedSlices(*engine);
    /* Bus-scope binding evaluation (section 8): every BUS attachment's
     * contribution accumulates in-domain into the store's public Variable
     * slot, resolving Variables at global scope only. Change
     * detection marks moved targets dirty with their section-9.2 ramp
     * folds; the bus flush below stages them into the tick's transaction.
     * A bus with no attachments and no direct set marks nothing and
     * publishes nothing — bit-identical to M5. */
    engine->bindings.EvaluateDirtyBusAttachments(engine->params,
                                            engine->busTargets);
    /* Effect-parameter bindings, on the SAME tick semantics as the bus
     * attachments above (no extra update lag): fold each bus-effect and
     * voice-effect binding's Variable-through-curve contribution onto its
     * parameter's base, then flush every changed parameter as the composed
     * value on the existing opcodes 14/22. This path is deliberately outside
     * the property-publisher transaction — effect parameters already reach the
     * audio thread by their own single-command route (Vn_Set*EffectParam), so
     * the resolver reuses it. A push refused for a full queue leaves the
     * parameter dirty to retry next update (no silent loss). */
    engine->meterProbes.Evaluate(*engine);
    engine->bindings.EvaluateDirtyEffectParamBindings(
        engine->params, engine->effectParamTargets, &engine->emitters);
    engine->params.EvaluateDirtyBindings(&engine->emitters);
    engine->effectParamTargets.FlushDirty(
        [engine](harken::EffectParamTargetStore::Scope scope,
                 std::uint64_t objectId, std::uint32_t slot,
                 std::uint32_t paramIndex, float resolved) -> bool {
            if (scope == harken::EffectParamTargetStore::Scope::Voice &&
                engine->variables.HasNativePublicationHold(objectId)) return false;
            const std::uint32_t objectGeneration =
                scope == harken::EffectParamTargetStore::Scope::Voice
                    ? static_cast<std::uint32_t>(objectId >> 32)
                    : engine->buses.GenerationAt(
                          static_cast<std::uint32_t>(objectId));
            if (engine->effectParamTargets.ForeignClaim(
                    scope, objectId, objectGeneration, slot, paramIndex)) {
                return false;
            }
            std::uint32_t effectType = harken::kEffectTypeNone;
            if (scope == harken::EffectParamTargetStore::Scope::Voice) {
                const std::uint32_t voiceSlot =
                    static_cast<std::uint32_t>(objectId);
                if (voiceSlot < engine->voiceMirror.Size()) {
                    effectType = engine->voiceMirror.Effects(voiceSlot).refs[slot].type;
                }
            } else {
                const std::uint32_t busIndex =
                    static_cast<std::uint32_t>(objectId);
                if (busIndex < engine->busControl.Cookies().size()) {
                    effectType = engine->busControl.Effects().Get(busIndex, slot).type;
                }
            }
            harken::CommandRecord command{};
            if (!MakeEffectParamCommand(*engine, scope, objectId, slot,
                                         paramIndex, resolved, effectType,
                                         &command)) {
                engine->effectParamTargets.MarkDropped(
                    scope, objectId, slot, paramIndex);
                return false;
            }
            if (!AdmitSingleCommand(*engine)) {
                engine->commands.NoteBackpressure();
                return false; // queue full: stays dirty, retries next update
            }
            return scope == harken::EffectParamTargetStore::Scope::Bus
                ? engine->PublishBusSettingCommand(command) : engine->commands.TryPush(command);
        });
    /* Property publication: the tick's
     * property commits cross to the audio thread as one transaction — all
     * of them or none, never a half-applied mix. Gather runs EVERY tick
     * (section 14.3's fixed phase): it evaluates dirty bindings, reduces
     * dirty targets, and stages every changed commit with the wire
     * defenses applied up front; publish runs ONE whole-set admission
     * check and pushes all in stage order (cleaning the marks per pushed
     * commit) or pushes nothing, keeps every target dirty, counts the
     * deferral, and reserves the batch's admission against other
     * producers until it lands — delay bound one tick. The dirty marks
     * ARE the retry mechanism: a deferred batch's targets were never
     * mark-committed, so restage discards the stale image and the fresh
     * gather re-collects them at CURRENT resolved values together with
     * newly-dirty targets — one batch = one tick's property commits, and
     * a target a direct setter consumed meanwhile is clean and never
     * re-stages (one command per target per tick). */
    harken::PropertyPublisher& publisher = engine->propertyPublisher;
    publisher.Restage();
    if (engine->propertyBusFirst) {
        StageBusProperties(engine, publisher);
        StageVoiceProperties(engine, publisher);
    } else {
        StageVoiceProperties(engine, publisher);
        StageBusProperties(engine, publisher);
    }
    engine->propertyBusFirst = !engine->propertyBusFirst;
    if (publisher.StagedCount() != 0) {
        std::fill(engine->toneSectionCommandsPublished.begin(),
              engine->toneSectionCommandsPublished.end(), 0);
    std::fill(engine->toneSectionPublishedRampMs.begin(),
              engine->toneSectionPublishedRampMs.end(), 0);
    }
    (void)publisher.Publish(&CommandQueueFreeSlots, nullptr, engine, &PublishPropertyCommits);
    /* Audibility parking runs after the combine flush so each voice's metric
     * (the resolved per-voice volume) is current: eligible inaudible voices
     * can skip rendering while the original source clock continues. Elapsed
     * parking retains capacity for return. Off unless enabled. */
    engine->voiceStolenCount += engine->voices.TakeTerminalDisplacements();
    engine->voices.CollectResidentTransitions(engine->voiceParkedCount, engine->voiceReturnedCount);
    RunAudibilityPass(*engine);
    engine->timelineService->PublishRequestedPages();
    /* Second logic-notification drain. The pass above is itself a
     * logic-notification producer (PARKED/RETURNED/ENDED) and runs after the
     * primary drain, so its notifications are delivered here — in the same
     * pump that produced them — instead of lingering until the next update.
     * Nothing between the primary drain and the pass produces further logic
     * notifications, so this one extra drain covers exactly the pass's
     * output. */
    if (const auto exit = DrainLogicNotifications(engine, logicNotification)) return *exit;
    harken::ReclaimRetiredAttenuationProfiles(*engine);
    /* Log-ring drain: the audio side pushed binary records wait-free;
     * text exists only here. Without a configured sink the records are
     * still consumed — drop accounting stays exact — but nothing formats,
     * because formatting with no reader is wasted work. */
    harken::LogRecord record;
    char text[160];
    std::uint64_t monitorLogTicket = 0;
    while (engine->logRing.TryPop(record, &monitorLogTicket)) {
        if (engine->config.logCallback == nullptr && !harken::monitor::EventCatalogEnabled()) {
            continue;
        }
        FormatLogRecord(record, text, sizeof text);
        harken::monitor::ObserveDiagnostic(record.level, record.code, record.arg0,
                                         record.arg1, record.timestampNs, record.objectId, record.projectId, text, 3, monitorLogTicket);
        if (engine->config.logCallback == nullptr) continue;
        {
            harken::detail::CallbackScope callbackScope(*engine);
            try {
                engine->config.logCallback(engine->config.logUserData,
                                           record.level, record.code, text);
            } catch (...) {
                engine->MarkCallbackFatal();
                harken::detail::g_callbackExceptionPending = true;
            }
        }
        if (harken::detail::g_callbackExceptionPending) return VN_DEVICE_ERROR;
        if (harken::detail::g_termPending) return VN_OK;
    }
    harken::monitor::CompleteLogTranscription(3, engine->logRing.ConsumedCount());
    /* Logic-originated records (container resolution outcomes) drain after the
     * audio records, through the same format/sink path. Same-thread producer
     * and consumer (the externally synchronized logic thread), so the ring is
     * uncontended. Records are consumed even without a sink to keep the drop
     * accounting exact. */
    engine->meterProbes.EndService(*engine);
    engine->variables.EndService(*engine);
    engine->busTargets.ReleaseUnusedActivities(engine->bindings);
    engine->variables.AcknowledgeFinishedNativeReadCuts();
    engine->CompleteVariableOperation();
    engine->variables.ReleaseUnusedReadCutBacking();
    harken::ServiceBusActivity(*engine);
    if (!harken::detail::DispatchRuntimeFault(*engine)) {
        return harken::detail::g_callbackExceptionPending ? VN_DEVICE_ERROR : VN_OK;
    }
    while (engine->logicLogRing.TryPop(record, &monitorLogTicket)) {
        if (engine->config.logCallback == nullptr && !harken::monitor::EventCatalogEnabled()) {
            continue;
        }
        FormatLogRecord(record, text, sizeof text);
        harken::monitor::ObserveDiagnostic(record.level, record.code, record.arg0,
                                         record.arg1, record.timestampNs, record.objectId, record.projectId, text, 4, monitorLogTicket);
        if (engine->config.logCallback == nullptr) continue;
        {
            harken::detail::CallbackScope callbackScope(*engine);
            try {
                engine->config.logCallback(engine->config.logUserData,
                                           record.level, record.code, text);
            } catch (...) {
                engine->MarkCallbackFatal();
                harken::detail::g_callbackExceptionPending = true;
            }
        }
        if (harken::detail::g_callbackExceptionPending) return VN_DEVICE_ERROR;
        if (harken::detail::g_termPending) return VN_OK;
    }
    harken::monitor::CompleteLogTranscription(4, engine->logicLogRing.ConsumedCount());
    if (engine->trace != nullptr) {
        harken::tracing::UpdateEnd(engine->trace.get());
    }
    engine->AcceptSourceCommandPublications();
    const std::uint32_t updateUs = harken::CpuTicksToMicros(
        updateBeginTicks, harken::CpuClockTicks(), engine->cpuTicksPerSecond);
    engine->updateCpuLastUs = updateUs;
    if (updateUs > engine->updateCpuPeakUs) {
        engine->updateCpuPeakUs = updateUs;
    }
    return VN_OK;
    } catch (const std::bad_alloc& failure) {
        harken::detail::RecordLogicAllocFailure(failure, harken::detail::LogicAllocSite::ApiEntry);
        return VN_DEVICE_ERROR;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return VN_DEVICE_ERROR;
    }
}

} // namespace harken_api::EngineSession

namespace harken::detail {
void ArmTimelineWorker() noexcept {
    if (g_engineOwner && g_engineOwner->timelineWorker) g_engineOwner->timelineWorker->Arm();
}
} // namespace harken::detail
