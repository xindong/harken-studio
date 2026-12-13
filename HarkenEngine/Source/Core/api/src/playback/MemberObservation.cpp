#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../Engine.h"
#include "../playback/ChildHandoff.h"
#include "../container/RandomSequencePlayback.h"
#include "../BusBindingSourceStamp.h"
#include "../CallbackByteSource.h"
#include "../EngineNativeBackingEnvelope.h"
#include <map>
#include <optional>
#include "../RealDeviceInitStage.h"
#include "../ActionAdmission.h"
#include "../PackVariablePublication.h"
#include "../MonitorSeam.h"
#include "../MonitorRequestObservation.h"
#include "../RemoteSeam.h"
#include "../PlayableRuntime.h"
#include "../TopologySlotPlan.h"
#include "../HarkenApiInternal.h"
#include "../TimelineCapacityOverrideForTest.h"
#include "../PrivateVcPageCohortFaultForTest.h"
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
#include "../ResidentPackDirectory.h"
#include "../TraceRuntimeMediaSource.h"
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

#include "../action/ActionStop.h"
#include "../action/PendingActions.h"
#include "../container/OrdinarySuccessor.h"
#include "../container/QueueContinuation.h"
#include "../container/QueuePlayback.h"
#include "../container/VariableControlPlayback.h"
#include "../container/VariableControlSettlement.h"
#include "CompletionRecords.h"
#include "MemberObservation.h"
#include "PlaybackCancellation.h"
#include "PlaybackCompletion.h"
#include "PlaybackPreparation.h"
#include "PlaybackRetirement.h"
#include "PlaybackTypes.h"
#include "SharedStart.h"
#include "StartPublication.h"

