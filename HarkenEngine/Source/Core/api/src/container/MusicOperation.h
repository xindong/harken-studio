#pragma once

#include "MusicRuntime.h"
#include "harken/core/detail/MusicSelectionRecovery.h"

namespace harken_api {

VnResult PublishMusicReplacement(harken::Engine& engine,
    const std::vector<harken::EngineMusicTree*>& trees,
    std::span<const harken::music::MusicAudioStop> stops, std::uint64_t at) noexcept;
void ActivateMusicTree(harken::EngineMusicTree& tree) noexcept;
void StopMusicOperation(harken::EngineMusicOperation& op, std::uint64_t frame, std::uint64_t fadeLimit) noexcept;
VnResult PrepareMusicSeek(harken::Engine& engine, harken::EngineMusicTree& old, harken::MusicSeekRoot& root,
    harken::music::SelectionHistory& history, std::int64_t position, std::uint64_t at, bool& waiting);
VnResult MaterializeMusicSeek(harken::Engine& engine, harken::MusicSeekRoot& root,
    harken::EnginePlayableServiceRow& row, std::uint64_t at, bool paused);
void ServiceMusicControls(harken::Engine& engine) noexcept;

VnResult AppendMusicGain(harken::EngineMusicOperation& operation, std::size_t binding,
    const harken::music::GainWindow& window, std::uint32_t curveId, bool reversible);
VnResult StageMusicOperations(harken::EngineMusicTree& tree, std::uint64_t now, std::uint64_t writable,
    std::vector<harken::music::MusicAudioOperation*>& pending);
std::vector<harken::music::detail::PublishedStart> PublishedMusicStarts(harken::EngineMusicSession& session);
inline bool MatchesMusicDraw(const harken::music::Event& event, const harken::music::SelectionTicket& draw) noexcept {
    return event.instance == draw.instance && event.attempt == draw.attempt && event.frame == draw.start;
}
bool HasPendingMusicDraw(const harken::music::Event& event, const harken::music::SelectionHistory& history) noexcept;
bool HasPendingMusicStart(harken::EngineMusicTree& tree, const harken::music::SelectionHistory& history,
    bool closing) noexcept;
void ReleaseMusicHistory(harken::EngineMusicTree& tree, harken::music::SelectionHistory& history) noexcept;
VnResult ReserveMusicHistory(const harken::music::TreePlan& plan, harken::music::SelectionHistory& history);
bool MusicLeafIncluded(const harken::music::TreePlan& plan, const harken::music::PlannedLeaf& leaf,
    std::uint64_t through) noexcept;

} // namespace harken_api
