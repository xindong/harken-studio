#include "Common/ObjectIdTestSupport.h"
#include "Common/StreamBuilder.h"
#include "Common/TestUtil.h"
#include "UnitTest/JsonTestUtil.h"

#include "JsonReader.h"
#include "harken/media/PackFormatV2.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#ifndef HARKEN_TEMP_DIR
#error "HARKEN_TEMP_DIR must point at the repository's .temp directory"
#endif

namespace {

using harkenhost::JsonValue;
using harkentest::Capture;
using harkentest::EngineSession;
using harkentest::MakeNullConfig;
using harkentest::MakePlayDesc;
using harkentest::Member;
using harkentest::MemberU64;
using harkentest::ParseJsonFile;

constexpr std::uint32_t kBlockFrames = 256;
constexpr std::uint32_t kRate = 48000;

std::string TempPath(const std::string& name) {
    return std::string(HARKEN_TEMP_DIR "/") + name;
}

std::vector<float> MakeSeededNoise(std::size_t frames, float amplitude) {
    std::vector<float> s(frames);
    std::uint32_t rng = 0x2468ace1u;
    for (std::size_t n = 0; n < frames; ++n) {
        rng ^= rng << 13;
        rng ^= rng >> 17;
        rng ^= rng << 5;
        const float uniform =
            static_cast<float>(rng >> 8) * (1.0f / 8388608.0f) - 1.0f;
        s[n] = amplitude * uniform;
    }
    return s;
}

struct SpatialCaptureSettings {
    float mix;
    float width;
};

// Plays one registered sound on the master bus and captures its whole
// render, padded past the source length so the end-of-data drain and the
// resampler tail land inside the capture.
void CaptureSound(harken::Engine* engine, VnSoundId soundId,
                  std::uint64_t sourceFrames, Capture* out,
                  const SpatialCaptureSettings* spatial = nullptr) {
    VnPlayDesc play = MakePlayDesc(soundId);
    if (spatial != nullptr) {
        play.spatialized = 1;
        play.positionZ = -10.0f;
    }
    VnVoiceHandle voice = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &voice));
    if (spatial != nullptr) {
        ASSERT_EQ(VN_OK, Vn_Update());
        ASSERT_EQ(VN_OK, Vn_SetVoiceWidth(voice, spatial->width));
        ASSERT_EQ(VN_OK, Vn_SetVoiceSpatializationMix(voice, spatial->mix));
    }
    const std::uint32_t blocks = static_cast<std::uint32_t>(
        sourceFrames / kBlockFrames + 4);
    harkentest::PumpAndCapture(engine, blocks, *out);
    // The voice must have ended inside the capture window; a still-live
    // voice would mean the two capture windows compared different spans.
    ASSERT_EQ(nullptr, engine->voices.Resolve(harkentest::RenderHandle(engine,
        voice)));
}

struct SourceSpec {
    VnSoundId id;
    std::uint32_t channels;
    std::vector<float> interleaved;
    std::string baseName;
    std::uint32_t chunkFrames; // manifest value; 0 = tool default
};

// The round-trip material: one mono source small enough to cross several
// 256-frame chunks with a ragged tail, and one true stereo source left at
// the default chunk size (a single zero-padded chunk), so both the
// multi-chunk walk and the padded-tail path feed the comparison. Neither
// is block-aligned.
std::vector<SourceSpec> MakeRoundtripSources() {
    std::vector<SourceSpec> sources;
    sources.push_back({harkentest::ObjectId(9101), 1,
                       harkentest::MakeSine(700, 997.0, kRate, 0.6f),
                       "sd_roundtrip_sine", 256});
    SourceSpec stereo;
    stereo.id = harkentest::ObjectId(9102);
    stereo.channels = 2;
    stereo.baseName = "sd_roundtrip_stereo";
    stereo.chunkFrames = 0;
    const std::vector<float> left =
        harkentest::MakeSine(900, 443.0, kRate, 0.4f);
    const std::vector<float> right =
        harkentest::MakeSine(900, 331.0, kRate, 0.3f);
    stereo.interleaved.resize(900 * 2);
    for (std::size_t n = 0; n < 900; ++n) {
        stereo.interleaved[n * 2 + 0] = left[n];
        stereo.interleaved[n * 2 + 1] = right[n];
    }
    sources.push_back(std::move(stereo));
    return sources;
}

