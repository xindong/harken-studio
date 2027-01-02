#include "harken/core/QueuePageConditionalReceiver.h"
#include "harken/render/FrontierTimelineFinalizer.h"
#include "harken/core/ImmediateActionLane.h"
#include "harken/core/OriginalImmediateLaneConditionalProjection.h"
#include "harken/render/VoicePool.h"
#include "harken/core/VariableControlRuntime.h"
#include "harken/core/QueueRuntime.h"
#include "harken/core/OccurrenceStatePool.h"
#include "harken/core/ArmGroupTable.h"
#include "harken/core/PinnedSnapshot3.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <limits>

namespace harken {
namespace {

TimelineExecutionOrder OrderOf(const ConsumedEvent& event) noexcept {
    return {event.executeFrame, event.logicCommitSequence, event.executionOrdinal,
        event.eventIndex, event.transactionOrdinal, event.subeventPhase, event.rowSequence};
}

bool SameScope(const FrontierOwnerIdentity& owner, const AuthoredStopOperationIdentity& stop) noexcept {
    return (owner.invocation == stop.root && owner.invocationEpoch == stop.sourceEpoch) ||
        (owner.child == stop.root && owner.childEpoch == stop.sourceEpoch) ||
        (owner.parent == stop.root && owner.parentEpoch == stop.sourceEpoch);
}

bool SameArm(TimelineArmToken a, TimelineArmToken b) noexcept {
    return a.slot == b.slot && a.generation == b.generation &&
        a.renderSlot == b.renderSlot && a.renderGeneration == b.renderGeneration;
}

} // namespace

struct FrontierTimelineFinalizer::Impl {
    struct Event {
        ConsumedEvent source{};
        const ImmediateLaneEvent* laneSource = nullptr;
        VoiceTimelineEvent voice{};
        FrontierDueOperationRef operation{};
        VoiceTimelineReservation reservation{};
        VoiceTimelineReservationProof appendProof;
        TimelineArmTable::BoundAudioProof armProof;
        VariableTimelineInitializerProof initializerProof;
        const AuthoredStopFenceDescriptor* stop = nullptr;
        AuthoredStopOperationIdentity stopIdentity{};
        TimelineExecutionOrder order{};
        std::uint32_t representative = UINT32_MAX;
        std::uint32_t group = UINT32_MAX;
        std::uint8_t disposition = kTimelineDispositionApplied;
        bool controller = false;
        bool completesControl = false;
        bool reserved = false;
        bool stopApplying = false;
        bool stopApplied = false;
        bool resumed = false;
    };
    struct Group {
        SchedulePageGroupView view{};
        FrontierDecisionApplyProof decisionProof;
        VariableControlInstanceTable::FrontierSideProof sideProof;
        QueueInstanceTable::FrontierInitialProof queueProof;
        QueueInstanceTable::FrontierSignalProof signalProof;
        QueueInstanceTable::FrontierInitialCompletionProof queueCompletionProof;
        QueueInstanceTable::FrontierConditionalProof conditionalProof;
        TransitionInstancePool::FrontierProof transitionProof;
        QueueInstanceTable::FrontierConditionalSlice queueSlice = QueueInstanceTable::FrontierConditionalSlice::Activation;
        bool delayedActivation = false;
        bool variablePrelude = false;
        bool variableCompletion = false;
        bool initialQueuePrelude = false;
        bool initialQueueCompletion = false;
        bool conditionalQueueCompletion = false;
        FrontierActivation* activation = nullptr;
        Impl* owner = nullptr;
        std::uint32_t index = 0;
        FrontierReceiptReason failure = FrontierReceiptReason::None;
        AuthoredStopOperationIdentity cutoff{};
        bool audioWriter = false;
        bool applied = false;
        std::uint32_t firstCompletionProof = 0;
        std::uint32_t completionProofCount = 0;
        bool resumed = false;
        bool savedPending = false;
        std::uint32_t pageEntryRoot = UINT32_MAX;
        bool pageEntryFinished = false;
        bool completionPreflightReady = false;
        QueueConditionalCompletionMode completionPreflightMode = QueueConditionalCompletionMode::InQuantum;
        std::uint32_t completionPreflightOffset = 0;
    };
    struct OrderRef {
        TimelineExecutionOrder order{};
        std::uint32_t index = 0;
        bool group = false;
    };
    struct PendingEvent {
        std::uint64_t work = 0;
        TimelineExecutionOrder order{};
        TimelineTransactionProgramRef program{};
        FrontierEventBinding frontier{};
        TimelineArmToken armToken{};
        TransactionId transactionId = 0;
        std::uint64_t payload = 0;
        std::uint32_t txnSlot = 0;
        bool frozenTxnValid = false;
        bool authoredFadeOutCandidate = false;
        bool controller = false;

        PendingEvent() = default;
        PendingEvent(std::uint64_t pendingWork, const ConsumedEvent& source, bool isController) noexcept
            : work(pendingWork), order(OrderOf(source)), program(source.program), frontier(source.frontier),
              armToken(source.armToken), transactionId(source.transactionId), payload(source.payload),
              txnSlot(source.txnSlot), frozenTxnValid(source.frozenTxnValid),
              authoredFadeOutCandidate(source.authoredFadeOutCandidate), controller(isController) {}

        ConsumedEvent Restore() const noexcept {
            ConsumedEvent source{};
            source.executeFrame = order.executeFrame;
            source.logicCommitSequence = order.logicCommitSequence;
            source.executionOrdinal = order.executionOrdinal;
            source.eventIndex = order.eventIndex;
            source.transactionOrdinal = order.transactionOrdinal;
            source.subeventPhase = order.subeventPhase;
            source.rowSequence = order.rowSequence;
            source.program = program;
            source.frontier = frontier;
            source.armToken = armToken;
            source.transactionId = transactionId;
            source.payload = payload;
            source.txnSlot = txnSlot;
            source.frozenTxnValid = frozenTxnValid;
            source.authoredFadeOutCandidate = authoredFadeOutCandidate;
            return source;
        }
    };
    struct PendingGroup {
        std::uint64_t work = 0;
        ScheduleGroupSliceIdentity identity{};
        TimelineExecutionOrder order{};
        const FrontierGroupBinding* original = nullptr;
    };
    struct StagedLaneStart {
        const ImmediateLaneEvent* source = nullptr;
        const TimelineArmTable::LaneAudioProof* arm = nullptr;
        const VoiceTimelineReservationProof* reservation = nullptr;
        const VariableTimelineInitializerProof* initializer = nullptr;
    };

    VoicePool& voices;
    TimelineArmTable& arms;
    DecisionTable* decisions = nullptr;
    const ScheduledTransactionPool* pool = nullptr;
    VariableControlInstanceTable* variableControls = nullptr;
    QueueInstanceTable* queues = nullptr;
    const OccurrenceStatePool* occurrences = nullptr;
    const CompositeCompletionOwnerPool* composites = nullptr;
    const ArmGroupTable* armGroups = nullptr;
    TransitionInstancePool* transitions = nullptr;
    const ImmediateActionLane* immediateLane = nullptr;
    const ImmediateLaneBucket* immediateLaneBucket = nullptr;
    std::uint32_t immediateLaneSlot = UINT32_MAX;
    std::uint32_t immediateLaneGeneration = 0;
#if !defined(HARKEN_RT_QUALIFICATION)
    void (*variableSliceClaimHook)(void*) = nullptr;
    void* variableSliceClaimContext = nullptr;
    void (*queueFutureValidatedHook)(void*) = nullptr;
    void (*queueFutureClaimedHook)(void*) = nullptr;
    void (*queueFutureAppliedHook)(void*, std::uint16_t) = nullptr;
    void* queueFutureHookContext = nullptr;
    bool queueFutureBeforeBucketClaim = false;
    ScheduleGroupSliceIdentity queueLaneProbeGroup{};

    Group* SelectedLaneQueueProbe(bool continuation) noexcept {
        if (!continuation || !laneMode || !queueLaneProbeGroup.Exact() ||
            immediateLane == nullptr || frames == 0) return nullptr;
        Group* selected = nullptr;
        for (std::uint32_t index = 0; index < groupCount; ++index) {
            auto& group = groups[index];
            if (!(group.view.identity == queueLaneProbeGroup)) continue;
            const auto* binding = group.view.frontier;
            if (selected != nullptr || binding == nullptr ||
                group.view.identity.backing != ScheduleGroupBacking::ImmediateLane ||
                (binding->role != FrontierGroupRole::EntryMember &&
                 !(binding->role == FrontierGroupRole::Future && group.initialQueueCompletion)) ||
                binding->operation.order.executeFrame / frames != DueQuantum() ||
                (!binding->queueInitial.Valid() && !binding->queueConditional.Valid()) ||
                group.failure != FrontierReceiptReason::None) return nullptr;
            selected = &group;
        }
        return selected;
    }

    bool ProbeLaneReceipt(const ImmediateLaneBucketClaimReceipt& receipt,
        const ImmediateLaneBucket* bucket) const noexcept {
        if (pool == nullptr || immediateLane == nullptr || bucket == nullptr ||
            bucket->quantum != DueQuantum() || receipt.Slot() != immediateLaneSlot ||
            receipt.Generation() != immediateLaneGeneration ||
            !immediateLane->ValidateClaimReceipt(receipt, bucket)) return false;
        for (std::uint32_t index = 0; index < groupCount; ++index)
            if (!pool->ValidateImmediateLaneGroupClaim(groups[index].view.identity,
                    groups[index].view.lease, receipt)) return false;
        return true;
    }

    void ProbeLaneApplied(bool continuation) noexcept {
        auto* selected = SelectedLaneQueueProbe(continuation);
        if (selected == nullptr || !selected->applied || selected->view.lease == nullptr ||
            selected->view.lease->Capture().state != AudioSliceState::SliceApplied) return;
        for (std::uint32_t index = 0; index < groupCount; ++index)
            if (!groups[index].applied || groups[index].view.lease == nullptr ||
                groups[index].view.lease->Capture().state != AudioSliceState::SliceApplied) return;
        if (queueFutureAppliedHook != nullptr)
            queueFutureAppliedHook(queueFutureHookContext, selected->view.identity.sliceIndex);
    }

    static bool QueueFutureProbe(const Group& group) noexcept {
        return !group.owner->laneMode && group.view.identity.backing == ScheduleGroupBacking::Page &&
            group.view.frontier != nullptr && group.view.frontier->role == FrontierGroupRole::Future &&
            group.view.frontier->queueConditional.Valid() && group.failure == FrontierReceiptReason::None;
    }

    static void AfterSliceClaim(void* opaque) noexcept {
        const auto& group = *static_cast<Group*>(opaque);
        bool variable = group.view.frontier->variableSide.Valid();
        if (group.view.frontier->role == FrontierGroupRole::Coordinator) {
            for (std::uint32_t index = 0; index < group.owner->groupCount; ++index) {
                const auto& binding = *group.owner->groups[index].view.frontier;
                variable = variable || (binding.role == FrontierGroupRole::EntryMember &&
                    binding.entry == group.view.frontier->entry && binding.variableSide.Valid());
            }
        }
        if (variable && group.owner->variableSliceClaimHook != nullptr)
            group.owner->variableSliceClaimHook(group.owner->variableSliceClaimContext);
        if (QueueFutureProbe(group) && group.owner->queueFutureClaimedHook != nullptr)
            group.owner->queueFutureClaimedHook(group.owner->queueFutureHookContext);
    }
#endif
    std::unique_ptr<DecisionParticipantRef[]> participants;
    std::uint32_t participantCapacity = 0;
    std::unique_ptr<TimelineArmTable::BoundAudioProof[]> completionProofs;
    std::uint32_t completionCapacity = 0;
    std::uint32_t completionCount = 0;
    std::uint32_t deferredStartCount = 0;
    StableRowStorage<Event> events;
    StableRowStorage<StagedLaneStart> stagedLaneStarts;
    ImmediateActionLane::EventStorageRegistration laneEventRegistration;
    std::uint32_t stagedLaneStartCount = 0;
    StableRowStorage<Group> groups;
    StableRowStorage<OrderRef> order;
    StableRowStorage<ImmediateLaneFrontierClaim> laneClaims;
    GrowingRowStorage<PendingEvent> pendingEvents;
    struct PendingEventSnapshot {
        std::uint64_t count = 0;
        std::uint64_t retiredEvents = 0;
        std::uint64_t groups = 0;
        std::uint64_t retiredGroups = 0;
    };
    PinnedSnapshot3<PendingEventSnapshot> pendingEventSnapshot;
    PendingEventSnapshot capturedPendingEvents{};
    ScheduledTransactionPool::PendingEventStorageRegistration pendingEventRegistration;
    GrowingRowStorage<PendingGroup> pendingGroups;
    std::uint32_t pendingEventCount = 0;
    std::uint32_t pendingGroupCount = 0;
    std::uint64_t nextPendingWork = 1;
    std::uint32_t eventCapacity = 0;
    std::uint32_t groupCapacity = 0;
    std::uint32_t eventCount = 0;
    std::uint32_t groupCount = 0;
    bool hasStreamStart = false;
    std::uint64_t quantum = 0;
    std::uint32_t frames = 0;
    bool laneOnly = false;
    bool laneMode = false;
    bool laneSourceResumed = false;
    std::uint64_t laneOriginalQuantum = 0;

    Impl(VoicePool& v, TimelineArmTable& a) : voices(v), arms(a) {}
    static bool PrepareLaneEvents(void* context, std::uint32_t demand) noexcept {
        auto& self = *static_cast<Impl*>(context);
        const auto count = std::min(self.eventCapacity, demand);
        return self.stagedLaneStarts.ConstructThrough(count) && self.events.ConstructThrough(count);
    }
    static bool PrepareLaneGroups(void* context, std::uint32_t demand) noexcept {
        auto& self = *static_cast<Impl*>(context);
        if (demand == 0) return true;
        return self.groups.ConstructThrough(self.groupCapacity) &&
            self.laneClaims.ConstructThrough(self.groupCapacity);
    }
    static bool PreparePendingEvents(void* context,
        ScheduledTransactionPool::PendingEventStorageDemand demand) noexcept {
        auto& self = *static_cast<Impl*>(context);
        PendingEventSnapshot latest{};
        if (self.pendingEventSnapshot.Capture(latest)) self.capturedPendingEvents = latest;
        const auto& captured = self.capturedPendingEvents;
        const auto required = [](std::uint32_t capacity, std::uint64_t capturedCount,
            std::uint64_t capturedRetired, std::uint64_t native, std::uint64_t retired) noexcept {
            std::uint64_t count = std::min<std::uint64_t>(capacity, capturedCount);
            if (retired == UINT64_MAX || retired < capturedRetired) return capacity;
            count += std::min<std::uint64_t>(capacity - count, retired - capturedRetired);
            count += std::min<std::uint64_t>(capacity - count, native);
            return static_cast<std::uint32_t>(count);
        };
        const auto requiredEvents = [&](std::uint32_t capacity) noexcept {
            return required(capacity, captured.count, captured.retiredEvents,
                demand.nativeEvents, demand.retiredEvents);
        };
        const auto eventCount = requiredEvents(self.events.Capacity());
        const auto pendingGroupCount = required(UINT32_MAX, captured.groups, captured.retiredGroups,
            demand.nativeGroups, demand.retiredGroups);
        return self.groups.ConstructThrough(std::min(self.groupCapacity, pendingGroupCount)) &&
            self.pendingEvents.ConstructThrough(requiredEvents(UINT32_MAX)) &&
            self.pendingGroups.ConstructThrough(pendingGroupCount) &&
            self.order.ConstructThrough(std::max(eventCount, self.events.ConstructedCount()) +
                self.groupCapacity) && self.events.ConstructThrough(eventCount);
    }
    void DecodeVoiceEvent(Event& event, const TimelineEventPayload& payload,
        std::uint16_t offset) noexcept {
        event.controller = payload.kind == TimelineEventKind::ControllerActivation;
        event.completesControl = payload.kind == TimelineEventKind::VariableWeight ||
            (payload.kind == TimelineEventKind::Start && (payload.reserved & kTimelineEventTransientStartArm) != 0) ||
            (payload.kind == TimelineEventKind::Stop && (payload.reserved & kTimelineEventTransientControlArm) != 0);
        event.voice = VoiceTimelineEvent{payload.kind};
        event.voice.offset = offset;
        if (!hasStreamStart && payload.kind == TimelineEventKind::Start) {
            const auto& arm = event.source.armToken;
            std::uint64_t token = 0;
            hasStreamStart = voices.CaptureStreamRingToken(
                (std::uint64_t{arm.renderGeneration} << 32u) | arm.renderSlot, &token) ||
                !voices.TimelineStreamStartReady(arm.renderSlot, arm.renderGeneration);
        }
        event.voice.envelopeDirection = payload.envelopeDirection;
        event.voice.authoredFadeOutCandidate = event.source.authoredFadeOutCandidate;
        event.voice.authoredRootStop = payload.kind == TimelineEventKind::Stop &&
            (payload.reserved & kTimelineEventAuthoredRootStop) != 0;
        event.voice.frame = payload.envelopeStartFrame;
        event.voice.endFrame = payload.envelopeEndFrame;
        event.voice.envelopeElapsedFrames = payload.envelopeElapsedFrames;
        event.voice.value = payload.sourceStartFrame;
        if (payload.kind == TimelineEventKind::VariableWeight) {
            event.voice.Weight().variableWeight = payload.variableWeight;
            event.voice.Weight().variableWeightOwner = payload.variableWeightOwner;
        }
        event.voice.envelopeCurve = payload.envelopeCurve;
        event.voice.order = event.order;
        if (payload.kind == TimelineEventKind::Stop) {
            event.voice.Stop().authoredStopOperation = payload.authoredStopOperation;
            event.voice.Stop().controlCause = payload.controlCause;
        }
    }
    std::uint64_t DueQuantum() const noexcept { return laneSourceResumed ? laneOriginalQuantum : quantum; }
    QueueFrontierSourceWaitContext SourceWaitContext() const noexcept {
        return {immediateLane, immediateLaneBucket, decisions, immediateLaneSlot};
    }
    struct QueueSourceStart {
        TimelineArmToken arm{};
        bool variable = false;
    };

    // A variable entry can start several queues and ordinary voices together.
    // Match the exact occurrence and the arm on the side that selected it.
    bool IsVariableQueueSource(const FrontierGroupBinding& initial, const FrontierGroupBinding& target,
        const ConsumedEvent& event) const noexcept {
        const auto arm = event.armToken;
        const auto* voice = voices.Resolve(static_cast<std::uint64_t>(arm.renderSlot) |
            (static_cast<std::uint64_t>(arm.renderGeneration) << 32));
        const auto current = target.queueConditional.current;
        if (voice == nullptr || voice->completionOccurrence.slot != current.slot ||
            voice->completionOccurrence.generation != current.generation) return false;
        const auto index = FindGroup(event.frontier.group);
        if (index == UINT32_MAX) return false;
        const auto& view = groups[index].view;
        const auto& side = *view.frontier;
        if (side.role != FrontierGroupRole::EntryMember || !side.variableSide.Valid() ||
            side.entry != initial.entry || side.primary != initial.primary ||
            side.operation.owner != event.frontier.owner || view.members == nullptr) return false;
        const auto& descendant = initial.queueDescendant;
        if (descendant.Valid()) {
            if (descendant.selectedSideMember.Expand() != view.identity ||
                descendant.selectedSide != side.variableSide) return false;
        } else if (initial.operation.owner.parent != side.operation.owner.child ||
            initial.operation.owner.parentEpoch != side.operation.owner.childEpoch) return false;
        for (std::uint32_t member = 0; member < view.memberCount; ++member)
            if (SameArm(arm, view.members[member])) return true;
        return false;
    }

    const Group* SameBucketInitialFor(const FrontierGroupBinding& binding,
        QueueSourceStart* matched = nullptr) const noexcept {
        if (!laneOnly || immediateLaneBucket == nullptr || frames == 0 ||
            !binding.Valid() || binding.transition.Valid() || binding.variableSide.Valid()) return nullptr;
        const auto primary = binding.role == FrontierGroupRole::Coordinator
            ? FindGroup(binding.operation.group) : FindGroup(binding.primary);
        if (primary == UINT32_MAX) return nullptr;
        const auto& control = *groups[primary].view.frontier;
        const auto sourceIndex = FindGroup(control.prerequisiteMember);
        if (control.role != FrontierGroupRole::Coordinator || !control.prerequisite.Valid() ||
            control.prerequisite == control.entry || sourceIndex == UINT32_MAX) return nullptr;
        const auto& source = groups[sourceIndex];
        const auto& initial = *source.view.frontier;
        const auto initialPrimary = FindGroup(initial.primary);
        if (initial.role != FrontierGroupRole::EntryMember || !initial.queueInitial.Valid() ||
            initial.queueConditional.Valid() || initial.transition.Valid() || initial.variableSide.Valid() ||
            (!initial.queueDescendant.Empty() && !initial.queueDescendant.Valid()) || !control.queueDescendant.Empty() ||
            source.view.memberCount != 0u || source.view.sourceControlCount != 0u ||
            initialPrimary == UINT32_MAX ||
            groups[initialPrimary].view.frontier->role != FrontierGroupRole::Coordinator ||
            groups[initialPrimary].view.frontier->prerequisite.Valid() ||
            groups[initialPrimary].view.frontier->entry != initial.entry ||
            groups[initialPrimary].view.lease != source.view.lease ||
            initial.entry != control.prerequisite || initial.operation.owner != control.operation.owner ||
            initial.operation.world != control.operation.world || initial.operation.transport != control.operation.transport ||
            !(initial.operation.order < control.operation.order) ||
            initial.operation.order.executeFrame / frames != DueQuantum() ||
            control.operation.order.executeFrame / frames != DueQuantum()) return nullptr;
        const Group* target = nullptr;
        for (std::uint32_t index = 0; index < groupCount; ++index) {
            const auto& candidate = groups[index];
            const auto& member = *candidate.view.frontier;
            if (member.role != FrontierGroupRole::EntryMember || member.entry != control.entry) continue;
            if (target != nullptr || !member.queueConditional.Valid() || member.queueInitial.Valid() ||
                member.variableSide.Valid() || member.transition.Valid() || !member.queueDescendant.Empty() ||
                member.primary != control.operation.group ||
                candidate.view.lease != groups[primary].view.lease || candidate.view.memberCount != 1u ||
                candidate.view.sourceControlCount != 0u || candidate.view.members == nullptr ||
                member.operation.owner != initial.operation.owner || member.operation.world != initial.operation.world ||
                member.operation.transport != initial.operation.transport ||
                member.operation.order.executeFrame != control.operation.order.executeFrame ||
                member.queueConditional.slot != initial.queueInitial.slot ||
                member.queueConditional.generation != initial.queueInitial.generation ||
                member.queueConditional.currentVersion != initial.queueInitial.version) return nullptr;
            target = &candidate;
        }
        if (target == nullptr) return nullptr;
        const auto* captured = immediateLane->Events(immediateLaneSlot, immediateLaneBucket);
        if (captured == nullptr) return nullptr;
        std::uint32_t sourceStarts = 0, targetStarts = 0;
        for (std::uint32_t index = 0; index < immediateLaneBucket->eventCount; ++index) {
            const auto& original = captured[index];
            const auto& event = original.event;
            const auto* program = event.program.program;
            const auto* payload = program != nullptr && program->payloads != nullptr &&
                event.payload < program->payloadCount ? &program->payloads[event.payload] : nullptr;
            if (payload == nullptr || payload->kind != TimelineEventKind::Start) continue;
            const bool sourceEntry = event.frontier.entry == initial.entry;
            const bool targetEntry = event.frontier.entry == control.entry;
            if (!sourceEntry && !targetEntry) continue;
            if (!immediateLane->IsEventAdmitted(immediateLaneSlot, immediateLaneBucket,
                    immediateLaneBucket->firstEvent + index) || !event.armToken.Valid() ||
                program->role != TimelineProgramRole::Voice ||
                program->generation != event.program.programGeneration) return nullptr;
            if (sourceEntry) {
                const bool variable = event.frontier.group != initial.primary;
                if (variable) {
                    if (initial.operation.owner == initial.entry.owner) return nullptr;
                    if (!IsVariableQueueSource(initial, *target->view.frontier, event)) continue;
                } else if (!initial.queueDescendant.Empty()) return nullptr;
                if (original.futureGroupedStart || event.executeFrame != initial.operation.order.executeFrame)
                    return nullptr;
                if (matched != nullptr) *matched = {event.armToken, variable};
                ++sourceStarts;
            } else {
                if (!original.futureGroupedStart || event.frontier.group != target->view.identity ||
                    event.executeFrame != control.operation.order.executeFrame ||
                    !SameArm(event.armToken, target->view.members[0])) return nullptr;
                ++targetStarts;
            }
        }
        return sourceStarts == 1u && targetStarts == 1u ? &source : nullptr;
    }

    bool SameBucketSourceProved(const Group& source, const FrontierGroupBinding& target,
        const QueueSourceStart& matched) const noexcept {
        const auto& initial = *source.view.frontier;
        const auto primary = FindGroup(initial.primary);
        if (primary == UINT32_MAX || !source.queueProof.Valid() ||
            !groups[primary].audioWriter || groups[primary].failure != FrontierReceiptReason::None ||
            occurrences == nullptr || !target.queueConditional.Valid()) return false;
        std::uint32_t starts = 0;
        for (std::uint32_t index = 0; index < eventCount; ++index) {
            const auto& event = events[index];
            if (event.source.frontier.entry != initial.entry || event.voice.Kind() != TimelineEventKind::Start ||
                !SameArm(event.source.armToken, matched.arm)) continue;
            const auto arm = event.source.armToken;
            const auto* voice = voices.Resolve(static_cast<std::uint64_t>(arm.renderSlot) |
                (static_cast<std::uint64_t>(arm.renderGeneration) << 32));
            const auto current = target.queueConditional.current;
            if (event.group != primary || !event.appendProof.Valid() || !event.armProof.Valid() ||
                event.source.executeFrame != initial.operation.order.executeFrame ||
                voice == nullptr || voice->completionOccurrence.slot != current.slot ||
                voice->completionOccurrence.generation != current.generation ||
                voice->completionRenderGeneration != arm.renderGeneration || voice->completionProgress == nullptr ||
                voice->completionProgress != occurrences->CompletionProgressOf(current)) return false;
            ++starts;
        }
        return starts == 1u;
    }
    bool SourceWaitApplies(const FrontierGroupBinding& binding) const noexcept {
        if (!laneSourceResumed || immediateLane == nullptr || pool == nullptr) return false;
        if (immediateLane->CapturedEntrySourceWait(immediateLaneSlot, immediateLaneBucket, binding.entry))
            return true;
        SchedulePageGroupView primary{};
        return binding.queueConditional.Valid() && binding.primary.Exact() &&
            pool->ResolveScheduleGroupSliceRt(binding.primary, &primary) && primary.frontier != nullptr &&
            primary.frontier->role == FrontierGroupRole::Coordinator &&
            primary.frontier->entry == binding.entry && primary.frontier->prerequisiteMember.Exact() &&
            immediateLane->CapturedEntrySourceWait(immediateLaneSlot, immediateLaneBucket,
                primary.frontier->prerequisite);
    }

    bool CompletionMatchesPreflight(const Group& group, const QueueConditionalProof& proof) const noexcept {
        return group.completionPreflightReady
            ? proof.completionMode == group.completionPreflightMode &&
                proof.completion.activationOffset == group.completionPreflightOffset
            : proof.completionMode != QueueConditionalCompletionMode::SourceWait;
    }

    bool LaneEventOffset(const ConsumedEvent& source, std::uint16_t* outOffset) const noexcept {
        if (outOffset == nullptr || frames == 0u || DueQuantum() > UINT64_MAX / frames ||
            source.executeFrame < DueQuantum() * frames ||
            source.executeFrame - DueQuantum() * frames >= frames ||
            source.executeFrame - DueQuantum() * frames > UINT16_MAX) return false;
        *outOffset = static_cast<std::uint16_t>(source.executeFrame - DueQuantum() * frames);
        if (!laneSourceResumed || !source.frontier.Present()) return true;
        if (immediateLane == nullptr || immediateLaneBucket == nullptr || pool == nullptr ||
            decisions == nullptr || !source.frontier.Valid()) return false;
        const auto* captured = immediateLane->Events(immediateLaneSlot, immediateLaneBucket);
        bool admitted = false;
        for (std::uint32_t index = 0; captured != nullptr && index < immediateLaneBucket->eventCount; ++index)
            admitted = admitted || (&captured[index].event == &source &&
                immediateLane->IsEventAdmitted(immediateLaneSlot, immediateLaneBucket,
                    immediateLaneBucket->firstEvent + index));
        if (!admitted) return false;
        const auto local = FindGroup(source.frontier.group);
        if (local == UINT32_MAX) return true;
        const auto& eventGroup = groups[local];
        const auto& binding = *eventGroup.view.frontier;
        SchedulePageGroupView actual{};
        if (!pool->ResolveScheduleGroupSliceRt(eventGroup.view.identity, &actual) ||
            actual.frontier != &binding || actual.lease != eventGroup.view.lease ||
            actual.members != eventGroup.view.members || actual.memberCount != eventGroup.view.memberCount ||
            actual.sourceControlCount != eventGroup.view.sourceControlCount ||
            !(binding.entry == source.frontier.entry) || !(binding.operation.owner == source.frontier.owner) ||
            binding.operation.world != source.frontier.world || binding.operation.transport != source.frontier.transport ||
            source.frontier.transport != pool->Epoch()) return false;
        const Group* completion = eventGroup.completionPreflightReady &&
            eventGroup.completionPreflightMode == QueueConditionalCompletionMode::SourceWait ? &eventGroup : nullptr;
        if (binding.role == FrontierGroupRole::Coordinator) {
            const auto* activation = decisions->ResolveFrontierActivation(binding.entry.coordinator);
            if (activation == nullptr || !(activation->Descriptor().entry == binding.entry) ||
                !(activation->Descriptor().primary == actual.identity) ||
                activation->Descriptor().order != binding.operation.order) return false;
            for (std::uint32_t index = 0; index < groupCount; ++index) {
                const auto& member = groups[index];
                const auto& dependent = *member.view.frontier;
                if (!member.completionPreflightReady ||
                    member.completionPreflightMode != QueueConditionalCompletionMode::SourceWait ||
                    dependent.role != FrontierGroupRole::EntryMember || !dependent.queueConditional.Valid() ||
                    !(dependent.primary == actual.identity) || !(dependent.entry == binding.entry)) continue;
                if (!(dependent.operation.owner == binding.operation.owner) ||
                    dependent.operation.world != binding.operation.world ||
                    dependent.operation.transport != binding.operation.transport ||
                    dependent.operation.order.executeFrame != binding.operation.order.executeFrame ||
                    (completion != nullptr && completion->completionPreflightOffset != member.completionPreflightOffset))
                    return false;
                completion = &member;
            }
        }
        if (completion == nullptr) return true;
        const auto* program = source.program.program;
        const auto* payload = program != nullptr && program->payloads != nullptr && source.payload < program->payloadCount
            ? &program->payloads[source.payload] : nullptr;
        if (payload == nullptr || program->generation != source.program.programGeneration ||
            source.executeFrame < binding.operation.order.executeFrame) return false;
        if (payload->kind == TimelineEventKind::ControllerActivation) {
            const auto* activation = decisions->ResolveFrontierActivation(binding.entry.coordinator);
            if (binding.role != FrontierGroupRole::Coordinator || activation == nullptr ||
                program->role != TimelineProgramRole::ControllerActivation ||
                !(OrderOf(source) == binding.operation.order) ||
                source.program.programGeneration != activation->Descriptor().programGeneration ||
                source.frontier.kind != binding.operation.kind) return false;
        } else {
            if (program->role != TimelineProgramRole::Voice ||
                (payload->kind != TimelineEventKind::Start && payload->kind != TimelineEventKind::Envelope) ||
                (source.frontier.kind != binding.operation.kind && source.frontier.kind != FrontierOperationKind::Dependent) ||
                actual.members == nullptr || actual.sourceControlCount > actual.memberCount) return false;
            std::uint16_t memberIndex = UINT16_MAX;
            for (std::uint16_t member = actual.sourceControlCount; member < actual.memberCount; ++member) {
                if (!SameArm(actual.members[member], source.armToken)) continue;
                if (memberIndex != UINT16_MAX) return false;
                memberIndex = member;
            }
            const ImmediateLaneEvent* mapped = nullptr;
            if (memberIndex == UINT16_MAX ||
                !immediateLane->FutureMember(immediateLaneSlot, immediateLaneGeneration, actual.identity,
                    memberIndex, source.armToken, &mapped) || mapped == nullptr ||
                mapped->event.program.program != program ||
                mapped->event.program.programGeneration != source.program.programGeneration ||
                mapped->event.ownerInstanceHandle != source.ownerInstanceHandle ||
                mapped->event.ownerInstanceScheduleEpoch != source.ownerInstanceScheduleEpoch ||
                mapped->event.payload >= program->payloadCount ||
                !(program->payloads[mapped->event.payload].target == payload->target) ||
                (payload->kind == TimelineEventKind::Start && &mapped->event != &source)) return false;
        }
        const auto relative = source.executeFrame - binding.operation.order.executeFrame;
        if (relative >= frames || completion->completionPreflightOffset >= frames ||
            relative >= frames - completion->completionPreflightOffset ||
            relative + completion->completionPreflightOffset > UINT16_MAX) return false;
        *outOffset = static_cast<std::uint16_t>(relative + completion->completionPreflightOffset);
        return true;
    }

