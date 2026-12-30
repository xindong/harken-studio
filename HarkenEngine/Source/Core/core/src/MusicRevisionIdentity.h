#ifndef HARKEN_MUSIC_REVISION_IDENTITY_H
#define HARKEN_MUSIC_REVISION_IDENTITY_H

#include "harken/core/MusicProgram.h"

namespace harken::music {

// Compare placement separately from content. Editing a row, rule, clip or
// tempo does not change the parent or the Segment that owns the stem.
inline bool SameMusicPlacement(const ResolvedNode& before, const ResolvedNode& after) noexcept {
    return before && after && before.handle->self.kind == after.handle->self.kind &&
        before.handle->self.stableId == after.handle->self.stableId &&
        before.handle->parent == after.handle->parent && before.role == after.role &&
        (before.segmentContext == nullptr) == (after.segmentContext == nullptr) &&
        (!before.segmentContext || before.segmentContext->segmentId == after.segmentContext->segmentId);
}

} // namespace harken::music

#endif
