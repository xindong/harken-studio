#ifndef HARKEN_CORE_DETAIL_MUSIC_PROGRAM_INSTALL_H
#define HARKEN_CORE_DETAIL_MUSIC_PROGRAM_INSTALL_H

#include "harken/core/PackComposition.h"

namespace harken::music {
// Called after dependency and replica validation, before the owner store is frozen.
VnResult BuildMusicIndex(PackComposition::PublishedView&, PackPlaybackOwnerStore&);
// Validate the resolved clocks at the actual mix rate before activation.
VnResult ValidateMusicTiming(const PackComposition::PublishedView&, U32 mixRate) noexcept;
}

#endif