    bool ValidateLanePartition(const ImmediateActionLane& lane,
        const ImmediateLaneBucket* bucket, std::uint32_t slot, std::uint32_t generation,
        std::uint32_t* localEvents, std::uint32_t* localMembers) noexcept {
        if (pool == nullptr || frames == 0u || quantum == UINT64_MAX ||
            immediateLane != &lane || immediateLaneBucket != bucket ||
            immediateLaneSlot != slot || immediateLaneGeneration != generation ||
            bucket == nullptr || bucket->attemptGeneration != generation ||
            bucket->quantum != DueQuantum() || bucket->eventCount > eventCapacity ||
            bucket->memberCount > bucket->eventCount ||
            !lane.CapturedEntryProjectionValid(slot, bucket)) return false;
        const auto* capturedGroups = lane.Groups(slot, bucket);
        if (capturedGroups == nullptr && bucket->groupCount != 0u) return false;
        std::uint32_t usedGroups = 0u;
        for (std::uint32_t ordinal = 0; ordinal < bucket->groupCount; ++ordinal) {
            std::uint32_t matches = 0u;
            for (std::uint32_t index = 0; index < groupCount; ++index)
                matches += groups[index].view.identity == capturedGroups[ordinal].identity ? 1u : 0u;
            const bool admitted = lane.IsGroupAdmitted(slot, bucket, bucket->firstGroup + ordinal);
            if (matches != (admitted ? 1u : 0u)) return false;
            usedGroups += matches;
        }
        if (usedGroups != groupCount) return false;
        const auto* captured = lane.Events(slot, bucket);
        if (captured == nullptr && bucket->eventCount != 0u) return false;
        std::uint32_t usedEvents = 0u;
        std::uint32_t usedStarts = 0u;
        std::uint32_t oldStarts = 0u;
        std::uint32_t members = 0u;
        std::uint32_t admittedEvents = 0u;
        std::uint32_t admittedMembers = 0u;
        for (std::uint32_t ordinal = 0; ordinal < bucket->eventCount; ++ordinal) {
            const auto& original = captured[ordinal];
            members += original.futureGroupedStart ? 1u : 0u;
            std::uint32_t collected = 0u;
            for (std::uint32_t index = 0; index < eventCount; ++index)
                collected += events[index].laneSource == &original ? 1u : 0u;
            const StagedLaneStart* staged = nullptr;
            std::uint32_t stagedCount = 0u;
            for (std::uint32_t index = 0; index < stagedLaneStartCount; ++index)
                if (stagedLaneStarts[index].source == &original) {
                    staged = &stagedLaneStarts[index];
                    ++stagedCount;
                }
            if (!lane.IsEventAdmitted(slot, bucket, bucket->firstEvent + ordinal)) {
                if (collected != 0u || stagedCount != 0u) return false;
                continue;
            }
            if (collected + stagedCount != 1u) return false;
            ++admittedEvents;
            admittedMembers += original.futureGroupedStart ? 1u : 0u;
            usedEvents += collected;
            usedStarts += stagedCount;
            if (staged == nullptr) continue;
            const auto& event = original.event;
            const auto* program = event.program.program;
            const auto* payload = program != nullptr && program->payloads != nullptr &&
                event.payload < program->payloadCount ? &program->payloads[event.payload] : nullptr;
            SchedulePageGroupView group{};
            if (original.armProgramGeneration == 0u ||
                payload == nullptr || program->role != TimelineProgramRole::Voice ||
                program->generation != event.program.programGeneration ||
                payload->kind != TimelineEventKind::Start ||
                payload->reserved != (original.futureGroupedStart ? kTimelineEventTransientStartArm : 0u) ||
                event.subeventPhase != 20u || event.executeFrame / frames != DueQuantum() ||
                staged->arm == nullptr || staged->reservation == nullptr || staged->initializer == nullptr) return false;
            VoiceTimelineEvent expected{TimelineEventKind::Start};
            expected.offset = static_cast<std::uint16_t>(event.executeFrame % frames);
            if (!LaneEventOffset(event, &expected.offset)) return false;
            expected.order = OrderOf(event);
            if (!original.futureGroupedStart) {
                if (event.frontier.Present() ||
                    !arms.MatchesHeldLaneStart(*staged->arm, event.armToken, event.executeFrame,
                        quantum + 1u, original.armProgramGeneration, payload->target) ||
                    !voices.MatchesHeldLaneStart(event.armToken.renderSlot, event.armToken.renderGeneration,
                        quantum, expected, *staged->reservation, *staged->arm, *staged->initializer)) return false;
                continue;
            }
            if (!event.frontier.Valid() || event.frontier.kind != FrontierOperationKind::Dependent ||
                !pool->ResolveScheduleGroupSliceRt(event.frontier.group, &group) ||
                group.frontier == nullptr || group.lease == nullptr || group.members == nullptr ||
                group.frontier->role != FrontierGroupRole::EntryMember ||
                !(group.frontier->operation.group == group.identity) ||
                !(group.frontier->entry == event.frontier.entry) ||
                !(group.frontier->operation.owner == event.frontier.owner) ||
                group.frontier->operation.world != event.frontier.world ||
                group.frontier->operation.transport != event.frontier.transport ||
                event.frontier.transport != pool->Epoch() ||
                !(event.executeFrame > group.frontier->operation.order.executeFrame ||
                  (event.executeFrame == group.frontier->operation.order.executeFrame &&
                   group.frontier->operation.kind == FrontierOperationKind::Dependent &&
                   event.subeventPhase > group.frontier->operation.order.subeventPhase))) return false;
            const auto local = FindGroup(group.identity);
            const bool sameBucket = local != UINT32_MAX;
            if (sameBucket) {
                const auto primary = FindGroup(group.frontier->primary);
                if (groups[local].view.frontier != group.frontier ||
                    groups[local].view.lease != group.lease ||
                    group.frontier->operation.order.executeFrame / frames != DueQuantum() ||
                    primary == UINT32_MAX || groups[primary].view.frontier == nullptr ||
                    groups[primary].view.frontier->role != FrontierGroupRole::Coordinator ||
                    !(groups[primary].view.frontier->entry == group.frontier->entry) ||
                    !(groups[primary].view.frontier->operation.order < OrderOf(event))) return false;
            } else if (group.frontier->operation.order.executeFrame / frames >= DueQuantum() ||
                group.lease->Capture().state != AudioSliceState::SliceApplied) return false;
            std::uint16_t memberIndex = UINT16_MAX;
            for (std::uint16_t member = 0; member < group.memberCount; ++member) {
                if (!SameArm(group.members[member], event.armToken)) continue;
                if (memberIndex != UINT16_MAX) return false;
                memberIndex = member;
            }
            const ImmediateLaneEvent* mapped = nullptr;
            if (memberIndex == UINT16_MAX ||
                !lane.FutureMember(slot, generation, group.identity, memberIndex, event.armToken, &mapped) ||
                mapped != &original || staged->arm == nullptr || staged->reservation == nullptr ||
                staged->initializer == nullptr ||
                !arms.MatchesHeldLaneFutureStart(*staged->arm, *group.frontier, memberIndex,
                    event.armToken, event.executeFrame, quantum + 1u,
                    original.armProgramGeneration, payload->target, sameBucket) ||
                !voices.MatchesHeldLaneStart(event.armToken.renderSlot, event.armToken.renderGeneration,
                    quantum, expected, *staged->reservation, *staged->arm, *staged->initializer)) return false;
            oldStarts += sameBucket ? 0u : 1u;
        }
        if (usedEvents != eventCount || usedStarts != stagedLaneStartCount ||
            members != bucket->memberCount) return false;
        *localEvents = admittedEvents - oldStarts;
        *localMembers = admittedMembers - oldStarts;
        return true;
    }

    bool IsOlderStagedLaneStart(const ImmediateLaneEvent& original) const noexcept {
        for (std::uint32_t index = 0; index < stagedLaneStartCount; ++index)
            if (stagedLaneStarts[index].source == &original)
                return FindGroup(original.event.frontier.group) == UINT32_MAX;
        return false;
    }

    void RemovePending(std::uint64_t work) noexcept {
        for (std::uint32_t i = 0; i < pendingEventCount;)
            if (pendingEvents[i].work == work) pendingEvents[i] = pendingEvents[--pendingEventCount];
            else ++i;
        for (std::uint32_t i = 0; i < pendingGroupCount;)
            if (pendingGroups[i].work == work) pendingGroups[i] = pendingGroups[--pendingGroupCount];
            else ++i;
    }

    bool SameFrameEntryChild(const FrontierGroupBinding& child,
        const FrontierGroupBinding& parent) const noexcept {
        if (child.role != FrontierGroupRole::Coordinator ||
            child.operation.order.executeFrame != parent.operation.order.executeFrame) return false;
        if (child.prerequisite == parent.entry)
            return child.prerequisiteKind != FrontierEntryPrerequisiteKind::SourceCohortChild ||
                child.primary == child.prerequisiteMember;
        // A later native forest inherits an earlier signal receipt. Its real
        // root explicitly declares every coordinator in this same-frame batch.
        if (!parent.prerequisite.Valid() || !(child.prerequisite == parent.prerequisite) ||
            !(child.prerequisiteMember == parent.prerequisiteMember) || decisions == nullptr) return false;
        DecisionCommittedSnapshot coordinator{};
        if (!decisions->CaptureCommitted(parent.entry.coordinator, &coordinator)) return false;
        std::uint32_t matches = 0;
        for (std::uint32_t index = 0; index < coordinator.participantCount; ++index) {
            DecisionParticipantRef participant{};
            if (!decisions->CaptureCommittedParticipant(parent.entry.coordinator, index, &participant)) return false;
            if (participant.kind == DecisionParticipantKind::Subdecision &&
                participant.slot == child.entry.coordinator.slot &&
                participant.generation == child.entry.coordinator.generation) ++matches;
        }
        return matches == 1u;
    }

    VariableReadCutStatus PageEntryPrerequisiteStatus(std::uint32_t index,
        bool allowPrivateForest) const noexcept {
        const auto& child = groups[index];
        const auto& binding = *child.view.frontier;
        if (!binding.prerequisite.Valid())
            return binding.prerequisiteMember.Valid() ? VariableReadCutStatus::Failed : VariableReadCutStatus::Applied;
        if (laneMode || binding.role != FrontierGroupRole::Coordinator ||
            child.view.identity.backing != ScheduleGroupBacking::Page ||
            !binding.prerequisiteMember.Exact() ||
            binding.prerequisiteMember.backing != ScheduleGroupBacking::Page || pool == nullptr)
            return VariableReadCutStatus::Failed;
        if (binding.appliedPrerequisite != nullptr) {
            const bool applied = decisions != nullptr &&
                (binding.prerequisiteKind == FrontierEntryPrerequisiteKind::SourceCohortChild
                    ? decisions->ProveAppliedSourceCohortPrerequisite(*binding.appliedPrerequisite, binding, quantum + 1u)
                    : decisions->ProveAppliedSignalPrerequisite(*binding.appliedPrerequisite, binding, quantum + 1u));
            return applied ? VariableReadCutStatus::Applied : VariableReadCutStatus::Failed;
        }
        const auto* activation = decisions->ResolveFrontierActivation(binding.prerequisite.coordinator);
        SchedulePageGroupView primary{}, signal{};
        if (binding.prerequisiteKind == FrontierEntryPrerequisiteKind::SourceCohortChild) {
            if (activation == nullptr || !activation->Descriptor().sourceCohort ||
                !pool->ResolveScheduleGroupSliceRt(activation->Descriptor().primary, &primary) ||
                !pool->ResolveScheduleGroupSliceRt(binding.prerequisiteMember, &signal) ||
                !pool->NoteScheduleGroupReadRt(primary.identity, quantum + 1u) ||
                !pool->NoteScheduleGroupReadRt(signal.identity, quantum + 1u) ||
                primary.frontier == nullptr || signal.frontier == nullptr ||
                primary.lease == nullptr || signal.lease == nullptr ||
                !decisions->ValidateSourceCohortPrerequisite(binding, *primary.frontier, *signal.frontier))
                return VariableReadCutStatus::Failed;
            const auto parentIndex = FindEntry(binding.prerequisite);
            const auto memberIndex = FindGroup(binding.prerequisiteMember);
            if (allowPrivateForest && child.pageEntryRoot != UINT32_MAX && parentIndex != UINT32_MAX &&
                memberIndex != UINT32_MAX && groups[parentIndex].pageEntryRoot == child.pageEntryRoot &&
                groups[memberIndex].pageEntryRoot == child.pageEntryRoot)
                return VariableReadCutStatus::Applied;
            FrontierActivationReceipt receipt{};
            const auto read = activation->Read(binding.prerequisite, quantum + 1u, &receipt);
            if (read == FrontierReceiptRead::InFlight) return VariableReadCutStatus::Waiting;
            return read == FrontierReceiptRead::Ready && receipt.outcome == FrontierReceiptOutcome::Applied &&
                receipt.origin == FrontierReceiptOrigin::Audio && receipt.reason == FrontierReceiptReason::None &&
                receipt.order == activation->Descriptor().order &&
                signal.lease->Capture().state == AudioSliceState::SliceApplied
                ? VariableReadCutStatus::Applied : VariableReadCutStatus::Failed;
        }
        if (activation == nullptr || !(activation->Descriptor().entry == binding.prerequisite) ||
            !pool->ResolveScheduleGroupSliceRt(activation->Descriptor().primary, &primary) ||
            !pool->ResolveScheduleGroupSliceRt(binding.prerequisiteMember, &signal) ||
            !pool->NoteScheduleGroupReadRt(primary.identity, quantum + 1u) ||
            !pool->NoteScheduleGroupReadRt(signal.identity, quantum + 1u) ||
            primary.frontier == nullptr || signal.frontier == nullptr ||
            primary.lease == nullptr || signal.lease != primary.lease ||
            primary.frontier->role != FrontierGroupRole::Coordinator ||
            !(primary.frontier->entry == binding.prerequisite) ||
            !(primary.frontier->primary == primary.identity) ||
            !(primary.frontier->operation.group == primary.identity) ||
            signal.frontier->role != FrontierGroupRole::EntryMember ||
            !signal.frontier->queueSignal.Valid() ||
            !(signal.frontier->entry == binding.prerequisite) ||
            !(signal.frontier->primary == primary.identity) ||
            !(signal.frontier->operation.group == signal.identity) ||
            signal.frontier->operation.kind != FrontierOperationKind::Entry ||
            primary.frontier->operation.world != binding.operation.world ||
            signal.frontier->operation.world != binding.operation.world ||
            primary.frontier->operation.transport != binding.operation.transport ||
            signal.frontier->operation.transport != binding.operation.transport ||
            binding.operation.owner.invocation != binding.prerequisite.owner.invocation ||
            binding.operation.owner.invocationEpoch != binding.prerequisite.owner.invocationEpoch ||
            !(activation->Descriptor().order < binding.operation.order) ||
            !(signal.frontier->operation.order < binding.operation.order))
            return VariableReadCutStatus::Failed;
        const auto parentIndex = FindEntry(binding.prerequisite);
        if (allowPrivateForest && child.pageEntryRoot != UINT32_MAX && parentIndex != UINT32_MAX &&
            groups[parentIndex].pageEntryRoot == child.pageEntryRoot &&
            SameFrameEntryChild(binding, *groups[parentIndex].view.frontier))
            return VariableReadCutStatus::Applied;
        FrontierActivationReceipt receipt{};
        const auto read = activation->Read(binding.prerequisite, quantum + 1u, &receipt);
        if (read == FrontierReceiptRead::InFlight) return VariableReadCutStatus::Waiting;
        return read == FrontierReceiptRead::Ready && receipt.outcome == FrontierReceiptOutcome::Applied &&
            receipt.order == activation->Descriptor().order && receipt.order < binding.operation.order
            ? VariableReadCutStatus::Applied : VariableReadCutStatus::Failed;
    }

    bool EntryForestContainsGroup(std::uint32_t root, std::uint32_t index) const noexcept {
        const auto& binding = *groups[index].view.frontier;
        const auto coordinator = binding.role == FrontierGroupRole::Coordinator ? index
            : binding.role == FrontierGroupRole::EntryMember ? FindEntry(binding.entry) : UINT32_MAX;
        return coordinator != UINT32_MAX && groups[coordinator].pageEntryRoot == root;
    }

    bool CollectPageEntryForest(std::uint32_t root) noexcept {
        if (laneMode || groups[root].view.frontier->role != FrontierGroupRole::Coordinator) return false;
        groups[root].pageEntryRoot = root;
        bool added = true;
        while (added) {
            added = false;
            for (std::uint32_t child = 0; child < groupCount; ++child) {
                auto& candidate = groups[child];
                if (candidate.pageEntryRoot == root ||
                    candidate.view.frontier->role != FrontierGroupRole::Coordinator) continue;
                for (std::uint32_t parent = 0; parent < groupCount; ++parent) {
                    if (groups[parent].pageEntryRoot != root ||
                        !SameFrameEntryChild(*candidate.view.frontier, *groups[parent].view.frontier)) continue;
                    if (candidate.pageEntryRoot != UINT32_MAX || candidate.pageEntryFinished ||
                        !(groups[parent].view.frontier->operation.order < candidate.view.frontier->operation.order))
                        return false;
                    candidate.pageEntryRoot = root;
                    added = true;
                    break;
                }
            }
        }
        return true;
    }

    void FinishPageEntryForest(std::uint32_t root) noexcept {
        const bool collected = CollectPageEntryForest(root);
        bool valid = collected, waiting = false, canWait = collected;
        for (std::uint32_t index = 0; index < groupCount; ++index) {
            if (groups[index].pageEntryRoot != root) continue;
            const auto variables = GroupVariableStatus(index);
            const auto parent = PageEntryPrerequisiteStatus(index, true);
            valid = variables != VariableReadCutStatus::Failed && parent != VariableReadCutStatus::Failed && valid;
            waiting = waiting || variables == VariableReadCutStatus::Waiting || parent == VariableReadCutStatus::Waiting;
            canWait = CanWaitGroup(index) && canWait;
        }
        if (valid && waiting && canWait && SavePending(root)) return;
        valid = valid && !waiting;
        for (std::uint32_t index = 0; index < groupCount; ++index) {
            if (groups[index].pageEntryRoot != root) continue;
            ProveEntry(index);
            valid = groups[index].failure == FrontierReceiptReason::None && groups[index].audioWriter && valid;
        }
        for (std::uint32_t index = 0; valid && index < groupCount; ++index)
            if (groups[index].pageEntryRoot == root && !ValidateEntry(&groups[index])) valid = false;
        if (valid) {
            for (std::uint32_t index = 0; index < groupCount; ++index) {
                if (groups[index].pageEntryRoot != root) continue;
                if (!groups[index].view.lease->TryClaim()) { valid = false; break; }
            }
        }
#if !defined(HARKEN_RT_QUALIFICATION)
        if (valid)
            for (std::uint32_t index = 0; index < groupCount; ++index)
                if (groups[index].pageEntryRoot == root) AfterSliceClaim(&groups[index]);
#endif
        if (valid) {
            for (;;) {
                std::uint32_t next = UINT32_MAX;
                for (std::uint32_t index = 0; index < groupCount; ++index)
                    if (groups[index].pageEntryRoot == root && !groups[index].applied &&
                        (next == UINT32_MAX || groups[index].view.frontier->operation.order <
                            groups[next].view.frontier->operation.order)) next = index;
                if (next == UINT32_MAX) break;
                ApplyEntry(&groups[next]);
            }
            for (std::uint32_t index = 0; index < groupCount; ++index) {
                if (groups[index].pageEntryRoot != root) continue;
                const bool marked = groups[index].view.lease->MarkApplied();
                assert(marked);
                (void)marked;
            }
        } else {
            for (std::uint32_t index = 0; index < groupCount; ++index) {
                auto& group = groups[index];
                if (group.pageEntryRoot != root) continue;
                const auto state = group.view.lease->Capture().state;
                if (state == AudioSliceState::SliceClaimed || state == AudioSliceState::SliceClaimedWithInvalidation)
                    (void)group.view.lease->AbortClaimedBeforeApply(AudioSliceInvalidateReason::Cancel);
                else (void)group.view.lease->Invalidate(AudioSliceInvalidateReason::Cancel);
            }
        }
        for (std::uint32_t index = 0; index < groupCount; ++index) {
            auto& group = groups[index];
            if (!EntryForestContainsGroup(root, index)) continue;
            if (group.view.frontier->role == FrontierGroupRole::Coordinator) {
                group.pageEntryFinished = true;
                if (group.audioWriter) {
                    const auto reason = valid ? FrontierReceiptReason::None :
                        group.failure == FrontierReceiptReason::None ? FrontierReceiptReason::Dependency : group.failure;
                    const bool finished = group.activation->FinishAudio(group.view.frontier->entry,
                        valid ? FrontierReceiptOutcome::Applied : FrontierReceiptOutcome::DefinitivelyNotApplied,
                        reason, quantum + 1u, UINT32_MAX, group.cutoff);
                    assert(finished);
                    (void)finished;
                }
            } else {
                group.sideProof.Release();
                group.conditionalProof.Release();
                group.transitionProof.Release();
                group.queueCompletionProof.Release();
            }
        }
        for (std::uint32_t index = 0; index < eventCount; ++index) {
            auto& event = events[index];
            if (event.stop != nullptr || event.group == UINT32_MAX || !EntryForestContainsGroup(root, event.group)) continue;
            if (valid) ReleaseProofs(event);
            else Reject(event, groups[event.group].failure == FrontierReceiptReason::AuthoredStop
                ? kTimelineDispositionStopDominated : kTimelineDispositionArmFailed);
        }
        for (std::uint32_t index = 0; index < completionCount; ++index) completionProofs[index].Release();
        completionCount = deferredStartCount = 0;
    }

    bool CompletePendingCohort(std::uint32_t groupIndex) noexcept {
        const auto& primary = groups[groupIndex].view;
        const auto& binding = *primary.frontier;
        const auto* activation = decisions->ResolveFrontierActivation(binding.entry.coordinator);
        DecisionCommittedSnapshot coordinator{};
        if (activation == nullptr || activation->State() != FrontierReceiptState::Pending ||
            primary.lease == nullptr || primary.lease->Capture().state != AudioSliceState::Ready ||
            !(activation->Descriptor().entry == binding.entry) ||
            !(activation->Descriptor().primary == primary.identity) ||
            activation->Descriptor().order != binding.operation.order ||
            binding.operation.transport != pool->Epoch() ||
            binding.operation.world != activation->Descriptor().worldGeneration ||
            primary.memberCount != 0 || primary.sourceControlCount != 0 ||
            !decisions->CaptureCommitted(binding.entry.coordinator, &coordinator) ||
            coordinator.world != binding.operation.world || coordinator.transport != binding.operation.transport ||
            coordinator.audioState != AudioGroupState::Pending || coordinator.consumedSlices != 0) return false;
        const auto& descriptor = activation->Descriptor();
        std::uint32_t participantCount = 0;
        if (!decisions->CopyCommittedParticipants(binding.entry.coordinator, participants.get(),
                participantCapacity, &participantCount) || participantCount != descriptor.expectedMemberCount) return false;
        for (std::uint32_t i = 0; i < participantCount; ++i) {
            const auto& participant = participants[i];
            if (participant.kind != DecisionParticipantKind::Subdecision) return false;
            for (std::uint32_t prior = 0; prior < i; ++prior)
                if (participants[prior].slot == participant.slot &&
                    participants[prior].generation == participant.generation) return false;
        }
        std::uint32_t memberCount = 0;
        for (std::uint32_t i = 0; i < groupCount; ++i) {
            const auto& member = groups[i].view;
            const auto& initial = *member.frontier;
            const bool childEntry = SameFrameEntryChild(initial, binding);
            if (!childEntry && (initial.role != FrontierGroupRole::EntryMember || !(initial.entry == binding.entry))) continue;
            ++memberCount;
            DecisionCommittedSnapshot decision{};
            if (!(initial.operation.group == member.identity) ||
                (childEntry ? !(initial.primary == member.identity) ||
                    PageEntryPrerequisiteStatus(i, true) != VariableReadCutStatus::Applied
                    : !(initial.primary == primary.identity) || member.lease != primary.lease) ||
                initial.operation.kind != FrontierOperationKind::Entry ||
                initial.operation.order.executeFrame != descriptor.order.executeFrame ||
                initial.operation.transport != binding.operation.transport || initial.operation.world != binding.operation.world ||
                !decisions->CaptureCommitted(member.identity.decision, &decision) ||
                decision.world != binding.operation.world || decision.transport != binding.operation.transport ||
                decision.audioState != AudioGroupState::Pending || decision.consumedSlices != 0) return false;
            std::uint32_t matches = 0;
            for (std::uint32_t p = 0; p < participantCount; ++p)
                matches += participants[p].slot == member.identity.decision.slot &&
                    participants[p].generation == member.identity.decision.generation;
            if (matches != 1) return false;
        }
        if (memberCount != descriptor.expectedMemberCount) return false;
        for (std::uint32_t p = 0; p < participantCount; ++p) {
            std::uint32_t matches = 0;
            for (std::uint32_t i = 0; i < groupCount; ++i) {
                const auto& member = groups[i].view;
                const auto& initial = *member.frontier;
                matches += ((initial.role == FrontierGroupRole::EntryMember && initial.entry == binding.entry) ||
                    SameFrameEntryChild(initial, binding)) &&
                    participants[p].slot == member.identity.decision.slot &&
                    participants[p].generation == member.identity.decision.generation;
            }
            if (matches != 1) return false;
        }
        std::uint32_t eventTotal = 0, controllers = 0;
        for (std::uint32_t i = 0; i < eventCount; ++i) {
            const auto& event = events[i];
            if (event.stop != nullptr || event.group != groupIndex) continue;
            ++eventTotal;
            const auto ordinal = event.source.frontier.entryEventOrdinal;
            const auto actual = FindGroup(event.source.frontier.group);
            if (event.disposition != kTimelineDispositionApplied || ordinal >= descriptor.expectedEntryEventCount ||
                event.source.frontier.kind != FrontierOperationKind::Entry ||
                !(event.source.frontier.entry == binding.entry) || actual == UINT32_MAX ||
                !(event.source.frontier.owner == groups[actual].view.frontier->operation.owner) ||
                event.source.frontier.world != binding.operation.world ||
                event.source.frontier.transport != binding.operation.transport ||
                event.order.executeFrame != descriptor.order.executeFrame) return false;
            for (std::uint32_t prior = 0; prior < i; ++prior)
                if (events[prior].stop == nullptr && events[prior].group == groupIndex &&
                    events[prior].source.frontier.entryEventOrdinal == ordinal) return false;
            const auto& source = event.source;
            const auto& originalGroup = groups[actual].view;
            const auto* program = source.program.program;
            if (!source.frozenTxnValid || program == nullptr || program->generation != source.program.programGeneration ||
                program->payloads == nullptr || source.payload >= program->payloadCount) return false;
            if (event.controller) {
                TimelineTransactionProgramRef original{};
                if (source.armToken.Valid() || program->role != TimelineProgramRole::ControllerActivation ||
                    !decisions->CaptureFrontierControlProgram(originalGroup.identity.decision, &original) ||
                    original.program != program || original.programGeneration != source.program.programGeneration)
                    return false;
            } else {
                const auto* arm = arms.Resolve(source.armToken);
                if (arm == nullptr || program->role != TimelineProgramRole::Voice ||
                    arm->frontierAdmission != originalGroup.frontier || arm->frontierAdmissionLease != originalGroup.lease ||
                    arm->memberIndex >= originalGroup.memberCount ||
                    !SameArm(originalGroup.members[arm->memberIndex], source.armToken) ||
                    arm->parentGroup.decision.slot != originalGroup.identity.decision.slot ||
                    arm->parentGroup.decision.generation != originalGroup.identity.decision.generation ||
                    arm->programGeneration != source.program.programGeneration ||
                    !(arm->target == program->payloads[source.payload].target) || arm->startFrame != source.executeFrame)
                    return false;
            }
            if (event.controller && actual == groupIndex) {
                ++controllers;
                if (!(event.order == descriptor.order) ||
                    event.source.program.programGeneration != descriptor.programGeneration) return false;
            }
        }
        return eventTotal == descriptor.expectedEntryEventCount && controllers == 1;
    }

    // Only work captured in its due quantum can enter this table. It owns no
    // callback proof; native identities must resolve again before payload use.
    bool SavePending(std::uint32_t groupIndex, std::uint32_t representative = UINT32_MAX) noexcept {
        if (laneMode || nextPendingWork == UINT64_MAX) return false;
        const bool cohort = groupIndex != UINT32_MAX &&
            groups[groupIndex].view.frontier->role == FrontierGroupRole::Coordinator;
        const bool forest = cohort && groups[groupIndex].pageEntryRoot == groupIndex;
        if (forest) {
            for (std::uint32_t index = 0; index < groupCount; ++index)
                if (groups[index].pageEntryRoot == groupIndex && !CompletePendingCohort(index)) return false;
        } else if (cohort && !CompletePendingCohort(groupIndex)) return false;
        const auto includesGroup = [&](std::uint32_t i) noexcept {
            if (forest) return EntryForestContainsGroup(groupIndex, i);
            return i == groupIndex || (cohort &&
                groups[i].view.frontier->role == FrontierGroupRole::EntryMember &&
                groups[i].view.frontier->entry == groups[groupIndex].view.frontier->entry);
        };
        const auto includesEvent = [&](const Event& event) noexcept {
            return event.stop == nullptr && (forest
                ? event.group != UINT32_MAX && EntryForestContainsGroup(groupIndex, event.group)
                : groupIndex != UINT32_MAX ? event.group == groupIndex
                : event.group == UINT32_MAX && event.representative == representative);
        };
        std::uint32_t eventTotal = 0, groupTotal = 0;
        for (std::uint32_t i = 0; i < eventCount; ++i) eventTotal += includesEvent(events[i]);
        for (std::uint32_t i = 0; i < groupCount; ++i) groupTotal += includesGroup(i);
        if (eventTotal > pendingEvents.size() - pendingEventCount ||
            groupTotal > pendingGroups.size() - pendingGroupCount) return false;
        const auto work = nextPendingWork++;
        for (std::uint32_t i = 0; i < groupCount; ++i) {
            if (!includesGroup(i)) continue;
            const auto& view = groups[i].view;
            pendingGroups[pendingGroupCount++] = {work, view.identity, view.frontier->operation.order, view.frontier};
        }
        for (std::uint32_t i = 0; i < eventCount; ++i) {
            auto& event = events[i];
            if (!includesEvent(event)) continue;
            pendingEvents[pendingEventCount++] = {work, event.source, event.controller};
            Reject(event, kTimelineDispositionArmPending);
        }
        for (std::uint32_t i = 0; i < groupCount; ++i)
            if (includesGroup(i)) groups[i].savedPending = true;
        if (cohort) {
            for (std::uint32_t index = 0; index < groupCount; ++index) {
                const auto& current = groups[index];
                if ((forest ? current.pageEntryRoot != groupIndex : index != groupIndex) || current.resumed) continue;
                const auto& binding = *current.view.frontier;
                auto* activation = decisions->ResolveFrontierActivation(binding.entry.coordinator);
                if (activation != nullptr) activation->PublishSourceWait(binding.entry, quantum + 1u);
            }
        }
        return true;
    }

    void RestorePending() noexcept {
        // Leave one native quantum of room for newly consumed page work.
        while (pendingEventCount != 0 || pendingGroupCount != 0) {
            std::uint64_t work = 0;
            TimelineExecutionOrder first{};
            const auto select = [&](std::uint64_t candidate, const TimelineExecutionOrder& candidateOrder) noexcept {
                if (work == 0 || candidateOrder < first) { work = candidate; first = candidateOrder; }
            };
            for (std::uint32_t i = 0; i < pendingEventCount; ++i)
                select(pendingEvents[i].work, pendingEvents[i].order);
            for (std::uint32_t i = 0; i < pendingGroupCount; ++i)
                select(pendingGroups[i].work, pendingGroups[i].order);
            std::uint32_t eventTotal = 0, groupTotal = 0;
            bool valid = true;
            for (std::uint32_t i = 0; i < pendingGroupCount; ++i) {
                const auto& pending = pendingGroups[i];
                if (pending.work != work) continue;
                ++groupTotal;
                SchedulePageGroupView view{};
                valid = pool->ResolveScheduleGroupSliceRt(pending.identity, &view) &&
                    view.frontier == pending.original && view.frontier != nullptr &&
                    view.frontier->operation.order == pending.order && valid;
            }
            for (std::uint32_t i = 0; i < pendingEventCount; ++i) {
                const auto& pending = pendingEvents[i];
                if (pending.work != work) continue;
                ++eventTotal;
                if (pending.controller) {
                    TimelineTransactionProgramRef original{};
                    valid = decisions->CaptureFrontierControlProgram(pending.frontier.group.decision, &original) &&
                        original.program == pending.program.program &&
                        original.programGeneration == pending.program.programGeneration && valid;
                } else {
                    const auto* arm = arms.Resolve(pending.armToken);
                    valid = arm != nullptr && arm->programGeneration == pending.program.programGeneration && valid;
                }
                if (!valid) continue;
                const auto* program = pending.program.program;
                valid = program != nullptr && program->generation == pending.program.programGeneration &&
                    program->payloads != nullptr && pending.payload < program->payloadCount &&
                    (program->payloads[pending.payload].kind == TimelineEventKind::ControllerActivation) ==
                        pending.controller;
            }
            if (!valid) { RemovePending(work); continue; }
            if (eventTotal > events.ConstructedCount() - eventCount ||
                eventTotal > pool->MaxEventsPerQuantum() - eventCount ||
                groupTotal > groups.ConstructedCount() - groupCount ||
                groupTotal > pool->MaxScheduleGroupHeadersPerPage() - groupCount) break;
            const auto originalGroupCount = groupCount;
            for (std::uint32_t i = 0; i < pendingGroupCount; ++i) {
                const auto& pending = pendingGroups[i];
                if (pending.work != work) continue;
                SchedulePageGroupView view{};
                if (!pool->ResolveScheduleGroupSliceRt(pending.identity, &view) ||
                    !pool->NoteScheduleGroupReadRt(pending.identity, quantum + 1u)) { valid = false; break; }
                auto& group = groups[groupCount];
                group.view = view;
                group.owner = this;
                group.index = groupCount++;
                group.resumed = true;
            }
            if (!valid) {
                while (groupCount != originalGroupCount) {
                    auto& group = groups[--groupCount];
                    std::destroy_at(&group);
                    std::construct_at(&group);
                }
                RemovePending(work);
                continue;
            }
            for (std::uint32_t i = 0; i < pendingEventCount; ++i) {
                const auto& pending = pendingEvents[i];
                if (pending.work != work) continue;
                auto& event = events[eventCount++];
                event.source = pending.Restore();
                event.order = OrderOf(event.source);
                DecodeVoiceEvent(event, event.source.program.program->payloads[event.source.payload], 0);
                event.resumed = true;
            }
            RemovePending(work);
        }
    }

    bool EarlierPending(const Event& event) const noexcept {
        for (std::uint32_t i = 0; i < pendingEventCount; ++i) {
            const auto& prior = pendingEvents[i];
            if (SameArm(prior.armToken, event.source.armToken) &&
                prior.frontier.owner == event.source.frontier.owner && prior.order < event.order) return true;
        }
        for (std::uint32_t i = 0; i < eventCount; ++i) {
            const auto& prior = events[i];
            if (prior.disposition == kTimelineDispositionArmPending &&
                SameArm(prior.source.armToken, event.source.armToken) &&
                prior.source.frontier.owner == event.source.frontier.owner && prior.order < event.order) return true;
        }
        return false;
    }

    std::uint32_t FindGroup(const ScheduleGroupSliceIdentity& identity) const noexcept {
        for (std::uint32_t i = 0; i < groupCount; ++i)
            if (groups[i].view.identity == identity) return i;
        return UINT32_MAX;
    }

