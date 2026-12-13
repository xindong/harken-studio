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
#include "container/ContainerSelection.h"
#include "container/MusicTransition.h"
#include "container/QueuePreparation.h"
#include "container/TrackPlayback.h"
#include "control/BindingPublication.h"
#include "playback/CompletionRecords.h"
#include "playback/PlaybackCancellation.h"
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

#if !defined(HARKEN_RT_QUALIFICATION)
namespace harken::detail {
namespace {
thread_local void (*parkedReadCutCapturedHook)(Engine&, VariableReadCutRef, void*) = nullptr;
thread_local void* parkedReadCutCapturedContext = nullptr;
}
void SetParkedReadCutCapturedHookForTest(
    void (*hook)(Engine&, VariableReadCutRef, void*), void* context) noexcept {
    parkedReadCutCapturedHook = hook;
    parkedReadCutCapturedContext = context;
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

// Voice gain and output gain are separate linear stages. Either overflowing,
// or their dB-sum overflowing, is an illegal volume target.
bool VolumeStagesConvertible(double voiceDb, double outputDb) noexcept {
    return harken::TryVolumeGainFromDb(harken::NarrowResolvedValue(voiceDb)) &&
           harken::TryVolumeGainFromDb(harken::NarrowResolvedValue(outputDb)) &&
           harken::TryVolumeGainFromDb(harken::NarrowResolvedValue(
               harken::AddFiniteContributions(voiceDb, outputDb)));
}

bool VoiceOutputTargetConvertible(const harken::Engine& engine,
                                 VnVoiceHandle render, float outputDb) noexcept {
    // A dirty reduction can precede its wire command. Both the last published
    // volume and the current logical target must be safe with the new output.
    return VolumeStagesConvertible(
               engine.params.LastCommitted(render, harken::kTargetVoiceVolume), outputDb) &&
           VolumeStagesConvertible(
               engine.params.ResolvedValue(render, harken::kTargetVoiceVolume), outputDb);
}

bool TryVoiceVolumeBindingContribution(harken::Engine& engine,
                                     VnEmitterHandle emitter,
                                     VnBindingId bindingId,
                                     float* contribution,
                                     const harken::VariableReadCutReader* reader = nullptr) {
    *contribution = 0.0f;
    const harken::BindingTable::Definition* def =
        engine.bindings.Find(bindingId);
    if (def == nullptr || def->scopeKind != harken::kTargetScopeVoice ||
        def->targetId != harken::kTargetVoiceVolume) {
        return true;
    }
    float input = 0.0f;
    if (reader != nullptr && def->sourceKind == harken::BindingSourceKind::Variable) {
        const auto status = reader->Read(def->variableId, &input);
        if (status == harken::VariableReadCutValueStatus::Failed) return false;
        if (status == harken::VariableReadCutValueStatus::Value) *contribution = def->Evaluate(input);
        return true;
    }
    if (!engine.params.ScopedVariableValue(
            &engine.emitters, emitter, def->variableId, &input)) {
        return true;
    }
    *contribution = def->Evaluate(input);
    return true;
}

bool DynamicInfluenceReaches(
    harken::Engine& engine, std::uint32_t fromBus,
    std::uint32_t targetBus,
    const harken::DynamicRouteDefinition* routeReplacement = nullptr);

VnResult GuardCompletionMutation(harken::Engine& engine,
                                 VnVoiceHandle publicHandle);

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

// --- engine-session entries of the binding seam. The public verbs
// surface these one for one: the C entry
// points at the header tail unpack their descriptors and forward here, so
// semantics, validation order, and result codes live in this layer. ---

VnResult RegisterBinding(Engine& engine, BindingId id,
                         VnVariableId variableId, std::uint32_t scopeKind,
                         std::uint32_t targetId, const CurvePoint* points,
                         const CurveHandlePair* handles,
                         std::uint32_t pointCount,
                         std::uint32_t transitionMs,
                         std::uint64_t ownerCookie) {
    // Registration has no audible side effect: it touches the definition
    // pool only, never a voice, a bus, or the command queue. The owner
    // cookie stamps provenance (0 = caller; the pack apply paths pass
    // their handle so later unwinds can tell their entries from same-id
    // caller re-registrations).
    return engine.bindings.RegisterBinding(id, variableId, scopeKind,
                                           targetId, points, handles,
                                           pointCount, transitionMs,
                                           &engine.logicLogRing, ownerCookie);
}

VnResult UnregisterBindingImpl(Engine& engine, BindingId id,
                               VnPackHandle ignoredRecipeOwner) {
    if (engine.bindings.Find(id) == nullptr) {
        return VN_UNKNOWN_ID;
    }
    // Section 5.4: refused while ANY reference exists — attachments, live
    // voice instances, parked identity holders, or pending-start pinned
    // sets (parked and pending logical voices hold live instances,
    // sections 5.6/5.7). Detach first; no hidden cascade.
    if (engine.bindings.AnyAttachmentOf(id)) {
        return VN_IN_USE;
    }
    bool recipeReferenced = false;
    engine.logicPacks.ForEachRecord(
        [id, ignoredRecipeOwner,
         &recipeReferenced](const PackLogicRecord& record) {
            if (ignoredRecipeOwner != 0 &&
                record.handle == ignoredRecipeOwner) {
                return;
            }
            for (const PackLogicImage::VoiceRecipe& recipe :
                 record.voiceRecipes) {
                for (VnBindingId recipeBinding : recipe.Bindings()) {
                    if (recipeBinding == id) {
                        recipeReferenced = true;
                        return;
                    }
                }
            }
        });
    if (recipeReferenced) {
        return VN_IN_USE;
    }
    bool referenced = false;
    engine.params.ForEachInstanceOf(id, [&](VnVoiceHandle render) {
        if (engine.voices.IsAlive(render)) {
            referenced = true;
        }
    });
    // A voice-effect apply instance (effect-parameter scope) references the
    // definition just as a built-in instance does; unregister is refused while
    // one exists, or a recycled definition slot could be driven by a stale
    // instance (section 5.4 extended to the effect-parameter instance layer). A
    // parked voice's instances keep their slots as a held reservation, so they
    // are caught by this same scan (no separate parked-id list): a parked
    // instance is an unconditional reference (its render handle no longer
    // resolves), a live one while its render identity is alive.
    engine.bindings.ForEachVoiceEffectInstanceOf(
        id, [&](VnVoiceHandle render, bool parked) {
            if (parked || engine.voices.IsAlive(render)) {
                referenced = true;
            }
        });
    if (referenced) {
        return VN_IN_USE;
    }
    for (const ParkRecord& rec : engine.parkRecords) {
        if (!rec.active) {
            continue;
        }
        for (const ParamSystem::InstanceState& inst : rec.bindingInstances) {
            if (inst.definitionId == id) {
                return VN_IN_USE;
            }
        }
    }
    for (const PendingStartRecord& rec : engine.pendingStarts) {
        if (!rec.active) {
            continue;
        }
        for (std::uint32_t i = 0; i < rec.pinnedBindingCount; ++i) {
            if (rec.pinnedBindings[i].bindingId == id) {
                return VN_IN_USE;
            }
        }
    }
    const VnResult result = engine.bindings.UnregisterBinding(id);
    if (result == VN_OK) {
        // Only inert leftovers (dead voices awaiting slot reuse) can
        // remain; removing them keeps the recycled definition slot
        // unreadable through stale instances.
        engine.params.PurgeInstancesOf(id);
        engine.bindings.PurgeVoiceEffectInstancesOf(id);
    }
    return result;
}

VnResult UnregisterBinding(Engine& engine, BindingId id) {
    return UnregisterBindingImpl(engine, id, 0);
}

VnResult UnregisterPackBinding(Engine& engine, BindingId id,
                               VnPackHandle owner) {
    if (owner == 0 || engine.bindings.DefinitionOwnerOf(id) != owner) {
        return VN_IN_USE;
    }
    return UnregisterBindingImpl(engine, id, owner);
}

VnResult ReplaceBinding(Engine& engine, BindingId id, VnVariableId variableId,
                        std::uint32_t scopeKind, std::uint32_t targetId,
                        const CurvePoint* points,
                        const CurveHandlePair* handles,
                        std::uint32_t pointCount,
                        std::uint32_t transitionMs) {
    BindingTable::PreparedDefinitionToken prepared;
    const VnResult valid = engine.bindings.PrepareReplaceDefinition(
        id, variableId, scopeKind, targetId, points, handles, pointCount,
        transitionMs, &prepared);
    if (valid != VN_OK) {
        return valid;
    }
    const BindingTable::Definition* definition = engine.bindings.Find(id);
    if (definition != nullptr && definition->scopeKind == kTargetScopeVoice &&
        definition->targetId == kTargetVoicePitch &&
        ::BindingReplaceTouchesGuardedVoice(engine, id)) {
        engine.commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    engine.bindings.CommitPreparedDefinition(&prepared);
    return VN_OK;
}

bool VariableConsumerBlocked(const Engine& engine,
                             VnVariableId variableId) noexcept {
    return engine.variables.BlocksVariableConsumer(variableId);
}

bool HasPendingBusPublicationTarget(const Engine& engine, const BusPublicationTarget& key,
    const PackPendingRevision* skip = nullptr) noexcept {
    for (const auto& pending : engine.logicPacks.pending) {
        if (&pending != skip && std::binary_search(pending.publicationTargets.begin(),
                pending.publicationTargets.end(), key)) return true;
    }
    return false;
}

// The pending directory owns future demand. Count its union with live targets,
// including the generation that will receive each pending publication.
std::uint64_t BusPublicationUnionCount(const Engine& engine,
    const PackPendingRevision* skip,
    std::span<const BusPublicationTarget> extra) noexcept {
    std::uint64_t count = engine.bindings.Dependencies().BusPublicationTargetCount();
    for (const auto& pending : engine.logicPacks.pending) {
        if (&pending == skip) continue;
        for (const auto& key : pending.publicationTargets) {
            if (engine.bindings.Dependencies().HasBusPublicationTarget(key)) continue;
            bool earlier = false;
            for (const auto& prior : engine.logicPacks.pending) {
                if (&prior == &pending) break;
                if (&prior != skip && std::binary_search(prior.publicationTargets.begin(),
                        prior.publicationTargets.end(), key)) { earlier = true; break; }
            }
            if (!earlier) ++count;
        }
    }
    for (const auto& key : extra)
        if (!engine.bindings.Dependencies().HasBusPublicationTarget(key) && !HasPendingBusPublicationTarget(engine, key, skip)) ++count;
    return count;
}

VnResult AttachBinding(Engine& engine, BindingId id, std::uint32_t scopeKind,
                       VnObjectId objectId) {
    std::uint32_t busIndex = 0;
    if (scopeKind == kTargetScopeBus ||
        scopeKind == VN_TARGET_SCOPE_BUS_EFFECT_PARAM) {
        busIndex = engine.buses.FindIndex(objectId);
        if (busIndex == kInvalidBusIndex) {
            return VN_UNKNOWN_ID;
        }
    } else if (scopeKind == kTargetScopeVoice) {
        if (engine.registry.CookieOf(objectId) == 0) {
            bool knownHost = false;
            const auto world = engine.variables.CurrentPlayableWorld();
            for (std::uint32_t i = 0; !knownHost && i < world.propertyCount; ++i)
                knownHost = world.properties[i].stableId == objectId;
            if (!knownHost) {
                return VN_UNKNOWN_ID;
            }
        }
    } else {
        // Unsupported scope refused, never guessed. VN_TARGET_SCOPE_VOICE_-
        // EFFECT_PARAM lands here too: a voice-effect binding attaches to a
        // LIVE voice via Vn_ApplyVoiceBinding, not to a playable id — no
        // playable-id attach path exists for it.
        return VN_INVALID_ARG;
    }
    // A bus-effect binding attaches only to a slot that already holds the
    // matching effect type and a bindable parameter: an empty slot, a
    // mismatched installed type, or a slot beyond the bus's fx slots is refused
    // VN_INVALID_ARG with zero side effects (no dormant bind-before-install on
    // the live path). The fold-time type recheck remains as defense in depth.
    if (scopeKind == VN_TARGET_SCOPE_BUS_EFFECT_PARAM) {
        const BindingTable::Definition* def = engine.bindings.Find(id);
        if (def == nullptr) {
            return VN_UNKNOWN_ID;
        }
        if (engine.buses.PreviewEffectOwned(engine.buses.RefAt(busIndex))) return VN_IN_USE;
        if (!engine.effectParamTargets.CanBind(
                EffectParamTargetStore::Scope::Bus, busIndex,
                UnpackEffectParamLocator(def->targetId))) {
            return VN_INVALID_ARG;
        }
    }
    // Section 10.4: every attach runs the publication-capacity check.
    // The pure precheck keeps the ordering side-effect-free: only an
    // otherwise-admissible attach consumes worst-case growth, so a pool
    // or validation refusal never needs a capacity undo.
    const VnResult pre = engine.bindings.CanAttach(id, scopeKind, objectId);
    const auto targetGeneration =
        scopeKind == kTargetScopeBus || scopeKind == VN_TARGET_SCOPE_BUS_EFFECT_PARAM
            ? engine.buses.GenerationAt(busIndex) : 0u;
    if (pre != VN_OK) {
        // Re-route through attach so a pool-full refusal logs the
        // pool-naming record exactly once.
        return engine.bindings.Attach(id, scopeKind, objectId, busIndex,
                                      &engine.logicLogRing, 0, targetGeneration);
    }
    const BindingTable::Definition* definition = engine.bindings.Find(id);
    if (definition != nullptr &&
        definition->sourceKind == BindingSourceKind::Variable &&
        VariableConsumerBlocked(engine, definition->variableId)) {
        engine.commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // Effect-parameter bindings emit on their own command path (opcodes 14/22
    // via the update's fold+flush), not through the property publisher's
    // transaction, so they do not consume its section-10.4 worst-case budget.
    if (scopeKind == kTargetScopeVoice) {
        const auto count = engine.bindings.VoiceAttachmentCount(objectId);
        if (count == UINT32_MAX) return VN_OUT_OF_MEMORY;
        const std::pair<VnObjectId, std::uint32_t> demand{objectId, count + 1u};
        const auto prepared = engine.PrepareNativeBindingGrowth({&demand, 1});
        if (prepared != VN_OK) return prepared;
    }
    const BusPublicationTarget publication{busIndex, targetGeneration, definition->targetId};
    const bool usesPublisher = scopeKind == kTargetScopeBus && definition->sourceKind == BindingSourceKind::Variable &&
        !engine.bindings.Dependencies().HasBusPublicationTarget(publication) &&
        !HasPendingBusPublicationTarget(engine, publication);
    if (scopeKind == kTargetScopeBus && definition != nullptr &&
        !engine.busTargets.PrepareActivity(busIndex, definition->targetId)) {
        return VN_BACKPRESSURE;
    }
    if (usesPublisher &&
        !engine.propertyPublisher.TryGrowWorstCase(1, &engine.logicLogRing)) {
        return VN_INVALID_CONFIG;
    }
    const VnResult result = engine.bindings.Attach(
        id, scopeKind, objectId, busIndex, &engine.logicLogRing, 0, targetGeneration);
    if (result != VN_OK) {
        if (usesPublisher) {
            engine.propertyPublisher.ShrinkWorstCase(1); // defensive undo
        }
    } else if (scopeKind == kTargetScopeBus) {
        // The control graph grew: the next update's loop scan refreshes
        // the section-11.5 freeze marks against the new wiring.
    }
    return result;
}

VnResult DetachBinding(Engine& engine, BindingId id, std::uint32_t scopeKind,
                       VnObjectId objectId) {
    // A departing BUS contribution marks its target in the store (ramping
    // back to neutral over the definition's transitionMs at the next
    // publication); detaching also shrinks the control graph, so the next
    // update rescans the section-11.5 freeze marks.
    const auto* attachment = engine.bindings.FindAttachment(id, scopeKind, objectId);
    if (attachment == nullptr) {
        return VN_UNKNOWN_ID;
    }
    const BindingTable::Definition* definition = engine.bindings.Find(id);
    if (scopeKind == kTargetScopeVoice && definition != nullptr &&
        definition->targetId == kTargetVoicePitch &&
        ::BindingDetachTouchesGuardedVoice(engine, id, objectId)) {
        engine.commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const bool usesPublisher = scopeKind == kTargetScopeBus && definition != nullptr &&
        definition->sourceKind == BindingSourceKind::Variable;
    const BusPublicationTarget publication{attachment->busIndex, attachment->targetGeneration,
                                           definition == nullptr ? UINT32_MAX : definition->targetId};
    const VnResult result =
        engine.bindings.Detach(id, scopeKind, objectId, &engine.busTargets);
    if (result != VN_OK) {
        return result;
    }
    // Symmetric with AttachBinding: effect-parameter attachments never grew the
    // publisher's worst-case budget, so their detach must not shrink it.
    if (usesPublisher && !engine.bindings.Dependencies().HasBusPublicationTarget(publication) &&
        !HasPendingBusPublicationTarget(engine, publication)) {
        engine.propertyPublisher.ShrinkWorstCase(1);
    }
    if (scopeKind == kTargetScopeVoice) {
        // Section 5.3: detach stops future instantiation AND neutralizes
        // the live instances born from this attachment (their
        // contribution ramps to neutral with the definition's
        // transitionMs; the slots free when their voices end). Parked
        // logical voices hold live instances, so their identity lists
        // shed the attachment too; pending-start pinned sets are
        // deliberately NOT altered (section 5.7 — an already-resolved
        // queued play keeps its resolved set).
        engine.params.NeutralizeInstancesOf(id, objectId);
        for (ParkRecord& rec : engine.parkRecords) {
            if (!rec.active) {
                continue;
            }
            for (std::size_t i = rec.bindingInstances.size(); i-- > 0;) {
                const ParamSystem::InstanceState& inst =
                    rec.bindingInstances[i];
                if (inst.definitionId == id && !inst.viaApply &&
                    inst.attachmentObjectId == objectId) {
                    rec.bindingInstances.erase(rec.bindingInstances.begin() +
                                               static_cast<std::ptrdiff_t>(i));
                }
            }
        }
    }
    return VN_OK;
}

bool PrepareVoiceBindings(Engine& engine,
    std::vector<ParamSystem::PreparedBindingToken>& preparations, std::size_t count) noexcept {
    try {
        if (count > preparations.capacity() && !engine.AllowNativeBackingAllocation()) return false;
        preparations.resize(count);
        for (auto& preparation : preparations)
            if (!preparation.IsPrepared() && !engine.params.PrepareBinding(&preparation)) return false;
        return true;
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return false;
    } catch (const std::length_error&) {
        return false;
    }
}

VnResult ApplyVoiceBinding(Engine& engine, VnVoiceHandle publicHandle,
                           BindingId id) {
    const BindingTable::Definition* def = engine.bindings.Find(id);
    if (def == nullptr) {
        return VN_UNKNOWN_ID;
    }
    const VoiceLedger::Resolved resolved =
        engine.ledger.Classify(publicHandle);
    // Voice-effect-parameter scope: apply to the live voice via the effect-
    // parameter instance layer (BindingTable), leaving ParamSystem's built-in
    // target instance layer untouched. The definition's locator names the fx
    // slot / parameter; slot/type/index liveness against the installed effect
    // is enforced by the store at fold time.
    if (def->scopeKind == VN_TARGET_SCOPE_VOICE_EFFECT_PARAM) {
        if (resolved.kind == VoiceLedger::HandleKind::Parked) {
            ParkRecord& rec = engine.parkRecords[resolved.ledgerSlot];
            const EffectParamLocator locator =
                UnpackEffectParamLocator(def->targetId);
            bool compatibleEffect = false;
            for (const CapturedEffect& effect : rec.effects) {
                if (effect.slot == locator.slot &&
                    effect.type == locator.effectType &&
                    locator.paramIndex <
                        EffectParamCount(effect.type)) {
                    compatibleEffect = true;
                    break;
                }
            }
            if (!compatibleEffect) {
                return VN_INVALID_ARG;
            }
            const VnResult pre =
                engine.bindings.CanApplyVoiceEffectInstance(
                    id, publicHandle, rec.parkedRenderHandle);
            if (pre == VN_OK &&
                def->sourceKind == BindingSourceKind::Variable &&
                VariableConsumerBlocked(engine, def->variableId)) {
                engine.commands.NoteBackpressure();
                return VN_BACKPRESSURE;
            }
            const VnResult applied =
                engine.bindings.ApplyVoiceEffectInstance(
                    id, publicHandle, rec.parkedRenderHandle,
                    &engine.logicLogRing, rec.stateEmitter);
            if (applied == VN_OK) {
                if (!engine.bindings.PrepareVoiceEffectInstancePark(rec.parkedRenderHandle)) {
                    (void)engine.bindings.ClearVoiceEffectInstance(rec.parkedRenderHandle, id);
                    return kResultNoBinding;
                }
                engine.bindings.ParkVoiceEffectInstances(
                    rec.parkedRenderHandle);
            }
            return applied;
        }
        if (resolved.kind != VoiceLedger::HandleKind::Live) {
            return VN_STALE_HANDLE;
        }
        const VnResult voiceLive =
            engine.voices.CheckLive(resolved.renderHandle);
        if (voiceLive != VN_OK) {
            return voiceLive;
        }
        // The effect must already be installed at the locator's slot with the
        // matching type and a bindable parameter: an empty slot, a mismatched
        // type, or a slot beyond fxSlotsPerVoice is refused VN_INVALID_ARG with
        // zero side effects (no dormant bind-before-install on the live path).
        if (!engine.effectParamTargets.CanBind(
                EffectParamTargetStore::Scope::Voice,
                resolved.renderHandle,
                UnpackEffectParamLocator(def->targetId))) {
            return VN_INVALID_ARG;
        }
        const VnResult pre = engine.bindings.CanApplyVoiceEffectInstance(
            id, publicHandle, resolved.renderHandle);
        if (pre == VN_OK &&
            def->sourceKind == BindingSourceKind::Variable &&
            VariableConsumerBlocked(engine, def->variableId)) {
            engine.commands.NoteBackpressure();
            return VN_BACKPRESSURE;
        }
        return engine.bindings.ApplyVoiceEffectInstance(
            id, publicHandle, resolved.renderHandle,
            &engine.logicLogRing, engine.params.EmitterHandleOf(resolved.renderHandle));
    }
    if (def->scopeKind != kTargetScopeVoice) {
        return VN_INVALID_ARG;
    }
    if (resolved.kind == VoiceLedger::HandleKind::Parked) {
        ParkRecord& rec = engine.parkRecords[resolved.ledgerSlot];
        for (const ParamSystem::InstanceState& instance :
             rec.bindingInstances) {
            if (instance.definitionId == id && instance.viaApply) {
                return VN_IN_USE;
            }
        }
        try { rec.bindingInstances.reserve(rec.bindingInstances.size() + 1u); }
        catch (...) {
            detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::BindingStorage);
            return VN_OUT_OF_MEMORY;
        }
        bool targetAlreadyOwned = false;
        for (const ParamSystem::BindingState& binding : rec.bindings) {
            if (binding.targetId == def->targetId) {
                targetAlreadyOwned = true;
                break;
            }
        }
        if (!targetAlreadyOwned) {
            for (const ParamSystem::InstanceState& instance :
                 rec.bindingInstances) {
                const BindingTable::Definition* existing =
                    engine.bindings.Find(instance.definitionId);
                if (existing != nullptr &&
                    existing->scopeKind == kTargetScopeVoice &&
                    existing->targetId == def->targetId) {
                    targetAlreadyOwned = true;
                    break;
                }
            }
        }
        if (def->sourceKind == BindingSourceKind::Variable &&
            VariableConsumerBlocked(engine, def->variableId)) {
            engine.commands.NoteBackpressure();
            return VN_BACKPRESSURE;
        }
        if (def->targetId == kTargetVoicePitch &&
            ::GuardCompletionMutation(engine, publicHandle) != VN_OK) {
            return VN_BACKPRESSURE;
        }
        if (!targetAlreadyOwned &&
            !engine.propertyPublisher.TryGrowWorstCase(
                1, &engine.logicLogRing)) {
            return VN_INVALID_CONFIG;
        }
        ParamSystem::InstanceState instance;
        instance.definitionId = id;
        instance.attachmentObjectId = {};
        instance.viaApply = true;
        rec.bindingInstances.push_back(instance);
        if (!targetAlreadyOwned) {
            ++rec.instanceReservedTargets;
        }
        return VN_OK;
    }
    if (resolved.kind != VoiceLedger::HandleKind::Live) {
        return VN_STALE_HANDLE;
    }
    const VnResult live = engine.voices.CheckLive(resolved.renderHandle);
    if (live != VN_OK) {
        return live;
    }
    const BindingDefinitionView view = engine.bindings.ViewOf(*def);
    const ParamSystem::InstanceBindResult pre =
        engine.params.CanBindVoiceInstance(view, resolved.renderHandle,
                                           /*attachmentObjectId=*/{},
                                           /*viaApply=*/true);
    if (pre != ParamSystem::InstanceBindResult::Ok) {
        switch (engine.params.BindVoiceInstance(
            view, resolved.renderHandle, /*attachmentObjectId=*/{},
            /*viaApply=*/true)) {
        case ParamSystem::InstanceBindResult::Duplicate:
            return VN_IN_USE;
        case ParamSystem::InstanceBindResult::CapacityRefused:
            return VN_INVALID_CONFIG;
        case ParamSystem::InstanceBindResult::SlotCeiling:
        case ParamSystem::InstanceBindResult::TableFull:
        default: {
            ++engine.bindingInstanceRefusedCount;
            LogRecord record{};
            record.level = VN_LOG_WARN;
            record.code = kLogCodeBindingPoolExhausted;
            record.arg0 = kBindingPoolVoiceInstances;
            record.arg1 = engine.params.BindingCapacity();
            engine.logicLogRing.Push(record);
            return kResultNoBinding;
        }
        }
    }
    if (pre == ParamSystem::InstanceBindResult::Ok &&
        def->sourceKind == BindingSourceKind::Variable &&
        VariableConsumerBlocked(engine, def->variableId)) {
        engine.commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    ParamSystem::PreparedBindingToken preparation;
    if (!engine.params.PrepareBinding(&preparation)) return VN_BACKPRESSURE;
    if (def->targetId == kTargetVoicePitch &&
        ::GuardCompletionMutation(engine, publicHandle) != VN_OK) {
        return VN_BACKPRESSURE;
    }
    switch (engine.params.BindVoiceInstance(view,
                                            resolved.renderHandle,
                                            /*attachmentObjectId=*/{},
                                            /*viaApply=*/true, &preparation)) {
    case ParamSystem::InstanceBindResult::Ok:
        return VN_OK;
    case ParamSystem::InstanceBindResult::Duplicate:
        return VN_IN_USE;
    case ParamSystem::InstanceBindResult::CapacityRefused:
        // The section-10.4 growth refusal already logged both numbers.
        return VN_INVALID_CONFIG;
    case ParamSystem::InstanceBindResult::SlotCeiling:
    case ParamSystem::InstanceBindResult::TableFull:
    default: {
        ++engine.bindingInstanceRefusedCount;
        LogRecord record{};
        record.level = VN_LOG_WARN;
        record.code = kLogCodeBindingPoolExhausted;
        record.arg0 = kBindingPoolVoiceInstances;
        record.arg1 = engine.params.BindingCapacity();
        engine.logicLogRing.Push(record);
        return kResultNoBinding;
    }
    }
}

VnResult ClearVoiceBinding(Engine& engine, VnVoiceHandle publicHandle,
                           BindingId id) {
    const VoiceLedger::Resolved resolved =
        engine.ledger.Classify(publicHandle);
    const BindingTable::Definition* def = engine.bindings.Find(id);
    if (resolved.kind == VoiceLedger::HandleKind::Parked) {
        ParkRecord& rec = engine.parkRecords[resolved.ledgerSlot];
        if (def != nullptr &&
            def->scopeKind == VN_TARGET_SCOPE_VOICE_EFFECT_PARAM) {
            return engine.bindings.ClearVoiceEffectInstance(
                       rec.parkedRenderHandle, id)
                       ? VN_OK
                       : VN_UNKNOWN_ID;
        }
        for (std::size_t i = 0; i < rec.bindingInstances.size(); ++i) {
            const ParamSystem::InstanceState& instance =
                rec.bindingInstances[i];
            if (instance.definitionId != id || !instance.viaApply) {
                continue;
            }
            const std::uint32_t targetId =
                def != nullptr ? def->targetId : UINT32_MAX;
            if (targetId == kTargetVoicePitch &&
                ::GuardCompletionMutation(engine, publicHandle) != VN_OK) {
                return VN_BACKPRESSURE;
            }
            rec.bindingInstances.erase(rec.bindingInstances.begin() +
                                       static_cast<std::ptrdiff_t>(i));
            if (targetId != UINT32_MAX) {
                bool targetStillOwned = false;
                for (const ParamSystem::BindingState& binding :
                     rec.bindings) {
                    if (binding.targetId == targetId) {
                        targetStillOwned = true;
                        break;
                    }
                }
                if (!targetStillOwned) {
                    for (const ParamSystem::InstanceState& remaining :
                         rec.bindingInstances) {
                        const BindingTable::Definition* existing =
                            engine.bindings.Find(
                                remaining.definitionId);
                        if (existing != nullptr &&
                            existing->scopeKind ==
                                kTargetScopeVoice &&
                            existing->targetId == targetId) {
                            targetStillOwned = true;
                            break;
                        }
                    }
                }
                if (!targetStillOwned &&
                    rec.instanceReservedTargets > 0) {
                    engine.propertyPublisher.ShrinkWorstCase(1);
                    --rec.instanceReservedTargets;
                }
            }
            return VN_OK;
        }
        return VN_UNKNOWN_ID;
    }
    if (resolved.kind != VoiceLedger::HandleKind::Live) {
        return VN_STALE_HANDLE;
    }
    const VnResult live = engine.voices.CheckLive(resolved.renderHandle);
    if (live != VN_OK) {
        return live;
    }
    // A voice-effect-parameter binding's instance lives in the effect-parameter
    // layer; its removal returns the parameter to its base at the next fold.
    if (def != nullptr &&
        def->scopeKind == VN_TARGET_SCOPE_VOICE_EFFECT_PARAM) {
        return engine.bindings.ClearVoiceEffectInstance(resolved.renderHandle, id)
                   ? VN_OK
                   : VN_UNKNOWN_ID;
    }
    if (def != nullptr && def->scopeKind == kTargetScopeVoice &&
        def->targetId == kTargetVoicePitch) {
        bool hasExactInstance = false;
        engine.params.ForEachInstance(
            [&](const ParamSystem::InstanceCaptureRow& row) {
                if (row.handle == resolved.renderHandle &&
                    row.definitionId == id && row.viaApply &&
                    !row.neutralized) {
                    hasExactInstance = true;
                }
            });
        if (!hasExactInstance) {
            return VN_UNKNOWN_ID;
        }
        if (::GuardCompletionMutation(engine, publicHandle) != VN_OK) {
            return VN_BACKPRESSURE;
        }
    }
    return engine.params.NeutralizeVoiceInstance(resolved.renderHandle, id)
               ? VN_OK
               : VN_UNKNOWN_ID;
}

// --- attribution capture (section 12): the two caller-buffer verbs. Both
// read logic-thread state only, never allocate, and share the buffer /
// truncation contract documented at the public header. ---

#if HARKEN_ENGINE_DEV
namespace {

// Shared buffer validation: requiredCount is mandatory (truncation
// reports through it); a sized buffer must exist and declare a known row
// vintage. Row shapes have a single vintage so far, so the check is an
// exact sizeof match — later vintages widen this the VnConfig way.
template <typename Row>
VnResult ValidateCaptureBuffer(const Row* out, std::uint32_t capacity,
                               const std::uint32_t* requiredCount) {
    if (requiredCount == nullptr) {
        return VN_INVALID_ARG;
    }
    if (capacity > 0 && (out == nullptr || out->structSize != sizeof(Row))) {
        return VN_INVALID_ARG;
    }
    return VN_OK;
}

// Books one capture truncation: counted, and flagged through the
// logic-side ring with the named code. requiredCount already reported
// the full need, so the call itself stays VN_OK.
} // namespace
void NoteCaptureTruncated(harken::Engine& engine, std::uint64_t surface,
                          std::uint64_t required) {
    ++engine.captureTruncationCount;
    harken::LogRecord record{};
    record.level = VN_LOG_WARN;
    record.code = harken::kLogCodeCaptureTruncated;
    record.arg0 = surface;
    record.arg1 = required;
    engine.logicLogRing.Push(record);
}
namespace {

// The value an untouched combine slot reports in a target row: the fold's
// no-op — 0 for the additive domains, the reduction's starting base for
// the min/max domains (a printed 0 would read as a hard filter clamp).
float UntouchedSlotValue(std::uint32_t scopeKind, std::uint32_t targetId,
                         float base) {
    const harken::TargetMeta* meta =
        harken::FindTargetMeta(scopeKind, targetId);
    if (meta == nullptr) {
        return 0.0f;
    }
    switch (meta->domain) {
    case harken::CombineDomain::AddDb:
    case harken::CombineDomain::AddCents:
    case harken::CombineDomain::Add:
    case harken::CombineDomain::AddLogHz:
    case harken::CombineDomain::AddLogQ:
        return 0.0f;
    case harken::CombineDomain::MinHz:
    case harken::CombineDomain::MaxHz:
    case harken::CombineDomain::Max:
        return base;
    }
    return 0.0f;
}

} // namespace

VnResult CapturePropertyTargets(Engine& engine, VnPropertyTargetInfo* out,
                                std::uint32_t capacity,
                                std::uint32_t* requiredCount) {
    const VnResult valid =
        ValidateCaptureBuffer(out, capacity, requiredCount);
    if (valid != VN_OK) {
        return valid;
    }
    std::uint32_t required = 0;
    const auto emit = [&](const VnPropertyTargetInfo& row) {
        if (required < capacity) {
            out[required] = row;
        }
        ++required;
    };
    // Bus rows first, dense (creation) index order x target id order. A
    // bus target is active when a combine slot is set, a publication
    // demand mark is pending, an attachment feeds it, or its committed
    // value sits off the neutral base (the quiescent -18 dB case the
    // capture exists to explain). Pack-authored mix lives in its own
    // slot and is not reported as apiDirectValue.
    const std::uint32_t busCount = engine.buses.BusCount();
    for (std::uint32_t bus = 0; bus < busCount; ++bus) {
        for (std::uint32_t t = 0; t < kBusTargetCount; ++t) {
            std::uint32_t feeders = 0;
            engine.bindings.ForEachBusAttachment(
                [&](const BindingTable::Attachment& a,
                    const BindingTable::Definition& def) {
                    if (a.busIndex == bus && def.targetId == t) {
                        ++feeders;
                    }
                });
            const TargetMeta* meta = FindTargetMeta(kTargetScopeBus, t);
            const float base = meta != nullptr ? meta->neutral : 0.0f;
            const bool authoredActive = engine.busTargets.SlotActive(
                bus, t, BusTargetStore::kSlotAuthoredIndex);
            const bool apiActive = engine.busTargets.SlotActive(
                bus, t, BusTargetStore::kSlotApiDirectIndex);
            const bool varActive = engine.busTargets.SlotActive(
                bus, t, BusTargetStore::kSlotVariableIndex);
            const bool pending =
                engine.busTargets.PendingPublication(bus, t) ||
                engine.variables.HasPendingWriteForBusTarget(engine.bindings,
                                                             bus, t);
            if (!authoredActive && !apiActive && !varActive && !pending &&
                feeders == 0 &&
                engine.busTargets.LastCommitted(bus, t) == base) {
                continue;
            }
            VnPropertyTargetInfo row{};
            row.structSize = sizeof(VnPropertyTargetInfo);
            row.scopeKind = VN_TARGET_SCOPE_BUS;
            row.objectId = engine.buses.IdAt(bus);
            row.targetId = t;
            row.pendingPublication = pending ? 1u : 0u;
            row.base = base;
            row.apiDirectValue =
                apiActive ? engine.busTargets.SlotValue(
                                bus, t, BusTargetStore::kSlotApiDirectIndex)
                          : UntouchedSlotValue(kTargetScopeBus, t, base);
            row.variableValue =
                varActive ? engine.busTargets.SlotValue(
                                bus, t, BusTargetStore::kSlotVariableIndex)
                          : UntouchedSlotValue(kTargetScopeBus, t, base);
            row.finalValue = engine.busTargets.Reduce(bus, t);
            row.activeBindingCount = feeders;
            row.lastPublishedRampMs =
                engine.busTargets.LastPublishedRampMs(bus, t);
            emit(row);
        }
    }
    // Live-voice rows, slot order x target id order. The walker's active
    // predicate is the parameter system's; engine-level voice liveness
    // filters here (an ended render slot awaiting reuse is not a live
    // target), and the row reports the caller's PUBLIC handle.
    engine.params.ForEachActiveTarget(
        [&](const ParamSystem::TargetCaptureRow& r) {
            if (!engine.voices.IsAlive(r.handle)) {
                return;
            }
            VnPropertyTargetInfo row{};
            row.structSize = sizeof(VnPropertyTargetInfo);
            row.scopeKind = VN_TARGET_SCOPE_VOICE;
            row.instanceHandle = engine.ledger.ToPublic(r.handle);
            row.targetId = r.targetId;
            const bool pending =
                r.pendingPublication ||
                engine.variables.HasPendingWriteForVoiceTarget(
                    engine.params, r.handle, r.targetId);
            row.pendingPublication = pending ? 1u : 0u;
            row.base = r.base;
            row.apiDirectValue =
                r.apiActive ? r.apiValue
                            : UntouchedSlotValue(kTargetScopeVoice,
                                                 r.targetId, r.base);
            row.variableValue =
                r.variableActive
                    ? r.variableValue
                    : UntouchedSlotValue(kTargetScopeVoice, r.targetId,
                                         r.base);
            row.finalValue = r.resolved;
            row.activeBindingCount = r.feederCount;
            row.lastPublishedRampMs = r.lastPublishedRampMs;
            emit(row);
        });
    *requiredCount = required;
    if (capacity > 0 && required > capacity) {
        NoteCaptureTruncated(engine, kCaptureSurfaceTargets, required);
    }
    return VN_OK;
}

VnResult CapturePropertyBindings(Engine& engine, VnPropertyBindingInfo* out,
                                 std::uint32_t capacity,
                                 std::uint32_t* requiredCount) {
    const VnResult valid =
        ValidateCaptureBuffer(out, capacity, requiredCount);
    if (valid != VN_OK) {
        return valid;
    }
    std::uint32_t required = 0;
    const auto emit = [&](const VnPropertyBindingInfo& row) {
        if (required < capacity) {
            out[required] = row;
        }
        ++required;
    };
    // 1. Attachment pool entries, pool index order, both scopes. A BUS
    // attachment's contribution is its last realized fold (what the
    // target rows' Variable slot sums); a VOICE attachment is an armed
    // template for future plays and contributes nothing itself.
    engine.bindings.ForEachAttachment(
        [&](const BindingTable::Attachment& a,
            const BindingTable::Definition& def) {
            VnPropertyBindingInfo row{};
            row.structSize = sizeof(VnPropertyBindingInfo);
            row.bindingId = a.bindingId;
            row.variableId = def.variableId;
            row.scopeKind = def.scopeKind;
            row.targetId = def.targetId;
            row.objectId = a.objectId;
            row.definitionRevision = def.revision;
            row.transitionMs = def.transitionMs;
            float input = 0.0f;
            if (engine.params.ScopedVariableValue(nullptr, 0,
                                                  def.variableId, &input)) {
                row.currentInput = input;
            }
            std::uint32_t flags = 0;
            if (a.scopeKind == kTargetScopeBus) {
                if (a.meterFrozen) {
                    flags |= VN_PROPERTY_BINDING_NEUTRALIZING;
                } else if (a.lastHadValue) {
                    flags |= VN_PROPERTY_BINDING_ACTIVE;
                    row.currentContribution = a.lastContribution;
                }
            } else {
                flags |= VN_PROPERTY_BINDING_ACTIVE;
            }
            row.stateFlags = flags;
            emit(row);
        });
    // 2. Live definition-backed instances, table order. Contribution and
    // the ACTIVE flag reflect the last realized evaluation; the input is
    // the Variable's value right now at the voice's emitter scope.
    engine.params.ForEachInstance(
        [&](const ParamSystem::InstanceCaptureRow& r) {
            if (!engine.voices.IsAlive(r.handle)) {
                return; // inert leftover awaiting slot reuse
            }
            VnPropertyBindingInfo row{};
            row.structSize = sizeof(VnPropertyBindingInfo);
            row.bindingId = r.definitionId;
            row.variableId = r.variableId;
            row.scopeKind = VN_TARGET_SCOPE_VOICE;
            row.targetId = r.targetId;
            row.instanceHandle = engine.ledger.ToPublic(r.handle);
            row.definitionRevision = r.lastRevision;
            row.transitionMs = r.transitionMs;
            float input = 0.0f;
            if (engine.params.ScopedVariableValue(&engine.emitters,
                                                  r.emitterHandle,
                                                  r.variableId, &input)) {
                row.currentInput = input;
            }
            // Lifecycle flags are exhaustive for instances: every live
            // entry is either evaluating (ACTIVE — an unset Variable
            // just contributes 0) or on its way out (NEUTRALIZING).
            const std::uint32_t flags =
                r.neutralized ? VN_PROPERTY_BINDING_NEUTRALIZING
                              : VN_PROPERTY_BINDING_ACTIVE;
            // The last realized contribution, unconditionally: inside
            // the clear/detach window it is still the in-force value the
            // target rows' Variable slot folds (the exit evaluation is
            // what zeroes it), and it reads 0 while the Variable has
            // never resolved — so binding rows sum to the target rows in
            // every phase, the section-12 attribution invariant.
            row.currentContribution = r.lastContribution;
            row.stateFlags = flags;
            emit(row);
        });
    // 3. Instance identities held by parked voices (section 5.6) and
    // pinned by pending-start voices (section 5.7): PENDING rows, not
    // currently evaluating. Revision and transition are the definition's
    // current (held identities evaluate the current revision at
    // return/onset), and the contribution is what the current input
    // would apply then — mirroring the parked re-evaluation.
    const auto emitHeldIdentity = [&](BindingId bindingId,
                                      VnVoiceHandle publicHandle,
                                      VnEmitterHandle emitterHandle) {
        const BindingTable::Definition* def = engine.bindings.Find(bindingId);
        if (def == nullptr) {
            return; // defensive: a held identity pins its definition
        }
        VnPropertyBindingInfo row{};
        row.structSize = sizeof(VnPropertyBindingInfo);
        row.bindingId = bindingId;
        row.variableId = def->variableId;
        row.scopeKind = def->scopeKind;
        row.targetId = def->targetId;
        row.instanceHandle = publicHandle;
        row.definitionRevision = def->revision;
        row.transitionMs = def->transitionMs;
        float input = 0.0f;
        if (engine.params.ScopedVariableValue(&engine.emitters,
                                              emitterHandle,
                                              def->variableId, &input)) {
            row.currentInput = input;
            row.currentContribution = def->Evaluate(input);
        }
        row.stateFlags = VN_PROPERTY_BINDING_PENDING;
        emit(row);
    };
    for (const ParkRecord& rec : engine.parkRecords) {
        const auto slot = engine.parkRecords.IndexOf(rec);
        if (!rec.active) {
            continue;
        }
        const VnVoiceHandle publicHandle = engine.ledger.PublicHandleForSlot(
            static_cast<std::uint32_t>(slot));
        for (const ParamSystem::InstanceState& inst : rec.bindingInstances) {
            emitHeldIdentity(inst.definitionId, publicHandle,
                             rec.stateEmitter);
        }
    }
    for (const PendingStartRecord& rec : engine.pendingStarts) {
        if (!rec.active) {
            continue;
        }
        for (std::uint32_t i = 0; i < rec.pinnedBindingCount; ++i) {
            emitHeldIdentity(rec.pinnedBindings[i].bindingId,
                             rec.publicHandle, rec.emitterHandle);
        }
    }
    *requiredCount = required;
    if (capacity > 0 && required > capacity) {
        NoteCaptureTruncated(engine, kCaptureSurfaceBindings, required);
    }
    return VN_OK;
}

static_assert(static_cast<std::uint32_t>(EffectParamUnit::Db) ==
                  VN_EFFECT_PARAMETER_UNIT_DB &&
              static_cast<std::uint32_t>(EffectParamUnit::Linear) ==
                  VN_EFFECT_PARAMETER_UNIT_LINEAR &&
              static_cast<std::uint32_t>(EffectParamUnit::Hz) ==
                  VN_EFFECT_PARAMETER_UNIT_HZ &&
              static_cast<std::uint32_t>(EffectParamUnit::Q) ==
                  VN_EFFECT_PARAMETER_UNIT_Q &&
              static_cast<std::uint32_t>(EffectParamUnit::Ms) ==
                  VN_EFFECT_PARAMETER_UNIT_MS,
              "public effect parameter units must mirror the registry");
static_assert(static_cast<std::uint32_t>(EffectParamCombine::AddDb) ==
                  VN_EFFECT_PARAMETER_COMBINE_ADD_DB &&
              static_cast<std::uint32_t>(EffectParamCombine::Multiply) ==
                  VN_EFFECT_PARAMETER_COMBINE_MULTIPLY &&
              static_cast<std::uint32_t>(EffectParamCombine::AddLogHz) ==
                  VN_EFFECT_PARAMETER_COMBINE_ADD_LOG_HZ &&
              static_cast<std::uint32_t>(EffectParamCombine::AddLogQ) ==
                  VN_EFFECT_PARAMETER_COMBINE_ADD_LOG_Q &&
              static_cast<std::uint32_t>(EffectParamCombine::None) ==
                  VN_EFFECT_PARAMETER_COMBINE_NONE &&
              static_cast<std::uint32_t>(EffectParamCombine::AddLogTime) ==
                  VN_EFFECT_PARAMETER_COMBINE_ADD_LOG_TIME,
              "public effect parameter combines must mirror the registry");
static_assert(kTargetVoiceVolume == VN_TARGET_VOICE_VOLUME &&
                  kTargetVoicePitch == VN_TARGET_VOICE_PITCH &&
                  kTargetVoiceLowpassCutoff ==
                      VN_TARGET_VOICE_LOWPASS_CUTOFF &&
                  kTargetVoiceHighpassCutoff ==
                      VN_TARGET_VOICE_HIGHPASS_CUTOFF &&
                  kTargetVoicePan == VN_TARGET_VOICE_PAN &&
                  kTargetVoiceWidth == VN_TARGET_VOICE_WIDTH &&
                  kTargetVoiceLowShelfGainDb ==
                      VN_TARGET_VOICE_LOW_SHELF_GAIN_DB &&
                  kTargetVoiceLowpassQ == VN_TARGET_VOICE_LOWPASS_Q &&
                  kTargetVoiceHighpassQ == VN_TARGET_VOICE_HIGHPASS_Q &&
                  kTargetVoiceLowShelfFreqHz ==
                      VN_TARGET_VOICE_LOW_SHELF_FREQUENCY_HZ &&
                  kTargetVoiceLowShelfQ == VN_TARGET_VOICE_LOW_SHELF_Q &&
                  kTargetVoiceHighShelfGainDb ==
                      VN_TARGET_VOICE_HIGH_SHELF_GAIN_DB &&
                  kTargetVoiceHighShelfFreqHz ==
                      VN_TARGET_VOICE_HIGH_SHELF_FREQUENCY_HZ &&
                  kTargetVoiceHighShelfQ == VN_TARGET_VOICE_HIGH_SHELF_Q,
              "public voice target ids must mirror the runtime table");

VnResult CaptureEffectCapabilities(Engine& engine, VnEffectCapability* out,
                                   std::uint32_t capacity,
                                   std::uint32_t* requiredCount) {
    const VnResult valid =
        ValidateCaptureBuffer(out, capacity, requiredCount);
    if (valid != VN_OK) {
        return valid;
    }
    const std::uint32_t required = kEffectRegistryRowCount;
    *requiredCount = required;
    const std::uint32_t written =
        std::min(capacity, required);
    for (std::uint32_t i = 0; i < written; ++i) {
        const EffectRegistryRow& source = kEffectRegistry[i];
        VnEffectCapability row{};
        row.structSize = sizeof(VnEffectCapability);
        row.effectType = source.effectType;
        row.descriptorSize = source.descriptorSize;
        row.descriptorVintage = source.descriptorVintage;
        row.parameterCount = source.paramCount;
        row.hostScopeMask = source.hostScopeMask;
        out[i] = row;
    }
    if (capacity > 0 && required > capacity) {
        NoteCaptureTruncated(engine, kCaptureSurfaceEffectCapabilities,
                             required);
    }
    return VN_OK;
}

VnResult CaptureEffectParameterCapabilities(
    Engine& engine, VnEffectParameterCapability* out,
    std::uint32_t capacity, std::uint32_t* requiredCount) {
    const VnResult valid =
        ValidateCaptureBuffer(out, capacity, requiredCount);
    if (valid != VN_OK) {
        return valid;
    }
    std::uint32_t required = 0;
    for (std::uint32_t effectIndex = 0;
         effectIndex < kEffectRegistryRowCount; ++effectIndex) {
        required += kEffectRegistry[effectIndex].paramCount;
    }
    *requiredCount = required;
    std::uint32_t emitted = 0;
    for (std::uint32_t effectIndex = 0;
         effectIndex < kEffectRegistryRowCount && emitted < capacity;
         ++effectIndex) {
        const EffectRegistryRow& effect = kEffectRegistry[effectIndex];
        for (std::uint32_t paramIndex = 0;
             paramIndex < effect.paramCount && emitted < capacity;
             ++paramIndex) {
            const EffectParamMeta& source = effect.params[paramIndex];
            VnEffectParameterCapability row{};
            row.structSize = sizeof(VnEffectParameterCapability);
            row.effectType = effect.effectType;
            row.parameterIndex = paramIndex;
            row.unit = static_cast<std::uint32_t>(source.unit);
            row.combine = static_cast<std::uint32_t>(source.combine);
            row.flags =
                source.combine != EffectParamCombine::None
                    ? VN_EFFECT_PARAMETER_BINDABLE
                    : 0u;
            if (source.supportsTransition) {
                row.flags |= VN_EFFECT_PARAMETER_SUPPORTS_TRANSITION;
            }
            row.neutral = source.neutral;
            row.clampMin =
                source.clampMin == kEffectParamClampStrictlyPositive
                    ? std::numeric_limits<float>::denorm_min()
                    : source.clampMin;
            row.clampMax =
                source.clampMax == kEffectParamClampNyquist
                    ? std::nextafter(
                          0.5f *
                              static_cast<float>(
                                  engine.config.mixRate.SampleRate()),
                          0.0f)
                    : source.clampMax ==
                              kEffectParamClampStrictlyBelowOne
                          ? std::nextafter(1.0f, 0.0f)
                          : source.clampMax;
            out[emitted++] = row;
        }
    }
    if (capacity > 0 && required > capacity) {
        NoteCaptureTruncated(
            engine, kCaptureSurfaceEffectParameterCapabilities, required);
    }
    return VN_OK;
}

VnResult CaptureEffectDynamicCapabilities(
    Engine& engine, VnEffectDynamicCapability* out,
    std::uint32_t capacity, std::uint32_t* requiredCount) {
    const VnResult valid =
        ValidateCaptureBuffer(out, capacity, requiredCount);
    if (valid != VN_OK) {
        return valid;
    }
    *requiredCount = kEffectRegistryRowCount;
    const std::uint32_t written =
        (std::min)(capacity, kEffectRegistryRowCount);
    for (std::uint32_t i = 0; i < written; ++i) {
        const EffectRegistryRow& source = kEffectRegistry[i];
        VnEffectDynamicCapability row{};
        row.structSize = sizeof row;
        row.effectType = source.effectType;
        row.acceptedSignalFormsMask = source.dynamicSignalFormsMask;
        row.allowedSourceKindsMask = source.dynamicSourceKindsMask;
        row.allowedBusTapsMask = source.dynamicBusTapsMask;
        row.allowedVoiceTapsMask = source.dynamicVoiceTapsMask;
        row.hostScopeMask = source.hostScopeMask;
        row.maxRawRoutesPerInstance = source.dynamicMaxRawRoutes;
        if (source.dynamicMaxRawRoutes != 0) {
            row.configuredGlobalRouteCapacity =
                engine.config.dynamicRouteCapacity;
            row.configuredBusTapCapacity =
                engine.config.dynamicBusTapCapacity;
            row.configuredVoiceTapCapacity =
                engine.config.dynamicVoiceTapCapacity;
        }
        row.rawBusLatencyBlocks = source.dynamicRawBusLatencyBlocks;
        row.rawVoiceLatencyBlocks = source.dynamicRawVoiceLatencyBlocks;
        row.flags = source.dynamicFlags;
        row.descriptorVintage = source.descriptorVintage;
        row.rawRouteLevelMinDb = source.dynamicRawRouteLevelMinDb;
        row.rawRouteLevelMaxDb = source.dynamicRawRouteLevelMaxDb;
        row.rawRouteLevelDefaultDb =
            source.dynamicRawRouteLevelDefaultDb;
        row.rawRouteCombine = source.dynamicRawRouteCombine;
        row.rawChannelReduction = source.dynamicRawChannelReduction;
        out[i] = row;
    }
    if (capacity > 0 && *requiredCount > capacity) {
        NoteCaptureTruncated(
            engine, kCaptureSurfaceEffectDynamicCapabilities,
            *requiredCount);
    }
    return VN_OK;
}

VnResult CaptureEffectDynamicParameterCapabilities(
    Engine& engine, VnEffectDynamicParameterCapability* out,
    std::uint32_t capacity, std::uint32_t* requiredCount) {
    const VnResult valid =
        ValidateCaptureBuffer(out, capacity, requiredCount);
    if (valid != VN_OK) {
        return valid;
    }
    std::uint32_t required = 0;
    for (std::uint32_t effect = 0;
         effect < kEffectRegistryRowCount; ++effect) {
        for (std::uint32_t parameter = 0;
             parameter < kEffectRegistry[effect].paramCount; ++parameter) {
            if (kEffectRegistry[effect]
                    .params[parameter].dynamicControlSafe) {
                ++required;
            }
        }
    }
    *requiredCount = required;
    std::uint32_t emitted = 0;
    const std::uint32_t smoothingFrames =
        CompressorTransitionFrames(engine.config.mixRate.SampleRate());
    for (std::uint32_t effect = 0;
         effect < kEffectRegistryRowCount && emitted < capacity; ++effect) {
        const EffectRegistryRow& effectRow = kEffectRegistry[effect];
        for (std::uint32_t parameter = 0;
             parameter < effectRow.paramCount && emitted < capacity;
             ++parameter) {
            if (!effectRow.params[parameter].dynamicControlSafe) {
                continue;
            }
            VnEffectDynamicParameterCapability row{};
            row.structSize = sizeof row;
            row.effectType = effectRow.effectType;
            row.parameterIndex = parameter;
            row.acceptedSignalFormsMask = VN_DYNAMIC_SIGNAL_CONTROL;
            row.sourceKindsMask = VN_DYNAMIC_SOURCE_VARIABLE;
            row.updateCadence = VN_DYNAMIC_CADENCE_UPDATE;
            row.smoothingOwner = VN_DYNAMIC_SMOOTHING_EFFECT_INTERNAL;
            row.smoothingFrames = smoothingFrames;
            row.flags = VN_DYNAMIC_PARAM_CONTROL_SAFE;
            out[emitted++] = row;
        }
    }
    if (capacity > 0 && required > capacity) {
        NoteCaptureTruncated(
            engine, kCaptureSurfaceEffectDynamicParameterCapabilities,
            required);
    }
    return VN_OK;
}

float RuntimePeakDb(float linear) {
    if (!std::isfinite(linear) || linear <= 0.0f) {
        return -160.0f;
    }
    const float db = 20.0f * std::log10(linear);
    return db < -160.0f ? -160.0f : db;
}

VnResult CaptureCompressorRuntimeInfo(
    Engine& engine, VnCompressorRuntimeInfo* out,
    std::uint32_t capacity, std::uint32_t* requiredCount) {
    const VnResult valid =
        ValidateCaptureBuffer(out, capacity, requiredCount);
    if (valid != VN_OK) {
        return valid;
    }
    std::uint32_t required = 0;
    const auto emit = [&](const EffectInstanceRef& ref,
                          std::uint32_t hostScope,
                          std::uint32_t hostDenseIndex,
                          VnObjectId objectId, std::uint64_t internalIdentity,
                          std::uint64_t publicIdentity,
                          std::uint32_t effectSlot) {
        VnCompressorRuntimeInfo info{};
        info.structSize = sizeof info;
        info.objectId = objectId;
        info.instanceHandle = publicIdentity;
        info.hostScope = hostScope;
        info.effectSlot = effectSlot;
        info.stateFlags = VN_COMPRESSOR_RUNTIME_STALE;
        info.mainInputPeakDb = -160.0f;
        info.detectorPeakDb = -160.0f;
        info.outputPeakDb = -160.0f;

        CompressorRuntimePayload payload{};
        const bool coherent =
            engine.effectBank.CaptureCompressorRuntime(ref, &payload);
        const bool identityMatches =
            payload.poolGeneration == ref.generation &&
            payload.hostScope == hostScope &&
            payload.hostDenseIndex == hostDenseIndex &&
            payload.hostIdentity == internalIdentity &&
            payload.hostObjectId == objectId &&
            payload.effectSlot == effectSlot;
        if (identityMatches) {
            info.blockEpoch = payload.blockEpoch;
            info.detectorNonFiniteCount =
                payload.detectorNonFiniteCount;
            info.detectorSaturationCount =
                payload.detectorSaturationCount;
            info.stateFlags = payload.stateFlags;
            if (!coherent) {
                info.stateFlags |= VN_COMPRESSOR_RUNTIME_STALE;
            }
            info.transitionFramesRemaining =
                payload.transitionFramesRemaining;
            info.staleRouteCount = payload.staleRouteCount;
            info.mainInputPeakDb =
                RuntimePeakDb(payload.mainInputPeakLinear);
            info.detectorPeakDb =
                RuntimePeakDb(payload.detectorPeakLinear);
            info.outputPeakDb =
                RuntimePeakDb(payload.outputPeakLinear);
            info.maxGainReductionDb =
                payload.maxGainReductionDb;
            info.endGainReductionDb =
                payload.endGainReductionDb;
        }
        if (required < capacity) {
            out[required] = info;
        }
        ++required;
    };

    for (std::uint32_t renderSlot = 0;
         renderSlot < engine.voiceEffectInstanceRefs.size();
         ++renderSlot) {
        const VnVoiceHandle renderHandle =
            engine.ledger.CurrentRenderHandle(renderSlot);
        const VnVoiceHandle publicHandle = engine.ledger.ToPublic(renderHandle);
        if (publicHandle == 0) {
            continue;
        }
        for (std::uint32_t effectSlot = 0;
             effectSlot < engine.config.fxSlotsPerVoice; ++effectSlot) {
            const EffectInstanceRef& ref =
                engine.voiceEffectInstanceRefs[renderSlot][effectSlot];
            if (ref.type == VN_EFFECT_COMPRESSOR) {
                emit(ref, VN_EFFECT_HOST_SCOPE_VOICE, renderSlot,
                     {}, renderHandle, publicHandle, effectSlot);
            }
        }
    }
    const std::uint32_t busCount = engine.buses.BusCount();
    for (std::uint32_t bus = 0; bus < busCount; ++bus) {
        if (!engine.buses.AliveAt(bus)) {
            continue;
        }
        for (std::uint32_t effectSlot = 0;
             effectSlot < engine.config.fxSlotsPerBus; ++effectSlot) {
            const EffectInstanceRef& ref =
                engine.BusEffectRefs(bus)[effectSlot];
            if (ref.type == VN_EFFECT_COMPRESSOR) {
                const VnBusId busId = engine.buses.IdAt(bus);
                emit(ref, VN_EFFECT_HOST_SCOPE_BUS, bus, busId, 0, 0,
                     effectSlot);
            }
        }
    }
    *requiredCount = required;
    if (capacity > 0 && required > capacity) {
        NoteCaptureTruncated(
            engine, kCaptureSurfaceCompressorRuntime, required);
    }
    return VN_OK;
}
#endif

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

// Forward declarations for the bus-graph/send helpers defined at the end of
// this namespace: the park/pending/return paths above use them before their
// definitions.
class AdmittedCommandWriter;
void ResetVoiceSendMirror(harken::Engine& engine, std::uint32_t slot);
void CancelPreparedVoiceSends(harken::Engine& engine, harken::PreparedVoiceSends& prepared) noexcept;
VnResult PrepareFutureVoiceSends(harken::Engine& engine, VnVoiceHandle render,
    const harken::VoiceSendConfigs& sends, harken::PreparedVoiceSends& prepared) noexcept;
VnResult InstallFutureVoiceSends(harken::Engine& engine, VnVoiceHandle render,
    const harken::VoiceSendConfigs& sends, harken::PreparedVoiceSends& prepared) noexcept;

// The shared raw-Voice start implementation. actionEmitterPlay=true marks an
// Action PLAY Step
// fired at a live emitter: a multichannel resolved leaf degrades to 2D in the
// play path instead of being refused, because the Action layer cannot know a
// container leaf's channel count without committing the selection a second time.
// The optional output reports that demotion to the Action caller without
// coupling this shared path to Action identity or logging.
VnResult PlayImpl(const VnPlayDesc* desc, VnVoiceHandle* outHandle,
                  const harken::MonitorRequestContext& request, bool actionEmitterPlay,
                  bool* outDemotedToTwoD = nullptr,
                  harken::monitor::RequestObservation* observation = nullptr);

// The resampler's supported playback-rate span. The lower bound mirrors
// the API-level ceiling symmetrically in cents (+/-7200), so binding
// curves cannot drive the advance rate to extremes the render path was
// never designed for.
constexpr double kMinWireRatio = 1.0 / 64.0;
constexpr double kMaxWireRatio = 64.0;

double ClampWireRatio(double ratio) {
    if (!(ratio >= kMinWireRatio)) {
        return kMinWireRatio;
    }
    if (ratio > kMaxWireRatio) {
        return kMaxWireRatio;
    }
    return ratio;
}

// Converts resolved cents to the wire ratio, clamped into the supported
// span. exp2 of a finite cents value can still overflow to infinity; the
// negated comparisons also route a NaN onto a bound, so any finite cents
// input yields a defined, in-range wire value.
double WireRatioFromCents(double cents) {
    return ClampWireRatio(harken::CentsToRatio(cents));
}

std::uint32_t ToneSectionOfTarget(std::uint32_t targetId) {
    switch (targetId) {
    case harken::kTargetVoiceLowpassCutoff:
    case harken::kTargetVoiceLowpassQ:
        return 0;
    case harken::kTargetVoiceHighpassCutoff:
    case harken::kTargetVoiceHighpassQ:
        return 1;
    case harken::kTargetVoiceLowShelfGainDb:
    case harken::kTargetVoiceLowShelfFreqHz:
    case harken::kTargetVoiceLowShelfQ:
        return 2;
    case harken::kTargetVoiceHighShelfGainDb:
    case harken::kTargetVoiceHighShelfFreqHz:
    case harken::kTargetVoiceHighShelfQ:
        return 3;
    default:
        return 4;
    }
}

std::uint32_t ToneSectionRampMs(const harken::Engine& engine,
                                VnVoiceHandle handle,
                                std::uint32_t section) {
    std::uint32_t result = 0;
    const auto fold = [&](std::uint32_t targetId) {
        result = std::max(result,
                          engine.params.PendingRampMs(handle, targetId));
    };
    switch (section) {
    case 0:
        fold(harken::kTargetVoiceLowpassCutoff);
        fold(harken::kTargetVoiceLowpassQ);
        break;
    case 1:
        fold(harken::kTargetVoiceHighpassCutoff);
        fold(harken::kTargetVoiceHighpassQ);
        break;
    case 2:
        fold(harken::kTargetVoiceLowShelfGainDb);
        fold(harken::kTargetVoiceLowShelfFreqHz);
        fold(harken::kTargetVoiceLowShelfQ);
        break;
    case 3:
        fold(harken::kTargetVoiceHighShelfGainDb);
        fold(harken::kTargetVoiceHighShelfFreqHz);
        fold(harken::kTargetVoiceHighShelfQ);
        break;
    default:
        break;
    }
    return result;
}

struct PreparedFilterSection {
    bool enabled = false;
    float cutoffHz = 0.0f;
    harken::BiquadCoeffs coeffs{};
};

bool PrepareFilterSection(float sampleRate, std::uint32_t filterKind,
                          float cutoffHz, float q, bool requestedEnable,
                          PreparedFilterSection& out) {
    out = {};
    const bool lowpass = filterKind == harken::kFilterKindLowpass;
    // Lowpass at or above Nyquist and highpass at or below zero bypass exactly.
    out.enabled = requestedEnable &&
                  (lowpass ? cutoffHz < 0.5f * sampleRate : cutoffHz > 0.0f);
    if (!out.enabled) {
        return true;
    }
    const float maxCutoff = 0.499f * sampleRate;
    if (!(cutoffHz >= 1.0f)) {
        cutoffHz = 1.0f;
    } else if (cutoffHz > maxCutoff) {
        cutoffHz = maxCutoff;
    }
    out.cutoffHz = cutoffHz;
    out.coeffs = lowpass ? harken::MakeLowpass(sampleRate, cutoffHz, q)
                        : harken::MakeHighpass(sampleRate, cutoffHz, q);
    return harken::IsBiquadStable(out.coeffs);
}

// Translates one resolved combine-domain value into its wire command. The
// audio thread receives only final values: dB for the gain stage, a
// playback ratio for the resampler, or filter metadata with prepared
// coefficients for the tone stage — never curves, never combine slots.
// Returns false to DROP the commit: a non-finite resolved value, a Volume
// that cannot convert to a finite non-negative linear gain, or an unstable
// prepared section is poisoned math that will not heal by retrying, so it
// is consumed here instead of wiring garbage to the audio thread or
// live-locking the flush. Finite overflows such as 800 dB take the same
// drop as +inf; they must not Stage and rely on the audio thread to refuse.
// (The lowpass "fully open" sentinel is float max — finite, unaffected by
// this gate.)
bool MakeParamCommand(const harken::Engine& engine,
                      const harken::ParamCommit& commit,
                      harken::CommandRecord* out) {
    if (!std::isfinite(commit.resolved)) {
        return false;
    }
    if (commit.targetId == harken::kTargetVoiceVolume &&
        !harken::VoiceVolumeTargetConvertible(engine, commit.handle, commit.resolved)) {
        return false;
    }
    const std::uint32_t toneSection = ToneSectionOfTarget(commit.targetId);
    const std::uint32_t toneRampMs =
        toneSection < 4
            ? ToneSectionRampMs(engine, commit.handle, toneSection)
            : commit.rampMs;
    harken::CommandRecord command{};
    switch (commit.targetId) {
    case harken::kTargetVoiceVolume:
        // Voice-volume commits carry the tick's aggregated ramp: max over
        // the changed bindings' transitionMs and a same-tick API-direct
        // rampMs.
        // Raw curve-copy bindings have no transition, so a graph without
        // definitions still snaps — bit-identical to the prior engine.
        command.opcode = harken::kOpcodeSetVoiceVolume;
        command.payload.setVoiceVolume.handle = commit.handle;
        command.payload.setVoiceVolume.volumeDb = commit.resolved;
        command.payload.setVoiceVolume.rampMs = commit.rampMs;
        break;
    case harken::kTargetVoicePitch:
        command.opcode = harken::kOpcodeSetVoicePitch;
        command.payload.setVoicePitch.handle = commit.handle;
        command.payload.setVoicePitch.ratio =
            WireRatioFromCents(static_cast<double>(commit.resolved));
        command.payload.setVoicePitch.rampMs = commit.rampMs;
        break;
    case harken::kTargetVoiceLowpassCutoff:
    case harken::kTargetVoiceLowpassQ:
    case harken::kTargetVoiceHighpassCutoff:
    case harken::kTargetVoiceHighpassQ: {
        const bool lowpass =
            commit.targetId == harken::kTargetVoiceLowpassCutoff ||
            commit.targetId == harken::kTargetVoiceLowpassQ;
        const std::uint32_t filterKind =
            lowpass ? harken::kFilterKindLowpass : harken::kFilterKindHighpass;
        const float resolvedCutoff = engine.params.ResolvedValue(
            commit.handle, lowpass ? harken::kTargetVoiceLowpassCutoff
                                   : harken::kTargetVoiceHighpassCutoff);
        const float q = engine.params.ResolvedValue(
            commit.handle, lowpass ? harken::kTargetVoiceLowpassQ
                                   : harken::kTargetVoiceHighpassQ);
        PreparedFilterSection prepared;
        if (!PrepareFilterSection(
                static_cast<float>(engine.config.mixRate.SampleRate()),
                filterKind, resolvedCutoff, q, true, prepared)) {
            return false;
        }
        command.opcode = harken::kOpcodeSetVoiceFilter;
        command.payload.setVoiceFilter.handle = commit.handle;
        command.payload.setVoiceFilter.filterKind = filterKind;
        command.payload.setVoiceFilter.cutoffHz = prepared.cutoffHz;
        command.payload.setVoiceFilter.q = q;
        command.payload.setVoiceFilter.enable = prepared.enabled ? 1u : 0u;
        command.payload.setVoiceFilter.coeffs =
            harken::PrepareBiquadCoeffs(prepared.coeffs);
        command.payload.setVoiceFilter.tailFrames = prepared.enabled
            ? harken::EstimateBiquadTailFrames(prepared.coeffs) : 0;
        const std::uint64_t transitionFrames =
            static_cast<std::uint64_t>(toneRampMs) *
            engine.config.mixRate.SampleRate() / 1000u;
        command.payload.setVoiceFilter.transitionFrames =
            transitionFrames >
                    (std::numeric_limits<std::uint32_t>::max)()
                ? (std::numeric_limits<std::uint32_t>::max)()
                : static_cast<std::uint32_t>(transitionFrames);
        break;
    }
    case harken::kTargetVoicePan: {
        const harken::ResolvedPanGains pan =
            harken::ResolvePanGains(engine.config.mixChannelLayout,
                                   commit.resolved);
        command.opcode = harken::kOpcodeSetVoicePan;
        command.payload.setVoicePan.handle = commit.handle;
        command.payload.setVoicePan.pan = pan.pan;
        command.payload.setVoicePan.pan2d = commit.pan2d;
        command.payload.setVoicePan.gain0 = pan.gain0;
        command.payload.setVoicePan.gain1 = pan.gain1;
        command.payload.setVoicePan.channel0 = pan.channel0;
        command.payload.setVoicePan.channel1 = pan.channel1;
        break;
    }
    case harken::kTargetVoiceWidth:
        // Already clamped to [0, 1] by the combine reduction.
        command.opcode = harken::kOpcodeSetVoiceSpatialScalar;
        command.payload.setVoiceSpatialScalar.handle = commit.handle;
        command.payload.setVoiceSpatialScalar.value = commit.resolved;
        command.payload.setVoiceSpatialScalar.kind =
            harken::kSpatialScalarKindWidth;
        break;
    case harken::kTargetVoiceLowShelfGainDb:
    case harken::kTargetVoiceLowShelfFreqHz:
    case harken::kTargetVoiceLowShelfQ:
    case harken::kTargetVoiceHighShelfGainDb:
    case harken::kTargetVoiceHighShelfFreqHz:
    case harken::kTargetVoiceHighShelfQ: {
        const bool lowShelf =
            commit.targetId == harken::kTargetVoiceLowShelfGainDb ||
            commit.targetId == harken::kTargetVoiceLowShelfFreqHz ||
            commit.targetId == harken::kTargetVoiceLowShelfQ;
        const std::uint32_t gainTarget =
            lowShelf ? harken::kTargetVoiceLowShelfGainDb
                     : harken::kTargetVoiceHighShelfGainDb;
        const std::uint32_t frequencyTarget =
            lowShelf ? harken::kTargetVoiceLowShelfFreqHz
                     : harken::kTargetVoiceHighShelfFreqHz;
        const std::uint32_t qTarget =
            lowShelf ? harken::kTargetVoiceLowShelfQ
                     : harken::kTargetVoiceHighShelfQ;
        const float gainDb =
            engine.params.ResolvedValue(commit.handle, gainTarget);
        const float maxFrequency =
            0.499f *
            static_cast<float>(engine.config.mixRate.SampleRate());
        const float frequencyHz = std::clamp(
            engine.params.ResolvedValue(commit.handle, frequencyTarget),
            1.0f, maxFrequency);
        const float q =
            engine.params.ResolvedValue(commit.handle, qTarget);
        const bool enable = gainDb != 0.0f;
        command.opcode = harken::kOpcodeSetVoiceShelf;
        command.payload.setVoiceShelf.handle = commit.handle;
        command.payload.setVoiceShelf.frequencyHz = frequencyHz;
        command.payload.setVoiceShelf.q = q;
        command.payload.setVoiceShelf.gainDb = gainDb;
        command.payload.setVoiceShelf.shelfKind =
            lowShelf ? harken::kShelfKindLow : harken::kShelfKindHigh;
        command.payload.setVoiceShelf.enable = enable ? 1u : 0u;
        if (!enable) {
            command.payload.setVoiceShelf.coeffs =
                harken::PrepareBiquadCoeffs(harken::BiquadCoeffs{});
            command.payload.setVoiceShelf.tailFrames = 0;
        } else {
            const harken::BiquadCoeffs coeffs =
                lowShelf
                    ? harken::MakeLowShelf(
                          static_cast<float>(
                              engine.config.mixRate.SampleRate()),
                          frequencyHz, q, gainDb)
                    : harken::MakeHighShelf(
                          static_cast<float>(
                              engine.config.mixRate.SampleRate()),
                          frequencyHz, q, gainDb);
            if (!harken::IsBiquadStable(coeffs)) {
                return false;
            }
            command.payload.setVoiceShelf.coeffs =
                harken::PrepareBiquadCoeffs(coeffs);
            command.payload.setVoiceShelf.tailFrames =
                harken::EstimateBiquadTailFrames(coeffs);
        }
        const std::uint64_t transitionFrames =
            static_cast<std::uint64_t>(toneRampMs) *
            engine.config.mixRate.SampleRate() / 1000u;
        command.payload.setVoiceShelf.transitionFrames =
            transitionFrames >
                    (std::numeric_limits<std::uint32_t>::max)()
                ? (std::numeric_limits<std::uint32_t>::max)()
                : static_cast<std::uint32_t>(transitionFrames);
        break;
    }
    default:
        return false; // unknown target: nothing meaningful to wire
    }
    *out = command;
    return true;
}

bool MakeEffectParamCommand(
    const harken::Engine& engine, harken::EffectParamTargetStore::Scope scope,
    std::uint64_t objectId, std::uint32_t slot, std::uint32_t paramIndex,
    float value, std::uint32_t effectType, harken::CommandRecord* out,
    const float* fullParamsOverride,
    std::uint32_t fullParamCount) {
    if (out == nullptr) {
        return false;
    }
    harken::BiquadCoeffs coeffs;
    harken::CompressorPreparedParameters compressorPrepared{};
    std::uint32_t tailFrames = 0;
    std::uint32_t transitionFrames = 0;
    float commandValue = value;
    if (effectType == VN_EFFECT_THREE_BAND_TONE) {
        float params[harken::kToneParamCount] = {};
        for (std::uint32_t i = 0; i < harken::kToneParamCount; ++i) {
            params[i] =
                fullParamsOverride != nullptr && i < fullParamCount
                    ? fullParamsOverride[i]
                    : engine.effectParamTargets.LastCommitted(
                          scope, objectId, slot, i);
        }
        const bool validIndex = paramIndex < harken::kToneParamCount;
        if (validIndex) {
            params[paramIndex] = value;
        }
        const bool prepared =
            validIndex && harken::PrepareToneSection(
                              paramIndex, params,
                              engine.config.mixRate.SampleRate(),
                              &coeffs, &tailFrames);
        if (!prepared || !harken::IsBiquadStable(coeffs)) {
            return false;
        }
    } else if (effectType == VN_EFFECT_GAIN) {
        coeffs.b0 =
            value == 0.0f ? 1.0f : std::pow(10.0f, value / 20.0f);
    } else if (effectType == VN_EFFECT_LIMITER) {
        float prepared = 0.0f;
        if (!harken::PrepareLimiterParam(paramIndex, value,
                                        engine.config.mixRate.SampleRate(),
                                        &prepared)) {
            return false;
        }
        // The existing effect-parameter command has five prepared float
        // lanes. Limiter uses b0 for its one precomputed scalar so the
        // audio-side apply never evaluates pow/exp.
        coeffs.b0 = prepared;
    } else if (effectType == VN_EFFECT_COMPRESSOR) {
        harken::CompressorParameters params{};
        const auto paramValue = [&](std::uint32_t index) {
            return fullParamsOverride != nullptr && index < fullParamCount
                       ? fullParamsOverride[index]
                       : engine.effectParamTargets.LastCommitted(
                             scope, objectId, slot, index);
        };
        params.thresholdDb =
            paramValue(harken::kCompressorParamThresholdDb);
        params.ratio = paramValue(harken::kCompressorParamRatio);
        params.attackMs = paramValue(harken::kCompressorParamAttackMs);
        params.releaseMs = paramValue(harken::kCompressorParamReleaseMs);
        params.kneeDb = paramValue(harken::kCompressorParamKneeDb);
        params.makeupDb = paramValue(harken::kCompressorParamMakeupDb);
        switch (paramIndex) {
        case harken::kCompressorParamThresholdDb:
            params.thresholdDb = value;
            break;
        case harken::kCompressorParamRatio:
            params.ratio = value;
            break;
        case harken::kCompressorParamAttackMs:
            params.attackMs = value;
            break;
        case harken::kCompressorParamReleaseMs:
            params.releaseMs = value;
            break;
        case harken::kCompressorParamKneeDb:
            params.kneeDb = value;
            break;
        case harken::kCompressorParamMakeupDb:
            params.makeupDb = value;
            break;
        default:
            return false;
        }
        if (!harken::PrepareCompressorParameters(
                params, engine.config.mixRate.SampleRate(),
                &compressorPrepared)) {
            return false;
        }
        transitionFrames =
            harken::CompressorTransitionFrames(
                engine.config.mixRate.SampleRate());
    }
    const harken::EffectParamMeta* meta =
        harken::FindEffectParamMeta(effectType, paramIndex);
    // Delay time uses an internal tap fade even for ordinary setter commands.
    const bool movesDelayTap = effectType == VN_EFFECT_FEEDBACK_DELAY &&
                               paramIndex == harken::kDelayParamTimeMs;
    if ((meta != nullptr && meta->supportsTransition) || movesDelayTap) {
        transitionFrames =
            harken::CompressorTransitionFrames(
                engine.config.mixRate.SampleRate());
    }

    harken::CommandRecord command{};
    command.opcode =
        scope == harken::EffectParamTargetStore::Scope::Voice
            ? harken::kOpcodeSetVoiceEffectParam
            : harken::kOpcodeSetBusEffectParam;
    if (effectType == VN_EFFECT_COMPRESSOR) {
        command.flags = harken::kCommandFlagPreparedCompressor;
        auto& payload = command.payload.setCompressorEffectParam;
        payload.host =
            scope == harken::EffectParamTargetStore::Scope::Bus
                ? engine.buses
                      .RefAt(static_cast<std::uint32_t>(objectId))
                      .Packed()
                : objectId;
        payload.slot = slot;
        payload.effectType = effectType;
        payload.transitionFrames = transitionFrames;
        payload.thresholdDb = compressorPrepared.thresholdDb;
        payload.reciprocalRatio =
            compressorPrepared.reciprocalRatio;
        payload.attackCoeff = compressorPrepared.attackCoeff;
        payload.releaseCoeff = compressorPrepared.releaseCoeff;
        payload.kneeDb = compressorPrepared.kneeDb;
        payload.makeupLinear = compressorPrepared.makeupLinear;
        payload.lowerKneeLinear =
            compressorPrepared.lowerKneeLinear;
        payload.upperKneeLinear =
            compressorPrepared.upperKneeLinear;
        payload.hardKneeScale =
            compressorPrepared.hardKneeScale;
    } else if (scope ==
               harken::EffectParamTargetStore::Scope::Voice) {
        command.payload.setVoiceEffectParam.handle =
            static_cast<VnVoiceHandle>(objectId);
        command.payload.setVoiceEffectParam.slot = slot;
        command.payload.setVoiceEffectParam.paramIndex = paramIndex;
        command.payload.setVoiceEffectParam.value = commandValue;
        command.payload.setVoiceEffectParam.effectType = effectType;
        command.payload.setVoiceEffectParam.coeffs =
            harken::PrepareBiquadCoeffs(coeffs);
        command.payload.setVoiceEffectParam.tailFrames = tailFrames;
        command.payload.setVoiceEffectParam.transitionFrames =
            transitionFrames;
    } else {
        command.payload.setBusEffectParam.busIndex =
            static_cast<std::uint32_t>(objectId);
        command.payload.setBusEffectParam.slot = slot;
        command.payload.setBusEffectParam.paramIndex = paramIndex;
        command.payload.setBusEffectParam.value = commandValue;
        command.payload.setBusEffectParam.effectType = effectType;
        command.payload.setBusEffectParam.coeffs =
            harken::PrepareBiquadCoeffs(coeffs);
        command.payload.setBusEffectParam.tailFrames = tailFrames;
        command.payload.setBusEffectParam.transitionFrames =
            transitionFrames;
        command.payload.setBusEffectParam.busGeneration =
            engine.buses.GenerationAt(
                static_cast<std::uint32_t>(objectId));
    }
    *out = command;
    return true;
}

// --- command-queue admission ---
//
// Every producer OUTSIDE the property publication batch admits through
// these gates: from the moment a publication batch is deferred, its
// admission is reserved, so other traffic — direct setters, plays, sends,
// stops, effects, topology — admits only into capacity beyond the pending
// batch's structural worst case. Steady traffic and later dirty-set growth
// therefore cannot starve the batch; its delay bound is one tick. With
// nothing deferred both gates reduce to the plain capacity checks they
// replace.

std::uint32_t CommandQueueFreeSlots(void* ctx) {
    return static_cast<harken::Engine*>(ctx)->commands.FreeSlots();
}

// The capacity an active deferral reserves right now. The next gather may
// rebuild the pending batch with any structurally wired target, including a
// target dirtied after other producers had a chance to admit. Reserving only
// the old staged size cannot recover those already-consumed slots, so the
// one-tick bound requires the structural worst case from the moment of
// deferral. Live demand remains in the maximum for targets outside that
// structural census. Zero outside a deferral: ordinary dirty traffic
// (including chunked overflow) never gates producers.
std::uint32_t ReservedPublicationDemand(const harken::Engine& engine) {
    const std::uint32_t pending =
        engine.propertyPublisher.PendingReservation();
    if (pending == 0) {
        return 0;
    }
    const std::uint32_t structural =
        engine.propertyPublisher.WorstCaseCommits();
    // Voice and bus demand share the batch, so the live census sums both.
    const std::uint32_t live =
        engine.params.DirtyTargetCount() + engine.busTargets.DemandCount();
    const std::uint32_t reserved =
        structural > pending ? structural : pending;
    return live > reserved ? live : reserved;
}

// One command beyond the reservation (the direct setters' pre-checked
// immediate admission, unchanged in shape — only the reserved capacity is
// off limits). The seam's AdmitSingle covers the staged batch; the second
// check extends it with live growth (targets dirtied since the deferral) —
// the max lives here, the five seam methods' contracts are unchanged.
bool AdmitSingleCommand(harken::Engine& engine) {
    if (!engine.propertyPublisher.AdmitSingle(&CommandQueueFreeSlots,
                                              &engine)) {
        return false;
    }
    return engine.commands.FreeSlots() > ReservedPublicationDemand(engine);
}

// `count` commands beyond the reservation, for producers that push an
// atomic multi-command set of their own (deferred starts, emitter stops,
// park returns). Same arithmetic as AdmitSingle, generalized. A count of
// zero admits trivially without touching the queue: command-free work
// (cancelling pending starts, ending parked voices) needs no capacity and
// must neither refuse nor count backpressure under a reservation.
bool AdmitCommandBatch(const harken::Engine& engine, std::uint32_t count) {
    if (count == 0) {
        return true;
    }
    return engine.commands.HasRoom(count + ReservedPublicationDemand(engine));
}

// An indivisible batch has to fit one quantum's drain. The audio thread will not
// split one -- applying half a topology transaction is worse than deferring all
// of it -- so a batch larger than the per-quantum ceiling, or than the queue
// itself, can never be applied however long the caller waits.
//
// That is a mismatch between the operation's size and the engine's configured
// capacities, not a transient shortage, so it must not be reported as
// backpressure: that code's contract is "retry after the audio thread drains a
// block", which would send the caller round a loop that cannot terminate.
//
// The ceiling comes from the mixer, which is the drain that has to honour it,
// rather than from the config the mixer was seeded with. Reading the config
// here would make one rule answerable from two places: whenever they disagreed,
// admission would accept a batch the drain can never fit, and that batch would
// defer for ever -- precisely the outcome this refusal exists to prevent.
bool AtomicBatchFitsCapacities(const harken::Engine& engine,
                               std::uint32_t count) {
    return count <= engine.commands.Capacity() &&
           count <= engine.mixer.MaxCommandsPerQuantum();
}

bool ReserveVoiceCommandTransport(harken::Engine& engine, std::uint32_t count,
    harken::CommandQueue::BatchReservation* reservation,
    const harken::EnginePreparedTimelineVoiceStart* single) noexcept {
    if (count == 3u && single != nullptr && single->commandCount == count &&
        single->voicePreparation.streamRing == nullptr &&
        !single->armPreparation.parentGroup.Valid() &&
        !single->initialVariableReadUse.Valid() && engine.commands.HasInitialSourceRoom() &&
        engine.commands.ReserveInitialSource(reservation)) return true;
    return AdmitCommandBatch(engine, count) && engine.commands.ReserveBatch(count, reservation);
}

static_assert(sizeof(harken::CommandRecord::Payload::SetVoiceEffect) == 56);
static_assert(harken::kMaxEffectParamCount <=
    std::extent_v<decltype(harken::CommandRecord::Payload::SetVoiceEffect::initialParams)>);
static_assert([] {
    for (const auto& row : harken::kEffectRegistry)
        if (row.paramCount > std::extent_v<decltype(harken::CommandRecord::Payload::SetVoiceEffect::initialParams)>)
            return false;
    return true;
}(), "every registered effect must fit the initial-parameter transport");

bool ValidateTimelineEffectMirror(const harken::Engine& engine,
    const harken::CommandQueue::PreparedBatchProof& proof, std::uint32_t offset,
    const harken::CommandRecord& header) noexcept {
    const auto render = header.payload.play.handle;
    const auto row = static_cast<std::uint32_t>(render);
    if (render == 0 || row >= engine.effectSlotTypes.size() ||
        row >= engine.voiceEffectInstanceRefs.size() || row >= engine.effectSlotConfig.size()) return false;
    const auto validSlot = [&](std::uint32_t slot) { return slot < engine.config.fxSlotsPerVoice; };
    for (std::uint32_t index = 1; index < header.payload.play.batch.batchCommandCount; ++index) {
        harken::CommandRecord command{};
        if (!engine.commands.ReadPreparedAt(proof, offset + index, &command)) return false;
        switch (command.opcode) {
        case harken::kOpcodeSetVoiceEffect: {
            const auto& effect = command.payload.setVoiceEffect;
            const auto count = harken::EffectParamCount(effect.effectType);
            if (effect.handle != render || !validSlot(effect.slot) || effect.poolGeneration == 0 ||
                count == 0 || count > harken::kMaxEffectParamCount) return false;
            for (std::uint32_t param = 0; param < count; ++param)
                if (harken::ValidateEffectParam(effect.effectType, param, effect.initialParams[param],
                        engine.config.mixRate.SampleRate()) != VN_OK) return false;
            break;
        }
        case harken::kOpcodeSetVoiceEffectBypass: {
            const auto& effect = command.payload.setVoiceEffectBypass;
            if (effect.handle != render) break;
            if (!validSlot(effect.slot) || effect.bypass > 1 ||
                (effect.action != harken::kEffectActionBypass && effect.action != harken::kEffectActionReset))
                return false;
            break;
        }
        case harken::kOpcodeClearVoiceEffect: {
            const auto& effect = command.payload.clearVoiceEffect;
            if (effect.handle == render && !validSlot(effect.slot)) return false;
            break;
        }
        case harken::kOpcodeSetVoiceEffectParam: {
            if (command.flags == harken::kCommandFlagPreparedCompressor) {
                // Timeline has no effect-target binding initializer. Prepared DSP
                // coefficients cannot recover exact authored compressor values.
                if (command.payload.setCompressorEffectParam.host == render) return false;
                break;
            }
            const auto& effect = command.payload.setVoiceEffectParam;
            if (effect.handle != render) break;
            if (!validSlot(effect.slot) ||
                harken::ValidateEffectParam(effect.effectType, effect.paramIndex, effect.value,
                    engine.config.mixRate.SampleRate()) != VN_OK) return false;
            break;
        }
        default: break;
        }
    }
    return true;
}

void BuildTimelineEffectMirror(const harken::Engine& engine,
    const harken::CommandQueue::PreparedBatchProof& proof, std::uint32_t offset,
    const harken::CommandRecord& header,
    std::array<std::uint32_t, harken::kMaxFxSlotsPerVoice>& types,
    std::array<harken::EffectInstanceRef, harken::kMaxFxSlotsPerVoice>& refs,
    std::array<harken::Engine::VoiceEffectSlotConfig, harken::kMaxFxSlotsPerVoice>& config) noexcept {
    const auto render = header.payload.play.handle;
    // This non-owning accepted-config mirror changes only at final publication,
    // including empty InitialSource children and reused render slots.
    types.fill(harken::kEffectTypeNone);
    refs = {};
    config = {};
    for (std::uint32_t index = 1; index < header.payload.play.batch.batchCommandCount; ++index) {
        harken::CommandRecord command{};
        const bool read = engine.commands.ReadPreparedAt(proof, offset + index, &command);
        assert(read);
        (void)read;
        switch (command.opcode) {
        case harken::kOpcodeSetVoiceEffect: {
            const auto& effect = command.payload.setVoiceEffect;
            types[effect.slot] = effect.effectType;
            refs[effect.slot] = {effect.effectType, effect.poolIndex, effect.poolGeneration};
            std::copy_n(effect.initialParams, harken::kMaxEffectParamCount, config[effect.slot].params.begin());
            break;
        }
        case harken::kOpcodeSetVoiceEffectBypass: {
            const auto& effect = command.payload.setVoiceEffectBypass;
            if (effect.handle == render && effect.action == harken::kEffectActionBypass)
                config[effect.slot].bypass = effect.bypass != 0;
            break;
        }
        case harken::kOpcodeClearVoiceEffect: {
            const auto& effect = command.payload.clearVoiceEffect;
            if (effect.handle == render) {
                types[effect.slot] = harken::kEffectTypeNone;
                refs[effect.slot] = {};
                config[effect.slot].params.fill(0.0f);
            }
            break;
        }
        case harken::kOpcodeSetVoiceEffectParam: {
            if (command.flags == harken::kCommandFlagPreparedCompressor) break;
            const auto& effect = command.payload.setVoiceEffectParam;
            if (effect.handle == render && types[effect.slot] == effect.effectType &&
                effect.effectType != VN_EFFECT_COMPRESSOR)
                config[effect.slot].params[effect.paramIndex] = effect.value;
            break;
        }
        default: break;
        }
    }
}

void CancelVoiceEffectSeeds(void* context) noexcept {
    auto& engine = *static_cast<harken::Engine*>(context);
    for (auto& token : engine.preparedVoiceEffectSeeds)
        engine.effectParamTargets.CancelPreparedInstalledEffectSeed(&token);
    engine.preparedVoiceEffectSeeds.clear();
}

bool PrepareTimelineEffectSeeds(harken::Engine& engine,
    const harken::CommandQueue::PreparedBatchProof& proof, std::uint32_t offset,
    const harken::CommandRecord& header) {
    std::array<std::uint32_t, harken::kMaxFxSlotsPerVoice> types{};
    std::array<harken::EffectInstanceRef, harken::kMaxFxSlotsPerVoice> refs{};
    std::array<harken::Engine::VoiceEffectSlotConfig, harken::kMaxFxSlotsPerVoice> config{};
    BuildTimelineEffectMirror(engine, proof, offset, header, types, refs, config);
    const auto render = header.payload.play.handle;
    for (std::uint32_t slot = 0; slot < engine.config.fxSlotsPerVoice; ++slot) {
        if (types[slot] == harken::kEffectTypeNone) continue;
        engine.preparedVoiceEffectSeeds.emplace_back();
        if (!engine.effectParamTargets.PrepareInstalledEffectSeed(
                harken::EffectParamTargetStore::Scope::Voice, render,
                static_cast<std::uint32_t>(render >> 32), slot, types[slot],
                config[slot].params.data(), harken::EffectParamCount(types[slot]),
                &engine.preparedVoiceEffectSeeds.back())) return false;
    }
    return true;
}

void PublishTimelineEffectMirror(harken::Engine& engine,
    const harken::CommandQueue::PreparedBatchProof& proof, std::uint32_t offset,
    const harken::CommandRecord& header) noexcept {
    const auto render = header.payload.play.handle;
    const auto row = static_cast<std::uint32_t>(render);
    BuildTimelineEffectMirror(engine, proof, offset, header,
        engine.effectSlotTypes[row], engine.voiceEffectInstanceRefs[row], engine.effectSlotConfig[row]);
    for (std::uint32_t slot = 0; slot < engine.config.fxSlotsPerVoice; ++slot)
        if (engine.effectSlotTypes[row][slot] == harken::kEffectTypeNone)
            engine.effectParamTargets.ClearSlot(harken::EffectParamTargetStore::Scope::Voice,
                render, static_cast<std::uint32_t>(render >> 32), slot);
}

bool PrepareVoiceCommandBatch(harken::Engine& engine,
    harken::CommandQueue::BatchReservation* reservation,
    std::span<const harken::CommandRecord> commands,
    harken::CommandQueue::PreparedBatchDispositionReceipt* disposition,
    bool prepareActivity) noexcept {
    auto& proof = engine.preparedVoiceCommandBatchProof;
    if (proof.Valid()) return false;
    proof.Release();
    if (!engine.commands.ProvePreparedBatch(reservation, commands.data(),
            static_cast<std::uint32_t>(commands.size()), &proof, disposition)) {
        engine.commands.CancelReservedBatch(reservation);
        return false;
    }
    assert(engine.preparedVoiceEffectSeeds.empty());
    if (!engine.commands.SetPreparedBatchCancellationHandler(proof, &engine, CancelVoiceEffectSeeds)) {
        proof.Release();
        return false;
    }
    try {
        engine.preparedVoiceEffectSeeds.reserve(commands.size());
    for (std::uint32_t offset = 0; offset < commands.size();) {
        harken::CommandRecord command{};
        if (!engine.commands.ReadPreparedAt(proof, offset, &command)) {
            proof.Release();
            return false;
        }
        if (command.opcode == harken::kOpcodePlay &&
            command.payload.play.batch.batchKind == harken::PlayLedBatchKind::TimelineArm) {
            const auto count = command.payload.play.batch.batchCommandCount;
            if (count == 0 || count > commands.size() - offset ||
                !ValidateTimelineEffectMirror(engine, proof, offset, command) ||
                !PrepareTimelineEffectSeeds(engine, proof, offset, command) ||
                !engine.originalSourceSubmissions.BindPreparedChild(proof, offset, count)) {
                proof.Release();
                return false;
            }
            offset += count;
        } else if (command.opcode == harken::kOpcodePlay &&
            command.payload.play.batch.batchKind == harken::PlayLedBatchKind::TimelineControlArm) {
            auto found = std::find_if(engine.authoredStopResources.begin(), engine.authoredStopResources.end(),
                [&](const auto& resource) {
                    return resource.originalPlainSelected && resource.prepared && resource.arm.Valid() &&
                        command.payload.play.batch.armToken ==
                            ((static_cast<std::uint64_t>(resource.arm.generation) << 32) | resource.arm.slot) &&
                        command.payload.play.handle == resource.installation.renderHandle;
                });
            if (found != engine.authoredStopResources.end()) {
                harken::TimelineArmTable::PreparedCommitProof commit;
                harken::TimelineArmTable::OriginalControlHeaderRowOwner owner;
                if (!engine.timelineArms.ProvePendingAuthoredControlCommit(found->arm,
                        OriginalPlainControlInput(engine, *found), &commit) ||
                    !engine.timelineArms.IssueOriginalControlHeaderRowOwner(commit, &owner) ||
                    !engine.commands.IssueOriginalControlHeaderRange(proof, offset,
                        std::move(owner), &*found, &found->originalControlHeader,
                        &found->originalControlOrigin)) {
                    proof.Release();
                    return false;
                }
                if (found->nativeQueueReplacement.Valid()) found->nativeControlCommit = std::move(commit);
            }
            ++offset;
        } else ++offset;
    }
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        proof.Release();
        return false;
    }
    if (prepareActivity && !harken::PrepareBusActivityWake(engine, *reservation, commands, proof)) {
        proof.Release();
        return false;
    }
    return true;
}

void PublishVoiceCommandBatch(harken::Engine& engine,
    harken::CommandQueue::BatchReservation* reservation,
    std::span<const harken::CommandRecord> commands) noexcept {
    auto& proof = engine.preparedVoiceCommandBatchProof;
    assert(engine.commands.PreparedBatchMatches(proof, reservation,
        static_cast<std::uint32_t>(commands.size())));
    for (auto& token : engine.preparedVoiceEffectSeeds)
        engine.effectParamTargets.CommitPreparedInstalledEffectSeed(&token);
    engine.preparedVoiceEffectSeeds.clear();
    for (std::uint32_t offset = 0; offset < commands.size();) {
        harken::CommandRecord command{};
        const bool read = engine.commands.ReadPreparedAt(proof, offset, &command);
        assert(read);
        (void)read;
        if (command.opcode == harken::kOpcodePlay &&
            command.payload.play.batch.batchKind == harken::PlayLedBatchKind::TimelineArm) {
            engine.originalSourceSubmissions.PublishPreparedChild(command);
            PublishTimelineEffectMirror(engine, proof, offset, command);
            offset += command.payload.play.batch.batchCommandCount;
        } else ++offset;
    }
    std::uint32_t timelineEnd = 0;
    for (std::uint32_t offset = 0; offset < commands.size(); ++offset) {
        harken::CommandRecord command{};
        const bool read = engine.commands.ReadPreparedAt(proof, offset, &command);
        assert(read);
        (void)read;
        if (command.opcode == harken::kOpcodePlay &&
            command.payload.play.batch.batchKind == harken::PlayLedBatchKind::TimelineArm)
            timelineEnd = offset + command.payload.play.batch.batchCommandCount;
        if (command.opcode != harken::kOpcodeSetVoiceEffect) continue;
        const auto& effect = command.payload.setVoiceEffect;
        const harken::EffectInstanceRef ref{
            effect.effectType, effect.poolIndex, effect.poolGeneration};
        if (offset >= timelineEnd) {
            const auto renderSlot = static_cast<std::uint32_t>(effect.handle);
            engine.effectSlotTypes[renderSlot][effect.slot] = effect.effectType;
            engine.voiceEffectInstanceRefs[renderSlot][effect.slot] = ref;
        }
        engine.effectBank.PublishInstalled(ref);
    }
    if (engine.voiceCommandBatchPublishHookForTest != nullptr)
        engine.voiceCommandBatchPublishHookForTest(engine,
            engine.voiceCommandBatchPublishHookContextForTest);
    (void)engine.commands.ConsumePreparedBatch(std::move(proof));
}

void PublishMonitorSelection(harken::Engine& engine,
    harken::EngineMonitorSelection& selection, harken::TimelineArmToken arm,
    VnVoiceHandle render, const harken::MonitorControlCause& cause) noexcept {
#if HARKEN_ENGINE_DEV
    const auto& saved = selection.arm;
    if (saved.slot != arm.slot || saved.generation != arm.generation ||
        saved.renderSlot != arm.renderSlot || saved.renderGeneration != arm.renderGeneration ||
        selection.observation.RenderActivation() != render) return;
    engine.ledger.PublishMonitorSelection(selection.observation, &cause);
#endif
}

void PublishMonitorMemberSelection(harken::Engine& engine, std::size_t physicalSlot,
    const harken::MonitorControlCause& cause) noexcept {
    auto* member = engine.FindPlayableMember(physicalSlot);
    if (member != nullptr)
        PublishMonitorSelection(engine, member->monitorSelection, member->arm, member->render, cause);
}

harken::MonitorControlCause MonitorInitialSelectionCause(
    const harken::EnginePlayableServiceRow& row, bool initial) noexcept {
    harken::MonitorControlCause cause{};
#if HARKEN_ENGINE_DEV
    cause.parentPlayable = row.ownerInstance;
    if (initial) {
        cause.request = row.Invocation().playbackRequest;
        cause.actionFiring = row.Invocation().actionFiring;
        cause.executionOrdinal = row.Invocation().actionExecutionOrdinal;
    }
#endif
    return cause;
}

void PublishMonitorInitialSelections(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, bool initial) noexcept {
    if (scratch.row == nullptr) return;
    const auto cause = MonitorInitialSelectionCause(*scratch.row, initial);
    for (std::uint32_t index = 0; index < scratch.voiceStartCount; ++index) {
        auto& start = scratch.voiceStarts[index];
        PublishMonitorSelection(engine, start.monitorSelection, start.arm, start.renderHandle, cause);
    }
}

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

// Whether a bus lies on a solo path — inside a soloed bus's subtree
// (soloed ancestor-or-self), or on a soloed bus's ancestor chain to the
// master. Tree edges only: send-fed paths deliberately do not follow solo.
// One bus's solo flag can be overridden so the solo flip computes its
// audibility change set before mutating anything (an override bus of
// kInvalidBusIndex matches nothing and reads the live flags), and one bus's
// tree parent can be overridden the same way so a reparent computes its solo
// audibility shift as a pure preflight.
bool BusOnSoloPathWith(const harken::Engine& engine, std::uint32_t busIndex,
                       std::uint32_t overrideBus, std::uint8_t overrideValue,
                       std::uint32_t treeChild = harken::kInvalidBusIndex,
                       std::uint32_t treeNewParent = harken::kInvalidBusIndex) {
    const auto soloed = [&engine, overrideBus,
                         overrideValue](std::uint32_t i) -> bool {
        return i == overrideBus ? overrideValue != 0
                                : engine.busSoloed[i] != 0;
    };
    const auto parentOf = [&engine, treeChild,
                           treeNewParent](std::uint32_t c) -> std::uint32_t {
        return (c == treeChild && treeNewParent != harken::kInvalidBusIndex)
                   ? treeNewParent
                   : engine.buses.ParentOf(c);
    };
    // A soloed ancestor-or-self keeps the whole subtree audible.
    for (std::uint32_t cursor = busIndex;;) {
        if (soloed(cursor)) {
            return true;
        }
        const std::uint32_t parent = parentOf(cursor);
        if (parent == cursor) {
            break; // master reached
        }
        cursor = parent;
    }
    // An ancestor of a soloed bus stays audible so the soloed signal
    // reaches the master.
    const std::uint32_t count = engine.buses.BusCount();
    for (std::uint32_t s = 0; s < count; ++s) {
        if (!soloed(s)) {
            continue;
        }
        for (std::uint32_t up = s;;) {
            const std::uint32_t parent = parentOf(up);
            if (parent == up) {
                break;
            }
            up = parent;
            if (up == busIndex) {
                return true;
            }
        }
    }
    return false;
}

// Effective audibility under a prospective solo state (one flag overridden,
// prospective active count supplied). The live-state reader below fixes the
// override to nothing.
bool BusEffectivelyAudibleWith(const harken::Engine& engine,
                               std::uint32_t busIndex,
                               std::uint32_t soloOverrideBus,
                               std::uint8_t soloOverrideValue,
                               std::uint32_t soloActiveCount) {
    if (busIndex >= engine.busMuted.size()) {
        return true;
    }
    if (engine.busMuted[busIndex] != 0) {
        return false;
    }
    if (soloActiveCount == 0) {
        return true;
    }
    return BusOnSoloPathWith(engine, busIndex, soloOverrideBus,
                             soloOverrideValue);
}

} // namespace
namespace harken::detail {
bool BusEffectivelyAudible(const harken::Engine& engine,
                           std::uint32_t busIndex) {
    return BusEffectivelyAudibleWith(engine, busIndex, harken::kInvalidBusIndex,
                                     0, engine.busSoloActiveCount);
}
} // namespace harken::detail
namespace harken_api {

VnResult ResolveMutableBusProperties(const harken::Engine& engine,
                                     VnBusId busId, std::uint32_t& busIndex) noexcept {
    busIndex = engine.buses.FindIndex(busId);
    if (busIndex == harken::kInvalidBusIndex) return VN_UNKNOWN_ID;
    if (busIndex == 0 && harken::MasterHasAuthoredClaimV1(engine)) return VN_IN_USE;
    return VN_OK;
}

bool BusVolumeClaimed(const harken::Engine& engine,
                      std::uint32_t busIndex) {
    return engine.busTargets.ForeignClaim(busIndex,
                                          harken::kBusTargetBusVolume);
}

bool AnyBusVolumeClaimed(
    const harken::Engine& engine,
    const std::vector<std::uint32_t>& busIndices) {
    for (const std::uint32_t busIndex : busIndices) {
        if (BusVolumeClaimed(engine, busIndex)) {
            return true;
        }
    }
    return false;
}

// The publish-point interpose: the gain a bus-volume command carries. An
// effectively inaudible bus publishes the silence floor; the composed value
// still flows into the publication bookkeeping so unmute restores it exactly.
float WireBusVolumeDb(const harken::Engine& engine, std::uint32_t busIndex,
                      float resolvedDb) {
    return BusEffectivelyAudible(engine, busIndex) ? resolvedDb
                                                   : kBusMuteFloorDb;
}

// Translate the whole admitted set before any target is marked committed.
// Tone grouping writes only per-flush scratch; a refused batch is rebuilt.
bool PublishPropertyCommits(void* ctx, std::span<const harken::PropertyCommit> commits) {
    auto& engine = *static_cast<harken::Engine*>(ctx);
    try {
        std::vector<harken::CommandRecord> commands;
        std::vector<std::uint32_t> ramps;
        commands.reserve(commits.size());
        ramps.reserve(commits.size());
        for (const auto& commit : commits) {
            ramps.push_back(commit.rampMs);
            if (commit.scopeKind == harken::kTargetScopeBus) {
                const auto bus = static_cast<std::uint32_t>(commit.objectId);
                const bool output = commit.targetId == harken::kBusTargetBusOutputVolume;
                auto& command = commands.emplace_back();
                command.opcode = harken::kOpcodeSetBusVolume;
                command.payload.setBusVolume.busIndex = bus;
                command.payload.setBusVolume.busGeneration = engine.buses.GenerationAt(bus);
                command.payload.setBusVolume.volumeDb = output ? commit.resolved
                    : WireBusVolumeDb(engine, bus, commit.resolved);
                command.payload.setBusVolume.rampMs = commit.rampMs;
                command.payload.setBusVolume.outputOnly = output ? 1u : 0u;
                continue;
            }
            harken::ParamCommit resolved;
            resolved.handle = commit.objectId;
            resolved.targetId = commit.targetId;
            resolved.rampMs = commit.rampMs;
            resolved.resolved = commit.resolved;
            resolved.pan2d = commit.pan2d;
            if (commit.spatialMask == 0) {
                const auto section = ToneSectionOfTarget(resolved.targetId);
                if (section < 4) {
                    const auto slot = static_cast<std::uint32_t>(resolved.handle);
                    if (slot >= engine.toneSectionCommandsPublished.size()) return false;
                    const auto bit = static_cast<std::uint8_t>(1u << section);
                    const auto index = static_cast<std::size_t>(slot) * 4 + section;
                    if ((engine.toneSectionCommandsPublished[slot] & bit) != 0) {
                        ramps.back() = engine.toneSectionPublishedRampMs[index];
                        continue;
                    }
                    engine.toneSectionCommandsPublished[slot] |= bit;
                    ramps.back() = ToneSectionRampMs(engine, resolved.handle, section);
                    engine.toneSectionPublishedRampMs[index] = ramps.back();
                }
            }
            auto& command = commands.emplace_back();
            if (!MakeParamCommand(engine, resolved, &command)) return false;
            if ((commit.spatialMask & harken::kSpatialPropertyPan) != 0 &&
                (commit.spatialMask & harken::kSpatialPropertyWidth) != 0) {
                command.payload.setVoicePan.width = commit.spatialWidth;
                command.payload.setVoicePan.hasWidth = 1;
            }
        }
        harken::PreparedBusCommandBatch publication(engine);
        if (!publication.Prepare(commands)) return false;
        publication.Publish();
        for (std::size_t i = 0; i < commits.size(); ++i) {
            const auto& commit = commits[i];
            if (commit.scopeKind == harken::kTargetScopeBus) {
                engine.busTargets.MarkCommitted(static_cast<std::uint32_t>(commit.objectId),
                    commit.targetId, commit.resolved, commit.rampMs);
            } else if (commit.spatialMask != 0) {
                if ((commit.spatialMask & harken::kSpatialPropertyPan) != 0)
                    engine.params.MarkCommitted(commit.objectId, harken::kTargetVoicePan,
                        commit.resolved, 0, commit.pan2d);
                if ((commit.spatialMask & harken::kSpatialPropertyWidth) != 0)
                    engine.params.MarkCommitted(commit.objectId, harken::kTargetVoiceWidth, commit.spatialWidth);
            } else engine.params.MarkCommitted(commit.objectId, commit.targetId,
                commit.resolved, ramps[i], commit.pan2d);
        }
        return true;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
}

} // namespace

namespace harken {

bool VoiceVolumeTargetConvertible(const Engine& engine, VnVoiceHandle render,
                                  float voiceDb) noexcept {
    if (!TryVolumeGainFromDb(voiceDb)) return false;
    // Retired withdrawal snapshots still carry their original generation.
    // Their eventual commands are stale; never pair them with a new occupant.
    if (!engine.voices.IsAlive(render)) return true;
    const auto slot = static_cast<std::uint32_t>(render);
    return slot < engine.voicePlayFacts.size() &&
        VolumeStagesConvertible(voiceDb, engine.voicePlayFacts[slot].outputBusVolumeDb);
}

bool MakeVariableParamCommand(const Engine& engine, const ParamCommit& commit,
                              CommandRecord* out) {
    return ::MakeParamCommand(engine, commit, out);
}

bool MakeVariableEffectParamCommand(
    const Engine& engine, EffectParamTargetStore::Scope scope,
    std::uint64_t objectId, std::uint32_t slot,
    std::uint32_t paramIndex, float value, std::uint32_t effectType,
    CommandRecord* out, std::uint32_t transitionMs,
    VariableToneBandValues* outToneBand) {
    constexpr auto kMaxTupleParams = std::max<std::uint32_t>(kToneParamCount, kCompressorParamCount);
    float fullParams[kMaxTupleParams]{};
    const std::uint32_t tupleCount = effectType == VN_EFFECT_THREE_BAND_TONE
        ? kToneParamCount : effectType == VN_EFFECT_COMPRESSOR ? kCompressorParamCount : 0u;
    for (std::uint32_t i = 0; i < tupleCount; ++i) {
        fullParams[i] = engine.effectParamTargets.Reduce(scope, objectId, slot, i);
    }
    if (!::MakeEffectParamCommand(engine, scope, objectId, slot, paramIndex,
                                  value, effectType, out, fullParams, tupleCount)) {
        return false;
    }
    if (outToneBand != nullptr) {
        *outToneBand = {};
        if (effectType == VN_EFFECT_THREE_BAND_TONE) {
            fullParams[paramIndex] = value;
            const auto gain = paramIndex <= kToneParamLowShelfFreqHz ? kToneParamLowShelfGainDb
                : paramIndex <= kToneParamPeakQ ? kToneParamPeakGainDb : kToneParamHighShelfGainDb;
            *outToneBand = {fullParams[gain], fullParams[gain + 1u],
                gain == kToneParamPeakGainDb ? fullParams[kToneParamPeakQ] : 1.0f, true};
        }
    }
    if (transitionMs == 0) {
        return true;
    }
    const std::uint64_t frames64 =
        static_cast<std::uint64_t>(transitionMs) *
        engine.config.mixRate.SampleRate() / 1000u;
    const std::uint32_t frames =
        frames64 > (std::numeric_limits<std::uint32_t>::max)()
            ? (std::numeric_limits<std::uint32_t>::max)()
            : static_cast<std::uint32_t>(frames64);
    if (effectType == VN_EFFECT_COMPRESSOR) {
        out->payload.setCompressorEffectParam.transitionFrames = frames;
    } else if (scope == EffectParamTargetStore::Scope::Voice) {
        out->payload.setVoiceEffectParam.transitionFrames = frames;
    } else {
        out->payload.setBusEffectParam.transitionFrames = frames;
    }
    return true;
}

void Engine::NoteBusSettingCommand(const CommandRecord& command) noexcept {
    if (command.opcode == kOpcodeSetBusFilter) {
        const auto& filter = command.payload.setBusFilter;
        if (filter.busIndex < buses.BusCount() &&
            (filter.busGeneration == 0 || filter.busGeneration == buses.GenerationAt(filter.busIndex))) {
            const auto section = (filter.outputOnly ? 2u : 0u) +
                (filter.filterKind == kFilterKindHighpass ? 1u : 0u);
            busFilterSettings.Set(filter.busIndex, section,
                {filter.cutoffHz, filter.q, filter.enable != 0, true});
        }
    } else if (command.opcode == kOpcodeSetBusVolume) {
        const auto& volume = command.payload.setBusVolume;
        if (!volume.outputOnly && volume.busIndex < busVolumePublished.size() &&
            (volume.busGeneration == 0 || volume.busGeneration == buses.GenerationAt(volume.busIndex)))
            busVolumePublished[volume.busIndex] = 1;
    } else if (command.opcode == kOpcodeSetBusTopologyPlan) {
        const auto plan = topologyPlans.View(command.payload.setBusTopologyPlan.planIndex);
        if (!plan.valid || plan.busVolumeApply == nullptr) return;
        const auto count = plan.slotCount != 0 ? plan.slotCount : plan.orderCount;
        for (std::uint32_t bus = 0; bus < count && bus < busVolumePublished.size(); ++bus) {
            if ((plan.busVolumeApply[bus] & kApplyBusVolume) != 0 &&
                (plan.alive == nullptr || plan.alive[bus] != 0) &&
                (plan.generations == nullptr || plan.generations[bus] == buses.GenerationAt(bus)))
                busVolumePublished[bus] = 1;
        }
    }
}

bool Engine::PublishBusSettingCommand(const CommandRecord& command) noexcept {
    PreparedBusCommandBatch prepared(*this);
    if (!prepared.Prepare({&command, 1})) return false;
    prepared.Publish();
    return true;
}

void Engine::CancelBusWorkState(BusTree::Bus& row) noexcept {
    for (auto& ref : row.fxSlotEffectRef) {
        if (ref.type != kEffectTypeNone) {
            const bool cancelled = effectBank.CancelPrepared(ref);
            assert(cancelled);
            (void)cancelled;
        }
    }
    row = {};
}

VnResult Engine::PrepareBusWorkState(std::uint32_t busIndex, BusTree::Bus& row) noexcept {
    if (busIndex >= buses.BusCount() || !buses.AliveAt(busIndex)) return VN_UNKNOWN_ID;
    // This function owns only its newly acquired references; callers provide
    // a fresh, unpublished row and may not pass the currently rendering row.
    for (const auto& ref : row.fxSlotEffectRef)
        if (ref.type != kEffectTypeNone) return VN_IN_USE;
    const auto fail = [&](VnResult result) {
        CancelBusWorkState(row);
        return result;
    };
    try {
        row.id = buses.IdAt(busIndex);
        row.busIndex = busIndex;
        row.generation = buses.GenerationAt(busIndex);
        row.parentIndex = buses.ParentOf(busIndex);
        row.faderAfterSlot = busFaderAfterSlots[busIndex];
        if (const auto* preview = buses.PreviewEffectState(buses.RefAt(busIndex))) {
            row.previewEffectOwner = preview->owner;
            row.previewEffectRevision = preview->revision;
        }
        row.outputLayout = busOutputLayout[busIndex];
        CopyBusDownmix(busIndex, row.downmixCoeffs);
        float gain = 1;
        if (!TryVolumeGainFromDb(::WireBusVolumeDb(*this, busIndex,
                busTargets.LastCommitted(busIndex, kBusTargetBusVolume)), &gain)) return fail(VN_INVALID_ARG);
        row.gain.Set(gain);
        row.gainStarted = busVolumePublished[busIndex] != 0;
        row.hasMixed = false;
        if (!TryVolumeGainFromDb(busTargets.LastCommitted(busIndex, kBusTargetBusOutputVolume), &gain))
            return fail(VN_INVALID_ARG);
        row.outputGain.Set(gain);
        std::array<BusTree::Bus::ToneSection*, 4> sections{
            &row.busLpf, &row.busHpf, &row.outputLpf, &row.outputHpf};
        for (std::uint32_t index = 0; index < sections.size(); ++index) {
            const auto setting = busFilterSettings.Get(busIndex, index);
            if (!setting.configured) continue;
            PreparedFilterSection prepared;
            if (!::PrepareFilterSection(static_cast<float>(config.mixRate.SampleRate()),
                    (index & 1u) ? kFilterKindHighpass : kFilterKindLowpass,
                    setting.cutoffHz, setting.q, setting.enabled, prepared)) return fail(VN_INVALID_ARG);
            auto& section = *sections[index];
            section.enabled = prepared.enabled;
            section.coeffs = RestoreBiquadCoeffs(PrepareBiquadCoeffs(prepared.coeffs));
            section.tailFrames = prepared.enabled ? EstimateBiquadTailFrames(prepared.coeffs) : 0;
            section.transition.targetCoeffs = section.coeffs;
            section.transition.targetTailFrames = section.tailFrames;
            if (prepared.enabled) section.glide.Snap(prepared.cutoffHz, setting.q, 0);
        }
        for (std::uint32_t slot = 0; slot < config.fxSlotsPerBus; ++slot) {
            row.fxBypassMix[slot] = row.fxBypassTarget[slot] = BusEffectBypass(busIndex, slot) ? 1.f : 0.f;
            const auto type = busEffects.Get(busIndex, slot).type;
            if (type == kEffectTypeNone) continue;
            const auto ref = effectBank.AcquirePrepared(type, busEffects.Get(busIndex, slot).identity);
            if (ref.type == kEffectTypeNone) return fail(VN_NO_EFFECT);
            row.fxSlotEffectRef[slot] = ref;
            void* state = effectBank.StateFor(ref.type, ref.poolIndex);
            if (type == VN_EFFECT_LIMITER) {
                // Live LimiterReset intentionally preserves parameter history.
                // A newly prepared cold owner must not inherit its pool user's
                // first-render flag or unfinished parameter transition.
                auto& limiter = *static_cast<LimiterState*>(state);
                const auto sampleRate = limiter.sampleRate;
                limiter = LimiterState{};
                limiter.sampleRate = sampleRate;
            }
            auto effect = BuildEffect(type, state);
            // Free Delay instances have a zero line and default state. Their
            // previous owner was reset on logic disposal, outside this start.
            if (effect.reset && type != VN_EFFECT_FEEDBACK_DELAY) effect.reset(state);
            if (effect.setParam)
                for (std::uint32_t param = 0; param < EffectParamCount(type); ++param)
                    effect.setParam(state, param, effectParamTargets.LastCommitted(
                        EffectParamTargetStore::Scope::Bus, busIndex, slot, param));
            row.fxSlots[slot] = effect;
        }
        return VN_OK;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return fail(VN_DEVICE_ERROR); }
}

float VariableBusWireValue(const Engine& engine, std::uint32_t busIndex,
                           float resolvedDb, std::uint32_t targetId) {
    if (targetId == kBusTargetBusOutputVolume) return resolvedDb;
    return ::WireBusVolumeDb(engine, busIndex, resolvedDb);
}

} // namespace harken

namespace harken_api {

VnResult GuardCompletionMutation(harken::Engine& engine,
                                 VnVoiceHandle publicHandle);

harken::VariableCallObservation ObserveVariableCall(
    const harken::Engine& engine) {
    return harken::ObserveVariableCallAt(
        engine.variables.CurrentWorldGeneration(),
        engine.variables.CurrentTransportEpoch(), engine.config.blockFrames,
        engine.timelinePool.WindowStartFrame(),
        engine.timelinePool.PublishCutoffFrame());
}

void ObserveRejectedVariableWrite(const harken::MonitorRequestContext& request,
    VnVariableId variableId, float value, VnEmitterHandle emitter, VnResult result) noexcept {
#if HARKEN_ENGINE_DEV
    if (result == VN_OK) return;
    harken::MonitorVariableResultFacts facts{};
    facts.request = request;
    facts.variableId = variableId;
    facts.value = value;
    facts.result = result;
    facts.emitterScope = emitter != 0;
    if (const auto* engine = harken::detail::g_engine) {
        facts.projectId = engine->CurrentProjectId();
        facts.worldGeneration = engine->variables.CurrentWorldGeneration();
        facts.emitterOrigin = engine->monitorEmitters.CaptureOrigin(emitter);
    }
    harken::ObserveMonitorVariableResult(facts);
#endif
}

VnResult RejectVariableRequest(VnVariableId variableId, float value,
    VnEmitterHandle emitter, VnResult result) noexcept {
    const auto request = harken::detail::BeginMonitorRequest(
        harken::MonitorRequestOrigin::NativeAPI, emitter == 0
            ? harken::monitor::kOperationSetValue : harken::monitor::kOperationSetEmitterValue);
    ObserveRejectedVariableWrite(request, variableId, value, emitter, result);
    return result;
}

void FillVariableTicket(const harken::VariableAcceptResult& accepted,
                        VnVariableTicketV1* outTicket) {
    if (outTicket == nullptr || accepted.result != VN_OK) {
        return;
    }
    outTicket->sequence = accepted.ticket.sequence;
    outTicket->worldGeneration = accepted.observation.world;
    outTicket->transportGeneration = accepted.observation.transport;
}

bool VariableBatchDescUsable(const VnVariableBatchDescV1* desc) {
    return desc != nullptr &&
           desc->structSize == sizeof(VnVariableBatchDescV1) &&
           desc->reserved0 == 0 && desc->reserved1 == 0;
}

void ObserveRejectedVariableBatch(const harken::MonitorRequestContext& request,
    const VnVariableBatchDescV1* desc, VnEmitterHandle emitter, VnResult result) noexcept {
    if (result == VN_OK) return;
    const auto count = VariableBatchDescUsable(desc) ? desc->writeCount : 0;
    if (count > 0 && count <= VN_VARIABLE_BATCH_WRITE_CAPACITY && desc->writes) {
        for (std::uint32_t i = 0; i < count; ++i)
            ObserveRejectedVariableWrite(request, desc->writes[i].variableId,
                desc->writes[i].value, emitter, result);
    } else {
        ObserveRejectedVariableWrite(request, {}, 0.0f, emitter, result);
    }
}

void TraceVariableBatch(harken::TraceCallScribe& trace,
                        const VnVariableBatchDescV1* desc) {
    const std::uint32_t count =
        desc == nullptr ? 0u : desc->writeCount;
    const std::uint32_t present =
        desc != nullptr && desc->writes != nullptr ? 1u : 0u;
    trace.U32(desc == nullptr ? 0u : desc->structSize)
        .U32(count)
        .U32(desc == nullptr ? 0u : desc->reserved0)
        .U32(desc == nullptr ? 0u : desc->reserved1)
        .U32(present);
    const std::uint32_t journaled =
        present != 0 && count <= VN_VARIABLE_BATCH_WRITE_CAPACITY ? count
                                                                  : 0u;
    for (std::uint32_t i = 0; i < journaled; ++i) {
        trace.ObjectId(desc->writes[i].variableId)
            .F32(desc->writes[i].value)
            .U32(desc->writes[i].reserved0);
    }
}

void TraceVariableAccept(harken::TraceCallScribe& trace,
                         const harken::VariableAcceptResult& accepted) {
    trace.U64(accepted.observation.world)
        .U64(accepted.observation.transport)
        .U64(accepted.observation.publicationFrontierFrame)
        .U64(accepted.observation.requestedEffectiveFrame)
        .U64(accepted.ticket.sequence)
        .U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(accepted.result)))
        .U32(0);
}

// --- binding attachment resolution at play ---

// Resolve accepted identities and admission facts in one indexed traversal.
std::uint32_t MatchVoiceAttachments(
    harken::Engine& engine, VnSoundId playedId, VnSoundId leafId,
    harken::PendingStartRecord::PinnedBinding* out, std::uint32_t capacity,
    std::uint32_t& targetMask, bool& hasVariables) {
    targetMask = 0;
    hasVariables = false;
    std::uint32_t written = 0;
    std::uint32_t matched = 0;
    engine.bindings.ForEachVoiceAttachment(
        playedId, leafId,
        [&](const harken::BindingTable::Definition& def,
            VnObjectId objectId) {
            ++matched;
            if (def.targetId < harken::kBuiltinTargetCount) targetMask |= 1u << def.targetId;
            hasVariables |= def.sourceKind == harken::BindingSourceKind::Variable;
            if (written >= capacity) {
                return;
            }
            out[written].bindingId = def.id;
            out[written].attachmentObjectId = objectId;
            ++written;
        });
    return matched;
}

// Unique VOICE-scope targets a pinned identity set feeds — the admission
// headroom the start batch needs for its resolved initial values (one
// command per target per tick; a primed value equal to the authored base
// publishes nothing, so this is a conservative upper bound).
std::uint32_t UniquePinnedTargetCount(
    harken::Engine& engine,
    const harken::PendingStartRecord::PinnedBinding* pinned,
    std::uint32_t count) {
    std::uint32_t mask = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        const harken::BindingTable::Definition* def =
            engine.bindings.Find(pinned[i].bindingId);
        if (def != nullptr && def->scopeKind == harken::kTargetScopeVoice &&
            def->targetId < harken::kBuiltinTargetCount) {
            mask |= (1u << def->targetId);
        }
    }
    std::uint32_t targets = 0;
    while (mask != 0) {
        mask &= mask - 1;
        ++targets;
    }
    return targets;
}

class CommandQueueWriter {
public:
    explicit CommandQueueWriter(harken::Engine& engine) : engine_(engine) {}

    bool Push(const harken::CommandRecord& command) {
        return engine_.commands.TryPush(command);
    }

private:
    harken::Engine& engine_;
};

// Admission bounds the scratch; Prepare reserves and freezes the actual run
// before any irreversible Voice commit. Publish consumes that exact proof.
// Helper-emitted records share this writer and never expose a partial prefix.
class AdmittedCommandWriter {
public:
    AdmittedCommandWriter(harken::Engine& engine, std::uint32_t limit,
                          harken::PlayLedBatchKind batchKind,
                          std::uint64_t armToken = 0)
        : engine_(engine), limit_(limit), batchKind_(batchKind),
          armToken_(armToken) {
        assert(limit_ > 0);
        assert(limit_ <= engine_.playLedBatchScratch.size());
        assert(batchKind_ != harken::PlayLedBatchKind::None);
    }

    ~AdmittedCommandWriter() {
        proof_.Release();
        engine_.commands.CancelReservedBatch(&reservation_);
    }

    bool Push(harken::CommandRecord command) {
        if (proof_.Valid() || count_ >= limit_) {
            overflowed_ = true;
            return false;
        }
        if (count_ == 0) {
            assert(command.opcode == harken::kOpcodePlay);
            command.payload.play.batch = {};
            command.payload.play.batch.batchVersion =
                harken::kPlayLedBatchVersion;
            command.payload.play.batch.batchKind = batchKind_;
            command.payload.play.batch.armToken = armToken_;
        }
        engine_.playLedBatchScratch[count_++] = command;
        return true;
    }

    std::uint32_t Count() const noexcept { return count_; }
    bool Overflowed() const noexcept { return overflowed_; }

    VnResult Prepare() noexcept {
        if (count_ == 0 || count_ > limit_ || overflowed_ || proof_.Valid())
            return VN_INVALID_CONFIG;
        engine_.playLedBatchScratch[0].payload.play.batch.batchCommandCount = count_;
        if (!engine_.commands.ReserveBatch(count_, &reservation_)) return VN_BACKPRESSURE;
        if (!engine_.commands.ProvePreparedBatch(&reservation_,
                engine_.playLedBatchScratch.data(), count_, &proof_)) {
            engine_.commands.CancelReservedBatch(&reservation_);
            return VN_DEVICE_ERROR;
        }
        if (!harken::PrepareBusActivityWake(engine_, reservation_,
                {engine_.playLedBatchScratch.data(), count_}, proof_)) {
            proof_.Release();
            return VN_DEVICE_ERROR;
        }
        return VN_OK;
    }

    void Publish() noexcept {
        assert(proof_.Valid());
        const auto published = engine_.commands.ConsumePreparedBatch(std::move(proof_));
        assert(published.Count() == count_);
        (void)published;
        count_ = 0;
    }

private:
    harken::Engine& engine_;
    harken::CommandQueue::BatchReservation reservation_{};
    harken::CommandQueue::PreparedBatchProof proof_;
    std::uint32_t limit_ = 0;
    std::uint32_t count_ = 0;
    bool overflowed_ = false;
    harken::PlayLedBatchKind batchKind_ = harken::PlayLedBatchKind::None;
    std::uint64_t armToken_ = 0;
};

// Translates a set of primed resolved values into wire commands pushed
// into the already-admitted start batch: one command per non-tone target,
// one per touched physical tone section (the section command carries the
// full resolved tuple, so members beyond the first dedupe away). rampMs 0
// throughout — initial instantiation snaps (section 9.2).
template <typename Writer>
bool PushPrimedParamCommandsWith(
    harken::Engine& engine, VnVoiceHandle render,
    const harken::ParamSystem::PrimedValue* primed, std::uint32_t count,
    Writer& writer) {
    for (std::uint32_t i = 0; i < count; ++i) {
        if (primed[i].targetId == harken::kTargetVoiceVolume &&
            !harken::VoiceVolumeTargetConvertible(engine, render, primed[i].resolved)) {
            return false;
        }
    }
    std::uint8_t toneSectionsPushed = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        harken::ParamCommit commit;
        commit.handle = render;
        commit.targetId = primed[i].targetId;
        commit.resolved = primed[i].resolved;
        commit.pan2d = primed[i].pan2d;
        commit.rampMs = 0;
        const std::uint32_t toneSection =
            ToneSectionOfTarget(commit.targetId);
        if (toneSection < 4) {
            const std::uint8_t bit =
                static_cast<std::uint8_t>(1u << toneSection);
            if ((toneSectionsPushed & bit) != 0) {
                continue;
            }
            toneSectionsPushed |= bit;
        }
        harken::CommandRecord command;
        if (MakeParamCommand(engine, commit, &command)) {
            (void)writer.Push(command);
        }
    }
    return true;
}

// Evaluates a freshly started voice's bindings NOW and pushes the
// resolved initial targets into the already-admitted start batch
// (section 5.7 first-block correctness: a voice never renders a block
// with unbound initial values; initial instantiation snaps).
template <typename Writer>
bool PushPrimedInitialValuesWith(harken::Engine& engine, VnVoiceHandle render,
                                 Writer& writer,
                                 const harken::VariableReadCutReader* reader = nullptr,
                                 bool includeUnchanged = false,
                                 std::uint32_t initialTargetMask = 0) {
    float voiceDb = 0.0f;
    if (!engine.params.TryPeekResolvedVolume(
            render, &engine.emitters, &voiceDb, reader) ||
        !harken::VoiceVolumeTargetConvertible(engine, render, voiceDb)) {
        return false;
    }
    harken::ParamSystem::PrimedValue primed[harken::kBuiltinTargetCount];
    std::uint32_t count = 0;
    if (reader != nullptr) {
        if (!engine.params.TryPrimeVoiceBindings(render, *reader, primed,
                harken::kBuiltinTargetCount, &count, includeUnchanged, initialTargetMask)) return false;
    } else {
        count = engine.params.PrimeVoiceBindings(
            render, &engine.emitters, primed, harken::kBuiltinTargetCount, initialTargetMask);
    }
    return PushPrimedParamCommandsWith(engine, render, primed, count, writer);
}

bool AppendTimelineBindingCommands(
    harken::Engine& engine, VnVoiceHandle render, std::uint32_t* commandIndex,
    const harken::VariableReadCutReader* reader, std::uint32_t initialTargetMask) {
    if (commandIndex == nullptr) {
        return false;
    }
    struct Writer {
        harken::Engine& engine;
        std::uint32_t count;
        bool Push(const harken::CommandRecord& command) {
            assert(count < engine.playLedBatchScratch.size());
            engine.playLedBatchScratch[count++] = command;
            return true;
        }
    } writer{engine, *commandIndex};
    if (!PushPrimedInitialValuesWith(engine, render, writer, reader, false, initialTargetMask)) {
        return false;
    }
    *commandIndex = writer.count;
    return true;
}

bool StageRegisteredPendingVariableGroupInitializers(harken::Engine& engine,
    harken::EngineActionPlayScratch& producer, harken::EngineImmediateEntryAttempt& attempt,
    const harken::PrivateImmediateLanePlacementProof& placement,
    const harken::VariableReadCutReader& reader) noexcept {
    if (!engine.params.BeginVariableProjection()) return false;
    struct Restore {
        harken::ParamSystem& params;
        ~Restore() { params.RestoreVariableProjection(); }
    } restore{engine.params};
    for (std::uint32_t index = 0; index < producer.voiceStartCount; ++index) {
        const auto render = producer.voiceStarts[index].renderHandle;
        struct Writer {
            std::array<harken::CommandRecord, harken::kBuiltinTargetCount + 4u> commands{};
            std::uint32_t count = 0;
            bool Push(const harken::CommandRecord& command) noexcept {
                if (count == commands.size()) return false;
                commands[count++] = command;
                return true;
            }
        } writer;
        if (!PushPrimedInitialValuesWith(engine, render, writer, &reader, true) ||
            !engine.variables.StageOriginalPendingVariableGroupInitializer(
                engine, producer, attempt, placement, index, {writer.commands.data(), writer.count})) return false;
    }
    return true;
}

template <typename Placement>
bool FinalizePendingTimelineVariableInitializerWith(harken::Engine& engine, VnVoiceHandle render,
    const Placement& placement) noexcept {
    const auto use = engine.voices.TimelineVariableSourceRead(static_cast<std::uint32_t>(render),
        static_cast<std::uint32_t>(render >> 32));
    if (!use.Valid()) return true;
    harken::VariableReadCutRef cut{};
    if (!engine.variables.BeginPendingTimelineReadUsePlacement(use, engine.immediateActionLane,
            placement, &cut)) {
        return false;
    }
    if (engine.variables.PendingTimelineReadUseFrozen(use)) return true;
    if (!engine.params.BeginVariableProjection()) return false;
    struct Writer {
        std::array<harken::CommandRecord, harken::kBuiltinTargetCount + 4u> commands{};
        std::uint32_t count = 0;
        bool valid = true;
        bool Push(const harken::CommandRecord& command) noexcept {
            if (count == commands.size()) { valid = false; return false; }
            commands[count++] = command;
            return true;
        }
    } writer;
    const auto reader = engine.variables.ReadCutReader(cut);
    const bool built = PushPrimedInitialValuesWith(engine, render, writer, &reader, true) && writer.valid;
    engine.params.RestoreVariableProjection();
    return built && engine.variables.FreezePendingTimelineReadUse(use,
        {writer.commands.data(), writer.count});
}

bool FinalizePendingTimelineVariableInitializer(harken::Engine& engine, VnVoiceHandle render,
    const harken::PrivateReservedPlainLayoutCommitProof& placement) noexcept {
    return FinalizePendingTimelineVariableInitializerWith(engine, render, placement);
}

bool FinalizePendingTimelineVariableInitializer(harken::Engine& engine, VnVoiceHandle render,
    const harken::PrivateImmediateLanePlacementProof& placement) noexcept {
    return FinalizePendingTimelineVariableInitializerWith(engine, render, placement);
}

bool PushPrimedInitialValues(harken::Engine& engine, VnVoiceHandle render) {
    CommandQueueWriter writer(engine);
    return PushPrimedInitialValuesWith(engine, render, writer);
}

bool PushPrimedInitialValues(harken::Engine& engine, VnVoiceHandle render,
                             AdmittedCommandWriter& writer) {
    return PushPrimedInitialValuesWith(engine, render, writer);
}

// The tone-family targets a recipe preset writes, one entry per physical
// section member (sections 0..3 in ToneSectionOfTarget order).
constexpr std::uint32_t kTonePresetTargets[] = {
    harken::kTargetVoiceLowpassCutoff,   harken::kTargetVoiceLowpassQ,
    harken::kTargetVoiceHighpassCutoff,  harken::kTargetVoiceHighpassQ,
    harken::kTargetVoiceLowShelfGainDb,  harken::kTargetVoiceLowShelfFreqHz,
    harken::kTargetVoiceLowShelfQ,       harken::kTargetVoiceHighShelfGainDb,
    harken::kTargetVoiceHighShelfFreqHz, harken::kTargetVoiceHighShelfQ,
};
constexpr std::uint32_t kTonePresetTargetCount =
    static_cast<std::uint32_t>(sizeof(kTonePresetTargets) /
                               sizeof(kTonePresetTargets[0]));

// Installs an authored tone preset on a started voice and publishes the
// touched physical sections into the already-admitted start batch — the
// consumer of the "+4 tone" command reservation every start path admits.
// The voice's first rendered block carries the authored tone (same-batch
// rule, section 5.7); sections whose authored values resolve equal to the
// defaults publish nothing. Shared by the direct play, the deferred
// start, and the audibility return.
template <typename Writer>
void ApplyTonePresetAndPrimeWith(harken::Engine& engine, VnVoiceHandle render,
                                 const harken::VoiceTonePreset& preset,
                                 Writer& writer) {
    engine.params.ApplyTonePreset(render, preset);
    harken::ParamSystem::PrimedValue primed[kTonePresetTargetCount];
    const std::uint32_t count = engine.params.PrimeTargets(
        render, kTonePresetTargets, kTonePresetTargetCount, primed,
        kTonePresetTargetCount);
    (void)PushPrimedParamCommandsWith(engine, render, primed, count, writer);
}

void ApplyTonePresetAndPrime(harken::Engine& engine, VnVoiceHandle render,
                             const harken::VoiceTonePreset& preset) {
    CommandQueueWriter writer(engine);
    ApplyTonePresetAndPrimeWith(engine, render, preset, writer);
}

void ApplyTonePresetAndPrime(harken::Engine& engine, VnVoiceHandle render,
                             const harken::VoiceTonePreset& preset,
                             AdmittedCommandWriter& writer) {
    ApplyTonePresetAndPrimeWith(engine, render, preset, writer);
}

// Books one structurally-unreachable instance-bind failure at a
// voice-birth site: acceptance reserved the capacity and refused
// over-ceiling sets, so a refusal here marks a bookkeeping bug — counted
// and logged, never silent.
void NoteOnsetBindFailure(harken::Engine& engine) {
    ++engine.bindingInstanceOnsetFailCount;
    ++engine.bindingInstanceRefusedCount;
    harken::LogRecord record{};
    record.level = VN_LOG_ERROR;
    record.code = harken::kLogCodeBindingPoolExhausted;
    record.arg0 = harken::kBindingPoolVoiceInstances;
    record.arg1 = engine.params.BindingCapacity();
    engine.logicLogRing.Push(record);
}

// Instantiates a pinned identity set on a new voice (reading each
// definition's CURRENT revision — a Replace between acceptance and onset
// is live) and publishes the resolved initial targets into the admitted
// start batch. A definition a pin references cannot have unregistered
// (the pinned set counts as a reference). `reservedTargets` is the
// worst-case demand acceptance reserved for this set: it releases here
// and the binds grow back into exactly that room (single-threaded, so
// the swap is airtight and a capacity refusal is structurally
// unreachable); any refusal that still fires is booked loudly.
template <typename Writer>
bool InstantiatePinnedAndPrimeWith(
    harken::Engine& engine, VnVoiceHandle render,
    const harken::PendingStartRecord::PinnedBinding* pinned,
    std::uint32_t count, std::uint32_t reservedTargets,
    std::span<harken::ParamSystem::PreparedBindingToken> preparations, Writer& writer,
    const harken::VariableReadCutReader* reader = nullptr,
    std::uint32_t initialTargetMask = 0) {
    if (preparations.size() < count) return false;
    if (reservedTargets > 0) {
        engine.propertyPublisher.ShrinkWorstCase(reservedTargets);
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        const harken::BindingTable::Definition* def =
            engine.bindings.Find(pinned[i].bindingId);
        if (def == nullptr ||
            def->scopeKind != harken::kTargetScopeVoice) {
            continue;
        }
        if (engine.params.BindVoiceInstance(
                engine.bindings.ViewOf(*def), render,
                pinned[i].attachmentObjectId, /*viaApply=*/false, &preparations[i], true) !=
            harken::ParamSystem::InstanceBindResult::Ok) {
            NoteOnsetBindFailure(engine);
            return false;
        }
    }
    return PushPrimedInitialValuesWith(engine, render, writer, reader, false, initialTargetMask);
}

bool InstantiatePinnedAndPrime(
    harken::Engine& engine, VnVoiceHandle render,
    const harken::PendingStartRecord::PinnedBinding* pinned,
    std::uint32_t count, std::uint32_t reservedTargets,
    std::span<harken::ParamSystem::PreparedBindingToken> preparations) {
    CommandQueueWriter writer(engine);
    return InstantiatePinnedAndPrimeWith(engine, render, pinned, count,
                                         reservedTargets, preparations, writer);
}

bool InstantiatePinnedAndPrime(
    harken::Engine& engine, VnVoiceHandle render,
    const harken::PendingStartRecord::PinnedBinding* pinned,
    std::uint32_t count, std::uint32_t reservedTargets,
    std::span<harken::ParamSystem::PreparedBindingToken> preparations,
    AdmittedCommandWriter& writer,
    const harken::VariableReadCutReader* reader = nullptr,
    std::uint32_t initialTargetMask = 0) {
    return InstantiatePinnedAndPrimeWith(engine, render, pinned, count,
                                         reservedTargets, preparations, writer, reader, initialTargetMask);
}

const harken::PackLogicImage::VoiceRecipe* FindPlayVoiceRecipe(
    const harken::Engine& engine, VnSoundId playedId, VnSoundId leafId) {
    const harken::PackLogicImage::VoiceRecipe* recipe =
        engine.logicPacks.FindVoiceRecipe(playedId);
    if (recipe == nullptr && leafId != playedId) {
        recipe = engine.logicPacks.FindVoiceRecipe(leafId);
    }
    return recipe;
}

std::uint32_t UniqueRecipeTargetCount(const harken::Engine& engine,
                                      const VnBindingId* ids, std::uint32_t idCount) {
    std::uint32_t count = 0;
    for (std::uint32_t i = 0; i < idCount; ++i) {
        const auto* definition = engine.bindings.Find(ids[i]);
        if (definition == nullptr) continue;
        bool seen = false;
        for (std::uint32_t j = 0; j < i; ++j) {
            const auto* prior = engine.bindings.Find(ids[j]);
            seen = seen || (prior != nullptr && prior->targetId == definition->targetId);
        }
        count += !seen;
    }
    return count;
}

std::uint32_t UniqueRecipeTargetCount(const harken::Engine& engine,
    const harken::PackLogicImage::VoiceRecipe* recipe) {
    return recipe == nullptr ? 0u : UniqueRecipeTargetCount(engine, recipe->Bindings().data(),
        static_cast<std::uint32_t>(recipe->Bindings().size()));
}

void RecycleRecipeEffects(
    harken::Engine& engine,
    std::array<harken::PendingStartRecord::StagedEffect,
               harken::kMaxFxSlotsPerVoice>& effects) {
    for (harken::PendingStartRecord::StagedEffect& staged : effects) {
        if (staged.set && staged.ownsInstance) {
            engine.effectBank.Recycle(
                harken::EffectInstanceRef{
                    staged.type, staged.poolIndex, staged.poolGeneration});
            staged = harken::PendingStartRecord::StagedEffect{};
        }
    }
}

VnResult StageVoiceRecipe(
    harken::Engine& engine, const harken::PackLogicImage::VoiceRecipe* recipe,
    std::array<harken::PendingStartRecord::StagedEffect,
               harken::kMaxFxSlotsPerVoice>* outEffects,
    std::array<bool, harken::kMaxFxSlotsPerVoice>* outBypass,
    bool prepared = false) {
    if (recipe == nullptr) {
        return VN_OK;
    }
    std::uint32_t seedDemand = 0;
    for (const harken::PackVoiceRecipeInstall& install : recipe->installs) {
        seedDemand += install.paramCount;
    }
    if (!engine.effectParamTargets.CanSeedFreshEffects(seedDemand)) {
        return VN_DEVICE_ERROR;
    }
    engine.effectBank.DrainRetire();
    for (std::size_t i = 0; i < recipe->installs.size(); ++i) {
        const std::uint32_t type = recipe->installs[i].effectType;
        bool counted = false;
        for (std::size_t j = 0; j < i; ++j) {
            counted = counted || recipe->installs[j].effectType == type;
        }
        if (counted) {
            continue;
        }
        std::uint32_t demand = 0;
        for (const harken::PackVoiceRecipeInstall& install :
             recipe->installs) {
            demand += install.effectType == type ? 1u : 0u;
        }
        if (!engine.effectBank.EnsureAvailable(type, demand)) {
            return VN_NO_EFFECT;
        }
    }
    for (const harken::PackVoiceRecipeInstall& install : recipe->installs) {
        const harken::EffectObjectIdentity identity{install.effectId, engine.CurrentProjectId()};
        const harken::EffectInstanceRef ref = prepared
            ? engine.effectBank.AcquirePrepared(install.effectType, identity)
            : engine.effectBank.Acquire(install.effectType, identity);
        if (ref.type == harken::kEffectTypeNone) {
            RecycleRecipeEffects(engine, *outEffects);
            return VN_NO_EFFECT;
        }
        void* state = engine.effectBank.StateFor(ref.type, ref.poolIndex);
        harken::InsertEffect built = harken::BuildEffect(ref.type, state);
        if (built.reset != nullptr) {
            built.reset(state);
        }
        if (built.setParam == nullptr) {
            engine.effectBank.Recycle(ref);
            RecycleRecipeEffects(engine, *outEffects);
            return VN_INVALID_ARG;
        }
        for (std::uint32_t p = 0; p < install.paramCount; ++p) {
            built.setParam(state, p, install.params[p]);
        }
        harken::PendingStartRecord::StagedEffect& staged =
            (*outEffects)[install.slot];
        staged.set = true;
        staged.ownsInstance = true;
        staged.type = install.effectType;
        staged.poolIndex = ref.poolIndex;
        staged.poolGeneration = ref.generation;
        staged.identity = engine.effectBank.ObjectIdentity(ref);
        for (std::uint32_t p = 0; p < install.paramCount; ++p) {
            staged.params[p] = install.params[p];
        }
        (*outBypass)[install.slot] = install.bypass != 0;
    }
    return VN_OK;
}

void CaptureVoiceRecipeConfig(
    const harken::PackLogicImage::VoiceRecipe* recipe,
    VnObjectId projectId,
    std::array<harken::PendingStartRecord::StagedEffect,
               harken::kMaxFxSlotsPerVoice>* outEffects,
    std::array<bool, harken::kMaxFxSlotsPerVoice>* outBypass) {
    if (recipe == nullptr) {
        return;
    }
    for (const harken::PackVoiceRecipeInstall& install : recipe->installs) {
        harken::PendingStartRecord::StagedEffect& staged =
            (*outEffects)[install.slot];
        staged.set = true;
        staged.ownsInstance = false;
        staged.type = install.effectType;
        staged.identity = {install.effectId, projectId};
        for (std::uint32_t p = 0; p < install.paramCount; ++p) {
            staged.params[p] = install.params[p];
        }
        (*outBypass)[install.slot] = install.bypass != 0;
    }
}

void CancelPreparedRecipeEffectSeeds(
    harken::Engine& engine,
    std::array<harken::EffectParamTargetStore::PreparedSeedToken,
               harken::kMaxFxSlotsPerVoice>& tokens) noexcept {
    for (auto& token : tokens) {
        engine.effectParamTargets.CancelPreparedInstalledEffectSeed(
            &token);
    }
}

bool PrepareRecipeEffectSeeds(
    harken::Engine& engine,
    const std::array<harken::PendingStartRecord::StagedEffect,
                     harken::kMaxFxSlotsPerVoice>& effects,
    VnVoiceHandle renderHandle,
    std::array<harken::EffectParamTargetStore::PreparedSeedToken,
               harken::kMaxFxSlotsPerVoice>* outTokens) {
    for (std::uint32_t slot = 0; slot < effects.size(); ++slot) {
        const harken::PendingStartRecord::StagedEffect& staged =
            effects[slot];
        if (!staged.set) {
            continue;
        }
        if (!engine.effectParamTargets.PrepareInstalledEffectSeed(
                harken::EffectParamTargetStore::Scope::Voice,
                static_cast<std::uint64_t>(renderHandle), slot,
                staged.type, staged.params.data(),
                harken::EffectParamCount(staged.type),
                &(*outTokens)[slot])) {
            CancelPreparedRecipeEffectSeeds(engine, *outTokens);
            return false;
        }
    }
    return true;
}

bool RecipeTonePreset(
    const harken::PackLogicImage::VoiceRecipe* recipe,
    harken::VoiceTonePreset* out) {
    if (recipe == nullptr || recipe->tone.present == 0) {
        return false;
    }
    harken::VoiceTonePreset tone;
    tone.lowpassEnabled =
        (recipe->tone.sectionEnableMask &
         HK_PACK_VOICE_TONE_LOWPASS) != 0;
    tone.highpassEnabled =
        (recipe->tone.sectionEnableMask &
         HK_PACK_VOICE_TONE_HIGHPASS) != 0;
    tone.lowShelfEnabled =
        (recipe->tone.sectionEnableMask &
         HK_PACK_VOICE_TONE_LOW_SHELF) != 0;
    tone.highShelfEnabled =
        (recipe->tone.sectionEnableMask &
         HK_PACK_VOICE_TONE_HIGH_SHELF) != 0;
    tone.lowpassFrequencyHz = recipe->tone.lowpassFrequencyHz;
    tone.lowpassQ = recipe->tone.lowpassQ;
    tone.highpassFrequencyHz = recipe->tone.highpassFrequencyHz;
    tone.highpassQ = recipe->tone.highpassQ;
    tone.lowShelfFrequencyHz = recipe->tone.lowShelfFrequencyHz;
    tone.lowShelfQ = recipe->tone.lowShelfQ;
    tone.lowShelfGainDb = recipe->tone.lowShelfGainDb;
    tone.highShelfFrequencyHz = recipe->tone.highShelfFrequencyHz;
    tone.highShelfQ = recipe->tone.highShelfQ;
    tone.highShelfGainDb = recipe->tone.highShelfGainDb;
    *out = tone;
    return true;
}

void AdoptVoiceRecipe(
    harken::Engine& engine, harken::PendingStartRecord& rec,
    const harken::PackLogicImage::VoiceRecipe* recipe,
    const std::shared_ptr<const std::vector<VnBindingId>>& bindingStorage,
    const std::array<harken::PendingStartRecord::StagedEffect,
                     harken::kMaxFxSlotsPerVoice>& effects,
    const std::array<bool, harken::kMaxFxSlotsPerVoice>& bypass) {
    if (recipe == nullptr) {
        return;
    }
    rec.effects = effects;
    rec.effectBypass = bypass;
    rec.hasTonePreset = RecipeTonePreset(recipe, &rec.tonePreset);
    if (recipe->spatial.attenuationId != VnObjectId{}) {
        rec.hasDistanceScale = true;
        rec.distanceScale = recipe->spatial.distanceScale;
        // DirectWorld / Vn_RegisterAttenuation profiles stay at generation 0
        // and remain a valid bind. Pack Activate profiles carry a non-zero
        // generation that pending starts must snapshot. Missing profiles
        // leave hasAttenuation false so DirectPark does not bind unknown ids.
        if (engine.spatial.HasProfile(recipe->spatial.attenuationId)) {
            rec.hasAttenuation = true;
            rec.attenuationId = recipe->spatial.attenuationId;
            rec.attenuationGeneration =
                engine.spatial.CurrentProfileGeneration(
                    recipe->spatial.attenuationId);
        }
    }
    rec.recipeBindingCount =
        static_cast<std::uint32_t>(recipe->Bindings().size());
    rec.recipeBindingStorage = bindingStorage;
    rec.recipeBindingIds = bindingStorage ? std::span<const VnBindingId>(*bindingStorage) : std::span<const VnBindingId>{};
}

template <typename Writer>
bool PrimeRecipeBindingsWith(
    harken::Engine& engine, VnVoiceHandle publicHandle,
    VnVoiceHandle renderHandle, const VnBindingId* ids,
    std::uint32_t count, Writer& writer,
    const harken::VariableReadCutReader* reader = nullptr) {
    if (count == 0) return true;
    // Storage follows the finite DSP target domain, independent of the number of contributors.
    constexpr auto targetCount = harken::kMaxFxSlotsPerVoice * harken::kMaxEffectParamCount;
    std::array<std::uint32_t, targetCount> handled{};
    std::array<double, targetCount> contributions{};
    std::array<float, targetCount> resolvedValues{};
    std::uint32_t handledCount = 0;
    const VnEmitterHandle emitter = engine.params.EmitterHandleOf(renderHandle);
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto* definition = engine.bindings.Find(ids[i]);
        if (definition == nullptr) continue;
        const auto locator = harken::UnpackEffectParamLocator(definition->targetId);
        const auto* meta = harken::FindEffectParamMeta(locator.effectType, locator.paramIndex);
        if (meta == nullptr) continue;
        if (locator.slot >= harken::kMaxFxSlotsPerVoice || locator.paramIndex >= harken::kMaxEffectParamCount)
            return false;
        std::uint32_t target = 0;
        while (target < handledCount && handled[target] != definition->targetId) ++target;
        if (target == handledCount) {
            if (handledCount == targetCount) return false;
            handled[handledCount] = definition->targetId;
            contributions[handledCount++] = meta->neutral;
        }
        float input = 0.0f;
        bool hasInput = false;
        if (reader != nullptr) {
            const auto status = reader->Read(definition->variableId, &input);
            if (status == harken::VariableReadCutValueStatus::Failed) return false;
            hasInput = status == harken::VariableReadCutValueStatus::Value;
        } else {
            hasInput = engine.params.ScopedVariableValue(&engine.emitters, emitter, definition->variableId, &input);
        }
        if (!hasInput) continue;
        const auto value = definition->Evaluate(input);
        contributions[target] = meta->combine == harken::EffectParamCombine::Multiply
            ? static_cast<float>(contributions[target]) * value
            : harken::AddFiniteContributions(contributions[target], value);
    }
    if (!engine.bindings.ActivateReservedVoiceEffectInstances(publicHandle, renderHandle, emitter)) return false;
    for (std::uint32_t i = 0; i < handledCount; ++i) {
        const auto locator = harken::UnpackEffectParamLocator(handled[i]);
        if (!engine.effectParamTargets.PrimeContribution(harken::EffectParamTargetStore::Scope::Voice,
                renderHandle, locator.slot, locator.paramIndex, locator.effectType, contributions[i], &resolvedValues[i]))
            return false;
    }

    // All members are reduced before preparing a physical DSP tuple.
    for (std::uint32_t i = 0; i < handledCount; ++i) {
        const auto locator = harken::UnpackEffectParamLocator(handled[i]);
        std::array<float, harken::kMaxEffectParamCount> fullParams{};
        const auto paramCount = harken::EffectParamCount(locator.effectType);
        for (std::uint32_t param = 0; param < paramCount; ++param)
            fullParams[param] = engine.effectParamTargets.LastCommitted(
                harken::EffectParamTargetStore::Scope::Voice, renderHandle, locator.slot, param);
        harken::CommandRecord command{};
        const bool made = MakeEffectParamCommand(
            engine, harken::EffectParamTargetStore::Scope::Voice,
            static_cast<std::uint64_t>(renderHandle), locator.slot,
            locator.paramIndex, resolvedValues[i], locator.effectType, &command,
            fullParams.data(), paramCount);
        if (!made || !writer.Push(command)) {
            return false;
        }
    }
    return true;
}

bool PrimeRecipeBindings(
    harken::Engine& engine, VnVoiceHandle publicHandle,
    VnVoiceHandle renderHandle, const VnBindingId* ids,
    std::uint32_t count) {
    CommandQueueWriter writer(engine);
    return PrimeRecipeBindingsWith(engine, publicHandle, renderHandle, ids,
                                   count, writer);
}

bool PrimeRecipeBindings(
    harken::Engine& engine, VnVoiceHandle publicHandle,
    VnVoiceHandle renderHandle, const VnBindingId* ids,
    std::uint32_t count, AdmittedCommandWriter& writer,
    const harken::VariableReadCutReader* reader = nullptr) {
    return PrimeRecipeBindingsWith(engine, publicHandle, renderHandle, ids,
                                   count, writer, reader);
}

// Renders one drained log record as text. Logic thread only — the audio
// side ships binary records; strings exist solely for the caller's sink.
// Known codes get a semantic message; anything else degrades to a raw
// field dump instead of being dropped.
void FormatLogRecord(const harken::LogRecord& record, char* out,
                     std::size_t capacity) {
    const auto objectText = harken::FormatObjectId(record.objectId);
    char entryText[37]{};
    if (record.objectId == VnObjectId{})
        std::snprintf(entryText, sizeof(entryText), "%llu",
            static_cast<unsigned long long>(record.arg0));
    else
        std::memcpy(entryText, objectText.data(), objectText.size());
    char reloadText[37]{};
    if (record.objectId == VnObjectId{})
        std::snprintf(reloadText, sizeof(reloadText), "%llu",
            static_cast<unsigned long long>(record.arg1));
    else
        std::memcpy(reloadText, objectText.data(), objectText.size());
    switch (record.code) {
    case harken::kLogCodeSelectionStorageRefused: {
        const auto kind = static_cast<harken::SelectionStorageFailureKind>(record.arg0 & 0xffu);
        const auto resource = static_cast<harken::SelectionStorageResource>((record.arg0 >> 8) & 0xffu);
        const char* resourceName = "unknown";
        switch (resource) {
        case harken::SelectionStorageResource::Rows: resourceName = "history rows"; break;
        case harken::SelectionStorageResource::Deltas: resourceName = "in-flight deltas"; break;
        case harken::SelectionStorageResource::Batches: resourceName = "in-flight batches"; break;
        case harken::SelectionStorageResource::RowIndex: resourceName = "row index"; break;
        case harken::SelectionStorageResource::DeltaIndex: resourceName = "delta index"; break;
        case harken::SelectionStorageResource::BatchIndex: resourceName = "batch index"; break;
        case harken::SelectionStorageResource::HistoryState: resourceName = "history state"; break;
        case harken::SelectionStorageResource::DeltaPath: resourceName = "delta path"; break;
        case harken::SelectionStorageResource::SharedScratch: resourceName = "shared scratch"; break;
        }
        std::snprintf(out, capacity,
                      "selection storage refused: %s, %s, requested count %llu", resourceName,
                      kind == harken::SelectionStorageFailureKind::Allocation
                          ? "allocation failed"
                          : kind == harken::SelectionStorageFailureKind::PreparedBacking
                              ? "prepared backing unavailable"
                              : kind == harken::SelectionStorageFailureKind::InFlightCapacity
                                  ? "in-flight capacity exhausted" : "index range exhausted",
                      static_cast<unsigned long long>(record.arg1));
        break;
    }
    case harken::kLogCodeArenaOverflow:
        std::snprintf(out, capacity,
                      "render arena overflow: %llu bytes requested, block "
                      "%llu",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeActionRegisterRejected:
        std::snprintf(out, capacity,
                      "Action %llu registration rejected (invalid descriptor)",
                      static_cast<unsigned long long>(record.arg0));
        break;
    case harken::kLogCodeActionStepSkipped:
        std::snprintf(out, capacity,
                      "Action %llu Step %llu skipped (runtime failure)",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeActionStepDroppedDeadEmitter:
        std::snprintf(out, capacity,
                      "Action %llu Step %llu dropped (emitter died)",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeActionTriggerCycle:
        std::snprintf(out, capacity,
                      "Action trigger cycle edge: %llu -> %llu",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeActionTriggerDepthDropped:
        std::snprintf(out, capacity,
                      "Action chain %llu dropped nested trigger of %llu "
                      "(depth ceiling)",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeParkDeferredStaleCursor:
        std::snprintf(out, capacity,
                      "voice %llu park deferred (source cursor stale)",
                      static_cast<unsigned long long>(record.arg0));
        break;
    case harken::kLogCodeParkStopDeferredNoCommandRoom:
        std::snprintf(out, capacity,
                      "voice %llu park deferred (command queue full)",
                      static_cast<unsigned long long>(record.arg0));
        break;
    case harken::kLogCodeLogicAllocFailure:
        std::snprintf(out, capacity,
                      "logic allocation failed at %s for object %llu",
                      harken::detail::LogicAllocSiteName(static_cast<harken::detail::LogicAllocSite>(record.arg0)),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeHotReloadApplied:
        std::snprintf(out, capacity,
                      "hot reload applied: asset class %llu id %s",
                      static_cast<unsigned long long>(record.arg0),
                      reloadText);
        break;
    case harken::kLogCodeHotReloadRefused:
        std::snprintf(out, capacity,
                      "hot reload refused: asset class %llu id %s",
                      static_cast<unsigned long long>(record.arg0),
                      reloadText);
        break;
    case harken::kLogCodeMonitorDrainFailed:
        std::snprintf(out, capacity, "monitor capture stopped: drain worker exception");
        break;
    case harken::kLogCodeTraceWriteFailed:
        std::snprintf(out, capacity,
                      "session trace stopped: write failed at record %llu",
                      static_cast<unsigned long long>(record.arg0));
        break;
    case harken::kLogCodePropertyCapacityRefused:
        std::snprintf(out, capacity,
                      "property wiring refused: worst-case %llu commits "
                      "exceeds command queue capacity %llu",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodePropertyBatchOverflow:
        std::snprintf(out, capacity,
                      "property batch overflow: %llu commits staged at "
                      "capacity %llu, overflow retries next tick",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeBindingPoolExhausted:
        std::snprintf(out, capacity,
                      "binding pool exhausted: pool %llu (0=definitions, "
                      "1=attachments, 2=voice instance slots) capacity %llu",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodePropertyCapacityEstimate:
        std::snprintf(out, capacity,
                      "property capacity estimate (not usage): %llu "
                      "spatial/bus updates, %llu queue slots; full-load "
                      "updates may need batching",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeMeterLoopFrozen:
        std::snprintf(out, capacity,
                      "meter control loop: bus %llu meter drives bus %llu "
                      "volume inside a loop; contribution frozen at neutral",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeMeterRingOverflow:
        std::snprintf(out, capacity,
                      "meter ring overflow: %llu blocks max-hold compressed "
                      "(total %llu)",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeCaptureTruncated:
        std::snprintf(out, capacity,
                      "capture truncated: surface %llu "
                      "(0=targets, 1=bindings, 2=effect capabilities, "
                      "3=effect parameter capabilities) requires %llu rows",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodePackClosureRefused:
        std::snprintf(out, capacity,
                      "pack refused: reference to id %s (class %llu) "
                      "does not close against loaded state",
                      objectText.data(),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodePackContentConflict:
        std::snprintf(out, capacity,
                      "pack content conflict: object %s declared by pack %llu has inconsistent content",
                      objectText.data(),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodePackResidentUnloadRefused:
        std::snprintf(out, capacity,
                      "unload refused: pack %llu is resident "
                      "(engine-lifetime infrastructure; replace is the "
                      "iteration path)",
                      static_cast<unsigned long long>(record.arg0));
        break;
    case harken::kLogCodePackProviderInUse:
        std::snprintf(out, capacity,
                      "pack %llu is a provider for loaded pack %llu; "
                      "unload the consumer first",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodePackApplyDefect:
        std::snprintf(out, capacity,
                      "pack apply defect: entry %s refused with code "
                      "%llu after staging — bookkeeping bug, not content",
                      entryText,
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodePackRevisionDiscarded:
        std::snprintf(out, capacity,
                      "pack %llu staged revision discarded at activation "
                      "(re-screen code %llu); the old revision stays in "
                      "force",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeActionEmitterMultichannelFallback:
        std::snprintf(out, capacity,
                      "Action %llu Step %llu multichannel leaf demoted to 2D",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeStreamWorkerFailed:
        std::snprintf(out, capacity,
                      "streaming thread stopped; active streams ended and "
                      "streamed playback is refused from here on");
        break;
    case harken::kLogCodeCommandBudgetBehind:
        std::snprintf(out, capacity,
                      "control commands behind the per-quantum ceiling: "
                      "%llu left for a later block, %llu blocks running "
                      "behind; they still apply, later",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeRenderBatchDeferred:
        std::snprintf(out, capacity,
                      "render worker synchronization deferred %llu us past its "
                      "wait budget: %llu jobs unfinished; playback state and "
                      "capacity are retained until the work completes",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    case harken::kLogCodeRenderDeadlineBelowJitterFloor:
        std::snprintf(out, capacity,
                      "render worker cutoff is %llu us from block entry; the "
                      "budget is below the %llu us jitter warning: healthy "
                      "batches may be deferred at this block size",
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    default:
        std::snprintf(out, capacity,
                      "log code %u: arg0=%llu arg1=%llu",
                      static_cast<unsigned>(record.code),
                      static_cast<unsigned long long>(record.arg0),
                      static_cast<unsigned long long>(record.arg1));
        break;
    }
}

// Cancels a pending-start voice — a steal's deferred start that has not yet
// claimed a render slot. Releases the held PCM reference and any staged effect
// instances back to their pools (no audio-thread involvement), ends the ledger
// entry, and emits the notification a stopped voice would — stopped-by-fade
// when fadeMs > 0, otherwise ended — carrying the public handle through the
// logic-side notification queue (it has no render block, so its timestamp is 0).
void CancelPendingEffectSeeds(harken::Engine& engine,
                              harken::PendingStartRecord& rec) {
    CancelPreparedVoiceSends(engine, rec.preparedSends);
    for (auto& token : rec.preparedSeedTokens) {
        engine.effectParamTargets.CancelPreparedInstalledEffectSeed(&token);
    }
    rec.preparedSeedRenderHandle = 0;
    rec.effectSeedsPrepared = false;
}

bool PreparePendingEffectSeeds(harken::Engine& engine,
                               harken::PendingStartRecord& rec,
                               VnVoiceHandle renderHandle) {
    if (rec.effectSeedsPrepared &&
        rec.preparedSeedRenderHandle == renderHandle) {
        return PrepareFutureVoiceSends(engine, renderHandle, rec.voiceSends, rec.preparedSends) == VN_OK;
    }
    if (rec.effectSeedsPrepared) {
        CancelPendingEffectSeeds(engine, rec);
    }
    for (std::uint32_t slot = 0; slot < rec.effects.size(); ++slot) {
        harken::PendingStartRecord::StagedEffect& staged =
            rec.effects[slot];
        if (!staged.set) {
            continue;
        }
        if (!engine.effectParamTargets.PrepareInstalledEffectSeed(
                harken::EffectParamTargetStore::Scope::Voice,
                static_cast<std::uint64_t>(renderHandle), slot,
                staged.type, staged.params.data(),
                harken::EffectParamCount(staged.type),
                &rec.preparedSeedTokens[slot])) {
            CancelPendingEffectSeeds(engine, rec);
            return false;
        }
    }
    rec.preparedSeedRenderHandle = renderHandle;
    rec.effectSeedsPrepared = true;
    if (PrepareFutureVoiceSends(engine, renderHandle, rec.voiceSends, rec.preparedSends) != VN_OK) {
        CancelPendingEffectSeeds(engine, rec);
        return false;
    }
    return true;
}

void ReleasePendingStartResources(harken::Engine& engine,
                                  harken::PendingStartRecord& rec) {
    engine.voiceManager.ReleaseClaim(rec.publicHandle);
    CancelPendingEffectSeeds(engine, rec);
    if (rec.heldPcmRef && rec.view.useCount != nullptr) {
        rec.view.useCount->fetch_sub(1, std::memory_order_release);
    }
    if (rec.heldStreamRef) {
        engine.streams.ReleasePendingRef(rec.streamFileIndex);
    }
    if (rec.heldStreamReservation) {
        --engine.pendingStreamReservations;
    }
    for (const harken::PendingStartRecord::StagedEffect& staged : rec.effects) {
        if (staged.set && staged.ownsInstance) {
            engine.effectBank.Recycle(
                harken::EffectInstanceRef{
                    staged.type, staged.poolIndex, staged.poolGeneration});
        }
    }
    // Release the acceptance-reserved worst-case demand of the pinned
    // set: the cancelled play will never instantiate it.
    if (rec.pinnedReservedTargets > 0) {
        engine.propertyPublisher.ShrinkWorstCase(rec.pinnedReservedTargets);
    }
    engine.bindings.CancelReservedVoiceEffectInstances(rec.publicHandle);
}

void AbandonPendingStart(harken::Engine& engine, std::uint32_t ledgerSlot) {
    harken::PendingStartRecord& rec = engine.pendingStarts[ledgerSlot];
    ReleasePendingStartResources(engine, rec);
    rec.Reset();
    engine.ledger.CancelPending(ledgerSlot);
}

void CancelPendingStart(harken::Engine& engine, std::uint32_t ledgerSlot,
                        std::uint32_t fadeMs, const harken::MonitorControlCause& cause = {}) {
    harken::PendingStartRecord& rec = engine.pendingStarts[ledgerSlot];
    const VnVoiceHandle publicHandle = rec.publicHandle;
    ReleasePendingStartResources(engine, rec);
    rec.Reset();
    engine.ledger.CancelPending(ledgerSlot, cause);
    VnNotification notification{};
    notification.type = (fadeMs > 0) ? VN_NOTIFY_VOICE_STOPPED_BY_FADE
                                   : VN_NOTIFY_VOICE_ENDED;
    notification.voiceHandle = publicHandle;
    engine.logicNotifications.Push(notification);
}

bool IsParkedRenderHandle(const harken::Engine& engine,
                          VnVoiceHandle renderHandle) {
    return std::any_of(
        engine.parkRecords.begin(), engine.parkRecords.end(),
        [renderHandle](const harken::ParkRecord& rec) {
            return rec.active && rec.parkedRenderHandle == renderHandle;
        });
}

void CancelPreparedParkReturn(harken::Engine& engine,
                              harken::ParkRecord& rec) {
    CancelPreparedVoiceSends(engine, rec.preparedSends);
    for (std::uint32_t i = 0; i < rec.returnEffectCount; ++i) {
        engine.effectParamTargets.CancelPreparedInstalledEffectSeed(
            &rec.returnSeedTokens[i]);
        engine.effectBank.Recycle(rec.returnEffectRefs[i]);
        rec.returnEffectRefs[i] = harken::EffectInstanceRef{};
    }
    rec.returnEffectCount = 0;
    rec.returnPreparedRenderHandle = 0;
    rec.returnEffectsPrepared = false;
}

void FinalizeParkedVoice(harken::Engine& engine, std::uint32_t ledgerSlot,
                         VnVoiceHandle publicHandle,
                         std::uint32_t fadeMs, const harken::MonitorControlCause& cause = {}) {
    harken::ParkRecord& rec = engine.parkRecords[ledgerSlot];
    engine.meterProbes.NoteVoiceTerminal(
        engine, publicHandle, rec.parkedRenderHandle);
    engine.voiceManager.ReleaseClaim(publicHandle);
    CancelPreparedParkReturn(engine, rec);
    if (rec.heldPcmRef && rec.facts.view.useCount != nullptr) {
        rec.facts.view.useCount->fetch_sub(1, std::memory_order_release);
    }
    if (rec.heldStreamRef) {
        engine.streams.ReleasePendingRef(rec.facts.streamFileIndex);
        rec.heldStreamRef = false;
    }
    if (rec.streamParkToken.IsValid()) {
        engine.voices.ReleaseParkOwnedToken(rec.streamParkToken);
        rec.streamParkToken = {};
    }
    if (rec.instanceReservedTargets > 0) {
        engine.propertyPublisher.ShrinkWorstCase(rec.instanceReservedTargets);
    }
    // Release the held effect-parameter binding reservation: the parked voice's
    // apply-instances kept their pool slots (keyed by the stale render handle),
    // so a park-end that never returns reclaims them here. The store records
    // were already cleared at park.
    engine.bindings.RemoveVoiceEffectInstances(rec.parkedRenderHandle);
    engine.bindings.CancelReservedVoiceEffectInstances(publicHandle);
    rec.preparedBindings.clear();
    rec.streamResumeFrame = 0;
    rec.active = false;
    engine.ledger.EndParked(ledgerSlot, cause);
    VnNotification notification{};
    notification.type = (fadeMs > 0) ? VN_NOTIFY_VOICE_STOPPED_BY_FADE
                                   : VN_NOTIFY_VOICE_ENDED;
    notification.voiceHandle = publicHandle;
    engine.logicNotifications.Push(notification);
}

bool ApplyStreamParkOutcome(harken::Engine& engine,
                            const harken::StreamParkOutcome& outcome,
                            bool cancelled) {
    const auto releaseUnadoptedToken = [&]() {
        if (outcome.token.IsValid())
            engine.voices.ReleaseParkOwnedToken(outcome.token);
    };
    if (cancelled) {
        releaseUnadoptedToken();
        return false;
    }
    const harken::VoiceLedger::Resolved resolved =
        engine.ledger.Classify(outcome.publicHandle);
    if (resolved.kind != harken::VoiceLedger::HandleKind::Parked ||
        !engine.parkRecords.IsConstructed(resolved.ledgerSlot)) {
        releaseUnadoptedToken();
        return false;
    }
    harken::ParkRecord& rec =
        engine.parkRecords[resolved.ledgerSlot];
    if (!rec.active ||
        rec.state != harken::ParkRecord::State::StreamAckPending ||
        rec.parkedRenderHandle != outcome.renderHandle ||
        rec.streamParkRequestSequence != outcome.requestSequence) {
        releaseUnadoptedToken();
        return false;
    }
    if (outcome.disposition ==
        harken::StreamParkDisposition::ResumeReady) {
        rec.streamResumeFrame = outcome.sourceFrame;
        rec.loopsRemaining = outcome.loopsRemaining;
        rec.streamParkToken = outcome.token;
        rec.state = harken::ParkRecord::State::StreamResumeReady;
        rec.lastAdvanceFrame = engine.serviceFrameClock;
        VnNotification parked{};
        parked.type = VN_NOTIFY_VOICE_PARKED;
        parked.voiceHandle = outcome.publicHandle;
        engine.logicNotifications.Push(parked);
        return true;
    }
    FinalizeParkedVoice(engine, resolved.ledgerSlot,
                        outcome.publicHandle, 0);
    releaseUnadoptedToken();
    return false;
}

// Ends a parked voice (a stop reaching it). A published audio outcome wins
// and is applied first; otherwise the exact Reserved request transitions to
// its cancellation tombstone before logic ownership is released.
void EndParkedVoice(harken::Engine& engine, std::uint32_t ledgerSlot,
                    VnVoiceHandle publicHandle, std::uint32_t fadeMs,
                    const harken::MonitorControlCause& cause = {}) {
    harken::ParkRecord& rec = engine.parkRecords[ledgerSlot];
    if (rec.state == harken::ParkRecord::State::StreamAckPending) {
        const harken::StreamParkCancelResult cancel =
            engine.voices.CancelStreamPark(
                rec.parkedRenderHandle, publicHandle,
                rec.streamParkRequestSequence);
        if (cancel == harken::StreamParkCancelResult::Published) {
            harken::StreamParkOutcome outcome;
            bool cancelled = false;
            if (engine.voices.ConsumeStreamParkOutcomeExact(
                    rec.parkedRenderHandle, publicHandle,
                    rec.streamParkRequestSequence, &outcome,
                    &cancelled)) {
                if (!ApplyStreamParkOutcome(engine, outcome,
                                            cancelled)) {
                    return;
                }
            }
        }
    }
    FinalizeParkedVoice(engine, ledgerSlot, publicHandle, fadeMs, cause);
}

void DrainStreamParkMailboxes(harken::Engine& engine) {
    if (!engine.voices.HasPendingStreamParkMailboxes()) return;
    for (std::uint32_t slot = 0; slot < engine.voices.ConstructedSlotCount(); ++slot) {
        harken::StreamParkOutcome outcome;
        bool cancelled = false;
        if (!engine.voices.ConsumeStreamParkOutcome(
                slot, &outcome, &cancelled)) {
            continue;
        }
        (void)ApplyStreamParkOutcome(engine, outcome, cancelled);
    }
}

// Retains immutable authored Play facts for PCM audibility return and M9 stream
// pressure waiting. Written at every start, including a return; an active
// remaining-loop count never replaces the authored count. Logic thread only.
void RecordPlayFacts(harken::Engine& engine, VnVoiceHandle renderHandle,
                     VnSoundId originPlayable, VnSoundId leaf, bool isStream,
                     const harken::PCMView& view,
                     const harken::StreamManager::StreamFacts& streamFacts,
                     std::uint32_t busIndex, std::uint64_t loopStart,
                     std::uint64_t loopEnd, std::uint32_t loopCount,
                     float baseVolumeDb, double basePitchRatio,
                     harken::ResampleProfile resampleProfile,
                     std::uint32_t priority,
                      const std::shared_ptr<const std::vector<VnBindingId>>& recipeBindingStorage,
                      std::uint32_t recipeBindingCount,
                      const harken::VoiceTonePreset* tonePreset,
                      float outputBusVolumeDb = 0.0f) {
    const std::uint32_t renderSlot =
        static_cast<std::uint32_t>(renderHandle);
    if (renderHandle == 0 || renderSlot >= engine.voicePlayFacts.size()) {
        return;
    }
    harken::VoicePlayFacts& facts = engine.voicePlayFacts[renderSlot];
    facts = harken::VoicePlayFacts{};
    facts.valid = true;
    facts.renderHandle = renderHandle;
    facts.originPlayable = originPlayable;
    facts.leaf = leaf;
    facts.isStream = isStream;
    facts.busIndex = busIndex;
    facts.busGeneration = engine.buses.GenerationAt(busIndex);
    facts.loopStartFrame = loopStart;
    facts.loopEndFrame = loopEnd;
    facts.loopCount = loopCount;
    facts.baseVolumeDb = baseVolumeDb;
    facts.outputBusVolumeDb = outputBusVolumeDb;
    facts.basePitchRatio = basePitchRatio;
    facts.resampleProfile = resampleProfile;
    facts.priority = priority;
    facts.hasTonePreset = tonePreset != nullptr;
    if (tonePreset != nullptr) {
        facts.tonePreset = *tonePreset;
    }
    facts.recipeBindingCount = recipeBindingCount;
    facts.recipeBindingStorage = recipeBindingStorage;
    facts.recipeBindingIds = recipeBindingStorage ? std::span<const VnBindingId>(*recipeBindingStorage) : std::span<const VnBindingId>{};
    if (isStream) {
        facts.streamFileIndex = streamFacts.fileIndex;
        facts.sourceSampleRate = streamFacts.sampleRate;
        facts.sourceFrameCount = streamFacts.frameCount;
    } else {
        facts.view = view;
        facts.sourceSampleRate = view.sampleRate;
        facts.sourceFrameCount = view.frames;
    }
}

// Commits a VoiceManager DirectVirtual decision for a deferred PCM start
// instead of compiling a render Play. The caller owns all capacity and
// audibility selection.
// The render slot it would have taken stays free. The ledger entry
// transitions PendingStart -> Parked (public handle preserved), a ParkRecord is
// built from the staged values (so a later return reconstructs the voice at its
// virtual offset), and only VN_NOTIFY_VOICE_PARKED is emitted; the play was
// already counted as a start when the raw-Voice seam accepted it. The caller
// has already gated on a resident PCM source. Logic thread only.
enum class DirectParkPendingResult : std::uint8_t {
    Parked,
    Retry,
    CompletionGuarded,
};

DirectParkPendingResult CommitDirectParkPending(
    harken::Engine& engine, std::uint32_t ledgerSlot,
    const harken::VariableReadCutReader* reader = nullptr) {
    harken::PendingStartRecord& rec = engine.pendingStarts[ledgerSlot];
    if (GuardCompletionMutation(engine, rec.publicHandle) != VN_OK) {
        return DirectParkPendingResult::CompletionGuarded;
    }
    // Sample all source facts together. A dead emitter preserves this record's
    // last sample, including orientation and distance scale.
    const VnEmitterHandle em =
        engine.emitters.IsLive(rec.emitterHandle) ? rec.emitterHandle : 0u;
    (void)engine.emitters.Pose(em, &rec.source);
    const VnAttenuationId attenId = rec.hasAttenuation ? rec.attenuationId : VnAttenuationId{};
    const float distanceScale =
        rec.hasDistanceScale ? rec.distanceScale : 1.0f;

    // Would-be metric in the combine model's additive-dB volume domain: play
    // base + staged API-direct volume + distance attenuation, plus the
    // pinned binding instances' live volume term (pending-start logical
    // voices hold live instances, section 5.7 — their contribution is
    // evaluated at the current definition revisions and current scoped
    // values, exactly as a parked voice's would be). The pinned pitch
    // term seeds the virtual advance rate below.
    double pinnedVolumeDb = 0.0;
    double pinnedPitchCents = 0.0;
    for (std::uint32_t i = 0; i < rec.pinnedBindingCount; ++i) {
        const harken::BindingTable::Definition* def =
            engine.bindings.Find(rec.pinnedBindings[i].bindingId);
        if (def == nullptr || def->scopeKind != harken::kTargetScopeVoice) {
            continue;
        }
        float input = 0.0f;
        bool hasInput = false;
        if (reader != nullptr && def->sourceKind == harken::BindingSourceKind::Variable) {
            const auto status = reader->Read(def->variableId, &input);
            if (status == harken::VariableReadCutValueStatus::Failed) return DirectParkPendingResult::Retry;
            hasInput = status == harken::VariableReadCutValueStatus::Value;
        } else {
            hasInput = engine.params.ScopedVariableValue(&engine.emitters, em, def->variableId, &input);
        }
        if (!hasInput) {
            continue;
        }
        const float contribution = def->Evaluate(input);
        if (def->targetId == harken::kTargetVoiceVolume) {
            pinnedVolumeDb = harken::AddFiniteContributions(pinnedVolumeDb, contribution);
        } else if (def->targetId == harken::kTargetVoicePitch) {
            pinnedPitchCents += static_cast<double>(contribution);
        }
    }
    double attenDb = 0.0;
    if (rec.spatialized && attenId != VnObjectId{}) {
        attenDb = static_cast<double>(
            engine.spatial.AttenuationVolumeDb(
                engine.emitters, attenId, rec.source.posX, rec.source.posY, rec.source.posZ,
                distanceScale, rec.attenuationGeneration,
                rec.source.emitterDistanceScale));
    }
    // Below threshold: park directly. Build the play facts locally — there is no
    // render slot to key RecordPlayFacts on.
    harken::VoicePlayFacts facts{};
    facts.valid = true;
    facts.originPlayable = rec.originPlayable;
    facts.leaf = rec.soundId; // the resolved leaf staged at admission
    facts.isStream = false;
    facts.view = rec.view;
    facts.busIndex = rec.busIndex;
    facts.busGeneration = rec.busGeneration;
    facts.loopStartFrame = rec.loopStartFrame;
    facts.loopEndFrame = rec.loopEndFrame;
    facts.loopCount = rec.loopCount;
    facts.baseVolumeDb = rec.baseVolumeDb;
    facts.outputBusVolumeDb = rec.outputBusVolumeDb;
    facts.basePitchRatio = rec.ratio;
    facts.resampleProfile = rec.resampleProfile;
    facts.sourceSampleRate = rec.view.sampleRate;
    facts.sourceFrameCount = rec.view.frames;
    facts.priority = rec.priority;
    facts.hasTonePreset = rec.hasTonePreset;
    facts.tonePreset = rec.tonePreset;
    facts.recipeBindingStorage = rec.recipeBindingStorage;
    facts.recipeBindingIds = rec.recipeBindingIds;
    facts.recipeBindingCount = rec.recipeBindingCount;

    harken::ParkRecord& prec = engine.parkRecords[ledgerSlot];
    prec = harken::ParkRecord{};
    std::size_t capturedEffectCount = 0;
    for (const harken::PendingStartRecord::StagedEffect& staged : rec.effects) {
        capturedEffectCount += staged.set ? 1u : 0u;
    }
    try {
        harken::detail::CheckedGrow(
            prec.bindingInstances, rec.pinnedBindingCount,
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        prec.bindingInstances.reserve(rec.pinnedBindingCount);
        harken::detail::CheckedGrow(
            prec.apiDirect, 8,
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        prec.apiDirect.reserve(8);
        harken::detail::CheckedGrow(
            prec.effects, capturedEffectCount,
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        prec.effects.reserve(capturedEffectCount);
    } catch (const std::bad_alloc& failure) {
        harken::detail::RecordLogicAllocFailure(failure,
            harken::detail::LogicAllocSite::ParkCaptureStorage, rec.publicHandle);
        harken::LogRecord record{};
        record.level = VN_LOG_ERROR;
        record.code = harken::kLogCodeLogicAllocFailure;
        record.arg0 = static_cast<std::uint64_t>(
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        record.arg1 = rec.publicHandle;
        engine.logicLogRing.Push(record);
        return DirectParkPendingResult::Retry;
    }

    CancelPendingEffectSeeds(engine, rec);
    engine.voiceManager.ReleaseClaim(rec.publicHandle);
    engine.ledger.ParkPending(ledgerSlot);
    prec.active = true;
    prec.facts = facts;
    prec.recipeBindingStorage = facts.recipeBindingStorage;
    prec.recipeBindingIds = facts.recipeBindingIds;
    prec.recipeBindingCount = facts.recipeBindingCount;
    prec.streamResumeFrame = 0;
    prec.virtualCursor = 0.0; // a fresh play starts at source frame 0
    prec.lastAdvanceFrame = engine.serviceFrameClock;
    // Non-instance pitch cents from the staged state (base + staged
    // API-direct); the pinned instances' live pitch term is kept apart
    // and re-evaluated each tick, and the wire-clamped sum is the
    // virtual advance rate exactly as the render path would produce it.
    prec.resolvedPitchCents =
        harken::RatioToCents(rec.ratio) +
        (rec.hasPitch ? harken::RatioToCents(rec.pitchRatio) : 0.0);
    prec.instancePitchCents = pinnedPitchCents;
    prec.resolvedPitchRatio =
        WireRatioFromCents(prec.resolvedPitchCents + pinnedPitchCents);
    prec.loopsRemaining = facts.loopCount;
    prec.frozenNonSpatialDb = harken::AddFiniteContributions(
        rec.baseVolumeDb, rec.hasVolume ? rec.volumeDb : 0.0f);
    prec.instanceVolumeDb = pinnedVolumeDb;
    // The pinned identities become the parked voice's live instances
    // (sections 5.6/5.7): identities, never curve copies — a Replace
    // while parked is live at the next re-evaluation and on return. The
    // acceptance-reserved capacity transfers to the park hold with them
    // (the logical voice lives on; rec.Reset() below clears the pending
    // record without releasing).
    prec.bindingInstances.reserve(rec.pinnedBindingCount);
    for (std::uint32_t i = 0; i < rec.pinnedBindingCount; ++i) {
        harken::ParamSystem::InstanceState inst;
        inst.definitionId = rec.pinnedBindings[i].bindingId;
        inst.attachmentObjectId = rec.pinnedBindings[i].attachmentObjectId;
        inst.viaApply = false;
        prec.bindingInstances.push_back(inst);
    }
    prec.instanceReservedTargets = rec.pinnedReservedTargets;
    prec.preparedBindings = std::move(rec.preparedBindings);
    prec.spatial.spatialized = rec.spatialized;
    prec.spatial.posX = rec.source.posX;
    prec.spatial.posY = rec.source.posY;
    prec.spatial.posZ = rec.source.posZ;
    prec.spatial.fwdX = rec.source.fwdX;
    prec.spatial.fwdY = rec.source.fwdY;
    prec.spatial.fwdZ = rec.source.fwdZ;
    prec.spatial.distanceScale = distanceScale;
    prec.spatial.emitterDistanceScale = rec.source.emitterDistanceScale;
    prec.spatial.spatializationMix =
        rec.hasSpatializationMix ? rec.spatializationMix : 1.0f;
    prec.spatial.attenuationId = attenId;
    prec.spatial.attenuationGeneration = rec.attenuationGeneration;
    prec.stateEmitter = em;
    prec.spatial.emitterHandle = engine.emitters.Context(em).spatialEmitter;
    // Staged API-direct values, captured in each target's combine domain so the
    // return path can re-apply them.
    if (rec.hasVolume) {
        harken::ParamSystem::ApiDirectState a;
        a.targetId = harken::kTargetVoiceVolume;
        a.value = rec.volumeDb;
        prec.apiDirect.push_back(a);
    }
    if (rec.hasPitch) {
        harken::ParamSystem::ApiDirectState a;
        a.targetId = harken::kTargetVoicePitch;
        a.value = static_cast<float>(harken::RatioToCents(rec.pitchRatio));
        prec.apiDirect.push_back(a);
    }
    if (rec.hasPan) {
        harken::ParamSystem::ApiDirectState a;
        a.targetId = harken::kTargetVoicePan;
        a.value = rec.pan;
        prec.apiDirect.push_back(a);
    }
    if (rec.hasWidth) {
        harken::ParamSystem::ApiDirectState a;
        a.targetId = harken::kTargetVoiceWidth;
        a.value = rec.width;
        prec.apiDirect.push_back(a);
    }
    if (rec.hasLowpass) {
        harken::ParamSystem::ApiDirectState cutoff;
        cutoff.targetId = harken::kTargetVoiceLowpassCutoff;
        cutoff.value = rec.lowpassCutoffHz;
        prec.apiDirect.push_back(cutoff);
        harken::ParamSystem::ApiDirectState q;
        q.targetId = harken::kTargetVoiceLowpassQ;
        q.value = rec.lowpassQ;
        prec.apiDirect.push_back(q);
    }
    if (rec.hasHighpass) {
        harken::ParamSystem::ApiDirectState cutoff;
        cutoff.targetId = harken::kTargetVoiceHighpassCutoff;
        cutoff.value = rec.highpassCutoffHz;
        prec.apiDirect.push_back(cutoff);
        harken::ParamSystem::ApiDirectState q;
        q.targetId = harken::kTargetVoiceHighpassQ;
        q.value = rec.highpassQ;
        prec.apiDirect.push_back(q);
    }
    // Transfer the pending PCM pin to the park record: exactly one use-count
    // reference stays held (released at the parked voice's return or end), so the
    // source cannot be unregistered while parked. rec.Reset() below clears the
    // pending flag without releasing — the reference is now the park's.
    prec.heldPcmRef = rec.heldPcmRef;
    // Carry the staged effect configuration into the park record (return
    // reconstructs it with fresh instances), then recycle the staged pool
    // instances — they never rendered. This matches the live-park path, which
    // likewise re-stages effect config on return.
    for (std::uint32_t fx = 0; fx < rec.effects.size(); ++fx) {
        const harken::PendingStartRecord::StagedEffect& staged = rec.effects[fx];
        // Per-slot bypass persists independent of an installed effect (staged in
        // its own array, so a staged clear did not drop it).
        if (fx < prec.effectBypass.size() && fx < rec.effectBypass.size()) {
            prec.effectBypass[fx] = rec.effectBypass[fx];
        }
        if (!staged.set) {
            continue;
        }
        harken::CapturedEffect cap;
        cap.slot = fx;
        cap.type = staged.type;
        cap.params = staged.params;
        cap.identity = staged.identity;
        prec.effects.push_back(cap);
        if (staged.ownsInstance) {
            engine.effectBank.Recycle(
                harken::EffectInstanceRef{
                    staged.type, staged.poolIndex, staged.poolGeneration});
        }
    }
    // Carry the staged voice sends into the park record so the return re-issues
    // them (a directly-parked voice never rendered, so nothing was ever sent).
    prec.voiceSends = rec.voiceSends;

    const VnVoiceHandle publicHandle = rec.publicHandle;
    VnNotification ev{};
    ev.type = VN_NOTIFY_VOICE_PARKED;
    ev.voiceHandle = publicHandle;
    engine.logicNotifications.Push(ev);
    ++engine.voiceParkedCount;
    const std::uint64_t parked = engine.ledger.ParkedCount();
    if (parked > engine.parkedHighWater) {
        engine.parkedHighWater = parked;
    }
#if HARKEN_ENGINE_DEV
    {
        harken::MonitorLifecycleFacts facts{};
        facts.volumeDb = harken::NarrowResolvedValue(
            harken::AddFiniteContributions(prec.frozenNonSpatialDb, prec.instanceVolumeDb));
        facts.volumeKnown = true;
        facts.notifyType = VN_NOTIFY_VOICE_PARKED;
        engine.ledger.ObserveVoice(harken::MonitorLifecyclePhase::VoicePark,
                                   ledgerSlot, VN_ACTION_TERMINAL_NONE, facts);
    }
#endif
    rec.Reset();
    return DirectParkPendingResult::Parked;
}

bool FindUnclaimedFreeRender(
    harken::Engine& engine, harken::VoiceManager::FreeRender* out);
bool FindRenderForClaimant(
    harken::Engine& engine, VnVoiceHandle publicHandle,
    harken::VoiceManager::FreeRender* out);

std::uint32_t PendingStartCommandDemand(harken::Engine& engine,
                                        const harken::PendingStartRecord& rec) {
    std::uint32_t needed = 1;
    needed += rec.hasVolume ? 1u : 0u;
    needed += rec.hasPitch ? 1u : 0u;
    needed += rec.hasPosition ? 1u : 0u;
    needed += rec.hasSpatializationMix ? 1u : 0u;
    needed += rec.hasPan ? 1u : 0u;
    needed += rec.hasWidth ? 1u : 0u;
    needed += rec.hasLowpass ? 1u : 0u;
    needed += rec.hasHighpass ? 1u : 0u;
    for (const harken::PendingStartRecord::StagedEffect& staged : rec.effects) {
        needed += staged.set ? 1u : 0u;
    }
    for (bool bypassed : rec.effectBypass) {
        needed += bypassed ? 1u : 0u;
    }
    needed += UniquePinnedTargetCount(engine, rec.pinnedBindings.data(),
                                      rec.pinnedBindingCount);
    needed += UniqueRecipeTargetCount(
        engine, rec.recipeBindingIds.data(), rec.recipeBindingCount);
    needed += rec.hasTonePreset ? 4u : 0u;
    needed += SpatialStartCommandDemand(rec.spatialized, rec.hasAttenuation);
    return needed;
}

// What one attempt at landing a pending start achieved. The deferred pass
// ignores it — every non-terminal outcome simply retries at the next update —
// while the staged-install commit reports it to a caller that cannot retry
// mid-install and must know whether the start is now owned by the engine.
enum class PendingStartOutcome : std::uint8_t {
    NotDue,       // the onset gate has not passed; nothing was attempted
    BankBlocked,  // a Variable bank cut still owns a required dependency
    Started,      // the admitted command run was emitted; the voice is live
    StealArmed,   // a victim's stop is armed; the start lands once it releases
    Parked,       // admitted as a virtual voice
    Ended,        // the record terminated itself; its handle is now stale
    NoRender,     // no Render slot could be admitted
    NoStream,     // no stream slot could be claimed
    QueueFull,    // the command queue could not currently take the whole batch
    BatchTooLarge,// the batch exceeds a fixed queue or per-quantum capacity
    Unavailable,  // a slot observed free was taken before the claim landed
    CompletionGuarded, // a pinned completion owner forbids this onset mutation
    DeviceError,  // a logic-side store refused the prepared state
    InvalidInput, // initial volume cannot convert; the start is refused
    UnknownProfile, // a captured attenuation identity no longer resolves
};

struct NativeReadCutPreparation {
    harken::Engine* engine;
    harken::LogicCommitCoordinator::PreparedIssue issue;
    harken::VariableReadCutRef cut{};
    harken::HeldCurrentSliceToken calendar;
    harken::VariableNativeStartIdentity identity{};
    harken::VariableReadCutReader reader{};
    std::uint64_t frame = 0;
    bool committed = false;

    ~NativeReadCutPreparation() {
        if (committed || !cut.Valid()) return;
        if (identity.cut.Valid())
            (void)engine->variables.CancelPreparedNativeReadCut(identity);
        if (calendar.IsHeld())
            (void)engine->variables.CancelNativeReadCutCalendar(cut, &calendar);
        const bool released = engine->variables.ReleaseReadCut(cut);
        assert(released);
        (void)released;
    }

    bool Capture(VnEmitterHandle emitter) {
        if (engine->logicCommits.PrepareIssue(&issue) !=
                harken::LogicCommitCoordinator::IssueStatus::Issued) return false;
        frame = engine->variables.EarliestReadCutFrame(*engine);
        if (!engine->variables.CaptureReadCut(emitter, frame, issue.Sequence(), 0, &cut)) return false;
        reader = engine->variables.ReadCutReader(cut);
        return true;
    }

    bool ReadBinding(VnBindingId id) {
        const auto* def = engine->bindings.Find(id);
        if (def == nullptr || def->sourceKind != harken::BindingSourceKind::Variable) return true;
        float input = 0;
        return reader.Read(def->variableId, &input) != harken::VariableReadCutValueStatus::Failed;
    }

    bool CapturePending(const harken::PendingStartRecord& rec) {
        bool needed = false;
        const auto isVariable = [&](VnBindingId id) {
            const auto* def = engine->bindings.Find(id);
            return def != nullptr && def->sourceKind == harken::BindingSourceKind::Variable;
        };
        for (std::uint32_t i = 0; i < rec.pinnedBindingCount; ++i)
            needed = needed || isVariable(rec.pinnedBindings[i].bindingId);
        for (std::uint32_t i = 0; i < rec.recipeBindingCount; ++i)
            needed = needed || isVariable(rec.recipeBindingIds[i]);
        if (!needed) return true;
        if (!Capture(engine->emitters.IsLive(rec.emitterHandle) ? rec.emitterHandle : 0u)) return false;
        for (std::uint32_t i = 0; i < rec.pinnedBindingCount; ++i)
            if (!ReadBinding(rec.pinnedBindings[i].bindingId)) return false;
        for (std::uint32_t i = 0; i < rec.recipeBindingCount; ++i)
            if (!ReadBinding(rec.recipeBindingIds[i])) return false;
        return true;
    }

    const harken::VariableReadCutReader* Reader() const noexcept {
        return cut.Valid() ? &reader : nullptr;
    }

    bool PrepareSources() {
        return !cut.Valid() || !engine->variables.ReadCutHasSources(cut) ||
            (engine->variables.ReserveNativeReadCutCalendar(cut, frame, &calendar) &&
             engine->variables.PrepareReadCutSources(*engine, cut));
    }

    bool BindVoice(VnVoiceHandle render) {
        return !cut.Valid() ||
            (engine->variables.PublishReadCut(cut, frame) != harken::VariableReadCutStatus::Failed &&
             engine->variables.PrepareNativeReadCut(cut, render, frame, &identity) &&
             engine->voices.BindPreparedNativeReadCut(render, identity));
    }

    void Commit() {
        if (!cut.Valid()) return;
        const bool receiptCommitted = engine->variables.CommitNativeReadCut(identity);
        assert(receiptCommitted);
        (void)receiptCommitted;
        engine->logicCommits.ConsumePreparedIssue(std::move(issue));
        committed = true;
    }

    void ReleaseCalendar() {
        if (!calendar.IsHeld()) return;
        const bool released = engine->timelinePool.ReleaseHeldCurrentSlice(&calendar);
        assert(released);
        (void)released;
    }
};

bool TryPendingStartVoiceDb(harken::Engine& engine,
                          const harken::PendingStartRecord& rec,
                          float* result,
                          const harken::VariableReadCutReader* reader = nullptr,
                          const float* directOverride = nullptr) {
    double voiceDb = rec.baseVolumeDb;
    if (directOverride != nullptr) {
        voiceDb = harken::AddFiniteContributions(voiceDb, *directOverride);
    } else if (rec.hasVolume) {
        voiceDb = harken::AddFiniteContributions(voiceDb, rec.volumeDb);
    }
    double bindingsDb = 0.0;
    const VnEmitterHandle emitter =
        engine.emitters.IsLive(rec.emitterHandle) ? rec.emitterHandle : 0u;
    for (std::uint32_t i = 0; i < rec.pinnedBindingCount; ++i) {
        float contribution = 0;
        if (!TryVoiceVolumeBindingContribution(
                engine, emitter, rec.pinnedBindings[i].bindingId, &contribution, reader)) return false;
        bindingsDb = harken::AddFiniteContributions(bindingsDb, contribution);
    }
    for (std::uint32_t i = 0; i < rec.recipeBindingCount; ++i) {
        float contribution = 0;
        if (!TryVoiceVolumeBindingContribution(
                engine, emitter, rec.recipeBindingIds[i], &contribution, reader)) return false;
        bindingsDb = harken::AddFiniteContributions(bindingsDb, contribution);
    }
    *result = harken::NarrowResolvedValue(
        harken::AddFiniteContributions(voiceDb, bindingsDb));
    return true;
}

// Issues a pending voice's compiled play now that a render slot is free, then
// replays every per-voice value and effect the caller staged while the voice
// was pending, so the voice behaves as if it had started when the raw-Voice
// seam returned.
// The caller has already verified a free slot exists and admitted the complete
// command batch. The logic thread is the only producer and fills fixed scratch
// through one writer; a single head release publishes the complete run, and the
// audio drain waits until its per-quantum budget can apply all records. Logic
// thread only.
PendingStartOutcome StartDeferredVoice(
    harken::Engine& engine, std::uint32_t ledgerSlot,
    const harken::VoiceManager::FreeRender& target,
    std::uint32_t admittedCommandCount,
    NativeReadCutPreparation& variableCut) {
    harken::PendingStartRecord& rec = engine.pendingStarts[ledgerSlot];
    const VnVoiceHandle expectedRender =
        (static_cast<VnVoiceHandle>(target.generation) << 32u) |
        target.slot;
    if (!rec.effectSeedsPrepared ||
        rec.preparedSeedRenderHandle != expectedRender) {
        return PendingStartOutcome::Unavailable;
    }
    const VnEmitterHandle startEmitter =
        engine.emitters.IsLive(rec.emitterHandle) ? rec.emitterHandle : 0u;
    (void)engine.emitters.Pose(startEmitter, &rec.source);
    const auto* initialReader = variableCut.Reader();
    float voiceDb = 0;
    if (!TryPendingStartVoiceDb(engine, rec, &voiceDb, initialReader)) return PendingStartOutcome::BankBlocked;
    if (!VolumeStagesConvertible(voiceDb, rec.outputBusVolumeDb)) {
        return PendingStartOutcome::InvalidInput;
    }
    if (!variableCut.PrepareSources()) return PendingStartOutcome::BankBlocked;
    VnVoiceHandle render = 0;
    struct PendingVoicePreparationGuard {
        harken::Engine& engine;
        harken::PendingStartRecord& rec;
        VnVoiceHandle& render;
        bool pinnedTransferred = false;
        bool recipeAttempted = false;
        bool armed = true;
        ~PendingVoicePreparationGuard() {
            if (!armed || render == 0) return;
            engine.bindings.RemoveVoiceEffectInstances(render);
            if (recipeAttempted && rec.recipeBindingCount != 0) {
                engine.bindings.CancelReservedVoiceEffectInstances(rec.publicHandle);
                const auto reserved = engine.bindings.ReserveVoiceEffectInstances(
                    rec.publicHandle, rec.recipeBindingIds.data(), rec.recipeBindingCount, &engine.logicLogRing);
                assert(reserved == VN_OK);
                (void)reserved;
            }
            ReleaseTimelineVoiceBindings(engine, render, false);
            if (pinnedTransferred && rec.pinnedReservedTargets != 0) {
                const bool restored = engine.propertyPublisher.TryGrowWorstCase(rec.pinnedReservedTargets, &engine.logicLogRing);
                assert(restored);
                (void)restored;
            }
            engine.spatial.NoteVoiceEnded(render);
            engine.effectParamTargets.ClearObject(harken::EffectParamTargetStore::Scope::Voice,
                render, static_cast<std::uint32_t>(render >> 32));
            CancelPendingEffectSeeds(engine, rec);
            const auto slot = static_cast<std::uint32_t>(render);
            if (slot < engine.effectSlotTypes.size()) {
                engine.effectSlotTypes[slot].fill(harken::kEffectTypeNone);
                engine.voiceEffectInstanceRefs[slot].fill(harken::EffectInstanceRef{});
            }
            if (slot < engine.effectSlotConfig.size())
                engine.effectSlotConfig[slot].fill(harken::Engine::VoiceEffectSlotConfig{});
            ResetVoiceSendMirror(engine, slot);
            const bool cancelled = engine.voices.CancelPreparedVoice(render);
            assert(cancelled);
            (void)cancelled;
        }
    } preparationGuard{engine, rec, render};

    if (rec.isStream) {
        // Resolve by the pinned file index, not the id: a logical voice
        // admitted before a hot reload starts on the generation it was
        // admitted against, even if the id was replaced while it waited
        // (the pending ref keeps that file open as a retiring generation).
        harken::StreamManager::StreamFacts facts;
        if (!engine.streams.FactsForFileIndex(rec.streamFileIndex, &facts)) {
            // Defensive: the pending ref pins the file open, so it cannot
            // vanish while pending and this is not expected. Handle it
            // anyway — recycle staged effects, release the pin, and end the
            // entry with a logic-side ENDED so the handle goes stale
            // cleanly.
            for (const harken::PendingStartRecord::StagedEffect& staged :
                 rec.effects) {
                if (staged.set && staged.ownsInstance) {
                    engine.effectBank.Recycle(harken::EffectInstanceRef{
                        staged.type, staged.poolIndex, staged.poolGeneration});
                }
            }
            if (rec.heldStreamRef) {
                engine.streams.ReleasePendingRef(rec.streamFileIndex);
            }
            if (rec.heldStreamReservation) {
                --engine.pendingStreamReservations;
            }
            if (rec.pinnedReservedTargets > 0) {
                engine.propertyPublisher.ShrinkWorstCase(
                    rec.pinnedReservedTargets);
            }
            VnNotification ended{};
            ended.type = VN_NOTIFY_VOICE_ENDED;
            ended.voiceHandle = rec.publicHandle;
            engine.logicNotifications.Push(ended);
            engine.bindings.CancelReservedVoiceEffectInstances(
                rec.publicHandle);
            CancelPendingEffectSeeds(engine, rec);
            engine.voiceManager.ReleaseClaim(rec.publicHandle);
            rec.Reset();
            engine.ledger.CancelPending(ledgerSlot);
            return PendingStartOutcome::Ended;
        }
        std::uint32_t streamSlot = 0;
        if (!engine.streams.PeekPreparedFreeSlot(facts.channelCount, &streamSlot)) {
            return PendingStartOutcome::NoStream;
        }
        const std::uint64_t prebufferFrames64 =
            (static_cast<std::uint64_t>(engine.config.prebufferMs) *
                 facts.sampleRate +
             999) /
            1000;
        const std::uint32_t prebufferFrames =
            static_cast<std::uint32_t>(std::min<std::uint64_t>(
                prebufferFrames64, engine.streams.RingFrames()));
        const VnResult played = engine.voices.PlayStream(
            engine.streams.RingOf(streamSlot), facts.channelCount,
            facts.sampleRate, prebufferFrames, rec.baseVolumeDb, rec.ratio,
            rec.busIndex, rec.spatialized, rec.source.posX, rec.source.posY, rec.source.posZ,
            harken::ResolvePanGains(engine.config.mixChannelLayout, 0.0f),
            /*activationStartFrame=*/0, facts.frameCount,
            rec.loopStartFrame, rec.loopEndFrame, rec.loopCount,
            rec.resampleProfile, &render, rec.busGeneration, target.slot,
            target.generation, nullptr, rec.outputBusVolumeDb, true);
        if (played != VN_OK) {
            CancelPendingEffectSeeds(engine, rec);
            return PendingStartOutcome::Unavailable; // slot taken between checks
        }
        // A fresh deferred start begins at frame 0. M9 pressure waiting may
        // later resume that voice mid-source from an audio acknowledgement.
        std::uint64_t streamRingToken = 0;
        const VnResult activated = engine.streams.ActivateSlot(
            streamSlot, facts.fileIndex, /*startFrame=*/0,
            rec.loopStartFrame, rec.loopEndFrame, rec.loopCount,
            &streamRingToken);
        if (activated != VN_OK ||
            !engine.voices.BindStreamRingToken(
                render, engine.streams.RingOf(streamSlot),
                streamRingToken)) {
            CancelPendingEffectSeeds(engine, rec);
            return PendingStartOutcome::DeviceError;
        }
    } else {
        const VnResult played = engine.voices.Play(
            rec.view, rec.baseVolumeDb, rec.ratio, rec.busIndex,
            rec.spatialized, rec.source.posX, rec.source.posY, rec.source.posZ,
            harken::ResolvePanGains(engine.config.mixChannelLayout, 0.0f),
            rec.loopStartFrame, rec.loopEndFrame, rec.loopCount,
            rec.resampleProfile, &render, rec.busGeneration, target.slot,
            target.generation, true, rec.outputBusVolumeDb);
        if (played != VN_OK) {
            CancelPendingEffectSeeds(engine, rec);
            return PendingStartOutcome::Unavailable; // slot taken between checks
        }
    }

    (void)engine.voices.BindMonitorControl(render, engine.ledger.ArmMonitorControl(ledgerSlot, render));
    AdmittedCommandWriter commands(engine, admittedCommandCount,
                                   harken::PlayLedBatchKind::DeferredStart);
    harken::CommandRecord play{};
    play.opcode = harken::kOpcodePlay;
    play.payload.play.handle = render;
    play.payload.play.sourceIdentity = rec.publicHandle;
    (void)commands.Push(play);
    // If the staged emitter was destroyed while the start was pending, start
    // the voice detached (emitter 0): it keeps the staged spatial state and is
    // individually addressable, mirroring the destroy-detaches-live-voices
    // rule for a voice that had not yet claimed its slot.
    engine.params.OnVoiceStarted(render, rec.baseVolumeDb, rec.ratio,
                                 startEmitter);
    engine.voicePlayFacts[static_cast<std::uint32_t>(render)].outputBusVolumeDb =
        rec.outputBusVolumeDb;
    if (rec.hasTonePreset) {
        ApplyTonePresetAndPrime(engine, render, rec.tonePreset, commands);
    }
    engine.spatial.OnVoiceStarted(render, rec.spatialized, rec.source.posX, rec.source.posY,
                                  rec.source.posZ, engine.emitters.Context(startEmitter).spatialEmitter);
    engine.spatial.RestoreVoiceSource(render, rec.source);
    const std::uint32_t renderSlot = static_cast<std::uint32_t>(render);
    if (renderSlot < engine.effectSlotTypes.size()) {
        engine.effectSlotTypes[renderSlot].fill(harken::kEffectTypeNone);
        engine.voiceEffectInstanceRefs[renderSlot].fill(
            harken::EffectInstanceRef{});
    }
    if (renderSlot < engine.effectSlotConfig.size()) {
        engine.effectSlotConfig[renderSlot].fill(
            harken::Engine::VoiceEffectSlotConfig{});
    }
    // Release any prior voice's send mirror on this reused slot before the
    // staged sends repopulate it below.
    ResetVoiceSendMirror(engine, renderSlot);
    // Replay staged per-voice state through the same paths the live setters
    // use, so a deferred voice ends up identical to one set after a normal
    // start.
    if (rec.hasVolume) {
        const float resolvedDb = engine.params.SetApiDirect(
            render, harken::kTargetVoiceVolume, rec.volumeDb);
        harken::CommandRecord cmd{};
        cmd.opcode = harken::kOpcodeSetVoiceVolume;
        cmd.payload.setVoiceVolume.handle = render;
        cmd.payload.setVoiceVolume.volumeDb = resolvedDb;
        cmd.payload.setVoiceVolume.rampMs = 0;
        (void)commands.Push(cmd);
    }
    if (rec.hasPitch) {
        const float cents =
            static_cast<float>(harken::RatioToCents(rec.pitchRatio));
        const float resolvedCents = engine.params.SetApiDirect(
            render, harken::kTargetVoicePitch, cents);
        harken::CommandRecord cmd{};
        cmd.opcode = harken::kOpcodeSetVoicePitch;
        cmd.payload.setVoicePitch.handle = render;
        cmd.payload.setVoicePitch.ratio =
            WireRatioFromCents(static_cast<double>(resolvedCents));
        cmd.payload.setVoicePitch.rampMs = 0;
        (void)commands.Push(cmd);
    }
    if (rec.hasPosition) {
        harken::CommandRecord cmd{};
        cmd.opcode = harken::kOpcodeSetVoicePosition;
        cmd.payload.setVoicePosition.handle = render;
        cmd.payload.setVoicePosition.x = rec.setPosX;
        cmd.payload.setVoicePosition.y = rec.setPosY;
        cmd.payload.setVoicePosition.z = rec.setPosZ;
        (void)commands.Push(cmd);
    }
    if (rec.hasAttenuation) {
        if (engine.spatial.BindVoice(render, rec.attenuationId,
                                      rec.attenuationGeneration) != VN_OK) {
            return PendingStartOutcome::UnknownProfile;
        }
    }
    if (rec.hasDistanceScale) {
        engine.spatial.SetVoiceDistanceScale(render, rec.distanceScale);
    }
    if (rec.hasSpatializationMix) {
        engine.spatial.SetVoiceSpatializationMix(render,
                                                 rec.spatializationMix);
        harken::CommandRecord cmd{};
        cmd.opcode = harken::kOpcodeSetVoiceSpatialScalar;
        cmd.payload.setVoiceSpatialScalar.handle = render;
        cmd.payload.setVoiceSpatialScalar.value = rec.spatializationMix;
        cmd.payload.setVoiceSpatialScalar.kind =
            harken::kSpatialScalarKindSpatializationMix;
        (void)commands.Push(cmd);
    }
    if (rec.hasPan) {
        const float resolvedPan = engine.params.SetApiDirect(
            render, harken::kTargetVoicePan, rec.pan);
        const harken::ResolvedPanGains gains =
            harken::ResolvePanGains(engine.config.mixChannelLayout, resolvedPan);
        harken::CommandRecord cmd{};
        cmd.opcode = harken::kOpcodeSetVoicePan;
        cmd.payload.setVoicePan.handle = render;
        cmd.payload.setVoicePan.pan = gains.pan;
        cmd.payload.setVoicePan.pan2d = engine.params.ReduceWithSlot(
            render, harken::kTargetVoicePan, harken::kSlotAttenuation, 0.0f);
        cmd.payload.setVoicePan.gain0 = gains.gain0;
        cmd.payload.setVoicePan.gain1 = gains.gain1;
        cmd.payload.setVoicePan.channel0 = gains.channel0;
        cmd.payload.setVoicePan.channel1 = gains.channel1;
        (void)commands.Push(cmd);
    }
    if (rec.hasWidth) {
        const float resolvedWidth = engine.params.SetApiDirect(
            render, harken::kTargetVoiceWidth, rec.width);
        harken::CommandRecord cmd{};
        cmd.opcode = harken::kOpcodeSetVoiceSpatialScalar;
        cmd.payload.setVoiceSpatialScalar.handle = render;
        cmd.payload.setVoiceSpatialScalar.value = resolvedWidth;
        cmd.payload.setVoiceSpatialScalar.kind =
            harken::kSpatialScalarKindWidth;
        (void)commands.Push(cmd);
    }
    auto replayPendingFilter = [&](bool has, std::uint32_t cutoffTarget,
                                   std::uint32_t qTarget, float cutoff,
                                   float q) {
        if (!has) {
            return;
        }
        engine.params.SetApiDirect(render, cutoffTarget, cutoff);
        engine.params.SetApiDirect(render, qTarget, q);
        harken::ParamCommit commit;
        commit.handle = render;
        commit.targetId = cutoffTarget;
        commit.resolved = engine.params.ResolvedValue(render, cutoffTarget);
        commit.rampMs = 0;
        harken::CommandRecord cmd{};
        if (MakeParamCommand(engine, commit, &cmd)) {
            (void)commands.Push(cmd);
        }
    };
    replayPendingFilter(rec.hasLowpass, harken::kTargetVoiceLowpassCutoff,
                        harken::kTargetVoiceLowpassQ, rec.lowpassCutoffHz,
                        rec.lowpassQ);
    replayPendingFilter(rec.hasHighpass, harken::kTargetVoiceHighpassCutoff,
                        harken::kTargetVoiceHighpassQ, rec.highpassCutoffHz,
                        rec.highpassQ);
    // Apply per-slot bypass BEFORE installing effects: on the fresh render slot
    // each bypassed slot is still empty, so the command settles its mix directly
    // to the target (no ramp), and the effect install that follows keeps that
    // settled mix — a staged bypassed effect is dry from the first block, the
    // same as the live "bypass while empty, then install" path. Installing first
    // would arm a one-block wet->dry ramp.
    for (std::uint32_t slot = 0;
         slot < engine.config.fxSlotsPerVoice && slot < rec.effectBypass.size();
         ++slot) {
        if (!rec.effectBypass[slot]) {
            continue;
        }
        harken::CommandRecord cmd{};
        cmd.opcode = harken::kOpcodeSetVoiceEffectBypass;
        cmd.payload.setVoiceEffectBypass.handle = render;
        cmd.payload.setVoiceEffectBypass.slot = slot;
        cmd.payload.setVoiceEffectBypass.bypass = 1u;
        (void)commands.Push(cmd);
        if (renderSlot < engine.effectSlotConfig.size()) {
            engine.effectSlotConfig[renderSlot][slot].bypass = true;
        }
    }
    for (std::uint32_t slot = 0; slot < rec.effects.size(); ++slot) {
        harken::PendingStartRecord::StagedEffect& staged =
            rec.effects[slot];
        if (!staged.set) {
            continue;
        }
        assert(staged.ownsInstance);
        harken::CommandRecord cmd{};
        cmd.opcode = harken::kOpcodeSetVoiceEffect;
        cmd.payload.setVoiceEffect.handle = render;
        cmd.payload.setVoiceEffect.slot = slot;
        cmd.payload.setVoiceEffect.effectType = staged.type;
        cmd.payload.setVoiceEffect.poolIndex = staged.poolIndex;
        cmd.payload.setVoiceEffect.poolGeneration = staged.poolGeneration;
        (void)commands.Push(cmd);
        if (renderSlot < engine.effectSlotTypes.size()) {
            engine.effectSlotTypes[renderSlot][slot] = staged.type;
            engine.voiceEffectInstanceRefs[renderSlot][slot] = {
                staged.type, staged.poolIndex, staged.poolGeneration};
        }
        // Mirror the installed config so a later park captures it (the command
        // path above bypasses the live setters' mirroring).
        if (renderSlot < engine.effectSlotConfig.size()) {
            engine.effectSlotConfig[renderSlot][slot].params = staged.params;
        }
        // Seed the effect-parameter binding store from the applied values, like
        // the live install path — a deferred-start install must not leave the
        // store without a base for a parameter a binding may later drive.
        engine.effectParamTargets.CommitPreparedInstalledEffectSeed(
            &rec.preparedSeedTokens[slot]);
    }
    rec.effectSeedsPrepared = false;
    rec.preparedSeedRenderHandle = 0;
    preparationGuard.recipeAttempted = true;
    const bool recipePrimed = PrimeRecipeBindings(
        engine, rec.publicHandle, render, rec.recipeBindingIds.data(),
        rec.recipeBindingCount, commands, initialReader);
    // Recipe effect instances and target seeds were reserved before admission;
    // command room is protected by the single-producer admission writer. A
    // refusal here therefore indicates broken bookkeeping, not a runtime path.
    if (!recipePrimed) return PendingStartOutcome::InvalidInput;
    if (InstallFutureVoiceSends(engine, render, rec.voiceSends, rec.preparedSends) != VN_OK)
        return PendingStartOutcome::Unavailable;
    // Onset of the pinned attachment set (section 5.7): instantiate the
    // identities pinned at acceptance against the CURRENT definition
    // revisions and publish the resolved initial targets into this same
    // admitted run. A Replace that landed while the start was pending is live
    // in these ordered records; audio-side prefix visibility still follows the
    // command-run contract above. Runs after the staged setters so the primed
    // reduction includes their API-direct slots. The acceptance reservation
    // hands over to the binds inside.
    std::uint32_t spatialInitialTargets = 0;
    const auto spatialInitial = engine.spatial.EvaluateVoice(
        render, engine.params, engine.emitters, &spatialInitialTargets);
    if (spatialInitial != VN_OK) return PendingStartOutcome::UnknownProfile;
    preparationGuard.pinnedTransferred = true;
    if (!InstantiatePinnedAndPrime(engine, render, rec.pinnedBindings.data(),
                                   rec.pinnedBindingCount,
                                   rec.pinnedReservedTargets, rec.preparedBindings, commands,
                                   initialReader, spatialInitialTargets)) {
        return PendingStartOutcome::InvalidInput;
    }
    if (commands.Overflowed()) return PendingStartOutcome::BatchTooLarge;
    const auto preparedCommands = commands.Prepare();
    if (preparedCommands != VN_OK) return preparedCommands == VN_BACKPRESSURE
        ? PendingStartOutcome::QueueFull : PendingStartOutcome::DeviceError;
    if (!variableCut.BindVoice(render)) return PendingStartOutcome::BankBlocked;
    if (!engine.voices.CommitPreparedVoice(render)) return PendingStartOutcome::DeviceError;
    engine.params.CommitStagedVoiceBindings(render);
    variableCut.Commit();
    engine.ledger.StartPending(ledgerSlot, render);
    engine.voiceManager.ReleaseClaim(rec.publicHandle);
    if (rec.heldStreamRef) engine.streams.ReleasePendingRef(rec.streamFileIndex);
    if (rec.heldStreamReservation) --engine.pendingStreamReservations;
    if (rec.heldPcmRef && rec.view.useCount != nullptr)
        rec.view.useCount->fetch_sub(1, std::memory_order_release);
    if (renderSlot < engine.voiceOriginPlayable.size()) engine.voiceOriginPlayable[renderSlot] = rec.originPlayable;
    RecordPlayFacts(engine, render, rec.originPlayable, rec.soundId,
                    rec.isStream, rec.view, rec.streamFacts, rec.busIndex, rec.loopStartFrame,
                    rec.loopEndFrame, rec.loopCount, rec.baseVolumeDb, rec.ratio,
                    rec.resampleProfile, rec.priority, rec.recipeBindingStorage,
                    rec.recipeBindingCount, rec.hasTonePreset ? &rec.tonePreset : nullptr,
                    rec.outputBusVolumeDb);
    for (std::uint32_t slot = 0; slot < rec.effects.size(); ++slot)
        if (rec.effects[slot].set) engine.effectBank.PublishInstalled(engine.voiceEffectInstanceRefs[renderSlot][slot]);
    commands.Publish();
    variableCut.ReleaseCalendar();
    preparationGuard.armed = false;
    rec.Reset();
    return PendingStartOutcome::Started;
}

// --- Action Step execution and the pending-Step service ---

// Refreshes the logic-side audio-frame clock (blocks rendered x blockFrames)
// from the published snapshot — a coherent cross-thread read. Monotonic: a
// failed capture leaves the last value in place. Called both when a delayed
// Step is scheduled and when the queue is serviced (Vn_Update),
// so a due frame is measured against a clock current as of the trigger, not the
// previous update.
void RefreshServiceFrameClock(harken::Engine& engine) {
    harken::SnapshotPayload clockPayload;
    if (engine.mixer.Snapshots().Capture(clockPayload)) {
        const std::uint64_t frames =
            clockPayload.blocksRendered * engine.config.blockFrames;
        if (frames > engine.serviceFrameClock) {
            engine.serviceFrameClock = frames;
        }
    }
}

// --- hot reload (replace verbs) support ---

} // namespace
namespace harken::detail {
std::uint64_t PinnedGenerationCount(harken::Engine& engine) {
    return static_cast<std::uint64_t>(engine.registry.RetiredCount()) +
           static_cast<std::uint64_t>(engine.packs.RetiringCount());
}
} // namespace harken::detail
namespace harken_api {

void ObservePinnedGenerationHighWater(harken::Engine& engine) noexcept {
    try {
        const std::uint64_t pinned = PinnedGenerationCount(engine);
        if (pinned > engine.pinnedGenerationHighWater) {
            engine.pinnedGenerationHighWater = pinned;
        }
    } catch (...) {
        // Diagnostics never alter the result of an already-published change.
    }
}

// Logic-thread retirement detection: destroys every drained old generation.
// Runs each Vn_Update and ahead of every media replace, so drained generations
// release their fixed retirement rows. Memory frees here on the logic thread;
// stream file
// handles close on the streaming thread (the thread that owns all file
// I/O), which is nudged only when a retiring file actually exists so the
// common update path pays no cross-thread round trip.
void SweepRetiredGenerations(harken::Engine& engine) {
    engine.vorbis.states.Collect();
    engine.registry.SweepRetired();
    const auto retainResourceToken = [](void* ctx,
                                        harken::PackResourceRevisionToken token) {
        return static_cast<harken::PackComposition*>(ctx)
            ->HasLiveResourceToken(token);
    };
    engine.packs.SweepRetiring(+retainResourceToken,
                               &engine.packComposition);
}

// Books one replace verb's outcome — the counters and the log-ring record
// (asset class + id) every replace writes, success or refusal — and passes
// the result through so call sites stay one line.
template <typename AssetId>
VnResult NoteHotReload(harken::Engine& engine, VnResult result,
                       std::uint64_t assetClass,
                       AssetId assetId) noexcept {
    harken::LogRecord rec{};
    rec.arg0 = assetClass;
    if constexpr (std::is_same_v<AssetId, VnObjectId>) {
        rec.objectId = assetId;
        rec.projectId = engine.CurrentProjectId();
    } else {
        rec.arg1 = assetId;
    }
    if (result == VN_OK) {
        ++engine.hotReloadCount;
        rec.level = VN_LOG_INFO;
        rec.code = harken::kLogCodeHotReloadApplied;
        // A successful replace is the only moment the pinned total can
        // rise, so this is the single census point for its high water.
        try {
            const std::uint64_t pinned = PinnedGenerationCount(engine);
            if (pinned > engine.pinnedGenerationHighWater) {
                engine.pinnedGenerationHighWater = pinned;
            }
        } catch (...) {
            // High-water diagnostics are best-effort; a completed asset
            // replacement remains successful if the census lock fails.
        }
    } else {
        ++engine.hotReloadRefusedCount;
        rec.level = VN_LOG_WARN;
        rec.code = harken::kLogCodeHotReloadRefused;
    }
    engine.logicLogRing.Push(rec);
    return result;
}

template <typename LiveMatch, typename PendingMatch, typename ParkedMatch>
bool StopTargetSetTouchesGuardedVoice(harken::Engine& engine,
                                      LiveMatch&& liveMatch,
                                      PendingMatch&& pendingMatch,
                                      ParkedMatch&& parkedMatch) {
    bool blocked = false;
    engine.ledger.ForEachLive(
        [&](VnVoiceHandle render, std::uint32_t, std::uint64_t, bool) {
            if (blocked || !liveMatch(render)) {
                return;
            }
            harken::CompletionMutationBinding binding{};
            blocked =
                !engine.ledger.CaptureCompletionMutationForRender(render,
                                                                   &binding) ||
                CompletionMutationBindingBlocks(engine, binding);
        });
    for (const auto& rec : engine.pendingStarts) {
        if (blocked) break;
        const auto slot = engine.pendingStarts.IndexOf(rec);
        if (!rec.active || !pendingMatch(slot, rec)) {
            continue;
        }
        harken::CompletionMutationBinding binding{};
        blocked =
            !engine.ledger.CaptureCompletionMutationForSlot(slot, &binding) ||
            CompletionMutationBindingBlocks(engine, binding);
    }
    for (const auto& rec : engine.parkRecords) {
        if (blocked) break;
        const auto slot = engine.parkRecords.IndexOf(rec);
        if (!rec.active || !parkedMatch(slot, rec)) {
            continue;
        }
        harken::CompletionMutationBinding binding{};
        blocked =
            !engine.ledger.CaptureCompletionMutationForSlot(slot, &binding) ||
            CompletionMutationBindingBlocks(engine, binding);
    }
    return blocked;
}

struct CapturedGroupStop {
    std::vector<harken::CapturedStopTarget> targets;
    std::uint32_t slot = UINT32_MAX;
    std::uint32_t directTargets = 0;

    VnResult Prepare(harken::Engine& engine, VnEmitterHandle emitter,
                     std::uint32_t direct, std::uint32_t& commands, std::uint32_t fadeMs) {
        // StopAll must reach every captured target in the same render quantum.
        if (commands < 2 || (emitter != 0 && (!engine.config.automaticStopTransport ||
            AtomicBatchFitsCapacities(engine, commands)))) return VN_OK;
        slot = engine.commands.PrepareGroupStop();
        if (slot == UINT32_MAX) return VN_BACKPRESSURE;
        directTargets = direct;
        targets.reserve(commands);
        engine.ledger.ForEachLive([&](VnVoiceHandle render, std::uint32_t, std::uint64_t, bool) {
            if (emitter == 0 || engine.params.EmitterHandleOf(render) == emitter)
                targets.push_back({render, fadeMs});
        });
        if (targets.size() != direct) return VN_DEVICE_ERROR;
        commands = 1;
        return VN_OK;
    }

    bool Publish(harken::Engine& engine, const harken::MonitorControlCause& cause) {
        if (slot == UINT32_MAX) return false;
        for (std::uint32_t i = 0; i < directTargets; ++i) engine.ledger.MarkTerminating(targets[i].render, cause);
        if (!engine.commands.PublishGroupStop(slot, std::move(targets)))
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return true;
    }
};

VnResult StopAllPlayablesCore(harken::Engine& engine, std::uint32_t fadeMs,
                            std::uint32_t directCommandCount, const harken::MonitorControlCause& cause,
                            CapturedGroupStop& group);
VnResult StopEmitterPlayablesCore(harken::Engine& engine, VnEmitterHandle emitter,
                                std::uint32_t fadeMs, std::uint32_t directCommandCount,
                                const harken::MonitorControlCause& cause, CapturedGroupStop& group);

VnResult StopAllCore(harken::Engine& engine, std::uint32_t fadeMs,
                     const harken::MonitorControlCause& cause) {
    if (StopTargetSetTouchesGuardedVoice(
            engine, [](VnVoiceHandle) { return true; },
            [](std::uint32_t, const harken::PendingStartRecord&) {
                return true;
            },
            [](std::uint32_t, const harken::ParkRecord&) { return true; })) {
        engine.commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    std::uint32_t liveCount = 0;
    engine.ledger.ForEachLive(
        [&](VnVoiceHandle, std::uint32_t, std::uint64_t, bool) {
            ++liveCount;
        });
    CapturedGroupStop group;
    const VnResult playables = StopAllPlayablesCore(engine, fadeMs, liveCount, cause, group);
    if (playables != VN_OK) return playables;
    if (!group.Publish(engine, cause))
        engine.ledger.ForEachLive(
        [&](VnVoiceHandle render, std::uint32_t, std::uint64_t, bool) {
            harken::CommandRecord stop{};
            stop.opcode = harken::kOpcodeStop;
            stop.payload.stop.handle = render;
            stop.payload.stop.fadeMs = fadeMs;
            engine.ledger.MarkTerminating(render, cause);
            (void)engine.commands.TryPush(stop);
        });
    if (engine.runtimeRecreateRequired) return VN_RUNTIME_RECREATE_REQUIRED;
    for (const auto& rec : engine.pendingStarts) {
        if (rec.active) {
            const auto slot = engine.pendingStarts.IndexOf(rec);
            CancelPendingStart(engine, slot, fadeMs, cause);
        }
    }
    for (const auto& rec : engine.parkRecords) {
        if (rec.active) {
            const auto slot = engine.parkRecords.IndexOf(rec);
            EndParkedVoice(engine, slot,
                           engine.ledger.PublicHandleForSlot(slot), fadeMs, cause);
        }
    }
    return VN_OK;
}

// --- audibility parking / return (virtual voices) ---

// Fixed return hysteresis: park below the threshold, return at or above
// threshold + this (spec-fixed, not config), so a voice hovering at the
// threshold does not flap between live and parked.
inline constexpr float kParkReturnHysteresisDb = 6.0f;

// Retain the complete last sampled source even without a render slot.
void SampleParkedSource(harken::Engine& engine, harken::ParkRecord& rec) {
    if (rec.spatial.emitterHandle != 0) {
        harken::SpatialSourceState source;
        if (engine.emitters.Pose(rec.spatial.emitterHandle, &source)) {
            rec.spatial.posX = source.posX;
            rec.spatial.posY = source.posY;
            rec.spatial.posZ = source.posZ;
            rec.spatial.fwdX = source.fwdX;
            rec.spatial.fwdY = source.fwdY;
            rec.spatial.fwdZ = source.fwdZ;
            rec.spatial.emitterDistanceScale = source.emitterDistanceScale;
        } else {
            rec.spatial.emitterHandle = 0;
        }
    }
}

// A parked voice's recomputed audibility metric: the non-spatial,
// non-instance contribution frozen at park, plus the live binding
// instance volume term (re-evaluated each tick — section 5.6), plus the
// live distance attenuation. Distance- and binding-driven return are both
// tracked; the cone angular term stayed frozen at park.
float ParkedMetricDb(harken::Engine& engine, harken::ParkRecord& rec) {
    SampleParkedSource(engine, rec);
    if (!rec.spatial.spatialized || rec.spatial.attenuationId == VnObjectId{}) {
        return harken::NarrowResolvedValue(
            harken::AddFiniteContributions(rec.frozenNonSpatialDb, rec.instanceVolumeDb));
    }
    return harken::NarrowResolvedValue(harken::AddFiniteContributions(
        harken::AddFiniteContributions(rec.frozenNonSpatialDb, rec.instanceVolumeDb),
        engine.spatial.AttenuationVolumeDb(
               engine.emitters, rec.spatial.attenuationId, rec.spatial.posX, rec.spatial.posY,
               rec.spatial.posZ, rec.spatial.distanceScale,
               rec.spatial.attenuationGeneration, rec.spatial.emitterDistanceScale)));
}

// The section-5.6 per-tick re-evaluation of a parked voice's binding
// instances: volume (feeds the return-audibility metric) and pitch (the
// virtual cursor's advance rate), read against the CURRENT definition
// revision and the CURRENT scoped Variable values (emitter-local when the
// captured emitter is live, else global). A definition a park identity
// references cannot unregister while parked, so a missing definition is
// only defensive.
bool ReevaluateParkedInstances(harken::Engine& engine,
                               harken::ParkRecord& rec,
                               const harken::VariableReadCutReader* reader = nullptr) {
    double volumeDb = 0.0;
    double pitchCents = 0.0;
    for (const harken::ParamSystem::InstanceState& inst :
         rec.bindingInstances) {
        const harken::BindingTable::Definition* def =
            engine.bindings.Find(inst.definitionId);
        if (def == nullptr || def->scopeKind != harken::kTargetScopeVoice) {
            continue;
        }
        float input = 0.0f;
        bool hasInput = false;
        if (reader != nullptr && def->sourceKind == harken::BindingSourceKind::Variable) {
            const auto status = reader->Read(def->variableId, &input);
            if (status == harken::VariableReadCutValueStatus::Failed) return false;
            hasInput = status == harken::VariableReadCutValueStatus::Value;
        } else {
            hasInput = engine.params.ScopedVariableValue(&engine.emitters,
                rec.stateEmitter, def->variableId, &input);
        }
        if (!hasInput) {
            continue;
        }
        const float contribution = def->Evaluate(input);
        if (def->targetId == harken::kTargetVoiceVolume) {
            volumeDb = harken::AddFiniteContributions(volumeDb, contribution);
        } else if (def->targetId == harken::kTargetVoicePitch) {
            pitchCents += static_cast<double>(contribution);
        }
    }
    rec.instanceVolumeDb = volumeDb;
    rec.instancePitchCents = pitchCents;
    rec.resolvedPitchRatio =
        WireRatioFromCents(rec.resolvedPitchCents + pitchCents);
    return true;
}

// Parks one live PCM voice at the given source cursor: captures its replay
// state, issues the internal Stop(0) that frees the render slot, transitions
// the ledger entry to Parked (keeping the public handle), and emits PARKED.
// Command room for the stop was verified by the caller.
void LogLogicAllocFailure(harken::Engine& engine,
                          harken::detail::LogicAllocSite site,
                          std::uint64_t object = 0) noexcept;

void DoParkVoice(harken::Engine& engine, VnVoiceHandle render,
                 std::uint64_t cursor, std::uint32_t loopsRemaining) {
    const std::uint32_t slot = static_cast<std::uint32_t>(render);
    const harken::VoicePlayFacts facts = engine.voicePlayFacts[slot];
    const VnVoiceHandle publicHandle = engine.ledger.ToPublic(render);
    const float metric =
        engine.params.ResolvedValue(render, harken::kTargetVoiceVolume);

    harken::Spatializer::SpatialVoiceState spatial;
    float attenAtPark = 0.0f;
    engine.spatial.CaptureVoice(render, &spatial, &attenAtPark);

    const harken::VoiceLedger::Resolved resolved =
        engine.ledger.Classify(publicHandle);
    if (resolved.kind != harken::VoiceLedger::HandleKind::Live) {
        return;
    }
    if (GuardCompletionMutation(engine, publicHandle) != VN_OK) {
        return;
    }
    std::uint32_t ledgerSlot = resolved.ledgerSlot;
    harken::ParkRecord& rec = engine.parkRecords[ledgerSlot];
    rec = harken::ParkRecord{};
    try {
        harken::detail::CheckedGrow(
            rec.apiDirect, harken::kBuiltinTargetCount,
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        rec.apiDirect.reserve(harken::kBuiltinTargetCount);
        harken::detail::CheckedGrow(
            rec.bindings, engine.params.VoiceBindingCount(render),
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        rec.bindings.reserve(engine.params.VoiceBindingCount(render));
        harken::detail::CheckedGrow(
            rec.bindingInstances, engine.params.VoiceBindingCount(render),
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        rec.bindingInstances.reserve(engine.params.VoiceBindingCount(render));
        harken::detail::CheckedGrow(
            rec.effects, engine.config.fxSlotsPerVoice,
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        rec.effects.reserve(engine.config.fxSlotsPerVoice);
    } catch (const std::bad_alloc&) {
        harken::LogRecord record{};
        record.level = VN_LOG_ERROR;
        record.code = harken::kLogCodeLogicAllocFailure;
        record.arg0 = static_cast<std::uint64_t>(
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        record.arg1 = publicHandle;
        engine.logicLogRing.Push(record);
        return;
    }

    harken::CommandRecord stop{};
    stop.opcode = harken::kOpcodeStop;
    stop.payload.stop.handle = render;
    stop.payload.stop.fadeMs = 0; // immediate cut: the render slot frees
    if (!engine.bindings.PrepareVoiceEffectInstancePark(render)) return;
    if (!engine.commands.TryPush(stop)) {
        engine.bindings.CancelVoiceEffectInstancePark(render);
        // The live voice and ledger identity remain untouched when the internal
        // stop cannot be admitted despite the caller's capacity preflight.
        harken::LogRecord record{};
        record.level = VN_LOG_INFO;
        record.code = harken::kLogCodeParkStopDeferredNoCommandRoom;
        record.arg0 = publicHandle;
        engine.logicLogRing.Push(record);
        return;
    }

    if (!engine.ledger.Park(render, &ledgerSlot)) {
        engine.bindings.CancelVoiceEffectInstancePark(render);
        return; // defensive: the entry was not Live
    }
    rec.active = true;
    rec.facts = facts;
    rec.recipeBindingStorage = facts.recipeBindingStorage;
    rec.recipeBindingIds = facts.recipeBindingIds;
    rec.recipeBindingCount = facts.recipeBindingCount;
    rec.streamResumeFrame = 0;
    rec.virtualCursor = static_cast<double>(cursor);
    rec.lastAdvanceFrame = engine.serviceFrameClock;
    // Virtual time advances at the pitch the render side actually consumed
    // frames at: the full combine-resolved cents, wire-clamped exactly as
    // the pitch command path clamps. The definition-backed instance term
    // is split out and kept LIVE (section 5.6): resolvedPitchCents holds
    // the frozen non-instance remainder (base + API-direct + raw
    // bindings), and every tick re-evaluates the instance term so the
    // cursor advances at the CURRENT resolved pitch.
    const double instanceVolumeDb = engine.params.InstanceContribution(
        render, harken::kTargetVoiceVolume, &engine.emitters);
    const double instancePitchCents =
        static_cast<double>(engine.params.InstanceContribution(
            render, harken::kTargetVoicePitch, &engine.emitters));
    rec.resolvedPitchCents =
        static_cast<double>(engine.params.ResolvedValue(
            render, harken::kTargetVoicePitch)) -
        instancePitchCents;
    rec.instancePitchCents = instancePitchCents;
    rec.resolvedPitchRatio =
        WireRatioFromCents(rec.resolvedPitchCents + instancePitchCents);
    rec.loopsRemaining = loopsRemaining;
    // Non-spatial, non-instance contribution frozen at park (base +
    // API-direct + raw bindings); the parked metric adds live distance
    // attenuation AND the live instance volume term to this.
    rec.frozenNonSpatialDb = harken::AddFiniteContributions(
        harken::AddFiniteContributions(metric, -attenAtPark), -instanceVolumeDb);
    rec.instanceVolumeDb = instanceVolumeDb;
    rec.spatial = spatial;
    rec.stateEmitter = engine.params.EmitterHandleOf(render);
    engine.params.CaptureVoiceState(render, &rec.apiDirect, &rec.bindings);
    // Binding instance identities, never curve copies (section 5.6): the
    // parked voice keeps LIVE instances, re-evaluated each tick against
    // the current definition revision and current scoped values, and
    // re-applied by identity on return. The instance ENTRIES leave the
    // parameter table now — the identities above are the parked voice's
    // instances — and their worst-case demand transfers to the record as
    // a held reservation, so the return's re-binds grow back into
    // guaranteed room and the later slot reuse releases only the raw
    // bindings' demand (no double release, no leak).
    engine.params.CaptureVoiceInstances(render, &rec.bindingInstances);
    rec.instanceReservedTargets = engine.params.PurgeVoiceInstances(render);
    // Park the voice's effect-parameter binding apply-instances: they KEEP their
    // pool slots as a held reservation (still keyed by this render handle), so
    // the return can retarget them to the fresh slot without re-allocating (it
    // cannot be refused) and a new apply that would exceed capacity while the
    // voice is parked refuses correctly. The vacated render slot's store records
    // are cleared here; return re-seeds a fresh slot and the reservation folds
    // onto it. A parked voice keeps its effect-parameter bindings by identity,
    // exactly like its built-in instances above.
    rec.parkedRenderHandle = render;
    engine.bindings.ParkVoiceEffectInstances(render);
    engine.meterProbes.NoteVoiceTerminal(engine, publicHandle, render);
    engine.params.RetireVoiceTargets(render);
    engine.effectParamTargets.ClearObject(
        harken::EffectParamTargetStore::Scope::Voice,
        static_cast<std::uint64_t>(render),
        static_cast<std::uint32_t>(render >> 32));
    // Capture the voice's effect chain (type + committed params + bypass) so the
    // return reconstructs it. A fresh instance is acquired at return, so only the
    // configuration travels — never the DSP state.
    rec.effects.clear();
    if (slot < engine.effectSlotTypes.size()) {
        for (std::uint32_t fx = 0; fx < engine.config.fxSlotsPerVoice; ++fx) {
            // Capture every slot's bypass (persists per slot, independent of an
            // installed effect); capture params only for populated slots.
            rec.effectBypass[fx] = engine.effectSlotConfig[slot][fx].bypass;
            const std::uint32_t type = engine.effectSlotTypes[slot][fx];
            if (type == harken::kEffectTypeNone) {
                continue;
            }
            harken::CapturedEffect cap;
            cap.slot = fx;
            cap.type = type;
            cap.params = engine.effectSlotConfig[slot][fx].params;
            cap.identity = engine.effectBank.ObjectIdentity(engine.voiceEffectInstanceRefs[slot][fx]);
            rec.effects.push_back(cap);
        }
    }
    // Capture the voice's sends (dense target + level) so the return re-issues
    // them. A parked voice holds no render slot, so its sends contribute nothing
    // while parked and reappear on return.
    if (slot < engine.voiceSendConfig.size()) {
        rec.voiceSends = engine.voiceSendConfig[slot];
    }
    // Pin the PCM source against unregister while parked; released at return or
    // when the parked voice ends.
    if (!facts.isStream && facts.view.useCount != nullptr) {
        facts.view.useCount->fetch_add(1, std::memory_order_relaxed);
        rec.heldPcmRef = true;
    }

    VnNotification ev{};
    ev.type = VN_NOTIFY_VOICE_PARKED;
    ev.voiceHandle = publicHandle;
    engine.logicNotifications.Push(ev);
    ++engine.voiceParkedCount;
    const std::uint64_t parked = engine.ledger.ParkedCount();
    if (parked > engine.parkedHighWater) {
        engine.parkedHighWater = parked;
    }
#if HARKEN_ENGINE_DEV
    {
        harken::MonitorLifecycleFacts facts{};
        facts.volumeDb = harken::NarrowResolvedValue(
            harken::AddFiniteContributions(rec.frozenNonSpatialDb, rec.instanceVolumeDb));
        facts.volumeKnown = true;
        facts.notifyType = VN_NOTIFY_VOICE_PARKED;
        engine.ledger.ObserveVoice(harken::MonitorLifecyclePhase::VoicePark,
                                   ledgerSlot, VN_ACTION_TERMINAL_NONE, facts);
    }
#endif
}

enum class StreamVictimWaitResult : std::uint8_t {
    NotApplicable,
    Committed,
    Refused
};

enum class StreamVictimCompletionGuard : std::uint8_t {
    NotApplicable,
    Allowed,
    CompletionGuarded,
    Invalid,
};

StreamVictimCompletionGuard PreflightStreamVictimCompletion(
    harken::Engine& engine, VnVoiceHandle victim) {
    if (engine.config.audibilityParkEnabled == 0 ||
        engine.ledger.ParkedCount() >=
            engine.config.voiceCapacity.Virtual()) {
        return StreamVictimCompletionGuard::NotApplicable;
    }
    const std::uint32_t renderSlot =
        static_cast<std::uint32_t>(victim);
    if (renderSlot >= engine.voicePlayFacts.size()) {
        return StreamVictimCompletionGuard::NotApplicable;
    }
    const harken::VoicePlayFacts& facts =
        engine.voicePlayFacts[renderSlot];
    if (!facts.valid || !facts.isStream) {
        return StreamVictimCompletionGuard::NotApplicable;
    }
    const VnVoiceHandle publicHandle = engine.ledger.ToPublic(victim);
    const harken::VoiceLedger::Resolved resolved =
        engine.ledger.Classify(publicHandle);
    if (publicHandle == 0 ||
        resolved.kind != harken::VoiceLedger::HandleKind::Live) {
        return StreamVictimCompletionGuard::Invalid;
    }
    return GuardCompletionMutation(engine, publicHandle) == VN_OK
               ? StreamVictimCompletionGuard::Allowed
               : StreamVictimCompletionGuard::CompletionGuarded;
}

StreamVictimWaitResult TryWaitStreamVictim(
    harken::Engine& engine, VnVoiceHandle victim,
    VnVoiceHandle claimant) {
    const StreamVictimCompletionGuard completionGuard =
        PreflightStreamVictimCompletion(engine, victim);
    if (completionGuard == StreamVictimCompletionGuard::NotApplicable) {
        return StreamVictimWaitResult::NotApplicable;
    }
    if (completionGuard != StreamVictimCompletionGuard::Allowed) {
        return StreamVictimWaitResult::Refused;
    }
    const std::uint32_t renderSlot =
        static_cast<std::uint32_t>(victim);
    const harken::VoicePlayFacts facts =
        engine.voicePlayFacts[renderSlot];
    const VnVoiceHandle publicHandle = engine.ledger.ToPublic(victim);
    const harken::VoiceLedger::Resolved resolved =
        engine.ledger.Classify(publicHandle);
    if (!AdmitSingleCommand(engine) ||
        !engine.streams.AcquirePendingRef(facts.streamFileIndex)) {
        return StreamVictimWaitResult::Refused;
    }
    harken::ParkRecord& rec = engine.parkRecords[resolved.ledgerSlot];
    rec = harken::ParkRecord{};
    try {
        harken::detail::CheckedGrow(
            rec.apiDirect, harken::kBuiltinTargetCount,
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        rec.apiDirect.reserve(harken::kBuiltinTargetCount);
        harken::detail::CheckedGrow(
            rec.bindings, engine.params.VoiceBindingCount(victim),
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        rec.bindings.reserve(engine.params.VoiceBindingCount(victim));
        harken::detail::CheckedGrow(
            rec.bindingInstances, engine.params.VoiceBindingCount(victim),
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        rec.bindingInstances.reserve(
            engine.params.VoiceBindingCount(victim));
        harken::detail::CheckedGrow(
            rec.effects, engine.config.fxSlotsPerVoice,
            harken::detail::LogicAllocSite::ParkCaptureStorage);
        rec.effects.reserve(engine.config.fxSlotsPerVoice);
    } catch (const std::bad_alloc& failure) {
        harken::detail::RecordLogicAllocFailure(failure,
            harken::detail::LogicAllocSite::ParkCaptureStorage, publicHandle);
        engine.streams.ReleasePendingRef(facts.streamFileIndex);
        LogLogicAllocFailure(
            engine, harken::detail::LogicAllocSite::ParkCaptureStorage,
            publicHandle);
        return StreamVictimWaitResult::Refused;
    }

    harken::Spatializer::SpatialVoiceState spatial;
    float attenAtPark = 0.0f;
    engine.spatial.CaptureVoice(victim, &spatial, &attenAtPark);
    const float metric =
        engine.params.ResolvedValue(victim, harken::kTargetVoiceVolume);
    const double instanceVolumeDb = engine.params.InstanceContribution(
        victim, harken::kTargetVoiceVolume, &engine.emitters);
    const double instancePitchCents =
        static_cast<double>(engine.params.InstanceContribution(
            victim, harken::kTargetVoicePitch, &engine.emitters));

    rec.facts = facts;
    rec.recipeBindingStorage = facts.recipeBindingStorage;
    rec.recipeBindingIds = facts.recipeBindingIds;
    rec.recipeBindingCount = facts.recipeBindingCount;
    rec.lastAdvanceFrame = engine.serviceFrameClock;
    rec.resolvedPitchCents =
        static_cast<double>(engine.params.ResolvedValue(
            victim, harken::kTargetVoicePitch)) -
        instancePitchCents;
    rec.instancePitchCents = instancePitchCents;
    rec.resolvedPitchRatio =
        WireRatioFromCents(rec.resolvedPitchCents + instancePitchCents);
    rec.frozenNonSpatialDb = harken::AddFiniteContributions(
        harken::AddFiniteContributions(metric, -attenAtPark), -instanceVolumeDb);
    rec.instanceVolumeDb = instanceVolumeDb;
    rec.spatial = spatial;
    rec.stateEmitter = engine.params.EmitterHandleOf(victim);
    engine.params.CaptureVoiceState(victim, &rec.apiDirect, &rec.bindings);
    engine.params.CaptureVoiceInstances(victim, &rec.bindingInstances);
    rec.parkedRenderHandle = victim;
    for (std::uint32_t fx = 0;
         fx < engine.config.fxSlotsPerVoice; ++fx) {
        rec.effectBypass[fx] =
            engine.effectSlotConfig[renderSlot][fx].bypass;
        const std::uint32_t type =
            engine.effectSlotTypes[renderSlot][fx];
        if (type == harken::kEffectTypeNone) {
            continue;
        }
        harken::CapturedEffect cap;
        cap.slot = fx;
        cap.type = type;
        cap.params = engine.effectSlotConfig[renderSlot][fx].params;
        cap.identity = engine.effectBank.ObjectIdentity(engine.voiceEffectInstanceRefs[renderSlot][fx]);
        rec.effects.push_back(cap);
    }
    rec.voiceSends = engine.voiceSendConfig[renderSlot];
    rec.heldStreamRef = true;
    std::uint64_t requestSequence =
        engine.nextStreamParkRequestSequence++;
    if (requestSequence == 0) {
        requestSequence = engine.nextStreamParkRequestSequence++;
    }
    rec.streamParkRequestSequence = requestSequence;
    if (!engine.bindings.PrepareVoiceEffectInstancePark(victim)) {
        engine.streams.ReleasePendingRef(facts.streamFileIndex);
        rec = harken::ParkRecord{};
        return StreamVictimWaitResult::Refused;
    }
    if (!engine.voices.ReserveStreamPark(
            victim, publicHandle, requestSequence,
            facts.resampleProfile)) {
        engine.bindings.CancelVoiceEffectInstancePark(victim);
        engine.streams.ReleasePendingRef(facts.streamFileIndex);
        rec = harken::ParkRecord{};
        return StreamVictimWaitResult::Refused;
    }
    if (!engine.voiceManager.PublishClaim(victim, claimant)) {
        engine.bindings.CancelVoiceEffectInstancePark(victim);
        engine.voices.AbortStreamParkReservation(
            victim, publicHandle, requestSequence);
        engine.streams.ReleasePendingRef(facts.streamFileIndex);
        rec = harken::ParkRecord{};
        return StreamVictimWaitResult::Refused;
    }
    std::uint32_t ledgerSlot = resolved.ledgerSlot;
    if (!engine.ledger.Park(victim, &ledgerSlot)) {
        engine.bindings.CancelVoiceEffectInstancePark(victim);
        engine.voiceManager.ReleaseClaim(claimant);
        engine.voices.AbortStreamParkReservation(
            victim, publicHandle, requestSequence);
        engine.streams.ReleasePendingRef(facts.streamFileIndex);
        rec = harken::ParkRecord{};
        return StreamVictimWaitResult::Refused;
    }

    rec.active = true;
    rec.state = harken::ParkRecord::State::StreamAckPending;
    rec.streamResumeFrame = 0;
    rec.instanceReservedTargets =
        engine.params.PurgeVoiceInstances(victim);
    engine.bindings.ParkVoiceEffectInstances(victim);
    engine.meterProbes.NoteVoiceTerminal(
        engine, publicHandle, victim);
    engine.params.RetireVoiceTargets(victim);
    engine.effectParamTargets.ClearObject(
        harken::EffectParamTargetStore::Scope::Voice,
        static_cast<std::uint64_t>(victim),
        static_cast<std::uint32_t>(victim >> 32));

    harken::CommandRecord stop{};
    stop.opcode = harken::kOpcodeStop;
    stop.payload.stop.handle = victim;
    stop.payload.stop.fadeFrames = engine.config.blockFrames;
    stop.payload.stop.mode = harken::kStopModeStreamPark;
    stop.payload.stop.publicHandle = publicHandle;
    stop.payload.stop.parkRequestSequence = requestSequence;
    (void)engine.commands.TryPush(stop);

    ++engine.voiceParkedCount;
    const std::uint64_t parked = engine.ledger.ParkedCount();
    if (parked > engine.parkedHighWater) {
        engine.parkedHighWater = parked;
    }
    return StreamVictimWaitResult::Committed;
}

bool FindUnclaimedFreeRender(
    harken::Engine& engine, harken::VoiceManager::FreeRender* out) {
    *out = harken::VoiceManager::FreeRender{};
    for (std::uint32_t slot = 0; slot < engine.voices.Capacity(); ++slot) {
        if (engine.voiceManager.IsSlotClaimed(slot)) {
            continue;
        }
        std::uint32_t generation = 0;
        if (engine.voices.FreeSlotGeneration(slot, &generation)) {
            out->available = true;
            out->slot = slot;
            out->generation = generation;
            return true;
        }
    }
    return false;
}

bool FindRenderForClaimant(
    harken::Engine& engine, VnVoiceHandle publicHandle,
    harken::VoiceManager::FreeRender* out) {
    VnVoiceHandle victim = 0;
    if (!engine.voiceManager.ClaimFor(publicHandle, &victim)) {
        return FindUnclaimedFreeRender(engine, out);
    }
    *out = harken::VoiceManager::FreeRender{};
    if (engine.voices.Resolve(victim) != nullptr) {
        return false;
    }
    const std::uint32_t slot = static_cast<std::uint32_t>(victim);
    std::uint32_t generation = 0;
    if (!engine.voices.FreeSlotGeneration(slot, &generation) ||
        !engine.voiceManager.IsClaimReady(publicHandle, generation,
                                          /*victimStillLive=*/false)) {
        return false;
    }
    out->available = true;
    out->slot = slot;
    out->generation = generation;
    return true;
}

bool GatherStealCandidates(harken::Engine& engine) {
    engine.voiceManager.ClearCandidates();
    bool complete = true;
    engine.ledger.ForEachLive(
        [&](VnVoiceHandle render, std::uint32_t priority,
            std::uint64_t startOrder, bool stolen) {
            if (!complete || !engine.voices.IsAlive(render)) {
                return;
            }
            const std::uint32_t slot = static_cast<std::uint32_t>(render);
            const bool terminating = engine.ledger.IsTerminating(render);
            const bool claimed = engine.voiceManager.IsSlotClaimed(slot);
            harken::CompletionMutationBinding completionBinding{};
            const bool completionProtected =
                !engine.ledger.CaptureCompletionMutationForRender(
                    render, &completionBinding) ||
                CompletionMutationBindingBlocks(engine, completionBinding);
            const double audibility = static_cast<double>(
                engine.params.ResolvedValue(
                    render, harken::kTargetVoiceVolume));
            harken::VoiceManager::LiveCandidate candidate;
            candidate.renderHandle = render;
            candidate.publicHandle = engine.ledger.ToPublic(render);
            candidate.priority = priority;
            candidate.startOrder = startOrder;
            candidate.audibilityDb = audibility;
            candidate.residency =
                slot < engine.voicePlayFacts.size() &&
                        engine.voicePlayFacts[slot].valid &&
                        engine.voicePlayFacts[slot].isStream
                    ? harken::VoiceManager::Residency::RenderRequired
                    : harken::VoiceManager::Residency::
                          ApproximateParkingAllowed;
            candidate.protection =
                stolen || terminating || claimed || completionProtected
                    ? harken::VoiceManager::Protection::Protected
                    : harken::VoiceManager::Protection::Displaceable;
            if (!engine.voiceManager.AddCandidate(candidate)) {
                harken::LogRecord record{};
                record.level = VN_LOG_ERROR;
                record.code = 0x4D380002u;
                record.arg0 = render;
                engine.logicLogRing.Push(record);
                complete = false;
                return;
            }
            if (!std::isfinite(audibility)) {
                harken::LogRecord record{};
                record.level = VN_LOG_ERROR;
                record.code = 0x4D380001u;
                record.arg0 = candidate.publicHandle;
                record.arg1 = render;
                engine.logicLogRing.Push(record);
            }
        });
    if (!complete) {
        engine.voiceManager.ClearCandidates();
    }
    return complete;
}

bool DecideRenderAdmission(
    harken::Engine& engine,
    const harken::VoiceManager::RenderRequest& request,
    bool virtualCapacityAvailable,
    harken::VoiceManager::Decision* outDecision) {
    if (outDecision == nullptr) {
        return false;
    }
    harken::VoiceManager::FreeRender freeRender;
    (void)FindUnclaimedFreeRender(engine, &freeRender);
    if (!GatherStealCandidates(engine)) {
        *outDecision = harken::VoiceManager::Decision{};
        return false;
    }
    const auto& candidates = engine.voiceManager.Candidates();
    *outDecision = engine.voiceManager.Decide(
        request, engine.config.audibilityParkEnabled != 0,
        virtualCapacityAvailable, engine.config.parkThresholdDb,
        engine.config.voiceStealPolicy, freeRender, candidates.data(),
        static_cast<std::uint32_t>(candidates.size()));
    return true;
}

// Sets (or appends) a parked voice's captured API-direct value for a target so
// the return re-applies the setter's effect. Logic thread only.
void SetParkedApiDirect(harken::ParkRecord& rec, std::uint32_t targetId,
                        float value) {
    for (harken::ParamSystem::ApiDirectState& a : rec.apiDirect) {
        if (a.targetId == targetId) {
            a.value = value;
            return;
        }
    }
    harken::ParamSystem::ApiDirectState added;
    added.targetId = targetId;
    added.value = value;
    rec.apiDirect.push_back(added);
}

bool CompletionMutationBindingBlocks(
    const harken::Engine& engine,
    const harken::CompletionMutationBinding& binding) {
    harken::CompletionOwnerRef authority{};
    const harken::CompletionOwnerRef* authorityPtr = nullptr;
    if (!harken::IsCanonicalUnboundCompletionMutation(binding) &&
        engine.timelineOccurrences.CaptureCompletionOwner(
            binding.occurrence, &authority)) {
        authorityPtr = &authority;
    }
    return harken::EvaluateCompletionMutationBinding(binding, authorityPtr) !=
           harken::CompletionMutationGuardResult::Allowed;
}

bool BindingReplaceTouchesGuardedVoice(harken::Engine& engine,
                                       harken::BindingId id) {
    bool blocked = false;
    engine.params.ForEachInstanceOf(id, [&](VnVoiceHandle render) {
        if (blocked || !engine.ledger.OwnerForRender(render).live) {
            return;
        }
        harken::CompletionMutationBinding binding{};
        blocked =
            !engine.ledger.CaptureCompletionMutationForRender(render,
                                                               &binding) ||
            CompletionMutationBindingBlocks(engine, binding);
    });
    for (const auto& rec : engine.parkRecords) {
        if (blocked) break;
        const auto slot = engine.parkRecords.IndexOf(rec);
        if (!rec.active) {
            continue;
        }
        bool references = false;
        for (const harken::ParamSystem::InstanceState& instance :
             rec.bindingInstances) {
            references = references || instance.definitionId == id;
        }
        if (!references) {
            continue;
        }
        harken::CompletionMutationBinding binding{};
        blocked =
            !engine.ledger.CaptureCompletionMutationForSlot(slot, &binding) ||
            CompletionMutationBindingBlocks(engine, binding);
    }
    for (const auto& rec : engine.pendingStarts) {
        if (blocked) break;
        const auto slot = engine.pendingStarts.IndexOf(rec);
        if (!rec.active) {
            continue;
        }
        bool references = false;
        for (std::uint32_t i = 0; i < rec.pinnedBindingCount; ++i) {
            references = references || rec.pinnedBindings[i].bindingId == id;
        }
        if (!references) {
            continue;
        }
        harken::CompletionMutationBinding binding{};
        blocked =
            !engine.ledger.CaptureCompletionMutationForSlot(slot, &binding) ||
            CompletionMutationBindingBlocks(engine, binding);
    }
    return blocked;
}

bool BindingDetachTouchesGuardedVoice(harken::Engine& engine,
                                      harken::BindingId id,
                                      VnObjectId objectId) {
    bool blocked = false;
    engine.params.ForEachInstance(
        [&](const harken::ParamSystem::InstanceCaptureRow& row) {
            if (blocked || row.definitionId != id || row.viaApply ||
                row.attachmentObjectId != objectId || row.neutralized) {
                return;
            }
            if (!engine.ledger.OwnerForRender(row.handle).live) {
                return;
            }
            harken::CompletionMutationBinding binding{};
            blocked = !engine.ledger.CaptureCompletionMutationForRender(
                          row.handle, &binding) ||
                      CompletionMutationBindingBlocks(engine, binding);
        });
    for (const auto& rec : engine.parkRecords) {
        if (blocked) break;
        const auto slot = engine.parkRecords.IndexOf(rec);
        if (!rec.active) {
            continue;
        }
        bool references = false;
        for (const harken::ParamSystem::InstanceState& instance :
             rec.bindingInstances) {
            references = references ||
                         (instance.definitionId == id &&
                          !instance.viaApply &&
                          instance.attachmentObjectId == objectId);
        }
        if (!references) {
            continue;
        }
        harken::CompletionMutationBinding binding{};
        blocked =
            !engine.ledger.CaptureCompletionMutationForSlot(slot, &binding) ||
            CompletionMutationBindingBlocks(engine, binding);
    }
    return blocked;
}

bool CurrentPcmGenerationTouchesGuardedVoice(
    harken::Engine& engine,
    const std::atomic<std::uint32_t>* generation) {
    if (generation == nullptr) {
        return false;
    }
    bool blocked = false;
    engine.ledger.ForEachLive(
        [&](VnVoiceHandle render, std::uint32_t, std::uint64_t, bool) {
            if (blocked) {
                return;
            }
            const std::uint32_t slot = static_cast<std::uint32_t>(render);
            if (slot >= engine.voicePlayFacts.size()) {
                return;
            }
            const harken::VoicePlayFacts& facts = engine.voicePlayFacts[slot];
            if (!facts.valid || facts.renderHandle != render ||
                facts.isStream || facts.view.useCount != generation) {
                return;
            }
            harken::CompletionMutationBinding binding{};
            blocked = !engine.ledger.CaptureCompletionMutationForRender(
                          render, &binding) ||
                      CompletionMutationBindingBlocks(engine, binding);
        });
    for (const auto& rec : engine.pendingStarts) {
        if (blocked) break;
        const auto slot = engine.pendingStarts.IndexOf(rec);
        if (!rec.active || rec.isStream || !rec.heldPcmRef ||
            rec.view.useCount != generation) {
            continue;
        }
        harken::CompletionMutationBinding binding{};
        blocked =
            !engine.ledger.CaptureCompletionMutationForSlot(slot, &binding) ||
            CompletionMutationBindingBlocks(engine, binding);
    }
    for (const auto& rec : engine.parkRecords) {
        if (blocked) break;
        const auto slot = engine.parkRecords.IndexOf(rec);
        if (!rec.active || rec.facts.isStream || !rec.heldPcmRef ||
            rec.facts.view.useCount != generation) {
            continue;
        }
        harken::CompletionMutationBinding binding{};
        blocked =
            !engine.ledger.CaptureCompletionMutationForSlot(slot, &binding) ||
            CompletionMutationBindingBlocks(engine, binding);
    }
    return blocked;
}

bool PackProviderHasConsumer(harken::Engine& engine, VnPackHandle handle) {
    const VnPackHandle consumer = engine.logicPacks.ConsumerOf(handle);
    if (consumer == 0) {
        return false;
    }
    harken::LogRecord log{};
    log.level = VN_LOG_WARN;
    log.code = harken::kLogCodePackProviderInUse;
    log.arg0 = handle;
    log.arg1 = consumer;
    engine.logicLogRing.Push(log);
    return true;
}

bool PackReplacementRemovesMedia(
    const harken::Engine& engine, VnPackHandle handle,
    const std::vector<harken::PackTocEntry>& successor) {
    const auto* original = engine.packs.Entries(handle);
    return original != nullptr && std::any_of(original->begin(), original->end(),
        [&](const harken::PackEntry& entry) {
            return std::none_of(successor.begin(), successor.end(),
                [&](const harken::PackTocEntry& media) {
                    return media.soundId == entry.soundId;
                });
        });
}

bool PackCurrentMediaTouchesGuardedVoice(harken::Engine& engine,
                                         VnPackHandle handle) {
    const std::vector<harken::PackEntry>* entries =
        engine.packs.Entries(handle);
    if (entries == nullptr) {
        return false;
    }
    for (const harken::PackEntry& entry : *entries) {
        if (!entry.registration.Valid() && engine.registry.CookieOf(entry.soundId) != entry.registrationCookie)
            continue;
        const auto current = entry.registration.Valid() ? entry.registration.View() : engine.registry.Lookup(entry.soundId);
        if (current.useCount != nullptr && CurrentPcmGenerationTouchesGuardedVoice(
                                   engine, current.useCount)) {
            return true;
        }
    }
    return false;
}

VnResult GuardCompletionMutation(harken::Engine& engine,
                                 VnVoiceHandle publicHandle) {
    harken::CompletionMutationBinding binding{};
    if (engine.ledger.CaptureCompletionMutation(publicHandle, &binding) &&
        !CompletionMutationBindingBlocks(engine, binding)) {
        return VN_OK;
    }
    engine.commands.NoteBackpressure();
    return VN_BACKPRESSURE;
}

std::size_t FindParkedEffectIndex(const harken::ParkRecord& rec,
                                  std::uint32_t slot) {
    for (std::size_t i = 0; i < rec.effects.size(); ++i) {
        if (rec.effects[i].slot == slot) {
            return i;
        }
    }
    return rec.effects.size();
}

// Attempts to return a parked voice: compiles a Play at its virtual offset,
// re-applies the captured parameter state (base, spatial, emitter, Variable
// bindings, API-direct targets, and the effect chain — type, committed
// params, bypass) to the new render slot, and rebinds the ledger entry (keeping
// the public handle). Subject to normal capacity and steal policy (spec §6),
// command room, and effect-instance availability; returns false to keep the
// voice parked and retry next tick. Only DSP state — resampler history, effect
// delay/filter memory — is not preserved: a return is a fresh start at the
// virtual offset, so re-staged effects begin with clean internal state.
bool ParkedEffectMatches(const harken::ParkRecord& rec, const harken::EffectParamLocator& locator) {
    for (const auto& effect : rec.effects)
        if (effect.slot == locator.slot && effect.type == locator.effectType &&
            locator.paramIndex < harken::EffectParamCount(effect.type)) return true;
    return false;
}

bool CaptureParkedReadCut(harken::Engine& engine, const harken::ParkRecord& rec,
                         VnVoiceHandle publicHandle, NativeReadCutPreparation& cut) {
    bool needed = !rec.bindings.empty();
    for (const auto& inst : rec.bindingInstances) {
        const auto* def = engine.bindings.Find(inst.definitionId);
        needed = needed || (def != nullptr && def->sourceKind == harken::BindingSourceKind::Variable);
    }
    engine.bindings.ForEachVoiceEffectInstanceForHandle(publicHandle, [&](const auto&, const auto& def) {
        needed = needed || (def.sourceKind == harken::BindingSourceKind::Variable &&
            ParkedEffectMatches(rec, harken::UnpackEffectParamLocator(def.targetId)));
    });
    if (!needed) return true;
    const auto emitter = engine.emitters.IsLive(rec.stateEmitter) ? rec.stateEmitter : 0u;
    if (!cut.Capture(emitter)) return false;
    for (const auto& binding : rec.bindings) {
        float input = 0;
        if (cut.reader.Read(binding.variableId, &input) == harken::VariableReadCutValueStatus::Failed) return false;
    }
    for (const auto& inst : rec.bindingInstances)
        if (!cut.ReadBinding(inst.definitionId)) return false;
    bool valid = true;
    engine.bindings.ForEachVoiceEffectInstanceForHandle(publicHandle, [&](const auto&, const auto& def) {
        if (def.sourceKind != harken::BindingSourceKind::Variable ||
            !ParkedEffectMatches(rec, harken::UnpackEffectParamLocator(def.targetId))) return;
        float input = 0;
        valid = valid && cut.reader.Read(def.variableId, &input) != harken::VariableReadCutValueStatus::Failed;
    });
    return valid;
}

std::uint32_t ParkedEffectTargetCount(const harken::Engine& engine,
                                    const harken::ParkRecord& rec, VnVoiceHandle publicHandle) {
    std::array<bool, harken::kMaxFxSlotsPerVoice * harken::kMaxEffectParamCount> targets{};
    engine.bindings.ForEachVoiceEffectInstanceForHandle(publicHandle, [&](const auto&, const auto& def) {
        const auto locator = harken::UnpackEffectParamLocator(def.targetId);
        if (def.sourceKind == harken::BindingSourceKind::Variable && ParkedEffectMatches(rec, locator))
            targets[locator.slot * harken::kMaxEffectParamCount + locator.paramIndex] = true;
    });
    return static_cast<std::uint32_t>(std::count(targets.begin(), targets.end(), true));
}

bool PrimeParkedEffectBindings(harken::Engine& engine, const harken::ParkRecord& rec,
                              VnVoiceHandle publicHandle, VnVoiceHandle render,
                              AdmittedCommandWriter& writer, const harken::VariableReadCutReader* reader) {
    constexpr auto kCapacity = harken::kMaxFxSlotsPerVoice * harken::kMaxEffectParamCount;
    std::array<double, kCapacity> contributions{};
    std::array<float, kCapacity> resolved{};
    std::array<bool, kCapacity> active{};
    bool valid = true;
    engine.bindings.ForEachVoiceEffectInstanceForHandle(publicHandle, [&](const auto&, const auto& def) {
        const auto locator = harken::UnpackEffectParamLocator(def.targetId);
        if (!valid || def.sourceKind != harken::BindingSourceKind::Variable || !ParkedEffectMatches(rec, locator)) return;
        const auto* meta = harken::FindEffectParamMeta(locator.effectType, locator.paramIndex);
        if (meta == nullptr) return;
        const auto index = locator.slot * harken::kMaxEffectParamCount + locator.paramIndex;
        if (!active[index]) {
            active[index] = true;
            contributions[index] = meta->neutral;
        }
        float input = 0;
        bool hasInput = false;
        if (reader != nullptr) {
            const auto status = reader->Read(def.variableId, &input);
            if (status == harken::VariableReadCutValueStatus::Failed) { valid = false; return; }
            hasInput = status == harken::VariableReadCutValueStatus::Value;
        } else {
            hasInput = engine.params.ScopedVariableValue(&engine.emitters, engine.params.EmitterHandleOf(render),
                def.variableId, &input);
        }
        if (hasInput) {
            const auto contribution = def.Evaluate(input);
            if (meta->combine == harken::EffectParamCombine::Multiply) contributions[index] = static_cast<float>(contributions[index]) * contribution;
            else contributions[index] = harken::AddFiniteContributions(contributions[index], contribution);
        }
    });
    if (!valid) return false;
    for (const auto& effect : rec.effects) {
        const auto count = harken::EffectParamCount(effect.type);
        for (std::uint32_t param = 0; param < count; ++param) {
            const auto index = effect.slot * harken::kMaxEffectParamCount + param;
            if (active[index] && !engine.effectParamTargets.PrimeContribution(
                    harken::EffectParamTargetStore::Scope::Voice, render, effect.slot, param,
                    effect.type, contributions[index], &resolved[index])) return false;
        }
    }
    for (const auto& effect : rec.effects) {
        std::array<float, harken::kMaxEffectParamCount> fullParams{};
        const auto count = harken::EffectParamCount(effect.type);
        for (std::uint32_t param = 0; param < count; ++param)
            fullParams[param] = engine.effectParamTargets.LastCommitted(
                harken::EffectParamTargetStore::Scope::Voice, render, effect.slot, param);
        for (std::uint32_t param = 0; param < count; ++param) {
            const auto index = effect.slot * harken::kMaxEffectParamCount + param;
            if (!active[index]) continue;
            harken::CommandRecord command{};
            if (!MakeEffectParamCommand(engine, harken::EffectParamTargetStore::Scope::Voice,
                    render, effect.slot, param, resolved[index], effect.type, &command,
                    fullParams.data(), count) || !writer.Push(command)) return false;
        }
    }
    return true;
}

std::uint32_t ParkReturnCommandDemand(harken::Engine& engine,
                                      const harken::ParkRecord& rec, VnVoiceHandle publicHandle) {
    std::uint32_t needed = 2; // play plus spatialization mix
    needed += SpatialStartCommandDemand(rec.spatial.spatialized,
                                         rec.spatial.attenuationId != VnObjectId{});
    needed += static_cast<std::uint32_t>(rec.apiDirect.size());
    std::uint32_t mask = 0;
    for (const harken::ParamSystem::BindingState& binding : rec.bindings) {
        if (binding.targetId < harken::kBuiltinTargetCount) {
            mask |= (1u << binding.targetId);
        }
    }
    for (const harken::ParamSystem::InstanceState& instance :
         rec.bindingInstances) {
        const harken::BindingTable::Definition* def =
            engine.bindings.Find(instance.definitionId);
        if (def != nullptr && def->scopeKind == harken::kTargetScopeVoice &&
            def->targetId < harken::kBuiltinTargetCount) {
            mask |= (1u << def->targetId);
        }
    }
    while (mask != 0) {
        mask &= mask - 1u;
        ++needed;
    }
    needed += static_cast<std::uint32_t>(rec.effects.size());
    needed += rec.facts.hasTonePreset ? 4u : 0u;
    needed += ParkedEffectTargetCount(engine, rec, publicHandle);
    for (std::uint32_t slot = 0;
         slot < engine.config.fxSlotsPerVoice &&
         slot < rec.effectBypass.size();
         ++slot) {
        needed += rec.effectBypass[slot] ? 1u : 0u;
    }
    return needed;
}

bool TryReturnParked(harken::Engine& engine, std::uint32_t ledgerSlot,
                     VnVoiceHandle publicHandle, bool* bankBlocked) {
    if (bankBlocked != nullptr) {
        *bankBlocked = false;
    }
    harken::ParkRecord& rec = engine.parkRecords[ledgerSlot];
    SampleParkedSource(engine, rec);
    if (engine.variables.AdmissionClosed()) {
        if (bankBlocked != nullptr) {
            *bankBlocked = true;
        }
        return false;
    }
    const bool streamReturn = rec.facts.isStream;
    if (streamReturn &&
        rec.state != harken::ParkRecord::State::StreamResumeReady) {
        return false;
    }
    if (!harken::PrepareVoiceBindings(engine, rec.preparedBindings,
            rec.bindings.size() + rec.bindingInstances.size())) return false;
    const auto recyclePreparedEffects = [&]() {
        CancelPreparedParkReturn(engine, rec);
    };
    const auto prepareEffects = [&](VnVoiceHandle renderHandle) {
        if (rec.returnEffectsPrepared &&
            rec.returnPreparedRenderHandle == renderHandle) {
            return PrepareFutureVoiceSends(engine, renderHandle, rec.voiceSends, rec.preparedSends) == VN_OK;
        }
        if (rec.returnEffectsPrepared) {
            recyclePreparedEffects();
        }
        engine.effectBank.DrainRetire();
        for (const harken::CapturedEffect& cap : rec.effects) {
            const harken::EffectInstanceRef ref =
                engine.effectBank.Acquire(cap.type, cap.identity);
            if (ref.type == harken::kEffectTypeNone) {
                recyclePreparedEffects();
                return false;
            }
            const std::uint32_t index = rec.returnEffectCount++;
            rec.returnEffectRefs[index] = ref;
            if (!engine.effectParamTargets.PrepareInstalledEffectSeed(
                    harken::EffectParamTargetStore::Scope::Voice,
                    static_cast<std::uint64_t>(renderHandle), cap.slot,
                    cap.type, cap.params.data(),
                    harken::EffectParamCount(cap.type),
                    &rec.returnSeedTokens[index])) {
                recyclePreparedEffects();
                return false;
            }
        }
        rec.returnPreparedRenderHandle = renderHandle;
        rec.returnEffectsPrepared = true;
        if (PrepareFutureVoiceSends(engine, renderHandle, rec.voiceSends, rec.preparedSends) != VN_OK) {
            recyclePreparedEffects();
            return false;
        }
        return true;
    };
    harken::VoiceManager::FreeRender target;
    VnVoiceHandle claimedVictim = 0;
    const bool hasClaim = !streamReturn &&
        engine.voiceManager.ClaimFor(publicHandle, &claimedVictim);
    if (streamReturn) {
        if (!FindUnclaimedFreeRender(engine, &target) ||
            engine.streams.FreeSlotCount() <=
                engine.pendingStreamReservations) {
            return false;
        }
    } else if (hasClaim) {
        if (!FindRenderForClaimant(engine, publicHandle, &target)) {
            return false;
        }
    } else {
        harken::VoiceManager::RenderRequest request;
        request.kind = harken::VoiceManager::RequestKind::ParkedReturn;
        request.publicHandle = publicHandle;
        request.ledgerSlot = ledgerSlot;
        request.priority = rec.facts.priority;
        request.audibilityDb = ParkedMetricDb(engine, rec);
        request.residency =
            harken::VoiceManager::Residency::ApproximateParkingAllowed;
        harken::VoiceManager::Decision decision;
        if (!DecideRenderAdmission(engine, request,
                                   /*virtualCapacityAvailable=*/false,
                                   &decision) ||
            decision.kind == harken::VoiceManager::DecisionKind::Refuse) {
            return false;
        }
        if (decision.kind ==
            harken::VoiceManager::DecisionKind::UseFreeRender) {
            target.available = true;
            target.slot = decision.renderSlot;
            target.generation = decision.renderGeneration;
        } else {
        // Return is subject to capacity and steal policy (spec §6). Refuse
        // policy: stay parked (the caller counts the refusal).
        // A steal this return already issued may still be resolving: while the
        // victim occupies its slot, wait rather than steal a second voice. If
        // the victim freed but the slot was taken by another voice, the steal is
        // spent — clear it and issue a fresh one this tick.
        // Preflight both the victim stop and the claimant's complete future
        // return batch before publishing the claim.
        const VnVoiceHandle victim = decision.victimRenderHandle;
        if (PreflightStreamVictimCompletion(engine, victim) ==
            StreamVictimCompletionGuard::CompletionGuarded) {
            return false;
        }
        if (!AdmitCommandBatch(
                engine, ParkReturnCommandDemand(engine, rec, publicHandle) + 1u)) {
            return false;
        }
        // Same victim selection a fresh raw-Voice start uses, with this
        // voice's own priority. No eligible victim (all higher priority): stay parked.
        const std::uint32_t futureGeneration =
            harken::VoiceManager::SuccessorGeneration(victim);
        const VnVoiceHandle futureRender =
            (static_cast<VnVoiceHandle>(futureGeneration) << 32u) |
            static_cast<std::uint32_t>(victim);
        if (!prepareEffects(futureRender)) {
            return false;
        }
        if (!engine.voices.PrepareSlotWorkingSet(static_cast<std::uint32_t>(victim),
                rec.facts.view.channelCount, rec.facts.resampleProfile)) {
            recyclePreparedEffects();
            return false;
        }
        const StreamVictimWaitResult waitResult =
            TryWaitStreamVictim(engine, victim, publicHandle);
        if (waitResult == StreamVictimWaitResult::Refused) {
            recyclePreparedEffects();
            return false;
        }
        if (waitResult == StreamVictimWaitResult::NotApplicable) {
            if (!engine.voiceManager.PublishClaim(victim, publicHandle)) {
                recyclePreparedEffects();
                return false;
            }
            engine.ledger.MarkStolen(victim);
            ++engine.voiceStolenCount;
            harken::CommandRecord stop{};
            stop.opcode = harken::kOpcodeStop;
            stop.payload.stop.handle = victim;
            stop.payload.stop.fadeFrames = engine.config.blockFrames;
            (void)engine.commands.TryPush(stop);
        }
        // The slot frees once the audio thread applies the declick; the return
        // completes on a later tick through the free-slot path below. Deferred-
        // start machinery does not apply — the parked record itself is the
        // pending state.
        return false;
        }
    }
    const auto needed = ParkReturnCommandDemand(engine, rec, publicHandle);
    if (!AtomicBatchFitsCapacities(engine, needed) ||
        !AdmitCommandBatch(engine, needed)) {
        return false;
    }
    harken::StreamManager::StreamFacts resumeStreamFacts;
    std::uint32_t resumeStreamSlot = 0;
    if (streamReturn &&
        (!engine.streams.FactsForFileIndex(
             rec.facts.streamFileIndex, &resumeStreamFacts) ||
         engine.streams.FreeSlotCount() <=
             engine.pendingStreamReservations ||
         !engine.streams.PeekPreparedFreeSlot(resumeStreamFacts.channelCount, &resumeStreamSlot))) {
        return false;
    }
    const VnVoiceHandle expectedRender =
        (static_cast<VnVoiceHandle>(target.generation) << 32u) |
        target.slot;
    if (!prepareEffects(expectedRender)) {
        return false;
    }
    NativeReadCutPreparation variableCut{&engine};
    if (!CaptureParkedReadCut(engine, rec, publicHandle, variableCut) || !variableCut.PrepareSources()) {
        if (bankBlocked != nullptr) *bankBlocked = true;
        return false;
    }
    VnVoiceHandle newRender = 0;
    struct ParkReturnPreparationGuard {
        harken::Engine& engine;
        harken::ParkRecord& rec;
        VnVoiceHandle& render;
        std::uint32_t reservedTargets;
        bool transferredTargets = false;
        bool armed = true;
        ~ParkReturnPreparationGuard() {
            if (!armed || render == 0) return;
            engine.params.ReleaseVoice(render);
            if (transferredTargets && reservedTargets != 0) {
                const bool restored = engine.propertyPublisher.TryGrowWorstCase(reservedTargets, &engine.logicLogRing);
                assert(restored);
                (void)restored;
            }
            engine.spatial.NoteVoiceEnded(render);
            engine.effectParamTargets.ClearObject(harken::EffectParamTargetStore::Scope::Voice,
                render, static_cast<std::uint32_t>(render >> 32));
            CancelPreparedParkReturn(engine, rec);
            const auto slot = static_cast<std::uint32_t>(render);
            if (slot < engine.effectSlotTypes.size()) {
                engine.effectSlotTypes[slot].fill(harken::kEffectTypeNone);
                engine.voiceEffectInstanceRefs[slot].fill(harken::EffectInstanceRef{});
            }
            if (slot < engine.effectSlotConfig.size())
                engine.effectSlotConfig[slot].fill(harken::Engine::VoiceEffectSlotConfig{});
            ResetVoiceSendMirror(engine, slot);
            const bool cancelled = engine.voices.CancelPreparedVoice(render);
            assert(cancelled);
            (void)cancelled;
        }
    } preparationGuard{engine, rec, newRender, rec.instanceReservedTargets};
    const std::uint32_t activeLoopCount =
        rec.facts.loopCount > 1u ? rec.loopsRemaining
                                 : rec.facts.loopCount;
    VnResult r = VN_OK;
    if (streamReturn) {
        const std::uint64_t prebufferFrames64 =
            (static_cast<std::uint64_t>(engine.config.prebufferMs) *
                 resumeStreamFacts.sampleRate +
             999) /
            1000;
        const std::uint32_t prebufferFrames =
            static_cast<std::uint32_t>(std::min<std::uint64_t>(
                prebufferFrames64,
                engine.streams.RingFrames()));
        r = engine.voices.PlayStream(
            engine.streams.RingOf(resumeStreamSlot),
            resumeStreamFacts.channelCount,
            resumeStreamFacts.sampleRate, prebufferFrames,
            static_cast<float>(rec.facts.baseVolumeDb),
            rec.streamParkToken.IsValid()
                ? rec.resolvedPitchRatio
                : rec.facts.basePitchRatio,
            rec.facts.busIndex,
            rec.spatial.spatialized, rec.spatial.posX,
            rec.spatial.posY, rec.spatial.posZ,
            harken::ResolvePanGains(engine.config.mixChannelLayout,
                                   0.0f),
            rec.streamResumeFrame,
            resumeStreamFacts.frameCount,
            rec.facts.loopStartFrame, rec.facts.loopEndFrame,
            activeLoopCount, rec.facts.resampleProfile, &newRender,
            rec.facts.busGeneration,
            target.slot, target.generation,
            rec.streamParkToken.IsValid()
                ? &rec.streamParkToken
                : nullptr, rec.facts.outputBusVolumeDb, true);
    } else {
        r = engine.voices.Play(
            rec.facts.view, static_cast<float>(rec.facts.baseVolumeDb),
            rec.facts.basePitchRatio, rec.facts.busIndex,
            rec.spatial.spatialized, rec.spatial.posX,
            rec.spatial.posY, rec.spatial.posZ,
            harken::ResolvePanGains(engine.config.mixChannelLayout,
                                   0.0f),
            rec.facts.loopStartFrame, rec.facts.loopEndFrame,
            activeLoopCount, rec.facts.resampleProfile, &newRender,
            rec.facts.busGeneration,
            target.slot, target.generation, true, rec.facts.outputBusVolumeDb);
    }
    if (r != VN_OK) {
        recyclePreparedEffects();
        engine.voiceManager.ReleaseClaim(publicHandle);
        return false;
    }
    if (streamReturn) {
        std::uint64_t streamRingToken = 0;
        const VnResult activated = engine.streams.ActivateSlot(
            resumeStreamSlot, rec.facts.streamFileIndex,
            rec.streamResumeFrame,
            rec.facts.loopStartFrame, rec.facts.loopEndFrame,
            activeLoopCount, &streamRingToken);
        if (activated != VN_OK ||
            !engine.voices.BindStreamRingToken(
                newRender, engine.streams.RingOf(resumeStreamSlot),
                streamRingToken)) {
            return false;
        }
    }
    (void)engine.voices.BindMonitorControl(newRender, engine.ledger.ArmMonitorControl(ledgerSlot, newRender));
    AdmittedCommandWriter commands(engine, needed,
                                   harken::PlayLedBatchKind::ParkReturn);
    harken::CommandRecord play{};
    play.opcode = harken::kOpcodePlay;
    play.payload.play.handle = newRender;
    play.payload.play.sourceIdentity = publicHandle;
    play.payload.play.sourceStartFrame =
        streamReturn ? 0
                     : static_cast<std::uint64_t>(rec.virtualCursor);
    (void)commands.Push(play);

    const VnEmitterHandle em = engine.emitters.IsLive(rec.stateEmitter)
                                   ? rec.stateEmitter : 0u;
    const VnEmitterHandle spatialEmitter = engine.emitters.Context(em).spatialEmitter;
    engine.params.OnVoiceStarted(newRender,
                                 static_cast<float>(rec.facts.baseVolumeDb),
                                 rec.facts.basePitchRatio, em);
    engine.voicePlayFacts[static_cast<std::uint32_t>(newRender)].outputBusVolumeDb =
        rec.facts.outputBusVolumeDb;
    // OnVoiceStarted reset the tone bases to defaults; a returning recipe
    // voice re-installs its authored preset into this same admitted batch
    // (the "+4 tone" reservation above), exactly as a fresh start does.
    if (rec.facts.hasTonePreset) {
        ApplyTonePresetAndPrime(engine, newRender, rec.facts.tonePreset,
                                commands);
    }
    engine.spatial.OnVoiceStarted(newRender, rec.spatial.spatialized,
                                  rec.spatial.posX, rec.spatial.posY,
                                  rec.spatial.posZ, spatialEmitter);
    engine.spatial.RestoreVoiceSource(newRender, {
        rec.spatial.posX, rec.spatial.posY, rec.spatial.posZ,
        rec.spatial.fwdX, rec.spatial.fwdY, rec.spatial.fwdZ,
        rec.spatial.emitterDistanceScale});
    engine.spatial.SetVoiceDistanceScale(newRender,
                                         rec.spatial.distanceScale);
    engine.spatial.SetVoiceSpatializationMix(
        newRender, rec.spatial.spatializationMix);
    harken::CommandRecord mixCommand{};
    mixCommand.opcode = harken::kOpcodeSetVoiceSpatialScalar;
    mixCommand.payload.setVoiceSpatialScalar.handle = newRender;
    mixCommand.payload.setVoiceSpatialScalar.value =
        rec.spatial.spatializationMix;
    mixCommand.payload.setVoiceSpatialScalar.kind =
        harken::kSpatialScalarKindSpatializationMix;
    (void)commands.Push(mixCommand);
    if (rec.spatial.attenuationId != VnObjectId{}) {
        if (engine.spatial.BindVoice(newRender, rec.spatial.attenuationId,
                                      rec.spatial.attenuationGeneration) != VN_OK) return false;
    }
    // Re-apply the captured orientation for a detached spatialized voice.
    // OnVoiceStarted seeded the mirror with the default forward, so without this
    // a returning cone voice would render a wrong cone attenuation. An attached
    // voice instead takes its orientation from the emitter fan-out each tick, so
    // only the detached case needs the explicit re-apply.
    if (rec.spatial.spatialized && spatialEmitter == 0) {
        VnVec3 forward;
        forward.x = rec.spatial.fwdX;
        forward.y = rec.spatial.fwdY;
        forward.z = rec.spatial.fwdZ;
        (void)engine.spatial.SetVoiceOrientation(newRender, forward);
    }
    // Re-register raw Variable bindings (curve copies — the M1
    // engine-internal wiring), and re-apply binding instances BY IDENTITY
    // against the current definition revisions (section 5.6): a Replace
    // that landed while the voice was parked is what the returned voice
    // evaluates. Their resolved values are primed into this same batch
    // below, so the first rendered block already carries them.
    std::size_t bindingIndex = 0;
    for (const harken::ParamSystem::BindingState& b : rec.bindings) {
        if (!engine.params.BindVoiceTarget(b.variableId, newRender, b.targetId, b.curve,
                &rec.preparedBindings[bindingIndex++], true)) {
            NoteOnsetBindFailure(engine);
            return false;
        }
    }
    // The park hold releases here and the re-binds grow back into that
    // room (single-threaded swap), so re-application by identity cannot
    // fail the capacity gate; a refusal that still fires is booked
    // loudly, never dropped in silence.
    if (rec.instanceReservedTargets > 0) {
        engine.propertyPublisher.ShrinkWorstCase(rec.instanceReservedTargets);
        preparationGuard.transferredTargets = true;
    }
    for (const harken::ParamSystem::InstanceState& inst :
         rec.bindingInstances) {
        auto& preparation = rec.preparedBindings[bindingIndex++];
        const harken::BindingTable::Definition* def =
            engine.bindings.Find(inst.definitionId);
        if (def == nullptr || def->scopeKind != harken::kTargetScopeVoice) {
            continue;
        }
        if (engine.params.BindVoiceInstance(engine.bindings.ViewOf(*def),
                                            newRender,
                                            inst.attachmentObjectId,
                                            inst.viaApply, &preparation, true) !=
            harken::ParamSystem::InstanceBindResult::Ok) {
            NoteOnsetBindFailure(engine);
            return false;
        }
    }
    // Re-apply every API-direct target through the shared command translation so
    // SetApiDirect and its audio-thread command remain one atomic logic action.
    for (const harken::ParamSystem::ApiDirectState& a : rec.apiDirect) {
        harken::ParamCommit commit;
        commit.handle = newRender;
        commit.targetId = a.targetId;
        commit.resolved =
            engine.params.SetApiDirect(newRender, a.targetId, a.value);
        commit.pan2d = engine.params.ReduceWithSlot(
            newRender, harken::kTargetVoicePan, harken::kSlotAttenuation, 0.0f);
        commit.rampMs = 0;
        harken::CommandRecord command;
        if (MakeParamCommand(engine, commit, &command)) {
            (void)commands.Push(command);
        }
    }
    // First-block correctness for the return (section 5.6): evaluate the
    // re-applied bindings, instances and spatial state now and push their resolved
    // values into this admitted batch — the returned voice's first block
    // renders with current binding state (a replaced curve included),
    // not with a one-tick hole. Values equal to the published base
    // need no command. An illegal initial volume abandons the unpublished
    // return batch and leaves the voice parked.
    std::uint32_t spatialInitialTargets = 0;
    if (engine.spatial.EvaluateVoice(newRender, engine.params, engine.emitters,
                                     &spatialInitialTargets) != VN_OK) return false;
    if (!PushPrimedInitialValuesWith(engine, newRender, commands, variableCut.Reader(),
                                     false, spatialInitialTargets)) return false;

    const std::uint32_t newSlot = static_cast<std::uint32_t>(newRender);
    if (newSlot < engine.voiceOriginPlayable.size()) {
        engine.voiceOriginPlayable[newSlot] = rec.facts.originPlayable;
    }
    if (newSlot < engine.effectSlotTypes.size()) {
        engine.effectSlotTypes[newSlot].fill(harken::kEffectTypeNone);
        engine.voiceEffectInstanceRefs[newSlot].fill(
            harken::EffectInstanceRef{});
    }
    if (newSlot < engine.effectSlotConfig.size()) {
        engine.effectSlotConfig[newSlot].fill(
            harken::Engine::VoiceEffectSlotConfig{});
    }
    // Release any prior voice's send mirror on the fresh render slot before the
    // captured sends repopulate it below.
    ResetVoiceSendMirror(engine, newSlot);
    // Re-apply per-slot bypass BEFORE installing effects. On the fresh render
    // slot each bypassed slot is still empty, so the bypass command settles its
    // mix directly to the target (no ramp); the effect install that follows
    // keeps that settled mix, so a returning bypassed effect is dry from the
    // first block — matching the live "bypass while empty, then install" path.
    // Installing first would arm a one-block wet->dry ramp and leak a wet block.
    for (std::uint32_t s = 0;
         s < engine.config.fxSlotsPerVoice && s < rec.effectBypass.size(); ++s) {
        if (!rec.effectBypass[s]) {
            continue;
        }
        harken::CommandRecord byp{};
        byp.opcode = harken::kOpcodeSetVoiceEffectBypass;
        byp.payload.setVoiceEffectBypass.handle = newRender;
        byp.payload.setVoiceEffectBypass.slot = s;
        byp.payload.setVoiceEffectBypass.bypass = 1u;
        (void)commands.Push(byp);
        if (newSlot < engine.effectSlotConfig.size()) {
            engine.effectSlotConfig[newSlot][s].bypass = true;
        }
    }
    // Then re-stage the captured effect chain using the pre-acquired instances:
    // reset each (clean DSP state — the spec's "fresh start at the virtual
    // offset"), apply the committed parameters, install it, mirror the config.
    // Command room (installs + bypasses) was verified above.
    for (std::uint32_t i = 0; i < rec.returnEffectCount; ++i) {
        const harken::CapturedEffect& cap = rec.effects[i];
        const harken::EffectInstanceRef ref = rec.returnEffectRefs[i];
        void* state = engine.effectBank.StateFor(ref.type, ref.poolIndex);
        harken::InsertEffect built = harken::BuildEffect(ref.type, state);
        if (built.reset != nullptr) {
            built.reset(state);
        }
        if (built.setParam != nullptr) {
            const std::uint32_t count = harken::EffectParamCount(cap.type);
            for (std::uint32_t p = 0; p < count; ++p) {
                built.setParam(state, p, cap.params[p]);
            }
        }
        harken::CommandRecord install{};
        install.opcode = harken::kOpcodeSetVoiceEffect;
        install.payload.setVoiceEffect.handle = newRender;
        install.payload.setVoiceEffect.slot = cap.slot;
        install.payload.setVoiceEffect.effectType = cap.type;
        install.payload.setVoiceEffect.poolIndex = ref.poolIndex;
        install.payload.setVoiceEffect.poolGeneration = ref.generation;
        (void)commands.Push(install);
        if (newSlot < engine.effectSlotTypes.size()) {
            engine.effectSlotTypes[newSlot][cap.slot] = cap.type;
            engine.voiceEffectInstanceRefs[newSlot][cap.slot] = ref;
            engine.effectSlotConfig[newSlot][cap.slot].params = cap.params;
        }
        engine.effectParamTargets.CommitPreparedInstalledEffectSeed(
            &rec.returnSeedTokens[i]);
    }
    // Retarget the parked voice's effect-parameter binding apply-instances onto
    // the fresh render slot. The effects above were re-seeded first, so each
    // binding composes on its restored base. These instances kept their pool
    // slots across the park (the held reservation), so this is a pure retarget
    // that never allocates and cannot be refused — the reservation guarantees
    // the restore is all-or-nothing.
    if (!PrimeParkedEffectBindings(engine, rec, publicHandle, newRender, commands, variableCut.Reader())) return false;
    if (InstallFutureVoiceSends(engine, newRender, rec.voiceSends, rec.preparedSends) != VN_OK) return false;
    if (commands.Overflowed() || commands.Prepare() != VN_OK ||
        !variableCut.BindVoice(newRender) || !engine.voices.CommitPreparedVoice(newRender)) return false;
    engine.params.CommitStagedVoiceBindings(newRender);
    rec.preparedBindings.clear();
    variableCut.Commit();
    engine.bindings.ReturnVoiceEffectInstances(rec.parkedRenderHandle, newRender, em);
    if (rec.recipeBindingCount != 0) {
        const bool activated = engine.bindings.ActivateReservedVoiceEffectInstances(publicHandle, newRender, em);
        assert(activated);
        (void)activated;
    }
    engine.voiceManager.ReleaseClaim(publicHandle);
    rec.instanceReservedTargets = 0;
    for (std::uint32_t i = 0; i < rec.returnEffectCount; ++i)
        engine.effectBank.PublishInstalled(rec.returnEffectRefs[i]);
    rec.returnEffectCount = 0;
    rec.returnPreparedRenderHandle = 0;
    rec.returnEffectsPrepared = false;
    const harken::StreamManager::StreamFacts recordedStreamFacts =
        streamReturn ? resumeStreamFacts
                     : harken::StreamManager::StreamFacts{};
    RecordPlayFacts(engine, newRender, rec.facts.originPlayable,
                    rec.facts.leaf,
                    streamReturn, rec.facts.view, recordedStreamFacts,
                    rec.facts.busIndex,
                    rec.facts.loopStartFrame, rec.facts.loopEndFrame,
                    rec.facts.loopCount,
                    static_cast<float>(rec.facts.baseVolumeDb),
                    rec.facts.basePitchRatio, rec.facts.resampleProfile,
                    rec.facts.priority,
                    rec.recipeBindingStorage, rec.recipeBindingCount,
                    rec.facts.hasTonePreset ? &rec.facts.tonePreset
                                            : nullptr,
                    rec.facts.outputBusVolumeDb);

    commands.Publish();
    variableCut.ReleaseCalendar();
    preparationGuard.armed = false;
    engine.ledger.ReturnPark(ledgerSlot, newRender);
    if (rec.heldStreamRef) {
        engine.streams.ReleasePendingRef(rec.facts.streamFileIndex);
        rec.heldStreamRef = false;
    }
    if (rec.streamParkToken.IsValid()) {
        engine.voices.ReleaseParkOwnedToken(rec.streamParkToken);
        rec.streamParkToken = {};
    }
    if (rec.heldPcmRef && rec.facts.view.useCount != nullptr) {
        rec.facts.view.useCount->fetch_sub(1, std::memory_order_release);
    }
    rec.streamResumeFrame = 0;
    rec.active = false;

    VnNotification ev{};
    ev.type = VN_NOTIFY_VOICE_RETURNED;
    ev.voiceHandle = publicHandle;
    engine.logicNotifications.Push(ev);
    ++engine.voiceReturnedCount;
    return true;
}

void LogLogicAllocFailure(harken::Engine& engine,
                          harken::detail::LogicAllocSite site,
                          std::uint64_t object) noexcept {
    harken::LogRecord record{};
    record.level = VN_LOG_ERROR;
    record.code = harken::kLogCodeLogicAllocFailure;
    record.arg0 = static_cast<std::uint64_t>(site);
    record.arg1 = object;
    engine.logicLogRing.Push(record);
}

// Advances one finite PCM timeline without work proportional to the number of
// crossed loop seams. loopsRemaining includes the traversal in progress.
bool AdvanceFiniteParkedTimeline(harken::ParkRecord& rec, double advance) {
    assert(rec.facts.loopCount > 1u);
    assert(rec.loopsRemaining > 0u);
    const std::uint64_t spanFrames =
        rec.facts.loopEndFrame - rec.facts.loopStartFrame;
    assert(spanFrames > 0u);
    const double loopStart =
        static_cast<double>(rec.facts.loopStartFrame);
    const double roundedLoopEnd =
        static_cast<double>(rec.facts.loopEndFrame);
    const double sourceEnd =
        static_cast<double>(rec.facts.sourceFrameCount);
    const double span = static_cast<double>(spanFrames);

    if (rec.loopsRemaining == 1u) {
        if (advance >= sourceEnd - rec.virtualCursor) {
            rec.virtualCursor = sourceEnd;
            return true;
        }
        rec.virtualCursor += advance;
        return false;
    }

    double firstDistance = 0.0;
    if (rec.virtualCursor < loopStart) {
        firstDistance = (loopStart - rec.virtualCursor) + span;
    } else {
        double offset = std::fmod(rec.virtualCursor - loopStart, span);
        if (offset < 0.0) {
            offset += span;
        }
        firstDistance = span - offset;
    }
    if (advance < firstDistance) {
        rec.virtualCursor += advance;
        return false;
    }

    advance -= firstDistance;
    --rec.loopsRemaining;
    rec.virtualCursor = loopStart;

    if (rec.loopsRemaining > 1u) {
        const std::uint32_t wrapCount = rec.loopsRemaining - 1u;
        const double wrapDistance =
            span * static_cast<double>(wrapCount);
        if (advance < wrapDistance) {
            const std::uint32_t completed =
                std::min(static_cast<std::uint32_t>(advance / span),
                         wrapCount - 1u);
            rec.loopsRemaining -= completed;
            rec.virtualCursor =
                loopStart + std::fmod(advance, span);
            if (rec.virtualCursor >= roundedLoopEnd) {
                rec.virtualCursor = loopStart;
            }
            return false;
        }
        advance -= wrapDistance;
        rec.loopsRemaining = 1u;
        rec.virtualCursor = loopStart;
    }

    if (advance >= sourceEnd - rec.virtualCursor) {
        rec.virtualCursor = sourceEnd;
        return true;
    }
    rec.virtualCursor += advance;
    return false;
}

double PendingRequestAudibility(harken::Engine& engine,
                                 harken::PendingStartRecord& rec,
                                 const harken::VariableReadCutReader* reader = nullptr) {
    float voiceDb = 0.0f;
    if (!TryPendingStartVoiceDb(engine, rec, &voiceDb, reader))
        return std::numeric_limits<double>::quiet_NaN();
    double metric = voiceDb;
    const VnEmitterHandle emitter =
        engine.emitters.IsLive(rec.emitterHandle) ? rec.emitterHandle : 0u;
    (void)engine.emitters.Pose(emitter, &rec.source);
    if (rec.spatialized && rec.hasAttenuation && rec.attenuationId != VnObjectId{}) {
        metric = harken::AddFiniteContributions(metric, engine.spatial.AttenuationVolumeDb(
            engine.emitters, rec.attenuationId, rec.source.posX, rec.source.posY, rec.source.posZ,
            rec.hasDistanceScale ? rec.distanceScale : 1.0f,
            rec.attenuationGeneration, rec.source.emitterDistanceScale));
    }
    return metric;
}

// A pending start is the deferred pass's business once its record is live and
// its onset gate has passed — but never while it is a staged install, whose
// publication belongs to its caller's commit alone.
bool PendingStartDueForService(const harken::Engine& engine,
                               const harken::PendingStartRecord& rec) {
    return rec.active && !rec.stagedInstall &&
           rec.dueFrame <= engine.serviceFrameClock;
}

PendingStartOutcome ServicePendingRenderRequest(harken::Engine& engine,
                                               std::uint32_t ledgerSlot) {
    harken::PendingStartRecord& rec = engine.pendingStarts[ledgerSlot];
    if (!PendingStartDueForService(engine, rec)) {
        return PendingStartOutcome::NotDue;
    }
    if (engine.variables.AdmissionClosed()) {
        return PendingStartOutcome::BankBlocked;
    }
    VnVoiceHandle claimedVictim = 0;
    const bool hasClaim =
        engine.voiceManager.ClaimFor(rec.publicHandle, &claimedVictim);
    if (hasClaim && engine.voices.Resolve(claimedVictim) != nullptr) {
        return PendingStartOutcome::Unavailable;
    }
    NativeReadCutPreparation variableCut{&engine};
    if (!variableCut.CapturePending(rec)) return PendingStartOutcome::BankBlocked;
    const auto* initialReader = variableCut.Reader();
    float voiceDb = 0;
    if (!TryPendingStartVoiceDb(engine, rec, &voiceDb, initialReader)) return PendingStartOutcome::BankBlocked;
    if (!VolumeStagesConvertible(voiceDb, rec.outputBusVolumeDb)) return PendingStartOutcome::InvalidInput;
    const std::uint32_t needed = PendingStartCommandDemand(engine, rec);
    if (!AtomicBatchFitsCapacities(engine, needed)) {
        return PendingStartOutcome::BatchTooLarge;
    }
    harken::VoiceManager::RenderRequest request;
    request.kind = harken::VoiceManager::RequestKind::Pending;
    request.publicHandle = rec.publicHandle;
    request.ledgerSlot = ledgerSlot;
    request.priority = rec.priority;
    request.audibilityDb = PendingRequestAudibility(engine, rec, initialReader);
    if (!std::isfinite(request.audibilityDb)) return PendingStartOutcome::BankBlocked;
    request.residency =
        rec.isStream ? harken::VoiceManager::Residency::RenderRequired
                     : harken::VoiceManager::Residency::
                           ApproximateParkingAllowed;
    const bool virtualAvailable =
        !rec.isStream &&
        engine.ledger.ParkedCount() <
            engine.config.voiceCapacity.Virtual();
    harken::VoiceManager::FreeRender target;
    if (hasClaim) {
        if (!FindRenderForClaimant(engine, rec.publicHandle, &target)) {
            return PendingStartOutcome::Unavailable;
        }
        const harken::VoiceManager::Decision decision =
            engine.voiceManager.Decide(
                request, engine.config.audibilityParkEnabled != 0,
                virtualAvailable, engine.config.parkThresholdDb,
                /*stealPolicy=*/0, target, nullptr, 0);
        if (decision.kind ==
            harken::VoiceManager::DecisionKind::DirectVirtual) {
            const DirectParkPendingResult parked =
                CommitDirectParkPending(engine, ledgerSlot, initialReader);
            return parked == DirectParkPendingResult::Parked
                       ? PendingStartOutcome::Parked
                       : parked == DirectParkPendingResult::CompletionGuarded
                             ? PendingStartOutcome::CompletionGuarded
                             : PendingStartOutcome::DeviceError;
        }
        if (decision.kind !=
            harken::VoiceManager::DecisionKind::UseFreeRender) {
            return PendingStartOutcome::NoRender;
        }
    } else {
        harken::VoiceManager::Decision decision;
        if (!DecideRenderAdmission(
                engine, request, virtualAvailable,
                &decision)) {
            return PendingStartOutcome::NoRender;
        }
        if (decision.kind ==
            harken::VoiceManager::DecisionKind::DirectVirtual) {
            const DirectParkPendingResult parked =
                CommitDirectParkPending(engine, ledgerSlot, initialReader);
            return parked == DirectParkPendingResult::Parked
                       ? PendingStartOutcome::Parked
                       : parked == DirectParkPendingResult::CompletionGuarded
                             ? PendingStartOutcome::CompletionGuarded
                             : PendingStartOutcome::DeviceError;
        }
        if (decision.kind ==
            harken::VoiceManager::DecisionKind::Refuse) {
            return PendingStartOutcome::NoRender;
        }
        if (decision.kind ==
            harken::VoiceManager::DecisionKind::UseFreeRender) {
            target.available = true;
            target.slot = decision.renderSlot;
            target.generation = decision.renderGeneration;
        } else {
            const VnVoiceHandle victim = decision.victimRenderHandle;
            if (PreflightStreamVictimCompletion(engine, victim) ==
                StreamVictimCompletionGuard::CompletionGuarded) {
                return PendingStartOutcome::CompletionGuarded;
            }
            if (!AdmitCommandBatch(engine, needed + 1u)) {
                return PendingStartOutcome::QueueFull;
            }
            const VnVoiceHandle futureRender =
                (static_cast<VnVoiceHandle>(
                     harken::VoiceManager::SuccessorGeneration(victim))
                 << 32u) |
                static_cast<std::uint32_t>(victim);
            if (!PreparePendingEffectSeeds(engine, rec, futureRender)) {
                return PendingStartOutcome::DeviceError;
            }
            if (!engine.voices.PrepareSlotWorkingSet(static_cast<std::uint32_t>(victim),
                    rec.isStream ? rec.streamFacts.channelCount : rec.view.channelCount,
                    rec.resampleProfile)) {
                CancelPendingEffectSeeds(engine, rec);
                return PendingStartOutcome::NoRender;
            }
            const StreamVictimWaitResult waitResult =
                TryWaitStreamVictim(engine, victim,
                                    rec.publicHandle);
            if (waitResult == StreamVictimWaitResult::Refused) {
                return PendingStartOutcome::NoRender;
            }
            if (waitResult ==
                StreamVictimWaitResult::NotApplicable) {
                if (!engine.voiceManager.PublishClaim(
                        victim, rec.publicHandle)) {
                    CancelPendingEffectSeeds(engine, rec);
                    return PendingStartOutcome::NoRender;
                }
                engine.ledger.MarkStolen(victim);
                ++engine.voiceStolenCount;
                harken::CommandRecord stop{};
                stop.opcode = harken::kOpcodeStop;
                stop.payload.stop.handle = victim;
                stop.payload.stop.fadeFrames =
                    engine.config.blockFrames;
                (void)engine.commands.TryPush(stop);
            }
            return PendingStartOutcome::StealArmed;
        }
    }
    if (!AdmitCommandBatch(engine, needed)) {
        return PendingStartOutcome::QueueFull;
    }
    const VnVoiceHandle targetRender =
        (static_cast<VnVoiceHandle>(target.generation) << 32u) |
        target.slot;
    if (!PreparePendingEffectSeeds(engine, rec, targetRender)) {
        return PendingStartOutcome::DeviceError;
    }
    return StartDeferredVoice(engine, ledgerSlot, target, needed, variableCut);
}

// Parks resident PCM voices, advances virtual timelines, ends finite voices at
// EOF, and returns voices that cross the hysteresis threshold.
void RunAudibilityPass(harken::Engine& engine) {
    harken::detail::LogicAllocCallScope backgroundAllocation;
    const bool parkingEnabled =
        engine.config.audibilityParkEnabled != 0;
    // Suspended audio-side lifecycle decisions are meaningless while their
    // commands cannot be consumed, so defer them until the first update after
    // Vn_Resume.
    if (engine.suspended) {
        return;
    }
    if (!parkingEnabled) {
        engine.voiceManager.ClearRequests();
        bool requestsComplete = true;
        engine.ledger.ForEachPending(
            [&](std::uint32_t ledgerSlot, VnVoiceHandle publicHandle) {
                if (!requestsComplete) {
                    return;
                }
                harken::PendingStartRecord& rec =
                    engine.pendingStarts[ledgerSlot];
                if (!PendingStartDueForService(engine, rec)) {
                    return;
                }
                if (engine.variables.AdmissionClosed()) {
                    return;
                }
                harken::VoiceManager::RenderRequest request;
                request.kind =
                    harken::VoiceManager::RequestKind::Pending;
                request.publicHandle = publicHandle;
                request.ledgerSlot = ledgerSlot;
                request.priority = rec.priority;
                request.audibilityDb =
                    PendingRequestAudibility(engine, rec);
                request.residency =
                    rec.isStream
                        ? harken::VoiceManager::Residency::RenderRequired
                        : harken::VoiceManager::Residency::
                              ApproximateParkingAllowed;
                if (!engine.voiceManager.AddRequest(request)) {
                    harken::LogRecord record{};
                    record.level = VN_LOG_ERROR;
                    record.code = 0x4D380002u;
                    record.arg0 = publicHandle;
                    engine.logicLogRing.Push(record);
                    requestsComplete = false;
                }
            });
        if (!requestsComplete) {
            engine.voiceManager.ClearRequests();
            return;
        }
        engine.voiceManager.SortRequests();
        for (const harken::VoiceManager::RenderRequest& request :
             engine.voiceManager.Requests()) {
            const PendingStartOutcome outcome =
                ServicePendingRenderRequest(engine, request.ledgerSlot);
            if (outcome == PendingStartOutcome::BatchTooLarge ||
                outcome == PendingStartOutcome::InvalidInput ||
                outcome == PendingStartOutcome::UnknownProfile) {
                CancelPendingStart(engine, request.ledgerSlot, 0);
            }
        }
        return;
    }
    const float threshold = engine.config.parkThresholdDb;
    const float returnThreshold = threshold + kParkReturnHysteresisDb;
    const std::uint32_t blockFrames =
        engine.config.blockFrames == 0 ? 1 : engine.config.blockFrames;

    auto& rows = engine.audibilityCursorRows;
    auto& parkedSlots = engine.audibilityParkedSlots;
    auto& parkedHandles = engine.audibilityParkedHandles;
    parkedSlots.clear();
    parkedHandles.clear();
    // Coherent snapshot of the per-slot source cursors (timeline authority).
    harken::SourceCursorMirror::Publication mirrorPublication{};
    const bool haveMirror =
        engine.sourceCursors.CaptureParking(rows.data(), rows.size(), &mirrorPublication);
    const std::uint64_t mirrorBlock = mirrorPublication.blockIndex;
    const std::uint64_t currentBlock = engine.serviceFrameClock / blockFrames;

    // Virtual time + return runs first. Each record owns its last advance frame,
    // and its cursor advances by that record's elapsed service time scaled by
    // pitch and the source/engine rate ratio.
    engine.voiceManager.ClearRequests();
    bool requestsComplete = true;
    if (parkingEnabled) {
        engine.ledger.ForEachParked(
            [&](std::uint32_t ledgerSlot, VnVoiceHandle publicHandle) {
                parkedSlots.push_back(ledgerSlot);
                parkedHandles.push_back(publicHandle);
            });
    }
    for (std::size_t k = 0; k < parkedSlots.size(); ++k) {
        const std::uint32_t ledgerSlot = parkedSlots[k];
        const VnVoiceHandle publicHandle = parkedHandles[k];
        harken::ParkRecord& rec = engine.parkRecords[ledgerSlot];
        if (!rec.active) {
            continue;
        }
        if (engine.variables.AdmissionClosed()) {
            continue;
        }
        NativeReadCutPreparation variableCut{&engine};
        if (!CaptureParkedReadCut(engine, rec, publicHandle, variableCut)) continue;
        if (rec.facts.isStream) {
            if (rec.state ==
                harken::ParkRecord::State::StreamAckPending) {
                continue;
            }
            harken::VoiceManager::RenderRequest request;
            request.kind =
                harken::VoiceManager::RequestKind::ParkedReturn;
            request.publicHandle = publicHandle;
            request.ledgerSlot = ledgerSlot;
            request.priority = rec.facts.priority;
            request.audibilityDb = ParkedMetricDb(engine, rec);
            request.residency =
                harken::VoiceManager::Residency::RenderRequired;
            if (!engine.voiceManager.AddRequest(request)) {
                harken::LogRecord record{};
                record.level = VN_LOG_ERROR;
                record.code = 0x4D380002u;
                record.arg0 = publicHandle;
                engine.logicLogRing.Push(record);
                requestsComplete = false;
                break;
            }
            continue;
        }
        const std::uint64_t delta =
            engine.serviceFrameClock - rec.lastAdvanceFrame;
#if !defined(HARKEN_RT_QUALIFICATION)
        if (harken::detail::parkedReadCutCapturedHook != nullptr)
            harken::detail::parkedReadCutCapturedHook(
                engine, variableCut.cut, harken::detail::parkedReadCutCapturedContext);
#endif
        // Section 5.6: re-evaluate the instance terms BEFORE advancing
        // the cursor and testing the metric, so this tick's advance runs
        // at the current resolved pitch and a Replace or Variable change
        // that makes the voice audible returns it on THIS pass.
        if (!ReevaluateParkedInstances(engine, rec, variableCut.Reader())) continue;
        rec.lastAdvanceFrame = engine.serviceFrameClock;
        double advance = 0.0;
        if (delta > 0 && rec.facts.sourceSampleRate > 0) {
            const double rateRatio =
                static_cast<double>(rec.facts.sourceSampleRate) /
                static_cast<double>(engine.config.mixRate.SampleRate());
            advance =
                static_cast<double>(delta) * rec.resolvedPitchRatio *
                rateRatio;
        }
        bool ended = false;
        // Infinite loops normalize in constant work regardless of the number
        // of crossed seams. The first traversal keeps its intro; once the
        // cursor reaches loopEnd it stays canonical in [loopStart, loopEnd).
        if (rec.facts.loopCount == 0u) {
            rec.virtualCursor += advance;
            const std::uint64_t loopStart = rec.facts.loopStartFrame;
            const std::uint64_t loopEnd = rec.facts.loopEndFrame;
            if (loopEnd > loopStart) {
                const double hi = static_cast<double>(loopEnd);
                if (rec.virtualCursor >= hi) {
                    const double lo = static_cast<double>(loopStart);
                    const double span =
                        static_cast<double>(loopEnd - loopStart);
                    rec.virtualCursor =
                        lo + std::fmod(rec.virtualCursor - lo, span);
                    if (rec.virtualCursor >= hi) {
                        rec.virtualCursor = lo;
                    }
                }
            }
        } else if (rec.facts.loopCount == 1u) {
            rec.virtualCursor += advance;
            ended = rec.virtualCursor >=
                    static_cast<double>(rec.facts.sourceFrameCount);
        } else {
            ended = AdvanceFiniteParkedTimeline(rec, advance);
        }
        if (ended) {
            // Natural virtual EOF owns the parked identity and pin cleanup.
            engine.meterProbes.NoteVoiceTerminal(
                engine, publicHandle, rec.parkedRenderHandle);
            engine.voiceManager.ReleaseClaim(publicHandle);
            CancelPreparedParkReturn(engine, rec);
            VnNotification ev{};
            ev.type = VN_NOTIFY_VOICE_ENDED;
            ev.voiceHandle = publicHandle;
            engine.logicNotifications.Push(ev);
            if (rec.heldPcmRef && rec.facts.view.useCount != nullptr) {
                rec.facts.view.useCount->fetch_sub(1,
                                                   std::memory_order_release);
            }
            if (rec.instanceReservedTargets > 0) {
                engine.propertyPublisher.ShrinkWorstCase(
                    rec.instanceReservedTargets);
            }
            engine.bindings.RemoveVoiceEffectInstances(
                rec.parkedRenderHandle);
            engine.bindings.CancelReservedVoiceEffectInstances(
                publicHandle);
            engine.params.RetireVoiceTargets(rec.parkedRenderHandle);
            rec.preparedBindings.clear();
            engine.effectParamTargets.ClearObject(
                harken::EffectParamTargetStore::Scope::Voice,
                static_cast<std::uint64_t>(rec.parkedRenderHandle),
                static_cast<std::uint32_t>(
                    rec.parkedRenderHandle >> 32));
            rec.streamResumeFrame = 0;
            rec.active = false;
            engine.ledger.EndParked(ledgerSlot);
            continue;
        }
        const double parkedMetric = ParkedMetricDb(engine, rec);
        VnVoiceHandle claimedVictim = 0;
        if (engine.voiceManager.ClaimFor(publicHandle, &claimedVictim) &&
            (!std::isfinite(parkedMetric) ||
             parkedMetric < returnThreshold)) {
            CancelPreparedParkReturn(engine, rec);
            engine.voiceManager.ReleaseClaim(publicHandle);
        }
        if (parkedMetric >= returnThreshold &&
            VolumeStagesConvertible(
                harken::AddFiniteContributions(rec.frozenNonSpatialDb, rec.instanceVolumeDb),
                rec.facts.outputBusVolumeDb)) {
            harken::VoiceManager::RenderRequest request;
            request.kind =
                harken::VoiceManager::RequestKind::ParkedReturn;
            request.publicHandle = publicHandle;
            request.ledgerSlot = ledgerSlot;
            request.priority = rec.facts.priority;
            request.audibilityDb = parkedMetric;
            request.residency =
                harken::VoiceManager::Residency::
                    ApproximateParkingAllowed;
            if (!engine.voiceManager.AddRequest(request)) {
                harken::LogRecord record{};
                record.level = VN_LOG_ERROR;
                record.code = 0x4D380002u;
                record.arg0 = publicHandle;
                engine.logicLogRing.Push(record);
                requestsComplete = false;
                break;
            }
        }
    }

    engine.ledger.ForEachPending(
        [&](std::uint32_t ledgerSlot, VnVoiceHandle publicHandle) {
            if (!requestsComplete) {
                return;
            }
            harken::PendingStartRecord& rec =
                engine.pendingStarts[ledgerSlot];
            if (!PendingStartDueForService(engine, rec)) {
                return;
            }
            if (engine.variables.AdmissionClosed()) {
                return;
            }
            NativeReadCutPreparation variableCut{&engine};
            if (!variableCut.CapturePending(rec)) return;
            harken::VoiceManager::RenderRequest request;
            request.kind = harken::VoiceManager::RequestKind::Pending;
            request.publicHandle = publicHandle;
            request.ledgerSlot = ledgerSlot;
            request.priority = rec.priority;
            request.audibilityDb = PendingRequestAudibility(engine, rec, variableCut.Reader());
            request.residency =
                rec.isStream
                    ? harken::VoiceManager::Residency::RenderRequired
                    : harken::VoiceManager::Residency::
                          ApproximateParkingAllowed;
            if (!std::isfinite(request.audibilityDb)) {
                harken::LogRecord record{};
                record.level = VN_LOG_ERROR;
                record.code = 0x4D380001u;
                record.arg0 = publicHandle;
                engine.logicLogRing.Push(record);
            }
            if (!engine.voiceManager.AddRequest(request)) {
                harken::LogRecord record{};
                record.level = VN_LOG_ERROR;
                record.code = 0x4D380002u;
                record.arg0 = publicHandle;
                engine.logicLogRing.Push(record);
                requestsComplete = false;
            }
        });
    if (!requestsComplete) {
        engine.voiceManager.ClearRequests();
        return;
    }
    engine.voiceManager.SortRequests();
    for (const harken::VoiceManager::RenderRequest& request :
         engine.voiceManager.Requests()) {
        const harken::VoiceLedger::Resolved current =
            engine.ledger.Classify(request.publicHandle);
        if (request.kind ==
                harken::VoiceManager::RequestKind::ParkedReturn &&
            current.kind == harken::VoiceLedger::HandleKind::Parked) {
            bool bankBlocked = false;
            if (!TryReturnParked(engine, request.ledgerSlot,
                                 request.publicHandle, &bankBlocked) &&
                !bankBlocked) {
                ++engine.returnRefusedCount;
            }
        } else if (request.kind ==
                       harken::VoiceManager::RequestKind::Pending &&
                   current.kind ==
                       harken::VoiceLedger::HandleKind::Pending) {
            const PendingStartOutcome outcome =
                ServicePendingRenderRequest(engine, request.ledgerSlot);
            if (outcome == PendingStartOutcome::BatchTooLarge ||
                outcome == PendingStartOutcome::InvalidInput ||
                outcome == PendingStartOutcome::UnknownProfile) {
                CancelPendingStart(engine, request.ledgerSlot, 0);
            }
        }
    }

    // Park pass: collect eligible live PCM voices below threshold, then park up
    // to capacity in stable priority/audibility/render-slot order.
    engine.voiceManager.ClearCandidates();
    bool candidatesComplete = true;
    engine.ledger.ForEachLive([&](VnVoiceHandle render, std::uint32_t priority,
                                  std::uint64_t startOrder, bool stolen) {
        if (!candidatesComplete || !engine.voices.IsAlive(render)) {
            return;
        }
        if (stolen || engine.ledger.IsTerminating(render) ||
            engine.variables.HasNativePublicationHold(render) ||
            engine.voiceManager.IsSlotClaimed(
                static_cast<std::uint32_t>(render))) {
            return;
        }
        const std::uint32_t slot = static_cast<std::uint32_t>(render);
        if (slot >= engine.voicePlayFacts.size() ||
            !engine.voicePlayFacts[slot].valid ||
            engine.voicePlayFacts[slot].isStream) {
            // Automatic audibility-driven parking remains PCM-only. M9 stream
            // waiting is pressure-triggered through the victim transaction.
            return;
        }
        const float metric =
            engine.params.ResolvedValue(render, harken::kTargetVoiceVolume);
        if (!std::isfinite(metric)) {
            harken::LogRecord record{};
            record.level = VN_LOG_ERROR;
            record.code = 0x4D380001u;
            record.arg0 = engine.ledger.ToPublic(render);
            record.arg1 = render;
            engine.logicLogRing.Push(record);
            return;
        }
        if (metric >= threshold) {
            return;
        }
        // One coherent row no more than one block stale is timeline authority.
        // The generation prevents slot reuse from donating another voice's
        // cursor or remaining-pass count.
        const harken::VoicePlayFacts& facts = engine.voicePlayFacts[slot];
        const std::uint32_t renderGeneration =
            static_cast<std::uint32_t>(render >> 32);
        if (!haveMirror || slot >= mirrorPublication.availableCount || !rows[slot].active ||
            currentBlock > mirrorBlock + 1 ||
            rows[slot].renderGeneration != renderGeneration ||
            (facts.loopCount > 1u &&
             (rows[slot].loopPassesRemaining == 0u ||
              rows[slot].loopPassesRemaining > facts.loopCount))) {
            ++engine.parkDeferredCount;
            harken::LogRecord rec{};
            rec.level = VN_LOG_INFO;
            rec.code = harken::kLogCodeParkDeferredStaleCursor;
            rec.arg0 = engine.ledger.ToPublic(render);
            engine.logicLogRing.Push(rec);
            return;
        }
        harken::VoiceManager::LiveCandidate candidate;
        candidate.renderHandle = render;
        candidate.publicHandle = engine.ledger.ToPublic(render);
        candidate.priority = priority;
        candidate.startOrder = startOrder;
        candidate.sourceCursor = rows[slot].sourceFrame;
        candidate.loopsRemaining =
            facts.loopCount > 1u ? rows[slot].loopPassesRemaining
                                 : facts.loopCount;
        candidate.audibilityDb = static_cast<double>(metric);
        candidate.residency =
            harken::VoiceManager::Residency::ApproximateParkingAllowed;
        if (!engine.voiceManager.AddCandidate(candidate)) {
            harken::LogRecord record{};
            record.level = VN_LOG_ERROR;
            record.code = 0x4D380002u;
            record.arg0 = render;
            engine.logicLogRing.Push(record);
            candidatesComplete = false;
        }
    });
    if (!candidatesComplete) {
        engine.voiceManager.ClearCandidates();
        return;
    }
    engine.voiceManager.SortParkCandidates();
    for (const harken::VoiceManager::LiveCandidate& c :
         engine.voiceManager.Candidates()) {
        if (engine.ledger.ParkedCount() >=
            engine.config.voiceCapacity.Virtual()) {
            break; // parked pool full: remaining eligible voices stay live
        }
        if (!AdmitSingleCommand(engine)) {
            // No room for the internal stop this tick: skip (logged), retry next
            // tick. Not a park deferral (that is the stale-cursor case).
            harken::LogRecord rec{};
            rec.level = VN_LOG_INFO;
            rec.code = harken::kLogCodeParkStopDeferredNoCommandRoom;
            rec.arg0 = c.publicHandle;
            engine.logicLogRing.Push(rec);
            break;
        }
        DoParkVoice(engine, c.renderHandle, c.sourceCursor,
                    c.loopsRemaining);
    }
}

template<class Visitor>
void ForEachTopologySend(const harken::Engine& engine,
    const ProspectiveTopologyView* prospective, std::uint32_t source, Visitor&& visit,
    const harken::BusSendTable* sendsOverride = nullptr) {
    if (sendsOverride != nullptr) {
        for (const auto& edge : sendsOverride->From(source))
            visit(edge, sendsOverride->IndexOf(edge));
    } else if (prospective != nullptr) {
        prospective->ForEachSend(source, engine.config.busSendSlotsPerBus,
            std::forward<Visitor>(visit));
    } else {
        for (const auto& edge : engine.busSends.From(source))
            visit(edge, engine.busSends.IndexOf(edge));
    }
}

bool TopoSortBuses(harken::Engine& engine, std::uint32_t extraFrom,
                   std::uint32_t extraTo, std::uint32_t* order,
                   std::uint32_t treeChild,
                   std::uint32_t treeNewParent,
                   std::uint32_t* outOrderCount,
                   const harken::DynamicRouteDefinition* routeReplacement,
                   bool clearRouteReplacement,
                   std::uint32_t clearTargetBusIndex,
                   std::uint32_t clearTargetEffectSlot,
                   const harken::DynamicRouteDefinition* routeUpserts,
                   std::uint32_t routeUpsertCount,
                   const std::uint32_t* routeRemovals,
                   std::uint32_t routeRemovalCount,
                   const std::uint8_t* excludedBuses,
                   std::uint32_t excludedBusCount,
                   const std::uint8_t* removedSendSlots,
                   std::uint32_t removedSendSlotCount,
                   const ProspectiveTopologyView* prospective,
                   harken::TopologyBuildScratch* buildScratch,
                   const harken::BusSendTable* sendsOverride) {
    const std::uint32_t n =
        prospective != nullptr ? prospective->busCount
                               : engine.buses.BusCount();
    const std::uint32_t slots = engine.config.busSendSlotsPerBus;
    const auto excluded = [excludedBuses, excludedBusCount](
                              std::uint32_t index) {
        return excludedBuses != nullptr && index < excludedBusCount &&
               excludedBuses[index] != 0;
    };
    const auto aliveAt = [&engine, prospective](std::uint32_t index) {
        return prospective != nullptr
                   ? prospective->alive[index] != 0
                   : engine.buses.AliveAt(index);
    };
    const auto parentOf = [&engine, prospective, treeChild,
                           treeNewParent](std::uint32_t c) -> std::uint32_t {
        return (c == treeChild && treeNewParent != harken::kInvalidBusIndex)
                   ? treeNewParent
                   : (prospective != nullptr
                          ? prospective->parents[c]
                          : engine.buses.ParentOf(c));
    };
    // feederCount[x] = edges feeding x (tree children + send sources);
    // emittedFeeders[x] rises as those feeders emit; x is ready when equal.
    // Tombstoned slots take no part: pre-marked emitted, feeding nothing,
    // never picked — the emitted order covers exactly the live buses.
    std::vector<std::uint32_t> localFeederCount;
    std::vector<std::uint32_t> localEmittedFeeders;
    std::vector<std::uint8_t> localEmitted;
    std::uint32_t* feederCount = nullptr;
    std::uint32_t* emittedFeeders = nullptr;
    std::uint8_t* emitted = nullptr;
    if (prospective != nullptr && prospective->feederCount != nullptr &&
        prospective->emittedFeeders != nullptr &&
        prospective->emitted != nullptr) {
        feederCount = prospective->feederCount;
        emittedFeeders = prospective->emittedFeeders;
        emitted = prospective->emitted;
        std::fill_n(feederCount, n, 0u);
        std::fill_n(emittedFeeders, n, 0u);
        std::fill_n(emitted, n, static_cast<std::uint8_t>(0));
    } else if (buildScratch != nullptr) {
        feederCount = buildScratch->feeders.data();
        emittedFeeders = buildScratch->emittedFeeders.data();
        emitted = buildScratch->emitted.data();
        std::fill_n(feederCount, n, 0u);
        std::fill_n(emittedFeeders, n, 0u);
        std::fill_n(emitted, n, static_cast<std::uint8_t>(0));
    } else {
        localFeederCount.assign(n, 0);
        localEmittedFeeders.assign(n, 0);
        localEmitted.assign(n, 0);
        feederCount = localFeederCount.data();
        emittedFeeders = localEmittedFeeders.data();
        emitted = localEmitted.data();
    }
    std::uint32_t liveCount = 0;
    for (std::uint32_t i = 0; i < n; ++i) {
        if (aliveAt(i) && !excluded(i)) {
            ++liveCount;
        } else {
            emitted[i] = 1;
        }
    }
    for (std::uint32_t c = 1; c < n; ++c) {
        if (aliveAt(c) && !excluded(c)) {
            const std::uint32_t parent = parentOf(c);
            if (parent < n && !excluded(parent)) {
                ++feederCount[parent]; // child feeds its parent
            }
        }
    }
    auto forEachSendTarget = [&](std::uint32_t from, auto&& fn) {
        ForEachTopologySend(engine, prospective, from, [&](const harken::BusSendRecord& edge,
                                                         std::uint32_t index) {
            if (removedSendSlots != nullptr && index < removedSendSlotCount &&
                removedSendSlots[index] != 0) return;
            if (!excluded(edge.target)) fn(edge.target);
        }, sendsOverride);
        if (from == extraFrom && extraTo != harken::kInvalidBusIndex &&
            !excluded(extraTo)) {
            fn(extraTo);
        }
    };
    const auto forEachDynamicTarget = [&](std::uint32_t from, auto&& fn) {
        bool replacementSeen = false;
        const auto overlayFor =
            [&](std::uint32_t tableIndex)
            -> const harken::DynamicRouteDefinition* {
            for (std::uint32_t i = 0; i < routeUpsertCount; ++i) {
                if (routeUpserts[i].tableIndex == tableIndex) {
                    return &routeUpserts[i];
                }
            }
            return nullptr;
        };
        const auto overlayRemoved = [&](std::uint32_t tableIndex) {
            for (std::uint32_t i = 0; i < routeRemovalCount; ++i) {
                if (routeRemovals[i] == tableIndex) {
                    return true;
                }
            }
            return false;
        };
        engine.dynamicRoutes.ForEachDefinition(
            [&](const harken::DynamicRouteDefinition& route) {
                if (overlayRemoved(route.tableIndex)) {
                    return;
                }
                if (route.targetBusIndex == clearTargetBusIndex &&
                    route.effectSlot == clearTargetEffectSlot) {
                    return;
                }
                const harken::DynamicRouteDefinition* selected = &route;
                if (const harken::DynamicRouteDefinition* overlay =
                        overlayFor(route.tableIndex)) {
                    selected = overlay;
                }
                if (routeReplacement != nullptr &&
                    route.tableIndex == routeReplacement->tableIndex) {
                    replacementSeen = true;
                    if (clearRouteReplacement) {
                        return;
                    }
                    selected = routeReplacement;
                }
                if (selected->sourceKind == VN_DYNAMIC_SOURCE_BUS &&
                    selected->sourceIndex == from) {
                    fn(selected->targetBusIndex);
                }
            });
        if (routeReplacement != nullptr && !clearRouteReplacement &&
            !replacementSeen &&
            routeReplacement->sourceKind == VN_DYNAMIC_SOURCE_BUS &&
            routeReplacement->sourceIndex == from) {
            fn(routeReplacement->targetBusIndex);
        }
        for (std::uint32_t i = 0; i < routeUpsertCount; ++i) {
            bool live = false;
            engine.dynamicRoutes.ForEachDefinition(
                [&](const harken::DynamicRouteDefinition& route) {
                    if (route.tableIndex == routeUpserts[i].tableIndex) {
                        live = true;
                    }
                });
            if (!live &&
                routeUpserts[i].sourceKind == VN_DYNAMIC_SOURCE_BUS &&
                routeUpserts[i].sourceIndex == from) {
                fn(routeUpserts[i].targetBusIndex);
            }
        }
    };
    for (std::uint32_t from = 0; from < n; ++from) {
        if (!aliveAt(from) || excluded(from)) {
            continue; // a tombstoned row's edges were scrubbed at destroy
        }
        forEachSendTarget(from, [&](std::uint32_t to) {
            if (to < n) {
                ++feederCount[to];
            }
        });
        forEachDynamicTarget(from, [&](std::uint32_t to) {
            if (to < n) {
                ++feederCount[to];
            }
        });
    }
    std::uint32_t count = 0;
    while (true) {
        // Highest-index ready node: reproduces descending order on a pure tree.
        std::uint32_t pick = harken::kInvalidBusIndex;
        for (std::uint32_t i = n; i-- > 0;) {
            if (emitted[i] == 0 &&
                emittedFeeders[i] == feederCount[i]) {
                pick = i;
                break;
            }
        }
        if (pick == harken::kInvalidBusIndex) {
            break; // no ready node: the remainder forms a cycle
        }
        emitted[pick] = 1;
        if (order != nullptr) {
            order[count] = pick;
        }
        ++count;
        if (pick != 0) {
            const std::uint32_t parent = parentOf(pick);
            if (parent < n && !excluded(parent)) {
                ++emittedFeeders[parent];
            }
        }
        forEachSendTarget(pick, [&](std::uint32_t to) {
            if (to < n) {
                ++emittedFeeders[to];
            }
        });
        forEachDynamicTarget(pick, [&](std::uint32_t to) {
            if (to < n) {
                ++emittedFeeders[to];
            }
        });
    }
    if (outOrderCount != nullptr) {
        *outOrderCount = count;
    }
    return count == liveCount;
}

// Fills an acquired plan slot from the current tree + send adjacency: the
// feeds-first order (the graph is known acyclic here), a row-for-row copy of
// the send membership, and the per-bus output fold config (output layout +
// downmix matrix). The fold config is copied on every publish because a plan
// swap fully replaces the audio-side fold state, so any structural change
// re-carries the current (logic-authoritative) fold config for every bus.
// Logic thread only.
void FillPlan(harken::Engine& engine, std::uint32_t planIndex,
              const harken::DynamicRouteDefinition* routeReplacement,
              bool clearRouteReplacement,
              std::uint32_t clearTargetBusIndex,
              std::uint32_t clearTargetEffectSlot,
              const harken::DynamicRouteDefinition* routeUpserts,
              std::uint32_t routeUpsertCount,
              const std::uint32_t* routeRemovals,
              std::uint32_t routeRemovalCount,
              const std::vector<harken::PackBusSendEntry>*
                  preparedSendLevelsA,
              const std::vector<harken::PackBusSendEntry>*
                  preparedSendLevelsB,
              const std::uint8_t* excludedBuses,
              std::uint32_t excludedBusCount,
              const std::uint8_t* removedSendSlots,
              std::uint32_t removedSendSlotCount,
              const ProspectiveTopologyView* prospective,
              harken::TopologyPlanPool* destinationPool,
              const harken::BusSendTable* sendsOverride) {
    harken::TopologyPlanPool& plans =
        destinationPool != nullptr ? *destinationPool : engine.topologyPlans;
    const std::uint32_t n =
        prospective != nullptr ? prospective->busCount
                               : engine.buses.BusCount();
    plans.PreparePlanBusCapacity(planIndex, n);
    harken::TopologyBuildScratch scratch;
    scratch.feeders.resize(n);
    scratch.emittedFeeders.resize(n);
    scratch.emitted.resize(n);
    const std::uint32_t slots = engine.config.busSendSlotsPerBus;
    const auto excluded = [excludedBuses, excludedBusCount](
                              std::uint32_t index) {
        return excludedBuses != nullptr && index < excludedBusCount &&
               excludedBuses[index] != 0;
    };
    std::uint32_t* order = plans.OrderData(planIndex);
    std::uint32_t liveCount = 0;
    (void)TopoSortBuses(engine, harken::kInvalidBusIndex,
                        harken::kInvalidBusIndex, order,
                        harken::kInvalidBusIndex, harken::kInvalidBusIndex,
                        &liveCount, routeReplacement, clearRouteReplacement,
                        clearTargetBusIndex, clearTargetEffectSlot,
                        routeUpserts, routeUpsertCount, routeRemovals,
                        routeRemovalCount, excludedBuses, excludedBusCount,
                        removedSendSlots, removedSendSlotCount, prospective,
                        &scratch, sendsOverride);
    plans.SetOrderCount(planIndex, liveCount);
    const auto included = [&](std::uint32_t from, const harken::BusSendRecord& edge,
                              std::uint32_t index) {
        return !(removedSendSlots != nullptr && index < removedSendSlotCount &&
                 removedSendSlots[index] != 0) && !excluded(from) && !excluded(edge.target);
    };
    auto& sendCounts = scratch.feeders;
    std::fill(sendCounts.begin(), sendCounts.end(), 0u);
    for (std::uint32_t from = 0; from < n; ++from)
        ForEachTopologySend(engine, prospective, from, [&](const auto& edge, auto index) {
            if (included(from, edge, index)) ++sendCounts[from];
        }, sendsOverride);
    if (!plans.PrepareSendRows(planIndex, std::span(sendCounts.data(), n)))
        throw harken::detail::LogicPreparationFailure{};
    for (std::uint32_t from = 0; from < n; ++from) {
        auto* row = plans.SendTargetsRow(planIndex, from);
        auto* identities = plans.SendSlotsRow(planIndex, from);
        auto* generations = plans.SendGenerationsRow(planIndex, from);
        auto* prepared = plans.PreparedSendLevelsRow(planIndex, from);
        auto* apply = plans.SendLevelApplyRow(planIndex, from);
        auto* ramps = plans.SendLevelRampMsRow(planIndex, from);
        std::uint32_t used = 0;
        ForEachTopologySend(engine, prospective, from, [&](const auto& edge, auto index) {
            if (!included(from, edge, index)) return;
            row[used] = edge.target;
            identities[used] = edge.slot;
            generations[used] = edge.generation;
            prepared[used] = edge.preparedGain;
            apply[used] = (prospective != nullptr || sendsOverride != nullptr) && edge.applyLevel ? 1 : 0;
            ramps[used] = (prospective != nullptr || sendsOverride != nullptr) ? edge.rampMs : 0;
            ++used;
        }, sendsOverride);
    }
    const auto prepareSendLevels =
        [&](const std::vector<harken::PackBusSendEntry>* sends) {
            if (sends == nullptr) {
                return;
            }
            const auto findBus = [&](VnBusId id) {
                if (prospective == nullptr) {
                    return engine.buses.FindIndex(id);
                }
                for (std::uint32_t i = 0; i < n; ++i) {
                    if (prospective->alive[i] != 0 &&
                        prospective->busIds[i] == id) {
                        return i;
                    }
                }
                return harken::kInvalidBusIndex;
            };
            for (const harken::PackBusSendEntry& send : *sends) {
                const std::uint32_t from = findBus(send.fromBusId);
                const std::uint32_t to = findBus(send.toBusId);
                if (from == harken::kInvalidBusIndex ||
                    to == harken::kInvalidBusIndex || from >= n) {
                    continue;
                }
                std::uint32_t* row = plans.SendTargetsRow(planIndex, from);
                float* prepared = plans.PreparedSendLevelsRow(planIndex, from);
                std::uint8_t* apply = plans.SendLevelApplyRow(planIndex, from);
                for (std::uint32_t s = 0; s < sendCounts[from]; ++s) {
                    if (row[s] != to) {
                        continue;
                    }
                    prepared[s] =
                        send.levelDb == 0.0f
                            ? 1.0f
                            : std::pow(10.0f, send.levelDb / 20.0f);
                    apply[s] = 1;
                    break;
                }
            }
        };
    prepareSendLevels(preparedSendLevelsA);
    prepareSendLevels(preparedSendLevelsB);
    std::uint32_t* layouts = plans.OutputLayoutData(planIndex);
    plans.SetMixLayout(planIndex, engine.config.mixChannelLayout);
    const std::uint32_t liveBusCount = engine.buses.BusCount();
    for (std::uint32_t i = 0; i < n; ++i) {
        if (i < liveBusCount) {
            layouts[i] = engine.busOutputLayout[i];
            plans.SetCustomDownmix(planIndex, i, engine.CustomDownmix(i));
        } else {
            layouts[i] = engine.config.mixChannelLayout;
            plans.SetCustomDownmix(planIndex, i, {});
        }
    }
    // Tree parents and slot liveness ride every publish like the fold config:
    // the swap installs the full authoritative set, so a parent change needs
    // no opcode of its own and a destroyed slot's exclusion travels with the
    // same atomic command.
    std::uint32_t* parents = plans.ParentsData(planIndex);
    std::uint8_t* alive = plans.AliveData(planIndex);
    VnBusId* busIds = plans.BusIdsData(planIndex);
    std::uint32_t* generations = plans.GenerationsData(planIndex);
    for (std::uint32_t i = 0; i < n; ++i) {
        parents[i] =
            prospective != nullptr ? prospective->parents[i]
                                   : engine.buses.ParentOf(i);
        const bool isAlive =
            prospective != nullptr ? prospective->alive[i] != 0
                                   : engine.buses.AliveAt(i);
        alive[i] = isAlive && !excluded(i) ? 1 : 0;
        busIds[i] =
            prospective != nullptr ? prospective->busIds[i]
                                   : engine.buses.IdAt(i);
        if (prospective != nullptr &&
            prospective->generations != nullptr) {
            generations[i] = prospective->generations[i];
        } else if (i < engine.buses.BusCount()) {
            generations[i] = engine.buses.GenerationAt(i);
        } else {
            generations[i] = isAlive ? 1u : 0u;
        }
    }
    plans.SetSlotCount(planIndex, n);
    plans.SetSignals(planIndex, engine.acceptedSignalPlan);
    if (&plans == &engine.topologyPlans &&
        !engine.mixer.PrepareVoiceBacking(engine.voices.ConstructedSlotCount())) throw harken::detail::LogicPreparationFailure{};
}

bool PrepareBusSendTopology(harken::Engine& engine, std::uint32_t index,
                            const harken::BusSendTable& sends) {
    try {
        FillPlan(engine, index, nullptr, false, harken::kInvalidBusIndex, UINT32_MAX,
            nullptr, 0, nullptr, 0, nullptr, nullptr, nullptr, 0, nullptr, 0,
            nullptr, nullptr, &sends);
        return true;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        engine.topologyPlans.Recycle(index);
        return false;
    }
}

// Reserves the two resources a structural change needs: one free plan slot and
// one command admission — plus `extraCommands` further admissions for a caller
// whose change publishes companion commands in the same atomic call (a
// reparent's solo-audibility republishes). Drains plan retires first (a
// plan-pool shortage clears after a pump — the documented retry). On shortage
// returns kInvalidTopologyPlanIndex and counts the refusal; the caller then
// returns VN_BACKPRESSURE having mutated nothing. Logic thread only.
std::uint32_t ReserveTopologyChange(harken::Engine& engine,
                                    std::uint32_t extraCommands = 0) {
    engine.topologyPlans.DrainRetire();
    if (extraCommands != 0 && !AdmitCommandBatch(engine, 1 + extraCommands)) {
        engine.commands.NoteBackpressure();
        ++engine.topologyRefusedCount;
        return harken::kInvalidTopologyPlanIndex;
    }
    if (!AdmitSingleCommand(engine)) {
        // Command-admission shortage: clears after the audio thread drains a
        // block (the established command-queue backpressure convention).
        engine.commands.NoteBackpressure();
        ++engine.topologyRefusedCount;
        return harken::kInvalidTopologyPlanIndex;
    }
    const std::uint32_t planIndex = engine.topologyPlans.AcquireSparse(engine.busSendActive + 1);
    if (planIndex == harken::kInvalidTopologyPlanIndex) {
        // Plan-pool shortage: clears after Vn_Update drains plan retires.
        ++engine.topologyRefusedCount;
        return harken::kInvalidTopologyPlanIndex;
    }
    harken::ClearPairedInstallAckIdentity(engine, planIndex);
    return planIndex;
}

// Own the existing plan slot and queue proof through preparation. All fallible
// work precedes logical edits; publication consumes the already frozen batch.
class PreparedTopologyPublication {
public:
    PreparedTopologyPublication(harken::Engine& engine, std::uint32_t index,
        std::uint32_t ownedDynamicPlan = harken::kInvalidDynamicRoutePlanIndex)
        : engine_(engine), index_(index), ownedDynamicPlan_(ownedDynamicPlan) {}
    ~PreparedTopologyPublication() {
        proof_.Release();
        engine_.buses.DrainActivities();
        engine_.commands.CancelReservedBatch(&reservation_);
        if (index_ != harken::kInvalidTopologyPlanIndex) engine_.topologyPlans.Recycle(index_);
        if (ownedDynamicPlan_ != harken::kInvalidDynamicRoutePlanIndex)
            engine_.dynamicRoutes.AbandonPlan(ownedDynamicPlan_);
    }
    bool Prepare(std::span<const harken::CommandRecord> following = {},
                 std::uint32_t dynamicPlan = harken::kInvalidDynamicRoutePlanIndex) {
        if (following.size() >= UINT32_MAX || engine_.acceptedBusTopologyRevision == UINT64_MAX) return false;
        std::vector<harken::CommandRecord> commands(1);
        auto& command = commands.front();
        command.opcode = harken::kOpcodeSetBusTopologyPlan;
        command.payload.setBusTopologyPlan.planIndex = index_;
        command.payload.setBusTopologyPlan.dynamicRoutePlanIndex = dynamicPlan;
        command.payload.setBusTopologyPlan.connectFrom = harken::kInvalidBusIndex;
        command.payload.setBusTopologyPlan.connectTo = harken::kInvalidBusIndex;
        revision_ = engine_.acceptedBusTopologyRevision + 1;
        command.payload.setBusTopologyPlan.acceptedGraphRevision = revision_;
        count_ = static_cast<std::uint32_t>(following.size() + 1);
        command.payload.setBusTopologyPlan.batchCommandCount = count_;
        commands.insert(commands.end(), following.begin(), following.end());
        return engine_.commands.ReserveBatch(count_, &reservation_) &&
            harken::PrepareTopologyActivity(engine_, engine_.topologyPlans.View(index_), reservation_, commands, proof_);
    }
    bool PrepareEmbedded(const harken::CommandRecord& command) noexcept {
        const auto index = command.opcode == harken::kOpcodeSetBusEffect
            ? command.payload.setBusEffect.topologyPlanIndex
            : command.opcode == harken::kOpcodeClearBusEffect
                ? command.payload.clearBusEffect.topologyPlanIndex : harken::kInvalidTopologyPlanIndex;
        if (index == harken::kInvalidTopologyPlanIndex || index != index_ || proof_.Valid()) return false;
        count_ = 1;
        return engine_.commands.ReserveBatch(count_, &reservation_) &&
            harken::PrepareTopologyActivity(engine_, engine_.topologyPlans.View(index_),
                reservation_, {&command, 1}, proof_);
    }
    void Publish() noexcept {
        assert(proof_.Valid() && (revision_ == 0 || revision_ == engine_.acceptedBusTopologyRevision + 1));
        if (revision_ != 0) engine_.acceptedBusTopologyRevision = revision_;
        const auto published = engine_.commands.ConsumePreparedBatch(std::move(proof_));
        assert(published.Count() == count_);
        (void)published;
        ++engine_.topologyPlanCount;
        index_ = harken::kInvalidTopologyPlanIndex;
        ownedDynamicPlan_ = harken::kInvalidDynamicRoutePlanIndex;
    }
private:
    harken::Engine& engine_;
    std::uint32_t index_, count_ = 0;
    std::uint32_t ownedDynamicPlan_;
    std::uint64_t revision_ = 0;
    harken::CommandQueue::BatchReservation reservation_{};
    harken::CommandQueue::PreparedBatchProof proof_;
};

} // namespace

namespace harken {

bool Engine::FreezePreparedPendingVariableGroupChildren(EngineActionPlayScratch& producer,
    const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement,
    bool* outWaiting) noexcept {
    if (outWaiting != nullptr) *outWaiting = false;
    if (!StagePreparedPendingVariableGroupChildren(producer, attempt, placement)) return false;
    bool waiting = false;
    if (!variables.PreparedPendingVariableGroupReadyToFreeze(*this, producer, attempt, placement, &waiting)) {
        if (!waiting) return false;
        const auto* child = OriginalPreparedPendingVariableGroupChildren(producer, attempt, placement);
        if (child == nullptr || !variables.PrepareReadCutSources(*this, child->pendingVariableReplacementCut)) return false;
    }
    return variables.FreezePreparedPendingVariableGroup(*this, producer, attempt, placement, outWaiting);
}

bool Engine::StagePreparedPendingVariableGroupChildren(EngineActionPlayScratch& producer,
    const EngineImmediateEntryAttempt& attempt, const PrivateImmediateLanePlacementProof& placement) noexcept {
    VariableReadCutReader reader;
    if (!variables.BeginPreparedPendingVariableGroupPlacement(*this, producer, attempt, placement, &reader)) return false;
    const auto* child = OriginalPreparedPendingVariableGroupChildren(producer, attempt, placement);
    if (child == nullptr) return false;
    if (child->voiceStartCount == 0 ||
        variables.PendingTimelineReadUseFrozen(child->voiceStarts[0].initialVariableReadUse)) return true;
    const bool staged = [&]() noexcept {
        if (!params.BeginVariableProjection()) return false;
        struct Restore {
            ParamSystem& params;
            ~Restore() { params.RestoreVariableProjection(); }
        } restore{params};
        for (std::uint32_t index = 0; index < child->voiceStartCount; ++index) {
            const auto& start = child->voiceStarts[index];
            if (variables.PendingTimelineReadUseStaged(start.initialVariableReadUse)) continue;
            struct Writer {
                std::array<CommandRecord, kBuiltinTargetCount + 4u> commands{};
                std::uint32_t count = 0;
                bool valid = true;
                bool Push(const CommandRecord& command) noexcept {
                    if (count == commands.size()) { valid = false; return false; }
                    commands[count++] = command;
                    return true;
                }
            } writer;
            if (!PushPrimedInitialValuesWith(*this, start.renderHandle, writer, &reader, true) || !writer.valid ||
                !variables.StagePreparedPendingVariableGroupInitializer(*this, producer, attempt, placement,
                    index, {writer.commands.data(), writer.count})) return false;
        }
        return true;
    }();
    return staged;
}

// Send-slot observability: the high-water of concurrently tracked send slots
// (bus->bus edges + voice sends). Bus edges are exact; a voice's sends are
// tracked from the logic mirror, reset when its render slot is reused (the
// established per-slot-mirror discipline).
void UpdateSendHighWater(harken::Engine& engine) noexcept {
    const std::uint64_t total = engine.busSendActive + engine.voiceSendActive;
    if (total > engine.sendSlotHighWater) {
        engine.sendSlotHighWater = total;
    }
}

void ResetBusLogicSlot(harken::Engine& engine,
                       std::uint32_t busIndex,
                       std::uint32_t retiringGeneration,
                       std::uint32_t newGeneration) noexcept {
    if (busIndex >= engine.BusCapacity()) {
        return;
    }
    if (retiringGeneration != 0) {
        engine.busTargets.RetireBusGeneration(busIndex,
                                              retiringGeneration);
        engine.effectParamTargets.ClearObject(
            harken::EffectParamTargetStore::Scope::Bus,
            static_cast<std::uint64_t>(busIndex), retiringGeneration);
    }
    if (newGeneration != 0) {
        engine.busTargets.InitializeBusGeneration(busIndex, newGeneration);
    }
    engine.busEffects.ClearBus(busIndex);
    engine.SetBusEffectRefs(busIndex, {});

    engine.busFilterSettings.Clear(busIndex);
    engine.busVolumePublished[busIndex] = 0;

    if (busIndex < engine.busEffectSlotBypass.size()) {
        engine.busEffectSlotBypass[busIndex] = 0;
    }
    engine.busFaderAfterSlots[busIndex] = engine.config.fxSlotsPerBus;
    engine.busOwnerCookies[busIndex] = 0;
    engine.busTopologyOwnerIds[busIndex] = 0;
    engine.busMuted[busIndex] = 0;
    engine.busSoloed[busIndex] = 0;
    engine.busOutputLayout[busIndex] = engine.config.mixChannelLayout;
    engine.busCustomDownmix.erase(busIndex);

    engine.busSends.EraseIf([&](const auto& edge) { return edge.source == busIndex; });
}

namespace {

using RoutingStore = EnginePreparedRoutingMigrationV1::Store;

template <typename Fn>
bool VisitPreparedRoutingOwners(Engine& engine, Fn&& fn) {
    const auto visit = [&](RoutingStore store, std::uint32_t outer, auto& starts,
                           std::uint32_t count, std::uint64_t generation,
                           EnginePlayableServiceRow* service) {
        if (count > starts.size()) return false;
        for (std::uint32_t i = 0; i < count; ++i) {
            if (starts[i].prepared && !fn(store, outer, i, generation, service, starts[i])) return false;
        }
        return true;
    };
    for (std::uint32_t i = 0; i < engine.actionPlayScratch.size(); ++i) {
        if (!engine.actionPlayScratch.IsConstructed(i)) continue;
        auto& scratch = engine.actionPlayScratch[i];
        if (!visit(RoutingStore::ActionCurrent, i, scratch.voiceStarts, scratch.voiceStartCount,
                   scratch.storage.generation, scratch.row) ||
            !visit(RoutingStore::ActionFuture, i, scratch.queueSuccessorVoiceStarts,
                   scratch.queueSuccessorVoiceStartCount, scratch.storage.generation, scratch.row)) return false;
    }
    for (std::uint32_t i = 0; i < engine.actionQueueReplacementScratch.size(); ++i) {
        auto& scratch = engine.actionQueueReplacementScratch[i];
        if (scratch.prepared && !visit(RoutingStore::Replacement, i, scratch.successorStarts,
                                     scratch.successorLeafCount, 0, scratch.row)) return false;
    }
    auto& scratch = engine.timelineStartScratch;
    return !scratch.occupied || visit(RoutingStore::Timeline, 0, scratch.starts,
        static_cast<std::uint32_t>(scratch.starts.size()), 0, nullptr);
}

bool SameTimelineRoutingIdentity(const EngineTimelineVoiceInstallIdentity& a,
                                const EngineTimelineVoiceInstallIdentity& b) noexcept {
    if (a.renderHandle != b.renderHandle || a.rootInstance != b.rootInstance ||
        a.onsetFrame != b.onsetFrame || a.startArm.slot != b.startArm.slot ||
        a.startArm.generation != b.startArm.generation || a.releaseObserver.slot != b.releaseObserver.slot ||
        a.releaseObserver.targetSequence != b.releaseObserver.targetSequence ||
        a.busIndex != b.busIndex || a.busGeneration != b.busGeneration) return false;
    const auto& x = a.target;
    const auto& y = b.target;
    if (x.programSemanticFingerprint != y.programSemanticFingerprint ||
        x.clipGuidHigh != y.clipGuidHigh || x.clipGuidLow != y.clipGuidLow ||
        x.subjectGuidHigh != y.subjectGuidHigh || x.subjectGuidLow != y.subjectGuidLow ||
        x.trackId != y.trackId || x.clipId != y.clipId || x.subjectId != y.subjectId ||
        x.loopIteration != y.loopIteration || x.occurrenceOrdinal != y.occurrenceOrdinal) return false;
    return a.voiceSends == b.voiceSends;
}

bool CandidateRetainsRef(const Engine& engine, const TopologyPlanView& candidate,
                        std::uint32_t index, std::uint32_t generation) noexcept {
    return index < candidate.slotCount && candidate.alive[index] != 0 &&
        candidate.generations[index] == generation && engine.buses.LogicRefMatches({index, generation}) &&
        candidate.busIds[index] == engine.buses.IdAt(index);
}

bool ValidRoutingCandidate(const TopologyPlanView& candidate) noexcept {
    return candidate.valid && candidate.slotCount != 0 && candidate.alive != nullptr &&
        candidate.busIds != nullptr && candidate.generations != nullptr && candidate.migrationTargets != nullptr;
}

}

bool CaptureBusActivityOwners(Engine& engine, const TopologyPlanView& topology,
    std::span<const CommandRecord> prospective, BusActivityRoots& out) noexcept {
    if (!topology.valid || topology.slotCount == 0 || topology.alive == nullptr ||
        topology.generations == nullptr || !topology.alive[0]) return false;
    try {
        BusActivityRoots next;
        const auto* signals = topology.signals;
        std::vector<std::uint32_t> matches(signals != nullptr ? signals->NodeCount() : 0);
        const auto valid = [&](BusSlotRef ref) {
            return ref.index < topology.slotCount && topology.alive[ref.index] &&
                topology.generations[ref.index] == ref.generation;
        };
        const auto dryTarget = [&](BusSlotRef ref) {
            if (valid(ref)) return ref;
            const auto migrated = ref.index < topology.slotCount && topology.migrationTargets != nullptr
                ? topology.migrationTargets[ref.index] : 0u;
            const auto index = migrated < topology.slotCount && topology.alive[migrated] ? migrated : 0u;
            return BusSlotRef{index, topology.generations[index]};
        };
        const auto member = [&](std::span<const PlaybackPathRow> path) {
            const auto count = signals != nullptr ? signals->MatchMember(path, matches) : 0u;
            if (count == UINT32_MAX) return UINT32_MAX;
            next.signals.insert(next.signals.end(), matches.begin(), matches.begin() + count);
            return count;
        };
        const auto route = [&](BusSlotRef ref, std::uint32_t members, bool dry) {
            if (dry) ref = dryTarget(ref);
            else if (!valid(ref)) return;
            next.buses.push_back(ref);
            // MatchMember preserves the actual inner-to-outer carrier order.
            if (members != 0) next.members.push_back({matches[members - 1], ref});
        };
        const auto installed = [&](VnVoiceHandle render, BusSlotRef dry, const VoiceSendConfigs& sends) {
            std::uint32_t count = 0;
            const auto slot = static_cast<std::uint32_t>(render);
            if (signals != nullptr && render != 0 && slot < engine.playbackPaths.size() &&
                engine.playbackPaths[slot].voiceInstance == render) {
                const auto path = engine.playbackPaths[slot].Capture();
                count = member({path.path.rows, path.path.rowCount});
                if (count == UINT32_MAX) return false;
            }
            route(dry, count, true);
            for (const auto& send : sends) if (send.active)
                route({send.targetBusIndex, send.targetBusGeneration}, count, false);
            return true;
        };
        const auto prepared = [&](VnVoiceHandle render) {
            VoicePool::PreparedRoutingV1 routing;
            std::span<const PlaybackPathRow> path;
            if (!engine.voices.CapturePreparedRoutingV1(render, &routing, &path)) return false;
            const auto count = member(path);
            if (count == UINT32_MAX) return false;
            route({routing.busIndex, routing.busGeneration}, count, true);
            for (const auto& send : routing.SendRoutes()) if (send.active)
                route({send.busIndex, send.busGeneration}, count, false);
            return true;
        };
        for (std::size_t slot = 0; slot < engine.voicePlayFacts.size(); ++slot) {
            const auto& facts = engine.voicePlayFacts[slot];
            if (facts.valid && facts.renderHandle != 0 && engine.voices.IsAlive(facts.renderHandle) &&
                !installed(facts.renderHandle, {facts.busIndex, facts.busGeneration}, engine.voiceSendConfig[slot]))
                return false;
        }
        for (std::size_t slot = 0; slot < engine.timelineVoiceInstallIdentities.size(); ++slot) {
            const auto& identity = engine.timelineVoiceInstallIdentities[slot];
            if (identity.renderHandle != 0 && engine.voices.IsAlive(identity.renderHandle) &&
                !installed(identity.renderHandle, {identity.busIndex, identity.busGeneration}, engine.voiceSendConfig[slot]))
                return false;
        }
        bool ok = true;
        engine.ledger.ForEachPending([&](std::uint32_t slot, VnVoiceHandle handle) {
            const auto& pending = engine.pendingStarts[slot];
            if (pending.active && pending.publicHandle == handle)
                ok &= installed(0, {pending.busIndex, pending.busGeneration}, pending.voiceSends);
        });
        engine.ledger.ForEachParked([&](std::uint32_t slot, VnVoiceHandle) {
            const auto& park = engine.parkRecords[slot];
            if (park.active)
                ok &= installed(park.facts.renderHandle, {park.facts.busIndex, park.facts.busGeneration}, park.voiceSends);
        });
        if (!ok || !VisitPreparedRoutingOwners(engine,
            [&](RoutingStore, std::uint32_t, std::uint32_t, std::uint64_t,
                EnginePlayableServiceRow*, EnginePreparedTimelineVoiceStart& start) {
                return prepared(start.renderHandle);
            })) return false;
        struct SliceRoots { const TopologyPlanView& topology; BusActivityRoots& roots; };
        SliceRoots sliceRoots{topology, next};
        if (!engine.variableSlices.VisitPendingTargets(&sliceRoots,
            [](void* context, VariableSliceRef, const VariableTargetLocator& target) {
                auto& data = *static_cast<SliceRoots*>(context);
                if (target.scope != VariableTargetScope::Bus && target.scope != VariableTargetScope::BusEffect)
                    return true;
                if (target.object >= data.topology.slotCount) return true;
                const auto bus = static_cast<std::uint32_t>(target.object);
                if (data.topology.alive[bus] && data.topology.generations[bus] == target.objectGeneration)
                    data.roots.buses.push_back({bus, target.objectGeneration});
                return true;
            })) return false;
        const auto setting = [&](std::uint32_t bus, std::uint32_t generation) {
            if (bus < topology.slotCount)
                route({bus, generation != 0 ? generation : topology.generations[bus]}, 0, false);
        };
        for (const auto& command : prospective) {
            switch (command.opcode) {
            case kOpcodeSetBusVolume:
                setting(command.payload.setBusVolume.busIndex, command.payload.setBusVolume.busGeneration); break;
            case kOpcodeSetBusFilter:
                setting(command.payload.setBusFilter.busIndex, command.payload.setBusFilter.busGeneration); break;
            case kOpcodeSetBusSendLevel:
                setting(command.payload.setBusSendLevel.fromBus, command.payload.setBusSendLevel.fromGeneration);
                setting(command.payload.setBusSendLevel.toBus, command.payload.setBusSendLevel.toGeneration); break;
            case kOpcodeSetBusEffect:
                setting(command.payload.setBusEffect.busIndex, command.payload.setBusEffect.busGeneration); break;
            case kOpcodeClearBusEffect:
                setting(command.payload.clearBusEffect.busIndex, command.payload.clearBusEffect.busGeneration); break;
            case kOpcodeSetBusEffectParam:
                if (command.flags == kCommandFlagPreviewBusEffect) {
                    const auto bus = BusSlotRef::FromPacked(command.payload.previewBusEffectControl.host);
                    setting(bus.index, bus.generation);
                } else if (command.flags == kCommandFlagPreparedCompressor) {
                    const auto bus = BusSlotRef::FromPacked(command.payload.setCompressorEffectParam.host);
                    setting(bus.index, bus.generation);
                } else setting(command.payload.setBusEffectParam.busIndex, command.payload.setBusEffectParam.busGeneration);
                break;
            case kOpcodeSetBusEffectBypass:
                if (command.flags == kCommandFlagPreviewBusEffect) {
                    const auto bus = BusSlotRef::FromPacked(command.payload.previewBusEffectControl.host);
                    setting(bus.index, bus.generation);
                } else setting(command.payload.setBusEffectBypass.busIndex, command.payload.setBusEffectBypass.busGeneration);
                break;
            case kOpcodeSetBusFaderPoint:
                setting(command.payload.setBusFaderPoint.busIndex, command.payload.setBusFaderPoint.busGeneration); break;
            default: break;
            }
            if (command.opcode == kOpcodePlay &&
                command.payload.play.batch.batchKind != PlayLedBatchKind::TimelineControlArm &&
                !prepared(command.payload.play.handle)) return false;
            if (command.opcode == kOpcodeSetVoiceSend) {
                if ((command.flags & kCommandFlagVoiceSendSet) == 0) return false;
                const auto* set = reinterpret_cast<const VoiceSendSet*>(command.payload.setVoiceSend.setAddress);
                if (set == nullptr || set->preparedRoutes == nullptr ||
                    set->host != command.payload.setVoiceSend.handle) return false;
                for (const auto& send : *set->preparedRoutes) if (send.active)
                    route({send.busIndex, send.busGeneration}, 0, false);
            }
        }
        out = std::move(next);
        return true;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
}

bool ValidatePreparedTimelineVoiceStartRoutingV1(Engine& engine,
    const EnginePreparedTimelineVoiceStart& prepared) noexcept {
    if (!prepared.prepared || !prepared.voiceOwnershipHeld || !prepared.ledgerOwnershipHeld ||
        !prepared.armOwnershipHeld || prepared.ledgerSlot == UINT32_MAX || !prepared.arm.Valid() ||
        prepared.commandCount == 0 || prepared.commandCount > prepared.commands.size() ||
        prepared.effectCount > prepared.effects.size()) return false;
    for (std::uint32_t i = 0; i < prepared.effectCount; ++i)
        if (!prepared.effectOwnershipHeld[i]) return false;
    VoicePool::PreparedRoutingV1 routing{};
    EngineTimelineVoiceInstallIdentity identity{};
    if (!engine.voices.CapturePreparedRoutingV1(prepared.renderHandle, &routing) ||
        !engine.CaptureTimelineVoiceInstallIdentity(prepared.renderHandle, &identity) ||
        identity.startArm.slot != prepared.arm.slot || identity.startArm.generation != prepared.arm.generation ||
        identity.releaseObserver.slot != prepared.releaseObserver.slot ||
        identity.releaseObserver.targetSequence != prepared.releaseObserver.targetSequence ||
        routing.busIndex != identity.busIndex || routing.busGeneration != identity.busGeneration ||
        !engine.buses.LogicRefMatches({routing.busIndex, routing.busGeneration})) return false;
    const auto& head = prepared.commands[0];
    const std::uint32_t inheritedCommands = prepared.inheritedStop.operationSlot != UINT32_MAX ? 1u : 0u;
    if (head.opcode != kOpcodePlay || head.payload.play.handle != prepared.renderHandle ||
        head.payload.play.batch.batchKind != PlayLedBatchKind::TimelineArm ||
        head.payload.play.batch.batchVersion != kPlayLedBatchVersion ||
        head.payload.play.batch.batchCommandCount == 0 ||
        head.payload.play.batch.batchCommandCount != prepared.commandCount - inheritedCommands ||
        head.payload.play.batch.armToken != ((static_cast<std::uint64_t>(prepared.arm.generation) << 32) | prepared.arm.slot)) return false;
    if (inheritedCommands != 0) {
        const auto slot = prepared.inheritedStop.firstResource;
        if (slot >= engine.authoredStopResources.size()) return false;
        const auto& resource = engine.authoredStopResources[slot];
        const auto& command = prepared.commands[prepared.commandCount - 1];
        if (!resource.prepared || resource.operationSlot != prepared.inheritedStop.operationSlot ||
            !resource.arm.Valid() || resource.installation.renderHandle != prepared.renderHandle ||
            command.opcode != kOpcodePlay || command.payload.play.handle != prepared.renderHandle ||
            command.payload.play.sourceIdentity != prepared.renderHandle ||
            command.payload.play.batch.batchKind != PlayLedBatchKind::TimelineControlArm ||
            command.payload.play.batch.batchVersion != kPlayLedBatchVersion ||
            command.payload.play.batch.batchCommandCount != 1 ||
            command.payload.play.batch.armToken != ((static_cast<std::uint64_t>(resource.arm.generation) << 32) | resource.arm.slot)) return false;
    }
    const auto routes = routing.SendRoutes();
    std::size_t active = 0;
    for (const auto& route : routes) {
        if (!route.active) continue;
        const auto* send = identity.voiceSends.Find(route.slot);
        if (send == nullptr || !send->active || send->targetBusIndex != route.busIndex ||
            send->targetBusGeneration != route.busGeneration || send->incarnation != route.incarnation ||
            !engine.buses.LogicRefMatches({route.busIndex, route.busGeneration})) return false;
        ++active;
    }
    if (active != identity.voiceSends.size()) return false;
    // Initial membership is owned by the prepared Voice; no per-Send command
    // may bypass that exact routing proof.
    for (std::uint32_t i = 1; i < prepared.commandCount; ++i)
        if (prepared.commands[i].opcode == kOpcodeSetVoiceSend ||
            prepared.commands[i].opcode == kOpcodeClearVoiceSend) return false;
    return true;
}

bool PrepareUnpublishedTimelineRoutingV1(Engine& engine, const TopologyPlanView& candidate,
                                         EnginePreparedRoutingMigrationV1& out) {
    if (out.owner != nullptr || !ValidRoutingCandidate(candidate)) return false;
    const auto domain = engine.projectGenerationReservationDomain;
    if (domain == nullptr || !domain->live || domain->liveEngine != &engine) return false;
    out.rows.clear();
    out.sendMirrors = PrepareVoiceSendMirrorMigrationV1(engine,
        candidate.generations, candidate.alive, candidate.slotCount);
    std::vector<VnVoiceHandle> handles;
    const bool captured = VisitPreparedRoutingOwners(engine,
        [&](RoutingStore store, std::uint32_t outer, std::uint32_t index,
            std::uint64_t generation, EnginePlayableServiceRow* service,
            EnginePreparedTimelineVoiceStart& token) {
        if (!ValidatePreparedTimelineVoiceStartRoutingV1(engine, token)) return false;
        EnginePreparedRoutingMigrationV1::Row row{};
        row.store = store;
        row.outer = outer;
        row.index = index;
        row.storageGeneration = generation;
        row.service = service;
        if (service != nullptr) {
            row.serviceIdentity = service->identity;
            row.serviceOwner = service->ownerInstance;
            row.serviceEpoch = service->ownerEpoch;
        }
        row.address = &token;
        row.handle = token.renderHandle;
        row.ledgerSlot = token.ledgerSlot;
        row.arm = token.arm;
        row.commandCount = token.commandCount;
        if (!engine.voices.CapturePreparedRoutingV1(row.handle, &row.before) ||
            !engine.CaptureTimelineVoiceInstallIdentity(row.handle, &row.identityBefore)) return false;
        row.after = row.before;
        row.identityAfter = row.identityBefore;
        const auto bytes = static_cast<std::size_t>(row.commandCount) * sizeof(CommandRecord);
        row.expectedCommands.resize(bytes);
        row.nextCommands.resize(row.commandCount);
        std::memcpy(row.expectedCommands.data(), token.commands.data(), bytes);
        std::memcpy(row.nextCommands.data(), token.commands.data(), bytes);
        if (!CandidateRetainsRef(engine, candidate, row.before.busIndex, row.before.busGeneration)) {
            if (row.before.busIndex >= candidate.slotCount) return false;
            const auto target = candidate.migrationTargets[row.before.busIndex];
            if (target >= candidate.slotCount ||
                !CandidateRetainsRef(engine, candidate, target, candidate.generations[target])) return false;
            row.after.busIndex = target;
            row.after.busGeneration = candidate.generations[target];
            row.identityAfter.busIndex = target;
            row.identityAfter.busGeneration = candidate.generations[target];
            row.changed = true;
        }
        row.identityAfter.voiceSends = row.identityBefore.voiceSends.Without([&](const auto& send) {
            return !CandidateRetainsRef(engine, candidate, send.targetBusIndex, send.targetBusGeneration);
        });
        if (!(row.identityAfter.voiceSends == row.identityBefore.voiceSends)) {
            const auto routes = row.before.SendRoutes();
            auto changed = std::make_shared<std::vector<VoiceSendRoute>>(routes.begin(), routes.end());
            for (auto& route : *changed)
                if (!row.identityAfter.voiceSends.Find(route.slot)) route.active = false;
            row.after.sends = std::move(changed);
            row.changed = true;
        }
        if (!engine.voices.CanCommitPreparedRoutingMigrationV1(row.handle, row.before, row.after)) return false;
        handles.push_back(row.handle);
        out.rows.push_back(std::move(row));
        return true;
    });
    if (!captured) return false;
    std::sort(handles.begin(), handles.end());
    if (std::adjacent_find(handles.begin(), handles.end()) != handles.end()) return false;
    out.owner = &engine;
    out.domain = domain;
    out.domainEpoch = domain->epoch;
    out.graphRevision = engine.acceptedBusTopologyRevision;
    return true;
}

bool CanCommitUnpublishedTimelineRoutingV1(Engine& engine, const TopologyPlanView& candidate,
    const EnginePreparedRoutingMigrationV1& prepared) noexcept {
    const auto domain = prepared.domain.lock();
    if (prepared.owner != &engine || domain == nullptr || !domain->live || domain->liveEngine != &engine ||
        domain->epoch != prepared.domainEpoch || prepared.graphRevision != engine.acceptedBusTopologyRevision ||
        !ValidRoutingCandidate(candidate)) return false;
    if (!CanCommitVoiceSendMirrorMigrationV1(prepared.sendMirrors)) return false;
    std::size_t cursor = 0;
    const bool matched = VisitPreparedRoutingOwners(engine,
        [&](RoutingStore store, std::uint32_t outer, std::uint32_t index,
            std::uint64_t generation, EnginePlayableServiceRow* service,
            EnginePreparedTimelineVoiceStart& token) noexcept {
        if (cursor >= prepared.rows.size()) return false;
        const auto& row = prepared.rows[cursor++];
        if (row.store != store || row.outer != outer || row.index != index || row.storageGeneration != generation ||
            row.address != &token || row.service != service || row.handle != token.renderHandle ||
            row.ledgerSlot != token.ledgerSlot || row.arm.slot != token.arm.slot ||
            row.arm.generation != token.arm.generation || row.commandCount != token.commandCount) return false;
        if (service != nullptr && (service->identity.slot != row.serviceIdentity.slot ||
            service->identity.generation != row.serviceIdentity.generation || service->ownerInstance != row.serviceOwner ||
            service->ownerEpoch != row.serviceEpoch)) return false;
        if (!ValidatePreparedTimelineVoiceStartRoutingV1(engine, token) ||
            !engine.voices.CanCommitPreparedRoutingMigrationV1(row.handle, row.before, row.after)) return false;
        EngineTimelineVoiceInstallIdentity identity{};
        if (!engine.CaptureTimelineVoiceInstallIdentity(row.handle, &identity) ||
            !SameTimelineRoutingIdentity(identity, row.identityBefore) ||
            row.expectedCommands.size() != static_cast<std::size_t>(token.commandCount) * sizeof(CommandRecord) ||
            row.nextCommands.size() != token.commandCount ||
            std::memcmp(row.expectedCommands.data(), token.commands.data(), row.expectedCommands.size()) != 0) return false;
        if (!CandidateRetainsRef(engine, candidate, row.after.busIndex, row.after.busGeneration)) return false;
        for (const auto& send : row.identityAfter.voiceSends) {
            if (send.active && !CandidateRetainsRef(engine, candidate, send.targetBusIndex, send.targetBusGeneration)) return false;
        }
        return true;
    });
    return matched && cursor == prepared.rows.size();
}

void CommitUnpublishedTimelineRoutingV1(Engine& engine,
                                        EnginePreparedRoutingMigrationV1& prepared) noexcept {
    assert(prepared.owner == &engine);
    for (const auto& row : prepared.rows) {
        if (row.changed && !engine.voices.CanCommitPreparedRoutingMigrationV1(
                row.handle, row.before, row.after)) return;
    }
    CommitVoiceSendMirrorMigrationV1(engine, prepared.sendMirrors);
    for (const auto& row : prepared.rows) {
        if (!row.changed) continue;
        engine.voices.CommitPreparedRoutingMigrationV1(row.handle, row.before, row.after);
        row.address->voicePreparation.routing = row.after;
        engine.timelineVoiceInstallIdentities[static_cast<std::uint32_t>(row.handle)] = row.identityAfter;
        std::memcpy(row.address->commands.data(), row.nextCommands.data(),
                    static_cast<std::size_t>(row.commandCount) * sizeof(CommandRecord));
    }
    prepared.owner = nullptr;
}

} // namespace harken

namespace harken_api {

// Releases a render slot's voice-send mirror at reuse: decrements the live count
// for each active slot, then clears the row. Called wherever a slot's per-voice
// logic mirrors are reset (each play path).
void ResetVoiceSendMirror(harken::Engine& engine, std::uint32_t slot) {
    if (slot >= engine.voiceSendConfig.size()) {
        return;
    }
    for (const harken::VoiceSendConfig& c : engine.voiceSendConfig[slot]) {
        if (c.active && engine.voiceSendActive > 0) {
            --engine.voiceSendActive;
        }
    }
    engine.voiceSendConfig[slot] = {};
}

void ResetFreeVoiceSendMirror(harken::Engine& engine, std::uint32_t slot) {
    // Only the logic thread claims slots. An old source's release observer
    // cannot prove that the physical slot is still unoccupied after reuse.
    std::uint32_t generation = 0;
    if (slot < engine.voiceSendConfig.size() && !engine.voiceSendConfig[slot].empty() &&
        engine.voices.FreeSlotGeneration(slot, &generation)) {
        ResetVoiceSendMirror(engine, slot);
    }
}

std::uint64_t NextVoiceSendIncarnation(harken::Engine& engine) {
    if (engine.nextVoiceSendIncarnation == UINT64_MAX) throw harken::detail::LogicPreparationFailure{};
    return engine.nextVoiceSendIncarnation++;
}

VnResult PrepareVoiceSendBacking(harken::Engine& engine, VnVoiceHandle render,
    const harken::VoiceSendConfigs& sends, bool resetEdited, std::uint32_t editedSlot,
    harken::VoiceSendSet** out) noexcept {
    *out = nullptr;
    try {
    std::vector<harken::VoiceSendDefinition> definitions;
    definitions.reserve(sends.size());
    for (const auto& send : sends) {
        if (!send.active) continue;
        definitions.push_back({send.slot, send.targetBusIndex, send.targetBusGeneration,
            send.levelDb, send.incarnation});
    }
    const auto status = engine.voices.PrepareVoiceSendSet(render, definitions, resetEdited, editedSlot, out);
    if (status != VN_OK) return status;
    if (!engine.mixer.PreparePreparedChannelBacking(engine.voices.ConstructedSlotCount())) {
        engine.voices.CancelVoiceSendSet(**out);
        *out = nullptr;
        engine.voices.DrainVoiceSendSets();
        return VN_DEVICE_ERROR;
    }
    return VN_OK;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return VN_DEVICE_ERROR; }
}

void CommitVoiceSendMirror(harken::Engine& engine, VnVoiceHandle render,
    const harken::VoiceSendConfigs& sends) noexcept {
    const auto slot = static_cast<std::uint32_t>(render);
    ResetVoiceSendMirror(engine, slot);
    engine.voiceSendConfig[slot] = sends;
    engine.voiceSendActive += sends.size();
    UpdateSendHighWater(engine);
}

void CancelPreparedVoiceSends(harken::Engine& engine, harken::PreparedVoiceSends& prepared) noexcept {
    if (prepared.set != nullptr) engine.voices.CancelVoiceSendSet(*prepared.set);
    prepared = {};
}

VnResult PrepareFutureVoiceSends(harken::Engine& engine, VnVoiceHandle render,
    const harken::VoiceSendConfigs& sends, harken::PreparedVoiceSends& prepared) noexcept {
    if (prepared.render == render && prepared.snapshot == sends) return VN_OK;
    harken::VoiceSendSet* next = nullptr;
    if (!sends.empty()) {
        const auto status = PrepareVoiceSendBacking(engine, render, sends, false, 0, &next);
        if (status != VN_OK) return status;
    }
    CancelPreparedVoiceSends(engine, prepared);
    prepared.set = next;
    prepared.render = render;
    prepared.snapshot = sends;
    return VN_OK;
}

VnResult InstallFutureVoiceSends(harken::Engine& engine, VnVoiceHandle render,
    const harken::VoiceSendConfigs& sends, harken::PreparedVoiceSends& prepared) noexcept {
    if (prepared.render != render || !(prepared.snapshot == sends)) return VN_STALE_HANDLE;
    if (prepared.set != nullptr && !engine.voices.InstallPreparedVoiceSendSet(render, *prepared.set))
        return VN_STALE_HANDLE;
    prepared = {};
    CommitVoiceSendMirror(engine, render, sends);
    return VN_OK;
}

VnResult PrepareInitialVoiceSends(harken::Engine& engine, VnVoiceHandle render,
    const harken::VoiceSendConfigs& sends) {
    if (sends.empty()) {
        CommitVoiceSendMirror(engine, render, sends);
        return VN_OK;
    }
    harken::VoiceSendSet* set = nullptr;
    const auto status = PrepareVoiceSendBacking(engine, render, sends, false, 0, &set);
    if (status != VN_OK) return status;
    if (!engine.voices.InstallPreparedVoiceSendSet(render, *set)) {
        engine.voices.CancelVoiceSendSet(*set);
        return VN_STALE_HANDLE;
    }
    CommitVoiceSendMirror(engine, render, sends);
    return VN_OK;
}

VnResult ApplyVoiceSendLive(harken::Engine& engine, VnVoiceHandle render,
    std::uint32_t sendSlot, std::uint32_t targetBusIndex, float levelDb) noexcept {
    try {
    const auto slot = static_cast<std::uint32_t>(render);
    auto candidate = engine.voiceSendConfig[slot].WithSet({true, targetBusIndex, levelDb,
        engine.buses.GenerationAt(targetBusIndex), sendSlot, NextVoiceSendIncarnation(engine)});
    harken::VoiceSendSet* set = nullptr;
    const auto status = PrepareVoiceSendBacking(engine, render, candidate, true, sendSlot, &set);
    if (status != VN_OK) return status;
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodeSetVoiceSend;
    command.flags = harken::kCommandFlagVoiceSendSet;
    command.payload.setVoiceSend.handle = render;
    command.payload.setVoiceSend.setAddress = reinterpret_cast<std::uint64_t>(set);
    harken::CommandQueue::BatchReservation reservation;
    harken::CommandQueue::PreparedBatchProof proof;
    if (!engine.commands.ReserveBatch(1, &reservation)) {
        engine.voices.CancelVoiceSendSet(*set);
        return VN_BACKPRESSURE;
    }
    if (!engine.commands.ProvePreparedBatch(&reservation, &command, 1, &proof) ||
        !harken::PrepareBusActivityWake(engine, reservation, {&command, 1}, proof)) {
        proof.Release();
        engine.commands.CancelReservedBatch(&reservation);
        engine.voices.CancelVoiceSendSet(*set);
        return VN_DEVICE_ERROR;
    }
    set->phase.store(harken::VoiceSendSet::Phase::Queued, std::memory_order_release);
    const auto published = engine.commands.ConsumePreparedBatch(std::move(proof));
    assert(published.Count() == 1);
    (void)published;
    CommitVoiceSendMirror(engine, render, candidate);
    return VN_OK;
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return VN_DEVICE_ERROR; }
}

bool DynamicInfluenceReaches(
    harken::Engine& engine, std::uint32_t fromBus,
    std::uint32_t targetBus,
    const harken::DynamicRouteDefinition* routeReplacement) {
    const std::uint32_t count = engine.buses.BusCount();
    if (fromBus >= count || targetBus >= count) {
        return false;
    }
    std::fill_n(engine.influenceVisited.data(), count,
                static_cast<std::uint8_t>(0));
    std::uint32_t stackSize = 0;
    engine.influenceVisited[fromBus] = 1;
    engine.influenceStack[stackSize++] = fromBus;
    const std::uint32_t sendSlots = engine.config.busSendSlotsPerBus;
    while (stackSize != 0) {
        const std::uint32_t bus = engine.influenceStack[--stackSize];
        if (bus == targetBus) {
            return true;
        }
        const auto visit = [&](std::uint32_t next) {
            if (next < count && engine.influenceVisited[next] == 0) {
                engine.influenceVisited[next] = 1;
                engine.influenceStack[stackSize++] = next;
            }
        };
        if (bus != 0) {
            visit(engine.buses.ParentOf(bus));
        }
        for (const auto& edge : engine.busSends.From(bus)) visit(edge.target);
        bool replacementSeen = false;
        engine.dynamicRoutes.ForEachDefinition(
            [&](const harken::DynamicRouteDefinition& live) {
                const harken::DynamicRouteDefinition* selected = &live;
                if (routeReplacement != nullptr &&
                    live.tableIndex == routeReplacement->tableIndex) {
                    replacementSeen = true;
                    selected = routeReplacement;
                }
                if (selected->sourceKind == VN_DYNAMIC_SOURCE_BUS &&
                    selected->sourceIndex == bus) {
                    visit(selected->targetBusIndex);
                }
            });
        if (routeReplacement != nullptr && !replacementSeen &&
            routeReplacement->sourceKind == VN_DYNAMIC_SOURCE_BUS &&
            routeReplacement->sourceIndex == bus) {
            visit(routeReplacement->targetBusIndex);
        }
    }
    return false;
}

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

harken::TraceCallScribe TraceStateful(harken::Engine* engine,
                                     std::uint16_t callId) noexcept {
    engine->statefulCallSeen = true;
    engine->traceOriginWorldProbeOnly = false;
    return TraceQuery(engine, callId);
}

void JournalCanonicalPackVintage2(
    harken::TraceCallScribe& trace, const harken::Engine& engine,
    std::uint64_t packStableId, std::uint64_t contentRevision,
    std::uint64_t expectedContentHash, std::uint32_t providerTag,
    const std::vector<harken::PackDependencyEdge>* incomingEdges,
    VnPackHandle returnedHandle, bool recordReturnedHandle) noexcept {
    trace.U32(2)
        .U64(packStableId)
        .U64(contentRevision)
        .U64(expectedContentHash)
        .U32(providerTag)
        .U32(0);
    std::uint32_t closureCount = 0;
    if (incomingEdges != nullptr) {
        for (const auto& edge : *incomingEdges) {
            if (edge.required01 != 0 && edge.prerequisitePackStableId != 0) ++closureCount;
        }
    }
    trace.U32(closureCount);
    if (incomingEdges != nullptr) {
        const auto* published = engine.packComposition.Published();
        for (const harken::PackDependencyEdge& edge : *incomingEdges) {
            if (edge.required01 == 0 || edge.prerequisitePackStableId == 0) {
                continue;
            }
            trace.U64(edge.prerequisitePackStableId).U64(0);
        }
    }
    if (recordReturnedHandle) {
        trace.U64(returnedHandle);
    }
    const auto* published = engine.packComposition.Published();
    const std::uint64_t generation =
        published != nullptr ? published->compositeGeneration : 0;
    std::uint32_t ownerCount = 0;
    if (published != nullptr) {
        for (const auto& owner : published->owners) {
            if (owner.readiness == harken::PackOwnerReadiness::Active) {
                ++ownerCount;
            }
        }
    }
    trace.U64(generation).U32(ownerCount);
}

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

void RecordCurrentWorldLoadTrace(
    harken::Engine* engine, const char* utf8Path, VnResult result,
    const VnCurrentWorldLoadReport& report,
    harken::TraceCurrentWorldImageTagV1 imageTag,
    harken::TraceCurrentWorldCaptureDispositionV1 disposition,
    bool observedLengthKnown, bool wholeArtifactHashKnown,
    std::uint64_t observedFileBytes, std::uint64_t wholeArtifactHash,
    const std::uint8_t* capturedPrefix, std::size_t capturedPrefixBytes,
    const std::uint8_t* capturedSuffix = nullptr,
    std::size_t capturedSuffixBytes = 0) noexcept {
    const std::size_t capturedBytes =
        capturedPrefixBytes + capturedSuffixBytes;
    harken::TraceCallScribe trace =
        TraceStateful(engine, harken::kTraceCallLoadCurrentWorld);
    trace.U32(1)
        .Str(utf8Path)
        .U32(static_cast<std::uint32_t>(harken::detail::NormalizeApiResult(result)))
        .U32(report.structSize)
        .U32(report.status)
        .U32(static_cast<std::uint32_t>(report.result))
        .U32(report.reserved0)
        .U64(report.priorGeneration)
        .U64(report.resultGeneration)
        .U64(report.runtimeSemanticFingerprint)
        .U64(report.capabilityMask)
        .U64(report.bodyBytes)
        .U64(report.bodyChecksum)
        .U32(static_cast<std::uint32_t>(imageTag))
        .U32(static_cast<std::uint32_t>(disposition))
        .U32(observedLengthKnown ? 1u : 0u)
        .U32(wholeArtifactHashKnown ? 1u : 0u)
        .U64(observedFileBytes)
        .U64(wholeArtifactHash)
        .U64(capturedBytes)
        .Bytes(capturedPrefix, capturedPrefixBytes)
        .Bytes(capturedSuffix, capturedSuffixBytes);
}

} // namespace

namespace harken {

bool ProspectiveTopologyIsAcyclic(
    Engine& engine, const ProspectiveTopologyView* prospective) {
    if (prospective == nullptr || prospective->feederCount == nullptr ||
        prospective->emittedFeeders == nullptr ||
        prospective->emitted == nullptr) {
        return false;
    }
    std::uint32_t orderCount = 0;
    return TopoSortBuses(engine, kInvalidBusIndex, kInvalidBusIndex, nullptr,
                         kInvalidBusIndex, kInvalidBusIndex, &orderCount,
                         nullptr, false, kInvalidBusIndex, 0xFFFFFFFFu, nullptr, 0,
                         nullptr, 0, nullptr, 0, nullptr, 0, prospective);
}

void FillLiveOrPreparedPlan(Engine& engine, TopologyPlanPool& plans,
                            std::uint32_t planIndex,
                            const ProspectiveTopologyView* prospective) {
    FillPlan(engine, planIndex, nullptr, false, kInvalidBusIndex, 0xFFFFFFFFu,
             nullptr, 0, nullptr, 0, nullptr, nullptr, nullptr, 0, nullptr, 0,
             prospective, &plans);
    // U2 vintage-1 publication is TopologyAndSendsNeutralProperties only.
    // Live FillPlan copies Studio-authored fold state; the prepared extra
    // pool must replace that with the profile mix/device tables so Commit
    // cannot carry a prior Vn_SetBusOutputLayout into paired Preview.
    const std::uint32_t slotCount = plans.View(planIndex).slotCount;
    std::uint32_t* layouts = plans.OutputLayoutData(planIndex);
    plans.SetMixLayout(planIndex, engine.config.mixChannelLayout);
    float* volumeDb = plans.PreparedBusVolumeDbData(planIndex);
    float* outputVolumeDb = plans.PreparedBusOutputVolumeDbData(planIndex);
    std::uint32_t* volumeRampMs = plans.PreparedBusVolumeRampMsData(planIndex);
    std::uint8_t* volumeApply = plans.BusVolumeApplyData(planIndex);
    const VnBusId* busIds = plans.BusIdsData(planIndex);
    const std::uint8_t* alive = plans.AliveData(planIndex);
    for (std::uint32_t i = 0; i < slotCount; ++i) {
        const bool master =
            alive[i] != 0 && busIds[i] == VN_BUS_MASTER;
        const std::uint32_t dstLayout =
            master ? engine.config.deviceChannelLayout
                   : engine.config.mixChannelLayout;
        layouts[i] = dstLayout;
        plans.SetCustomDownmix(planIndex, i, {});
        volumeDb[i] = 0.0f;
        outputVolumeDb[i] = 0.0f;
        volumeRampMs[i] = 0;
        volumeApply[i] = 0;
    }
}

void FillLiveSignalTopology(Engine& engine, std::uint32_t planIndex) {
    FillPlan(engine, planIndex);
}

bool AdmitSingleLiveCommand(Engine& engine) {
    return AdmitSingleCommand(engine);
}

bool AdmitLiveCommandBatch(const Engine& engine, std::uint32_t count) {
    return AdmitCommandBatch(engine, count);
}

bool LiveCommandBatchFitsCapacities(const Engine& engine, std::uint32_t count) {
    return AtomicBatchFitsCapacities(engine, count);
}

void ClearPairedInstallAckIdentity(Engine& engine, std::uint32_t planIndex) {
    if (planIndex < engine.projectGenerationInstallAckSideTable.size()) {
        engine.projectGenerationInstallAckSideTable[planIndex] = {};
    }
}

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

VnResult PlayImpl(const VnPlayDesc* desc, VnVoiceHandle* outHandle,
                  const harken::MonitorRequestContext& request, bool actionEmitterPlay,
                  bool* outDemotedToTwoD, harken::monitor::RequestObservation* observation) {
    if (outDemotedToTwoD != nullptr) {
        *outDemotedToTwoD = false;
    }
    harken::Engine* engine = harken::detail::g_engine;
    if (engine == nullptr) {
        return VN_NOT_INITIALIZED;
    }
    if (engine->callbackFatalSticky) {
        return VN_NOT_INITIALIZED;
    }
    // Direct plays can arrive between Update calls after audio published a
    // park outcome. Drain first so a released Render slot never carries an
    // occupied mailbox into the next pressure admission on that slot.
    DrainStreamParkMailboxes(*engine);
    // structSize versions the struct across three vintages: the current full
    // size, the vintage that predates the appended emitter/priority fields,
    // and the vintage that also predates loopCount (offsetof marks each field's
    // start, the VnConfig vintage precedent). Appended fields of an older
    // caller read as their defaults; do not remap loopCount 0 (it means
    // infinite).
    const std::uint32_t loopVintageSize =
        static_cast<std::uint32_t>(offsetof(VnPlayDesc, loopCount));
    const std::uint32_t priorityVintageSize =
        static_cast<std::uint32_t>(offsetof(VnPlayDesc, emitterHandle));
    // Past the end of the last field of the emitter/priority vintage, so the
    // presence test below stays true for a caller compiled at this size after
    // something is appended. Testing it against sizeof would silently ignore a
    // priority and an emitter such a caller did set.
    const std::uint32_t emitterPriorityPresentSize =
        static_cast<std::uint32_t>(offsetof(VnPlayDesc, priority) +
                                   sizeof(VnPlayDesc::priority));
    if (desc == nullptr || outHandle == nullptr ||
        (desc->structSize != sizeof(VnPlayDesc) &&
         desc->structSize != priorityVintageSize &&
         desc->structSize != loopVintageSize)) {
        return VN_INVALID_ARG;
    }
    if (observation) {
        observation->TargetContent(desc->soundId, harken::monitor::kContentMedia);
        observation->Submitted();
    }
    // reserved0 is the play-flag bit field. It sits ahead of every vintage
    // boundary, so an older caller has the storage — but not the entry points
    // the flags pair with, so any bit set there is a mis-set field rather than
    // a request. Within the full vintage only defined bits are accepted:
    // refusing an unknown bit keeps the field's meaning single-valued, where
    // ignoring one would silently drop a capability the caller believed it
    // asked for.
    if (desc->reserved0 != 0 &&
        (desc->structSize != sizeof(VnPlayDesc) ||
         (desc->reserved0 & ~static_cast<std::uint32_t>(
                                VN_PLAY_FLAG_STAGED_INSTALL)) != 0)) {
        return VN_INVALID_ARG;
    }
    // A staged install publishes nothing here: it resolves, reserves and stages
    // the whole start. Vn_CommitVoiceStart admits and publishes one indivisible
    // command batch, and the audio side applies it within one quantum. A caller
    // that installs onto a started voice cannot preserve that boundary, since the
    // audio side renders whatever it has when a block comes due.
    const bool stagedInstall =
        (desc->reserved0 &
         static_cast<std::uint32_t>(VN_PLAY_FLAG_STAGED_INSTALL)) != 0;
    std::uint32_t loopCount =
        (desc->structSize >= priorityVintageSize) ? desc->loopCount : 1u;
    // priority defaults to 128 for a caller whose struct predates the field;
    // when present it is 0..255 (0 is the lowest valid priority, not "unset").
    const std::uint32_t priority =
        (desc->structSize >= emitterPriorityPresentSize) ? desc->priority
                                                         : 128u;
    if (desc->structSize >= emitterPriorityPresentSize &&
        desc->priority > 255u) {
        return VN_INVALID_ARG;
    }
    // emitterHandle (present only at the full vintage; 0 = none) attaches the
    // voice to an emitter. A nonzero handle that does not name a live emitter
    // is a stale handle — refuse the play before any side effect, benignly, so
    // a caller racing a destroy gets VN_STALE_HANDLE rather than a wrong-scope
    // voice.
    const VnEmitterHandle emitterHandle =
        (desc->structSize >= emitterPriorityPresentSize)
            ? desc->emitterHandle
            : 0u;
    if (emitterHandle != 0 && !engine->emitters.IsPublicLive(emitterHandle)) {
        return VN_STALE_HANDLE;
    }
    const auto emitterOrigin = engine->monitorEmitters.CaptureOrigin(emitterHandle);
    // Non-finite values must be refused up front: a NaN or infinity ratio
    // reaches the resampler's read position where float-to-integer
    // conversion is undefined behavior. isfinite also rejects NaN that
    // ordinary range comparisons let through.
    if (!std::isfinite(desc->pitchRatio) || desc->pitchRatio < 0.0f ||
        desc->pitchRatio > 64.0f) {
        return VN_INVALID_ARG;
    }
    if (!std::isfinite(desc->volumeDb) ||
        !harken::TryVolumeGainFromDb(desc->volumeDb)) {
        return VN_INVALID_ARG;
    }
    // The spatial mode is a two-value flag; anything else came from a
    // header vintage this engine does not know and is refused rather than
    // guessed at. A 3D voice's initial position becomes acoustic input,
    // so it is validated like every other spatial vector; a 2D voice's
    // position fields stay inert storage, exactly the pre-3D behavior.
    if (desc->spatialized > 1u) {
        return VN_INVALID_ARG;
    }
    bool spatialized = desc->spatialized == 1u;
    if (spatialized &&
        (!std::isfinite(desc->positionX) ||
         !std::isfinite(desc->positionY) ||
         !std::isfinite(desc->positionZ))) {
        return VN_INVALID_ARG;
    }
    const std::uint32_t busIndex = engine->buses.FindIndex(desc->busId);
    if (busIndex == harken::kInvalidBusIndex) {
        return VN_UNKNOWN_ID;
    }

    const VnSoundId originPlayable = desc->soundId;
    const VnSoundId playableId = desc->soundId;
    const auto reference = engine->registry.ReferenceOf(playableId, engine->registry.CookieOf(playableId));
    if (!reference.Valid()) return VN_UNKNOWN_ID;
    const auto view = reference.View();
    const auto range = reference.Range();
    const bool isStream = !view.Valid() && range != nullptr;
    if (!view.Valid() && !isStream) return VN_UNKNOWN_ID;
    harken::StreamManager::StreamFacts streamFacts;
    std::shared_ptr<const harken::PackMediaRange> preparationLease;
    if (isStream) {
        const auto resolved = engine->streams.ResolvePackSource(range, &streamFacts, &preparationLease);
        if (resolved != VN_OK) return resolved;
    }
    const std::uint32_t sourceSampleRate =
        isStream ? streamFacts.sampleRate : view.sampleRate;
    const harken::ResampleProfile resampleProfile =
        harken::SelectResampleProfile(
            sourceSampleRate, engine->config.mixRate.SampleRate());
    const harken::PackLogicImage::VoiceRecipe* voiceRecipe =
        FindPlayVoiceRecipe(*engine, originPlayable, playableId);
    // A playback block is emitted only for an authored non-default pass count,
    // so its presence is the authoring decision and outranks the descriptor.
    if (voiceRecipe != nullptr && voiceRecipe->playback.present != 0) {
        loopCount = voiceRecipe->playback.loopCount;
    }
    const std::uint32_t recipeBindingCount =
        voiceRecipe == nullptr
            ? 0u
            : static_cast<std::uint32_t>(voiceRecipe->Bindings().size());
    const auto recipeBindingStorage = voiceRecipe ? voiceRecipe->bindingStorage : nullptr;
    const std::uint32_t recipeTargets =
        UniqueRecipeTargetCount(*engine, voiceRecipe);

    // Spatial mono/stereo sources retain their channels through processing.
    // Unsupported wider sources are refused consistently for direct and Action plays.
    const std::uint32_t sourceChannels =
        isStream ? streamFacts.channelCount : view.channelCount;
    if (spatialized && sourceChannels > 2) return VN_INVALID_ARG;
    // Resolve the loop region on the logic side so the audio thread performs
    // no lookups: loopable metadata contributes its loop points, everything
    // else loops over the whole file. The stream path passes the resolved
    // region to the streaming thread; the audio thread still consumes only
    // the ring's ordinary end-of-data signal.
    std::uint64_t loopStart = isStream ? 0 : view.loop.startFrame;
    std::uint64_t loopEnd = isStream ? streamFacts.frameCount : view.LoopEndFrame();
    if (isStream) {
        if ((streamFacts.flags & HK_PACK_MEDIA_FLAG_LOOPABLE) != 0) {
            const std::uint64_t end =
                streamFacts.loopEndFrame == 0 ? streamFacts.frameCount
                                               : streamFacts.loopEndFrame;
            if (streamFacts.loopStartFrame < end &&
                end <= streamFacts.frameCount) {
                loopStart = streamFacts.loopStartFrame;
                loopEnd = end;
            }
        }
    } else {
        const harken::PackEntry* loopEntry =
            engine->packs.FindEntryBySound(playableId, engine->registry);
        if (loopEntry != nullptr &&
            (loopEntry->flags & HK_PACK_MEDIA_FLAG_LOOPABLE) != 0) {
            const std::uint64_t end = (loopEntry->loopEndFrame == 0)
                                          ? view.frames
                                          : loopEntry->loopEndFrame;
            // The loader validated loopStart < loopEnd <= frameCount; stay
            // defensive here, collapsing any region that is not strictly
            // inside the resolved length to whole-file.
            if (loopEntry->loopStartFrame < end && end <= view.frames) {
                loopStart = loopEntry->loopStartFrame;
                loopEnd = end;
            }
        }
    }

    // Binding acceptance (sections 5.3/5.7), before any admission or slot
    // claim so every refusal below is side-effect-free. The resolved
    // attachment set pins WHOLE or refuses: a set beyond the per-voice instance slots
    // refuses the play (the no-binding code, instance pool named in the
    // log; the spec pins the resolved set, never a truncation). The
    // section-10.4 worst-case demand for the set's unique targets is
    // reserved HERE, at the earliest failure point, so instantiation at
    // onset (or right below, for an immediate start) cannot fail the
    // capacity gate; the guard releases the reservation on every later
    // refusal path, and success hands it to the pending record, the
    // park hold, or the immediate instantiation.
    const auto pinCount = std::uint64_t{engine->bindings.VoiceAttachmentCount(originPlayable)} +
        (originPlayable == playableId ? 0u : engine->bindings.VoiceAttachmentCount(playableId));
    if (pinCount > UINT32_MAX) return VN_OUT_OF_MEMORY;
    // Borrow reusable control-side storage. Nested calls get independent vectors;
    // pending or parked starts move their accepted storage into their own records.
    struct BindingAdmissionStorage {
        harken::Engine& engine;
        std::vector<harken::PendingStartRecord::PinnedBinding> pins;
        std::vector<harken::ParamSystem::PreparedBindingToken> preparations;
        explicit BindingAdmissionStorage(harken::Engine& owner) : engine(owner) {
            pins.swap(engine.voiceBindingAdmissionScratch);
            preparations.swap(engine.voiceBindingPreparationScratch);
        }
        ~BindingAdmissionStorage() {
            preparations.clear();
            pins.clear();
            if (pins.capacity() > engine.voiceBindingAdmissionScratch.capacity())
                pins.swap(engine.voiceBindingAdmissionScratch);
            if (preparations.capacity() > engine.voiceBindingPreparationScratch.capacity())
                preparations.swap(engine.voiceBindingPreparationScratch);
        }
    } admissionStorage(*engine);
    auto& pinnedBindingStorage = admissionStorage.pins;
    pinnedBindingStorage.resize(static_cast<std::size_t>(pinCount));
    auto* pinnedBindings = pinnedBindingStorage.data();
    std::uint32_t pinnedTargetMask = 0;
    bool hasVariableBindings = false;
    const std::uint32_t matchedBindingCount = MatchVoiceAttachments(
        *engine, originPlayable, playableId, pinnedBindings, static_cast<std::uint32_t>(pinCount),
        pinnedTargetMask, hasVariableBindings);
    assert(matchedBindingCount == pinCount);
    const auto pinnedTargets = static_cast<std::uint32_t>(std::popcount(pinnedTargetMask));
    auto& preparedBindings = admissionStorage.preparations;
    if (!harken::PrepareVoiceBindings(*engine, preparedBindings, matchedBindingCount))
        return VN_BACKPRESSURE;
    const auto resolveInitialVoiceDb = [&](const harken::VariableReadCutReader* reader,
                                           double* result) {
        double bindingsDb = 0.0;
        for (std::uint32_t i = 0; i < matchedBindingCount; ++i) {
            float contribution = 0;
            if (!TryVoiceVolumeBindingContribution(
                    *engine, emitterHandle, pinnedBindings[i].bindingId, &contribution, reader)) return VN_BACKPRESSURE;
            bindingsDb = harken::AddFiniteContributions(bindingsDb, contribution);
        }
        for (std::uint32_t i = 0; i < recipeBindingCount; ++i) {
            float contribution = 0;
            if (!TryVoiceVolumeBindingContribution(
                    *engine, emitterHandle, voiceRecipe->Bindings()[i], &contribution, reader)) return VN_BACKPRESSURE;
            bindingsDb = harken::AddFiniteContributions(bindingsDb, contribution);
        }
        // Match the authoritative Variable slot, then compose with the base.
        *result = harken::AddFiniteContributions(desc->volumeDb, bindingsDb);
        return VN_OK;
    };
    for (std::uint32_t i = 0;
         i < recipeBindingCount; ++i) {
        const harken::BindingTable::Definition* definition =
            engine->bindings.Find(voiceRecipe->Bindings()[i]);
        const bool variable = definition != nullptr &&
            definition->sourceKind == harken::BindingSourceKind::Variable;
        hasVariableBindings = hasVariableBindings || variable;
    }
    if (engine->variables.AdmissionClosed()) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    NativeReadCutPreparation variableCut{engine};
    if (!stagedInstall && hasVariableBindings) {
        if (!variableCut.Capture(emitterHandle)) return VN_BACKPRESSURE;
        for (std::uint32_t i = 0; i < matchedBindingCount; ++i)
            if (!variableCut.ReadBinding(pinnedBindings[i].bindingId)) return VN_BACKPRESSURE;
        for (std::uint32_t i = 0; i < recipeBindingCount; ++i)
            if (!variableCut.ReadBinding(voiceRecipe->Bindings()[i])) return VN_BACKPRESSURE;
    }
    const auto* initialReader = variableCut.Reader();
    double initialVoiceDb = 0.0;
    const auto initialVolumeResult = resolveInitialVoiceDb(initialReader, &initialVoiceDb);
    if (initialVolumeResult != VN_OK) return initialVolumeResult;
    if ((!stagedInstall || !hasVariableBindings) &&
        !VolumeStagesConvertible(initialVoiceDb, 0.0f)) {
        return VN_INVALID_ARG;
    }
    if (pinnedTargets > 0 &&
        !engine->propertyPublisher.TryGrowWorstCase(pinnedTargets,
                                                    &engine->logicLogRing)) {
        return VN_INVALID_CONFIG; // section 10.4, surfaced at acceptance
    }
    struct PinReservationGuard {
        harken::PropertyPublisher* publisher;
        std::uint32_t reserved;
        bool armed = true;
        ~PinReservationGuard() {
            if (armed && reserved > 0) {
                publisher->ShrinkWorstCase(reserved);
            }
        }
    } pinGuard{&engine->propertyPublisher, pinnedTargets};

    if (recipeBindingCount > 0) {
        const VnResult bindingRoom =
            engine->bindings.CanReserveVoiceEffectInstances(
                voiceRecipe->Bindings().data(), recipeBindingCount,
                &engine->logicLogRing);
        if (bindingRoom != VN_OK) {
            return bindingRoom;
        }
    }

    std::array<harken::PendingStartRecord::StagedEffect,
               harken::kMaxFxSlotsPerVoice>
        recipeEffects{};
    std::array<bool, harken::kMaxFxSlotsPerVoice> recipeBypass{};
    struct RecipeEffectGuard {
        harken::Engine* engine;
        std::array<harken::PendingStartRecord::StagedEffect,
                   harken::kMaxFxSlotsPerVoice>* effects;
        bool armed = false;
        ~RecipeEffectGuard() {
            if (armed) {
                RecycleRecipeEffects(*engine, *effects);
            }
        }
    } recipeGuard{engine, &recipeEffects};
    const auto stageRecipe = [&](bool prepared = false) {
        const VnResult result = StageVoiceRecipe(
            *engine, voiceRecipe, &recipeEffects, &recipeBypass, prepared);
        recipeGuard.armed = result == VN_OK;
        return result;
    };

    const double ratio =
        (desc->pitchRatio == 0.0f)
            ? 1.0
            : ClampWireRatio(static_cast<double>(desc->pitchRatio));

    harken::SpatialSourceState acceptedSource;
    acceptedSource.posX = desc->positionX;
    acceptedSource.posY = desc->positionY;
    acceptedSource.posZ = desc->positionZ;
    (void)engine->emitters.Pose(emitterHandle, &acceptedSource);
    double immediateAudibilityDb = initialVoiceDb;
    if (spatialized && voiceRecipe != nullptr &&
        voiceRecipe->spatial.attenuationId != VnObjectId{}) {
        immediateAudibilityDb = harken::AddFiniteContributions(
            immediateAudibilityDb, engine->spatial.AttenuationVolumeDb(
                engine->emitters, voiceRecipe->spatial.attenuationId, acceptedSource.posX,
                acceptedSource.posY, acceptedSource.posZ,
                voiceRecipe->spatial.distanceScale, 0,
                acceptedSource.emitterDistanceScale));
    }
    harken::VoiceManager::RenderRequest freshRequest;
    freshRequest.kind = harken::VoiceManager::RequestKind::Fresh;
    freshRequest.priority = priority;
    freshRequest.audibilityDb = immediateAudibilityDb;
    freshRequest.residency =
        isStream ? harken::VoiceManager::Residency::RenderRequired
                 : harken::VoiceManager::Residency::
                       ApproximateParkingAllowed;
    const bool virtualCapacityAvailable =
        !isStream &&
        engine->ledger.ParkedCount() <
            engine->config.voiceCapacity.Virtual();
    harken::VoiceManager::FreeRender noFree;
    const harken::VoiceManager::Decision virtualDecision =
        engine->voiceManager.Decide(
            freshRequest, engine->config.audibilityParkEnabled != 0,
            virtualCapacityAvailable, engine->config.parkThresholdDb,
            /*stealPolicy=*/0, noFree, nullptr, 0);
    // An immediately inaudible resident PCM voice can be born Virtual when
    // every current voice-volume term is known before admission. A staged
    // install's terms are not all known yet — the caller has not installed its
    // gain, attenuation or effects — so it stages instead and is judged at its
    // commit, against the complete state.
    if (!stagedInstall && virtualDecision.kind ==
        harken::VoiceManager::DecisionKind::DirectVirtual) {
        CaptureVoiceRecipeConfig(voiceRecipe, engine->CurrentProjectId(),
            &recipeEffects, &recipeBypass);
        VnVoiceHandle pendingPublic = 0;
        std::uint32_t pendingSlot = 0;
        if (!engine->ledger.AcquirePending(
                &pendingPublic, &pendingSlot, priority, request, emitterOrigin, desc->soundId)) {
            engine->voices.NoteNoVoiceRefusal();
            return VN_NO_VOICE;
        }
        if (recipeBindingCount > 0) {
            const VnResult reserved =
                engine->bindings.ReserveVoiceEffectInstances(
                    pendingPublic, voiceRecipe->Bindings().data(),
                    recipeBindingCount, &engine->logicLogRing);
            if (reserved != VN_OK) {
                engine->ledger.CancelPending(pendingSlot);
                return reserved;
            }
        }
        harken::PendingStartRecord& rec = engine->pendingStarts[pendingSlot];
        rec.Reset();
        rec.active = true;
        rec.publicHandle = pendingPublic;
        rec.isStream = false;
        rec.view = view;
        rec.soundId = playableId;
        rec.originPlayable = originPlayable;
        rec.loopStartFrame = loopStart;
        rec.loopEndFrame = loopEnd;
        rec.loopCount = loopCount;
        rec.baseVolumeDb = desc->volumeDb;
        rec.ratio = ratio;
        rec.resampleProfile = resampleProfile;
        rec.busIndex = busIndex;
        rec.busGeneration = engine->buses.GenerationAt(busIndex);
        rec.spatialized = spatialized;
        rec.source = acceptedSource;
        rec.priority = priority;
        rec.emitterHandle = emitterHandle;
        rec.pinnedBindings = std::move(pinnedBindingStorage);
        rec.pinnedBindingCount = matchedBindingCount;
        rec.pinnedReservedTargets = pinnedTargets;
        rec.preparedBindings = std::move(preparedBindings);
        AdoptVoiceRecipe(*engine, rec, voiceRecipe, recipeBindingStorage, recipeEffects, recipeBypass);
        recipeGuard.armed = false;
        pinGuard.armed = false;
        if (view.useCount != nullptr) {
            view.useCount->fetch_add(1, std::memory_order_relaxed);
            rec.heldPcmRef = true;
        }
        if (CommitDirectParkPending(*engine, pendingSlot, initialReader) !=
            DirectParkPendingResult::Parked) {
            AbandonPendingStart(*engine, pendingSlot);
            return VN_DEVICE_ERROR;
        }
        *outHandle = pendingPublic;
        return VN_OK;
    }

    // A staged install stays in the pending-start ledger until the caller's
    // commit admits and publishes one indivisible command batch.
    if (stagedInstall) {
        if (isStream) {
            // Guarantee the deferred stream start a slot the same way the
            // steal path does: only free capacity beyond the outstanding
            // reservations counts, and the reservation taken below keeps this
            // start's slot from being handed out twice.
            if (engine->streams.FreeSlotCount() <=
                engine->pendingStreamReservations) {
                return VN_NO_STREAM;
            }
        }
        const VnResult recipeStaged = stageRecipe();
        if (recipeStaged != VN_OK) {
            return recipeStaged;
        }
        VnVoiceHandle pendingPublic = 0;
        std::uint32_t pendingSlot = 0;
        if (!engine->ledger.AcquirePending(&pendingPublic, &pendingSlot,
                                           priority, request, emitterOrigin, desc->soundId)) {
            engine->voices.NoteNoVoiceRefusal();
            return VN_NO_VOICE;
        }
        if (recipeBindingCount > 0) {
            const VnResult reserved =
                engine->bindings.ReserveVoiceEffectInstances(
                    pendingPublic, voiceRecipe->Bindings().data(),
                    recipeBindingCount, &engine->logicLogRing);
            if (reserved != VN_OK) {
                engine->ledger.CancelPending(pendingSlot);
                return reserved;
            }
        }
        harken::PendingStartRecord& rec = engine->pendingStarts[pendingSlot];
        rec.Reset();
        rec.active = true;
        rec.publicHandle = pendingPublic;
        // Hold the record out of the deferred pass until the caller commits.
        rec.stagedInstall = stagedInstall;
        rec.isStream = isStream;
        rec.priority = priority;
        rec.emitterHandle = emitterHandle;
        rec.baseVolumeDb = desc->volumeDb;
        rec.ratio = ratio;
        rec.resampleProfile = resampleProfile;
        rec.busIndex = busIndex;
        rec.busGeneration = engine->buses.GenerationAt(busIndex);
        rec.spatialized = spatialized;
        rec.source = acceptedSource;
        rec.loopStartFrame = loopStart;
        rec.loopEndFrame = loopEnd;
        rec.loopCount = loopCount;
        // The Sound id this deferred start named, stamped onto the render
        // slot's origin when the start lands.
        rec.originPlayable = originPlayable;
        // The registered Sound id kept for the deferred-start play facts.
        rec.soundId = playableId;
        // Pin the resolved attachment set at acceptance (section 5.7):
        // "resolve first, then schedule" extends to bindings — attaching
        // or detaching after this point does not alter this queued play.
        // Identities only: the curves are read at onset, so a Replace in
        // the gap is live on the first audible block. The acceptance-
        // reserved worst-case demand rides the record from here on.
        rec.pinnedBindings = std::move(pinnedBindingStorage);
        rec.pinnedBindingCount = matchedBindingCount;
        rec.pinnedReservedTargets = pinnedTargets;
        rec.preparedBindings = std::move(preparedBindings);
        AdoptVoiceRecipe(*engine, rec, voiceRecipe, recipeBindingStorage, recipeEffects, recipeBypass);
        recipeGuard.armed = false;
        pinGuard.armed = false;
        if (isStream) {
            // Pin the stream registration and reserve a slot for the onset,
            // exactly as a steal-deferred stream start does.
            rec.streamFileIndex = streamFacts.fileIndex;
            rec.streamFacts = streamFacts;
            rec.heldStreamRef =
                engine->streams.AcquirePendingRef(streamFacts.fileIndex);
            if (!rec.heldStreamRef) {
                AbandonPendingStart(*engine, pendingSlot);
                return VN_NO_STREAM;
            }
            ++engine->pendingStreamReservations;
            rec.heldStreamReservation = true;
        } else {
            rec.view = view;
            // Hold a use-count reference so the resolved PCM survives the
            // onset window; the deferred start transfers it to the live
            // voice.
            if (view.useCount != nullptr) {
                view.useCount->fetch_add(1, std::memory_order_relaxed);
                rec.heldPcmRef = true;
            }
        }
        *outHandle = pendingPublic;
        return VN_OK;
    }

    harken::VoiceManager::Decision admission;
    if (!DecideRenderAdmission(*engine, freshRequest,
                               virtualCapacityAvailable, &admission)) {
        engine->voices.NoteNoVoiceRefusal();
        return VN_NO_VOICE;
    }
    if (admission.kind == harken::VoiceManager::DecisionKind::Refuse ||
        admission.kind ==
            harken::VoiceManager::DecisionKind::DirectVirtual) {
        engine->voices.NoteNoVoiceRefusal();
        return VN_NO_VOICE;
    }
    harken::VoiceManager::FreeRender freeRender;
    if (admission.kind == harken::VoiceManager::DecisionKind::Steal) {
        // Steal: choose a victim among live voices with priority <= incoming
        // under the configured policy (quietest / oldest). No candidate degrades
        // to VN_NO_VOICE like refuse.
        const VnVoiceHandle victim = admission.victimRenderHandle;
        if (victim == 0) {
            engine->voices.NoteNoVoiceRefusal();
            return VN_NO_VOICE;
        }
        if (PreflightStreamVictimCompletion(*engine, victim) ==
            StreamVictimCompletionGuard::CompletionGuarded) {
            return VN_BACKPRESSURE;
        }
        // A stream incoming needs a stream slot at start, not just a voice
        // slot. Preflight it here, side-effect-free, so the deferred start is
        // bounded. A slot is guaranteed only if either:
        //   - an unreserved free slot exists now (free slots exceed the slots
        //     already promised to other pending starts), which this start then
        //     reserves so a later admission cannot overbook the same slot; or
        //   - the chosen victim is itself a stream voice, whose release frees a
        //     stream slot promised to this start (each victim is stolen at most
        //     once — already-stolen voices are excluded from candidates).
        // Both cases take a reservation (committed in the staging block below,
        // after AcquirePending succeeds, so a later refusal leaks nothing):
        // even the victim's slot, once it frees and detaches, would otherwise
        // be claimable by an unrelated normal play before this deferred start
        // runs, reintroducing the unbounded spin. The guarantee is decided
        // here, before any side effect.
        if (isStream) {
            const bool unreservedFreeSlot =
                engine->streams.FreeSlotCount() >
                engine->pendingStreamReservations;
            bool streamGuaranteed = unreservedFreeSlot;
            if (!streamGuaranteed) {
                const std::uint32_t victimSlot =
                    static_cast<std::uint32_t>(victim);
                streamGuaranteed =
                    victimSlot < engine->voicePlayFacts.size() &&
                    engine->voicePlayFacts[victimSlot].valid &&
                    engine->voicePlayFacts[victimSlot].isStream;
            }
            if (!streamGuaranteed) {
                return VN_NO_STREAM;
            }
        }
        const VnResult recipeStaged = stageRecipe();
        if (recipeStaged != VN_OK) {
            return recipeStaged;
        }
        // Reserve the incoming voice as a pending-start entry (deferred start).
        VnVoiceHandle pendingPublic = 0;
        std::uint32_t pendingSlot = 0;
        if (!engine->ledger.AcquirePending(&pendingPublic, &pendingSlot,
                                           priority, request, emitterOrigin, desc->soundId)) {
            engine->voices.NoteNoVoiceRefusal();
            return VN_NO_VOICE;
        }
        if (recipeBindingCount > 0) {
            const VnResult reserved =
                engine->bindings.ReserveVoiceEffectInstances(
                    pendingPublic, voiceRecipe->Bindings().data(),
                    recipeBindingCount, &engine->logicLogRing);
            if (reserved != VN_OK) {
                engine->ledger.CancelPending(pendingSlot);
                return reserved;
            }
        }
        // Stage every resource the deferred start needs before publishing the
        // victim claim or mutating the victim.
        harken::PendingStartRecord& rec = engine->pendingStarts[pendingSlot];
        rec.Reset();
        rec.active = true;
        rec.publicHandle = pendingPublic;
        rec.isStream = isStream;
        rec.priority = priority;
        rec.emitterHandle = emitterHandle;
        rec.baseVolumeDb = desc->volumeDb;
        rec.ratio = ratio;
        rec.resampleProfile = resampleProfile;
        rec.busIndex = busIndex;
        rec.busGeneration = engine->buses.GenerationAt(busIndex);
        rec.spatialized = spatialized;
        rec.source = acceptedSource;
        rec.loopStartFrame = loopStart;
        rec.loopEndFrame = loopEnd;
        rec.loopCount = loopCount;
        // The Sound id stamped onto the render slot's origin when the deferred
        // start lands.
        rec.originPlayable = originPlayable;
        // The registered Sound id kept for the deferred-start play facts.
        rec.soundId = playableId;
        // Pin the resolved attachment set at acceptance (section 5.7),
        // exactly as the onset-deferred path does: identities, read
        // against current revisions when the steal-deferred start lands,
        // with the acceptance reservation riding the record.
        rec.pinnedBindings = std::move(pinnedBindingStorage);
        rec.pinnedBindingCount = matchedBindingCount;
        rec.pinnedReservedTargets = pinnedTargets;
        rec.preparedBindings = std::move(preparedBindings);
        AdoptVoiceRecipe(*engine, rec, voiceRecipe, recipeBindingStorage, recipeEffects, recipeBypass);
        recipeGuard.armed = false;
        pinGuard.armed = false;
        if (isStream) {
            // A pending stream voice holds no stream slot; pin its
            // registration so the source survives the pending window and
            // cannot be swapped (unregister refuses VN_IN_USE while pinned).
            // The deferred start re-resolves the (guaranteed-live) source and
            // hands the pin off to the active stream's own count.
            rec.streamFileIndex = streamFacts.fileIndex;
            rec.streamFacts = streamFacts;
            rec.heldStreamRef =
                engine->streams.AcquirePendingRef(streamFacts.fileIndex);
            if (!rec.heldStreamRef) {
                AbandonPendingStart(*engine, pendingSlot);
                return VN_NO_STREAM;
            }
            // Reserve a stream slot for this deferred start (guaranteed above).
            ++engine->pendingStreamReservations;
            rec.heldStreamReservation = true;
        } else {
            rec.view = view;
            // Hold a use-count reference so the PCM survives while pending; the
            // deferred start transfers it to the live voice.
            if (view.useCount != nullptr) {
                view.useCount->fetch_add(1, std::memory_order_relaxed);
                rec.heldPcmRef = true;
            }
        }
        if (!AdmitCommandBatch(
                *engine, PendingStartCommandDemand(*engine, rec) + 1u)) {
            AbandonPendingStart(*engine, pendingSlot);
            engine->commands.NoteBackpressure();
            return VN_BACKPRESSURE;
        }
        const VnVoiceHandle futureRender =
            (static_cast<VnVoiceHandle>(
                 harken::VoiceManager::SuccessorGeneration(victim))
             << 32u) |
            static_cast<std::uint32_t>(victim);
        if (!PreparePendingEffectSeeds(*engine, rec, futureRender)) {
            AbandonPendingStart(*engine, pendingSlot);
            return VN_DEVICE_ERROR;
        }
        if (!engine->voices.PrepareSlotWorkingSet(static_cast<std::uint32_t>(victim),
                sourceChannels, resampleProfile)) {
            AbandonPendingStart(*engine, pendingSlot);
            engine->voices.NoteNoVoiceRefusal();
            return VN_NO_VOICE;
        }
        const StreamVictimWaitResult waitResult =
            TryWaitStreamVictim(*engine, victim, pendingPublic);
        if (waitResult == StreamVictimWaitResult::Refused) {
            AbandonPendingStart(*engine, pendingSlot);
            engine->voices.NoteNoVoiceRefusal();
            return VN_NO_VOICE;
        }
        if (waitResult == StreamVictimWaitResult::NotApplicable) {
            if (!engine->voiceManager.PublishClaim(victim,
                                                   pendingPublic)) {
                AbandonPendingStart(*engine, pendingSlot);
                engine->voices.NoteNoVoiceRefusal();
                return VN_NO_VOICE;
            }
            // The exact claim is now visible to every other admission path.
            // Commit the victim's bounded stop only after all fallible staging
            // completed.
            engine->ledger.MarkStolen(victim);
            ++engine->voiceStolenCount;
            harken::CommandRecord stop{};
            stop.opcode = harken::kOpcodeStop;
            stop.payload.stop.handle = victim;
            stop.payload.stop.fadeFrames = engine->config.blockFrames;
            (void)engine->commands.TryPush(stop);
        }
        *outHandle = pendingPublic;
        return VN_OK;
    }
    freeRender.available = true;
    freeRender.slot = admission.renderSlot;
    freeRender.generation = admission.renderGeneration;

    if (!variableCut.PrepareSources()) return VN_BACKPRESSURE;

    // Normal start: a free render slot exists. The matched attachment
    // set (resolved and reserved at acceptance above) admits its play
    // command TOGETHER with the instances' resolved initial values —
    // first-block correctness (section 5.7) applies to an immediate start
    // exactly as to a deferred one, and the refusal stays side-effect-free
    // (nothing is claimed yet; the acceptance guard releases the
    // capacity reservation on this and every later refusal path).
    std::uint32_t recipeCommands = recipeTargets;
    if (voiceRecipe != nullptr) {
        if (voiceRecipe->tone.present != 0) {
            recipeCommands += 4;
        }
        recipeCommands +=
            static_cast<std::uint32_t>(voiceRecipe->installs.size());
        for (const harken::PackVoiceRecipeInstall& install :
             voiceRecipe->installs) {
            if (install.bypass != 0) {
                ++recipeCommands;
            }
        }
    }
    const std::uint32_t initialCommandBound = 1 + pinnedTargets + recipeCommands +
        SpatialStartCommandDemand(spatialized, voiceRecipe != nullptr &&
            voiceRecipe->spatial.attenuationId != VnObjectId{});
    // Reserve the owning Logical identity before preparing successor-generation
    // records or staging effect instances. A ledger-full play must refuse as
    // VN_NO_VOICE without consulting the seed budget, and every prepared set is
    // thereby covered by the Logical-capacity-derived store budget.
    VnVoiceHandle publicHandle = 0;
    std::uint32_t ledgerSlot = 0;
    if (!engine->ledger.Acquire(&publicHandle, &ledgerSlot, request, emitterOrigin, desc->soundId)) {
        engine->voices.NoteNoVoiceRefusal();
        return VN_NO_VOICE;
    }
    struct LedgerReservationGuard {
        harken::VoiceLedger* ledger;
        std::uint32_t slot;
        bool armed = true;
        ~LedgerReservationGuard() {
            if (armed) {
                ledger->Release(slot);
            }
        }
    } ledgerGuard{&engine->ledger, ledgerSlot};
    const VnResult recipeStaged = stageRecipe(true);
    if (recipeStaged != VN_OK) {
        return recipeStaged;
    }
    std::array<harken::EffectParamTargetStore::PreparedSeedToken,
               harken::kMaxFxSlotsPerVoice>
        recipeSeedTokens{};
    struct RecipeSeedGuard {
        harken::Engine* engine;
        std::array<harken::EffectParamTargetStore::PreparedSeedToken,
                   harken::kMaxFxSlotsPerVoice>* tokens;
        bool armed = false;
        ~RecipeSeedGuard() {
            if (armed) {
                CancelPreparedRecipeEffectSeeds(*engine, *tokens);
            }
        }
    } recipeSeedGuard{engine, &recipeSeedTokens};
    const VnVoiceHandle expectedRender =
        (static_cast<VnVoiceHandle>(freeRender.generation) << 32u) |
        freeRender.slot;
    if (!PrepareRecipeEffectSeeds(
            *engine, recipeEffects, expectedRender,
            &recipeSeedTokens)) {
        return VN_DEVICE_ERROR;
    }
    recipeSeedGuard.armed = true;
    if (recipeBindingCount > 0) {
        const VnResult reserved =
            engine->bindings.ReserveVoiceEffectInstances(
                publicHandle, voiceRecipe->Bindings().data(),
                recipeBindingCount, &engine->logicLogRing);
        if (reserved != VN_OK) {
            return reserved;
        }
    }
    struct RecipeBindingGuard {
        harken::BindingTable* bindings;
        VnVoiceHandle publicHandle;
        bool armed;
        ~RecipeBindingGuard() {
            if (armed) {
                bindings->CancelReservedVoiceEffectInstances(publicHandle);
            }
        }
    } recipeBindingGuard{&engine->bindings, publicHandle,
                         recipeBindingCount > 0};

    // The internal render-slot handle the audio thread and the logic-side
    // maps (parameter system, spatializer, effect mirror) are keyed by.
    VnVoiceHandle renderHandle = 0;
    struct DirectPreparationGuard {
        harken::Engine* engine;
        VnVoiceHandle* render;
        bool armed = true;
        ~DirectPreparationGuard() {
            if (!armed || *render == 0) return;
            engine->bindings.RemoveVoiceEffectInstances(*render);
            ReleaseTimelineVoiceBindings(*engine, *render, false);
            engine->spatial.NoteVoiceEnded(*render);
            engine->effectParamTargets.ClearObject(
                harken::EffectParamTargetStore::Scope::Voice, *render,
                static_cast<std::uint32_t>(*render >> 32));
            const auto index = static_cast<std::uint32_t>(*render);
            if (index < engine->effectSlotTypes.size()) {
                engine->effectSlotTypes[index].fill(harken::kEffectTypeNone);
                engine->voiceEffectInstanceRefs[index].fill(harken::EffectInstanceRef{});
            }
            if (index < engine->effectSlotConfig.size())
                engine->effectSlotConfig[index].fill(harken::Engine::VoiceEffectSlotConfig{});
            ResetVoiceSendMirror(*engine, index);
            const bool cancelled = engine->voices.CancelPreparedVoice(*render);
            assert(cancelled);
            (void)cancelled;
        }
    } directPreparationGuard{engine, &renderHandle};
    if (isStream) {
        // Refusal order: voice capacity, then stream-slot capacity — each
        // side-effect-free. The probe carries play()'s refusal accounting;
        // the peek claims nothing, so a VN_NO_STREAM refusal leaves no
        // trace. Only this thread claims voice or stream slots, so both
        // observations hold through the claims below.
        const VnResult capacity = engine->voices.CheckCapacityForPlay();
        if (capacity != VN_OK) {
            return capacity;
        }
        // A slot promised to a steal-deferred stream start is not available to
        // a normal play: only free capacity beyond the outstanding
        // reservations counts, so a reserved slot cannot be consumed out from
        // under a pending start. With no reservations this is exactly the prior
        // peek behavior (bit-for-bit under the default config).
        std::uint32_t streamSlot = 0;
        if (engine->streams.FreeSlotCount() <=
                engine->pendingStreamReservations ||
            !engine->streams.PeekFreeSlot(&streamSlot) ||
            !engine->streams.PrepareSlotWorkingSet(streamSlot, streamFacts.channelCount)) {
            return VN_NO_STREAM;
        }
        // Prebuffer span converted to source frames, rounded up so a
        // nonzero configured span never resolves to a zero-frame gate.
        // The math stays in 64 bits and is clamped to the ring capacity
        // (the effective gate ceiling anyway) before narrowing, so no
        // sampleRate/prebufferMs combination can wrap the cast.
        const std::uint64_t prebufferFrames64 =
            (static_cast<std::uint64_t>(engine->config.prebufferMs) *
                 streamFacts.sampleRate +
             999) /
            1000;
        const std::uint32_t prebufferFrames =
            static_cast<std::uint32_t>(std::min<std::uint64_t>(
                prebufferFrames64,
                engine->streams.RingFrames()));
        const VnResult played = engine->voices.PlayStream(
            engine->streams.RingOf(streamSlot), streamFacts.channelCount,
            streamFacts.sampleRate, prebufferFrames, desc->volumeDb, ratio,
            busIndex, spatialized, desc->positionX, desc->positionY,
            desc->positionZ,
            harken::ResolvePanGains(engine->config.mixChannelLayout, 0.0f),
            /*activationStartFrame=*/0, streamFacts.frameCount,
            loopStart, loopEnd, loopCount,
            resampleProfile, &renderHandle,
            engine->buses.GenerationAt(busIndex),
            freeRender.slot, freeRender.generation,
            /*resumeToken=*/nullptr, /*outputBusVolumeDb=*/0.0f,
            /*prepared=*/true);
        if (played != VN_OK) {
            return played; // unreachable after the probe; defensive
        }
        // Publish the stream slot only after the voice context is fully
        // wired: the streaming thread starts feeding the ring the moment
        // Active is visible.
        // A fresh play begins at frame 0 because no public field requests an
        // offset. M9 pressure waiting may later resume it mid-source from an
        // exact audio-side checkpoint.
        std::uint64_t streamRingToken = 0;
        const VnResult activated = engine->streams.ActivateSlot(
            streamSlot, streamFacts.fileIndex, /*startFrame=*/0, loopStart,
            loopEnd, loopCount, &streamRingToken);
        if (activated != VN_OK ||
            !engine->voices.BindStreamRingToken(
                renderHandle, engine->streams.RingOf(streamSlot),
                streamRingToken)) {
            return activated != VN_OK ? activated : VN_DEVICE_ERROR;
        }
    } else {
        const VnResult result = engine->voices.Play(
            view, desc->volumeDb, ratio, busIndex, spatialized,
            desc->positionX, desc->positionY, desc->positionZ,
            harken::ResolvePanGains(engine->config.mixChannelLayout, 0.0f),
            loopStart, loopEnd, loopCount, resampleProfile, &renderHandle,
            engine->buses.GenerationAt(busIndex), freeRender.slot,
            freeRender.generation, /*prepared=*/true);
        if (result != VN_OK) {
            return result;
        }
    }

    (void)engine->voices.BindMonitorControl(renderHandle,
        engine->ledger.ArmMonitorControl(ledgerSlot, renderHandle));
    harken::CommandRecord command{};
    command.opcode = harken::kOpcodePlay;
    command.payload.play.handle = renderHandle;
    command.payload.play.sourceIdentity = publicHandle;
    AdmittedCommandWriter writer(*engine, std::min(initialCommandBound,
        static_cast<std::uint32_t>(engine->playLedBatchScratch.size())),
                                harken::PlayLedBatchKind::DirectStart);
    (void)writer.Push(command);
    // The authored volume and pitch become the combine model's base
    // values: setters and bindings layer on top of them, never overwrite.
    // The logic-side maps key on the render-slot handle, not the public one.
    engine->params.OnVoiceStarted(renderHandle, desc->volumeDb, ratio,
                                  emitterHandle);
    engine->voicePlayFacts[static_cast<std::uint32_t>(renderHandle)].outputBusVolumeDb = 0.0f;
    harken::VoiceTonePreset recipeTonePreset;
    const bool hasRecipeTonePreset =
        RecipeTonePreset(voiceRecipe, &recipeTonePreset);
    if (hasRecipeTonePreset) {
        ApplyTonePresetAndPrime(*engine, renderHandle, recipeTonePreset, writer);
    }
    // Known start-time geometry joins the same admitted batch as the source.
    engine->spatial.OnVoiceStarted(renderHandle, spatialized,
                                   desc->positionX, desc->positionY,
                                   desc->positionZ,
                                   engine->emitters.Context(emitterHandle).spatialEmitter);
    engine->spatial.RestoreVoiceSource(renderHandle, acceptedSource);
    if (voiceRecipe != nullptr &&
        voiceRecipe->spatial.attenuationId != VnObjectId{}) {
        const auto bound = engine->spatial.BindVoice(
            renderHandle, voiceRecipe->spatial.attenuationId,
            engine->spatial.CurrentProfileGeneration(
                voiceRecipe->spatial.attenuationId));
        if (bound != VN_OK) return bound;
        engine->spatial.SetVoiceDistanceScale(
            renderHandle, voiceRecipe->spatial.distanceScale);
    }
    // Reset this render slot's effect-type mirror: reusing a slot must not
    // inherit the previous voice's installed effect types (param validation).
    const std::uint32_t slotIndex = static_cast<std::uint32_t>(renderHandle);
    if (slotIndex < engine->effectSlotTypes.size()) {
        engine->effectSlotTypes[slotIndex].fill(harken::kEffectTypeNone);
        engine->voiceEffectInstanceRefs[slotIndex].fill(
            harken::EffectInstanceRef{});
    }
    if (slotIndex < engine->effectSlotConfig.size()) {
        engine->effectSlotConfig[slotIndex].fill(
            harken::Engine::VoiceEffectSlotConfig{});
    }
    for (std::uint32_t slot = 0; slot < recipeEffects.size(); ++slot) {
        if (recipeBypass[slot]) {
            harken::CommandRecord bypass{};
            bypass.opcode = harken::kOpcodeSetVoiceEffectBypass;
            bypass.payload.setVoiceEffectBypass.handle = renderHandle;
            bypass.payload.setVoiceEffectBypass.slot = slot;
            bypass.payload.setVoiceEffectBypass.bypass = 1u;
            (void)writer.Push(bypass);
            if (slotIndex < engine->effectSlotConfig.size()) {
                engine->effectSlotConfig[slotIndex][slot].bypass = true;
            }
        }
        const harken::PendingStartRecord::StagedEffect& staged =
            recipeEffects[slot];
        if (!staged.set) {
            continue;
        }
        harken::CommandRecord install{};
        install.opcode = harken::kOpcodeSetVoiceEffect;
        install.payload.setVoiceEffect.handle = renderHandle;
        install.payload.setVoiceEffect.slot = slot;
        install.payload.setVoiceEffect.effectType = staged.type;
        install.payload.setVoiceEffect.poolIndex = staged.poolIndex;
        install.payload.setVoiceEffect.poolGeneration =
            staged.poolGeneration;
        (void)writer.Push(install);
        if (slotIndex < engine->effectSlotTypes.size()) {
            engine->effectSlotTypes[slotIndex][slot] = staged.type;
            engine->voiceEffectInstanceRefs[slotIndex][slot] = {
                staged.type, staged.poolIndex, staged.poolGeneration};
        }
        if (slotIndex < engine->effectSlotConfig.size()) {
            engine->effectSlotConfig[slotIndex][slot].params = staged.params;
        }
        engine->effectParamTargets.CommitPreparedInstalledEffectSeed(
            &recipeSeedTokens[slot]);
    }
    recipeSeedGuard.armed = false;
    if (recipeBindingCount > 0) {
        const bool recipePrimed = PrimeRecipeBindings(
            *engine, publicHandle, renderHandle,
            voiceRecipe->Bindings().data(), recipeBindingCount, writer, initialReader);
        if (!recipePrimed) return writer.Overflowed() ? VN_INVALID_CONFIG : VN_INVALID_ARG;
        recipeBindingGuard.armed = false;
    }
    // Release any prior voice's send mirror on this reused render slot: a fresh
    // voice starts with no sends (matching the render context's fresh state).
    ResetVoiceSendMirror(*engine, slotIndex);
    // Instantiate the activated attachments and publish their resolved
    // initial values into this same admitted batch (headroom verified
    // above): the voice's first block renders with bound initial values.
    // The acceptance reservation hands over to the binds inside
    // (release-then-regrow), so the guard disarms first.
    std::uint32_t spatialInitialTargets = 0;
    const auto spatialInitial = engine->spatial.EvaluateVoice(
        renderHandle, engine->params, engine->emitters, &spatialInitialTargets);
    if (spatialInitial != VN_OK) return spatialInitial;
    if (matchedBindingCount > 0 || spatialInitialTargets != 0) {
        pinGuard.armed = false;
        if (!InstantiatePinnedAndPrime(*engine, renderHandle, pinnedBindings,
                                       matchedBindingCount, pinnedTargets, preparedBindings, writer,
                                       initialReader, spatialInitialTargets)) {
            return writer.Overflowed() ? VN_INVALID_CONFIG : VN_INVALID_ARG;
        }
    }
    // Only the physical command count determines permanent batch capacity.
    // Neutral lanes and tone tuple deduplication can reduce the upper bound.
    if (writer.Overflowed() || !AtomicBatchFitsCapacities(*engine, writer.Count()))
        return VN_INVALID_CONFIG;
    std::array<harken::EffectPoolBank::PreparedCommitProof, harken::kMaxFxSlotsPerVoice> recipeProofs;
    for (std::uint32_t slot = 0; slot < recipeEffects.size(); ++slot) {
        if (!recipeEffects[slot].set) continue;
        if (!engine->effectBank.ProvePreparedCommit(engine->voiceEffectInstanceRefs[slotIndex][slot],
                recipeEffects[slot].identity, &recipeProofs[slot])) return VN_DEVICE_ERROR;
    }
    if (!AdmitCommandBatch(*engine, writer.Count())) {
        engine->commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    const auto preparedCommands = writer.Prepare();
    if (preparedCommands != VN_OK) return preparedCommands;
    if (!variableCut.BindVoice(renderHandle)) return VN_BACKPRESSURE;
    if (!engine->voices.CommitPreparedVoice(renderHandle)) return VN_DEVICE_ERROR;
    engine->params.CommitStagedVoiceBindings(renderHandle);
    variableCut.Commit();
    for (auto& proof : recipeProofs) if (proof.Valid()) std::move(proof).Consume();
    engine->ledger.BindRender(ledgerSlot, renderHandle, priority);
    if (slotIndex < engine->voiceOriginPlayable.size())
        engine->voiceOriginPlayable[slotIndex] = originPlayable;
    RecordPlayFacts(*engine, renderHandle, originPlayable, playableId,
                    isStream, view, streamFacts, busIndex, loopStart, loopEnd, loopCount,
                    desc->volumeDb, ratio, resampleProfile, priority,
                    recipeBindingStorage,
                    recipeBindingCount, hasRecipeTonePreset ? &recipeTonePreset : nullptr);
    for (std::uint32_t slot = 0; slot < recipeEffects.size(); ++slot)
        if (recipeEffects[slot].set)
            engine->effectBank.PublishInstalled(engine->voiceEffectInstanceRefs[slotIndex][slot]);
    writer.Publish();
    variableCut.ReleaseCalendar();
    directPreparationGuard.armed = false;
    recipeGuard.armed = false;
    ledgerGuard.armed = false;
    *outHandle = publicHandle;
    return VN_OK;
}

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

const harken::PackComposition::PublishedOwner* FindPublishedOwner(
    const harken::PackComposition::PublishedView& published,
    std::uint64_t packStableId) {
    for (const harken::PackComposition::PublishedOwner& owner : published.owners) {
        if (owner.packStableId == packStableId) {
            return &owner;
        }
    }
    return nullptr;
}

VnResult StopEmitterPlayablesCore(harken::Engine& engine, VnEmitterHandle emitter,
                                std::uint32_t fadeMs, std::uint32_t directCommandCount,
                                const harken::MonitorControlCause& cause, CapturedGroupStop& group) {
    std::uint32_t scratchCount = 0;
    std::uint32_t cancellationCount = 0;
    std::uint32_t commandCount = directCommandCount;
    for (auto& row : engine.playableServices) {
        if (row.phase == harken::EnginePlayableStartPhase::Free ||
            row.parentService.Valid() || row.partitionRetiring ||
            row.Invocation().invocationEmitter != emitter) continue;
        if (scratchCount >= engine.actionStopScratch.size()) return VN_DEVICE_ERROR;
        auto& scratch = engine.actionStopScratch[scratchCount++];
        scratch = {};
        scratch.row = &row;
        const auto status = harken::BeginPlayableCancellation(
            engine, row.rootInstance, fadeMs, harken::PlayableCancellationIntent::Stop,
            true, &scratch.commandCount, true, &scratch.treeCancellationRequired, false, true);
        if (status == harken::PlayableControlStatus::Backpressure) return VN_BACKPRESSURE;
        if (status != harken::PlayableControlStatus::Ok ||
            commandCount > UINT32_MAX - scratch.commandCount) return VN_DEVICE_ERROR;
        commandCount += scratch.commandCount;
        cancellationCount += scratch.treeCancellationRequired ? 1u : 0u;
    }
    const auto prepared = group.Prepare(engine, emitter, directCommandCount, commandCount, fadeMs);
    if (prepared != VN_OK) return prepared;
    // Check the combined DirectVoice and playable demand before changing either.
    if (!AtomicBatchFitsCapacities(engine, commandCount)) return VN_NO_VOICE;
    if (!engine.playableInstances.CanBumpScheduleEpochs(cancellationCount) ||
        !AdmitCommandBatch(engine, commandCount)) {
        engine.commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    // Preserve retirement observers and independent, not-yet-started Action steps.
    for (std::uint32_t index = 0; index < scratchCount; ++index) {
        auto& scratch = engine.actionStopScratch[index];
        if (scratch.treeCancellationRequired &&
            harken::BeginPlayableCancellation(engine, scratch.row->rootInstance, fadeMs,
                harken::PlayableCancellationIntent::Stop, false, nullptr, true, nullptr, false, false, cause, nullptr,
                group.slot == UINT32_MAX ? nullptr : &group.targets) !=
                harken::PlayableControlStatus::Ok) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
    }
    return engine.runtimeRecreateRequired ? VN_RUNTIME_RECREATE_REQUIRED : VN_OK;
}

VnResult StopAllPlayablesCore(harken::Engine &engine, std::uint32_t fadeMs,
                              std::uint32_t directCommandCount, const harken::MonitorControlCause& cause,
                              CapturedGroupStop& group) {
    std::uint32_t scratchCount = 0;
    std::uint32_t cancellationCount = 0;
    std::uint32_t commandCount = directCommandCount;
    for (auto &row : engine.playableServices) {
        if (row.phase == harken::EnginePlayableStartPhase::Free)
            continue;
        const bool cancellation = !row.parentService.Valid() && !row.partitionRetiring;
        harken::PlayableRetirementObserver observer{};
        if (!row.parentService.Valid()) observer = row.Invocation().pendingStopRetirement;
        if (observer.actionFiring == 0) {
            engine.playableInstances.CaptureRetirementObserver(row.rootInstance, &observer);
        }
        if (!cancellation && observer.actionFiring == 0) continue;
        if (scratchCount >= engine.actionStopScratch.size())
            return VN_DEVICE_ERROR;
        auto &scratch = engine.actionStopScratch[scratchCount++];
        scratch = {};
        scratch.row = &row;
        scratch.retirementObserver = observer;
        scratch.treeObserver = scratch.retirementObserver.actionFiring != 0;
        if (!cancellation) continue;
        const auto status = harken::BeginPlayableCancellation(
            engine, row.rootInstance, fadeMs, harken::PlayableCancellationIntent::Stop, true,
            &scratch.commandCount, true, &scratch.treeCancellationRequired, false, true);
        if (status == harken::PlayableControlStatus::Backpressure)
            return VN_BACKPRESSURE;
        if (status != harken::PlayableControlStatus::Ok ||
            commandCount > UINT32_MAX - scratch.commandCount)
            return VN_DEVICE_ERROR;
        commandCount += scratch.commandCount;
        cancellationCount += scratch.treeCancellationRequired ? 1u : 0u;
    }
    const auto prepared = group.Prepare(engine, 0, directCommandCount, commandCount, fadeMs);
    if (prepared != VN_OK) return prepared;
    if (!engine.playableInstances.CanBumpScheduleEpochs(cancellationCount) ||
        !AdmitCommandBatch(engine, commandCount)) {
        engine.commands.NoteBackpressure();
        return VN_BACKPRESSURE;
    }
    bool invariantFailed = false;
    for (auto &operation : engine.authoredStopRoots) {
        if (operation.committed && operation.operation) {
            CancelAuthoredStopOperation(engine, operation);
        }
    }
    for (std::uint32_t index = 0; index < scratchCount; ++index) {
        auto &scratch = engine.actionStopScratch[index];
        if (!scratch.treeObserver)
            continue;
        auto &pending = scratch.row->Invocation().pendingStopRetirement;
        if (!scratch.row->parentService.Valid() &&
            pending.actionFiring == scratch.retirementObserver.actionFiring &&
            pending.actionExecutionOrdinal == scratch.retirementObserver.actionExecutionOrdinal) {
            pending = {};
        } else if (!engine.playableInstances.DetachRetirementObserver(scratch.row->rootInstance,
                                                                      scratch.retirementObserver)) {
            invariantFailed = true;
        }
    }
    for (auto &operation : engine.authoredStopRoots) {
        if (operation.committed && operation.operation && operation.cancellation.Valid()) {
            engine.playableInstances.CancelDelayedCancellation(&operation.cancellation);
        }
    }
    for (std::uint32_t index = 0; index < scratchCount; ++index) {
        auto &scratch = engine.actionStopScratch[index];
        if (scratch.treeCancellationRequired &&
            harken::BeginPlayableCancellation(engine, scratch.row->rootInstance, fadeMs,
                                             harken::PlayableCancellationIntent::Stop, false,
                                             nullptr, true, nullptr, false, false, cause, nullptr,
                                             group.slot == UINT32_MAX ? nullptr : &group.targets) != harken::PlayableControlStatus::Ok)
            invariantFailed = true;
    }
    for (std::uint32_t slot = 0; slot < engine.actionFirings.Capacity(); ++slot) {
        const auto firing = engine.actionFirings.ActiveRootAt(slot);
        if (firing == 0)
            continue;
        if (!engine.actionFirings.MarkTreeStopping(firing,
                                                   harken::ActionTerminalReason::StopRequested, cause) ||
            !harken::CancelActionDeferredTree(engine, firing))
            invariantFailed = true;
    }
    if (invariantFailed) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return VN_RUNTIME_RECREATE_REQUIRED;
    }
    return VN_OK;
}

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

std::uint32_t FloatBits(float value) {
    std::uint32_t bits = 0;
    static_assert(sizeof(bits) == sizeof(value), "float bit width drift");
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

// Unpacks one public binding descriptor into the seam's curve vocabulary.
// Fixed-capacity tail canonicalization belongs here; geometry, finite authored
// values, scoped target, and transition legality remain in the seam.
bool UnpackBindingDesc(const VnBindingDesc* desc,
                       harken::UnpackedBindingCurve* out) {
    if (desc == nullptr || desc->structSize != sizeof(VnBindingDesc)) {
        return false;
    }
    if (desc->curve.structSize != sizeof(VnCurveDesc)) {
        return false;
    }
    const std::uint32_t count = desc->curve.pointCount;
    if (count == 0 || count > VN_CURVE_MAX_POINTS) {
        return false;
    }
    for (std::uint32_t i = count - 1; i < VN_CURVE_MAX_POINTS - 1; ++i) {
        const VnCurveHandlePair& handle = desc->curve.handles[i];
        if (FloatBits(handle.h1x) != 0u || FloatBits(handle.h1y) != 0u ||
            FloatBits(handle.h2x) != 0u || FloatBits(handle.h2y) != 0u) {
            return false;
        }
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        out->points[i].x = desc->curve.points[i].x;
        out->points[i].y = desc->curve.points[i].y;
    }
    for (std::uint32_t i = 0; i + 1 < count; ++i) {
        out->handles[i].h1x = desc->curve.handles[i].h1x;
        out->handles[i].h1y = desc->curve.handles[i].h1y;
        out->handles[i].h2x = desc->curve.handles[i].h2x;
        out->handles[i].h2y = desc->curve.handles[i].h2y;
    }
    out->pointCount = count;
    return true;
}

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
