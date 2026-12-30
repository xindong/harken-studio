#ifndef HARKEN_CORE_DETAIL_MUSIC_BLEND_H
#define HARKEN_CORE_DETAIL_MUSIC_BLEND_H

#include "harken/core/MusicProgram.h"

namespace harken::music {

// Stem layers follow the Segment clock even when the stored play type is By Region.
constexpr bool StartsAllBlendChildren(const Container& config, Role role) noexcept {
    return config.mode == Mode::Blend &&
        (config.blendPlay == BlendPlay::Simultaneous || role == Role::Stem);
}

} // namespace harken::music

#endif