    std::uint32_t FindEntry(const FrontierEntryReceiptRef& entry) const noexcept {
        for (std::uint32_t i = 0; i < groupCount; ++i) {
            const auto& binding = *groups[i].view.frontier;
            if (binding.role == FrontierGroupRole::Coordinator && binding.entry == entry) return i;
        }
        return UINT32_MAX;
    }

    bool SameOperation(const Event& a, const Event& b) const noexcept {
        return a.stop == nullptr && b.stop == nullptr && !a.source.frontier.group.Valid() &&
            !b.source.frontier.group.Valid() && a.source.frontier.kind == b.source.frontier.kind &&
            a.source.frontier.entry == b.source.frontier.entry &&
            a.source.frontier.owner == b.source.frontier.owner &&
            a.source.frontier.operationOrdinal == b.source.frontier.operationOrdinal &&
            a.source.txnSlot == b.source.txnSlot && a.source.transactionId == b.source.transactionId &&
            a.source.program.program == b.source.program.program &&
            a.source.program.programGeneration == b.source.program.programGeneration &&
            a.source.frontier.transport == b.source.frontier.transport &&
            a.source.frontier.world == b.source.frontier.world &&
            a.source.executeFrame == b.source.executeFrame && SameArm(a.source.armToken, b.source.armToken);
    }

    std::uint64_t CutoffFor(const Event& event, AuthoredStopOperationIdentity* identity) const noexcept {
        std::uint64_t cutoff = UINT64_MAX;
        *identity = {};
        for (std::uint32_t i = 0; i < eventCount; ++i) {
            const auto& stop = events[i];
            if (stop.stop == nullptr || (!stop.stopApplying && !stop.stopApplied) ||
                !SameScope(event.source.frontier.owner, stop.stopIdentity)) continue;
            if (stop.stopIdentity.stopFrame < cutoff) {
                cutoff = stop.stopIdentity.stopFrame;
                *identity = stop.stopIdentity;
            }
        }
        if (!event.controller) {
            const auto token = event.source.armToken;
            const auto handle = (static_cast<std::uint64_t>(token.renderGeneration) << 32) | token.renderSlot;
            const auto* voice = voices.Resolve(handle);
            if (voice != nullptr && voice->authoredRootStopFrame < cutoff) {
                cutoff = voice->authoredRootStopFrame;
                *identity = voice->authoredRootStopControl.Stop().authoredStopOperation;
            }
            if (voice != nullptr) {
                for (std::uint32_t i = 0; i < voice->timelineEvents.eventCount; ++i) {
                    const auto& control = voice->timelineEvents.events[i];
                    if (control.Kind() != TimelineEventKind::Stop || !control.authoredRootStop ||
                        !control.frontierProof.Eligible(quantum, token.renderGeneration)) continue;
                    if (control.order.executeFrame < cutoff) {
                        cutoff = control.order.executeFrame;
                        *identity = control.Stop().authoredStopOperation;
                    }
                }
            }
        }
        return cutoff;
    }

    std::uint64_t EffectiveFrame(const Event& event) const noexcept {
        if (laneSourceResumed) return quantum * frames + event.voice.offset;
        return event.resumed
            ? std::max(event.order.executeFrame, quantum * frames) : event.order.executeFrame;
    }

    void ReleaseProofs(Event& event) noexcept {
        event.initializerProof.Reset();
        event.armProof.Release();
        std::destroy_at(&event.appendProof);
        std::construct_at(&event.appendProof);
    }

    void Reject(Event& event, std::uint8_t disposition) noexcept {
        ReleaseProofs(event);
        if (event.reserved) (void)voices.RejectTimelineReservation(event.reservation);
        event.disposition = disposition;
    }

    void PrepareSpans() noexcept {
        for (std::uint32_t i = 0; i < eventCount; ++i) {
            auto& event = events[i];
            if (event.stop != nullptr) {
                event.stopApplying = event.stop->TryBeginApply();
                continue;
            }
            const auto& binding = event.source.frontier;
            if (binding.kind == FrontierOperationKind::Entry) {
                event.group = FindEntry(binding.entry);
                if (binding.group.Valid()) {
                    const auto member = FindGroup(binding.group);
                    if (member == UINT32_MAX || event.group == UINT32_MAX ||
                        !(groups[member].view.frontier->entry == binding.entry) ||
                        groups[member].view.lease != groups[event.group].view.lease ||
                        !(groups[member].view.frontier->operation.owner == binding.owner))
                        event.disposition = kTimelineDispositionProtocolViolation;
                }
            } else if (binding.group.Valid()) {
                event.group = FindGroup(binding.group);
                if (laneMode && binding.kind == FrontierOperationKind::Dependent &&
                    event.group != UINT32_MAX) {
                    const auto& member = groups[event.group];
                    if (member.view.frontier->role == FrontierGroupRole::EntryMember &&
                        (member.view.frontier->queueInitial.Valid() ||
                         (member.view.frontier->queueConditional.Valid() && member.view.frontier->transition.Valid() &&
                          (member.view.sourceControlCount == 0u || member.view.identity.sliceIndex == 0u))) &&
                        member.view.frontier->entry == binding.entry) {
                        const auto entry = FindEntry(binding.entry);
                        if (entry == UINT32_MAX ||
                            groups[entry].view.lease != member.view.lease)
                            event.disposition = kTimelineDispositionProtocolViolation;
                        else event.group = entry;
                    }
                }
            } else {
                event.representative = i;
                for (std::uint32_t prior = 0; prior < i; ++prior) {
                    if (SameOperation(event, events[prior])) {
                        event.representative = events[prior].representative;
                        break;
                    }
                }
            }
            if (event.group != UINT32_MAX) event.operation = groups[event.group].view.frontier->operation;
            else {
                event.operation.kind = binding.kind;
                event.operation.owner = binding.owner;
                event.operation.order = event.representative == UINT32_MAX ? event.order :
                    events[event.representative].order;
                event.operation.transport = binding.transport;
                event.operation.world = binding.world;
                event.operation.transactionId = event.source.transactionId;
                event.operation.transactionSlot = event.source.txnSlot;
                event.operation.program = event.source.program.program;
                event.operation.programGeneration = event.source.program.programGeneration;
                event.operation.armSlot = event.source.armToken.slot;
                event.operation.armGeneration = event.source.armToken.generation;
                event.operation.renderSlot = event.source.armToken.renderSlot;
                event.operation.renderGeneration = event.source.armToken.renderGeneration;
            }
            if (event.disposition != kTimelineDispositionApplied || !event.operation.Valid()) {
                event.disposition = kTimelineDispositionProtocolViolation;
                continue;
            }
            if (event.controller) continue;
        }
        // Map the complete work before checking sources. Native voices can still
        // be awaiting installation behind the same FIFO frontier as their inputs.
        for (std::uint32_t i = 0; i < eventCount; ++i) {
            auto& event = events[i];
            if (event.stop != nullptr || event.controller ||
                event.disposition != kTimelineDispositionApplied) continue;
            if (!laneMode && (event.group != UINT32_MAX
                    ? GroupVariableStatus(event.group)
                    : UngroupedVariableStatus(event.representative)) == VariableReadCutStatus::Waiting)
                continue;
            const auto& binding = event.source.frontier;
            auto& guard = event.voice.frontierProof;
            guard.state = FrontierEventState::Pending;
            guard.quantum = quantum;
            guard.renderGeneration = event.source.armToken.renderGeneration;
            event.reserved = laneMode
                ? voices.ReserveLaneTimelineEvents(event.source.armToken.renderSlot,
                    event.source.armToken.renderGeneration, quantum, 1, &event.reservation)
                : voices.ReserveTimelineEvents(event.source.armToken.renderSlot,
                    event.source.armToken.renderGeneration, quantum, 1, &event.reservation);
            const bool staged = event.reserved && (laneMode
                ? voices.StageReservedLaneTimelineEvent(event.reservation, 0, event.voice)
                : voices.StageReservedTimelineEvent(event.reservation, 0, event.voice,
                    binding.entry, event.operation));
            if (!staged)
                event.disposition = kTimelineDispositionProtocolViolation;
        }
    }

    bool InitialMediaWaitAllowed(const ConsumedEvent& event) const noexcept {
        if (decisions == nullptr || pool == nullptr || !event.frontier.Valid() ||
            event.frontier.kind != FrontierOperationKind::Entry) return false;
        SchedulePageGroupView member{};
        if (!event.frontier.group.Exact() ||
            !pool->ResolveScheduleGroupSliceRt(event.frontier.group, &member) || member.frontier == nullptr)
            return false;
        const auto& binding = *member.frontier;
        if ((binding.role != FrontierGroupRole::Coordinator && binding.role != FrontierGroupRole::EntryMember) ||
            binding.operation.kind != FrontierOperationKind::Entry || !(binding.entry == event.frontier.entry) ||
            !(binding.operation.owner == event.frontier.owner) || binding.operation.transport != pool->Epoch() ||
            event.frontier.transport != binding.operation.transport || event.frontier.world != binding.operation.world ||
            member.lease == nullptr || member.lease->Capture().state != AudioSliceState::Ready) return false;
        const auto* activation = decisions->ResolveFrontierActivation(binding.entry.coordinator);
        if (activation == nullptr) return false;
        const auto& descriptor = activation->Descriptor();
        const auto index = FindGroup(member.identity);
        const bool ownStaging = index != UINT32_MAX && groups[index].audioWriter &&
            groups[index].activation == activation && !groups[index].applied &&
            activation->State() == FrontierReceiptState::AudioStaging;
        if (!descriptor.initialMediaWaitAllowed ||
            (activation->State() != FrontierReceiptState::Pending && !ownStaging) ||
            !(descriptor.entry == binding.entry) || !(descriptor.primary == binding.primary) ||
            descriptor.worldGeneration != binding.operation.world ||
            descriptor.order.executeFrame != binding.operation.order.executeFrame ||
            descriptor.order.executeFrame != event.executeFrame) return false;
        if (binding.role == FrontierGroupRole::Coordinator) return member.identity == descriptor.primary;
        DecisionCommittedSnapshot coordinator{};
        if (!decisions->CaptureCommitted(binding.entry.coordinator, &coordinator)) return false;
        std::uint32_t matches = 0;
        for (std::uint32_t index = 0; index < coordinator.participantCount; ++index) {
            DecisionParticipantRef declared{};
            if (!decisions->CaptureCommittedParticipant(binding.entry.coordinator, index, &declared)) return false;
            matches += declared.kind == DecisionParticipantKind::Subdecision &&
                declared.slot == member.identity.decision.slot && declared.generation == member.identity.decision.generation;
        }
        return matches == 1;
    }

    VariableReadCutStatus StartSourcesStatus(const ConsumedEvent& event) const noexcept {
        const auto stream = voices.TimelineStreamStartStatus(event.armToken.renderSlot, event.armToken.renderGeneration);
        if (stream == VariableReadCutStatus::Failed ||
            (stream == VariableReadCutStatus::Waiting && !InitialMediaWaitAllowed(event)))
            return VariableReadCutStatus::Failed;
        const auto variables = voices.TimelineVariableSourcesStatus(event.armToken.renderSlot, event.armToken.renderGeneration);
        if (variables == VariableReadCutStatus::Failed) return variables;
        return stream == VariableReadCutStatus::Waiting || variables == VariableReadCutStatus::Waiting
            ? VariableReadCutStatus::Waiting : VariableReadCutStatus::Applied;
    }

    bool StartSourceReady(const Event& event) const noexcept {
        return event.controller || event.voice.Kind() != TimelineEventKind::Start ||
            StartSourcesStatus(event.source) == VariableReadCutStatus::Applied;
    }

    VariableReadCutStatus CohortPublicationStatus(std::uint32_t groupIndex) const noexcept {
        const auto& primary = groups[groupIndex];
        const auto& binding = *primary.view.frontier;
        const auto* activation = decisions->ResolveFrontierActivation(binding.entry.coordinator);
        if (activation == nullptr) return VariableReadCutStatus::Failed;
        bool waiting = false;
        for (std::uint32_t i = 0; hasStreamStart && i < eventCount; ++i) {
            const auto& event = events[i];
            if (event.stop != nullptr || event.controller ||
                event.voice.Kind() != TimelineEventKind::Start || event.group >= groupCount) continue;
            const auto* member = groups[event.group].view.frontier;
            if (member == nullptr || (event.group != groupIndex && !(member->entry == binding.entry) &&
                !SameFrameEntryChild(*member, binding))) continue;
            const auto status = StartSourcesStatus(event.source);
            if (status == VariableReadCutStatus::Failed) return status;
            waiting = waiting || status == VariableReadCutStatus::Waiting;
        }
        if (activation->SourceWaitSequence(binding.entry, quantum + 1u) == 0 &&
            !activation->Descriptor().initialVariables.Valid() && !waiting)
            return waiting ? VariableReadCutStatus::Waiting : VariableReadCutStatus::Applied;
        std::uint32_t memberCount = 0;
        for (std::uint32_t i = 0; i < groupCount; ++i) {
            const auto& member = groups[i].view;
            const auto& initial = *member.frontier;
            const bool childEntry = SameFrameEntryChild(initial, binding);
            if (!childEntry && (initial.role != FrontierGroupRole::EntryMember || !(initial.entry == binding.entry))) continue;
            ++memberCount;
            DecisionCommittedSnapshot coordinator{};
            if (!decisions->CaptureCommitted(binding.entry.coordinator, &coordinator))
                return VariableReadCutStatus::Failed;
            std::uint32_t matches = 0;
            for (std::uint32_t participant = 0; participant < coordinator.participantCount; ++participant) {
                DecisionParticipantRef declared{};
                if (!decisions->CaptureCommittedParticipant(binding.entry.coordinator, participant, &declared))
                    return VariableReadCutStatus::Failed;
                matches += declared.kind == DecisionParticipantKind::Subdecision &&
                    declared.slot == member.identity.decision.slot && declared.generation == member.identity.decision.generation;
            }
            if (matches != 1) return VariableReadCutStatus::Failed;
            if (childEntry) {
                const auto* childActivation = decisions->ResolveFrontierActivation(initial.entry.coordinator);
                const bool ownStaging = primary.pageEntryRoot != UINT32_MAX &&
                    groups[i].pageEntryRoot == primary.pageEntryRoot && groups[i].audioWriter &&
                    groups[i].activation == childActivation && !groups[i].applied &&
                    childActivation != nullptr && childActivation->State() == FrontierReceiptState::AudioStaging;
                if (childActivation == nullptr ||
                    (childActivation->State() != FrontierReceiptState::Pending && !ownStaging) ||
                    !(childActivation->Descriptor().entry == initial.entry) ||
                    !(childActivation->Descriptor().primary == member.identity) ||
                    childActivation->Descriptor().order != initial.operation.order ||
                    member.memberCount != 0 || member.sourceControlCount != 0 || member.lease == nullptr ||
                    member.lease->Capture().state != AudioSliceState::Ready ||
                    initial.operation.transport != binding.operation.transport ||
                    initial.operation.world != binding.operation.world ||
                    !(binding.operation.order < initial.operation.order)) return VariableReadCutStatus::Failed;
                continue;
            }
            DecisionCommittedSnapshot decision{};
            ArmGroupSnapshot group{};
            if (armGroups == nullptr || !(initial.primary == primary.view.identity) ||
                member.lease != primary.view.lease ||
                initial.operation.order.executeFrame != binding.operation.order.executeFrame ||
                initial.operation.transport != pool->Epoch() ||
                initial.operation.world != activation->Descriptor().worldGeneration ||
                !decisions->CaptureCommitted(member.identity.decision, &decision) ||
                decision.world != initial.operation.world || decision.transport != initial.operation.transport ||
                decision.audioState != AudioGroupState::Pending || decision.consumedSlices != 0 ||
                !armGroups->Capture(decision.armGroup, &group) ||
                group.parent.slot != member.identity.decision.slot ||
                group.parent.generation != member.identity.decision.generation ||
                group.memberCount != member.memberCount || group.tombstonedCount != 0 ||
                (group.state != ArmGroupState::AwaitingAcks && group.state != ArmGroupState::Ready) ||
                (group.state == ArmGroupState::Ready && group.ackedCount != member.memberCount))
                return VariableReadCutStatus::Failed;
            waiting = waiting || group.state == ArmGroupState::AwaitingAcks;
            for (std::uint16_t index = 0; index < member.memberCount; ++index) {
                const auto token = member.members[index];
                const auto* arm = arms.Resolve(token);
                ArmGroupMemberSnapshot actual{};
                if (arm == nullptr || !armGroups->CaptureMember(decision.armGroup, index, &actual) ||
                    !SameArm(actual.token, token) || actual.tombstoned ||
                    arm->parentGroup.decision.slot != member.identity.decision.slot ||
                    arm->parentGroup.decision.generation != member.identity.decision.generation ||
                    arm->memberIndex != index || arm->frontierAdmission != member.frontier ||
                    arm->frontierAdmissionLease != member.lease) return VariableReadCutStatus::Failed;
                const auto state = arm->state.load(std::memory_order_acquire);
                if (state != ArmState::PendingApply && state != ArmState::Armed && state != ArmState::Published)
                    return VariableReadCutStatus::Failed;
                waiting = waiting || state != ArmState::Published;
            }
        }
        if (memberCount != activation->Descriptor().expectedMemberCount) return VariableReadCutStatus::Failed;
        return waiting ? VariableReadCutStatus::Waiting : VariableReadCutStatus::Applied;
    }

    VariableReadCutStatus GroupVariableStatus(std::uint32_t groupIndex) const noexcept {
        const auto& group = groups[groupIndex];
        bool waiting = group.savedPending;
        if (group.view.frontier->role == FrontierGroupRole::Coordinator) {
            const auto* activation = decisions->ResolveFrontierActivation(group.view.frontier->entry.coordinator);
            if (activation == nullptr) return VariableReadCutStatus::Failed;
            const auto status = voices.TimelineEntryVariableSourcesStatus(activation->Descriptor());
            if (status == VariableReadCutStatus::Failed) return status;
            waiting = waiting || status == VariableReadCutStatus::Waiting;
            const auto& binding = *group.view.frontier;
            if (!laneMode && binding.prerequisite.Valid()) {
                const auto prerequisite = PageEntryPrerequisiteStatus(groupIndex, true);
                if (prerequisite == VariableReadCutStatus::Failed) return prerequisite;
                bool localParent = false;
                for (std::uint32_t index = 0; index < groupCount; ++index) {
                    if (index == groupIndex) continue;
                    const auto& parent = *groups[index].view.frontier;
                    if (parent.role != FrontierGroupRole::Coordinator || !SameFrameEntryChild(binding, parent)) continue;
                    if (!(parent.operation.order < binding.operation.order)) return VariableReadCutStatus::Failed;
                    // A same-frame parent can be ready before its receipt is applied.
                    const auto parentStatus = GroupVariableStatus(index);
                    if (parentStatus == VariableReadCutStatus::Failed) return parentStatus;
                    waiting = waiting || parentStatus == VariableReadCutStatus::Waiting;
                    localParent = true;
                }
                if (!localParent) waiting = waiting || prerequisite == VariableReadCutStatus::Waiting;
            }
        } else {
            const auto* activation = decisions->ResolveFrontierActivation(group.view.frontier->entry.coordinator);
            FrontierActivationReceipt receipt{};
            const auto read = activation == nullptr ? FrontierReceiptRead::Stale :
                activation->Read(group.view.frontier->entry, quantum + 1u, &receipt);
            if (read == FrontierReceiptRead::Stale ||
                (read == FrontierReceiptRead::Ready && receipt.outcome != FrontierReceiptOutcome::Applied))
                return VariableReadCutStatus::Failed;
            if (read == FrontierReceiptRead::InFlight) {
                const auto entry = FindEntry(group.view.frontier->entry);
                const auto status = entry == UINT32_MAX ? VariableReadCutStatus::Waiting : GroupVariableStatus(entry);
                if (status == VariableReadCutStatus::Failed) return status;
                waiting = waiting || status == VariableReadCutStatus::Waiting;
            }
        }
        for (std::uint32_t i = 0; i < eventCount; ++i) {
            const auto& event = events[i];
            if (event.stop != nullptr || event.group != groupIndex) continue;
            // A dependency can be checked after this callback retained its Entry.
            if (event.disposition != kTimelineDispositionApplied &&
                !(group.savedPending && event.disposition == kTimelineDispositionArmPending))
                return VariableReadCutStatus::Failed;
            if (!event.controller && event.voice.Kind() == TimelineEventKind::Start) {
                const auto status = StartSourcesStatus(event.source);
                if (status == VariableReadCutStatus::Failed) return status;
                waiting = waiting || status == VariableReadCutStatus::Waiting;
            }
            waiting = waiting || EarlierPending(event);
        }
        if (group.view.frontier->role == FrontierGroupRole::Coordinator) {
            const auto status = CohortPublicationStatus(groupIndex);
            if (status == VariableReadCutStatus::Failed) return status;
            waiting = waiting || status == VariableReadCutStatus::Waiting;
        }
        return waiting ? VariableReadCutStatus::Waiting : VariableReadCutStatus::Applied;
    }

    VariableReadCutStatus UngroupedVariableStatus(std::uint32_t representative) const noexcept {
        if (representative >= eventCount) return VariableReadCutStatus::Failed;
        const auto& first = events[representative];
        const auto* activation = decisions->ResolveFrontierActivation(first.source.frontier.entry.coordinator);
        FrontierActivationReceipt receipt{};
        const auto read = activation == nullptr ? FrontierReceiptRead::Stale :
            activation->Read(first.source.frontier.entry, quantum + 1u, &receipt);
        if (read == FrontierReceiptRead::Stale ||
            (read == FrontierReceiptRead::Ready && receipt.outcome != FrontierReceiptOutcome::Applied))
            return VariableReadCutStatus::Failed;
        bool waiting = false;
        if (read == FrontierReceiptRead::InFlight) {
            const auto entry = FindEntry(first.source.frontier.entry);
            const auto status = entry == UINT32_MAX ? VariableReadCutStatus::Waiting : GroupVariableStatus(entry);
            if (status == VariableReadCutStatus::Failed) return status;
            waiting = status == VariableReadCutStatus::Waiting;
        }
        std::uint32_t count = 0;
        for (std::uint32_t i = 0; i < eventCount; ++i) {
            const auto& event = events[i];
            if (event.stop != nullptr || event.group != UINT32_MAX || event.representative != representative) continue;
            ++count;
            if (event.disposition != kTimelineDispositionApplied ||
                event.source.frontier.operationEventCount != first.source.frontier.operationEventCount)
                return VariableReadCutStatus::Failed;
            for (std::uint32_t prior = 0; prior < i; ++prior) {
                const auto& other = events[prior];
                if (other.stop == nullptr && other.group == UINT32_MAX && other.representative == representative &&
                    (other.source.rowSequence == event.source.rowSequence ||
                     (other.voice.Kind() == event.voice.Kind() && event.voice.Kind() != TimelineEventKind::Envelope)))
                    return VariableReadCutStatus::Failed;
            }
            if (!event.controller && event.voice.Kind() == TimelineEventKind::Start) {
                const auto status = StartSourcesStatus(event.source);
                if (status == VariableReadCutStatus::Failed) return status;
                waiting = waiting || status == VariableReadCutStatus::Waiting;
            }
            waiting = waiting || EarlierPending(event);
        }
        if (count != first.source.frontier.operationEventCount) return VariableReadCutStatus::Failed;
        return waiting ? VariableReadCutStatus::Waiting : VariableReadCutStatus::Applied;
    }

    bool CanWaitGroup(std::uint32_t groupIndex) const noexcept {
        const auto& group = groups[groupIndex];
        const auto& binding = *group.view.frontier;
        if (laneMode || group.view.lease->Capture().state != AudioSliceState::Ready ||
            binding.operation.transport != pool->Epoch()) return false;
        const auto* activation = decisions->ResolveFrontierActivation(binding.entry.coordinator);
        if (activation == nullptr || !(activation->Descriptor().entry == binding.entry)) return false;
        if (binding.role == FrontierGroupRole::Coordinator &&
            (activation->State() != FrontierReceiptState::Pending ||
             !(activation->Descriptor().primary == group.view.identity) ||
             (!group.resumed && activation->Descriptor().order.executeFrame / frames != quantum))) return false;
        for (std::uint32_t i = 0; i < eventCount; ++i) {
            const auto& event = events[i];
            if (event.stop != nullptr || event.group != groupIndex) continue;
            AuthoredStopOperationIdentity stop{};
            if (std::max(event.order.executeFrame, quantum * frames) >= CutoffFor(event, &stop)) return false;
        }
        return true;
    }

    bool GroupVariableSourcesReady(std::uint32_t groupIndex) const noexcept {
        return GroupVariableStatus(groupIndex) == VariableReadCutStatus::Applied;
    }

    bool LaneVariableSourcesReady() const noexcept {
        for (std::uint32_t i = 0; i < eventCount; ++i)
            if (events[i].stop == nullptr && !StartSourceReady(events[i])) return false;
        return true;
    }

    void FinishVariableSourceRead(const Event& event) noexcept {
        if (!event.controller && event.voice.Kind() == TimelineEventKind::Start)
            voices.FinishTimelineVariableSourceRead(event.source.armToken.renderSlot,
                event.source.armToken.renderGeneration);
    }

    static bool ValidateEntry(void* opaque) noexcept {
        auto& group = *static_cast<Group*>(opaque);
        const auto* exit = group.view.frontier->sourceExit;
        if (exit != nullptr && group.view.identity.sliceIndex == 0 &&
            !group.owner->voices.ValidateSourceExit(*exit, *group.view.frontier))
            group.failure = FrontierReceiptReason::Dependency;
        if (!group.owner->GroupVariableSourcesReady(group.index))
            group.failure = FrontierReceiptReason::Dependency;
        const bool valid = group.failure == FrontierReceiptReason::None;
#if !defined(HARKEN_RT_QUALIFICATION)
        if (valid && QueueFutureProbe(group) && group.owner->queueFutureValidatedHook != nullptr)
            group.owner->queueFutureValidatedHook(group.owner->queueFutureHookContext);
#endif
        return valid;
    }

    static void ApplyEntry(void* opaque) noexcept {
        auto& group = *static_cast<Group*>(opaque);
        auto& self = *group.owner;
        for (std::uint32_t i = 0; i < self.groupCount; ++i) {
            auto& member = self.groups[i];
            if (member.view.frontier->role != FrontierGroupRole::EntryMember ||
                !(member.view.frontier->entry == group.view.frontier->entry)) continue;
            self.ApplyMode(member);
            for (std::uint32_t proof = member.firstCompletionProof;
                 proof < member.firstCompletionProof +
                     member.completionProofCount; ++proof)
                if (!self.completionProofs[proof].AdmissionOnly())
                    self.arms.ApplyBoundFrontierArm(self.completionProofs[proof], true);
            self.decisions->ApplyClaimedFrontierDecision(member.decisionProof);
            member.applied = true;
        }
        for (std::uint32_t i = 0; i < self.eventCount; ++i) {
            auto& event = self.events[i];
            if (event.stop != nullptr || event.group != group.index) continue;
            self.voices.ApplyTimelineVariableInitializer(event.initializerProof);
            if (event.armProof.Valid()) self.arms.ApplyBoundFrontierArm(event.armProof, event.completesControl,
                self.quantum * self.frames + event.voice.offset);
            if (event.reserved) {
                AuthoredStopOperationIdentity stop{};
                const auto cutoff = self.CutoffFor(event, &stop);
                if (self.laneMode)
                    self.voices.ApplyProvenLaneTimelineReservation(event.appendProof);
                else
                    self.voices.ApplyProvenTimelineReservation(event.appendProof, cutoff, stop);
                self.FinishVariableSourceRead(event);
            }
        }
        self.decisions->ApplyClaimedFrontierDecision(group.decisionProof);
        group.applied = true;
    }

    void ApplyMode(Group& member) noexcept {
        if (member.view.frontier->sourceOnly) return;
        if (member.transitionProof.Valid()) transitions->ApplyFrontier(member.transitionProof);
        if (member.view.frontier->variableSide.Valid()) {
            if (!member.variablePrelude) variableControls->ApplyFrontierSide(member.sideProof);
        }
        else if (member.view.frontier->queueInitial.Valid()) {
            if (!member.initialQueueCompletion) queues->ApplyFrontierInitial(member.queueProof);
            else if (member.view.frontier->canonicalInitialCompletion)
                queues->ApplyFrontierInitialCompletion(member.queueCompletionProof);
        }
        else if (member.view.frontier->queueSignal.Valid()) queues->ApplyFrontierSignal(member.signalProof);
        else queues->ApplyFrontierConditional(member.conditionalProof);
    }

    std::uint32_t ConditionalTargetEventCount(const SchedulePageGroupView& view,
        const ImmediateActionLane& lane, std::uint32_t slot, std::uint32_t generation) const noexcept {
        if (view.members == nullptr || view.sourceControlCount >= view.memberCount) return 0;
        std::uint32_t count = 0;
        for (std::uint16_t member = view.sourceControlCount; member < view.memberCount; ++member) {
            const ImmediateLaneEvent* mapped = nullptr;
            std::uint16_t span = 0;
            if (!lane.FutureMember(slot, generation, view.identity, member, view.members[member], &mapped, &span) ||
                mapped == nullptr || (span != 1u && span != 2u)) return 0;
            count += span;
        }
        return count;
    }

    bool HasConditionalTargetSpans(const SchedulePageGroupView& view,
        const ImmediateActionLane& lane, std::uint32_t slot, std::uint32_t generation) const noexcept {
        if (view.frontier == nullptr || view.members == nullptr || view.memberCount == 0u ||
            view.sourceControlCount != 0u || view.identity.backing != ScheduleGroupBacking::ImmediateLane)
            return false;
        const auto& binding = *view.frontier;
        DecisionCommittedSnapshot decision{};
        if (binding.role != FrontierGroupRole::EntryMember || !binding.queueConditional.Valid() ||
            binding.queueInitial.Valid() || binding.variableSide.Valid() || !binding.transition.Valid() ||
            binding.operation.kind != FrontierOperationKind::Dependent ||
            binding.operation.order.executeFrame != binding.transition.audibleFrame ||
            !decisions->CaptureCommitted(view.identity.decision, &decision) || decision.sliceCount != 1u ||
            decision.transitionGate.slot != binding.transition.slot ||
            decision.transitionGate.generation != binding.transition.generation ||
            !decisions->HasExclusiveParticipant(view.identity.decision,
                {DecisionParticipantKind::QueueInstance, binding.queueConditional.slot,
                    binding.queueConditional.generation})) return false;
        for (std::uint16_t index = 0; index < view.memberCount; ++index) {
            const ImmediateLaneEvent* mapped = nullptr;
            std::uint16_t span = 0;
            if (!lane.FutureMember(slot, generation, view.identity, index, view.members[index], &mapped, &span) ||
                mapped == nullptr || (span != 1u && span != 2u) || mapped->event.frontier.kind != FrontierOperationKind::Dependent ||
                !(mapped->event.frontier.entry == binding.entry) ||
                !(mapped->event.frontier.owner == binding.operation.owner) ||
                mapped->event.executeFrame != binding.operation.order.executeFrame) return false;
        }
        return true;
    }

    std::uint16_t InitialQueueTargetEventCount(const SchedulePageGroupView& view,
        const ImmediateActionLane& lane, std::uint32_t slot, std::uint32_t generation) const noexcept {
        if (view.frontier == nullptr || view.members == nullptr || view.memberCount != 2u ||
            view.sourceControlCount != 1u || view.identity.backing != ScheduleGroupBacking::ImmediateLane ||
            view.identity.sliceIndex != 1u) return 0;
        const auto& binding = *view.frontier;
        if (binding.role != FrontierGroupRole::Future || !binding.queueInitial.Valid() ||
            binding.variableSide.Valid() || binding.queueConditional.Valid() || !binding.transition.Valid() ||
            binding.operation.order.executeFrame <= binding.transition.audibleFrame) return 0;
        const ImmediateLaneEvent* mapped = nullptr;
        std::uint16_t span = 0;
        if (!lane.FutureMember(slot, generation, view.identity, 1u, view.members[1], &mapped, &span) ||
            mapped == nullptr || (span != 1u && span != 2u)) return 0;
        return span;
    }

    bool LaneQueueCompletionShape(const SchedulePageGroupView& view,
        const ImmediateActionLane& lane, const ImmediateLaneBucket* bucket,
        std::uint32_t slot, std::uint32_t generation,
        std::uint32_t* targetMembers, std::uint32_t* targetEvents) const noexcept {
        if (view.frontier == nullptr || view.lease == nullptr || frames == 0u || bucket == nullptr ||
            view.frontier->role != FrontierGroupRole::Future || view.identity.sliceIndex != 1u ||
            view.identity.backing != ScheduleGroupBacking::ImmediateLane ||
            view.frontier->operation.kind != FrontierOperationKind::Dependent ||
            view.frontier->operation.group != view.identity ||
            view.frontier->operation.order.executeFrame / frames != DueQuantum()) return false;
        std::uint32_t expectedEvents = InitialQueueTargetEventCount(view, lane, slot, generation);
        if (expectedEvents == 0u) {
            SchedulePageGroupView target{};
            if (!HasConditionalNaturalSpans(view, lane, slot, generation, nullptr, &target) ||
                target.identity != view.identity) return false;
            expectedEvents = ConditionalTargetEventCount(view, lane, slot, generation);
        }
        if (expectedEvents == 0u || view.memberCount <= view.sourceControlCount) return false;
        const auto* captured = lane.Events(slot, bucket);
        if (captured == nullptr) return false;
        std::uint32_t matchedEvents = 0u, matchedMembers = 0u;
        for (std::uint32_t ordinal = 0; ordinal < bucket->eventCount; ++ordinal) {
            const auto& original = captured[ordinal];
            if (!lane.IsEventAdmitted(slot, bucket, bucket->firstEvent + ordinal) ||
                original.event.frontier.group != view.identity) continue;
            const auto& event = original.event;
            const auto* program = event.program.program;
            if (program == nullptr || program->payloads == nullptr || event.payload >= program->payloadCount ||
                event.program.programGeneration != program->generation) return false;
            const auto& payload = program->payloads[event.payload];
            std::uint32_t mappings = 0u;
            for (std::uint16_t member = view.sourceControlCount; member < view.memberCount; ++member) {
                if (!SameArm(view.members[member], event.armToken)) continue;
                const ImmediateLaneEvent* start = nullptr;
                std::uint16_t span = 0u;
                if (!lane.FutureMember(slot, generation, view.identity, member, event.armToken, &start, &span) ||
                    start == nullptr || (span != 1u && span != 2u)) return false;
                if (payload.kind == TimelineEventKind::Start) {
                    if (!original.futureGroupedStart || start != &original) return false;
                    ++matchedMembers;
                } else if (payload.kind == TimelineEventKind::Envelope) {
                    if (original.futureGroupedStart || span != 2u || payload.envelopeDirection != TimelineEnvelopeDirection::FadeIn ||
                        start->event.program.program != program || start->event.program.programGeneration != event.program.programGeneration ||
                        start->event.executeFrame != event.executeFrame || start->event.payload >= program->payloadCount ||
                        program->payloads[start->event.payload].target != payload.target) return false;
                } else return false;
                ++mappings;
            }
            std::uint32_t collected = 0u;
            for (std::uint32_t index = 0; index < eventCount; ++index)
                collected += events[index].laneSource == &original;
            if (mappings != 1u || collected != 1u) return false;
            for (std::uint32_t index = 0; index < stagedLaneStartCount; ++index)
                if (stagedLaneStarts[index].source == &original) return false;
            ++matchedEvents;
        }
        if (matchedEvents != expectedEvents || matchedMembers != view.memberCount - view.sourceControlCount) return false;
        *targetEvents = matchedEvents;
        *targetMembers = matchedMembers;
        return true;
    }

