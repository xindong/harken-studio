#include "Common/TestUtil.h"
#include "Engine.h"
#include "harken/core/MusicAudio.h"
#include "harken/render/VoicePool.h"

#include <gtest/gtest.h>
#include <array>
#include <cmath>

namespace harken::music {
namespace {

constexpr std::uint32_t quantum = 64;
constexpr auto noFrame = kNoMusicFrame;

MusicPlaybackKey Identity(std::uint64_t sequence) {
    MusicPlaybackKey key{};
    key.sequence = sequence;
    key.attempt = 1;
    return key;
}

struct RenderVoice {
    VnVoiceHandle handle{};
    PlayableInstanceHandle leaf{};
    SourceTerminalToken token{};
    VoiceReleaseObserver release{};
    TimelineArmToken arm{};

    void Install(Engine& engine, std::span<const float> samples, std::uint32_t rate = 48000,
                 float pitch = 1.0f, std::uint64_t first = 0, ExactSourcePhase phase = {},
                 std::uint64_t gatedAt = noFrame) {
        PCMView pcm{};
        pcm.channels[0] = samples.data();
        pcm.channelCount = 1;
        pcm.stride = 1;
        pcm.frames = samples.size();
        pcm.sampleRate = rate;
        ASSERT_EQ(VN_OK, engine.voices.Play(pcm, 0.0f, pitch, 0, false, 0, 0, 0,
            ResolvePanGains(engine.config.mixChannelLayout, 0.0f),
            0, pcm.frames, 1, ResampleProfile::LegacyCompatibility, &handle,
            1, UINT32_MAX, 0, false, 0.0f, 1.0f, true, true, phase));
        leaf = engine.playableInstances.Acquire(PlayableKind::Sound, 0);
        ASSERT_NE(0u, leaf);
        const auto epoch = engine.playableInstances.Classify(leaf).scheduleEpoch;
        ASSERT_TRUE(engine.playableInstances.AcquireSourceRetirementHold(leaf, epoch));
        ASSERT_TRUE(engine.voices.CaptureReleaseObserver(handle, &release));
        token = engine.sourceTerminals.Reserve(engine.playableInstances, leaf, epoch, handle, release, 0);
        ASSERT_TRUE(token.Valid());
        ASSERT_TRUE(engine.voices.BindSourceTerminal(handle, engine.sourceTerminals.Resolve(token), token));
        if (gatedAt == noFrame) engine.voices.ApplyPlay(handle, handle, first, engine.mixer.BlocksRendered());
        else {
            ASSERT_TRUE(engine.timelineArms.Reserve(static_cast<std::uint32_t>(handle),
                static_cast<std::uint32_t>(handle >> 32), gatedAt, gatedAt, 1, {}, &arm));
            const auto packed = (std::uint64_t{arm.generation} << 32) | arm.slot;
            engine.voices.ApplyTimelineGatedPlay(handle, handle, first, packed, engine.mixer.BlocksRendered());
            ASSERT_TRUE(engine.timelineArms.AcknowledgeApplied(arm));
        }
    }

