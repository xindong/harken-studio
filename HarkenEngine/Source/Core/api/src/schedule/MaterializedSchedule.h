#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../container/TraversalPlan.h"
#include "../playback/ChildHandoff.h"
#include "../playback/PreparationContracts.h"

namespace harken_api {

struct OrdinarySuccessorPath {
    harken::PlayableRefV1 root{};
    std::array<std::uint32_t, harken::kSelectionPathNodeCapacity> ordinals{};
    std::array<VnObjectId, harken::kSelectionPathNodeCapacity> tracks{};
    std::array<harken::SelectionPathNodeV1, harken::kSelectionPathNodeCapacity> nodes{};
    std::uint32_t count = 0;
    const harken::SelectionSeedProbeCopyV1* seed = nullptr;
};

bool BuildOrdinarySuccessorPath(harken::Engine& engine,
    const harken::EnginePlayableServiceRow& row, const std::uint32_t* ordinals,
    const harken::SelectionPathNodeV1* nodes, std::uint32_t count,
    OrdinarySuccessorPath& out) noexcept;

bool CaptureInheritedNaturalClipDeadline(
    harken::Engine& engine, const harken::EnginePlayableServiceRow* service,
    harken::PlayableInstanceHandle instance, harken::EngineNaturalClipDeadline* out,
    const harken::EngineActionPlayScratch* privateScheduleOwner) noexcept;

harken::PlayableInstanceHandle PublicPlayableInstance(
    const harken::EnginePlayableServiceRow& row) noexcept;

const harken::ContainerChildProgramViewV2* FindQueueChild(
    const harken::ContainerProgramViewV3& program,
    std::uint32_t stableChildOrdinal) noexcept;

enum class QueueProgramResolveStatus : std::uint8_t {
    Ok = 0,
    WorldReplaced = 1,
    Invalid = 2,
};

harken::TrackProgramHandleV1 FindTrackSchedule(
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& root) noexcept;

harken::SegmentProgramHandleV1 FindSegmentSchedule(
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& root) noexcept;

harken::TrackProgramHandleV1 FindTrackSchedule(
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& root) noexcept;

harken::SegmentProgramHandleV1 FindSegmentSchedule(
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& root) noexcept;

enum class ScheduleMaterializeStatus : std::uint8_t {
    Ok = 0,
    ZeroWork = 1,
    Capacity = 2,
    Invalid = 3,
    Dynamic = 4,
};

struct MaterializedScheduleLeaf {
    harken::PlayableRefV1 leaf{};
    std::uint64_t sourceOutputOffsetFrames = 0;
    std::uint64_t startOffsetFrames = 0;
    std::uint64_t endOffsetFrames = UINT64_MAX;
    std::array<std::uint32_t, harken::kSelectionPathNodeCapacity>
        selectedOrdinals{};
    std::array<VnObjectId, harken::kSelectionPathNodeCapacity>
        pathTrackIds{};
    std::uint32_t selectionCount = 0;
    std::uint32_t stableLeafOrdinal = 0;
    std::uint32_t frontierPolicyIndex = UINT32_MAX;
};

struct MaterializedScheduleCompletion {
    std::uint64_t zeroWorkCompletionOffsetFrames = 0;
    bool hasZeroWorkCompletion = false;
};

struct MaterializedScheduleSet : MaterializedScheduleCompletion {
    std::array<MaterializedScheduleLeaf, 64> leaves{};
    std::uint32_t leafCount = 0;
};

bool CanContinueSameProgramQueueSource(
    const MaterializedScheduleSet& materialized) noexcept;

void RecordZeroWorkCompletion(MaterializedScheduleCompletion* out,
                              std::uint64_t completionOffsetFrames) noexcept;

void LimitInitialScheduleToClipEnd(MaterializedScheduleSet& schedule,
    std::uint64_t endOffset) noexcept;

bool ResolveZeroWorkCompletionFrame(
    const MaterializedScheduleCompletion& materialized, std::uint64_t baseStartFrame,
    std::uint64_t* out) noexcept;

harken::NaturalClipStartStatus BoundScheduleToNaturalClip(
    harken::Engine& engine, const harken::EnginePlayableServiceRow& service,
    std::uint64_t baseStartFrame, MaterializedScheduleSet& schedule,
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr) noexcept;

void RefreshVariableControlZeroWorkCompletion(
    harken::EnginePlayableServiceRow& row) noexcept;

bool SameScheduleKey(const harken::TrackSegmentScheduleKeyV1& key,
                     const harken::PlayableRefV1& playable,
                     std::uint64_t fingerprint) noexcept;

bool ResolveScheduleFingerprint(
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& playable,
    std::uint64_t* out) noexcept;

bool ResolveScheduleFingerprint(
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& playable,
    std::uint64_t* out) noexcept;

bool SchedulePathLess(const MaterializedScheduleLeaf& a,
                      const MaterializedScheduleLeaf& b) noexcept;

const harken::ContainerProgramViewV3* FindVariableControlNestedContainer(
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& ref) noexcept;

const harken::ContainerProgramViewV3* FindVariableControlNestedContainer(
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& ref) noexcept;

std::uint32_t ReadPlayableLoopCount(
    const harken::PlayableWorldViewV1& world,
    VnObjectId stableId) noexcept;

std::uint32_t ReadPlayableLoopCount(
    const harken::PackPlaybackView& world,
    VnObjectId stableId,
    harken::playableproperties::ContentPropertyKindV1 kind =
        harken::playableproperties::ContentPropertyKindV1::Container) noexcept;

void RecordZeroWorkCompletion(harken::EngineScheduleAggregateState* out,
                             std::uint64_t completionOffsetFrames) noexcept;

enum class QueueContinuationPrepareStatus : std::uint8_t {
    Prepared = 0,
    Deferred = 1,
    Failed = 2,
    NaturalEnd = 3,
};

QueueContinuationPrepareStatus PrepareQueueContinuation(
    harken::Engine& engine, const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    harken::EnginePlayableServiceRow& row,
    harken::RetiredQueueSourceProof retiredSource) noexcept;

QueueContinuationPrepareStatus PrepareQueueContinuation(
    harken::Engine& engine, const harken::PlayableWorldViewV1& world,
    const harken::ContainerProgramViewV3& program,
    harken::EnginePlayableServiceRow& row,
    harken::RetiredQueueSourceProof retiredSource) noexcept;

bool PrepareImmediateActionQueueInstance(
    harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch,
    harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& initial,
    const harken::EffectiveQueueState& resetInitial,
    bool hasContinuation,
    std::uint32_t currentChildOrdinal,
    const harken::PlayableRefV1& selectedPlayable,
    harken::PlayableInstanceHandle ownerInstance,
    std::uint64_t ownerScheduleEpoch,
    std::uint64_t worldGeneration,
    std::uint64_t emitter, bool signalOnlyNoOverlap, bool prepareTerminalOccurrence,
    QueueActionInitialization action) noexcept;

ScheduleMaterializeStatus MaterializeSchedule(
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& root,
    std::uint64_t sampleRate,
    MaterializedScheduleSet* out) noexcept;

ScheduleMaterializeStatus MaterializeSchedule(
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& root,
    std::uint64_t sampleRate,
    std::uint32_t maxKnownScheduleLeaves,
    std::uint32_t maxTrackSegmentScheduleDepth,
    MaterializedScheduleSet* out) noexcept;

} // namespace harken_api