void BuildContainer(const SourceSpec& source, std::string* outPath) {
    harkentest::StreamSpec spec;
    spec.sampleRate = kRate;
    spec.channelCount = static_cast<std::uint16_t>(source.channels);
    std::vector<float> planar(source.interleaved.size());
    const auto frames = planar.size() / source.channels;
    for (unsigned ch = 0; ch < source.channels; ++ch)
        for (std::size_t f = 0; f < frames; ++f)
            planar[ch * frames + f] = source.interleaved[f * source.channels + ch];
    *outPath = TempPath(source.baseName + ".smf");
    harkentest::WriteFileBytes(*outPath, harkentest::BuildRuntimeMediaBytes(spec, planar));
}

TEST(StreamRoundtrip, StreamPlaybackBitIdenticalToResident) {
    const std::vector<SourceSpec> sources = MakeRoundtripSources();
    std::vector<std::string> containers(sources.size());
    for (std::size_t i = 0; i < sources.size(); ++i) {
        BuildContainer(sources[i], &containers[i]);
        if (HasFatalFailure()) {
            return;
        }
    }

    // Side 1: every source streamed from its container.
    std::vector<Capture> fromStream(sources.size());
    {
        EngineSession session(MakeNullConfig(0, kBlockFrames, kRate));
        ASSERT_EQ(VN_OK, session.InitResult());
        for (std::size_t i = 0; i < sources.size(); ++i) {
            ASSERT_EQ(VN_OK, harkentest::PublishRuntimeMediaRange(sources[i].id,
                                                   containers[i].c_str()));
        }
        for (std::size_t i = 0; i < sources.size(); ++i) {
            const std::uint64_t frames =
                sources[i].interleaved.size() / sources[i].channels;
            CaptureSound(session.Engine(), sources[i].id, frames,
                         &fromStream[i]);
        }
        EXPECT_EQ(0u, harken::memguard::HitCount());
    }

    // Side 2: the identical script with each source registered as
    // resident PCM from the original synth buffers.
    std::vector<Capture> fromResident(sources.size());
    {
        EngineSession session(MakeNullConfig(0, kBlockFrames, kRate));
        ASSERT_EQ(VN_OK, session.InitResult());
        for (const SourceSpec& source : sources) {
            VnPCMDesc desc{};
            desc.structSize = sizeof(VnPCMDesc);
            desc.sampleRate = kRate;
            desc.channels = source.channels;
            desc.layout = VN_PCM_LAYOUT_INTERLEAVED;
            desc.policy = VN_PCM_POLICY_COPY;
            desc.frames = source.interleaved.size() / source.channels;
            desc.samplesInterleaved = source.interleaved.data();
            ASSERT_EQ(VN_OK, Vn_RegisterPCM(source.id, &desc));
        }
        for (std::size_t i = 0; i < sources.size(); ++i) {
            const std::uint64_t frames =
                sources[i].interleaved.size() / sources[i].channels;
            CaptureSound(session.Engine(), sources[i].id, frames,
                         &fromResident[i]);
        }
        EXPECT_EQ(0u, harken::memguard::HitCount());
    }

    // Bit-identity, tolerance zero, both sides proven non-silent.
    for (std::size_t i = 0; i < sources.size(); ++i) {
        HARKENTEST_ASSERT_NON_SILENT(fromStream[i].left);
        HARKENTEST_ASSERT_NON_SILENT(fromResident[i].left);
        ASSERT_EQ(fromResident[i].left.size(), fromStream[i].left.size());
        for (std::size_t n = 0; n < fromStream[i].left.size(); ++n) {
            ASSERT_EQ(fromResident[i].left[n], fromStream[i].left[n])
                << "source " << i << " left sample " << n;
            ASSERT_EQ(fromResident[i].right[n], fromStream[i].right[n])
                << "source " << i << " right sample " << n;
        }
    }
}