    bool ProveLaneIndependentGroup(Group& group) noexcept {
        const auto& binding = *group.view.frontier;
        FrontierActivationReceipt entryReceipt{};
        auto* activation = decisions->ResolveFrontierActivation(binding.entry.coordinator);
        if (binding.operation.group != group.view.identity ||
            binding.operation.order.executeFrame / frames != DueQuantum() || activation == nullptr ||
            activation->Read(binding.entry, quantum + 1u, &entryReceipt) != FrontierReceiptRead::Ready ||
            entryReceipt.outcome != FrontierReceiptOutcome::Applied ||
            !(entryReceipt.order < binding.operation.order) || !ProveModeMember(group, nullptr)) return false;
        if (group.initialQueueCompletion && !ProveInitialQueueCompletionEvents(group)) return false;
        if (group.conditionalQueueCompletion && !ProveConditionalCompletionEvents(group)) return false;
        return true;
    }

    void ApplyLaneIndependentGroup(Group& group) noexcept {
        ApplyMode(group);
        const auto groupIndex = group.index;
        if (group.initialQueueCompletion || group.conditionalQueueCompletion) {
            for (std::uint32_t phase = 0; phase < 2u; ++phase)
                for (std::uint32_t index = 0; index < eventCount; ++index) {
                    auto& event = events[index];
                    if (event.group != groupIndex || (phase == 0u) != (event.voice.Kind() == TimelineEventKind::Start)) continue;
                    if (event.armProof.Valid()) arms.ApplyBoundFrontierArm(event.armProof, event.completesControl,
                        quantum * frames + event.voice.offset);
                    voices.ApplyProvenLaneTimelineReservation(event.appendProof);
                    FinishVariableSourceRead(event);
                }
        }
        for (std::uint32_t proof = group.firstCompletionProof;
             proof < group.firstCompletionProof + group.completionProofCount; ++proof)
            arms.ApplyBoundFrontierArm(completionProofs[proof], true);
        decisions->ApplyClaimedFrontierDecision(group.decisionProof);
        group.applied = true;
        const bool marked = group.view.lease->MarkApplied();
        assert(marked);
        (void)marked;
    }

    bool ProveConditionalTargetEvents(const Group& member, const Group& primary) const noexcept {
        if (immediateLane == nullptr ||
            !HasConditionalTargetSpans(member.view, *immediateLane, immediateLaneSlot, immediateLaneGeneration))
            return false;
        const auto targetEvents = ConditionalTargetEventCount(member.view, *immediateLane,
            immediateLaneSlot, immediateLaneGeneration);
        if (targetEvents == 0u) return false;
        std::uint32_t matchedEvents = 0;
        for (std::uint16_t index = 0; index < member.view.memberCount; ++index) {
            const ImmediateLaneEvent* mapped = nullptr;
            std::uint16_t span = 0;
            if (!immediateLane->FutureMember(immediateLaneSlot, immediateLaneGeneration,
                    member.view.identity, index, member.view.members[index], &mapped, &span) || (span != 1u && span != 2u))
                return false;
            const Event* start = nullptr;
            const Event* envelope = nullptr;
            for (std::uint32_t eventIndex = 0; eventIndex < eventCount; ++eventIndex) {
                const auto& event = events[eventIndex];
                const auto& source = event.source;
                if (!(source.frontier.group == member.view.identity) ||
                    !SameArm(source.armToken, member.view.members[index])) continue;
                const auto* program = source.program.program;
                const auto* payload = program != nullptr && program->payloads != nullptr &&
                    source.payload < program->payloadCount ? &program->payloads[source.payload] : nullptr;
                if (event.stop != nullptr || event.controller || event.group != primary.index || payload == nullptr ||
                    event.disposition != kTimelineDispositionApplied || !event.reserved ||
                    source.program.program != mapped->event.program.program ||
                    source.program.programGeneration != mapped->event.program.programGeneration ||
                    source.ownerInstanceHandle != mapped->event.ownerInstanceHandle ||
                    source.ownerInstanceScheduleEpoch != mapped->event.ownerInstanceScheduleEpoch ||
                    !(payload->target == mapped->event.program.program->payloads[mapped->event.payload].target) ||
                    source.frontier.operationEventCount != 1u + targetEvents ||
                    source.executeFrame != member.view.frontier->operation.order.executeFrame) return false;
                if (event.voice.Kind() == TimelineEventKind::Start) {
                    if (start != nullptr || !(event.order == OrderOf(mapped->event)) ||
                        payload->reserved != 0u) return false;
                    start = &event;
                } else if (event.voice.Kind() == TimelineEventKind::Envelope) {
                    if (envelope != nullptr || payload->envelopeDirection != TimelineEnvelopeDirection::FadeIn)
                        return false;
                    envelope = &event;
                } else return false;
                ++matchedEvents;
            }
            if (start == nullptr || (span == 2u && (envelope == nullptr || !(start->order < envelope->order))) ||
                (span == 1u && envelope != nullptr)) return false;
        }
        return matchedEvents == targetEvents;
    }

    bool HasConditionalNaturalSpans(const SchedulePageGroupView& view,
        const ImmediateActionLane& lane, std::uint32_t slot, std::uint32_t generation,
        SchedulePageGroupView* sourceOut = nullptr, SchedulePageGroupView* targetOut = nullptr) const noexcept {
        if (pool == nullptr || decisions == nullptr || view.frontier == nullptr || view.lease == nullptr ||
            view.members == nullptr || view.memberCount < 2u || view.sourceControlCount != 1u ||
            view.identity.backing != ScheduleGroupBacking::ImmediateLane ||
            !view.frontier->queueConditional.Valid() || !view.frontier->transition.Valid() ||
            view.frontier->queueInitial.Valid() || view.frontier->variableSide.Valid()) return false;
        SchedulePageGroupView source{}, target{};
        std::uint32_t published = 0, sourceCount = 0, targetCount = 0;
        if (!lane.CapturePublishedGroupCount({slot, generation}, &published)) return false;
        for (std::uint32_t index = 0; index < published; ++index) {
            ImmediateLaneGroupRef descriptor{};
            if (!lane.CapturePublishedGroupDescriptor({slot, generation}, index, &descriptor)) return false;
            if (descriptor.identity.decision.slot != view.identity.decision.slot ||
                descriptor.identity.decision.generation != view.identity.decision.generation) continue;
            if (descriptor.identity.sliceIndex == 0u) {
                ++sourceCount;
                if (!pool->ResolveScheduleGroupSliceRt(descriptor.identity, &source)) return false;
            } else if (descriptor.identity.sliceIndex == 1u) {
                ++targetCount;
                if (!pool->ResolveScheduleGroupSliceRt(descriptor.identity, &target)) return false;
            } else return false;
        }
        if (sourceCount != 1u || targetCount != 1u || source.frontier == nullptr || target.frontier == nullptr ||
            source.lease == nullptr || target.lease == nullptr || source.members == nullptr || target.members == nullptr ||
            source.memberCount != view.memberCount || target.memberCount != view.memberCount ||
            source.sourceControlCount != 1u || target.sourceControlCount != 1u) return false;
        const auto& prelude = *source.frontier;
        const auto& completion = *target.frontier;
        const auto sameQueue = [](const auto& a, const auto& b) noexcept {
            return a.slot == b.slot && a.generation == b.generation && a.currentVersion == b.currentVersion &&
                a.pendingVersion == b.pendingVersion && a.current.slot == b.current.slot &&
                a.current.generation == b.current.generation && a.successor.slot == b.successor.slot &&
                a.successor.generation == b.successor.generation;
        };
        DecisionCommittedSnapshot decision{};
        const auto* activation = decisions->ResolveFrontierActivation(prelude.entry.coordinator);
        if (prelude.role != FrontierGroupRole::EntryMember || completion.role != FrontierGroupRole::Future ||
            !prelude.queueConditional.Valid() || !completion.queueConditional.Valid() ||
            prelude.queueInitial.Valid() || completion.queueInitial.Valid() ||
            prelude.variableSide.Valid() || completion.variableSide.Valid() ||
            prelude.operation.kind != FrontierOperationKind::Dependent ||
            completion.operation.kind != FrontierOperationKind::Dependent ||
            !(prelude.entry == completion.entry) || !(prelude.primary == completion.primary) ||
            !(prelude.operation.owner == completion.operation.owner) ||
            !(prelude.operation.group == source.identity) || !(completion.operation.group == target.identity) ||
            prelude.operation.world != completion.operation.world || prelude.operation.transport != completion.operation.transport ||
            !sameQueue(prelude.queueConditional, completion.queueConditional) ||
            prelude.transition.slot != completion.transition.slot ||
            prelude.transition.generation != completion.transition.generation ||
            prelude.transition.audibleFrame != completion.transition.audibleFrame ||
            prelude.operation.order.executeFrame != prelude.transition.audibleFrame ||
            completion.operation.order.executeFrame <= prelude.operation.order.executeFrame ||
            activation == nullptr || !(activation->Descriptor().entry == prelude.entry) ||
            !(activation->Descriptor().primary == prelude.primary) ||
            activation->Descriptor().order.executeFrame != prelude.operation.order.executeFrame ||
            activation->Descriptor().expectedMemberCount != 1u || activation->Descriptor().expectedEntryEventCount != 2u ||
            !decisions->CaptureCommitted(view.identity.decision, &decision) || decision.sliceCount != 2u ||
            decision.transitionGate.slot != prelude.transition.slot ||
            decision.transitionGate.generation != prelude.transition.generation ||
            !decisions->HasExclusiveParticipant(view.identity.decision,
                {DecisionParticipantKind::QueueInstance, prelude.queueConditional.slot, prelude.queueConditional.generation}))
            return false;
        for (std::uint16_t index = 0; index < view.memberCount; ++index) {
            if (!SameArm(source.members[index], target.members[index])) return false;
            if (index == 0u) continue;
            ImmediateLaneMemberManifest frozen{};
            const ImmediateLaneEvent* mapped = nullptr;
            std::uint16_t span = 0;
            if (!lane.CaptureFrozenFutureTarget({slot, generation}, source.identity, target.identity, &frozen, index) ||
                frozen.memberIndex != index || !SameArm(frozen.arm, target.members[index]) ||
                !lane.FutureMember(slot, generation, target.identity, index, target.members[index], &mapped, &span) ||
                mapped == nullptr || (span != 1u && span != 2u) || mapped->event.executeFrame != completion.operation.order.executeFrame ||
                !(mapped->event.frontier.entry == completion.entry) ||
                !(mapped->event.frontier.owner == completion.operation.owner)) return false;
        }
        if (sourceOut != nullptr) *sourceOut = source;
        if (targetOut != nullptr) *targetOut = target;
        return true;
    }

    bool ProveConditionalCompletionEvents(Group& group) noexcept {
        if (!group.conditionalQueueCompletion || immediateLane == nullptr ||
            !HasConditionalNaturalSpans(group.view, *immediateLane, immediateLaneSlot, immediateLaneGeneration))
            return false;
        const auto& binding = *group.view.frontier;
        const auto expectedEvents = ConditionalTargetEventCount(group.view, *immediateLane,
            immediateLaneSlot, immediateLaneGeneration);
        if (expectedEvents == 0u) return false;
        std::uint32_t matched = 0;
        for (std::uint16_t member = group.view.sourceControlCount; member < group.view.memberCount; ++member) {
            const ImmediateLaneEvent* mapped = nullptr;
            std::uint16_t span = 0;
            if (!immediateLane->FutureMember(immediateLaneSlot, immediateLaneGeneration, group.view.identity,
                    member, group.view.members[member], &mapped, &span) || mapped == nullptr || (span != 1u && span != 2u))
                return false;
            Event* start = nullptr;
            Event* envelope = nullptr;
            for (std::uint32_t index = 0; index < eventCount; ++index) {
                auto& event = events[index];
                if (event.group != group.index || !SameArm(event.source.armToken, group.view.members[member])) continue;
                const auto& source = event.source;
                const auto* program = source.program.program;
                const auto* payload = program != nullptr && program->payloads != nullptr && source.payload < program->payloadCount
                    ? &program->payloads[source.payload] : nullptr;
                AuthoredStopOperationIdentity stop{};
                if (event.stop != nullptr || event.controller || event.disposition != kTimelineDispositionApplied ||
                    payload == nullptr || program->role != TimelineProgramRole::Voice ||
                    program != mapped->event.program.program || program->generation != source.program.programGeneration ||
                    source.program.programGeneration != mapped->event.program.programGeneration ||
                    source.ownerInstanceHandle != mapped->event.ownerInstanceHandle ||
                    source.ownerInstanceScheduleEpoch != mapped->event.ownerInstanceScheduleEpoch ||
                    !(payload->target == mapped->event.program.program->payloads[mapped->event.payload].target) ||
                    !(source.frontier.group == group.view.identity) || !(source.frontier.entry == binding.entry) ||
                    !(source.frontier.owner == binding.operation.owner) || source.frontier.kind != binding.operation.kind ||
                    source.frontier.world != binding.operation.world || source.frontier.transport != binding.operation.transport ||
                    source.frontier.operationEventCount != expectedEvents || source.frontier.entryEventOrdinal >= expectedEvents ||
                    source.executeFrame != binding.operation.order.executeFrame || EffectiveFrame(event) >= CutoffFor(event, &stop) ||
                    !event.reserved || !voices.ProveTimelineReservation(event.reservation, &event.appendProof)) return false;
                for (std::uint32_t prior = 0; prior < index; ++prior)
                    if (events[prior].group == group.index &&
                        events[prior].source.frontier.entryEventOrdinal == source.frontier.entryEventOrdinal) return false;
                if (event.voice.Kind() == TimelineEventKind::Start) {
                    if (start != nullptr || payload->reserved != 0u || source.subeventPhase != 20u ||
                        !(event.order == OrderOf(mapped->event))) return false;
                    start = &event;
                } else if (event.voice.Kind() == TimelineEventKind::Envelope) {
                    if (envelope != nullptr || payload->envelopeDirection != TimelineEnvelopeDirection::FadeIn) return false;
                    envelope = &event;
                } else return false;
                ++matched;
            }
            if (start == nullptr || (span == 2u && (envelope == nullptr || !(start->order < envelope->order))) ||
                (span == 1u && envelope != nullptr) ||
                !arms.ProveGroupedFrontierOperation(start->source.armToken, binding, *group.view.lease, *pool,
                    quantum + 1u, true, &start->armProof)) return false;
        }
        return matched == expectedEvents;
    }

    bool ProveModeMember(Group& member, const Group* primary) noexcept {
        const auto& binding = *member.view.frontier;
        member.firstCompletionProof = completionCount;
        const bool sourceOnly = binding.sourceOnly;
        const bool variable = binding.variableSide.Valid();
        const bool queue = binding.queueInitial.Valid();
        const bool signal = binding.queueSignal.Valid();
        const bool conditional = binding.queueConditional.Valid();
        const bool naturalConditional = laneMode && immediateLane != nullptr && conditional &&
            HasConditionalNaturalSpans(member.view, *immediateLane, immediateLaneSlot, immediateLaneGeneration);
        member.conditionalQueueCompletion = naturalConditional && binding.role == FrontierGroupRole::Future &&
            member.view.identity.sliceIndex == 1u;
        if (static_cast<unsigned>(variable) + static_cast<unsigned>(queue) +
            static_cast<unsigned>(signal) + static_cast<unsigned>(conditional) +
            static_cast<unsigned>(sourceOnly) != 1 ||
            (variable && variableControls == nullptr) || ((queue || signal || conditional) && queues == nullptr) ||
            (conditional && occurrences == nullptr)) return false;
        const DecisionParticipantRef participant = variable ?
            DecisionParticipantRef{DecisionParticipantKind::Variable, binding.variableSide.slot, binding.variableSide.generation} :
            DecisionParticipantRef{DecisionParticipantKind::QueueInstance,
                conditional ? binding.queueConditional.slot : signal ? binding.queueSignal.slot : binding.queueInitial.slot,
                conditional ? binding.queueConditional.generation : signal ? binding.queueSignal.generation : binding.queueInitial.generation};
        DecisionCommittedSnapshot decision{};
        ArmGroupSnapshot armGroup{};
        if (armGroups == nullptr ||
            (primary != nullptr && (!(binding.primary == primary->view.identity) || member.view.lease != primary->view.lease ||
                binding.operation.order.executeFrame != primary->view.frontier->operation.order.executeFrame)) ||
            !decisions->CaptureCommitted(member.view.identity.decision, &decision) ||
            (!sourceOnly && !decisions->HasExclusiveParticipant(member.view.identity.decision, participant)) ||
            !armGroups->Capture(decision.armGroup, &armGroup) || armGroup.state != ArmGroupState::Ready ||
            armGroup.parent.slot != member.view.identity.decision.slot ||
            armGroup.parent.generation != member.view.identity.decision.generation ||
            armGroup.memberCount != member.view.memberCount || armGroup.ackedCount != member.view.memberCount)
            return false;
        if (sourceOnly) {
            if (!binding.Valid() || primary == nullptr || member.view.members == nullptr ||
                member.view.memberCount == 0 || member.view.sourceControlCount != 0 ||
                decision.sliceCount != 1u || member.view.identity.sliceIndex != 0u ||
                decision.participantCount != member.view.memberCount ||
                !(binding.operation.owner == primary->view.frontier->operation.owner)) return false;
            // ArmGroup reservation proves unique immutable members. Preserve that exact order.
            for (std::uint16_t index = 0; index < member.view.memberCount; ++index) {
                DecisionParticipantRef actual{};
                const auto token = member.view.members[index];
                if (!decisions->CaptureCommittedParticipant(member.view.identity.decision, index, &actual) ||
                    actual.kind != DecisionParticipantKind::TimelineArm ||
                    actual.slot != token.slot || actual.generation != token.generation) return false;
            }
        }
        if (decision.transitionGate.Valid() != binding.transition.Valid()) return false;
        if (variable && decision.sliceCount == 2 &&
            (member.view.sourceControlCount != 0 || binding.sourceExit != nullptr)) {
            if (!binding.transition.Valid() || binding.variableSide.side != 0 ||
                (member.view.sourceControlCount != 0 && member.view.sourceControlCount >= member.view.memberCount)) return false;
            member.variablePrelude = member.view.identity.sliceIndex == 0;
            member.variableCompletion = member.view.identity.sliceIndex == 1;
            const auto frame = binding.operation.order.executeFrame;
            if ((member.variablePrelude && frame != binding.transition.audibleFrame) ||
                (member.variableCompletion && frame <= binding.transition.audibleFrame)) return false;
        }
        if (binding.transition.Valid()) {
            if (transitions == nullptr || decision.transitionGate.slot != binding.transition.slot ||
                decision.transitionGate.generation != binding.transition.generation) return false;
            const auto frame = binding.operation.order.executeFrame;
            const auto audible = binding.transition.audibleFrame;
            if (conditional && decision.sliceCount == 2) {
                if ((member.view.sourceControlCount != 0 && member.view.sourceControlCount < member.view.memberCount) ||
                    binding.sourceExit != nullptr) {
                    if (member.view.identity.sliceIndex == 0) {
                        if (frame != audible) return false;
                        member.queueSlice = QueueInstanceTable::FrontierConditionalSlice::Prelude;
                    } else if (frame <= audible) return false;
                } else if (member.view.sourceControlCount == 0 && member.view.memberCount == 1) {
                    if (member.view.identity.sliceIndex == 0) {
                        if (frame >= audible) return false;
                        member.delayedActivation = true;
                    } else {
                        if (frame != audible) return false;
                        member.queueSlice = QueueInstanceTable::FrontierConditionalSlice::TargetLock;
                    }
                } else return false;
            }
            if (laneMode && queue && decision.sliceCount == 2) {
                if (binding.variableSide.Valid() || binding.queueConditional.Valid() ||
                    member.view.identity.backing != ScheduleGroupBacking::ImmediateLane ||
                    member.view.memberCount != 2u || member.view.sourceControlCount != 1u)
                    return false;
                member.initialQueuePrelude = binding.role == FrontierGroupRole::EntryMember &&
                    member.view.identity.sliceIndex == 0u && frame == audible;
                member.initialQueueCompletion = binding.role == FrontierGroupRole::Future &&
                    member.view.identity.sliceIndex == 1u && frame > audible;
                if (!member.initialQueuePrelude && !member.initialQueueCompletion) return false;
            }
            const bool locks = frame == audible;
            const auto expected = frame <= audible ? TransitionAudibleGateState::Replaceable :
                TransitionAudibleGateState::Locked;
            if ((frame < audible && (decision.sliceCount != 2 || member.view.identity.sliceIndex != 0)) ||
                !transitions->ProveFrontier(binding, *member.view.lease, expected, locks,
                    &member.transitionProof)) return false;
        }
        if (member.view.sourceControlCount != 0 &&
            !(conditional && binding.transition.Valid()) &&
            !member.initialQueuePrelude && !member.initialQueueCompletion &&
            !(variable && binding.variableSide.side == 0 &&
                (binding.transition.Valid() || member.view.sourceControlCount == member.view.memberCount ||
                    (binding.role == FrontierGroupRole::Future && decision.sliceCount == 1 &&
                        member.view.identity.sliceIndex == 0)))) return false;
        std::uint32_t controls = 0;
        for (std::uint32_t i = 0; i < eventCount; ++i) {
            const auto& event = events[i];
            if (event.stop != nullptr || !(event.source.frontier.group == member.view.identity)) continue;
            if (!event.controller) {
                bool listed = false;
                for (std::uint16_t arm = 0; arm < member.view.memberCount; ++arm)
                    listed = listed || (!member.delayedActivation &&
                        (member.queueSlice != QueueInstanceTable::FrontierConditionalSlice::Prelude ||
                            arm < member.view.sourceControlCount) &&
                        (!member.variablePrelude || arm < member.view.sourceControlCount) &&
                        (!member.initialQueuePrelude || arm < member.view.sourceControlCount) &&
                        (!member.initialQueueCompletion || arm >= member.view.sourceControlCount) &&
                        (!member.conditionalQueueCompletion || arm >= member.view.sourceControlCount) &&
                        SameArm(event.source.armToken, member.view.members[arm]));
                if (!listed) return false;
                continue;
            }
            ++controls;
            if (!(event.order == binding.operation.order) ||
                event.source.program.program != binding.operation.program ||
                event.source.program.programGeneration != binding.operation.programGeneration) return false;
        }
        std::uint32_t groupEvents = 0;
        for (std::uint32_t i = 0; i < eventCount; ++i)
            groupEvents += events[i].stop == nullptr &&
                events[i].source.frontier.group == member.view.identity;
        const bool groupOnly = laneMode && groupEvents == 0 &&
            binding.role == FrontierGroupRole::EntryMember &&
            (queue || conditional);
        const bool conditionalTargetOnly = laneMode && primary != nullptr && controls == 0u &&
            groupEvents == ConditionalTargetEventCount(member.view, *immediateLane, immediateLaneSlot, immediateLaneGeneration) &&
            ProveConditionalTargetEvents(member, *primary);
        const bool initialQueueSourceOnly = member.initialQueuePrelude &&
            primary != nullptr && groupEvents == 1u && controls == 0u;
        const auto initialQueueTargetEvents = immediateLane == nullptr ? 0u :
            InitialQueueTargetEventCount(member.view, *immediateLane, immediateLaneSlot, immediateLaneGeneration);
        const bool initialQueueTargetOnly = member.initialQueueCompletion &&
            primary == nullptr && initialQueueTargetEvents != 0u && groupEvents == initialQueueTargetEvents && controls == 0u;
        const bool conditionalSourceOnly = naturalConditional && primary != nullptr && controls == 0u &&
            member.queueSlice == QueueInstanceTable::FrontierConditionalSlice::Prelude && groupEvents == 1u;
        const bool conditionalCompletionOnly = member.conditionalQueueCompletion && primary == nullptr && controls == 0u &&
            groupEvents == ConditionalTargetEventCount(member.view, *immediateLane, immediateLaneSlot, immediateLaneGeneration);
        if (sourceOnly && controls != 0u) return false;
        const bool sourceEventsOnly = sourceOnly && controls == 0u;
        if (controls != 1 && !sourceEventsOnly && !(groupOnly && controls == 0) && !initialQueueSourceOnly && !initialQueueTargetOnly &&
            !conditionalTargetOnly && !conditionalSourceOnly && !conditionalCompletionOnly) return false;
        for (std::uint16_t index = 0; index < member.view.memberCount; ++index) {
            const auto token = member.view.members[index];
            ArmGroupMemberSnapshot actual{};
            if (!armGroups->CaptureMember(decision.armGroup, index, &actual) ||
                !SameArm(actual.token, token) || !actual.acked ||
                (actual.tombstoned && !((member.initialQueueCompletion || member.conditionalQueueCompletion) && index == 0u))) return false;
            bool found = false;
            std::uint32_t starts = 0;
            for (std::uint32_t event = 0; event < eventCount; ++event) {
                const auto& candidate = events[event];
                const bool matches = candidate.stop == nullptr && candidate.source.frontier.group == member.view.identity &&
                    candidate.source.frontier.kind == binding.operation.kind &&
                    SameArm(candidate.source.armToken, token);
                found = found || matches;
                if (sourceOnly && matches) {
                    if (candidate.controller || (candidate.voice.Kind() != TimelineEventKind::Start &&
                        candidate.voice.Kind() != TimelineEventKind::Envelope)) return false;
                    starts += candidate.voice.Kind() == TimelineEventKind::Start;
                }
            }
            if (sourceOnly && starts != 1u) return false;
            const bool required = !member.delayedActivation &&
                (!member.variablePrelude || index < member.view.sourceControlCount) &&
                (!member.variableCompletion || index >= member.view.sourceControlCount) &&
                (!member.initialQueuePrelude || index < member.view.sourceControlCount) &&
                (!member.initialQueueCompletion || index >= member.view.sourceControlCount) &&
                (!member.conditionalQueueCompletion || index >= member.view.sourceControlCount) &&
                (member.queueSlice != QueueInstanceTable::FrontierConditionalSlice::Prelude ||
                    index < member.view.sourceControlCount);
            if (required && !found) {
                if (!laneMode && (variable || signal || queue) && primary != nullptr &&
                    binding.role == FrontierGroupRole::EntryMember &&
                    index >= member.view.sourceControlCount && completionCount < completionCapacity &&
                    arms.ProveInitialAdmissionDeferredStart(token, binding, *member.view.lease, *pool,
                        quantum + 1u, &completionProofs[completionCount])) {
                    ++completionCount;
                    continue;
                }
                const ImmediateLaneEvent* future = nullptr;
                if (laneMode && immediateLane != nullptr &&
                    immediateLane->FutureMember(immediateLaneSlot,
                        immediateLaneGeneration,
                        member.view.identity, index, token, &future) &&
                    future != nullptr &&
                    future->event.frontier.entry == binding.entry &&
                    future->event.frontier.owner == binding.operation.owner &&
                    future->event.frontier.kind == FrontierOperationKind::Dependent &&
                    (future->event.executeFrame > binding.operation.order.executeFrame ||
                     (future->event.executeFrame == binding.operation.order.executeFrame &&
                      binding.operation.kind == FrontierOperationKind::Dependent)))
                    continue;
                if (groupOnly && index < member.view.sourceControlCount) {
                    if (completionCount == completionCapacity ||
                        !arms.ProveGroupedFrontierOperation(token, binding,
                            *member.view.lease, *pool, quantum + 1u,
                            false, &completionProofs[completionCount]))
                        return false;
                    ++completionCount;
                    continue;
                }
                const bool nativeQueueTarget = !laneMode && conditional && binding.sourceExit != nullptr;
                if ((!variable && !nativeQueueTarget) || binding.role != FrontierGroupRole::Future ||
                    index < member.view.sourceControlCount || completionCount == completionCapacity ||
                    !arms.ProveDeferredFrontierStart(token, binding, *member.view.lease, *pool,
                        quantum + 1u, &completionProofs[completionCount])) return false;
                ++completionCount;
                ++deferredStartCount;
            } else if (!required && found && !(member.variableCompletion && index < member.view.sourceControlCount)) {
                return false;
            }
        }
        member.completionProofCount =
            completionCount - member.firstCompletionProof;
        if (!decisions->ValidateFrontierMemberDecisionApply(binding, *member.view.lease, quantum + 1u,
            &member.decisionProof)) return false;
        if (sourceOnly) return true;
        if (variable) return variableControls->ProveFrontierSide(binding, *member.view.lease, &member.sideProof);
        if (member.initialQueueCompletion) {
            if (immediateLane == nullptr || decision.consumedSlices != 1u ||
                decision.lastAudioSequence == 0u || decision.lastAudioSequence > quantum) return false;
            std::uint32_t publishedCount = 0;
            if (!immediateLane->CapturePublishedGroupCount(
                    {immediateLaneSlot, immediateLaneGeneration}, &publishedCount)) return false;
            SchedulePageGroupView source{};
            std::uint32_t matches = 0;
            for (std::uint32_t index = 0; index < publishedCount; ++index) {
                ImmediateLaneGroupRef descriptor{};
                if (!immediateLane->CapturePublishedGroupDescriptor(
                        {immediateLaneSlot, immediateLaneGeneration}, index, &descriptor)) return false;
                if (descriptor.identity.decision.slot != member.view.identity.decision.slot ||
                    descriptor.identity.decision.generation != member.view.identity.decision.generation ||
                    descriptor.identity.sliceIndex != 0u) continue;
                ++matches;
                ImmediateLaneMemberManifest manifest{};
                if (!immediateLane->CaptureFrozenFutureTarget(
                        {immediateLaneSlot, immediateLaneGeneration}, descriptor.identity,
                        member.view.identity, &manifest) ||
                    !pool->ResolveScheduleGroupSliceRt(descriptor.identity, &source) ||
                    source.memberCount != member.view.memberCount ||
                    source.sourceControlCount != member.view.sourceControlCount ||
                    !SameArm(source.members[0], member.view.members[0]) ||
                    !SameArm(source.members[1], member.view.members[1]) ||
                    !SameArm(manifest.arm, member.view.members[1]) ||
                    !pool->NoteScheduleGroupReadRt(descriptor.identity, quantum + 1u)) return false;
            }
            const auto sourceWait = SourceWaitContext();
            QueueConditionalProof completion{};
            if (occurrences == nullptr || quantum > UINT64_MAX / frames ||
                quantum * frames > UINT64_MAX - frames || matches != 1u ||
                !queues->ProveFrontierInitialCompletion(binding,
                    source, *member.view.lease, *pool, decision.lastAudioSequence,
                    *occurrences, composites, quantum * frames, quantum * frames + frames,
                    quantum, &member.queueCompletionProof, SourceWaitApplies(binding) ? &sourceWait : nullptr,
                    &completion) || !CompletionMatchesPreflight(member, completion)) return false;
            ArmGroupMemberSnapshot historical{};
            if (!armGroups->CaptureMember(decision.armGroup, 0u, &historical) ||
                !SameArm(historical.token, member.view.members[0])) return false;
            if (!historical.tombstoned) {
                if (completionCount == completionCapacity ||
                    !arms.ProveGroupedFrontierOperation(historical.token, binding,
                        *member.view.lease, *pool, quantum + 1u, false,
                        &completionProofs[completionCount])) return false;
                ++completionCount;
                member.completionProofCount = completionCount - member.firstCompletionProof;
            }
            return true;
        }
        if (member.conditionalQueueCompletion) {
            SchedulePageGroupView source{};
            TimelineArmObservation historical{};
            if (decision.consumedSlices != 1u || decision.lastAudioSequence == 0u || decision.lastAudioSequence > quantum ||
                !HasConditionalNaturalSpans(member.view, *immediateLane, immediateLaneSlot, immediateLaneGeneration, &source) ||
                source.lease->Capture().state != AudioSliceState::SliceApplied ||
                !pool->NoteScheduleGroupReadRt(source.identity, quantum + 1u) ||
                !arms.Observe(member.view.members[0], &historical))
                return false;
            if (historical.state == ArmState::Tombstoned) {
                if (historical.logicalCompletionSequence == 0u || historical.logicalCompletionSequence > quantum)
                    return false;
            } else {
                if (completionCount == completionCapacity ||
                    !arms.ProveGroupedFrontierOperation(member.view.members[0], binding,
                        *member.view.lease, *pool, quantum + 1u, false,
                        &completionProofs[completionCount])) return false;
                ++completionCount;
                member.completionProofCount = completionCount - member.firstCompletionProof;
            }
        }
        if (queue) return queues->ProveFrontierInitial(binding, *member.view.lease, quantum + 1u, &member.queueProof);
        if (signal) return queues->ProveFrontierSignal(binding, *member.view.lease, quantum + 1u, &member.signalProof);
        const auto sourceWait = SourceWaitContext();
        QueueSourceStart matched{};
        const auto* stagedInitial = SameBucketInitialFor(binding, &matched);
        if (stagedInitial != nullptr && !SameBucketSourceProved(*stagedInitial, binding, matched)) return false;
        QueueConditionalProof proof{};
        if (quantum > UINT64_MAX / frames || quantum * frames > UINT64_MAX - frames ||
            !queues->ProveFrontierConditional(binding, *member.view.lease, *occurrences, composites,
                quantum * frames, quantum * frames + frames, quantum, &member.conditionalProof, member.queueSlice,
                SourceWaitApplies(binding) ? &sourceWait : nullptr, &proof,
                stagedInitial == nullptr ? nullptr : &stagedInitial->queueProof)) return false;
        if (stagedInitial != nullptr) {
            if (proof.completion.activationOffset != binding.operation.order.executeFrame % frames ||
                (proof.completionMode != QueueConditionalCompletionMode::InQuantum &&
                 proof.completionMode != QueueConditionalCompletionMode::SourceWait)) return false;
        } else if (!CompletionMatchesPreflight(member, proof)) return false;
        if (member.queueSlice != QueueInstanceTable::FrontierConditionalSlice::Activation) return true;
        if (proof.completionMode != QueueConditionalCompletionMode::RetiredSource) return true;
        if (member.view.memberCount == 0 ||
            (member.view.sourceControlCount != 0 && !member.conditionalQueueCompletion)) return false;
        for (std::uint32_t index = 0; index < member.view.memberCount; ++index)
            if (SameArm(proof.retiredSourceArm, member.view.members[index])) return false;
        return proof.retiredSourceTombstoneAudioSequence <= quantum &&
            occurrences->StageOf(proof.currentOccurrence) == OccurrenceStage::AwaitingEventFence &&
            occurrences->StageOf(proof.successorOccurrence) == OccurrenceStage::Preparing &&
            voices.Resolve(proof.retiredSourceRenderHandle) == nullptr;
    }

