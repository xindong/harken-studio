#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../container/QueueContinuation.h"
#include "../container/VariableRetargetPlan.h"
#include "../playback/ChildHandoff.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/VoiceInstallPlan.h"
#include "../playback/VoicePublication.h"
#include "LeafPreparation.h"
#include "MaterializedSchedule.h"

namespace harken_api {

template<class World>
harken::PlayableStartStatus CaptureScheduleLeafStart(
    harken::Engine& engine, const World& world,
    const harken::PlayableRefV1& root,
    const MaterializedScheduleLeaf& materialized,
    const harken::PackPartitionLease* leaseOrNull,
    harken::CapturedTimelineVoiceInstall* out) noexcept {
    if (out == nullptr || materialized.selectionCount == 0 ||
        (materialized.endOffsetFrames != UINT64_MAX &&
         materialized.endOffsetFrames < materialized.startOffsetFrames) ||
        engine.playablePropertyCutScratch.Resolve(
            world, root, materialized.selectedOrdinals.data(),
            materialized.selectionCount, materialized.pathTrackIds.data()) !=
            harken::ResolvedPlayablePropertyCutStatusV1::Ok)
        return harken::PlayableStartStatus::InvalidInput;
    const auto& cut = engine.playablePropertyCutScratch.View();
    if (!SamePlayableRef(cut.leaf, materialized.leaf))
        return harken::PlayableStartStatus::InvalidInput;
    harken::TimelineSemanticTarget target{};
    target.programSemanticFingerprint = root.expectedProgramSemanticFingerprint;
    target.subjectId = cut.leaf.stableId;
    target.occurrenceOrdinal = materialized.selectedOrdinals[materialized.selectionCount - 1u];
    const auto duration = materialized.endOffsetFrames == UINT64_MAX ? UINT64_MAX :
        materialized.endOffsetFrames - materialized.startOffsetFrames;
    return CaptureTimelineVoiceInstallFromCut(
        engine, cut, leaseOrNull, true, target, out, duration, materialized.sourceOutputOffsetFrames,
        materialized.pathTrackIds[materialized.selectionCount - 1u] != VnObjectId{});
}

template <typename WorldView>
harken::PlayableStartStatus CaptureVariableControlRetargetLeafStarts(
    harken::Engine& engine, const WorldView& world,
    const harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& program,
    const MaterializedScheduleSet& schedule,
    std::span<harken::CapturedTimelineVoiceInstall> captures,
    std::uint64_t baseStartFrame) noexcept {
    if (captures.size() != schedule.leafCount)
        return harken::PlayableStartStatus::InvalidInput;
    for (std::uint32_t index = 0; index < schedule.leafCount; ++index) {
        PreparedScheduleLeafStart prepared{};
        const auto status = BuildVariableControlScheduleLeafStart(
            engine, world, row, schedule.leaves[index], &prepared);
        if (status != harken::PlayableStartStatus::Accepted) return status;
        if (prepared.startOffsetFrames > UINT64_MAX - baseStartFrame)
            return harken::PlayableStartStatus::InvalidInput;
        const auto clipStatus = LimitInheritedNaturalClipDuration(engine, &row, row.ownerInstance,
            baseStartFrame + prepared.startOffsetFrames, &prepared.voice.authoredDurationFrames);
        if (clipStatus == harken::NaturalClipStartStatus::Invalid ||
            clipStatus == harken::NaturalClipStartStatus::Ended)
            return harken::PlayableStartStatus::InvalidInput;
        prepared.voice.target.programSemanticFingerprint = program.programSemanticFingerprint;
        prepared.voice.target.subjectId = prepared.leaf.stableId;
        prepared.voice.target.occurrenceOrdinal = prepared.occurrenceOrdinal;
        const auto captured = CaptureTimelineVoiceInstall(prepared.voice, &captures[index]);
        if (captured != harken::PlayableStartStatus::Accepted) return captured;
    }
    return harken::PlayableStartStatus::Accepted;
}

} // namespace harken_api
