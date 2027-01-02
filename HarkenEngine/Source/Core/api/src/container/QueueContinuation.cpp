#include "QueueContinuation.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../EngineNativeBackingEnvelope.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../PrivateVcPageCohortFaultForTest.h"
#include "../action/ActionStop.h"
#include "../action/EntryOwnership.h"
#include "../action/PendingActions.h"
#include "../container/RandomSequencePlayback.h"
#include "../control/Audibility.h"
#include "../playback/ChildHandoff.h"
#include "../playback/CompletionRecords.h"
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
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializedSchedule.h"
#include "ContainerSelection.h"
#include "FrontierPath.h"
#include "MusicTransition.h"
#include "OrdinarySuccessor.h"
#include "QueuePlayback.h"
#include "QueueResources.h"
#include "QueueResourcesVisit.h"
#include "QueueSuccessorPlan.h"
#include "TraversalPlan.h"
#include "VariableControlInitial.h"
#include "VariableControlPlayback.h"
#include "VariableSelection.h"

#include "harken/core/ClockKernel.h"
#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/media/PackLogicImage.h"
#include "harken/render/BusActivityPlan.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <memory>
#include <new>
#include <optional>
#include <tuple>
#include <utility>

namespace harken_api {

void BeginQueueSuccessorAbort(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::MonitorControlCause* cause) noexcept {
    DetachQueueFollowingChain(row);
    (void)ServiceRetiringQueueChain(engine, row, engine.mixer.BlocksRendered());
    const auto* bank = row.QueueFiling().queueSuccessorProgramBank;
    const auto first = row.QueueFiling().queueSuccessorPrograms.first;
    if (row.QueueFiling().queueSuccessorCompositeOwner.Valid()) {
        bool mirrorsCleared = true;
        for (std::uint32_t index = 0;
             index < row.QueueFiling().queueSuccessorScheduleLeafCount; ++index) {
            const auto* member = engine.FindQueueProgramMember(bank, first + index);
            if (member == nullptr) {
                mirrorsCleared = false;
                continue;
            }
            const harken::KnownCompletionPredicateV1& completion =
                member->nativeCompletion;
            const harken::VoiceLedger::RenderOwner renderOwner =
                engine.ledger.OwnerForRender(member->render);
            mirrorsCleared =
                (!renderOwner.live ||
                 engine.ledger.ClearCompletionMutationExact(
                     renderOwner.ledgerSlot,
                      {member->occurrence, completion.owner})) &&
                mirrorsCleared;
        }
        if (!mirrorsCleared ||
            !engine.compositeCompletionOwners.RollbackBeforePublication(
                row.QueueFiling().queueSuccessorCompositeOwner,
                engine.timelineOccurrences)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
        row.QueueFiling().queueSuccessorCompositeOwner = {};
    }
    if (row.QueuePayload().queueSuccessorOwner.kind !=
        harken::CompletionOwnerKind::None) {
        const harken::VoiceLedger::RenderOwner renderOwner =
            engine.ledger.OwnerForRender(
                row.QueuePayload().queueSuccessorRenderHandle);
        const bool ledgerCleared =
            !renderOwner.live ||
            engine.ledger.ClearCompletionMutationExact(
                renderOwner.ledgerSlot,
                {row.QueueFiling().queueSuccessorOccurrence, row.QueuePayload().queueSuccessorOwner});
        bool occurrenceCleared =
            engine.timelineOccurrences.ClearCompletionOwnerExact(
                row.QueueFiling().queueSuccessorOccurrence, row.QueuePayload().queueSuccessorOwner);
        if (!occurrenceCleared) {
            harken::CompletionOwnerRef captured{};
            if (!engine.timelineOccurrences.CaptureCompletionOwner(
                    row.QueueFiling().queueSuccessorOccurrence, &captured)) {
                occurrenceCleared = true;
            } else if (harken::SameCompletionOwner(
                           captured, row.QueuePayload().queueSuccessorOwner)) {
                occurrenceCleared =
                    engine.timelineOccurrences.RollbackCompletionOwnerPinExact(
                        row.QueueFiling().queueSuccessorOccurrence,
                        row.QueuePayload().queueSuccessorOwner);
            }
        }
        if (!ledgerCleared || !occurrenceCleared) {
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
    }
    row.QueueFiling().queueSuccessorCompletion = {};
    row.QueueFiling().queueSuccessorSignalOnlyNoOverlap = false;
    row.QueuePayload().queueSuccessorOwner = {};
    if (row.QueueFiling().queueSuccessorScheduleLeafCount > 1) {
        for (std::uint32_t index = 0;
             index < row.QueueFiling().queueSuccessorScheduleLeafCount; ++index) {
            auto* member = engine.FindQueueProgramMember(bank, first + index);
            if (member == nullptr) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                continue;
            }
            (void)AbortTimelineArm(engine, member->arm, cause);
            (void)TryReleaseOccurrenceAfterFence(engine, member->occurrence, 0);
        }
    } else if (row.QueueFiling().queueSuccessorArm.Valid()) {
        (void)AbortTimelineArm(engine, row.QueueFiling().queueSuccessorArm, row.QueueFiling().queueSameProgramKey ? nullptr : cause);
    }
    if (row.QueuePayload().queueSourceArm.Valid()) {
        if (!AbortQueueSourceArm(engine, row)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
    }
    if (row.QueueFiling().queueTransition.Valid()) {
        harken::TransitionInstanceSnapshot transition{};
        if (engine.transitionInstances.Capture(
                row.QueueFiling().queueTransition, &transition) &&
            transition.state ==
                harken::TransitionAudibleGateState::Replaceable) {
            (void)engine.transitionInstances.InvalidateReady(
                row.QueueFiling().queueTransition);
        }
    }
    row.queueSuccessorArmTombstoned = false;
    row.QueueFiling().queueSuccessorHasZeroWorkCompletion = false;
    row.QueueFiling().queueSuccessorZeroWorkCompletionFrame = 0;
    if (row.QueueFiling().queueArmGroup.Valid()) {
        (void)engine.armGroups.BeginRetire(row.QueueFiling().queueArmGroup);
    }
    if (row.queueSuccessorDecision.Valid()) {
        if (!TransferDecisionRetirement(engine, row.queueSuccessorDecision, true)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        } else {
            row.queueSuccessorDecision = {};
            row.QueuePayload().queueSuccessorTicket = 0;
        }
    }
    if (row.QueueFiling().queueSuccessorOccurrence.generation != 0) {
        row.QueuePayload().queueAbortedSuccessorOccurrence =
            row.QueueFiling().queueSuccessorOccurrence;
        row.QueueFiling().queueSuccessorOccurrence = {};
    }
}

const harken::ContainerChildProgramViewV2* FindQueueChild(
    const harken::ContainerProgramViewV3& program,
    std::uint32_t stableChildOrdinal) noexcept {
    for (std::uint32_t index = 0; index < program.childCount; ++index) {
        if (program.children[index].stableChildOrdinal ==
            stableChildOrdinal) {
            return &program.children[index];
        }
    }
    return nullptr;
}

const harken::TransitionRuleViewV1* ResolveBasicTransitionRule(
    const harken::TransitionProgramViewV1* transition,
    const harken::ContainerProgramViewV3& program,
    const harken::PlayableRefV1& source,
    const harken::PlayableRefV1& target) noexcept {
    if (transition == nullptr || transition->ownerContainerStableId != program.containerStableId ||
        (harken::ClassifyTransitionProgramV1(*transition) != harken::TransitionProgramClassV1::Basic &&
         !harken::SupportsNativeMusicTransitionProgramV1(*transition, program))) return nullptr;
    const auto* rule = harken::ResolveTransitionRuleV1(*transition, source, target);
    return rule != nullptr && rule->sourceExit <= harken::TransitionSourceExitV1::NaturalEnd &&
        rule->targetEntry == harken::TransitionTargetEntryV1::FromEntryMarker ? rule : nullptr;
}

const harken::TransitionRuleViewV1* ResolveBasicTransitionRule(
    const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    const harken::PlayableRefV1& source,
    const harken::PlayableRefV1& target) noexcept {
    if (program.transitionProgramIndex == UINT32_MAX || world.transitions == nullptr ||
        program.transitionProgramIndex >= world.transitionCount) return nullptr;
    return ResolveBasicTransitionRule(&world.transitions[program.transitionProgramIndex], program, source, target);
}

const harken::TransitionRuleViewV1* ResolveBasicTransitionRule(
    const harken::PackPlaybackView& world,
    const harken::ContainerProgramViewV3& program,
    const harken::PlayableRefV1& source,
    const harken::PlayableRefV1& target) noexcept {
    if (program.transitionProgramIndex == UINT32_MAX) return nullptr;
    return ResolveBasicTransitionRule(world.ResolveTransition(program.containerStableId), program, source, target);
}

const harken::CurveV1* FindContainerCurve(
    const harken::ContainerProgramViewV3& program,
    std::uint32_t curveLocalId) noexcept {
    if (program.curves == nullptr || curveLocalId == UINT32_MAX) {
        return nullptr;
    }
    const harken::CurveV1* curve = std::lower_bound(
        program.curves, program.curves + program.curveCount, curveLocalId,
        [](const harken::CurveV1& candidate, std::uint32_t id) {
            return candidate.curveLocalId < id;
        });
    return curve != program.curves + program.curveCount &&
            curve->curveLocalId == curveLocalId
        ? curve
        : nullptr;
}

bool SameCurveDefinitionBits(const harken::Curve& a, const harken::Curve& b) noexcept {
    if (a.pointCount != b.pointCount || a.pointCount > harken::kMaxCurvePoints) return false;
    const auto same = [](float x, float y) noexcept {
        return std::bit_cast<std::uint32_t>(x) == std::bit_cast<std::uint32_t>(y);
    };
    for (std::uint32_t i = 0; i < a.pointCount; ++i) {
        if (!same(a.points[i].x, b.points[i].x) || !same(a.points[i].y, b.points[i].y)) return false;
        if (i + 1u < a.pointCount) {
            const auto& x = a.handles[i];
            const auto& y = b.handles[i];
            if (!same(x.h1x, y.h1x) || !same(x.h1y, y.h1y) ||
                !same(x.h2x, y.h2x) || !same(x.h2y, y.h2y)) return false;
        }
    }
    return true;
}

bool BakeTransitionFadeCurve(
    const harken::ContainerProgramViewV3& program,
    const harken::TransitionFadeV1& fade,
    harken::CurveLUT* outCurve) noexcept {
    if (outCurve == nullptr || fade.active == 0) return false;
    const harken::CurveV1* curve =
        FindContainerCurve(program, fade.curveLocalId);
    if (curve == nullptr) return false;
    outCurve->Bake(curve->curve);
    return true;
}

QueueProgramResolveStatus ResolveQueueProgram(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    harken::PlayableWorldViewV1* outWorld,
    const harken::ContainerProgramViewV3** outProgram) noexcept {
    if (outWorld == nullptr || outProgram == nullptr) {
        return QueueProgramResolveStatus::Invalid;
    }
    if (!row.queueWorldUsesCurrentAuthority &&
        row.Invocation().packLease.leaseToken != 0) {
        const auto program =
            row.Invocation().packPlaybackView.ResolveContainer(
                row.QueuePayload().queueContainerStableId,
                row.QueuePayload().queueProgramSemanticFingerprint);
        if (program == nullptr) {
            return QueueProgramResolveStatus::Invalid;
        }
        *outWorld = {};
        outWorld->generation = row.Invocation().worldGeneration;
        outWorld->sourceBodyVintage = program.source.sourceBodyVintage;
        outWorld->ownerRevision = program.source.ownerRevision;
        outWorld->leaseIdentity = program.source.leaseIdentity;
        outWorld->ownerStableId = program.source.ownerStableId;
        *outProgram = program.programView;
        return QueueProgramResolveStatus::Ok;
    }
    harken::PlayableWorldViewV1 world = row.QueueWorld();
    if (row.queueWorldUsesCurrentAuthority) {
        world = engine.variables.CurrentPlayableWorld();
        if (world.generation != row.Invocation().worldGeneration) {
            return QueueProgramResolveStatus::WorldReplaced;
        }
    }
    for (std::uint32_t index = 0; index < world.containerCount; ++index) {
        const harken::ContainerProgramViewV3& candidate =
            world.containers[index];
        if (candidate.containerStableId == row.QueuePayload().queueContainerStableId &&
            candidate.programSemanticFingerprint ==
                row.QueuePayload().queueProgramSemanticFingerprint) {
            *outWorld = world;
            *outProgram = &candidate;
            return QueueProgramResolveStatus::Ok;
        }
    }
    return QueueProgramResolveStatus::Invalid;
}

harken::TrackProgramHandleV1 FindTrackSchedule(
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& root) noexcept {
    for (std::uint32_t index = 0; index < world.trackScheduleCount;
         ++index) {
        const auto& row = world.trackSchedules[index];
        if (row.rootDefinition.kind == root.kind &&
            row.rootDefinition.stableId == root.stableId &&
            row.rootDefinition.expectedProgramSemanticFingerprint ==
                root.expectedProgramSemanticFingerprint &&
            row.rootDefinition.contentRevision == root.contentRevision &&
            row.rootDefinition.routeStableId == root.routeStableId &&
            row.rootDefinition.compatibilityFingerprint ==
                root.compatibilityFingerprint) {
            return {harken::ProgramKindV1::Track, root.stableId, row.scheduleSemanticFingerprint,
                    world.ProgramSource(), world.InitialClosureCapabilities(), &row};
        }
    }
    return {};
}

harken::SegmentProgramHandleV1 FindSegmentSchedule(
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& root) noexcept {
    for (std::uint32_t index = 0; index < world.segmentScheduleCount;
         ++index) {
        const auto& row = world.segmentSchedules[index];
        if (row.rootDefinition.kind == root.kind &&
            row.rootDefinition.stableId == root.stableId &&
            row.rootDefinition.expectedProgramSemanticFingerprint ==
                root.expectedProgramSemanticFingerprint &&
            row.rootDefinition.contentRevision == root.contentRevision &&
            row.rootDefinition.routeStableId == root.routeStableId &&
            row.rootDefinition.compatibilityFingerprint ==
                root.compatibilityFingerprint) {
            return {harken::ProgramKindV1::Segment, root.stableId, row.scheduleSemanticFingerprint,
                    world.ProgramSource(), world.InitialClosureCapabilities(), &row};
        }
    }
    return {};
}

bool SamePlayableRef(const harken::PlayableRefV1& a,
                     const harken::PlayableRefV1& b) noexcept {
    return a.kind == b.kind && a.reserved == b.reserved &&
           a.stableId == b.stableId &&
           a.expectedProgramSemanticFingerprint ==
               b.expectedProgramSemanticFingerprint &&
           a.contentRevision == b.contentRevision &&
           a.routeStableId == b.routeStableId &&
           a.compatibilityFingerprint == b.compatibilityFingerprint;
}

harken::TrackProgramHandleV1 FindTrackSchedule(
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& root) noexcept {
    const auto row =
        world.ResolveTrack(root.stableId, 0);
    return row != nullptr && SamePlayableRef(row->rootDefinition, root)
               ? row
               : harken::TrackProgramHandleV1{};
}

harken::SegmentProgramHandleV1 FindSegmentSchedule(
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& root) noexcept {
    const auto row =
        world.ResolveSegment(root.stableId, 0);
    return row != nullptr && SamePlayableRef(row->rootDefinition, root)
               ? row
               : harken::SegmentProgramHandleV1{};
}

bool MaterializeScheduleCoordinate(
    harken::ScheduleTimeKindV1 timeKind, std::int64_t authoredPosition,
    std::int64_t microsPerQuarter, std::uint64_t sampleRate,
    std::int64_t* outFrame) noexcept {
    if (outFrame == nullptr || sampleRate == 0 ||
        sampleRate > INT64_MAX) {
        return false;
    }
    harken::TempoSegment tempo{};
    if (timeKind == harken::ScheduleTimeKindV1::AbsoluteNanoseconds) {
        if (microsPerQuarter != 0) return false;
        tempo.microsPerQuarter = INT64_C(60000000000);
    } else if (timeKind == harken::ScheduleTimeKindV1::MusicalTicks) {
        tempo.microsPerQuarter = microsPerQuarter;
    } else {
        return false;
    }
    harken::ClockKernel kernel;
    if (!kernel.Reset(static_cast<std::int64_t>(sampleRate), &tempo, 1)) {
        return false;
    }
    const std::int64_t frame =
        timeKind == harken::ScheduleTimeKindV1::MusicalTicks
            ? kernel.TickToFrame(
                  harken::MusicalTick{authoredPosition}).value
            : kernel.TimeToFrame(
                  harken::AbsoluteTime{authoredPosition}).value;
    if (timeKind == harken::ScheduleTimeKindV1::MusicalTicks &&
        kernel.FrameToTick(harken::SampleFrame{frame}).value !=
            authoredPosition) {
        return false;
    }
    if (frame == INT64_MIN || frame == INT64_MAX) return false;
    *outFrame = frame;
    return true;
}

bool MaterializeSchedulePosition(
    harken::ScheduleTimeKindV1 timeKind, std::int64_t authoredPosition,
    std::int64_t microsPerQuarter, std::uint64_t sampleRate,
    std::uint64_t* outFrame) noexcept {
    std::int64_t frame = 0;
    if (outFrame == nullptr || authoredPosition < 0 ||
        !MaterializeScheduleCoordinate(timeKind, authoredPosition, microsPerQuarter, sampleRate, &frame) || frame < 0)
        return false;
    *outFrame = static_cast<std::uint64_t>(frame);
    return true;
}

// Only direct aliases can keep the current Source. The same media inside a
// Track, Segment or child Container belongs to a separate authored occurrence.
bool CanShareQueueSound(const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& current, const harken::EffectiveQueueState& next) noexcept {
    const auto* from = FindQueueChild(program, current.currentChildOrdinal);
    const auto* to = FindQueueChild(program, next.currentChildOrdinal);
    return from != nullptr && to != nullptr && from->playable.kind == harken::PlayableKindV1::Sound &&
        to->playable.kind == harken::PlayableKindV1::Sound;
}

void AttachQueueProjection(const harken::Engine& engine,
                           harken::ConditionalQueuePrepareRequest& request) noexcept {
    if (engine.queueProjectionInUse && engine.queueProjectionCount != 0) {
        request.projectedStates = engine.queueProjectionScratch.data();
        request.projectedStateCount = engine.queueProjectionCount;
    }
}

bool QueueCurrentCompletionIsLogical(
    const harken::EnginePlayableServiceRow& row) noexcept {
    return (!row.HasFeatureArrays() || (row.QueuePayload().queueCurrentScheduleLeafCount == 0 &&
        !row.QueuePayload().queueCurrentCompositeOwner.Valid())) && row.hasZeroWorkCompletion;
}

void AttachQueueCurrentCompletion(
    const harken::EnginePlayableServiceRow& row,
    const harken::KnownCompletionPredicateV1& completion,
    const harken::CompletionOwnerRef& owner,
    harken::ConditionalQueuePrepareRequest& request) noexcept {
    if (QueueCurrentCompletionIsLogical(row)) {
        request.completionIsLogicalBoundary = true;
        request.logicalCompletionFrame = row.zeroWorkCompletionFrame;
        return;
    }
    request.completion = completion;
    request.completionOwner = owner;
    if (row.hasZeroWorkCompletion) {
        request.completionHasLogicalFloor = true;
        request.logicalCompletionFrame = row.zeroWorkCompletionFrame;
    }
}

bool ResolveQueueTransitionSources(
    const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, bool naturalEnd,
    bool sourceFadeRequired, std::uint64_t sourcePhaseFrame,
    QueueTransitionSourceSet* out) noexcept {
    if (out == nullptr) return false;
    *out = {};
    if (!row.HasFeatureArrays()) return true;
    const bool composite = row.QueuePayload().queueCurrentScheduleLeafCount > 1;
    if (naturalEnd && !sourceFadeRequired) return true;
    if (composite) {
        const std::size_t memberBase = row.QueuePayload().queueCurrentScheduleBase;
        const std::uint32_t count = row.QueuePayload().queueCurrentScheduleLeafCount;
        if (count > harken::kMaxKnownScheduleLeaves ||
            memberBase + count > engine.PlayableMemberCount()) {
            return false;
        }
        for (std::uint32_t index = 0; index < count; ++index) {
            std::size_t memberSlot = 0;
            if (!engine.ResolvePlayableMemberSlot(memberBase + index, &memberSlot)) return false;
            const auto& member = engine.ReadPlayableMember(memberSlot);
            const bool participates = naturalEnd
                ? member.nativeCompletion.absoluteLogicalCompleteFrame > sourcePhaseFrame
                : member.postSourceTailFrames != 0;
            if (!participates) continue;
            if (!member.voice.Valid()) return false;
            const std::uint32_t target = out->count++;
            out->renderHandles[target] = member.render;
            out->targets[target] = member.voice.Facts().target;
        }
        return true;
    }
    const bool participates = naturalEnd
        ? row.QueuePayload().queueCurrentCompletion.absoluteLogicalCompleteFrame >
              sourcePhaseFrame
        : row.QueuePayload().queueCurrentTailFrames != 0;
    if (participates) {
        const auto* voice = engine.ResolvePlayableServiceVoice(row);
        if (voice == nullptr) return false;
        out->renderHandles[0] = row.renderHandle;
        out->targets[0] = voice->Facts().target;
        out->count = 1;
    }
    return true;
}

harken::EnginePlayableServiceRow& ScheduledQueueResource(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch, harken::EnginePlayableServiceRow& row) noexcept {
    auto* resource = engine.ResolvePlayableService(scratch.frontierResourceService);
    return resource != nullptr ? *resource : row;
}

bool BindScheduledQueueChildPrograms(harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::EngineQueueProgramBank& bank, std::uint32_t first, std::uint32_t count,
    std::uint64_t startFrame, bool zeroWork, std::uint64_t zeroFrame) noexcept {
    auto* resource = engine.ResolvePlayableService(scratch.frontierResourceService);
    if (resource == nullptr) return !scratch.frontierResourceService.Valid();
    if (first > bank.programCount || count > bank.programCount - first) return false;
    const auto base = engine.playableStorage.MemberBase(resource->partition.slot);
    for (std::uint32_t index = 0; index < count; ++index) {
        auto* member = engine.FindQueueProgramMember(&bank, first + index);
        if (member == nullptr || member != engine.FindPlayableMember(*resource, index)) return false;
        if (!engine.SetPlayableMemberReference(base + index, {PlayableServiceReference(*resource),
                resource->partition.generation, index, member->completion.leafInstance, member->completion.leafEpoch}))
            return false;
    }
    resource->QueuePayload().queueCurrentProgramBank = &bank;
    // Queue preparation retains the sole cancellation duty until publication.
    resource->queueCurrentProgramBorrowed = true;
    resource->QueuePayload().queueCurrentPrograms = {first, count};
    resource->scheduleStorageBase = static_cast<std::uint32_t>(base);
    resource->scheduleLeafCount = count;
    resource->hasZeroWorkCompletion = zeroWork;
    resource->zeroWorkCompletionFrame = zeroFrame;
    resource->startFrame = startFrame;
    if (count != 0) {
        const auto* member = engine.FindQueueProgramMember(&bank, first);
        resource->schedule = bank.schedules[first];
        resource->runtimeProgram = *resource->schedule.runtimeProgram.program;
        resource->leaf = member->leaf;
        resource->arm = member->arm;
        resource->renderHandle = member->render;
        resource->releaseObserver = member->release;
        resource->monitorSelection = member->monitorSelection;
        if (count == 1 && resource->activeLeafInstance == member->completion.leafInstance)
            resource->scheduleLeafCount = 0;
    } else {
        resource->zeroWorkMarker = zeroWork;
        resource->startFrame = zeroFrame;
    }
    return true;
}

struct PreparedQueueContinuationTree {
    harken::Engine& engine;
    harken::EnginePlayableServiceRow& row;
    harken::EngineActionPlayScratch* scratch = nullptr;
    bool published = false;
    harken::PlayableRefV1 terminal{};
    harken::PlayableInstanceHandle standaloneContainer = 0;
    harken::PlayableInstanceHandle terminalInstance = 0;
    std::uint64_t terminalEpoch = 0;
    std::array<harken::PlayableInstanceHandle, harken::kMaxKnownScheduleLeaves> leaves{};
    std::array<std::uint64_t, harken::kMaxKnownScheduleLeaves> epochs{};
    harken::StableStoragePreparation relationBacking;

    // Further lookahead belongs to its program bank, not the immediate successor.
    bool OwnsMemberSlots() const noexcept {
        return row.parentService.Valid() && row.QueuePayload().queuePreparingFollowing == nullptr;
    }

    ~PreparedQueueContinuationTree() {
        if (scratch == nullptr) return;
        bool released = true;
        if (published) {
            released = scratch->playableTreeExecutor.ReleasePublishedOwnership();
        } else {
            released = scratch->storage.ownerLedger.Cancel(scratch->storage.generation);
            released = released && CancelPreparedMemberStorage(engine, scratch->queueFutureMemberBase,
                scratch->queueFutureMemberCount, scratch->queueFutureMemberSlots.Snapshot(),
                scratch->queueFuturePriorMemberReferences.Snapshot());
            released = released && scratch->playableTreeExecutor.RollbackCommitted(engine.playableInstances);
            released = released && ReleaseCancelledFrontierServices(engine, *scratch);
            if (OwnsMemberSlots()) {
                row.variableControlNestedQueueSuccessorInstance = 0;
                row.variableControlNestedQueueSuccessorEpoch = 0;
                row.variableControlNestedQueueSuccessorOrdinal = 0;
            }
        }
        if (!released || !ResetImmediateActionPlayScratch(engine, scratch)) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    }

    template <typename WorldView>
    bool Prepare(const harken::ContainerChildProgramViewV2& child,
                 harken::PlayableInstanceHandle parent, const WorldView& world) noexcept {
        if (OwnsMemberSlots() && row.variableControlNestedQueueSuccessorInstance != 0) return true;
        auto trees = engine.UseDeferredTrees(row.InvocationValid() ? row.Invocation().actionFiring : 0,
            row.InvocationValid() ? row.Invocation().deferredTreeOwner : 0);
        scratch = AcquireFrontierAttempt(engine);
        if (scratch == nullptr) return false;
        const auto kind = child.playable.kind == harken::PlayableKindV1::Sound ? harken::PlayableKind::Sound :
            child.playable.kind == harken::PlayableKindV1::Track ? harken::PlayableKind::Track :
            child.playable.kind == harken::PlayableKindV1::Segment ? harken::PlayableKind::Segment : harken::PlayableKind::Container;
        if (!scratch->playableTreeExecutor.PrepareInstance(engine.playableInstances, kind, parent)) return false;
        terminalInstance = scratch->playableTreeExecutor.PreparedInstanceHandle(0);
        terminalEpoch = scratch->playableTreeExecutor.PreparedInstanceEpoch(0);
        ObservePreparedContent(engine, scratch->playableTreeExecutor,
            terminalInstance, MonitorContentFor(world, child.playable));
        if (OwnsMemberSlots()) {
            row.variableControlNestedQueueSuccessorInstance = terminalInstance;
            row.variableControlNestedQueueSuccessorEpoch = terminalEpoch;
            row.variableControlNestedQueueSuccessorOrdinal = child.stableChildOrdinal;
        }
        scratch->queueFutureMemberBase = engine.playableStorage.MemberBase(row.partition.slot) +
            std::max(1u, row.scheduleLeafCount);
        terminal = child.playable;
        if (!row.parentService.Valid() && terminal.kind == harken::PlayableKindV1::Container)
            standaloneContainer = terminalInstance;
        return PrepareScheduledQueueChildPath(engine, *scratch, row, world, child.stableChildOrdinal,
            terminal, terminalInstance, terminalEpoch);
    }

    void Attach(PreparedTimelineStarts& starts) noexcept {
        if (scratch != nullptr) starts.AttachPreparedTree(*scratch, published);
    }

    bool Commit(PreparedTimelineStarts& starts) noexcept {
        const auto ticket = row.QueuePayload().queueTicket;
        if (standaloneContainer != 0 && (!starts.PrepareCommit(ticket, true) ||
            !ActivateScheduledQueueContainers(engine, standaloneContainer))) return false;
        return starts.Commit(ticket, true);
    }

    harken::EnginePlayableServiceRow& Resource() noexcept {
        return scratch != nullptr ? ScheduledQueueResource(engine, *scratch, row) : row;
    }

    bool BindPrograms(harken::EngineQueueProgramBank& bank, std::uint32_t count,
        std::uint64_t startFrame, bool zeroWork, std::uint64_t zeroFrame) noexcept {
        const auto relationUse = relationBacking.Use();
        if (!row.parentService.Valid() && scratch != nullptr && !scratch->frontierResourceService.Valid() &&
            count == 0 && zeroWork &&
            (terminal.kind == harken::PlayableKindV1::Track || terminal.kind == harken::PlayableKindV1::Segment))
            bank.logicalChild = terminalInstance;
        return scratch == nullptr || BindScheduledQueueChildPrograms(engine, *scratch, bank, 0, count,
            startFrame, zeroWork, zeroFrame);
    }

    template <typename WorldView>
    bool PrepareLeaves(const WorldView& world, const PreparedScheduleLeafStart* prepared,
                       std::uint32_t count) noexcept {
        if (scratch == nullptr) return true;
        if (count > leaves.size()) return false;
        if (!engine.PrepareMemberRelationWrite(count, &relationBacking)) return false;
        for (std::uint32_t index = 0; index < count; ++index) {
            if (terminal.kind == harken::PlayableKindV1::Sound) {
                if (count != 1) return false;
                leaves[index] = terminalInstance;
                epochs[index] = terminalEpoch;
                continue;
            }
            if (!scratch->playableTreeExecutor.PrepareInstance(engine.playableInstances,
                    harken::PlayableKind::Sound, terminalInstance)) return false;
            const auto slot = scratch->playableTreeExecutor.InstanceReservationCount() - 1u;
            leaves[index] = scratch->playableTreeExecutor.PreparedInstanceHandle(slot);
            ObservePreparedContent(engine, scratch->playableTreeExecutor, leaves[index],
                MonitorContentFor(world, prepared[index].leaf));
            epochs[index] = scratch->playableTreeExecutor.PreparedInstanceEpoch(slot);
        }
        return true;
    }

    bool PrepareMember() noexcept {
        if (scratch == nullptr || !OwnsMemberSlots()) return true;
        if (!relationBacking.Valid() && !engine.memberRelations.PreparedUseActive() &&
            !engine.PrepareMemberRelationBacking(1, &relationBacking)) return false;
        const auto index = scratch->queueFutureMemberCount;
        const auto logicalSlot = scratch->queueFutureMemberBase + index;
        if (index >= scratch->queueFutureMemberSlots.size() ||
            index + std::max(1u, row.scheduleLeafCount) >= engine.playableStorage.memberStride ||
            logicalSlot >= engine.PlayableMemberCount()) return false;
        scratch->queueFuturePriorMemberReferences[index] = engine.ReadPlayableMemberReference(logicalSlot);
        std::size_t slot = 0;
        const auto instance = leaves[index] != 0 ? leaves[index] : terminalInstance;
        const auto epoch = leaves[index] != 0 ? epochs[index] : terminalEpoch;
        if (!PreparePlayableMemberStorage(engine, Resource(), logicalSlot, instance, epoch, &slot)) return false;
        scratch->queueFutureMemberSlots[index] = slot;
        ++scratch->queueFutureMemberCount;
        engine.SetPlayableMemberOrdinal(logicalSlot, row.variableControlNestedQueueSuccessorOrdinal);
        return true;
    }

    bool BindMember(harken::EngineQueueProgramBank& bank, std::uint32_t programIndex,
                    const TimelineVoiceInstallResult& installed,
                    const harken::CapturedTimelineVoiceInstall& voice,
                    const harken::PlayableRefV1& leaf, std::uint64_t startFrame,
                    harken::OccurrenceToken occurrence) noexcept {
        if (scratch == nullptr || !OwnsMemberSlots()) {
            auto* member = engine.AcquireQueueProgramMember(bank, programIndex);
            if (member == nullptr) return false;
            CaptureQueueProgramMember(engine, *member, voice.Share(), leaf, installed, startFrame, occurrence);
            return true;
        }
        if (scratch->queueFutureMemberCount == 0) return false;
        const auto index = scratch->queueFutureMemberCount - 1u;
        const auto slot = scratch->queueFutureMemberSlots[index];
        const auto instance = leaves[index] != 0 ? leaves[index] : terminalInstance;
        const auto epoch = leaves[index] != 0 ? epochs[index] : terminalEpoch;
        auto* member = RetainQueueProgramMemberAt(engine, bank, programIndex, Resource(), slot);
        if (member == nullptr) return false;
        member->voice = voice.Share();
        engine.SetPlayableMemberCompletion(slot, {instance, epoch, installed.sourceTerminal});
        SetQueueProgramMemberFacts(*member, leaf, installed, startFrame, occurrence);
        return true;
    }
};

// Declare ahead of PreparedTimelineStarts. Its destructor returns the lane,
// voices (including their ledger mirrors), controls and bank before we unpin
// the private occurrences. The enclosing tree then restores member references.
struct PreparedQueueSuccessor {
    harken::Engine& engine;
    harken::EnginePlayableServiceRow& row;
    std::span<harken::KnownScheduleLeafV1> leaves{};
    bool pending = false;
    bool inlineConditional = false;
    bool programsWritten = false;

    PreparedQueueSuccessor(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
            std::span<harken::KnownScheduleLeafV1> leaves = {}) noexcept : engine(engine), row(row), leaves(leaves) {}
    PreparedQueueSuccessor(const PreparedQueueSuccessor&) = delete;
    PreparedQueueSuccessor& operator=(const PreparedQueueSuccessor&) = delete;

    bool Begin(bool needsDecision) noexcept {
        const auto& future = row.QueueFiling();
        if (row.queueContinuationPrepared || row.queueSuccessorDecision.Valid() ||
            future.queueConditional.Valid() || future.queueSuccessorOccurrence.generation != 0) return false;
        pending = !needsDecision || ReserveQueueDecision(engine, row, &row.queueSuccessorDecision,
            &row.QueuePayload().queueSuccessorTicket);
        return pending;
    }

    bool CancelDecision() noexcept {
        auto& decision = row.queueSuccessorDecision;
        if (!decision.Valid()) return true;
        if ((!engine.decisions.IsCancelled(decision) && !engine.decisions.Cancel(decision)) ||
            !engine.decisions.ReclaimCancelled(decision)) return false;
        decision = {};
        row.QueuePayload().queueSuccessorTicket = 0;
        return true;
    }

    // Composite and same-program handoffs use the queue's inline conditional.
    // Single-voice banks own their original conditional through the lane.
    bool PrepareInlineConditional(const harken::ConditionalQueuePrepareRequest& request) noexcept {
        harken::PreparedQueueConditionalV1 prepared;
        if (!engine.queueInstances.PrepareConditional(row.queueInstance, request, &prepared)) return false;
        inlineConditional = engine.queueInstances.CommitPreparedConditional(&prepared, &row.QueueFiling().queueConditional);
        if (!inlineConditional && prepared.Valid() && !engine.queueInstances.CancelPreparedConditional(&prepared))
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return inlineConditional;
    }

    bool Commit(PreparedTimelineStarts& starts, PreparedQueueContinuationTree* tree = nullptr) noexcept {
        const bool committed = tree ? tree->Commit(starts) : starts.Commit(row.QueuePayload().queueTicket);
        // A fault beyond the first visible command cannot return authority to preparation.
        if (!committed && !starts.Published()) return false;
        row.QueueFiling().queueSuccessorProgramBank = starts.QueueBank();
        row.queueContinuationPrepared = true;
        ++row.pendingFutureCount;
        pending = false;
        return true;
    }

    ~PreparedQueueSuccessor() {
        if (!pending) return;
        auto& future = row.QueueFiling();
        auto& payload = row.QueuePayload();
        if (inlineConditional && !engine.queueInstances.RetireConditionalForAbort(
                row.queueInstance, future.queueConditional, future.queueDecision))
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        future.queueConditional = {};
        if (future.queueTransition.Valid() && !engine.transitionInstances.CancelBeforePublication(future.queueTransition))
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        future.queueTransition = {};
        future.queueTransitionEndFrame = 0;
        future.queueTransitionGroupArms.Clear();
        future.queueTransitionGroupArmCount = 0;
        payload.queueSourceArm = {};
        future.queueSourceControlArmCount = 0;
        row.ClearQueueSourcePrograms();
        payload.queuePreparedPages = {};

        if (future.queueSuccessorCompositeOwner.Valid() &&
            !engine.compositeCompletionOwners.RollbackBeforePublication(
                future.queueSuccessorCompositeOwner, engine.timelineOccurrences))
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        if (payload.queueSuccessorOwner.kind != harken::CompletionOwnerKind::None &&
            !engine.timelineOccurrences.RollbackCompletionOwnerPinExact(
                future.queueSuccessorOccurrence, payload.queueSuccessorOwner))
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        future.queueSuccessorCompositeOwner = {};
        future.queueSuccessorCompletion = {};
        payload.queueSuccessorOwner = {};
        for (auto& leaf : leaves) {
            if (leaf.occurrence.generation == 0) break;
            if (!TryReleaseOccurrenceAfterFence(engine, leaf.occurrence, 0))
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        }
        if (!TryReleaseOccurrenceAfterFence(engine, future.queueSuccessorOccurrence, 0))
            payload.queueAbortedSuccessorOccurrence = std::exchange(future.queueSuccessorOccurrence, {});
        if (!CancelDecision()) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);

        future.queueSuccessorArm = {};
        future.queueMonitorSelection = {};
        future.queueSuccessorScheduleLeafCount = 0;
        future.queueSuccessorScheduleBase = 0;
        future.queueSuccessorPrograms = {};
        future.queueSuccessorSignalOnlyNoOverlap = false;
        payload.queueSuccessorRenderHandle = 0;
        payload.queueSuccessorTailFrames = 0;
        row.QueueSuccessorLeaf() = {};
        // Only the inactive plane may refer to the cancelled bank.
        if (programsWritten) {
            if (future.queueSuccessorProgramPlane == 0) {
                row.schedule = {};
                row.runtimeProgram = {};
            } else {
                future.queueSuccessorSchedule = {};
                row.QueueRuntimeViews().queueSuccessorRuntimeProgram = {};
            }
        }
    }
};

static QueueContinuationPrepareStatus DeferQueueCommandBatch(
    harken::EnginePlayableServiceRow& row, const harken::TransitionRuleViewV1* transitionRule) noexcept {
    // A transition may owe a source exit at a fixed frame. Ordinary queues
    // can retry the whole unpublished successor after the next command drain.
    if (transitionRule != nullptr) return QueueContinuationPrepareStatus::Failed;
    row.queueDeferredNeedsFullPreparation = true;
    return QueueContinuationPrepareStatus::Deferred;
}

QueueContinuationPrepareStatus PrepareCompositeQueueContinuation(
    harken::Engine& engine, const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    harken::EnginePlayableServiceRow& row,
    const harken::EffectiveQueueState& current,
    const harken::EffectiveQueueState& next,
    bool successorHasContinuation,
    const harken::ContainerChildProgramViewV2& selectedChild,
    const MaterializedScheduleSet& materialized,
    const harken::TransitionRuleViewV1* transitionRule,
    PreparedQueueContinuationTree& preparedTree, std::uint64_t completionFrame,
    harken::RetiredQueueSourceProof retiredSource,
    const harken::MonitorControlCause& selectionCause) noexcept {
    const bool pureLogical = materialized.leafCount == 0 &&
        materialized.hasZeroWorkCompletion;
    if ((materialized.leafCount == 0 && !pureLogical) ||
        materialized.leafCount > engine.config.maxKnownScheduleLeaves) {
        return QueueContinuationPrepareStatus::Failed;
    }
    std::uint64_t successorZeroWorkCompletionFrame = 0;
    if (!ResolveZeroWorkCompletionFrame(
            materialized, completionFrame,
            &successorZeroWorkCompletionFrame)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    const PlayableStorageBases bases = StorageBasesForRow(engine, row);
    const std::size_t base = bases.endpoint;
    if (base > UINT32_MAX ||
        base + materialized.leafCount >
            engine.PlayableEndpointCount()) {
        return QueueContinuationPrepareStatus::Failed;
    }
    auto preparedStorage = AllocatePreparedScheduleLeaves(engine);
    if (!preparedStorage) return QueueContinuationPrepareStatus::Failed;
    auto& prepared = *preparedStorage;
    const bool sourceAlreadyRetired = retiredSource.sourceArm.Valid();
    const bool packQueue = !row.queueWorldUsesCurrentAuthority && row.Invocation().packLease.leaseToken != 0;
    auto prefixCount = row.parentService.Valid() ? row.selectionCount : 1u;
    if (preparedTree.scratch != nullptr && preparedTree.scratch->frontierResourceService.Valid()) {
        const auto owner = std::find(row.containerInstances.begin(),
            row.containerInstances.begin() + row.containerInstanceCount, row.ownerInstance);
        if (owner == row.containerInstances.begin() + row.containerInstanceCount) return QueueContinuationPrepareStatus::Failed;
        prefixCount = static_cast<std::uint32_t>(owner - row.containerInstances.begin()) + 1u;
    }
    for (std::uint32_t index = 0; index < materialized.leafCount; ++index) {
        MaterializedScheduleLeaf rooted = materialized.leaves[index];
        if (prefixCount == 0 || rooted.selectionCount + prefixCount >
            rooted.selectedOrdinals.size()) {
            return QueueContinuationPrepareStatus::Failed;
        }
        std::move_backward(
            rooted.selectedOrdinals.begin(),
            rooted.selectedOrdinals.begin() + rooted.selectionCount,
            rooted.selectedOrdinals.begin() + rooted.selectionCount + prefixCount);
        std::move_backward(
            rooted.pathTrackIds.begin(),
            rooted.pathTrackIds.begin() + rooted.selectionCount,
            rooted.pathTrackIds.begin() + rooted.selectionCount + prefixCount);
        for (std::uint32_t prefix = 0; prefix < prefixCount; ++prefix) {
            rooted.pathTrackIds[prefix] = {};
            rooted.selectedOrdinals[prefix] = row.selectionPath[prefix].childOrdinal;
        }
        rooted.selectedOrdinals[prefixCount - 1u] = next.currentChildOrdinal;
        rooted.selectionCount += prefixCount;

        const harken::PlayableStartStatus status =
            packQueue
                ? BuildScheduleLeafStart(
                      engine, row.Invocation().packPlaybackView, row.root, rooted,
                      row.Invocation().packLease, &prepared[index], true)
                : BuildScheduleLeafStart(
                      engine, world, row.root, rooted, &prepared[index], true);
        if (status == harken::PlayableStartStatus::Backpressure) return QueueContinuationPrepareStatus::Deferred;
        if (status != harken::PlayableStartStatus::Accepted) return QueueContinuationPrepareStatus::Failed;
        prepared[index].voice.target.programSemanticFingerprint =
            program.programSemanticFingerprint;
        prepared[index].voice.target.subjectId =
            prepared[index].leaf.stableId;
        prepared[index].voice.target.occurrenceOrdinal =
            prepared[index].occurrenceOrdinal;
    }
    const std::uint8_t successorProgramPlane =
        row.QueuePayload().queueCurrentProgramPlane == 0 ? 1 : 0;
    const auto* inheritedFade = transitionRule == nullptr
        ? FindInheritedScheduleTargetFade(engine, row) : nullptr;
    const bool targetFadeActive = !pureLogical && (inheritedFade != nullptr ||
        (transitionRule != nullptr && transitionRule->targetFade.active != 0));
    const std::uint32_t targetFadeFrames = targetFadeActive && transitionRule != nullptr
        ? transitionRule->targetFade.durationFrames : 0;
    const bool sourceFadeActive = transitionRule != nullptr &&
        transitionRule->sourceFade.active != 0;
    const std::uint32_t sourceFadeFrames = sourceFadeActive
        ? transitionRule->sourceFade.durationFrames : 0;
    const bool naturalEnd = transitionRule != nullptr &&
        transitionRule->sourceExit ==
            harken::TransitionSourceExitV1::NaturalEnd;
    const bool sourceFadeRequired =
        naturalEnd && sourceFadeFrames != 0;
    if (!pureLogical && prepared[0].startOffsetFrames > UINT64_MAX - completionFrame) {
        return QueueContinuationPrepareStatus::Failed;
    }
    const std::uint64_t successorStartFrame = pureLogical
        ? completionFrame
        : completionFrame + prepared[0].startOffsetFrames;
    harken::CurveLUT sourceFadeCurve{};
    harken::CurveLUT targetFadeCurve{};
    if (transitionRule != nullptr &&
        ((sourceFadeActive &&
          !BakeTransitionFadeCurve(
              program, transitionRule->sourceFade,
              &sourceFadeCurve)) ||
         (targetFadeActive &&
          !BakeTransitionFadeCurve(
              program, transitionRule->targetFade,
              &targetFadeCurve)))) {
        return QueueContinuationPrepareStatus::Failed;
    }
    if ((naturalEnd &&
         (completionFrame < row.startFrame ||
          sourceFadeFrames >
              completionFrame - row.startFrame)) ||
        (!naturalEnd &&
         sourceFadeFrames > UINT64_MAX - completionFrame)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    const std::uint64_t sourcePhaseFrame = sourceAlreadyRetired ? completionFrame : naturalEnd
        ? completionFrame - sourceFadeFrames
        : completionFrame;
    QueueTransitionSourceSet sourceSet{};
    if (!sourceAlreadyRetired && transitionRule != nullptr &&
        !ResolveQueueTransitionSources(
            engine, row, naturalEnd, sourceFadeRequired,
            sourcePhaseFrame, &sourceSet)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    const std::uint32_t sourceControlCount = sourceSet.count;
    const bool sourceControlRequired = sourceControlCount != 0;
    const std::uint64_t sourceStopFrame = sourceAlreadyRetired ? completionFrame : naturalEnd
        ? completionFrame
        : completionFrame + sourceFadeFrames;
    const bool naturalEndPrelude = naturalEnd &&
        sourceControlRequired && sourcePhaseFrame < completionFrame;
    const bool delayedTargetLock = transitionRule != nullptr &&
        !sourceControlRequired &&
        successorStartFrame > completionFrame;
    std::uint64_t firstRequiredFrame = completionFrame;
    std::uint64_t lastRequiredFrame = completionFrame;
    if (sourceControlRequired) {
        if (sourceFadeActive) firstRequiredFrame = std::min(firstRequiredFrame, sourcePhaseFrame);
        if (!naturalEnd) lastRequiredFrame = std::max(lastRequiredFrame, sourceStopFrame);
    }
    // The Queue lane retains absolute Starts. Only decision slices and
    // source controls have to fit in the current publication window.
    if (delayedTargetLock) lastRequiredFrame = std::max(lastRequiredFrame, successorStartFrame);
    std::uint64_t transitionEndFrame = sourceStopFrame;
    for (std::uint32_t index = 0; index < materialized.leafCount; ++index) {
        if (prepared[index].startOffsetFrames > UINT64_MAX - completionFrame) {
            return QueueContinuationPrepareStatus::Failed;
        }
        const auto startFrame = completionFrame + prepared[index].startOffsetFrames;
        if (targetFadeFrames > UINT64_MAX - startFrame) {
            return QueueContinuationPrepareStatus::Failed;
        }
        if (targetFadeActive) {
            transitionEndFrame = std::max(
                transitionEndFrame, inheritedFade != nullptr ? inheritedFade->envelopeEndFrame : startFrame + targetFadeFrames);
        }
    }
    if (firstRequiredFrame < engine.timelinePool.WindowStartFrame()) {
        return QueueContinuationPrepareStatus::Failed;
    }
    if (lastRequiredFrame >= engine.timelinePool.WindowEndFrame()) {
        // A live source keeps its fixed completion frame while the window advances.
        // Defer before reserving or publishing any part of the composite successor.
        return !sourceAlreadyRetired && row.queueDeferredNeedsFullPreparation
            ? QueueContinuationPrepareStatus::Deferred
            : QueueContinuationPrepareStatus::Failed;
    }
    std::uint32_t targetCommandCount = 0;
    for (std::uint32_t index = 0; index < materialized.leafCount; ++index) {
        std::uint32_t demand = 0;
        if (TimelineVoiceStartCommandBudget(prepared[index].voice, &demand) != VN_OK) return QueueContinuationPrepareStatus::Failed;
        if (demand > UINT32_MAX - targetCommandCount) return QueueContinuationPrepareStatus::Failed;
        targetCommandCount += demand;
    }
    if (sourceControlCount > UINT32_MAX - targetCommandCount) return QueueContinuationPrepareStatus::Failed;
    const std::uint32_t combinedCommandCount =
        targetCommandCount + sourceControlCount;
    if (row.queueDeferredNeedsFullPreparation && firstRequiredFrame > QueueEarliestContinuationFrame(engine) &&
        (materialized.leafCount > AvailableUnclaimedRenders(engine) ||
         materialized.leafCount > engine.ledger.AvailableEntryCount())) return QueueContinuationPrepareStatus::Deferred;
    const harken::PlayableStartStatus schedulePreflight =
        materialized.leafCount == 0
            ? harken::PlayableStartStatus::Accepted
            : PreflightScheduleLeafStarts(
                  engine, prepared.data(), materialized.leafCount,
                  completionFrame, 0, true);
    const bool atomicBatchFits =
        AtomicBatchFitsCapacities(engine, combinedCommandCount);
    if (atomicBatchFits && !AdmitCommandBatch(engine, combinedCommandCount))
        return DeferQueueCommandBatch(row, transitionRule);
    if (schedulePreflight != harken::PlayableStartStatus::Accepted ||
        !engine.armGroups.PrepareAvailable(1u) ||
        sourceControlCount + materialized.leafCount >
            engine.config.maxArmsPerGroup ||
        !engine.timelineArms.PrepareAvailable(sourceControlCount + materialized.leafCount) ||
        !atomicBatchFits ||
        (transitionRule != nullptr &&
          !engine.transitionInstances.PrepareAvailable(1))) {
        return QueueContinuationPrepareStatus::Failed;
    }
    std::array<harken::KnownScheduleLeafV1, 64> knownLeaves{};
    PreparedQueueSuccessor successor{engine, row, knownLeaves};
    PreparedTimelineStarts starts(engine);
    preparedTree.Attach(starts);
    if (!(packQueue ? preparedTree.PrepareLeaves(row.Invocation().packPlaybackView, prepared.data(), materialized.leafCount)
                    : preparedTree.PrepareLeaves(world, prepared.data(), materialized.leafCount))) return QueueContinuationPrepareStatus::Failed;
    if (!starts.ReserveQueuePrograms(row, {sourceControlCount + materialized.leafCount,
            sourceControlCount * (static_cast<std::uint32_t>(sourceFadeActive) + !naturalEnd) +
                materialized.leafCount * (1u + static_cast<std::uint32_t>(targetFadeActive))})) return QueueContinuationPrepareStatus::Failed;
    if (!successor.Begin(successorHasContinuation)) return QueueContinuationPrepareStatus::Failed;
    harken::OccurrenceKey successorKey{};
    successorKey.arrangingInstance = row.rootInstance;
    successorKey.clipId = selectedChild.playable.stableId;
    successorKey.occurrenceOrdinal = next.currentChildOrdinal;
    if (!engine.timelineOccurrences.Acquire(
            successorKey, &row.QueueFiling().queueSuccessorOccurrence)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    row.QueueFiling().queueSuccessorScheduleBase = static_cast<std::uint32_t>(base);
    row.QueueFiling().queueSuccessorScheduleLeafCount = 0;
    auto& successorPayloadStorage = starts.QueueBank()->payloads;
    auto& successorEventStorage = starts.QueueBank()->events;
    auto& successorRuntimeStorage = starts.QueueBank()->runtimes;
    auto& successorScheduleStorage = starts.QueueBank()->schedules;
    constexpr std::size_t successorEventBase = 0;
    for (std::uint32_t index = 0; index < materialized.leafCount; ++index) {
        const std::uint64_t startFrame =
            completionFrame + prepared[index].startOffsetFrames;
        harken::OccurrenceToken* progressOccurrence = nullptr;
        harken::PlayableProgramKey programKey{};
        if (successorHasContinuation) {
            harken::OccurrenceKey leafKey{};
            leafKey.arrangingInstance = row.rootInstance;
            leafKey.clipId = prepared[index].leaf.stableId;
            leafKey.occurrenceOrdinal = prepared[index].occurrenceOrdinal;
            if (!engine.timelineOccurrences.Acquire(
                    leafKey, &knownLeaves[index].occurrence)) {
                return QueueContinuationPrepareStatus::Failed;
            }
            progressOccurrence = &knownLeaves[index].occurrence;
            programKey.kind = harken::PlayableKindV1::Sound;
            programKey.stableId = prepared[index].leaf.stableId;
            programKey.world = world.generation;
            programKey.runtimeSemanticFingerprint =
                prepared[index].leaf.
                    expectedProgramSemanticFingerprint;
        }
        harken::CapturedTimelineVoiceInstall captured;
        if (CaptureTimelineVoiceInstall(prepared[index].voice, &captured) !=
                harken::PlayableStartStatus::Accepted) {
            return QueueContinuationPrepareStatus::Failed;
        }
        if (!preparedTree.PrepareMember()) {
            return QueueContinuationPrepareStatus::Failed;
        }
        const TimelineVoiceInstallResult installed =
            InstallTimelineVoiceStart(
                engine, captured.Input(),
                preparedTree.leaves[index] != 0 ? preparedTree.leaves[index] : row.rootInstance,
                startFrame, row.parentService.Valid() ? row.ownerInstance : row.rootInstance,
                row.rootInstance, progressOccurrence,
                successorHasContinuation ? &programKey : nullptr,
                harken::ParentAudioGroupRef{row.QueueFiling().queueDecision},
                sourceControlCount + index, nullptr, starts.At(index), nullptr,
                &preparedTree.Resource(), &preparedTree.Resource(), row.queueTimingPending,
                false, false, false, nullptr, {}, false, 0, &selectionCause);
        if (installed.status != VN_OK ||
            (successorHasContinuation &&
             installed.completionPredictability !=
                 harken::CompletionPredictability::KnownFinite)) {
            return QueueContinuationPrepareStatus::Failed;
        }
        if (!preparedTree.BindMember(*starts.QueueBank(), index, installed, captured,
                prepared[index].leaf, startFrame, successorHasContinuation
                    ? knownLeaves[index].occurrence : row.QueueFiling().queueSuccessorOccurrence)) {
            return QueueContinuationPrepareStatus::Failed;
        }
        const std::size_t eventBase = targetFadeActive
            ? static_cast<std::size_t>(2u * index)
            : static_cast<std::size_t>(index);
        harken::TimelineEventPayload& payload =
            successorPayloadStorage[successorEventBase + eventBase];
        payload = {};
        payload.kind = harken::TimelineEventKind::Start;
        payload.target = prepared[index].voice.target;
        harken::EventTemplate& event =
            successorEventStorage[successorEventBase + eventBase];
        event = {};
        event.frameOffsetFromEntry = static_cast<std::int64_t>(
            startFrame - (completionFrame +
                          prepared[0].startOffsetFrames));
        event.logicCommitSequence = row.QueuePayload().queueTicket;
        event.eventIndex = static_cast<std::uint32_t>(eventBase);
        event.transactionOrdinal = index;
        event.subeventPhase = 20;
        event.payload = 0;
        event.armToken = installed.armToken;
        std::uint32_t leafEventCount = 1;
        if (targetFadeActive) {
            harken::TimelineEventPayload& fade =
                successorPayloadStorage[
                    successorEventBase + eventBase + 1u];
            fade = inheritedFade != nullptr ? *inheritedFade : harken::TimelineEventPayload{};
            fade.kind = harken::TimelineEventKind::Envelope;
            fade.envelopeDirection =
                harken::TimelineEnvelopeDirection::FadeIn;
            fade.envelopeIndex = 0;
            fade.target = prepared[index].voice.target;
            fade.envelopeStartFrame = inheritedFade != nullptr ? inheritedFade->envelopeStartFrame : startFrame;
            fade.envelopeEndFrame = inheritedFade != nullptr ? inheritedFade->envelopeEndFrame : startFrame + targetFadeFrames;
            fade.envelopeCurve = inheritedFade != nullptr ? inheritedFade->envelopeCurve : &targetFadeCurve;
            harken::EventTemplate& fadeEvent =
                successorEventStorage[
                    successorEventBase + eventBase + 1u];
            fadeEvent = {};
            fadeEvent.frameOffsetFromEntry =
                event.frameOffsetFromEntry;
            fadeEvent.logicCommitSequence = row.QueuePayload().queueTicket;
            fadeEvent.eventIndex =
                static_cast<std::uint32_t>(eventBase + 1u);
            fadeEvent.transactionOrdinal = index;
            fadeEvent.subeventPhase = 30;
            fadeEvent.payload = 1;
            fadeEvent.armToken = installed.armToken;
            leafEventCount = 2;
        }
        harken::TimelineProgramView& runtime =
            successorRuntimeStorage[index];
        runtime = {};
        runtime.generation = preparedTree.leaves[index] != 0 ? preparedTree.leaves[index] : row.rootInstance;
        runtime.payloads = successorPayloadStorage.data() + successorEventBase + eventBase;
        runtime.payloadCount = leafEventCount;
        harken::ProgramView& schedule = successorScheduleStorage[index];
        schedule = {};
        schedule.ownerInstance = row.rootInstance;
        schedule.ownerInstanceScheduleEpoch =
            engine.playableInstances.Classify(row.rootInstance).scheduleEpoch;
        schedule.transactionId = row.QueuePayload().queueTicket;
        schedule.entryAnchorFrame = successorStartFrame;
        schedule.events = successorEventStorage.data() + successorEventBase + eventBase;
        schedule.eventCount = leafEventCount;
        schedule.runtimeProgram = {runtime.generation, &runtime};
        schedule.armToken = installed.armToken;
        if (successorHasContinuation) {
            harken::KnownScheduleLeafV1& known = knownLeaves[index];
            known.stableLeafOrdinal =
                materialized.leaves[index].stableLeafOrdinal;
            known.authoredOffset.domain =
                harken::AuthoredTimeDomainV1::SourceFrames;
            known.authoredOffset.numerator = static_cast<std::int64_t>(
                prepared[index].startOffsetFrames);
            known.authoredOffset.denominator = 1;
            known.renderGeneration = static_cast<std::uint32_t>(
                installed.renderHandle >> 32);
            known.absoluteLeafStartFrame = startFrame;
            known.predicate = installed.completionPredicate;
        }
        row.QueueFiling().queueSuccessorScheduleLeafCount = index + 1u;
    }
    if (successorHasContinuation && materialized.leafCount != 0) {
        harken::CompositeCompletionOwnerToken composite{};
        if (engine.compositeCompletionOwners.Acquire(
                row.QueueFiling().queueSuccessorOccurrence, 1, knownLeaves.data(),
                materialized.leafCount, engine.timelineOccurrences,
                &composite) !=
            harken::CompositeCompletionAcquireStatus::Ok) {
            return QueueContinuationPrepareStatus::Failed;
        }
        row.QueueFiling().queueSuccessorCompositeOwner = composite;
        for (std::uint32_t index = 0; index < materialized.leafCount;
             ++index) {
            harken::KnownScheduleLeafV1 bound{};

            if (!engine.compositeCompletionOwners.CaptureLeaf(
                    composite, index, &bound) ||
                !engine.ledger.BindCompletionMutation(
                    starts.At(index)->ledgerSlot,
                    {bound.occurrence, bound.predicate.owner})) {
                return QueueContinuationPrepareStatus::Failed;
            }
            if (auto* member = engine.FindQueueProgramMember(starts.QueueBank(), index))
                member->nativeCompletion = bound.predicate;
        }
    }
    if (materialized.leafCount != 0) {
        const auto& member = *engine.FindQueueProgramMember(starts.QueueBank(), 0);
        row.QueueSuccessorLeaf() = member.leaf;
        row.QueueFiling().queueSuccessorArm = member.arm;
        row.QueueFiling().queueMonitorSelection = member.monitorSelection;
        row.QueuePayload().queueSuccessorRenderHandle = member.render;
        row.QueuePayload().queueSuccessorTailFrames = member.postSourceTailFrames;
    } else {
        row.QueueSuccessorLeaf() = {};
        row.QueueFiling().queueSuccessorArm = {};
        row.QueuePayload().queueSuccessorRenderHandle = 0;
        row.QueuePayload().queueSuccessorTailFrames = 0;
    }
    row.QueuePayload().queueSourceArm = {};
    row.QueueFiling().queueSourceControlArmCount = 0;
    row.ClearQueueSourcePrograms();
    row.QueueFiling().queueTransitionGroupArms.Clear();
    row.QueueFiling().queueTransitionGroupArmCount = 0;
    if (transitionRule != nullptr) {
        const std::uint64_t audibleFrame = sourceControlRequired
            ? sourcePhaseFrame : successorStartFrame;
        if (!engine.transitionInstances.Acquire(
                {audibleFrame,
                 audibleFrame / engine.config.blockFrames,
                 engine.CaptureMonitorOwner(row.ownerInstance)},
                &row.QueueFiling().queueTransition) ||
            !engine.decisions.AttachTransitionGateBeforeCommit(
                row.QueueFiling().queueDecision, row.QueueFiling().queueTransition,
                (naturalEndPrelude || delayedTargetLock) ? 2u : 1u)) {
            return QueueContinuationPrepareStatus::Failed;
        }
        if (sourceControlRequired) {
            const std::uint64_t armDeadline =
                (sourcePhaseFrame / engine.config.blockFrames) *
                engine.config.blockFrames;
            for (std::uint32_t index = 0;
                 index < sourceControlCount; ++index) {
                const VnVoiceHandle handle =
                    sourceSet.renderHandles[index];
                if (!starts.PrepareControlArm(
                        static_cast<std::uint32_t>(handle),
                        static_cast<std::uint32_t>(handle >> 32),
                        sourcePhaseFrame, armDeadline,
                        row.rootInstance, sourceSet.targets[index],
                        harken::ParentAudioGroupRef{row.QueueFiling().queueDecision},
                        static_cast<std::uint16_t>(index),
                        &row.QueueFiling().queueTransitionGroupArms[index])) {
                    return QueueContinuationPrepareStatus::Failed;
                }
                row.QueueFiling().queueSourceControlArmCount = index + 1u;
            }
            row.QueuePayload().queueSourceArm = row.QueueFiling().queueTransitionGroupArms[0];
        }
    }
    for (std::uint32_t index = 0;
         index < materialized.leafCount; ++index) {
        row.QueueFiling().queueTransitionGroupArms[sourceControlCount + index] =
            engine.FindQueueProgramMember(starts.QueueBank(), index)->arm;
    }
    row.QueueFiling().queueTransitionGroupArmCount =
        sourceControlCount + materialized.leafCount;
    if (!starts.PrepareArmGroup(
            row.QueueFiling().queueDecision, row.QueueFiling().queueTransitionGroupArms.data(),
            static_cast<std::uint16_t>(
                row.QueueFiling().queueTransitionGroupArmCount),
            &row.QueueFiling().queueArmGroup)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    successor.programsWritten = true;
    row.QueueFiling().queueSuccessorProgramPlane = successorProgramPlane;
    harken::TimelineProgramView& successorRuntime =
        row.QueueFiling().queueSuccessorProgramPlane == 0
            ? row.runtimeProgram
            : row.QueueRuntimeViews().queueSuccessorRuntimeProgram;
    harken::ProgramView& successorSchedule =
        row.QueueFiling().queueSuccessorProgramPlane == 0
            ? row.schedule
            : row.QueueFiling().queueSuccessorSchedule;
    successorRuntime = {};
    successorRuntime.generation = row.rootInstance;
    successorRuntime.payloads =
        successorPayloadStorage.data() + successorEventBase;
    const std::uint32_t successorEventCount = targetFadeActive
        ? 2u * materialized.leafCount : materialized.leafCount;
    successorRuntime.payloadCount = successorEventCount;
    const harken::PlayableInstanceView instance =
        engine.playableInstances.Classify(row.rootInstance);
    successorSchedule = {};
    successorSchedule.ownerInstance = row.rootInstance;
    successorSchedule.ownerInstanceScheduleEpoch =
        instance.scheduleEpoch;
    successorSchedule.transactionId = row.QueuePayload().queueTicket;
    successorSchedule.entryAnchorFrame = successorStartFrame;
    successorSchedule.events =
        successorEventStorage.data() + successorEventBase;
    successorSchedule.eventCount = successorEventCount;
    successorSchedule.runtimeProgram = {
        row.rootInstance, &successorRuntime};
    if (sourceControlRequired) {
        if (!PrepareQueueSourcePrograms(row, *starts.QueueBank(), materialized.leafCount,
                successorEventCount, sourceControlCount,
                sourceControlCount * (static_cast<std::uint32_t>(sourceFadeActive) + !naturalEnd))) {
            return QueueContinuationPrepareStatus::Failed;
        }
        std::uint32_t sourceEventCount = 0;
        for (std::uint32_t sourceIndex = 0;
             sourceIndex < sourceControlCount; ++sourceIndex) {
            const std::uint32_t sourceEventBase = sourceEventCount;
            const harken::TimelineArmToken arm =
                row.QueueFiling().queueTransitionGroupArms[sourceIndex];
            const harken::TimelineSemanticTarget& target =
                sourceSet.targets[sourceIndex];
            if (sourceFadeActive) {
                const std::uint32_t fadeIndex = sourceEventCount++;
                auto& fade = row.QueueRuntimeViews().queueSourcePayloads[fadeIndex];
                fade.kind = harken::TimelineEventKind::Envelope;
                fade.envelopeDirection =
                    harken::TimelineEnvelopeDirection::FadeOut;
                fade.reserved = harken::kTimelineEventTransientControlArm;
                fade.envelopeIndex = 1;
                fade.target = target;
                fade.envelopeStartFrame = sourcePhaseFrame;
                fade.envelopeEndFrame = sourceStopFrame;
                fade.envelopeCurve =
                    &sourceFadeCurve;
                fade.authoredFadeOutCandidate = true;
                auto& event = row.QueueRuntimeViews().queueSourceEvents[fadeIndex];
                event.logicCommitSequence = row.QueuePayload().queueTicket;
                event.eventIndex = fadeIndex;
                event.transactionOrdinal = sourceIndex;
                event.payload = fadeIndex - sourceEventBase;
                event.subeventPhase = 30;
                event.authoredFadeOutCandidate = true;
                event.armToken = arm;
            }
            if (!naturalEnd) {
                const std::uint32_t stopIndex = sourceEventCount++;
                auto& stop = row.QueueRuntimeViews().queueSourcePayloads[stopIndex];
                stop.kind = harken::TimelineEventKind::Stop;
                stop.controlCause = selectionCause;
                stop.reserved = harken::kTimelineEventTransientControlArm;
                stop.target = target;
                stop.envelopeEndFrame = sourceStopFrame;
                stop.authoredFadeOutCandidate = sourceFadeActive;
                auto& stopEvent = row.QueueRuntimeViews().queueSourceEvents[stopIndex];
                stopEvent.frameOffsetFromEntry =
                    sourceStopFrame - sourcePhaseFrame;
                stopEvent.logicCommitSequence = row.QueuePayload().queueTicket;
                stopEvent.eventIndex = stopIndex;
                stopEvent.transactionOrdinal = sourceIndex;
                stopEvent.subeventPhase = 50;
                stopEvent.payload = stopIndex - sourceEventBase;
                stopEvent.authoredFadeOutCandidate = sourceFadeActive;
                stopEvent.armToken = arm;
            }
            harken::TimelineProgramView& runtime =
                row.QueueRuntimeViews().queueSourceRuntimePrograms[sourceIndex];
            runtime.generation = row.rootInstance;
            runtime.payloads =
                row.QueueRuntimeViews().queueSourcePayloads.data() + sourceEventBase;
            runtime.payloadCount = sourceEventCount - sourceEventBase;
            harken::ProgramView& schedule =
                row.QueueRuntimeViews().queueSourceSchedules[sourceIndex];
            schedule.ownerInstance = row.rootInstance;
            schedule.ownerInstanceScheduleEpoch = instance.scheduleEpoch;
            schedule.transactionId = row.QueuePayload().queueTicket;
            schedule.entryAnchorFrame = sourcePhaseFrame;
            schedule.events =
                row.QueueRuntimeViews().queueSourceEvents.data() + sourceEventBase;
            schedule.eventCount = sourceEventCount - sourceEventBase;
            schedule.runtimeProgram = {row.rootInstance, &runtime};
            schedule.armToken = arm;
        }
        row.QueueRuntimeViews().queueSourceRuntimeProgram = {};
        row.QueueRuntimeViews().queueSourceRuntimeProgram.generation = row.rootInstance;
        row.QueueRuntimeViews().queueSourceRuntimeProgram.payloads =
            row.QueueRuntimeViews().queueSourcePayloads.data();
        row.QueueRuntimeViews().queueSourceRuntimeProgram.payloadCount = sourceEventCount;
        row.QueueFiling().queueSourceSchedule = {};
        row.QueueFiling().queueSourceSchedule.ownerInstance = row.rootInstance;
        row.QueueFiling().queueSourceSchedule.ownerInstanceScheduleEpoch =
            instance.scheduleEpoch;
        row.QueueFiling().queueSourceSchedule.transactionId = row.QueuePayload().queueTicket;
        row.QueueFiling().queueSourceSchedule.entryAnchorFrame = sourcePhaseFrame;
        row.QueueFiling().queueSourceSchedule.events = row.QueueRuntimeViews().queueSourceEvents.data();
        row.QueueFiling().queueSourceSchedule.eventCount = sourceEventCount;
        row.QueueFiling().queueSourceSchedule.runtimeProgram = {
            row.rootInstance, &row.QueueRuntimeViews().queueSourceRuntimeProgram};
        row.QueueFiling().queueSourceSchedule.armToken = row.QueuePayload().queueSourceArm;
    }
    for (std::uint32_t index = 0; index < materialized.leafCount; ++index) {
        if (!starts.PrepareQueueProgram(successorScheduleStorage[index])) {
            return QueueContinuationPrepareStatus::Failed;
        }
    }
    for (std::uint32_t index = 0; index < sourceControlCount; ++index) {
        if (!starts.PrepareQueueProgram(row.QueueRuntimeViews().queueSourceSchedules[index])) {
            return QueueContinuationPrepareStatus::Failed;
        }
    }
    if ((materialized.leafCount != 0 &&
         !FreezeQueueAggregate(*starts.QueueBank(), successorSchedule, 0,
                               materialized.leafCount)) ||
        (sourceControlCount != 0 && !FreezeQueueAggregate(*starts.QueueBank(),
            row.QueueFiling().queueSourceSchedule, materialized.leafCount, sourceControlCount)) ||
        !BindQueueSuccessorPrograms(row.QueueFiling(), *starts.QueueBank(), 0, materialized.leafCount)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    starts.QueueBank()->transition = row.QueueFiling().queueTransition;
    if (sourceControlCount != 0) {
        std::array<harken::CommandRecord,
                   harken::kMaxKnownScheduleLeaves> commands{};
        for (std::uint32_t index = 0;
             index < sourceControlCount; ++index) {
            harken::CommandRecord& command = commands[index];
            const harken::TimelineArmToken arm =
                row.QueueFiling().queueTransitionGroupArms[index];
            const VnVoiceHandle handle = sourceSet.renderHandles[index];
            command.opcode = harken::kOpcodePlay;
            command.payload.play.batch.batchVersion =
                harken::kPlayLedBatchVersion;
            command.payload.play.batch.batchKind =
                harken::PlayLedBatchKind::TimelineControlArm;
            command.payload.play.batch.batchCommandCount = 1;
            command.payload.play.batch.armToken =
                (static_cast<std::uint64_t>(arm.generation) << 32) |
                arm.slot;
            command.payload.play.handle = handle;
            command.payload.play.sourceIdentity = handle;
        }
        for (std::uint32_t index = 0; index < sourceControlCount; ++index) {
            if (!starts.AddCommand(commands[index])) {
                return QueueContinuationPrepareStatus::Failed;
            }
        }
    }
    bool backpressure = false;
    if (!starts.ReserveCommands(&backpressure))
        return backpressure ? DeferQueueCommandBatch(row, transitionRule) : QueueContinuationPrepareStatus::Failed;
    harken::ScheduleGroupSliceInput group{};
    group.executeFrame = naturalEndPrelude
        ? sourcePhaseFrame : completionFrame;
    group.decision = row.QueueFiling().queueDecision;
    group.members = row.QueueFiling().queueTransitionGroupArms.data();
    group.memberCount = row.QueueFiling().queueTransitionGroupArmCount;
    group.sourceControlCount =
        static_cast<std::uint16_t>(sourceControlCount);
    if (!starts.PrepareGroup(group)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    if (naturalEndPrelude || delayedTargetLock) {
        harken::ScheduleGroupSliceInput second = group;
        second.executeFrame = naturalEndPrelude
            ? completionFrame : successorStartFrame;
        second.sliceIndex = 1;
        if (!starts.PrepareGroup(second)) {
            return QueueContinuationPrepareStatus::Failed;
        }
    }
    if (!starts.FinalizeQueuePlacement()) {
        return QueueContinuationPrepareStatus::Failed;
    }
    std::uint32_t page = 0;
    if (!engine.timelinePool.PageForFrame(
            completionFrame, &page)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    const harken::HorizonPageHeader* header = engine.timelinePool.Page(page);
    if (header == nullptr || header->pageGeneration == 0 ||
        header->pageGeneration > UINT32_MAX || page == UINT32_MAX) {
        return QueueContinuationPrepareStatus::Failed;
    }
    row.QueuePayload().queuePreparedPages = {
        page + 1u, static_cast<std::uint32_t>(header->pageGeneration)};
    harken::ConditionalQueuePrepareRequest prepare{};
    prepare.expectedCurrentVersion = current.version;
    prepare.rootDecision = row.QueueFiling().queueDecision;
    prepare.expectedCurrentOccurrence = row.QueuePayload().queueCurrentOccurrence;
    prepare.successorOccurrence = row.QueueFiling().queueSuccessorOccurrence;
    if (sourceAlreadyRetired && pureLogical) {
        prepare.completionIsLogicalBoundary = true;
        prepare.logicalCompletionFrame = completionFrame;
    } else {
        AttachQueueCurrentCompletion(
            row,
            row.QueuePayload().queueCurrentCompletion,
            row.QueuePayload().queueCurrentCompositeOwner.Valid()
                ? harken::CompletionOwnerRef::Composite(
                      row.QueuePayload().queueCurrentCompositeOwner, 1)
                : row.QueuePayload().queueCurrentCompletion.owner,
            prepare);
    }
    prepare.next = next;
    AttachQueueProjection(engine, prepare);
    if (sourceAlreadyRetired && !pureLogical) {
        prepare.retiredSource = retiredSource;
    }
    if (!successor.PrepareInlineConditional(prepare) ||
        !preparedTree.BindPrograms(*starts.QueueBank(), materialized.leafCount, successorStartFrame,
            materialized.hasZeroWorkCompletion, successorZeroWorkCompletionFrame) ||
        !successor.Commit(starts, &preparedTree)) return QueueContinuationPrepareStatus::Failed;
    row.QueueNextState() = next;
    row.QueueFiling().queueSuccessorHasZeroWorkCompletion = materialized.hasZeroWorkCompletion;
    row.QueueFiling().queueSuccessorZeroWorkCompletionFrame = successorZeroWorkCompletionFrame;
    row.QueueFiling().queueTransitionEndFrame = transitionEndFrame;
    return QueueContinuationPrepareStatus::Prepared;
}

bool PrepareSameKeyQueueContinuation(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    const harken::EffectiveQueueState& current,
    const harken::EffectiveQueueState& next,
    bool successorHasContinuation) noexcept {
    PreparedQueueSuccessor successor{engine, row};
    PreparedTimelineStarts starts(engine);
    if (!starts.ReserveQueuePrograms(row, {1u, 1u})) return false;
    if (!starts.PrepareDecision(row.rootInstance, row.QueuePayload().queueCompletionFrame, row.QueueFiling().queueDecision))
        return false;
    if (row.QueuePayload().queueCompletionFrame < engine.timelinePool.WindowStartFrame() ||
        row.QueuePayload().queueCompletionFrame >= engine.timelinePool.WindowEndFrame() ||
        !engine.armGroups.PrepareAvailable(1u)) {
        return false;
    }
    if (!successor.Begin(successorHasContinuation)) return false;
    harken::ArmGroupToken armGroup{};
    if (!starts.PrepareArmGroup(
            row.QueueFiling().queueDecision, nullptr, 0, &armGroup)) {
        return false;
    }
    harken::ScheduleGroupSliceInput group{};
    group.executeFrame = row.QueuePayload().queueCompletionFrame;
    group.decision = row.QueueFiling().queueDecision;
    if (!starts.PrepareGroup(group)) {
        return false;
    }
    std::uint32_t page = 0;
    const harken::HorizonPageHeader* header = nullptr;
    if (!engine.timelinePool.PageForFrame(
            row.QueuePayload().queueCompletionFrame, &page) ||
        page == UINT32_MAX ||
        (header = engine.timelinePool.Page(page)) == nullptr ||
        header->pageGeneration == 0 ||
        header->pageGeneration > UINT32_MAX) {
        return false;
    }
    harken::ConditionalQueuePrepareRequest prepare{};
    prepare.expectedCurrentVersion = current.version;
    prepare.rootDecision = row.QueueFiling().queueDecision;
    prepare.expectedCurrentOccurrence = row.QueuePayload().queueCurrentOccurrence;
    prepare.successorOccurrence = row.QueuePayload().queueCurrentOccurrence;
    AttachQueueCurrentCompletion(
        row, row.QueuePayload().queueCurrentCompletion,
        row.QueuePayload().queueCurrentCompletion.owner, prepare);
    prepare.next = next;
    AttachQueueProjection(engine, prepare);
    if (!starts.ReserveCommands() || !starts.FinalizeQueuePlacement() ||
        !successor.PrepareInlineConditional(prepare) || !successor.Commit(starts)) return false;
    row.QueueNextState() = next;
    row.QueueFiling().queueArmGroup = armGroup;
    row.QueueFiling().queueSameProgramKey = true;
    return true;
}

std::uint64_t QueueEarliestContinuationFrame(
    const harken::Engine& engine) noexcept {
    return QueueEarliestContinuationFrame(engine, engine.mixer.BlocksRendered());
}

std::uint64_t QueueEarliestContinuationFrame(
    const harken::Engine& engine, std::uint64_t sequence) noexcept {
    const std::uint32_t blockFrames = engine.config.blockFrames;
    const std::uint64_t nowFrame =
        blockFrames == 0 || sequence > UINT64_MAX / blockFrames
            ? UINT64_MAX
            : sequence * blockFrames;
    const std::uint64_t leadFrames =
        static_cast<std::uint64_t>(std::max<std::uint32_t>(
            1u, engine.timelinePool.PublishLeadQuanta())) *
        (blockFrames == 0 ? 1u : blockFrames);
    const std::uint64_t futureFrame =
        nowFrame > UINT64_MAX - leadFrames ? UINT64_MAX
                                           : nowFrame + leadFrames;
    return std::max(futureFrame, engine.timelinePool.PublishCutoffFrame());
}

std::uint64_t NativeQueueMusicPreparationFloor(const harken::Engine& engine) noexcept {
    const auto completed = engine.mixer.BlocksRendered();
    const auto block = engine.config.blockFrames;
    // Reserve an input-cut/ACK round trip; publication still obeys the actual
    // Page cutoff. Initial Queue admission keeps its separate prebuffer lead.
    if (block == 0 || completed > UINT64_MAX / block - 2u) return UINT64_MAX;
    return std::max(engine.timelinePool.PublishCutoffFrame(), (completed + 2u) * block);
}

std::uint64_t QueueEarliestRetiredContinuationFrame(
    const harken::Engine& engine) noexcept {
    // A retired source resumes through command application and arm acknowledgement.
    // Its successor needs the normal publication lead before the group can start.
    return QueueEarliestContinuationFrame(engine);
}

bool QueueContinuationSourceRetired(const harken::EnginePlayableServiceRow& row,
    const harken::RetiredQueueSourceProof& retiredSource) noexcept {
    return retiredSource.sourceArm.Valid() ||
        (QueueCurrentCompletionIsLogical(row) && row.queueDeferredNeedsFullPreparation &&
         (!row.HasFeatureArrays() || row.QueuePayload().queueCurrentOccurrence.generation == 0 ||
          (row.QueuePayload().queueRetiringOccurrence.generation == 0 &&
           row.QueuePayload().queueCurrentCompletion.occurrence.slot == row.QueuePayload().queueCurrentOccurrence.slot &&
           row.QueuePayload().queueCurrentCompletion.occurrence.generation == row.QueuePayload().queueCurrentOccurrence.generation)));
}

bool ResolveVariableControlNestedQueueOwner(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::PlayableInstanceHandle* outOwner,
    std::uint64_t* outOwnerEpoch) noexcept {
    if (outOwner == nullptr || outOwnerEpoch == nullptr ||
        !row.variableControlInstance.Valid() ||
        row.variableControlNestedContainerCount == 0 ||
        row.QueuePayload().queueContainerStableId == VnObjectId{} ||
        row.QueuePayload().queueProgramSemanticFingerprint == 0) {
        return false;
    }
    std::uint32_t ownerIndex = row.variableControlNestedQueueOwnerIndex;
    const auto matches = [&](std::uint32_t index) noexcept {
        if (index >= row.variableControlNestedContainerCount) return false;
        const auto owner = row.variableControlContainers[index].handle;
        const auto expectedEpoch =
            row.variableControlContainers[index].epoch;
        if (owner == 0 || expectedEpoch == 0) return false;
        const auto view = engine.playableInstances.Classify(owner);
        if (!view.live || view.kind != harken::PlayableKind::Container ||
            view.scheduleEpoch != expectedEpoch) {
            return false;
        }
        harken::ContainerPlaybackRow playback{};
        if (!engine.containerPlayback.Capture(owner, &playback) ||
            playback.containerStableId != row.QueuePayload().queueContainerStableId ||
            playback.programSemanticFingerprint !=
                row.QueuePayload().queueProgramSemanticFingerprint ||
            playback.expectedScheduleEpoch != expectedEpoch) {
            return false;
        }
        auto current = owner;
        for (std::uint32_t depth = 0;
             depth < row.variableControlNestedContainerCount + 1u;
             ++depth) {
            const auto currentView =
                engine.playableInstances.Classify(current);
            if (!currentView.live) return false;
            if (currentView.parent == row.rootInstance) return true;
            if (currentView.parent == 0) return false;
            current = currentView.parent;
        }
        return false;
    };
    if (ownerIndex >= row.variableControlNestedContainerCount ||
        !matches(ownerIndex)) {
        ownerIndex = UINT32_MAX;
        for (std::uint32_t index = 0;
             index < row.variableControlNestedContainerCount; ++index) {
            if (matches(index)) {
                ownerIndex = index;
                break;
            }
        }
        if (ownerIndex == UINT32_MAX) return false;
        row.variableControlNestedQueueOwnerIndex = ownerIndex;
    }
    const auto owner = row.variableControlContainers[ownerIndex].handle;
    const auto ownerView = engine.playableInstances.Classify(owner);
    if (!ownerView.live || ownerView.scheduleEpoch == 0) return false;
    row.variableControlNestedQueueOwnerInstance = owner;
    row.variableControlNestedQueueOwnerEpoch = ownerView.scheduleEpoch;
    *outOwner = owner;
    *outOwnerEpoch = ownerView.scheduleEpoch;
    return true;
}

// Action starts can own a Queue below an ordinary Container as well as below
// VariableControl. Resolve the actual Queue instance owner from the Queue
// token so continuation voices and occurrences remain attached to that
// nested Container instead of the public Action root.
bool ResolveQueueOwnerInstance(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::PlayableInstanceHandle* outOwner,
    std::uint64_t* outOwnerEpoch) noexcept {
    if (outOwner == nullptr || outOwnerEpoch == nullptr ||
        !row.queueInstance.Valid()) {
        return false;
    }
    if (row.variableControlInstance.Valid() &&
        row.variableControlNestedContainerCount != 0) {
        return ResolveVariableControlNestedQueueOwner(
            engine, row, outOwner, outOwnerEpoch);
    }
    harken::QueueInstanceSnapshot snapshot{};
    if (!engine.queueInstances.Capture(row.queueInstance, &snapshot) ||
        snapshot.rootInstance == 0) {
        return false;
    }
    const auto ownerView = engine.playableInstances.Classify(
        snapshot.rootInstance);
    // Direct nested queues historically use one queue owner root for both
    // queue lifecycles. Preserve that shape; Action nested queues publish
    // distinct owner roots and resolve to the queue's actual Container.
    if (row.queueParentInstance.Valid()) {
        harken::QueueInstanceSnapshot parentSnapshot{};
        if (engine.queueInstances.Capture(row.queueParentInstance,
                                          &parentSnapshot) &&
            parentSnapshot.rootInstance == snapshot.rootInstance) {
            const auto directOwner =
                engine.playableInstances.Classify(row.rootInstance);
            if (!directOwner.live || directOwner.scheduleEpoch == 0 ||
                directOwner.kind != harken::PlayableKind::Container) {
                return false;
            }
            *outOwner = row.rootInstance;
            *outOwnerEpoch = directOwner.scheduleEpoch;
            return true;
        }
    }
    if (!ownerView.live || ownerView.scheduleEpoch == 0 ||
        ownerView.kind != harken::PlayableKind::Container) {
        return false;
    }
    *outOwner = snapshot.rootInstance;
    *outOwnerEpoch = ownerView.scheduleEpoch;
    return true;
}

bool RecordQueueChainFuture(harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept {
    auto* bank = row.QueueFiling().queueSuccessorProgramBank;
    if (bank == nullptr || bank->programCount != 1 || !row.queueContinuationPrepared ||
        row.QueueFiling().queueSameProgramKey || row.QueueFiling().queueTransition.Valid() || row.QueueFiling().queueSuccessorCompositeOwner.Valid() ||
        row.QueueFiling().queueSuccessorHasZeroWorkCompletion || !row.QueueFiling().queueSuccessorArm.Valid()) return false;
    auto& future = bank->chain;
    if (!future.original.Valid()) {
        auto* original = harken::Engine::ResolveOriginalQueueConditionalBaseline(
            &engine, engine.queueInstances, row.queueInstance);
        if (original == nullptr || (!engine.queueInstances.IsOriginalConditionalFutureReservationFor(
                *original, engine.originalQueueLifetimeHolders[row.queueInstance.slot], row.queueInstance,
                row.QueueFiling().queueConditional, row.QueueFiling().queueDecision, row.QueuePayload().queueCurrentOccurrence) &&
            !engine.queueInstances.IsSelectedOriginalConditionalFutureReservationFor(
                *original, engine.originalQueueLifetimeHolders[row.queueInstance.slot], row.queueInstance,
                row.QueueFiling().queueConditional, row.QueueFiling().queueDecision, row.QueuePayload().queueCurrentOccurrence)) || !original->Borrow(&future.original)) return false;
    }
    future.decision = row.QueueFiling().queueDecision;
    future.successorDecision = row.queueSuccessorDecision;
    future.conditional = row.QueueFiling().queueConditional;
    future.occurrence = row.QueueFiling().queueSuccessorOccurrence;
    future.completion = row.QueueFiling().queueSuccessorCompletion;
    future.owner = row.QueuePayload().queueSuccessorOwner;
    future.arm = row.QueueFiling().queueSuccessorArm;
    future.group = row.QueueFiling().queueArmGroup;
    future.pages = row.QueuePayload().queuePreparedPages;
    future.next = row.QueueNextState();
    future.leaf = row.QueueSuccessorLeaf();
    future.render = row.QueuePayload().queueSuccessorRenderHandle;
    future.ticket = row.QueuePayload().queueTicket;
    future.successorTicket = row.QueuePayload().queueSuccessorTicket;
    future.transitionEnd = row.QueueFiling().queueTransitionEndFrame;
    future.tail = row.QueuePayload().queueSuccessorTailFrames;
    future.decisionCommitted = row.QueueFiling().queueDecisionCommitted;
    future.recorded = true;
    return true;
}

void RestoreQueueChainFuture(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::EngineQueueProgramBank& bank) noexcept {
    const auto& future = bank.chain;
    row.QueueFiling() = {};
    row.QueueFiling().queueDecision = future.decision;
    row.queueSuccessorDecision = future.successorDecision;
    row.QueueFiling().queueConditional = future.conditional;
    row.QueueFiling().queueSuccessorOccurrence = future.occurrence;
    row.QueueFiling().queueSuccessorCompletion = future.completion;
    row.QueuePayload().queueSuccessorOwner = future.owner;
    row.QueueFiling().queueSuccessorArm = future.arm;
    row.QueueFiling().queueArmGroup = future.group;
    row.QueuePayload().queuePreparedPages = future.pages;
    row.QueueNextState() = future.next;
    row.QueueSuccessorLeaf() = future.leaf;
    row.QueuePayload().queueSuccessorRenderHandle = future.render;
    row.QueuePayload().queueTicket = future.ticket;
    row.QueuePayload().queueSuccessorTicket = future.successorTicket;
    row.QueueFiling().queueTransitionEndFrame = future.transitionEnd;
    row.QueuePayload().queueSuccessorTailFrames = future.tail;
    row.QueueFiling().queueDecisionCommitted = future.decisionCommitted;
    row.queueContinuationPrepared = true;
    row.QueueFiling().queueSuccessorProgramBank = &bank;
    row.QueueFiling().queueSuccessorPrograms = {0, 1};
    row.QueueFiling().queueSuccessorProgramPlane = 1;
    row.QueueFiling().queueSuccessorSchedule = bank.schedules[0];
    row.QueueFiling().queueTransitionGroupArms[0] = future.arm;
    row.QueueFiling().queueTransitionGroupArmCount = 1;
    row.pendingFutureCount = 1;
    if (const auto* member = engine.FindQueueProgramMember(&bank, 0))
        row.QueueFiling().queueMonitorSelection = member->monitorSelection;
}

// Only serialized producer mirrors are projected. Native Queue versions,
// Source records and frozen bank programs keep their own original identity.
class ScopedQueueFollowingCursor {
public:
    ScopedQueueFollowingCursor(harken::EnginePlayableServiceRow& row,
        harken::EngineQueueProgramBank& source) noexcept : row_(row), filing_(row.QueueFiling()) {
        queueSuccessorDecision_ = row.queueSuccessorDecision;
        queueSuccessorOwner_ = row.QueuePayload().queueSuccessorOwner;
        queueNextState_ = row.QueueNextState();
        queueSuccessorLeaf_ = row.QueueSuccessorLeaf();
        queuePreparedPages_ = row.QueuePayload().queuePreparedPages;
        queueSuccessorRenderHandle_ = row.QueuePayload().queueSuccessorRenderHandle;
        queueTicket_ = row.QueuePayload().queueTicket;
        queueSuccessorTicket_ = row.QueuePayload().queueSuccessorTicket;
        queueSuccessorTailFrames_ = row.QueuePayload().queueSuccessorTailFrames;
        queueContinuationPrepared_ = row.queueContinuationPrepared;
        queueCurrentOccurrence_ = row.QueuePayload().queueCurrentOccurrence;
        queueCurrentCompletion_ = row.QueuePayload().queueCurrentCompletion;
        queueCurrentProgramPlane_ = row.QueuePayload().queueCurrentProgramPlane;
        queueCurrentProgramBank_ = row.QueuePayload().queueCurrentProgramBank;
        queueCurrentPrograms_ = row.QueuePayload().queueCurrentPrograms;
        queueCompletionFrame_ = row.QueuePayload().queueCompletionFrame;
        queueCurrentTailFrames_ = row.QueuePayload().queueCurrentTailFrames;
        renderHandle_ = row.renderHandle;
        arm_ = row.arm;
        leaf_ = row.leaf;
        startFrame_ = row.startFrame;
        runtimeProgram_ = row.runtimeProgram;
        schedule_ = row.schedule;
        queueSuccessorRuntimeProgram_ = row.QueueRuntimeViews().queueSuccessorRuntimeProgram;
        queueDeferredNeedsFullPreparation_ = row.queueDeferredNeedsFullPreparation;
        pendingFutureCount_ = row.pendingFutureCount;
        queueAbortedSuccessorOccurrence_ = row.QueuePayload().queueAbortedSuccessorOccurrence;
        queueSuccessorArmTombstoned_ = row.queueSuccessorArmTombstoned;
        const auto& future = source.chain;
        row.QueueFiling() = {};
        row.QueuePayload().queuePreparingFollowing = &source;
        row.QueueFiling().queueDecision = future.successorDecision;
        row.QueuePayload().queueTicket = future.successorTicket;
        row.queueSuccessorDecision = {};
        row.QueuePayload().queueSuccessorTicket = 0;
        row.QueuePayload().queueSuccessorOwner = {};
        row.QueueSuccessorLeaf() = {};
        row.QueuePayload().queueSuccessorRenderHandle = 0;
        row.QueuePayload().queueSuccessorTailFrames = 0;
        row.QueuePayload().queuePreparedPages = {};
        row.queueContinuationPrepared = false;
        row.QueuePayload().queueCurrentOccurrence = future.occurrence;
        row.QueuePayload().queueCurrentCompletion = future.completion;
        row.QueuePayload().queueCurrentProgramPlane = 0;
        row.QueuePayload().queueCurrentProgramBank = &source;
        row.QueuePayload().queueCurrentPrograms = {0, 1};
        row.QueuePayload().queueCompletionFrame = future.completion.absoluteLogicalCompleteFrame;
        row.QueuePayload().queueCurrentTailFrames = future.tail;
        row.QueueNextState() = future.next;
        row.renderHandle = future.render;
        row.arm = future.arm;
        row.leaf = future.leaf;
        row.schedule = source.schedules[0];
        row.runtimeProgram = *row.schedule.runtimeProgram.program;
        row.startFrame = row.schedule.entryAnchorFrame;
        row.queueDeferredNeedsFullPreparation = false;
        row.QueuePayload().queueAbortedSuccessorOccurrence = {};
        row.queueSuccessorArmTombstoned = false;
    }
    ~ScopedQueueFollowingCursor() {
        auto& row = row_;
        row.QueueFiling() = filing_;
        row.queueSuccessorDecision = queueSuccessorDecision_;
        row.QueuePayload().queueSuccessorOwner = queueSuccessorOwner_;
        row.QueueNextState() = queueNextState_;
        row.QueueSuccessorLeaf() = queueSuccessorLeaf_;
        row.QueuePayload().queuePreparedPages = queuePreparedPages_;
        row.QueuePayload().queueSuccessorRenderHandle = queueSuccessorRenderHandle_;
        row.QueuePayload().queueTicket = queueTicket_;
        row.QueuePayload().queueSuccessorTicket = queueSuccessorTicket_;
        row.QueuePayload().queueSuccessorTailFrames = queueSuccessorTailFrames_;
        row.queueContinuationPrepared = queueContinuationPrepared_;
        row.QueuePayload().queueCurrentOccurrence = queueCurrentOccurrence_;
        row.QueuePayload().queueCurrentCompletion = queueCurrentCompletion_;
        row.QueuePayload().queueCurrentProgramPlane = queueCurrentProgramPlane_;
        row.QueuePayload().queueCurrentProgramBank = queueCurrentProgramBank_;
        row.QueuePayload().queueCurrentPrograms = queueCurrentPrograms_;
        row.QueuePayload().queueCompletionFrame = queueCompletionFrame_;
        row.QueuePayload().queueCurrentTailFrames = queueCurrentTailFrames_;
        row.renderHandle = renderHandle_;
        row.arm = arm_;
        row.leaf = leaf_;
        row.startFrame = startFrame_;
        row.runtimeProgram = runtimeProgram_;
        row.schedule = schedule_;
        row.QueueRuntimeViews().queueSuccessorRuntimeProgram = queueSuccessorRuntimeProgram_;
        row.queueDeferredNeedsFullPreparation = queueDeferredNeedsFullPreparation_;
        row.pendingFutureCount = pendingFutureCount_;
        row.QueuePayload().queueAbortedSuccessorOccurrence = queueAbortedSuccessorOccurrence_;
        row.queueSuccessorArmTombstoned = queueSuccessorArmTombstoned_;
        row.QueuePayload().queuePreparingFollowing = nullptr;
    }
private:
    harken::EnginePlayableServiceRow& row_;
    harken::EngineOwnedQueueFutureFiling filing_;
    decltype(harken::EnginePlayableServiceRow::queueSuccessorDecision) queueSuccessorDecision_{};
    decltype(harken::EngineQueueServicePayload::queueSuccessorOwner) queueSuccessorOwner_{};
    decltype(harken::EngineServiceFeatureArrays::queueNextState) queueNextState_{};
    decltype(harken::EngineServiceFeatureArrays::queueSuccessorLeaf) queueSuccessorLeaf_{};
    decltype(harken::EngineQueueServicePayload::queuePreparedPages) queuePreparedPages_{};
    decltype(harken::EngineQueueServicePayload::queueSuccessorRenderHandle) queueSuccessorRenderHandle_{};
    decltype(harken::EngineQueueServicePayload::queueTicket) queueTicket_{};
    decltype(harken::EngineQueueServicePayload::queueSuccessorTicket) queueSuccessorTicket_{};
    decltype(harken::EngineQueueServicePayload::queueSuccessorTailFrames) queueSuccessorTailFrames_{};
    decltype(harken::EnginePlayableServiceRow::queueContinuationPrepared) queueContinuationPrepared_{};
    decltype(harken::EngineQueueServicePayload::queueCurrentOccurrence) queueCurrentOccurrence_{};
    decltype(harken::EngineQueueServicePayload::queueCurrentCompletion) queueCurrentCompletion_{};
    decltype(harken::EngineQueueServicePayload::queueCurrentProgramPlane) queueCurrentProgramPlane_{};
    decltype(harken::EngineQueueServicePayload::queueCurrentProgramBank) queueCurrentProgramBank_{};
    decltype(harken::EngineQueueServicePayload::queueCurrentPrograms) queueCurrentPrograms_{};
    decltype(harken::EngineQueueServicePayload::queueCompletionFrame) queueCompletionFrame_{};
    decltype(harken::EngineQueueServicePayload::queueCurrentTailFrames) queueCurrentTailFrames_{};
    decltype(harken::EnginePlayableServiceRow::renderHandle) renderHandle_{};
    decltype(harken::EnginePlayableServiceRow::arm) arm_{};
    decltype(harken::EnginePlayableServiceRow::leaf) leaf_{};
    decltype(harken::EnginePlayableServiceRow::startFrame) startFrame_{};
    decltype(harken::EnginePlayableServiceRow::runtimeProgram) runtimeProgram_{};
    decltype(harken::EnginePlayableServiceRow::schedule) schedule_{};
    decltype(harken::EngineQueueRuntimeViews::queueSuccessorRuntimeProgram) queueSuccessorRuntimeProgram_{};
    decltype(harken::EnginePlayableServiceRow::queueDeferredNeedsFullPreparation) queueDeferredNeedsFullPreparation_{};
    decltype(harken::EnginePlayableServiceRow::pendingFutureCount) pendingFutureCount_{};
    decltype(harken::EngineQueueServicePayload::queueAbortedSuccessorOccurrence) queueAbortedSuccessorOccurrence_{};
    decltype(harken::EnginePlayableServiceRow::queueSuccessorArmTombstoned) queueSuccessorArmTombstoned_{};
};

bool HasAuthoredQueueRoot(const harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& program) noexcept {
    return row.root.kind == harken::PlayableKindV1::Container &&
        row.root.stableId == program.containerStableId &&
        row.root.expectedProgramSemanticFingerprint == program.programSemanticFingerprint &&
        row.ownerInstance == row.rootInstance;
}

bool IsStandaloneDirectQueue(const harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& program) noexcept {
    return HasAuthoredQueueRoot(row, program) && !row.parentService.Valid() &&
        !row.Invocation().actionFiring && program.transitionProgramIndex == UINT32_MAX;
}

static bool ResolveQueueSound(const harken::EnginePlayableServiceRow& row,
    const harken::PlayableWorldViewV1& world, const harken::ContainerProgramViewV3& program,
    const harken::ContainerChildProgramViewV2* child, harken::PlayableRefV1& terminal) noexcept {
    if (!child) return false;
    if (child->playable.kind == harken::PlayableKindV1::Sound) {
        terminal = child->playable;
        return true;
    }
    if (child->playable.kind != harken::PlayableKindV1::Container || !IsStandaloneDirectQueue(row, program))
        return false;
    const bool pack = !row.queueWorldUsesCurrentAuthority && row.Invocation().packLease.leaseToken != 0;
    return (pack ? ResolveStaticQueueChildTerminal(row.Invocation().packPlaybackView, child->playable, &terminal)
                 : ResolveStaticQueueChildTerminal(world, child->playable, &terminal)) &&
        terminal.kind == harken::PlayableKindV1::Sound;
}

static bool CanReachQueueStart(harken::Engine& engine, std::uint64_t start) noexcept {
    auto& pool = engine.timelinePool;
    return harken::detail::ActionConsumerCanReachImmediateQuantum(
        start / engine.config.blockFrames, pool.ConsumerFrontier().load(std::memory_order_acquire),
        engine.mixer.BlocksRendered(), pool.PageCount(), engine.mixer.EffectiveCurrentSliceCapacity(),
        pool.MaxCurrentSlicesPerQuantum(), pool.PreparedCurrentSliceRowCount());
}

bool NeedsDirectQueueSignal(harken::Engine& engine, const harken::EnginePlayableServiceRow& row,
    const harken::PlayableWorldViewV1& world, const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& current, const harken::EffectiveQueueState& next,
    std::uint64_t earliest) noexcept {
    // Sparse control updates can leave every new conditional start beyond
    // the consumer's reach. A real completion can advance the queue via
    // the signal lane without depending on a faster future control tick.
    if (!IsStandaloneDirectQueue(row, program) || CanReachQueueStart(engine, earliest)) return false;
    harken::PlayableRefV1 terminal{};
    if (!ResolveQueueSound(row, world, program, FindQueueChild(program, next.currentChildOrdinal), terminal))
        return false;
    // Same-cycle aliases still need the normal program projection.
    return !CanShareQueueSound(program, current, next) || harken::QueueSuccessorRestartsCycle(current, next) ||
        !SamePlayableRef(terminal, row.leaf);
}

bool IsCurrentQueueSound(const harken::EnginePlayableServiceRow& row,
    const harken::PlayableWorldViewV1& world, const harken::ContainerProgramViewV3& program,
    const harken::ContainerChildProgramViewV2* child) noexcept {
    harken::PlayableRefV1 terminal{};
    return ResolveQueueSound(row, world, program, child, terminal) &&
        (child->playable.kind == harken::PlayableKindV1::Sound || SamePlayableRef(terminal, row.leaf));
}

QueueContinuationPrepareStatus PrepareQueueContinuationReady(
    harken::Engine& engine, const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    harken::EnginePlayableServiceRow& row,
    harken::RetiredQueueSourceProof retiredSource = {}) noexcept {
    const bool packQueue =
        !row.queueWorldUsesCurrentAuthority &&
        row.Invocation().packLease.leaseToken != 0;
    const bool nestedVariableControlQueue =
        (row.parentService.Valid() && row.queueMode) ||
        (row.variableControlInstance.Valid() &&
         row.variableControlNestedContainerCount != 0);
    auto deferredDecisions = engine.UseDeferredQueueDecisions(row);
    PreparedQueueContinuationTree preparedTree{engine, row};
    harken::PlayableInstanceHandle queueOwnerInstance = row.rootInstance;
    std::uint64_t queueOwnerEpoch = 0;
    if (row.queueParentInstance.Valid() || nestedVariableControlQueue) {
        if (!ResolveQueueOwnerInstance(
                engine, row, &queueOwnerInstance, &queueOwnerEpoch)) {
            return QueueContinuationPrepareStatus::Failed;
        }
    } else {
        const auto rootView = engine.playableInstances.Classify(row.rootInstance);
        queueOwnerEpoch = rootView.scheduleEpoch;
    }
    if (queueOwnerInstance == 0 || queueOwnerEpoch == 0) {
        return QueueContinuationPrepareStatus::Failed;
    }
    const bool sourceAlreadyRetired = QueueContinuationSourceRetired(row, retiredSource);
    harken::EffectiveQueueState current{};
    harken::EffectiveQueueState next{};
    bool resetNext = false;
    harken::MonitorQueueResetObservation resetObservation{};
    if (row.QueuePayload().queuePreparingFollowing != nullptr) {
        current = row.QueuePayload().queuePreparingFollowing->chain.next;
    } else if (!engine.queueInstances.ResolveNextSelection(
            row.queueInstance, &current, &next, &resetNext, &resetObservation)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    const auto authority = packQueue
        ? harken::PlayableExecutionAuthority::Pack(row.Invocation().packPlaybackView)
        : row.queueWorldUsesCurrentAuthority
            ? harken::PlayableExecutionAuthority::Current(world)
            : harken::PlayableExecutionAuthority::Frozen(row.QueueWorld());
    if (!resetNext) {
        harken::EffectiveQueueState resetInitial{};
        harken::EffectiveQueueState resolvedNext{};
        const harken::ContainerChildProgramViewV2* ignored = nullptr;
        harken::QueueSequenceStepStatus step =
            harken::QueueSequenceStepStatus::Invalid;
        if (!ResolveSharedQueueFrontier(
                engine, program, row.QueueRandomSeed(),
                program.mode == harken::ContainerModeV1::RandomQueue,
                &current, &resetInitial, &resolvedNext, &ignored, &step) ||
            step != harken::QueueSequenceStepStatus::Successor) {
            return QueueContinuationPrepareStatus::Failed;
        }
        next = resolvedNext;
    }
    PreparedQueueProjection projection(engine);
    // A retired Sound still proves which same-cycle aliases have already
    // played. It cannot be installed again or shared across a cycle restart.
    const bool projectAliases = !sourceAlreadyRetired || IsStandaloneDirectQueue(row, program);
    if (!projection.Resolve(world, packQueue ? &row.Invocation().packPlaybackView : nullptr,
            packQueue ? row.Invocation().packLease.compositeGeneration : world.generation,
            row, program, row.QueueRandomSeed(), current, &next, projectAliases)) return QueueContinuationPrepareStatus::Failed;
    harken::EffectiveQueueState afterNext{};
    harken::EffectiveQueueState resetAfterNext{};
    const harken::ContainerChildProgramViewV2* child = nullptr;
    harken::QueueSequenceStepStatus afterNextStatus =
        harken::QueueSequenceStepStatus::Invalid;
    if (!ResolveSharedQueueFrontier(
            engine, program, row.QueueRandomSeed(),
            program.mode == harken::ContainerModeV1::RandomQueue, &next,
            &resetAfterNext, &afterNext, &child, &afterNextStatus) ||
        child == nullptr ||
        !ResolveSharedContainerChild(
            authority, program, next.currentChildOrdinal, &child)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    const bool successorHasContinuation =
        afterNextStatus == harken::QueueSequenceStepStatus::Successor;
    if (!(packQueue ? preparedTree.Prepare(*child, queueOwnerInstance, row.Invocation().packPlaybackView)
                    : preparedTree.Prepare(*child, queueOwnerInstance, world))) return QueueContinuationPrepareStatus::Failed;
    auto successorVoiceInstance = preparedTree.scratch != nullptr ? preparedTree.terminalInstance : nestedVariableControlQueue
        ? row.variableControlNestedQueueSuccessorInstance : queueOwnerInstance;
    auto successorView = engine.playableInstances.Classify(successorVoiceInstance);
    if (preparedTree.scratch != nullptr) {
        successorView.parent = queueOwnerInstance;
        successorView.scheduleEpoch = preparedTree.terminalEpoch;
    }
    if (successorVoiceInstance == 0 || successorView.scheduleEpoch == 0 ||
        (preparedTree.scratch == nullptr && !successorView.live) ||
        (nestedVariableControlQueue && successorView.parent != queueOwnerInstance))
        return QueueContinuationPrepareStatus::Failed;
    std::array<std::uint32_t, harken::kSelectionPathNodeCapacity>
        selectedPath{};
    std::array<VnObjectId, harken::kSelectionPathNodeCapacity>
        selectedTrackIds{};
    std::uint32_t selectedCount = 1;
    if (HasAuthoredQueueRoot(row, program)) {
        selectedPath[0] = next.currentChildOrdinal;
    } else if (row.queueParentInstance.Valid()) {
        if (row.selectionCount < 2 ||
            row.selectionCount > selectedPath.size()) {
            return QueueContinuationPrepareStatus::Failed;
        }
        selectedCount = row.selectionCount;
        for (std::uint32_t index = 0; index < selectedCount; ++index) {
            selectedPath[index] = row.selectionPath[index].childOrdinal;
        }
        selectedPath[selectedCount - 1u] = next.currentChildOrdinal;
    } else if (nestedVariableControlQueue) {
        if (row.selectionCount < (row.ordinaryLifecycleOwned ? 1u : 2u) ||
            row.selectionCount > selectedPath.size()) {
            return QueueContinuationPrepareStatus::Failed;
        }
        selectedCount = row.selectionCount;
        for (std::uint32_t index = 0; index < selectedCount; ++index) {
            selectedPath[index] = row.selectionPath[index].childOrdinal;
        }
        selectedPath[selectedCount - 1u] = next.currentChildOrdinal;
    } else {
        selectedPath[0] = next.currentChildOrdinal;
    }
    std::uint64_t scheduleStartOffset = 0;
    std::uint64_t scheduleAuthoredDuration = UINT64_MAX;
    MaterializedScheduleSet materializedSchedule{};
    const harken::ContainerChildProgramViewV2* selectedChild = child;
    const harken::TransitionRuleViewV1* transitionRule = nullptr;
    if (program.transitionProgramIndex != UINT32_MAX) {
        const harken::ContainerChildProgramViewV2* currentChild =
            FindQueueChild(program, projection.Previous().currentChildOrdinal);
        if (currentChild == nullptr) return QueueContinuationPrepareStatus::Failed;
        transitionRule = packQueue
            ? ResolveBasicTransitionRule(row.Invocation().packPlaybackView, program,
                currentChild->playable, selectedChild->playable)
            : ResolveBasicTransitionRule(world, program, currentChild->playable, selectedChild->playable);
        if (transitionRule == nullptr) return QueueContinuationPrepareStatus::Failed;
    }
    const auto selectedKind = selectedChild->playable.kind;
    const auto timingHintKind = selectedChild->timingHint.kind;
    if (!sourceAlreadyRetired && row.queueDeferredNeedsFullPreparation &&
        transitionRule != nullptr && row.QueuePayload().queueCurrentTailFrames != 0 &&
        transitionRule->sourceExit == harken::TransitionSourceExitV1::Immediate) {
        const auto fade = transitionRule->sourceFade.active != 0
            ? transitionRule->sourceFade.durationFrames : 0u;
        const auto end = engine.timelinePool.WindowEndFrame();
        if (row.QueuePayload().queueCompletionFrame >= end || fade >= end - row.QueuePayload().queueCompletionFrame)
            return QueueContinuationPrepareStatus::Deferred;
    }
    const bool scheduledContainer = preparedTree.scratch != nullptr && selectedKind == harken::PlayableKindV1::Container;
    const bool scheduledMedia = (selectedKind == harken::PlayableKindV1::Track ||
        selectedKind == harken::PlayableKindV1::Segment) &&
        timingHintKind == harken::ChildTimingHintKindV2::ScheduleReference;
    if (scheduledContainer) {
        const auto status = packQueue
            ? MaterializeContainerChildSchedule(row.Invocation().packPlaybackView, program, next.currentChildOrdinal,
                engine.config.mixRate.SampleRate(), engine.config.maxKnownScheduleLeaves,
                harken::kSelectionPathNodeCapacity, &materializedSchedule)
            : MaterializeContainerChildSchedule(world, program, next.currentChildOrdinal,
                engine.config.mixRate.SampleRate(), &materializedSchedule);
        if (status != ScheduleMaterializeStatus::Ok && status != ScheduleMaterializeStatus::ZeroWork)
            return QueueContinuationPrepareStatus::Failed;
        for (std::uint32_t index = 0; index < materializedSchedule.leafCount; ++index) {
            auto& leaf = materializedSchedule.leaves[index];
            if (leaf.selectionCount == 0 || leaf.selectedOrdinals[0] != next.currentChildOrdinal)
                return QueueContinuationPrepareStatus::Failed;
            --leaf.selectionCount;
            std::move(leaf.selectedOrdinals.begin() + 1, leaf.selectedOrdinals.begin() + 1 + leaf.selectionCount,
                leaf.selectedOrdinals.begin());
            std::move(leaf.pathTrackIds.begin() + 1, leaf.pathTrackIds.begin() + 1 + leaf.selectionCount,
                leaf.pathTrackIds.begin());
        }
    } else if (scheduledMedia) {
        const ScheduleMaterializeStatus status =
            packQueue
                ? MaterializeSchedule(
                      row.Invocation().packPlaybackView, selectedChild->playable,
                      engine.config.mixRate.SampleRate(),
                      engine.config.maxKnownScheduleLeaves,
                      harken::WorldCapacitySummaryV1{}
                          .maxTrackSegmentScheduleDepth,
                      &materializedSchedule)
                : MaterializeSchedule(
                      world, selectedChild->playable,
                      engine.config.mixRate.SampleRate(),
                      &materializedSchedule);
        if ((status != ScheduleMaterializeStatus::Ok &&
             status != ScheduleMaterializeStatus::ZeroWork) ||
            (materializedSchedule.leafCount == 0 &&
             !materializedSchedule.hasZeroWorkCompletion)) {
            return QueueContinuationPrepareStatus::Failed;
        }
        std::uint64_t scheduleFingerprint = 0;
        const bool fingerprintOk =
            packQueue
                ? ResolveScheduleFingerprint(row.Invocation().packPlaybackView,
                                             selectedChild->playable,
                                             &scheduleFingerprint)
                : ResolveScheduleFingerprint(world, selectedChild->playable,
                                             &scheduleFingerprint);
        if (!fingerprintOk ||
            !SameScheduleKey(
                selectedChild->timingHint.payload.schedule,
                selectedChild->playable, scheduleFingerprint)) {
            return QueueContinuationPrepareStatus::Failed;
        }
    }
    if (scheduledContainer || scheduledMedia) {
        if (materializedSchedule.leafCount > 1 ||
            (materializedSchedule.leafCount == 0 &&
             materializedSchedule.hasZeroWorkCompletion) ||
            (row.parentService.Valid() && preparedTree.scratch != nullptr)) {
#if defined(HARKEN_TEST_CORE_INJECTION)
            if (engine.queueContinuationFinalOnsetHookForTest != nullptr)
                engine.queueContinuationFinalOnsetHookForTest(engine, row.rootInstance);
#endif
            const auto completionFrame = sourceAlreadyRetired
                ? std::max(QueueEarliestRetiredContinuationFrame(engine),
                           row.QueuePayload().queueCompletionFrame)
                : row.QueuePayload().queueCompletionFrame;
            const auto stopSlot = FindAuthoredStopOperation(engine, row.rootInstance);
            const auto stopAdmissionFrame = sourceAlreadyRetired
                ? std::max(QueueEarliestContinuationFrame(engine),
                           completionFrame)
                : completionFrame;
            if (stopSlot != UINT32_MAX && stopAdmissionFrame >=
                    engine.authoredStopRoots[stopSlot].operation->Identity().stopFrame)
                return QueueContinuationPrepareStatus::NaturalEnd;
            if (sourceAlreadyRetired && (completionFrame >= engine.timelinePool.WindowEndFrame() ||
                !harken::detail::ActionConsumerCanReachImmediateQuantum(
                    completionFrame / engine.config.blockFrames,
                    engine.timelinePool.ConsumerFrontier().load(std::memory_order_acquire),
                    engine.mixer.BlocksRendered(), engine.timelinePool.PageCount(),
                    engine.mixer.EffectiveCurrentSliceCapacity(), engine.timelinePool.MaxCurrentSlicesPerQuantum(),
                    engine.timelinePool.PreparedCurrentSliceRowCount())))
                return QueueContinuationPrepareStatus::Deferred;
            const auto clipStatus = BoundScheduleToNaturalClip(engine, row, completionFrame, materializedSchedule);
            if (clipStatus == harken::NaturalClipStartStatus::Invalid) return QueueContinuationPrepareStatus::Failed;
            if (clipStatus == harken::NaturalClipStartStatus::Ended) return QueueContinuationPrepareStatus::NaturalEnd;
            return PrepareCompositeQueueContinuation(
                engine, world, program, row, current, next,
                successorHasContinuation, *selectedChild,
                materializedSchedule, transitionRule, preparedTree, completionFrame, retiredSource, harken::ResetObservationCause(resetObservation));
        }
        if (selectedCount + materializedSchedule.leaves[0].selectionCount >
                selectedPath.size()) {
            return QueueContinuationPrepareStatus::Failed;
        }
        const MaterializedScheduleLeaf& leaf =
            materializedSchedule.leaves[0];
        scheduleStartOffset = leaf.startOffsetFrames;
        if (leaf.endOffsetFrames != UINT64_MAX) {
            if (leaf.endOffsetFrames < leaf.startOffsetFrames) {
                return QueueContinuationPrepareStatus::Failed;
            }
            scheduleAuthoredDuration =
                leaf.endOffsetFrames - leaf.startOffsetFrames;
        }
        std::copy_n(leaf.selectedOrdinals.begin(), leaf.selectionCount,
                    selectedPath.begin() + selectedCount);
        std::copy_n(leaf.pathTrackIds.begin(), leaf.selectionCount,
                    selectedTrackIds.begin() + selectedCount);
        selectedCount += leaf.selectionCount;
    } else if (selectedKind == harken::PlayableKindV1::Sound) {
        if (timingHintKind != harken::ChildTimingHintKindV2::InlineSound &&
            timingHintKind != harken::ChildTimingHintKindV2::Unknown) {
            return QueueContinuationPrepareStatus::Failed;
        }
    } else if (selectedKind == harken::PlayableKindV1::Container) {
        if (timingHintKind != harken::ChildTimingHintKindV2::Unknown) {
            return QueueContinuationPrepareStatus::Failed;
        }
    } else {
        return QueueContinuationPrepareStatus::Failed;
    }
    const auto cutStatus =
        packQueue ? engine.playablePropertyCutScratch.Resolve(
                        row.Invocation().packPlaybackView, row.root, selectedPath.data(),
                        selectedCount, selectedTrackIds.data())
                  : engine.playablePropertyCutScratch.Resolve(
                        world, row.root, selectedPath.data(), selectedCount,
                        selectedTrackIds.data());
    if (cutStatus != harken::ResolvedPlayablePropertyCutStatusV1::Ok) {
        return QueueContinuationPrepareStatus::Failed;
    }
    const harken::ResolvedPlayablePropertyCutViewV1& cut =
        engine.playablePropertyCutScratch.View();
    harken::PlayableProgramKey targetProgram{};
    targetProgram.kind = harken::PlayableKindV1::Sound;
    targetProgram.stableId = cut.leaf.stableId;
    targetProgram.world =
        packQueue ? row.Invocation().packLease.compositeGeneration : world.generation;
    targetProgram.runtimeSemanticFingerprint =
        cut.leaf.expectedProgramSemanticFingerprint;
    if (projectAliases && CanShareQueueSound(program, projection.Previous(), next) &&
        !materializedSchedule.hasZeroWorkCompletion &&
        scheduleStartOffset == 0 &&
        scheduleAuthoredDuration == UINT64_MAX &&
        harken::IsBoundKnownCompletionPredicate(
            row.QueuePayload().queueCurrentCompletion) &&
        harken::SamePlayableProgramKey(
            row.QueuePayload().queueCurrentCompletion.program, targetProgram) &&
        !harken::QueueSuccessorRestartsCycle(current, next)) {
        // A terminal alias has no onset of its own. Do not try to
        // attach a conditional or a new voice to a retired Source.
        if (sourceAlreadyRetired) return QueueContinuationPrepareStatus::NaturalEnd;
        if (row.QueuePayload().queuePreparingFollowing) return QueueContinuationPrepareStatus::Deferred;
        return PrepareSameKeyQueueContinuation(
            engine, row, current, next, successorHasContinuation)
                ? QueueContinuationPrepareStatus::Prepared
                : QueueContinuationPrepareStatus::Failed;
    }
    harken::TimelineVoiceInstallDesc voice{};
    const auto installStatus = BuildTimelineVoiceInstallFromCut(engine, cut, &voice,
        packQueue ? &row.Invocation().packLease : nullptr, true);
    if (installStatus == harken::PlayableStartStatus::Backpressure) return QueueContinuationPrepareStatus::Deferred;
    if (installStatus != harken::PlayableStartStatus::Accepted) return QueueContinuationPrepareStatus::Failed;
    voice.authoredDurationFrames = scheduleAuthoredDuration;
    if (row.QueuePayload().queuePreparingFollowing != nullptr) {
        const auto media = voice.capturedMedia.Valid() ? voice.capturedMedia : engine.registry.Lookup(voice.soundId);
        const LegacyTimelineVoiceInstallProjection frozen(voice);
        std::uint64_t duration = 0;
        const bool singleSound = selectedKind == harken::PlayableKindV1::Sound ||
            (scheduledContainer && preparedTree.terminal.kind == harken::PlayableKindV1::Sound);
        if (!singleSound || frozen.Status() != VN_OK ||
            harken::ResolveKnownCompletionDuration(CompletionFactsForVoice(engine, frozen.Input(), media), &duration) !=
                harken::CompletionPredictability::KnownFinite)
            return QueueContinuationPrepareStatus::Deferred;
    }
    voice.target.programSemanticFingerprint =
        program.programSemanticFingerprint;
    voice.target.subjectId = cut.leaf.stableId;
    voice.target.occurrenceOrdinal = selectedPath[selectedCount - 1u];
    if (scheduleStartOffset > UINT64_MAX - row.QueuePayload().queueCompletionFrame) {
        return QueueContinuationPrepareStatus::Failed;
    }
#if defined(HARKEN_TEST_CORE_INJECTION)
    if (engine.queueContinuationFinalOnsetHookForTest != nullptr)
        engine.queueContinuationFinalOnsetHookForTest(engine, row.rootInstance);
#endif
    const std::uint64_t plannedStartFrame =
        row.QueuePayload().queueCompletionFrame + scheduleStartOffset;
    auto successorStartFrame = sourceAlreadyRetired
        ? std::max(QueueEarliestRetiredContinuationFrame(engine),
                   plannedStartFrame)
        : plannedStartFrame;
    if (sourceAlreadyRetired && IsStandaloneDirectQueue(row, program)) {
        // A projected transition can consume several queue versions and
        // cannot use the single-step signal lane. The consumer can retire
        // one extra page per block. Allow it to catch up before activation.
        const auto frontier = engine.timelinePool.ConsumerFrontier().load(std::memory_order_acquire);
        const auto now = engine.mixer.BlocksRendered();
        const auto block = engine.config.blockFrames;
        if (frontier < now) {
            const auto debt = now - frontier;
            if (now >= UINT64_MAX / block || debt >= UINT64_MAX / block - now)
                return QueueContinuationPrepareStatus::Deferred;
            successorStartFrame = std::max(successorStartFrame, (now + debt + 1) * block);
        }
    }
    const auto stopSlot = FindAuthoredStopOperation(engine, row.rootInstance);
    const auto stopAdmissionFrame = sourceAlreadyRetired
        ? std::max(QueueEarliestContinuationFrame(engine),
                   successorStartFrame)
        : successorStartFrame;
    if (stopSlot != UINT32_MAX && stopAdmissionFrame >=
            engine.authoredStopRoots[stopSlot].operation->Identity().stopFrame) {
        return QueueContinuationPrepareStatus::NaturalEnd;
    }
    const auto clipStatus = LimitInheritedNaturalClipDuration(engine, &preparedTree.Resource(),
        successorVoiceInstance, successorStartFrame, &voice.authoredDurationFrames);
    if (clipStatus == harken::NaturalClipStartStatus::Invalid) return QueueContinuationPrepareStatus::Failed;
    if (clipStatus == harken::NaturalClipStartStatus::Ended) return QueueContinuationPrepareStatus::NaturalEnd;
    if (sourceAlreadyRetired && (successorStartFrame >= engine.timelinePool.WindowEndFrame() ||
        !CanReachQueueStart(engine, successorStartFrame))) {
        return QueueContinuationPrepareStatus::Deferred;
    }
    const std::uint32_t sourceFadeFrames =
        transitionRule != nullptr && transitionRule->sourceFade.active != 0
            ? transitionRule->sourceFade.durationFrames
            : 0;
    const auto* inheritedFade = transitionRule == nullptr
        ? FindInheritedScheduleTargetFade(engine, row) : nullptr;
    if (inheritedFade != nullptr && successorStartFrame >= inheritedFade->envelopeEndFrame) inheritedFade = nullptr;
    const std::uint32_t targetFadeFrames =
        transitionRule != nullptr && transitionRule->targetFade.active != 0
            ? transitionRule->targetFade.durationFrames
            : 0;
    const bool sourceFadeActive =
        transitionRule != nullptr && transitionRule->sourceFade.active != 0;
    const bool targetFadeActive = inheritedFade != nullptr ||
        (transitionRule != nullptr && transitionRule->targetFade.active != 0);
    const std::uint64_t sourceFadeDuration = sourceFadeFrames;
    const bool naturalEnd = transitionRule != nullptr &&
        transitionRule->sourceExit ==
            harken::TransitionSourceExitV1::NaturalEnd;
    const bool sourceFadeRequired =
        transitionRule != nullptr && naturalEnd && sourceFadeFrames != 0;
    const std::uint8_t successorProgramPlane =
        row.QueuePayload().queueCurrentProgramPlane == 0 ? 1 : 0;
    harken::CurveLUT sourceFadeCurve{};
    harken::CurveLUT targetFadeCurve{};
    if (transitionRule != nullptr &&
        ((sourceFadeActive &&
          !BakeTransitionFadeCurve(
              program, transitionRule->sourceFade,
              &sourceFadeCurve)) ||
         (targetFadeActive &&
          !BakeTransitionFadeCurve(
              program, transitionRule->targetFade,
              &targetFadeCurve)))) {
        return QueueContinuationPrepareStatus::Failed;
    }
    if ((naturalEnd &&
         (row.QueuePayload().queueCompletionFrame < row.startFrame ||
          sourceFadeDuration >
              row.QueuePayload().queueCompletionFrame - row.startFrame)) ||
        (!naturalEnd &&
         sourceFadeDuration > UINT64_MAX - row.QueuePayload().queueCompletionFrame) ||
        targetFadeFrames > UINT64_MAX - successorStartFrame) {
        return QueueContinuationPrepareStatus::Failed;
    }
    const std::uint64_t successorAnchorFrame = sourceAlreadyRetired
        ? successorStartFrame
        : row.QueuePayload().queueCompletionFrame;
    const std::uint64_t successorScheduleOriginFrame = sourceAlreadyRetired
        ? successorStartFrame - scheduleStartOffset
        : row.QueuePayload().queueCompletionFrame;
    std::uint64_t successorZeroWorkCompletionFrame = 0;
    if (!ResolveZeroWorkCompletionFrame(
            materializedSchedule, successorScheduleOriginFrame,
            &successorZeroWorkCompletionFrame)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    const std::uint64_t sourcePhaseFrame = sourceAlreadyRetired
        ? successorStartFrame
        : naturalEnd
              ? row.QueuePayload().queueCompletionFrame - sourceFadeDuration
              : row.QueuePayload().queueCompletionFrame;
    QueueTransitionSourceSet sourceSet{};
    if (!sourceAlreadyRetired && transitionRule != nullptr &&
        !ResolveQueueTransitionSources(
            engine, row, naturalEnd, sourceFadeRequired,
            sourcePhaseFrame, &sourceSet)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    const std::uint32_t sourceControlCount = sourceSet.count;
    const bool sourceControlRequired = sourceControlCount != 0;
    const std::uint64_t sourceStopFrame = sourceAlreadyRetired
        ? successorStartFrame
        : naturalEnd ? row.QueuePayload().queueCompletionFrame
                     : row.QueuePayload().queueCompletionFrame + sourceFadeDuration;
    const std::uint64_t targetFadeEndFrame =
        inheritedFade != nullptr ? inheritedFade->envelopeEndFrame : successorStartFrame + targetFadeFrames;
    if (!sourceAlreadyRetired && row.queueDeferredNeedsFullPreparation &&
        (successorStartFrame >= engine.timelinePool.WindowEndFrame() ||
         (sourceControlRequired && sourceStopFrame >= engine.timelinePool.WindowEndFrame()))) {
        return QueueContinuationPrepareStatus::Deferred;
    }
    const std::uint64_t transitionEndFrame =
        std::max(sourceStopFrame, targetFadeEndFrame);
    const bool naturalEndPrelude =
        naturalEnd && sourceControlRequired &&
        sourcePhaseFrame < successorAnchorFrame;
    const bool delayedTargetLock =
        transitionRule != nullptr && !sourceControlRequired &&
        successorStartFrame > successorAnchorFrame;
    std::uint32_t successorCommandCount = 0;
    if (TimelineVoiceStartCommandBudget(voice, &successorCommandCount) != VN_OK) {
        return QueueContinuationPrepareStatus::Failed;
    }
    const std::uint32_t groupMemberCount = sourceControlCount + 1u;
    const std::uint32_t combinedCommandCount =
        successorCommandCount + sourceControlCount;
    const auto inWindow = [&](std::uint64_t frame) noexcept {
        return frame >= engine.timelinePool.WindowStartFrame() &&
               frame < engine.timelinePool.WindowEndFrame();
    };
    // A distant successor may enter the page window while every voice is
    // temporarily held by earlier arrivals. Retry before its first required event.
    const auto firstRequired = std::min(successorAnchorFrame, sourceControlRequired ? sourcePhaseFrame : successorStartFrame);
    if (row.queueDeferredNeedsFullPreparation &&
        firstRequired > QueueEarliestContinuationFrame(engine) &&
        (!HasUnclaimedRender(engine) || !engine.ledger.HasFreeEntry()))
        return QueueContinuationPrepareStatus::Deferred;
    if (!std::isfinite(voice.outputBusVolumeDb) ||
        !std::isfinite(voice.volumeDb) ||
        !std::isfinite(voice.pitchRatio) || voice.pitchRatio <= 0.0f ||
        !engine.buses.FindRef(voice.outputBusId).Valid() ||
        !inWindow(successorAnchorFrame) ||
        !inWindow(successorStartFrame) ||
        (sourceControlRequired &&
         (!inWindow(sourceStopFrame) ||
          (sourceFadeActive && !inWindow(sourcePhaseFrame)))) ||
        !engine.timelineArms.PrepareAvailable(groupMemberCount) ||
        groupMemberCount > engine.config.maxArmsPerGroup ||
        !engine.armGroups.PrepareAvailable(1u) ||
        !AtomicBatchFitsCapacities(engine, combinedCommandCount) ||
        (transitionRule != nullptr &&
         !engine.transitionInstances.PrepareAvailable(1))) {
        return QueueContinuationPrepareStatus::Failed;
    }
    if (!AdmitCommandBatch(engine, combinedCommandCount))
        return DeferQueueCommandBatch(row, transitionRule);
    if (PreflightTimelineVoiceStart(engine, voice) != VN_OK)
        return QueueContinuationPrepareStatus::Failed;

    PreparedQueueSuccessor successor{engine, row};
    PreparedTimelineStarts starts(engine);
    preparedTree.Attach(starts);
    if (preparedTree.scratch != nullptr &&
        (preparedTree.terminal.kind == harken::PlayableKindV1::Track ||
         preparedTree.terminal.kind == harken::PlayableKindV1::Segment)) {
        PreparedScheduleLeafStart leaf{};
        leaf.leaf = cut.leaf;
        if (!(packQueue ? preparedTree.PrepareLeaves(row.Invocation().packPlaybackView, &leaf, 1)
                        : preparedTree.PrepareLeaves(world, &leaf, 1)))
            return QueueContinuationPrepareStatus::Failed;
        successorVoiceInstance = preparedTree.leaves[0];
    }
    if (!starts.ReserveQueuePrograms(row, {sourceControlCount + 1u,
            sourceControlCount * (static_cast<std::uint32_t>(sourceFadeActive) + !naturalEnd) +
                1u + static_cast<std::uint32_t>(targetFadeActive)})) return QueueContinuationPrepareStatus::Failed;
    if (!successor.Begin(successorHasContinuation)) return QueueContinuationPrepareStatus::Failed;

    harken::OccurrenceKey successorKey{};
    successorKey.arrangingInstance = queueOwnerInstance;
    successorKey.clipId = cut.leaf.stableId;
    successorKey.occurrenceOrdinal =
        selectedPath[selectedCount - 1u];
    if (!engine.timelineOccurrences.Acquire(
            successorKey, &row.QueueFiling().queueSuccessorOccurrence)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    harken::PlayableProgramKey successorProgram{};
    successorProgram.kind = harken::PlayableKindV1::Sound;
    successorProgram.stableId = cut.leaf.stableId;
    successorProgram.world =
        packQueue ? row.Invocation().packLease.compositeGeneration : world.generation;
    successorProgram.runtimeSemanticFingerprint =
        cut.leaf.expectedProgramSemanticFingerprint;
    const harken::OccurrenceToken* progressOccurrence =
        successorHasContinuation ? &row.QueueFiling().queueSuccessorOccurrence : nullptr;
    const harken::PlayableProgramKey* completionProgram =
        successorHasContinuation ? &successorProgram : nullptr;
    harken::CapturedTimelineVoiceInstall captured;
    if (CaptureTimelineVoiceInstall(voice, &captured) != harken::PlayableStartStatus::Accepted) {
        return QueueContinuationPrepareStatus::Failed;
    }
    if (!preparedTree.PrepareMember()) {
        return QueueContinuationPrepareStatus::Failed;
    }
    const auto resetObservationCause = harken::ResetObservationCause(resetObservation);
    const TimelineVoiceInstallResult installed =
        InstallTimelineVoiceStart(
            engine, captured.Input(), successorVoiceInstance, successorStartFrame,
            queueOwnerInstance, row.rootInstance, progressOccurrence, completionProgram,
            harken::ParentAudioGroupRef{row.QueueFiling().queueDecision},
            static_cast<std::uint16_t>(sourceControlCount), nullptr, starts.At(0), nullptr,
            &preparedTree.Resource(), &preparedTree.Resource(),
            false, false, false, false, nullptr, {}, false, 0, &resetObservationCause);
    if (installed.status != VN_OK) return QueueContinuationPrepareStatus::Failed;
    row.QueueSuccessorLeaf() = cut.leaf;
    row.QueueFiling().queueSuccessorArm = installed.armToken;
    row.QueueFiling().queueMonitorSelection = installed.monitorSelection;
    row.QueuePayload().queueSuccessorRenderHandle = installed.renderHandle;
    row.QueuePayload().queueSuccessorTailFrames = installed.postSourceTailFrames;
    if (!preparedTree.BindMember(*starts.QueueBank(), 0, installed, captured, cut.leaf,
            successorStartFrame, row.QueueFiling().queueSuccessorOccurrence)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    row.QueueFiling().queueSuccessorSignalOnlyNoOverlap = successorHasContinuation &&
        installed.completionPredictability == harken::CompletionPredictability::SignalOnly;
    if (row.QueueFiling().queueSuccessorSignalOnlyNoOverlap) {
        if (program.transitionProgramIndex != UINT32_MAX) {
            return QueueContinuationPrepareStatus::Failed;
        }
        if (!successor.CancelDecision()) return QueueContinuationPrepareStatus::Failed;
    } else if (successorHasContinuation) {
        const harken::CompletionOwnerRef owner =
            harken::CompletionOwnerRef::Single(
                row.queueSuccessorDecision,
                installed.completionPredicate.playbackFactsRevision);
        harken::KnownCompletionPredicateV1 bound{};
        if (installed.completionPredictability !=
                harken::CompletionPredictability::KnownFinite ||
            !engine.timelineOccurrences.TryPinCompletionOwner(
                row.QueueFiling().queueSuccessorOccurrence, owner)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return QueueContinuationPrepareStatus::Failed;
        }
        row.QueuePayload().queueSuccessorOwner = owner;
        if (!harken::BindKnownCompletionPredicate(
                installed.completionPredicate, successorProgram, owner,
                &bound) ||
            !engine.ledger.BindCompletionMutation(
                starts.At(0)->ledgerSlot,
                {row.QueueFiling().queueSuccessorOccurrence, owner})) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return QueueContinuationPrepareStatus::Failed;
        }
        row.QueueFiling().queueSuccessorCompletion = bound;
    }
    engine.FindQueueProgramMember(starts.QueueBank(), 0)->nativeCompletion = row.QueueFiling().queueSuccessorCompletion;
    row.QueuePayload().queueSourceArm = {};
    row.QueueFiling().queueSourceControlArmCount = 0;
    row.ClearQueueSourcePrograms();
    row.QueueFiling().queueTransitionGroupArmCount = 0;
    row.QueueFiling().queueTransitionGroupArms.Clear();
    if (transitionRule != nullptr) {
        if (!engine.transitionInstances.Acquire(
                {sourceControlRequired ? sourcePhaseFrame
                                       : successorStartFrame,
                 (sourceControlRequired ? sourcePhaseFrame
                                        : successorStartFrame) /
                     engine.config.blockFrames,
                 engine.CaptureMonitorOwner(row.ownerInstance)},
                &row.QueueFiling().queueTransition) ||
            !engine.decisions.AttachTransitionGateBeforeCommit(
                row.QueueFiling().queueDecision, row.QueueFiling().queueTransition,
                (naturalEndPrelude || delayedTargetLock) ? 2u : 1u)) {
            return QueueContinuationPrepareStatus::Failed;
        }
        if (sourceControlRequired) {
            const std::uint64_t armDeadline =
                (sourcePhaseFrame / engine.config.blockFrames) *
                engine.config.blockFrames;
            for (std::uint32_t index = 0;
                 index < sourceControlCount; ++index) {
                const VnVoiceHandle handle = sourceSet.renderHandles[index];
                if (!starts.PrepareControlArm(
                        static_cast<std::uint32_t>(handle),
                        static_cast<std::uint32_t>(handle >> 32),
                        sourcePhaseFrame, armDeadline,
                        row.rootInstance, sourceSet.targets[index],
                        harken::ParentAudioGroupRef{row.QueueFiling().queueDecision},
                        static_cast<std::uint16_t>(index),
                        &row.QueueFiling().queueTransitionGroupArms[index])) {
                    return QueueContinuationPrepareStatus::Failed;
                }
                row.QueueFiling().queueSourceControlArmCount = index + 1u;
            }
            row.QueuePayload().queueSourceArm = row.QueueFiling().queueTransitionGroupArms[0];
        }
        row.QueueFiling().queueTransitionGroupArms[sourceControlCount] =
            row.QueueFiling().queueSuccessorArm;
        row.QueueFiling().queueTransitionGroupArmCount = sourceControlCount + 1u;
        if (!starts.PrepareArmGroup(
                row.QueueFiling().queueDecision, row.QueueFiling().queueTransitionGroupArms.data(),
                static_cast<std::uint16_t>(
                    row.QueueFiling().queueTransitionGroupArmCount),
                &row.QueueFiling().queueArmGroup)) {
            return QueueContinuationPrepareStatus::Failed;
        }
    } else {
        row.QueueFiling().queueTransitionGroupArms[0] = row.QueueFiling().queueSuccessorArm;
        row.QueueFiling().queueTransitionGroupArmCount = 1;
        if (!starts.PrepareArmGroup(
                row.QueueFiling().queueDecision, row.QueueFiling().queueTransitionGroupArms.data(), 1,
                &row.QueueFiling().queueArmGroup)) {
            return QueueContinuationPrepareStatus::Failed;
        }
    }
    successor.programsWritten = true;
    row.QueueFiling().queueSuccessorProgramPlane = successorProgramPlane;
    harken::TimelineProgramView& successorRuntime =
        row.QueueFiling().queueSuccessorProgramPlane == 0
            ? row.runtimeProgram
            : row.QueueRuntimeViews().queueSuccessorRuntimeProgram;
    harken::ProgramView& successorSchedule =
        row.QueueFiling().queueSuccessorProgramPlane == 0
            ? row.schedule
            : row.QueueFiling().queueSuccessorSchedule;
    const auto targetEventCount = 1u + static_cast<std::uint32_t>(targetFadeActive);
    auto successorPayloads = std::span{starts.QueueBank()->payloads}.first(targetEventCount);
    auto successorEvents = std::span{starts.QueueBank()->events}.first(targetEventCount);
    std::fill(successorPayloads.begin(), successorPayloads.end(), harken::TimelineEventPayload{});
    successorPayloads[0].kind = harken::TimelineEventKind::Start;
    successorPayloads[0].target = voice.target;
    std::fill(successorEvents.begin(), successorEvents.end(), harken::EventTemplate{});
    successorEvents[0].logicCommitSequence = row.QueuePayload().queueTicket;
    successorEvents[0].eventIndex = 0;
    successorEvents[0].transactionOrdinal = 0;
    successorEvents[0].subeventPhase = 20;
    successorEvents[0].payload = 0;
    std::uint32_t successorEventCount = 1;
    if (targetFadeActive) {
        auto& fade = successorPayloads[1];
        if (inheritedFade != nullptr) fade = *inheritedFade;
        fade.kind = harken::TimelineEventKind::Envelope;
        fade.envelopeDirection = harken::TimelineEnvelopeDirection::FadeIn;
        fade.envelopeIndex = 0;
        fade.target = voice.target;
        fade.envelopeStartFrame = inheritedFade != nullptr ? inheritedFade->envelopeStartFrame : successorStartFrame;
        fade.envelopeEndFrame = targetFadeEndFrame;
        fade.envelopeCurve = inheritedFade != nullptr ? inheritedFade->envelopeCurve : &targetFadeCurve;
        auto& event = successorEvents[1];
        event.logicCommitSequence = row.QueuePayload().queueTicket;
        event.eventIndex = 1;
        event.transactionOrdinal = 0;
        event.subeventPhase = 30;
        event.payload = 1;
        successorEventCount = 2;
    }
    successorRuntime = {};
    successorRuntime.generation = successorVoiceInstance;
    successorRuntime.payloads = successorPayloads.data();
    successorRuntime.payloadCount = successorEventCount;
    const harken::PlayableInstanceView instance =
        engine.playableInstances.Classify(row.rootInstance);
    successorSchedule = {};
    successorSchedule.ownerInstance = row.rootInstance;
    successorSchedule.ownerInstanceScheduleEpoch =
        instance.scheduleEpoch;
    successorSchedule.transactionId = row.QueuePayload().queueTicket;
    successorSchedule.entryAnchorFrame = successorStartFrame;
    successorSchedule.events = successorEvents.data();
    successorSchedule.eventCount = successorEventCount;
    successorSchedule.runtimeProgram = {
        successorVoiceInstance, &successorRuntime};
    successorSchedule.armToken = row.QueueFiling().queueSuccessorArm;
    if (sourceControlRequired) {
        if (!PrepareQueueSourcePrograms(row, *starts.QueueBank(), 1, successorEventCount,
                sourceControlCount,
                sourceControlCount * (static_cast<std::uint32_t>(sourceFadeActive) + !naturalEnd))) {
            return QueueContinuationPrepareStatus::Failed;
        }
        std::uint32_t sourceEventCount = 0;
        for (std::uint32_t sourceIndex = 0;
             sourceIndex < sourceControlCount; ++sourceIndex) {
            const std::uint32_t sourceEventBase = sourceEventCount;
            const harken::TimelineArmToken arm =
                row.QueueFiling().queueTransitionGroupArms[sourceIndex];
            const harken::TimelineSemanticTarget& target =
                sourceSet.targets[sourceIndex];
            if (sourceFadeActive) {
                const std::uint32_t fadeIndex = sourceEventCount++;
                auto& fade = row.QueueRuntimeViews().queueSourcePayloads[fadeIndex];
                fade.kind = harken::TimelineEventKind::Envelope;
                fade.envelopeDirection =
                    harken::TimelineEnvelopeDirection::FadeOut;
                fade.reserved = harken::kTimelineEventTransientControlArm;
                fade.envelopeIndex = 1;
                fade.target = target;
                fade.envelopeStartFrame = sourcePhaseFrame;
                fade.envelopeEndFrame = sourceStopFrame;
                fade.envelopeCurve =
                    &sourceFadeCurve;
                fade.authoredFadeOutCandidate = true;
                auto& event = row.QueueRuntimeViews().queueSourceEvents[fadeIndex];
                event.logicCommitSequence = row.QueuePayload().queueTicket;
                event.eventIndex = fadeIndex;
                event.transactionOrdinal = sourceIndex;
                event.payload = fadeIndex - sourceEventBase;
                event.subeventPhase = 30;
                event.authoredFadeOutCandidate = true;
                event.armToken = arm;
            }
            if (!naturalEnd) {
                const std::uint32_t stopIndex = sourceEventCount++;
                auto& stop = row.QueueRuntimeViews().queueSourcePayloads[stopIndex];
                stop.kind = harken::TimelineEventKind::Stop;
                stop.controlCause = harken::ResetObservationCause(resetObservation);
                stop.reserved = harken::kTimelineEventTransientControlArm;
                stop.target = target;
                stop.envelopeEndFrame = sourceStopFrame;
                stop.authoredFadeOutCandidate = sourceFadeActive;
                auto& stopEvent = row.QueueRuntimeViews().queueSourceEvents[stopIndex];
                stopEvent.frameOffsetFromEntry =
                    sourceStopFrame - sourcePhaseFrame;
                stopEvent.logicCommitSequence = row.QueuePayload().queueTicket;
                stopEvent.eventIndex = stopIndex;
                stopEvent.transactionOrdinal = sourceIndex;
                stopEvent.subeventPhase = 50;
                stopEvent.payload = stopIndex - sourceEventBase;
                stopEvent.authoredFadeOutCandidate = sourceFadeActive;
                stopEvent.armToken = arm;
            }
            harken::TimelineProgramView& runtime =
                row.QueueRuntimeViews().queueSourceRuntimePrograms[sourceIndex];
            runtime.generation = row.rootInstance;
            runtime.payloads =
                row.QueueRuntimeViews().queueSourcePayloads.data() + sourceEventBase;
            runtime.payloadCount = sourceEventCount - sourceEventBase;
            harken::ProgramView& schedule =
                row.QueueRuntimeViews().queueSourceSchedules[sourceIndex];
            schedule.ownerInstance = row.rootInstance;
            schedule.ownerInstanceScheduleEpoch = instance.scheduleEpoch;
            schedule.transactionId = row.QueuePayload().queueTicket;
            schedule.entryAnchorFrame = sourcePhaseFrame;
            schedule.events = row.QueueRuntimeViews().queueSourceEvents.data() + sourceEventBase;
            schedule.eventCount = sourceEventCount - sourceEventBase;
            schedule.runtimeProgram = {row.rootInstance, &runtime};
            schedule.armToken = arm;
        }
        row.QueueRuntimeViews().queueSourceRuntimeProgram = {};
        row.QueueRuntimeViews().queueSourceRuntimeProgram.generation = row.rootInstance;
        row.QueueRuntimeViews().queueSourceRuntimeProgram.payloads =
            row.QueueRuntimeViews().queueSourcePayloads.data();
        row.QueueRuntimeViews().queueSourceRuntimeProgram.payloadCount = sourceEventCount;
        row.QueueFiling().queueSourceSchedule = {};
        row.QueueFiling().queueSourceSchedule.ownerInstance = row.rootInstance;
        row.QueueFiling().queueSourceSchedule.ownerInstanceScheduleEpoch =
            instance.scheduleEpoch;
        row.QueueFiling().queueSourceSchedule.transactionId = row.QueuePayload().queueTicket;
        row.QueueFiling().queueSourceSchedule.entryAnchorFrame =
            sourcePhaseFrame;
        row.QueueFiling().queueSourceSchedule.events = row.QueueRuntimeViews().queueSourceEvents.data();
        row.QueueFiling().queueSourceSchedule.eventCount = sourceEventCount;
        row.QueueFiling().queueSourceSchedule.runtimeProgram = {
            row.rootInstance, &row.QueueRuntimeViews().queueSourceRuntimeProgram};
        row.QueueFiling().queueSourceSchedule.armToken = row.QueuePayload().queueSourceArm;
    }
    if (!starts.PrepareQueueProgram(successorSchedule)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    for (std::uint32_t index = 0; index < sourceControlCount; ++index) {
        if (!starts.PrepareQueueProgram(row.QueueRuntimeViews().queueSourceSchedules[index])) {
            return QueueContinuationPrepareStatus::Failed;
        }
    }
    if ((sourceControlCount != 0 && !FreezeQueueAggregate(*starts.QueueBank(),
            row.QueueFiling().queueSourceSchedule, 1, sourceControlCount)) ||
        !BindQueueSuccessorPrograms(row.QueueFiling(), *starts.QueueBank(), 0, 1)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    starts.QueueBank()->transition = row.QueueFiling().queueTransition;
    if (sourceControlCount != 0) {
        std::array<harken::CommandRecord,
                   harken::kMaxKnownScheduleLeaves> commands{};
        for (std::uint32_t index = 0;
             index < sourceControlCount; ++index) {
            harken::CommandRecord& command = commands[index];
            const harken::TimelineArmToken arm =
                row.QueueFiling().queueTransitionGroupArms[index];
            const VnVoiceHandle handle = sourceSet.renderHandles[index];
            command.opcode = harken::kOpcodePlay;
            command.payload.play.batch.batchVersion =
                harken::kPlayLedBatchVersion;
            command.payload.play.batch.batchKind =
                harken::PlayLedBatchKind::TimelineControlArm;
            command.payload.play.batch.batchCommandCount =
                1;
            command.payload.play.batch.armToken =
                (static_cast<std::uint64_t>(arm.generation) << 32) |
                arm.slot;
            command.payload.play.handle = handle;
            command.payload.play.sourceIdentity = handle;
        }
        for (std::uint32_t index = 0; index < sourceControlCount; ++index) {
            if (!starts.AddCommand(commands[index])) {
                return QueueContinuationPrepareStatus::Failed;
            }
        }
    }

    bool backpressure = false;
    if (!starts.ReserveCommands(&backpressure))
        return backpressure ? DeferQueueCommandBatch(row, transitionRule) : QueueContinuationPrepareStatus::Failed;
    harken::ScheduleGroupSliceInput group{};
    group.executeFrame = naturalEndPrelude
        ? sourcePhaseFrame
        : successorAnchorFrame;
    group.decision = row.QueueFiling().queueDecision;
    group.members = row.QueueFiling().queueTransitionGroupArms.data();
    group.memberCount = row.QueueFiling().queueTransitionGroupArmCount;
    group.sourceControlCount =
        static_cast<std::uint16_t>(sourceControlCount);
    if (!starts.PrepareGroup(group)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    if (naturalEndPrelude || delayedTargetLock) {
        harken::ScheduleGroupSliceInput second = group;
        second.executeFrame = naturalEndPrelude
            ? successorAnchorFrame : successorStartFrame;
        second.sliceIndex = 1;
        if (!starts.PrepareGroup(second)) {
            return QueueContinuationPrepareStatus::Failed;
        }
    }
    if (!starts.FinalizeQueuePlacement()) {
        return QueueContinuationPrepareStatus::Failed;
    }
    std::uint32_t page = 0;
    if (!engine.timelinePool.PageForFrame(successorAnchorFrame, &page)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    const harken::HorizonPageHeader* header =
        engine.timelinePool.Page(page);
    if (header == nullptr || header->pageGeneration == 0 ||
        header->pageGeneration > UINT32_MAX || page == UINT32_MAX) {
        return QueueContinuationPrepareStatus::Failed;
    }
    row.QueuePayload().queuePreparedPages = {
        page + 1u, static_cast<std::uint32_t>(header->pageGeneration)};
    harken::ConditionalQueuePrepareRequest prepare{};
    prepare.expectedCurrentVersion = current.version;
    prepare.rootDecision = row.QueueFiling().queueDecision;
    prepare.expectedCurrentOccurrence = row.QueuePayload().queueCurrentOccurrence;
    prepare.successorOccurrence = row.QueueFiling().queueSuccessorOccurrence;
    AttachQueueCurrentCompletion(
        row,
        row.QueuePayload().queueCurrentCompletion,
        row.QueuePayload().queueCurrentCompositeOwner.Valid()
            ? harken::CompletionOwnerRef::Composite(
                  row.QueuePayload().queueCurrentCompositeOwner, 1)
            : row.QueuePayload().queueCurrentCompletion.owner,
        prepare);
    prepare.next = next;
    AttachQueueProjection(engine, prepare);
    if (sourceAlreadyRetired) {
        prepare.retiredSource = retiredSource;
    }
    harken::PreparedQueueConditionalV1 preparedConditional;
    auto& original = starts.QueueBank()->chain.original;
    auto queueUse = engine.UseDeferredQueueRows(&row);
    bool conditionalReady = false;
    if (row.QueuePayload().queuePreparingFollowing != nullptr) {
        harken::QueueInstanceTable::ContinuationSourceBinding source;
        conditionalReady = engine.originalSourceSubmissions.ProveQueueContinuationSource(row.arm,
                engine.timelineOccurrences, row.QueuePayload().queueCurrentOccurrence, &source) &&
            engine.timelineArms.PinFrontierReader(row.arm, &starts.QueueBank()->chain.sourceReader) &&
            engine.queueInstances.PrepareFollowingConditional(row.queueInstance, prepare,
                row.QueuePayload().queuePreparingFollowing->chain.original, source, &preparedConditional,
                engine.originalQueueLifetimeHolders[row.queueInstance.slot], &original);
    } else {
        conditionalReady = engine.queueInstances.PrepareConditional(row.queueInstance, prepare,
            &preparedConditional, engine.originalQueueLifetimeHolders[row.queueInstance.slot], &original);
    }
    if (!conditionalReady || !engine.queueInstances.CommitPreparedConditional(
            &preparedConditional, &row.QueueFiling().queueConditional)) {
        if (preparedConditional.Valid() && !engine.queueInstances.CancelPreparedConditional(&preparedConditional))
            engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return QueueContinuationPrepareStatus::Failed;
    }
    row.QueueFiling().queueTransitionEndFrame = sourceControlRequired
        ? transitionEndFrame
        : targetFadeEndFrame;
    const auto* parent = engine.ResolvePlayableService(row.parentService);
    const bool nestedSound = parent != nullptr && (row.ordinaryLifecycleOwned || parent->variableControlInstance.Valid() || parent->queueMode) &&
        selectedKind == harken::PlayableKindV1::Sound && program.transitionProgramIndex == UINT32_MAX;
    // A target that inherits a fade must publish the envelope with its start.
    if (transitionRule == nullptr && inheritedFade == nullptr && (!nestedVariableControlQueue || nestedSound) &&
        !row.queueParentInstance.Valid() &&
        !row.QueueFiling().queueSuccessorSignalOnlyNoOverlap && !materializedSchedule.hasZeroWorkCompletion &&
        harken::IsBoundKnownCompletionPredicate(row.QueuePayload().queueCurrentCompletion) &&
        !row.QueuePayload().queueCurrentCompositeOwner.Valid() && starts.QueueBank()->programCount == 1)
        starts.PublishQueueOnInstallation();
    if (!preparedTree.BindPrograms(*starts.QueueBank(), 1, successorStartFrame,
            materializedSchedule.hasZeroWorkCompletion, successorZeroWorkCompletionFrame) ||
        !successor.Commit(starts, &preparedTree)) return QueueContinuationPrepareStatus::Failed;
    row.QueueNextState() = next;
    if (!successorHasContinuation && selectedKind == harken::PlayableKindV1::Sound)
        row.QueuePayload().preparedTerminalRender = installed.renderHandle;
    row.QueueFiling().queueSuccessorHasZeroWorkCompletion = materializedSchedule.hasZeroWorkCompletion;
    row.QueueFiling().queueSuccessorZeroWorkCompletionFrame = successorZeroWorkCompletionFrame;
    return QueueContinuationPrepareStatus::Prepared;
}

void PrepareQueueLookahead(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    const harken::PlayableWorldViewV1& world, const harken::ContainerProgramViewV3& program) noexcept {
    if (!row.queueMode || row.QueuePayload().queuePreparingFollowing != nullptr ||
        row.queueParentInstance.Valid() || row.variableControlInstance.Valid() ||
        program.transitionProgramIndex != UINT32_MAX ||
        row.queueAbortRequested || row.phase == harken::EnginePlayableStartPhase::Cancelling ||
        row.QueuePayload().queueLookaheadRollbackOccurrence.generation != 0) return;
    if (row.queueInstance.slot < engine.originalQueueReplacementHolders.size()) {
        const auto& selected = engine.originalQueueReplacementHolders[row.queueInstance.slot];
        if (selected.phase != harken::Engine::OriginalQueueReplacementHolder::Phase::Empty &&
            selected.queue.generation == row.queueInstance.generation &&
            engine.ResolvePlayableService(selected.service) == &row &&
            SameCanonicalDecision(selected.decisions[1], row.QueueFiling().queueDecision) && !selected.sourceClockBound)
            return;
    }
    // A selected Source must have its real anchor before followers freeze its completion.
    const auto* controller = engine.ResolvePlayableService(row.parentService);
    if (row.parentService.Valid() &&
        ((!row.ordinaryLifecycleOwned && !(controller && (controller->variableControlInstance.Valid() || controller->queueMode))) ||
         row.QueueSuccessorLeaf().kind != harken::PlayableKindV1::Sound ||
         !row.queueSuccessorDecision.Valid())) return;
    if (!RecordQueueChainFuture(engine, row)) return;
    auto* tail = row.QueueFiling().queueSuccessorProgramBank;
    const bool direct = IsStandaloneDirectQueue(row, program);
    // A Reset action needs a private replacement before invalidating
    // the old choice. Only emitter-addressable queues in an action
    // world can be targeted. Other Direct queues can refill on release.
    const auto& key = row.QueueCheckpointKey();
    const bool resettable = key.emitterSlot != UINT32_MAX && key.emitterGeneration != 0 &&
        (row.Invocation().packLease.leaseToken != 0 ||
         (key.world == engine.variables.CurrentWorldGeneration() && engine.variables.ActionProgramCount() != 0));
    std::uint32_t ahead = 0;
    while (tail->chain.following != nullptr) {
        tail = tail->chain.following;
        ++ahead;
    }
    auto limit = AvailableUnclaimedRenders(engine);
    auto horizon = engine.timelinePool.WindowEndFrame();
    if (row.parentService.Valid()) {
        // Account for both live siblings and a temporarily silent discrete side.
        // One branch must not consume every render slot before the others refill.
        const auto capacity = engine.voices.RenderCapacity();
        auto branchBudget = capacity;
        std::uint32_t lanes = 1;
        auto parent = row.parentService;
        for (std::size_t n = 0; parent.Valid() && n < engine.playableServices.size(); ++n) {
            const auto* service = engine.ResolvePlayableService(parent);
            if (service == nullptr) return;
            if (service->variableControlInstance.Valid()) {
                lanes = std::max(lanes, service->scheduleLeafCount);
                const auto* control = ResolveVariableControlProgram(engine, *service);
                if (control == nullptr) return;
                const auto branches = service->variableControlChildWeightCount +
                    static_cast<std::uint32_t>(control->discreteRowCount != 0);
                if (branches > 1) branchBudget /= branches;
            }
            parent = service->parentService;
        }
        const auto share = std::min(branchBudget, capacity / lanes);
        const auto reserved = ahead + 2u; // Current, successor and attached followers.
        if (reserved >= share) return;
        limit = std::min(limit, share - reserved);
        const auto anchor = std::max({row.startFrame, QueueEarliestContinuationFrame(engine), row.QueuePayload().queueCompletionFrame});
        // Cover a start and the input-cut/acknowledgement round trip without
        // freezing a mutable branch through the entire scheduling window.
        const auto followupBlocks = std::max<std::uint64_t>(3, engine.timelinePool.PublishLeadQuanta() + 1);
        const auto lead = followupBlocks * engine.config.blockFrames;
        if (anchor <= UINT64_MAX - lead) horizon = std::min(horizon, anchor + lead);
    }
    for (std::uint32_t count = 0; count < limit; ++count) {
        const auto& source = tail->chain;
        const auto available = AvailableUnclaimedRenders(engine);
        if (available == 0) break;
        if (!source.recorded || !source.original.Valid() || !source.successorDecision.Valid() ||
            !harken::IsBoundKnownCompletionPredicate(source.completion) ||
            source.completion.absoluteLogicalCompleteFrame >= horizon) break;
        harken::EffectiveQueueState reset{}, next{}, current = source.next;
        const harken::ContainerChildProgramViewV2* child = nullptr;
        harken::PlayableRefV1 terminal{};
        harken::QueueSequenceStepStatus status{};
        if (!ResolveSharedQueueFrontier(engine, program, row.QueueRandomSeed(),
                program.mode == harken::ContainerModeV1::RandomQueue, &current, &reset, &next, &child, &status) ||
            status != harken::QueueSequenceStepStatus::Successor ||
            !ResolveSharedContainerChild(row.queueWorldUsesCurrentAuthority
                    ? harken::PlayableExecutionAuthority::Current(world)
                    : row.Invocation().packLease.leaseToken != 0
                        ? harken::PlayableExecutionAuthority::Pack(row.Invocation().packPlaybackView)
                        : harken::PlayableExecutionAuthority::Frozen(row.QueueWorld()),
                program, next.currentChildOrdinal, &child) || child == nullptr ||
            !ResolveQueueSound(row, world, program, child, terminal)) break;
        // Direct lookahead resolves aliases by program and cycle in
        // PrepareQueueContinuationReady, just like the first handoff.
        if (!direct && terminal.stableId == source.leaf.stableId && source.next.cycleOrdinal == next.cycleOrdinal) break;
        if (available == 1 && (!direct || resettable)) {
            harken::EffectiveQueueState following{};
            if ((!row.HasFixedQueueStart() && !row.parentService.Valid()) ||
                ResolveQueueStep(engine, program, row.QueueRandomSeed(), next, &following) !=
                    harken::QueueSequenceStepStatus::NaturalEnd) break;
        }
        const auto previousResult = row.Invocation().actionTerminalResult;
        const auto previousReason = row.Invocation().actionTerminalReason;
        harken::EngineQueueProgramBank* following = nullptr;
        {
            ScopedQueueFollowingCursor cursor(row, *tail);
            const auto result = PrepareQueueContinuationReady(engine, world, program, row);
            if (result == QueueContinuationPrepareStatus::Prepared && RecordQueueChainFuture(engine, row)) {
                following = row.QueueFiling().queueSuccessorProgramBank;
            } else {
                // An optional private suffix may refuse capacity without invalidating
                // the already-published prefix. Its rollback still owns every resource.
                if (row.QueuePayload().queueAbortedSuccessorOccurrence.generation != 0 &&
                    !TryReleaseOccurrenceAfterFence(engine, row.QueuePayload().queueAbortedSuccessorOccurrence, 0))
                    row.QueuePayload().queueLookaheadRollbackOccurrence = row.QueuePayload().queueAbortedSuccessorOccurrence;
                if (result == QueueContinuationPrepareStatus::Prepared) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            }
        }
        if (following == nullptr) {
            if (!engine.runtimeRecreateRequired) {
                row.Invocation().actionTerminalResult = previousResult;
                row.Invocation().actionTerminalReason = previousReason;
            }
            break;
        }
        tail->chain.following = following;
        tail = following;
    }
}

QueueContinuationPrepareStatus ValidateQueueSuccessorTarget(
    harken::Engine& engine, const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    harken::EnginePlayableServiceRow& row,
    const harken::EffectiveQueueState& next) noexcept {
    const bool packQueue =
        !row.queueWorldUsesCurrentAuthority && row.Invocation().packLease.leaseToken != 0;
    const auto authority = packQueue
        ? harken::PlayableExecutionAuthority::Pack(row.Invocation().packPlaybackView)
        : row.queueWorldUsesCurrentAuthority
            ? harken::PlayableExecutionAuthority::Current(world)
            : harken::PlayableExecutionAuthority::Frozen(row.QueueWorld());
    const harken::ContainerChildProgramViewV2* selectedChild = nullptr;
    if (!ResolveSharedContainerChild(
            authority, program, next.currentChildOrdinal, &selectedChild)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    const auto selectedKind = selectedChild->playable.kind;
    const auto timingHintKind = selectedChild->timingHint.kind;
    if (selectedKind == harken::PlayableKindV1::Track ||
        selectedKind == harken::PlayableKindV1::Segment) {
        if (timingHintKind !=
            harken::ChildTimingHintKindV2::ScheduleReference) {
            return QueueContinuationPrepareStatus::Failed;
        }
        row.queueDeferredNeedsFullPreparation = true;
        return QueueContinuationPrepareStatus::Deferred;
    }
    if (selectedKind == harken::PlayableKindV1::Sound) {
        if (timingHintKind != harken::ChildTimingHintKindV2::InlineSound &&
            timingHintKind != harken::ChildTimingHintKindV2::Unknown) {
            return QueueContinuationPrepareStatus::Failed;
        }
    } else if (selectedKind == harken::PlayableKindV1::Container) {
        if (timingHintKind != harken::ChildTimingHintKindV2::Unknown) {
            return QueueContinuationPrepareStatus::Failed;
        }
        // The selected ordinal ends at a subtree, not at a Sound property cut.
        // Its complete path is validated when the subtree can be prepared.
        row.queueDeferredNeedsFullPreparation = true;
        return QueueContinuationPrepareStatus::Deferred;
    } else {
        return QueueContinuationPrepareStatus::Failed;
    }
    std::array<std::uint32_t, harken::kSelectionPathNodeCapacity> selected{};
    const bool nested = !HasAuthoredQueueRoot(row, program) && (row.queueParentInstance.Valid() ||
        (row.parentService.Valid() && row.queueMode) ||
        (row.variableControlInstance.Valid() && row.variableControlNestedContainerCount != 0));
    const std::uint32_t selectedCount = nested ? row.selectionCount : 1u;
    if (selectedCount == 0 || selectedCount > selected.size() ||
        (nested && selectedCount < 2)) return QueueContinuationPrepareStatus::Failed;
    for (std::uint32_t index = 0; index + 1u < selectedCount; ++index) {
        selected[index] = row.selectionPath[index].childOrdinal;
    }
    selected[selectedCount - 1u] = next.currentChildOrdinal;
    const harken::ResolvedPlayablePropertyCutStatusV1 cutStatus =
        packQueue
            ? engine.playablePropertyCutScratch.Resolve(
                  row.Invocation().packPlaybackView, row.root, selected.data(), selectedCount)
            : engine.playablePropertyCutScratch.Resolve(
                  world, row.root, selected.data(), selectedCount);
    if (cutStatus != harken::ResolvedPlayablePropertyCutStatusV1::Ok) {
        return QueueContinuationPrepareStatus::Failed;
    }
    const harken::ResolvedPlayablePropertyCutViewV1& cut =
        engine.playablePropertyCutScratch.View();
    if (packQueue) {
        row.queueDeferredNeedsFullPreparation = true;
        return QueueContinuationPrepareStatus::Deferred;
    }
    harken::TimelineVoiceInstallDesc voice{};
    if (BuildTimelineVoiceInstallFromCut(engine, cut, &voice, nullptr, true) !=
        harken::PlayableStartStatus::Accepted) {
        return QueueContinuationPrepareStatus::Failed;
    }
    row.queueDeferredNeedsFullPreparation = true;
    return QueueContinuationPrepareStatus::Deferred;
}

bool ValidateRetiredQueueSingleCurrent(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, const harken::RetiredQueueSourceProof& retired) noexcept {
    const auto observed = row.scheduleSourceSyncOwner.Valid() &&
        engine.scheduleSourceServicePhase == harken::EngineScheduleSourceServicePhase::Settling
        ? engine.scheduleSourceObservedAudioSequence : engine.mixer.BlocksRendered();
    if (row.scheduleLeafCount != 0 || row.QueuePayload().queueCurrentScheduleLeafCount > 1u ||
        row.QueuePayload().queueCurrentCompositeOwner.Valid() || row.memberRelationCount != 0 ||
        engine.FindLogicalPlayableMember(row.scheduleStorageBase) != nullptr ||
        !row.arm.Valid() || row.renderHandle == 0 ||
        !harken::Engine::SameOriginalSingleArm(retired.sourceArm, row.arm) ||
        retired.sourceRenderHandle != row.renderHandle ||
        retired.logicalCompletionSequence == 0 || retired.logicalCompletionSequence > observed ||
        retired.tombstoneAudioSequence == 0 || retired.tombstoneAudioSequence >= observed ||
        !row.releaseObserver.Valid() || !engine.voices.ReleaseObserved(row.releaseObserver) ||
        TimelineArmHasStorageReaders(engine, row.arm)) return false;
    harken::TimelineArmObservation actual{};
    if ((!engine.timelineArms.Observe(row.arm, &actual) &&
         !RestoreDeferredQueueSourceObservation(engine, row, &actual)) ||
        actual.state != harken::ArmState::Tombstoned || actual.startedBlockSequence == 0 ||
        actual.startedBlockSequence > retired.logicalCompletionSequence ||
        actual.logicalCompletionSequence != retired.logicalCompletionSequence ||
        actual.tombstoneAudioSequence != retired.tombstoneAudioSequence) return false;
    const auto& completion = row.QueuePayload().queueCurrentCompletion;
    // Signal-only Sound waits for the actual arm receipt and physical release
    // validated above. It has no predicted progress to reconcile.
    if (!harken::IsBoundKnownCompletionPredicate(completion))
        return row.queueSignalOnlyNoOverlap && row.controlLifecycle == harken::PlayableControlLifecycle::Active;

    // For a source with an armed prediction, also reconcile its occurrence.
    const auto sameOccurrence = [](auto left, auto right) noexcept {
        return left.generation != 0 && left.slot == right.slot && left.generation == right.generation;
    };
    harken::CompletionOwnerRef owner{};
    const auto* progress = engine.timelineOccurrences.CompletionProgressOf(completion.occurrence);
    harken::CompletionProgressSnapshot snapshot{};
    return completion.renderGeneration == row.arm.renderGeneration &&
        (sameOccurrence(completion.occurrence, row.QueuePayload().queueCurrentOccurrence) ||
         sameOccurrence(completion.occurrence, row.QueuePayload().queueRetiringOccurrence)) &&
        engine.timelineOccurrences.CaptureCompletionOwner(completion.occurrence, &owner) &&
        harken::SameCompletionOwner(owner, completion.owner) && progress != nullptr &&
        harken::CaptureCompletionProgressExact(*progress, completion.occurrence,
            completion.renderGeneration, &snapshot) &&
        snapshot.playbackFactsRevision == completion.playbackFactsRevision &&
        snapshot.logicalOutputFramesProduced >= completion.progressBaselineOutputFrames &&
        snapshot.logicalOutputFramesProduced - completion.progressBaselineOutputFrames ==
            completion.totalLogicalOutputFrames &&
        snapshot.completedThroughBlockSequence > completion.progressBaselineCompletedThroughBlockSequence &&
        snapshot.completedThroughBlockSequence >= retired.logicalCompletionSequence &&
        snapshot.completedThroughBlockSequence <= observed;
}

bool PrepareQueueMixedCurrentRetirement(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, const harken::RetiredQueueSourceProof& retired,
    OrdinaryRetirementReservation& retiring) noexcept {
    if (!row.queueMode || !row.HasFeatureArrays() || row.variableControlInstance.Valid() ||
        row.queueContinuationPrepared || row.queueArrivalDecision.Valid() ||
        row.QueuePayload().canonicalInitialQueueDecision.Valid() ||
        row.QueuePayload().privateInitialQueueCurrent != nullptr ||
        (row.QueueFiling().queueDecision.Valid() && row.QueueFiling().queueDecisionCommitted) ||
        row.QueueFiling().queueSuccessorProgramBank != nullptr ||
        PlayableMemberStorageHasReaders(engine, row)) return false;
    const auto observed = engine.mixer.BlocksRendered();
    const auto count = std::max(1u, row.scheduleLeafCount);
    const auto bases = StorageBasesForRow(engine, row);
    if (row.scheduleStorageBase != bases.member || count > row.members.size()) return false;
    const bool singleCurrent = row.scheduleLeafCount == 0 && engine.FindPlayableMember(row, 0) == nullptr;
    if (singleCurrent) {
        if (!ValidateRetiredQueueSingleCurrent(engine, row, retired)) return false;
    } else if (count == 1) {
        harken::RetiredQueueSourceProof proof{};
        if (!CaptureRetiredQueueSourceProof(engine, row, &proof)) return false;
    }
    for (std::uint32_t index = 0; !singleCurrent && index < count; ++index) {
        const auto* record = engine.FindPlayableMember(row, index);
        if (record == nullptr) return false;
        const auto& source = record->completion;
        if (source.leafInstance == 0 || source.leafEpoch == 0 || !source.resourcesRetired ||
            source.source.Valid() || source.completedSource.kind != harken::SourceTerminalKind::Natural ||
            source.sourceRender != record->render ||
            !harken::Engine::SameOriginalSingleArm(source.sourceStartArm, record->arm) ||
            source.sourceCompletionSequence == 0 || source.sourceCompletionSequence > observed ||
            source.sourceReleaseSequence == 0 || source.sourceReleaseSequence >= observed ||
            source.sourceArmTombstoneSequence == 0 || source.sourceArmTombstoneSequence >= observed ||
            !record->release.Valid() || !engine.voices.ReleaseObserved(record->release) ||
            TimelineArmHasStorageReaders(engine, record->arm)) return false;
    }
    auto* bank = row.QueuePayload().queueCurrentProgramBank;
    if (bank != nullptr && (!bank->occupied || !bank->published ||
            engine.OriginalQueueBankHolderFor(bank) == nullptr)) return false;
    if (!retiring.Prepare(row, OrdinaryOutgoingSubtree(engine, row, row.ownerInstance))) return false;
    auto& source = engine.ordinaryRetiringSources[retiring.slot];
    try { source.queueCurrent = std::make_unique<harken::EngineOrdinaryRetiringSource::QueueCurrent>(); }
    catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
    auto& queue = *source.queueCurrent;
    queue.bank = bank;
    queue.decision = row.QueueFiling().queueDecision;
    queue.completion = row.QueuePayload().queueCurrentCompletion;
    queue.render = row.renderHandle;
    queue.retiringOccurrence = row.QueuePayload().queueRetiringOccurrence;
    queue.retiringOwner = row.QueuePayload().queueRetiringOwner;
    source.parentOccurrence = row.QueuePayload().queueCurrentOccurrence;
    source.compositeOwner = row.QueuePayload().queueCurrentCompositeOwner;
    source.ownsScheduleResources = source.compositeOwner.Valid();
    const auto sameOccurrence = [](auto left, auto right) noexcept {
        return left.generation != 0 && left.slot == right.slot && left.generation == right.generation;
    };
    if (sameOccurrence(source.parentOccurrence, queue.retiringOccurrence)) queue.retiringOccurrence = {};
    auto resource = source.firstLeafResource;
    for (std::uint32_t index = 0; index < source.leafCount; ++index) {
        auto& leaf = engine.ordinaryRetiringLeaves[resource];
        if (source.ownsScheduleResources) {
            const auto& member = engine.ReadPlayableMember(bases.member + index);
            leaf.occurrence = member.occurrence;
            leaf.completion = member.nativeCompletion;
        }
        if (sameOccurrence(leaf.occurrence, source.parentOccurrence) ||
            sameOccurrence(leaf.occurrence, queue.retiringOccurrence)) leaf.occurrence = {};
        resource = leaf.nextResource;
    }
    return true;
}

bool CommitQueueMixedCurrentRetirement(harken::Engine& engine,
    harken::EnginePlayableServiceRow& row, OrdinaryRetirementReservation& retiring) noexcept {
    if (retiring.slot == UINT32_MAX || engine.ordinaryRetiringSources[retiring.slot].queueCurrent == nullptr)
        return false;
    retiring.Commit(row);
    row.QueuePayload().queueCurrentCompletion = {};
    row.QueuePayload().queueCurrentOccurrence = {};
    row.QueuePayload().queueCurrentCompositeOwner = {};
    row.QueuePayload().queueRetiringOccurrence = {};
    row.QueuePayload().queueRetiringOwner = {};
    row.QueueFiling().queueDecision = {};
    row.queueCurrentProgramBorrowed = false;
    for (std::uint32_t index = 0; index < row.memberPrograms.size(); ++index)
        if (!engine.ReleaseMemberProgram(row, index)) return false;
    for (std::uint32_t index = 0; index < row.members.size(); ++index)
        if (!engine.ReleasePlayableMember(row, index)) return false;
    engine.ClearPlayableMemberRelations(row);
    ClearOrdinaryCurrentProgram(row);
    row.QueueDeferredSource() = {};
    return true;
}

QueueContinuationPrepareStatus PrepareQueueContinuation(
    harken::Engine& engine, const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    harken::EnginePlayableServiceRow& row,
    harken::RetiredQueueSourceProof retiredSource) noexcept {
    const auto continuationFloor = QueueEarliestContinuationFrame(engine);
    if (row.parentService.Valid() && row.QueuePayload().queueCompletionFrame > continuationFloor) {
        // Keep a distant successor out of the active controller's cancellation
        // path until the control cut and the successor can both be published.
        const auto preparationLead = 2ull * engine.config.blockFrames * engine.timelinePool.PublishLeadQuanta();
        auto* branch = &row;
        for (std::size_t depth = 0; branch->parentService.Valid() &&
             depth < engine.playableServices.size(); ++depth) {
            auto* parent = engine.ResolvePlayableService(branch->parentService);
            if (parent == nullptr) break;
            if (parent->variableControlInstance.Valid() && row.ordinaryLifecycleOwned &&
                program.transitionProgramIndex == UINT32_MAX && row.queueDeferredNeedsFullPreparation &&
                harken::IsBoundKnownCompletionPredicate(row.QueuePayload().queueCurrentCompletion) &&
                row.QueuePayload().queueCompletionFrame - continuationFloor > preparationLead)
                return QueueContinuationPrepareStatus::Deferred;
            if (parent->variableControlRetargetPrepared &&
                !parent->variableControlRetargetDecisionCommitted &&
                !parent->variableControlRetargetSuperseded) {
                row.queueDeferredNeedsFullPreparation = true;
                return QueueContinuationPrepareStatus::Deferred;
            }
            branch = parent;
        }
    }
    const auto earliestClipOnset = QueueContinuationSourceRetired(row, retiredSource)
        ? std::max(continuationFloor, row.QueuePayload().queueCompletionFrame)
        : row.QueuePayload().queueCompletionFrame;
    std::uint64_t clipDuration = UINT64_MAX;
    const auto clipStatus = LimitInheritedNaturalClipDuration(engine, &row, row.ownerInstance,
        earliestClipOnset, &clipDuration);
    if (clipStatus == harken::NaturalClipStartStatus::Invalid) return QueueContinuationPrepareStatus::Failed;
    if (clipStatus == harken::NaturalClipStartStatus::Ended) return QueueContinuationPrepareStatus::NaturalEnd;
    const auto stopSlot = FindAuthoredStopOperation(engine, row.rootInstance);
    if (stopSlot != UINT32_MAX) {
        const bool sourceRetired = QueueContinuationSourceRetired(row, retiredSource);
        const auto earliest = sourceRetired
            ? std::max(QueueEarliestContinuationFrame(engine),
                       row.QueuePayload().queueCompletionFrame)
            : row.QueuePayload().queueCompletionFrame;
        if (earliest >= engine.authoredStopRoots[stopSlot].operation->Identity().stopFrame)
            return QueueContinuationPrepareStatus::NaturalEnd;
    }
    harken::EffectiveQueueState current{};
    harken::EffectiveQueueState next{};
    bool resetNext = false;
    if (!engine.queueInstances.ResolveNextSelection(
            row.queueInstance, &current, &next, &resetNext)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    if (!resetNext) {
        harken::EffectiveQueueState resetInitial{};
        harken::EffectiveQueueState resolvedNext{};
        const harken::ContainerChildProgramViewV2* ignored = nullptr;
        harken::QueueSequenceStepStatus step =
            harken::QueueSequenceStepStatus::Invalid;
        if (!ResolveSharedQueueFrontier(
                engine, program, row.QueueRandomSeed(),
                program.mode == harken::ContainerModeV1::RandomQueue,
                &current, &resetInitial, &resolvedNext, &ignored, &step)) {
            return QueueContinuationPrepareStatus::Failed;
        }
        next = resolvedNext;
        if (step == harken::QueueSequenceStepStatus::NaturalEnd) {
            return QueueContinuationPrepareStatus::NaturalEnd;
        }
        if (step != harken::QueueSequenceStepStatus::Successor) {
            return QueueContinuationPrepareStatus::Failed;
        }
    }
    const bool pack = !row.queueWorldUsesCurrentAuthority && row.Invocation().packLease.leaseToken != 0;
    const auto authority = pack ? harken::PlayableExecutionAuthority::Pack(row.Invocation().packPlaybackView)
        : row.queueWorldUsesCurrentAuthority ? harken::PlayableExecutionAuthority::Current(world)
        : harken::PlayableExecutionAuthority::Frozen(row.QueueWorld());
    const harken::ContainerChildProgramViewV2* target = nullptr;
    if (!ResolveSharedContainerChild(authority, program, next.currentChildOrdinal, &target) || target == nullptr)
        return QueueContinuationPrepareStatus::Failed;
    auto staticTarget = target->playable;
    bool dynamicContainer = false;
    if (target->playable.kind == harken::PlayableKindV1::Container) {
        if (target->timingHint.kind != harken::ChildTimingHintKindV2::Unknown)
            return QueueContinuationPrepareStatus::Failed;
        dynamicContainer = !(pack
            ? ResolveStaticQueueChildTerminal(row.Invocation().packPlaybackView, target->playable, &staticTarget)
            : ResolveStaticQueueChildTerminal(world, target->playable, &staticTarget));
    }
    if (dynamicContainer || staticTarget.kind == harken::PlayableKindV1::Track ||
        staticTarget.kind == harken::PlayableKindV1::Segment) {
        MaterializedScheduleSet materialized{};
        const auto shape = dynamicContainer ? ScheduleMaterializeStatus::Dynamic : pack
            ? MaterializeSchedule(row.Invocation().packPlaybackView, staticTarget, engine.config.mixRate.SampleRate(),
                engine.config.maxKnownScheduleLeaves, harken::WorldCapacitySummaryV1{}.maxTrackSegmentScheduleDepth, &materialized)
            : MaterializeSchedule(world, staticTarget, engine.config.mixRate.SampleRate(), &materialized);
        if (shape == ScheduleMaterializeStatus::Dynamic) {
            row.queueDeferredNeedsFullPreparation = true;
            row.queueSignalOnlyNoOverlap = true;
            if (!QueueContinuationSourceRetired(row, retiredSource)) return QueueContinuationPrepareStatus::Deferred;
            OrdinaryRetirementReservation retiring{engine};
            const bool hasCurrent = row.arm.Valid() || row.renderHandle != 0 || row.scheduleLeafCount != 0;
            if (hasCurrent && !PrepareQueueMixedCurrentRetirement(engine, row, retiredSource, retiring))
                return QueueContinuationPrepareStatus::Deferred;
            return StartSignalOnlyNoOverlapSuccessor(engine, world, program, row, hasCurrent ? &retiring : nullptr);
        }
    }
    if (row.QueuePayload().queueCompletionFrame >=
        engine.timelinePool.WindowEndFrame()) {
        return ValidateQueueSuccessorTarget(engine, world, program, row, next);
    }
    const auto originalCurrentOccurrence = row.QueuePayload().queueCurrentOccurrence;
    const auto originalRetiringOccurrence = row.QueuePayload().queueRetiringOccurrence;
    bool movedRetiringOccurrence = false;
    if (row.queueDeferredNeedsFullPreparation &&
        row.QueuePayload().queueCurrentOccurrence.generation == 0) {
        const bool boundCompletion =
            harken::IsBoundKnownCompletionPredicate(
                row.QueuePayload().queueCurrentCompletion);
        const bool retiredSignalSource =
            !boundCompletion && retiredSource.sourceArm.Valid() &&
            row.QueuePayload().queueRetiringOccurrence.generation != 0 &&
            engine.timelineOccurrences.StageOf(
                row.QueuePayload().queueRetiringOccurrence) ==
                harken::OccurrenceStage::AwaitingEventFence;
        if (row.QueuePayload().queueRetiringOccurrence.generation == 0 ||
            (!retiredSignalSource &&
             (row.QueuePayload().queueCurrentCompletion.occurrence.slot !=
                  row.QueuePayload().queueRetiringOccurrence.slot ||
              row.QueuePayload().queueCurrentCompletion.occurrence.generation !=
                  row.QueuePayload().queueRetiringOccurrence.generation))) {
            return QueueContinuationPrepareStatus::Failed;
        }
        row.QueuePayload().queueCurrentOccurrence = row.QueuePayload().queueRetiringOccurrence;
        row.QueuePayload().queueRetiringOccurrence = {};
        movedRetiringOccurrence = true;
    }
    auto deferredSchedule = engine.UseDeferredQueueSchedule(row);
    const auto ready = PrepareQueueContinuationReady(
        engine, world, program, row, retiredSource);
    if (ready == QueueContinuationPrepareStatus::NaturalEnd && movedRetiringOccurrence) {
        row.QueuePayload().queueCurrentOccurrence = originalCurrentOccurrence;
        row.QueuePayload().queueRetiringOccurrence = originalRetiringOccurrence;
    }
    return ready;
}

static bool IsPredictableQueueSource(const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept {
    // A single voice can force a finite sound onto the signal path. A live
    // pitch binding or stream still needs its independent child service.
    const auto* voice = engine.ResolvePlayableServiceVoice(row);
    const auto& lease = row.Invocation().packLease;
    harken::KnownCompletionFactsV1 facts{};
    std::uint64_t duration = 0;
    return voice && ResolveLeafCompletionFacts(engine, *voice, row.leaf.stableId,
        lease.leaseToken ? &lease : nullptr, facts) &&
        harken::ResolveKnownCompletionDuration(facts, &duration) == harken::CompletionPredictability::KnownFinite;
}

QueueContinuationPrepareStatus StartSignalOnlyNoOverlapSuccessor(
    harken::Engine& engine, const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    harken::EnginePlayableServiceRow& row,
    OrdinaryRetirementReservation* retiring, std::uint64_t boundary, std::uint32_t expectedOrdinal) noexcept {
    const auto startFrame = boundary ? boundary : QueueEarliestContinuationFrame(engine);
    std::uint64_t clipProbeDuration = UINT64_MAX;
    const auto clipProbe = LimitInheritedNaturalClipDuration(engine, &row, row.ownerInstance,
        startFrame, &clipProbeDuration);
    if (clipProbe == harken::NaturalClipStartStatus::Invalid) return QueueContinuationPrepareStatus::Failed;
    if (clipProbe == harken::NaturalClipStartStatus::Ended) return QueueContinuationPrepareStatus::NaturalEnd;
    const auto stopSlot = FindAuthoredStopOperation(engine, row.rootInstance);
    if (stopSlot != UINT32_MAX && startFrame >=
            engine.authoredStopRoots[stopSlot].operation->Identity().stopFrame) {
        return QueueContinuationPrepareStatus::NaturalEnd;
    }
    const bool frontierOwnedQueue = row.parentService.Valid() && row.queueMode && row.ordinaryLifecycleOwned;
    const bool nestedVariableControlQueue =
        (row.parentService.Valid() && row.queueMode) ||
        (row.variableControlInstance.Valid() &&
         row.variableControlNestedContainerCount != 0);
    harken::PlayableInstanceHandle queueOwnerInstance = row.rootInstance;
    std::uint64_t queueOwnerEpoch = 0;
    if (row.queueParentInstance.Valid() || nestedVariableControlQueue) {
        if (!ResolveQueueOwnerInstance(
                engine, row, &queueOwnerInstance, &queueOwnerEpoch)) {
            return QueueContinuationPrepareStatus::Failed;
        }
    } else {
        const auto rootView = engine.playableInstances.Classify(row.rootInstance);
        queueOwnerEpoch = rootView.scheduleEpoch;
    }
    if (queueOwnerInstance == 0 || queueOwnerEpoch == 0) {
        return QueueContinuationPrepareStatus::Failed;
    }
    if (!boundary && (row.frontierEntry.Valid() || !row.QueuePayload().stagedSignals.empty()))
        return QueueContinuationPrepareStatus::Deferred;
    harken::LogicCommitCoordinator::PreparedIssue issue;
    if (engine.logicCommits.PrepareIssue(&issue) != harken::LogicCommitCoordinator::IssueStatus::Issued)
        return QueueContinuationPrepareStatus::Failed;
    const auto ticket = issue.Sequence();
    harken::EngineFrontierAttemptToken attemptToken{};
    auto* attempt = AcquireFrontierAttempt(engine, &attemptToken);
    if (attempt == nullptr) return QueueContinuationPrepareStatus::Failed;
    auto& scratch = *attempt;
    scratch.directExecution = true;
    scratch.continuationExecution = true;
    scratch.continuationScheduleAttempt = attemptToken;
    scratch.continuationService = {row.identity, row.ownerInstance, row.ownerEpoch, row.invocationGeneration};
    scratch.continuationPartition = row.partition;
    scratch.continuationTransportEpoch = engine.timelinePool.Epoch();
    scratch.continuationOrder = {startFrame, ticket, 0, 0, 0, 20, 0};
    scratch.directExposureOwnerContext = {&engine, &scratch};
    UnpublishedFrontierAttemptScope attemptScope{engine, scratch};
    if (!engine.containerPlayback.Capture(queueOwnerInstance, &scratch.continuationParentSnapshot))
        return QueueContinuationPrepareStatus::Failed;
    // Normally the natural receipt has already settled the wrapper.
    // Never overwrite a branch whose ownership is still unresolved.
    const auto activeChild = scratch.continuationParentSnapshot.activeChild;
    if (!boundary && IsStandaloneDirectQueue(row, program) && row.queueSignalOnlyNoOverlap &&
        activeChild != 0 && engine.playableInstances.HasSourceRetirementHold(row.activeLeafInstance) &&
        engine.playableInstances.Classify(activeChild).kind == harken::PlayableKind::Container)
        return QueueContinuationPrepareStatus::Deferred;
    const bool packQueue = !row.queueWorldUsesCurrentAuthority && row.Invocation().packLease.leaseToken != 0;
    scratch.authorityOwnerContext.engine = &engine;
    scratch.authorityOwnerContext.worldGeneration = row.Invocation().worldGeneration;
    scratch.authorityOwnerContext.pack = packQueue;
    scratch.authorityOwnerContext.packLease = row.Invocation().packLease;
    scratch.authorityOwnerContext.frozen = !row.queueWorldUsesCurrentAuthority && !packQueue;
    if (!RegisterFrontierPreparedOwner(scratch, &scratch.directExposureOwnerContext,
            ValidatePreparedDirectExposureOwner, CommitPreparedDirectExposureOwner,
            CancelPreparedDirectExposureOwner)) return QueueContinuationPrepareStatus::Failed;
    harken::EffectiveQueueState current{};
    harken::EffectiveQueueState next{};
    bool resetNext = false;
    std::uint64_t resetIntent = 0;
    const harken::QueueExecutionOrderV1 order{startFrame, ticket, 0};
    harken::MonitorQueueResetObservation resetObservation{};
    const auto& staged = row.QueuePayload().stagedSignals;
    if (boundary && (!staged.empty() || row.frontierAcceptedSignal.Valid())) {
        if (!LastQueueSignalChild(row)) return QueueContinuationPrepareStatus::Deferred;
        current = staged.empty() ? row.QueueNextState() : staged.back().next;
    } else if (!engine.queueInstances.ResolveNextSelection(
            row.queueInstance, order, &current, &next, &resetIntent, &resetObservation)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    resetNext = resetIntent != 0;
    const auto authority = packQueue
        ? harken::PlayableExecutionAuthority::Pack(row.Invocation().packPlaybackView)
        : row.queueWorldUsesCurrentAuthority
            ? harken::PlayableExecutionAuthority::Current(world)
            : harken::PlayableExecutionAuthority::Frozen(row.QueueWorld());
    if (!resetNext) {
        harken::EffectiveQueueState resetInitial{};
        harken::EffectiveQueueState resolvedNext{};
        const harken::ContainerChildProgramViewV2* ignored = nullptr;
        harken::QueueSequenceStepStatus step =
            harken::QueueSequenceStepStatus::Invalid;
        if (!ResolveSharedQueueFrontier(
                engine, program, row.QueueRandomSeed(),
                program.mode == harken::ContainerModeV1::RandomQueue,
                &current, &resetInitial, &resolvedNext, &ignored, &step) ||
            step != harken::QueueSequenceStepStatus::Successor) {
            return QueueContinuationPrepareStatus::Failed;
        }
        next = resolvedNext;
    }
    harken::EffectiveQueueState afterNext{};
    harken::EffectiveQueueState resetAfterNext{};
    const harken::ContainerChildProgramViewV2* child = nullptr;
    harken::QueueSequenceStepStatus afterNextStatus =
        harken::QueueSequenceStepStatus::Invalid;
    if (!ResolveSharedQueueFrontier(
            engine, program, row.QueueRandomSeed(),
            program.mode == harken::ContainerModeV1::RandomQueue, &next,
            &resetAfterNext, &afterNext, &child, &afterNextStatus) ||
        child == nullptr ||
        !ResolveSharedContainerChild(
            authority, program, next.currentChildOrdinal, &child)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    const auto childKind = child->playable.kind;
    const auto timingHintKind = child->timingHint.kind;
    if (!((childKind == harken::PlayableKindV1::Sound &&
           (timingHintKind == harken::ChildTimingHintKindV2::InlineSound ||
            timingHintKind == harken::ChildTimingHintKindV2::Unknown)) ||
          (childKind == harken::PlayableKindV1::Container &&
           timingHintKind == harken::ChildTimingHintKindV2::Unknown) ||
          ((childKind == harken::PlayableKindV1::Track || childKind == harken::PlayableKindV1::Segment) &&
           (timingHintKind == harken::ChildTimingHintKindV2::Unknown ||
            timingHintKind == harken::ChildTimingHintKindV2::ScheduleReference)))) {
        return QueueContinuationPrepareStatus::Failed;
    }
    auto staticTerminal = child->playable;
    const bool staticContainerSound = childKind == harken::PlayableKindV1::Container &&
        (packQueue ? ResolveStaticQueueChildTerminal(row.Invocation().packPlaybackView, child->playable, &staticTerminal)
                   : ResolveStaticQueueChildTerminal(world, child->playable, &staticTerminal)) &&
        staticTerminal.kind == harken::PlayableKindV1::Sound;
    const bool scheduleSuccessor = childKind == harken::PlayableKindV1::Track ||
        childKind == harken::PlayableKindV1::Segment ||
        (childKind == harken::PlayableKindV1::Container && !staticContainerSound);
    if (boundary && (!scheduleSuccessor || expectedOrdinal != next.currentChildOrdinal ||
        resetIntent != 0 || !row.scheduleTerminalChild || row.scheduleTerminalChild->logicalComplete))
        return QueueContinuationPrepareStatus::Deferred;
    if (!scheduleSuccessor) {
        const auto consumed = engine.logicCommits.ConsumePreparedIssue(std::move(issue));
        (void)consumed;
        row.scheduleTerminalChild.reset();
    }
    const bool resumeKnown = harken::IsBoundKnownCompletionPredicate(row.QueuePayload().queueCurrentCompletion);

    const bool probeKnownCurrent = resumeKnown && (childKind == harken::PlayableKindV1::Sound ||
        (staticContainerSound && IsStandaloneDirectQueue(row, program))) &&
        afterNextStatus == harken::QueueSequenceStepStatus::Successor;
    const harken::TransitionRuleViewV1* transitionRule = nullptr;
    if (program.transitionProgramIndex != UINT32_MAX) {
        const auto* currentChild = FindQueueChild(program, current.currentChildOrdinal);
        if (currentChild == nullptr) return QueueContinuationPrepareStatus::Failed;
        transitionRule = packQueue
            ? ResolveBasicTransitionRule(row.Invocation().packPlaybackView, program, currentChild->playable, child->playable)
            : ResolveBasicTransitionRule(world, program, currentChild->playable, child->playable);
        if (transitionRule == nullptr) return QueueContinuationPrepareStatus::Failed;
    }
    if (!resumeKnown && transitionRule != nullptr &&
        (transitionRule->sourceFade.active != 0 ||
         transitionRule->sourceExit > harken::TransitionSourceExitV1::NaturalEnd))
        return QueueContinuationPrepareStatus::Failed;
    const bool targetFadeActive = transitionRule != nullptr && transitionRule->targetFade.active != 0;
    const auto targetEventCount = 1u + static_cast<std::uint32_t>(targetFadeActive);
    harken::CurveLUT targetFadeCurve{};
    if (targetFadeActive &&
        (!BakeTransitionFadeCurve(program, transitionRule->targetFade, &targetFadeCurve) ||
         transitionRule->targetFade.durationFrames > UINT64_MAX - startFrame))
        return QueueContinuationPrepareStatus::Failed;
    const std::uint32_t selected = next.currentChildOrdinal;
    std::array<std::uint32_t, harken::kSelectionPathNodeCapacity>
        selectedPath{};
    std::uint32_t selectedCount = 1;
    if (HasAuthoredQueueRoot(row, program)) {
        selectedPath[0] = next.currentChildOrdinal;
    } else if (row.queueParentInstance.Valid()) {
        if (row.selectionCount < 2 ||
            row.selectionCount > selectedPath.size()) {
            return QueueContinuationPrepareStatus::Failed;
        }
        selectedCount = row.selectionCount;
        for (std::uint32_t index = 0; index < selectedCount; ++index) {
            selectedPath[index] = row.selectionPath[index].childOrdinal;
        }
        selectedPath[selectedCount - 1u] = selected;
    } else if (frontierOwnedQueue) {
        std::uint32_t depth = 0;
        while (depth < row.containerInstanceCount && row.containerInstances[depth] != queueOwnerInstance) ++depth;
        if (depth == row.containerInstanceCount || depth >= selectedPath.size())
            return QueueContinuationPrepareStatus::Failed;
        selectedCount = depth + 1u;
        std::copy_n(row.selectedChildOrdinals.begin(), selectedCount, selectedPath.begin());
        selectedPath[depth] = selected;
    } else if (nestedVariableControlQueue) {
        if (row.selectionCount < 2 ||
            row.selectionCount > selectedPath.size()) {
            return QueueContinuationPrepareStatus::Failed;
        }
        selectedCount = row.selectionCount;
        for (std::uint32_t index = 0; index < selectedCount; ++index) {
            selectedPath[index] = row.selectionPath[index].childOrdinal;
        }
        selectedPath[selectedCount - 1u] = selected;
    } else {
        selectedPath[0] = selected;
    }
    harken::EnginePlayableServiceRow* childService = nullptr;
    harken::EnginePlayableServiceRow* firstChildService = nullptr;
    std::array<harken::SelectionPathNodeV1, harken::kSelectionPathNodeCapacity> nextPath = row.selectionPath;
    auto nextContainers = row.containerInstances.Snapshot();
    nextPath[selectedCount - 1u] = MakeContainerSelectionPathNode(program.containerStableId, selected);
    if (scheduleSuccessor) {
        if (transitionRule != nullptr && transitionRule->sourceFade.active != 0)
            return QueueContinuationPrepareStatus::Failed;
        harken::TimelineEventPayload fade{};
        if (targetFadeActive) {
            fade.kind = harken::TimelineEventKind::Envelope;
            fade.envelopeDirection = harken::TimelineEnvelopeDirection::FadeIn;
            fade.envelopeStartFrame = startFrame;
            fade.envelopeEndFrame = startFrame + transitionRule->targetFade.durationFrames;
            fade.envelopeCurve = &targetFadeCurve;
        }
        return PrepareQueueScheduleSuccessor(engine, world, program, row, scratch, issue, *child,
            current, next, afterNextStatus, order, resetIntent,
            {selectedPath.data(), selectedCount}, {nextPath.data(), selectedCount},
            targetFadeActive ? &fade : nullptr,
            transitionRule != nullptr && transitionRule->targetEntry == harken::TransitionTargetEntryV1::FromEntryMarker, retiring, boundary != 0);
    }
    harken::PlayableInstanceHandle successorVoiceInstance =
        nestedVariableControlQueue && !frontierOwnedQueue
            ? row.variableControlNestedQueueSuccessorInstance
            : queueOwnerInstance;
    if (queueOwnerInstance == 0 || successorVoiceInstance == 0 ||
        (nestedVariableControlQueue && queueOwnerEpoch == 0)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    auto successorView =
        engine.playableInstances.Classify(successorVoiceInstance);
    if (!successorView.live || successorView.scheduleEpoch == 0 ||
        (nestedVariableControlQueue && !frontierOwnedQueue &&
         successorView.parent != queueOwnerInstance)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    if ((frontierOwnedQueue || !nestedVariableControlQueue) && childKind == harken::PlayableKindV1::Sound) {
        if (!scratch.playableTreeExecutor.PrepareInstance(engine.playableInstances,
                harken::PlayableKind::Sound, queueOwnerInstance)) return QueueContinuationPrepareStatus::Failed;
        const auto slot = scratch.playableTreeExecutor.InstanceReservationCount() - 1u;
        successorVoiceInstance = scratch.playableTreeExecutor.PreparedInstanceHandle(slot);
        successorView.scheduleEpoch = scratch.playableTreeExecutor.PreparedInstanceEpoch(slot);
        successorView.parent = queueOwnerInstance;
        ObservePreparedContent(engine, scratch.playableTreeExecutor, successorVoiceInstance, packQueue
            ? MonitorContentFor(row.Invocation().packPlaybackView, child->playable)
            : MonitorContentFor(world, child->playable));
    }
    if (childKind == harken::PlayableKindV1::Container) {
        PreparedFrontierPath path{};
        path.path = nextPath;
        path.ordinals = selectedPath;
        path.containers = nextContainers;
        path.selectionCount = selectedCount;
        // A signal-driven retry keeps the same Source owner as a scheduled
        // handoff, even if its static child finishes before the next Update.
        path.queueOwnsSource = staticContainerSound && IsStandaloneDirectQueue(row, program) &&
            (resumeKnown || IsPredictableQueueSource(engine, row));
        const bool expanded = packQueue
            ? PrepareFrontierContainerPath(engine, scratch, row, authority, row.Invocation().packPlaybackView,
                child->playable, queueOwnerInstance, queueOwnerEpoch,
                row.Invocation().packPlaybackView.WorldSemanticFingerprint(), 0, ticket, startFrame, 0, path)
            : PrepareFrontierContainerPath(engine, scratch, row, authority, world,
                child->playable, queueOwnerInstance, queueOwnerEpoch,
                world.identity.runtimeSemanticFingerprint, 0, ticket, startFrame, 0, path);
        if (!expanded || path.terminal.kind != harken::PlayableKindV1::Sound ||
            !scratch.playableTreeExecutor.PrepareInstance(engine.playableInstances,
                harken::PlayableKind::Sound, path.terminalParent))
            return QueueContinuationPrepareStatus::Failed;
        const auto leafSlot = scratch.playableTreeExecutor.InstanceReservationCount() - 1u;
        successorVoiceInstance = scratch.playableTreeExecutor.PreparedInstanceHandle(leafSlot);
        successorView.scheduleEpoch = scratch.playableTreeExecutor.PreparedInstanceEpoch(leafSlot);
        successorView.parent = path.terminalParent;
        ObservePreparedContent(engine, scratch.playableTreeExecutor, successorVoiceInstance, packQueue
            ? MonitorContentFor(row.Invocation().packPlaybackView, path.terminal)
            : MonitorContentFor(world, path.terminal));
        if (!path.queueOwnsSource) {
            childService = engine.ResolvePlayableService(path.resourceService);
            firstChildService = engine.ResolvePlayableService(path.rootService);
            if (!childService || !firstChildService) return QueueContinuationPrepareStatus::Failed;
            childService->activeLeafInstance = successorVoiceInstance;
        }
        nextPath = path.path;
        selectedPath = path.ordinals;
        nextContainers = path.containers;
        selectedCount = path.selectionCount;
    }
    const auto cutStatus = packQueue
        ? engine.playablePropertyCutScratch.Resolve(
            row.Invocation().packPlaybackView, row.root, selectedPath.data(), selectedCount)
        : engine.playablePropertyCutScratch.Resolve(
            world, row.root, selectedPath.data(), selectedCount);
    if (cutStatus !=
        harken::ResolvedPlayablePropertyCutStatusV1::Ok) {
        return QueueContinuationPrepareStatus::Failed;
    }
    const harken::ResolvedPlayablePropertyCutViewV1& cut =
        engine.playablePropertyCutScratch.View();
    harken::TimelineVoiceInstallDesc voice{};
    const auto installStatus = BuildTimelineVoiceInstallFromCut(engine, cut, &voice,
        packQueue ? &row.Invocation().packLease : nullptr, true);
    if (installStatus == harken::PlayableStartStatus::Backpressure) return QueueContinuationPrepareStatus::Deferred;
    if (installStatus != harken::PlayableStartStatus::Accepted) return QueueContinuationPrepareStatus::Failed;
    voice.target.programSemanticFingerprint =
        program.programSemanticFingerprint;
    voice.target.subjectId = cut.leaf.stableId;
    voice.target.occurrenceOrdinal = selected;
    if (!std::isfinite(voice.outputBusVolumeDb) ||
        !std::isfinite(voice.volumeDb) ||
        !std::isfinite(voice.pitchRatio) || voice.pitchRatio <= 0.0f ||
        !engine.buses.FindRef(voice.outputBusId).Valid() ||
        PreflightTimelineVoiceStart(engine, voice) != VN_OK) {
        return QueueContinuationPrepareStatus::Failed;
    }

#if defined(HARKEN_TEST_CORE_INJECTION)
    if (engine.queueContinuationFinalOnsetHookForTest != nullptr)
        engine.queueContinuationFinalOnsetHookForTest(engine, row.rootInstance);
#endif
    if (stopSlot != UINT32_MAX && startFrame >=
            engine.authoredStopRoots[stopSlot].operation->Identity().stopFrame) {
        return QueueContinuationPrepareStatus::NaturalEnd;
    }
    const auto clipStatus = LimitInheritedNaturalClipDuration(engine,
        childService != nullptr ? childService : &row, successorVoiceInstance,
        startFrame, &voice.authoredDurationFrames);
    if (clipStatus == harken::NaturalClipStartStatus::Invalid) return QueueContinuationPrepareStatus::Failed;
    if (clipStatus == harken::NaturalClipStartStatus::Ended) return QueueContinuationPrepareStatus::NaturalEnd;
    if (startFrame < QueueEarliestContinuationFrame(engine) ||
        startFrame >= engine.timelinePool.WindowEndFrame()) {
        return QueueContinuationPrepareStatus::Deferred;
    }
    if (engine.timelinePool.PreflightSingleEvent(
            startFrame, engine.timelinePool.PublishCutoffFrame()) !=
            harken::ReserveRefusal::None) {
        return QueueContinuationPrepareStatus::Failed;
    }

    if (!engine.PrepareNativeVoiceSide(scratch, false, 1))
        return QueueContinuationPrepareStatus::Deferred;
    scratch.frontierProgramBank = ReserveQueueProgramBank(engine, {1u, targetEventCount});
    if (scratch.frontierProgramBank == nullptr) return QueueContinuationPrepareStatus::Failed;
    harken::OccurrenceKey occurrenceKey{};
    occurrenceKey.arrangingInstance = queueOwnerInstance;
    occurrenceKey.clipId = cut.leaf.stableId;
    occurrenceKey.occurrenceOrdinal = selected;
    auto& successorOccurrence = scratch.queueCurrentOccurrence;
    if (!engine.PrepareOriginalOccurrence(
            occurrenceKey, &successorOccurrence)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    scratch.queueCurrentOccurrencePrepared = true;
    scratch.queueCurrentOccurrenceOwnerContext = {&engine.timelineOccurrences,
        &successorOccurrence, &scratch.queueCurrentOccurrencePrepared};
    if (!RegisterFrontierPreparedOwner(scratch, &scratch.queueCurrentOccurrenceOwnerContext,
            ValidatePreparedOccurrenceOwner, CommitPreparedOccurrenceOwner,
            CancelPreparedOccurrenceOwner)) return QueueContinuationPrepareStatus::Failed;
    harken::PlayableProgramKey completionProgram{};
    if (probeKnownCurrent) {
        completionProgram = {harken::PlayableKindV1::Sound, cut.leaf.stableId,
            packQueue ? row.Invocation().packLease.compositeGeneration : world.generation,
            cut.leaf.expectedProgramSemanticFingerprint};
    }
    auto& preparedVoice = scratch.voiceStarts[0];
    scratch.voiceStartCount = 1;
    scratch.voiceStarts.Owners()[0] = {&engine, &preparedVoice, false};
    harken::CapturedTimelineVoiceInstall captured;
    if (CaptureTimelineVoiceInstall(voice, &captured) != harken::PlayableStartStatus::Accepted)
        return QueueContinuationPrepareStatus::Failed;
    const auto resetObservationCause = harken::ResetObservationCause(resetObservation);
    const TimelineVoiceInstallResult installed =
        InstallTimelineVoiceStart(
            engine, captured.Input(), successorVoiceInstance, startFrame,
            queueOwnerInstance, row.rootInstance,
            probeKnownCurrent ? &successorOccurrence : nullptr,
            probeKnownCurrent ? &completionProgram : nullptr,
            {}, UINT16_MAX, nullptr, &preparedVoice, nullptr,
            childService != nullptr ? childService : &row,
            childService != nullptr ? childService : &row,
            false, false, false, false, nullptr, {}, false, 0, &resetObservationCause,
            TimelineVoiceInstallPublication::OnInstallation);
    if (installed.status != VN_OK) {
        return QueueContinuationPrepareStatus::Failed;
    }
    const bool prepareKnownCurrent = probeKnownCurrent &&
        installed.completionPredictability == harken::CompletionPredictability::KnownFinite;
    if (!RegisterFrontierPreparedOwner(scratch, &scratch.voiceStarts.Owners()[0],
            ValidatePreparedTimelineVoiceOwner, CommitPreparedTimelineVoiceOwner,
            CancelPreparedTimelineVoiceOwner)) return QueueContinuationPrepareStatus::Failed;
    if (probeKnownCurrent && !prepareKnownCurrent && program.transitionProgramIndex != UINT32_MAX)
        return QueueContinuationPrepareStatus::Failed;
    harken::KnownCompletionPredicateV1 completion{};
    if (prepareKnownCurrent) {
        harken::DecisionReserveRequest reserve{};
        reserve.world = row.Invocation().worldGeneration;
        reserve.transport = engine.timelinePool.Epoch();
        reserve.expectedContinuationGeneration = queueOwnerEpoch;
        reserve.sliceCount = 1;
        if (!engine.PrepareOriginalQueueDecisionReservation(reserve, &scratch.queueDecision))
            return QueueContinuationPrepareStatus::Failed;
        scratch.queueDecisionOwnerContext = {&engine.decisions, &scratch.queueDecision,
            &scratch.queueFutureCurrentDecision, nullptr};
        if (!RegisterFrontierPreparedOwner(scratch, &scratch.queueDecisionOwnerContext,
                ValidatePreparedDecisionOwner, CommitPreparedDecisionOwner, CancelPreparedDecisionOwner))
            return QueueContinuationPrepareStatus::Failed;
        scratch.queueCurrentOwner = harken::CompletionOwnerRef::Single(
            scratch.queueDecision.Token(), installed.completionPredicate.playbackFactsRevision);
        if (!engine.timelineOccurrences.TryPinCompletionOwner(successorOccurrence, scratch.queueCurrentOwner))
            return QueueContinuationPrepareStatus::Failed;
        scratch.queueCompletionOwnerPinned = true;
        if (!harken::BindKnownCompletionPredicate(installed.completionPredicate,
                completionProgram, scratch.queueCurrentOwner, &completion) ||
            !engine.ledger.BindPreparedSingleCompletionMutation(&preparedVoice.ledgerPreparation,
                {successorOccurrence, scratch.queueCurrentOwner}))
            return QueueContinuationPrepareStatus::Failed;
        scratch.queueCompletionMutationCount = 1;
    }
    // Reserve inherited control commands before binding any entry readers.
    if (!AdmitCommandBatch(engine, preparedVoice.commandCount) ||
        !engine.commands.ReserveBatch(preparedVoice.commandCount, &scratch.directCommandReservation)) {
        return QueueContinuationPrepareStatus::Deferred;
    }
    scratch.directCommandsReserved = true;
    if (!PrepareVoiceCommandBatch(engine, &scratch.directCommandReservation,
            {preparedVoice.commands.data(), preparedVoice.commandCount}))
        return QueueContinuationPrepareStatus::Failed;
    std::array<harken::TimelineEventPayload, 2> payloads{};
    payloads[0].kind = harken::TimelineEventKind::Start;
    payloads[0].target = voice.target;
    if (targetFadeActive) {
        auto& fade = payloads[1];
        fade.kind = harken::TimelineEventKind::Envelope;
        fade.envelopeDirection = harken::TimelineEnvelopeDirection::FadeIn;
        fade.target = voice.target;
        fade.envelopeStartFrame = startFrame;
        fade.envelopeEndFrame = startFrame + transitionRule->targetFade.durationFrames;
        fade.envelopeCurve = &targetFadeCurve;
    }
    harken::TimelineProgramView runtime{};
    runtime.generation = successorVoiceInstance;
    runtime.payloads = payloads.data();
    runtime.payloadCount = targetEventCount;
    std::array<harken::EventTemplate, 2> programEvents{};
    for (std::uint32_t index = 0; index < targetEventCount; ++index) {
        auto& event = programEvents[index];
        event.logicCommitSequence = ticket;
        event.subeventPhase = index == 0 ? 20 : 30;
        event.armToken = installed.armToken;
        event.eventIndex = index;
        event.payload = index;
    }
    harken::ProgramView schedule{};
    schedule.ownerInstance = successorVoiceInstance;
    schedule.ownerInstanceScheduleEpoch = successorView.scheduleEpoch;
    schedule.transactionId = ticket;
    schedule.entryAnchorFrame = startFrame;
    schedule.runtimeProgram = {successorVoiceInstance, &runtime};
    schedule.armToken = installed.armToken;
    schedule.events = programEvents.data();
    schedule.eventCount = targetEventCount;
    if (FreezeQueueProgram(engine, *scratch.frontierProgramBank, schedule) == nullptr)
        return QueueContinuationPrepareStatus::Failed;
    auto& resource = childService != nullptr ? *childService : row;
    auto& programBank = *scratch.frontierProgramBank;
    auto* member = engine.AcquireQueueProgramMember(programBank, 0);
    if (member == nullptr) return QueueContinuationPrepareStatus::Failed;
    CaptureQueueProgramMember(engine, *member, captured.Share(), cut.leaf,
        installed, startFrame, successorOccurrence);
    engine.SetPlayableMemberCompletion(*member, {successorVoiceInstance, successorView.scheduleEpoch, installed.sourceTerminal});
    member->nativeCompletion = completion;
    harken::StableStoragePreparation relationBacking;
    if (!engine.PrepareMemberRelationWrite(1, &relationBacking) ||
        !engine.PreparePlayableMemberBinding(resource, 0, programBank.members[0]))
        return QueueContinuationPrepareStatus::Failed;
    const auto invocationView = engine.playableInstances.Classify(row.rootInstance);
    const auto voiceParentEpoch = staticContainerSound
        ? scratch.playableTreeExecutor.PreparedInstanceEpoch(scratch.playableTreeExecutor.InstanceReservationCount() - 2u)
        : queueOwnerEpoch;
    const harken::FrontierOwnerIdentity owner{successorVoiceInstance, successorView.scheduleEpoch,
        successorVoiceInstance == queueOwnerInstance ? 0 : successorView.parent,
        successorVoiceInstance == queueOwnerInstance ? 0 : voiceParentEpoch,
        row.rootInstance, invocationView.scheduleEpoch, row.identity.slot, row.identity.generation};
    if (!PrepareFrontierCoordinator(engine, scratch, owner, row.Invocation().worldGeneration,
            program.programSemanticFingerprint, startFrame, ticket))
        return QueueContinuationPrepareStatus::Failed;
    const auto* controlProgram = engine.decisions.PrepareFrontierControlProgram(
        scratch.frontierCoordinator, scratch.storage.generation);
    if (controlProgram == nullptr) return QueueContinuationPrepareStatus::Failed;
    std::array<harken::ScheduledEventInput, 3> events{};
    for (std::uint32_t index = 0; index <= targetEventCount; ++index) {
        auto& input = events[index];
        input.executeFrame = startFrame;
        input.logicCommitSequence = ticket;
        input.subeventPhase = index < 2 ? 20 : 30;
        input.frontier.kind = harken::FrontierOperationKind::Entry;
        input.frontier.entry = scratch.frontierDescriptor.entry;
        input.frontier.owner = owner;
        input.frontier.transport = scratch.continuationTransportEpoch;
        input.frontier.world = row.Invocation().worldGeneration;
        input.frontier.operationEventCount = index == 0 ? 1 : targetEventCount;
        input.frontier.entryEventOrdinal = index;
        if (index != 0) {
            input.armToken = installed.armToken;
            input.eventIndex = index - 1;
            input.payload = index - 1;
        }
    }
    events[0].frontier.group = scratch.frontierDescriptor.primary;
    events[1].armToken = installed.armToken;
    std::array<harken::TransactionRequest, 2> requests{};
    for (std::uint32_t index = 0; index < requests.size(); ++index) {
        auto& request = requests[index];
        request.transactionId = ticket;
        request.transportEpoch = scratch.continuationTransportEpoch;
        request.ownerInstanceHandle = queueOwnerInstance;
        request.ownerInstanceScheduleEpoch = queueOwnerEpoch;
        request.events = &events[index];
        request.eventCount = 1;
    }
    requests[0].program = {controlProgram->generation, controlProgram};
    requests[1].ownerInstanceHandle = successorVoiceInstance;
    requests[1].ownerInstanceScheduleEpoch = successorView.scheduleEpoch;
    requests[1].program = schedule.runtimeProgram;
    requests[1].armToken = installed.armToken;
    requests[1].eventCount = targetEventCount;
    if (engine.timelinePool.PrepareTransactionBatch(requests.data(), requests.size(),
            engine.timelinePool.PublishCutoffFrame(), &scratch.queueTransactions) != harken::ReserveRefusal::None ||
        !BindPreparedFrontierCoordinator(engine, scratch, targetEventCount + 1u)) return QueueContinuationPrepareStatus::Failed;
    harken::SchedulePageGroupView coordinator{};
    if (!engine.timelinePool.ResolveScheduleGroupSliceProducer(scratch.frontierDescriptor.primary, &coordinator) ||
        coordinator.frontier == nullptr || coordinator.lease == nullptr ||
        !engine.timelineArms.PinFrontierReader(installed.armToken, &scratch.frontierArmPin) ||
        !engine.timelineArms.BindFrontierAdmission(installed.armToken, *coordinator.frontier, *coordinator.lease) ||
        engine.queueInstances.PrepareSignalAdvance(row.queueInstance, current, next, order, resetIntent,
            &scratch.frontierSignal) != harken::QueueSignalStatusV1::Ok)
        return QueueContinuationPrepareStatus::Failed;
    scratch.frontierOwnerLedgerComplete = true;
    const auto relationUse = relationBacking.Use();
    if (!scratch.playableTreeExecutor.Validate() || !scratch.playableTreeExecutor.Commit(ticket) ||
        !ValidatePreparedDirectExposureOwner(&scratch.directExposureOwnerContext) ||
        !engine.queueInstances.ValidatePreparedSignalAdvance(scratch.frontierSignal) ||
        !engine.timelinePool.CommitPreparedTransactionBatch(&scratch.queueTransactions, ticket, true))
        return QueueContinuationPrepareStatus::Failed;
    if (scratch.playableTreeExecutor.InstanceReservationCount() != 0) {
        scratch.continuationChildRoot = scratch.playableTreeExecutor.PreparedInstanceHandle(0);
        scratch.continuationParentLinked = true;
        auto parent = queueOwnerInstance;
        for (std::uint32_t index = 0; index < scratch.playableTreeExecutor.InstanceReservationCount(); ++index) {
            const auto descendant = scratch.playableTreeExecutor.PreparedInstanceHandle(index);
            if (!harken::PlayableTreeExecutor::ServiceActiveChild(engine.playableInstances,
                    engine.containerPlayback, parent, descendant)) return QueueContinuationPrepareStatus::Failed;
            parent = descendant;
        }
    }
    std::uint32_t page = UINT32_MAX;
    if (!engine.timelinePool.PageForFrame(startFrame, &page)) return QueueContinuationPrepareStatus::Failed;
    const auto* header = engine.timelinePool.Page(page);
    if (header == nullptr || header->pageGeneration == 0 || header->pageGeneration > UINT32_MAX)
        return QueueContinuationPrepareStatus::Failed;
    harken::DecisionCommitPayload coordinatorCommit{};
    coordinatorCommit.pages = {page + 1u, static_cast<std::uint32_t>(header->pageGeneration)};
    coordinatorCommit.armGroup = scratch.frontierCoordinatorGroup;
    if (!engine.decisions.Commit(scratch.frontierCoordinator, coordinatorCommit) ||
        !ClearQueueCompletionOwner(engine, row.renderHandle,
            row.QueuePayload().queueCurrentCompletion))
        return QueueContinuationPrepareStatus::Failed;
    if (row.QueueFiling().queueDecision.Valid() && !row.QueueFiling().queueDecisionCommitted) {
        if (!engine.decisions.Cancel(row.QueueFiling().queueDecision) ||
            !TransferDecisionRetirement(engine, row.QueueFiling().queueDecision, true)) return QueueContinuationPrepareStatus::Failed;
        row.QueueFiling().queueDecision = {};
    }
    if (!engine.queueInstances.PublishPreparedSignalAdvance(&scratch.frontierSignal, &row.frontierAcceptedSignal) ||
        !engine.decisions.PublishFrontierActivation(scratch.frontierCoordinator)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return QueueContinuationPrepareStatus::Failed;
    }
    row.frontierEntry = scratch.frontierDescriptor.entry;
    row.frontierCoordinatorGroup = scratch.frontierCoordinatorGroup;
    row.frontierArmPin = std::move(scratch.frontierArmPin);
    row.QueuePayload().queueCurrentCompletion = completion;
    if (prepareKnownCurrent) {
        row.QueueFiling().queueDecision = scratch.queueFutureCurrentDecision;
        row.QueuePayload().queueTicket = ticket;
        row.QueuePayload().queueCompletionFrame = completion.absoluteLogicalCompleteFrame;
    }
    if (resumeKnown) {
        row.QueuePayload().queueCurrentTailFrames = installed.postSourceTailFrames;
        row.QueueNextState() = next;
    }
    row.QueueSuccessorLeaf() = cut.leaf;
    row.QueueFiling().queueSuccessorArm = installed.armToken;
    row.QueueFiling().queueMonitorSelection = installed.monitorSelection;
    row.QueuePayload().queueSuccessorRenderHandle = installed.renderHandle;
    row.QueueFiling().queueSuccessorOccurrence = successorOccurrence;

    row.capturedVoice = std::move(captured);
    row.usesCapturedVoice = true;
    row.leaf = cut.leaf;
    row.activeLeafInstance = successorVoiceInstance;
    row.startFrame = startFrame;
    row.payload = {};
    row.payload.kind = harken::TimelineEventKind::Start;
    row.payload.target = voice.target;
    row.runtimeProgram = {};
    row.runtimeProgram.generation = successorVoiceInstance;
    row.runtimeProgram.payloads = &row.payload;
    row.runtimeProgram.payloadCount = 1;
    row.event = {};
    row.event.logicCommitSequence = ticket;
    row.event.subeventPhase = 20;
    row.schedule = {};
    row.schedule.ownerInstance = successorVoiceInstance;
    row.schedule.ownerInstanceScheduleEpoch = successorView.scheduleEpoch;
    row.schedule.transactionId = ticket;
    row.schedule.entryAnchorFrame = startFrame;
    row.schedule.events = &row.event;
    row.schedule.eventCount = 1;
    row.schedule.runtimeProgram = schedule.runtimeProgram;
    row.QueuePayload().queueCurrentProgramBank = scratch.frontierProgramBank;
    row.QueuePayload().queueCurrentPrograms = {0, scratch.frontierProgramBank->programCount};
    scratch.frontierProgramBank->published = true;
    scratch.frontierProgramBank = nullptr;
    row.schedule.armToken = installed.armToken;
    row.ticket = ticket;
    row.arm = row.QueueFiling().queueSuccessorArm;
    row.renderHandle = row.QueuePayload().queueSuccessorRenderHandle;
    row.releaseObserver = installed.releaseObserver;
    row.QueuePayload().queueCurrentOccurrence = row.QueueFiling().queueSuccessorOccurrence;
    row.QueueFiling().queueSuccessorArm = {};
    row.QueuePayload().queueSuccessorRenderHandle = 0;
    row.QueueFiling().queueSuccessorOccurrence = {};
    row.queueNaturalEnd =
        afterNextStatus == harken::QueueSequenceStepStatus::NaturalEnd;
    row.queueSignalOnlyNoOverlap = !row.queueNaturalEnd;
    row.queueDeferredNeedsFullPreparation = prepareKnownCurrent;
    row.queueFinalSourceTombstoned = false;
    row.terminalObserved = false;
    row.pendingFutureCount = 1;
    row.phase = harken::EnginePlayableStartPhase::AwaitingArmAck;
    if (frontierOwnedQueue) {
        row.selectionPath = nextPath;
        row.selectedChildOrdinals = selectedPath;
        row.selectionCount = selectedCount;
    }
    if (childService != nullptr) {
        TransferFrontierLeafResource(engine, row, *childService);
        row.frontierChildService = PlayableServiceReference(*firstChildService);
    }
    else row.frontierChildService = {};
    if (!BindSinglePlayableProgram(engine, resource, programBank, 0)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return QueueContinuationPrepareStatus::Failed;
    }
    scratch.storage.phase = harken::EngineFrontierAttemptPhase::Published;
    PublishVoiceCommandBatch(engine, &scratch.directCommandReservation,
        {preparedVoice.commands.data(), preparedVoice.commandCount});
    scratch.directCommandsReserved = false;
    if (!engine.timelinePool.ReleasePreparedTransactionPublication(&scratch.queueTransactions)) {
        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return QueueContinuationPrepareStatus::Failed;
    }
    if (!TransferFrontierAttempt(engine, scratch)) {
engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        return QueueContinuationPrepareStatus::Failed;
    }
    row.phase = harken::EnginePlayableStartPhase::Filed;
    resource.phase = harken::EnginePlayableStartPhase::Filed;
    return QueueContinuationPrepareStatus::Prepared;
}

// Promote a completed nested Queue to its owning Queue so the outer
// selection advances only after the nested instance has really ended.
QueueContinuationPrepareStatus PromoteNestedQueueParent(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept {
    if (!row.queueNestedParentPending ||
        !row.queueParentInstance.Valid() ||
        row.QueuePayload().queueParentContainerStableId == VnObjectId{} ||
        row.QueuePayload().queueParentProgramSemanticFingerprint == 0) {
        return QueueContinuationPrepareStatus::Failed;
    }
    harken::PlayableWorldViewV1 world{};
    const harken::ContainerProgramViewV3* program = nullptr;
    if (row.queueWorldUsesCurrentAuthority) {
        world = engine.variables.CurrentPlayableWorld();
        if (world.generation != row.Invocation().worldGeneration) return QueueContinuationPrepareStatus::Failed;
    } else if (row.Invocation().packLease.leaseToken != 0) {
        return QueueContinuationPrepareStatus::Failed;
    } else {
        world = row.QueueWorld();
    }
    for (std::uint32_t index = 0; index < world.containerCount; ++index) {
        const auto& candidate = world.containers[index];
        if (candidate.containerStableId == row.QueuePayload().queueParentContainerStableId &&
            candidate.programSemanticFingerprint ==
                row.QueuePayload().queueParentProgramSemanticFingerprint) {
            program = &candidate;
            break;
        }
    }
    if (program == nullptr ||
        (program->mode != harken::ContainerModeV1::SequenceQueue &&
         program->mode != harken::ContainerModeV1::RandomQueue)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    harken::EffectiveQueueState parentCurrent{};
    harken::EffectiveQueueState parentNext{};
    bool parentReset = false;
    if (!engine.queueInstances.ResolveNextSelection(
            row.queueParentInstance, &parentCurrent, &parentNext,
            &parentReset)) {
        return QueueContinuationPrepareStatus::Failed;
    }
    const harken::QueueSequenceStepStatus parentStep =
        parentReset
            ? harken::QueueSequenceStepStatus::Successor
            : ResolveQueueStep(engine, *program, row.QueueParentRandomSeed(),
                               parentCurrent, &parentNext);
    if (parentStep == harken::QueueSequenceStepStatus::Invalid) return QueueContinuationPrepareStatus::Failed;
    const harken::QueueInstanceToken nested = row.queueInstance;
    const auto stagedFields = [&]() {
        return std::tie(row.queueInstance, row.queueParentInstance, row.QueuePayload().queueContainerStableId,
            row.QueuePayload().queueProgramSemanticFingerprint, row.QueueCheckpointKey(), row.QueueRandomSeed(),
            row.queueRandomSeedValid, row.queueResumePosition, row.queueNestedParentPending,
            row.queueNaturalEnd, row.queueFinalSourceTombstoned, row.queueSignalOnlyNoOverlap,
            row.queueDeferredNeedsFullPreparation, row.queueContinuationPrepared,
            row.QueueFiling().queueDecisionCommitted, row.QueuePayload().queueCurrentCompletion, row.QueueFiling().queueDecision,
            row.QueueFiling().queueConditional, row.QueuePayload().queueParentContainerStableId,
            row.QueuePayload().queueParentProgramSemanticFingerprint, row.QueueParentCheckpointKey(),
            row.QueueParentInitialState(), row.QueueParentResetInitialState(),
            row.QueueParentRandomSeed(), row.queueParentRandomSeedValid, row.queueParentResumePosition);
    };
    const auto original = std::apply([](const auto&... fields) { return std::tuple{fields...}; }, stagedFields());
    row.queueInstance = row.queueParentInstance;
    row.queueParentInstance = {};
    row.QueuePayload().queueContainerStableId = row.QueuePayload().queueParentContainerStableId;
    row.QueuePayload().queueProgramSemanticFingerprint =
        row.QueuePayload().queueParentProgramSemanticFingerprint;
    row.QueueCheckpointKey() = row.QueueParentCheckpointKey();
    row.QueueRandomSeed() = row.QueueParentRandomSeed();
    row.queueRandomSeedValid = row.queueParentRandomSeedValid;
    row.queueResumePosition = row.queueParentResumePosition;
    row.queueNestedParentPending = false;
    row.queueNaturalEnd = false;
    row.queueFinalSourceTombstoned = false;
    row.queueSignalOnlyNoOverlap = false;
    row.queueDeferredNeedsFullPreparation = false;
    row.queueContinuationPrepared = false;
    row.QueueFiling().queueDecisionCommitted = false;
    row.QueuePayload().queueCurrentCompletion = {};
    row.QueueFiling().queueDecision = {};
    row.QueueFiling().queueConditional = {};
    row.QueuePayload().queueParentContainerStableId = {};
    row.QueuePayload().queueParentProgramSemanticFingerprint = 0;
    row.QueueParentCheckpointKey() = {};
    row.QueueParentInitialState() = {};
    row.QueueParentResetInitialState() = {};
    row.QueueParentRandomSeed() = {};
    row.queueParentRandomSeedValid = false;
    row.queueParentResumePosition = false;
    if (parentStep == harken::QueueSequenceStepStatus::NaturalEnd) {
        if (!engine.ReleaseOriginalQueue(nested)) {
            stagedFields() = original;
            return QueueContinuationPrepareStatus::Failed;
        }
        row.queueNaturalEnd = true;
        row.queueFinalSourceTombstoned = true;
        (void)engine.playableInstances.AdvanceLifecycle(
            row.rootInstance, harken::PlayableLifecycle::LogicalComplete);
        row.controlLifecycle = harken::PlayableControlLifecycle::LogicalComplete;
        row.controlReason = harken::PlayableControlReason::Natural;
        return QueueContinuationPrepareStatus::NaturalEnd;
    }
    const auto resumed =
        StartSignalOnlyNoOverlapSuccessor(engine, world, *program, row);
    if (resumed != QueueContinuationPrepareStatus::Prepared) {
        stagedFields() = original;
        if (resumed == QueueContinuationPrepareStatus::NaturalEnd) {
            row.queueNestedParentPending = false;
            row.queueNaturalEnd = true;
            row.queueFinalSourceTombstoned = true;
            row.pendingFutureCount = 0;
        }
        return resumed;
    }
    if (!engine.ReleaseOriginalQueue(nested)) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    return QueueContinuationPrepareStatus::Prepared;
}

bool CompleteScheduledQueueChild(harken::Engine& engine,
    harken::PlayableInstanceHandle instance, std::uint64_t outcomeOrdinal) noexcept {
    const auto view = engine.playableInstances.Classify(instance);
    if (!view.live) return false;
    if (view.kind == harken::PlayableKind::Container) {
        harken::ContainerPlaybackRow playback{};
        if (!engine.containerPlayback.Capture(instance, &playback) || playback.loopLimit != 1 ||
            (playback.mode != static_cast<std::uint8_t>(harken::ContainerModeV1::Random) &&
             playback.mode != static_cast<std::uint8_t>(harken::ContainerModeV1::Sequence))) return false;
        if (playback.activeChild != 0 &&
            (!CompleteScheduledQueueChild(engine, playback.activeChild, outcomeOrdinal) ||
             !ConsumeNaturalContainerChild(engine, instance, playback.activeChild))) return false;
        if (!engine.containerPlayback.Capture(instance, &playback) ||
            playback.completedSelections != 1 || playback.lastConsumedOutcomeOrdinal == 0) return false;
        if (playback.phase < harken::ContainerPlaybackPhase::LogicalComplete &&
            !engine.containerPlayback.MarkLogicalComplete(instance)) return false;
    }
    return PublishNaturalPlayableCompletion(engine, instance, outcomeOrdinal);
}

bool FailQueueForInvalidation(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t failureFrame, harken::QueueFailureReason failureReason,
    harken::ConditionalQueueActivation activation,
    harken::PlayableControlReason controlReason) noexcept {
    harken::QueueFailureDisposition disposition =
        harken::QueueFailureDisposition::Stale;
    if (row.HasFeatureArrays() && row.QueuePayload().nativeTransitionPending) {
        // The native transition retains its filing until its own abort fences return.
        disposition = row.QueueFiling().queueConditional.Valid()
            ? engine.queueInstances.FailContainer(row.queueInstance, row.QueueFiling().queueConditional,
                activation, failureReason, failureFrame)
            : engine.queueInstances.FailContainerBeforeConditional(row.queueInstance, failureReason, failureFrame);
        if (disposition == harken::QueueFailureDisposition::Stale ||
            disposition == harken::QueueFailureDisposition::DeferredByFrontier) return false;
    } else if (row.queueContinuationPrepared && row.QueueFiling().queueDecision.Valid() &&
        row.QueueFiling().queueConditional.Valid()) {
        disposition = engine.queueInstances.FailContainer(
            row.queueInstance, row.QueueFiling().queueConditional,
            activation, failureReason, failureFrame);
        if (disposition == harken::QueueFailureDisposition::Stale ||
            disposition == harken::QueueFailureDisposition::DeferredByFrontier) {
            return false;
        }
        const bool cancelled = !row.QueueFiling().queueDecisionCommitted;
        const auto invalidation = cancelled
            ? harken::DecisionInvalidationDisposition::NotEligible
            : engine.decisions.Invalidate(row.QueueFiling().queueDecision);
        bool decisionStopped =
            cancelled
                ? (engine.decisions.IsCancelled(row.QueueFiling().queueDecision) ||
                   engine.decisions.Cancel(row.QueueFiling().queueDecision))
                : invalidation == harken::DecisionInvalidationDisposition::NewlyInvalidated ||
                  invalidation == harken::DecisionInvalidationDisposition::AlreadyInvalidated;
        if (!decisionStopped && !cancelled &&
            invalidation == harken::DecisionInvalidationDisposition::NotEligible) {
            harken::DecisionCommittedSnapshot stopped{};
            decisionStopped = engine.decisions.CaptureCommitted(row.QueueFiling().queueDecision, &stopped) &&
                (stopped.audioState == harken::AudioGroupState::DeadlineInvalidated ||
                 stopped.audioState == harken::AudioGroupState::PostStartDeadlineInvalidated ||
                 stopped.audioState == harken::AudioGroupState::Retired);
        }
        if (!decisionStopped ||
            !engine.queueInstances.RetireConditionalForAbort(
                row.queueInstance, row.QueueFiling().queueConditional,
                row.QueueFiling().queueDecision)) {
            return false;
        }
        const std::uint32_t arrivalCount =
            row.QueueFiling().queueSameProgramKey
                ? 0u
                : row.QueueFiling().queueSuccessorScheduleLeafCount > 1
                ? row.QueueFiling().queueSuccessorScheduleLeafCount
                : 1u;
        const std::uint32_t arrivalBase =
            row.QueueFiling().queueSuccessorScheduleBase;
        const harken::TimelineArmToken arrivalArm =
            row.QueueFiling().queueSameProgramKey ? harken::TimelineArmToken{}
                                    : row.QueueFiling().queueSuccessorArm;
        BeginQueueSuccessorAbort(engine, row);
        row.queueArrivalDecision = row.QueueFiling().queueDecision;
        row.QueuePayload().queueArrivalArmGroup = row.QueueFiling().queueArmGroup;
        row.QueuePayload().queueArrivalArm = arrivalArm;
        row.QueuePayload().queueArrivalSourceArm = row.QueuePayload().queueSourceArm;
        row.QueuePayload().queueArrivalSourceControlArmCount =
            row.QueueFiling().queueSourceControlArmCount;
        row.QueuePayload().queueArrivalTransitionGroupArmCount =
            row.QueueFiling().queueTransitionGroupArmCount;
        row.QueuePayload().queueArrivalTransition = row.QueueFiling().queueTransition;
        row.QueuePayload().queueArrivalScheduleBase = arrivalBase;
        row.QueuePayload().queueArrivalScheduleLeafCount = arrivalCount;
        row.queueArrivalUsesSuccessorStorage = arrivalCount > 1;
        row.queueArrivalDecisionCancelled = cancelled;
        row.QueueFiling().queueDecision = {};
        row.QueueFiling().queueArmGroup = {};
        row.QueuePayload().queueSourceArm = {};
        row.QueueFiling().queueSourceControlArmCount = 0;
        row.ClearQueueSourcePrograms();
        row.QueueFiling().queueTransitionGroupArmCount = 0;
        row.QueueFiling().queueTransitionGroupArms.Clear();
        row.QueueFiling().queueTransition = {};
        row.QueueFiling().queueTransitionEndFrame = 0;
        row.QueueFiling().queueSameProgramKey = false;
        // The original successor pair remains until its strict native End.
        // Arrival retirement owns a separate alias and cannot erase this one.
        row.QueueFiling().queueConditional = {};
        row.QueuePayload().queuePreparedPages = {};
        row.queueContinuationPrepared = false;
        row.QueueFiling().queueDecisionCommitted = false;
    } else {
        disposition = engine.queueInstances.FailContainerBeforeConditional(
            row.queueInstance, failureReason, failureFrame);
        if (disposition == harken::QueueFailureDisposition::Stale ||
            disposition == harken::QueueFailureDisposition::DeferredByFrontier) {
            return false;
        }
        if (row.QueueFiling().queueDecision.Valid()) {
            if (!TransferDecisionRetirement(engine, row.QueueFiling().queueDecision, true)) {
                return false;
            }
            row.QueueFiling().queueDecision = {};
        }
    }
    if (harken::IsBoundKnownCompletionPredicate(
            row.QueuePayload().queueCurrentCompletion)) {
        if (!ClearQueueCompletionOwner(engine, row.renderHandle,
                row.QueuePayload().queueCurrentCompletion)) {
            return false;
        }
        row.QueuePayload().queueCurrentCompletion = {};
    }
    if (row.queueSuccessorDecision.Valid()) {
        if (!TransferDecisionRetirement(engine, row.queueSuccessorDecision, true)) {
            return false;
        }
        row.queueSuccessorDecision = {};
    }
    row.queueAbortRequested = true;
    row.queueNaturalEnd = true;
    row.queueSignalOnlyNoOverlap = false;
    row.queueDeferredNeedsFullPreparation = false;
    row.controlLifecycle =
        harken::PlayableControlLifecycle::FailingSourceActive;
    row.controlReason = controlReason;
    row.pendingFutureCount = 0;
    return true;
}

bool FailQueueForWorldReplacement(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t failureFrame) noexcept {
    return FailQueueForInvalidation(
        engine, row, failureFrame,
        harken::QueueFailureReason::WorldReplaced,
        harken::ConditionalQueueActivation::InvalidatedIdentity,
        harken::PlayableControlReason::ContentRevision);
}

bool FailQueueForTransportReset(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t failureFrame) noexcept {
    const bool failed = FailQueueForInvalidation(
        engine, row, failureFrame,
        harken::QueueFailureReason::TransportReset,
        harken::ConditionalQueueActivation::InvalidatedTransport,
        harken::PlayableControlReason::None);
    if (failed) {
        row.controlLifecycle =
            harken::PlayableControlLifecycle::Cancelling;
        row.controlReason = harken::PlayableControlReason::None;
    }
    return failed;
}

const harken::ContainerProgramViewV3* ResolveVariableControlProgram(
    harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row) noexcept {
    if (!row.variableControlWorldUsesCurrentAuthority &&
        row.Invocation().packLease.leaseToken != 0) {
        return row.Invocation().packPlaybackView.ResolveContainer(
            row.root.stableId, row.root.expectedProgramSemanticFingerprint).programView;
    }
    const harken::PlayableWorldViewV1 world =
        row.variableControlWorldUsesCurrentAuthority
            ? engine.variables.CurrentPlayableWorld()
            : row.VariableControlWorld();
    if (world.generation != row.Invocation().worldGeneration) return nullptr;
    for (std::uint32_t index = 0; index < world.containerCount; ++index) {
        const harken::ContainerProgramViewV3& candidate =
            world.containers[index];
        if (candidate.mode == harken::ContainerModeV1::VariableControl &&
            candidate.containerStableId == row.root.stableId &&
            candidate.programSemanticFingerprint ==
                row.root.expectedProgramSemanticFingerprint) {
            return &candidate;
        }
    }
    return nullptr;
}

harken::EnginePlayableServiceRow* ResolveTransparentMusicSource(harken::Engine& engine,
    harken::EnginePlayableServiceRow& root, bool requireFinal, bool* stale) noexcept {
    if (stale != nullptr) *stale = false;
    auto* source = &root;
    // Follow the selected occurrence through transparent wrappers. A
    // wrapper with simultaneous or future siblings is not a music clock.
    for (std::size_t depth = 0; source != nullptr && depth < engine.playableServices.size(); ++depth) {
        if (source->scheduleAggregate != nullptr && source->scheduleAggregate->committed &&
            source->scheduleAggregate->music != nullptr) return source;
        harken::EngineScheduleAggregateChild* only = nullptr;
        const auto* repeat = source->scheduleAggregate != nullptr ? source->scheduleAggregate->trackRepeat.get() : nullptr;
        if (repeat != nullptr && requireFinal && !repeat->finalPassMaterialized) break;
        const auto accept = [&](auto& edge) {
            if (repeat != nullptr && edge.loopIteration + UINT64_C(1) != repeat->nextIteration)
                return edge.logicalComplete && edge.outcome.kind == harken::PlayableTerminalKind::NaturalCompletion;
            if (only != nullptr) return false;
            only = &edge;
            return true;
        };
        if (source->scheduleAggregate != nullptr) {
            if (!source->scheduleAggregate->committed || source->scheduleAggregate->cancellationRequested ||
                source->scheduleAggregate->failureReason != harken::PlayableControlReason::None ||
                !source->scheduleAggregate->VisitChildren(accept)) break;
        }
        if (source->scheduleTerminalChild != nullptr && !accept(*source->scheduleTerminalChild)) break;
        if (source->scheduleVariableChildren != nullptr || only == nullptr || only->pendingEntry ||
            !only->lifecycleOwned || only->logicalComplete || only->resourcesReleased) break;
        if (source->scheduleAggregate != nullptr && source->scheduleAggregate->ordinary != nullptr) {
            const auto& ordinary = *source->scheduleAggregate->ordinary;
            if (ordinary.unpublished != nullptr || (!ordinary.exhausted &&
                (ordinary.loopLimit != 1 || ordinary.plannedSelections != 1 || ordinary.tail != only))) break;
        } else if (source->root.kind == harken::PlayableKindV1::Container) {
            harken::ContainerPlaybackRow playback{};
            if (!engine.containerPlayback.Capture(source->ownerInstance, &playback) ||
                playback.expectedScheduleEpoch != source->ownerEpoch || playback.loopLimit != 1 ||
                (playback.mode != static_cast<std::uint8_t>(harken::ContainerModeV1::Random) &&
                 playback.mode != static_cast<std::uint8_t>(harken::ContainerModeV1::Sequence))) break;
        }
        auto* nested = engine.ResolvePlayableService(only->service);
        if (nested == nullptr || !harken::Engine::SameSelectionServiceReference(
                nested->parentService, PlayableServiceReference(*source)) ||
            nested->invocation != root.invocation || nested->invocationGeneration != root.invocationGeneration) {
            if (stale != nullptr) *stale = true;
            return nullptr;
        }
        const auto view = engine.playableInstances.Classify(nested->ownerInstance);
        if (!view.live || view.scheduleEpoch != nested->ownerEpoch || view.parent != source->ownerInstance) {
            if (stale != nullptr) *stale = true;
            return nullptr;
        }
        source = nested;
    }
    return nullptr;
}

bool MusicBoundaryFitsWrappers(harken::Engine& engine, harken::EnginePlayableServiceRow& root,
    harken::EnginePlayableServiceRow& music, std::uint64_t frame, bool requireFinal) noexcept {
    for (auto* wrapper = &music; wrapper != &root;) {
        auto* parent = engine.ResolvePlayableService(wrapper->parentService);
        if (parent == nullptr) return false;
        const auto* edge = FindDirectScheduleAggregateChild(*parent, wrapper->ownerInstance, wrapper->ownerEpoch);
        if (edge == nullptr || (!edge->naturalClipDeadline.Empty() && edge->naturalClipDeadline.frame < frame) ||
            (parent->hasZeroWorkCompletion && parent->zeroWorkCompletionFrame > frame)) return false;
        if (parent->scheduleAggregate != nullptr && parent->scheduleAggregate->trackRepeat != nullptr) {
            const auto& repeat = *parent->scheduleAggregate->trackRepeat;
            if (frame < parent->startFrame || frame - parent->startFrame > repeat.inheritedEndOffsetFrames ||
                (requireFinal && (!repeat.finalPassMaterialized || frame - parent->startFrame < repeat.finalEndOffsetFrames)))
                return false;
        }
        wrapper = parent;
    }
    return true;
}

void ServiceNativeQueueFollowing(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t observed, std::uint64_t* blocking, std::uint64_t* publication) noexcept {
    if (row.scheduleVariableChildren == nullptr || row.phase == harken::EnginePlayableStartPhase::Cancelling ||
        row.queueAbortRequested) return;
    harken::PlayableWorldViewV1 world{};
    const harken::ContainerProgramViewV3* program = nullptr;
    if (ResolveQueueProgram(engine, row, &world, &program) != QueueProgramResolveStatus::Ok || program == nullptr) return;
    harken::EngineSourceExit* predecessor = nullptr;
    for (auto& exit : row.scheduleTerminalChild->sourceExits)
        if (exit->queueChain.recorded && exit->queueChain.original.Valid() &&
            exit->queueChain.conditional.version == row.QueueFiling().queueConditional.version &&
            engine.queueInstances.ProvePendingConditionalIdentity(row.queueInstance,
                exit->queueChain.conditional, exit->lifetime.Token()))
            predecessor = exit.get();
    for (std::size_t depth = 0; predecessor != nullptr && depth < engine.playableInstances.Capacity(); ++depth) {
        const auto version = predecessor->queueChain.next.version;
        const auto* child = PendingNativeQueueTarget(engine, row, version);
        if (!child) break;
        auto* following = PendingNativeQueueExit(engine, row, *child);
        if (!following) {
            auto* service = engine.ResolvePlayableService(child->service);
            if (!service || !PrepareFollowingNativeQueueMusicTransition(engine, row, *predecessor,
                    *program, world, *service)) break;
            // Preparing a child can grow the vector and invalidate the old reference.
            child = PendingNativeQueueTarget(engine, row, version);
            if (!child) break;
            following = PendingNativeQueueExit(engine, row, *child);
        }
        predecessor = following;
    }
    for (auto& child : *row.scheduleVariableChildren)
        for (auto& exit : child.sourceExits) {
            if (exit->queueFollowingFiling == nullptr) continue;
            auto& filing = *exit->queueFollowingFiling;
            if (!engine.queueInstances.ProvePendingConditionalIdentity(row.queueInstance,
                filing.queueConditional, filing.queueDecision)) continue;
            if (publication != nullptr) *publication = std::max(*publication,
                RollingPlayablePublicationFrame(engine, observed, filing.queueTransitionEndFrame));
            const auto ready = CommitNativeQueueFutureDecision(engine, row, filing, exit->queueChain.pages);
            if (ready < 0) {
                engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return;
            }
            if (ready == 0 && blocking != nullptr) *blocking = std::min(*blocking, exit->control.fadeStartFrame);

            // A newly prepared target can enter and leave within one audio block.
            // File the source's remaining sounds before the parent closes that page.
            const auto* target = PendingNativeQueueTarget(engine, row, filing.queueConditional.version);
            auto* service = target ? engine.ResolvePlayableService(target->service) : nullptr;
            if (!service || !service->queueMode || !service->scheduleTerminalChild ||
                service->queueNaturalEnd || service->QueuePayload().nativeTransitionPending) continue;
            auto* source = engine.ResolvePlayableService(service->scheduleTerminalChild->service);
            if (!source || !source->queueMode || !source->queueContinuationPrepared ||
                source->QueuePayload().preparedTerminalRender) continue;
            harken::PlayableWorldViewV1 sourceWorld{};
            const harken::ContainerProgramViewV3* sourceProgram = nullptr;
            if (ResolveQueueProgram(engine, *source, &sourceWorld, &sourceProgram) == QueueProgramResolveStatus::Ok)
                PrepareQueueLookahead(engine, *source, sourceWorld, *sourceProgram);
        }
}

bool RetireNativeQueueFollowing(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t observed, bool all) noexcept {
    const auto retire = [&](harken::EngineScheduleAggregateChild& child) noexcept {
        for (auto& exit : child.sourceExits) {
            if (exit->queueFollowingFiling == nullptr) continue;
            auto& filing = *exit->queueFollowingFiling;
            if (!all && engine.queueInstances.ProvePendingConditionalIdentity(row.queueInstance,
                filing.queueConditional, filing.queueDecision)) continue;
            harken::EngineScheduleAggregateChild* targetOwner = nullptr;
            if (filing.queueSuccessorOccurrence.generation != 0) {
                if (row.scheduleVariableChildren != nullptr) for (auto& target : *row.scheduleVariableChildren) {
                    if (target.queueSelectionVersion != exit->queueChain.next.version) continue;
                    if (target.queueRetiringOccurrence.generation != 0 &&
                        (target.queueRetiringOccurrence.slot != filing.queueSuccessorOccurrence.slot ||
                         target.queueRetiringOccurrence.generation != filing.queueSuccessorOccurrence.generation)) continue;
                    if (targetOwner != nullptr) return false;
                    targetOwner = &target;
                }
                if (targetOwner == nullptr) return false;
            }
            if (filing.queueDecision.slot >= engine.decisionRetirements.size()) return false;
            auto& retirement = engine.decisionRetirements[filing.queueDecision.slot];
            if (retirement.decision.Valid()) return false;
            harken::DecisionCommittedSnapshot decision{};
            const bool committed = engine.decisions.CaptureCommitted(filing.queueDecision, &decision);
            if (committed) {
                const auto invalidated = engine.decisions.Invalidate(filing.queueDecision);
                if (invalidated == harken::DecisionInvalidationDisposition::NotEligible &&
                    decision.consumedSlices != decision.sliceCount) return false;
            } else if (!engine.decisions.IsOpen(filing.queueDecision) && !engine.decisions.IsCancelled(filing.queueDecision))
                return false;
            if (!ReleaseServiceFutureBindings(engine, filing.queueDecision, observed, filing.queueTransition)) return false;
            if (!committed && !engine.decisions.IsCancelled(filing.queueDecision) &&
                !engine.decisions.Cancel(filing.queueDecision)) return false;
            harken::ArmGroupSnapshot arms{};
            if (!engine.armGroups.Capture(filing.queueArmGroup, &arms) ||
                (arms.state != harken::ArmGroupState::Retiring &&
                 !engine.armGroups.BeginRetire(filing.queueArmGroup))) return false;
            if (targetOwner != nullptr) targetOwner->queueRetiringOccurrence = filing.queueSuccessorOccurrence;
            filing.queueSuccessorOccurrence = {};
            retirement.decision = filing.queueDecision;
            retirement.cancelled = !committed;
            retirement.group = filing.queueArmGroup;
            retirement.transition = filing.queueTransition;
            retirement.rootInstance = row.rootInstance;
            retirement.rootScheduleEpoch = engine.playableInstances.Classify(row.rootInstance).scheduleEpoch;
            retirement.phase = harken::EngineDecisionOwnershipPhase::ActiveArrival;
            exit->queueFollowingFiling.reset();
        }
        return true;
    };
    if (row.scheduleTerminalChild != nullptr && !retire(*row.scheduleTerminalChild)) return false;
    if (row.scheduleVariableChildren != nullptr)
        for (auto& child : *row.scheduleVariableChildren) if (!retire(child)) return false;
    return true;
}

bool PromoteNativeQueueFollowing(harken::Engine& engine, harken::EnginePlayableServiceRow& row) noexcept {
    if (row.scheduleTerminalChild == nullptr) return false;
    harken::QueueInstanceSnapshot queue{};
    if (!engine.queueInstances.Capture(row.queueInstance, &queue)) return false;
    for (auto& exit : row.scheduleTerminalChild->sourceExits) {
        if (exit->queueFollowingFiling == nullptr || exit->queueChain.conditional.version != queue.pendingVersion ||
            !engine.queueInstances.ProvePendingConditionalIdentity(row.queueInstance,
                exit->queueFollowingFiling->queueConditional, exit->queueFollowingFiling->queueDecision)) continue;
        row.QueueFiling() = *exit->queueFollowingFiling;
        row.QueueNextState() = exit->queueChain.next;
        row.QueuePayload().queuePreparedPages = exit->queueChain.pages;
        row.QueuePayload().queueTicket = exit->queueChain.ticket;
        row.QueuePayload().nativeTransitionPending = true;
        row.QueuePayload().nativeTransitionApplied = false;
        exit->queueFollowingFiling.reset();
        return true;
    }
    return false;
}

} // namespace harken_api
