#ifndef HARKEN_CORE_DETAIL_MUSIC_PATH_H
#define HARKEN_CORE_DETAIL_MUSIC_PATH_H

#include "harken/core/MusicProgram.h"

namespace harken::music {

// Size one planned path, including the root's inherited property rows.
// ResolveMusic still verifies each selected child, occurrence and clip.
U64 MusicPathRows(const PackPlaybackView&, const PlayableRefV1& root, RowsView<MusicPathStep>) noexcept;

} // namespace harken::music

#endif
