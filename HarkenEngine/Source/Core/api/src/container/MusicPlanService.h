#pragma once

#include "harken/core/MusicProgram.h"
#include "harken/media/MusicMedia.h"

#include <optional>
#include <span>

namespace harken {
struct Engine;
struct EngineActionPlayScratch;
struct EngineMusicLeaf;
struct EngineMusicTree;
struct EngineScheduleAggregateChild;
struct EnginePlayableServiceRow;
struct KnownCompletionFactsV1;
struct TimelineSemanticTarget;
class ResolvedPlayablePropertyCutStorageV1;
}

namespace harken_api {

struct ContainerPreparationContext;
struct ImmediateActionPlan;

VnResult ControlMusicAction(harken::Engine& engine, const VnMusicActionControlV1& desc,
    VnMusicActionStatusV1& status, std::uint64_t blocks) noexcept;

VnResult ReserveInitialMusicAudio(ImmediateActionPlan& plan) noexcept;
void CommitInitialMusicAudio(ImmediateActionPlan& plan) noexcept;
void ObserveMusicAudio(harken::Engine& engine) noexcept;
std::uint64_t IncludeCommittedMusicStart(const harken::Engine& engine, std::uint64_t through) noexcept;
std::uint64_t LimitMusicStartPublication(const harken::Engine& engine, std::uint64_t through) noexcept;
std::uint64_t FirstWritableMusicFrame(const harken::Engine& engine) noexcept;
std::uint64_t RetryMusicInstallFrame(const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& parent, const harken::EngineScheduleAggregateChild& child,
    std::uint64_t start) noexcept;
bool EarlierMusicNeedsCapacity(const harken::Engine& engine, std::uint64_t frame,
    std::uint32_t voices, bool needsStream) noexcept;
bool MusicHoldsAllVoicesThrough(const harken::Engine& engine, std::uint64_t frame) noexcept;
std::uint64_t MusicPublicationCutoff(harken::Engine& engine, std::uint64_t observed,
    std::uint64_t requested) noexcept;
void StopMusicTree(harken::Engine& engine, harken::EnginePlayableServiceRow& row, bool fade) noexcept;
VnResult AdvanceMusicTree(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t frame, bool cancelling) noexcept;
VnResult PublishMusicTree(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t frame) noexcept;
bool MusicTreeFinished(harken::EnginePlayableServiceRow& row, std::uint64_t frame) noexcept;
bool MusicExitExpected(const harken::EngineMusicLeaf& leaf) noexcept;
std::optional<std::uint64_t> MusicSegmentBoundary(const harken::EnginePlayableServiceRow& row,
    std::uint32_t rate, harken::ActionQuantizeTimingV1 timing, std::uint64_t after) noexcept;

enum class StreamSlotUse { None, Acquire, AlreadyHeld };

struct MusicCapacityClaims {
    std::uint32_t voices{};
    std::uint32_t streams{};
};

// Include staged trees only for the final capacity check of their own Action.
MusicCapacityClaims OutstandingMusicClaims(const harken::Engine& engine,
    std::span<harken::EngineMusicTree* const> staged = {}) noexcept;

VnResult CheckPostponedMusicCapacity(const harken::Engine& engine,
    const harken::KnownCompletionFactsV1& incoming, std::uint64_t start, StreamSlotUse stream,
    const harken::music::MusicInstallScope* music) noexcept;

VnResult PrepareMusicTree(ContainerPreparationContext& context,
    const harken::music::ResolvedNode& node, harken::EngineActionPlayScratch& scratch) noexcept;
const harken::ResolvedPlayablePropertyCutStorageV1* PreparedMusicPath(
    const harken::EngineMusicLeaf& leaf, const harken::PlayableRefV1& sound) noexcept;
void BindMusicInstallation(harken::EngineMusicLeaf& leaf, harken::TimelineSemanticTarget& target,
    std::optional<harken::music::MusicInstallScope>& scope) noexcept;

} // namespace harken_api
