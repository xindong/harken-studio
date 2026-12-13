#include "PlaybackCompletion.h"

#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../CallbackByteSource.h"
#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../action/ActionStop.h"
#include "../container/QueuePlayback.h"
#include "../container/QueueResources.h"
#include "PlaybackCancellation.h"
#include "PlaybackVisit.h"

#include <algorithm>

namespace harken_api {

bool CaptureRetiringGroupTombstones(PlaybackVisit& visit,
        harken::ArmGroupToken group,
        std::uint32_t memberCount,
        harken::ArmGroupSnapshot* out) noexcept {
    auto& engine = visit.engine;
    auto& row = visit.row;

        if (!group.Valid() || out == nullptr ||
            !engine.armGroups.Capture(group, out) ||
            !QueueArrivalGroupParentMatches(row, out->parent) ||
            out->memberCount != memberCount) {
            return false;
        }
        if (out->state != harken::ArmGroupState::Retiring &&
            !engine.armGroups.BeginRetire(group)) {
            return false;
        }
        for (std::uint16_t index = 0; index < out->memberCount; ++index) {
            harken::ArmGroupMemberSnapshot member{};
            if (!engine.armGroups.CaptureMember(group, index, &member)) return false;
            harken::TimelineArmObservation observation{};
            if (engine.timelineArms.Observe(member.token,
                                            &observation) &&
                observation.state == harken::ArmState::Tombstoned) {
                (void)engine.armGroups.Tombstone(
                    group, member.token,
                    std::max<std::uint64_t>(
                        1u, observation.tombstoneAudioSequence));
            }
        }
        return engine.armGroups.Capture(group, out) &&
            out->state == harken::ArmGroupState::Retiring &&
            out->memberCount == memberCount;
    }

bool RecordQueueArrivalTombstone(PlaybackVisit& visit, harken::TimelineArmToken arm,
                       const harken::TimelineArmObservation& observation) noexcept {
    auto& engine = visit.engine;
    auto& row = visit.row;

        RecordDecisionMemberTombstone(engine, arm, observation);
        if (!row.queueArrivalDecision.Valid()) {
            return true;
        }
        harken::ArmGroupSnapshot group{};
        if (!row.HasFeatureArrays() || !row.QueuePayload().queueArrivalArmGroup.Valid() ||
            !engine.armGroups.Capture(
                row.QueuePayload().queueArrivalArmGroup, &group)) {
            return false;
        }
        if (group.state != harken::ArmGroupState::Retiring &&
            !engine.armGroups.BeginRetire(
                row.QueuePayload().queueArrivalArmGroup)) {
            return false;
        }
        (void)engine.armGroups.Tombstone(
            row.QueuePayload().queueArrivalArmGroup, arm,
            std::max<std::uint64_t>(
                1u, observation.tombstoneAudioSequence));
        return true;
    }

bool StageFinalQueueOccurrence(PlaybackVisit& visit) noexcept {
    auto& engine = visit.engine;
    auto& row = visit.row;
    auto& observedAudioSequence = visit.observedAudioSequence;

        if (!row.queueMode || !row.queueNaturalEnd ||
            row.queueFinalSourceTombstoned) {
            return false;
        }
        if (!ReconcileQueueFrontier(engine, row, observedAudioSequence, row.queueAbortRequested)) return false;
        if (row.HasFeatureArrays() && row.QueuePayload().queueRetiringOccurrence.generation != 0) {
            if ((row.QueuePayload().queueRetiringOwner.kind != harken::CompletionOwnerKind::None &&
                 !engine.timelineOccurrences.CompletionOwnerReleaseFencePassed(
                     row.QueuePayload().queueRetiringOccurrence, observedAudioSequence)) ||
                !TryReleaseOccurrenceAfterFence(engine, row.QueuePayload().queueRetiringOccurrence, observedAudioSequence))
                return false;
            row.QueuePayload().queueRetiringOwner = {};
        }
        if (row.HasFeatureArrays() && row.QueuePayload().queueCurrentOccurrence.generation != 0) {
            harken::CompletionOwnerRef owner{};
            if (engine.timelineOccurrences.CaptureCompletionOwner(row.QueuePayload().queueCurrentOccurrence, &owner) &&
                owner.kind != harken::CompletionOwnerKind::None) {
                const auto render = engine.ledger.OwnerForRender(row.renderHandle);
                if ((render.live && !engine.ledger.ClearCompletionMutationExact(
                        render.ledgerSlot, {row.QueuePayload().queueCurrentOccurrence, owner})) ||
                    !engine.timelineOccurrences.ClearCompletionOwnerExact(row.QueuePayload().queueCurrentOccurrence, owner))
                    return false;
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
            row.QueuePayload().queueRetiringOccurrence = row.QueuePayload().queueCurrentOccurrence;
            row.QueuePayload().queueRetiringOwner = {};
            row.QueuePayload().queueCurrentOccurrence = {};
            row.QueuePayload().queueCurrentCompletion = {};
        }
        if (row.queueResumePosition) {
            if (row.queueAbortRequested) {
                harken::EffectiveQueueState effective{};
                harken::QueueCheckpointImage checkpoint{};
                if (engine.queueInstances.ResolveEffective(
                        row.queueInstance, &effective)) {
                    checkpoint.effective = effective;
                    checkpoint.randomSeed = row.QueueRandomSeed();
                    checkpoint.randomSeedValid =
                        row.queueRandomSeedValid;
                    checkpoint.replayCurrent = true;
                    (void)engine.StoreOriginalQueueCheckpoint(
                        row.queueInstance, row.QueueCheckpointKey(), checkpoint);
                }
            } else {
                (void)engine.queueCheckpoints.Clear(
                    row.QueueCheckpointKey());
            }
        }
        row.queueFinalSourceTombstoned = true;
        return true;
    }

} // namespace harken_api