TEST(StreamRoundtrip, SpatialMonoAndStereoPreserveChannelsAndMatchResident) {
    auto sources = MakeRoundtripSources();
    for (auto& source : sources) {
        source.baseName += "_spatial";
        if (source.channels == 2) {
            const std::size_t frames = source.interleaved.size() / 2;
            for (std::size_t frame = 0; frame < frames; ++frame) {
                source.interleaved[frame * 2] = frame < frames / 3 ? 0.25f
                    : frame < frames * 2 / 3 ? 0.0f : 0.125f;
                source.interleaved[frame * 2 + 1] = frame < frames / 3 ? 0.0f
                    : frame < frames * 2 / 3 ? -0.125f : -0.0625f;
            }
        }
    }
    std::vector<std::string> containers(sources.size());
    for (std::size_t i = 0; i < sources.size(); ++i) {
        ASSERT_NO_FATAL_FAILURE(BuildContainer(sources[i], &containers[i]));

    }

    const std::array<SpatialCaptureSettings, 3> spatialCases{{
        {0.0f, 0.6f}, {0.5f, 0.6f}, {1.0f, 0.6f}}};
    constexpr std::size_t kCases = 4;
    std::array<std::vector<Capture>, kCases> fromStream, fromResident;
    for (std::size_t path = 0; path < 2; ++path) {
        EngineSession session(MakeNullConfig(0, kBlockFrames, kRate));
        ASSERT_EQ(VN_OK, session.InitResult());
        auto& captures = path == 0 ? fromStream : fromResident;
        for (std::size_t i = 0; i < sources.size(); ++i) {
            if (path == 0) {
                ASSERT_EQ(VN_OK, harkentest::PublishRuntimeMediaRange(sources[i].id, containers[i].c_str()));
            } else {
                const auto desc = harkentest::InterleavedDesc(
                    sources[i].interleaved, sources[i].channels, kRate);
                ASSERT_EQ(VN_OK, Vn_RegisterPCM(sources[i].id, &desc));
            }
        }
        for (std::size_t mode = 0; mode < kCases; ++mode) {
            captures[mode].resize(sources.size());
            for (std::size_t i = 0; i < sources.size(); ++i) {
                SCOPED_TRACE(::testing::Message() << "path=" << path
                    << " mode=" << mode << " channels=" << sources[i].channels);
                const auto frames = sources[i].interleaved.size() / sources[i].channels;
                ASSERT_NO_FATAL_FAILURE(CaptureSound(session.Engine(), sources[i].id,
                    frames, &captures[mode][i],
                    mode == 0 ? nullptr : &spatialCases[mode - 1]));
                HARKENTEST_ASSERT_NON_SILENT(captures[mode][i].left);
                HARKENTEST_ASSERT_NON_SILENT(captures[mode][i].right);
                ASSERT_GT(captures[mode][i].left.size(), frames);
            }
        }
        EXPECT_EQ(0u, harken::memguard::HitCount());
    }

    constexpr double kPi = 3.14159265358979323846;
    for (std::size_t mode = 0; mode < kCases; ++mode) {
        const double mix = mode == 0 ? 0.0 : spatialCases[mode - 1].mix;
        const double width = mode == 0 ? 0.0 : spatialCases[mode - 1].width;
        const double leftAngle = (1.0 - width) * kPi / 4.0;
        const double rightAngle = (1.0 + width) * kPi / 4.0;
        const double stereoScale = 1.0 / std::sqrt(1.0 + std::cos(rightAngle - leftAngle));
        for (std::size_t i = 0; i < sources.size(); ++i) {
            SCOPED_TRACE(::testing::Message() << "mode=" << mode
                << " channels=" << sources[i].channels);
            const auto& streamed = fromStream[mode][i];
            const auto& resident = fromResident[mode][i];
            ASSERT_EQ(resident.left.size(), streamed.left.size());
            ASSERT_EQ(resident.right.size(), streamed.right.size());
            ASSERT_EQ(streamed.left.size(), streamed.right.size());
            const auto frames = sources[i].interleaved.size() / sources[i].channels;
            for (std::size_t frame = 0; frame < streamed.left.size(); ++frame) {
                ASSERT_EQ(resident.left[frame], streamed.left[frame]) << frame;
                ASSERT_EQ(resident.right[frame], streamed.right[frame]) << frame;
                double expectedLeft = 0.0;
                double expectedRight = 0.0;
                if (frame < frames) {
                    const double left = sources[i].interleaved[frame * sources[i].channels];
                    if (sources[i].channels == 1) {
                        expectedLeft = expectedRight = left;
                    } else {
                        const double right = sources[i].interleaved[frame * 2 + 1];
                        expectedLeft = (1.0 - mix) * left + mix * stereoScale *
                            (left * std::cos(leftAngle) + right * std::cos(rightAngle));
                        expectedRight = (1.0 - mix) * right + mix * stereoScale *
                            (left * std::sin(leftAngle) + right * std::sin(rightAngle));
                    }
                }
                EXPECT_NEAR(expectedLeft, streamed.left[frame], 2e-6) << frame;
                EXPECT_NEAR(expectedRight, streamed.right[frame], 2e-6) << frame;
                if (mode == 1 && sources[i].channels == 2) {
                    EXPECT_EQ(fromStream[0][i].left[frame], streamed.left[frame]) << frame;
                    EXPECT_EQ(fromStream[0][i].right[frame], streamed.right[frame]) << frame;
                }
            }
        }
    }
}

} // namespace
