#ifndef HARKEN_CORE_DETAIL_MUSIC_FINGERPRINT_H
#define HARKEN_CORE_DETAIL_MUSIC_FINGERPRINT_H

#include "harken/core/MusicProgram.h"

namespace harken::music::indexed {

// Only pass a table rebuilt during validation or owned by the decoded image.
U64 Curve(const MusicProgramView&, U32 index) noexcept;
U64 Selection(const MusicProgramView&, const Node&, RowsView<U64> curves) noexcept;
U64 Program(const MusicProgramView&, const Node&, RowsView<U64> curves) noexcept;

} // namespace harken::music::indexed

#endif
