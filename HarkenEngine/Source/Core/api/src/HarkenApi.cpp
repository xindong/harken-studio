#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "Engine.h"
#include "playback/ChildHandoff.h"
#include "container/RandomSequencePlayback.h"
#include "BusBindingSourceStamp.h"
#include "CallbackByteSource.h"
#include "EngineNativeBackingEnvelope.h"
#include <map>
#include <optional>
#include "RealDeviceInitStage.h"
#include "ActionAdmission.h"
#include "PackVariablePublication.h"
#include "MonitorSeam.h"
#include "MonitorRequestObservation.h"
#include "RemoteSeam.h"
#include "PlayableRuntime.h"
#include "TopologySlotPlan.h"
#include "HarkenApiInternal.h"
#include "TimelineCapacityOverrideForTest.h"
#include "PrivateVcPageCohortFaultForTest.h"
#include "harken/core/ClockKernel.h"
#include "harken/core/CurrentWorldArtifact.h"
#include "harken/core/CurrentWorldCodec.h"
#include "harken/core/detail/CurrentWorldValidation.h"
#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/AllocGuard.h"
#include "harken/core/MediaContentRevision.h"
#include "harken/core/PcmRegistration.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/core/TimelineRuntimeInstall.h"
#include "harken/core/VariableControlGrid.h"
#include "harken/abi/TimelineStopContract.h"
#include "harken/core/MonitorLifecycleSink.h"
#include "harken/core/Utf8Path.h"
#include "harken/core/MonitorLifecycleSink.h"
#include "harken/media/PackFormat.h"
#include "harken/media/PackLogicImage.h"
#include "harken/media/ExternalMediaRoot.h"
#include "ResidentPackDirectory.h"
#include "TraceRuntimeMediaSource.h"
#include "harken/media/CanonicalAttenuationFingerprint.h"
#include "harken/core/PackComposition.h"
#include "harken/core/PlayablePropertyRuntime.h"
#include "harken/BusDefinitionFingerprintValue.h"
#include "harken/render/DynamicRoute.h"
#include "harken/render/BusActivityPlan.h"
#include "harken/core/ResamplerAdvance.h"
#include "harken/core/PackReadinessContract.h"
#include "harken/render/BuiltinEffects.h"
#include "harken/render/EffectRegistry.h"
#include "harken/dsp/GainRamp.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include "harken/core/StreamServiceWake.h"
#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>
#include <map>

#include "action/ActionAdmissionPlan.h"
#include "action/ActionPublication.h"
#include "action/ActionQueueReset.h"
#include "action/ActionReservation.h"
#include "action/ActionStop.h"
#include "action/DeferredClaims.h"
#include "action/DeferredExecution.h"
#include "action/EntryOwnership.h"
#include "action/StopControl.h"
#include "container/ContainerSelection.h"
#include "container/MusicTransition.h"
#include "container/QueuePreparation.h"
#include "container/TrackPlayback.h"
#include "control/Audibility.h"
#include "control/BindingDescriptors.h"
#include "control/BindingPublication.h"
#include "control/DiagnosticsSupport.h"
#include "control/VoiceAdmission.h"
#include "control/VoiceBindings.h"
#include "control/VoiceControl.h"
#include "playback/CompletionRecords.h"
#include "playback/PlaybackControl.h"
#include "playback/PlaybackOperations.h"
#include "playback/PlaybackPreparation.h"
#include "playback/PlaybackRetirement.h"
#include "playback/PlaybackTemplates.h"
#include "playback/PlaybackTypes.h"
#include "playback/StartPublication.h"
#include "playback/StreamPreparation.h"
#include "playback/VoiceInstall.h"
#include "playback/VoicePublication.h"
#include "resources/PackAdmission.h"
#include "schedule/SchedulePublication.h"
#include "schedule/TimelineWorker.h"
#include "topology/TopologyPublication.h"

using namespace harken_api;
#include "container/MusicCandidate.h"

namespace harken_api {}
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

namespace harken_api {

} // namespace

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
// A replacement engine can reuse the same address, including in the release edition.
static std::uint64_t g_engineLifetime = 0;

thread_local ApiCallScope* g_apiCall = nullptr;

ApiCallScope::ApiCallScope() noexcept : previous_(g_apiCall) {
    faultedAtEntry = g_engine != nullptr && g_engine->runtimeRecreateRequired ? g_engine : nullptr;
    faultedInstanceAtEntry = g_engineLifetime;
    g_apiCall = this;
}

ApiCallScope::~ApiCallScope() { g_apiCall = previous_; }

VnResult NormalizeApiResult(VnResult result) noexcept {
    if (result == VN_OK || g_apiCall == nullptr) return result;
    // The operation or a callback may have ended or replaced the engine.
    if (result == VN_RUNTIME_RECREATE_REQUIRED ||
        (g_engine != nullptr && g_engine->runtimeRecreateRequired &&
         (g_engine != g_apiCall->faultedAtEntry ||
          g_engineLifetime != g_apiCall->faultedInstanceAtEntry)))
        return VN_RUNTIME_RECREATE_REQUIRED;
    return g_apiCall->Failure().site == LogicAllocSite::None ? result : VN_OUT_OF_MEMORY;
}

VnResult ResolveApiResult(VnResult result, const LogicAllocFailure& failure) noexcept {
    const auto resolved = NormalizeApiResult(result);
    if (result != VN_OK && failure.site != LogicAllocSite::None && g_engine != nullptr) {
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
    return config.structSize == sizeof(VnConfig) && config.sampleRate != 0 &&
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

    ~EnginePageOwner() {
        timelineWorker.reset();
        if (instance != nullptr) std::destroy_at(instance);
    }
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
#if !defined(HARKEN_RT_QUALIFICATION)
thread_local std::uint32_t g_testPlayableCapacity = 0;
thread_local std::uint32_t g_testModeCapacity = 0;
#endif
// In-callback termination state. Depth counts the user-callback frames the
// update pump has open on this (externally synchronized) thread. A Vn_Term
// issued at depth > 0 detaches g_engine immediately but leaves the object
// alive and this flag set; the outer Vn_Update runs the teardown once the
// callback frame has returned.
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
        engine.device.RevokeRenderAdmission();
        engine.voices.DisableRenderWorkers();
        (void)engine.device.StopCallback();
        (void)engine.voices.UnbindRealtimeWorkerDomain();
        engine.device.ReleasePrepared();
        return VN_DEVICE_ERROR;
    }

    if (engine.config.renderWorkerCount != 0) {
        const RealtimeWorkerDomain domain = engine.device.WorkerDomain();
        if (!engine.voices.BindRealtimeWorkerDomain(domain) ||
            !engine.voices.EnableRealtimeRenderWorkers()) {
            engine.device.RevokeRenderAdmission();
            engine.voices.DisableRenderWorkers();
            (void)engine.device.StopCallback();
            (void)engine.voices.UnbindRealtimeWorkerDomain();
            engine.device.ReleasePrepared();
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

VnResult StopRealDevice(Engine& engine) {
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

// Single teardown epilogue, shared by the direct Vn_Term path and the
// deferred in-callback path. The device callback stops first so no audio
// thread runs inside the mixer — or appends trace journal blocks — while
// the session trace finalizes (the implicit Vn_TraceStop) and the engine
// is destroyed.
void TeardownEngine(Engine* engine) {
    engine->InvalidateProjectGenerationReservations();
    harken::remote::Shutdown(true);
    if (!engine->config.nullDevice) {
        (void)StopRealDevice(*engine);
    } else {
        engine->hostBackend.Revoke();
        engine->voices.DisableRenderWorkers();
    }
    engine->streamSeekHandoffs.CancelAllAfterAudioJoin();
    engine->actionSeeks.CancelAllAfterAudioJoin(VN_NOT_INITIALIZED);
    harken::monitor::OnEngineTeardown(engine);
    engine->voices.DiscardAllStreamParkMailboxes();
    if (engine->trace != nullptr) harken::tracing::RecordSessionTerminate(engine->trace.get());
    engine->variables.ReleaseOrdinaryReservations(*engine);
    engine->variables.TerminateSession();
    engine->CompleteVariableOperation();
    if (engine->trace != nullptr) {
        harken::tracing::Stop(engine->trace.get());
        engine->trace.reset();
    }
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
    assert(g_engineOwner != nullptr && g_engineOwner->instance == engine);
    delete g_engineOwner;
    g_engineOwner = nullptr;
    g_engine = nullptr;
    ++g_engineLifetime;
    g_termPending = false;
    memguard::Uninstall();
}
} // namespace

MonitorRequestContext BeginMonitorRequest(
    MonitorRequestOrigin origin, std::uint32_t operation) noexcept {
    return g_engine != nullptr ? g_engine->monitorRequests.Begin(origin, operation)
                               : MakeMonitorRequestContext(origin, operation);
}

TimelineControlScope::TimelineControlScope() noexcept {
    g_timelineControl.lock();
    if (g_engineOwner && g_engineOwner->timelineWorker)
        g_engineOwner->timelineWorker->InvalidateOffer();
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
        if (auto* worker = TimelineWorkerFor(*g_engine)) worker->TransferToCaller();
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

#if !defined(HARKEN_RT_QUALIFICATION)
void SetPlayableCapacitiesForTests(std::uint32_t playable, std::uint32_t modes) noexcept {
    g_testPlayableCapacity = playable;
    g_testModeCapacity = modes;
}

#endif

} // namespace harken::detail

namespace harken::detail {
bool HasTimelineWorker(const Engine& engine) noexcept { return TimelineWorkerFor(engine) != nullptr; }
} // namespace harken::detail

namespace harken_api {

#if HARKEN_ENGINE_DEV
#endif

} // namespace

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

namespace harken {

} // namespace harken

namespace harken_api {

} // namespace
namespace harken::detail {
bool BusEffectivelyAudible(const harken::Engine& engine,
                           std::uint32_t busIndex) {
    return BusEffectivelyAudibleWith(engine, busIndex, harken::kInvalidBusIndex,
                                     0, engine.busSoloActiveCount);
}
} // namespace harken::detail
namespace harken_api {

} // namespace

namespace harken {
} // namespace harken

namespace harken_api {

// --- hot reload (replace verbs) support ---

} // namespace
namespace harken::detail {
std::uint64_t PinnedGenerationCount(harken::Engine& engine) {
    return static_cast<std::uint64_t>(engine.registry.RetiredCount()) +
           static_cast<std::uint64_t>(engine.packs.RetiringCount());
}
} // namespace harken::detail
namespace harken_api {

} // namespace

namespace harken {
} // namespace harken

namespace harken_api {

// The per-call session-trace hook. Tracing OFF costs exactly the recorder
// null test — the one branch per API call the trace contract allows on the
// logic thread; the stateful variant additionally closes the Vn_TraceStart
// gate with an unconditional flag store. Returned by value: the temporary's
// destructor commits the record at the end of the hook expression. Kept
// outside the extern "C" blocks: these return a C++ type and must carry C++
// language linkage.
} // namespace
namespace harken::detail {
harken::TraceCallScribe TraceQuery(harken::Engine* engine,
                                  std::uint16_t callId) noexcept {
    harken::TraceRecorder* recorder =
        (engine->trace != nullptr && harken::tracing::Active(engine->trace.get()))
            ? engine->trace.get()
            : nullptr;
    return harken::TraceCallScribe(recorder, callId);
}
} // namespace harken::detail
namespace harken_api {

} // namespace
namespace harken::detail {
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
namespace harken_api {

} // namespace

namespace harken {

} // namespace harken

namespace harken_api {

} // namespace

namespace harken_api {
}
namespace harken {
void EngineNativeQueueMusicCandidateDeleter::operator()(EngineNativeQueueMusicCandidate* candidate) const noexcept {
    delete candidate;
}
} // namespace harken

namespace harken_api {

} // namespace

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

namespace harken {
VnResult ActivateCanonicalPackSetV2(Engine& engine,
    const VnCanonicalPackSetActivationDescV2* desc,
    VnCanonicalPackSetActivationReportV1* outReport);
VnResult ActivateCanonicalPackSetV1(
    Engine& engine, const VnCanonicalPackSetActivationDescV1* descriptor,
    VnCanonicalPackSetActivationReportV1* outReport);
VnResult UnloadCanonicalPackSetV1(
    Engine& engine, const VnCanonicalPackSetUnloadDescV1* desc);
}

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
namespace {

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

extern "C" {

#if HARKEN_ENGINE_DEV

// Keep optional diagnostic exports in the same archive member as Vn_Init.
// Apple SDK weak fallbacks must not prevent extraction of the real exports;
// used also retains them when a player strips unreferenced native sections.
#if defined(__APPLE__)
#define HARKEN_OPTIONAL_HOST_EXPORT __attribute__((used, visibility("default")))
#else
#define HARKEN_OPTIONAL_HOST_EXPORT
#endif

HARKEN_OPTIONAL_HOST_EXPORT VnResult Vn_MonitorBeginHostSession(VnMonitorHostSessionV1* outSession) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    harken::monitor::IdentityMutationScope identityMutation;
    if (outSession == nullptr || outSession->structSize != sizeof(*outSession) ||
        outSession->reserved0 != 0) return VN_INVALID_ARG;
    const auto gate = harken::monitor::GateControlEntry();
    if (gate != VN_OK) return gate;
    if (harken::detail::CanonicalSetMutationBlocked()) return VN_IN_USE;
    auto& registry = harken::detail::EngineForCurrentOperation()->monitorEmitters;
    *outSession = {};
    outSession->structSize = sizeof(*outSession);
    outSession->emitterCapacity = registry.Capacity();
    outSession->engineInstance = registry.EngineInstance();
    outSession->sdkSession = registry.BeginSession();
    return outSession->sdkSession != 0 ? VN_OK : VN_MONITOR_SEQUENCE_EXHAUSTED;
    });
}

HARKEN_OPTIONAL_HOST_EXPORT VnResult Vn_MonitorEndHostSession(uint64_t engineInstance, uint64_t sdkSession) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    harken::monitor::IdentityMutationScope identityMutation;
    const auto gate = harken::monitor::GateControlEntry();
    if (gate != VN_OK) return gate;
    if (harken::detail::CanonicalSetMutationBlocked()) return VN_IN_USE;
    auto& registry = harken::detail::EngineForCurrentOperation()->monitorEmitters;
    return engineInstance == registry.EngineInstance() && registry.EndSession(engineInstance, sdkSession)
        ? VN_OK : VN_MONITOR_STALE_SESSION;
    });
}

HARKEN_OPTIONAL_HOST_EXPORT VnResult Vn_MonitorRegisterHost(const VnMonitorHostRegistrationV1* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    harken::monitor::IdentityMutationScope identityMutation;
    if (desc == nullptr || desc->structSize != sizeof(*desc) || desc->reserved0 != 0 ||
        desc->localSequence == 0 || desc->registrationRevision == 0 ||
        (desc->ownershipKind != VN_MONITOR_HOST_UNITY_EMITTER &&
         desc->ownershipKind != VN_MONITOR_HOST_UNITY_SPATIAL_SOURCE &&
         desc->ownershipKind != VN_MONITOR_HOST_STUDIO_DEFAULT_EMITTER)) return VN_INVALID_ARG;
    const auto gate = harken::monitor::GateControlEntry();
    if (gate != VN_OK) return gate;
    if (harken::detail::CanonicalSetMutationBlocked()) return VN_IN_USE;
    auto& engine = *harken::detail::EngineForCurrentOperation();
    auto& registry = engine.monitorEmitters;
    if (desc->engineInstance != registry.EngineInstance() || desc->sdkSession == 0 ||
        desc->sdkSession != registry.Session()) return VN_MONITOR_STALE_SESSION;
    if (!engine.emitters.IsPublicLive(desc->emitter)) return VN_STALE_HANDLE;
    return registry.Register(desc->engineInstance, desc->sdkSession, desc->emitter, desc->localSequence,
        static_cast<harken::MonitorHostOwnership>(desc->ownershipKind), desc->registrationRevision)
        ? VN_OK : VN_INVALID_ARG;
    });
}

HARKEN_OPTIONAL_HOST_EXPORT VnResult Vn_MonitorRegisterHostV2(const VnMonitorHostRegistrationV2* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    harken::monitor::IdentityMutationScope identityMutation;
    if (desc == nullptr || desc->structSize != sizeof(*desc) || desc->reserved0 != 0 ||
        desc->localSequence == 0 || desc->registrationRevision == 0 ||
        (desc->ownershipKind != VN_MONITOR_HOST_UNITY_EMITTER &&
         desc->ownershipKind != VN_MONITOR_HOST_UNITY_SPATIAL_SOURCE &&
         desc->ownershipKind != VN_MONITOR_HOST_STUDIO_DEFAULT_EMITTER)) return VN_INVALID_ARG;
    harken::MonitorHostDescription description{};
    if (!harken::MonitorHostDescription::Capture(*desc, description)) return VN_INVALID_ARG;
    const auto gate = harken::monitor::GateControlEntry();
    if (gate != VN_OK) return gate;
    if (harken::detail::CanonicalSetMutationBlocked()) return VN_IN_USE;
    auto& engine = *harken::detail::EngineForCurrentOperation();
    auto& registry = engine.monitorEmitters;
    if (desc->engineInstance != registry.EngineInstance() || desc->sdkSession == 0 ||
        desc->sdkSession != registry.Session()) return VN_MONITOR_STALE_SESSION;
    if (!engine.emitters.IsPublicLive(desc->emitter)) return VN_STALE_HANDLE;
    return registry.Register(desc->engineInstance, desc->sdkSession, desc->emitter, desc->localSequence,
        static_cast<harken::MonitorHostOwnership>(desc->ownershipKind), desc->registrationRevision, &description)
        ? VN_OK : VN_INVALID_ARG;
    });
}

#undef HARKEN_OPTIONAL_HOST_EXPORT

#endif

VnResult Vn_BeginOutputPreparation(const VnConfig* config, uint64_t* outTicket) {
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

VnResult Vn_CancelOutputPreparation(uint64_t ticket) {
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

#if !defined(HARKEN_RT_QUALIFICATION)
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
    harken::memguard::Install();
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
#if defined(_WIN32)
        if (preparedOutput) {
            engineOwner->openingOutput = std::move(preparedOutput);
        } else if (config->deviceMode == VN_DEVICE_REAL_BACKGROUND && resolved.renderWorkerCount == 0) {
            try {
                auto opening = std::make_unique<harken::GameOutputResources>();
                opening->startup.Begin(opening->device, resolved, initialEndpointObservation);
                engineOwner->openingOutput = std::move(opening);
            } catch (...) {
                engineOwner.reset();
                harken::memguard::Uninstall();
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
        engineOwner.reset();
        harken::memguard::Uninstall();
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
            engineOwner.reset();
            harken::memguard::Uninstall();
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
            (void)harken::detail::StopRealDevice(*engine);
            device = VN_DEVICE_ERROR;
        }
        if (device != VN_OK) {
            engineOwner.reset();
            harken::memguard::Uninstall();
            return VN_DEVICE_ERROR;
        }
    }
    // Background output publishes a suspended engine for content preparation.
    harken::Engine* published = engine;
    const VnResult monitorInit = harken::monitor::OnEngineInit(published);
    if (monitorInit != VN_OK) {
        harken::monitor::OnEngineTeardown(published);
        engineOwner.reset();
        harken::memguard::Uninstall();
        return monitorInit;
    }
    harken::detail::g_engineOwner = engineOwner.release();
    harken::detail::g_engine = engine;
    if (resolved.hostDevice) {
        engine->hostBackend.Admit();
    }
    return VN_OK;
    });
}

VnResult Vn_Init(const VnConfig* config) {
    return InitEngine(config, 0);
}

VnResult Vn_InitWithOutputPreparation(const VnConfig* config, uint64_t ticket) {
#if defined(_WIN32)
    return ticket ? InitEngine(config, ticket) : VN_STALE_HANDLE;
#else
    (void)config;
    (void)ticket;
    return VN_CAPABILITY_UNAVAILABLE;
#endif
}

VnResult Vn_Suspend(void) {
    return harken::detail::InvokeApi([&]() -> VnResult {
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
    return harken::detail::StopRealDevice(*engine);
    });
}

VnResult Vn_Resume(void) {
    return harken::detail::InvokeApi([&]() -> VnResult {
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
        (void)harken::detail::StopRealDevice(*engine);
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
        return VN_DEVICE_ERROR;
    }
    // This assignment and the following release-store are the Resume
    // linearization point. Commit is the final non-cleanup operation, so a
    // callback cannot advance while the engine still reports suspended and no
    // later fallible step can turn an admitted Resume into failure.
    engine->suspended = false;
    if (!engine->device.CommitRenderAdmission(admissionGeneration)) {
        engine->suspended = true;
        (void)harken::detail::StopRealDevice(*engine);
        return VN_DEVICE_ERROR;
    }
    return VN_OK;
    });
}

VnResult Vn_SetHostOutputMute(uint32_t mute01, uint32_t fadeMs) {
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

VnResult Vn_QueryHostOutputFormat(VnHostOutputFormatV1* outFormat) {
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

VnResult Vn_RenderHostOutput(float* interleavedOut, uint32_t frameCount,
                             uint32_t channelCount) {
    return harken::HostBackend::Render(interleavedOut, frameCount,
                                       channelCount);
}

VnResult Vn_Term(void) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    if (harken::detail::g_engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    harken::detail::g_engine->InvalidateProjectGenerationReservations();
    if (harken::detail::g_callbackDepth > 0) {
        // Term issued from inside a user callback: the outer Vn_Update is
        // still running over the engine, so destroying it here would free
        // the memory under that stack. Detach the engine now — every later
        // call from the same callback reports the not-initialized state —
        // and let the outer update run the teardown once the callback
        // returns.
        harken::detail::g_engine->hostBackend.Revoke();
        harken::detail::g_engine = nullptr;
        harken::detail::g_termPending = true;
        return VN_OK;
    }
    harken::detail::TeardownEngine(harken::detail::g_engine);
    return VN_OK;
    });
}

VnResult Vn_GetRuntimeFaultInfo(VnRuntimeFaultInfoV1* outInfo) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        if (outInfo == nullptr || outInfo->structSize != sizeof(VnRuntimeFaultInfoV1))
            return VN_INVALID_ARG;
        const harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr) return VN_NOT_INITIALIZED;
        *outInfo = engine->runtimeFault;
        outInfo->structSize = sizeof(VnRuntimeFaultInfoV1);
        return VN_OK;
    });
}

VnResult Vn_Update(void) {
    return harken::detail::InvokeApi([&]() -> VnResult {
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
    const std::uint64_t updateBeginTicks = harken::CpuClockTicks();
    engine->commands.ReclaimGroupStops();

    // Until the first output admission the device only writes silence. Apply
    // queued control at the frozen mixer frame so an immediate sound can be
    // scheduled by this tick without losing its opening samples to a dummy sink.
    if (engine->gameOutputStartup.Opening())
        engine->mixer.DrainQueuedCommands(1);
    harken::detail::g_callbackExceptionPending = false;
    if (!harken::detail::DispatchRuntimeFault(*engine)) {
        const bool failed = harken::detail::g_callbackExceptionPending;
        if (harken::detail::g_termPending) harken::detail::TeardownEngine(engine);
        return failed ? VN_DEVICE_ERROR : VN_OK;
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
        if (harken::detail::g_callbackExceptionPending) {
            if (harken::detail::g_termPending) {
                harken::detail::TeardownEngine(engine);
            }
            return VN_DEVICE_ERROR;
        }
        // The callback may have issued Vn_Term: the engine is detached and
        // nothing of this update — the rest of this drain included — may
        // touch it again. Run the deferred teardown and end the update.
        if (harken::detail::g_termPending) {
            harken::detail::TeardownEngine(engine);
            return VN_OK;
        }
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
        if (harken::detail::g_callbackExceptionPending) {
            if (harken::detail::g_termPending) {
                harken::detail::TeardownEngine(engine);
            }
            return VN_DEVICE_ERROR;
        }
        if (harken::detail::g_termPending) {
            harken::detail::TeardownEngine(engine);
            return VN_OK;
        }
    }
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
    if (engine->voiceSendActive != 0) {
        for (std::uint32_t slot = 0; slot < engine->voiceSendConfig.size(); ++slot)
            ResetFreeVoiceSendMirror(*engine, slot);
    }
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
                if (voiceSlot < engine->effectSlotTypes.size()) {
                    effectType = engine->effectSlotTypes[voiceSlot][slot];
                }
            } else {
                const std::uint32_t busIndex =
                    static_cast<std::uint32_t>(objectId);
                if (busIndex < engine->busOwnerCookies.size()) {
                    effectType = engine->busEffects.Get(busIndex, slot).type;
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
    bool spatialIndicesPrepared = false;
    const auto flushVoices = [&]() {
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
    };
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
    const auto flushBuses = [&]() {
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
    };
    if (engine->propertyBusFirst) {
        flushBuses();
        flushVoices();
    } else {
        flushVoices();
        flushBuses();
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
     * park (freeing their render slot), parked voices advance virtual time and
     * end or return. Off unless enabled. */
    RunAudibilityPass(*engine);
    engine->variables.PublishPreparedPlaybackPages();
    /* Second logic-notification drain. The pass above is itself a
     * logic-notification producer (PARKED/RETURNED/ENDED) and runs after the
     * primary drain, so its notifications are delivered here — in the same
     * pump that produced them — instead of lingering until the next update.
     * Nothing between the primary drain and the pass produces further logic
     * notifications, so this one extra drain covers exactly the pass's
     * output. */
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
        if (harken::detail::g_callbackExceptionPending) {
            if (harken::detail::g_termPending) {
                harken::detail::TeardownEngine(engine);
            }
            return VN_DEVICE_ERROR;
        }
        if (harken::detail::g_termPending) {
            harken::detail::TeardownEngine(engine);
            return VN_OK;
        }
    }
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
        if (harken::detail::g_callbackExceptionPending) {
            if (harken::detail::g_termPending) {
                harken::detail::TeardownEngine(engine);
            }
            return VN_DEVICE_ERROR;
        }
        if (harken::detail::g_termPending) {
            harken::detail::TeardownEngine(engine);
            return VN_OK;
        }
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
        const bool failed = harken::detail::g_callbackExceptionPending;
        if (harken::detail::g_termPending) harken::detail::TeardownEngine(engine);
        return failed ? VN_DEVICE_ERROR : VN_OK;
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
        if (harken::detail::g_callbackExceptionPending) {
            if (harken::detail::g_termPending) {
                harken::detail::TeardownEngine(engine);
            }
            return VN_DEVICE_ERROR;
        }
        if (harken::detail::g_termPending) {
            harken::detail::TeardownEngine(engine);
            return VN_OK;
        }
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
    });
}

/* Media registration mutates logic-side state only, so it reaches the
 * registry directly; playback and bus volume travel through the command
 * queue and take effect when the audio side applies them at a block
 * boundary. Bus creation is a logic-side structural operation into
 * preallocated storage. */

VnResult Vn_RegisterPCM(VnSoundId soundId, const VnPCMDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallRegisterPCM)
        .ObjectId(soundId)
        .PcmDesc(desc);
    try {
        return engine->registry.RegisterPCM(soundId, desc);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return VN_DEVICE_ERROR;
    }
    });
}

VnResult Vn_UnregisterPCM(VnSoundId soundId) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallUnregisterPCM).ObjectId(soundId);
    const harken::PCMView current = engine->registry.Lookup(soundId);
    if (!current.Valid()) {
        return VN_UNKNOWN_ID;
    }
    if (CurrentPcmGenerationTouchesGuardedVoice(*engine,
                                                current.useCount)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    return engine->registry.UnregisterPCM(soundId);
    });
}

VnResult Vn_LoadCurrentWorld(const VnCurrentWorldLoadDesc* desc,
                             VnCurrentWorldLoadReport* outReport) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
        if (outReport == nullptr ||
            outReport->structSize != sizeof(VnCurrentWorldLoadReport)) {
            return VN_INVALID_ARG;
        }
        std::memset(reinterpret_cast<std::uint8_t*>(outReport) +
                        sizeof(outReport->structSize),
                    0, sizeof(*outReport) - sizeof(outReport->structSize));
        outReport->structSize = sizeof(*outReport);
        const auto refuse = [outReport](VnCurrentWorldLoadStatus status,
                                        VnResult result) {
            outReport->status = status;
            outReport->result = harken::detail::NormalizeApiResult(result);
            return outReport->result;
        };

        std::filesystem::path path;
        if (desc == nullptr ||
            desc->structSize != sizeof(VnCurrentWorldLoadDesc) ||
            desc->flags != 0 || desc->utf8Path == nullptr ||
            desc->utf8Path[0] == '\0' ||
            !harken::TryMakeUtf8Path(desc->utf8Path, &path)) {
            return refuse(VN_CURRENT_WORLD_LOAD_INVALID_ARGUMENT,
                          VN_INVALID_ARG);
        }
        harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr || engine->callbackFatalSticky) {
            return refuse(VN_CURRENT_WORLD_LOAD_NOT_INITIALIZED,
                          VN_NOT_INITIALIZED);
        }
        harken::VariableOperationScope variableOperation(engine);
        if (engine->packComposition.Authority() ==
            harken::PackAuthorityMode::Pack) {
            return refuse(VN_CURRENT_WORLD_LOAD_SEMANTIC_INVALID,
                          VN_AUTHORITY_CONFLICT);
        }
        outReport->priorGeneration =
            engine->variables.CurrentWorldGeneration();
        engine->statefulCallSeen = true;

        const auto mapArtifactStatus =
            [outReport](harken::CurrentWorldLoadStatusV1 status) {
                outReport->status = static_cast<VnCurrentWorldLoadStatus>(
                    status);
                switch (status) {
                case harken::CurrentWorldLoadStatusV1::Ok:
                    outReport->result = harken::detail::NormalizeApiResult(VN_OK);
                    break;
                case harken::CurrentWorldLoadStatusV1::InvalidArgument:
                    outReport->result = harken::detail::NormalizeApiResult(VN_INVALID_ARG);
                    break;
                case harken::CurrentWorldLoadStatusV1::IoError:
                    outReport->result = harken::detail::NormalizeApiResult(VN_CURRENT_WORLD_IO_ERROR);
                    break;
                case harken::CurrentWorldLoadStatusV1::CapabilityUnavailable:
                    outReport->result = harken::detail::NormalizeApiResult(VN_CAPABILITY_UNAVAILABLE);
                    break;
                case harken::CurrentWorldLoadStatusV1::Capacity:
                    outReport->result = harken::detail::NormalizeApiResult(VN_CURRENT_WORLD_CAPACITY);
                    break;
                case harken::CurrentWorldLoadStatusV1::Backpressure:
                    outReport->result = harken::detail::NormalizeApiResult(VN_BACKPRESSURE);
                    break;
                case harken::CurrentWorldLoadStatusV1::RuntimeRecreateRequired:
                    outReport->result = harken::detail::NormalizeApiResult(VN_RUNTIME_RECREATE_REQUIRED);
                    break;
                case harken::CurrentWorldLoadStatusV1::NotInitialized:
                    outReport->result = harken::detail::NormalizeApiResult(VN_NOT_INITIALIZED);
                    break;
                default:
                    outReport->result = harken::detail::NormalizeApiResult(VN_BAD_CURRENT_WORLD);
                    break;
                }
                return outReport->result;
            };
        const auto finishUnavailable =
            [&](harken::CurrentWorldLoadStatusV1 status) {
                const VnResult result = mapArtifactStatus(status);
                RecordCurrentWorldLoadTrace(
                    engine, desc->utf8Path, result, *outReport,
                    harken::TraceCurrentWorldImageTagV1::Unavailable,
                    harken::TraceCurrentWorldCaptureDispositionV1::None,
                    false, false, 0, 0, nullptr, 0);
                return result;
            };

        if (engine->callbackDispatchDepth != 0) {
            return finishUnavailable(
                harken::CurrentWorldLoadStatusV1::Backpressure);
        }

        std::error_code fileError;
        const std::uintmax_t fileBytes =
            std::filesystem::file_size(path, fileError);
        if (fileError || fileBytes > UINT64_MAX) {
            return finishUnavailable(
                harken::CurrentWorldLoadStatusV1::IoError);
        }
        std::ifstream input(path, std::ios::binary);
        if (!input) {
            return finishUnavailable(
                harken::CurrentWorldLoadStatusV1::IoError);
        }

        std::array<std::uint8_t, harken::kCurrentWorldArtifactHeaderBytes>
            artifactHeader{};
        if (fileBytes < artifactHeader.size()) {
            input.read(reinterpret_cast<char*>(artifactHeader.data()),
                       static_cast<std::streamsize>(fileBytes));
            const std::size_t capturedBytes =
                static_cast<std::size_t>(input.gcount());
            const harken::CurrentWorldLoadStatusV1 status =
                capturedBytes == fileBytes || input.eof()
                    ? harken::CurrentWorldLoadStatusV1::Truncated
                    : harken::CurrentWorldLoadStatusV1::IoError;
            const VnResult result = mapArtifactStatus(status);
            RecordCurrentWorldLoadTrace(
                engine, desc->utf8Path, result, *outReport,
                harken::TraceCurrentWorldImageTagV1::RawAttempt,
                status == harken::CurrentWorldLoadStatusV1::Truncated
                    ? harken::TraceCurrentWorldCaptureDispositionV1::
                          EndOfFileAfterPrefix
                    : harken::TraceCurrentWorldCaptureDispositionV1::
                          IoErrorAfterPrefix,
                true, false, static_cast<std::uint64_t>(fileBytes), 0,
                artifactHeader.data(), capturedBytes);
            return result;
        }
        input.read(reinterpret_cast<char*>(artifactHeader.data()),
                   static_cast<std::streamsize>(artifactHeader.size()));
        if (input.gcount() !=
            static_cast<std::streamsize>(artifactHeader.size())) {
            const harken::CurrentWorldLoadStatusV1 status =
                input.eof() ? harken::CurrentWorldLoadStatusV1::Truncated
                            : harken::CurrentWorldLoadStatusV1::IoError;
            const VnResult result = mapArtifactStatus(status);
            RecordCurrentWorldLoadTrace(
                engine, desc->utf8Path, result, *outReport,
                harken::TraceCurrentWorldImageTagV1::RawAttempt,
                status == harken::CurrentWorldLoadStatusV1::Truncated
                    ? harken::TraceCurrentWorldCaptureDispositionV1::
                          EndOfFileAfterPrefix
                    : harken::TraceCurrentWorldCaptureDispositionV1::
                          IoErrorAfterPrefix,
                true, false, static_cast<std::uint64_t>(fileBytes), 0,
                artifactHeader.data(),
                static_cast<std::size_t>(input.gcount()));
            return result;
        }

        harken::CurrentWorldArtifactHeaderV1 header{};
        const harken::CurrentWorldLoadStatusV1 headerStatus =
            harken::InspectCurrentWorldArtifactHeaderV1(
                artifactHeader.data(), artifactHeader.size(),
                static_cast<std::uint64_t>(fileBytes), header);
        outReport->bodyBytes = header.bodyBytes;
        outReport->bodyChecksum = header.bodyChecksum;
        if (headerStatus != harken::CurrentWorldLoadStatusV1::Ok) {
            if (headerStatus == harken::CurrentWorldLoadStatusV1::TooLarge ||
                headerStatus == harken::CurrentWorldLoadStatusV1::SizeMismatch) {
                const VnResult result = mapArtifactStatus(headerStatus);
                RecordCurrentWorldLoadTrace(
                    engine, desc->utf8Path, result, *outReport,
                    harken::TraceCurrentWorldImageTagV1::RawAttempt,
                    headerStatus == harken::CurrentWorldLoadStatusV1::TooLarge
                        ? harken::TraceCurrentWorldCaptureDispositionV1::
                              HeaderOnlyTooLarge
                        : harken::TraceCurrentWorldCaptureDispositionV1::
                              HeaderOnlySizeMismatch,
                    true, false, static_cast<std::uint64_t>(fileBytes), 0,
                    artifactHeader.data(), artifactHeader.size());
                return result;
            }
            const VnResult result = mapArtifactStatus(headerStatus);
            RecordCurrentWorldLoadTrace(
                engine, desc->utf8Path, result, *outReport,
                harken::TraceCurrentWorldImageTagV1::RawAttempt,
                harken::TraceCurrentWorldCaptureDispositionV1::
                    EndOfFileAfterPrefix,
                true, false, static_cast<std::uint64_t>(fileBytes), 0,
                artifactHeader.data(), artifactHeader.size());
            return result;
        }

        std::vector<std::uint8_t> body;
        try {
            if (header.bodyBytes != 0) {
                harken::detail::LogicAllocCheckpoint(
                    harken::detail::LogicAllocSite::CurrentWorldArtifactBody);
            }
            body.resize(static_cast<std::size_t>(header.bodyBytes));
        } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
            const VnResult result = mapArtifactStatus(
                harken::CurrentWorldLoadStatusV1::Capacity);
            RecordCurrentWorldLoadTrace(
                engine, desc->utf8Path, result, *outReport,
                harken::TraceCurrentWorldImageTagV1::RawAttempt,
                harken::TraceCurrentWorldCaptureDispositionV1::
                    CapacityFailureAfterPrefix,
                true, false, static_cast<std::uint64_t>(fileBytes), 0,
                artifactHeader.data(), artifactHeader.size());
            return result;
        }
        if (!body.empty()) {
            input.read(reinterpret_cast<char*>(body.data()),
                       static_cast<std::streamsize>(body.size()));
            if (input.gcount() != static_cast<std::streamsize>(body.size())) {
                const harken::CurrentWorldLoadStatusV1 status =
                    input.eof() ? harken::CurrentWorldLoadStatusV1::Truncated
                                : harken::CurrentWorldLoadStatusV1::IoError;
                const VnResult result = mapArtifactStatus(status);
                RecordCurrentWorldLoadTrace(
                    engine, desc->utf8Path, result, *outReport,
                    harken::TraceCurrentWorldImageTagV1::RawAttempt,
                    status == harken::CurrentWorldLoadStatusV1::Truncated
                        ? harken::TraceCurrentWorldCaptureDispositionV1::
                              EndOfFileAfterPrefix
                        : harken::TraceCurrentWorldCaptureDispositionV1::
                              IoErrorAfterPrefix,
                    true, false, static_cast<std::uint64_t>(fileBytes), 0,
                    artifactHeader.data(), artifactHeader.size(),
                    body.data(), static_cast<std::size_t>(input.gcount()));
                return result;
            }
        }

        std::uint64_t wholeArtifactHash = harken::Fnv1a64(
            artifactHeader.data(), artifactHeader.size());
        wholeArtifactHash = harken::Fnv1a64(
            body.data(), body.size(), wholeArtifactHash);
        harken::CurrentWorldBodyImage image;
        const harken::CurrentWorldLoadStatusV1 bodyStatus =
            harken::DecodeCurrentWorldArtifactBodyV1(
                header, body.data(), body.size(), image);
        if (bodyStatus == harken::CurrentWorldLoadStatusV1::Ok ||
            bodyStatus == harken::CurrentWorldLoadStatusV1::SemanticInvalid) {
            outReport->runtimeSemanticFingerprint =
                image.ProductionView()->identity.runtimeSemanticFingerprint;
            outReport->capabilityMask = image.ProductionView()->identity.capabilityMask;
        }
        if (bodyStatus == harken::CurrentWorldLoadStatusV1::Capacity) {
            const VnResult result = mapArtifactStatus(bodyStatus);
            RecordCurrentWorldLoadTrace(
                engine, desc->utf8Path, result, *outReport,
                harken::TraceCurrentWorldImageTagV1::RawAttempt,
                harken::TraceCurrentWorldCaptureDispositionV1::
                    CapacityFailureAfterPrefix,
                true, false, static_cast<std::uint64_t>(fileBytes), 0,
                artifactHeader.data(), artifactHeader.size());
            return result;
        }
        if (bodyStatus != harken::CurrentWorldLoadStatusV1::Ok) {
            const VnResult result = mapArtifactStatus(bodyStatus);
            RecordCurrentWorldLoadTrace(
                engine, desc->utf8Path, result, *outReport,
                harken::TraceCurrentWorldImageTagV1::RawAttempt,
                harken::TraceCurrentWorldCaptureDispositionV1::
                    CompleteArtifact,
                true, true, static_cast<std::uint64_t>(fileBytes),
                wholeArtifactHash, artifactHeader.data(),
                artifactHeader.size(), body.data(), body.size());
            return result;
        }
        const auto finishCanonical =
            [&](harken::CurrentWorldLoadStatusV1 status) {
                const VnResult result = mapArtifactStatus(status);
                if (header.bodyVintage == harken::kCurrentWorldShippingBodyVintage) {
                    RecordCurrentWorldLoadTrace(
                        engine, desc->utf8Path, result, *outReport,
                        harken::TraceCurrentWorldImageTagV1::CanonicalV6Body,
                        harken::TraceCurrentWorldCaptureDispositionV1::CanonicalBody,
                        true, true, static_cast<std::uint64_t>(fileBytes),
                        wholeArtifactHash, body.data(), body.size());
                } else {
                    RecordCurrentWorldLoadTrace(
                        engine, desc->utf8Path, result, *outReport,
                        harken::TraceCurrentWorldImageTagV1::CanonicalArtifact,
                        harken::TraceCurrentWorldCaptureDispositionV1::CompleteArtifact,
                        true, true, static_cast<std::uint64_t>(fileBytes),
                        wholeArtifactHash, artifactHeader.data(), artifactHeader.size(),
                        body.data(), body.size());
                }
                return result;
            };

        const harken::WorldInstallResult install =
            harken::InstallContainerWorldV1(
                *engine, *image.ProductionView(),
                harken::CurrentWorldTraceOwnerV1::OuterCall98);
        switch (install.status) {
        case harken::WorldInstallStatus::Ok:
            outReport->resultGeneration = install.resultGeneration;
            if (install.resultGeneration != install.priorGeneration) {
                const VnResult authority =
                    engine->packComposition.EnterDirectWorldAuthority();
                if (authority != VN_OK) {
                    return refuse(VN_CURRENT_WORLD_LOAD_SEMANTIC_INVALID,
                                  authority);
                }
                harken::ActionDefinitionOwnerStamp oldCooldownOwner{};
                oldCooldownOwner.kind =
                    harken::ActionDefinitionOwnerKind::World;
                oldCooldownOwner.revision = outReport->priorGeneration;
                (void)engine->actionCooldowns.RemoveOwner(
                    oldCooldownOwner);
            }
            return finishCanonical(harken::CurrentWorldLoadStatusV1::Ok);
        case harken::WorldInstallStatus::InvalidFormat:
        case harken::WorldInstallStatus::InvalidWorld:
            return finishCanonical(
                harken::CurrentWorldLoadStatusV1::SemanticInvalid);
        case harken::WorldInstallStatus::Capacity:
            return finishCanonical(
                harken::CurrentWorldLoadStatusV1::Capacity);
        case harken::WorldInstallStatus::CapabilityUnavailable:
            return finishCanonical(
                harken::CurrentWorldLoadStatusV1::CapabilityUnavailable);
        case harken::WorldInstallStatus::GenerationExhausted:
            return finishCanonical(
                harken::CurrentWorldLoadStatusV1::RuntimeRecreateRequired);
        case harken::WorldInstallStatus::Backpressure:
            return finishCanonical(
                harken::CurrentWorldLoadStatusV1::Backpressure);
        }
        return finishCanonical(
            harken::CurrentWorldLoadStatusV1::SemanticInvalid);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        if (outReport != nullptr &&
            outReport->structSize == sizeof(VnCurrentWorldLoadReport)) {
            outReport->status = VN_CURRENT_WORLD_LOAD_CAPACITY;
            outReport->result = harken::detail::NormalizeApiResult(VN_CURRENT_WORLD_CAPACITY);
        }
        return harken::detail::NormalizeApiResult(VN_CURRENT_WORLD_CAPACITY);
    }
    });
}

static VnResult LoadPackObserved(const VnPackDesc* desc,
                          VnPackHandle* outHandle) {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    if (outHandle == nullptr) {
        TraceStateful(engine, harken::kTraceCallLoadPack).MarkUnreplayable();
        return VN_INVALID_ARG;
    }
    harken::VariableOperationScope variableOperation(engine);
    if (desc != nullptr && desc->structSize == sizeof(VnPackLoadDesc)) {
        // Provider acquire/release may reenter the API while engine state is borrowed.
        harken::CanonicalSetScope scope(*engine);
        const auto* load = reinterpret_cast<const VnPackLoadDesc*>(desc);
        harken::TraceCallScribe trace =
            TraceStateful(engine, harken::kTraceCallLoadPack);
        const bool provider =
            (load->flags & VN_PACK_LOAD_FLAG_PROVIDER) != 0;
        const bool root = (load->flags & VN_PACK_LOAD_FLAG_ROOT) != 0;
        harken::JournalCanonicalPackFileRef(trace, *engine, *load);
        const std::uint32_t providerTag = provider ? 2u : (root ? 1u : 0u);
        VnPackHandle handle = 0;
        const VnResult result =
            harken::LoadCanonicalPack(*engine, load, &handle);
        *outHandle = handle;
        if (engine->trace == nullptr || !harken::tracing::Active(engine->trace.get())) return result;
        std::uint64_t packStableId = load->packStableId;
        std::uint64_t contentRevision = 0;
        const std::vector<harken::PackDependencyEdge>* incomingEdges = nullptr;
        if (result == VN_OK && handle != 0) {
            if (const auto* published = engine->packComposition.Published()) {
                for (const auto& owner : published->owners) {
                    if (owner.handle == handle) {
                        packStableId = owner.packStableId;
                        contentRevision = owner.contentRevision;
                        incomingEdges = &owner.dependencyEdges;
                        break;
                    }
                }
            }
        }
        JournalCanonicalPackVintage2(
            trace, *engine, packStableId, contentRevision, 0,
            providerTag, incomingEdges,
            handle, true);
        return result;
    }
    TraceStateful(engine, harken::kTraceCallLoadPack).PackDesc(desc);
    try {
        if (desc == nullptr || desc->structSize != sizeof(VnPackDesc) ||
            desc->utf8Path == nullptr) {
            return VN_INVALID_ARG;
        }
        std::uint32_t packFormatVersion = 0;
        std::uint32_t packHeaderBytes = 0;
        if (!harken::PeekPackHeader(desc->utf8Path, &packFormatVersion,
                                    &packHeaderBytes) ||
            !harken::SupportedPackFormatVersion(packFormatVersion)) {
            return VN_BAD_PACK;
        }
        if (packHeaderBytes == harken::kPackBytes<HkPackFileHeader>) {
            return harken::LoadPackV2(*engine, desc->utf8Path, outHandle);
        }
        if (packHeaderBytes != harken::kPackBytes<HkPackMediaFileHeader>) {
            return VN_BAD_PACK;
        }
        return engine->packs.Load(desc->utf8Path, engine->registry, outHandle);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }

    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }}

static VnResult UnloadPackWithFlags(VnPackHandle handle,
                                    std::uint32_t flags,
                                    std::uint16_t traceCallId) {
    try {
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    harken::VariableOperationScope variableOperation(engine);
    const auto* published = engine->packComposition.Published();
    if (published != nullptr && published->setActivated) {
        const auto revision = published->ledger.setRevision;
        const auto result = harken::UnloadCanonicalPack(*engine, handle, flags);
        auto trace = TraceStateful(engine, harken::kTraceCallUnloadPackV2);
        const auto* after = engine->packComposition.Published();
        trace.U32(1).U64(handle).U32(flags).U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result)))
            .U64(revision).U64(after != nullptr ? after->ledger.setRevision : 0);
        return result;
    }
    harken::TraceCallScribe unloadTrace =
        TraceStateful(engine, traceCallId);
    unloadTrace.U64(handle);
    if (traceCallId == harken::kTraceCallUnloadPackEx) {
        unloadTrace.U32(flags);
    }
    try {
        /* Logic-bearing packs unload through the section-19 path. Resident
         * packs unwind only when their capability set is reversible and no
         * foreign references or loaded consumers remain; content packs unwind
         * symmetrically. Compact media providers share the consumer gate
         * before their synchronous media-only unload. */
        if (engine->packComposition.Authority() ==
                harken::PackAuthorityMode::Pack &&
            engine->packComposition.Published() != nullptr) {
            std::uint64_t packStableId = 0;
            std::uint64_t contentRevision = 0;
            if (const auto* published = engine->packComposition.Published()) {
                for (const auto& owner : published->owners) {
                    if (owner.handle == handle) {
                        packStableId = owner.packStableId;
                        contentRevision = owner.contentRevision;
                        break;
                    }
                }
            }
            const VnResult result =
                harken::UnloadCanonicalPack(*engine, handle, flags);
            JournalCanonicalPackVintage2(unloadTrace, *engine, packStableId,
                                         contentRevision, 0, 0,
                                         nullptr, 0, false);
            return result;
        }
        if (engine->logicPacks.RecordFor(handle) != nullptr) {
            return harken::UnloadPackV2(*engine, handle);
        }
        if (engine->packs.Entries(handle) != nullptr &&
            PackProviderHasConsumer(*engine, handle)) {
            return VN_IN_USE;
        }
        if (engine->packs.Entries(handle) != nullptr &&
            PackCurrentMediaTouchesGuardedVoice(*engine, handle)) {
            engine->commands.NoteBackpressure();
            return VN_BACKPRESSURE;
        }
        return engine->packs.Unload(handle, engine->registry);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }

    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }}

VnResult Vn_UnloadPack(VnPackHandle handle) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    const auto result = UnloadPackWithFlags(handle, 0, harken::kTraceCallUnloadPack);
    harken::monitor::ObserveOperation(harken::monitor::kOperationUnloadPack, result,
                                     harken::monitor::kEntityNone, {}, handle);
    return result;
    });
}

VnResult Vn_UnloadPackEx(VnPackHandle handle, std::uint32_t flags) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    const auto result = (flags & ~VN_PACK_UNLOAD_REFUSE_IF_USED) != 0
        ? VN_INVALID_ARG : UnloadPackWithFlags(handle, flags, harken::kTraceCallUnloadPackEx);
    harken::monitor::ObserveOperation(harken::monitor::kOperationUnloadPack, result,
                                     harken::monitor::kEntityNone, {}, handle, flags);
    return result;
    });
}

VnResult Vn_ActivateCanonicalPackSetV1(
    const VnCanonicalPackSetActivationDescV1* desc,
    VnCanonicalPackSetActivationReportV1* outReport) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) {
        return VN_IN_USE;
    }
        harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr) {
            return VN_NOT_INITIALIZED;
        }
        if (engine->callbackFatalSticky) {
            return VN_NOT_INITIALIZED;
        }
        return harken::ActivateCanonicalPackSetV1(*engine, desc, outReport);
    });
}

VnResult Vn_UnloadCanonicalPackSetV1(
    const VnCanonicalPackSetUnloadDescV1* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) {
        return VN_IN_USE;
    }
        harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr) {
            return VN_NOT_INITIALIZED;
        }
        if (engine->callbackFatalSticky) {
            return VN_NOT_INITIALIZED;
        }
        return harken::UnloadCanonicalPackSetV1(*engine, desc);
    });
}

VnResult Vn_ActivateCanonicalPackSetV2(
    const VnCanonicalPackSetActivationDescV2* desc,
    VnCanonicalPackSetActivationReportV1* outReport) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) return VN_IN_USE;
    try {
        auto* engine = harken::detail::g_engine;
        if (engine == nullptr || engine->callbackFatalSticky) return VN_NOT_INITIALIZED;
        return harken::ActivateCanonicalPackSetV2(*engine, desc, outReport);
    } catch (const std::length_error&) {
        return VN_PACK_RESIDENT_CAPACITY;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return VN_DEVICE_ERROR;
    }
    });
}

} // extern "C"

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

namespace harken_api {

} // namespace

extern "C" {

VnResult Vn_CommitVoiceStart(VnVoiceHandle handle) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    harken::monitor::IdentityMutationScope identityMutation;
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    harken::VariableOperationScope variableOperation(engine);
    TraceStateful(engine, harken::kTraceCallCommitVoiceStart).U64(handle);
    // The commit performs a Render admission, so drain first for the reason a
    // direct play does: a slot freed by a published park outcome must not carry
    // an occupied mailbox into the next admission on that slot.
    DrainStreamParkMailboxes(*engine);
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind != harken::VoiceLedger::HandleKind::Pending) {
        // A live or parked voice has already started, so there is no install to
        // publish; a stale handle names nothing. Neither is a retryable state,
        // and neither is reported as one.
        return (resolved.kind == harken::VoiceLedger::HandleKind::Stale)
                   ? VN_STALE_HANDLE
                   : VN_INVALID_ARG;
    }
    harken::PendingStartRecord& rec =
        engine->pendingStarts[resolved.ledgerSlot];
    if (!rec.active || !rec.stagedInstall) {
        // A pending start that is not a staged install is the deferred pass's:
        // it is waiting on its own onset or on a stolen slot, and publishing it
        // from here would land a start nobody staged.
        return VN_INVALID_ARG;
    }
    // Releasing the hold hands the record to the shared admit-then-publish
    // path, so a committed start and a deferred one emit the same run of
    // records — there is one publication shape, not two.
    rec.stagedInstall = false;
    const PendingStartOutcome outcome =
        ServicePendingRenderRequest(*engine, resolved.ledgerSlot);
    VnResult result = VN_OK;
    switch (outcome) {
    case PendingStartOutcome::Started:
    case PendingStartOutcome::StealArmed:
    case PendingStartOutcome::Parked:
        break;
    case PendingStartOutcome::NotDue:
        // Committed, and gated only by its own resolved onset: the deferred
        // pass lands it at that frame, through the same publication path.
        break;
    case PendingStartOutcome::Ended:
        result = VN_STALE_HANDLE;
        break;
    case PendingStartOutcome::NoStream:
        result = VN_NO_STREAM;
        break;
    case PendingStartOutcome::DeviceError:
        result = VN_DEVICE_ERROR;
        break;
    case PendingStartOutcome::CompletionGuarded:
        result = VN_BACKPRESSURE;
        break;
    case PendingStartOutcome::NoRender:
    case PendingStartOutcome::BankBlocked:
    case PendingStartOutcome::QueueFull:
    case PendingStartOutcome::BatchTooLarge:
    case PendingStartOutcome::Unavailable:
        // Deterministic admission failure. Deliberately not VN_BACKPRESSURE
        // even when the shortfall is the command queue: that contract promises
        // the identical call succeeds after a block drains, which only serves a
        // caller free to wait. This one is mid-install and holds a voice whose
        // properties are already staged, so it rolls back instead of retrying.
        result = VN_NO_VOICE;
        break;
    case PendingStartOutcome::InvalidInput:
        result = VN_INVALID_ARG;
        break;
    case PendingStartOutcome::UnknownProfile:
        result = VN_UNKNOWN_ID;
        break;
    }
    if (result != VN_OK) {
        // Put the hold back so the refusal leaves the install exactly as it
        // was — staged, silent, and cancellable. Without it the deferred pass
        // would start a voice the caller was just told it did not get.
        harken::PendingStartRecord& after =
            engine->pendingStarts[resolved.ledgerSlot];
        if (after.active && after.publicHandle == handle) {
            after.stagedInstall = true;
        }
    }
    return result;
    });
}

static VnResult StopVoiceObserved(VnVoiceHandle handle, uint32_t fadeMs,
                                  const harken::MonitorControlCause& cause) {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    harken::VariableOperationScope variableOperation(engine);
    TraceStateful(engine, harken::kTraceCallStop).U64(handle).U32(fadeMs);
    // A pending-start voice (deferred by a steal) owns no render slot: stopping
    // it cancels the deferred start entirely rather than issuing an audio stop.
    const harken::VoiceLedger::Resolved resolved = engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        const VnResult guard = GuardCompletionMutation(*engine, handle);
        if (guard != VN_OK) {
            return guard;
        }
        CancelPendingStart(*engine, resolved.ledgerSlot, fadeMs, cause);
        return VN_OK;
    }
    // A parked voice holds no render slot: end its ledger entry directly.
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        const VnResult guard = GuardCompletionMutation(*engine, handle);
        if (guard != VN_OK) {
            return guard;
        }
        EndParkedVoice(*engine, resolved.ledgerSlot, handle, fadeMs, cause);
        return VN_OK;
    }
    // Otherwise resolve to the render-slot handle (0 for a stale public handle)
    // and validate render liveness — CheckLive reports the same benign
    // VN_STALE_HANDLE (with the counter) for a stale ledger handle or a live
    // voice that ended in flight. Commands carry the render handle.
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    const VnResult guard = GuardCompletionMutation(*engine, handle);
    if (guard != VN_OK) {
        return guard;
    }
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeStop;
    command.payload.stop.handle = render;
    command.payload.stop.fadeMs = fadeMs;
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    engine->ledger.MarkTerminating(render, cause);
    (void)engine->commands.TryPush(command); // space verified above
    return VN_OK;

    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }}

VnResult Vn_SetVoiceEffectBypass(VnVoiceHandle handle, uint32_t slot,
                                 uint32_t bypass01) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoiceEffectBypass)
        .U64(handle)
        .U32(slot)
        .U32(bypass01);
    // Value checks precede the handle check, matching the voice-setter
    // shape. bypass01 is a two-value flag (the spatialized-flag precedent);
    // slot must index the configured chain, whose length the audio side
    // mirrors as the voice's fxSlotCount.
    if (bypass01 > 1u) {
        return VN_INVALID_ARG;
    }
    if (slot >= engine->config.fxSlotsPerVoice) {
        return VN_INVALID_ARG;
    }
    // A pending-start voice stages the bypass target; applied at the deferred
    // start before the effect installs (empty-slot settle, no ramp).
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        // Per-slot bypass, independent of the staged effect: persists across a
        // staged clear and applies whether or not an effect is staged in the
        // slot, matching the live/parked per-slot bypass target.
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        rec.effectBypass[slot] = (bypass01 != 0u);
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        // Per-slot bypass persists independent of an installed effect, matching
        // the live/pending path: a slot bypassed while empty stays bypassed when
        // an effect is later installed into it, and returns bypassed.
        harken::ParkRecord& rec = engine->parkRecords[resolved.ledgerSlot];
        if (slot < rec.effectBypass.size()) {
            rec.effectBypass[slot] = (bypass01 != 0u);
        }
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    // A direct command carrying no logic-side combine state, like Vn_Stop:
    // admission is gated up front and a refusal has no side effects.
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetVoiceEffectBypass;
    command.payload.setVoiceEffectBypass.handle = render;
    command.payload.setVoiceEffectBypass.slot = slot;
    command.payload.setVoiceEffectBypass.bypass = bypass01;
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    (void)engine->commands.TryPush(command); // space verified above
    // Mirror the bypass for audibility-parking reconstruction (bypass persists
    // per slot across effect installs, matching the render side).
    const std::uint32_t bypassSlotIndex = static_cast<std::uint32_t>(render);
    if (bypassSlotIndex < engine->effectSlotConfig.size()) {
        engine->effectSlotConfig[bypassSlotIndex][slot].bypass =
            (bypass01 != 0u);
    }
    return VN_OK;
    });
}

VnResult Vn_ResetVoiceEffect(VnVoiceHandle handle, uint32_t effectSlot,
                             VnEffectType expectedEffectType) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallResetVoiceEffect)
        .U64(handle)
        .U32(effectSlot)
        .U32(expectedEffectType);
    if (effectSlot >= engine->config.fxSlotsPerVoice ||
        expectedEffectType != VN_EFFECT_COMPRESSOR) {
        return VN_INVALID_ARG;
    }
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        const harken::PendingStartRecord& record =
            engine->pendingStarts[resolved.ledgerSlot];
        if (!record.effects[effectSlot].set ||
            record.effects[effectSlot].type != expectedEffectType) {
            return VN_INVALID_ARG;
        }
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        const harken::ParkRecord& record =
            engine->parkRecords[resolved.ledgerSlot];
        bool found = false;
        for (const harken::CapturedEffect& effect : record.effects) {
            if (effect.slot == effectSlot) {
                found = effect.type == expectedEffectType;
                break;
            }
        }
        return found ? VN_OK : VN_INVALID_ARG;
    }
    if (resolved.kind != harken::VoiceLedger::HandleKind::Live) {
        return VN_STALE_HANDLE;
    }
    const VnResult live = engine->voices.CheckLive(resolved.renderHandle);
    if (live != VN_OK) {
        return live;
    }
    const std::uint32_t renderSlot =
        static_cast<std::uint32_t>(resolved.renderHandle);
    if (renderSlot >= engine->effectSlotTypes.size() ||
        engine->effectSlotTypes[renderSlot][effectSlot] !=
            expectedEffectType) {
        return VN_INVALID_ARG;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetVoiceEffectBypass;
    command.payload.setVoiceEffectBypass.handle = resolved.renderHandle;
    command.payload.setVoiceEffectBypass.slot = effectSlot;
    command.payload.setVoiceEffectBypass.action = harken::kEffectActionReset;
    command.payload.setVoiceEffectBypass.expectedEffectType =
        expectedEffectType;
    (void)engine->commands.TryPush(command);
    return VN_OK;
    });
}

VnResult Vn_SetVoiceEffect(VnVoiceHandle handle, uint32_t slot,
                           VnEffectType type, const VnEffectDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoiceEffect)
        .U64(handle)
        .U32(slot)
        .U32(type)
        .EffectDesc(type, desc);
    // Shape/value checks precede the handle check (voice-setter shape). The
    // type selects the concrete descriptor; ValidateEffectDesc enforces its
    // size and every parameter's range up front, so a refused call never
    // reaches the pool. A type with no registry row is unknown and refused here
    // (registry-driven, not a hand-written built-in enumeration).
    if (harken::FindEffectRow(type) == nullptr) {
        return VN_INVALID_ARG;
    }
    if (slot >= engine->config.fxSlotsPerVoice) {
        return VN_INVALID_ARG;
    }
    if (desc == nullptr) {
        return VN_INVALID_ARG;
    }
    const VnResult descOk =
        harken::ValidateEffectDesc(
            type, desc, engine->config.mixRate.SampleRate());
    if (descOk != VN_OK) {
        return descOk;
    }
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        // Synchronous pool acquisition and configuration at call time, exactly
        // like a live voice (VN_NO_EFFECT on exhaustion); only the audio-thread
        // install defers to the deferred start, so start-time installation
        // cannot fail. An in-place replace recycles the slot's prior instance.
        engine->effectBank.DrainRetire();
        const harken::EffectInstanceRef ref = engine->effectBank.Acquire(type,
            {desc->effectId, engine->CurrentProjectId()});
        if (ref.type == harken::kEffectTypeNone) {
            return VN_NO_EFFECT;
        }
        void* state = engine->effectBank.StateFor(ref.type, ref.poolIndex);
        harken::InsertEffect built = harken::BuildEffect(ref.type, state);
        if (built.reset != nullptr) {
            built.reset(state);
        }
        harken::ApplyEffectDesc(type, desc, state);
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        harken::PendingStartRecord::StagedEffect& staged = rec.effects[slot];
        std::array<float, harken::kMaxEffectParamCount> params{};
        harken::EffectParamsFromDesc(type, desc, params.data());
        if (rec.effectSeedsPrepared) {
            bool seedReady = false;
            if (staged.set) {
                seedReady =
                    engine->effectParamTargets.
                        ReplacePreparedInstalledEffectSeed(
                            &rec.preparedSeedTokens[slot], type,
                            params.data(), harken::EffectParamCount(type));
            } else {
                seedReady =
                    engine->effectParamTargets.PrepareInstalledEffectSeed(
                        harken::EffectParamTargetStore::Scope::Voice,
                        static_cast<std::uint64_t>(
                            rec.preparedSeedRenderHandle),
                        slot, type, params.data(),
                        harken::EffectParamCount(type),
                        &rec.preparedSeedTokens[slot]);
            }
            if (!seedReady) {
                engine->effectBank.Recycle(ref);
                return VN_DEVICE_ERROR;
            }
        }
        if (staged.set && staged.ownsInstance) {
            engine->effectBank.Recycle(
                harken::EffectInstanceRef{
                    staged.type, staged.poolIndex, staged.poolGeneration});
        }
        staged.set = true;
        staged.ownsInstance = true;
        staged.type = type;
        staged.poolIndex = ref.poolIndex;
        staged.poolGeneration = ref.generation;
        staged.params = params;
        staged.identity = engine->effectBank.ObjectIdentity(ref);
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        harken::ParkRecord& rec = engine->parkRecords[resolved.ledgerSlot];
        const std::size_t effectIndex = FindParkedEffectIndex(rec, slot);
        const bool replacing = effectIndex < rec.effects.size();
        std::array<float, harken::kMaxEffectParamCount> params{};
        harken::EffectParamsFromDesc(type, desc, params.data());
        if (!rec.returnEffectsPrepared) {
            if (replacing) {
                rec.effects[effectIndex].type = type;
                rec.effects[effectIndex].params = params;
                rec.effects[effectIndex].identity = {desc->effectId, engine->CurrentProjectId()};
                return VN_OK;
            }
            harken::CapturedEffect added;
            added.slot = slot;
            added.type = type;
            added.params = params;
            added.identity = {desc->effectId, engine->CurrentProjectId()};
            try {
                harken::detail::CheckedGrow(
                    rec.effects, rec.effects.size() + 1,
                    harken::detail::LogicAllocSite::VoiceEffectParked);
                rec.effects.push_back(added);
            } catch (const std::bad_alloc& failure) {
        harken::detail::RecordLogicAllocFailure(failure, harken::detail::LogicAllocSite::ApiEntry);
                return VN_NO_EFFECT;
            } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
                return VN_DEVICE_ERROR;
            }
            return VN_OK;
        }

        if (!replacing) {
            try {
                const std::size_t required = rec.effects.size() + 1;
                harken::detail::CheckedGrow(
                    rec.effects, required,
                    harken::detail::LogicAllocSite::VoiceEffectParked);
                rec.effects.reserve(required);
            } catch (const std::bad_alloc& failure) {
        harken::detail::RecordLogicAllocFailure(failure, harken::detail::LogicAllocSite::ApiEntry);
                return VN_NO_EFFECT;
            } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
                return VN_DEVICE_ERROR;
            }
        }

        engine->effectBank.DrainRetire();
        const harken::EffectInstanceRef replacement =
            engine->effectBank.Acquire(type, {desc->effectId, engine->CurrentProjectId()});
        if (replacement.type == harken::kEffectTypeNone) {
            return VN_NO_EFFECT;
        }
        void* replacementState =
            engine->effectBank.StateFor(replacement.type,
                                        replacement.poolIndex);
        harken::InsertEffect replacementEffect =
            harken::BuildEffect(replacement.type, replacementState);
        if (replacementEffect.reset != nullptr) {
            replacementEffect.reset(replacementState);
        }
        harken::ApplyEffectDesc(type, desc, replacementState);
        if (replacing) {
            if (!engine->effectParamTargets.
                    ReplacePreparedInstalledEffectSeed(
                        &rec.returnSeedTokens[effectIndex], type,
                        params.data(), harken::EffectParamCount(type))) {
                engine->effectBank.Recycle(replacement);
                return VN_DEVICE_ERROR;
            }
            engine->effectBank.Recycle(rec.returnEffectRefs[effectIndex]);
            rec.returnEffectRefs[effectIndex] = replacement;
            rec.effects[effectIndex].type = type;
            rec.effects[effectIndex].params = params;
            rec.effects[effectIndex].identity = engine->effectBank.ObjectIdentity(replacement);
            return VN_OK;
        }

        const std::uint32_t preparedIndex = rec.returnEffectCount;
        if (preparedIndex >= rec.returnEffectRefs.size() ||
            !engine->effectParamTargets.PrepareInstalledEffectSeed(
                harken::EffectParamTargetStore::Scope::Voice,
                static_cast<std::uint64_t>(
                    rec.returnPreparedRenderHandle),
                slot, type, params.data(),
                harken::EffectParamCount(type),
                &rec.returnSeedTokens[preparedIndex])) {
            engine->effectBank.Recycle(replacement);
            return VN_DEVICE_ERROR;
        }
        harken::CapturedEffect added;
        added.slot = slot;
        added.type = type;
        added.params = params;
        added.identity = engine->effectBank.ObjectIdentity(replacement);
        rec.effects.push_back(added);
        rec.returnEffectRefs[preparedIndex] = replacement;
        ++rec.returnEffectCount;
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    const std::uint32_t renderGeneration =
        static_cast<std::uint32_t>(render >> 32);
    if (engine->effectParamTargets.ForeignClaimInSlot(
            harken::EffectParamTargetStore::Scope::Voice,
            static_cast<std::uint64_t>(render), renderGeneration, slot)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const std::uint32_t seedCount = harken::EffectParamCount(type);
    if (!engine->effectParamTargets.CanSeedInstalledEffect(
            harken::EffectParamTargetStore::Scope::Voice,
            static_cast<std::uint64_t>(render), renderGeneration, slot, type,
            seedCount)) {
        return VN_DEVICE_ERROR;
    }
    bool variableDependencyBlocked = false;
    engine->bindings.ForEachEffectInstallVariableDependency(
        harken::EffectParamTargetStore::Scope::Voice,
        static_cast<std::uint64_t>(render), slot, type,
        [&](VnVariableId variableId) {
            variableDependencyBlocked =
                variableDependencyBlocked ||
                engine->variables.BlocksVariableConsumer(variableId);
        });
    if (variableDependencyBlocked) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // Reclaim retired instances first so a caller that Sets/Clears without
    // pumping Vn_Update still sees freed pool slots.
    engine->effectBank.DrainRetire();
    // Queue admission BEFORE acquiring, so a backpressure refusal takes no
    // instance from the pool (zero side effects on refusal).
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const harken::EffectInstanceRef ref = engine->effectBank.Acquire(type,
        {desc->effectId, engine->CurrentProjectId()});
    if (ref.type == harken::kEffectTypeNone) {
        return VN_NO_EFFECT; // this type's instance pool is exhausted
    }
    // Construct the instance on the logic side (the audio thread never does):
    // deterministic reset, then configure from the descriptor through the
    // effect's logic-side parameter path.
    void* state = engine->effectBank.StateFor(ref.type, ref.poolIndex);
    harken::InsertEffect built = harken::BuildEffect(ref.type, state);
    if (built.reset != nullptr) {
        built.reset(state);
    }
    harken::ApplyEffectDesc(type, desc, state);
    float seedParams[harken::kMaxEffectParamCount] = {};
    (void)harken::EffectParamsFromDesc(type, desc, seedParams);
    const bool seeded = engine->effectParamTargets.SeedInstalledEffect(
        harken::EffectParamTargetStore::Scope::Voice,
        static_cast<std::uint64_t>(render), renderGeneration, slot, type,
        seedParams, seedCount);
    if (!seeded) {
        engine->effectBank.Recycle(ref);
        return VN_DEVICE_ERROR;
    }
    // Hand the configured instance to the audio thread; it installs the
    // instance at the block boundary and retires whatever the slot held.
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetVoiceEffect;
    command.payload.setVoiceEffect.handle = render;
    command.payload.setVoiceEffect.slot = slot;
    command.payload.setVoiceEffect.effectType = type;
    command.payload.setVoiceEffect.poolIndex = ref.poolIndex;
    command.payload.setVoiceEffect.poolGeneration = ref.generation;
    (void)engine->commands.TryPush(command); // space verified above
    // Mirror the installed type for parameter-range validation, keyed by the
    // render slot the mirror is sized to.
    const std::uint32_t slotIndex = static_cast<std::uint32_t>(render);
    if (slotIndex < engine->effectSlotTypes.size()) {
        engine->effectSlotTypes[slotIndex][slot] = type;
        engine->voiceEffectInstanceRefs[slotIndex][slot] = ref;
        engine->effectBank.PublishInstalled(ref);
    }
    // Mirror the committed parameters for audibility-parking reconstruction. A
    // fresh install does not change the slot's bypass (it persists per slot), so
    // only the params are written here.
    if (slotIndex < engine->effectSlotConfig.size()) {
        harken::EffectParamsFromDesc(
            type, desc, engine->effectSlotConfig[slotIndex][slot].params.data());
    }
    return VN_OK;
    });
}

VnResult Vn_ClearVoiceEffect(VnVoiceHandle handle, uint32_t slot) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallClearVoiceEffect)
        .U64(handle)
        .U32(slot);
    if (slot >= engine->config.fxSlotsPerVoice) {
        return VN_INVALID_ARG;
    }
    // A pending-start voice clears only its staged install, recycling the
    // instance logic-side; the slot's per-slot bypass target persists (it is
    // independent of the installed effect, matching the live/parked path). No
    // audio command is involved.
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        harken::PendingStartRecord::StagedEffect& staged = rec.effects[slot];
        if (staged.set) {
            if (rec.effectSeedsPrepared) {
                engine->effectParamTargets.
                    CancelPreparedInstalledEffectSeed(
                        &rec.preparedSeedTokens[slot]);
            }
            if (staged.ownsInstance) {
                engine->effectBank.Recycle(
                    harken::EffectInstanceRef{
                        staged.type, staged.poolIndex,
                        staged.poolGeneration});
            }
        }
        staged = harken::PendingStartRecord::StagedEffect{};
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        // Drop the captured effect for this slot so the return re-stages nothing
        // there. No pool instance is held by a parked voice, so none is recycled.
        harken::ParkRecord& rec = engine->parkRecords[resolved.ledgerSlot];
        for (std::size_t i = 0; i < rec.effects.size(); ++i) {
            if (rec.effects[i].slot == slot) {
                if (rec.returnEffectsPrepared) {
                    engine->effectParamTargets.
                        CancelPreparedInstalledEffectSeed(
                            &rec.returnSeedTokens[i]);
                    engine->effectBank.Recycle(
                        rec.returnEffectRefs[i]);
                    for (std::size_t j = i + 1;
                         j < rec.returnEffectCount; ++j) {
                        rec.returnSeedTokens[j - 1] =
                            rec.returnSeedTokens[j];
                        rec.returnEffectRefs[j - 1] =
                            rec.returnEffectRefs[j];
                    }
                    --rec.returnEffectCount;
                    rec.returnSeedTokens[rec.returnEffectCount] =
                        harken::EffectParamTargetStore::
                            PreparedSeedToken{};
                    rec.returnEffectRefs[rec.returnEffectCount] =
                        harken::EffectInstanceRef{};
                }
                rec.effects.erase(rec.effects.begin() +
                                  static_cast<std::ptrdiff_t>(i));
                break;
            }
        }
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    const std::uint32_t renderGeneration =
        static_cast<std::uint32_t>(render >> 32);
    if (engine->effectParamTargets.ForeignClaimInSlot(
            harken::EffectParamTargetStore::Scope::Voice,
            static_cast<std::uint64_t>(render), renderGeneration, slot)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // A direct command carrying no logic-side combine state, like Vn_Stop:
    // admission is gated up front and a refusal has no side effects.
    // The cleared instance is reclaimed via the retire path after the audio
    // side confirms the slot released it.
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeClearVoiceEffect;
    command.payload.clearVoiceEffect.handle = render;
    command.payload.clearVoiceEffect.slot = slot;
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    (void)engine->commands.TryPush(command); // space verified above
    const std::uint32_t slotIndex = static_cast<std::uint32_t>(render);
    if (slotIndex < engine->effectSlotTypes.size()) {
        engine->effectSlotTypes[slotIndex][slot] = harken::kEffectTypeNone;
        engine->voiceEffectInstanceRefs[slotIndex][slot] =
            harken::EffectInstanceRef{};
    }
    // Clear the params mirror alongside the type, but KEEP the slot's bypass:
    // the render settles a cleared slot to its bypass target and keeps it (an
    // empty slot behaves like a never-occupied one), so bypass persists here too.
    if (slotIndex < engine->effectSlotConfig.size()) {
        engine->effectSlotConfig[slotIndex][slot].params.fill(0.0f);
    }
    // Drop the effect-parameter binding store's records for this slot so a
    // cleared parameter's base can never leak to the slot's next occupant.
    engine->effectParamTargets.ClearSlot(
        harken::EffectParamTargetStore::Scope::Voice,
        static_cast<std::uint64_t>(render), renderGeneration, slot);
    return VN_OK;
    });
}

VnResult Vn_SetVoiceEffectParam(VnVoiceHandle handle, uint32_t slot,
                                uint32_t paramIndex, float value) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoiceEffectParam)
        .U64(handle)
        .U32(slot)
        .U32(paramIndex)
        .F32(value);
    // Type-independent checks precede the handle check (voice-setter shape).
    if (slot >= engine->config.fxSlotsPerVoice) {
        return VN_INVALID_ARG;
    }
    if (!std::isfinite(value)) {
        return VN_INVALID_ARG;
    }
    // A pending-start voice applies the parameter directly to its staged
    // instance state (already acquired and configured); it rides into the audio
    // thread with the instance at deferred start. The staged type fixes the
    // valid range, mirroring the live path.
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        harken::PendingStartRecord::StagedEffect& staged =
            rec.effects[slot];
        if (!staged.set) {
            return VN_INVALID_ARG; // no effect staged in this slot
        }
        const VnResult valid = harken::ValidateEffectParam(
            staged.type, paramIndex, value,
            engine->config.mixRate.SampleRate());
        if (valid != VN_OK) {
            return valid;
        }
        std::array<float, harken::kMaxEffectParamCount> prospective =
            staged.params;
        prospective[paramIndex] = value;
        if (staged.type == VN_EFFECT_THREE_BAND_TONE) {
            float params[harken::kToneParamCount] = {};
            for (std::uint32_t i = 0; i < harken::kToneParamCount; ++i) {
                params[i] = prospective[i];
            }
            harken::BiquadCoeffs coeffs;
            std::uint32_t tailFrames = 0;
            if (!harken::PrepareToneSection(
                    paramIndex, params, engine->config.mixRate.SampleRate(),
                    &coeffs,
                    &tailFrames) ||
                !harken::IsBiquadStable(coeffs)) {
                return VN_INVALID_ARG;
            }
        }
        if (rec.effectSeedsPrepared &&
            !engine->effectParamTargets.
                ReplacePreparedInstalledEffectSeed(
                    &rec.preparedSeedTokens[slot], staged.type,
                    prospective.data(),
                    harken::EffectParamCount(staged.type))) {
            return VN_DEVICE_ERROR;
        }
        void* state =
            engine->effectBank.StateFor(staged.type, staged.poolIndex);
        harken::InsertEffect fx = harken::BuildEffect(staged.type, state);
        if (fx.setParam != nullptr) {
            fx.setParam(state, paramIndex, value);
        }
        // Mirror into the staging record so a directly-parked deferred voice
        // reconstructs this parameter on return (paramIndex validated above).
        staged.params = prospective;
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        // Update the captured effect's param, validated against its type's range
        // (the slot must hold a captured effect, mirroring the live "no effect
        // installed" refusal).
        harken::ParkRecord& rec =
            engine->parkRecords[resolved.ledgerSlot];
        const std::size_t effectIndex =
            FindParkedEffectIndex(rec, slot);
        if (effectIndex == rec.effects.size()) {
            return VN_INVALID_ARG;
        }
        harken::CapturedEffect& cap = rec.effects[effectIndex];
        const VnResult valid = harken::ValidateEffectParam(
            cap.type, paramIndex, value,
            engine->config.mixRate.SampleRate());
        if (valid != VN_OK) {
            return valid;
        }
        std::array<float, harken::kMaxEffectParamCount> prospective =
            cap.params;
        prospective[paramIndex] = value;
        if (cap.type == VN_EFFECT_THREE_BAND_TONE) {
            float params[harken::kToneParamCount] = {};
            for (std::uint32_t i = 0; i < harken::kToneParamCount; ++i) {
                params[i] = prospective[i];
            }
            harken::BiquadCoeffs coeffs;
            std::uint32_t tailFrames = 0;
            if (!harken::PrepareToneSection(
                    paramIndex, params, engine->config.mixRate.SampleRate(),
                    &coeffs,
                    &tailFrames) ||
                !harken::IsBiquadStable(coeffs)) {
                return VN_INVALID_ARG;
            }
        }
        if (rec.returnEffectsPrepared &&
            !engine->effectParamTargets.
                ReplacePreparedInstalledEffectSeed(
                    &rec.returnSeedTokens[effectIndex], cap.type,
                    prospective.data(),
                    harken::EffectParamCount(cap.type))) {
            return VN_DEVICE_ERROR;
        }
        cap.params = prospective;
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    // The installed type at this slot fixes the parameter's valid range, so it
    // is looked up from the logic-side mirror, keyed by the render slot (an
    // empty slot has no type and no parameterizable effect).
    const std::uint32_t slotIndex = static_cast<std::uint32_t>(render);
    if (slotIndex >= engine->effectSlotTypes.size()) {
        return VN_INVALID_ARG;
    }
    const std::uint32_t type = engine->effectSlotTypes[slotIndex][slot];
    if (type == harken::kEffectTypeNone) {
        return VN_INVALID_ARG; // no effect installed to parameterize
    }
    const VnResult valid = harken::ValidateEffectParam(
        type, paramIndex, value, engine->config.mixRate.SampleRate());
    if (valid != VN_OK) {
        return valid;
    }
    harken::CommandRecord command{};
    if (!MakeEffectParamCommand(
            *engine, harken::EffectParamTargetStore::Scope::Voice,
            static_cast<std::uint64_t>(render), slot, paramIndex, value, type,
            &command)) {
        return VN_INVALID_ARG;
    }
    // Interpose: when a binding drives this parameter, the direct set retargets
    // the base and defers to the update's fold+flush (which emits the composed
    // value) — it must NOT also emit opcode 14 here, or the parameter would
    // double-emit. When unbound, the path below keeps the same single emit,
    // admission, and refusal behavior.
    if (engine->effectParamTargets.ForeignClaim(
            harken::EffectParamTargetStore::Scope::Voice,
            static_cast<std::uint64_t>(render),
            static_cast<std::uint32_t>(render >> 32), slot, paramIndex)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (engine->bindings.HasEffectParamBinding(
            harken::EffectParamTargetStore::Scope::Voice,
            static_cast<std::uint64_t>(render), slot, paramIndex, type)) {
        engine->effectParamTargets.NoteDirectBound(
            harken::EffectParamTargetStore::Scope::Voice,
            static_cast<std::uint64_t>(render), slot, paramIndex, value);
        if (slotIndex < engine->effectSlotConfig.size()) {
            engine->effectSlotConfig[slotIndex][slot].params[paramIndex] = value;
        }
        return VN_OK;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // Mirror the committed value for audibility-parking reconstruction, keyed by
    // the render slot (validated in range above).
    if (slotIndex < engine->effectSlotConfig.size()) {
        engine->effectSlotConfig[slotIndex][slot].params[paramIndex] = value;
    }
    // Record the direct value as this parameter's base in the binding store; a
    // binding attached later composes onto it. The command carries the base
    // value, so it is also the committed reference here.
    engine->effectParamTargets.NoteDirect(
        harken::EffectParamTargetStore::Scope::Voice,
        static_cast<std::uint64_t>(render), slot, paramIndex, value, value);
    (void)engine->commands.TryPush(command); // space verified above
    return VN_OK;
    });
}

VnResult Vn_ApplyBusTopology(const VnBusTopologyDesc* topology) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallApplyBusTopology)
        .BusTopologyDesc(topology);

    enum : std::uint32_t {
        kTopologyRefusalValidation = 1,
        kTopologyRefusalRevision = 2,
        kTopologyRefusalOwnership = 3,
        kTopologyRefusalCapacity = 4,
        kTopologyRefusalCycle = 5,
        kTopologyRefusalBackpressure = 6,
        kTopologyRefusalInternal = 7,
    };
    const auto refuse =
        [&](VnResult result, std::uint32_t category,
            VnBusId busId = {}, VnBusId relatedBusId = {}) {
            engine->lastTopologyRefusalResult = result;
            engine->lastTopologyRefusalCategory = category;
            engine->lastTopologyRefusalOwner =
                topology != nullptr ? topology->ownerId : 0;
            engine->lastTopologyRefusalBusId = busId;
            engine->lastTopologyRefusalRelatedBusId = relatedBusId;
            return result;
        };

    if (topology == nullptr ||
        topology->structSize != sizeof(VnBusTopologyDesc) ||
        topology->flags != 0 || topology->ownerId == 0 ||
        topology->revision == 0) {
        return refuse(VN_INVALID_ARG, kTopologyRefusalValidation);
    }
    if ((topology->busCount != 0 && topology->buses == nullptr) ||
        (topology->sendCount != 0 && topology->sends == nullptr) ||
        topology->busStructSize != sizeof(VnBusTopologyBus) ||
        topology->sendStructSize != sizeof(VnBusTopologySend)) {
        return refuse(VN_INVALID_ARG, kTopologyRefusalValidation);
    }
    if (topology->busCount == UINT32_MAX) return refuse(VN_INVALID_ARG, kTopologyRefusalValidation);

    struct CanonicalBus {
        VnBusId busId{};
        VnBusId parentId{};
    };
    struct CanonicalSend {
        VnBusId fromBusId{};
        VnBusId toBusId{};
        float levelDb = 0.0f;
        std::uint32_t rampMs = 0;
    };
    std::vector<CanonicalBus> desiredBuses;
    std::vector<CanonicalSend> desiredSends;
    desiredBuses.reserve(topology->busCount);
    desiredSends.reserve(topology->sendCount);
    for (std::uint32_t i = 0; i < topology->busCount; ++i) {
        const auto* row = reinterpret_cast<const VnBusTopologyBus*>(
            reinterpret_cast<const std::uint8_t*>(topology->buses) +
            static_cast<std::size_t>(i) * topology->busStructSize);
        if (row->structSize != topology->busStructSize || row->flags != 0 ||
            row->busId == VnObjectId{} || row->busId == VN_BUS_MASTER ||
            row->parentId == VnObjectId{} || row->parentId == row->busId) {
            return refuse(VN_INVALID_ARG, kTopologyRefusalValidation,
                          row->busId, row->parentId);
        }
        desiredBuses.push_back({row->busId, row->parentId});
    }
    for (std::uint32_t i = 0; i < topology->sendCount; ++i) {
        const auto* row = reinterpret_cast<const VnBusTopologySend*>(
            reinterpret_cast<const std::uint8_t*>(topology->sends) +
            static_cast<std::size_t>(i) * topology->sendStructSize);
        if (row->structSize != topology->sendStructSize ||
            row->reserved0 != 0 || row->fromBusId == VnObjectId{} ||
            row->toBusId == VnObjectId{} || row->fromBusId == row->toBusId ||
            !harken::TryVolumeGainFromDb(row->levelDb)) {
            return refuse(VN_INVALID_ARG, kTopologyRefusalValidation,
                          row->fromBusId, row->toBusId);
        }
        desiredSends.push_back(
            {row->fromBusId, row->toBusId,
             row->levelDb == 0.0f ? 0.0f : row->levelDb, row->rampMs});
    }
    std::sort(desiredBuses.begin(), desiredBuses.end(),
              [](const CanonicalBus& a, const CanonicalBus& b) {
                  return a.busId < b.busId;
              });
    std::sort(desiredSends.begin(), desiredSends.end(),
              [](const CanonicalSend& a, const CanonicalSend& b) {
                  return a.fromBusId < b.fromBusId ||
                         (a.fromBusId == b.fromBusId &&
                          a.toBusId < b.toBusId);
              });
    for (std::size_t i = 1; i < desiredBuses.size(); ++i) {
        if (desiredBuses[i - 1].busId == desiredBuses[i].busId) {
            return refuse(VN_INVALID_ARG, kTopologyRefusalValidation,
                          desiredBuses[i].busId);
        }
    }
    for (std::size_t i = 1; i < desiredSends.size(); ++i) {
        if (desiredSends[i - 1].fromBusId ==
                desiredSends[i].fromBusId &&
            desiredSends[i - 1].toBusId == desiredSends[i].toBusId) {
            return refuse(VN_INVALID_ARG, kTopologyRefusalValidation,
                          desiredSends[i].fromBusId,
                          desiredSends[i].toBusId);
        }
    }

    std::uint64_t digestLow = 1469598103934665603ull;
    std::uint64_t digestHigh = 1099511628211ull ^ 0x9e3779b97f4a7c15ull;
    const auto hashByte = [&](std::uint8_t value) {
        digestLow ^= value;
        digestLow *= 1099511628211ull;
        digestHigh ^= static_cast<std::uint64_t>(value) +
                      0x9e3779b97f4a7c15ull +
                      (digestHigh << 6) + (digestHigh >> 2);
        digestHigh *= 0x100000001b3ull;
    };
    const auto hashU64 = [&](std::uint64_t value) {
        for (std::uint32_t shift = 0; shift < 64; shift += 8) {
            hashByte(static_cast<std::uint8_t>(value >> shift));
        }
    };
    const auto hashObjectId = [&](VnObjectId id) {
        for (const auto byte : harken::ObjectIdBytes(id)) hashByte(byte);
    };
    hashU64(desiredBuses.size());
    for (const CanonicalBus& row : desiredBuses) {
        hashObjectId(row.busId);
        hashObjectId(row.parentId);
    }
    hashU64(desiredSends.size());
    for (const CanonicalSend& row : desiredSends) {
        std::uint32_t levelBits = 0;
        std::memcpy(&levelBits, &row.levelDb, sizeof(levelBits));
        hashObjectId(row.fromBusId);
        hashObjectId(row.toBusId);
        hashU64(levelBits);
        hashU64(row.rampMs);
    }

    const auto destinationReserved = [&](std::uint32_t destination) noexcept {
        for (std::size_t i = 0; i < engine->preparedOwnerClaims.size(); ++i) {
            if (engine->preparedOwnerClaims[i].inUse != 0 &&
                engine->preparedPreviewOwnerSlots[i] == destination) return true;
        }
        return false;
    };
    harken::BusTopologyOwnerRecord* ownerRecord = nullptr;
    harken::BusTopologyOwnerRecord* freeOwnerRecord = nullptr;
    for (std::uint32_t i = 0; i < engine->busTopologyOwners.size(); ++i) {
        auto& record = engine->busTopologyOwners[i];
        if (record.live && record.ownerId == topology->ownerId) {
            ownerRecord = &record;
            break;
        }
        if (!record.live && freeOwnerRecord == nullptr && !destinationReserved(i)) {
            freeOwnerRecord = &record;
        }
    }
    const std::uint64_t currentRevision =
        ownerRecord != nullptr ? ownerRecord->currentRevision : 0;
    const auto disposition = harken::ClassifyTopologyOwnerRevisionV1(ownerRecord,
        topology->baseRevision, topology->revision, digestLow, digestHigh);
    if (disposition == harken::TopologyOwnerRevisionDispositionV1::Retry) return VN_OK;
    if (disposition == harken::TopologyOwnerRevisionDispositionV1::Conflict)
        return refuse(VN_REVISION_CONFLICT, kTopologyRefusalRevision);
    if (ownerRecord == nullptr && freeOwnerRecord == nullptr) {
        const auto next = engine->busTopologyOwners.size();
        if (!engine->PrepareBusOwnerCapacity(next + 1))
            return refuse(VN_BACKPRESSURE, kTopologyRefusalCapacity);
        freeOwnerRecord = &engine->busTopologyOwners[next];
    }
    auto* ownerDestination = ownerRecord != nullptr ? ownerRecord : freeOwnerRecord;
    const auto ownerSlot = static_cast<std::uint32_t>(ownerDestination - engine->busTopologyOwners.data());
    if (destinationReserved(ownerSlot)) return refuse(VN_IN_USE, kTopologyRefusalOwnership);
    const auto expectedOwner = *ownerDestination;
    const auto expectedHolder = engine->previewMasterHolders[ownerSlot];
    if (expectedHolder.occupied && (expectedHolder.ownerId != topology->ownerId ||
        expectedHolder.revision != currentRevision)) return refuse(VN_IN_USE, kTopologyRefusalOwnership);
    const bool dropHolder = expectedHolder.occupied && desiredBuses.empty() && desiredSends.empty();
    const bool neutralMaster = dropHolder && harken::PreviewOwnsSoleMasterV1(*engine, topology->ownerId);
    if (neutralMaster && !harken::CanResetNeutralBusPropertiesV1(*engine, 0))
        return refuse(VN_IN_USE, kTopologyRefusalOwnership);

    std::uint64_t additions = 0;
    for (const auto& row : desiredBuses)
        if (engine->buses.FindIndex(row.busId) == harken::kInvalidBusIndex) ++additions;
    if (!engine->PrepareAdditionalBusDefinitions(additions))
        return refuse(VN_BACKPRESSURE, kTopologyRefusalCapacity);
    const std::uint32_t oldCount = engine->buses.BusCount();
    const std::uint32_t capacity = engine->BusCapacity();
    std::vector<VnBusId> busIds(capacity);
    std::vector<std::uint32_t> generations(capacity, 0);
    std::vector<std::uint32_t> parents(capacity, 0);
    std::vector<std::uint8_t> alive(capacity, 0);
    std::vector<std::uint8_t> removedOld(oldCount, 0);
    std::vector<std::uint8_t> newSlot(capacity, 0);
    std::vector<std::uint32_t> migrationTargets(capacity, 0);
    harken::BusSendTable candidateSends;
    std::vector<std::uint32_t> feederCount(capacity, 0);
    std::vector<std::uint32_t> emittedFeeders(capacity, 0);
    std::vector<std::uint8_t> emitted(capacity, 0);

    for (std::uint32_t i = 0; i < oldCount; ++i) {
        generations[i] = engine->buses.GenerationAt(i);
        parents[i] = engine->buses.ParentOf(i);
        if (engine->buses.AliveAt(i)) {
            alive[i] = 1;
            busIds[i] = engine->buses.IdAt(i);
        }
    }
    const auto desiredBusById = [&](VnBusId id) {
        return std::lower_bound(
            desiredBuses.begin(), desiredBuses.end(), id,
            [](const CanonicalBus& row, VnBusId value) {
                return row.busId < value;
            });
    };
    for (std::uint32_t i = 1; i < oldCount; ++i) {
        if (!engine->buses.AliveAt(i) ||
            engine->busTopologyOwnerIds[i] != topology->ownerId) {
            continue;
        }
        const auto found = desiredBusById(engine->buses.IdAt(i));
        if (found == desiredBuses.end() ||
            found->busId != engine->buses.IdAt(i)) {
            removedOld[i] = 1;
            alive[i] = 0;
            busIds[i] = {};
        }
    }

    std::uint32_t candidateCount = oldCount;
    const auto findCandidateBus = [&](VnBusId id) {
        if (id == VN_BUS_MASTER) {
            return 0u;
        }
        for (std::uint32_t i = 1; i < candidateCount; ++i) {
            if (alive[i] != 0 && busIds[i] == id) {
                return i;
            }
        }
        return harken::kInvalidBusIndex;
    };
    for (const CanonicalBus& row : desiredBuses) {
        const std::uint32_t liveIndex = engine->buses.FindIndex(row.busId);
        if (liveIndex != harken::kInvalidBusIndex) {
            if (engine->busOwnerCookies[liveIndex] != 0 ||
                engine->busTopologyOwnerIds[liveIndex] !=
                    topology->ownerId) {
                return refuse(VN_IN_USE, kTopologyRefusalOwnership,
                              row.busId);
            }
            continue;
        }
        std::uint32_t slot = harken::kInvalidBusIndex;
        for (std::uint32_t i = 1; i < capacity; ++i) {
            if (alive[i] != 0) {
                continue;
            }
            const std::uint32_t next =
                i < oldCount ? engine->buses.NextGenerationForSlot(i) : 1u;
            if (next != 0) {
                slot = i;
                generations[i] = next;
                break;
            }
        }
        if (slot == harken::kInvalidBusIndex) {
            return refuse(VN_NO_BUS, kTopologyRefusalCapacity, row.busId);
        }
        alive[slot] = 1;
        busIds[slot] = row.busId;
        newSlot[slot] = 1;
        if (slot >= candidateCount) {
            candidateCount = slot + 1;
        }
    }
    for (const CanonicalBus& row : desiredBuses) {
        const std::uint32_t bus = findCandidateBus(row.busId);
        const std::uint32_t parent = findCandidateBus(row.parentId);
        if (parent == harken::kInvalidBusIndex) {
            return refuse(VN_UNKNOWN_ID, kTopologyRefusalValidation,
                          row.busId, row.parentId);
        }
        if (bus == harken::kInvalidBusIndex || bus == parent) {
            return refuse(VN_INVALID_ARG, kTopologyRefusalValidation,
                          row.busId, row.parentId);
        }
        parents[bus] = parent;
    }
    for (std::uint32_t i = 1; i < oldCount; ++i) {
        if (!engine->buses.AliveAt(i) || removedOld[i] != 0) {
            continue;
        }
        const std::uint32_t parent = engine->buses.ParentOf(i);
        if (parent >= candidateCount || alive[parent] == 0 ||
            (parent < oldCount &&
             generations[parent] != engine->buses.GenerationAt(parent))) {
            if (engine->busTopologyOwnerIds[i] != topology->ownerId) {
                return refuse(VN_IN_USE, kTopologyRefusalOwnership,
                              engine->buses.IdAt(i),
                              engine->buses.IdAt(parent));
            }
        }
    }

    for (const auto& edge : engine->busSends.Records()) {
        const auto from = edge.source, target = edge.target;
        const bool owned = edge.ownerCookie == 0 && edge.topologyOwnerId == topology->ownerId;
        const bool endpointRemoved = from >= candidateCount || target >= candidateCount ||
            alive[from] == 0 || alive[target] == 0 ||
            generations[from] != engine->buses.GenerationAt(from) ||
            generations[target] != engine->buses.GenerationAt(target);
        if (!owned && endpointRemoved)
            return refuse(VN_IN_USE, kTopologyRefusalOwnership,
                engine->buses.IdAt(from), engine->buses.IdAt(target));
        if (!owned) candidateSends.Add(edge);
    }

    const auto desiredSendByIds =
        [&](VnBusId from, VnBusId to) {
            return std::lower_bound(
                desiredSends.begin(), desiredSends.end(),
                std::pair<VnBusId, VnBusId>{from, to},
                [](const CanonicalSend& row,
                   const std::pair<VnBusId, VnBusId>& value) {
                    return row.fromBusId < value.first ||
                           (row.fromBusId == value.first &&
                            row.toBusId < value.second);
                });
        };
    for (int retainedPass = 1; retainedPass >= 0; --retainedPass) {
    for (const CanonicalSend& row : desiredSends) {
        const std::uint32_t from = findCandidateBus(row.fromBusId);
        const std::uint32_t to = findCandidateBus(row.toBusId);
        if (from == harken::kInvalidBusIndex ||
            to == harken::kInvalidBusIndex) {
            return refuse(VN_UNKNOWN_ID, kTopologyRefusalValidation,
                          row.fromBusId, row.toBusId);
        }
        const auto oldFrom = engine->buses.FindIndex(row.fromBusId);
        const auto oldTo = engine->buses.FindIndex(row.toBusId);
        const auto* prior = engine->busSends.Find(oldFrom, oldTo);
        if (prior != nullptr && (prior->ownerCookie != 0 || prior->topologyOwnerId != topology->ownerId))
            return refuse(VN_IN_USE, kTopologyRefusalOwnership, row.fromBusId, row.toBusId);
        const bool retained = prior != nullptr && oldFrom == from && oldTo == to &&
            generations[from] == engine->buses.GenerationAt(from) &&
            generations[to] == engine->buses.GenerationAt(to);
        if (retained != (retainedPass != 0)) continue;
        harken::BusSendRecord edge;
        if (retained) edge = *prior;
        edge.source = from;
        edge.target = to;
        edge.topologyOwnerId = topology->ownerId;
        edge.generation = retained ? prior->generation : engine->NewBusSendGeneration();
        edge.applyLevel = !retained || std::memcmp(&prior->levelDb, &row.levelDb, sizeof(float)) != 0;
        edge.rampMs = retained && edge.applyLevel ? row.rampMs : 0;
        edge.levelDb = row.levelDb;
        edge.preparedGain = row.levelDb == 0 ? 1.0f : std::pow(10.0f, row.levelDb / 20.0f);
        candidateSends.Add(edge);
    }
    }

    for (std::uint32_t i = 0; i < oldCount; ++i) {
        if (!engine->buses.AliveAt(i)) {
            migrationTargets[i] = 0;
            continue;
        }
        const bool identityRetained =
            i < candidateCount && alive[i] != 0 &&
            generations[i] == engine->buses.GenerationAt(i);
        if (identityRetained) {
            migrationTargets[i] = i;
            continue;
        }
        std::uint32_t cursor = engine->buses.ParentOf(i);
        while (cursor != 0 &&
               (cursor >= candidateCount || alive[cursor] == 0 ||
                generations[cursor] !=
                    engine->buses.GenerationAt(cursor))) {
            cursor = engine->buses.ParentOf(cursor);
        }
        migrationTargets[i] = cursor;
    }
    for (std::uint32_t i = oldCount; i < candidateCount; ++i) {
        migrationTargets[i] = i;
    }

    struct BindingDetach {
        harken::BindingId bindingId{};
        std::uint32_t scopeKind = 0;
        VnObjectId objectId{};
    };
    std::vector<BindingDetach> detaches;
    detaches.reserve(engine->bindings.AttachmentCapacity());
    bool foreignDependency = false;
    engine->bindings.ForEachAttachment(
        [&](const harken::BindingTable::Attachment& attachment,
            const harken::BindingTable::Definition& definition) {
            if ((attachment.scopeKind != harken::kTargetScopeBus &&
                 attachment.scopeKind !=
                     VN_TARGET_SCOPE_BUS_EFFECT_PARAM) ||
                attachment.busIndex >= oldCount ||
                removedOld[attachment.busIndex] == 0) {
                return;
            }
            if (definition.ownerCookie != 0) {
                foreignDependency = true;
                return;
            }
            detaches.push_back({attachment.bindingId,
                                attachment.scopeKind,
                                attachment.objectId});
        });
    if (foreignDependency) {
        return refuse(VN_IN_USE, kTopologyRefusalOwnership);
    }
    for (std::uint32_t i = 1; i < oldCount; ++i) {
        if (removedOld[i] == 0) {
            continue;
        }
        if (engine->busEffects.HasOwner(i))
            return refuse(VN_IN_USE, kTopologyRefusalOwnership, engine->buses.IdAt(i));
    }
    std::vector<std::uint32_t> routeRemovals;
    std::vector<harken::DynamicRouteDefinition> expectedRouteRemovals;
    engine->dynamicRoutes.ForEachDefinition(
        [&](const harken::DynamicRouteDefinition& route) {
            const bool touches =
                (route.targetBusIndex < oldCount &&
                 removedOld[route.targetBusIndex] != 0) ||
                (route.sourceKind == VN_DYNAMIC_SOURCE_BUS &&
                 route.sourceIndex < oldCount &&
                 removedOld[route.sourceIndex] != 0);
            if (!touches) {
                return;
            }
            if (route.ownerKind == VN_DYNAMIC_ROUTE_OWNER_PACK ||
                route.ownerCookie != 0) {
                foreignDependency = true;
            } else {
                routeRemovals.push_back(route.tableIndex);
                expectedRouteRemovals.push_back(route);
            }
        });
    if (foreignDependency) {
        return refuse(VN_IN_USE, kTopologyRefusalOwnership);
    }
    for (const harken::PackPendingRevision& revision :
         engine->logicPacks.pending) {
        for (VnBusId id : revision.prospectiveBusIds) {
            const std::uint32_t bus = engine->buses.FindIndex(id);
            if (bus < oldCount && removedOld[bus] != 0) {
                foreignDependency = true;
            }
        }
    }
    if (foreignDependency) {
        return refuse(VN_IN_USE, kTopologyRefusalOwnership);
    }

    std::vector<harken::BindingTable::PreparedAttachmentToken> preparedDetaches(detaches.size());
    for (std::size_t i = 0; i < detaches.size(); ++i) {
        if (engine->bindings.PrepareDetach(detaches[i].bindingId, detaches[i].scopeKind,
            detaches[i].objectId, &preparedDetaches[i]) != VN_OK) {
            return refuse(VN_IN_USE, kTopologyRefusalOwnership);
        }
    }
    harken::TopologyPlanView routingCandidate{};
    routingCandidate.valid = true;
    routingCandidate.slotCount = candidateCount;
    routingCandidate.busIds = busIds.data();
    routingCandidate.generations = generations.data();
    routingCandidate.alive = alive.data();
    routingCandidate.migrationTargets = migrationTargets.data();
    harken::EnginePreparedRoutingMigrationV1 unpublishedRouting;
    if (!harken::PrepareUnpublishedTimelineRoutingV1(*engine, routingCandidate, unpublishedRouting))
        return refuse(VN_IN_USE, kTopologyRefusalOwnership);
    std::vector<harken::BusSlotRef> removedMeterRefs;
    removedMeterRefs.reserve(oldCount);
    for (std::uint32_t i = 1; i < oldCount; ++i)
        if (removedOld[i] != 0) removedMeterRefs.push_back({i, engine->buses.GenerationAt(i)});
    harken::MeterProbeSystem::PreparedBusRemovalV1 preparedMeterRemoval;
    const VnResult meterRemoval = engine->meterProbes.PrepareBusRemovalV1(*engine, removedMeterRefs, preparedMeterRemoval);
    if (meterRemoval != VN_OK) return refuse(meterRemoval,
        meterRemoval == VN_BACKPRESSURE ? kTopologyRefusalBackpressure : kTopologyRefusalOwnership);
    ProspectiveTopologyView prospective{};
    prospective.busCount = candidateCount;
    prospective.busIds = busIds.data();
    prospective.generations = generations.data();
    prospective.parents = parents.data();
    prospective.alive = alive.data();
    prospective.sends = &candidateSends;
    prospective.feederCount = feederCount.data();
    prospective.emittedFeeders = emittedFeeders.data();
    prospective.emitted = emitted.data();
    std::uint32_t orderCount = 0;
    if (!TopoSortBuses(
            *engine, harken::kInvalidBusIndex,
            harken::kInvalidBusIndex, nullptr,
            harken::kInvalidBusIndex, harken::kInvalidBusIndex,
            &orderCount, nullptr, false,
            harken::kInvalidBusIndex, 0xFFFFFFFFu, nullptr, 0,
            routeRemovals.empty() ? nullptr : routeRemovals.data(),
            static_cast<std::uint32_t>(routeRemovals.size()),
            nullptr, 0, nullptr, 0, &prospective)) {
        return refuse(VN_SEND_CYCLE, kTopologyRefusalCycle);
    }

    std::uint32_t newSoloActive = engine->busSoloActiveCount;
    for (std::uint32_t i = 1; i < oldCount; ++i) {
        if (removedOld[i] != 0 && engine->busSoloed[i] != 0 &&
            newSoloActive != 0) {
            --newSoloActive;
        }
    }
    const auto audibleAfter = [&](std::uint32_t bus) {
        if (engine->busMuted[bus] != 0) {
            return false;
        }
        if (newSoloActive == 0) {
            return true;
        }
        for (std::uint32_t cursor = bus;;) {
            if (cursor < oldCount && alive[cursor] != 0 &&
                engine->busSoloed[cursor] != 0) {
                return true;
            }
            const std::uint32_t parent = parents[cursor];
            if (parent == cursor) {
                break;
            }
            cursor = parent;
        }
        for (std::uint32_t solo = 1; solo < candidateCount; ++solo) {
            if (alive[solo] == 0 || solo >= oldCount ||
                engine->busSoloed[solo] == 0) {
                continue;
            }
            for (std::uint32_t cursor = solo; cursor != 0;) {
                cursor = parents[cursor];
                if (cursor == bus) {
                    return true;
                }
            }
        }
        return false;
    };

    for (std::uint32_t i = 0; i < candidateCount; ++i) {
        const bool sameGeneration =
            i < oldCount && alive[i] != 0 && engine->buses.AliveAt(i) &&
            generations[i] == engine->buses.GenerationAt(i);
        if (sameGeneration &&
            audibleAfter(i) != BusEffectivelyAudible(*engine, i) &&
            BusVolumeClaimed(*engine, i)) {
            engine->commands.NoteBackpressure();
            return refuse(VN_BACKPRESSURE, kTopologyRefusalBackpressure,
                          engine->buses.IdAt(i));
        }
    }

    engine->topologyPlans.DrainRetire();
    const std::uint32_t planIndex = engine->topologyPlans.AcquireSparse(engine->busSendActive + 1);
    if (planIndex == harken::kInvalidTopologyPlanIndex) {
        ++engine->topologyRefusedCount;
        return refuse(VN_BACKPRESSURE, kTopologyRefusalBackpressure);
    }
    harken::ClearPairedInstallAckIdentity(*engine, planIndex);
    std::uint32_t dynamicPlanIndex =
        harken::kInvalidDynamicRoutePlanIndex;
    if (!routeRemovals.empty()) {
        engine->dynamicRoutes.DrainAudioMessages();
        dynamicPlanIndex = engine->dynamicRoutes.AcquirePlan();
        if (dynamicPlanIndex ==
            harken::kInvalidDynamicRoutePlanIndex) {
            engine->topologyPlans.Recycle(planIndex);
            return refuse(VN_BACKPRESSURE,
                          kTopologyRefusalBackpressure);
        }
        if (!engine->dynamicRoutes.BuildPlanWithoutBusSet(
                dynamicPlanIndex, removedOld.data(), oldCount)) {
            engine->topologyPlans.Recycle(planIndex);
            return refuse(VN_BACKPRESSURE,
                          kTopologyRefusalBackpressure);
        }
    }
    try {
        FillPlan(
            *engine, planIndex, nullptr, false,
            harken::kInvalidBusIndex, 0xFFFFFFFFu, nullptr, 0,
            routeRemovals.empty() ? nullptr : routeRemovals.data(),
            static_cast<std::uint32_t>(routeRemovals.size()), nullptr,
            nullptr, nullptr, 0, nullptr, 0, &prospective);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        if (dynamicPlanIndex != harken::kInvalidDynamicRoutePlanIndex)
            engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
        engine->topologyPlans.Recycle(planIndex);
        return refuse(VN_DEVICE_ERROR, kTopologyRefusalBackpressure);
    }
    std::uint32_t* migrationPlan =
        engine->topologyPlans.MigrationTargetsData(planIndex);
    float* busVolumePlan =
        engine->topologyPlans.PreparedBusVolumeDbData(planIndex);
    std::uint32_t* busVolumeRampPlan =
        engine->topologyPlans.PreparedBusVolumeRampMsData(planIndex);
    std::uint8_t* busVolumeApplyPlan =
        engine->topologyPlans.BusVolumeApplyData(planIndex);
    std::uint32_t* outputLayouts =
        engine->topologyPlans.OutputLayoutData(planIndex);
    for (std::uint32_t i = 0; i < candidateCount; ++i) {
        migrationPlan[i] = migrationTargets[i];
        if (newSlot[i] != 0) {
            outputLayouts[i] = engine->config.mixChannelLayout;
            engine->topologyPlans.SetCustomDownmix(planIndex, i, {});
        }
        if (alive[i] == 0) {
            continue;
        }
        const bool after = audibleAfter(i);
        const bool before =
            i < oldCount && engine->buses.AliveAt(i) &&
                    generations[i] == engine->buses.GenerationAt(i)
                ? BusEffectivelyAudible(*engine, i)
                : true;
        if (after != before) {
            busVolumeApplyPlan[i] = harken::kApplyBusVolume;
            busVolumePlan[i] =
                after
                    ? engine->busTargets.Reduce(
                          i, harken::kBusTargetBusVolume)
                    : kBusMuteFloorDb;
            busVolumeRampPlan[i] = 0;
        }
    }
    if (neutralMaster) {
        busVolumeApplyPlan[0] = harken::kApplyBusNeutralProperties |
            harken::kApplyBusVolume | harken::kApplyBusOutputVolume;
        busVolumePlan[0] = 0.0f;
        busVolumeRampPlan[0] = 0;
        engine->topologyPlans.PreparedBusOutputVolumeDbData(planIndex)[0] = 0.0f;
        outputLayouts[0] = engine->config.deviceChannelLayout;
        engine->topologyPlans.SetCustomDownmix(planIndex, 0, {});
    }
    harken::CommandQueue::BatchReservation reservation{};
    if (!AdmitSingleCommand(*engine) ||
        !engine->commands.ReserveBatch(1, &reservation)) {
        engine->commands.NoteBackpressure();
        if (dynamicPlanIndex !=
            harken::kInvalidDynamicRoutePlanIndex) {
            engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
        }
        engine->topologyPlans.Recycle(planIndex);
        ++engine->topologyRefusedCount;
        return refuse(VN_BACKPRESSURE,
                      kTopologyRefusalBackpressure);
    }
    if (engine->acceptedBusTopologyRevision ==
        (std::numeric_limits<std::uint64_t>::max)()) {
        engine->commands.CancelReservedBatch(&reservation);
        if (dynamicPlanIndex !=
            harken::kInvalidDynamicRoutePlanIndex) {
            engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
        }
        engine->topologyPlans.Recycle(planIndex);
        return refuse(VN_DEVICE_ERROR, kTopologyRefusalInternal);
    }
    const std::uint64_t acceptedRevision =
        engine->acceptedBusTopologyRevision + 1;
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetBusTopologyPlan;
    command.payload.setBusTopologyPlan.planIndex = planIndex;
    command.payload.setBusTopologyPlan.dynamicRoutePlanIndex =
        dynamicPlanIndex;
    command.payload.setBusTopologyPlan.connectFrom =
        harken::kInvalidBusIndex;
    command.payload.setBusTopologyPlan.connectTo =
        harken::kInvalidBusIndex;
    command.payload.setBusTopologyPlan.acceptedGraphRevision =
        acceptedRevision;
    command.payload.setBusTopologyPlan.batchCommandCount = 1;

    const auto& holderNow = engine->previewMasterHolders[ownerSlot];
    bool snapshotsValid = harken::CanCommitUnpublishedTimelineRoutingV1(*engine, routingCandidate, unpublishedRouting) &&
        engine->meterProbes.CanCommitBusRemovalV1(*engine, preparedMeterRemoval) &&
        !destinationReserved(ownerSlot) && ownerDestination->live == expectedOwner.live &&
        ownerDestination->ownerId == expectedOwner.ownerId &&
        ownerDestination->currentRevision == expectedOwner.currentRevision &&
        ownerDestination->predecessorRevision == expectedOwner.predecessorRevision &&
        ownerDestination->digestLow == expectedOwner.digestLow && ownerDestination->digestHigh == expectedOwner.digestHigh &&
        holderNow.occupied == expectedHolder.occupied && holderNow.ownerId == expectedHolder.ownerId &&
        holderNow.revision == expectedHolder.revision && holderNow.fingerprint == expectedHolder.fingerprint &&
        (!neutralMaster || (harken::PreviewOwnsSoleMasterV1(*engine, topology->ownerId) &&
            harken::CanResetNeutralBusPropertiesV1(*engine, 0)));
    for (std::uint32_t i = 1; i < oldCount; ++i) {
        if (removedOld[i] != 0 && newSlot[i] == 0)
            snapshotsValid &= harken::CanRetireTopologyBusV1(*engine, {i, generations[i]}, acceptedRevision);
    }
    for (const auto& detach : preparedDetaches)
        snapshotsValid &= engine->bindings.CanCommitPreparedAttachment(detach);
    for (const auto& route : expectedRouteRemovals)
        snapshotsValid &= engine->dynamicRoutes.MatchesDefinition(route);
    const bool volumesValid = harken::ValidateTopologyPlanVolumesV1(engine->topologyPlans.View(planIndex));
    if (!snapshotsValid || !volumesValid) {
        engine->commands.CancelReservedBatch(&reservation);
        if (dynamicPlanIndex != harken::kInvalidDynamicRoutePlanIndex)
            engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
        engine->topologyPlans.Recycle(planIndex);
        return refuse(volumesValid ? VN_IN_USE : VN_INVALID_ARG,
            volumesValid ? kTopologyRefusalOwnership : kTopologyRefusalValidation);
    }
    harken::CommandQueue::PreparedBatchProof proof;
    std::size_t retirements = 0;
    for (std::uint32_t i = 1; i < oldCount; ++i)
        retirements += removedOld[i] != 0 && newSlot[i] == 0;
    if (!engine->PrepareBusRetirements(retirements) ||
        !harken::PrepareTopologyActivity(*engine, engine->topologyPlans.View(planIndex),
            reservation, {&command, 1}, proof)) {
        engine->commands.CancelReservedBatch(&reservation);
        if (dynamicPlanIndex != harken::kInvalidDynamicRoutePlanIndex)
            engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
        engine->topologyPlans.Recycle(planIndex);
        return refuse(VN_BACKPRESSURE, kTopologyRefusalBackpressure);
    }
    for (std::uint32_t i = 1; i < oldCount; ++i) {
        if (removedOld[i] != 0 && newSlot[i] == 0)
            harken::CommitRetireTopologyBusV1(*engine, {i, generations[i]}, acceptedRevision);
    }
    harken::CommitUnpublishedTimelineRoutingV1(*engine, unpublishedRouting);
    if (neutralMaster) harken::ResetNeutralBusPropertiesV1(*engine, 0);
    const auto bindingTargetsBefore = harken::BusPublicationUnionCount(*engine);
    for (auto& detach : preparedDetaches)
        engine->bindings.CommitPreparedAttachment(&detach, nullptr);
    engine->propertyPublisher.ShrinkWorstCase(bindingTargetsBefore - harken::BusPublicationUnionCount(*engine));
    engine->meterProbes.CommitBusRemovalV1(*engine, preparedMeterRemoval);
    for (std::uint32_t i = 1; i < oldCount; ++i) {
        if (removedOld[i] == 0) {
            continue;
        }
        if (newSlot[i] == 0) {
            harken::ClearRetiredBusPropertiesV1(*engine, {i, generations[i]});
        } else {
            ResetBusLogicSlot(*engine, i, engine->buses.GenerationAt(i), 0);
            engine->buses.MarkLogicDead(i);
        }
    }
    for (std::uint32_t i = 1; i < candidateCount; ++i) {
        if (alive[i] == 0) {
            continue;
        }
        if (newSlot[i] != 0) {
            ResetBusLogicSlot(*engine, i,
                              engine->buses.GenerationAt(i), generations[i]);
            engine->buses.CommitLogicSlot(
                i, busIds[i], parents[i], generations[i]);
        } else {
            engine->buses.SetLogicParent(i, parents[i]);
        }
        engine->busTopologyOwnerIds[i] =
            desiredBusById(busIds[i]) != desiredBuses.end() &&
                    desiredBusById(busIds[i])->busId == busIds[i]
                ? topology->ownerId
                : engine->busTopologyOwnerIds[i];
    }
    candidateSends.ClearActions();
    engine->busSends.Swap(candidateSends);
    engine->busSendActive = engine->busSends.Count();
    UpdateSendHighWater(*engine);
    harken::CommitMigratedLogicVoiceMirrorsV1(*engine, migrationTargets.data(), generations.data(),
        alive.data(), candidateCount);
    engine->busSoloActiveCount = newSoloActive;
    if (!routeRemovals.empty()) {
        engine->dynamicRoutes.CommitClearBusSet(
            removedOld.data(), oldCount);
    }
    auto& committedHolder = engine->previewMasterHolders[ownerSlot];
    if (dropHolder) committedHolder = {};
    else if (committedHolder.occupied) committedHolder.revision = topology->revision;
    harken::BusTopologyOwnerRecord* committedOwner = ownerDestination;
    committedOwner->live = true;
    committedOwner->ownerId = topology->ownerId;
    committedOwner->predecessorRevision = currentRevision;
    committedOwner->currentRevision = topology->revision;
    committedOwner->digestLow = digestLow;
    committedOwner->digestHigh = digestHigh;
    engine->acceptedBusTopologyRevision = acceptedRevision;
    ++engine->topologyPlanCount;
    harken::ClearPairedInstallAckIdentity(*engine, planIndex);
    harken::ClearCurrentWorldBusAdmissionV1(*engine);
    const auto published = engine->commands.ConsumePreparedBatch(std::move(proof));
    assert(published.Count() == 1);
    (void)published;
    engine->NoteBusSettingCommand(command);
    return VN_OK;

    } catch (const std::bad_alloc& failure) {
        harken::detail::RecordLogicAllocFailure(failure, harken::detail::LogicAllocSite::ApiEntry);
        harken::Engine* engine = harken::detail::g_engine;
        if (engine != nullptr) {
            engine->lastTopologyRefusalResult = VN_DEVICE_ERROR;
            engine->lastTopologyRefusalCategory = 7;
            engine->lastTopologyRefusalOwner =
                topology != nullptr ? topology->ownerId : 0;
        }
        return VN_DEVICE_ERROR;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return VN_DEVICE_ERROR;
    }    });
}

VnResult Vn_CreateBus(VnBusId busId, VnBusId parentId) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallCreateBus).ObjectId(busId).ObjectId(parentId);
    // Read-only preflight so the existing create refusals fire independent of
    // queue state and a refused create mutates nothing. These mirror
    // BusTree::CreateBus's checks exactly.
    if (busId == VnObjectId{}) {
        return VN_INVALID_ARG;
    }
    if (engine->buses.FindIndex(busId) != harken::kInvalidBusIndex) {
        return VN_IN_USE;
    }
    if (engine->buses.FindIndex(parentId) == harken::kInvalidBusIndex) {
        return VN_UNKNOWN_ID;
    }
    if (!engine->PrepareAdditionalBusDefinitions(1)) return VN_BACKPRESSURE;
    // A create is a structural change: it publishes a topology plan. Secure the
    // plan slot + command admission BEFORE mutating the tree so a resource
    // shortage refuses with zero side effects.
    const std::uint32_t planIndex = ReserveTopologyChange(*engine);
    if (planIndex == harken::kInvalidTopologyPlanIndex) {
        return VN_BACKPRESSURE;
    }
    PreparedTopologyPublication publication(*engine, planIndex);
    std::uint32_t newBusIndex = 1;
    while (newBusIndex < engine->buses.BusCount() &&
        (engine->buses.AliveAt(newBusIndex) || engine->buses.NextGenerationForSlot(newBusIndex) == 0)) ++newBusIndex;
    const auto generation = engine->buses.NextGenerationForSlot(newBusIndex);
    if (generation == 0) return VN_NO_BUS;
    const auto count = std::max(engine->buses.BusCount(), newBusIndex + 1);
    std::vector<VnBusId> ids(count);
    std::vector<std::uint32_t> parents(count), generations(count);
    std::vector<std::uint8_t> alive(count);
    for (std::uint32_t i = 0; i < engine->buses.BusCount(); ++i) {
        ids[i] = engine->buses.IdAt(i);
        parents[i] = engine->buses.ParentOf(i);
        generations[i] = engine->buses.GenerationAt(i);
        alive[i] = engine->buses.AliveAt(i);
    }
    ids[newBusIndex] = busId;
    parents[newBusIndex] = engine->buses.FindIndex(parentId);
    generations[newBusIndex] = generation;
    alive[newBusIndex] = 1;
    ProspectiveTopologyView prospective{};
    prospective.busCount = count;
    prospective.busIds = ids.data();
    prospective.parents = parents.data();
    prospective.generations = generations.data();
    prospective.alive = alive.data();
    prospective.sends = &engine->busSends;
    harken::FillLiveOrPreparedPlan(*engine, engine->topologyPlans, planIndex, &prospective);
    engine->topologyPlans.OutputLayoutData(planIndex)[newBusIndex] = engine->config.mixChannelLayout;
    engine->topologyPlans.SetCustomDownmix(planIndex, newBusIndex, {});
    if (!publication.Prepare()) return VN_BACKPRESSURE;
    engine->buses.CommitLogicSlot(newBusIndex, busId, parents[newBusIndex], generation);
    ResetBusLogicSlot(*engine, newBusIndex, 0, generation);

#if HARKEN_ENGINE_DEV
    {
        harken::MonitorBusFacts facts{};
        facts.mute01 = engine->busMuted[newBusIndex];
        facts.solo01 = engine->busSoloed[newBusIndex];
        facts.routeBusId = parentId;
        harken::ObserveMonitorBus(newBusIndex + 1u, engine->buses.GenerationAt(newBusIndex), busId,
                          facts);
    }
#endif
    publication.Publish();
    return VN_OK;
    });
}

VnResult Vn_ReparentBus(VnBusId busId, VnBusId newParentId) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallReparentBus)
        .ObjectId(busId)
        .ObjectId(newParentId);
    // Read-only preflight refusals, checked before any resource or mutation.
    const std::uint32_t busIndex = engine->buses.FindIndex(busId);
    if (busIndex == harken::kInvalidBusIndex) {
        return VN_UNKNOWN_ID;
    }
    if (busIndex == 0) {
        return VN_INVALID_ARG; // the master is the fixed root
    }
    if (engine->busOwnerCookies[busIndex] != 0 ||
        engine->busTopologyOwnerIds[busIndex] != 0) {
        return VN_IN_USE;
    }
    try {
    const std::uint32_t parentIndex = engine->buses.FindIndex(newParentId);
    if (parentIndex == harken::kInvalidBusIndex) {
        return VN_UNKNOWN_ID;
    }
    if (parentIndex == busIndex) {
        return VN_INVALID_ARG; // a bus cannot parent itself
    }
    if (parentIndex == engine->buses.ParentOf(busIndex)) {
        // Already the tree parent: benign no-op, nothing republishes.
        return VN_OK;
    }
    // Cycle check over the combined tree+send graph with the prospective
    // parent (zero side effects on refusal): reparenting under the bus's own
    // subtree, or closing a loop through send edges, refuses here.
    if (!TopoSortBuses(*engine, harken::kInvalidBusIndex,
                       harken::kInvalidBusIndex, nullptr, busIndex,
                       parentIndex)) {
        return VN_SEND_CYCLE;
    }
    // Solo audibility rides tree paths, so a reparent can shift the audible
    // set: compute the flip set under the prospective parent (pure
    // preflight) and reserve its gain republishes together with the plan
    // swap, so the whole call admits or refuses atomically.
    std::vector<std::uint32_t> soloFlips;
    if (engine->busSoloActiveCount != 0) {
        const std::uint32_t count = engine->buses.BusCount();
        soloFlips.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            const bool before = BusEffectivelyAudible(*engine, i);
            const bool after =
                engine->busMuted[i] == 0 &&
                BusOnSoloPathWith(*engine, i, harken::kInvalidBusIndex, 0,
                                  busIndex, parentIndex);
            if (before != after) {
                soloFlips.push_back(i);
            }
        }
    }
    if (AnyBusVolumeClaimed(*engine, soloFlips)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const std::uint32_t planIndex = ReserveTopologyChange(
        *engine, static_cast<std::uint32_t>(soloFlips.size()));
    if (planIndex == harken::kInvalidTopologyPlanIndex) {
        return VN_BACKPRESSURE;
    }
    PreparedTopologyPublication publication(*engine, planIndex);
    FillPlan(*engine, planIndex);
    if (!TopoSortBuses(*engine, harken::kInvalidBusIndex, harken::kInvalidBusIndex,
            engine->topologyPlans.OrderData(planIndex), busIndex, parentIndex)) return VN_SEND_CYCLE;
    engine->topologyPlans.ParentsData(planIndex)[busIndex] = parentIndex;
    std::vector<harken::CommandRecord> volumes;
    volumes.reserve(soloFlips.size());
    for (const auto i : soloFlips) {
        harken::CommandRecord command{};
        command.opcode = harken::kOpcodeSetBusVolume;
        command.payload.setBusVolume.busIndex = i;
        const bool audible = engine->busMuted[i] == 0 &&
            BusOnSoloPathWith(*engine, i, harken::kInvalidBusIndex, 0, busIndex, parentIndex);
        command.payload.setBusVolume.volumeDb = audible
            ? engine->busTargets.Reduce(i, harken::kBusTargetBusVolume) : kBusMuteFloorDb;
        command.payload.setBusVolume.busGeneration = engine->buses.GenerationAt(i);
        volumes.push_back(command);
    }
    if (!publication.Prepare(volumes)) return VN_BACKPRESSURE;
    engine->buses.SetLogicParent(busIndex, parentIndex);
    publication.Publish();
    for (const auto& command : volumes) engine->NoteBusSettingCommand(command);
    // Tree edges are control-graph edges for the meter loop scan: rescan at
    // the next Vn_Update, exactly like a send connect/disconnect.
    return VN_OK;
    } catch (const std::bad_alloc& failure) {
        harken::detail::RecordLogicAllocFailure(failure, harken::detail::LogicAllocSite::ApiEntry);
        return VN_BACKPRESSURE;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return VN_DEVICE_ERROR;
    }
    });
}

VnResult Vn_DestroyBus(VnBusId busId) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallDestroyBus).ObjectId(busId);
    // Read-only preflight refusals. FindIndex skips tombstones, so an
    // already-destroyed id refuses as unknown.
    const std::uint32_t busIndex = engine->buses.FindIndex(busId);
    if (busIndex == harken::kInvalidBusIndex) {
        return VN_UNKNOWN_ID;
    }
    if (busIndex == 0) {
        return VN_INVALID_ARG; // the master is the fixed root
    }
    if (engine->busOwnerCookies[busIndex] != 0 ||
        engine->busTopologyOwnerIds[busIndex] != 0) {
        return VN_IN_USE;
    }
    try {
    // Cascade set: the bus plus every live descendant, walked through the
    // logic parent shadow (a reparent may have placed a descendant at any
    // dense index, so each live bus checks its own ancestor chain).
    const std::uint32_t count = engine->buses.BusCount();
    std::vector<std::uint8_t> dead(count, 0);
    dead[busIndex] = 1;
    for (std::uint32_t i = 1; i < count; ++i) {
        if (i == busIndex || !engine->buses.AliveAt(i)) {
            continue;
        }
        for (std::uint32_t cursor = i;;) {
            const std::uint32_t parent = engine->buses.ParentOf(cursor);
            if (parent == cursor) {
                break;
            }
            if (parent == busIndex || dead[parent] != 0) {
                dead[i] = 1;
                break;
            }
            cursor = parent;
        }
    }
    for (std::uint32_t i = 1; i < count; ++i) {
        if (dead[i] != 0 &&
            (engine->busOwnerCookies[i] != 0 ||
             engine->busTopologyOwnerIds[i] != 0)) {
            return VN_IN_USE;
        }
    }
    // Where the cascade's routed voices (and staged plays) migrate: the
    // destroyed subtree root's surviving parent — every dead bus's nearest
    // alive ancestor, because the cascade removes whole subtrees.
    const std::uint32_t migrateTarget = engine->buses.ParentOf(busIndex);
    // Solo audibility among the SURVIVORS can shift when soloed buses die
    // (survivor ancestor chains never pass through the cascade, so only the
    // solo flags change). Pure preflight: nothing has mutated yet.
    std::uint32_t newSoloActive = engine->busSoloActiveCount;
    for (std::uint32_t i = 0; i < count; ++i) {
        if (dead[i] != 0 && engine->busSoloed[i] != 0) {
            --newSoloActive;
        }
    }
    std::vector<std::uint32_t> soloFlips;
    std::vector<std::uint8_t> survivorAudible(count, 0);
    if (engine->busSoloActiveCount != 0) {
        const auto soloedAfter = [&](std::uint32_t i) -> bool {
            return dead[i] == 0 && engine->busSoloed[i] != 0;
        };
        const auto onSoloPathAfter = [&](std::uint32_t i) -> bool {
            for (std::uint32_t cursor = i;;) {
                if (soloedAfter(cursor)) {
                    return true;
                }
                const std::uint32_t parent = engine->buses.ParentOf(cursor);
                if (parent == cursor) {
                    break;
                }
                cursor = parent;
            }
            for (std::uint32_t s = 0; s < count; ++s) {
                if (!soloedAfter(s)) {
                    continue;
                }
                for (std::uint32_t up = s;;) {
                    const std::uint32_t parent = engine->buses.ParentOf(up);
                    if (parent == up) {
                        break;
                    }
                    up = parent;
                    if (up == i) {
                        return true;
                    }
                }
            }
            return false;
        };
        soloFlips.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            if (dead[i] != 0 || !engine->buses.AliveAt(i)) {
                continue;
            }
            const bool before = BusEffectivelyAudible(*engine, i);
            const bool after = engine->busMuted[i] == 0 &&
                               (newSoloActive == 0 || onSoloPathAfter(i));
            survivorAudible[i] = static_cast<std::uint8_t>(after);
            if (before != after) {
                soloFlips.push_back(i);
            }
        }
    }
    if (AnyBusVolumeClaimed(*engine, soloFlips)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // Collect binding detach work before reserving/publishing or touching any
    // send adjacency. This keeps VN_BACKPRESSURE a zero-side-effect refusal.
    struct BindingDetach {
        harken::BindingId bindingId{};
        std::uint32_t scopeKind = 0;
        VnObjectId objectId{};
    };
    std::vector<BindingDetach> detaches;
    try {
        harken::detail::CheckedGrow(
            detaches, engine->bindings.AttachmentCapacity(),
            harken::detail::LogicAllocSite::DestroyBusDetaches);
        detaches.reserve(engine->bindings.AttachmentCapacity());
        engine->bindings.ForEachBusAttachment(
            [&](const harken::BindingTable::Attachment& a,
                const harken::BindingTable::Definition&) {
                if (a.busIndex < count && dead[a.busIndex] != 0) {
                    detaches.push_back(
                        {a.bindingId, harken::kTargetScopeBus, a.objectId});
                }
            });
        // Effect-parameter bus attachments use packed locators whose target
        // ids overlap the built-in bus-target vocabulary. Keep this a separate
        // scope-3 sweep so the scope-1-only iterator and its consumers retain
        // their existing semantics.
        engine->bindings.ForEachAttachment(
            [&](const harken::BindingTable::Attachment& a,
                const harken::BindingTable::Definition&) {
                if (a.scopeKind == VN_TARGET_SCOPE_BUS_EFFECT_PARAM &&
                    a.busIndex < count && dead[a.busIndex] != 0) {
                    detaches.push_back({a.bindingId,
                                        VN_TARGET_SCOPE_BUS_EFFECT_PARAM,
                                        a.objectId});
                }
            });
    } catch (const std::bad_alloc& failure) {
        harken::detail::RecordLogicAllocFailure(failure, harken::detail::LogicAllocSite::ApiEntry);
        return VN_BACKPRESSURE;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return VN_DEVICE_ERROR;
    }
    const auto sourceRevision = engine->acceptedBusTopologyRevision;
    if (sourceRevision == UINT64_MAX) return VN_DEVICE_ERROR;
    const auto acceptedRevision = sourceRevision + 1;
    std::vector<VnBusId> busIds(count);
    std::vector<std::uint32_t> generations(count), parents(count), migrations(count);
    std::vector<std::uint8_t> alive(count), wasAlive(count);
    std::vector<std::uint32_t> feederCount(count), emittedFeeders(count);
    std::vector<std::uint8_t> emitted(count);
    std::vector<harken::BusSlotRef> removedRefs;
    removedRefs.reserve(count);
    const auto sourceCookies = engine->busOwnerCookies;
    const auto sourceOwners = engine->busTopologyOwnerIds;
    const auto sourceSends = engine->busSends;
    auto candidateSends = sourceSends;
    candidateSends.EraseIf([&](const auto& edge) {
        return dead[edge.source] != 0 || (edge.target < count && dead[edge.target] != 0);
    });
    for (const auto& edge : candidateSends.Records())
        if (!harken::TryVolumeGainFromDb(edge.levelDb)) return VN_INVALID_ARG;
    const auto sourceMuted = engine->busMuted;
    const auto sourceSoloed = engine->busSoloed;
    const auto sourceSoloActive = engine->busSoloActiveCount;
    for (std::uint32_t i = 0; i < count; ++i) {
        busIds[i] = engine->buses.IdAt(i);
        generations[i] = engine->buses.GenerationAt(i);
        parents[i] = engine->buses.ParentOf(i);
        wasAlive[i] = static_cast<std::uint8_t>(engine->buses.AliveAt(i));
        alive[i] = static_cast<std::uint8_t>(wasAlive[i] != 0 && dead[i] == 0);
        migrations[i] = dead[i] != 0 ? migrateTarget : i;
        if (dead[i] != 0) removedRefs.push_back({i, generations[i]});

    }
    std::vector<harken::BindingTable::PreparedAttachmentToken> preparedDetaches(detaches.size());
    for (std::size_t i = 0; i < detaches.size(); ++i) {
        const auto& detach = detaches[i];
        const auto status = engine->bindings.PrepareDetach(detach.bindingId, detach.scopeKind,
            detach.objectId, &preparedDetaches[i]);
        if (status != VN_OK) return status;
    }
    std::vector<std::uint32_t> routeRemovals;
    std::vector<harken::DynamicRouteDefinition> expectedRoutes;
    engine->dynamicRoutes.ForEachDefinition([&](const auto& route) {
        if ((route.targetBusIndex < count && dead[route.targetBusIndex] != 0) ||
            (route.sourceKind == VN_DYNAMIC_SOURCE_BUS && route.sourceIndex < count && dead[route.sourceIndex] != 0)) {
            routeRemovals.push_back(route.tableIndex);
            expectedRoutes.push_back(route);
        }
    });
    ProspectiveTopologyView prospective{};
    prospective.busCount = count;
    prospective.busIds = busIds.data();
    prospective.generations = generations.data();
    prospective.parents = parents.data();
    prospective.alive = alive.data();
    prospective.sends = &candidateSends;
    prospective.feederCount = feederCount.data();
    prospective.emittedFeeders = emittedFeeders.data();
    prospective.emitted = emitted.data();
    std::uint32_t orderCount = 0;
    if (!TopoSortBuses(*engine, harken::kInvalidBusIndex, harken::kInvalidBusIndex, nullptr,
        harken::kInvalidBusIndex, harken::kInvalidBusIndex, &orderCount, nullptr, false,
        harken::kInvalidBusIndex, UINT32_MAX, nullptr, 0, routeRemovals.data(),
        static_cast<std::uint32_t>(routeRemovals.size()), nullptr, 0, nullptr, 0, &prospective)) return VN_SEND_CYCLE;
    harken::TopologyPlanView routingCandidate{};
    routingCandidate.valid = true;
    routingCandidate.slotCount = count;
    routingCandidate.busIds = busIds.data();
    routingCandidate.generations = generations.data();
    routingCandidate.alive = alive.data();
    routingCandidate.migrationTargets = migrations.data();
    harken::EnginePreparedRoutingMigrationV1 unpublishedRouting;
    if (!harken::PrepareUnpublishedTimelineRoutingV1(*engine, routingCandidate, unpublishedRouting)) return VN_IN_USE;
    harken::MeterProbeSystem::PreparedBusRemovalV1 meterRemoval;
    const auto meterStatus = engine->meterProbes.PrepareBusRemovalV1(*engine, removedRefs, meterRemoval);
    if (meterStatus != VN_OK) return meterStatus;
    std::vector<harken::CommandRecord> commands(1 + soloFlips.size());
    for (std::size_t i = 0; i < soloFlips.size(); ++i) {
        const auto bus = soloFlips[i];
        auto& command = commands[i + 1];
        command.opcode = harken::kOpcodeSetBusVolume;
        command.payload.setBusVolume.busIndex = bus;
        command.payload.setBusVolume.busGeneration = generations[bus];
        command.payload.setBusVolume.volumeDb = survivorAudible[bus] != 0
            ? engine->busTargets.Reduce(bus, harken::kBusTargetBusVolume) : kBusMuteFloorDb;
        command.payload.setBusVolume.rampMs = 0;
        if (!harken::TryVolumeGainFromDb(command.payload.setBusVolume.volumeDb)) return VN_INVALID_ARG;
    }
    const auto commandCount = static_cast<std::uint32_t>(commands.size());
    if (!AdmitCommandBatch(*engine, commandCount)) {
        engine->commands.NoteBackpressure();
        ++engine->topologyRefusedCount;
        return VN_BACKPRESSURE;
    }
    engine->topologyPlans.DrainRetire();
    const auto planIndex = engine->topologyPlans.AcquireSparse(engine->busSendActive + 1);
    if (planIndex == harken::kInvalidTopologyPlanIndex) return VN_BACKPRESSURE;
    harken::ClearPairedInstallAckIdentity(*engine, planIndex);
    const bool clearDynamicRoutes = !routeRemovals.empty();
    auto dynamicPlanIndex = harken::kInvalidDynamicRoutePlanIndex;
    if (clearDynamicRoutes) {
        engine->dynamicRoutes.DrainAudioMessages();
        dynamicPlanIndex = engine->dynamicRoutes.AcquirePlan();
        if (dynamicPlanIndex == harken::kInvalidDynamicRoutePlanIndex) {
            engine->topologyPlans.Recycle(planIndex);
            return VN_BACKPRESSURE;
        }
        if (!engine->dynamicRoutes.BuildPlanWithoutBusSet(dynamicPlanIndex, dead.data(), count)) {
            engine->topologyPlans.Recycle(planIndex);
            return VN_BACKPRESSURE;
        }
    }
    const auto abandonPlans = [&]() noexcept {
        if (dynamicPlanIndex != harken::kInvalidDynamicRoutePlanIndex)
            engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
        engine->topologyPlans.Recycle(planIndex);
    };
    try {
        FillPlan(*engine, planIndex, nullptr, false, harken::kInvalidBusIndex, UINT32_MAX,
            nullptr, 0, routeRemovals.data(), static_cast<std::uint32_t>(routeRemovals.size()),
            nullptr, nullptr, nullptr, 0, nullptr, 0, &prospective);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        abandonPlans();
        throw;
    }
    std::copy(migrations.begin(), migrations.end(), engine->topologyPlans.MigrationTargetsData(planIndex));
    auto& topologyCommand = commands[0];
    topologyCommand.opcode = harken::kOpcodeSetBusTopologyPlan;
    topologyCommand.payload.setBusTopologyPlan.planIndex = planIndex;
    topologyCommand.payload.setBusTopologyPlan.dynamicRoutePlanIndex = dynamicPlanIndex;
    topologyCommand.payload.setBusTopologyPlan.connectFrom = harken::kInvalidBusIndex;
    topologyCommand.payload.setBusTopologyPlan.connectTo = harken::kInvalidBusIndex;
    topologyCommand.payload.setBusTopologyPlan.acceptedGraphRevision = acceptedRevision;
    topologyCommand.payload.setBusTopologyPlan.batchCommandCount = 1;
    harken::CommandQueue::BatchReservation reservation{};
    if (!engine->commands.ReserveBatch(commandCount, &reservation)) {
        engine->commands.NoteBackpressure();
        abandonPlans();
        return VN_BACKPRESSURE;
    }
    bool valid = engine->acceptedBusTopologyRevision == sourceRevision && engine->buses.BusCount() == count &&
        engine->busOwnerCookies == sourceCookies && engine->busTopologyOwnerIds == sourceOwners &&
        engine->busSends == sourceSends && engine->busMuted == sourceMuted &&
        engine->busSoloed == sourceSoloed && engine->busSoloActiveCount == sourceSoloActive &&
        !AnyBusVolumeClaimed(*engine, soloFlips) &&
        engine->meterProbes.CanCommitBusRemovalV1(*engine, meterRemoval) &&
        harken::CanCommitUnpublishedTimelineRoutingV1(*engine, routingCandidate, unpublishedRouting) &&
        harken::ValidateTopologyPlanVolumesV1(engine->topologyPlans.View(planIndex));
    for (std::uint32_t i = 0; i < count; ++i)
        valid &= engine->buses.IdAt(i) == busIds[i] && engine->buses.GenerationAt(i) == generations[i] &&
            engine->buses.ParentOf(i) == parents[i] && engine->buses.AliveAt(i) == (wasAlive[i] != 0);
    for (const auto ref : removedRefs) valid &= harken::CanRetireTopologyBusV1(*engine, ref, acceptedRevision);
    for (const auto& detach : preparedDetaches) valid &= engine->bindings.CanCommitPreparedAttachment(detach);
    for (const auto& route : expectedRoutes) valid &= engine->dynamicRoutes.MatchesDefinition(route);
    for (std::size_t i = 0; i < soloFlips.size(); ++i) {
        const auto bus = soloFlips[i];
        const float volume = survivorAudible[bus] != 0
            ? engine->busTargets.Reduce(bus, harken::kBusTargetBusVolume) : kBusMuteFloorDb;
        valid &= harken::TryVolumeGainFromDb(volume) && volume == commands[i + 1].payload.setBusVolume.volumeDb;
    }
    if (!valid) {
        engine->commands.CancelReservedBatch(&reservation);
        abandonPlans();
        return VN_IN_USE;
    }
    harken::CommandQueue::PreparedBatchProof proof;
    if (!engine->PrepareBusRetirements(removedRefs.size()) ||
        !harken::PrepareTopologyActivity(*engine, engine->topologyPlans.View(planIndex), reservation, commands, proof)) {
        engine->commands.CancelReservedBatch(&reservation);
        abandonPlans();
        return VN_BACKPRESSURE;
    }
    for (const auto ref : removedRefs) harken::CommitRetireTopologyBusV1(*engine, ref, acceptedRevision);
    harken::CommitUnpublishedTimelineRoutingV1(*engine, unpublishedRouting);
    const auto bindingTargetsBefore = harken::BusPublicationUnionCount(*engine);
    for (auto& detach : preparedDetaches) engine->bindings.CommitPreparedAttachment(&detach, nullptr);
    engine->propertyPublisher.ShrinkWorstCase(bindingTargetsBefore - harken::BusPublicationUnionCount(*engine));
    engine->busSends.Swap(candidateSends);
    engine->busSendActive = engine->busSends.Count();
    // Voice-send mirrors (live staging, pending starts, parked replay state,
    // play facts, and published Timeline identities) drop dead targets / migrate
    // dead dry buses so a later park return or deferred start never resurrects a
    // dead index, and Drain does not wait on a stale identity after audio ack.
    harken::CommitMigratedLogicVoiceMirrorsV1(*engine, migrations.data(), generations.data(),
        alive.data(), count);
    engine->meterProbes.CommitBusRemovalV1(*engine, meterRemoval);
    for (const auto ref : removedRefs) harken::ClearRetiredBusPropertiesV1(*engine, ref);
    if (clearDynamicRoutes) engine->dynamicRoutes.CommitClearBusSet(dead.data(), count);
    engine->busSoloActiveCount = newSoloActive;
    engine->acceptedBusTopologyRevision = acceptedRevision;
    ++engine->topologyPlanCount;
    const auto published = engine->commands.ConsumePreparedBatch(std::move(proof));
    assert(published.Count() == commands.size());
    (void)published;
    for (const auto& command : commands) engine->NoteBusSettingCommand(command);
    // The control graph shrank: frozen meter loops through the cascade may
    // have opened, so the next Vn_Update rescans.
    return VN_OK;
    } catch (const std::bad_alloc& failure) {
        harken::detail::RecordLogicAllocFailure(failure, harken::detail::LogicAllocSite::ApiEntry);
        return VN_BACKPRESSURE;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return VN_DEVICE_ERROR;
    }
    });
}

/* Bus->bus send edges. A connect/disconnect is a structural change (it can
 * reorder evaluation), so each compiles to exactly one plan-swap command;
 * changing a send level is ordinary audio-thread state and republishes nothing.
 */

VnResult Vn_ConnectBusSend(VnBusId fromBus, VnBusId toBus, float levelDb) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallConnectBusSend)
        .ObjectId(fromBus)
        .ObjectId(toBus)
        .F32(levelDb);
    if (!harken::TryVolumeGainFromDb(levelDb)) {
        return VN_INVALID_ARG;
    }
    const std::uint32_t from = engine->buses.FindIndex(fromBus);
    const std::uint32_t to = engine->buses.FindIndex(toBus);
    if (from == harken::kInvalidBusIndex || to == harken::kInvalidBusIndex) {
        return VN_UNKNOWN_ID;
    }
    if (from == to) {
        return VN_INVALID_ARG; // a bus cannot send to itself
    }
    if (engine->busSends.Find(from, to) != nullptr) return VN_IN_USE;
    if (!TopoSortBuses(*engine, from, to, nullptr)) return VN_SEND_CYCLE;
    auto candidate = engine->busSends;
    harken::BusSendRecord edge;
    edge.source = from;
    edge.target = to;
    edge.levelDb = levelDb;
    edge.generation = engine->NewBusSendGeneration();
    edge.preparedGain = std::pow(10.0f, levelDb / 20.0f);
    edge.applyLevel = true;
    candidate.Add(edge);
    const auto planIndex = ReserveTopologyChange(*engine);
    if (planIndex == harken::kInvalidTopologyPlanIndex) return VN_BACKPRESSURE;
    if (!PrepareBusSendTopology(*engine, planIndex, candidate)) return VN_BACKPRESSURE;
    PreparedTopologyPublication publication(*engine, planIndex);
    if (!publication.Prepare()) return VN_BACKPRESSURE;
    candidate.ClearActions();
    engine->busSends.Swap(candidate);
    engine->busSendActive = engine->busSends.Count();
    UpdateSendHighWater(*engine);
    publication.Publish();
    // A send connect is the one LATER topology change that can close a
    // meter control loop (section 11.5): it is deliberately NOT refused
    // here — the next Vn_Update detects it and freezes the offending
    // bindings at neutral, benign degradation, never divergence.
    return VN_OK;
    });
}

VnResult Vn_DisconnectBusSend(VnBusId fromBus, VnBusId toBus) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallDisconnectBusSend)
        .ObjectId(fromBus)
        .ObjectId(toBus);
    const std::uint32_t from = engine->buses.FindIndex(fromBus);
    const std::uint32_t to = engine->buses.FindIndex(toBus);
    if (from == harken::kInvalidBusIndex || to == harken::kInvalidBusIndex) {
        return VN_UNKNOWN_ID;
    }
    const auto* edge = engine->busSends.Find(from, to);
    if (edge == nullptr) return VN_OK;
    if (edge->ownerCookie != 0 || edge->topologyOwnerId != 0) return VN_IN_USE;
    auto candidate = engine->busSends;
    candidate.EraseIf([&](const auto& row) { return row.source == from && row.target == to; });
    const auto planIndex = ReserveTopologyChange(*engine);
    if (planIndex == harken::kInvalidTopologyPlanIndex) return VN_BACKPRESSURE;
    if (!PrepareBusSendTopology(*engine, planIndex, candidate)) return VN_BACKPRESSURE;
    PreparedTopologyPublication publication(*engine, planIndex);
    if (!publication.Prepare()) return VN_BACKPRESSURE;
    engine->busSends.Swap(candidate);
    engine->busSendActive = engine->busSends.Count();
    publication.Publish();
    // The control graph shrank: a loop frozen through this edge may have
    // opened, so the next Vn_Update rescans the section-11.5 marks.
    return VN_OK;
    });
}

VnResult Vn_SetBusSendLevel(VnBusId fromBus, VnBusId toBus, float levelDb,
                            uint32_t rampMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusSendLevel)
        .ObjectId(fromBus)
        .ObjectId(toBus)
        .F32(levelDb)
        .U32(rampMs);
    if (!harken::TryVolumeGainFromDb(levelDb)) {
        return VN_INVALID_ARG;
    }
    const std::uint32_t from = engine->buses.FindIndex(fromBus);
    const std::uint32_t to = engine->buses.FindIndex(toBus);
    if (from == harken::kInvalidBusIndex || to == harken::kInvalidBusIndex) {
        return VN_UNKNOWN_ID;
    }
    // The edge must be an active send of `from`; a level on a non-edge is
    // meaningless.
    auto* edge = engine->busSends.Find(from, to);
    if (edge == nullptr) return VN_UNKNOWN_ID;
    if (edge->ownerCookie != 0 || edge->topologyOwnerId != 0) return VN_IN_USE;
    // A level change is NOT a structural change: it republishes no plan (the
    // plan-publish counter stays static) and travels as its own audio-thread
    // command.
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    harken::CommandRecord cmd{};
    cmd.opcode = harken::kOpcodeSetBusSendLevel;
    cmd.payload.setBusSendLevel.fromBus = from;
    cmd.payload.setBusSendLevel.toBus = to;
    cmd.payload.setBusSendLevel.sendGeneration = edge->generation;
    cmd.payload.setBusSendLevel.levelDb = levelDb;
    cmd.payload.setBusSendLevel.rampMs = rampMs;
    cmd.payload.setBusSendLevel.fromGeneration =
        engine->buses.GenerationAt(from);
    cmd.payload.setBusSendLevel.toGeneration =
        engine->buses.GenerationAt(to);
    if (!engine->PublishBusSettingCommand(cmd)) return VN_BACKPRESSURE;
    edge->levelDb = levelDb;
    return VN_OK;
    });
}

/* Voice->bus sends. Per-voice audio-thread state (never plan state): a voice
 * receives nothing, so a voice send can never form a cycle. The target bus is
 * resolved to a dense index here (logic side). Handle discipline matches the
 * other per-voice setters: a pending start stages the send for its deferred
 * start, a parked voice mutates its captured replay state, a live voice emits
 * the command. */

VnResult Vn_SetVoiceSend(VnVoiceHandle handle, uint32_t sendSlot, VnBusId toBus,
                         float levelDb) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoiceSend)
        .U64(handle)
        .U32(sendSlot)
        .ObjectId(toBus)
        .F32(levelDb);
    if (!harken::TryVolumeGainFromDb(levelDb)) {
        return VN_INVALID_ARG;
    }
    const std::uint32_t to = engine->buses.FindIndex(toBus);
    if (to == harken::kInvalidBusIndex) {
        return VN_UNKNOWN_ID;
    }
    const harken::VoiceLedger::Resolved resolved = engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        rec.voiceSends = rec.voiceSends.WithSet({true, to, levelDb,
            engine->buses.GenerationAt(to), sendSlot, NextVoiceSendIncarnation(*engine)});
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        harken::ParkRecord& rec = engine->parkRecords[resolved.ledgerSlot];
        rec.voiceSends = rec.voiceSends.WithSet({true, to, levelDb,
            engine->buses.GenerationAt(to), sendSlot, NextVoiceSendIncarnation(*engine)});
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    return ApplyVoiceSendLive(*engine, render, sendSlot, to, levelDb);
    });
}

VnResult Vn_ClearVoiceSend(VnVoiceHandle handle, uint32_t sendSlot) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallClearVoiceSend)
        .U64(handle)
        .U32(sendSlot);
    const harken::VoiceLedger::Resolved resolved = engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        auto& sends = engine->pendingStarts[resolved.ledgerSlot].voiceSends;
        sends = sends.WithoutSlot(sendSlot);
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        auto& sends = engine->parkRecords[resolved.ledgerSlot].voiceSends;
        sends = sends.WithoutSlot(sendSlot);
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const auto slot = static_cast<std::uint32_t>(render);
    const auto& current = engine->voiceSendConfig[slot];
    const auto* removed = current.Find(sendSlot);
    if (removed == nullptr) return VN_OK;
    const auto incarnation = removed->incarnation;
    auto candidate = current.WithoutSlot(sendSlot);
    harken::CommandRecord cmd{};
    cmd.opcode = harken::kOpcodeClearVoiceSend;
    cmd.payload.clearVoiceSend.handle = render;
    cmd.payload.clearVoiceSend.sendSlot = sendSlot;
    cmd.payload.clearVoiceSend.incarnation = incarnation;
    if (!engine->commands.TryPush(cmd)) return VN_BACKPRESSURE;
    CommitVoiceSendMirror(*engine, render, candidate);
    return VN_OK;
    });
}

VnResult Vn_SetVoiceSendLevel(VnVoiceHandle handle, uint32_t sendSlot,
                              float levelDb, uint32_t rampMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoiceSendLevel)
        .U64(handle)
        .U32(sendSlot)
        .F32(levelDb)
        .U32(rampMs);
    if (!harken::TryVolumeGainFromDb(levelDb)) {
        return VN_INVALID_ARG;
    }
    const harken::VoiceLedger::Resolved resolved = engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        const auto* existing = rec.voiceSends.Find(sendSlot);
        if (existing == nullptr) {
            return VN_INVALID_ARG; // no staged send to level
        }
        auto replacement = *existing;
        replacement.levelDb = levelDb;
        rec.voiceSends = rec.voiceSends.WithSet(replacement);
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        harken::ParkRecord& rec = engine->parkRecords[resolved.ledgerSlot];
        const auto* existing = rec.voiceSends.Find(sendSlot);
        if (existing == nullptr) {
            return VN_INVALID_ARG; // no captured send to level
        }
        auto replacement = *existing;
        replacement.levelDb = levelDb;
        rec.voiceSends = rec.voiceSends.WithSet(replacement);
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    const std::uint32_t slot = static_cast<std::uint32_t>(render);
    const auto* existing = slot < engine->voiceSendConfig.size()
        ? engine->voiceSendConfig[slot].Find(sendSlot) : nullptr;
    if (existing == nullptr) {
        return VN_INVALID_ARG; // no active send in this slot
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    auto replacement = *existing;
    replacement.levelDb = levelDb;
    auto candidate = engine->voiceSendConfig[slot].WithSet(replacement);
    harken::CommandRecord cmd{};
    cmd.opcode = harken::kOpcodeSetVoiceSendLevel;
    cmd.payload.setVoiceSendLevel.handle = render;
    cmd.payload.setVoiceSendLevel.sendSlot = sendSlot;
    cmd.payload.setVoiceSendLevel.levelDb = levelDb;
    cmd.payload.setVoiceSendLevel.rampMs = rampMs;
    cmd.payload.setVoiceSendLevel.incarnation = replacement.incarnation;
    if (!engine->commands.TryPush(cmd)) return VN_BACKPRESSURE;
    engine->voiceSendConfig[slot] = std::move(candidate);
    return VN_OK;
    });
}

/* Bus insert-effect chain + fader point. Buses are persistent nodes, so unlike
 * the voice quartet there is no pending/parked/live handle classification — a
 * bus always exists once created. The chain mechanics are otherwise a pure
 * mirror of the voice quartet: the same pool, the same logic-side acquire/
 * configure + audio-side install/retire handoff, the same descriptor validation
 * and EffectParamsFromDesc mapping. */

VnResult Vn_SetBusEffect(VnBusId busId, uint32_t slot, VnEffectType type,
                         const VnEffectDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusEffect)
        .ObjectId(busId)
        .U32(slot)
        .U32(type)
        .EffectDesc(type, desc);
    // Shape/value checks precede the bus resolve (voice-setter shape). The type
    // selects the concrete descriptor; ValidateEffectDesc enforces its size and
    // every parameter's range up front, so a refused call never reaches the pool.
    // A type with no registry row is unknown and refused here (registry-driven,
    // not a hand-written built-in enumeration).
    if (harken::FindEffectRow(type) == nullptr) {
        return VN_INVALID_ARG;
    }
    if (slot >= engine->config.fxSlotsPerBus) {
        return VN_INVALID_ARG;
    }
    if (desc == nullptr) {
        return VN_INVALID_ARG;
    }
    const VnResult descOk =
        harken::ValidateEffectDesc(
            type, desc, engine->config.mixRate.SampleRate());
    if (descOk != VN_OK) {
        return descOk;
    }
    std::uint32_t busIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    if (engine->buses.PreviewEffectOwned(engine->buses.RefAt(busIndex))) return VN_IN_USE;
    if (engine->busEffects.Get(busIndex, slot).owner != 0) {
        return VN_IN_USE;
    }
    const std::uint32_t busGeneration =
        engine->buses.GenerationAt(busIndex);
    if (engine->effectParamTargets.ForeignClaimInSlot(
            harken::EffectParamTargetStore::Scope::Bus,
            static_cast<std::uint64_t>(busIndex), busGeneration, slot)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const std::uint32_t seedCount = harken::EffectParamCount(type);
    if (!engine->effectParamTargets.CanSeedInstalledEffect(
            harken::EffectParamTargetStore::Scope::Bus,
            static_cast<std::uint64_t>(busIndex), busGeneration, slot, type,
            seedCount)) {
        return VN_DEVICE_ERROR;
    }
    bool variableDependencyBlocked = false;
    engine->bindings.ForEachEffectInstallVariableDependency(
        harken::EffectParamTargetStore::Scope::Bus,
        static_cast<std::uint64_t>(busIndex), slot, type,
        [&](VnVariableId variableId) {
            variableDependencyBlocked =
                variableDependencyBlocked ||
                engine->variables.BlocksVariableConsumer(variableId);
        });
    if (variableDependencyBlocked) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // Reclaim retired instances first so a caller that Sets/Clears without
    // pumping still sees freed pool slots. Queue admission is checked BEFORE
    // acquiring, so a backpressure refusal takes no instance from the pool.
    engine->effectBank.DrainRetire();
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const bool clearDynamicRoutes =
        type != VN_EFFECT_COMPRESSOR &&
        engine->dynamicRoutes.HasTargetRoutes(busIndex, slot);
    std::uint32_t topologyPlanIndex = harken::kInvalidTopologyPlanIndex;
    std::uint32_t dynamicPlanIndex =
        harken::kInvalidDynamicRoutePlanIndex;
    std::optional<PreparedTopologyPublication> publication;
    if (clearDynamicRoutes) {
        engine->topologyPlans.DrainRetire();
        engine->dynamicRoutes.DrainAudioMessages();
        topologyPlanIndex = engine->topologyPlans.AcquireSparse(engine->busSendActive + 1);
        harken::ClearPairedInstallAckIdentity(*engine, topologyPlanIndex);
        dynamicPlanIndex = engine->dynamicRoutes.AcquirePlan();
        if (topologyPlanIndex == harken::kInvalidTopologyPlanIndex ||
            dynamicPlanIndex == harken::kInvalidDynamicRoutePlanIndex) {
            if (topologyPlanIndex != harken::kInvalidTopologyPlanIndex) {
                engine->topologyPlans.Recycle(topologyPlanIndex);
            }
            if (dynamicPlanIndex !=
                harken::kInvalidDynamicRoutePlanIndex) {
                engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
            }
            return VN_BACKPRESSURE;
        }
        if (!engine->dynamicRoutes.BuildPlanWithoutTarget(
                dynamicPlanIndex, busIndex, slot)) {
            engine->topologyPlans.Recycle(topologyPlanIndex);
            return VN_BACKPRESSURE;
        }
        publication.emplace(*engine, topologyPlanIndex, dynamicPlanIndex);
        FillPlan(*engine, topologyPlanIndex, nullptr, false, busIndex, slot);
    }
    const harken::EffectInstanceRef ref = engine->effectBank.Acquire(type,
        {desc->effectId, engine->CurrentProjectId()});
    if (ref.type == harken::kEffectTypeNone) return VN_NO_EFFECT;
    struct EffectRollback {
        harken::Engine& engine;
        harken::EffectInstanceRef ref;
        bool transferred = false;
        ~EffectRollback() { if (!transferred) engine.effectBank.Recycle(ref); }
    } effectRollback{*engine, ref};
    // Construct on the logic side (the audio thread never does): deterministic
    // reset, then configure from the descriptor through the effect's logic-side
    // parameter path.
    void* state = engine->effectBank.StateFor(ref.type, ref.poolIndex);
    harken::InsertEffect built = harken::BuildEffect(ref.type, state);
    if (built.reset != nullptr) {
        built.reset(state);
    }
    harken::ApplyEffectDesc(type, desc, state);
    float seedParams[harken::kMaxEffectParamCount] = {};
    (void)harken::EffectParamsFromDesc(type, desc, seedParams);
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetBusEffect;
    command.payload.setBusEffect.busIndex = busIndex;
    command.payload.setBusEffect.slot = slot;
    command.payload.setBusEffect.effectType = type;
    command.payload.setBusEffect.poolIndex = ref.poolIndex;
    command.payload.setBusEffect.poolGeneration = ref.generation;
    command.payload.setBusEffect.topologyPlanIndex = topologyPlanIndex;
    command.payload.setBusEffect.dynamicRoutePlanIndex = dynamicPlanIndex;
    command.payload.setBusEffect.busGeneration =
        engine->buses.GenerationAt(busIndex);
    if (publication && !publication->PrepareEmbedded(command)) return VN_BACKPRESSURE;
    harken::PreparedBusCommandBatch coldPublication(*engine);
    if (!publication && !coldPublication.Prepare({&command, 1})) return VN_BACKPRESSURE;
    const harken::BusEffectSettings::Write settingsWrite{busIndex, slot,
        {type, {desc->effectId, engine->CurrentProjectId()}, 0}};
    if (!engine->busEffects.Prepare({&settingsWrite, 1})) return VN_DEVICE_ERROR;
    const bool seeded = engine->effectParamTargets.SeedInstalledEffect(
        harken::EffectParamTargetStore::Scope::Bus,
        static_cast<std::uint64_t>(busIndex), busGeneration, slot, type,
        seedParams, seedCount);
    if (!seeded) return VN_DEVICE_ERROR;
    if (publication) publication->Publish();
    else coldPublication.Publish();
    effectRollback.transferred = true;
    if (clearDynamicRoutes) engine->dynamicRoutes.CommitClearTarget(busIndex, slot);
    // Mirror the installed type for parameter-range validation.
    if (busIndex < engine->busOwnerCookies.size()) {
        engine->busEffects.Set(busIndex, slot, {type, {desc->effectId, engine->CurrentProjectId()}, 0});
        engine->SetBusEffectRef(busIndex, slot, ref);
        engine->effectBank.PublishInstalled(ref);
    }
#if HARKEN_ENGINE_DEV
    {
        harken::MonitorEffectFacts facts{};
        facts.bypass01 =
            (busIndex < engine->busEffectSlotBypass.size())
                ? engine->BusEffectBypass(busIndex, slot)
                : 0u;
        facts.latencyFrames = 0;
        void* state = engine->effectBank.StateFor(ref.type, ref.poolIndex);
        harken::InsertEffect built = harken::BuildEffect(ref.type, state);
        if (built.tailFrames != nullptr) {
            facts.tailFrames = built.tailFrames(state);
            facts.tailKnown = true;
        }
        const std::uint64_t handle =
            PackedMonitorEffectHandle(busIndex, slot);
        harken::ObserveMonitorEffect(handle, ref.generation, desc->effectId,
                             VN_ACTION_TERMINAL_NONE, facts);
    }
#endif
    return VN_OK;
    });
}

VnResult Vn_ClearBusEffect(VnBusId busId, uint32_t slot) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallClearBusEffect).ObjectId(busId).U32(slot);
    if (slot >= engine->config.fxSlotsPerBus) {
        return VN_INVALID_ARG;
    }
    std::uint32_t busIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    if (engine->buses.PreviewEffectOwned(engine->buses.RefAt(busIndex))) return VN_IN_USE;
    if (engine->busEffects.Get(busIndex, slot).owner != 0) {
        return VN_IN_USE;
    }
    const std::uint32_t busGeneration =
        engine->buses.GenerationAt(busIndex);
    if (engine->effectParamTargets.ForeignClaimInSlot(
            harken::EffectParamTargetStore::Scope::Bus,
            static_cast<std::uint64_t>(busIndex), busGeneration, slot)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // A direct command carrying no logic-side state: admission is gated up
    // front and a refusal has no side effects. The cleared instance is
    // reclaimed via the retire path after the audio side releases the slot.
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeClearBusEffect;
    command.payload.clearBusEffect.busIndex = busIndex;
    command.payload.clearBusEffect.slot = slot;
    command.payload.clearBusEffect.busGeneration =
        engine->buses.GenerationAt(busIndex);
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const bool clearDynamicRoutes =
        engine->dynamicRoutes.HasTargetRoutes(busIndex, slot);
    std::uint32_t topologyPlanIndex = harken::kInvalidTopologyPlanIndex;
    std::uint32_t dynamicPlanIndex =
        harken::kInvalidDynamicRoutePlanIndex;
    std::optional<PreparedTopologyPublication> publication;
    if (clearDynamicRoutes) {
        engine->topologyPlans.DrainRetire();
        engine->dynamicRoutes.DrainAudioMessages();
        topologyPlanIndex = engine->topologyPlans.AcquireSparse(engine->busSendActive + 1);
        harken::ClearPairedInstallAckIdentity(*engine, topologyPlanIndex);
        dynamicPlanIndex = engine->dynamicRoutes.AcquirePlan();
        if (topologyPlanIndex == harken::kInvalidTopologyPlanIndex ||
            dynamicPlanIndex == harken::kInvalidDynamicRoutePlanIndex) {
            if (topologyPlanIndex != harken::kInvalidTopologyPlanIndex) {
                engine->topologyPlans.Recycle(topologyPlanIndex);
            }
            if (dynamicPlanIndex !=
                harken::kInvalidDynamicRoutePlanIndex) {
                engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
            }
            return VN_BACKPRESSURE;
        }
        if (!engine->dynamicRoutes.BuildPlanWithoutTarget(
                dynamicPlanIndex, busIndex, slot)) {
            engine->topologyPlans.Recycle(topologyPlanIndex);
            return VN_BACKPRESSURE;
        }
        publication.emplace(*engine, topologyPlanIndex, dynamicPlanIndex);
        FillPlan(*engine, topologyPlanIndex, nullptr, false, busIndex, slot);
    }
    command.payload.clearBusEffect.topologyPlanIndex =
        topologyPlanIndex;
    command.payload.clearBusEffect.dynamicRoutePlanIndex =
        dynamicPlanIndex;
    if (publication && !publication->PrepareEmbedded(command)) return VN_BACKPRESSURE;
    if (publication) publication->Publish();
    else if (!engine->PublishBusSettingCommand(command)) return VN_BACKPRESSURE;
    if (clearDynamicRoutes) engine->dynamicRoutes.CommitClearTarget(busIndex, slot);
    harken::EffectInstanceRef released{};
    const auto releasedIdentity = engine->busEffects.Get(busIndex, slot).identity;
    if (busIndex < engine->busOwnerCookies.size()) {
        released = engine->BusEffectRefs(busIndex)[slot];
    }
    if (busIndex < engine->busOwnerCookies.size()) {
        engine->busEffects.Set(busIndex, slot, {});
        engine->SetBusEffectRef(busIndex, slot, harken::EffectInstanceRef{});
    }
    if (released.generation != 0 && released.type != harken::kEffectTypeNone) {
        const std::uint64_t handle =
            PackedMonitorEffectHandle(busIndex, slot);
        harken::ObserveMonitorEffectRelease(handle, released.generation,
                                    releasedIdentity.effectId,
                                    VN_ACTION_TERMINAL_NONE);
    }
    engine->effectParamTargets.ClearSlot(
        harken::EffectParamTargetStore::Scope::Bus,
        static_cast<std::uint64_t>(busIndex), busGeneration, slot);
    return VN_OK;
    });
}

static VnResult SetPreviewBusEffectControl(harken::Engine& engine, std::uint32_t busIndex,
    std::uint32_t slot, std::uint32_t parameter, float value, bool bypass) {
    const auto host = engine.buses.RefAt(busIndex);
    auto* state = engine.buses.PreviewEffectState(host);
    if (state == nullptr || !engine.buses.PreviewEffectOwned(host)) return VN_IN_USE;
    const auto& current = state->accepted[slot];
    if (current.effectType != VN_EFFECT_LIMITER || (!bypass && parameter >= 2)) return VN_INVALID_ARG;
    std::array<float, 2> parameters{current.ceilingDb, current.releaseMs};
    if (!bypass) parameters[parameter] = value;
    return harken::SetPreviewBusEffect(state->owner, engine.buses.IdAt(busIndex),
        current.effectId, VN_EFFECT_LIMITER, parameters.data(), parameters.size(),
        bypass ? parameter : static_cast<std::uint32_t>(current.bypass));
}

VnResult Vn_SetBusEffectParam(VnBusId busId, uint32_t slot, uint32_t paramIndex,
                              float value) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusEffectParam)
        .ObjectId(busId)
        .U32(slot)
        .U32(paramIndex)
        .F32(value);
    if (slot >= engine->config.fxSlotsPerBus) {
        return VN_INVALID_ARG;
    }
    if (!std::isfinite(value)) {
        return VN_INVALID_ARG;
    }
    std::uint32_t busIndex = engine->buses.FindIndex(busId);
    if (busIndex != harken::kInvalidBusIndex &&
        engine->buses.PreviewEffectOwned(engine->buses.RefAt(busIndex)))
        return SetPreviewBusEffectControl(*engine, busIndex, slot, paramIndex, value, false);
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    if (engine->busEffects.Get(busIndex, slot).owner != 0) {
        return VN_IN_USE;
    }
    // The installed type at this slot fixes the parameter's valid range, read
    // from the logic-side mirror (an empty slot has no parameterizable effect).
    if (busIndex >= engine->busOwnerCookies.size()) {
        return VN_INVALID_ARG;
    }
    const std::uint32_t type = engine->busEffects.Get(busIndex, slot).type;
    if (type == harken::kEffectTypeNone) {
        return VN_INVALID_ARG; // no effect installed to parameterize
    }
    const VnResult valid = harken::ValidateEffectParam(
        type, paramIndex, value, engine->config.mixRate.SampleRate());
    if (valid != VN_OK) {
        return valid;
    }
    harken::CommandRecord command{};
    if (!MakeEffectParamCommand(
            *engine, harken::EffectParamTargetStore::Scope::Bus,
            static_cast<std::uint64_t>(busIndex), slot, paramIndex, value,
            type, &command)) {
        return VN_INVALID_ARG;
    }
    if (engine->effectParamTargets.ForeignClaim(
            harken::EffectParamTargetStore::Scope::Bus,
            static_cast<std::uint64_t>(busIndex),
            engine->buses.GenerationAt(busIndex), slot, paramIndex)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // Interpose (see Vn_SetVoiceEffectParam): a bound bus parameter's direct set
    // retargets the base and defers to the fold+flush; unbound remains a single
    // direct emit.
    if (engine->bindings.HasEffectParamBinding(
            harken::EffectParamTargetStore::Scope::Bus,
            static_cast<std::uint64_t>(busIndex), slot, paramIndex, type)) {
        engine->effectParamTargets.NoteDirectBound(
            harken::EffectParamTargetStore::Scope::Bus,
            static_cast<std::uint64_t>(busIndex), slot, paramIndex, value);
        return VN_OK;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!engine->PublishBusSettingCommand(command)) return VN_BACKPRESSURE;
    // Commit the direct base only after cold preparation and publication.
    engine->effectParamTargets.NoteDirect(
        harken::EffectParamTargetStore::Scope::Bus,
        static_cast<std::uint64_t>(busIndex), slot, paramIndex, value, value);
    return VN_OK;
    });
}

VnResult Vn_SetBusEffectBypass(VnBusId busId, uint32_t slot,
                               uint32_t bypass01) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusEffectBypass)
        .ObjectId(busId)
        .U32(slot)
        .U32(bypass01);
    if (bypass01 > 1u) {
        return VN_INVALID_ARG;
    }
    if (slot >= engine->config.fxSlotsPerBus) {
        return VN_INVALID_ARG;
    }
    std::uint32_t busIndex = engine->buses.FindIndex(busId);
    if (busIndex != harken::kInvalidBusIndex &&
        engine->buses.PreviewEffectOwned(engine->buses.RefAt(busIndex)))
        return SetPreviewBusEffectControl(*engine, busIndex, slot, bypass01, 0, true);
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    if (engine->busEffects.Get(busIndex, slot).owner != 0) {
        return VN_IN_USE;
    }
    // Per-slot bypass is independent of an installed effect: a slot bypassed
    // while empty stays bypassed when an effect is later installed into it.
    // Logic mirrors the last committed target so install can copy it.
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetBusEffectBypass;
    command.payload.setBusEffectBypass.busIndex = busIndex;
    command.payload.setBusEffectBypass.slot = slot;
    command.payload.setBusEffectBypass.bypass = bypass01;
    command.payload.setBusEffectBypass.busGeneration =
        engine->buses.GenerationAt(busIndex);
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!engine->PublishBusSettingCommand(command)) return VN_BACKPRESSURE;
    if (busIndex < engine->busEffectSlotBypass.size()) {
        engine->SetBusEffectBypass(busIndex, slot, static_cast<std::uint8_t>(bypass01));
    }
#if HARKEN_ENGINE_DEV
    if (busIndex < engine->busOwnerCookies.size()) {
        const harken::EffectInstanceRef& ref =
            engine->BusEffectRefs(busIndex)[slot];
        if (ref.generation != 0 && ref.type != harken::kEffectTypeNone) {
            harken::MonitorEffectFacts facts{};
            facts.bypass01 = bypass01;
            facts.latencyFrames = 0;
            void* state = engine->effectBank.StateFor(ref.type, ref.poolIndex);
            harken::InsertEffect built = harken::BuildEffect(ref.type, state);
            if (built.tailFrames != nullptr) {
                facts.tailFrames = built.tailFrames(state);
                facts.tailKnown = true;
            }
            const std::uint64_t handle =
                PackedMonitorEffectHandle(busIndex, slot);
            harken::ObserveMonitorEffect(handle, ref.generation,
                                 engine->busEffects.Get(busIndex, slot).identity.effectId,
                                 VN_ACTION_TERMINAL_NONE, facts);
        }
    }
#endif
    return VN_OK;
    });
}

VnResult Vn_ResetBusEffect(VnBusId busId, uint32_t effectSlot,
                           VnEffectType expectedEffectType) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallResetBusEffect)
        .ObjectId(busId)
        .U32(effectSlot)
        .U32(expectedEffectType);
    if (effectSlot >= engine->config.fxSlotsPerBus ||
        expectedEffectType != VN_EFFECT_COMPRESSOR) {
        return VN_INVALID_ARG;
    }
    std::uint32_t busIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    if (engine->busEffects.Get(busIndex, effectSlot).owner != 0) {
        return VN_IN_USE;
    }
    if (busIndex >= engine->busOwnerCookies.size() ||
        engine->busEffects.Get(busIndex, effectSlot).type !=
            expectedEffectType) {
        return VN_INVALID_ARG;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetBusEffectBypass;
    command.payload.setBusEffectBypass.busIndex = busIndex;
    command.payload.setBusEffectBypass.slot = effectSlot;
    command.payload.setBusEffectBypass.action = harken::kEffectActionReset;
    command.payload.setBusEffectBypass.expectedEffectType =
        expectedEffectType;
    command.payload.setBusEffectBypass.busGeneration =
        engine->buses.GenerationAt(busIndex);
    if (!engine->PublishBusSettingCommand(command)) return VN_BACKPRESSURE;
    return VN_OK;
    });
}

VnResult Vn_SetBusEffectDynamicRoute(
    VnBusId targetBusId, uint32_t effectSlot, uint32_t routeSlot,
    const VnEffectDynamicRouteDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    harken::TraceCallScribe routeTrace =
        TraceStateful(engine, harken::kTraceCallSetBusEffectDynamicRoute);
    routeTrace.ObjectId(targetBusId)
        .U32(effectSlot)
        .U32(routeSlot)
        .EffectDynamicRouteDesc(desc);

    // Shape and scalar checks precede every identity lookup.
    if (desc == nullptr || desc->structSize != sizeof(*desc) ||
        desc->reserved0 != 0 || desc->reserved1 != 0 ||
        routeSlot >= harken::kDynamicRouteSlotsPerEffect ||
        desc->signalForm != VN_DYNAMIC_SIGNAL_RAW_AUDIO ||
        (desc->sourceKind != VN_DYNAMIC_SOURCE_BUS &&
         desc->sourceKind != VN_DYNAMIC_SOURCE_VOICE) ||
        !std::isfinite(desc->levelDb) || desc->levelDb < -96.0f ||
        desc->levelDb > 24.0f ||
        desc->expectedEffectType != VN_EFFECT_COMPRESSOR) {
        return VN_INVALID_ARG;
    }
    if ((desc->sourceKind == VN_DYNAMIC_SOURCE_BUS &&
         (desc->tap > VN_DYNAMIC_TAP_BUS_POST_FADER ||
          desc->sourceVoiceHandle != 0)) ||
        (desc->sourceKind == VN_DYNAMIC_SOURCE_VOICE &&
         (desc->tap != VN_DYNAMIC_TAP_VOICE_POST_GAIN_PRE_SPATIAL ||
          !harken::IsNull(desc->sourceId)))) {
        return VN_INVALID_ARG;
    }
    if (effectSlot >= engine->config.fxSlotsPerBus) {
        return VN_INVALID_ARG;
    }

    std::uint32_t targetBusIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, targetBusId, targetBusIndex);
    if (mutableBus != VN_OK) return mutableBus;

    harken::DynamicRouteDefinition candidate{};
    candidate.targetBusId = targetBusId;
    candidate.targetBusIndex = targetBusIndex;
    candidate.targetEffectType = desc->expectedEffectType;
    candidate.effectSlot = effectSlot;
    candidate.routeSlot = routeSlot;
    candidate.signalForm = desc->signalForm;
    candidate.sourceKind = desc->sourceKind;
    candidate.tap = desc->tap;
    candidate.sourceId = desc->sourceId;
    candidate.sourceVoiceHandle = desc->sourceVoiceHandle;
    candidate.levelDb = desc->levelDb;
    candidate.levelLinear =
        desc->levelDb == 0.0f
            ? 1.0f
            : std::pow(10.0f, desc->levelDb / 20.0f);
    candidate.ownerKind = VN_DYNAMIC_ROUTE_OWNER_CALLER;

    if (desc->sourceKind == VN_DYNAMIC_SOURCE_BUS) {
        candidate.sourceIndex = engine->buses.FindIndex(desc->sourceId);
        if (candidate.sourceIndex == harken::kInvalidBusIndex) {
            return VN_UNKNOWN_ID;
        }
    } else {
        const harken::VoiceLedger::Resolved source =
            engine->ledger.Classify(
                desc->sourceVoiceHandle);
        if (source.kind != harken::VoiceLedger::HandleKind::Live) {
            return VN_STALE_HANDLE;
        }
        const VnResult live = engine->voices.CheckLive(source.renderHandle);
        if (live != VN_OK) {
            return live;
        }
        candidate.sourceIndex =
            static_cast<std::uint32_t>(desc->sourceVoiceHandle);
        candidate.sourceGeneration =
            static_cast<std::uint32_t>(desc->sourceVoiceHandle >> 32);
    }

    // Capability and host guard follows identity validation.
    if (targetBusIndex >= engine->busOwnerCookies.size() ||
        engine->busEffects.Get(targetBusIndex, effectSlot).type !=
            VN_EFFECT_COMPRESSOR) {
        return VN_INVALID_ARG;
    }
    if (candidate.sourceKind == VN_DYNAMIC_SOURCE_BUS &&
        candidate.sourceIndex == targetBusIndex) {
        engine->dynamicRoutes.NoteRouteOrderRefusal();
        return VN_DYNAMIC_ROUTE_ORDER;
    }

    const harken::DynamicRouteDefinition* existing =
        engine->dynamicRoutes.Find(targetBusId, effectSlot, routeSlot);
    if (existing != nullptr && existing->ownerCookie != 0) {
        return VN_IN_USE;
    }
    if (existing != nullptr && existing->signalForm == candidate.signalForm &&
        existing->sourceKind == candidate.sourceKind &&
        existing->tap == candidate.tap &&
        existing->sourceId == candidate.sourceId &&
        existing->sourceVoiceHandle == candidate.sourceVoiceHandle &&
        existing->sourceIndex == candidate.sourceIndex &&
        existing->sourceGeneration == candidate.sourceGeneration &&
        existing->levelDb == candidate.levelDb &&
        existing->targetEffectType == candidate.targetEffectType) {
        return VN_OK;
    }

    bool newRouteSlot = existing == nullptr;
    if (existing != nullptr) {
        candidate.tableIndex = existing->tableIndex;
        candidate.generation = existing->generation;
        candidate.revision = existing->revision + 1;
    } else {
        if (!engine->dynamicRoutes.AllocateRouteSlot(
                &candidate.tableIndex)) {
            engine->dynamicRoutes.NoteRouteRefusal();
            return VN_NO_DYNAMIC_ROUTE;
        }
        candidate.generation =
            engine->dynamicRoutes.NextRouteGeneration(candidate.tableIndex);
        candidate.revision = 1;
    }
    candidate.armFirstBlock =
        candidate.sourceKind == VN_DYNAMIC_SOURCE_VOICE &&
        (existing == nullptr ||
         existing->sourceKind != candidate.sourceKind ||
         existing->sourceId != candidate.sourceId ||
         existing->sourceVoiceHandle != candidate.sourceVoiceHandle ||
         existing->tap != candidate.tap);

    // Combined graph checks precede every tap, plan, and queue reservation.
    if (candidate.sourceKind == VN_DYNAMIC_SOURCE_BUS &&
        DynamicInfluenceReaches(*engine, candidate.targetBusIndex,
                              candidate.sourceIndex, &candidate)) {
        if (newRouteSlot) {
            engine->dynamicRoutes.ReleaseUncommittedRouteSlot(
                candidate.tableIndex);
        }
        engine->dynamicRoutes.NoteRouteCycle();
        return VN_DYNAMIC_ROUTE_CYCLE;
    }
    if (!TopoSortBuses(*engine, harken::kInvalidBusIndex,
                       harken::kInvalidBusIndex, nullptr,
                       harken::kInvalidBusIndex, harken::kInvalidBusIndex,
                       nullptr, &candidate, false)) {
        if (newRouteSlot) {
            engine->dynamicRoutes.ReleaseUncommittedRouteSlot(
                candidate.tableIndex);
        }
        engine->dynamicRoutes.NoteRouteCycle();
        return VN_DYNAMIC_ROUTE_CYCLE;
    }

    if (!engine->dynamicRoutes.AcquireRouteTap(candidate)) {
        if (newRouteSlot) {
            engine->dynamicRoutes.ReleaseUncommittedRouteSlot(
                candidate.tableIndex);
        }
        engine->dynamicRoutes.NoteRouteRefusal();
        return VN_NO_DYNAMIC_ROUTE;
    }

    engine->topologyPlans.DrainRetire();
    engine->dynamicRoutes.DrainAudioMessages();
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        engine->dynamicRoutes.ReleaseRouteTap(candidate);
        if (newRouteSlot) {
            engine->dynamicRoutes.ReleaseUncommittedRouteSlot(
                candidate.tableIndex);
        }
        return VN_BACKPRESSURE;
    }
    const std::uint32_t topologyPlanIndex =
        engine->topologyPlans.AcquireSparse(engine->busSendActive + 1);
    harken::ClearPairedInstallAckIdentity(*engine, topologyPlanIndex);
    const std::uint32_t dynamicPlanIndex =
        engine->dynamicRoutes.AcquirePlan();
    if (topologyPlanIndex == harken::kInvalidTopologyPlanIndex ||
        dynamicPlanIndex == harken::kInvalidDynamicRoutePlanIndex) {
        if (topologyPlanIndex != harken::kInvalidTopologyPlanIndex) {
            engine->topologyPlans.Recycle(topologyPlanIndex);
        }
        if (dynamicPlanIndex != harken::kInvalidDynamicRoutePlanIndex) {
            engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
        }
        engine->dynamicRoutes.ReleaseRouteTap(candidate);
        if (newRouteSlot) {
            engine->dynamicRoutes.ReleaseUncommittedRouteSlot(
                candidate.tableIndex);
        }
        return VN_BACKPRESSURE;
    }
    candidate.pendingPlanRevision =
        engine->dynamicRoutes.PlanRevision(dynamicPlanIndex);
    if (!engine->dynamicRoutes.BuildPlan(dynamicPlanIndex, &candidate,
                                         false)) {
        engine->topologyPlans.Recycle(topologyPlanIndex);
        engine->dynamicRoutes.ReleaseRouteTap(candidate);
        if (newRouteSlot) {
            engine->dynamicRoutes.ReleaseUncommittedRouteSlot(
                candidate.tableIndex);
        }
        return VN_BACKPRESSURE;
    }
    PreparedTopologyPublication publication(*engine, topologyPlanIndex);
    try {
        FillPlan(*engine, topologyPlanIndex, &candidate, false);
        if (!publication.Prepare({}, dynamicPlanIndex)) {
            engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
        engine->dynamicRoutes.ReleaseRouteTap(candidate);
        if (newRouteSlot) engine->dynamicRoutes.ReleaseUncommittedRouteSlot(candidate.tableIndex);
            return VN_BACKPRESSURE;
        }
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
        engine->dynamicRoutes.ReleaseRouteTap(candidate);
        if (newRouteSlot) engine->dynamicRoutes.ReleaseUncommittedRouteSlot(candidate.tableIndex);
        throw;
    }
    engine->dynamicRoutes.CommitSet(candidate);
    publication.Publish();
    return VN_OK;
    });
}

VnResult Vn_ClearBusEffectDynamicRoute(
    VnBusId targetBusId, uint32_t effectSlot, uint32_t routeSlot,
    VnEffectType expectedEffectType) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallClearBusEffectDynamicRoute)
        .ObjectId(targetBusId)
        .U32(effectSlot)
        .U32(routeSlot)
        .U32(expectedEffectType);
    if (effectSlot >= engine->config.fxSlotsPerBus ||
        routeSlot >= harken::kDynamicRouteSlotsPerEffect ||
        expectedEffectType != VN_EFFECT_COMPRESSOR) {
        return VN_INVALID_ARG;
    }
    std::uint32_t targetBusIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, targetBusId, targetBusIndex);
    if (mutableBus != VN_OK) return mutableBus;
    if (targetBusIndex >= engine->busOwnerCookies.size() ||
        engine->busEffects.Get(targetBusIndex, effectSlot).type !=
            expectedEffectType) {
        return VN_INVALID_ARG;
    }
    const harken::DynamicRouteDefinition* existing =
        engine->dynamicRoutes.Find(targetBusId, effectSlot, routeSlot);
    if (existing == nullptr) {
        return VN_OK;
    }
    if (existing->ownerCookie != 0) {
        return VN_IN_USE;
    }
    const harken::DynamicRouteDefinition removal = *existing;

    engine->topologyPlans.DrainRetire();
    engine->dynamicRoutes.DrainAudioMessages();
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const std::uint32_t topologyPlanIndex =
        engine->topologyPlans.AcquireSparse(engine->busSendActive + 1);
    harken::ClearPairedInstallAckIdentity(*engine, topologyPlanIndex);
    const std::uint32_t dynamicPlanIndex =
        engine->dynamicRoutes.AcquirePlan();
    if (topologyPlanIndex == harken::kInvalidTopologyPlanIndex ||
        dynamicPlanIndex == harken::kInvalidDynamicRoutePlanIndex) {
        if (topologyPlanIndex != harken::kInvalidTopologyPlanIndex) {
            engine->topologyPlans.Recycle(topologyPlanIndex);
        }
        if (dynamicPlanIndex != harken::kInvalidDynamicRoutePlanIndex) {
            engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
        }
        return VN_BACKPRESSURE;
    }
    if (!engine->dynamicRoutes.BuildPlan(dynamicPlanIndex, &removal, true)) {
        engine->topologyPlans.Recycle(topologyPlanIndex);
        return VN_BACKPRESSURE;
    }
    PreparedTopologyPublication publication(*engine, topologyPlanIndex);
    try {
        FillPlan(*engine, topologyPlanIndex, &removal, true);
        if (!publication.Prepare({}, dynamicPlanIndex)) {
            engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
            return VN_BACKPRESSURE;
        }
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        engine->dynamicRoutes.AbandonPlan(dynamicPlanIndex);
        throw;
    }
    engine->dynamicRoutes.CommitClear(removal.tableIndex,
        engine->dynamicRoutes.PlanRevision(dynamicPlanIndex));
    publication.Publish();
    return VN_OK;
    });
}

VnResult Vn_SetBusFaderPoint(VnBusId busId, uint32_t faderAfterSlot) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusFaderPoint)
        .ObjectId(busId)
        .U32(faderAfterSlot);
    // The split may sit at any boundary from all-post-fader (0) to all-pre-fader
    // (fxSlotsPerBus, the default), inclusive.
    if (faderAfterSlot > engine->config.fxSlotsPerBus) {
        return VN_INVALID_ARG;
    }
    std::uint32_t busIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    // Ordinary per-bus audio-thread state, like a send level: its own command,
    // applied at the block boundary; republishes no topology plan.
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetBusFaderPoint;
    command.payload.setBusFaderPoint.busIndex = busIndex;
    command.payload.setBusFaderPoint.faderAfterSlot = faderAfterSlot;
    command.payload.setBusFaderPoint.busGeneration =
        engine->buses.GenerationAt(busIndex);
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!engine->PublishBusSettingCommand(command)) return VN_BACKPRESSURE;
    engine->busFaderAfterSlots[busIndex] = faderAfterSlot;
    return VN_OK;
    });
}

VnResult Vn_SetBusOutputVolume(VnBusId busId, float volumeDb, uint32_t rampMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr || engine->callbackFatalSticky) return VN_NOT_INITIALIZED;
    TraceStateful(engine, harken::kTraceCallSetBusOutputVolume)
        .ObjectId(busId).F32(volumeDb).U32(rampMs);
    if (!std::isfinite(volumeDb)) return VN_INVALID_ARG;
    const std::uint32_t index = engine->buses.FindIndex(busId);
    if (index == harken::kInvalidBusIndex) return VN_UNKNOWN_ID;
    // Preview occupying Master still allows mixdown Output Volume overlay.
    // Output Volume is PLAN-09 independent mixdown trim, not topology ownership.
    // Mute/Volume/Solo/Effect/Layout/Downmix keep ResolveMutableBusProperties.
    const float prospective = engine->busTargets.ReduceWithSlot(
        index, harken::kBusTargetBusOutputVolume,
        harken::BusTargetStore::kSlotApiDirectIndex, volumeDb);
    if (!harken::TryVolumeGainFromDb(prospective)) return VN_INVALID_ARG;
    if (engine->busTargets.ForeignClaim(
            index, harken::kBusTargetBusOutputVolume)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const float resolved = prospective;
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetBusVolume;
    command.payload.setBusVolume.busIndex = index;
    command.payload.setBusVolume.busGeneration = engine->buses.GenerationAt(index);
    command.payload.setBusVolume.volumeDb = resolved;
    command.payload.setBusVolume.rampMs = rampMs;
    command.payload.setBusVolume.outputOnly = 1;
    if (!engine->busTargets.PrepareSettings(index, harken::kBusTargetBusOutputVolume))
        return VN_BACKPRESSURE;
    if (!engine->PublishBusSettingCommand(command)) return VN_BACKPRESSURE;
    engine->busTargets.SetSlot(index, harken::kBusTargetBusOutputVolume,
        harken::BusTargetStore::kSlotApiDirectIndex, volumeDb);
    engine->busTargets.NoteApiDirect(
        index, harken::kBusTargetBusOutputVolume, volumeDb, rampMs, resolved);
    return VN_OK;
    });
}

VnResult Vn_SetBusVolume(VnBusId busId, float volumeDb, uint32_t rampMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusVolume)
        .ObjectId(busId)
        .F32(volumeDb)
        .U32(rampMs);
    // A non-finite dB value would poison the linear conversion when the
    // command applies; refuse it up front like the voice-side gain.
    if (!std::isfinite(volumeDb)) {
        return VN_INVALID_ARG;
    }
    std::uint32_t busIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    const float prospective = engine->busTargets.ReduceWithSlot(
        busIndex, harken::kBusTargetBusVolume,
        harken::BusTargetStore::kSlotApiDirectIndex, volumeDb);
    if (!harken::TryVolumeGainFromDb(prospective)) {
        return VN_INVALID_ARG;
    }
    // A bus target claimed by a prepared Variable bank cut refuses ordinary
    // writes until the slice applies (or the claim releases).
    if (engine->busTargets.ForeignClaim(busIndex,
                                        harken::kBusTargetBusVolume)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // Queue admission BEFORE any combine-slot write, so a refused call has
    // zero side effects — the direct setters' pre-checked immediate
    // admission, unchanged in latency (section 10.3).
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // Combine (section 8): this call retargets the API-direct slot and
    // commits the REDUCED value — neutral base + authored + API-direct +
    // Variable + MeterProbe. With no other slots active the reduction IS
    // the caller's value, so the no-binding path pushes exactly the
    // pre-M6 command. Its own rampMs governs API-direct changes as
    // always, and is additionally stamped for the tick's section-9.2
    // aggregation should binding contributions on this target also
    // change before the flush.
    const float resolved = prospective;
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetBusVolume;
    command.payload.setBusVolume.volumeDb =
        WireBusVolumeDb(*engine, busIndex, resolved);
    command.payload.setBusVolume.busIndex = busIndex;
    command.payload.setBusVolume.rampMs = rampMs;
    command.payload.setBusVolume.busGeneration =
        engine->buses.GenerationAt(busIndex);
    if (!engine->busTargets.PrepareSettings(busIndex, harken::kBusTargetBusVolume))
        return VN_BACKPRESSURE;
    if (!engine->PublishBusSettingCommand(command)) return VN_BACKPRESSURE;
    engine->busTargets.SetSlot(busIndex, harken::kBusTargetBusVolume,
        harken::BusTargetStore::kSlotApiDirectIndex, volumeDb);
    engine->busTargets.NoteApiDirect(busIndex, harken::kBusTargetBusVolume,
                                     volumeDb, rampMs, resolved);
    return VN_OK;
    });
}

bool FillBusFilterCommand(const harken::Engine& engine, std::uint32_t busIndex,
                          uint32_t filterKind, float cutoffHz, float q,
                          uint32_t enable01, uint32_t rampMs,
                          uint32_t outputOnly, harken::CommandRecord* out) {
    if (out == nullptr) {
        return false;
    }
    PreparedFilterSection prepared;
    if (!PrepareFilterSection(
            static_cast<float>(engine.config.mixRate.SampleRate()), filterKind,
            cutoffHz, q, enable01 != 0, prepared)) {
        return false;
    }
    const std::uint64_t transitionFrames =
        static_cast<std::uint64_t>(rampMs) *
        engine.config.mixRate.SampleRate() / 1000u;
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetBusFilter;
    command.payload.setBusFilter.busIndex = busIndex;
    command.payload.setBusFilter.busGeneration =
        engine.buses.GenerationAt(busIndex);
    command.payload.setBusFilter.filterKind = filterKind;
    command.payload.setBusFilter.enable = prepared.enabled ? 1u : 0u;
    command.payload.setBusFilter.cutoffHz = prepared.cutoffHz;
    command.payload.setBusFilter.q = q;
    command.payload.setBusFilter.outputOnly = outputOnly;
    command.payload.setBusFilter.coeffs = harken::PrepareBiquadCoeffs(prepared.coeffs);
    command.payload.setBusFilter.tailFrames = prepared.enabled
        ? harken::EstimateBiquadTailFrames(prepared.coeffs) : 0;
    command.payload.setBusFilter.transitionFrames =
        transitionFrames > (std::numeric_limits<std::uint32_t>::max)()
            ? (std::numeric_limits<std::uint32_t>::max)()
            : static_cast<std::uint32_t>(transitionFrames);
    *out = command;
    return true;
}

VnResult Vn_SetBusFilter(VnBusId busId, uint32_t filterKind, float cutoffHz,
                         float q, uint32_t enable01, uint32_t rampMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusFilter)
        .ObjectId(busId)
        .U32(filterKind)
        .F32(cutoffHz)
        .F32(q)
        .U32(enable01)
        .U32(rampMs);
    if (filterKind != harken::kFilterKindLowpass &&
        filterKind != harken::kFilterKindHighpass) {
        return VN_INVALID_ARG;
    }
    if (enable01 > 1u) {
        return VN_INVALID_ARG;
    }
    if (!std::isfinite(cutoffHz) || !std::isfinite(q)) {
        return VN_INVALID_ARG;
    }
    if (enable01 == 1u && !(q > 0.0f)) {
        return VN_INVALID_ARG;
    }
    std::uint32_t busIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus =
        ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) {
        return mutableBus;
    }
    harken::CommandRecord command{};
    if (!FillBusFilterCommand(*engine, busIndex, filterKind, cutoffHz, q,
                              enable01, rampMs, 0, &command)) {
        return VN_INVALID_ARG;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!engine->PublishBusSettingCommand(command)) return VN_BACKPRESSURE;
    return VN_OK;
    });
}

VnResult Vn_SetBusOutputFilter(VnBusId busId, uint32_t filterKind,
                               float cutoffHz, float q, uint32_t enable01,
                               uint32_t rampMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr || engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusOutputFilter)
        .ObjectId(busId)
        .U32(filterKind)
        .F32(cutoffHz)
        .F32(q)
        .U32(enable01)
        .U32(rampMs);
    if (filterKind != harken::kFilterKindLowpass &&
        filterKind != harken::kFilterKindHighpass) {
        return VN_INVALID_ARG;
    }
    if (enable01 > 1u) {
        return VN_INVALID_ARG;
    }
    if (!std::isfinite(cutoffHz) || !std::isfinite(q)) {
        return VN_INVALID_ARG;
    }
    if (enable01 == 1u && !(q > 0.0f)) {
        return VN_INVALID_ARG;
    }
    const std::uint32_t index = engine->buses.FindIndex(busId);
    if (index == harken::kInvalidBusIndex) {
        return VN_UNKNOWN_ID;
    }
    harken::CommandRecord command{};
    if (!FillBusFilterCommand(*engine, index, filterKind, cutoffHz, q,
                              enable01, rampMs, 1, &command)) {
        return VN_INVALID_ARG;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!engine->PublishBusSettingCommand(command)) return VN_BACKPRESSURE;
    return VN_OK;
    });
}

VnResult Vn_SetBusMute(VnBusId busId, uint32_t mute01, uint32_t fadeMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusMute)
        .ObjectId(busId)
        .U32(mute01)
        .U32(fadeMs);
    if (mute01 > 1u) {
        return VN_INVALID_ARG;
    }
    std::uint32_t busIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    if (engine->busMuted[busIndex] == static_cast<std::uint8_t>(mute01)) {
        return VN_OK; // state already held: benign no-op, nothing publishes
    }
    // The flip publishes a gain only when effective audibility changes (a
    // bus already silenced by solo scope just records the flag). Computed
    // against the prospective mute value BEFORE any mutation, so a refused
    // admission leaves the flag untouched.
    const bool audibleBefore = BusEffectivelyAudible(*engine, busIndex);
    const bool audibleAfter =
        mute01 == 0 &&
        (engine->busSoloActiveCount == 0 ||
         BusOnSoloPathWith(*engine, busIndex, harken::kInvalidBusIndex, 0));
    if (audibleBefore != audibleAfter) {
        if (BusVolumeClaimed(*engine, busIndex)) {
            engine->commands.NoteBackpressure();
            return VN_BACKPRESSURE;
        }
        if (!AdmitSingleCommand(*engine)) {
            engine->commands.NoteBackpressure();
            return VN_BACKPRESSURE;
        }
    }
    if (audibleBefore != audibleAfter) {
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetBusVolume;
    command.payload.setBusVolume.busIndex = busIndex;
    command.payload.setBusVolume.volumeDb =
        audibleAfter
            ? engine->busTargets.Reduce(busIndex, harken::kBusTargetBusVolume)
            : kBusMuteFloorDb;
    command.payload.setBusVolume.rampMs = fadeMs;
    command.payload.setBusVolume.busGeneration =
        engine->buses.GenerationAt(busIndex);
    if (!engine->PublishBusSettingCommand(command)) return VN_BACKPRESSURE;
    }
    engine->busMuted[busIndex] = static_cast<std::uint8_t>(mute01);

#if HARKEN_ENGINE_DEV
    {
        harken::MonitorBusFacts facts{};
        facts.mute01 = mute01;
        facts.solo01 = engine->busSoloed[busIndex];
        facts.routeBusId = engine->buses.IdAt(engine->buses.ParentOf(busIndex));
        harken::ObserveMonitorBus(busIndex + 1u, engine->buses.GenerationAt(busIndex), busId,
                          facts);
    }
#endif
    return VN_OK;
    });
}

VnResult Vn_SetBusSolo(VnBusId busId, uint32_t solo01, uint32_t fadeMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusSolo)
        .ObjectId(busId)
        .U32(solo01)
        .U32(fadeMs);
    if (solo01 > 1u) {
        return VN_INVALID_ARG;
    }
    std::uint32_t busIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    if (engine->busSoloed[busIndex] == static_cast<std::uint8_t>(solo01)) {
        return VN_OK; // state already held: benign no-op, nothing publishes
    }
    // Collect every bus whose effective audibility the flip changes, all
    // against the prospective solo state — nothing mutates before the whole
    // batch is admitted, so a refusal has zero side effects. Logic-side
    // scratch heap, like the topology sort.
    const std::uint8_t newValue = static_cast<std::uint8_t>(solo01);
    const std::uint32_t newActive = solo01 != 0
                                        ? engine->busSoloActiveCount + 1
                                        : engine->busSoloActiveCount - 1;
    const std::uint32_t count = engine->buses.BusCount();
    std::vector<std::uint32_t> flipped;
    flipped.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        const bool before = BusEffectivelyAudible(*engine, i);
        const bool after = BusEffectivelyAudibleWith(*engine, i, busIndex,
                                                     newValue, newActive);
        if (before != after) {
            flipped.push_back(i);
        }
    }
    if (AnyBusVolumeClaimed(*engine, flipped)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!flipped.empty() &&
        !AdmitCommandBatch(*engine,
                           static_cast<std::uint32_t>(flipped.size()))) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    std::vector<harken::CommandRecord> commands;
    commands.reserve(flipped.size());
    for (const std::uint32_t i : flipped) {
        auto& command = commands.emplace_back();
        command.opcode = harken::kOpcodeSetBusVolume;
        command.payload.setBusVolume.busIndex = i;
        command.payload.setBusVolume.volumeDb =
            BusEffectivelyAudibleWith(*engine, i, busIndex, newValue, newActive)
                ? engine->busTargets.Reduce(i, harken::kBusTargetBusVolume)
                : kBusMuteFloorDb;
        command.payload.setBusVolume.rampMs = fadeMs;
        command.payload.setBusVolume.busGeneration =
            engine->buses.GenerationAt(i);
    }
    harken::PreparedBusCommandBatch publication(*engine);
    if (!publication.Prepare(commands)) return VN_BACKPRESSURE;
    publication.Publish();
    engine->busSoloed[busIndex] = newValue;
    engine->busSoloActiveCount = newActive;

#if HARKEN_ENGINE_DEV
    {
        harken::MonitorBusFacts facts{};
        facts.mute01 = engine->busMuted[busIndex];
        facts.solo01 = solo01;
        facts.routeBusId = engine->buses.IdAt(engine->buses.ParentOf(busIndex));
        harken::ObserveMonitorBus(busIndex + 1u, engine->buses.GenerationAt(busIndex), busId,
                          facts);
    }
#endif
    return VN_OK;

    } catch (const std::bad_alloc& failure) {
        harken::detail::RecordLogicAllocFailure(failure, harken::detail::LogicAllocSite::ApiEntry);
        return VN_BACKPRESSURE;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return VN_DEVICE_ERROR;
    }    });
}

/* Voice parameter setters share one shape: validate the value, verify the
 * handle is live, check queue admission BEFORE touching any combine slot
 * (a refused call has zero side effects), then write the API-direct slot,
 * reduce, and commit the resolved value in the same call. */

VnResult Vn_SetVoiceOutputVolume(VnVoiceHandle handle, float volumeDb,
                                uint32_t rampMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr || engine->callbackFatalSticky) return VN_NOT_INITIALIZED;
    TraceStateful(engine, harken::kTraceCallSetVoiceOutputVolume)
        .U64(handle).F32(volumeDb).U32(rampMs);
    if (!harken::TryVolumeGainFromDb(volumeDb)) return VN_INVALID_ARG;
    const auto resolved = engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        auto& rec = engine->pendingStarts[resolved.ledgerSlot];
        float voiceDb = 0.0f;
        if (!TryPendingStartVoiceDb(*engine, rec, &voiceDb)) return VN_BACKPRESSURE;
        if (!VolumeStagesConvertible(voiceDb, volumeDb)) return VN_INVALID_ARG;
        rec.outputBusVolumeDb = volumeDb;
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        auto& rec = engine->parkRecords[resolved.ledgerSlot];
        if (!VolumeStagesConvertible(harken::AddFiniteContributions(rec.frozenNonSpatialDb, rec.instanceVolumeDb),
                                     volumeDb)) return VN_INVALID_ARG;
        rec.facts.outputBusVolumeDb = volumeDb;
        return VN_OK;
    }
    const VnVoiceHandle render =
        resolved.kind == harken::VoiceLedger::HandleKind::Live
            ? resolved.renderHandle : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) return live;
    if (!VoiceOutputTargetConvertible(*engine, render, volumeDb))
        return VN_INVALID_ARG;
    if (engine->params.ForeignClaim(render, harken::kTargetVoiceVolume)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetVoiceVolume;
    command.payload.setVoiceVolume.handle = render;
    command.payload.setVoiceVolume.volumeDb = volumeDb;
    command.payload.setVoiceVolume.rampMs = rampMs;
    command.payload.setVoiceVolume.outputOnly = 1;
    (void)engine->commands.TryPush(command);
    engine->voicePlayFacts[static_cast<std::uint32_t>(render)].outputBusVolumeDb = volumeDb;
    return VN_OK;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return VN_DEVICE_ERROR;
    }
    });
}

VnResult Vn_SetVoiceVolume(VnVoiceHandle handle, float volumeDb,
                           uint32_t rampMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoiceVolume)
        .U64(handle)
        .F32(volumeDb)
        .U32(rampMs);
    if (!std::isfinite(volumeDb)) {
        return VN_INVALID_ARG;
    }
    // A pending-start voice stages the value; it is applied against the
    // combine model when the deferred start acquires a render slot.
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        if (!harken::TryVolumeGainFromDb(volumeDb)) {
            return VN_INVALID_ARG;
        }
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        float voiceDb = 0.0f;
        if (!TryPendingStartVoiceDb(*engine, rec, &voiceDb, nullptr, &volumeDb)) {
            return VN_BACKPRESSURE;
        }
        if (!VolumeStagesConvertible(voiceDb, rec.outputBusVolumeDb)) {
            return VN_INVALID_ARG;
        }
        rec.hasVolume = true;
        rec.volumeDb = volumeDb;
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        // A parked voice holds no render slot; mutate the captured replay state
        // the return will apply. Volume is part of the frozen non-spatial term
        // of the parked audibility metric, so shift that term by the change from
        // the currently captured volume — the metric (and thus return and
        // hysteresis) then tracks the new volume.
        if (!harken::TryVolumeGainFromDb(volumeDb)) {
            return VN_INVALID_ARG;
        }
        harken::ParkRecord& rec = engine->parkRecords[resolved.ledgerSlot];
        float previous = 0.0f;
        for (const harken::ParamSystem::ApiDirectState& a : rec.apiDirect) {
            if (a.targetId == harken::kTargetVoiceVolume) {
                previous = a.value;
                break;
            }
        }
        const double prospective = harken::AddFiniteContributions(rec.frozenNonSpatialDb,
            harken::AddFiniteContributions(volumeDb, -previous));
        if (!VolumeStagesConvertible(harken::AddFiniteContributions(prospective, rec.instanceVolumeDb),
                                     rec.facts.outputBusVolumeDb)) {
            return VN_INVALID_ARG;
        }
        SetParkedApiDirect(rec, harken::kTargetVoiceVolume, volumeDb);
        rec.frozenNonSpatialDb = prospective;
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    const float prospective = engine->params.ReduceWithSlot(
        render, harken::kTargetVoiceVolume, harken::kSlotApiDirect, volumeDb);
    if (!harken::VoiceVolumeTargetConvertible(*engine, render, prospective)) {
        return VN_INVALID_ARG;
    }
    // A target claimed by a prepared Variable bank cut cannot be overwritten
    // by an ordinary setter: the claim's snapshot is already frozen for the
    // audio slice, so the write refuses with zero side effects.
    if (engine->params.ForeignClaim(render, harken::kTargetVoiceVolume)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // The rampMs is recorded for the tick's target-level aggregation
    // (section 9.2): if bindings on this target also change before the
    // flush, its single published command carries the max of their
    // transitions and this ramp.
    const float resolvedDb = engine->params.SetApiDirect(
        render, harken::kTargetVoiceVolume, volumeDb, rampMs);
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetVoiceVolume;
    command.payload.setVoiceVolume.handle = render;
    command.payload.setVoiceVolume.volumeDb = resolvedDb;
    command.payload.setVoiceVolume.rampMs = rampMs;
    (void)engine->commands.TryPush(command);
    return VN_OK;
    });
}

bool VoiceFilterSectionStable(const harken::Engine& engine,
                              std::uint32_t filterKind, float cutoffHz,
                              float q) {
    PreparedFilterSection prepared;
    return PrepareFilterSection(
        static_cast<float>(engine.config.mixRate.SampleRate()), filterKind,
        cutoffHz, q, true, prepared);
}

VnResult Vn_SetVoiceFilter(VnVoiceHandle handle, uint32_t filterKind,
                           float cutoffHz, float q, uint32_t enable01,
                           uint32_t rampMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoiceFilter)
        .U64(handle)
        .U32(filterKind)
        .F32(cutoffHz)
        .F32(q)
        .U32(enable01)
        .U32(rampMs);
    if (filterKind != harken::kFilterKindLowpass &&
        filterKind != harken::kFilterKindHighpass) {
        return VN_INVALID_ARG;
    }
    if (enable01 > 1u) {
        return VN_INVALID_ARG;
    }
    if (!std::isfinite(cutoffHz) || !std::isfinite(q)) {
        return VN_INVALID_ARG;
    }
    if (enable01 == 1u && !(q > 0.0f)) {
        return VN_INVALID_ARG;
    }
    const bool lowpass = filterKind == harken::kFilterKindLowpass;
    const std::uint32_t cutoffTarget =
        lowpass ? harken::kTargetVoiceLowpassCutoff
                : harken::kTargetVoiceHighpassCutoff;
    const std::uint32_t qTarget =
        lowpass ? harken::kTargetVoiceLowpassQ : harken::kTargetVoiceHighpassQ;
    const float cutoffValue =
        enable01 == 0u
            ? (lowpass ? harken::kLowpassOpenHz : harken::kHighpassClosedHz)
            : cutoffHz;
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        if (!VoiceFilterSectionStable(*engine, filterKind, cutoffValue, q)) {
            return VN_INVALID_ARG;
        }
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        if (lowpass) {
            rec.hasLowpass = true;
            rec.lowpassCutoffHz = cutoffValue;
            rec.lowpassQ = q;
            rec.lowpassRampMs = rampMs;
        } else {
            rec.hasHighpass = true;
            rec.highpassCutoffHz = cutoffValue;
            rec.highpassQ = q;
            rec.highpassRampMs = rampMs;
        }
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        if (!VoiceFilterSectionStable(*engine, filterKind, cutoffValue, q)) {
            return VN_INVALID_ARG;
        }
        harken::ParkRecord& rec = engine->parkRecords[resolved.ledgerSlot];
        SetParkedApiDirect(rec, cutoffTarget, cutoffValue);
        SetParkedApiDirect(rec, qTarget, q);
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    const float prospectiveCutoff = engine->params.ReduceWithSlot(
        render, cutoffTarget, harken::kSlotApiDirect, cutoffValue);
    const float prospectiveQ = engine->params.ReduceWithSlot(
        render, qTarget, harken::kSlotApiDirect, q);
    if (!VoiceFilterSectionStable(*engine, filterKind, prospectiveCutoff,
                                  prospectiveQ)) {
        return VN_INVALID_ARG;
    }
    if (engine->params.ForeignClaim(render, cutoffTarget) ||
        engine->params.ForeignClaim(render, qTarget)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    engine->params.SetApiDirect(render, cutoffTarget, cutoffValue, rampMs);
    engine->params.SetApiDirect(render, qTarget, q, rampMs);
    harken::ParamCommit commit;
    commit.handle = render;
    commit.targetId = cutoffTarget;
    commit.resolved = engine->params.ResolvedValue(render, cutoffTarget);
    commit.rampMs = rampMs;
    harken::CommandRecord command{};
    if (!MakeParamCommand(*engine, commit, &command)) {
        return VN_INVALID_ARG;
    }
    (void)engine->commands.TryPush(command);
    return VN_OK;
    });
}

VnResult Vn_SetVoicePitch(VnVoiceHandle handle, float ratio) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoicePitch)
        .U64(handle)
        .F32(ratio);
    // The ratio enters the combine model as cents (1200 * log2(ratio)), so
    // zero and negative values are structurally meaningless here — unlike
    // The raw-Voice descriptor, where zero means "field not filled in".
    if (!std::isfinite(ratio) || ratio <= 0.0f || ratio > 64.0f) {
        return VN_INVALID_ARG;
    }
    // A pending-start voice stages the ratio; applied at deferred start.
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        const VnResult guard = GuardCompletionMutation(*engine, handle);
        if (guard != VN_OK) {
            return guard;
        }
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        rec.hasPitch = true;
        rec.pitchRatio = static_cast<double>(ratio);
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        const VnResult guard = GuardCompletionMutation(*engine, handle);
        if (guard != VN_OK) {
            return guard;
        }
        // Adjust the captured resolved pitch by the API-direct DELTA in cents so
        // any binding contribution folded into it at park is preserved, then
        // wire-clamp for the virtual advance rate (as the render path clamps).
        harken::ParkRecord& rec = engine->parkRecords[resolved.ledgerSlot];
        const double newCents = harken::RatioToCents(static_cast<double>(ratio));
        double oldCents = 0.0;
        for (const harken::ParamSystem::ApiDirectState& a : rec.apiDirect) {
            if (a.targetId == harken::kTargetVoicePitch) {
                oldCents = static_cast<double>(a.value);
                break;
            }
        }
        const double resolvedPitchCents =
            rec.resolvedPitchCents + (newCents - oldCents);
        // The wire-clamped virtual rate is the non-instance cents plus
        // the live instance pitch term (kept current by the per-tick
        // parked re-evaluation).
        const double resolvedPitchRatio =
            WireRatioFromCents(resolvedPitchCents + rec.instancePitchCents);
        SetParkedApiDirect(rec, harken::kTargetVoicePitch,
                           static_cast<float>(newCents));
        rec.resolvedPitchCents = resolvedPitchCents;
        rec.resolvedPitchRatio = resolvedPitchRatio;
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    const VnResult guard = GuardCompletionMutation(*engine, handle);
    if (guard != VN_OK) {
        return guard;
    }
    if (engine->params.ForeignClaim(render, harken::kTargetVoicePitch)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const float cents = static_cast<float>(
        harken::RatioToCents(static_cast<double>(ratio)));
    const float resolvedCents = engine->params.SetApiDirect(
        render, harken::kTargetVoicePitch, cents);
    // The setter validated ITS argument, but the reduction may add
    // binding contributions on top; the shared wire clamp keeps the final
    // ratio inside the supported span on this path too.
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetVoicePitch;
    command.payload.setVoicePitch.handle = render;
    command.payload.setVoicePitch.ratio =
        WireRatioFromCents(static_cast<double>(resolvedCents));
    command.payload.setVoicePitch.rampMs = 0;
    (void)engine->commands.TryPush(command);
    return VN_OK;
    });
}

VnResult Vn_SetVoicePosition(VnVoiceHandle handle, VnVec3 position) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoicePosition)
        .U64(handle)
        .Vec3(position);
    // Precedence: an attached voice derives its position from the emitter, so
    // that refusal (VN_EMITTER_ATTACHED — one owner per fact) outranks argument
    // validation; a caller learns the voice is emitter-owned whatever it
    // passed. Below the gate a bad value is still reported before a stale
    // handle (value-before-handle), matching the other voice setters. Pending
    // checks the staged emitter; live checks the mirror's emitter.
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        if (engine->emitters.Context(rec.emitterHandle).spatialEmitter != 0) {
            return VN_EMITTER_ATTACHED;
        }
        if (!std::isfinite(position.x) || !std::isfinite(position.y) ||
            !std::isfinite(position.z)) {
            return VN_INVALID_ARG;
        }
        // A pending-start voice stages the position; applied at deferred start.
        rec.hasPosition = true;
        rec.setPosX = position.x;
        rec.setPosY = position.y;
        rec.setPosZ = position.z;
        rec.source.posX = position.x;
        rec.source.posY = position.y;
        rec.source.posZ = position.z;
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        // Attachment refusal outranks value/handle, as for a live voice; then a
        // bad value is refused. The captured position feeds both the return and
        // the parked audibility metric (distance attenuation), so moving a parked
        // voice can change whether it returns.
        harken::ParkRecord& rec = engine->parkRecords[resolved.ledgerSlot];
        if (rec.spatial.emitterHandle != 0 &&
            engine->emitters.IsLive(rec.spatial.emitterHandle)) {
            return VN_EMITTER_ATTACHED;
        }
        if (!std::isfinite(position.x) || !std::isfinite(position.y) ||
            !std::isfinite(position.z)) {
            return VN_INVALID_ARG;
        }
        rec.spatial.posX = position.x;
        rec.spatial.posY = position.y;
        rec.spatial.posZ = position.z;
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live == VN_OK) {
        const VnEmitterHandle attached =
            engine->spatial.AttachedEmitter(render);
        if (attached != 0 && engine->emitters.IsLive(attached)) {
            return VN_EMITTER_ATTACHED;
        }
    }
    if (!std::isfinite(position.x) || !std::isfinite(position.y) ||
        !std::isfinite(position.z)) {
        return VN_INVALID_ARG;
    }
    if (live != VN_OK) {
        return live;
    }
    // Position is stored, not combined: it is not a curve target, so it
    // bypasses the combine model and travels as a plain value. The
    // logic-side mirror updates only after queue admission so a refused
    // call has zero side effects; acoustic consequences (for spatialized
    // voices) evaluate from the mirror at the next Vn_Update.
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetVoicePosition;
    command.payload.setVoicePosition.handle = render;
    command.payload.setVoicePosition.x = position.x;
    command.payload.setVoicePosition.y = position.y;
    command.payload.setVoicePosition.z = position.z;
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    (void)engine->commands.TryPush(command); // space verified above
    engine->spatial.SetVoicePosition(render, position.x, position.y,
                                     position.z);
    return VN_OK;
    });
}

VnResult Vn_SetVoiceDistanceScale(VnVoiceHandle handle, float scale) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoiceDistanceScale)
        .U64(handle)
        .F32(scale);
    if (!std::isfinite(scale) || scale < 0.01f || scale > 100.0f) {
        return VN_INVALID_ARG;
    }

    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        rec.hasDistanceScale = true;
        rec.distanceScale = scale;
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        engine->parkRecords[resolved.ledgerSlot].spatial.distanceScale = scale;
        return VN_OK;
    }

    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    engine->spatial.SetVoiceDistanceScale(render, scale);
    return VN_OK;
    });
}

VnResult Vn_SetVoiceSpatializationMix(VnVoiceHandle handle, float mix) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoiceSpatializationMix)
        .U64(handle)
        .F32(mix);
    if (!std::isfinite(mix) || mix < 0.0f || mix > 1.0f) {
        return VN_INVALID_ARG;
    }

    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        rec.hasSpatializationMix = true;
        rec.spatializationMix = mix;
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        engine->parkRecords[resolved.ledgerSlot].spatial.spatializationMix =
            mix;
        return VN_OK;
    }

    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetVoiceSpatialScalar;
    command.payload.setVoiceSpatialScalar.handle = render;
    command.payload.setVoiceSpatialScalar.value = mix;
    command.payload.setVoiceSpatialScalar.kind =
        harken::kSpatialScalarKindSpatializationMix;
    (void)engine->commands.TryPush(command);
    engine->spatial.SetVoiceSpatializationMix(render, mix);
    return VN_OK;
    });
}

VnResult Vn_SetVoicePan(VnVoiceHandle handle, float pan) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoicePan).U64(handle).F32(pan);
    if (!std::isfinite(pan) || pan < -1.0f || pan > 1.0f) {
        return VN_INVALID_ARG;
    }
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        rec.hasPan = true;
        rec.pan = pan;
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        SetParkedApiDirect(engine->parkRecords[resolved.ledgerSlot],
                           harken::kTargetVoicePan, pan);
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    if (engine->params.ForeignClaim(render, harken::kTargetVoicePan)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const float resolvedPan =
        engine->params.SetApiDirect(render, harken::kTargetVoicePan, pan);
    const harken::ResolvedPanGains gains =
        harken::ResolvePanGains(engine->config.mixChannelLayout, resolvedPan);
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetVoicePan;
    command.payload.setVoicePan.handle = render;
    command.payload.setVoicePan.pan = gains.pan;
    command.payload.setVoicePan.pan2d = engine->params.ReduceWithSlot(
        render, harken::kTargetVoicePan, harken::kSlotAttenuation, 0.0f);
    command.payload.setVoicePan.gain0 = gains.gain0;
    command.payload.setVoicePan.gain1 = gains.gain1;
    command.payload.setVoicePan.channel0 = gains.channel0;
    command.payload.setVoicePan.channel1 = gains.channel1;
    (void)engine->commands.TryPush(command);
    return VN_OK;
    });
}

VnResult Vn_SetVoiceWidth(VnVoiceHandle handle, float width) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoiceWidth).U64(handle).F32(width);
    if (!std::isfinite(width) || width < 0.0f || width > 1.0f) {
        return VN_INVALID_ARG;
    }
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        rec.hasWidth = true;
        rec.width = width;
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        SetParkedApiDirect(engine->parkRecords[resolved.ledgerSlot],
                           harken::kTargetVoiceWidth, width);
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    if (engine->params.ForeignClaim(render, harken::kTargetVoiceWidth)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    if (!AdmitSingleCommand(*engine)) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const float resolvedWidth =
        engine->params.SetApiDirect(render, harken::kTargetVoiceWidth, width);
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetVoiceSpatialScalar;
    command.payload.setVoiceSpatialScalar.handle = render;
    command.payload.setVoiceSpatialScalar.value = resolvedWidth;
    command.payload.setVoiceSpatialScalar.kind = harken::kSpatialScalarKindWidth;
    (void)engine->commands.TryPush(command);
    return VN_OK;
    });
}

static VnResult SetValueObserved(VnVariableId variableId, float value,
    const harken::MonitorRequestContext& request) {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->runtimeTransportResetActive) {
        return VN_BACKPRESSURE;
    }
    harken::VariableOperationScope variableOperation(engine);
    harken::TraceCallScribe trace =
        TraceStateful(engine, harken::kTraceCallSetValue);
    trace.ObjectId(variableId).F32(value);
    const harken::VariableCallObservation observation =
        ObserveVariableCall(*engine);
    const harken::VariableAcceptResult accepted =
        engine->variables.AcceptGlobal(
            variableId, value, observation, engine->params,
            engine->bindings, engine->busTargets);
    trace.U64(accepted.observation.world)
        .U64(accepted.observation.transport)
        .U64(accepted.observation.publicationFrontierFrame)
        .U64(accepted.observation.requestedEffectiveFrame)
        .U64(accepted.ticket.sequence)
        .U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(accepted.result)))
        .U32(0);
    if (accepted.result == VN_OK)
        engine->variables.BindMonitorRequest(accepted, request,
            engine->monitorEmitters.CaptureOrigin(0), engine->CurrentProjectId());
    return accepted.result;

    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }}

static VnResult SetValuesObserved(const VnVariableBatchDescV1* desc,
                      VnVariableTicketV1* outTicket,
                      const harken::MonitorRequestContext& request) {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->runtimeTransportResetActive) {
        return VN_BACKPRESSURE;
    }
    harken::VariableOperationScope variableOperation(engine);
    harken::TraceCallScribe trace =
        TraceStateful(engine, harken::kTraceCallSetValues);
    TraceVariableBatch(trace, desc);
    if (!VariableBatchDescUsable(desc)) {
        harken::VariableAcceptResult refused{};
        refused.result = VN_INVALID_ARG;
        TraceVariableAccept(trace, refused);
        return VN_INVALID_ARG;
    }
    const harken::VariableCallObservation observation =
        ObserveVariableCall(*engine);
    const harken::VariableAcceptResult accepted =
        engine->variables.AcceptGlobalBatch(
            desc->writes, desc->writeCount, observation, engine->params,
            engine->bindings, engine->busTargets);
    TraceVariableAccept(trace, accepted);
    FillVariableTicket(accepted, outTicket);
    if (accepted.result == VN_OK)
        engine->variables.BindMonitorRequest(accepted, request,
            engine->monitorEmitters.CaptureOrigin(0), engine->CurrentProjectId());
    return accepted.result;

    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }}

static VnResult ResetValuesObserved(const VnVariableBatchDescV1* desc,
                        VnVariableTicketV1* outTicket,
                        const harken::MonitorRequestContext& request) {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->runtimeTransportResetActive) {
        return VN_BACKPRESSURE;
    }
    harken::VariableOperationScope variableOperation(engine);
    harken::TraceCallScribe trace =
        TraceStateful(engine, harken::kTraceCallResetValues);
    TraceVariableBatch(trace, desc);
    if (!VariableBatchDescUsable(desc)) {
        harken::VariableAcceptResult refused{};
        refused.result = VN_INVALID_ARG;
        TraceVariableAccept(trace, refused);
        return VN_INVALID_ARG;
    }
    const harken::VariableCallObservation observation =
        ObserveVariableCall(*engine);
    const harken::VariableAcceptResult accepted =
        engine->variables.AcceptGlobalResetBatch(
            desc->writes, desc->writeCount, observation, engine->params,
            engine->bindings, engine->busTargets);
    TraceVariableAccept(trace, accepted);
    FillVariableTicket(accepted, outTicket);
    if (accepted.result == VN_OK)
        engine->variables.BindMonitorRequest(accepted, request,
            engine->monitorEmitters.CaptureOrigin(0), engine->CurrentProjectId());
    return accepted.result;

    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }}

VnResult Vn_QueryVariableTicket(const VnVariableTicketQueryDescV1* desc,
                                VnVariableTicketQueryResultV1* out) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    harken::TraceCallScribe trace =
        TraceQuery(engine, harken::kTraceCallQueryVariableTicket);
    trace.U32(desc == nullptr ? 0u : desc->structSize)
        .U32(desc == nullptr ? 0u : desc->reserved0)
        .U64(desc == nullptr ? 0u : desc->ticket.sequence)
        .U64(desc == nullptr ? 0u : desc->ticket.worldGeneration)
        .U64(desc == nullptr ? 0u : desc->ticket.transportGeneration);
    if (desc == nullptr || out == nullptr ||
        desc->structSize != sizeof(VnVariableTicketQueryDescV1) ||
        out->structSize != sizeof(VnVariableTicketQueryResultV1) ||
        desc->reserved0 != 0) {
        trace.U32(static_cast<std::uint32_t>(VN_INVALID_ARG)).U32(0).U32(0).U32(0).U32(0);
        return VN_INVALID_ARG;
    }
    std::uint32_t status = VN_VARIABLE_TICKET_UNKNOWN;
    std::uint32_t outcome = VN_VARIABLE_OUTCOME_PENDING;
    engine->variables.QueryVariableTicket(desc->ticket, &status, &outcome);
    out->status = status;
    out->outcome =
        status == VN_VARIABLE_TICKET_FOUND ? outcome : 0u;
    out->reserved0 = 0;
    trace.U32(static_cast<std::uint32_t>(VN_OK))
        .U32(out->structSize)
        .U32(out->status)
        .U32(out->outcome)
        .U32(out->reserved0);
    return VN_OK;
    });
}

VnResult Vn_QueryVariable(const VnVariableQueryDescV1* desc,
                          VnVariableQueryResultV1* out) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    harken::TraceCallScribe trace =
        TraceQuery(engine, harken::kTraceCallQueryVariable);
    trace.U32(desc == nullptr ? 0u : desc->structSize)
        .U32(desc == nullptr ? 0u : desc->flags)
        .ObjectId(desc == nullptr ? VnObjectId{} : desc->variableId)
        .U64(desc == nullptr ? 0u :
             engine->trace != nullptr && harken::tracing::Active(engine->trace.get())
                 ? harken::tracing::RecordedEmitterHandle(engine->trace.get(), desc->emitter)
                 : desc->emitter)
        .U64(desc == nullptr ? 0u : desc->reserved0);
    if (desc == nullptr || out == nullptr ||
        desc->structSize != sizeof(VnVariableQueryDescV1) ||
        out->structSize != sizeof(VnVariableQueryResultV1) ||
        desc->flags != 0 || desc->reserved0 != 0) {
        trace.U32(static_cast<std::uint32_t>(VN_INVALID_ARG))
            .U32(0)
            .U32(0)
            .U32(0)
            .U32(0)
            .F32(0)
            .F32(0)
            .F32(0)
            .F32(0)
            .U32(0)
            .U32(0)
            .U64(0);
        return VN_INVALID_ARG;
    }
    VnResult result;
    if (desc->emitter != 0 && !engine->emitters.IsPublicLive(desc->emitter)) {
        *out = {};
        out->structSize = sizeof(VnVariableQueryResultV1);
        result = VN_STALE_HANDLE;
    } else {
        result = engine->variables.QueryVariable(
            desc->variableId, desc->emitter, engine->emitters, out);
    }
    trace.U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result)))
        .U32(out->structSize)
        .U32(out->kind)
        .U32(out->scope)
        .U32(out->writers)
        .F32(out->rangeMin)
        .F32(out->rangeMax)
        .F32(out->defaultValue)
        .F32(out->currentValue)
        .U32(out->hasEmitterOverride)
        .U32(out->pendingCount)
        .U64(out->executionFingerprint);
    return result;
    });
}

VnResult Vn_QueryAbiVersion(VnAbiVersionInfo* out) {
    if (out == nullptr || out->structSize != sizeof(VnAbiVersionInfo)) {
        return VN_INVALID_ARG;
    }
    out->major = VN_ABI_VERSION_MAJOR;
    out->minor = VN_ABI_VERSION_MINOR;
    return VN_OK;
}

VnResult Vn_QueryPackFormatVersion(VnPackFormatVersionInfo* out) {
    if (out == nullptr || out->structSize != sizeof(VnPackFormatVersionInfo)) {
        return VN_INVALID_ARG;
    }
    out->oldestReadable = HK_PACK_FORMAT_VERSION;
    out->newestReadable = HK_PACK_FORMAT_VERSION;
    return VN_OK;
}

VnResult Vn_QueryVariableCatalog(VnVariableCatalogInfoV1* out) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    if (out == nullptr || out->structSize != sizeof(VnVariableCatalogInfoV1) ||
        out->reserved0 != 0) {
        return VN_INVALID_ARG;
    }
    out->executionCatalogFingerprint =
        engine->variables.ExecutionCatalogFingerprint();
    out->sdkCatalogFingerprint = engine->variables.ApiCatalogFingerprint();
    return VN_OK;
    });
}

/* Spatial surface: listener pose, attenuation profiles, and per-voice
 * emitter facts are logic-side state consumed by the per-tick spatial
 * evaluation in Vn_Update — none of these calls touch the command queue
 * directly; their acoustic consequences travel as resolved parameter
 * commits at the next update. */

VnResult Vn_SetListener(VnVec3 pos, VnVec3 forward, VnVec3 up) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetListener)
        .Vec3(pos)
        .Vec3(forward)
        .Vec3(up);
    if (!std::isfinite(pos.x) || !std::isfinite(pos.y) ||
        !std::isfinite(pos.z) || !std::isfinite(forward.x) ||
        !std::isfinite(forward.y) || !std::isfinite(forward.z) ||
        !std::isfinite(up.x) || !std::isfinite(up.y) ||
        !std::isfinite(up.z)) {
        return VN_INVALID_ARG;
    }
    return engine->spatial.SetListener(pos, forward, up);
    });
}

VnResult Vn_SetListenerDistanceReference(VnEmitterHandle handle) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr || engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetListenerDistanceReference)
        .U64(engine->trace != nullptr && harken::tracing::Active(engine->trace.get())
                  ? harken::tracing::RecordedEmitterHandle(engine->trace.get(), handle)
                  : handle);
    return engine->spatial.SetListenerDistanceReference(handle, engine->emitters);
    });
}

VnResult Vn_RegisterAttenuation(VnAttenuationId id,
                                const VnAttenuationDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallRegisterAttenuation)
        .ObjectId(id)
        .AttenuationDesc(desc);
    return engine->spatial.RegisterProfile(id, desc);
    });
}

VnResult Vn_BindVoiceAttenuation(VnVoiceHandle handle,
                                 VnAttenuationId attenuationId) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallBindVoiceAttenuation)
        .U64(handle)
        .ObjectId(attenuationId);
    // A pending-start voice stages the bind (validated now against the same
    // VN_UNKNOWN_ID contract); applied at deferred start.
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (!engine->spatial.HasProfile(attenuationId)) {
        return VN_UNKNOWN_ID;
    }
    const std::uint64_t generation =
        engine->spatial.CurrentProfileGeneration(attenuationId);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        rec.hasAttenuation = true;
        rec.attenuationId = attenuationId;
        rec.attenuationGeneration = generation;
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        engine->parkRecords[resolved.ledgerSlot].spatial.attenuationId =
            attenuationId;
        engine->parkRecords[resolved.ledgerSlot].spatial.attenuationGeneration =
            generation;
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live != VN_OK) {
        return live;
    }
    return engine->spatial.BindVoice(render, attenuationId, generation);
    });
}

VnResult Vn_SetVoiceOrientation(VnVoiceHandle handle, VnVec3 forward) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetVoiceOrientation)
        .U64(handle)
        .Vec3(forward);
    // Precedence mirrors Vn_SetVoicePosition: the emitter-attachment refusal
    // (VN_EMITTER_ATTACHED — one owner per fact) outranks argument validation,
    // and below it a bad value is reported before a stale handle
    // (value-before-handle). A vector with no usable direction — zero length,
    // or components so large that even the double-domain length overflows —
    // defines no cone axis and is an invalid argument, not a representable
    // orientation. Pending checks the staged emitter; live the mirror's.
    const harken::VoiceLedger::Resolved resolved =
        engine->ledger.Classify(handle);
    if (resolved.kind == harken::VoiceLedger::HandleKind::Pending) {
        harken::PendingStartRecord& rec =
            engine->pendingStarts[resolved.ledgerSlot];
        if (engine->emitters.Context(rec.emitterHandle).spatialEmitter != 0) {
            return VN_EMITTER_ATTACHED;
        }
        if (!std::isfinite(forward.x) || !std::isfinite(forward.y) ||
            !std::isfinite(forward.z)) {
            return VN_INVALID_ARG;
        }
        const double lengthSq =
            static_cast<double>(forward.x) * forward.x +
            static_cast<double>(forward.y) * forward.y +
            static_cast<double>(forward.z) * forward.z;
        if (!std::isfinite(lengthSq) || !(lengthSq > 0.0)) {
            return VN_INVALID_ARG;
        }
        // A pending-start voice stages the orientation; applied at start.
        const double length = std::sqrt(lengthSq);
        rec.source.fwdX = static_cast<float>(forward.x / length);
        rec.source.fwdY = static_cast<float>(forward.y / length);
        rec.source.fwdZ = static_cast<float>(forward.z / length);
        return VN_OK;
    }
    if (resolved.kind == harken::VoiceLedger::HandleKind::Parked) {
        // Same precedence as live: attachment refusal, then value. Stored raw;
        // the return's SetVoiceOrientation normalizes it (as the direct-park
        // capture does).
        harken::ParkRecord& rec = engine->parkRecords[resolved.ledgerSlot];
        if (rec.spatial.emitterHandle != 0 &&
            engine->emitters.IsLive(rec.spatial.emitterHandle)) {
            return VN_EMITTER_ATTACHED;
        }
        if (!std::isfinite(forward.x) || !std::isfinite(forward.y) ||
            !std::isfinite(forward.z)) {
            return VN_INVALID_ARG;
        }
        const double lengthSq = static_cast<double>(forward.x) * forward.x +
                                static_cast<double>(forward.y) * forward.y +
                                static_cast<double>(forward.z) * forward.z;
        if (!std::isfinite(lengthSq) || !(lengthSq > 0.0)) {
            return VN_INVALID_ARG;
        }
        rec.spatial.fwdX = forward.x;
        rec.spatial.fwdY = forward.y;
        rec.spatial.fwdZ = forward.z;
        return VN_OK;
    }
    const VnVoiceHandle render =
        (resolved.kind == harken::VoiceLedger::HandleKind::Live)
            ? resolved.renderHandle
            : 0;
    const VnResult live = engine->voices.CheckLive(render);
    if (live == VN_OK) {
        const VnEmitterHandle attached =
            engine->spatial.AttachedEmitter(render);
        if (attached != 0 && engine->emitters.IsLive(attached)) {
            return VN_EMITTER_ATTACHED;
        }
    }
    if (!std::isfinite(forward.x) || !std::isfinite(forward.y) ||
        !std::isfinite(forward.z)) {
        return VN_INVALID_ARG;
    }
    const double lengthSq =
        static_cast<double>(forward.x) * forward.x +
        static_cast<double>(forward.y) * forward.y +
        static_cast<double>(forward.z) * forward.z;
    if (!std::isfinite(lengthSq) || !(lengthSq > 0.0)) {
        return VN_INVALID_ARG;
    }
    if (live != VN_OK) {
        return live;
    }
    return engine->spatial.SetVoiceOrientation(render, forward);
    });
}

/* Emitter surface: logic-side game objects that many voices follow. Creating,
 * destroying, and moving an emitter, and its local Variable overrides, are all
 * logic-side state consumed by the per-tick spatial fan-out and binding
 * evaluation in Vn_Update; none of these calls touch the audio thread. */

static VnResult CreateEmitterObserved(VnEmitterHandle* outHandle, uint32_t flags,
                                      bool extended) {
    harken::monitor::IdentityMutationScope identityMutation;
    if (outHandle == nullptr) return VN_INVALID_ARG;
    *outHandle = 0;
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    harken::TraceCallScribe trace =
        TraceStateful(engine, extended ? harken::kTraceCallCreateEmitterEx
                                      : harken::kTraceCallCreateEmitter);
    if (extended) trace.U32(flags);
    if (outHandle == nullptr) {
        return VN_INVALID_ARG;
    }
    VnEmitterHandle handle = 0;
    const auto result = engine->emitters.PrepareCreate(handle);
    if (result != VN_OK) {
        if (result == VN_NO_EMITTER) ++engine->noEmitterCount;
        trace.U64(0);
        return result;
    }
    if (!engine->monitorEmitters.PrepareSlot(handle) || !engine->variables.NoteEmitterCreated(handle)) {
        trace.U64(0);
        return VN_OUT_OF_MEMORY;
    }
    engine->emitters.PublishCreate(handle, (flags & VN_EMITTER_CREATE_STATE_ONLY) != 0);
    engine->monitorEmitters.NoteCreated(handle);
    *outHandle = handle;
    if (engine->trace != nullptr && harken::tracing::Active(engine->trace.get())) {
        harken::tracing::RememberEmitterHandle(engine->trace.get(), handle);
        trace.U64(harken::tracing::RecordedEmitterHandle(engine->trace.get(), handle));
    }
    return VN_OK;

    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }}

VnResult Vn_CreateEmitter(VnEmitterHandle* outHandle) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    return CreateEmitterObserved(outHandle, 0, false);
    });
}

VnResult Vn_CreateEmitterEx(const VnEmitterCreateDescV1* desc,
                          VnEmitterHandle* outHandle) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (outHandle == nullptr) return VN_INVALID_ARG;
    *outHandle = 0;
    if (desc == nullptr || desc->structSize != sizeof(VnEmitterCreateDescV1) ||
        (desc->flags & ~VN_EMITTER_CREATE_STATE_ONLY) != 0 ||
        desc->reserved0 != 0) return VN_INVALID_ARG;
    return CreateEmitterObserved(outHandle, desc->flags, true);
    });
}

VnResult Vn_DestroyEmitter(VnEmitterHandle handle) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    harken::monitor::IdentityMutationScope identityMutation;
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    harken::VariableOperationScope variableOperation(engine);
    TraceStateful(engine, harken::kTraceCallDestroyEmitter).U64(engine->trace != nullptr && harken::tracing::Active(engine->trace.get())
                  ? harken::tracing::RecordedEmitterHandle(engine->trace.get(), handle)
                  : handle);
    // Detach is lazy: attached voices keep playing — the spatializer freezes
    // each at its last emitter-derived pose on the next update and Variable
    // reads fall back to global — because the handle no longer resolves live.
    if (!engine->emitters.IsPublicLive(handle)) {
        return VN_STALE_HANDLE;
    }
    if (!harken::CancelActionDeferred(
            *engine, harken::ActionDeferredCancelMatch::Emitter, handle,
            harken::ActionTerminalReason::TargetGone)) {
        engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return VN_RUNTIME_RECREATE_REQUIRED;
    }
    if (!engine->CancelInitialSelectionBatchesForEmitter(handle) || !engine->emitters.Destroy(handle)) {
        engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return VN_RUNTIME_RECREATE_REQUIRED;
    }
    engine->spatial.NoteEmitterDestroyed(handle);
    (void)engine->actionCooldowns.RemoveEmitter(handle);
    engine->queueCheckpoints.RetireEmitter(static_cast<std::uint32_t>(handle), static_cast<std::uint32_t>(handle >> 32));
    engine->selectionMemory.RetireEmitter(
        static_cast<std::uint32_t>(handle),
        static_cast<std::uint32_t>(handle >> 32));
    engine->variables.NoteEmitterDestroyed(*engine, handle);
    // The fallback-to-global flip is a latent input change for every
    // binding on the attached voices: mark their targets pending-input so
    // an active deferral's reservation covers the demand the next
    // evaluation realizes.
    engine->params.NoteEmitterDetached(handle);
    engine->monitorEmitters.NoteDestroyed(handle);
    return VN_OK;
    });
}

VnResult Vn_SetEmitterPosition(VnEmitterHandle handle, VnVec3 position) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetEmitterPosition)
        .U64(engine->trace != nullptr && harken::tracing::Active(engine->trace.get())
                  ? harken::tracing::RecordedEmitterHandle(engine->trace.get(), handle)
                  : handle)
        .Vec3(position);
    if (!std::isfinite(position.x) || !std::isfinite(position.y) ||
        !std::isfinite(position.z)) {
        return VN_INVALID_ARG;
    }
    if (!engine->emitters.IsPublicLive(handle)) return VN_STALE_HANDLE;
    if (engine->emitters.Context(handle).spatialEmitter == 0)
        return VN_CAPABILITY_UNAVAILABLE;
    return engine->emitters.SetPosition(handle, position.x, position.y,
                                        position.z)
               ? VN_OK
               : VN_STALE_HANDLE;
    });
}

VnResult Vn_SetEmitterDistanceScale(VnEmitterHandle handle, float scale) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr || engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetEmitterDistanceScale)
        .U64(engine->trace != nullptr && harken::tracing::Active(engine->trace.get())
                  ? harken::tracing::RecordedEmitterHandle(engine->trace.get(), handle)
                  : handle)
        .F32(scale);
    if (!std::isfinite(scale) || !(scale > 0.0f)) {
        return VN_INVALID_ARG;
    }
    if (!engine->emitters.IsPublicLive(handle)) return VN_STALE_HANDLE;
    if (engine->emitters.Context(handle).spatialEmitter == 0)
        return VN_CAPABILITY_UNAVAILABLE;
    return engine->emitters.SetDistanceScale(handle, scale) ? VN_OK : VN_STALE_HANDLE;
    });
}

VnResult Vn_SetEmitterOrientation(VnEmitterHandle handle, VnVec3 forward) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetEmitterOrientation)
        .U64(engine->trace != nullptr && harken::tracing::Active(engine->trace.get())
                  ? harken::tracing::RecordedEmitterHandle(engine->trace.get(), handle)
                  : handle)
        .Vec3(forward);
    if (!std::isfinite(forward.x) || !std::isfinite(forward.y) ||
        !std::isfinite(forward.z)) {
        return VN_INVALID_ARG;
    }
    // Normalize on the logic side (double domain: finite components near
    // FLT_MAX overflow float products) so the stored axis is unit length and
    // the per-tick fan-out never renormalizes.
    const double lengthSq = static_cast<double>(forward.x) * forward.x +
                            static_cast<double>(forward.y) * forward.y +
                            static_cast<double>(forward.z) * forward.z;
    if (!std::isfinite(lengthSq) || !(lengthSq > 0.0)) {
        return VN_INVALID_ARG;
    }
    const double len = std::sqrt(lengthSq);
    const float fx = static_cast<float>(forward.x / len);
    const float fy = static_cast<float>(forward.y / len);
    const float fz = static_cast<float>(forward.z / len);
    if (!engine->emitters.IsPublicLive(handle)) return VN_STALE_HANDLE;
    if (engine->emitters.Context(handle).spatialEmitter == 0)
        return VN_CAPABILITY_UNAVAILABLE;
    return engine->emitters.SetOrientation(handle, fx, fy, fz)
               ? VN_OK
               : VN_STALE_HANDLE;
    });
}

static VnResult StopEmitterObserved(VnEmitterHandle handle, uint32_t fadeMs,
                                  const harken::MonitorControlCause& cause) {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    harken::VariableOperationScope variableOperation(engine);
    TraceStateful(engine, harken::kTraceCallStopEmitter)
        .U64(engine->trace != nullptr && harken::tracing::Active(engine->trace.get())
                  ? harken::tracing::RecordedEmitterHandle(engine->trace.get(), handle)
                  : handle)
        .U32(fadeMs);
    if (!engine->emitters.IsPublicLive(handle)) {
        return VN_STALE_HANDLE;
    }
    if (StopTargetSetTouchesGuardedVoice(
            *engine,
            [&](VnVoiceHandle render) {
                return engine->params.EmitterHandleOf(render) == handle;
            },
            [&](std::uint32_t, const harken::PendingStartRecord& rec) {
                return rec.emitterHandle == handle;
            },
            [&](std::uint32_t, const harken::ParkRecord& rec) {
                return rec.stateEmitter == handle;
            })) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // Count the live attached voices first so the whole set of stops is
    // admitted atomically: a command queue that cannot hold them all refuses
    // with zero stops issued (retry after a pump), matching the all-or-nothing
    // shape of the other multi-command paths.
    std::uint32_t attachedLive = 0;
    engine->ledger.ForEachLive([&](VnVoiceHandle render, std::uint32_t,
                                   std::uint64_t, bool) {
        if (engine->params.EmitterHandleOf(render) == handle) {
            ++attachedLive;
        }
    });
    CapturedGroupStop group;
    const VnResult playables = StopEmitterPlayablesCore(*engine, handle, fadeMs, attachedLive, cause, group);
    if (playables != VN_OK) return playables;
    std::uint32_t stopBatchCount = 0;
    if (!group.Publish(*engine, cause)) engine->ledger.ForEachLive([&](VnVoiceHandle render, std::uint32_t,
                                   std::uint64_t, bool) {
        if (engine->params.EmitterHandleOf(render) != handle) {
            return;
        }
        harken::CommandRecord stop{};
        stop.opcode = harken::kOpcodeStop;
        stop.payload.stop.handle = render;
        stop.payload.stop.fadeMs = fadeMs;
        engine->ledger.MarkTerminating(render, cause);
        engine->playLedBatchScratch[stopBatchCount++] = stop;
    });
    if (stopBatchCount != 0) {
        harken::CommandRecord& first = engine->playLedBatchScratch[0];
        first.payload.stop.batch = {};
        first.payload.stop.batch.batchVersion = harken::kPlayLedBatchVersion;
        first.payload.stop.batch.batchKind =
            harken::PlayLedBatchKind::EmitterStop;
        first.payload.stop.batch.batchCommandCount = stopBatchCount;
        const bool published = engine->commands.TryPushBatch(
            engine->playLedBatchScratch.data(), stopBatchCount);
        assert(published);
    }
    if (engine->runtimeRecreateRequired) return VN_RUNTIME_RECREATE_REQUIRED;
    // Pending-start voices attached to this emitter never claimed a slot:
    // cancel them (their deferred start is abandoned and staged effects are
    // released), just as Vn_Stop cancels a pending voice.
    for (auto& rec : engine->pendingStarts) {
        const auto slot = engine->pendingStarts.IndexOf(rec);
        if (rec.active && rec.emitterHandle == handle) {
            CancelPendingStart(*engine, slot, fadeMs, cause);
        }
    }
    // Parked voices attached to this emitter hold no render slot: end them
    // directly (command-free), so a parked voice is reached by the same stop.
    for (auto& rec : engine->parkRecords) {
        const auto slot = engine->parkRecords.IndexOf(rec);
        if (rec.active && rec.stateEmitter == handle) {
            EndParkedVoice(*engine, slot, engine->ledger.PublicHandleForSlot(slot),
                           fadeMs, cause);
        }
    }
    return VN_OK;

    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }}

static VnResult SetEmitterValueObserved(VnEmitterHandle handle, VnVariableId variableId,
                            float value, const harken::MonitorRequestContext& request) {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->runtimeTransportResetActive) {
        return VN_BACKPRESSURE;
    }
    harken::VariableOperationScope variableOperation(engine);
    harken::TraceCallScribe trace =
        TraceStateful(engine, harken::kTraceCallSetEmitterValue);
    trace.U64(engine->trace != nullptr && harken::tracing::Active(engine->trace.get())
                  ? harken::tracing::RecordedEmitterHandle(engine->trace.get(), handle)
                  : handle)
        .ObjectId(variableId)
        .F32(value)
        .U32(0);
    const harken::VariableCallObservation observation =
        ObserveVariableCall(*engine);
    const harken::VariableAcceptResult accepted = [&]() {
        if (!engine->emitters.IsPublicLive(handle)) {
            harken::VariableAcceptResult refused{};
            refused.result = VN_STALE_HANDLE;
            return refused;
        }
        return engine->variables.AcceptEmitter(handle, variableId, value, observation,
                                                engine->emitters, engine->params);
    }();
    trace.U64(accepted.observation.world)
        .U64(accepted.observation.transport)
        .U64(accepted.observation.publicationFrontierFrame)
        .U64(accepted.observation.requestedEffectiveFrame)
        .U64(accepted.ticket.sequence)
        .U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(accepted.result)))
        .U32(0);
    if (accepted.result == VN_OK)
        engine->variables.BindMonitorRequest(accepted, request,
            engine->monitorEmitters.CaptureOrigin(handle), engine->CurrentProjectId());
    return accepted.result;

    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }}

static VnResult SetEmitterValuesObserved(VnEmitterHandle emitter,
                             const VnVariableBatchDescV1* desc,
                             VnVariableTicketV1* outTicket,
                             const harken::MonitorRequestContext& request) {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->runtimeTransportResetActive) {
        return VN_BACKPRESSURE;
    }
    harken::VariableOperationScope variableOperation(engine);
    harken::TraceCallScribe trace =
        TraceStateful(engine, harken::kTraceCallSetEmitterValues);
    trace.U64(engine->trace != nullptr && harken::tracing::Active(engine->trace.get())
                  ? harken::tracing::RecordedEmitterHandle(engine->trace.get(), emitter)
                  : emitter);
    TraceVariableBatch(trace, desc);
    if (!VariableBatchDescUsable(desc)) {
        harken::VariableAcceptResult refused{};
        refused.result = VN_INVALID_ARG;
        TraceVariableAccept(trace, refused);
        return VN_INVALID_ARG;
    }
    const harken::VariableCallObservation observation =
        ObserveVariableCall(*engine);
    const harken::VariableAcceptResult accepted = [&]() {
        if (!engine->emitters.IsPublicLive(emitter)) {
            harken::VariableAcceptResult refused{};
            refused.result = VN_STALE_HANDLE;
            return refused;
        }
        return engine->variables.AcceptEmitterBatch(
            emitter, desc->writes, desc->writeCount, observation,
            engine->emitters, engine->params);
    }();
    TraceVariableAccept(trace, accepted);
    FillVariableTicket(accepted, outTicket);
    if (accepted.result == VN_OK)
        engine->variables.BindMonitorRequest(accepted, request,
            engine->monitorEmitters.CaptureOrigin(emitter), engine->CurrentProjectId());
    return accepted.result;

    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }}

/* Action surface: designer-authored Step lists fired from game code. All
 * logic thread only; the audio thread never sees an Action. */

static VnResult PostActionObserved(const VnPostActionDesc* desc,
                       VnActionFiringHandle* outFiring,
                       const harken::MonitorRequestContext& request,
                       harken::monitor::RequestObservation* observation,
                       harken::detail::ActionAdmissionValidator validator, const void* context, std::uint64_t ownerPackStableId) {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    return harken::detail::PostActionWithValidation(
        desc, outFiring, validator, context, true, request, observation, ownerPackStableId);
}

} // extern "C"

bool harken::detail::DirectWorldHasActionProgram(VnActionId actionId) noexcept {
    if (harken::IsNull(actionId))
        return false;
    harken::Engine* engine = harken::detail::ActiveEngine();
    if (engine == nullptr)
        return false;
    return FindCanonicalActionProgram(*engine, actionId) != nullptr;
}

namespace harken_api {

} // namespace

VnResult harken::detail::PostActionWithValidation(
    const VnPostActionDesc* desc, VnActionFiringHandle* outFiring,
    ActionAdmissionValidator validator, const void* context,
    bool journalCall, const MonitorRequestContext& request, monitor::RequestObservation* observation,
    std::uint64_t ownerPackStableId) {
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

        const auto result = SubmitImmediateAction(engine, desc, outFiring, validator, context,
                                                  request, ownerPackStableId, trace);
        if (result == VN_OK && !engine->runtimeRecreateRequired)
            engine->AcceptSourceCommandPublications();
        if (journalCall) {
            trace.U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result)))
                .U64(result == VN_OK ? *outFiring : 0);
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

namespace harken_api {

} // namespace

extern "C" {

static VnResult StopActionObserved(VnActionFiringHandle firing,
                             uint32_t fadeMs, const harken::MonitorControlCause& cause) {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
        harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr || engine->callbackFatalSticky) {
            return VN_NOT_INITIALIZED;
        }
        harken::VariableOperationScope variableOperation(engine);
        harken::TraceCallScribe trace =
            TraceStateful(engine, harken::kTraceCallStopActionFiring);
        trace.U32(1).U64(firing).U32(fadeMs);

        VnResult result = VN_DEVICE_ERROR;
        try {
            result = [&]() -> VnResult {
                harken::ActionFiringSnapshot snapshot{};
                if (!engine->actionFirings.Capture(firing, &snapshot)) {
                    return VN_STALE_HANDLE;
                }
                if (snapshot.parent != 0) {
                    return VN_IN_USE;
                }
                if (snapshot.state ==
                        harken::ActionFiringState::TerminalRetained ||
                    snapshot.state == harken::ActionFiringState::Stopping) {
                    return VN_OK;
                }

                std::uint32_t scratchCount = 0;
                std::uint32_t treePlayableCount = 0;
                for (harken::EnginePlayableServiceRow& row :
                     engine->playableServices) {
                    if (row.phase == harken::EnginePlayableStartPhase::Free) {
                        continue;
                    }

                    const bool treeCancellation =
                        !row.parentService.Valid() && !row.partitionRetiring &&
                        engine->actionFirings.BelongsToTree(
                            firing, row.Invocation().actionFiring);
                    harken::PlayableRetirementObserver observer{};
                    if (!row.parentService.Valid()) observer = row.Invocation().pendingStopRetirement;
                    const bool treeObserver =
                        (observer.actionFiring != 0 ||
                         engine->playableInstances.CaptureRetirementObserver(
                            row.rootInstance, &observer)) &&
                        engine->actionFirings.BelongsToTree(
                            firing, observer.actionFiring);
                    if (!treeCancellation && !treeObserver) {
                        continue;
                    }
                    if (scratchCount >=
                        engine->actionStopScratch.size()) {
                        return VN_DEVICE_ERROR;
                    }
                    harken::EngineActionStopScratch& scratch =
                        engine->actionStopScratch[scratchCount++];
                    scratch = {};
                    scratch.row = &row;
                    scratch.retirementObserver = observer;
                    scratch.treeCancellation = treeCancellation;
                    scratch.treeObserver = treeObserver;
                    treePlayableCount += treeCancellation ? 1u : 0u;
                }

                std::uint32_t reportedTreePlayableCount = 0;
                if (!engine->actionFirings.TreeLivePlayableCount(
                        firing, &reportedTreePlayableCount) ||
                    reportedTreePlayableCount != treePlayableCount) {
                    return VN_DEVICE_ERROR;
                }

                std::uint32_t requiredCancellationCount = 0;
                std::uint32_t totalCommandCount = 0;
                for (std::uint32_t index = 0; index < scratchCount;
                     ++index) {
                    harken::EngineActionStopScratch& scratch =
                        engine->actionStopScratch[index];
                    if (!scratch.treeCancellation ||
                        scratch.row == nullptr) {
                        continue;
                    }
                    std::uint32_t commandCount = 0;
                    bool cancellationRequired = false;
                    const harken::PlayableControlStatus status =
                        harken::BeginPlayableCancellation(
                            *engine, scratch.row->rootInstance, fadeMs,
                            harken::PlayableCancellationIntent::Stop, true,
                            &commandCount, true,
                            &cancellationRequired);
                    if (status ==
                        harken::PlayableControlStatus::Backpressure) {
                        return VN_BACKPRESSURE;
                    }
                    if (status != harken::PlayableControlStatus::Ok ||
                        totalCommandCount > UINT32_MAX - commandCount) {
                        return VN_DEVICE_ERROR;
                    }
                    scratch.commandCount = commandCount;
                    scratch.treeCancellationRequired =
                        cancellationRequired;
                    totalCommandCount += commandCount;
                    requiredCancellationCount +=
                        cancellationRequired ? 1u : 0u;
                }
                if (!engine->playableInstances.CanBumpScheduleEpochs(
                        requiredCancellationCount) ||
                    !AdmitCommandBatch(*engine, totalCommandCount)) {
                    engine->commands.NoteBackpressure();
                    return VN_BACKPRESSURE;
                }

                bool invariantFailed = false;
                for (auto& operation : engine->authoredStopRoots) {
                    if (operation.committed && operation.operation &&
                        engine->actionFirings.BelongsToTree(
                            firing, operation.operation->Identity().actionFiring)) {
                        CancelAuthoredStopOperation(*engine, operation);
                    }
                }
                for (std::uint32_t index = 0; index < scratchCount;
                     ++index) {
                    harken::EngineActionStopScratch& scratch =
                        engine->actionStopScratch[index];
                    if (scratch.treeObserver) {
                        auto& pending = scratch.row->Invocation().pendingStopRetirement;
                        if (!scratch.row->parentService.Valid() &&
                            pending.actionFiring == scratch.retirementObserver.actionFiring &&
                            pending.actionExecutionOrdinal == scratch.retirementObserver.actionExecutionOrdinal) {
                            pending = {};
                        } else if (!engine->playableInstances.DetachRetirementObserver(
                            scratch.row->rootInstance,
                            scratch.retirementObserver)) {
                            invariantFailed = true;
                        }
                    }
                }
                for (auto& operation : engine->authoredStopRoots) {
                    if (operation.committed && operation.operation && operation.cancellation.Valid() &&
                        engine->actionFirings.BelongsToTree(
                            firing, operation.operation->Identity().actionFiring)) {
                        (void)engine->playableInstances.CancelDelayedCancellation(&operation.cancellation);
                    }
                }
                for (std::uint32_t index = 0; index < scratchCount;
                     ++index) {
                    harken::EngineActionStopScratch& scratch =
                        engine->actionStopScratch[index];
                    if (!scratch.treeCancellation ||
                        !scratch.treeCancellationRequired) {
                        continue;
                    }
                    const harken::PlayableControlStatus status =
                        harken::BeginPlayableCancellation(
                            *engine, scratch.row->rootInstance, fadeMs,
                            harken::PlayableCancellationIntent::Stop, false,
                            nullptr, true, nullptr, false, false, cause);
                    if (status != harken::PlayableControlStatus::Ok) {
                        invariantFailed = true;
                    }
                }
                if (!engine->actionFirings.MarkTreeStopping(
                        firing,
                        harken::ActionTerminalReason::StopRequested, cause)) {
                    invariantFailed = true;
                }
                if (!harken::CancelActionDeferredTree(*engine, firing)) {
                    invariantFailed = true;
                }
                if (invariantFailed) {
                    engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    return VN_RUNTIME_RECREATE_REQUIRED;
                }
                return VN_OK;
            }();
        } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
            result = VN_DEVICE_ERROR;
        }
        trace.U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result)));
        return result;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }
}

static VnResult StopAllObserved(uint32_t fadeMs, const harken::MonitorControlCause& cause) {
    try {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
        harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr || engine->callbackFatalSticky) {
            return VN_NOT_INITIALIZED;
        }
        harken::VariableOperationScope variableOperation(engine);
        TraceStateful(engine, harken::kTraceCallStopAll).U32(fadeMs);
        return StopAllCore(*engine, fadeMs, cause);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_DEVICE_ERROR;
    }
}

VnResult Vn_QueryActionFiring(VnActionFiringHandle firing,
                              VnActionFiringInfo* outInfo) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        if (outInfo == nullptr ||
            outInfo->structSize != sizeof(VnActionFiringInfo)) {
            return VN_INVALID_ARG;
        }
        ResetActionFiringInfo(outInfo);
        harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr || engine->callbackFatalSticky) {
            return VN_NOT_INITIALIZED;
        }
        harken::TraceCallScribe trace =
            TraceQuery(engine, harken::kTraceCallQueryActionFiring);
        trace.U32(1).U64(firing).U32(sizeof(VnActionFiringInfo));

        VnResult result = VN_DEVICE_ERROR;
        try {
            result = [&]() -> VnResult {
                harken::ActionFiringSnapshot snapshot{};
                if (!engine->actionFirings.Capture(firing, &snapshot)) {
                    return VN_STALE_HANDLE;
                }
                outInfo->state =
                    static_cast<std::uint32_t>(snapshot.state);
                outInfo->outcome =
                    static_cast<std::uint32_t>(snapshot.outcome);
                outInfo->terminalReason =
                    static_cast<std::uint32_t>(snapshot.terminalReason);
                outInfo->actionId = snapshot.actionId;
                outInfo->worldGeneration = snapshot.worldGeneration;
                outInfo->acceptedLogicSequence =
                    snapshot.acceptedLogicSequence;
                outInfo->parentFiring = snapshot.parent;
                outInfo->directStepCount = snapshot.directStepCount;
                outInfo->directStepTerminalCount =
                    snapshot.directStepTerminalCount;
                outInfo->childFiringCount = snapshot.childFiringCount;
                outInfo->livePlayableCount = snapshot.livePlayableCount;
                return VN_OK;
            }();
        } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
            ResetActionFiringInfo(outInfo);
            result = VN_DEVICE_ERROR;
        }
        trace.U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result)))
            .U32(outInfo->structSize)
            .U32(outInfo->state)
            .U32(outInfo->outcome)
            .U32(outInfo->terminalReason)
            .ObjectId(outInfo->actionId)
            .U64(outInfo->worldGeneration)
            .U64(outInfo->acceptedLogicSequence)
            .U64(outInfo->parentFiring)
            .U32(outInfo->directStepCount)
            .U32(outInfo->directStepTerminalCount)
            .U32(outInfo->childFiringCount)
            .U32(outInfo->livePlayableCount);
        return result;
    });
}

VnResult Vn_SeekActionFiring(const VnActionSeekDescV1* desc,
                             VnActionSeekTicket* outTicket) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        if (outTicket != nullptr) {
            *outTicket = 0;
        }
        if (desc == nullptr || outTicket == nullptr ||
            desc->structSize != sizeof(VnActionSeekDescV1) ||
            desc->flags != 0 || desc->reserved0 != 0 || desc->firing == 0 ||
            !std::isfinite(desc->positionMs) ||
            (desc->mode != VN_ACTION_SEEK_ABSOLUTE &&
             desc->mode != VN_ACTION_SEEK_RELATIVE)) {
            return VN_INVALID_ARG;
        }
        if (desc->mode == VN_ACTION_SEEK_ABSOLUTE &&
            desc->positionMs < 0.0) {
            return VN_INVALID_ARG;
        }
        if (harken::detail::CanonicalSetMutationBlocked()) return VN_IN_USE;
        harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr || engine->callbackFatalSticky) {
            return VN_NOT_INITIALIZED;
        }
        harken::VariableOperationScope variableOperation(engine);
        harken::TraceCallScribe trace =
            TraceStateful(engine, harken::kTraceCallSeekActionFiring);
        trace.U32(1)
            .U32(desc->structSize)
            .U32(desc->flags)
            .U64(desc->firing)
            .F64(desc->positionMs)
            .U32(desc->mode)
            .U32(desc->reserved0);

        VnResult result = VN_DEVICE_ERROR;
        try {
            result = [&]() -> VnResult {
        harken::ActionFiringSnapshot firing{};
        if (!engine->actionFirings.Capture(desc->firing, &firing)) {
            return VN_STALE_HANDLE;
        }
        if (firing.parent != 0) return VN_IN_USE;
        if (firing.state != harken::ActionFiringState::Active) {
            return VN_STALE_HANDLE;
        }
        std::uint32_t deferredCount = 0;
        if (!engine->actionFirings.TreeOwnedDeferredCount(
                desc->firing, &deferredCount)) {
            return VN_STALE_HANDLE;
        }
        if (deferredCount != 0) return VN_CAPABILITY_UNAVAILABLE;
        if (engine->actionSeeks.HasOutstanding(desc->firing)) {
            return VN_IN_USE;
        }

        std::uint32_t targetCount = 0;
        for (const harken::EnginePlayableServiceRow& row :
             engine->playableServices) {
            if (row.phase == harken::EnginePlayableStartPhase::Free ||
                !row.InvocationValid() ||
                !engine->actionFirings.BelongsToTree(
                    desc->firing, row.Invocation().actionFiring)) {
                continue;
            }
            if (row.parentService.Valid() ||
                row.root.kind != harken::PlayableKindV1::Sound ||
                row.selectionCount != 0 || row.queueMode ||
                row.phase != harken::EnginePlayableStartPhase::Started ||
                row.controlLifecycle !=
                    harken::PlayableControlLifecycle::Active ||
                row.renderHandle == 0) {
                return VN_CAPABILITY_UNAVAILABLE;
            }
            if (!engine->voices.IsAlive(row.renderHandle)) {
                return VN_STALE_HANDLE;
            }
            if (targetCount >= engine->actionSeekCommandScratch.size()) {
                return VN_DEVICE_ERROR;
            }
            if (engine->actionSeekPreparationScratch.size() == targetCount)
                engine->actionSeekPreparationScratch.emplace_back();
            harken::EngineActionSeekPreparation& preparation =
                engine->actionSeekPreparationScratch[targetCount];
            preparation = {};
            std::uint32_t sourceSampleRate = 0;
            std::uint64_t sourceFrameCount = 0;
            const RetainedTimelineVoiceInstallBorrow install{*engine, row};
            if (install.Status() != VN_OK) return install.Status();
            const auto& voice = *install.Input().facts;
            if (voice.streamed) {
                if (desc->mode != VN_ACTION_SEEK_ABSOLUTE ||
                    voice.loopCount != 1u) {
                    return VN_CAPABILITY_UNAVAILABLE;
                }
                harken::StreamManager::StreamFacts facts{};
                std::uint64_t oldRingToken = 0;
                if (!engine->streams.FactsForFileIndex(
                        voice.streamFileIndex, &facts) ||
                    facts.contentRevision !=
                        voice.streamContentRevision ||
                    facts.sampleRate != voice.streamSampleRate ||
                    facts.channelCount != voice.streamChannelCount ||
                    facts.frameCount != voice.streamFrameCount ||
                    !engine->voices.CaptureStreamRingToken(
                        row.renderHandle, &oldRingToken)) {
                    return VN_STALE_HANDLE;
                }
                preparation.streamed = true;
                preparation.streamFileIndex = facts.fileIndex;
                preparation.streamContentRevision = facts.contentRevision;
                preparation.expectedOldRingToken = oldRingToken;
                preparation.sourceFrameCount = facts.frameCount;
                preparation.sourceSampleRate = facts.sampleRate;
                sourceSampleRate = facts.sampleRate;
                sourceFrameCount = facts.frameCount;
            } else {
                harken::PCMView media = voice.capturedMedia;
                if (!media.Valid() &&
                    row.Invocation().packLease.leaseToken != 0) {
                    if (engine->packs.LookupExactClosure(
                            row.Invocation().packLease.resourceClosureToken,
                            row.leaf.stableId, engine->registry, &media) !=
                        VN_OK) {
                        return VN_STALE_HANDLE;
                    }
                } else if (!media.Valid()) {
                    media = engine->registry.Lookup(row.leaf.stableId);
                }
                if (!media.Valid() ||
                    media.contentRevision != (voice.capturedMedia.Valid() ?
                        voice.capturedMedia.contentRevision : row.leaf.contentRevision)) {
                    return VN_STALE_HANDLE;
                }
                sourceSampleRate = media.sampleRate;
                sourceFrameCount = media.frames;
            }
            if (sourceSampleRate == 0 || sourceFrameCount == 0) {
                return VN_DEVICE_ERROR;
            }

            const long double framesExact =
                static_cast<long double>(desc->positionMs) *
                static_cast<long double>(sourceSampleRate) / 1000.0L;
            const long double roundedMagnitude =
                std::floor(std::fabs(framesExact) + 0.5L);
            // INT64_MAX can round to 2^63 in floating point; use the exact bound.
            if (!std::isfinite(roundedMagnitude) ||
                roundedMagnitude >= std::ldexp(1.0L, 63)) {
                return VN_INVALID_ARG;
            }
            if (desc->mode == VN_ACTION_SEEK_ABSOLUTE) {
                const long double durationMs =
                    static_cast<long double>(sourceFrameCount) * 1000.0L /
                    static_cast<long double>(sourceSampleRate);
                if (static_cast<long double>(desc->positionMs) > durationMs) {
                    return VN_INVALID_ARG;
                }
            }
            const auto rounded = static_cast<std::int64_t>(roundedMagnitude);
            const std::int64_t frameValue =
                desc->positionMs < 0.0 ? -rounded : rounded;

            harken::CommandRecord& command =
                engine->actionSeekCommandScratch[targetCount];
            command = {};
            command.opcode = harken::kOpcodeSeekVoice;
            command.payload.seekVoice.handle = row.renderHandle;
            command.payload.seekVoice.frameValue = frameValue;
            command.payload.seekVoice.mode = desc->mode;
            command.payload.seekVoice.batchOrdinal = targetCount;
            command.payload.seekVoice.streamHandoffToken = 0;
            ++targetCount;
        }
        if (targetCount == 0) return VN_NO_VOICE;
        if (targetCount > engine->mixer.MaxCommandsPerQuantum()) {
            return VN_CAPABILITY_UNAVAILABLE;
        }
        if (!AdmitCommandBatch(*engine, targetCount)) {
            engine->commands.NoteBackpressure();
            return VN_BACKPRESSURE;
        }

        harken::CommandQueue::BatchReservation reservation{};
        if (!engine->commands.ReserveBatch(targetCount, &reservation)) {
            return VN_BACKPRESSURE;
        }
        harken::LogicCommitSequence sequence = 0;
        if (engine->logicCommits.TryIssue(&sequence) !=
            harken::LogicCommitCoordinator::IssueStatus::Issued) {
            engine->commands.CancelReservedBatch(&reservation);
            return VN_RUNTIME_RECREATE_REQUIRED;
        }
        VnActionSeekTicket ticket = 0;
        if (!engine->actionSeeks.Prepare(desc->firing, targetCount, sequence,
                                         &ticket)) {
            engine->commands.CancelReservedBatch(&reservation);
            return VN_NO_VOICE;
        }
        const auto rollbackHandoffs = [&]() noexcept {
            for (std::uint32_t index = 0; index < targetCount; ++index) {
                const std::uint64_t token = engine->actionSeekCommandScratch[
                    index].payload.seekVoice.streamHandoffToken;
                if (token != 0) {
                    (void)engine->streamSeekHandoffs.Abandon(token);
                    engine->actionSeekCommandScratch[index]
                        .payload.seekVoice.streamHandoffToken = 0;
                }
            }
        };
        for (std::uint32_t index = 0; index < targetCount; ++index) {
            auto& seek =
                engine->actionSeekCommandScratch[index].payload.seekVoice;
            seek.ticket = ticket;
            seek.batchCommandCount = targetCount;
            const harken::EngineActionSeekPreparation& preparation =
                engine->actionSeekPreparationScratch[index];
            if (!preparation.streamed) continue;

            const std::uint64_t prebufferFrames64 =
                (static_cast<std::uint64_t>(engine->config.prebufferMs) *
                     preparation.sourceSampleRate +
                 999u) /
                1000u;
            const std::uint32_t prebufferFrames =
                static_cast<std::uint32_t>(std::min<std::uint64_t>(
                    prebufferFrames64,
                    (std::numeric_limits<std::uint32_t>::max)()));
            std::uint32_t streamSlot = UINT32_MAX;
            harken::StreamRing* replacementRing = nullptr;
            std::uint64_t replacementRingToken = 0;
            const VnResult prepared =
                engine->streams.FreeSlotCount() <=
                        engine->pendingStreamReservations
                    ? VN_BACKPRESSURE
                    : engine->streams.PrepareSeekSlot(
                          preparation.streamFileIndex,
                          preparation.streamContentRevision,
                          static_cast<std::uint64_t>(seek.frameValue),
                          prebufferFrames, &streamSlot, &replacementRing,
                          &replacementRingToken);
            if (prepared != VN_OK) {
                rollbackHandoffs();
                engine->commands.CancelReservedBatch(&reservation);
                (void)engine->actionSeeks.Abandon(ticket);
                if (prepared == VN_BACKPRESSURE) {
                    engine->commands.NoteBackpressure();
                }
                return prepared;
            }
            std::uint64_t handoffToken = 0;
            if (!engine->streamSeekHandoffs.Prepare(
                    ticket, seek.handle,
                    preparation.expectedOldRingToken, replacementRing,
                    replacementRingToken, preparation.streamFileIndex,
                    preparation.streamContentRevision,
                    static_cast<std::uint64_t>(seek.frameValue),
                    preparation.sourceFrameCount,
                    preparation.sourceSampleRate,
                    std::min(prebufferFrames, replacementRing->capacity),
                    &handoffToken)) {
                (void)engine->streams.RetirePreparedSlot(
                    replacementRing, replacementRingToken);
                rollbackHandoffs();
                engine->commands.CancelReservedBatch(&reservation);
                (void)engine->actionSeeks.Abandon(ticket);
                return VN_BACKPRESSURE;
            }
            seek.streamHandoffToken = handoffToken;
        }
        if (!engine->actionSeeks.Commit(ticket)) {
            rollbackHandoffs();
            engine->commands.CancelReservedBatch(&reservation);
            (void)engine->actionSeeks.Abandon(ticket);
            return VN_DEVICE_ERROR;
        }
        engine->commands.CommitPreparedBatch(
            &reservation, engine->actionSeekCommandScratch.data());
        *outTicket = ticket;
        return VN_OK;
            }();
        } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
            result = VN_DEVICE_ERROR;
        }
        trace.U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result))).U64(*outTicket);
        return result;
    });
}

VnResult Vn_QueryActionSeek(VnActionSeekTicket ticket,
                            VnActionSeekInfoV1* outInfo) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    try {
        if (outInfo == nullptr ||
            outInfo->structSize != sizeof(VnActionSeekInfoV1)) {
            return VN_INVALID_ARG;
        }
        VnActionSeekInfoV1 empty{};
        empty.structSize = sizeof(empty);
        *outInfo = empty;
        harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr || engine->callbackFatalSticky) {
            return VN_NOT_INITIALIZED;
        }
        harken::TraceCallScribe trace =
            TraceQuery(engine, harken::kTraceCallQueryActionSeek);
        trace.U32(1).U64(ticket).U32(sizeof(VnActionSeekInfoV1));
        const VnResult result = engine->actionSeeks.Query(ticket, outInfo);
        trace.U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result)))
            .U32(outInfo->structSize)
            .U32(outInfo->state)
            .U32(static_cast<std::uint32_t>(outInfo->result))
            .U32(outInfo->reserved0)
            .U64(outInfo->firing)
            .U32(outInfo->targetCount)
            .U32(outInfo->appliedCount)
            .U32(outInfo->cancelledCount)
            .U32(outInfo->reserved1)
            .U64(outInfo->acceptedLogicSequence)
            .U64(outInfo->appliedAudioBlockSequence)
            .U64(outInfo->minimumAppliedSourceFrame)
            .U64(outInfo->maximumAppliedSourceFrame);
        return result;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return VN_DEVICE_ERROR;
    }
    });
}

VnResult Vn_ReleaseActionSeek(VnActionSeekTicket ticket) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    try {
        if (harken::detail::CanonicalSetMutationBlocked()) return VN_IN_USE;
        harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr || engine->callbackFatalSticky) {
            return VN_NOT_INITIALIZED;
        }
        harken::TraceCallScribe trace =
            TraceStateful(engine, harken::kTraceCallReleaseActionSeek);
        trace.U32(1).U64(ticket);
        VnActionSeekInfoV1 info{};
        info.structSize = sizeof(info);
        const VnResult queried = engine->actionSeeks.Query(ticket, &info);
        VnResult result = queried;
        if (queried == VN_OK) {
            if (info.state == VN_ACTION_SEEK_ACCEPTED) {
                result = VN_IN_USE;
            } else {
                engine->streamSeekHandoffs.ReleaseTicket(ticket);
                result = engine->actionSeeks.Release(ticket);
            }
        }
        trace.U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result)));
        return result;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return VN_DEVICE_ERROR;
    }
    });
}

VnResult Vn_QueryActionStep(VnActionFiringHandle firing,
                            uint32_t authoredEventIndex,
                            VnActionStepResult* outResult) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        if (outResult == nullptr ||
            outResult->structSize != sizeof(VnActionStepResult)) {
            return VN_INVALID_ARG;
        }
        ResetActionStepResult(outResult);
        harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr || engine->callbackFatalSticky) {
            return VN_NOT_INITIALIZED;
        }
        harken::TraceCallScribe trace =
            TraceQuery(engine, harken::kTraceCallQueryActionStep);
        trace.U32(1)
            .U64(firing)
            .U32(authoredEventIndex)
            .U32(sizeof(VnActionStepResult));

        VnResult callResult = VN_DEVICE_ERROR;
        try {
            callResult = [&]() -> VnResult {
                harken::ActionFiringSnapshot snapshot{};
                if (!engine->actionFirings.Capture(firing, &snapshot)) {
                    return VN_STALE_HANDLE;
                }
                if (authoredEventIndex >= snapshot.directStepCount) {
                    return VN_INVALID_ARG;
                }
                harken::ActionFiringStepResult result{};
                if (!engine->actionFirings.CaptureStep(
                        firing, authoredEventIndex, &result)) {
                    return VN_STALE_HANDLE;
                }
                outResult->state =
                    static_cast<std::uint32_t>(result.state);
                outResult->result = result.result;
                outResult->opcode = result.opcode;
                outResult->ownerActionId = result.ownerActionId;
                outResult->targetStableId = result.targetStableId;
                outResult->logicCommitSequence =
                    result.logicCommitSequence;
                outResult->childFiring = result.childFiring;
                outResult->producedPlayableInstance =
                    result.producedPlayableInstance;
                outResult->authoredEventIndex =
                    result.authoredEventIndex;
                outResult->executionOrdinal = result.executionOrdinal;
                outResult->depth = result.depth;
                outResult->targetKind = result.targetKind;
                outResult->capturedPlayableCount =
                    result.capturedPlayableCount;
                outResult->remainingPlayableCount =
                    result.remainingPlayableCount;
                return VN_OK;
            }();
        } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
            ResetActionStepResult(outResult);
            callResult = VN_DEVICE_ERROR;
        }
        trace.U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(callResult)))
            .U32(outResult->structSize)
            .U32(outResult->state)
            .U32(static_cast<std::uint32_t>(outResult->result))
            .U32(outResult->opcode)
            .ObjectId(outResult->ownerActionId)
            .ObjectId(outResult->targetStableId)
            .U64(outResult->logicCommitSequence)
            .U64(outResult->childFiring)
            .U64(outResult->producedPlayableInstance)
            .U32(outResult->authoredEventIndex)
            .U32(outResult->executionOrdinal)
            .U32(outResult->depth)
            .U32(outResult->targetKind)
            .U32(outResult->capturedPlayableCount)
            .U32(outResult->remainingPlayableCount);
        return callResult;
    });
}

VnResult Vn_ReleaseActionFiring(VnActionFiringHandle firing) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    harken::monitor::IdentityMutationScope identityMutation;
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
        harken::Engine* engine = harken::detail::g_engine;
        if (engine == nullptr || engine->callbackFatalSticky) {
            return VN_NOT_INITIALIZED;
        }
        harken::VariableOperationScope variableOperation(engine);
        harken::TraceCallScribe trace =
            TraceStateful(engine, harken::kTraceCallReleaseActionFiring);
        trace.U32(1).U64(firing);

        VnResult result = VN_DEVICE_ERROR;
        try {
            result = [&]() -> VnResult {
                harken::ActionFiringSnapshot snapshot{};
                if (!engine->actionFirings.Capture(firing, &snapshot)) {
                    return VN_STALE_HANDLE;
                }
                if (snapshot.parent != 0 ||
                    snapshot.state !=
                        harken::ActionFiringState::TerminalRetained) {
                    return VN_IN_USE;
                }
                std::uint32_t ownerCount = 0;
                if (!engine->actionFirings.CaptureTerminalTreeOwners(
                        firing,
                        engine->actionFiringOwnerReleaseScratch.data(),
                        static_cast<std::uint32_t>(
                            engine->actionFiringOwnerReleaseScratch.size()),
                        &ownerCount)) {
                    return VN_DEVICE_ERROR;
                }
                const auto nativeReturned = engine->ReleaseOriginalActionFiringTree(firing);
                if (nativeReturned != VN_OK) return nativeReturned;
                for (std::uint32_t index = 0; index < ownerCount; ++index) {
                    const auto& owner =
                        engine->actionFiringOwnerReleaseScratch[index];
                    if (owner.kind != harken::ActionFiringOwnerKind::Pack) {
                        continue;
                    }
                    if (engine->OriginalActionFiringOwnsLease(firing, owner.pack)) continue;
                    if (engine->packComposition.ValidateLease(owner.pack) !=
                        VN_OK) {
                        continue;
                    }
                    if (engine->packs.ValidateResourceClosure(
                            owner.pack.resourceClosureToken) != VN_OK) {
                        return VN_STALE_HANDLE;
                    }
                    const VnResult released =
                        engine->ReleasePackIdentityLease(owner.pack);
                    if (released != VN_OK) {
                        return released;
                    }
                }
                if (!engine->actionFirings.ReleaseRoot(firing)) return VN_DEVICE_ERROR;
                engine->ForgetReleasedOriginalActionFiringTree(firing);
                return VN_OK;
            }();
        } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
            result = VN_DEVICE_ERROR;
        }
        trace.U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result)));
        return result;
    });
}

VnResult Vn_ReplacePCM(VnSoundId soundId, const VnPCMDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallReplacePCM)
        .ObjectId(soundId)
        .PcmDesc(desc);
    try {
        SweepRetiredGenerations(*engine);
        // Class discipline: the id must name registered PCM. An id held by a
        // stream or container never matches the PCM registry, so the registry's
        // own VN_UNKNOWN_ID covers the cross-class refusal too.
        harken::PCMRegistry::PreparedReplaceToken prepared;
        const VnResult valid =
            engine->registry.PrepareReplacePCM(soundId, desc, &prepared);
        if (valid != VN_OK) {
            return NoteHotReload(*engine, valid, harken::kHotReloadClassPCM,
                                 soundId);
        }
        if (CurrentPcmGenerationTouchesGuardedVoice(
                *engine, prepared.GenerationIdentity())) {
            engine->commands.NoteBackpressure();
            return NoteHotReload(*engine, VN_BACKPRESSURE,
                                 harken::kHotReloadClassPCM, soundId);
        }
        return NoteHotReload(
            *engine, engine->registry.CommitPreparedReplacePCM(&prepared),
            harken::kHotReloadClassPCM, soundId);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return NoteHotReload(*engine, VN_DEVICE_ERROR,
                             harken::kHotReloadClassPCM, soundId);
    }
    });
}

VnResult Vn_ReplacePack(VnPackHandle handle, const VnPackDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    harken::VariableOperationScope variableOperation(engine);
    harken::TraceCallScribe replaceTrace =
        TraceStateful(engine, harken::kTraceCallReplacePack);
    replaceTrace.U64(handle);
    try {
        if (desc != nullptr && desc->structSize == sizeof(VnPackLoadDesc)) {
            // Provider acquire/release may reenter the API while engine state is borrowed.
            harken::CanonicalSetScope scope(*engine);
            const auto* load = reinterpret_cast<const VnPackLoadDesc*>(desc);
            const bool provider =
                (load->flags & VN_PACK_LOAD_FLAG_PROVIDER) != 0;
            const bool root = (load->flags & VN_PACK_LOAD_FLAG_ROOT) != 0;
            harken::JournalCanonicalPackFileRef(replaceTrace, *engine, *load);
            SweepRetiredGenerations(*engine);
            const VnResult result = NoteHotReload(
                *engine,
                harken::ReplaceCanonicalPack(*engine, handle, load),
                harken::kHotReloadClassPack, handle);
            if (engine->trace == nullptr || !harken::tracing::Active(engine->trace.get())) return result;
            std::uint64_t packStableId = load->packStableId;
            std::uint64_t contentRevision = 0;
            const std::vector<harken::PackDependencyEdge>* incomingEdges = nullptr;
            if (const auto* published = engine->packComposition.Published()) {
                for (const auto& owner : published->owners) {
                    if (owner.handle == handle) {
                        packStableId = owner.packStableId;
                        contentRevision = owner.contentRevision;
                        incomingEdges = &owner.dependencyEdges;
                        break;
                    }
                }
            }
            JournalCanonicalPackVintage2(
                replaceTrace, *engine, packStableId, contentRevision,
                0, provider ? 2u : (root ? 1u : 0u),
                incomingEdges, handle,
                false);
            return result;
        }
        replaceTrace.PackDesc(desc);
        if (desc == nullptr || desc->structSize != sizeof(VnPackDesc) ||
            desc->utf8Path == nullptr) {
            return NoteHotReload(*engine, VN_INVALID_ARG,
                                 harken::kHotReloadClassPack, handle);
        }
        SweepRetiredGenerations(*engine);
        // A logic-bearing pack replaces through the staged-revision path
        // (section 19.5): whole-revision staging at this call, activation at
        // the fixed Vn_Update phase, per-kind semantics from the table.
        // Media-only v1 packs keep their call-return activation below as
        // vintage-specific compatibility.
        if (engine->logicPacks.RecordFor(handle) != nullptr) {
            return NoteHotReload(*engine,
                                 harken::ReplacePackV2(*engine, handle,
                                                      desc->utf8Path),
                                 harken::kHotReloadClassPack, handle);
        }
        harken::PackTable::PreparedReplaceToken prepared;
        const VnResult valid = engine->packs.PrepareReplace(
            handle, desc->utf8Path, engine->registry, nullptr, nullptr, &prepared);
        if (valid != VN_OK) {
            return NoteHotReload(*engine, valid,
                                 harken::kHotReloadClassPack, handle);
        }
        if (PackReplacementRemovesMedia(*engine, handle, prepared.Media()) &&
            PackProviderHasConsumer(*engine, handle)) {
            return NoteHotReload(*engine, VN_IN_USE,
                                 harken::kHotReloadClassPack, handle);
        }
        if (PackCurrentMediaTouchesGuardedVoice(*engine, handle)) {
            engine->commands.NoteBackpressure();
            return NoteHotReload(*engine, VN_BACKPRESSURE,
                                 harken::kHotReloadClassPack, handle);
        }
        return NoteHotReload(
            *engine,
            engine->packs.CommitPreparedReplace(&prepared,
                                                 engine->registry),
            harken::kHotReloadClassPack, handle);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::ApiEntry);
        return NoteHotReload(*engine, VN_DEVICE_ERROR,
                             harken::kHotReloadClassPack, handle);
    }
    });
}

VnResult Vn_ReplaceAttenuation(VnAttenuationId id,
                               const VnAttenuationDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallReplaceAttenuation)
        .ObjectId(id)
        .AttenuationDesc(desc);
    // Logic-side curves swap in place; bound voices re-evaluate against the
    // new profile at the next Vn_Update through the spatial pass — the
    // parameter system's ordinary dirty path. No generation exists to sweep.
    return NoteHotReload(*engine, engine->spatial.ReplaceProfile(id, desc),
                         harken::kHotReloadClassAttenuation, id);
    });
}

/* The three downmix APIs are structural bus changes: they update the logic-side
 * authoritative fold config and publish a topology plan, which FillPlan
 * populates with the full per-bus fold config, so the block-boundary plan swap
 * carries the change to the audio thread through the existing
 * kOpcodeSetBusTopologyPlan command — no new opcode (the amendment's
 * narrow-waist boundary). They are ordinary stateful calls: TraceStateful marks
 * the Vn_TraceStart gate and journals the call so a trace that uses them
 * replays faithfully (VnDownmixMatrixDesc is a fixed no-pointer desc, copied at
 * its declared vintage by the generic desc scribe). */

VnResult Vn_SetBusOutputLayout(VnBusId busId, uint32_t layout) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusOutputLayout)
        .ObjectId(busId)
        .U32(layout);
    // Read-only preflight (mirrors Vn_CreateBus): the refusals fire independent
    // of queue state and a refused call mutates nothing. The DEFAULT sentinel
    // is not a concrete output layout; a layout the build does not know is
    // unsupported; a layout wider than the mix cannot be an output fold target.
    if (layout == VN_CHANNEL_LAYOUT_DEFAULT) {
        return VN_INVALID_ARG;
    }
    if (!harken::IsConcreteLayout(layout)) {
        return VN_UNSUPPORTED_LAYOUT;
    }
    if (harken::LayoutChannelCount(layout) > engine->config.mixChannelCount) {
        return VN_INVALID_ARG;
    }
    std::uint32_t busIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    const std::uint32_t planIndex = ReserveTopologyChange(*engine);
    if (planIndex == harken::kInvalidTopologyPlanIndex) {
        return VN_BACKPRESSURE;
    }
    PreparedTopologyPublication publication(*engine, planIndex);
    FillPlan(*engine, planIndex);
    engine->topologyPlans.OutputLayoutData(planIndex)[busIndex] = layout;
    engine->topologyPlans.SetCustomDownmix(planIndex, busIndex, {});
    if (!publication.Prepare()) return VN_BACKPRESSURE;
    // Adopt the new output layout and (re)seed its default matrix for the
    // resolved mix -> layout fold; a later Vn_SetBusDownmixMatrix overrides it,
    // and Vn_ResetBusDownmixMatrix returns to this default.
    engine->busOutputLayout[busIndex] = layout;
    engine->busCustomDownmix.erase(busIndex);
    publication.Publish();
    return VN_OK;
    });
}

VnResult Vn_SetBusDownmixMatrix(VnBusId busId, const VnDownmixMatrixDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallSetBusDownmixMatrix)
        .ObjectId(busId)
        .DownmixMatrixDesc(desc);
    // Descriptor shape checks precede the bus resolve (the voice/bus
    // effect-setter order). A layout the build cannot honor is unsupported; a
    // non-narrowing pair is an invalid argument.
    if (desc == nullptr || desc->structSize != sizeof(VnDownmixMatrixDesc)) {
        return VN_INVALID_ARG;
    }
    if (!harken::IsConcreteLayout(desc->srcLayout) ||
        !harken::IsConcreteLayout(desc->dstLayout)) {
        return VN_UNSUPPORTED_LAYOUT;
    }
    if (harken::LayoutChannelCount(desc->dstLayout) >
        harken::LayoutChannelCount(desc->srcLayout)) {
        return VN_INVALID_ARG; // a matrix folds only narrower-or-equal
    }
    std::uint32_t busIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    // The desc must describe THIS bus's actual fold: src is the mix layout, dst
    // is the bus's current output layout (the device layout for the master).
    // A matrix whose layouts do not match the fold the audio thread performs
    // would read a different coefficient sub-block than validated — refused as
    // an invalid argument. (Vn_SetBusOutputLayout reseeds the bus's matrix to
    // the new fold's default, so a matrix is always set against the current
    // output layout — see that call.)
    if (desc->srcLayout != engine->config.mixChannelLayout ||
        desc->dstLayout != engine->busOutputLayout[busIndex]) {
        return VN_INVALID_ARG;
    }
    // Non-finite guard over exactly the sub-block the render reads: dst rows
    // are the bus's output-layout channels, src cols the mix-layout channels
    // (equal to the desc's layouts by the match above).
    const std::uint32_t dstCount =
        harken::LayoutChannelCount(engine->busOutputLayout[busIndex]);
    const std::uint32_t srcCount =
        harken::LayoutChannelCount(engine->config.mixChannelLayout);
    for (std::uint32_t r = 0; r < dstCount; ++r) {
        for (std::uint32_t c = 0; c < srcCount; ++c) {
            if (!std::isfinite(desc->coeffs[r * 8 + c])) {
                return VN_INVALID_ARG;
            }
        }
    }
    const std::uint32_t planIndex = ReserveTopologyChange(*engine);
    if (planIndex == harken::kInvalidTopologyPlanIndex) {
        return VN_BACKPRESSURE;
    }
    PreparedTopologyPublication publication(*engine, planIndex);
    FillPlan(*engine, planIndex);
    auto custom = std::make_shared<harken::BusDownmixMatrix>();
    std::copy_n(desc->coeffs, 64, custom->data());
    engine->topologyPlans.SetCustomDownmix(planIndex, busIndex, custom);
    if (!publication.Prepare()) return VN_BACKPRESSURE;
    // Store the full 8x8 table as given (no normalization); the fold reads only
    // the sub-block the bus's (mix -> output) layouts define, which the match
    // above pinned to the desc's own layouts.
    engine->busCustomDownmix.insert_or_assign(busIndex, std::move(custom));
    publication.Publish();
    return VN_OK;
    });
}

VnResult Vn_ResetBusDownmixMatrix(VnBusId busId) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallResetBusDownmixMatrix).ObjectId(busId);
    std::uint32_t busIndex = harken::kInvalidBusIndex;
    const VnResult mutableBus = ResolveMutableBusProperties(*engine, busId, busIndex);
    if (mutableBus != VN_OK) return mutableBus;
    const std::uint32_t planIndex = ReserveTopologyChange(*engine);
    if (planIndex == harken::kInvalidTopologyPlanIndex) {
        return VN_BACKPRESSURE;
    }
    PreparedTopologyPublication publication(*engine, planIndex);
    FillPlan(*engine, planIndex);
    engine->topologyPlans.SetCustomDownmix(planIndex, busIndex, {});
    if (!publication.Prepare()) return VN_BACKPRESSURE;
    // Recompute the Appendix A default for the bus's current fold (src = mix,
    // dst = the bus's output layout; for the master that output layout is the
    // device layout).
    engine->busCustomDownmix.erase(busIndex);
    publication.Publish();
    return VN_OK;
    });
}

} // extern "C"

// Keep the public point capacity and scope values synchronized with the
// internal engine vocabulary.
static_assert(harken::kMaxCurvePoints == VN_CURVE_MAX_POINTS,
              "curve point capacity mirror drift");
static_assert(harken::kTargetScopeVoice == VN_TARGET_SCOPE_VOICE &&
                  harken::kTargetScopeBus == VN_TARGET_SCOPE_BUS,
              "target scope mirror drift");

namespace harken_api {

} // namespace

namespace harken_api {

} // namespace

namespace harken {
} // namespace harken

namespace harken {
} // namespace harken

extern "C" {

VnResult Vn_RegisterBinding(VnBindingId bindingId, const VnBindingDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallRegisterBinding)
        .ObjectId(bindingId)
        .BindingDesc(desc);
    harken::UnpackedBindingCurve curve;
    if (!UnpackBindingDesc(desc, &curve)) {
        return VN_INVALID_ARG;
    }
    return harken::RegisterBinding(*engine, bindingId, desc->variableId,
                                  desc->targetScopeKind, desc->targetId,
                                  curve.points, curve.handles, curve.pointCount,
                                  desc->transitionMs);
    });
}

VnResult Vn_UnregisterBinding(VnBindingId bindingId) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallUnregisterBinding).ObjectId(bindingId);
    return harken::UnregisterBinding(*engine, bindingId);
    });
}

VnResult Vn_ReplaceBinding(VnBindingId bindingId, const VnBindingDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallReplaceBinding)
        .ObjectId(bindingId)
        .BindingDesc(desc);
    // A replace verb books every outcome — descriptor refusals included —
    // through the shared hot-reload bottleneck, like its six siblings.
    harken::UnpackedBindingCurve curve;
    if (!UnpackBindingDesc(desc, &curve)) {
        return NoteHotReload(*engine, VN_INVALID_ARG,
                             harken::kHotReloadClassBinding, bindingId);
    }
    return NoteHotReload(
        *engine,
        harken::ReplaceBinding(*engine, bindingId, desc->variableId,
                              desc->targetScopeKind, desc->targetId,
                              curve.points, curve.handles, curve.pointCount,
                              desc->transitionMs),
        harken::kHotReloadClassBinding, bindingId);
    });
}

VnResult Vn_AttachBinding(VnBindingId bindingId,
                          const VnBindingAttachDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallAttachBinding)
        .ObjectId(bindingId)
        .BindingAttachDesc(desc);
    if (desc == nullptr || desc->structSize != sizeof(VnBindingAttachDesc)) {
        return VN_INVALID_ARG;
    }
    return harken::AttachBinding(*engine, bindingId, desc->scopeKind,
                                desc->objectId);
    });
}

VnResult Vn_DetachBinding(VnBindingId bindingId,
                          const VnBindingAttachDesc* desc) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallDetachBinding)
        .ObjectId(bindingId)
        .BindingAttachDesc(desc);
    if (desc == nullptr || desc->structSize != sizeof(VnBindingAttachDesc)) {
        return VN_INVALID_ARG;
    }
    return harken::DetachBinding(*engine, bindingId, desc->scopeKind,
                                desc->objectId);
    });
}

VnResult Vn_ApplyVoiceBinding(VnVoiceHandle handle, VnBindingId bindingId) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallApplyVoiceBinding)
        .U64(handle)
        .ObjectId(bindingId);
    return harken::ApplyVoiceBinding(*engine, handle, bindingId);
    });
}

VnResult Vn_ClearVoiceBinding(VnVoiceHandle handle, VnBindingId bindingId) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) { return VN_IN_USE; }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    TraceStateful(engine, harken::kTraceCallClearVoiceBinding)
        .U64(handle)
        .ObjectId(bindingId);
    return harken::ClearVoiceBinding(*engine, handle, bindingId);
    });
}

VnResult Vn_SetMediaSourceResolverV1(const VnMediaSourceResolverV1* resolver) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        using namespace harken;
        if (detail::CanonicalSetMutationBlocked()) return VN_IN_USE;
        auto* engine = detail::g_engine;
        if (!engine || engine->callbackFatalSticky) return VN_NOT_INITIALIZED;
        if (!resolver || resolver->structSize != sizeof(*resolver) || resolver->flags ||
            !resolver->resolve || !resolver->release) return VN_INVALID_ARG;

        struct Registration {
            VnMediaSourceResolverV1 callbacks{};
            std::mutex resolving;
            bool owned = false;
            ~Registration() { if (owned) callbacks.release(callbacks.userData); }
        };
        auto registration = std::make_shared<Registration>();
        registration->callbacks = *resolver;
        auto root = ExternalMediaRoot::FromResolver([registration, engine](VnObjectId id, const char* language,
            std::shared_ptr<const StreamByteSource>* out) -> VnResult {
            // A host resolver was previously serialized by the control gate.
            // Never wait under that gate for an in-flight background callback.
            std::unique_lock lock(registration->resolving, std::try_to_lock);
            if (!lock) return VN_BACKPRESSURE;
            const auto& callbacks = registration->callbacks;
            if (!out) return callbacks.resolve(callbacks.userData, id, language, nullptr);
            auto source = std::make_shared<detail::CallbackByteSource>(VnByteSourceDescV1{});
            source->owner = registration;
            source->desc.structSize = sizeof(source->desc);
            if (!engine->streams.AdoptByteSource(source)) return VN_BACKPRESSURE;
            const auto result = callbacks.resolve(callbacks.userData, id, language, &source->desc);
            if (result != VN_OK) return result;
            if (!source->desc.release) return VN_INVALID_ARG;
            source->armed.store(true, std::memory_order_release);
            if (source->desc.structSize != sizeof(source->desc) || source->desc.flags ||
                !source->desc.readAt) return VN_INVALID_ARG;
            *out = std::move(source);
            return VN_OK;
        });
        registration->owned = true;
        engine->mediaRoot = std::move(root);
        return VN_OK;
    });
}

VnResult Vn_SetMediaRoot(const char* utf8MediaDirectory) {
    return harken::detail::InvokeApi([&]() -> VnResult {
        if (harken::detail::CanonicalSetMutationBlocked()) return VN_IN_USE;
        auto* engine = harken::detail::g_engine;
        if (engine == nullptr || engine->callbackFatalSticky) return VN_NOT_INITIALIZED;
        return harken::ExternalMediaRoot::Create(utf8MediaDirectory, engine->mediaRoot);
    });
}

VnResult Vn_LoadPack(const VnPackDesc* desc, VnPackHandle* outHandle) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    const auto result = harken::detail::NormalizeApiResult(LoadPackObserved(desc, outHandle));
    const auto* load = desc && desc->structSize == sizeof(VnPackLoadDesc)
        ? reinterpret_cast<const VnPackLoadDesc*>(desc) : nullptr;
    harken::monitor::ObserveOperation(harken::monitor::kOperationLoadPack, result,
        harken::monitor::kEntityNone, {},
        result == VN_OK && outHandle ? *outHandle : 0);
    return result;
    });
}

VnResult Vn_Stop(VnVoiceHandle handle, uint32_t fadeMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    const auto request = harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::NativeAPI, harken::monitor::kOperationStopVoice);
    const auto cause = harken::MakeMonitorControlCause(request, 0, 0, UINT32_MAX);
    harken::monitor::RequestObservation observation(request);
    observation.TargetHandle(harken::monitor::kTargetLogicalVoice, handle);
    observation.Submitted();
    const auto result = harken::detail::NormalizeApiResult(StopVoiceObserved(handle, fadeMs, cause));
    harken::monitor::ObserveOperation(harken::monitor::kOperationStopVoice, result,
        harken::monitor::kEntityVoice, {}, handle, fadeMs);
    if (result == VN_OK) observation.TargetValidated();
    return observation.Returned(result);
    });
}

VnResult Vn_StopActionFiring(VnActionFiringHandle firing, uint32_t fadeMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    const auto request = harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::NativeAPI, harken::monitor::kOperationStopAction);
    const auto cause = harken::MakeMonitorControlCause(request, 0, 0, UINT32_MAX);
    harken::monitor::RequestObservation observation(request);
    observation.TargetHandle(harken::monitor::kTargetAction, firing);
    observation.Submitted();
    const auto result = harken::detail::NormalizeApiResult(StopActionObserved(firing, fadeMs, cause));
    harken::monitor::ObserveOperation(harken::monitor::kOperationStopAction, result,
        harken::monitor::kEntityAction, {}, firing, fadeMs);
    if (result == VN_OK) observation.TargetValidated();
    return observation.Returned(result);
    });
}

VnResult Vn_StopAll(uint32_t fadeMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    const auto request = harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::NativeAPI, harken::monitor::kOperationStopAll);
    const auto cause = harken::MakeMonitorControlCause(request, 0, 0, UINT32_MAX);
    harken::monitor::RequestObservation observation(request);
    observation.TargetAll();
    observation.Submitted();
    const auto result = harken::detail::NormalizeApiResult(StopAllObserved(fadeMs, cause));
    harken::monitor::ObserveOperation(harken::monitor::kOperationStopAll, result,
        harken::monitor::kEntityNone, {}, 0, fadeMs);
    return observation.Returned(result);
    });
}

VnResult Vn_StopEmitter(VnEmitterHandle handle, uint32_t fadeMs) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    const auto request = harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::NativeAPI, harken::monitor::kOperationStopEmitter);
    const auto cause = harken::MakeMonitorControlCause(request, 0, 0, UINT32_MAX);
    harken::monitor::RequestObservation observation(request);
    observation.TargetHandle(harken::monitor::kTargetEmitter, handle);
    observation.Submitted();
    const auto result = harken::detail::NormalizeApiResult(StopEmitterObserved(handle, fadeMs, cause));
    harken::monitor::ObserveOperation(harken::monitor::kOperationStopEmitter, result,
        harken::monitor::kEntityNone, {}, handle, fadeMs);
    if (result == VN_OK) observation.TargetValidated();
    return observation.Returned(result);
    });
}

VnResult Vn_SetValue(VnVariableId variableId, float value) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    const auto request = harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::NativeAPI, harken::monitor::kOperationSetValue);
    const auto result = harken::detail::NormalizeApiResult(SetValueObserved(variableId, value, request));
    ObserveRejectedVariableWrite(request, variableId, value, 0, result);
    harken::monitor::ObserveOperation(harken::monitor::kOperationSetValue, result,
        harken::monitor::kEntityNone, variableId, 0, 0, 0, value);
    return result;
    });
}

VnResult Vn_SetEmitterValue(VnEmitterHandle handle, VnVariableId variableId, float value) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    const auto request = harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::NativeAPI, harken::monitor::kOperationSetEmitterValue);
    const auto result = harken::detail::NormalizeApiResult(SetEmitterValueObserved(handle, variableId, value, request));
    ObserveRejectedVariableWrite(request, variableId, value, handle, result);
    harken::monitor::ObserveOperation(harken::monitor::kOperationSetEmitterValue, result,
        harken::monitor::kEntityNone, variableId, handle, 0, 0, value);
    return result;
    });
}

VnResult Vn_SetValueByLabelId(VnVariableId variableId, VnObjectId labelId,
                   VnEmitterHandle emitter) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    if (harken::detail::CanonicalSetMutationBlocked()) return RejectVariableRequest(variableId, 0.0f, emitter, VN_IN_USE);
    const auto* engine = harken::detail::g_engine;
    if (engine == nullptr || engine->callbackFatalSticky) return RejectVariableRequest(variableId, 0.0f, emitter, VN_NOT_INITIALIZED);
    if (engine->runtimeTransportResetActive) return RejectVariableRequest(variableId, 0.0f, emitter, VN_BACKPRESSURE);
    float value = 0.0f;
    const auto result = engine->variables.ResolveLabel(variableId, labelId, &value);
    if (result != VN_OK) return RejectVariableRequest(variableId, 0.0f, emitter, result);
    return emitter == 0 ? Vn_SetValue(variableId, value)
                        : Vn_SetEmitterValue(emitter, variableId, value);
    });
}

VnResult Vn_SetValues(const VnVariableBatchDescV1* desc, VnVariableTicketV1* outTicket) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    const auto request = harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::NativeAPI, harken::monitor::kOperationSetValues);
    const auto result = harken::detail::NormalizeApiResult(SetValuesObserved(desc, outTicket, request));
    ObserveRejectedVariableBatch(request, desc, 0, result);
    if (harken::monitor::EventCatalogEnabled()) {
        const auto count = VariableBatchDescUsable(desc) ? desc->writeCount : 0;
        if (count > 0 && count <= VN_VARIABLE_BATCH_WRITE_CAPACITY && desc->writes) {
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto& write = desc->writes[i];
                harken::monitor::ObserveOperation(harken::monitor::kOperationSetValues, result,
                    harken::monitor::kEntityNone, write.variableId, 0, i, count, write.value);
            }
        } else {
            harken::monitor::ObserveOperation(harken::monitor::kOperationSetValues, result,
                harken::monitor::kEntityNone, {}, 0, 0, count);
        }
    }
    return result;
    });
}

VnResult Vn_ResetValues(const VnVariableBatchDescV1* desc, VnVariableTicketV1* outTicket) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    const auto request = harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::NativeAPI, harken::monitor::kOperationResetValues);
    const auto result = harken::detail::NormalizeApiResult(ResetValuesObserved(desc, outTicket, request));
    ObserveRejectedVariableBatch(request, desc, 0, result);
    return result;
    });
}

VnResult Vn_SetEmitterValues(VnEmitterHandle emitter, const VnVariableBatchDescV1* desc,
                             VnVariableTicketV1* outTicket) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    const auto request = harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::NativeAPI, harken::monitor::kOperationSetEmitterValues);
    const auto result = harken::detail::NormalizeApiResult(SetEmitterValuesObserved(emitter, desc, outTicket, request));
    ObserveRejectedVariableBatch(request, desc, emitter, result);
    if (harken::monitor::EventCatalogEnabled()) {
        const auto count = VariableBatchDescUsable(desc) ? desc->writeCount : 0;
        if (count > 0 && count <= VN_VARIABLE_BATCH_WRITE_CAPACITY && desc->writes) {
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto& write = desc->writes[i];
                harken::monitor::ObserveOperation(harken::monitor::kOperationSetEmitterValues, result,
                    harken::monitor::kEntityNone, write.variableId, emitter, i, count, write.value);
            }
        } else {
            harken::monitor::ObserveOperation(harken::monitor::kOperationSetEmitterValues, result,
                harken::monitor::kEntityNone, {}, emitter, 0, count);
        }
    }
    return result;
    });
}

static VnResult PostWithMonitor(const VnPostActionDesc* desc, VnActionFiringHandle* outFiring,
    harken::detail::ActionAdmissionValidator validator, const void* context,
    uint64_t expectedInit = 0, uint64_t expectedRevision = 0, uint64_t ownerPackStableId = 0,
    VnPackHandle expectedOwnerHandle = 0) {
    return harken::detail::InvokeApi([&]() -> VnResult {
    const auto request = harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::NativeAPI, harken::monitor::kOperationPostAction);
    harken::monitor::RequestObservation observation(request);
    auto* engine = harken::detail::EngineForCurrentOperation();
    const auto* current = expectedInit && engine ? engine->packComposition.Published() : nullptr;
    const auto* owner = current ? FindPublishedOwner(*current, ownerPackStableId) : nullptr;
    const bool superseded = expectedInit && engine && !engine->callbackFatalSticky &&
        !engine->runtimeRecreateRequired && !harken::detail::CanonicalSetMutationBlocked() &&
        (!current || current->initHandle != expectedInit || current->ledger.setRevision != expectedRevision ||
         !owner || owner->handle != expectedOwnerHandle);
    const auto result = harken::detail::NormalizeApiResult(superseded ? VN_STALE_HANDLE :
        PostActionObserved(desc, outFiring, request, &observation, validator, context, ownerPackStableId));
    const bool readable = desc && desc->structSize == sizeof(*desc);
    harken::monitor::ObserveOperation(harken::monitor::kOperationPostAction, result,
        harken::monitor::kEntityAction, readable ? desc->actionId : VnObjectId{},
        result == VN_OK && outFiring ? *outFiring : 0,
        readable ? desc->emitter : 0, readable ? desc->callerSeed : 0);
    if (result == VN_OK && outFiring) {
        if (auto* owner = harken::detail::g_engineOwner; owner && owner->timelineWorker)
            owner->timelineWorker->Arm();
        observation.TargetValidated();
#if HARKEN_ENGINE_DEV
        harken::detail::CaptureMonitorAcceptedRequest(observation, harken::monitor::kSubjectAction, *outFiring);
#endif
    }
    return observation.Returned(result);
    });
}

VnResult Vn_PostAction(const VnPostActionDesc* desc, VnActionFiringHandle* outFiring) {
    return PostWithMonitor(desc, outFiring, nullptr, nullptr);
}

VnResult Vn_PostNamedResidentActionV1(const VnNamedResidentPostV1* desc, uint64_t* outFiring) {
    constexpr uint32_t width = 129;
    if (!outFiring) return VN_INVALID_ARG;
    *outFiring = 0;
    if (!desc || desc->structSize != sizeof(*desc) || !desc->keys || !desc->rows || !desc->name ||
        !desc->initHandle || !desc->setRevision || !desc->nameUnits || desc->nameUnits >= width ||
        !desc->rowCount || desc->rowCount > 32 || desc->keyCapacity < desc->rowCount * width)
        return VN_INVALID_ARG;
    for (uint32_t i = 0; i < desc->nameUnits; ++i) {
        const uint16_t c = desc->name[i];
        const bool letter = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        if (!letter && (!i || (c != '_' && (c < '0' || c > '9')))) return VN_INVALID_ARG;
    }
    for (uint32_t i = 0; i < desc->rowCount; ++i) {
        const auto* slot = desc->keys + i * width;
        if (slot[desc->nameUnits] != 0) continue;
        uint32_t j = 0;
        while (j < desc->nameUnits && desc->name[j] && slot[j] == desc->name[j]) ++j;
        if (j != desc->nameUnits) continue;
        const auto& row = desc->rows[i];
        if (!row.handle) return VN_STALE_HANDLE;
        struct Expected { uint64_t init, revision, pack, handle; };
        const Expected expected{desc->initHandle, desc->setRevision, row.packStableId, row.handle};
        const auto validate = [](const harken::detail::ActionAdmissionView& view, const void* context) noexcept -> VnResult {
            const auto& e = *static_cast<const Expected*>(context);
            return view.packBacked && view.publication && view.publication->initHandle == e.init &&
                view.publication->ledger.setRevision == e.revision && view.lease.packStableId == e.pack &&
                view.lease.handle == e.handle ? VN_OK : VN_STALE_HANDLE;
        };
        VnPostActionDesc post{};
        post.structSize = sizeof(post);
        post.actionId = row.rootActionId;
        post.emitter = desc->emitter;
        post.callerSeed = desc->callerSeed;
        return PostWithMonitor(&post, outFiring, validate, &expected, expected.init, expected.revision,
                               expected.pack, expected.handle);
    }
    return VN_UNKNOWN_ID;
}

} // extern "C"