    bool ProveInitialQueueCompletionEvents(Group& group) noexcept {
        if (!group.initialQueueCompletion)
            return false;
        const auto& binding = *group.view.frontier;
        Event* start = nullptr;
        Event* envelope = nullptr;
        const ImmediateLaneEvent* mapped = nullptr;
        const auto targetEvents = InitialQueueTargetEventCount(group.view, *immediateLane,
            immediateLaneSlot, immediateLaneGeneration);
        if (targetEvents == 0u) return false;
        if (!immediateLane->FutureMember(immediateLaneSlot, immediateLaneGeneration,
                group.view.identity, 1u, group.view.members[1], &mapped) || mapped == nullptr)
            return false;
        std::uint32_t completionEventCount = 0;
        for (std::uint32_t index = 0; index < eventCount; ++index) {
            auto& event = events[index];
            if (event.group != group.index) continue;
            ++completionEventCount;
            const auto& source = event.source;
            const auto* program = source.program.program;
            const auto* payload = program != nullptr && program->payloads != nullptr &&
                source.payload < program->payloadCount ? &program->payloads[source.payload] : nullptr;
            AuthoredStopOperationIdentity stop{};
            if (event.stop != nullptr || event.controller || event.group != group.index ||
                event.disposition != kTimelineDispositionApplied || payload == nullptr ||
                program->role != TimelineProgramRole::Voice ||
                program->generation != source.program.programGeneration ||
                source.program.programGeneration != mapped->event.program.programGeneration ||
                !(payload->target == mapped->event.program.program->payloads[mapped->event.payload].target) ||
                !(source.frontier.group == group.view.identity) ||
                !(source.frontier.entry == binding.entry) ||
                !(source.frontier.owner == binding.operation.owner) ||
                source.frontier.kind != binding.operation.kind ||
                source.frontier.world != binding.operation.world ||
                source.frontier.transport != binding.operation.transport ||
                source.frontier.operationEventCount != targetEvents ||
                source.executeFrame != binding.operation.order.executeFrame ||
                !SameArm(source.armToken, group.view.members[1]) ||
                EffectiveFrame(event) >= CutoffFor(event, &stop) ||
                !event.reserved || !voices.ProveTimelineReservation(event.reservation, &event.appendProof))
                return false;
            if (event.voice.Kind() == TimelineEventKind::Start) {
                if (start != nullptr || payload->reserved != kTimelineEventTransientStartArm ||
                    source.subeventPhase != 20u || !(event.order == OrderOf(mapped->event))) return false;
                start = &event;
            } else if (event.voice.Kind() == TimelineEventKind::Envelope) {
                if (envelope != nullptr) return false;
                envelope = &event;
            } else return false;
        }
        return completionEventCount == targetEvents && start != nullptr &&
            (targetEvents == 1u ? envelope == nullptr : envelope != nullptr && start->order < envelope->order) &&
            arms.ProveLaneGroupedFutureStart(start->source.armToken, binding,
                *group.view.lease, *pool, quantum + 1u, 1u,
                mapped->armProgramGeneration,
                mapped->event.program.program->payloads[mapped->event.payload].target,
                &start->armProof);
    }

    bool ProveFrozenQueueChild(const Group& parent, const Group& side,
        const ImmediateLaneGroupRef& controlGroup, const SchedulePageGroupView& controlView,
        std::uint32_t publishedCount) noexcept {
        const auto& control = *controlView.frontier;
        const auto& prerequisite = *side.view.frontier;
        const auto& owner = control.operation.owner;
        const auto& parentOwner = prerequisite.operation.owner;
        const auto* activation = decisions->ResolveFrontierActivation(control.entry.coordinator);
        if (parent.failure != FrontierReceiptReason::None ||
            parent.activation->Descriptor().expectedMemberCount > participantCapacity ||
            activation == nullptr || armGroups == nullptr || queues == nullptr ||
            controlView.lease == nullptr || side.view.lease == nullptr ||
            control.role != FrontierGroupRole::Coordinator ||
            control.operation.kind != FrontierOperationKind::Entry ||
            !(control.entry.owner == owner) || !owner.Valid() || !parentOwner.Valid() ||
            !(control.prerequisite == parent.view.frontier->entry) ||
            !(control.prerequisiteMember == side.view.identity) ||
            prerequisite.role != FrontierGroupRole::EntryMember ||
            !prerequisite.variableSide.Valid() || prerequisite.queueInitial.Valid() ||
            prerequisite.queueConditional.Valid() ||
            !(prerequisite.entry == control.prerequisite) ||
            !(prerequisite.primary == parent.view.identity) ||
            !(prerequisite.operation.group == side.view.identity) ||
            owner.parent != parentOwner.child || owner.parentEpoch != parentOwner.childEpoch ||
            owner.invocation != parentOwner.invocation ||
            owner.invocationEpoch != parentOwner.invocationEpoch ||
            control.operation.world != prerequisite.operation.world ||
            control.operation.transport != prerequisite.operation.transport ||
            !(control.primary == controlGroup.identity) ||
            !(control.operation.group == controlGroup.identity) ||
            controlGroup.dueQuantum < DueQuantum() ||
            controlGroup.dueQuantum != control.operation.order.executeFrame / frames ||
            !(prerequisite.operation.order < control.operation.order) ||
            side.view.lease->Capture().state != AudioSliceState::Ready ||
            controlView.lease->Capture().state != AudioSliceState::Ready) return false;
        const auto& descriptor = activation->Descriptor();
        if (!descriptor.Valid() || !(descriptor.entry == control.entry) ||
            !(descriptor.primary == controlGroup.identity) ||
            descriptor.order != control.operation.order ||
            descriptor.worldGeneration != control.operation.world ||
            descriptor.primary.transportEpoch != control.operation.transport ||
            descriptor.expectedMemberCount != 1u || descriptor.expectedEntryEventCount != 2u)
            return false;
        SchedulePageGroupView source{}, target{};
        std::uint32_t controls = 0, sources = 0, targets = 0, sideParticipants = 0;
        for (std::uint32_t index = 0; index < parent.activation->Descriptor().expectedMemberCount; ++index)
            sideParticipants += participants[index].kind == DecisionParticipantKind::Subdecision &&
                participants[index].slot == side.view.identity.decision.slot &&
                participants[index].generation == side.view.identity.decision.generation;
        if (sideParticipants != 1u) return false;
        const ImmediateLaneHandle lane{immediateLaneSlot, immediateLaneGeneration};
        for (std::uint32_t index = 0; index < publishedCount; ++index) {
            ImmediateLaneGroupRef declaration{};
            SchedulePageGroupView view{};
            if (!immediateLane->CapturePublishedGroupDescriptor(lane, index, &declaration) ||
                !pool->ResolveScheduleGroupSliceRt(declaration.identity, &view) ||
                view.frontier == nullptr) return false;
            const auto& binding = *view.frontier;
            if (!(binding.entry == control.entry)) continue;
            if (!(binding.primary == controlGroup.identity) ||
                !(binding.operation.owner == owner) ||
                !(binding.operation.group == declaration.identity) ||
                binding.operation.world != descriptor.worldGeneration ||
                binding.operation.transport != descriptor.primary.transportEpoch ||
                declaration.dueQuantum != binding.operation.order.executeFrame / frames ||
                view.lease == nullptr || view.lease->Capture().state != AudioSliceState::Ready)
                return false;
            if (binding.role == FrontierGroupRole::Coordinator) {
                if (!(declaration.identity == controlGroup.identity)) return false;
                ++controls;
                continue;
            }
            if (!binding.queueInitial.Valid() || binding.variableSide.Valid() ||
                binding.queueConditional.Valid() || !binding.transition.Valid() ||
                binding.operation.kind != FrontierOperationKind::Dependent ||
                declaration.identity.backing != ScheduleGroupBacking::ImmediateLane ||
                view.memberCount != 2u || view.sourceControlCount != 1u || view.members == nullptr ||
                binding.operation.order < descriptor.order) return false;
            if (binding.role == FrontierGroupRole::EntryMember) {
                if (declaration.identity.sliceIndex != 0u ||
                    declaration.dueQuantum != controlGroup.dueQuantum ||
                    binding.operation.order.executeFrame != descriptor.order.executeFrame ||
                    binding.operation.order.executeFrame != binding.transition.audibleFrame ||
                    view.lease != controlView.lease) return false;
                source = view;
                ++sources;
            } else if (binding.role == FrontierGroupRole::Future) {
                if (declaration.identity.sliceIndex != 1u ||
                    declaration.dueQuantum <= controlGroup.dueQuantum ||
                    binding.operation.order.executeFrame <= binding.transition.audibleFrame)
                    return false;
                target = view;
                ++targets;
            } else return false;
        }
        if (controls != 1u || sources != 1u || targets != 1u ||
            source.identity.decision.slot != target.identity.decision.slot ||
            source.identity.decision.generation != target.identity.decision.generation ||
            !(source.frontier->queueInitial == target.frontier->queueInitial) ||
            source.frontier->transition.slot != target.frontier->transition.slot ||
            source.frontier->transition.generation != target.frontier->transition.generation ||
            source.frontier->transition.audibleFrame != target.frontier->transition.audibleFrame ||
            !SameArm(source.members[0], target.members[0]) ||
            !SameArm(source.members[1], target.members[1])) return false;
        DecisionCommittedSnapshot decision{};
        ArmGroupSnapshot armsSnapshot{};
        QueueInstanceSnapshot queue{};
        const auto& initial = source.frontier->queueInitial;
        const DecisionParticipantRef queueParticipant{
            DecisionParticipantKind::QueueInstance, initial.slot, initial.generation};
        DecisionParticipantRef childParticipant{};
        std::uint32_t childParticipantCount = 0;
        if (!decisions->CopyCommittedParticipants(control.entry.coordinator,
                &childParticipant, 1u, &childParticipantCount) || childParticipantCount != 1u ||
            childParticipant.kind != DecisionParticipantKind::Subdecision ||
            childParticipant.slot != source.identity.decision.slot ||
            childParticipant.generation != source.identity.decision.generation) return false;
        if (!decisions->CaptureCommitted(source.identity.decision, &decision) ||
            !decisions->HasExclusiveParticipant(source.identity.decision, queueParticipant) ||
            decision.sliceCount != 2u) return false;
        if (!armGroups->Capture(decision.armGroup, &armsSnapshot)) return false;
        if (
            armsSnapshot.state != ArmGroupState::Ready || armsSnapshot.memberCount != 2u ||
            armsSnapshot.ackedCount != 2u) return false;
        if (
            armsSnapshot.parent.slot != source.identity.decision.slot ||
            armsSnapshot.parent.generation != source.identity.decision.generation) return false;
        if (!queues->Capture({initial.slot, initial.generation}, &queue) ||
            queue.logicMirror.version != initial.version ||
            queue.programSemanticFingerprint != initial.programSemanticFingerprint ||
            queue.rootInstance != owner.child || queue.world != descriptor.worldGeneration)
            return false;
        for (std::uint16_t index = 0; index < 2u; ++index) {
            ArmGroupMemberSnapshot actual{};
            if (!armGroups->CaptureMember(decision.armGroup, index, &actual) ||
                !actual.acked || actual.tombstoned || !SameArm(actual.token, source.members[index]))
                return false;
        }
        ImmediateLaneMemberManifest manifest{};
        if (!immediateLane->CaptureFrozenFutureTarget(lane, source.identity, target.identity, &manifest)) {
            return false;
        }
        const auto* targetArm = arms.Resolve(manifest.arm);
        const bool valid = SameArm(manifest.arm, source.members[1]) && targetArm != nullptr &&
            targetArm->programGeneration == manifest.programGeneration && targetArm->target == manifest.target &&
            targetArm->frontierAdmission == target.frontier && targetArm->frontierAdmissionLease == target.lease &&
            targetArm->parentGroup.decision.slot == target.identity.decision.slot &&
            targetArm->parentGroup.decision.generation == target.identity.decision.generation &&
            targetArm->memberIndex == 1u;
        return valid;
    }

    void ProveEntry(std::uint32_t index) noexcept {
        auto& group = groups[index];
        const auto& binding = *group.view.frontier;
        group.activation = decisions->ResolveFrontierActivation(binding.entry.coordinator);
        if (group.activation == nullptr || !(group.activation->Descriptor().primary == group.view.identity)) {
            group.failure = FrontierReceiptReason::Identity;
        } else {
            group.audioWriter = group.activation->TryBeginAudio(binding.entry);
            if (!group.audioWriter) group.failure = FrontierReceiptReason::Cancelled;
        }
        std::uint32_t count = 0;
        std::uint32_t controllerCount = 0;
        if (group.audioWriter) {
            const auto& descriptor = group.activation->Descriptor();
            if (binding.operation.order != descriptor.order ||
                binding.operation.world != descriptor.worldGeneration ||
                binding.operation.transport != descriptor.primary.transportEpoch ||
                group.view.memberCount != 0 || group.view.sourceControlCount != 0 ||
                (!group.resumed && descriptor.order.executeFrame / frames != DueQuantum()))
                group.failure = FrontierReceiptReason::Identity;
            std::uint32_t participantCount = 0;
            if (!decisions->CopyCommittedParticipants(binding.entry.coordinator, participants.get(),
                    participantCapacity, &participantCount) || participantCount != descriptor.expectedMemberCount)
                group.failure = FrontierReceiptReason::MissingMember;
            std::uint32_t memberCount = 0;
            if (!laneMode && PageEntryPrerequisiteStatus(index, true) != VariableReadCutStatus::Applied)
                group.failure = FrontierReceiptReason::Dependency;
            if (laneMode) {
                const ImmediateLaneHandle laneHandle{immediateLaneSlot, immediateLaneGeneration};
                std::uint32_t queueSourceCount = 0;
                for (std::uint32_t candidate = 0; candidate < groupCount; ++candidate) {
                    const auto& possible = groups[candidate];
                    queueSourceCount += possible.view.frontier->role == FrontierGroupRole::EntryMember &&
                        possible.view.frontier->queueInitial.Valid() &&
                        possible.view.frontier->entry == binding.entry;
                }
                const auto sourceFor = [&](const FrontierGroupBinding& declared) noexcept -> const Group* {
                    const Group* source = nullptr;
                    for (std::uint32_t candidate = 0; candidate < groupCount; ++candidate) {
                        const auto& possible = groups[candidate];
                        const auto& initial = *possible.view.frontier;
                        if (initial.role != FrontierGroupRole::EntryMember ||
                            !initial.queueInitial.Valid() || !(initial.entry == binding.entry)) continue;
                        const bool matches = declared.role == FrontierGroupRole::Coordinator
                            ? declared.prerequisite == binding.entry &&
                              declared.prerequisiteMember == possible.view.identity
                            : declared.role == FrontierGroupRole::Future &&
                              declared.entry == binding.entry &&
                              declared.operation.owner == initial.operation.owner &&
                              declared.queueInitial == initial.queueInitial;
                        if (!matches) continue;
                        if (source != nullptr) return nullptr;
                        source = &possible;
                    }
                    return source;
                };
                std::uint32_t publishedCount = 0;
                if (immediateLane == nullptr ||
                    !immediateLane->CapturePublishedGroupCount(laneHandle, &publishedCount))
                    group.failure = FrontierReceiptReason::Identity;
                for (std::uint32_t published = 0; published < publishedCount;
                     ++published) {
                    ImmediateLaneGroupRef declaredGroup{};
                    SchedulePageGroupView declaredView{};
                    if (!immediateLane->CapturePublishedGroupDescriptor(
                            laneHandle, published, &declaredGroup) ||
                        !pool->ResolveScheduleGroupSliceRt(
                            declaredGroup.identity, &declaredView) ||
                        declaredView.frontier == nullptr) {
                        group.failure = FrontierReceiptReason::Identity;
                        continue;
                    }
                    const auto& declared = *declaredView.frontier;
                    const auto* queueSource = sourceFor(declared);
                    if (declared.role == FrontierGroupRole::Coordinator &&
                        declared.prerequisite == binding.entry) {
                        const Group* variableSource = nullptr;
                        std::uint32_t variableSources = 0;
                        for (std::uint32_t candidate = 0; candidate < groupCount; ++candidate) {
                            const auto& possible = groups[candidate];
                            const auto& source = *possible.view.frontier;
                            if (!(possible.view.identity == declared.prerequisiteMember) ||
                                source.role != FrontierGroupRole::EntryMember ||
                                !(source.entry == binding.entry) || !source.variableSide.Valid()) continue;
                            variableSource = &possible;
                            ++variableSources;
                        }
                        if (variableSources != 0u) {
                            if (variableSources != 1u || queueSource != nullptr ||
                                !ProveFrozenQueueChild(group, *variableSource,
                                    declaredGroup, declaredView, publishedCount))
                                group.failure = FrontierReceiptReason::Identity;
                            continue;
                        }
                        if (queueSource == nullptr) {
                            group.failure = FrontierReceiptReason::Identity;
                            continue;
                        }
                        std::uint32_t dependentMembers = 0;
                        ImmediateLaneGroupRef dependentDeclaration{};
                        for (std::uint32_t candidate = 0;
                             candidate < publishedCount; ++candidate) {
                            ImmediateLaneGroupRef dependentGroup{};
                            SchedulePageGroupView dependentView{};
                            if (!immediateLane->CapturePublishedGroupDescriptor(
                                    laneHandle, candidate, &dependentGroup) ||
                                !pool->ResolveScheduleGroupSliceRt(
                                    dependentGroup.identity, &dependentView) ||
                                dependentView.frontier == nullptr) {
                                group.failure = FrontierReceiptReason::Identity;
                                continue;
                            }
                            const auto& dependent = *dependentView.frontier;
                            if (dependentGroup.identity == declaredGroup.identity)
                                continue;
                            if (!(dependent.entry == declared.entry)) continue;
                            if (dependent.role == FrontierGroupRole::Future &&
                                HasConditionalNaturalSpans(dependentView, *immediateLane, immediateLaneSlot, immediateLaneGeneration))
                                continue;
                            ++dependentMembers;
                            dependentDeclaration = dependentGroup;
                            const auto& source = *queueSource->view.frontier;
                            if (dependent.role != FrontierGroupRole::EntryMember ||
                                !(dependent.primary == declaredGroup.identity) ||
                                !(dependent.operation.group == dependentGroup.identity) ||
                                !(dependent.operation.owner == source.operation.owner) ||
                                dependent.operation.kind != FrontierOperationKind::Dependent ||
                                dependentGroup.dueQuantum != declaredGroup.dueQuantum ||
                                dependent.operation.order.executeFrame / frames !=
                                    dependentGroup.dueQuantum ||
                                dependent.operation.order < declared.operation.order ||
                                !dependent.queueConditional.Valid() ||
                                dependent.queueConditional.slot != source.queueInitial.slot ||
                                dependent.queueConditional.generation !=
                                    source.queueInitial.generation ||
                                dependent.queueConditional.currentVersion !=
                                    source.queueInitial.version)
                                group.failure = FrontierReceiptReason::Identity;
                        }
                        const bool withdrawnSameBucket = dependentMembers == 1u &&
                            declaredGroup.dueQuantum == DueQuantum() &&
                            OriginalImmediateLaneConditionalProjection::CapturedWithdrawalExcludesPair(
                                *immediateLane, laneHandle, immediateLaneBucket,
                                *pool, *decisions, declaredGroup, dependentDeclaration);
                        const auto& source = *queueSource->view.frontier;
                        const auto* declaredActivation = decisions->ResolveFrontierActivation(
                            declared.entry.coordinator);
                        if (dependentMembers != 1 ||
                            !(declared.prerequisiteMember == queueSource->view.identity) ||
                            declaredActivation == nullptr ||
                            !declaredActivation->Descriptor().Valid() ||
                            !(declaredActivation->Descriptor().entry == declared.entry) ||
                            !(declaredActivation->Descriptor().primary == declaredGroup.identity) ||
                            !(declaredActivation->Descriptor().order == declared.operation.order) ||
                            declaredActivation->Descriptor().worldGeneration != declared.operation.world ||
                            declaredActivation->Descriptor().expectedMemberCount != 1u ||
                            (declaredActivation->Descriptor().expectedEntryEventCount != 1u &&
                             !([&]() noexcept {
                                 SchedulePageGroupView target{};
                                 return pool->ResolveScheduleGroupSliceRt(dependentDeclaration.identity, &target) &&
                                     HasConditionalTargetSpans(target, *immediateLane, immediateLaneSlot, immediateLaneGeneration) &&
                                     declaredActivation->Descriptor().expectedEntryEventCount == 1u +
                                         ConditionalTargetEventCount(target, *immediateLane, immediateLaneSlot, immediateLaneGeneration);
                             })() &&
                             !([&]() noexcept {
                                 SchedulePageGroupView prelude{};
                                 return pool->ResolveScheduleGroupSliceRt(dependentDeclaration.identity, &prelude) &&
                                     HasConditionalNaturalSpans(prelude, *immediateLane, immediateLaneSlot, immediateLaneGeneration) &&
                                     declaredActivation->Descriptor().expectedEntryEventCount == 2u;
                             })()) ||
                            declared.operation.world != source.operation.world ||
                            declared.operation.transport != source.operation.transport ||
                            !(declared.entry.owner == source.operation.owner) ||
                            !(declared.operation.owner == source.operation.owner) ||
                            !(declared.primary == declaredGroup.identity) ||
                            !(declared.operation.group == declaredGroup.identity) ||
                            (declaredGroup.dueQuantum <= DueQuantum() && !withdrawnSameBucket &&
                             SameBucketInitialFor(declared) != queueSource) ||
                            declaredGroup.dueQuantum !=
                                declared.operation.order.executeFrame / frames ||
                            !(descriptor.order < declared.operation.order))
                            group.failure = FrontierReceiptReason::Identity;
                        continue;
                    }
                    if (!(declared.entry == binding.entry)) continue;
                    if (declared.role == FrontierGroupRole::Future && declared.queueConditional.Valid()) {
                        if (!HasConditionalNaturalSpans(declaredView, *immediateLane, immediateLaneSlot, immediateLaneGeneration) ||
                            !(declared.primary == descriptor.primary) || declaredGroup.dueQuantum <= DueQuantum() ||
                            !(descriptor.order < declared.operation.order))
                            group.failure = FrontierReceiptReason::Identity;
                        continue;
                    }
                    if (declared.role == FrontierGroupRole::Future && queueSourceCount != 0) {
                        if (queueSource == nullptr) {
                            group.failure = FrontierReceiptReason::Identity;
                            continue;
                        }
                        ImmediateLaneMemberManifest manifest{};
                        if (
                            !(declared.primary == descriptor.primary) ||
                            !(declared.operation.group == declaredGroup.identity) ||
                            !(declared.operation.owner ==
                                queueSource->view.frontier->operation.owner) ||
                            declared.queueInitial.slot !=
                                queueSource->view.frontier->queueInitial.slot ||
                            declared.queueInitial.generation !=
                                queueSource->view.frontier->queueInitial.generation ||
                            declaredGroup.dueQuantum <= DueQuantum() ||
                            !(descriptor.order < declared.operation.order) ||
                            !immediateLane->CaptureFrozenFutureTarget(laneHandle,
                                queueSource->view.identity, declaredGroup.identity,
                                &manifest))
                            group.failure = FrontierReceiptReason::Identity;
                        continue;
                    }
                    if (declared.role == FrontierGroupRole::Coordinator) {
                        const auto* activation =
                            decisions->ResolveFrontierActivation(
                                declared.entry.coordinator);
                        if (activation == nullptr ||
                            !(activation->Descriptor().entry == declared.entry) ||
                            !(activation->Descriptor().primary ==
                                declaredGroup.identity) ||
                            declaredGroup.dueQuantum !=
                                declared.operation.order.executeFrame / frames)
                            group.failure = FrontierReceiptReason::Identity;
                        continue;
                    }
                    if (declared.role != FrontierGroupRole::EntryMember) {
                        group.failure = FrontierReceiptReason::Identity;
                        continue;
                    }
                    std::uint32_t owners = 0;
                    for (std::uint32_t candidate = 0;
                         candidate < publishedCount; ++candidate) {
                        ImmediateLaneGroupRef coordinatorGroup{};
                        SchedulePageGroupView coordinatorView{};
                        if (!immediateLane->CapturePublishedGroupDescriptor(
                                laneHandle, candidate, &coordinatorGroup) ||
                            !pool->ResolveScheduleGroupSliceRt(
                                coordinatorGroup.identity,
                                &coordinatorView) ||
                            coordinatorView.frontier == nullptr) {
                            group.failure = FrontierReceiptReason::Identity;
                            continue;
                        }
                        const auto& coordinator = *coordinatorView.frontier;
                        owners += coordinator.role ==
                                FrontierGroupRole::Coordinator &&
                            coordinator.entry == declared.entry &&
                            coordinatorGroup.identity == declared.primary &&
                            coordinatorGroup.dueQuantum <=
                                declaredGroup.dueQuantum;
                    }
                    if (owners != 1)
                        group.failure = FrontierReceiptReason::Identity;
                }
                std::uint32_t primaryCount = 0;
                for (std::uint32_t published = 0; published < publishedCount; ++published) {
                    ImmediateLaneGroupRef declaredGroup{};
                    if (!immediateLane->CapturePublishedGroupDescriptor(
                            laneHandle, published, &declaredGroup)) {
                        group.failure = FrontierReceiptReason::Identity;
                        continue;
                    }
                    SchedulePageGroupView member{};
                    if (!pool->ResolveScheduleGroupSliceRt(declaredGroup.identity, &member) ||
                        member.frontier == nullptr) {
                        group.failure = FrontierReceiptReason::MissingMember;
                        continue;
                    }
                    const auto& memberBinding = *member.frontier;
                    if (member.identity == descriptor.primary) {
                        ++primaryCount;
                        if (memberBinding.role != FrontierGroupRole::Coordinator ||
                            !(memberBinding.entry == binding.entry) ||
                            declaredGroup.dueQuantum != DueQuantum() ||
                            !(memberBinding.operation.group == descriptor.primary))
                            group.failure = FrontierReceiptReason::Identity;
                        continue;
                    }
                    if (!(memberBinding.entry == binding.entry)) continue;
                    if (memberBinding.role == FrontierGroupRole::Future &&
                        (queueSourceCount != 0 ||
                         HasConditionalNaturalSpans(member, *immediateLane, immediateLaneSlot, immediateLaneGeneration))) continue;
                    if (memberBinding.role != FrontierGroupRole::EntryMember) {
                        group.failure = FrontierReceiptReason::Identity;
                        continue;
                    }
                    ++memberCount;
                    std::uint32_t matches = 0;
                    for (std::uint32_t participant = 0; participant < participantCount; ++participant) {
                        const auto& declared = participants[participant];
                        if (declared.kind == DecisionParticipantKind::Subdecision &&
                            declared.slot == member.identity.decision.slot &&
                            declared.generation == member.identity.decision.generation) ++matches;
                    }
                    const auto& owner = memberBinding.operation.owner;
                    const auto& entryOwner = binding.operation.owner;
                    const bool sameOwner = owner == entryOwner;
                    const bool childQueueOwner = memberBinding.queueInitial.Valid() &&
                        owner.Valid() && entryOwner.Valid() &&
                        owner.parent == entryOwner.child &&
                        owner.parentEpoch == entryOwner.childEpoch &&
                        owner.invocation == entryOwner.invocation &&
                        owner.invocationEpoch == entryOwner.invocationEpoch;
                    const bool companionQueueOwner = memberBinding.queueInitial.Valid() &&
                        pool->IsInitialSoundQueueCompanionC0(descriptor.primary, member.identity, entryOwner, owner);
                    const bool frozenVariableMember =
                        memberBinding.operation.kind == FrontierOperationKind::Entry &&
                        memberBinding.variableSide.Valid() &&
                        !memberBinding.queueInitial.Valid() &&
                        !memberBinding.queueConditional.Valid() &&
                        owner.Valid() && entryOwner.Valid() &&
                        owner.invocation == entryOwner.invocation &&
                        owner.invocationEpoch == entryOwner.invocationEpoch &&
                        memberBinding.operation.order.executeFrame ==
                            descriptor.order.executeFrame;
                    const auto& descendant = memberBinding.queueDescendant;
                    if (memberBinding.queueInitial.Valid() &&
                        ((sameOwner || childQueueOwner || companionQueueOwner)
                            ? !descendant.Empty() : !descendant.Valid())) {
                        group.failure = FrontierReceiptReason::Identity;
                        continue;
                    }
                    std::uint32_t selectedSideCount = 0;
                    if (memberBinding.queueInitial.Valid() &&
                        descendant.Valid() &&
                        memberBinding.operation.group == member.identity) {
                        for (std::uint32_t candidate = 0;
                             candidate < publishedCount; ++candidate) {
                            ImmediateLaneGroupRef sideGroup{};
                            SchedulePageGroupView sideView{};
                            if (!immediateLane->CapturePublishedGroupDescriptor(
                                    laneHandle, candidate, &sideGroup) ||
                                !(sideGroup.identity ==
                                    descendant.selectedSideMember.Expand()) ||
                                sideGroup.dueQuantum !=
                                    declaredGroup.dueQuantum ||
                                !pool->ResolveScheduleGroupSliceRt(
                                    sideGroup.identity, &sideView) ||
                                sideView.frontier == nullptr ||
                                sideView.lease == nullptr) continue;
                            const auto& side = *sideView.frontier;
                            selectedSideCount +=
                                side.role == FrontierGroupRole::EntryMember &&
                                side.entry == binding.entry &&
                                side.primary == descriptor.primary &&
                                side.operation.group == sideGroup.identity &&
                                side.variableSide == descendant.selectedSide &&
                                side.operation.owner.Valid() &&
                                side.operation.owner.invocation ==
                                    entryOwner.invocation &&
                                side.operation.owner.invocationEpoch ==
                                    entryOwner.invocationEpoch &&
                                side.operation.order.executeFrame ==
                                    descriptor.order.executeFrame &&
                                side.operation.transport ==
                                    descriptor.primary.transportEpoch &&
                                side.operation.world ==
                                    descriptor.worldGeneration &&
                                sideView.lease->Capture().state ==
                                    AudioSliceState::Ready;
                        }
                    }
                    const bool deepQueueOwner =
                        !sameOwner && !childQueueOwner && !companionQueueOwner &&
                        memberBinding.queueInitial.Valid() &&
                        descendant.Valid() && selectedSideCount == 1;
                    std::uint32_t frozenChildCount = 0;
                    if (childQueueOwner || deepQueueOwner || companionQueueOwner) {
                        for (std::uint32_t candidate = 0;
                             candidate < publishedCount; ++candidate) {
                            ImmediateLaneGroupRef nextGroup{};
                            SchedulePageGroupView nextView{};
                            if (!immediateLane->CapturePublishedGroupDescriptor(
                                    laneHandle, candidate, &nextGroup) ||
                                !pool->ResolveScheduleGroupSliceRt(
                                    nextGroup.identity, &nextView) ||
                                nextView.frontier == nullptr) continue;
                            const auto& next = *nextView.frontier;
                            if (!(next.role ==
                                    FrontierGroupRole::Coordinator &&
                                next.prerequisite == binding.entry &&
                                next.prerequisiteMember == member.identity &&
                                next.entry.owner == owner &&
                                nextGroup.dueQuantum >= declaredGroup.dueQuantum))
                                continue;
                            if (deepQueueOwner || companionQueueOwner) {
                                if (!next.queueDescendant.Empty() ||
                                    !(next.primary == nextGroup.identity))
                                    continue;
                                std::uint32_t conditionalCount = 0;
                                for (std::uint32_t conditionalIndex = 0;
                                     conditionalIndex < publishedCount;
                                     ++conditionalIndex) {
                                    ImmediateLaneGroupRef conditionalGroup{};
                                    SchedulePageGroupView conditionalView{};
                                    if (!immediateLane->CapturePublishedGroupDescriptor(
                                            laneHandle, conditionalIndex,
                                            &conditionalGroup) ||
                                        !pool->ResolveScheduleGroupSliceRt(
                                            conditionalGroup.identity,
                                            &conditionalView) ||
                                        conditionalView.frontier == nullptr)
                                        continue;
                                    const auto& conditional =
                                        *conditionalView.frontier;
                                    conditionalCount +=
                                        (!companionQueueOwner || pool->IsInitialSoundQueueCompanionC1(
                                            nextGroup.identity, conditionalGroup.identity, member.identity, entryOwner, owner)) &&
                                        conditional.role ==
                                            FrontierGroupRole::EntryMember &&
                                        conditional.entry == next.entry &&
                                        conditional.primary == nextGroup.identity &&
                                        conditional.operation.owner == owner &&
                                        conditional.queueDescendant.Empty() &&
                                        conditional.queueConditional.Valid() &&
                                        conditional.queueConditional.slot ==
                                            memberBinding.queueInitial.slot &&
                                        conditional.queueConditional.generation ==
                                            memberBinding.queueInitial.generation &&
                                        conditionalGroup.dueQuantum ==
                                            nextGroup.dueQuantum;
                                }
                                if (conditionalCount != 1) continue;
                            }
                            ++frozenChildCount;
                        }
                    }
                    if (matches != 1 || !(member.identity == declaredGroup.identity) ||
                        !(memberBinding.operation.group == member.identity) ||
                        !(memberBinding.primary == descriptor.primary) ||
                        (!sameOwner &&
                            !(childQueueOwner && frozenChildCount == 1) &&
                            !(deepQueueOwner && frozenChildCount == 1) &&
                            !(companionQueueOwner && frozenChildCount == 1) &&
                            !frozenVariableMember) ||
                        memberBinding.operation.transport != descriptor.primary.transportEpoch ||
                        memberBinding.operation.world != descriptor.worldGeneration ||
                        memberBinding.operation.order.executeFrame / frames != declaredGroup.dueQuantum ||
                        memberBinding.operation.order < descriptor.order ||
                        member.lease == nullptr ||
                        member.lease->Capture().state != AudioSliceState::Ready) {
                        group.failure = FrontierReceiptReason::Predicate;
                        continue;
                    }
                    const auto current = FindGroup(member.identity);
                    if (declaredGroup.dueQuantum == DueQuantum()) {
                        if (current == UINT32_MAX ||
                            !ProveModeMember(groups[current], &group))
                            group.failure = FrontierReceiptReason::Predicate;
                    } else if (declaredGroup.dueQuantum < DueQuantum() || current != UINT32_MAX) {
                        group.failure = FrontierReceiptReason::Identity;
                    }
                }
                if (primaryCount != 1)
                    group.failure = FrontierReceiptReason::Identity;
                for (std::uint32_t candidate = 0; candidate < groupCount; ++candidate) {
                    const auto& source = groups[candidate];
                    const auto& initial = *source.view.frontier;
                    if (initial.role != FrontierGroupRole::EntryMember ||
                        !initial.queueInitial.Valid() || !(initial.entry == binding.entry)) continue;
                    std::uint32_t successors = 0;
                    for (std::uint32_t published = 0; published < publishedCount; ++published) {
                        ImmediateLaneGroupRef declaredGroup{};
                        SchedulePageGroupView declaredView{};
                        if (!immediateLane->CapturePublishedGroupDescriptor(laneHandle, published, &declaredGroup) ||
                            !pool->ResolveScheduleGroupSliceRt(declaredGroup.identity, &declaredView) ||
                            declaredView.frontier == nullptr) {
                            group.failure = FrontierReceiptReason::Identity;
                            continue;
                        }
                        successors += sourceFor(*declaredView.frontier) == &source;
                    }
                    if (successors != 1) group.failure = FrontierReceiptReason::Identity;
                }
            } else {
                for (std::uint32_t memberIndex = 0; memberIndex < groupCount; ++memberIndex) {
                    auto& member = groups[memberIndex];
                    const bool childEntry = SameFrameEntryChild(*member.view.frontier, binding);
                    if (!childEntry && (member.view.frontier->role != FrontierGroupRole::EntryMember ||
                        !(member.view.frontier->entry == binding.entry))) continue;
                    ++memberCount;
                    std::uint32_t matches = 0;
                    for (std::uint32_t participant = 0; participant < participantCount; ++participant) {
                        const auto& declared = participants[participant];
                        if (declared.kind == DecisionParticipantKind::Subdecision &&
                            declared.slot == member.view.identity.decision.slot &&
                            declared.generation == member.view.identity.decision.generation) ++matches;
                    }
                    if (matches != 1 || (childEntry
                            ? group.pageEntryRoot == UINT32_MAX || member.pageEntryRoot != group.pageEntryRoot ||
                              PageEntryPrerequisiteStatus(memberIndex, true) != VariableReadCutStatus::Applied
                            : !ProveModeMember(member, &group))) {
                        group.failure = FrontierReceiptReason::Predicate;
                    }
                }
            }
        if (memberCount != descriptor.expectedMemberCount) group.failure = FrontierReceiptReason::MissingMember;
            for (std::uint32_t i = 0; i < eventCount; ++i) {
                auto& event = events[i];
                if (event.stop != nullptr || event.group != index) continue;
                ++count;
                if (event.source.frontier.transport != descriptor.primary.transportEpoch ||
                    event.source.frontier.world != descriptor.worldGeneration ||
                    event.order.executeFrame != descriptor.order.executeFrame)
                    group.failure = FrontierReceiptReason::Identity;
                const auto ordinal = event.source.frontier.entryEventOrdinal;
                if (event.disposition != kTimelineDispositionApplied || ordinal >= descriptor.expectedEntryEventCount)
                    group.failure = FrontierReceiptReason::Identity;
                for (std::uint32_t prior = 0; prior < i; ++prior) {
                    if (events[prior].stop == nullptr && events[prior].group == index &&
                        events[prior].source.frontier.entryEventOrdinal == ordinal)
                        group.failure = FrontierReceiptReason::DuplicateMember;
                }
                AuthoredStopOperationIdentity stop{};
                if (EffectiveFrame(event) >= CutoffFor(event, &stop)) {
                    group.failure = FrontierReceiptReason::AuthoredStop;
                    group.cutoff = stop;
                }
                if (event.controller) {
                    if (!event.source.frontier.group.Valid() || event.source.frontier.group == group.view.identity) {
                        ++controllerCount;
                        if (!(event.order == descriptor.order) ||
                            event.source.program.programGeneration != descriptor.programGeneration)
                            group.failure = FrontierReceiptReason::Identity;
                    } else if (FindGroup(event.source.frontier.group) == UINT32_MAX)
                        group.failure = FrontierReceiptReason::Identity;
                    continue;
                }
                if (!event.reserved || !voices.ProveTimelineReservation(event.reservation, &event.appendProof))
                    group.failure = FrontierReceiptReason::AppendCapacity;
                bool firstArm = true;
                bool starts = event.voice.Kind() == TimelineEventKind::Start;
                bool completesControl = false;
                std::uint32_t startCount = 0;
                for (std::uint32_t other = 0; other < eventCount; ++other) {
                    if (events[other].stop != nullptr || events[other].group != index ||
                        events[other].controller || !SameArm(event.source.armToken, events[other].source.armToken)) continue;
                    firstArm = firstArm && other >= i;
                    starts = starts || events[other].voice.Kind() == TimelineEventKind::Start;
                    completesControl = completesControl || events[other].completesControl;
                    startCount += events[other].voice.Kind() == TimelineEventKind::Start ? 1u : 0u;
                }
                event.completesControl = completesControl;
                if (startCount > 1) group.failure = FrontierReceiptReason::DuplicateMember;
                const auto memberIndex = event.source.frontier.group.Valid() ?
                    FindGroup(event.source.frontier.group) : index;
                const auto* actualBinding = memberIndex == UINT32_MAX ? nullptr : groups[memberIndex].view.frontier;
                if (firstArm && (actualBinding == nullptr || !arms.ProveBoundFrontierArm(event.source.armToken,
                    binding.entry, quantum + 1u, starts, &event.armProof, actualBinding)))
                    group.failure = FrontierReceiptReason::Binding;
                if (firstArm && starts && event.armProof.Valid() &&
                    !voices.ProveTimelineVariableInitializer(event.source.armToken.renderSlot,
                        event.source.armToken.renderGeneration, event.armProof, &event.initializerProof))
                    group.failure = FrontierReceiptReason::Dependency;
            }
            if (count != descriptor.expectedEntryEventCount) group.failure = FrontierReceiptReason::MissingMember;
            if (controllerCount != 1) group.failure = FrontierReceiptReason::MissingMember;
            if (!decisions->ValidateFrontierDecisionApply(binding.entry.coordinator, quantum + 1u,
                    &group.decisionProof)) {
                group.failure = FrontierReceiptReason::Predicate;
            }
        }
    }

