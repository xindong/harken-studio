#pragma once

#include "harken/core/ChannelLayout.h"
#include "miniaudio.h"

namespace harken {

inline void SetPlaybackChannelLayout(ma_device_config& config, std::uint32_t layout,
                                     ma_channel (&map)[kMaxChannels]) {
    ChannelRole roles[kMaxChannels];
    config.playback.channels = LayoutRoles(layout, roles);
    constexpr ma_channel positions[] = {
        MA_CHANNEL_FRONT_LEFT, MA_CHANNEL_FRONT_RIGHT, MA_CHANNEL_FRONT_CENTER, MA_CHANNEL_LFE,
        MA_CHANNEL_BACK_LEFT, MA_CHANNEL_BACK_RIGHT, MA_CHANNEL_SIDE_LEFT, MA_CHANNEL_SIDE_RIGHT
    };
    for (std::uint32_t i = 0; i < config.playback.channels; ++i)
        map[i] = layout == VN_CHANNEL_LAYOUT_MONO ? static_cast<ma_channel>(MA_CHANNEL_MONO)
            : positions[static_cast<unsigned>(roles[i])];
    config.playback.pChannelMap = map;
    if (layout == VN_CHANNEL_LAYOUT_QUAD)
        config.playback.channelMixMode = ma_channel_mix_mode_fold_only;
}

} // namespace harken
