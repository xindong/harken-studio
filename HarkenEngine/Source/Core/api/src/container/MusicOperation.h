#pragma once

#include "MusicRuntime.h"

namespace harken_api {

VnResult AppendMusicGain(harken::EngineMusicOperation& operation, std::size_t binding,
    const harken::music::GainWindow& window, std::uint32_t curveId, bool reversible);
VnResult StageMusicOperations(harken::EngineMusicTree& tree, std::uint64_t now,
    std::vector<harken::music::MusicAudioOperation*>& pending);
void ReleaseMusicHistory(harken::EngineMusicTree& tree, harken::music::SelectionHistory& history) noexcept;
VnResult ReserveMusicHistory(const harken::music::TreePlan& plan, std::uint64_t through,
    harken::music::SelectionHistory& history);
bool MusicLeafIncluded(const harken::music::TreePlan& plan, const harken::music::PlannedLeaf& leaf,
    std::uint64_t through) noexcept;

} // namespace harken_api