    void FinishEntry(std::uint32_t index) noexcept {
        if (groups[index].pageEntryFinished || groups[index].savedPending) return;
        if (!laneMode) {
            const auto& binding = *groups[index].view.frontier;
            bool forest = binding.prerequisite.Valid() || binding.prerequisiteMember.Valid();
            for (std::uint32_t child = 0; !forest && child < groupCount; ++child)
                forest = SameFrameEntryChild(*groups[child].view.frontier, binding);
            if (forest) { FinishPageEntryForest(index); return; }
        }
        if (GroupVariableStatus(index) == VariableReadCutStatus::Waiting &&
            CanWaitGroup(index) && SavePending(index)) return;
        ProveEntry(index);
        auto& group = groups[index];
        const auto& binding = *group.view.frontier;
        if (group.audioWriter) {
            if (group.failure == FrontierReceiptReason::None) {
                AudioSliceOperation operation{&group, &ValidateEntry, nullptr, &ApplyEntry};
#if !defined(HARKEN_RT_QUALIFICATION)
                operation.afterClaim = &AfterSliceClaim;
#endif
                (void)ApplyAudioSliceWhole(*group.view.lease, &operation, 1);
                if (!group.applied) group.failure = FrontierReceiptReason::Cancelled;
            }
        }
        if (!group.applied) (void)group.view.lease->Invalidate(AudioSliceInvalidateReason::Cancel);
        if (group.audioWriter) {
            const bool finished = group.activation->FinishAudio(binding.entry,
                group.applied ? FrontierReceiptOutcome::Applied : FrontierReceiptOutcome::DefinitivelyNotApplied,
                group.applied ? FrontierReceiptReason::None : group.failure, quantum + 1u, UINT32_MAX, group.cutoff);
            assert(finished);
            (void)finished;
        }
        for (std::uint32_t i = 0; i < eventCount; ++i) {
            auto& event = events[i];
            if (event.stop != nullptr || event.group != index) continue;
            if (!group.applied) Reject(event, group.failure == FrontierReceiptReason::AuthoredStop ?
                kTimelineDispositionStopDominated : kTimelineDispositionArmFailed);
            else ReleaseProofs(event);
        }
        for (std::uint32_t i = 0; i < groupCount; ++i) {
            if (groups[i].view.frontier->role == FrontierGroupRole::EntryMember &&
                groups[i].view.frontier->entry == binding.entry) {
                groups[i].sideProof.Release();
                groups[i].conditionalProof.Release();
                groups[i].transitionProof.Release();
            }
        }
        for (std::uint32_t i = 0; i < completionCount; ++i) completionProofs[i].Release();
        completionCount = 0;
        deferredStartCount = 0;
    }

    static void ApplyFuture(void* opaque) noexcept {
        auto& group = *static_cast<Group*>(opaque);
        auto& self = *group.owner;
        if (group.view.frontier->queuePageReceiver != nullptr)
            group.view.frontier->queuePageReceiver->BeforeAudioWrite();
        if (group.view.frontier->sourceExit != nullptr && group.view.identity.sliceIndex == 0)
            self.voices.ApplySourceExit(*group.view.frontier->sourceExit);
        self.ApplyMode(group);
        for (std::uint32_t i = 0; i < self.eventCount; ++i) {
            auto& event = self.events[i];
            if (event.stop != nullptr || event.group != group.index) continue;
            self.voices.ApplyTimelineVariableInitializer(event.initializerProof);
            if (event.armProof.Valid()) {
                bool completes = !group.variablePrelude && event.completesControl;
                if (group.queueSlice == QueueInstanceTable::FrontierConditionalSlice::Activation &&
                    group.view.identity.sliceIndex == 1)
                    for (std::uint16_t member = 0; member < group.view.sourceControlCount; ++member)
                        completes = completes || SameArm(event.source.armToken, group.view.members[member]);
                self.arms.ApplyBoundFrontierArm(event.armProof, completes,
                    self.quantum * self.frames + event.voice.offset);
            }
            if (event.reserved) {
                AuthoredStopOperationIdentity stop{};
                const auto cutoff = self.CutoffFor(event, &stop);
                self.voices.ApplyProvenTimelineReservation(event.appendProof, cutoff, stop);
                self.FinishVariableSourceRead(event);
            }
        }
        for (std::uint32_t i = self.deferredStartCount; i < self.completionCount; ++i)
            self.arms.ApplyBoundFrontierArm(self.completionProofs[i], true);
        self.decisions->ApplyClaimedFrontierDecision(group.decisionProof);
        group.applied = true;
    }

    void FinishFuture(std::uint32_t index) noexcept {
        assert(completionCount == 0);
        assert(deferredStartCount == 0);
        auto& group = groups[index];
        const auto& binding = *group.view.frontier;
        auto* activation = decisions->ResolveFrontierActivation(binding.entry.coordinator);
        FrontierActivationReceipt receipt{};
        const auto read = activation == nullptr ? FrontierReceiptRead::Stale :
            activation->Read(binding.entry, quantum + 1u, &receipt);
        const auto sourceStatus = GroupVariableStatus(index);
        const bool failedEntry = read == FrontierReceiptRead::Stale ||
            (read == FrontierReceiptRead::Ready &&
                (receipt.outcome != FrontierReceiptOutcome::Applied ||
                 !(receipt.order < binding.operation.order)));
        if (!failedEntry && sourceStatus != VariableReadCutStatus::Failed &&
            (sourceStatus == VariableReadCutStatus::Waiting || read == FrontierReceiptRead::InFlight) &&
            CanWaitGroup(index) && SavePending(index)) return;
        // Borrow before any transition/arm proof; release after lease settlement
        // and every proof, so Accepted cannot overlap an Old reservation.
        const auto* pageReceiver = binding.queuePageReceiver;
        if (pageReceiver != nullptr && !pageReceiver->BeginAudio(binding)) {
            (void)group.view.lease->Invalidate(AudioSliceInvalidateReason::Cancel);
            for (std::uint32_t i = 0; i < eventCount; ++i)
                if (events[i].stop == nullptr && events[i].group == index)
                    Reject(events[i], kTimelineDispositionArmFailed);
            pageReceiver->EndAudio();
            return;
        }
        if (activation == nullptr || read != FrontierReceiptRead::Ready ||
            receipt.outcome != FrontierReceiptOutcome::Applied || !(receipt.order < binding.operation.order))
            group.failure = FrontierReceiptReason::Dependency;
        if (group.failure == FrontierReceiptReason::None && !ProveModeMember(group, nullptr))
            group.failure = FrontierReceiptReason::Predicate;
        std::uint32_t count = 0;
        for (std::uint32_t i = 0; i < eventCount; ++i) {
            auto& event = events[i];
            if (event.stop != nullptr || event.group != index) continue;
            ++count;
            if (event.disposition != kTimelineDispositionApplied ||
                !(event.source.frontier.entry == binding.entry) ||
                !(event.source.frontier.owner == binding.operation.owner) ||
                event.source.frontier.kind != binding.operation.kind ||
                event.source.frontier.world != binding.operation.world ||
                event.source.frontier.transport != binding.operation.transport ||
                event.order.executeFrame != binding.operation.order.executeFrame)
                group.failure = FrontierReceiptReason::Identity;
            AuthoredStopOperationIdentity stop{};
            if (EffectiveFrame(event) >= CutoffFor(event, &stop)) group.failure = FrontierReceiptReason::AuthoredStop;
            for (std::uint32_t prior = 0; prior < i; ++prior)
                if (events[prior].stop == nullptr && events[prior].group == index &&
                    events[prior].order == event.order) group.failure = FrontierReceiptReason::DuplicateMember;
            if (event.controller) continue;
            if (!event.reserved || !voices.ProveTimelineReservation(event.reservation, &event.appendProof))
                group.failure = FrontierReceiptReason::AppendCapacity;
            bool firstArm = true;
            std::uint32_t starts = 0;
            for (std::uint32_t other = 0; other < eventCount; ++other) {
                const auto& candidate = events[other];
                if (candidate.stop != nullptr || candidate.group != index || candidate.controller ||
                    !SameArm(candidate.source.armToken, event.source.armToken)) continue;
                firstArm = firstArm && other >= i;
                starts += candidate.voice.Kind() == TimelineEventKind::Start ? 1u : 0u;
            }
            if (starts > 1) group.failure = FrontierReceiptReason::DuplicateMember;
            if (firstArm && !arms.ProveGroupedFrontierOperation(event.source.armToken, binding,
                    *group.view.lease, *pool, quantum + 1u, starts == 1, &event.armProof))
                group.failure = FrontierReceiptReason::Binding;
            if (firstArm && starts == 1 && event.armProof.Valid() &&
                !voices.ProveTimelineVariableInitializer(event.source.armToken.renderSlot,
                    event.source.armToken.renderGeneration, event.armProof, &event.initializerProof))
                group.failure = FrontierReceiptReason::Dependency;
        }
        for (std::uint32_t i = 0; i < eventCount; ++i)
            if (events[i].stop == nullptr && events[i].group == index &&
                events[i].source.frontier.operationEventCount != count)
                group.failure = FrontierReceiptReason::MissingMember;
        if (group.variableCompletion && group.failure == FrontierReceiptReason::None) {
            // Prelude-only source controls still complete with the second exact group slice.
            for (std::uint32_t member = 0; member < group.view.sourceControlCount; ++member) {
                const auto token = group.view.members[member];
                bool hasEvent = false;
                for (std::uint32_t event = 0; event < eventCount; ++event)
                    hasEvent = hasEvent || (events[event].stop == nullptr && events[event].group == index &&
                        !events[event].controller && SameArm(events[event].source.armToken, token));
                if (hasEvent) continue;
                if (completionCount == completionCapacity || !arms.ProveGroupedFrontierOperation(token, binding,
                        *group.view.lease, *pool, quantum + 1u, false, &completionProofs[completionCount])) {
                    group.failure = FrontierReceiptReason::Binding;
                    break;
                }
                ++completionCount;
            }
        }
        if (group.failure == FrontierReceiptReason::None) {
            AudioSliceOperation operation{&group, &ValidateEntry, nullptr, &ApplyFuture};
#if !defined(HARKEN_RT_QUALIFICATION)
            operation.afterClaim = &AfterSliceClaim;
#endif
            const auto applied = ApplyAudioSliceWhole(*group.view.lease, &operation, 1);
            (void)applied;
#if !defined(HARKEN_RT_QUALIFICATION)
            if (QueueFutureProbe(group) && group.applied &&
                (applied == AudioSliceApplyStatus::Applied ||
                 applied == AudioSliceApplyStatus::AppliedWithDeferredInvalidation) &&
                queueFutureAppliedHook != nullptr)
                queueFutureAppliedHook(queueFutureHookContext, group.view.identity.sliceIndex);
#endif
        }
        if (!group.applied) (void)group.view.lease->Invalidate(AudioSliceInvalidateReason::Cancel);
        for (std::uint32_t i = 0; i < eventCount; ++i) {
            auto& event = events[i];
            if (event.stop != nullptr || event.group != index) continue;
            if (!group.applied) Reject(event, group.failure == FrontierReceiptReason::AuthoredStop ?
                kTimelineDispositionStopDominated : kTimelineDispositionArmFailed);
            else ReleaseProofs(event);
        }
        group.sideProof.Release();
        group.conditionalProof.Release();
        group.transitionProof.Release();
        for (std::uint32_t i = 0; i < completionCount; ++i) completionProofs[i].Release();
        completionCount = 0;
        deferredStartCount = 0;
        if (pageReceiver != nullptr) pageReceiver->EndAudio();
    }

