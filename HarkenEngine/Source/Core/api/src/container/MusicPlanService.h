#pragma once

#include "harken/core/MusicProgram.h"
#include "harken/media/MusicMedia.h"

#include <optional>

namespace harken {
struct Engine;
struct EngineActionPlayScratch;
struct EngineMusicLeaf;
struct EnginePlayableServiceRow;
struct KnownCompletionFactsV1;
struct TimelineSemanticTarget;
class ResolvedPlayablePropertyCutStorageV1;
}

namespace harken_api {

struct ContainerPreparationContext;

VnResult PrepareMusicTree(ContainerPreparationContext& context,
    const harken::music::ResolvedNode& node, harken::EngineActionPlayScratch& scratch) noexcept;
const harken::ResolvedPlayablePropertyCutStorageV1* PreparedMusicPath(
    const harken::EngineMusicLeaf& leaf, const harken::PlayableRefV1& sound) noexcept;
const harken::KnownCompletionFactsV1& PreparedMusicSource(const harken::EngineMusicLeaf& leaf) noexcept;
void BindMusicInstallation(harken::EngineMusicLeaf& leaf, harken::TimelineSemanticTarget& target,
    std::optional<harken::music::MusicInstallScope>& scope) noexcept;

} // namespace harken_api
