#ifndef HARKEN_CORE_DETAIL_MUSIC_PATH_H
#define HARKEN_CORE_DETAIL_MUSIC_PATH_H

#include "harken/core/MusicProgram.h"

namespace harken { struct PlayablePropertyPayloadViewV1; }

namespace harken::music {

Count OccurrenceLoop(Count initial, const PlayablePropertyPayloadViewV1&) noexcept;

// The final Sound is resolved in the supplied leaf view. Each path step is
// validated against the closure that owns its parent and occurrence payload.
struct MusicPathSources {
    const void* context = nullptr;
    const PackPlaybackView* (*find)(const void*, U64 token) noexcept = nullptr;
};

// Size one planned path, including the root's inherited property rows.
// ResolveMusic still verifies each selected child, occurrence and clip.
U64 MusicPathRows(const PackPlaybackView&, const PlayableRefV1& root, RowsView<MusicPathStep>) noexcept;
U64 MusicPathRows(const PackPlaybackView&, const PlayableRefV1& root, RowsView<MusicPathStep>,
                  const MusicPathSources&) noexcept;
VnResult ResolveQueueLoop(const PackPlaybackView&, const ResolvedNode&, const MusicPathStep* parent,
                          Count& out, const MusicPathSources&) noexcept;

} // namespace harken::music

#endif