    void FinishUngrouped(std::uint32_t representative) noexcept {
        auto& first = events[representative];
        auto* activation = decisions->ResolveFrontierActivation(first.source.frontier.entry.coordinator);
        FrontierActivationReceipt receipt{};
        const auto read = activation == nullptr ? FrontierReceiptRead::Stale :
            activation->Read(first.source.frontier.entry, quantum + 1u, &receipt);
        bool valid = read == FrontierReceiptRead::Ready && receipt.outcome == FrontierReceiptOutcome::Applied;
        bool waiting = read == FrontierReceiptRead::InFlight;
        bool failedSource = read == FrontierReceiptRead::Stale ||
            (read == FrontierReceiptRead::Ready && receipt.outcome != FrontierReceiptOutcome::Applied);
        std::uint32_t count = 0;
        bool starts = false;
        bool duplicateStart = false;
        bool dominated = false;
        bool completesControl = false;
        for (std::uint32_t i = 0; i < eventCount; ++i) {
            auto& event = events[i];
            if (event.stop != nullptr || event.group != UINT32_MAX || event.representative != representative) continue;
            ++count;
            valid = valid && event.source.frontier.operationEventCount == first.source.frontier.operationEventCount;
            for (std::uint32_t prior = 0; prior < i; ++prior) {
                const auto& other = events[prior];
                if (other.stop == nullptr && other.group == UINT32_MAX &&
                    other.representative == representative &&
                    (other.source.rowSequence == event.source.rowSequence ||
                     (other.voice.Kind() == event.voice.Kind() &&
                      event.voice.Kind() != TimelineEventKind::Envelope))) valid = false;
            }
            valid = valid && event.disposition == kTimelineDispositionApplied && event.reserved;
            duplicateStart = duplicateStart || (starts && event.voice.Kind() == TimelineEventKind::Start);
            starts = starts || event.voice.Kind() == TimelineEventKind::Start;
            const auto status = event.controller || event.voice.Kind() != TimelineEventKind::Start
                ? VariableReadCutStatus::Applied : StartSourcesStatus(event.source);
            failedSource = failedSource || status == VariableReadCutStatus::Failed;
            waiting = waiting || status == VariableReadCutStatus::Waiting || EarlierPending(event);
            valid = status == VariableReadCutStatus::Applied && valid;
            completesControl = completesControl || event.completesControl;
            AuthoredStopOperationIdentity stop{};
            dominated = dominated || (event.resumed || waiting ?
                std::max(event.order.executeFrame, quantum * frames) : event.order.executeFrame) >= CutoffFor(event, &stop);
            if (valid && !voices.ProveTimelineReservation(event.reservation, &event.appendProof)) valid = false;
        }
        if (!failedSource && waiting && !dominated &&
            UngroupedVariableStatus(representative) == VariableReadCutStatus::Waiting &&
            count == first.source.frontier.operationEventCount &&
            SavePending(UINT32_MAX, representative)) return;
        valid = valid && !dominated && !duplicateStart && count == first.source.frontier.operationEventCount &&
            receipt.order < first.operation.order;
        TimelineArmTable::AudioOperationClaim claim;
        if (valid) valid = arms.BeginFrontierOperation(first.source.armToken, first.operation,
            starts ? TimelineArmOperationKind::Start : completesControl ? TimelineArmOperationKind::TransientControl
                : TimelineArmOperationKind::Control,
            quantum + 1u, &claim, &first.source.frontier, pool) == TimelineArmOperationDisposition::Claimed;
        if (valid && starts) valid = voices.ProveTimelineVariableInitializer(first.source.armToken.renderSlot,
            first.source.armToken.renderGeneration, claim, &first.initializerProof);
        if (!valid) arms.CancelFrontierOperation(claim);
        if (valid) voices.ApplyTimelineVariableInitializer(first.initializerProof);
        if (valid) arms.ApplyFrontierOperation(claim);
        for (std::uint32_t i = 0; i < eventCount; ++i) {
            auto& event = events[i];
            if (event.stop != nullptr || event.group != UINT32_MAX || event.representative != representative) continue;
            if (!valid) Reject(event, dominated ? kTimelineDispositionStopDominated : kTimelineDispositionArmFailed);
            else {
                AuthoredStopOperationIdentity stop{};
                const auto cutoff = CutoffFor(event, &stop);
                voices.ApplyProvenTimelineReservation(event.appendProof, cutoff, stop);
                FinishVariableSourceRead(event);
            }
        }
        if (valid) arms.FinishFrontierOperation(claim, completesControl);
    }
};

FrontierTimelineFinalizer::FrontierTimelineFinalizer(VoicePool& voices, TimelineArmTable& arms)
    : impl_(std::make_unique<Impl>(voices, arms)) {}
FrontierTimelineFinalizer::~FrontierTimelineFinalizer() = default;

#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
std::uint32_t FrontierTimelineFinalizer::EventCapacityForTest() const noexcept {
    return impl_->eventCapacity;
}

std::uint32_t FrontierTimelineFinalizer::GroupCapacityForTest() const noexcept {
    return impl_->groupCapacity;
}
#endif

#if !defined(HARKEN_RT_QUALIFICATION)
void FrontierTimelineFinalizer::SetPendingEventCommitPageLimitForTest(std::size_t pages) noexcept {
    impl_->pendingEvents.SetCommitPageLimitForTests(pages);
    impl_->pendingGroups.SetCommitPageLimitForTests(pages);
    impl_->events.SetCommitPageLimitForTests(pages);
    impl_->order.SetCommitPageLimitForTests(pages);
}

std::uint64_t FrontierTimelineFinalizer::PendingEventStorageBytesForTest() const noexcept {
    return impl_->pendingEvents.RequestedBytes();
}

#endif

#if !defined(HARKEN_RT_QUALIFICATION)
void FrontierTimelineFinalizer::SetVariableControlSliceClaimHookForTest(void (*hook)(void*), void* context) noexcept {
    impl_->variableSliceClaimHook = hook;
    impl_->variableSliceClaimContext = context;
}

void FrontierTimelineFinalizer::SetQueueFutureSliceHooksForTest(
    void (*validated)(void*), void (*claimed)(void*),
    void (*applied)(void*, std::uint16_t), void* context, bool beforeBucketClaim) noexcept {
    impl_->queueFutureValidatedHook = validated;
    impl_->queueFutureClaimedHook = claimed;
    impl_->queueFutureAppliedHook = applied;
    impl_->queueFutureHookContext = context;
    impl_->queueFutureBeforeBucketClaim = beforeBucketClaim;
}

void FrontierTimelineFinalizer::SetQueueLaneProbeGroupForTest(ScheduleGroupSliceIdentity group) noexcept {
    impl_->queueLaneProbeGroup = group;
}

#endif

bool FrontierTimelineFinalizer::Attach(DecisionTable& decisions,
    const ScheduledTransactionPool& pool, bool laneOnly) {
    const auto eventCapacity = static_cast<std::uint64_t>(pool.MaxEventsPerQuantum()) *
        (laneOnly ? 1u : 2u);
    const auto groupCapacity = static_cast<std::uint64_t>(pool.MaxScheduleGroupHeadersPerPage()) *
        (laneOnly ? 1u : 2u);
    if (!decisions.Valid() || !pool.Valid() || eventCapacity == 0 || groupCapacity == 0 ||
        eventCapacity + groupCapacity > UINT32_MAX || eventCapacity > SIZE_MAX / sizeof(Impl::Event) ||
        groupCapacity > SIZE_MAX / sizeof(Impl::Group) ||
        eventCapacity + groupCapacity > SIZE_MAX / sizeof(Impl::OrderRef)) return false;
    auto& self = *impl_;
    GrowingRowStorage<Impl::PendingEvent> pendingEvents;
    GrowingRowStorage<Impl::PendingGroup> pendingGroups;
    StableRowStorage<Impl::Event> events;
    StableRowStorage<Impl::StagedLaneStart> stagedLaneStarts;
    StableRowStorage<Impl::OrderRef> order;
    const auto demand = pool.CapturePendingEventStorageDemand();
    const auto preparedEvents = static_cast<std::uint32_t>(laneOnly ? 0u :
        std::min<std::uint64_t>(eventCapacity, demand.nativeEvents));
    if ((!laneOnly && (demand.nativeEvents > UINT32_MAX || demand.nativeGroups > UINT32_MAX ||
            !pendingEvents.ConstructThrough(static_cast<std::uint32_t>(demand.nativeEvents)) ||
            !pendingGroups.ConstructThrough(static_cast<std::uint32_t>(demand.nativeGroups)))) ||
        !events.Reserve(static_cast<std::uint32_t>(eventCapacity)) ||
        !events.ConstructThrough(preparedEvents) ||
        !stagedLaneStarts.Reserve(laneOnly ? static_cast<std::uint32_t>(eventCapacity) : 0u) ||
        !order.Reserve(static_cast<std::uint32_t>((laneOnly ? 0u : eventCapacity) + groupCapacity)) ||
        !order.ConstructThrough((laneOnly ? 0u : preparedEvents) + static_cast<std::uint32_t>(groupCapacity)))
        return false;
    StableRowStorage<Impl::Group> groups;
    const auto preparedGroups = static_cast<std::uint32_t>(laneOnly ? 0u :
        std::min(groupCapacity, demand.nativeGroups));
    if (!groups.Reserve(static_cast<std::uint32_t>(groupCapacity)) ||
        !groups.ConstructThrough(preparedGroups)) return false;
    StableRowStorage<ImmediateLaneFrontierClaim> laneClaims;
    if (laneOnly && !laneClaims.Reserve(static_cast<std::uint32_t>(groupCapacity))) return false;
    const auto participantCapacity = decisions.MaxParticipantsPerDecision();
    auto participants = std::make_unique<DecisionParticipantRef[]>(participantCapacity);
    const auto completionCapacity = pool.MaxArmsPerGroup();
    auto completionProofs = std::make_unique<TimelineArmTable::BoundAudioProof[]>(completionCapacity);

    self.pendingEventRegistration.Detach();
    self.laneEventRegistration.Detach();
    self.pendingEvents.Swap(pendingEvents);
    self.events.Swap(events);
    self.stagedLaneStarts.Swap(stagedLaneStarts);
    self.groups.Swap(groups);
    self.order.Swap(order);
    self.laneClaims.Swap(laneClaims);
    self.pendingGroups.Swap(pendingGroups);
    self.pendingEventCount = self.pendingGroupCount = 0;
    self.eventCount = self.groupCount = 0;
    self.hasStreamStart = false;
    self.nextPendingWork = 1;
    self.participantCapacity = participantCapacity;
    self.participants = std::move(participants);
    self.completionCapacity = completionCapacity;
    self.completionProofs = std::move(completionProofs);
    self.eventCapacity = static_cast<std::uint32_t>(eventCapacity);
    self.groupCapacity = static_cast<std::uint32_t>(groupCapacity);
    self.laneOnly = laneOnly;
    self.decisions = &decisions;
    self.pool = &pool;
    self.capturedPendingEvents = {0, demand.retiredEvents, 0, demand.retiredGroups};
    self.pendingEventSnapshot.BeginWrite() = self.capturedPendingEvents;
    self.pendingEventSnapshot.EndWrite();
    if (!laneOnly)
        pool.AttachPendingEventStorage(self.pendingEventRegistration, &self, Impl::PreparePendingEvents);
    return true;
}

bool FrontierTimelineFinalizer::AttachLaneEventStorage(const ImmediateActionLane& lane) noexcept {
    auto& self = *impl_;
    if (!self.laneOnly || !lane.Valid() ||
        !Impl::PrepareLaneEvents(&self, lane.EventStorageHighWater()) ||
        !Impl::PrepareLaneGroups(&self, lane.HasGroupStorage() ? 1u : 0u)) return false;
    lane.AttachEventStorage(self.laneEventRegistration, &self, Impl::PrepareLaneEvents,
        nullptr, Impl::PrepareLaneGroups);
    return true;
}

void FrontierTimelineFinalizer::AttachVariableControls(VariableControlInstanceTable& instances) noexcept {
    impl_->variableControls = &instances;
}

void FrontierTimelineFinalizer::AttachQueues(QueueInstanceTable& queues) noexcept {
    impl_->queues = &queues;
}

void FrontierTimelineFinalizer::AttachQueueCompletion(const OccurrenceStatePool& occurrences,
    const CompositeCompletionOwnerPool* composites) noexcept {
    impl_->occurrences = &occurrences;
    impl_->composites = composites;
}

void FrontierTimelineFinalizer::AttachArmGroups(const ArmGroupTable& groups) noexcept {
    impl_->armGroups = &groups;
}

void FrontierTimelineFinalizer::AttachTransitions(TransitionInstancePool& transitions) noexcept {
    impl_->transitions = &transitions;
}

void FrontierTimelineFinalizer::Begin(std::uint64_t quantum, std::uint32_t frames) noexcept {
    auto& self = *impl_;
    for (std::uint32_t i = 0; i < self.eventCount; ++i) {
        std::destroy_at(&self.events[i]);
        std::construct_at(&self.events[i]);
    }
    for (std::uint32_t i = 0; i < self.groupCount; ++i) {
        std::destroy_at(&self.groups[i]);
        std::construct_at(&self.groups[i]);
    }
    self.eventCount = self.groupCount = 0;
    self.hasStreamStart = false;
    self.stagedLaneStartCount = 0;
    self.quantum = quantum;
    self.frames = frames;
    self.laneMode = false;
    self.laneSourceResumed = false;
    self.immediateLaneBucket = nullptr;
    if (!self.laneOnly && self.pool != nullptr) self.RestorePending();
}

void FrontierTimelineFinalizer::BeginLane(std::uint64_t quantum, std::uint32_t frames,
    const ImmediateActionLane& lane, const ImmediateLaneBucket* bucket, std::uint32_t slot) noexcept {
    Begin(quantum, frames);
    if (!impl_->laneOnly || !impl_->laneEventRegistration.IsFor(&lane)) {
        impl_->frames = 0;
        impl_->immediateLane = nullptr;
        return;
    }
    impl_->immediateLane = &lane;
    impl_->immediateLaneBucket = bucket;
    impl_->immediateLaneSlot = slot;
    impl_->immediateLaneGeneration = bucket == nullptr ? 0u : bucket->attemptGeneration;
    std::uint64_t captured = 0;
    if (lane.CapturedSourceWaitQuantum(slot, bucket, &captured) && captured == quantum && bucket->quantum <= quantum) {
        impl_->laneSourceResumed = true;
        impl_->laneOriginalQuantum = bucket->quantum;
    }
}

VariableReadCutStatus FrontierTimelineFinalizer::VariableSourcesStatus(
    FrontierEntryReceiptRef* waitingEntries, std::uint32_t capacity,
    std::uint32_t* waitingEntryCount) noexcept {
    auto& self = *impl_;
    if (waitingEntryCount != nullptr) *waitingEntryCount = 0;
    const auto record = [&](const FrontierEntryReceiptRef& entry) noexcept {
        if (waitingEntryCount == nullptr) return true;
        if (waitingEntries == nullptr || !entry.Valid()) return false;
        for (std::uint32_t index = 0; index < *waitingEntryCount; ++index)
            if (waitingEntries[index] == entry) return true;
        if (*waitingEntryCount == capacity) return false;
        waitingEntries[(*waitingEntryCount)++] = entry;
        return true;
    };
    bool waiting = false;
    for (std::uint32_t index = 0; index < self.groupCount; ++index) {
        auto& current = self.groups[index];
        current.completionPreflightReady = false;
        const auto& binding = *current.view.frontier;
        if (self.SourceWaitApplies(binding) &&
            (binding.role == FrontierGroupRole::Future || binding.role == FrontierGroupRole::EntryMember) &&
            (binding.queueConditional.Valid() || binding.canonicalInitialCompletion) &&
            self.SameBucketInitialFor(binding) == nullptr) {
            if (self.queues == nullptr || self.occurrences == nullptr || self.frames == 0 ||
                self.quantum >= UINT64_MAX / self.frames) return VariableReadCutStatus::Failed;
            const auto& group = self.groups[index].view;
            const bool prelude = binding.transition.Valid() && group.identity.sliceIndex == 0u &&
                ((group.sourceControlCount != 0u && group.sourceControlCount < group.memberCount) ||
                 binding.sourceExit != nullptr);
            const bool targetLock = binding.transition.Valid() && group.identity.sliceIndex == 1u &&
                group.sourceControlCount == 0u && group.memberCount == 1u && binding.sourceExit == nullptr;
            QueueConditionalProof proof{};
            const auto status = prelude || targetLock ? QueueConditionalProofStatus::ReadyToActivate :
                self.queues->PreflightFrontierSourceWait(binding, *group.lease,
                *self.pool, self.SourceWaitContext(), *self.occurrences, self.composites,
                self.quantum * self.frames, self.quantum * self.frames + self.frames, self.quantum, &proof);
            if (status == QueueConditionalProofStatus::Waiting) {
                if (!record(binding.entry)) return VariableReadCutStatus::Failed;
                waiting = true;
            }
            else if (status != QueueConditionalProofStatus::ReadyToActivate &&
                status != QueueConditionalProofStatus::ReadyToActivateRetiredSource)
                return VariableReadCutStatus::Failed;
            else if (!prelude && !targetLock) {
                current.completionPreflightReady = true;
                current.completionPreflightMode = proof.completionMode;
                current.completionPreflightOffset = proof.completion.activationOffset;
            }
        }
        if (binding.role != FrontierGroupRole::Coordinator) continue;
        const auto* activation = self.decisions->ResolveFrontierActivation(binding.entry.coordinator);
        if (activation == nullptr || !(activation->Descriptor().entry == binding.entry)) return VariableReadCutStatus::Failed;
        const auto status = self.voices.TimelineEntryVariableSourcesStatus(activation->Descriptor());
        if (status == VariableReadCutStatus::Failed) return status;
        if (status == VariableReadCutStatus::Waiting && !record(binding.entry))
            return VariableReadCutStatus::Failed;
        waiting = waiting || status == VariableReadCutStatus::Waiting;
    }
    for (std::uint32_t index = 0; index < self.eventCount; ++index) {
        const auto& event = self.events[index];
        if (event.controller || event.stop != nullptr || event.voice.Kind() != TimelineEventKind::Start) continue;
        const auto status = self.StartSourcesStatus(event.source);
        if (status == VariableReadCutStatus::Failed) return status;
        if (status == VariableReadCutStatus::Waiting && event.source.frontier.entry.Valid() &&
            !record(event.source.frontier.entry)) return VariableReadCutStatus::Failed;
        waiting = waiting || status == VariableReadCutStatus::Waiting;
    }
    return waiting ? VariableReadCutStatus::Waiting : VariableReadCutStatus::Applied;
}

VariableReadCutStatus FrontierTimelineFinalizer::StartSourcesStatus(const ConsumedEvent& event) const noexcept {
    return impl_->StartSourcesStatus(event);
}

bool FrontierTimelineFinalizer::LaneEventOffset(const ConsumedEvent& event, std::uint16_t* outOffset) const noexcept {
    return impl_->LaneEventOffset(event, outOffset);
}

VariableReadCutStatus FrontierTimelineFinalizer::LaneEventTimingStatus(const ConsumedEvent& event) const noexcept {
    const auto& self = *impl_;
    if (!self.laneSourceResumed || !event.frontier.Present()) return VariableReadCutStatus::Applied;
    if (self.decisions == nullptr || self.pool == nullptr || !event.frontier.Valid() || self.frames == 0 ||
        self.quantum >= UINT64_MAX / self.frames) return VariableReadCutStatus::Failed;
    SchedulePageGroupView group{};
    if (event.frontier.group.Valid() &&
        (!self.pool->ResolveScheduleGroupSliceRt(event.frontier.group, &group) || group.frontier == nullptr ||
         !(group.frontier->entry == event.frontier.entry))) return VariableReadCutStatus::Failed;
    const bool retained = self.immediateLane->CapturedEntrySourceWait(self.immediateLaneSlot,
        self.immediateLaneBucket, event.frontier.entry);
    if (!retained && group.frontier != nullptr && group.frontier->role == FrontierGroupRole::Coordinator) {
        for (std::uint32_t index = 0; index < self.groupCount; ++index) {
            const auto& member = *self.groups[index].view.frontier;
            if (member.role == FrontierGroupRole::EntryMember && member.queueConditional.Valid() &&
                member.entry == group.frontier->entry && member.primary == group.identity &&
                self.SourceWaitApplies(member)) return VariableReadCutStatus::Applied;
        }
    }
    const bool inherited = group.frontier != nullptr && group.frontier->queueConditional.Valid() &&
        self.SourceWaitApplies(*group.frontier);
    if (group.frontier != nullptr && group.frontier->role == FrontierGroupRole::Future &&
        self.SourceWaitApplies(*group.frontier))
        return VariableReadCutStatus::Applied;
    if (!retained && !inherited) return self.quantum == self.laneOriginalQuantum
        ? VariableReadCutStatus::Applied : VariableReadCutStatus::Failed;
    const auto* activation = self.decisions->ResolveFrontierActivation(event.frontier.entry.coordinator);
    FrontierActivationReceipt receipt{};
    if (activation == nullptr || !(activation->Descriptor().entry == event.frontier.entry))
        return VariableReadCutStatus::Failed;
    const auto read = activation->Read(event.frontier.entry, self.quantum + 1u, &receipt);
    if (read == FrontierReceiptRead::InFlight) {
        const auto primary = self.FindGroup(activation->Descriptor().primary);
        return primary != UINT32_MAX && self.groups[primary].view.frontier->role == FrontierGroupRole::Coordinator
            ? VariableReadCutStatus::Applied : VariableReadCutStatus::Waiting;
    }
    if (read != FrontierReceiptRead::Ready || receipt.outcome != FrontierReceiptOutcome::Applied ||
        receipt.audioSequence == 0 || receipt.audioSequence <= receipt.order.executeFrame / self.frames)
        return VariableReadCutStatus::Failed;
    const auto delay = receipt.audioSequence - 1u - receipt.order.executeFrame / self.frames;
    if (delay > UINT64_MAX / self.frames || event.executeFrame > UINT64_MAX - delay * self.frames)
        return VariableReadCutStatus::Failed;
    const auto effective = event.executeFrame + delay * self.frames;
    const auto handle = static_cast<std::uint64_t>(event.armToken.renderSlot) |
        (static_cast<std::uint64_t>(event.armToken.renderGeneration) << 32);
    const auto* voice = self.voices.Resolve(handle);
    if (voice == nullptr || effective >= voice->authoredRootStopFrame) return VariableReadCutStatus::Failed;
    if (effective >= (self.quantum + 1u) * self.frames) return VariableReadCutStatus::Waiting;
    return effective >= self.quantum * self.frames ? VariableReadCutStatus::Applied : VariableReadCutStatus::Failed;
}

bool FrontierTimelineFinalizer::CollectGroup(const SchedulePageGroupView& group) noexcept {
    auto& self = *impl_;
    if (self.pool == nullptr || group.frontier == nullptr || !group.frontier->Valid() ||
        !(group.frontier->operation.group == group.identity) || group.lease == nullptr) return false;
    if (self.FindGroup(group.identity) != UINT32_MAX) return true;
    if (self.groupCount >= self.groups.ConstructedCount()) return false;
    if (!self.pool->NoteScheduleGroupReadRt(group.identity, self.quantum + 1u)) return false;
    auto& target = self.groups[self.groupCount];
    target.view = group;
    target.owner = &self;
    target.index = self.groupCount++;
    return true;
}

bool FrontierTimelineFinalizer::PendingBindingValid(const ConsumedEvent& event,
    const TimelineEventPayload& payload) const noexcept {
    const auto& self = *impl_;
    if (self.laneMode || self.decisions == nullptr || self.pool == nullptr || self.armGroups == nullptr ||
        self.frames == 0 || !event.frozenTxnValid || !event.frontier.Valid() ||
        (event.frontier.kind != FrontierOperationKind::Entry && event.frontier.kind != FrontierOperationKind::Dependent) ||
        event.executeFrame / self.frames != self.quantum ||
        event.program.program == nullptr || event.program.program->role != TimelineProgramRole::Voice ||
        event.program.program->generation != event.program.programGeneration ||
        event.program.program->payloads == nullptr || event.payload >= event.program.program->payloadCount ||
        &event.program.program->payloads[event.payload] != &payload ||
        payload.kind != TimelineEventKind::Start) return false;
    const auto* arm = self.arms.Resolve(event.armToken);
    SchedulePageGroupView member{};
    if (arm == nullptr || arm->frontierAdmission == nullptr ||
        !self.pool->ResolveScheduleGroupSliceRt(arm->frontierAdmission->operation.group, &member) ||
        member.frontier != arm->frontierAdmission) return false;
    const auto& binding = *member.frontier;
    const auto* activation = self.decisions->ResolveFrontierActivation(binding.entry.coordinator);
    DecisionCommittedSnapshot decision{};
    ArmGroupMemberSnapshot actual{};
    if (binding.role != FrontierGroupRole::EntryMember ||
        (static_cast<unsigned>(binding.variableSide.Valid()) + static_cast<unsigned>(binding.queueSignal.Valid()) +
            static_cast<unsigned>(binding.queueInitial.Valid()) != 1u) ||
        binding.queueConditional.Valid() || binding.transition.Valid() ||
        binding.operation.kind != FrontierOperationKind::Entry ||
        !(binding.entry == event.frontier.entry) || !(binding.operation.owner == event.frontier.owner) ||
        binding.operation.transport != event.frontier.transport || binding.operation.world != event.frontier.world ||
        activation == nullptr || activation->State() != FrontierReceiptState::Pending ||
        (!activation->Descriptor().initialVariables.Valid() && !self.InitialMediaWaitAllowed(event)) ||
        !(activation->Descriptor().entry == binding.entry) ||
        !(activation->Descriptor().primary == binding.primary) ||
        activation->Descriptor().order.executeFrame != binding.operation.order.executeFrame ||
        activation->Descriptor().worldGeneration != binding.operation.world ||
        binding.operation.transport != self.pool->Epoch() ||
        self.voices.TimelineEntryVariableSourcesStatus(activation->Descriptor()) == VariableReadCutStatus::Failed ||
        member.lease == nullptr || member.lease->Capture().state != AudioSliceState::Ready ||
        arm->state.load(std::memory_order_acquire) != ArmState::PendingApply ||
        arm->frontierAdmission != member.frontier || arm->frontierAdmissionLease != member.lease ||
        arm->startFrame != event.executeFrame || arm->programGeneration != event.program.programGeneration ||
        !(arm->target == payload.target) || arm->memberIndex >= member.memberCount ||
        !SameArm(member.members[arm->memberIndex], event.armToken) ||
        !self.decisions->CaptureCommitted(member.identity.decision, &decision) ||
        decision.audioState != AudioGroupState::Pending || decision.consumedSlices != 0 ||
        decision.world != binding.operation.world || decision.transport != binding.operation.transport ||
        arm->parentGroup.decision.slot != member.identity.decision.slot ||
        arm->parentGroup.decision.generation != member.identity.decision.generation ||
        !self.armGroups->CaptureMember(decision.armGroup, arm->memberIndex, &actual) ||
        !SameArm(actual.token, event.armToken) || actual.acked || actual.tombstoned) return false;
    const auto& descriptor = activation->Descriptor();
    if (event.frontier.kind == FrontierOperationKind::Entry) {
        if (!(event.frontier.group == member.identity) || event.executeFrame != descriptor.order.executeFrame)
            return false;
    } else {
        if (event.frontier.group.Valid() || event.executeFrame <= descriptor.order.executeFrame ||
            event.frontier.operationOrdinal != member.identity.sliceIndex || event.frontier.operationEventCount != 1u)
            return false;
    }
    if (descriptor.order.executeFrame / self.frames == self.quantum) {
        const auto primary = self.FindGroup(descriptor.primary);
        if (primary == UINT32_MAX || self.groups[primary].view.frontier->role != FrontierGroupRole::Coordinator ||
            !(self.groups[primary].view.frontier->entry == binding.entry) ||
            self.groups[primary].view.lease != member.lease) return false;
    } else if (activation->SourceWaitSequence(binding.entry, self.quantum + 1u) == 0) return false;
    return self.voices.PendingTimelineVariableReadMatchesArm(event.armToken) ||
        (self.InitialMediaWaitAllowed(event) && self.voices.PendingTimelineSourceMatchesArm(event.armToken));
}

bool FrontierTimelineFinalizer::CollectEvent(const ConsumedEvent& source,
    const TimelineEventPayload* payload, std::uint8_t disposition) noexcept {
    auto& self = *impl_;
    if (self.eventCount == self.events.ConstructedCount()) return false;
    const ImmediateLaneEvent* laneSource = nullptr;
    if (self.immediateLaneBucket != nullptr) {
        const auto* original = self.immediateLane->Events(self.immediateLaneSlot, self.immediateLaneBucket);
        if (original == nullptr || self.immediateLaneBucket->eventCount > self.eventCapacity) return false;
        for (std::uint32_t index = 0; index < self.immediateLaneBucket->eventCount; ++index)
            if (&original[index].event == &source) laneSource = &original[index];
        if (laneSource == nullptr) return false;
    }
    auto& event = self.events[self.eventCount++];
    event.laneSource = laneSource;
    event.source = source;
    event.order = OrderOf(source);
    event.disposition = disposition;
    if (payload == nullptr || !source.frontier.Valid() || self.frames == 0 ||
        self.DueQuantum() > UINT64_MAX / self.frames || source.executeFrame < self.DueQuantum() * self.frames ||
        source.executeFrame - self.DueQuantum() * self.frames >= self.frames ||
        source.executeFrame - self.DueQuantum() * self.frames > UINT16_MAX) {
        event.disposition = kTimelineDispositionProtocolViolation;
        return true;
    }
    event.resumed = self.laneSourceResumed;
    self.DecodeVoiceEvent(event, *payload,
        static_cast<std::uint16_t>(source.executeFrame - self.DueQuantum() * self.frames));
    if (laneSource != nullptr && !self.LaneEventOffset(source, &event.voice.offset))
        event.disposition = kTimelineDispositionProtocolViolation;
    return true;
}

bool FrontierTimelineFinalizer::CollectLaneStagedStart(const ImmediateLaneEvent& source,
    const TimelineArmTable::LaneAudioProof& arm, const VoiceTimelineReservationProof& reservation,
    const VariableTimelineInitializerProof& initializer) noexcept {
    auto& self = *impl_;
    if (!self.laneOnly || self.immediateLane == nullptr || self.immediateLaneBucket == nullptr ||
        self.stagedLaneStartCount == self.stagedLaneStarts.ConstructedCount() ||
        !arm.Valid() || !reservation.Valid()) return false;
    const auto* captured = self.immediateLane->Events(self.immediateLaneSlot, self.immediateLaneBucket);
    if (captured == nullptr || self.immediateLaneBucket->eventCount > self.eventCapacity) return false;
    bool found = false;
    for (std::uint32_t index = 0; index < self.immediateLaneBucket->eventCount; ++index)
        found = found || &captured[index] == &source;
    if (!found) return false;
    for (std::uint32_t index = 0; index < self.stagedLaneStartCount; ++index)
        if (self.stagedLaneStarts[index].source == &source) return false;
    for (std::uint32_t index = 0; index < self.eventCount; ++index)
        if (self.events[index].laneSource == &source) return false;
    self.stagedLaneStarts[self.stagedLaneStartCount++] = {&source, &arm, &reservation, &initializer};
    return true;
}

bool FrontierTimelineFinalizer::CollectStop(const AuthoredStopFenceDescriptor& descriptor,
    const TimelineExecutionOrder& order) noexcept {
    auto& self = *impl_;
    if (!descriptor.Active() || !descriptor.UsesDecisionTable(self.decisions) ||
        self.frames == 0 || descriptor.identity.stopFrame / self.frames > self.quantum ||
        order.executeFrame != descriptor.identity.stopFrame) return false;
    for (std::uint32_t i = 0; i < self.eventCount; ++i) {
        const auto* prior = self.events[i].stop;
        if (prior != nullptr && prior->operation == descriptor.operation && prior->identity == descriptor.identity &&
            prior->decision.slot == descriptor.decision.slot &&
            prior->decision.generation == descriptor.decision.generation) return true;
    }
    if (self.eventCount == self.events.ConstructedCount()) return false;
    auto& event = self.events[self.eventCount++];
    event.stop = &descriptor;
    event.stopIdentity = descriptor.identity;
    event.order = order;
    return true;
}

void FrontierTimelineFinalizer::Finish() noexcept {
    auto& self = *impl_;
    if (self.laneOnly || self.decisions == nullptr || self.frames == 0 || self.quantum == UINT64_MAX) return;
    self.PrepareSpans();
    std::uint32_t ordered = 0;
    for (std::uint32_t i = 0; i < self.groupCount; ++i) {
        const auto& binding = *self.groups[i].view.frontier;
        if (binding.role != FrontierGroupRole::EntryMember)
            self.order[ordered++] = {binding.operation.order, i, true};
    }
    for (std::uint32_t i = 0; i < self.eventCount; ++i) {
        if (self.events[i].stop != nullptr || self.events[i].representative == i)
            self.order[ordered++] = {self.events[i].order, i, false};
    }
    if (ordered > 1) std::sort(self.order.data(), self.order.data() + ordered, [](const auto& a, const auto& b) {
        return a.order < b.order;
    });
    for (std::uint32_t i = 0; i < ordered; ++i) {
        const auto item = self.order[i];
        if (item.group) {
            auto& group = self.groups[item.index];
            if (group.view.frontier->role == FrontierGroupRole::Coordinator) self.FinishEntry(item.index);
            else self.FinishFuture(item.index);
        } else {
            auto& event = self.events[item.index];
            if (event.stop == nullptr) self.FinishUngrouped(item.index);
            else if (event.stopApplying) {
                if (event.stop->decision.Valid() && event.stop->UsesDecisionTable(self.decisions))
                    (void)self.decisions->InvalidateForAuthoredStop(event.stop->decision);
                if (!event.stop->decision.Valid())
                    event.stop->operation->PublishApplied(event.stop->identity, self.quantum + 1u);
                event.stop->FinishApply();
                event.stopApplying = false;
                event.stopApplied = true;
            }
        }
    }
    for (std::uint32_t i = 0; i < self.eventCount; ++i) {
        auto& event = self.events[i];
        if (event.stop == nullptr && event.group == UINT32_MAX && event.representative == UINT32_MAX)
            self.Reject(event, kTimelineDispositionArmFailed);
    }
    // A stale complete snapshot is safe: removed page rows bridge any work
    // copied after it. Never publish the temporary drop during RestorePending.
    if (!self.laneMode && self.pool != nullptr) {
        self.pendingEventSnapshot.BeginWrite() = {self.pendingEventCount, self.pool->RetiredPageEventCount(),
            self.pendingGroupCount, self.pool->RetiredPageGroupCount()};
        self.pendingEventSnapshot.EndWrite();
    }
}

bool FrontierTimelineFinalizer::RejectLaneBucket(
    const ImmediateActionLane& lane, const ImmediateLaneBucket* bucket,
    std::uint32_t laneSlot, std::uint32_t laneGeneration) noexcept {
    auto& self = *impl_;
    if (self.pool == nullptr || self.decisions == nullptr || self.frames == 0 ||
        self.quantum == UINT64_MAX || bucket == nullptr ||
        self.immediateLane != &lane || self.immediateLaneBucket != bucket ||
        self.immediateLaneSlot != laneSlot ||
        self.immediateLaneGeneration != laneGeneration ||
        bucket->attemptGeneration != laneGeneration ||
        bucket->quantum != self.DueQuantum() || bucket->groupCount == 0u ||
        bucket->groupCount > self.groupCapacity ||
        !lane.CapturedEntryProjectionValid(laneSlot, bucket)) return false;
    const ImmediateLaneHandle handle{laneSlot, laneGeneration};
    const auto* declared = lane.Groups(laneSlot, bucket);
    if (declared == nullptr) return false;
    const auto sequence = self.quantum + 1u;
    std::uint32_t coordinators = 0u;
    // Authenticate native ownership before invalidating any original lease.
    for (std::uint32_t index = 0; index < bucket->groupCount; ++index) {
        if (!lane.IsGroupAdmitted(laneSlot, bucket, bucket->firstGroup + index)) continue;
        const auto& original = declared[index];
        SchedulePageGroupView view{};
        if (original.laneSlot != laneSlot || original.laneGeneration != laneGeneration ||
            original.dueQuantum != bucket->quantum ||
            original.groupIndex != bucket->firstGroup + index ||
            !self.pool->ResolveScheduleGroupSliceRt(original.identity, &view) ||
            view.frontier == nullptr || view.lease == nullptr ||
            !self.pool->ProveImmediateLaneGroupBeforeClaim(
                original.identity, view.lease, lane, handle, bucket)) return false;
        for (std::uint32_t prior = 0; prior < index; ++prior)
            if (declared[prior].identity == original.identity) return false;
        const auto leaseState = view.lease->Capture().state;
        if (leaseState != AudioSliceState::Ready &&
            leaseState != AudioSliceState::SliceInvalidated) return false;
        const auto& binding = *view.frontier;
        if (binding.role != FrontierGroupRole::Coordinator) continue;
        auto* activation = self.decisions->ResolveFrontierActivation(binding.entry.coordinator);
        if (!binding.Valid() || activation == nullptr ||
            !(activation->Descriptor().entry == binding.entry) ||
            !(activation->Descriptor().primary == original.identity) ||
            !(binding.primary == original.identity) ||
            !(binding.operation.owner == binding.entry.owner) ||
            !(binding.operation.order == activation->Descriptor().order) ||
            binding.operation.world != activation->Descriptor().worldGeneration ||
            binding.operation.transport != original.identity.transportEpoch ||
            activation->lease_ != view.lease || view.memberCount != 0u ||
            view.sourceControlCount != 0u) return false;
        if (activation->State() != FrontierReceiptState::Pending) {
            FrontierActivationReceipt receipt{};
            if (activation->Read(binding.entry, sequence, &receipt) != FrontierReceiptRead::Ready ||
                receipt.outcome != FrontierReceiptOutcome::DefinitivelyNotApplied ||
                receipt.reason == FrontierReceiptReason::None ||
                !((receipt.origin == FrontierReceiptOrigin::Audio &&
                   receipt.audioSequence == sequence) ||
                  (receipt.origin == FrontierReceiptOrigin::LogicBeforeAudio &&
                   receipt.audioSequence == 0u))) return false;
        }
        ++coordinators;
    }
    if (coordinators == 0u) return false;
    for (std::uint32_t index = 0; index < bucket->groupCount; ++index) {
        if (!lane.IsGroupAdmitted(laneSlot, bucket, bucket->firstGroup + index)) continue;
        if (!lane.BeforeConditionalProjectionNativeWrite(handle, declared[index].identity) ||
            !self.pool->NoteScheduleGroupReadRt(declared[index].identity, sequence)) return false;
    }
    for (std::uint32_t index = 0; index < bucket->groupCount; ++index) {
        if (!lane.IsGroupAdmitted(laneSlot, bucket, bucket->firstGroup + index)) continue;
        SchedulePageGroupView view{};
        if (!self.pool->ResolveScheduleGroupSliceRt(declared[index].identity, &view)) return false;
        (void)view.lease->Invalidate(AudioSliceInvalidateReason::Cancel);
    }
    // Refusal publishes no execution proof and cannot turn malformed members into work.
    for (std::uint32_t index = 0; index < bucket->groupCount; ++index) {
        if (!lane.IsGroupAdmitted(laneSlot, bucket, bucket->firstGroup + index)) continue;
        SchedulePageGroupView view{};
        if (!self.pool->ResolveScheduleGroupSliceRt(declared[index].identity, &view)) return false;
        const auto& binding = *view.frontier;
        if (binding.role != FrontierGroupRole::Coordinator) continue;
        auto* activation = self.decisions->ResolveFrontierActivation(binding.entry.coordinator);
        if (!activation->TryBeginAudio(binding.entry)) continue;
        const bool finished = activation->FinishAudio(binding.entry,
            FrontierReceiptOutcome::DefinitivelyNotApplied,
            FrontierReceiptReason::MissingMember, sequence);
        assert(finished);
        if (!finished) return false;
    }
    return true;
}

bool FrontierTimelineFinalizer::FinishLaneEntryBucket(
    bool (*claimBucket)(void*, ImmediateLaneBucketClaimReceipt*) noexcept,
    void* claimContext, const ImmediateActionLane* lane,
    const ImmediateLaneBucket* bucket, std::uint32_t laneSlot,
    std::uint32_t laneGeneration) noexcept {
    return FinishLaneBucketImpl(claimBucket, claimContext, lane, bucket,
        laneSlot, laneGeneration, false);
}

bool FrontierTimelineFinalizer::FinishLaneContinuationBucket(
    bool (*claimBucket)(void*, ImmediateLaneBucketClaimReceipt*) noexcept,
    void* claimContext, const ImmediateActionLane* lane,
    const ImmediateLaneBucket* bucket, std::uint32_t laneSlot,
    std::uint32_t laneGeneration) noexcept {
    auto& self = *impl_;
    if (self.pool == nullptr) return false;
    std::uint32_t localEvents = 0u;
    std::uint32_t localMembers = 0u;
    if (lane == nullptr || !self.ValidateLanePartition(*lane, bucket, laneSlot,
            laneGeneration, &localEvents, &localMembers)) return false;
    for (std::uint32_t index = 0; index < self.groupCount; ++index) {
        const auto& observed = self.groups[index].view;
        SchedulePageGroupView original{};
        if (!self.pool->ResolveScheduleGroupSliceRt(observed.identity, &original) ||
            observed.frontier != original.frontier || observed.lease != original.lease ||
            observed.members != original.members || observed.memberCount != original.memberCount ||
            observed.sourceControlCount != original.sourceControlCount) return false;
    }
    std::uint32_t completionGroups = 0u;
    std::uint64_t completionEvents = 0u, completionMembers = 0u;
    for (std::uint32_t index = 0; index < self.groupCount; ++index) {
        const auto& group = self.groups[index].view;
        if (group.frontier->role != FrontierGroupRole::Future) continue;
        std::uint32_t members = 0u, events = 0u;
        if (!self.LaneQueueCompletionShape(group, *lane, bucket, laneSlot, laneGeneration, &members, &events)) return false;
        ++completionGroups;
        completionEvents += events;
        completionMembers += members;
    }
    if (completionEvents > localEvents || completionEvents > self.eventCount || completionMembers > localMembers) return false;
    const auto ordinaryGroups = self.groupCount - completionGroups;
    const auto ordinaryEvents = localEvents - static_cast<std::uint32_t>(completionEvents);
    const auto ordinaryMembers = localMembers - static_cast<std::uint32_t>(completionMembers);
    const auto ordinaryCollected = self.eventCount - static_cast<std::uint32_t>(completionEvents);
    if (ordinaryGroups == 0u) {
        if (ordinaryEvents != 0u || ordinaryMembers != 0u || ordinaryCollected != 0u) return false;
        return FinishLaneBucketImpl(claimBucket, claimContext, lane, bucket, laneSlot, laneGeneration, true);
    }
    if (ordinaryGroups >= 4u && self.groupCount == ordinaryGroups) {
        for (std::uint32_t index = 0; index < self.groupCount; ++index) {
            const auto& control = *self.groups[index].view.frontier;
            Impl::QueueSourceStart matched{};
            if (control.role != FrontierGroupRole::Coordinator ||
                self.SameBucketInitialFor(control, &matched) == nullptr ||
                (ordinaryGroups != 4u && !matched.variable)) continue;
            // Both entries and their original Starts remain inside one captured
            // bucket. The common path proves every member before its one claim.
            return FinishLaneBucketImpl(claimBucket, claimContext, lane, bucket, laneSlot, laneGeneration, true);
        }
    }
    if (ordinaryGroups == 2 && bucket != nullptr && ordinaryEvents == 2 &&
        ordinaryMembers == 0 && self.pool != nullptr &&
        self.decisions != nullptr && self.queues != nullptr && self.frames != 0) {
        const Impl::Group* coordinator = nullptr;
        const Impl::Group* member = nullptr;
        for (std::uint32_t index = 0; index < self.groupCount; ++index) {
            const auto& candidate = self.groups[index];
            if (candidate.view.frontier->role == FrontierGroupRole::Coordinator)
                coordinator = &candidate;
            else if (candidate.view.frontier->role == FrontierGroupRole::EntryMember)
                member = &candidate;
        }
        if (coordinator != nullptr && member != nullptr &&
            member->view.frontier->queueInitial.Valid()) {
            const auto& control = *coordinator->view.frontier;
            const auto& source = *member->view.frontier;
            const auto* activation = self.decisions->ResolveFrontierActivation(control.entry.coordinator);
            if (!control.prerequisite.Valid() ||
                !control.prerequisiteMember.Exact() ||
                !(control.entry == source.entry) ||
                !(source.primary == coordinator->view.identity) ||
                !(control.operation.owner == source.operation.owner) ||
                control.operation.order.executeFrame / self.frames != self.DueQuantum() ||
                source.operation.order.executeFrame / self.frames != self.DueQuantum() ||
                control.operation.order.executeFrame !=
                    source.operation.order.executeFrame ||
                activation == nullptr || !activation->Descriptor().Valid() ||
                !(activation->Descriptor().entry == control.entry) ||
                !(activation->Descriptor().primary == coordinator->view.identity) ||
                activation->Descriptor().order != control.operation.order ||
                activation->Descriptor().worldGeneration != control.operation.world ||
                activation->Descriptor().primary.transportEpoch != control.operation.transport ||
                activation->Descriptor().expectedMemberCount != 1u ||
                activation->Descriptor().expectedEntryEventCount != 2u ||
                !(control.entry.owner == source.operation.owner) ||
                source.operation.world != control.operation.world ||
                source.operation.transport != control.operation.transport)
                return false;
            SchedulePageGroupView initial{};
            if (!self.pool->ResolveScheduleGroupSliceRt(
                    control.prerequisiteMember, &initial) ||
                initial.frontier == nullptr || initial.lease == nullptr ||
                initial.lease->Capture().state != AudioSliceState::SliceApplied ||
                initial.frontier->role != FrontierGroupRole::EntryMember ||
                !(initial.frontier->entry == control.prerequisite) ||
                source.operation.owner.parent !=
                    initial.frontier->operation.owner.child ||
                source.operation.owner.parentEpoch !=
                    initial.frontier->operation.owner.childEpoch ||
                source.operation.owner.invocation !=
                    initial.frontier->operation.owner.invocation ||
                source.operation.owner.invocationEpoch !=
                    initial.frontier->operation.owner.invocationEpoch)
                return false;
            const auto* priorActivation = self.decisions->ResolveFrontierActivation(
                control.prerequisite.coordinator);
            FrontierActivationReceipt prior{};
            if (priorActivation == nullptr ||
                !(priorActivation->Descriptor().entry == control.prerequisite) ||
                priorActivation->Read(control.prerequisite, self.quantum + 1u,
                    &prior) != FrontierReceiptRead::Ready ||
                prior.outcome != FrontierReceiptOutcome::Applied ||
                prior.audioSequence == 0 ||
                prior.audioSequence > self.quantum + 1u ||
                !(prior.order < control.operation.order)) return false;
            QueueInstanceSnapshot queue{};
            if (!self.queues->Capture({source.queueInitial.slot,
                    source.queueInitial.generation}, &queue) ||
                queue.logicMirror.version != source.queueInitial.version ||
                queue.programSemanticFingerprint !=
                    source.queueInitial.programSemanticFingerprint ||
                queue.world != control.operation.world ||
                queue.rootInstance != source.operation.owner.child)
                return false;
            std::uint32_t controllerCount = 0;
            std::uint32_t envelopeCount = 0;
            for (std::uint32_t index = 0; index < self.eventCount; ++index) {
                const auto& event = self.events[index];
                controllerCount += event.controller &&
                    event.source.frontier.kind == FrontierOperationKind::Entry &&
                    event.source.frontier.entry == control.entry;
                envelopeCount += event.voice.Kind() == TimelineEventKind::Envelope &&
                    event.source.frontier.kind == FrontierOperationKind::Dependent &&
                    event.source.frontier.group == member->view.identity &&
                    event.source.frontier.entry == control.entry;
            }
            if (ordinaryCollected != 2 || controllerCount != 1 || envelopeCount != 1)
                return false;
            for (std::uint32_t index = 0; index < self.groupCount; ++index)
                if (!self.pool->ProveImmediateLaneGroupBeforeClaim(
                        self.groups[index].view.identity,
                        self.groups[index].view.lease, *lane,
                        {laneSlot, laneGeneration}, bucket)) return false;
            return FinishLaneBucketImpl(claimBucket, claimContext, lane, bucket,
                laneSlot, laneGeneration, true);
        }
    }
    if (ordinaryGroups == 2u && lane != nullptr && bucket != nullptr &&
        self.pool != nullptr && self.decisions != nullptr && self.queues != nullptr && self.frames != 0u) {
        const Impl::Group* coordinator = nullptr;
        const Impl::Group* member = nullptr;
        for (std::uint32_t index = 0; index < self.groupCount; ++index) {
            const auto& candidate = self.groups[index];
            if (candidate.view.frontier->role == FrontierGroupRole::Coordinator) coordinator = &candidate;
            else if (candidate.view.frontier->role == FrontierGroupRole::EntryMember) member = &candidate;
        }
        if (coordinator != nullptr && member != nullptr &&
            (self.HasConditionalTargetSpans(member->view, *lane, laneSlot, laneGeneration) ||
             self.HasConditionalNaturalSpans(member->view, *lane, laneSlot, laneGeneration))) {
            const auto& control = *coordinator->view.frontier;
            const auto& target = *member->view.frontier;
            const auto* activation = self.decisions->ResolveFrontierActivation(control.entry.coordinator);
            const auto* prerequisite = self.decisions->ResolveFrontierActivation(control.prerequisite.coordinator);
            FrontierActivationReceipt prior{};
            SchedulePageGroupView initial{};
            QueueInstanceSnapshot queue{};
            const bool natural = member->view.sourceControlCount == 1u &&
                self.HasConditionalNaturalSpans(member->view, *lane, laneSlot, laneGeneration);
            if (ordinaryGroups != 2u || ordinaryMembers != (natural ? 0u : member->view.memberCount) ||
                ordinaryEvents != (natural ? 2u : 1u + self.ConditionalTargetEventCount(member->view, *lane, laneSlot, laneGeneration)) || ordinaryCollected != ordinaryEvents ||
                !control.prerequisite.Valid() || control.prerequisite == control.entry ||
                !control.prerequisiteMember.Exact() || !(control.entry == target.entry) ||
                !(control.entry.owner == target.operation.owner) || !(control.operation.owner == target.operation.owner) ||
                !(target.primary == coordinator->view.identity) ||
                control.operation.order.executeFrame != target.operation.order.executeFrame ||
                control.operation.order.executeFrame / self.frames != self.DueQuantum() ||
                activation == nullptr || activation->Descriptor().expectedMemberCount != 1u ||
                activation->Descriptor().expectedEntryEventCount != ordinaryEvents ||
                activation->Descriptor().order != control.operation.order ||
                prerequisite == nullptr ||
                prerequisite->Read(control.prerequisite, self.quantum + 1u, &prior) != FrontierReceiptRead::Ready ||
                prior.outcome != FrontierReceiptOutcome::Applied || prior.audioSequence == 0u ||
                prior.audioSequence > self.quantum + 1u || !(prior.order < control.operation.order) ||
                !self.pool->ResolveScheduleGroupSliceRt(control.prerequisiteMember, &initial) ||
                initial.frontier == nullptr || initial.lease == nullptr ||
                initial.lease->Capture().state != AudioSliceState::SliceApplied ||
                initial.frontier->role != FrontierGroupRole::EntryMember ||
                !(initial.frontier->entry == control.prerequisite) ||
                !(initial.frontier->operation.owner == target.operation.owner) ||
                initial.frontier->queueInitial.slot != target.queueConditional.slot ||
                initial.frontier->queueInitial.generation != target.queueConditional.generation ||
                initial.frontier->queueInitial.version != target.queueConditional.currentVersion ||
                !self.queues->Capture({target.queueConditional.slot, target.queueConditional.generation}, &queue) ||
                queue.initialActivationSequence != prior.audioSequence ||
                queue.logicMirror.version != target.queueConditional.currentVersion ||
                queue.pendingVersion != target.queueConditional.pendingVersion) return false;
            return FinishLaneBucketImpl(claimBucket, claimContext, lane, bucket,
                laneSlot, laneGeneration, true);
        }
    }
    if (ordinaryGroups < 2 || ordinaryGroups % 2 != 0 ||
        self.pool == nullptr || self.decisions == nullptr ||
        self.queues == nullptr || self.frames == 0 || lane == nullptr || bucket == nullptr)
        return false;

    // A finalized prerequisite may have applied earlier in this quantum. Its
    // exact receipt and strict event order still precede this independent cohort.
    // Only natively proved Starts are outside this Frontier cohort.
    const bool zeroStartQueuePair = ordinaryGroups == 2u &&
        ordinaryCollected == 1u && ordinaryEvents == 1u &&
        ordinaryMembers == 0u;
    if (!zeroStartQueuePair) {
        std::uint32_t coordinators = 0;
        for (std::uint32_t index = 0; index < self.groupCount; ++index) {
            const auto& group = self.groups[index].view;
            if (group.frontier == nullptr) return false;
            if (group.frontier->role == FrontierGroupRole::Future) continue;
            if (group.frontier->role == FrontierGroupRole::Coordinator) {
                if (group.memberCount != 0u || group.sourceControlCount != 0u)
                    return false;
                ++coordinators;
            } else if (group.frontier->role == FrontierGroupRole::EntryMember) {
                std::uint32_t owners = 0;
                for (std::uint32_t candidate = 0; candidate < self.groupCount; ++candidate) {
                    const auto& primary = self.groups[candidate].view;
                    owners += primary.frontier != nullptr &&
                        primary.frontier->role == FrontierGroupRole::Coordinator &&
                        primary.frontier->entry == group.frontier->entry &&
                        primary.identity == group.frontier->primary;
                }
                if (owners != 1u || (group.memberCount != 0u && group.members == nullptr))
                    return false;
            } else return false;
        }
        const auto* captured = lane->Events(laneSlot, bucket);
        if (captured == nullptr) return false;
        std::uint64_t dueMembers = 0;
        for (std::uint32_t index = 0; index < bucket->eventCount; ++index) {
            const auto& original = captured[index];
            if (!lane->IsEventAdmitted(laneSlot, bucket, bucket->firstEvent + index)) continue;
            if (!original.futureGroupedStart) continue;
            const auto completion = self.FindGroup(original.event.frontier.group);
            if (completion < self.groupCount &&
                self.groups[completion].view.frontier->role == FrontierGroupRole::Future) continue;
            if (self.IsOlderStagedLaneStart(original)) continue;
            const auto& event = original.event;
            const auto* program = event.program.program;
            const auto* payload = program != nullptr && program->payloads != nullptr &&
                event.payload < program->payloadCount ? &program->payloads[event.payload] : nullptr;
            if (payload == nullptr || event.program.programGeneration == 0u ||
                program->generation != event.program.programGeneration ||
                payload->kind != TimelineEventKind::Start ||
                event.frontier.kind != FrontierOperationKind::Dependent ||
                event.executeFrame / self.frames != self.DueQuantum()) return false;
            std::uint32_t matches = 0;
            for (std::uint32_t groupIndex = 0; groupIndex < self.groupCount; ++groupIndex) {
                const auto& group = self.groups[groupIndex].view;
                const auto& binding = *group.frontier;
                if (binding.role != FrontierGroupRole::EntryMember ||
                    !(group.identity == event.frontier.group)) continue;
                if (!(binding.entry == event.frontier.entry) ||
                    !(binding.operation.owner == event.frontier.owner) ||
                    binding.operation.world != event.frontier.world ||
                    binding.operation.transport != event.frontier.transport) return false;
                for (std::uint16_t member = 0; member < group.memberCount; ++member) {
                    if (!SameArm(group.members[member], event.armToken)) continue;
                    const ImmediateLaneEvent* mapped = nullptr;
                    if (!lane->FutureMember(laneSlot, laneGeneration, group.identity,
                            member, event.armToken, &mapped) || mapped != &original)
                        return false;
                    ++matches;
                }
            }
            if (matches != 1u) return false;
            ++dueMembers;
        }
        // Later members retain their genuine FutureMember proofs below.
        if (coordinators != ordinaryGroups / 2u || ordinaryCollected != coordinators ||
            dueMembers == 0u || ordinaryMembers != dueMembers ||
            ordinaryEvents != dueMembers + coordinators)
            return false;
    }

    if (zeroStartQueuePair) {
        const Impl::Group* coordinator = nullptr;
        const Impl::Group* conditionalMember = nullptr;
        for (std::uint32_t index = 0; index < self.groupCount; ++index) {
            const auto& group = self.groups[index];
            if (group.view.frontier != nullptr && group.view.frontier->role == FrontierGroupRole::Future) continue;
            if (group.view.frontier == nullptr || group.view.lease == nullptr ||
                group.view.memberCount != 0u ||
                group.view.sourceControlCount != 0u)
                return false;
            if (group.view.frontier->role == FrontierGroupRole::Coordinator) {
                if (coordinator != nullptr) return false;
                coordinator = &group;
            } else if (group.view.frontier->role == FrontierGroupRole::EntryMember) {
                if (conditionalMember != nullptr) return false;
                conditionalMember = &group;
            } else return false;
        }
        if (coordinator == nullptr || conditionalMember == nullptr ||
            self.armGroups == nullptr)
            return false;
        const auto& control = *coordinator->view.frontier;
        const auto& conditional = *conditionalMember->view.frontier;
        const auto& identity = conditional.queueConditional;
        const bool sameOccurrence = identity.current.slot == identity.successor.slot &&
            identity.current.generation == identity.successor.generation;
        if (!identity.Valid() || self.occurrences == nullptr ||
            (!sameOccurrence && self.occurrences->StageOf(identity.successor) != OccurrenceStage::Preparing) ||
            conditional.variableSide.Valid() || conditional.queueInitial.Valid() ||
            conditional.transition.Valid() ||
            !(conditional.entry == control.entry) ||
            !(conditional.primary == coordinator->view.identity) ||
            conditional.operation.kind != FrontierOperationKind::Dependent ||
            !(conditional.operation.owner == control.operation.owner) ||
            conditional.operation.order.executeFrame !=
                control.operation.order.executeFrame ||
            conditional.operation.world != control.operation.world ||
            conditional.operation.transport != control.operation.transport)
            return false;

        // Require an actual committed native empty group and its Queue participant.
        // The coordinator's participant and its one Controller are proved again
        // by ProveEntry; this check does not replace those proofs.
        DecisionCommittedSnapshot decision{};
        ArmGroupSnapshot armGroup{};
        if (!self.decisions->CaptureCommitted(
                conditionalMember->view.identity.decision, &decision) ||
            !self.decisions->HasExclusiveParticipant(
                conditionalMember->view.identity.decision,
                {DecisionParticipantKind::QueueInstance, identity.slot,
                    identity.generation}) ||
            !self.armGroups->Capture(decision.armGroup, &armGroup) ||
            armGroup.state != ArmGroupState::Ready ||
            armGroup.parent.slot != conditionalMember->view.identity.decision.slot ||
            armGroup.parent.generation !=
                conditionalMember->view.identity.decision.generation ||
            armGroup.memberCount != 0u || armGroup.ackedCount != 0u)
            return false;

        // With exactly one original event, this proves exhaustive partition:
        // one genuine coordinator Controller and zero target Starts.
        const Impl::Event* ordinaryEvent = nullptr;
        for (std::uint32_t index = 0; index < self.eventCount; ++index) {
            const auto& candidate = self.events[index];
            const auto groupIndex = self.FindGroup(candidate.source.frontier.group);
            if (groupIndex < self.groupCount &&
                self.groups[groupIndex].view.frontier->role == FrontierGroupRole::Future) continue;
            if (ordinaryEvent != nullptr) return false;
            ordinaryEvent = &candidate;
        }
        if (ordinaryEvent == nullptr) return false;
        const auto& event = *ordinaryEvent;
        if (event.stop != nullptr || !event.controller ||
            event.voice.Kind() != TimelineEventKind::ControllerActivation ||
            event.disposition != kTimelineDispositionApplied ||
            event.source.frontier.kind != FrontierOperationKind::Entry ||
            !(event.source.frontier.entry == control.entry) ||
            !(event.source.frontier.group == coordinator->view.identity) ||
            !(event.source.frontier.owner == control.operation.owner) ||
            event.source.frontier.world != control.operation.world ||
            event.source.frontier.transport != control.operation.transport ||
            event.source.frontier.operationEventCount != 1u ||
            event.source.frontier.entryEventOrdinal != 0u ||
            !(event.order == control.operation.order))
            return false;
    }

    for (std::uint32_t index = 0; index < self.groupCount; ++index) {
        const auto& group = self.groups[index];
        if (group.view.frontier == nullptr) return false;
        if (group.view.frontier->role == FrontierGroupRole::EntryMember ||
            group.view.frontier->role == FrontierGroupRole::Future) continue;
        if (group.view.frontier->role != FrontierGroupRole::Coordinator)
            return false;
        const auto& control = *group.view.frontier;
        const Impl::Group* member = nullptr;
        for (std::uint32_t candidate = 0; candidate < self.groupCount;
             ++candidate) {
            const auto& possible = self.groups[candidate];
            if (possible.view.frontier->role != FrontierGroupRole::EntryMember ||
                !(possible.view.frontier->entry == control.entry)) continue;
            if (member != nullptr) return false;
            member = &possible;
        }
        if (member == nullptr) return false;
        const auto& conditional = *member->view.frontier;
        const auto* currentActivation = self.decisions->ResolveFrontierActivation(control.entry.coordinator);
        if (!control.prerequisite.Valid() ||
            control.prerequisite == control.entry ||
            !(conditional.primary == group.view.identity) ||
            !conditional.queueConditional.Valid() ||
            !(control.operation.owner == conditional.operation.owner) ||
            currentActivation == nullptr || !currentActivation->Descriptor().Valid() ||
            !(currentActivation->Descriptor().entry == control.entry) ||
            !(currentActivation->Descriptor().primary == group.view.identity) ||
            !(currentActivation->Descriptor().order == control.operation.order) ||
            currentActivation->Descriptor().worldGeneration != control.operation.world ||
            currentActivation->Descriptor().expectedMemberCount != 1u ||
            currentActivation->Descriptor().expectedEntryEventCount != 1u ||
            control.operation.transport != conditional.operation.transport ||
            control.operation.world != conditional.operation.world ||
            control.operation.order.executeFrame >=
                self.quantum * static_cast<std::uint64_t>(self.frames) + self.frames)
            return false;
        const auto& prerequisiteOwner = control.prerequisite.owner;
        const auto& owner = control.entry.owner;
        const bool sameOwner = prerequisiteOwner == owner;
        const bool childOwner = prerequisiteOwner.Valid() && owner.Valid() &&
            owner.parent == prerequisiteOwner.child &&
            owner.parentEpoch == prerequisiteOwner.childEpoch &&
            owner.invocation == prerequisiteOwner.invocation &&
            owner.invocationEpoch == prerequisiteOwner.invocationEpoch;
        if (!control.queueDescendant.Empty() ||
            !conditional.queueDescendant.Empty()) return false;
        const bool companionOwner = self.pool->IsInitialSoundQueueCompanionC1(
            group.view.identity, member->view.identity, control.prerequisiteMember, prerequisiteOwner, owner);
        const bool deepOwner = !sameOwner && !childOwner && !companionOwner;
        SchedulePageGroupView initial{};
        if ((childOwner || deepOwner || companionOwner || zeroStartQueuePair) &&
            (!control.prerequisiteMember.Exact() ||
             !self.pool->ResolveScheduleGroupSliceRt(
                 control.prerequisiteMember, &initial) ||
             initial.frontier == nullptr || initial.lease == nullptr ||
             initial.lease->Capture().state != AudioSliceState::SliceApplied ||
             initial.frontier->role != FrontierGroupRole::EntryMember ||
             !(initial.frontier->entry == control.prerequisite) ||
             !(initial.frontier->operation.group == control.prerequisiteMember) ||
             !(initial.frontier->operation.owner == owner) ||
             initial.frontier->queueInitial.slot !=
                 conditional.queueConditional.slot ||
             initial.frontier->queueInitial.generation !=
                 conditional.queueConditional.generation)) return false;
        if (zeroStartQueuePair &&
            (!initial.frontier->queueInitial.Valid() ||
             initial.frontier->variableSide.Valid() ||
             initial.frontier->queueConditional.Valid() ||
             initial.frontier->queueInitial.version !=
                 conditional.queueConditional.currentVersion ||
             initial.frontier->operation.world != control.operation.world ||
             initial.frontier->operation.transport != control.operation.transport))
            return false;
        if ((childOwner || companionOwner) && !initial.frontier->queueDescendant.Empty())
            return false;
        if (deepOwner) {
            const auto& descendant = initial.frontier->queueDescendant;
            SchedulePageGroupView side{};
            if (!descendant.Valid() ||
                !self.pool->ResolveScheduleGroupSliceRt(
                    descendant.selectedSideMember.Expand(), &side) ||
                side.frontier == nullptr || side.lease == nullptr ||
                side.lease->Capture().state !=
                    AudioSliceState::SliceApplied ||
                side.frontier->role != FrontierGroupRole::EntryMember ||
                !(side.frontier->entry == control.prerequisite) ||
                !(side.frontier->variableSide == descendant.selectedSide) ||
                side.frontier->operation.owner.invocation !=
                    owner.invocation ||
                side.frontier->operation.owner.invocationEpoch !=
                    owner.invocationEpoch)
                return false;
        }
        const auto* prerequisite = self.decisions->ResolveFrontierActivation(
            control.prerequisite.coordinator);
        FrontierActivationReceipt prior{};
        if (prerequisite == nullptr ||
            !(prerequisite->Descriptor().entry == control.prerequisite) ||
            prerequisite->Read(control.prerequisite, self.quantum + 1u,
                &prior) != FrontierReceiptRead::Ready ||
            prior.outcome != FrontierReceiptOutcome::Applied ||
            prior.audioSequence == 0 || prior.audioSequence > self.quantum + 1u ||
            !(prior.order < control.operation.order)) return false;
        QueueInstanceSnapshot queue{};
        const auto& identity = conditional.queueConditional;
        if (!self.queues->Capture({identity.slot, identity.generation}, &queue) ||
            queue.initialActivationSequence != prior.audioSequence ||
            queue.logicMirror.version != identity.currentVersion ||
            queue.pendingVersion != identity.pendingVersion ||
            queue.pendingActivation != ConditionalQueueActivation::Waiting ||
            queue.failurePhase != QueueFailurePhase::Healthy ||
            queue.world != control.operation.world ||
            queue.rootInstance != owner.child)
            return false;
        if (zeroStartQueuePair && queue.programSemanticFingerprint !=
                initial.frontier->queueInitial.programSemanticFingerprint)
            return false;
    }
    for (std::uint32_t index = 0; index < self.groupCount; ++index)
        if (!self.pool->ProveImmediateLaneGroupBeforeClaim(
                self.groups[index].view.identity,
                self.groups[index].view.lease, *lane,
                {laneSlot, laneGeneration}, bucket)) return false;
    return FinishLaneBucketImpl(claimBucket, claimContext, lane, bucket,
        laneSlot, laneGeneration, true);
}

bool FrontierTimelineFinalizer::FinishLaneBucketImpl(
    bool (*claimBucket)(void*, ImmediateLaneBucketClaimReceipt*) noexcept,
    void* claimContext, const ImmediateActionLane* lane,
    const ImmediateLaneBucket* bucket, std::uint32_t laneSlot,
    std::uint32_t laneGeneration, bool continuation) noexcept {
    auto& self = *impl_;
    if (!self.laneOnly || self.pool == nullptr || self.decisions == nullptr || self.frames == 0 ||
        self.quantum == UINT64_MAX || claimBucket == nullptr || lane == nullptr ||
        bucket == nullptr || bucket->quantum != self.DueQuantum() ||
        bucket->attemptGeneration != laneGeneration ||
        self.groupCount == 0) return false;
    std::uint32_t localEvents = 0u;
    std::uint32_t localMembers = 0u;
    if (!self.ValidateLanePartition(*lane, bucket, laneSlot, laneGeneration,
            &localEvents, &localMembers)) return false;
    self.laneMode = true;
    self.immediateLane = lane;
    self.immediateLaneSlot = laneSlot;
    self.immediateLaneGeneration = laneGeneration;
    self.immediateLaneBucket = bucket;
    for (std::uint32_t index = 0; index < self.groupCount; ++index)
        if (!lane->BeforeConditionalProjectionNativeWrite(
                {laneSlot, laneGeneration}, self.groups[index].view.identity)) return false;
    self.PrepareSpans();

    bool valid = true;
    std::uint32_t coordinatorCount = 0;
    for (std::uint32_t i = 0; i < self.groupCount; ++i) {
        auto& group = self.groups[i];
        self.laneClaims[i] = {};
        const auto& binding = *group.view.frontier;
        valid = binding.operation.group.backing == ScheduleGroupBacking::ImmediateLane && valid;
        if (binding.role == FrontierGroupRole::Coordinator) {
            self.order[coordinatorCount++] = {binding.operation.order, i, true};
        } else if (binding.role != FrontierGroupRole::EntryMember &&
            !(binding.role == FrontierGroupRole::Future &&
              binding.queueInitial.Valid() && !binding.queueConditional.Valid() &&
              !binding.variableSide.Valid() && binding.transition.Valid() &&
              group.view.identity.sliceIndex == 1u && group.view.memberCount == 2u &&
              group.view.sourceControlCount == 1u) &&
              !self.HasConditionalNaturalSpans(group.view, *lane, laneSlot, laneGeneration)) {
            valid = false;
        }
    }
    std::sort(self.order.data(), self.order.data() + coordinatorCount,
        [](const Impl::OrderRef& a, const Impl::OrderRef& b) { return a.order < b.order; });
    for (std::uint32_t index = 0; index < coordinatorCount; ++index) {
        const auto group = self.order[index].index;
        self.ProveEntry(group);
        valid = self.groups[group].failure == FrontierReceiptReason::None && valid;
    }
    for (std::uint32_t i = 0; valid && i < self.groupCount; ++i)
        valid = self.pool->ProveImmediateLaneGroupBeforeClaim(
            self.groups[i].view.identity, self.groups[i].view.lease,
            *lane, {laneSlot, laneGeneration}, bucket);
    if (coordinatorCount == 0) {
        for (std::uint32_t i = 0; i < self.groupCount; ++i) {
            auto& group = self.groups[i];
            const auto& binding = *group.view.frontier;
            valid = (binding.role == FrontierGroupRole::EntryMember ||
                (binding.role == FrontierGroupRole::Future &&
                 (binding.queueInitial.Valid() ||
                  self.HasConditionalNaturalSpans(group.view, *lane, laneSlot, laneGeneration)))) && valid;
            if (valid && !self.ProveLaneIndependentGroup(group)) valid = false;
        }
        for (std::uint32_t i = 0; i < self.eventCount; ++i) {
            const auto& event = self.events[i];
            const bool queueCompletion = event.group < self.groupCount &&
                (self.groups[event.group].initialQueueCompletion || self.groups[event.group].conditionalQueueCompletion);
            valid = event.stop == nullptr && (event.controller || queueCompletion) &&
                event.group < self.groupCount &&
                event.disposition == kTimelineDispositionApplied && valid;
        }
#if !defined(HARKEN_RT_QUALIFICATION)
        if (valid && !self.queueFutureBeforeBucketClaim && self.SelectedLaneQueueProbe(continuation) != nullptr &&
            self.queueFutureValidatedHook != nullptr)
            self.queueFutureValidatedHook(self.queueFutureHookContext);
#endif
        valid = self.LaneVariableSourcesReady() && valid;
        if (valid) {
            for (std::uint32_t i = 0; i < self.groupCount; ++i)
                if (!self.pool->ClaimImmediateLaneFrontier(
                        self.groups[i].view.identity, &self.laneClaims[i])) {
                    valid = false;
                    break;
                }
        }
        if (valid) {
            for (std::uint32_t i = 0; i < self.groupCount; ++i)
                if (!self.groups[i].view.lease->TryClaim()) {
                    valid = false;
                    break;
                }
        }
        #if !defined(HARKEN_RT_QUALIFICATION)
        if (valid && self.queueFutureBeforeBucketClaim &&
            self.SelectedLaneQueueProbe(continuation) != nullptr && self.queueFutureClaimedHook != nullptr)
            self.queueFutureClaimedHook(self.queueFutureHookContext);
        #endif
        if (valid) {
            ImmediateLaneBucketClaimReceipt receipt{};
            valid = claimBucket(claimContext, &receipt) &&
                receipt.Slot() == laneSlot &&
                receipt.Generation() == laneGeneration &&
                lane->ValidateClaimReceipt(receipt, bucket);
            for (std::uint32_t i = 0; valid && i < self.groupCount; ++i)
                valid = self.pool->ValidateImmediateLaneGroupClaim(
                    self.groups[i].view.identity,
                    self.groups[i].view.lease, receipt);
#if !defined(HARKEN_RT_QUALIFICATION)
            if (valid && !self.queueFutureBeforeBucketClaim && self.SelectedLaneQueueProbe(continuation) != nullptr &&
                self.ProbeLaneReceipt(receipt, bucket) && self.queueFutureClaimedHook != nullptr)
                self.queueFutureClaimedHook(self.queueFutureHookContext);
#endif
        }
        if (valid) {
            for (std::uint32_t i = 0; i < self.groupCount; ++i) {
                auto& group = self.groups[i];
                self.ApplyLaneIndependentGroup(group);
            }
        } else {
            for (std::uint32_t i = 0; i < self.groupCount; ++i) {
                const auto state = self.groups[i].view.lease->Capture().state;
                if (state == AudioSliceState::SliceClaimed ||
                    state == AudioSliceState::SliceClaimedWithInvalidation)
                    (void)self.groups[i].view.lease->AbortClaimedBeforeApply(
                        AudioSliceInvalidateReason::Cancel);
            }
        }
#if !defined(HARKEN_RT_QUALIFICATION)
        if (valid) self.ProbeLaneApplied(continuation);
#endif
        for (std::uint32_t i = 0; i < self.groupCount; ++i) {
            auto& group = self.groups[i];
            group.sideProof.Release();
            group.conditionalProof.Release();
            group.transitionProof.Release();
            group.queueCompletionProof.Release();
            if (self.laneClaims[i].Valid())
                (void)self.pool->ReleaseImmediateLaneFrontier(
                    &self.laneClaims[i]);
        }
        for (std::uint32_t i = 0; i < self.completionCount; ++i)
            self.completionProofs[i].Release();
        self.completionCount = 0;
        self.deferredStartCount = 0;
        for (std::uint32_t i = 0; i < self.eventCount; ++i) {
            if (valid) self.ReleaseProofs(self.events[i]);
            else self.Reject(self.events[i], kTimelineDispositionArmFailed);
        }
        self.laneMode = false;
        self.immediateLaneBucket = nullptr;
        return valid;
    }
    valid = coordinatorCount != 0 && valid;
    for (std::uint32_t i = 0; i < self.groupCount; ++i) {
        auto& group = self.groups[i];
        if (group.view.frontier->role != FrontierGroupRole::Future) continue;
        std::uint32_t members = 0u, events = 0u;
        valid = self.LaneQueueCompletionShape(group.view, *lane, bucket, laneSlot, laneGeneration,
            &members, &events) && valid;
        for (std::uint32_t j = 0; j < self.groupCount; ++j)
            if (self.groups[j].view.frontier->role == FrontierGroupRole::Coordinator &&
                self.groups[j].view.frontier->entry == group.view.frontier->entry) valid = false;
        if (valid && (!self.ProveLaneIndependentGroup(group) ||
                (!group.initialQueueCompletion && !group.conditionalQueueCompletion))) valid = false;
    }
    // Entry members share their coordinator lease. Independent completions own distinct leases.
    for (std::uint32_t i = 0; i < self.groupCount; ++i) {
        if (self.groups[i].view.frontier->role == FrontierGroupRole::EntryMember) continue;
        for (std::uint32_t j = 0; j < i; ++j)
            if (self.groups[j].view.frontier->role != FrontierGroupRole::EntryMember &&
                self.groups[i].view.lease == self.groups[j].view.lease) valid = false;
    }
    for (std::uint32_t i = 0; i < self.groupCount; ++i) {
        const auto& binding = *self.groups[i].view.frontier;
        if (binding.role != FrontierGroupRole::EntryMember) continue;
        bool owned = false;
        for (std::uint32_t j = 0; j < self.groupCount; ++j)
            owned = owned || (self.groups[j].view.frontier->role ==
                    FrontierGroupRole::Coordinator &&
                self.groups[j].view.frontier->entry == binding.entry);
        valid = owned && valid;
    }
    for (std::uint32_t i = 0; i < self.eventCount; ++i) {
        const auto& event = self.events[i];
        const bool typedQueueSource = event.group < self.groupCount &&
            self.groups[event.group].view.frontier->role ==
                FrontierGroupRole::Coordinator &&
            event.source.frontier.kind == FrontierOperationKind::Dependent &&
            event.source.frontier.group.Exact() &&
            self.FindGroup(event.source.frontier.group) != UINT32_MAX &&
            self.groups[self.FindGroup(event.source.frontier.group)]
                .view.frontier->queueInitial.Valid();
        const bool typedQueueTarget = event.group < self.groupCount &&
            self.groups[event.group].view.frontier->role == FrontierGroupRole::Coordinator &&
            event.source.frontier.kind == FrontierOperationKind::Dependent &&
            self.FindGroup(event.source.frontier.group) != UINT32_MAX &&
            (self.HasConditionalTargetSpans(self.groups[self.FindGroup(event.source.frontier.group)].view,
                 *lane, laneSlot, laneGeneration) ||
             self.HasConditionalNaturalSpans(self.groups[self.FindGroup(event.source.frontier.group)].view,
                 *lane, laneSlot, laneGeneration));
        const bool independentCompletion = event.group < self.groupCount &&
            self.groups[event.group].view.frontier->role == FrontierGroupRole::Future &&
            (self.groups[event.group].initialQueueCompletion || self.groups[event.group].conditionalQueueCompletion) &&
            !event.controller && event.disposition == kTimelineDispositionApplied;
        valid = event.stop == nullptr && event.group != UINT32_MAX &&
            (event.source.frontier.kind == FrontierOperationKind::Entry ||
                typedQueueSource || typedQueueTarget || independentCompletion) && valid;
    }
#if !defined(HARKEN_RT_QUALIFICATION)
    if (valid && !self.queueFutureBeforeBucketClaim && self.SelectedLaneQueueProbe(continuation) != nullptr &&
        self.queueFutureValidatedHook != nullptr)
        self.queueFutureValidatedHook(self.queueFutureHookContext);
#endif
    valid = self.LaneVariableSourcesReady() && valid;
    if (valid) {
        for (std::uint32_t i = 0; i < self.groupCount; ++i)
            if (!self.pool->ClaimImmediateLaneFrontier(
                    self.groups[i].view.identity, &self.laneClaims[i])) {
                valid = false;
                break;
            }
    }
    if (valid) {
        for (std::uint32_t i = 0; i < self.groupCount; ++i) {
            auto& group = self.groups[i];
            if (group.view.frontier->role != FrontierGroupRole::Coordinator &&
                group.view.frontier->role != FrontierGroupRole::Future) continue;
            if (!group.view.lease->TryClaim()) {
                valid = false;
                break;
            }
        }
    }
    #if !defined(HARKEN_RT_QUALIFICATION)
    if (valid && self.queueFutureBeforeBucketClaim &&
        self.SelectedLaneQueueProbe(continuation) != nullptr && self.queueFutureClaimedHook != nullptr)
        self.queueFutureClaimedHook(self.queueFutureHookContext);
    #endif
    if (valid) {
        ImmediateLaneBucketClaimReceipt receipt{};
        valid = claimBucket(claimContext, &receipt);
        if (valid && continuation) {
            assert(receipt.Slot() == laneSlot &&
                receipt.Generation() == laneGeneration &&
                lane->ValidateClaimReceipt(receipt, bucket));
            for (std::uint32_t index = 0; index < self.groupCount;
                 ++index)
                assert(self.pool->ValidateImmediateLaneGroupClaim(
                    self.groups[index].view.identity,
                    self.groups[index].view.lease, receipt));
        } else if (valid) {
            valid = receipt.Slot() == laneSlot &&
                receipt.Generation() == laneGeneration &&
                lane->ValidateClaimReceipt(receipt, bucket);
            for (std::uint32_t index = 0; valid && index < self.groupCount;
                  ++index)
                valid = self.pool->ValidateImmediateLaneGroupClaim(
                    self.groups[index].view.identity,
                    self.groups[index].view.lease, receipt);
        }
#if !defined(HARKEN_RT_QUALIFICATION)
        if (valid && !self.queueFutureBeforeBucketClaim && self.SelectedLaneQueueProbe(continuation) != nullptr &&
            self.ProbeLaneReceipt(receipt, bucket) && self.queueFutureClaimedHook != nullptr)
            self.queueFutureClaimedHook(self.queueFutureHookContext);
#endif
    }
    if (valid) {
        for (std::uint32_t index = 0; index < coordinatorCount; ++index)
            Impl::ApplyEntry(&self.groups[self.order[index].index]);
        for (std::uint32_t i = 0; i < self.groupCount; ++i)
            if (self.groups[i].view.frontier->role == FrontierGroupRole::Future)
                self.ApplyLaneIndependentGroup(self.groups[i]);
        for (std::uint32_t i = 0; i < self.groupCount; ++i) {
            auto& group = self.groups[i];
            if (group.view.frontier->role == FrontierGroupRole::Coordinator) {
                const bool marked = group.view.lease->MarkApplied();
                assert(marked);
                (void)marked;
            }
        }
    } else {
        for (std::uint32_t i = 0; i < self.groupCount; ++i) {
            auto& group = self.groups[i];
            if (group.view.frontier->role != FrontierGroupRole::Coordinator &&
                group.view.frontier->role != FrontierGroupRole::Future) continue;
            const auto state = group.view.lease->Capture().state;
            if (state == AudioSliceState::SliceClaimed ||
                state == AudioSliceState::SliceClaimedWithInvalidation)
                (void)group.view.lease->AbortClaimedBeforeApply(
                    AudioSliceInvalidateReason::Cancel);
            else
                (void)group.view.lease->Invalidate(
                    AudioSliceInvalidateReason::Cancel);
        }
    }

#if !defined(HARKEN_RT_QUALIFICATION)
    if (valid) self.ProbeLaneApplied(continuation);
#endif
    for (std::uint32_t i = 0; i < self.groupCount; ++i) {
        auto& group = self.groups[i];
        if (group.view.frontier->role == FrontierGroupRole::Coordinator &&
            group.audioWriter) {
            const auto& binding = *group.view.frontier;
            const auto reason = valid ? FrontierReceiptReason::None :
                group.failure == FrontierReceiptReason::None
                    ? FrontierReceiptReason::Cancelled : group.failure;
            const bool finished = group.activation->FinishAudio(binding.entry,
                valid ? FrontierReceiptOutcome::Applied :
                    FrontierReceiptOutcome::DefinitivelyNotApplied,
                reason, self.quantum + 1u,
                UINT32_MAX,
                group.cutoff);
            assert(finished);
            (void)finished;
        }
        if (group.view.frontier->role == FrontierGroupRole::EntryMember ||
            group.view.frontier->role == FrontierGroupRole::Future) {
            group.sideProof.Release();
            group.conditionalProof.Release();
            group.transitionProof.Release();
            group.queueCompletionProof.Release();
        }
        if (self.laneClaims[i].Valid())
            (void)self.pool->ReleaseImmediateLaneFrontier(&self.laneClaims[i]);
    }
    for (std::uint32_t i = 0; i < self.completionCount; ++i)
        self.completionProofs[i].Release();
    self.completionCount = 0;
    self.deferredStartCount = 0;
    for (std::uint32_t i = 0; i < self.eventCount; ++i) {
        auto& event = self.events[i];
        if (valid) self.ReleaseProofs(event);
        else self.Reject(event, kTimelineDispositionArmFailed);
    }
    self.laneMode = false;
    self.immediateLaneBucket = nullptr;
    return valid;
}

std::uint8_t FrontierTimelineFinalizer::EventDisposition(const ConsumedEvent& source) const noexcept {
    const auto& self = *impl_;
    for (std::uint32_t i = 0; i < self.eventCount; ++i) {
        const auto& event = self.events[i];
        if (event.stop == nullptr && event.source.txnSlot == source.txnSlot &&
            event.source.transactionId == source.transactionId && event.source.rowSequence == source.rowSequence)
            return event.disposition;
    }
    return kTimelineDispositionProtocolViolation;
}

std::uint64_t FrontierTimelineFinalizer::StorageBytes() const noexcept {
    const auto& self = *impl_;
    return sizeof(Impl) + self.events.RequestedBytes() + self.order.RequestedBytes() +
        self.stagedLaneStarts.RequestedBytes() +
        static_cast<std::uint64_t>(self.participantCapacity) * sizeof(DecisionParticipantRef) +
        static_cast<std::uint64_t>(self.completionCapacity) * sizeof(TimelineArmTable::BoundAudioProof) +
        self.groups.RequestedBytes() +
        self.laneClaims.RequestedBytes() +
        self.pendingEvents.RequestedBytes() + self.pendingGroups.RequestedBytes();
}

} // namespace harken
