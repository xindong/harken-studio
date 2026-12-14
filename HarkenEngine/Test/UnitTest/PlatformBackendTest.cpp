// Platform backend selection gate. The real-device backend list is chosen at
// compile time per platform (spec §7.1); CI runs on the null backend and never
// opens a device, so this proves the selection itself rather than any hardware:
// the Windows build still selects WASAPI (and no platform-branch backend is
// miscompiled into it), and no shipping platform silently falls back to the
// null backend. These runtime checks mirror the compile-time static_asserts in
// PlatformBackend.h so a broken selection is visible as a red test as well as
// a failed build.
#include "PlatformBackend.h"
#include "DevicePlaybackChannelMap.h"

#include <gtest/gtest.h>
#include <algorithm>

namespace {

using harken::kPlatformBackendCount;
using harken::kPlatformBackends;
using harken::PlatformAudioBackend;

TEST(PlatformBackend, ClientLayoutRoutesImpulseToMatching71Speaker) {
    ma_channel dest[8];
    ma_channel_map_init_standard(ma_standard_channel_map_default, dest, 8, 8);
    for (const auto layout : {VN_CHANNEL_LAYOUT_MONO, VN_CHANNEL_LAYOUT_STEREO,
                              VN_CHANNEL_LAYOUT_QUAD, VN_CHANNEL_LAYOUT_5_1, VN_CHANNEL_LAYOUT_7_1}) {
        ma_device_config device = ma_device_config_init(ma_device_type_playback);
        ma_channel map[harken::kMaxChannels]{};
        harken::SetPlaybackChannelLayout(device, layout, map);
        const auto count = device.playback.channels;
        SCOPED_TRACE(count);
        if (layout == VN_CHANNEL_LAYOUT_MONO) {
            ASSERT_EQ(1u, count);
            EXPECT_EQ(MA_CHANNEL_MONO, device.playback.pChannelMap[0]);
            continue;
        }
        // For other layouts verify the existing equal-layout output, and for quad
        // verify both role-preserving expansion and the fold to a narrow device.
        for (unsigned outputCount : {count, layout == VN_CHANNEL_LAYOUT_QUAD ? 8u : count,
                                     layout == VN_CHANNEL_LAYOUT_QUAD ? 2u : count}) {
            if (outputCount == count)
                std::copy(map, map + count, dest);
            else
                ma_channel_map_init_standard(ma_standard_channel_map_default, dest, 8, outputCount);
            auto config = ma_channel_converter_config_init(ma_format_f32, count, device.playback.pChannelMap,
                                                           outputCount, dest, device.playback.channelMixMode);
            ma_channel_converter converter{};
            ASSERT_EQ(MA_SUCCESS, ma_channel_converter_init(&config, nullptr, &converter));
            for (unsigned src = 0; src < count; ++src) {
                float in[8]{}, out[8]{};
                in[src] = 1.0f;
                EXPECT_EQ(MA_SUCCESS, ma_channel_converter_process_pcm_frames(&converter, out, in, 1));
                if (outputCount < count && src >= 2) {
                    EXPECT_GT(out[src - 2], 0.0f);
                    EXPECT_EQ(0.0f, out[3 - src]);
                } else {
                    const auto speaker = count == 4 && outputCount == 8 && src >= 2 ? src + 2 : src;
                    for (unsigned ch = 0; ch < outputCount; ++ch)
                        EXPECT_FLOAT_EQ(ch == speaker ? 1.0f : 0.0f, out[ch]) << src << " to " << ch;
                }
            }
            ma_channel_converter_uninit(&converter, nullptr);
            if (layout != VN_CHANNEL_LAYOUT_QUAD) break;
        }
    }
}

TEST(PlatformBackend, SelectsThePlatformDefaultBackend) {
#if defined(_WIN32)
    ASSERT_EQ(1u, kPlatformBackendCount);
    EXPECT_EQ(PlatformAudioBackend::Wasapi, kPlatformBackends[0]);
#elif defined(__APPLE__)
    ASSERT_EQ(1u, kPlatformBackendCount);
    EXPECT_EQ(PlatformAudioBackend::CoreAudio, kPlatformBackends[0]);
#elif defined(__ANDROID__)
    ASSERT_EQ(2u, kPlatformBackendCount);
    EXPECT_EQ(PlatformAudioBackend::AAudio, kPlatformBackends[0]);
    EXPECT_EQ(PlatformAudioBackend::OpenSL, kPlatformBackends[1]);
#else
    // Linux and other desktops are OUT of M5: no real backend is enabled, so a
    // real-device request fails at Vn_Init rather than opening miniaudio's null.
    EXPECT_EQ(0u, kPlatformBackendCount);
#endif
}

TEST(PlatformBackend, ShippingPlatformNamesConcreteBackendOutPlatformNamesNone) {
#if defined(_WIN32) || defined(__APPLE__) || defined(__ANDROID__)
    // A target platform always names a concrete device backend first; the null
    // backend is never a member of the list — it is a separate device mode, not
    // a silent real-device fallback.
    ASSERT_GT(kPlatformBackendCount, 0u);
    for (std::size_t i = 0; i < kPlatformBackendCount; ++i) {
        EXPECT_NE(PlatformAudioBackend::Null, kPlatformBackends[i]);
    }
#else
    // An OUT platform lists no backend at all.
    EXPECT_EQ(0u, kPlatformBackendCount);
#endif
}

} // namespace