namespace harken_api {

RowStep ObservePlaybackMembers(PlaybackVisit& visit) noexcept {
    auto& engine = visit.engine;
    auto& row = visit.row;
    auto& observedAudioSequence = visit.observedAudioSequence;
    auto& blockFrames = visit.blockFrames;
    auto& hasScheduleAggregateAncestor = visit.hasScheduleAggregateAncestor;

    const std::size_t variableBase = row.scheduleStorageBase;
    const std::uint32_t memberStorageSpan =
        row.variableControlInstance.Valid()
        ? std::max<std::uint32_t>(
              row.variableControlDiscreteMemberCount,
              row.variableControlContinuousMemberCount != 0
                  ? row.variableControlContinuousMemberOffset +
                        row.variableControlContinuousMemberCount
                  : 0u)
        : row.scheduleLeafCount;
    constexpr std::size_t kMaxObservedMemberSpan =
        2u * harken::kMaxKnownScheduleLeaves;
    std::array<std::size_t, kMaxObservedMemberSpan> observedMemberSlots;
    if (!engine.ResolvePlayableMemberSlots(variableBase, memberStorageSpan, observedMemberSlots)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
                row.controlReason = harken::PlayableControlReason::StartRefused;
        row.phase = harken::EnginePlayableStartPhase::Cancelling;
        if (row.variableControlInstance.Valid()) WakePlayableServiceTree(engine, row);
        return RowStep::Next;
    }
    const bool requiresMemberObservation = row.scheduleLeafCount > 1 ||
        ((row.ordinaryLifecycleOwned || row.queueMode) &&
         row.hasZeroWorkCompletion && row.scheduleLeafCount != 0) ||
        (row.queueMode && row.HasFeatureArrays() && row.QueuePayload().queueCurrentCompositeOwner.Valid() && row.scheduleLeafCount != 0) ||
        (row.queueMode && (!row.HasFeatureArrays() || row.QueuePayload().queueCurrentScheduleLeafCount == 0) &&
         row.hasZeroWorkCompletion && !row.arm.Valid()) ||
        row.variableControlInstance.Valid();
    bool hasDynamicVariableMember = false;
    if (!requiresMemberObservation && variableBase + memberStorageSpan <=
        engine.PlayableMemberCount()) {
        for (std::uint32_t index = 0; index < memberStorageSpan; ++index) {
            if (engine.ReadPlayableMember(observedMemberSlots[index]).dynamic != 0) {
                hasDynamicVariableMember = true;
                break;
            }
        }
    }
    if (requiresMemberObservation || hasDynamicVariableMember) {
        const std::size_t base = variableBase;
        if (memberStorageSpan > kMaxObservedMemberSpan ||
            base + memberStorageSpan >
                engine.PlayableMemberCount()) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            row.controlLifecycle = harken::PlayableControlLifecycle::
                FailingSourceActive;
                row.controlReason =
                harken::PlayableControlReason::StartRefused;
            row.phase = harken::EnginePlayableStartPhase::Cancelling;
            if (row.variableControlInstance.Valid()) WakePlayableServiceTree(engine, row);
            return RowStep::Next;
        }
        const auto memberPresent = [&](std::uint32_t index) {
            if (!row.variableControlInstance.Valid()) return true;
            if (index < row.variableControlDiscreteMemberCount) {
                return true;
            }
            return index >= row.variableControlContinuousMemberOffset &&
                index < row.variableControlContinuousMemberOffset +
                    row.variableControlContinuousMemberCount;
        };
        const std::uint64_t nowFrame =
            blockFrames == 0 ||
            observedAudioSequence > UINT64_MAX / blockFrames
                ? UINT64_MAX
                : observedAudioSequence * blockFrames;
        if (row.variableControlInstance.Valid() &&
            row.phase != harken::EnginePlayableStartPhase::Cancelling &&
            (row.controlReason == harken::PlayableControlReason::None ||
             (row.controlReason == harken::PlayableControlReason::Natural &&
              row.controlLifecycle == harken::PlayableControlLifecycle::Active))) {
            // A completed side can outlive its authored relation while its voice retires.
            harken::EngineNaturalClipDeadline deadline{};
            if (!CaptureInheritedNaturalClipDeadline(engine, &row, row.ownerInstance, &deadline)) {
                row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
                row.controlReason = harken::PlayableControlReason::ContentRevision;
                row.phase = harken::EnginePlayableStartPhase::Cancelling;
                WakePlayableServiceTree(engine, row);
                return RowStep::Next;
            }
            const bool clipDeadlineReached = !deadline.Empty() && nowFrame >= deadline.frame;
            if (clipDeadlineReached && !row.queueMode) {
                row.VariablePayload().variableControlNextEvaluationFrame = 0;
                row.variableControlDiscreteNextEvaluationFrame = 0;
                if (row.variableControlDiscreteHasZeroWorkCompletion)
                    row.variableControlDiscreteZeroWorkCompletionFrame =
                        std::min(row.variableControlDiscreteZeroWorkCompletionFrame, deadline.frame);
                for (std::uint32_t marker = 0;
                     marker < row.variableControlContinuousLogicalCount; ++marker)
                    row.variableControlContinuousLogicalCompletionFrames[marker] =
                        std::min(row.variableControlContinuousLogicalCompletionFrames[marker], deadline.frame);
                RefreshVariableControlZeroWorkCompletion(row);
            }
        }
        if (row.variableControlInstance.Valid() && row.phase != harken::EnginePlayableStartPhase::Cancelling) {
            const auto failed = [](const harken::EnginePlayableServiceRow& service) noexcept {
                return (service.controlLifecycle == harken::PlayableControlLifecycle::FailingSourceActive ||
                        service.controlLifecycle == harken::PlayableControlLifecycle::FailingAudibleRetiring) &&
                    service.controlReason != harken::PlayableControlReason::None &&
                    service.controlReason != harken::PlayableControlReason::Natural &&
                    service.controlReason != harken::PlayableControlReason::StopRequested;
            };
            auto failure = failed(row) ? row.controlReason : harken::PlayableControlReason::None;
            for (std::uint32_t childCursor = 0; failure == harken::PlayableControlReason::None;) {
                const auto* child = engine.NextOccupiedPlayableService(&childCursor);
                if (child == nullptr) break;
                // A failed child's partition can remain pinned by this VC's
                // member aliases after its instance has already retired.
                if (child == &row || child->phase == harken::EnginePlayableStartPhase::Free ||
                    child->invocation != row.invocation || child->invocationGeneration != row.invocationGeneration ||
                    !failed(*child) || !IsPlayableServiceDescendant(engine, *child, row)) continue;
                const auto* branch = child;
                bool current = false;
                bool queueOwned = child->queueMode;
                for (std::size_t depth = 0; depth < engine.playableServices.size(); ++depth) {
                    const auto* parent = engine.ResolvePlayableService(branch->parentService);
                    if (parent == nullptr || parent->invocation != row.invocation ||
                        parent->invocationGeneration != row.invocationGeneration) break;
                    if (parent->variableControlInstance.Valid()) {
                        bool selected = false;
                        for (std::uint32_t index = 0; index < parent->variableControlChildCount; ++index)
                            selected = selected || (parent->variableControlChildInstances[index] == branch->ownerInstance &&
                                parent->variableControlChildEpochs[index] == branch->ownerEpoch);
                        if (!selected) break;
                    }
                    if (parent == &row) { current = true; break; }
                    branch = parent;
                    queueOwned = queueOwned || branch->queueMode;
                }
                // Queue owns current/future replacement and reports through
                // its accepted Source outcomes, not retained attempt status.
                if (!current || queueOwned) continue;
                failure = child->controlReason;
            }
            if (failure != harken::PlayableControlReason::None) {
                row.controlReason = failure;
                row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
                (void)harken::StopPlayable(engine, row.rootInstance, 0);
                return RowStep::Next;
            }
        }
        const bool waitingForGatedRetarget =
            row.variableControlDiscreteRetargetPrepared &&
            row.variableControlDiscreteRetargetEntering &&
            !row.variableControlDiscreteRetargetSourceExited &&
            nowFrame <= (row.HasFeatureArrays() ? row.VariablePayload().variableControlDiscreteRetargetEndFrame : 0u);
        const bool controllerAlive = AcceptedVariableControlAlive(engine, row);
        if (row.variableControlInstance.Valid() &&
            !controllerAlive &&
            !row.variableControlDiscreteSilent &&
            !waitingForGatedRetarget) {
            bool voiceLive = false;
            for (std::uint32_t index = 0;
                 index < memberStorageSpan; ++index) {
                if (!memberPresent(index)) continue;
                if (engine.voices.IsAlive(
                        engine.ReadPlayableMember(
                            observedMemberSlots[index]).render)) {
                    voiceLive = true;
                    break;
                }
            }
            if (!voiceLive && nowFrame > row.startFrame &&
                (!row.queueMode || row.queueNaturalEnd)) {
                ReleaseAdmissionOccupancyAndRetire(
                    engine, row, observedAudioSequence);
                return RowStep::Next;
            }
        }
        std::uint64_t latestScheduledStart = 0;
        for (std::uint32_t index = 0;
             index < memberStorageSpan; ++index) {
            if (!memberPresent(index)) continue;
            latestScheduledStart = std::max(
                latestScheduledStart,
                engine.ReadPlayableMember(observedMemberSlots[index]).startFrame);
        }
        // Publish scheduled members as playback approaches them. Freezing the
        // whole window for a distant member would refuse intervening starts.
        if (latestScheduledStart >= engine.timelinePool.WindowEndFrame())
            visit.requireRollingPublication(latestScheduledStart);
        else
            visit.requirePublication(latestScheduledStart);
        std::optional<std::array<harken::TimelineArmObservation,
                                 kMaxObservedMemberSpan>> ackArms;
        bool allObserved = true;
        // Only the ACK branches below consume this snapshot. Started and
        // cancelling services observe their current lifecycle separately.
        if (row.phase == harken::EnginePlayableStartPhase::AwaitingArmAck) {
            auto& arms = ackArms.emplace();
            for (std::uint32_t index = 0; index < memberStorageSpan; ++index) {
                if (!memberPresent(index)) continue;
                allObserved = engine.timelineArms.Observe(
                    engine.ReadPlayableMember(observedMemberSlots[index]).arm,
                    &arms[index]) && allObserved;
            }
        }
        bool nativeInitialGroup = ackArms.has_value() && allObserved && row.queueMode && row.frontierLifetimeEntry.Valid();
        for (std::uint32_t index = 0; nativeInitialGroup && index < memberStorageSpan; ++index)
            if (memberPresent(index)) nativeInitialGroup = IsNativeInitialQueueMember(engine, row,
                engine.ReadPlayableMember(observedMemberSlots[index]).arm, (*ackArms)[index]);
        if (row.phase == harken::EnginePlayableStartPhase::AwaitingArmAck &&
            (row.parentService.Valid() || nativeInitialGroup) && !row.variableControlInstance.Valid()) {
            const auto& arms = *ackArms;
            bool borrowedGroup = true;
            bool groupPublished = true;
            for (std::uint32_t index = 0; index < memberStorageSpan; ++index) {
                if (!memberPresent(index)) continue;
                const auto& arm = arms[index];
                harken::DecisionCommittedSnapshot decision{};
                harken::ArmGroupMemberSnapshot member{};
                const auto token = engine.ReadPlayableMember(observedMemberSlots[index]).arm;
                const auto started = PlayableMemberStartSequence(engine, observedMemberSlots[index]);
                if (started != 0 && started <= observedAudioSequence) continue;
                if (HasPlayableMemberSource(engine, observedMemberSlots[index]) && !arm.parentGroup.Valid()) {
                    const auto* source = engine.sourceTerminals.Resolve(
                        engine.ReadPlayableMember(observedMemberSlots[index]).completion.source);
                    // Native schedule composites own these unparented Starts.
                    // Their original ACK and publication gates run below.
                    if (hasScheduleAggregateAncestor && (IsOrdinaryContainerStart(row) || row.queueMode) &&
                        source != nullptr && engine.ResolveSourceResourceOwner(source->resourceOwner) == &row &&
                        source->render == ((static_cast<std::uint64_t>(token.renderGeneration) << 32) | token.renderSlot))
                        borrowedGroup = false;
                    groupPublished = false;
                    continue;
                }
                borrowedGroup = borrowedGroup && arm.parentGroup.Valid();
                groupPublished = groupPublished && arm.parentGroup.Valid() &&
                    engine.decisions.CaptureCommitted(arm.parentGroup.decision, &decision) &&
                    engine.armGroups.CaptureMember(decision.armGroup, arm.memberIndex, &member) &&
                    member.token.slot == token.slot && member.token.generation == token.generation &&
                    member.token.renderSlot == token.renderSlot && member.token.renderGeneration == token.renderGeneration &&
                    (arm.state == harken::ArmState::Published || arm.state == harken::ArmState::AudioClaimed ||
                     arm.state == harken::ArmState::Started);
            }
            if (borrowedGroup) {
                if (!groupPublished) {
                    bool signalPending = true;
                    for (std::uint32_t index = 0; index < memberStorageSpan; ++index)
                        if (memberPresent(index)) signalPending = signalPending && QueueSignalArmMayPublishPending(
                            engine, engine.ReadPlayableMember(observedMemberSlots[index]).arm, observedAudioSequence);
                    if (!signalPending && !InitialVariableCohortMayPublishPending(engine, row.frontierLifetimeEntry))
                        visit.blockPublication();
                    return RowStep::Next;
                }
                row.phase = harken::EnginePlayableStartPhase::Filed;
            }
        }
        if (row.phase == harken::EnginePlayableStartPhase::AwaitingArmAck &&
            row.variableControlIndependentFrontier) {
            bool ready = true;
            bool failed = false;
            const auto& entry = row.frontierLifetimeEntry.Valid() ? row.frontierLifetimeEntry : row.frontierEntry;
            const auto* activation = engine.decisions.ResolveFrontierActivation(entry.coordinator);
            harken::FrontierActivationReceipt pendingReceipt{};
            const bool sourceWaiting = activation != nullptr &&
                activation->SourceWaitSequence(entry, observedAudioSequence) != 0 &&
                activation->Descriptor().worldGeneration == row.Invocation().worldGeneration &&
                activation->Descriptor().primary.transportEpoch == engine.timelinePool.Epoch() &&
                (!row.variableControlWorldUsesCurrentAuthority ||
                 engine.variables.CurrentPlayableWorld().generation == row.Invocation().worldGeneration) &&
                activation->Read(entry, observedAudioSequence, &pendingReceipt) == harken::FrontierReceiptRead::InFlight;
            const auto publishOwned = [&](harken::VariableControlSide side, bool publish) {
                ServiceInitialVariableControlSideArms(engine, row, side, observedAudioSequence,
                    sourceWaiting, entry, publish, true, ready, failed);
            };
            publishOwned(harken::VariableControlSide::Discrete, false);
            publishOwned(harken::VariableControlSide::Continuous, false);
            if (ready && !failed) {
                publishOwned(harken::VariableControlSide::Discrete, true);
                if (!failed) publishOwned(harken::VariableControlSide::Continuous, true);
            }
            if (failed) {
                row.phase = harken::EnginePlayableStartPhase::Cancelling;
                row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
                row.controlReason = harken::PlayableControlReason::StartRefused;
                return RowStep::Next;
            }
            if (!ready) {
                if (!InitialVariableCohortMayPublishPending(engine, entry)) visit.blockPublication();
                return RowStep::Next;
            }
            row.phase = harken::EnginePlayableStartPhase::Filed;
        }
        if (row.phase ==
            harken::EnginePlayableStartPhase::AwaitingArmAck) {
            const auto& arms = *ackArms;
            bool allTimely = allObserved;
            bool deadlineMissed = !allObserved;
            for (std::uint32_t index = 0;
                 index < memberStorageSpan && allObserved; ++index) {
                if (!memberPresent(index)) continue;
                const std::uint64_t startQuantum =
                    engine.ReadPlayableMember(observedMemberSlots[index]).startFrame /
                    blockFrames;
                const bool timely = IsTimelyTimelineArmAck(
                    arms[index].state,
                    arms[index].armedCompletionSequence,
                    observedAudioSequence, startQuantum) ||
                    (arms[index].finalSourcePublished &&
                     arms[index].armedCompletionSequence != 0 &&
                     arms[index].armedCompletionSequence <=
                         std::min(observedAudioSequence, startQuantum));
                const bool publicationFresh =
                    IsActionTimelineArmPublicationFresh(
                        row.Invocation().actionFiring,
                        engine.ReadPlayableMember(observedMemberSlots[index]).startFrame,
                        blockFrames, observedAudioSequence);
                allTimely = allTimely && timely;
                deadlineMissed = deadlineMissed || !publicationFresh ||
                    (!timely && observedAudioSequence >= startQuantum);
            }
            if (deadlineMissed) {
                if (row.queueMode) {
                    (void)FailQueueForInvalidation(
                        engine, row, row.startFrame,
                        harken::QueueFailureReason::Deadline,
                        harken::ConditionalQueueActivation::
                            InvalidatedDeadline,
                        harken::PlayableControlReason::Deadline);
                }
                for (std::uint32_t index = 0;
                     index < memberStorageSpan; ++index) {
                    if (!memberPresent(index)) continue;
                    (void)AbortTimelineArm(
                        engine,
                        engine.ReadPlayableMember(observedMemberSlots[index]).arm);
                }
                row.phase =
                    harken::EnginePlayableStartPhase::Cancelling;
                row.controlLifecycle = harken::
                    PlayableControlLifecycle::FailingSourceActive;
                row.controlReason =
                    harken::PlayableControlReason::Deadline;
                row.pendingFutureCount = 0;
                return RowStep::Next;
            }
            if (!allTimely) {
                visit.blockPublication();
                return RowStep::Next;
            }
            if (row.variableControlInstance.Valid() &&
                row.controlLifecycle == harken::PlayableControlLifecycle::Preparing) {
                bool groupsReady = true;
                const auto acknowledgeGroup = [&](
                    harken::ArmGroupToken group,
                    std::uint32_t offset,
                    std::uint32_t count) {
                    if (count == 0) return true;
                    bool acknowledged = true;
                    for (std::uint32_t index = 0; index < count;
                         ++index) {
                        acknowledged =
                            engine.armGroups.Acknowledge(
                                group,
                                engine.ReadPlayableMember(
                                    observedMemberSlots[offset + index]).arm,
                                arms[offset + index].
                                    armedCompletionSequence) &&
                            acknowledged;
                    }
                    harken::ArmGroupSnapshot snapshot{};
                    return acknowledged &&
                        engine.armGroups.Capture(group, &snapshot) &&
                        snapshot.state ==
                            harken::ArmGroupState::Ready;
                };
                groupsReady = acknowledgeGroup(
                    row.variableControlDiscreteArmGroup, 0,
                    row.variableControlDiscreteMemberCount);
                groupsReady = acknowledgeGroup(
                    row.variableControlContinuousArmGroup,
                    row.variableControlContinuousMemberOffset,
                    row.variableControlContinuousMemberCount) &&
                    groupsReady;
                if (!groupsReady) {
                    row.phase = harken::
                        EnginePlayableStartPhase::Cancelling;
                    row.controlLifecycle = harken::
                        PlayableControlLifecycle::FailingSourceActive;
                row.controlReason = harken::
                        PlayableControlReason::StartRefused;
                    row.pendingFutureCount = 0;
                    return RowStep::Next;
                }
            }
            // The cutoff can advance after the arm acknowledgement was
            // observed. Validate every scheduled leaf immediately before
            // publication so a composite cannot publish an expired arm.
            bool publishFresh = true;
            for (std::uint32_t index = 0;
                 index < memberStorageSpan; ++index) {
                if (!memberPresent(index)) continue;
                const std::uint64_t startFrame =
                    engine.ReadPlayableMember(observedMemberSlots[index]).startFrame;
                publishFresh =
                    startFrame >= engine.timelinePool.PublishCutoffFrame() &&
                    publishFresh;
            }
            if (!publishFresh) {
                if (row.queueMode) {
                    (void)FailQueueForInvalidation(
                        engine, row, row.startFrame,
                        harken::QueueFailureReason::Deadline,
                        harken::ConditionalQueueActivation::InvalidatedDeadline,
                        harken::PlayableControlReason::Deadline);
                }
                for (std::uint32_t index = 0;
                     index < memberStorageSpan; ++index) {
                    if (!memberPresent(index)) continue;
                    (void)AbortTimelineArm(
                        engine,
                        engine.ReadPlayableMember(observedMemberSlots[index]).arm);
                }
                row.phase = harken::EnginePlayableStartPhase::Cancelling;
                row.controlLifecycle = harken::
                    PlayableControlLifecycle::FailingSourceActive;
                row.controlReason = harken::PlayableControlReason::Deadline;
                row.pendingFutureCount = 0;
                return RowStep::Next;
            }
            bool published = true;
            bool publicationDeadlineMissed = false;
            for (std::uint32_t index = 0;
                 index < memberStorageSpan; ++index) {
                if (!memberPresent(index)) continue;
                const std::uint64_t startFrame =
                    engine.ReadPlayableMember(observedMemberSlots[index]).startFrame;
                if (startFrame < engine.timelinePool.PublishCutoffFrame()) {
                    publicationDeadlineMissed = true;
                    published = false;
                    break;
                }
                published = (arms[index].finalSourcePublished ||
                             engine.timelineArms.Publish(
                                 engine.ReadPlayableMember(observedMemberSlots[index]).arm)) &&
                            published;
            }
            if (!published) {
                if (publicationDeadlineMissed && row.queueMode) {
                    (void)FailQueueForInvalidation(
                        engine, row, row.startFrame,
                        harken::QueueFailureReason::Deadline,
                        harken::ConditionalQueueActivation::InvalidatedDeadline,
                        harken::PlayableControlReason::Deadline);
                }
                for (std::uint32_t index = 0;
                     index < memberStorageSpan; ++index) {
                    if (!memberPresent(index)) continue;
                    (void)AbortTimelineArm(
                        engine,
                        engine.ReadPlayableMember(observedMemberSlots[index]).arm);
                }
                row.phase =
                    harken::EnginePlayableStartPhase::Cancelling;
                row.controlLifecycle = harken::
                    PlayableControlLifecycle::FailingSourceActive;
                row.controlReason = publicationDeadlineMissed
                    ? harken::PlayableControlReason::Deadline
                    : harken::PlayableControlReason::StartRefused;
                row.pendingFutureCount = 0;
                return RowStep::Next;
            }
            if (row.variableControlInstance.Valid() &&
                row.controlLifecycle == harken::PlayableControlLifecycle::Preparing) {
                const auto commitSide = [&](
                    harken::DecisionToken decision,
                    harken::PreparedGroupToken pages,
                    harken::ArmGroupToken group,
                    std::uint32_t count,
                    bool* committed) {
                    if (count == 0) return true;
                    harken::DecisionParticipantRef participant{};
                    participant.kind =
                        harken::DecisionParticipantKind::Variable;
                    participant.slot =
                        row.variableControlInstance.slot;
                    participant.generation =
                        row.variableControlInstance.generation;
                    harken::DecisionCommitPayload payload{};
                    payload.participants = &participant;
                    payload.participantCount = 1;
                    payload.pages = pages;
                    payload.armGroup = group;
                    const bool ok = engine.decisions.Commit(
                        decision, payload);
                    if (ok) *committed = true;
                    return ok;
                };
                bool committed = commitSide(
                    row.variableControlDiscreteDecision,
                    row.variableControlDiscretePages,
                    row.variableControlDiscreteArmGroup,
                    row.variableControlDiscreteMemberCount,
                    &row.variableControlDiscreteDecisionCommitted);
                committed = commitSide(
                    row.variableControlContinuousDecision,
                    row.variableControlContinuousPages,
                    row.variableControlContinuousArmGroup,
                    row.variableControlContinuousMemberCount,
                    &row.variableControlContinuousDecisionCommitted) &&
                    committed;
                if (!committed) {
                    row.phase = harken::
                        EnginePlayableStartPhase::Cancelling;
                    row.controlLifecycle = harken::
                        PlayableControlLifecycle::FailingSourceActive;
                row.controlReason = harken::
                        PlayableControlReason::StartRefused;
                    row.pendingFutureCount = 0;
                    return RowStep::Next;
                }
            }
            row.phase = harken::EnginePlayableStartPhase::Filed;
            PrepareKnownOrdinarySoundHandoff(engine, row);
        }
        bool anyStarted = false;
        bool anyActiveVoice = false;
        bool allLogical = true;
        bool allTombstoned = true;
        std::uint64_t logicalOutcomeOrdinal = 0;
        for (std::uint32_t index = 0; index < memberStorageSpan;
             ++index) {
            if (!memberPresent(index)) continue;
            const std::size_t slot = observedMemberSlots[index];
            const auto& record = engine.ReadPlayableMember(slot);
            if (record.dynamic != 0 || HasPlayableMemberSource(engine, record)) {
                const VnVoiceHandle render = record.render;
                const bool active =
                    engine.voices.IsAlive(render);
                const auto& member = record.completion;
                harken::SourceTerminalPayload sourceResult{};
                const bool terminal = (member.resourcesRetired || engine.sourceTerminals.Capture(
                    member.source, observedAudioSequence, &sourceResult)) &&
                    !SharedScheduleSourceCompletionPending(engine, row, member.sourceCompletionSequence);
                const auto started = PlayableMemberStartSequence(engine, record);
                if (started != 0) {
                    anyStarted = true;
                    if (row.lastAppliedBlockSequence == 0 || started < row.lastAppliedBlockSequence)
                        row.lastAppliedBlockSequence = started;
                }
                if (terminal) logicalOutcomeOrdinal = std::max(logicalOutcomeOrdinal, member.sourceCompletionSequence);
                anyActiveVoice = anyActiveVoice || active;
                allLogical = allLogical && terminal;
                allTombstoned = allTombstoned && member.resourcesRetired &&
                    !SharedScheduleSourceCompletionPending(engine, row, member.sourceCompletionSequence);
                continue;
            }
            const auto arm = engine.ReadPlayableMember(slot).arm;
            harken::TimelineArmObservation observation{};
            if (!engine.timelineArms.Observe(arm, &observation)) {
                continue;
            }
            if (SharedScheduleSourceCompletionPending(engine, row, observation.logicalCompletionSequence)) {
                allLogical = allTombstoned = false;
                continue;
            }
            if (row.queueMode && row.queueFirstContinuationLane &&
                row.phase == harken::EnginePlayableStartPhase::Cancelling &&
                row.HasFeatureArrays() && row.QueuePayload().initialQueueEntryAttemptGeneration != 0 &&
                row.initialQueueEntryDecision.Valid() &&
                row.PendingImmediateCohortRoot() != 0 && row.InvocationValid() &&
                row.Invocation().actionFiring == row.PendingImmediateCohortRoot() &&
                engine.playablePartitions.Owns(row.partition, row.identity) &&
                observation.startedBlockSequence == 0 &&
                observation.state != harken::ArmState::Tombstoned) {
                const auto* source = engine.originalSourceSubmissions.Find(arm);
                const auto* bank = row.QueuePayload().queueCurrentProgramBank;
                const auto programs = row.QueuePayload().queueCurrentPrograms.Resolve(row.QueuePayload().queueCurrentProgramBank);
                const auto programIndex = row.QueuePayload().queueCurrentPrograms.first + index;
                const auto render = engine.ReadPlayableMember(slot).render;
                const auto release = engine.ReadPlayableMember(slot).release;
                harken::ArmGroupSnapshot originalGroup{};
                harken::ArmGroupMemberSnapshot originalMember{};
                if (source != nullptr &&
                    source->State() == harken::OriginalSourceSubmissionRegistry::Phase::Disposed &&
                    !engine.originalSourceSubmissions.HasOriginalVoice(arm) &&
                    render == ((static_cast<std::uint64_t>(arm.renderGeneration) << 32) |
                        arm.renderSlot) && release.Valid() &&
                    engine.voices.ReleaseObserved(release) &&
                    !engine.voices.IsAlive(render) &&
                    !engine.ledger.OwnerForRender(render).live &&
                    bank != nullptr && bank->occupied &&
                    row.QueuePayload().queueCurrentScheduleBase == row.scheduleStorageBase &&
                    row.QueuePayload().queueCurrentScheduleLeafCount == row.scheduleLeafCount &&
                    index < programs.size() &&
                    harken::OriginalSourceSubmissionRegistry::SameToken(
                        programs[index].armToken, arm) &&
                    bank->releaseObservers[programIndex].slot == release.slot &&
                    bank->releaseObservers[programIndex].targetSequence == release.targetSequence &&
                    SameCanonicalDecision(observation.parentGroup.decision,
                        row.initialQueueEntryDecision) &&
                    engine.armGroups.Capture(row.QueuePayload().queueInitialLaneArmGroup, &originalGroup) &&
                    SameCanonicalDecision(originalGroup.parent, row.initialQueueEntryDecision) &&
                    engine.armGroups.CaptureMember(row.QueuePayload().queueInitialLaneArmGroup,
                        observation.memberIndex, &originalMember) &&
                    originalMember.acked &&
                    harken::OriginalSourceSubmissionRegistry::SameToken(originalMember.token, arm) &&
                    observation.armedCompletionSequence != 0 &&
                    observedAudioSequence > observation.armedCompletionSequence) {
                    auto* originalRow = engine.timelineArms.RowAt(arm.slot);
                    if (originalRow != nullptr &&
                        !originalRow->reservation.test_and_set(std::memory_order_acquire)) {
                        const auto lastRead = originalRow->frontierLastReadSequence.load(
                            std::memory_order_acquire);
                        const bool releasedOriginal = originalRow->identity.load(
                                std::memory_order_acquire) ==
                                ((static_cast<std::uint64_t>(arm.generation) << 32) | arm.slot) &&
                            originalRow->renderSlot == arm.renderSlot &&
                            originalRow->renderGeneration == arm.renderGeneration &&
                            originalRow->frontierAdmissionFinished.load(std::memory_order_acquire) &&
                            originalRow->frontierActiveLease.load(std::memory_order_acquire) == nullptr &&
                            (lastRead == 0 || observedAudioSequence > lastRead);
                        originalRow->reservation.clear(std::memory_order_release);
                        if (releasedOriginal) {
                            // Original physical disposal can precede a Busy Arm cancellation.
                            // Retry native disposition before waiting for its member tombstone.
                            (void)DropTimelineArm(engine, arm, observedAudioSequence);
                            harken::TimelineArmObservation advanced{};
                            if (engine.timelineArms.Observe(arm, &advanced)) observation = advanced;
                            else {
                                harken::ArmState retained = harken::ArmState::Free;
                                if (!engine.timelineArms.State(arm, &retained)) continue;
                            }
                        }
                    }
                }
            }
            anyStarted = anyStarted ||
                observation.startedBlockSequence != 0;
            anyActiveVoice =
                anyActiveVoice ||
                engine.voices.IsAlive(
                    engine.ReadPlayableMember(slot).render);
            if (observation.startedBlockSequence != 0 &&
                (row.lastAppliedBlockSequence == 0 ||
                 observation.startedBlockSequence <
                     row.lastAppliedBlockSequence)) {
                row.lastAppliedBlockSequence =
                    observation.startedBlockSequence;
            }
            const bool logical =
                observation.logicalCompletionSequence != 0;
            logicalOutcomeOrdinal = std::max(
                logicalOutcomeOrdinal,
                observation.logicalCompletionSequence);
            if (logical && index == 0 && row.queueMode &&
                row.variableControlNestedContainerCount != 0 &&
                row.controlLifecycle ==
                    harken::PlayableControlLifecycle::Active) {
                if (!CompleteVariableControlNestedQueueChild(
                        engine, row,
                        observation.logicalCompletionSequence)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                }
            }
            allLogical = allLogical && logical;
            allTombstoned = allTombstoned &&
                observation.state == harken::ArmState::Tombstoned;
            if (observation.state == harken::ArmState::Tombstoned &&
                !RecordQueueArrivalTombstone(visit,
                    engine.ReadPlayableMember(slot).arm, observation)) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            }
        }
        const bool physicalScheduleTombstoned = allTombstoned;
        const bool waitingForZeroWorkCompletion =
            row.hasZeroWorkCompletion &&
            (row.controlLifecycle ==
                 harken::PlayableControlLifecycle::Preparing ||
             row.controlLifecycle ==
                 harken::PlayableControlLifecycle::Active) &&
            nowFrame < row.zeroWorkCompletionFrame;
        if (waitingForZeroWorkCompletion) {
            if (row.variableControlInstance.Valid() ||
                (row.queueMode && row.queueDeferredNeedsFullPreparation &&
                 !row.queueContinuationPrepared)) {
                visit.requireRollingPublication(row.zeroWorkCompletionFrame);
            } else {
                visit.requirePublication(row.zeroWorkCompletionFrame);
            }
            allLogical = false;
            allTombstoned = false;
            row.pendingFutureCount =
                std::max<std::uint32_t>(1u, row.pendingFutureCount);
        }
        if (row.queueMode && row.QueuePayload().queueCurrentScheduleLeafCount == 0 &&
            row.hasZeroWorkCompletion &&
            !waitingForZeroWorkCompletion &&
            row.controlLifecycle ==
                harken::PlayableControlLifecycle::Active &&
            (row.queueNaturalEnd || (row.queueContinuationPrepared &&
                row.QueueFiling().queueDecisionCommitted))) {
            if (row.parentService.Valid() &&
                !CompleteVariableControlNestedQueueChild(
                    engine, row,
                    std::max<std::uint64_t>(
                        1u, observedAudioSequence), QueueChildObservation::ArrangementBoundary)) {
                row.controlLifecycle = harken::
                    PlayableControlLifecycle::FailingSourceActive;
                row.controlReason =
                    harken::PlayableControlReason::StartRefused;
                row.phase =
                    harken::EnginePlayableStartPhase::Cancelling;
                return RowStep::Next;
            }
        }
        if (row.variableControlInstance.Valid() && !row.queueMode) {
            if (row.variableControlDiscreteHasZeroWorkCompletion &&
                nowFrame >=
                    row.variableControlDiscreteZeroWorkCompletionFrame) {
                row.variableControlDiscreteHasZeroWorkCompletion = false;
                row.variableControlDiscreteZeroWorkCompletionFrame = 0;
            }
            for (std::uint32_t marker = 0;
                 marker < row.variableControlContinuousLogicalCount;
                 ++marker) {
                if (!row.variableControlContinuousLogicalCompleted[marker] &&
                    nowFrame >= row.
                        variableControlContinuousLogicalCompletionFrames[
                            marker]) {
                    row.variableControlContinuousLogicalCompleted[marker] =
                        true;
                }
            }
            RefreshVariableControlZeroWorkCompletion(row);
        }
        if (waitingForGatedRetarget) {
            allLogical = false;
            allTombstoned = false;
        }
        const bool continuousMemberLive =
            row.variableControlInstance.Valid() &&
            row.variableControlContinuousMemberCount != 0 &&
            anyActiveVoice;
        const bool membershipTransitionLive =
            row.variableControlInstance.Valid() &&
            row.VariablePayload().variableControlRetargetDecision.Valid() &&
            row.VariablePayload().variableControlRetargetMembers.size() >
                row.variableControlContinuousMemberCount;
        if (membershipTransitionLive && continuousMemberLive &&
            !allTombstoned) {
            row.variableControlMembershipExitObserved = true;
        }
        if (row.variableControlMembershipExitObserved &&
            continuousMemberLive && allTombstoned) {
            row.variableControlMembershipExitObserved = false;
            allLogical = false;
            allTombstoned = false;
        }
        if (row.queueMode && ((row.HasFeatureArrays() && row.QueuePayload().queueCurrentCompositeOwner.Valid()) || QueueCurrentCompletionIsLogical(row)) &&
            row.queueDeferredNeedsFullPreparation && !row.queueContinuationPrepared &&
            !row.queueNaturalEnd) {
            // A completed source awaiting its release fence cannot admit a new
            // handoff at the old completion boundary. Retain its exact proof
            // until the retired-source continuation can choose a reachable frame.
            if (allLogical && !physicalScheduleTombstoned) return RowStep::Next;
            harken::RetiredQueueSourceProof retired{};
            if (physicalScheduleTombstoned && !QueueCurrentCompletionIsLogical(row)) {
                harken::TimelineArmObservation completed{};
                std::size_t sourceSlot = 0;
                const bool sourceBacked = engine.ResolvePlayableMemberSlot(row.scheduleStorageBase, &sourceSlot) &&
                    HasPlayableMemberSource(engine, sourceSlot);
                if (sourceBacked ? !ObservePlayableSourceLifecycle(engine, row, &completed) &&
                      !RestoreDeferredQueueSourceObservation(engine, row, &completed)
                    : !engine.timelineArms.Observe(row.arm, &completed) &&
                      !RestoreDeferredQueueSourceObservation(engine, row, &completed)) return RowStep::Next;
                if (completed.state != harken::ArmState::Tombstoned ||
                    completed.logicalCompletionSequence == 0 || completed.tombstoneAudioSequence == 0) return RowStep::Next;
                if (SharedScheduleSourceCompletionPending(engine, row, completed.logicalCompletionSequence)) return RowStep::Next;
                retired = {row.arm, row.renderHandle, completed.logicalCompletionSequence,
                    completed.tombstoneAudioSequence};
                row.QueueDeferredSource() = {
                    row.parentService.Valid()
                        ? engine.ReadPlayableMemberReference(row.scheduleStorageBase)
                        : harken::EnginePlayableMemberReference{},
                    row.arm, completed,
                    row.parentService.Valid()
                        ? harken::EnginePlayableServiceReference{}
                        : PlayableServiceReference(row)};
                if (engine.timelineOccurrences.StageOf(row.QueuePayload().queueCurrentOccurrence) == harken::OccurrenceStage::Preparing)
                    (void)engine.timelineOccurrences.Advance(row.QueuePayload().queueCurrentOccurrence, harken::OccurrenceStage::Active);
                if (engine.timelineOccurrences.StageOf(row.QueuePayload().queueCurrentOccurrence) == harken::OccurrenceStage::Active)
                    (void)engine.timelineOccurrences.Advance(row.QueuePayload().queueCurrentOccurrence, harken::OccurrenceStage::LogicalDone);
                if (engine.timelineOccurrences.StageOf(row.QueuePayload().queueCurrentOccurrence) == harken::OccurrenceStage::LogicalDone)
                    (void)engine.timelineOccurrences.Advance(row.QueuePayload().queueCurrentOccurrence, harken::OccurrenceStage::AwaitingEventFence);
            }
            if (row.QueuePayload().queueCompletionFrame >= engine.timelinePool.WindowEndFrame())
                return RowStep::Next;
            harken::PlayableWorldViewV1 queueWorld{};
            const harken::ContainerProgramViewV3* queueProgram = nullptr;
            const auto resolved = ResolveQueueProgram(engine, row, &queueWorld, &queueProgram);
            const auto status = resolved == QueueProgramResolveStatus::Ok && queueProgram != nullptr
                ? PrepareQueueContinuation(engine, queueWorld, *queueProgram, row, retired)
                : QueueContinuationPrepareStatus::Failed;
            if (status == QueueContinuationPrepareStatus::Prepared) {
                row.QueueDeferredSource() = {};
                if (!row.frontierChildService.Valid()) row.queueSignalOnlyNoOverlap = false;
                else visit.requirePublication(row.startFrame);
                return RowStep::Next;
            }
            if (status == QueueContinuationPrepareStatus::Failed) {
                row.controlLifecycle = harken::PlayableControlLifecycle::FailingSourceActive;
                row.controlReason = harken::PlayableControlReason::StartRefused;
                row.phase = harken::EnginePlayableStartPhase::Cancelling;
                return RowStep::Next;
            }
        }
        if (row.queueMode && row.variableControlInstance.Valid() &&
            row.variableControlNestedContainerCount != 0 &&
            row.queueSignalOnlyNoOverlap && !row.queueNaturalEnd &&
            row.phase != harken::EnginePlayableStartPhase::Cancelling &&
            allTombstoned) {
            if (row.QueuePayload().queueCurrentOccurrence.generation != 0) {
                const harken::CompletionOwnerRef retiringOwner =
                    row.QueuePayload().queueCurrentCompletion.owner;
                if (harken::IsBoundKnownCompletionPredicate(
                        row.QueuePayload().queueCurrentCompletion)) {
                    const auto renderOwner = engine.ledger.OwnerForRender(
                        row.renderHandle);
                    if (renderOwner.live) {
                        (void)engine.ledger.ClearCompletionMutationExact(
                            renderOwner.ledgerSlot,
                            {row.QueuePayload().queueCurrentOccurrence,
                             retiringOwner});
                    }
                    (void)engine.timelineOccurrences.
                        ClearCompletionOwnerExact(
                            row.QueuePayload().queueCurrentOccurrence, retiringOwner);
                    row.QueuePayload().queueCurrentCompletion = {};
                }
                if (engine.timelineOccurrences.StageOf(
                        row.QueuePayload().queueCurrentOccurrence) ==
                    harken::OccurrenceStage::Preparing) {
                    (void)engine.timelineOccurrences.Advance(
                        row.QueuePayload().queueCurrentOccurrence,
                        harken::OccurrenceStage::Active);
                }
                if (engine.timelineOccurrences.StageOf(
                        row.QueuePayload().queueCurrentOccurrence) ==
                    harken::OccurrenceStage::Active) {
                    (void)engine.timelineOccurrences.Advance(
                        row.QueuePayload().queueCurrentOccurrence,
                        harken::OccurrenceStage::LogicalDone);
                }
                if (engine.timelineOccurrences.StageOf(
                        row.QueuePayload().queueCurrentOccurrence) ==
                    harken::OccurrenceStage::LogicalDone) {
                    (void)engine.timelineOccurrences.Advance(
                        row.QueuePayload().queueCurrentOccurrence,
                        harken::OccurrenceStage::AwaitingEventFence);
                }
                row.QueuePayload().queueRetiringOccurrence =
                    row.QueuePayload().queueCurrentOccurrence;
                row.QueuePayload().queueRetiringOwner = {};
                row.QueuePayload().queueCurrentOccurrence = {};
            }
            harken::PlayableWorldViewV1 queueWorld{};
            const harken::ContainerProgramViewV3* queueProgram = nullptr;
            const auto queueResolved = ResolveQueueProgram(
                engine, row, &queueWorld, &queueProgram);
            const bool discreteCleanup = BeginVariableSideCleanup(visit,
                row.variableControlDiscreteDecision,
                row.variableControlDiscreteArmGroup,
                row.variableControlInitialArms.Discrete().data(),
                row.variableControlInitialDiscreteMemberCount,
                row.variableControlDiscreteDecisionCommitted,
                row.variableControlDiscreteCleanupStarted);
            const bool continuousCleanup = BeginVariableSideCleanup(visit,
                row.variableControlContinuousDecision,
                row.variableControlContinuousArmGroup,
                row.variableControlInitialArms.Continuous().data(),
                row.variableControlInitialContinuousMemberCount,
                row.variableControlContinuousDecisionCommitted,
                row.variableControlContinuousCleanupStarted);
            const auto signalStatus =
                queueResolved == QueueProgramResolveStatus::Ok &&
                queueProgram != nullptr
                    ? StartSignalOnlyNoOverlapSuccessor(
                          engine, queueWorld, *queueProgram, row)
                    : QueueContinuationPrepareStatus::Failed;
            if (signalStatus == QueueContinuationPrepareStatus::NaturalEnd) {
                row.queueNaturalEnd = true;
                row.queueNestedParentPending = false;
                row.queueSignalOnlyNoOverlap = false;
                row.queueDeferredNeedsFullPreparation = false;
                row.queueFinalSourceTombstoned = true;
                row.pendingFutureCount = 0;
                return RowStep::Next;
            }
            if (signalStatus == QueueContinuationPrepareStatus::Deferred) return RowStep::Next;
            const bool signalStarted = signalStatus == QueueContinuationPrepareStatus::Prepared;
            const bool successorActivated =
                signalStarted &&
                ActivateVariableControlNestedQueueSuccessor(engine, row);
            if (successorActivated) {
                if (!discreteCleanup || !continuousCleanup) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                }
                return RowStep::Next;
            }
            if (signalStarted) {
                // StartSignalOnlyNoOverlapSuccessor has already posted
                // the successor. If nested activation cannot publish its
                // parented child, abort that posted successor before the
                // row enters the cancelling path.
                BeginQueueSuccessorAbort(engine, row);
            }
            row.controlLifecycle =
                harken::PlayableControlLifecycle::FailingSourceActive;
                row.controlReason =
                harken::PlayableControlReason::StartRefused;
            row.phase = harken::EnginePlayableStartPhase::Cancelling;
            row.queueNaturalEnd = true;
            row.queueFinalSourceTombstoned = true;
            row.pendingFutureCount = 0;
            return RowStep::Next;
        }
        if (row.variableControlInstance.Valid() &&
            row.controlLifecycle ==
                harken::PlayableControlLifecycle::Active &&
            !controllerAlive &&
            !row.variableControlDiscreteSilent &&
            !waitingForGatedRetarget &&
            !anyActiveVoice &&
            (!row.queueMode || row.queueNaturalEnd)) {
            ReleaseAdmissionOccupancyAndRetire(
                engine, row, observedAudioSequence);
            return RowStep::Next;
        }
        if (anyStarted) {
            if (!CommitPlayableSelections(engine, row)) return RowStep::Next;
            if (row.phase != harken::EnginePlayableStartPhase::Cancelling)
                row.phase = harken::EnginePlayableStartPhase::Started;
            if (row.controlLifecycle ==
                harken::PlayableControlLifecycle::Preparing) {
                row.controlLifecycle =
                    harken::PlayableControlLifecycle::Active;
            }
        }
        if (controllerAlive) {
            const bool boundaryObserved = row.lastAppliedBlockSequence != 0 &&
                row.lastAppliedBlockSequence <= observedAudioSequence && nowFrame > row.startFrame;
            allLogical = allLogical && boundaryObserved;
            allTombstoned = allTombstoned && boundaryObserved;
            allLogical = allLogical && !row.variableControlRetargetPrepared &&
                !row.variableControlDiscreteRetargetPrepared;
            for (auto instance = engine.playableInstances.FirstChild(row.rootInstance); instance != 0;) {
                const auto next = engine.playableInstances.NextSibling(instance);
                const auto child = engine.playableInstances.Classify(instance);
                if (!waitingForZeroWorkCompletion && allLogical &&
                    (child.kind == harken::PlayableKind::Track || child.kind == harken::PlayableKind::Segment) &&
                    FindScheduleAggregateService(engine, instance) == nullptr &&
                    engine.playableInstances.FirstChild(instance) == 0) {
                    (void)PublishNaturalPlayableCompletion(engine, instance,
                        std::max<std::uint64_t>(1u, observedAudioSequence));
                    (void)RetirePlayableInstanceTree(engine, instance,
                        harken::PlayableTerminalKind::NaturalCompletion);
                } else {
                    allLogical = allLogical && child.lifecycle >= harken::PlayableLifecycle::LogicalComplete;
                }
                allTombstoned = allTombstoned && !engine.playableInstances.Classify(instance).live;
                instance = next;
            }
            for (std::uint32_t childCursor = 0;
                 const auto* child = engine.NextOccupiedPlayableService(&childCursor);) {
                const auto& childService = *child;
                if (&childService == &row || childService.phase == harken::EnginePlayableStartPhase::Free ||
                    childService.partitionRetiring || !IsPlayableServiceDescendant(engine, childService, row)) continue;
                allLogical = allLogical && childService.controlReason == harken::PlayableControlReason::Natural &&
                    childService.controlLifecycle >= harken::PlayableControlLifecycle::LogicalComplete;
                allTombstoned = false;
            }
            if (boundaryObserved && row.controlLifecycle == harken::PlayableControlLifecycle::Preparing) {
                row.controlLifecycle = harken::PlayableControlLifecycle::Active;
                row.phase = harken::EnginePlayableStartPhase::Started;
                row.lastAppliedBlockSequence = observedAudioSequence;
            }
            if (allLogical && row.controlLifecycle == harken::PlayableControlLifecycle::Active) {
                const auto instance = engine.playableInstances.Classify(row.rootInstance);
                if (!PublishNaturalPlayableCompletion(engine, row.rootInstance,
                        std::max(observedAudioSequence, logicalOutcomeOrdinal)) ||
                    !engine.containerPlayback.MarkLogicalComplete(row.rootInstance) ||
                    (instance.parent != 0 && !ConsumeNaturalContainerChild(engine, instance.parent, row.rootInstance))) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    return RowStep::Next;
                }
                row.controlLifecycle = harken::PlayableControlLifecycle::LogicalComplete;
                row.controlReason = harken::PlayableControlReason::Natural;
                row.pendingFutureCount = 0;
            }
            allTombstoned = allTombstoned && (!row.HasFeatureArrays() || (!row.VariablePayload().variableControlRetargetDecision.Valid() &&
                !row.VariablePayload().variableControlDiscreteRetargetDecision.Valid()));
        }
        if (allLogical && !controllerAlive && !row.queueMode &&
            row.controlLifecycle ==
                harken::PlayableControlLifecycle::Active) {
            const bool activeLeafLive =
                row.activeLeafInstance != 0 &&
                engine.playableInstances.Classify(
                    row.activeLeafInstance).live;
            if (activeLeafLive &&
                !ConsumeCurrentContainerChildCompletion(
                    engine, row, logicalOutcomeOrdinal)) {
                return RowStep::Next;
            }
        }
        if (allLogical && !controllerAlive &&
            row.controlLifecycle ==
                harken::PlayableControlLifecycle::Active &&
            ContinueContainerLoopIfNeeded(engine, row)) {
            return RowStep::Next;
        }
        if (allLogical && !controllerAlive &&
            (!row.queueMode || (row.queueNaturalEnd &&
                               !row.queueNestedParentPending)) &&
            row.controlLifecycle ==
                              harken::PlayableControlLifecycle::Active) {
            (void)engine.playableInstances.AdvanceLifecycle(
                row.rootInstance,
                harken::PlayableLifecycle::LogicalComplete);
            row.controlLifecycle =
                harken::PlayableControlLifecycle::LogicalComplete;
            if (row.controlReason ==
                harken::PlayableControlReason::None) {
                row.controlReason =
                    harken::PlayableControlReason::Natural;
            }
        }
        if (row.variableControlInstance.Valid()) {
            bool discreteCancelled = true;
            bool continuousCancelled = true;
            if (row.phase ==
                harken::EnginePlayableStartPhase::Cancelling) {
                discreteCancelled = CancelPreparedVariableSide(visit,
                    row.variableControlInstance,
                    harken::VariableControlSide::Discrete,
                    row.variableControlDiscreteDecision,
                    row.variableControlDiscreteArmGroup,
                    row.variableControlInitialArms.Discrete().data(),
                    row.variableControlInitialDiscreteMemberCount,
                    row.variableControlDiscreteDecisionCommitted,
                    row.variableControlDiscreteCleanupStarted);
                continuousCancelled = CancelPreparedVariableSide(visit,
                    row.variableControlInstance,
                    harken::VariableControlSide::Continuous,
                    row.variableControlContinuousDecision,
                    row.variableControlContinuousArmGroup,
                    row.variableControlInitialArms.Continuous().data(),
                    row.variableControlInitialContinuousMemberCount,
                    row.variableControlContinuousDecisionCommitted,
                    row.variableControlContinuousCleanupStarted);
            }
            const bool discreteCleanup = BeginVariableSideCleanup(visit,
                row.variableControlDiscreteDecision,
                row.variableControlDiscreteArmGroup,
                row.variableControlInitialArms.Discrete().data(),
                row.variableControlInitialDiscreteMemberCount,
                row.variableControlDiscreteDecisionCommitted,
                row.variableControlDiscreteCleanupStarted);
            const bool continuousCleanup = BeginVariableSideCleanup(visit,
                row.variableControlContinuousDecision,
                row.variableControlContinuousArmGroup,
                row.variableControlInitialArms.Continuous().data(),
                row.variableControlInitialContinuousMemberCount,
                row.variableControlContinuousDecisionCommitted,
                row.variableControlContinuousCleanupStarted);
            if (!discreteCancelled || !continuousCancelled ||
                !discreteCleanup || !continuousCleanup) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            }
            if (allTombstoned &&
                !row.variableControlDiscreteDecision.Valid() &&
                !row.variableControlContinuousDecision.Valid() &&
                !row.VariablePayload().variableControlDiscreteRetargetDecision.Valid() &&
                !row.VariablePayload().variableControlRetargetDecision.Valid()) {
                if (!engine.variableControlInstances.Release(
                        row.variableControlInstance)) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                } else {
                    row.variableControlInstance = {};
                }
            }
        }
        if (allTombstoned && row.queueMode && row.queueNaturalEnd &&
            row.HasFeatureArrays() && !row.QueuePayload().queueCurrentCompositeOwner.Valid() &&
            row.QueuePayload().queueCurrentOccurrence.generation != 0 &&
            row.QueuePayload().queueRetiringOccurrence.generation == 0) {
            if (engine.timelineOccurrences.StageOf(
                    row.QueuePayload().queueCurrentOccurrence) ==
                harken::OccurrenceStage::Preparing) {
                (void)engine.timelineOccurrences.Advance(
                    row.QueuePayload().queueCurrentOccurrence,
                    harken::OccurrenceStage::Active);
            }
            if (engine.timelineOccurrences.StageOf(
                    row.QueuePayload().queueCurrentOccurrence) ==
                harken::OccurrenceStage::Active) {
                (void)engine.timelineOccurrences.Advance(
                    row.QueuePayload().queueCurrentOccurrence,
                    harken::OccurrenceStage::LogicalDone);
            }
            if (engine.timelineOccurrences.StageOf(
                    row.QueuePayload().queueCurrentOccurrence) ==
                harken::OccurrenceStage::LogicalDone) {
                (void)engine.timelineOccurrences.Advance(
                    row.QueuePayload().queueCurrentOccurrence,
                    harken::OccurrenceStage::AwaitingEventFence);
            }
            row.QueuePayload().queueRetiringOccurrence = row.QueuePayload().queueCurrentOccurrence;
            row.QueuePayload().queueRetiringOwner = {};
            row.QueuePayload().queueCurrentOccurrence = {};
            row.queueFinalSourceTombstoned = true;
        }
        if (allTombstoned &&
            (!row.queueMode || row.queueNaturalEnd) &&
            (!row.HasFeatureArrays() || !row.QueuePayload().queueCurrentCompositeOwner.Valid())) {
            row.terminalObserved = true;
            if (row.controlLifecycle ==
                harken::PlayableControlLifecycle::FailingSourceActive) {
                (void)engine.playableInstances.AdvanceLifecycle(
                    row.rootInstance,
                    harken::PlayableLifecycle::LogicalComplete);
                (void)engine.playableInstances.AdvanceLifecycle(
                    row.rootInstance,
                    harken::PlayableLifecycle::AudibleRetiring);
                row.controlLifecycle = harken::
                    PlayableControlLifecycle::FailingAudibleRetiring;
            } else if (row.controlLifecycle ==
                       harken::PlayableControlLifecycle::Cancelling) {
                (void)engine.playableInstances.AdvanceLifecycle(
                    row.rootInstance,
                    harken::PlayableLifecycle::LogicalComplete);
                (void)engine.playableInstances.AdvanceLifecycle(
                    row.rootInstance,
                    harken::PlayableLifecycle::AudibleRetiring);
                row.controlLifecycle =
                    harken::PlayableControlLifecycle::AudibleRetiring;
            } else if (row.controlLifecycle ==
                       harken::PlayableControlLifecycle::LogicalComplete) {
                (void)engine.playableInstances.AdvanceLifecycle(
                    row.rootInstance,
                    harken::PlayableLifecycle::AudibleRetiring);
                row.controlLifecycle =
                    harken::PlayableControlLifecycle::AudibleRetiring;
            }
            if ((!row.queueMode ||
                 row.queueAbortRequested ||
                 (!row.queueInstance.Valid() &&
                  !row.queueArrivalDecision.Valid())) &&
                (row.controlLifecycle ==
                    harken::PlayableControlLifecycle::AudibleRetiring ||
                row.controlLifecycle == harken::
                    PlayableControlLifecycle::FailingAudibleRetiring)) {
                ReleaseAdmissionOccupancyAndRetire(
                    engine, row, observedAudioSequence);
                return RowStep::Next;
            }
        }
        return RowStep::Next;
    }
    return RowStep::Proceed;
}

} // namespace harken_api
