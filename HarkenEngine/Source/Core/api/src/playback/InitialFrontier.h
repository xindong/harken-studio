#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../action/ImmediatePlan.h"
#include "../container/TraversalPlan.h"
#include "../container/VariableSelection.h"
#include "../schedule/MaterializedSchedule.h"
#include "ChildHandoff.h"

namespace harken_api {

enum class SharedInitialFrontierStatus : std::uint8_t {
    Ok,
    ZeroWork,
    Capacity,
    Invalid,
    CapabilityUnavailable,
    EmitterRequired,
    RuntimeRecreateRequired,
};

QueueRootPlanStatus PrepareContainerMusicQueueRootPlan(harken::Engine& engine,
    const harken::ContainerProgramViewV3& program, const QueueRootPlanRequest& request,
    ContainerPreparationContext* context, harken::EngineActionPlayScratch* scratch,
    std::span<const std::uint32_t> localPrefix, QueueRootPlan* out,
    const harken::EngineScheduleAggregateChild* plannedChild = nullptr) noexcept;

struct SharedInitialFrontierRequest {
    QueueRootPlanRequest queue{};
    const std::uint32_t* selectionPrefix = nullptr;
    std::uint32_t selectionPrefixCount = 0;
    std::uint64_t sampleRate = 0;
    std::uint32_t maxKnownScheduleLeaves = 0;
    std::uint32_t maxTrackSegmentScheduleDepth = 0;
    std::uint64_t scheduleEndOffsetFrames = UINT64_MAX;
    ContainerPreparationContext* musicContext = nullptr;
    harken::EngineActionPlayScratch* musicScratch = nullptr;
};

struct SharedInitialFrontier {
    SharedInitialFrontierStatus status =
        SharedInitialFrontierStatus::CapabilityUnavailable;
    QueueRootPlan queue{};
    const harken::ContainerChildProgramViewV2* authoredChild = nullptr;
    harken::PlayableRefV1 current{};
    MaterializedScheduleSet schedule{};
    std::array<std::uint32_t, harken::kSelectionPathNodeCapacity>
        selectedOrdinals{};
    std::uint32_t selectionCount = 0;
    bool queueSelected = false;
    bool hasSchedule = false;
    bool dynamicSchedule = false;
    bool signalOnlyNoOverlap = false;
};

extern SharedInitialFrontier g_actionMaterialization;

extern MaterializedScheduleSet g_queueShapeProbe;

template <typename AuthorityView>
SharedInitialFrontierStatus MaterializeSharedInitialFrontierSchedule(
    const AuthorityView& view, const harken::PlayableRefV1& current,
    const harken::ContainerProgramViewV3* queueProgram,
    std::uint32_t queueChildOrdinal,
    const SharedInitialFrontierRequest& request,
    MaterializedScheduleSet* out, bool* dynamic = nullptr) noexcept {
    if (dynamic != nullptr) *dynamic = false;
    ScheduleMaterializeStatus status = ScheduleMaterializeStatus::Invalid;
    if (queueProgram != nullptr) {
        if constexpr (std::is_same_v<AuthorityView,
                                     harken::PackPlaybackView>) {
            status = MaterializeContainerChildSchedule(
                view, *queueProgram, queueChildOrdinal, request.sampleRate,
                request.maxKnownScheduleLeaves,
                request.maxTrackSegmentScheduleDepth, out);
        } else {
            status = MaterializeContainerChildSchedule(
                view, *queueProgram, queueChildOrdinal, request.sampleRate,
                out);
        }
    } else if constexpr (std::is_same_v<AuthorityView,
                                        harken::PackPlaybackView>) {
        status = MaterializeSchedule(
            view, current, request.sampleRate,
            request.maxKnownScheduleLeaves,
            request.maxTrackSegmentScheduleDepth, out);
    } else {
        status = MaterializeSchedule(view, current, request.sampleRate, out);
    }
    if (dynamic != nullptr) *dynamic = status == ScheduleMaterializeStatus::Dynamic;
    if (status == ScheduleMaterializeStatus::Capacity) {
        return SharedInitialFrontierStatus::Capacity;
    }
    if (status == ScheduleMaterializeStatus::Invalid) {
        return SharedInitialFrontierStatus::Invalid;
    }
    if ((status == ScheduleMaterializeStatus::Ok || status == ScheduleMaterializeStatus::ZeroWork) && out != nullptr) {
        LimitInitialScheduleToClipEnd(*out, request.scheduleEndOffsetFrames);
        if (out->leafCount == 0 && out->hasZeroWorkCompletion) return SharedInitialFrontierStatus::ZeroWork;
    }
    if (status == ScheduleMaterializeStatus::ZeroWork) {
        return SharedInitialFrontierStatus::ZeroWork;
    }
    if (status != ScheduleMaterializeStatus::Ok || out == nullptr ||
        out->leafCount == 0 ||
        out->leafCount > request.maxKnownScheduleLeaves) {
        return SharedInitialFrontierStatus::CapabilityUnavailable;
    }
    return SharedInitialFrontierStatus::Ok;
}

template <typename AuthorityView>
SharedInitialFrontierStatus PrepareSharedInitialFrontier(
    harken::Engine& engine, const AuthorityView& view,
    const harken::PlayableRefV1& current,
    const harken::ContainerProgramViewV3* queueProgram,
    const harken::ContainerChildProgramViewV2* authoredChild,
    const SharedInitialFrontierRequest& request,
    SharedInitialFrontier* out) noexcept {
    if (out == nullptr || request.sampleRate == 0 ||
        request.maxKnownScheduleLeaves == 0 ||
        request.maxKnownScheduleLeaves > harken::kMaxKnownScheduleLeaves ||
        request.maxTrackSegmentScheduleDepth == 0 ||
        request.maxTrackSegmentScheduleDepth >
            harken::kSelectionPathNodeCapacity ||
        request.selectionPrefixCount > harken::kSelectionPathNodeCapacity ||
        (request.selectionPrefixCount != 0 &&
         request.selectionPrefix == nullptr)) {
        return SharedInitialFrontierStatus::CapabilityUnavailable;
    }
    std::memset(out, 0, sizeof(*out));
    out->status = SharedInitialFrontierStatus::CapabilityUnavailable;
    out->current = current;
    out->authoredChild = authoredChild;
    out->selectionCount = request.selectionPrefixCount;
    if (request.selectionPrefixCount != 0) {
        std::copy_n(request.selectionPrefix, request.selectionPrefixCount,
                    out->selectedOrdinals.begin());
    }

    if (queueProgram != nullptr) {
        const QueueRootPlanStatus queueStatus = PrepareContainerMusicQueueRootPlan(
            engine, *queueProgram, request.queue, request.musicContext, request.musicScratch,
            {request.selectionPrefix, request.selectionPrefixCount}, &out->queue);
        if (queueStatus != QueueRootPlanStatus::Ok) {
            out->status = queueStatus == QueueRootPlanStatus::Capacity
                ? SharedInitialFrontierStatus::Capacity
                : queueStatus == QueueRootPlanStatus::EmitterRequired
                    ? SharedInitialFrontierStatus::EmitterRequired
                    : queueStatus ==
                              QueueRootPlanStatus::RuntimeRecreateRequired
                          ? SharedInitialFrontierStatus::
                                RuntimeRecreateRequired
                          : SharedInitialFrontierStatus::
                                CapabilityUnavailable;
            return out->status;
        }
        out->authoredChild = out->queue.frontier.selected;
        if (out->authoredChild == nullptr ||
            out->selectionCount >= out->selectedOrdinals.size()) {
            out->status = out->authoredChild == nullptr
                ? SharedInitialFrontierStatus::CapabilityUnavailable
                : SharedInitialFrontierStatus::Capacity;
            return out->status;
        }
        out->queueSelected = true;
        out->current = out->authoredChild->playable;
        out->selectedOrdinals[out->selectionCount++] =
            out->authoredChild->stableChildOrdinal;
    }
    if (out->authoredChild != nullptr) {
        const auto& timingHint = out->authoredChild->timingHint;
        if (timingHint.kind ==
            harken::ChildTimingHintKindV2::ScheduleReference) {
            std::uint64_t scheduleFingerprint = 0;
            if ((out->current.kind != harken::PlayableKindV1::Track &&
                 out->current.kind != harken::PlayableKindV1::Segment) ||
                !ResolveScheduleFingerprint(
                    view, out->current, &scheduleFingerprint) ||
                !SameScheduleKey(timingHint.payload.schedule, out->current,
                                 scheduleFingerprint)) {
                out->status =
                    SharedInitialFrontierStatus::CapabilityUnavailable;
                return out->status;
            }
        } else if (timingHint.kind ==
                   harken::ChildTimingHintKindV2::InlineSound) {
            if (out->current.kind != harken::PlayableKindV1::Sound) {
                out->status =
                    SharedInitialFrontierStatus::CapabilityUnavailable;
                return out->status;
            }
        } else if (timingHint.kind ==
                   harken::ChildTimingHintKindV2::Unknown) {
            if (queueProgram != nullptr) {
                if (queueProgram->queueSplice ==
                    harken::QueueSpliceV1::MarkerAligned) {
                    out->status =
                        SharedInitialFrontierStatus::CapabilityUnavailable;
                    return out->status;
                }
                out->signalOnlyNoOverlap = true;
            }
        } else {
            out->status = SharedInitialFrontierStatus::CapabilityUnavailable;
            return out->status;
        }
    }

    if (out->current.kind == harken::PlayableKindV1::Track ||
        out->current.kind == harken::PlayableKindV1::Segment) {
        out->status = MaterializeSharedInitialFrontierSchedule(
            view, out->current, queueProgram,
            out->queueSelected ? out->authoredChild->stableChildOrdinal : 0,
            request, &out->schedule, &out->dynamicSchedule);
        if (out->status == SharedInitialFrontierStatus::ZeroWork && out->schedule.hasZeroWorkCompletion)
            out->hasSchedule = true;
        if (out->status != SharedInitialFrontierStatus::Ok) {
            return out->status;
        }
        const std::uint32_t materializedPrefixCount =
            queueProgram != nullptr ? request.selectionPrefixCount
                                    : out->selectionCount;
        for (std::uint32_t index = 0; index < out->schedule.leafCount;
             ++index) {
            auto& leaf = out->schedule.leaves[index];
            if (materializedPrefixCount + leaf.selectionCount >
                leaf.selectedOrdinals.size()) {
                out->status = SharedInitialFrontierStatus::Capacity;
                return out->status;
            }
            std::move_backward(
                leaf.selectedOrdinals.begin(),
                leaf.selectedOrdinals.begin() + leaf.selectionCount,
                leaf.selectedOrdinals.begin() + leaf.selectionCount +
                    materializedPrefixCount);
            std::move_backward(
                leaf.pathTrackIds.begin(),
                leaf.pathTrackIds.begin() + leaf.selectionCount,
                leaf.pathTrackIds.begin() + leaf.selectionCount +
                    materializedPrefixCount);
            std::fill_n(leaf.pathTrackIds.begin(), materializedPrefixCount, VnObjectId{});
            if (materializedPrefixCount != 0) {
                std::copy_n(request.selectionPrefix,
                            materializedPrefixCount,
                            leaf.selectedOrdinals.begin());
            }
            leaf.selectionCount += materializedPrefixCount;
        }
        out->hasSchedule = true;
    } else if (out->current.kind != harken::PlayableKindV1::Sound &&
               out->current.kind != harken::PlayableKindV1::Container) {
        out->status = SharedInitialFrontierStatus::CapabilityUnavailable;
        return out->status;
    }
    out->status = SharedInitialFrontierStatus::Ok;
    return out->status;
}

ScheduleMaterializeStatus MaterializeVariableControlSoundChildSchedule(
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal,
    MaterializedScheduleSet* out) noexcept;

ScheduleMaterializeStatus MaterializeVariableControlSoundChildSchedule(
    const harken::PackPlaybackView& world,
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal, std::uint64_t sampleRate,
    MaterializedScheduleSet* out) noexcept;

const harken::ContainerProgramViewV3* FindVariableControlNestedContainer(
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& ref) noexcept;

const harken::ContainerProgramViewV3* FindVariableControlNestedContainer(
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& ref) noexcept;

VnObjectId PlayableWorldProjectId(const harken::PlayableWorldViewV1& world) noexcept;

VnObjectId PlayableWorldProjectId(const harken::PackPlaybackView& world) noexcept;

std::uint64_t VariableControlWorldGeneration(
    const harken::PlayableWorldViewV1& world,
    const harken::PackPartitionLease*) noexcept;

std::uint64_t VariableControlWorldGeneration(
    const harken::PackPlaybackView& world,
    const harken::PackPartitionLease* packLease) noexcept;

void BindVariableControlWorldAuthority(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::PlayableWorldViewV1& world) noexcept;

void BindVariableControlWorldAuthority(
    harken::Engine&,
    harken::EnginePlayableServiceRow& row,
    const harken::PackPlaybackView&) noexcept;

ScheduleMaterializeStatus MaterializeVariableControlDiscreteSchedule(
    const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal,
    std::uint64_t sampleRate,
    MaterializedScheduleSet* out) noexcept;

ScheduleMaterializeStatus MaterializeVariableControlDiscreteSchedule(
    const harken::PackPlaybackView& world,
    const harken::ContainerProgramViewV3& program,
    std::uint32_t childStableOrdinal,
    std::uint64_t sampleRate,
    MaterializedScheduleSet* out) noexcept;

} // namespace harken_api