    void CheckTerminal(Engine& engine, SourceTerminalKind expected, std::uint64_t at) {
        EXPECT_TRUE(engine.voices.ReleaseObserved(release));
        EXPECT_EQ(nullptr, engine.voices.Resolve(handle));
        SourceTerminalPayload payload{};
        ASSERT_TRUE(engine.sourceTerminals.Capture(token, engine.mixer.BlocksRendered(), &payload));
        EXPECT_EQ(expected, payload.kind);
        EXPECT_EQ(at, payload.frame);
        EXPECT_TRUE(engine.playableInstances.ReleaseSourceRetirementHold(leaf));
        EXPECT_TRUE(engine.sourceTerminals.Release(token));
    }
};

TEST(MusicRender, PartialFreezeHoldsSourcePhaseAndGainsAcrossTheRealMixer) {
    for (const auto workers : {0u, 2u}) {
        SCOPED_TRACE(workers);
        auto config = harkentest::MakeNullConfig(4, quantum, 48000);
        config.renderWorkerCount = workers;
        config.maxTriggerDepth = 2;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto& engine = *session.Engine();
        auto& queue = engine.voices.MusicAudio();
        std::array<float, 257> pcm{};
        for (unsigned i = 0; i < pcm.size(); ++i)
            pcm[i] = 0.125f + static_cast<float>((i * 29) % 31) / 256;
        constexpr ExactSourcePhase phase{1ull << 62, 0};
        RenderVoice baseline;
        ASSERT_NO_FATAL_FAILURE(baseline.Install(engine, pcm, 44100, 0.75f, 37, phase));
        harkentest::Capture ordinary;
        harkentest::PumpAndCapture(&engine, 7, ordinary);
        ASSERT_TRUE(engine.voices.ReleaseObserved(baseline.release));
        ASSERT_TRUE(engine.playableInstances.ReleaseSourceRetirementHold(baseline.leaf));
        ASSERT_TRUE(engine.sourceTerminals.Release(baseline.token));
        ASSERT_GT(ordinary.left[0], 0.0f);
        const auto base = engine.mixer.BlocksRendered() * quantum;
        RenderVoice music;
        ASSERT_NO_FATAL_FAILURE(music.Install(engine, pcm, 44100, 0.75f, 37, phase));
        MusicTransport transport;
        MusicLeafReceipt leaf;
        const MusicGainSegment fade{base + 5, base + 94, 0.25f, 1.0f};
        const MusicAudioBinding binding{music.handle, MusicVoiceRole::Target, base + 5, base + 94, {&fade, 1}, &leaf};
        MusicAudioOperation op;
        ASSERT_EQ(VN_OK, op.Prepare({Identity(1), noFrame, base + 5, base + 40, noFrame, {&binding, 1}, &transport}));
        ASSERT_EQ(VN_OK, queue.Publish(op));
        ASSERT_EQ(VN_OK, transport.FreezeAt(base + 17));
        harkentest::Capture output;
        harkentest::PumpAndCapture(&engine, 1, output);
        EXPECT_TRUE(transport.Frozen());
        EXPECT_EQ(base + 5, op.Receipt().targetStarted);
        EXPECT_EQ(noFrame, op.Receipt().synced);
        ASSERT_EQ(VN_OK, transport.ResumeAt(base + 85));
        harkentest::PumpAndCapture(&engine, 3, output);
        EXPECT_EQ(base + 108, op.Receipt().synced);
        EXPECT_EQ(base + 5, leaf.firstRendered.load());
        EXPECT_EQ(base + 5, leaf.firstNonzero.load());
        EXPECT_EQ(noFrame, leaf.faultFrame.load());
        ASSERT_NO_FATAL_FAILURE(music.CheckTerminal(engine, SourceTerminalKind::Natural, base + 162));
        ASSERT_EQ(VN_OK, queue.Retire(op));
        for (unsigned i = 0; i < output.left.size(); ++i) {
            float expected = 0.0f;
            if ((i >= 5 && i < 17) || (i >= 85 && i < 162)) {
                const auto cursor = i < 17 ? i - 5 : i - 73;
                expected = ordinary.left[cursor] * (0.25f + 0.75f * cursor / 89.0f);
            }
            ASSERT_NEAR(expected, output.left[i], 3e-7f) << i;
        }
    }
}

TEST(MusicRender, CancellationOfUnstartedTimelineLeafReturnsItsNativeSlotWithoutAudio) {
    auto config = harkentest::MakeNullConfig(1, quantum, 48000);
    config.maxTriggerDepth = 2;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    auto& queue = engine.voices.MusicAudio();
    std::array<float, 257> pcm{};
    pcm.fill(0.3f);
    RenderVoice future;
    ASSERT_NO_FATAL_FAILURE(future.Install(engine, pcm, 48000, 1.0f, 0, {}, 96));
    MusicLeafReceipt leaf;
    const MusicAudioBinding binding{future.handle, MusicVoiceRole::Target, 96, 128, {}, &leaf};
    MusicAudioOperation op;
    ASSERT_EQ(VN_OK, op.Prepare({Identity(2), noFrame, 96, 124, noFrame, {&binding, 1}}));
    ASSERT_EQ(VN_OK, queue.Publish(op));
    ASSERT_EQ(VN_OK, op.Cancel(Identity(2), 13));
    harkentest::Capture output;
    harkentest::PumpAndCapture(&engine, 1, output);
    EXPECT_EQ(noFrame, leaf.firstRendered.load());
    EXPECT_EQ(13u, op.Receipt().invalidated);
    EXPECT_EQ(noFrame, op.Receipt().targetStarted);
    ASSERT_NO_FATAL_FAILURE(future.CheckTerminal(engine, SourceTerminalKind::Stop, 13));
    ArmState state{};
    ASSERT_TRUE(engine.timelineArms.State(future.arm, &state));
    EXPECT_EQ(ArmState::Tombstoned, state);
    EXPECT_TRUE(engine.timelineArms.Reclaim(future.arm, engine.mixer.BlocksRendered()));
    RenderVoice next;
    ASSERT_NO_FATAL_FAILURE(next.Install(engine, pcm));
    EXPECT_NE(next.handle, future.handle);
    EXPECT_EQ(static_cast<std::uint32_t>(next.handle), static_cast<std::uint32_t>(future.handle));
    harkentest::PumpAndCapture(&engine, 1, output);
    ASSERT_EQ(VN_OK, queue.Retire(op));
    for (unsigned i = 0; i < quantum; ++i) EXPECT_EQ(0.0f, output.left[i]);
    EXPECT_GT(output.left[quantum], 0.0f);
    engine.nullBackend.Pump(4);
    ASSERT_NO_FATAL_FAILURE(next.CheckTerminal(engine, SourceTerminalKind::Natural, quantum + pcm.size()));
}

TEST(MusicRender, ContendedCancellationRetainsSilentOwnerUntilTheArmCanBeReturned) {
    auto config = harkentest::MakeNullConfig(1, quantum, 48000);
    config.maxTriggerDepth = 2;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    auto& queue = engine.voices.MusicAudio();
    std::array<float, 257> pcm{};
    pcm.fill(0.25f);
    RenderVoice future;
    ASSERT_NO_FATAL_FAILURE(future.Install(engine, pcm, 48000, 1.0f, 0, {}, 96));
    const MusicAudioBinding binding{future.handle, MusicVoiceRole::Target, 96, 128};
    MusicAudioOperation op;
    ASSERT_EQ(VN_OK, op.Prepare({Identity(4), noFrame, 96, 124, noFrame, {&binding, 1}}));
    ASSERT_EQ(VN_OK, queue.Publish(op));
    ASSERT_EQ(VN_OK, op.Cancel(Identity(4), 13));
    auto* row = engine.timelineArms.RowAt(future.arm.slot);
    ASSERT_NE(nullptr, row);
    ASSERT_FALSE(row->reservation.test_and_set());
    harkentest::Capture output;
    harkentest::PumpAndCapture(&engine, 1, output);
    row->reservation.clear();
    EXPECT_FALSE(engine.voices.ReleaseObserved(future.release));
    ASSERT_EQ(VN_OK, queue.Retire(op));
    harkentest::PumpAndCapture(&engine, 1, output);
    ASSERT_NO_FATAL_FAILURE(future.CheckTerminal(engine, SourceTerminalKind::Stop, 13));
    EXPECT_TRUE(engine.timelineArms.Reclaim(future.arm, engine.mixer.BlocksRendered()));
    for (const auto sample : output.left) EXPECT_EQ(0.0f, sample);
}

TEST(MusicRender, LiveSourceFadeAndNewTargetShareExactSamplesAndHardStop) {
    for (const auto workers : {0u, 2u}) {
        SCOPED_TRACE(workers);
        auto config = harkentest::MakeNullConfig(4, quantum, 48000);
        config.maxTriggerDepth = 2;
        config.renderWorkerCount = workers;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto& engine = *session.Engine();
        auto& queue = engine.voices.MusicAudio();
        std::array<float, 500> a{}, b{};
        a.fill(0.125f);
        b.fill(0.250f);
        RenderVoice src, dst;
        ASSERT_NO_FATAL_FAILURE(src.Install(engine, a));
        harkentest::Capture output;
        harkentest::PumpAndCapture(&engine, 1, output);
        const auto unit = output.left.back();
        ASSERT_GT(unit, 0.0f);
        ASSERT_NO_FATAL_FAILURE(dst.Install(engine, b));
        MusicGainSegment fadeOut{75, 85, 1, 0, 0, 1, {}, true};
        MusicGainSegment fadeIn{75, 85, 0, 1};
        MusicLeafReceipt leaf;
        const MusicAudioBinding bindings[]{
            {src.handle, MusicVoiceRole::Source, 75, 85, {&fadeOut, 1}},
            {dst.handle, MusicVoiceRole::Target, 75, noFrame, {&fadeIn, 1}, &leaf}};
        MusicAudioOperation handoff;
        ASSERT_EQ(VN_OK, handoff.Prepare({Identity(3), 75, 75, 85, 101, bindings}));
        ASSERT_EQ(VN_OK, queue.Publish(handoff));
        harkentest::PumpAndCapture(&engine, 2, output);
        EXPECT_EQ(75u, handoff.Receipt().targetStarted);
        EXPECT_EQ(75u, leaf.firstRendered.load());
        EXPECT_EQ(76u, leaf.firstNonzero.load());
        EXPECT_EQ(101u, handoff.Receipt().stopped);
        ASSERT_NO_FATAL_FAILURE(src.CheckTerminal(engine, SourceTerminalKind::Stop, 85));
        ASSERT_NO_FATAL_FAILURE(dst.CheckTerminal(engine, SourceTerminalKind::Stop, 101));
        ASSERT_EQ(VN_OK, queue.Retire(handoff));
        for (unsigned i = 64; i < output.left.size(); ++i) {
            const auto expected = i < 75 ? unit : i < 85 ? unit * (1.0f + (i - 75) / 10.0f)
                : i < 101 ? 2 * unit : 0.0f;
            ASSERT_NEAR(expected, output.left[i], 3e-7f) << i;
        }
    }
}

} // namespace
} // namespace harken::music
