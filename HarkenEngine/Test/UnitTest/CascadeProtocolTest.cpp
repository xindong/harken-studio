// Voice Render Cascade protocol behavior: sample-accurate start, the
// framesProduced/SourcePhase result facts, insert-effect tail drain, and
// fade-stop. Most cases drive RenderVoiceBlock directly for per-block
// protocol visibility; the last case exercises the same fade path through
// the public Vn_Stop.
#include "Common/ObjectIdTestSupport.h"
#include "harken/core/MusicAudio.h"
#include "harken/core/SnapshotBuffer.h"
#include "harken/render/Voice.h"

#include "Common/TestUtil.h"

#include <limits>

namespace {

using harken::BlockArena;
using harken::PCMView;
using harken::RenderVoiceBlock;
using harken::ResampleQuality;
using harken::ResampleTables;
using harken::SourcePhase;
using harken::StageResult;
using harken::VoiceRenderContext;

constexpr std::uint32_t kBlock = 256;

const ResampleTables* Tables() {
    static ResampleTables tables;
    static bool initialized = false;
    if (!initialized) {
        tables.Init();
        initialized = true;
    }
    return &tables;
}

PCMView MakeMonoView(const std::vector<float>& samples) {
    PCMView view;
    view.channels[0] = samples.data();
    view.channelCount = 1;
    view.stride = 1;
    view.sampleRate = 48000;
    view.frames = samples.size();
    return view;
}

// Drives one voice context block-by-block the way the mixer loop does,
// with a fresh planar master accumulator per block.
struct CascadeHarness {
    std::array<VoiceRenderContext::OwnedVariableWeight, harken::kSelectionPathNodeCapacity> weights{};
    explicit CascadeHarness(const std::vector<float>& input,
                            double ratio = 1.0,
                            ResampleQuality quality = ResampleQuality::Hermite,
                            const std::vector<float>* right = nullptr)
        : ring(harken::kResampleFifoFrames * (right != nullptr ? 2u : 1u), 0.0f) {
        ctx.biquadTrig = &trig;
        ctx.variableWeightControls = weights;
        ctx.pcm = MakeMonoView(input);
        if (right != nullptr) {
            ctx.pcm.channels[1] = right->data();
            ctx.pcm.channelCount = 2;
        }
        ctx.phase = SourcePhase::Active;
        // One active chain slot, left empty (an empty slot is a zero-cost
        // identity, exactly the old default passthrough); the tail-drain
        // case installs an effect into slot 0.
        ctx.fxSlotCount = 1;
        ctx.gain.Set(1.0f, 0);
        float* rings[2] = {ring.data(), right != nullptr
            ? ring.data() + harken::kResampleFifoFrames : nullptr};
        ctx.resampler = resamplerBacking;
        ctx.resampler.Reset(rings, ctx.pcm.channelCount, quality, ratio,
                            Tables());
    }

    StageResult RenderBlock() {
        arena.Reset();
        masterL.assign(kBlock, 0.0f);
        masterR.assign(kBlock, 0.0f);
        float* master[harken::kOutputChannels] = {masterL.data(),
                                                 masterR.data()};
        return RenderVoiceBlock(ctx, arena, master, kBlock, ctx.pcm.channelCount,
                                ctx.pcm.channelCount == 2
                                    ? VN_CHANNEL_LAYOUT_STEREO : VN_CHANNEL_LAYOUT_MONO);
    }

    harken::BiquadTrigTable trig;
    harken::Resampler resamplerBacking;
    VoiceRenderContext ctx;
    std::vector<float> ring;
    BlockArena arena{65536};
    std::vector<float> masterL;
    std::vector<float> masterR;
};

TEST(CascadeProtocol, CompactBusPlanesPreserveDirectSendAndFormalImageRouting) {
    const auto source = harkentest::MakeDC(kBlock * 8, .25f);
    const std::array<harken::BusRenderSlot, 4> mapping{{
        {1, 1, 0}, {2, 7, 0}, {0, 8, 0}, {UINT32_MAX, 9, 2}}};
    for (unsigned mode = 0; mode != 3; ++mode) {
        SCOPED_TRACE(mode);
        CascadeHarness harness(source, 1, mode == 0 ? ResampleQuality::Linear : ResampleQuality::Hermite);
        harness.ctx.engineSampleRate = 48000;
        harness.ctx.busIndex = 1;
        harness.ctx.busGeneration = 7;
        harness.ctx.fxSlotCount = 0;
        if (mode == 0) {
            // Settle the first spatial matrix through the ordinary path before
            // exercising the borrowed linear-PCM specialization.
            harness.ctx.busIndex = 0;
            ASSERT_EQ(kBlock, harness.RenderBlock().framesProduced);
            harness.ctx.busIndex = 1;
            harness.arena.Reset();
        }
        harken::VoiceSendSlot send;
        send.active = true;
        send.targetBusIndex = 2;
        send.targetBusGeneration = 8;
        send.gain.Set(.5f);
        if (mode != 0) {
            harness.ctx.voiceSends = {&send, 1};
            harness.ctx.voiceSendActiveCount = 1;
        }
        std::array<std::array<float, kBlock>, 3> pcm{};
        float* planes[]{pcm[0].data(), pcm[1].data(), pcm[2].data()};
        std::uint64_t fallbacks = 0;
        harken::BusRenderView view(planes, mapping, &fallbacks);
        if (mode == 2) {
            ASSERT_TRUE(harken::PrepareVoiceCascade(harness.ctx, harness.arena, kBlock, 1));
            harken::RunVoiceCascade(harness.ctx, kBlock);
            ASSERT_TRUE(harken::PrepareVoiceSignalImage(harness.ctx, kBlock, 1, VN_CHANNEL_LAYOUT_MONO));
            harken::FoldVoiceIntoBuses(harness.ctx, view, kBlock, 1, VN_CHANNEL_LAYOUT_MONO);
        } else {
            const auto result = RenderVoiceBlock(harness.ctx, harness.arena, view, kBlock, 1,
                                                 VN_CHANNEL_LAYOUT_MONO);
            ASSERT_EQ(kBlock, result.framesProduced);
#if !HARKEN_STAGE_TAPS_ACTIVE
            if (mode == 0) EXPECT_NE(0u, harness.ctx.cascade.borrowed.frames);
#endif
        }
        for (unsigned frame = 0; frame != kBlock; ++frame) {
            EXPECT_FLOAT_EQ(.25f, pcm[2][frame]);
            EXPECT_FLOAT_EQ(mode == 0 ? 0 : .125f, pcm[0][frame]);
            EXPECT_FLOAT_EQ(0, pcm[1][frame]);
        }
        EXPECT_EQ(0u, fallbacks);
        EXPECT_EQ(planes, view.ForBus(3, 1, 9));
        EXPECT_EQ(planes + 1, view.ForBus(1, 1, 6));
        EXPECT_EQ(2u, fallbacks);
    }
}

TEST(CascadeProtocol, ResidentDecoderRefusalEndsAsIntegrityAbort) {
    struct RefusingDecoder final : harken::MediaDecoder {
        bool Read(std::uint64_t, std::uint32_t, std::uint32_t, PCMView&) noexcept override {
            return false;
        }
        void Retire() noexcept override {}
    } decoder;
    const std::vector<float> samples(kBlock, 1.0f);
    CascadeHarness harness(samples);
    harness.ctx.mediaDecoder = &decoder;
    EXPECT_EQ(0u, harness.RenderBlock().framesProduced);
    EXPECT_EQ(harken::SourceTerminalKind::IntegrityAbort, harness.ctx.stagedSourceTerminal);
}

TEST(CascadeProtocol, PlainLinearPcmPreservesSamplesAndStateThroughReconfiguration) {
    const auto source = harkentest::MakeSine(8192, 997.0, 48000.0, 0.73f);
    const auto right = harkentest::MakeSine(8192, 313.0, 48000.0, 0.41f);
    for (bool stereo : {false, true}) {
        for (float gain : {1.0f, 0.37f}) {
            CascadeHarness plain(source, 1.0, ResampleQuality::Linear,
                                 stereo ? &right : nullptr);
            CascadeHarness generic(source, 1.0, ResampleQuality::Linear,
                                   stereo ? &right : nullptr);
            generic.ctx.fxSlots[0].process =
                [](void*, float* const*, std::uint32_t, std::uint32_t, std::uint32_t) {};
            for (auto* harness : {&plain, &generic}) {
                harness->ctx.engineSampleRate = 48000;
                harness->ctx.startOffsetFrames = 19;
                harness->ctx.gain.Set(gain);
                harness->ctx.outputGain.Set(0.73f);
                harness->ctx.pan = 0.23f;
                harness->ctx.width = 0.61f;
            }
            std::uint32_t borrowedBlocks = 0;
            for (std::uint32_t block = 0; block < 40; ++block) {
                SCOPED_TRACE(::testing::Message() << stereo << '/' << gain << '/' << block);
                for (auto* harness : {&plain, &generic}) {
                    auto& ctx = harness->ctx;
                    ctx.timelineEvents.quantumIndex = block;
                    if (block == 6 || block == 8)
                        ctx.resampler.UpdateRatio(block == 6 ? 0.5 : 1.0, 0);
                    if (block == 16 || block == 20) {
                        const auto coeffs = harken::MakeLowpassFromTrig(
                            harness->trig.Lookup(48000.0f, 2200.0f), 0.707f);
                        harken::RequestBiquadTransition(
                            ctx.lpfTransition, ctx.lpfEnabled, ctx.lpfCoeffs,
                            harken::EstimateBiquadTailFrames(coeffs), block == 16,
                            coeffs, 32);
                    }
                    if (block == 26) ctx.gain.Set(0.59f, 128);
                    if (block == 30) {
                        ctx.pan = -0.43f;
                        ctx.spatialMatrixDirty = true;
                    }
                }
                const auto actual = plain.RenderBlock();
                const auto expected = generic.RenderBlock();
                borrowedBlocks += plain.ctx.cascade.borrowed.frames != 0;
                EXPECT_EQ(expected.framesProduced, actual.framesProduced);
                EXPECT_EQ(expected.phase, actual.phase);
                EXPECT_EQ(generic.masterL, plain.masterL);
                EXPECT_EQ(generic.masterR, plain.masterR);
                EXPECT_EQ(generic.ctx.srcCursor, plain.ctx.srcCursor);
                EXPECT_EQ(generic.ctx.resampler.readIndex, plain.ctx.resampler.readIndex);
                EXPECT_EQ(generic.ctx.resampler.readFraction, plain.ctx.resampler.readFraction);
                EXPECT_EQ(generic.ctx.resampler.readPos, plain.ctx.resampler.readPos);
                EXPECT_EQ(generic.ctx.resampler.writeIndex, plain.ctx.resampler.writeIndex);
                EXPECT_EQ(generic.ring, plain.ring);
                EXPECT_EQ(generic.ctx.gain.current, plain.ctx.gain.current);
                EXPECT_EQ(generic.ctx.outputGain.current, plain.ctx.outputGain.current);
                EXPECT_EQ(generic.arena.HighWaterBytes(), plain.arena.HighWaterBytes());
                for (std::uint32_t ch = 0; ch < plain.ctx.pcm.channelCount; ++ch) {
                    EXPECT_EQ(generic.ctx.lpfTransition.lastInput[ch], plain.ctx.lpfTransition.lastInput[ch]);
                    EXPECT_EQ(generic.ctx.hpfTransition.lastInput[ch], plain.ctx.hpfTransition.lastInput[ch]);
                    EXPECT_EQ(generic.ctx.shelfTransition.lastInput[ch], plain.ctx.shelfTransition.lastInput[ch]);
                    EXPECT_EQ(generic.ctx.highShelfTransition.lastInput[ch], plain.ctx.highShelfTransition.lastInput[ch]);
                }
            }
#if !HARKEN_STAGE_TAPS_ACTIVE
            EXPECT_GT(borrowedBlocks, 0u);
#endif
        }
    }
}

TEST(CascadeProtocol, PlainLinearStreamPreservesSamplesAndStateThroughRecovery) {
    const auto source = harkentest::MakeSine(16384, 997.0, 48000.0, 0.73f);
    const auto right = harkentest::MakeSine(16384, 313.0, 48000.0, 0.41f);
    constexpr std::uint32_t capacity = 2048;
    for (bool stereo : {false, true}) {
        for (auto terminal : {harken::StreamTerminalReason::NaturalEnd,
                              harken::StreamTerminalReason::IntegrityAbort,
                              harken::StreamTerminalReason::ProducerFailure}) {
            SCOPED_TRACE(::testing::Message() << stereo << '/' << static_cast<int>(terminal));
            CascadeHarness plain(source, 1.0, ResampleQuality::Linear,
                                 stereo ? &right : nullptr);
            CascadeHarness generic(source, 1.0, ResampleQuality::Linear,
                                   stereo ? &right : nullptr);
            generic.ctx.fxSlots[0].process =
                [](void*, float* const*, std::uint32_t, std::uint32_t, std::uint32_t) {};
            std::array<CascadeHarness*, 2> harnesses{&plain, &generic};
            std::array<harken::StreamRing, 2> streams;
            std::array<std::vector<float>, 2> storage;
            for (std::size_t i = 0; i < harnesses.size(); ++i) {
                auto& ctx = harnesses[i]->ctx;
                storage[i].resize(capacity * ctx.pcm.channelCount);
                float* planes[harken::kMaxChannels] = {};
                for (std::uint32_t ch = 0; ch < ctx.pcm.channelCount; ++ch)
                    planes[ch] = storage[i].data() + capacity * ch;
                streams[i].Wire(planes, capacity);
                streams[i].ResetForUse(ctx.pcm.channelCount);
                // The first feed crosses the stream ring's physical wrap.
                streams[i].readIndex.store(capacity - 64);
                streams[i].writeIndex.store(capacity - 64);
                ctx.streamRing = &streams[i];
                ctx.prebufferTargetFrames = 512;
                ctx.engineSampleRate = 48000;
                ctx.startOffsetFrames = 19;
                ctx.gain.Set(0.37f);
                ctx.outputGain.Set(0.73f);
                ctx.pan = 0.23f;
                ctx.width = 0.61f;
            }
            std::uint32_t published = 0;
            auto publish = [&](std::uint32_t frames) {
                ASSERT_LE(published + frames, source.size());
                for (auto& stream : streams) {
                    ASSERT_LE(frames, stream.WriteAvailable());
                    const auto write = stream.writeIndex.load();
                    for (std::uint32_t frame = 0; frame < frames; ++frame) {
                        const auto pos = static_cast<std::uint32_t>(write + frame) & stream.mask;
                        stream.planes[0][pos] = source[published + frame];
                        if (stereo) stream.planes[1][pos] = right[published + frame];
                    }
                    stream.PublishWrite(frames);
                }
                published += frames;
            };
            for (std::uint32_t block = 0; block < 32; ++block) {
                SCOPED_TRACE(block);
                if (block == 0) publish(768);
                if (block == 5) publish(1024);
                if (block >= 7 && block <= 18)
                    publish(std::min(512u, streams[0].WriteAvailable()));
                if (block == 18) {
                    ASSERT_GT(streams[0].ReadAvailable(), 0u);
                    for (auto& stream : streams) ASSERT_TRUE(stream.MarkEndOfData(terminal));
                }
                for (auto* harness : harnesses) {
                    auto& ctx = harness->ctx;
                    ctx.timelineEvents.quantumIndex = block;
                    if (block == 6) harness->arena.SetCapacityForTests(0);
                    if (block == 7) harness->arena.RestoreCapacityForTests();
                    if (block == 8 || block == 10)
                        ctx.resampler.UpdateRatio(block == 8 ? 0.5 : 1.0, 0);
                    if (block == 12 || block == 14) {
                        const auto coeffs = harken::MakeLowpassFromTrig(
                            harness->trig.Lookup(48000.0f, 2200.0f), 0.707f);
                        harken::RequestBiquadTransition(
                            ctx.lpfTransition, ctx.lpfEnabled, ctx.lpfCoeffs,
                            harken::EstimateBiquadTailFrames(coeffs), block == 12,
                            coeffs, 32);
                    }
                }
                const auto beforeStreamRead = streams[0].readIndex.load();
                const auto beforeRead = plain.ctx.resampler.readIndex;
                const auto beforeWrite = plain.ctx.resampler.writeIndex;
                const auto actual = plain.RenderBlock();
                const auto expected = generic.RenderBlock();
                EXPECT_EQ(expected.framesProduced, actual.framesProduced);
                EXPECT_EQ(expected.phase, actual.phase);
                EXPECT_EQ(generic.masterL, plain.masterL);
                EXPECT_EQ(generic.masterR, plain.masterR);
                EXPECT_EQ(generic.ctx.srcCursor, plain.ctx.srcCursor);
                EXPECT_EQ(generic.ctx.resampler.readIndex, plain.ctx.resampler.readIndex);
                EXPECT_EQ(generic.ctx.resampler.writeIndex, plain.ctx.resampler.writeIndex);
                EXPECT_EQ(generic.ctx.resampler.readFraction, plain.ctx.resampler.readFraction);
                EXPECT_EQ(generic.ctx.resampler.readPos, plain.ctx.resampler.readPos);
                EXPECT_EQ(generic.ctx.resampler.phaseHigh, plain.ctx.resampler.phaseHigh);
                EXPECT_EQ(generic.ctx.resampler.phaseLow, plain.ctx.resampler.phaseLow);
                EXPECT_EQ(generic.ctx.resampler.inputEnded, plain.ctx.resampler.inputEnded);
                EXPECT_EQ(generic.ring, plain.ring);
                EXPECT_EQ(streams[1].readIndex.load(), streams[0].readIndex.load());
                EXPECT_EQ(streams[1].TerminalReason(), streams[0].TerminalReason());
                EXPECT_EQ(generic.ctx.starvedThisBlock, plain.ctx.starvedThisBlock);
                EXPECT_EQ(generic.ctx.streamGateOpen, plain.ctx.streamGateOpen);
                EXPECT_EQ(generic.ctx.logicalSourceOutputFramesThisBlock,
                          plain.ctx.logicalSourceOutputFramesThisBlock);
                EXPECT_EQ(generic.ctx.stagedSourceTerminal, plain.ctx.stagedSourceTerminal);
                EXPECT_EQ(generic.ctx.stagedSourceTerminalOffset, plain.ctx.stagedSourceTerminalOffset);
                EXPECT_EQ(generic.ctx.stagedPlaybackEnd, plain.ctx.stagedPlaybackEnd);
                EXPECT_EQ(generic.ctx.stagedPlaybackEndOffset, plain.ctx.stagedPlaybackEndOffset);
                EXPECT_EQ(generic.arena.HighWaterBytes(), plain.arena.HighWaterBytes());
                for (std::uint32_t ch = 0; ch < plain.ctx.pcm.channelCount; ++ch) {
                    EXPECT_EQ(generic.ctx.lpfTransition.lastInput[ch], plain.ctx.lpfTransition.lastInput[ch]);
                    EXPECT_EQ(generic.ctx.hpfTransition.lastInput[ch], plain.ctx.hpfTransition.lastInput[ch]);
                    EXPECT_EQ(generic.ctx.shelfTransition.lastInput[ch], plain.ctx.shelfTransition.lastInput[ch]);
                    EXPECT_EQ(generic.ctx.highShelfTransition.lastInput[ch], plain.ctx.highShelfTransition.lastInput[ch]);
                }
                if (block == 4) EXPECT_TRUE(plain.ctx.starvedThisBlock);
                if (block == 5) {
                    EXPECT_EQ(kBlock, actual.framesProduced);
                    EXPECT_FALSE(plain.ctx.starvedThisBlock);
                }
#if !HARKEN_STAGE_TAPS_ACTIVE
                // These assertions require the production STAGE_TAPS=OFF build;
                // generic-vs-generic agreement cannot validate the borrowed path.
                if (block == 1 || block == 5)
                    EXPECT_GT(plain.ctx.cascade.borrowed.frames, 0u);
#endif
                if (block == 0 || block == 6 || block >= 18)
                    EXPECT_EQ(0u, plain.ctx.cascade.borrowed.frames);
                if (block == 6) {
                    EXPECT_EQ(0u, actual.framesProduced);
                    EXPECT_EQ(beforeStreamRead, streams[0].readIndex.load());
                    EXPECT_EQ(beforeRead, plain.ctx.resampler.readIndex);
                    EXPECT_EQ(beforeWrite, plain.ctx.resampler.writeIndex);
                }
            }
            EXPECT_EQ(SourcePhase::Done, plain.ctx.phase);
            EXPECT_EQ(terminal, streams[0].TerminalReason());
        }
    }
}

constexpr float kTailOffset = 0.25f;

void AddOffsetProcess(void* state, float* const* channels,
                      std::uint32_t channelCount, std::uint32_t offset,
                      std::uint32_t frames);
std::uint32_t FixedTail300(const void* state);

TEST(CascadeProtocol, SampleAccurateStartRendersAtOffset) {
    const std::vector<float> sine =
        harkentest::MakeSine(400, 1000.0, 48000.0, 0.8f);
    HARKENTEST_ASSERT_NON_SILENT(sine);

    CascadeHarness harness(sine);
    harness.ctx.startOffsetFrames = 37;

    const StageResult result = harness.RenderBlock();
    EXPECT_EQ(kBlock - 37u, result.framesProduced);
    EXPECT_EQ(SourcePhase::Active, result.phase);

    // Every sample before the offset is untouched silence; from the offset
    // on, the source plays from its first sample — no shift, no smear.
    for (std::size_t i = 0; i < 37; ++i) {
        ASSERT_EQ(0.0f, harness.masterL[i]) << "pre-offset sample " << i;
    }
    for (std::size_t i = 37; i < kBlock; ++i) {
        ASSERT_EQ(sine[i - 37], harness.masterL[i]) << "sample " << i;
    }
}

TEST(CascadeProtocol, PendingImmediateDurationStartsAtAdmittedAudioFrame) {
    const std::vector<float> source = harkentest::MakeDC(2000, 0.5f);
    CascadeHarness harness(source);
    harness.ctx.timelineGated = true;
    harness.ctx.pendingAuthoredDurationFrames = 128;
    harness.ctx.timelineEvents.quantumIndex = 3;
    EXPECT_EQ(0u, harness.RenderBlock().framesProduced);
    EXPECT_EQ(UINT64_MAX, harness.ctx.authoredSourceDeadlineFrame);

    harness.ctx.timelineEvents.quantumIndex = 4;
    harness.ctx.timelineEvents.eventCount = 1;
    auto& start = harness.ctx.timelineEvents.events[0];
    start = harken::VoiceTimelineEvent{harken::TimelineEventKind::Start};
    start.offset = 9;
    start.frame = 4u * kBlock + start.offset;
    const StageResult started = harness.RenderBlock();
    EXPECT_EQ(4u * kBlock + 9u + 128u,
              harness.ctx.authoredSourceDeadlineFrame);
    EXPECT_EQ(UINT64_MAX, harness.ctx.pendingAuthoredDurationFrames);
    EXPECT_EQ(128u, started.framesProduced);
    for (std::uint32_t frame = 0; frame < kBlock; ++frame) {
        EXPECT_FLOAT_EQ(frame >= 9u && frame < 137u ? 0.5f : 0.0f,
                        harness.masterL[frame]);
    }
}

TEST(CascadeProtocol, FramesProducedAndPhaseAcrossSourceEnd) {
    const std::vector<float> sine =
        harkentest::MakeSine(300, 1000.0, 48000.0, 0.8f);
    HARKENTEST_ASSERT_NON_SILENT(sine);

    CascadeHarness harness(sine);

    const StageResult block1 = harness.RenderBlock();
    EXPECT_EQ(kBlock, block1.framesProduced);
    EXPECT_EQ(SourcePhase::Active, block1.phase);

    const StageResult block2 = harness.RenderBlock();
    EXPECT_EQ(300u - kBlock, block2.framesProduced); // the remaining 44
    EXPECT_EQ(SourcePhase::Done, block2.phase);

    HARKENTEST_ASSERT_NON_SILENT(harness.masterL);
    for (std::size_t i = 0; i < 44; ++i) {
        ASSERT_EQ(sine[kBlock + i], harness.masterL[i]) << "sample " << i;
    }
    for (std::size_t i = 44; i < kBlock; ++i) {
        ASSERT_EQ(0.0f, harness.masterL[i]) << "past-end sample " << i;
    }
}

TEST(CascadeProtocol, AuthoredDeadlineCutsResidentSourceAtExactFrame) {
    const std::vector<float> source(400, 0.5f);
    CascadeHarness harness(source);
    harness.ctx.authoredSourceDeadlineFrame = 100;

    const StageResult result = harness.RenderBlock();

    EXPECT_EQ(100u, result.framesProduced);
    EXPECT_EQ(SourcePhase::Done, result.phase);
    EXPECT_EQ(100u, harness.ctx.logicalSourceOutputFramesThisBlock);
    EXPECT_EQ(100u, harness.ctx.stagedSourceTerminalOffset);
    for (std::size_t frame = 0; frame < 100; ++frame) {
        EXPECT_FLOAT_EQ(0.5f, harness.masterL[frame]);
    }
    for (std::size_t frame = 100; frame < kBlock; ++frame) {
        EXPECT_FLOAT_EQ(0.0f, harness.masterL[frame]);
    }
}

TEST(CascadeProtocol, AuthoredDeadlineIsIndependentOfSourceOffset) {
    std::vector<float> source(400);
    for (std::size_t frame = 0; frame < source.size(); ++frame) {
        source[frame] = static_cast<float>(frame) / 400.0f;
    }
    CascadeHarness harness(source);
    harness.ctx.srcCursor = 50;
    harness.ctx.authoredSourceDeadlineFrame = 100;

    const StageResult result = harness.RenderBlock();

    EXPECT_EQ(100u, result.framesProduced);
    EXPECT_EQ(SourcePhase::Done, result.phase);
    EXPECT_FLOAT_EQ(source[50], harness.masterL[0]);
    EXPECT_FLOAT_EQ(source[149], harness.masterL[99]);
    EXPECT_FLOAT_EQ(0.0f, harness.masterL[100]);
}

TEST(CascadeProtocol, NaturalEndWinsEqualOrLongerAuthoredDeadline) {
    const std::vector<float> source(300, 0.5f);
    for (const std::uint64_t deadline : {300u, 500u}) {
        SCOPED_TRACE(deadline);
        CascadeHarness harness(source);
        harness.ctx.authoredSourceDeadlineFrame = deadline;

        const StageResult first = harness.RenderBlock();
        const StageResult second = harness.RenderBlock();

        EXPECT_EQ(kBlock, first.framesProduced);
        EXPECT_EQ(44u, second.framesProduced);
        EXPECT_EQ(SourcePhase::Done, second.phase);
        for (std::size_t frame = 44; frame < kBlock; ++frame) {
            EXPECT_FLOAT_EQ(0.0f, harness.masterL[frame]);
        }
    }
}

TEST(CascadeProtocol, AuthoredDeadlineDrainsFiniteTailAfterSourceBoundary) {
    const std::vector<float> source(400, 0.5f);
    CascadeHarness harness(source);
    harness.ctx.authoredSourceDeadlineFrame = 100;
    harness.ctx.fxSlots[0].process = AddOffsetProcess;
    harness.ctx.fxSlots[0].tailFrames = FixedTail300;

    const StageResult first = harness.RenderBlock();

    EXPECT_EQ(kBlock, first.framesProduced);
    EXPECT_EQ(SourcePhase::Draining, first.phase);
    EXPECT_EQ(100u, harness.ctx.logicalSourceOutputFramesThisBlock);
    EXPECT_EQ(144u, harness.ctx.tailRemaining);
    for (std::size_t frame = 0; frame < 100; ++frame) {
        EXPECT_FLOAT_EQ(0.5f + kTailOffset, harness.masterL[frame]);
    }
    for (std::size_t frame = 100; frame < kBlock; ++frame) {
        EXPECT_FLOAT_EQ(kTailOffset, harness.masterL[frame]);
    }
}

TEST(CascadeProtocol, AuthoredDeadlineBoundsInfiniteLoopAndAllPitchRatios) {
    const std::vector<float> source(64, 0.5f);
    for (const bool infinite : {false, true}) {
        for (const double ratio : {0.5, 1.0, 2.0}) {
            SCOPED_TRACE(infinite);
            SCOPED_TRACE(ratio);
            CascadeHarness harness(source, ratio);
            harness.ctx.loopStartFrame = 0;
            harness.ctx.loopEndFrame = source.size();
            harness.ctx.loopInfinite = infinite;
            harness.ctx.loopPassesRemaining = 3;
            harness.ctx.authoredSourceDeadlineFrame = 100;

            const StageResult result = harness.RenderBlock();
            const std::uint32_t expectedFrames =
                !infinite && ratio == 2.0 ? 96u : 100u;

            EXPECT_EQ(expectedFrames, result.framesProduced);
            EXPECT_EQ(SourcePhase::Done, result.phase);
            EXPECT_EQ(expectedFrames,
                      harness.ctx.logicalSourceOutputFramesThisBlock);
            EXPECT_EQ(expectedFrames,
                      harness.ctx.stagedSourceTerminalOffset);
        }
    }
}

TEST(CascadeProtocol, AuthoredDeadlineExpiresBeforeStreamPrebufferOpens) {
    const std::vector<float> source(400, 0.5f);
    CascadeHarness harness(source);
    std::vector<float> streamStorage(kBlock, 0.0f);
    float* streamPlanes[harken::kMaxChannels] = {};
    streamPlanes[0] = streamStorage.data();
    harken::StreamRing stream;
    stream.Wire(streamPlanes, kBlock);
    stream.ResetForUse(1);
    harness.ctx.streamRing = &stream;
    harness.ctx.streamGateOpen = false;
    harness.ctx.prebufferTargetFrames = kBlock;
    harness.ctx.authoredSourceDeadlineFrame = 100;

    const StageResult result = harness.RenderBlock();

    EXPECT_TRUE(harness.ctx.streamGateOpen);
    EXPECT_EQ(100u, result.framesProduced);
    EXPECT_EQ(SourcePhase::Done, result.phase);
    EXPECT_EQ(0u, harness.ctx.logicalSourceOutputFramesThisBlock);
    EXPECT_FALSE(harness.ctx.starvedThisBlock);
    EXPECT_EQ(100u, harness.ctx.stagedSourceTerminalOffset);
    EXPECT_TRUE(std::all_of(harness.masterL.begin(), harness.masterL.end(),
                            [](float sample) { return sample == 0.0f; }));
}

// Effect with a fixed tail that adds a DC offset to every frame it
// processes: the offset appearing on silence-fed frames proves the drain
// runs through the full cascade rather than around it.
void AddOffsetProcess(void* /*state*/, float* const* channels,
                      std::uint32_t channelCount, std::uint32_t offset,
                      std::uint32_t frames) {
    for (std::uint32_t ch = 0; ch < channelCount; ++ch) {
        float* p = channels[ch] + offset;
        for (std::uint32_t i = 0; i < frames; ++i) {
            p[i] += kTailOffset;
        }
    }
}

std::uint32_t FixedTail300(const void* /*state*/) {
    return 300;
}

TEST(CascadeProtocol, TailDrainFeedsSilenceThroughCascadeUntilDone) {
    const std::vector<float> sine =
        harkentest::MakeSine(300, 1000.0, 48000.0, 0.8f);
    HARKENTEST_ASSERT_NON_SILENT(sine);

    CascadeHarness harness(sine);
    harness.ctx.fxSlots[0].process = AddOffsetProcess;
    harness.ctx.fxSlots[0].tailFrames = FixedTail300;
    harness.ctx.fxSlots[0].state = nullptr;

    // Block 1: pure source frames.
    const StageResult block1 = harness.RenderBlock();
    EXPECT_EQ(kBlock, block1.framesProduced);
    EXPECT_EQ(SourcePhase::Active, block1.phase);

    // Block 2: 44 source frames, then 212 silence-fed frames of the
    // 300-frame tail. The block is full and the voice is Draining.
    const StageResult block2 = harness.RenderBlock();
    EXPECT_EQ(kBlock, block2.framesProduced);
    EXPECT_EQ(SourcePhase::Draining, block2.phase);
    for (std::size_t i = 0; i < 44; ++i) {
        ASSERT_NEAR(sine[kBlock + i] + kTailOffset, harness.masterL[i], 1e-6f)
            << "source+offset sample " << i;
    }
    for (std::size_t i = 44; i < kBlock; ++i) {
        ASSERT_NEAR(kTailOffset, harness.masterL[i], 1e-6f)
            << "drain sample " << i;
    }

    // Block 3: the remaining 88 tail frames, then Done; the rest of the
    // block carries nothing.
    const StageResult block3 = harness.RenderBlock();
    EXPECT_EQ(88u, block3.framesProduced);
    EXPECT_EQ(SourcePhase::Done, block3.phase);
    HARKENTEST_ASSERT_NON_SILENT(harness.masterL);
    for (std::size_t i = 0; i < 88; ++i) {
        ASSERT_NEAR(kTailOffset, harness.masterL[i], 1e-6f)
            << "drain sample " << i;
    }
    for (std::size_t i = 88; i < kBlock; ++i) {
        ASSERT_EQ(0.0f, harness.masterL[i]) << "past-tail sample " << i;
    }
}

TEST(CascadeProtocol, LogicalSourceProgressExcludesFeedAheadAndTailFrames) {
    const std::vector<float> sine =
        harkentest::MakeSine(300, 1000.0, 48000.0, 0.8f);
    CascadeHarness harness(sine);
    harness.ctx.fxSlots[0].process = AddOffsetProcess;
    harness.ctx.fxSlots[0].tailFrames = FixedTail300;

    const StageResult block1 = harness.RenderBlock();
    ASSERT_EQ(kBlock, block1.framesProduced);
    EXPECT_EQ(kBlock,
              harness.ctx.logicalSourceOutputFramesThisBlock);

    const StageResult block2 = harness.RenderBlock();
    ASSERT_EQ(kBlock, block2.framesProduced);
    EXPECT_EQ(44u, harness.ctx.logicalSourceOutputFramesThisBlock);
    EXPECT_EQ(300u, harness.ctx.srcCursor);

    const StageResult block3 = harness.RenderBlock();
    ASSERT_EQ(88u, block3.framesProduced);
    EXPECT_EQ(0u, harness.ctx.logicalSourceOutputFramesThisBlock);
}

TEST(CascadeProtocol, ArenaShortfallPublishesZeroLogicalSourceProgress) {
    const std::vector<float> sine =
        harkentest::MakeSine(400, 1000.0, 48000.0, 0.8f);
    CascadeHarness harness(sine);
    harness.ctx.logicalSourceOutputFramesThisBlock = 91;
    BlockArena emptyArena{0};
    std::vector<float> left(kBlock);
    std::vector<float> right(kBlock);
    float* master[harken::kOutputChannels] = {left.data(), right.data()};

    const StageResult result =
        RenderVoiceBlock(harness.ctx, emptyArena, master, kBlock, 1,
                         VN_CHANNEL_LAYOUT_MONO);

    EXPECT_EQ(0u, result.framesProduced);
    EXPECT_EQ(0u, harness.ctx.logicalSourceOutputFramesThisBlock);
    EXPECT_EQ(0u, harness.ctx.srcCursor);
}

TEST(CascadeProtocol, TimelineEnvelopeEndpointsN2N3AndCrossQuantum) {
    const std::vector<float> dc = harkentest::MakeDC(2000, 1.0f);
    for (const std::uint64_t length : {2ull, 3ull}) {
        CascadeHarness harness(dc);
        harness.ctx.timelineEvents.quantumIndex = 0;
        harness.ctx.timelineEnvelopes[0] = {
            true, false, 0, length};
        const StageResult result = harness.RenderBlock();
        ASSERT_EQ(result.phase, SourcePhase::Active);
        EXPECT_EQ(harness.masterL[0], 0.0f);
        EXPECT_EQ(harness.masterL[length - 1], 1.0f);
    }

    CascadeHarness crossQuantum(dc);
    crossQuantum.ctx.timelineEvents.quantumIndex = 0;
    crossQuantum.ctx.timelineEnvelopes[0] = {
        true, false, 255, 258};
    crossQuantum.RenderBlock();
    EXPECT_EQ(crossQuantum.masterL[255], 0.0f);
    crossQuantum.ctx.timelineEvents.quantumIndex = 1;
    crossQuantum.RenderBlock();
    EXPECT_EQ(crossQuantum.masterL[0], 0.5f);
    EXPECT_EQ(crossQuantum.masterL[1], 1.0f);
}

TEST(CascadeProtocol, FutureTimelineEnvelopeDoesNotAffectEarlierSamples) {
    const std::vector<float> dc = harkentest::MakeDC(2000, 1.0f);
    for (const std::uint16_t eventOffset : {std::uint16_t{1},
                                           std::uint16_t{kBlock - 1}}) {
        CascadeHarness harness(dc);
        harness.ctx.timelineEvents.quantumIndex = 0;
        harness.ctx.timelineEvents.eventCount = 1;
        harken::VoiceTimelineEvent& event =
            harness.ctx.timelineEvents.events[0];
        event = harken::VoiceTimelineEvent{harken::TimelineEventKind::Envelope};
        event.offset = eventOffset;
        event.frame = eventOffset;
        event.endFrame = eventOffset + 3;
        event.envelopeDirection =
            harken::TimelineEnvelopeDirection::FadeIn;

        harness.RenderBlock();
        for (std::uint32_t frame = 0; frame < eventOffset; ++frame) {
            EXPECT_EQ(harness.masterL[frame], 1.0f)
                << "offset=" << eventOffset << " frame=" << frame;
        }
        EXPECT_EQ(harness.masterL[eventOffset], 0.0f);
    }
}

TEST(CascadeProtocol, VirtualPcmKeepsTheTimelineStartCursorThroughRecoveryAndEnd) {
    std::vector<float> samples(722);
    for (std::size_t i = 0; i < samples.size(); ++i)
        samples[i] = static_cast<float>(i) / 1024.f;
    for (bool startVirtual : {false, true}) {
        SCOPED_TRACE(startVirtual);
        CascadeHarness harness(samples);
        auto& ctx = harness.ctx;
        ctx.timelineGated = true;
        ctx.virtualized = startVirtual;
        ctx.timelineEvents.eventCount = 2;
        auto& cursor = ctx.timelineEvents.events[0];
        cursor = harken::VoiceTimelineEvent{harken::TimelineEventKind::SetStartCursor};
        cursor.value = 128;
        ctx.timelineEvents.events[1] = harken::VoiceTimelineEvent{harken::TimelineEventKind::Start};
        harness.RenderBlock();
        if (!startVirtual) EXPECT_FLOAT_EQ(samples[128], harness.masterL[0]);
        ctx.timelineEvents.eventCount = 0;
        ctx.timelineEvents.quantumIndex = 1;
        ctx.virtualized = true;
        harness.RenderBlock();
        EXPECT_EQ(640u, ctx.srcCursor);
        ctx.timelineEvents.quantumIndex = 2;
        ctx.virtualized = false;
        const auto result = harness.RenderBlock();
        EXPECT_FLOAT_EQ(samples[640], harness.masterL[0]);
        EXPECT_EQ(82u, result.framesProduced);
        EXPECT_EQ(harken::SourceTerminalKind::Natural, ctx.stagedSourceTerminal);
        EXPECT_EQ(82u, ctx.stagedSourceTerminalOffset);
    }
}

TEST(CascadeProtocol, SplitMusicWindowEndsAtItsOwnBoundary) {
    using namespace harken::music;
    constexpr VnVoiceHandle handle = 0x100000003ULL;
    const auto samples = harkentest::MakeDC(2000, .5f);
    for (bool natural : {true, false}) for (auto end : {160u, 192u, 224u, 255u}) {
        SCOPED_TRACE(natural);
        SCOPED_TRACE(end);
        MusicPlaybackKey key{};
        key.sequence = key.attempt = 1;
        MusicAudioBinding binding{handle, MusicVoiceRole::Target, 0, natural ? end : kNoMusicFrame};
        MusicAudioOperation operation;
        MusicAudioQueue queue;
        ASSERT_EQ(VN_OK, operation.Prepare({key, 0, 0, 0, natural ? kNoMusicFrame : end, {&binding, 1}}));
        ASSERT_EQ(VN_OK, queue.Publish(operation));
        queue.BeginQuantum(0, kBlock);
        CascadeHarness harness(samples);
        auto& ctx = harness.ctx;
        ctx.musicView = queue.View(handle);
        ctx.renderUntil = 192;
        const auto prefix = harness.RenderBlock();
        EXPECT_EQ(std::min(192u, end), prefix.framesProduced);
        EXPECT_EQ(end > 192 ? SourcePhase::Active : SourcePhase::Done, prefix.phase);
        harken::FinishRenderHandoff(ctx, kBlock);
        const auto expected = natural ? harken::SourceTerminalKind::Natural : harken::SourceTerminalKind::Stop;
        EXPECT_EQ(SourcePhase::Done, ctx.phase);
        EXPECT_EQ(end, ctx.logicalSourceOutputFramesThisBlock);
        EXPECT_EQ(expected, ctx.stagedSourceTerminal);
        EXPECT_EQ(end, ctx.stagedSourceTerminalOffset);
        EXPECT_EQ(expected, ctx.stagedPlaybackEnd);
        EXPECT_EQ(end, ctx.stagedPlaybackEndOffset);
        if (!natural && end > 192) {
            CascadeHarness victim(samples);
            auto& old = victim.ctx;
            old.musicView = queue.View(handle);
            old.renderUntil = 192;
            old.fadeTotalFrames = 192;
            old.displaced = old.fading = true;
            EXPECT_EQ(SourcePhase::Done, victim.RenderBlock().phase);
            harken::FinishRenderHandoff(old, kBlock);
            EXPECT_EQ(harken::SourceTerminalKind::Capacity, old.stagedPlaybackEnd);
            EXPECT_EQ(192u, old.stagedPlaybackEndOffset);
        }
        queue.EndQuantum();
        ASSERT_EQ(VN_OK, queue.Retire(operation));
        queue.Collect();
    }
}

TEST(CascadeProtocol, CoveredTimelineStopWinsOverDisplacementFade) {
    const auto samples = harkentest::MakeDC(2000, .5f);
    CascadeHarness harness(samples);
    auto& ctx = harness.ctx;
    ctx.displaced = ctx.fading = true;
    ctx.fadeTotalFrames = kBlock;
    ctx.timelineEvents.eventCount = 2;
    auto& envelope = ctx.timelineEvents.events[0];
    envelope = harken::VoiceTimelineEvent{harken::TimelineEventKind::Envelope};
    envelope.envelopeDirection = harken::TimelineEnvelopeDirection::FadeOut;
    envelope.endFrame = 128;
    auto& stop = ctx.timelineEvents.events[1];
    stop = harken::VoiceTimelineEvent{harken::TimelineEventKind::Stop};
    stop.offset = 128;
    stop.authoredFadeOutCandidate = true;
    const auto result = harness.RenderBlock();
    EXPECT_EQ(128u, result.framesProduced);
    EXPECT_EQ(SourcePhase::Done, result.phase);
    EXPECT_EQ(harken::SourceTerminalKind::Stop, ctx.stagedSourceTerminal);
    EXPECT_EQ(128u, ctx.stagedSourceTerminalOffset);
    EXPECT_EQ(harken::SourceTerminalKind::Stop, ctx.stagedPlaybackEnd);
    EXPECT_EQ(128u, ctx.stagedPlaybackEndOffset);
}

TEST(CascadeProtocol, TailHandoffKeepsTheOriginalSourceTerminalFrame) {
    const auto samples = harkentest::MakeDC(100, .5f);
    CascadeHarness harness(samples);
    auto& ctx = harness.ctx;
    ctx.fxSlots[0].process = AddOffsetProcess;
    ctx.fxSlots[0].tailFrames = FixedTail300;
    ctx.renderUntil = 192;
    ASSERT_EQ(SourcePhase::Draining, harness.RenderBlock().phase);
    ASSERT_EQ(harken::SourceTerminalKind::Natural, ctx.stagedSourceTerminal);
    ASSERT_EQ(100u, ctx.stagedSourceTerminalOffset);
    harken::FinishRenderHandoff(ctx, kBlock);
    EXPECT_EQ(harken::SourceTerminalKind::Natural, ctx.stagedSourceTerminal);
    EXPECT_EQ(100u, ctx.stagedSourceTerminalOffset);
    EXPECT_EQ(100u, ctx.logicalSourceOutputFramesThisBlock);
    EXPECT_EQ(192u, ctx.stagedPlaybackEndOffset);
}

TEST(CascadeProtocol, VirtualSuffixOwnsControlEventsOnTheHandoffFrame) {
    const auto dc = harkentest::MakeDC(2000, 1.0f);
    CascadeHarness harness(dc);
    auto& ctx = harness.ctx;
    ctx.renderUntil = 192;
    ctx.timelineEvents.eventCount = 3;
    auto& weight = ctx.timelineEvents.events[0];
    weight = harken::VoiceTimelineEvent{harken::TimelineEventKind::VariableWeight};
    weight.offset = 192;
    auto& segment = weight.Weight().variableWeight;
    segment.startFrame = 192;
    segment.endFrame = 224;
    segment.startWeight = 0;
    segment.endWeight = 1;
    segment.segmentGeneration = 1;
    segment.decision = {3, 5};
    segment.bank = {7, 11};
    auto& envelope = ctx.timelineEvents.events[1];
    envelope = harken::VoiceTimelineEvent{harken::TimelineEventKind::Envelope};
    envelope.offset = envelope.frame = 192;
    envelope.endFrame = 224;
    auto& stop = ctx.timelineEvents.events[2];
    stop = harken::VoiceTimelineEvent{harken::TimelineEventKind::Stop};
    stop.offset = 192;
    ASSERT_EQ(192u, harness.RenderBlock().framesProduced);
    EXPECT_FALSE(ctx.variableWeightActive);
    EXPECT_FALSE(ctx.timelineStopPending);
    harken::FinishRenderHandoff(ctx, kBlock);
    EXPECT_TRUE(ctx.variableWeightActive);
    EXPECT_EQ(1u, ctx.variableWeightSegment.segmentGeneration);
    EXPECT_TRUE(ctx.timelineEnvelopes[0].active);
    EXPECT_EQ(harken::SourceTerminalKind::Stop, ctx.stagedSourceTerminal);
    EXPECT_EQ(192u, ctx.stagedSourceTerminalOffset);
    EXPECT_EQ(192u, ctx.logicalSourceOutputFramesThisBlock);
}

TEST(CascadeProtocol,
     VariableWeightTimelineEventStartsAtItsExactSampleOffset) {
    const std::vector<float> dc = harkentest::MakeDC(2000, 1.0f);
    CascadeHarness harness(dc);
    harness.ctx.timelineEvents.quantumIndex = 0;
    harness.ctx.timelineEvents.eventCount = 1;
    harken::VoiceTimelineEvent& event =
        harness.ctx.timelineEvents.events[0];
    event = harken::VoiceTimelineEvent{harken::TimelineEventKind::VariableWeight};
    event.offset = 4;
    event.Weight().variableWeight.startFrame = 4;
    event.Weight().variableWeight.endFrame = 8;
    event.Weight().variableWeight.startWeight = 0.0f;
    event.Weight().variableWeight.endWeight = 1.0f;
    event.Weight().variableWeight.segmentGeneration = 1;
    event.Weight().variableWeight.decision = {3, 5};
    event.Weight().variableWeight.bank = {7, 11};

    harness.RenderBlock();
    for (std::uint32_t frame = 0; frame < 4; ++frame) {
        EXPECT_FLOAT_EQ(1.0f, harness.masterL[frame]);
    }
    EXPECT_FLOAT_EQ(0.0f, harness.masterL[4]);
    EXPECT_NEAR(1.0f / 3.0f, harness.masterL[5], 1e-6f);
    EXPECT_NEAR(2.0f / 3.0f, harness.masterL[6], 1e-6f);
    EXPECT_FLOAT_EQ(1.0f, harness.masterL[7]);
    EXPECT_FLOAT_EQ(1.0f, harness.masterL[kBlock - 1]);
}

TEST(CascadeProtocol, PendingStartRebasesOnlyOriginalWeightGenerations) {
    const std::vector<float> dc = harkentest::MakeDC(2000, 1.0f);
    CascadeHarness harness(dc);
    auto& ctx = harness.ctx;
    ctx.timelineGated = true;
    ctx.pendingImmediateWeightRebase = true;
    ctx.pendingImmediateWeightBaseFrame = 100;
    ctx.pendingImmediateWeightCount = 2;
    harken::WeightSegmentV1 original{100, 200, 1.0f, 1.0f, 1, {3, 5}, {7, 11}};
    const harken::VariableWeightControlIdentity first{101, 7, 1}, second{102, 9, 1};
    ASSERT_TRUE(ctx.ApplyVariableWeightControl(first, original));
    ASSERT_TRUE(ctx.ApplyVariableWeightControl(second, original));
    ctx.variableWeightControls[0].initialRebaseGeneration = 1;
    ctx.variableWeightControls[1].initialRebaseGeneration = 1;
    auto update = original;
    update.segmentGeneration = 2;
    update.startFrame = 200;
    update.endFrame = 400;
    ASSERT_TRUE(ctx.ApplyVariableWeightControl(second, update));
    ctx.timelineEvents.quantumIndex = 1;
    ctx.timelineEvents.eventCount = 1;
    auto& start = ctx.timelineEvents.events[0];
    start = harken::VoiceTimelineEvent{harken::TimelineEventKind::Start};
    start.offset = 9;
    start.frame = kBlock + 9;
    EXPECT_EQ(kBlock - 9u, harness.RenderBlock().framesProduced);
    EXPECT_EQ(265u, ctx.variableWeightControls[0].segment.startFrame);
    EXPECT_EQ(365u, ctx.variableWeightControls[0].segment.endFrame);
    EXPECT_EQ(200u, ctx.variableWeightControls[1].segment.startFrame);
    EXPECT_EQ(400u, ctx.variableWeightControls[1].segment.endFrame);
    EXPECT_FALSE(ctx.pendingImmediateWeightRebase);
}

TEST(CascadeProtocol, FutureTimelineStopDoesNotAffectEarlierSamples) {
    const std::vector<float> dc = harkentest::MakeDC(2000, 1.0f);
    for (const std::uint16_t eventOffset : {std::uint16_t{1},
                                           std::uint16_t{kBlock - 1}}) {
        CascadeHarness harness(dc);
        harness.ctx.engineSampleRate = 48000;
        harness.ctx.timelineEvents.quantumIndex = 0;
        harness.ctx.timelineEvents.eventCount = 1;
        harken::VoiceTimelineEvent& event =
            harness.ctx.timelineEvents.events[0];
        event = harken::VoiceTimelineEvent{harken::TimelineEventKind::Stop};
        event.offset = eventOffset;

        harness.RenderBlock();
        for (std::uint32_t frame = 0; frame < eventOffset; ++frame) {
            EXPECT_EQ(harness.masterL[frame], 1.0f)
                << "offset=" << eventOffset << " frame=" << frame;
        }
        EXPECT_LT(harness.masterL[eventOffset], 1.0f);
    }
}

TEST(CascadeProtocol, TimelineFadeOutEndpointsM2M3) {
    const std::vector<float> dc = harkentest::MakeDC(2000, 1.0f);
    for (const std::uint64_t length : {2ull, 3ull}) {
        CascadeHarness harness(dc);
        harness.ctx.timelineEvents.quantumIndex = 0;
        harness.ctx.timelineEnvelopes[1] = {
            true, true, 0, length};
        harness.RenderBlock();
        EXPECT_EQ(harness.masterL[0], 1.0f);
        EXPECT_EQ(harness.masterL[length - 1], 0.0f);
    }
}

TEST(CascadeProtocol, OneFrameTimelineEnvelopeUsesTerminalGain) {
    const std::vector<float> dc = harkentest::MakeDC(2000, 1.0f);

    CascadeHarness fadeIn(dc);
    fadeIn.ctx.timelineEvents.quantumIndex = 0;
    fadeIn.ctx.timelineEnvelopes[0] = {true, false, 0, 1};
    fadeIn.RenderBlock();
    EXPECT_EQ(1.0f, fadeIn.masterL[0]);
    EXPECT_FALSE(fadeIn.ctx.timelineEnvelopes[0].active);

    CascadeHarness fadeOut(dc);
    fadeOut.ctx.timelineEvents.quantumIndex = 0;
    fadeOut.ctx.timelineEnvelopes[1] = {true, true, 0, 1};
    fadeOut.RenderBlock();
    EXPECT_EQ(0.0f, fadeOut.masterL[0]);
    EXPECT_TRUE(fadeOut.ctx.timelineFadeOutCoveredSample);
    EXPECT_FALSE(fadeOut.ctx.timelineEnvelopes[1].active);
}

TEST(CascadeProtocol, TimelineCurvePreservesWideFiniteHorizontalDomain) {
    const auto dc = harkentest::MakeDC(2000, 1.0f);
    const harken::CurvePoint points[] = {{-3.0e38f, 0.0f}, {3.0e38f, 1.0f}};
    const harken::CurveHandlePair handles[] = {{-3.0e38f, 0.0f, 3.0e38f, 1.0f}};
    harken::Curve curve;
    ASSERT_TRUE(curve.SetPoints(points, handles, 2));
    harken::CurveLUT lut;
    lut.Bake(curve);
    for (const bool fadeOut : {false, true}) {
        CascadeHarness harness(dc);
        auto& envelope = harness.ctx.timelineEnvelopes[fadeOut ? 1 : 0];
        envelope = {true, fadeOut, 0, 129};
        envelope.useCurve = true;
        envelope.curve = &lut;
        harness.RenderBlock();
        for (unsigned i = 0; i <= 128; ++i) {
            const float expected = fadeOut ? 1.0f - i / 128.0f : i / 128.0f;
            ASSERT_TRUE(std::isfinite(harness.masterL[i])) << i;
            EXPECT_NEAR(expected, harness.masterL[i], 1e-6f) << i;
        }
        EXPECT_FALSE(envelope.active);
    }
}

TEST(CascadeProtocol, FadeStopRampsToZeroTruncatesAndFinishes) {
    const std::vector<float> dc = harkentest::MakeDC(2000, 1.0f);
    HARKENTEST_ASSERT_NON_SILENT(dc);

    CascadeHarness harness(dc);

    const StageResult block1 = harness.RenderBlock();
    EXPECT_EQ(kBlock, block1.framesProduced);
    EXPECT_EQ(SourcePhase::Active, block1.phase);

    // Arm a 100-frame fade the way Vn_Stop does.
    harness.ctx.fading = true;
    harness.ctx.fadeTotalFrames = 100;
    harness.ctx.fadeDoneFrames = 0;

    const StageResult block2 = harness.RenderBlock();
    EXPECT_EQ(100u, block2.framesProduced);
    EXPECT_EQ(SourcePhase::Done, block2.phase);
    HARKENTEST_ASSERT_NON_SILENT(harness.masterL);

    // Linear ramp to zero: sample i carries (total - (i+1)) / total.
    for (std::size_t i = 0; i < 100; ++i) {
        const float expected =
            static_cast<float>(100 - (i + 1)) / 100.0f;
        ASSERT_NEAR(expected, harness.masterL[i], 1e-6f)
            << "fade sample " << i;
    }
    // Truncated: nothing renders past the ramp's zero.
    for (std::size_t i = 100; i < kBlock; ++i) {
        ASSERT_EQ(0.0f, harness.masterL[i]) << "post-fade sample " << i;
    }
}

TEST(CascadeProtocol, VnStopFadeRampsThenReleasesSlot) {
    harkentest::EngineSession session(
        harkentest::MakeNullConfig(0, kBlock, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());

    const std::vector<float> dc = harkentest::MakeDC(48000, 1.0f);
    HARKENTEST_ASSERT_NON_SILENT(dc);
    const VnPCMDesc desc = harkentest::MonoDesc(dc, 48000);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(1), &desc));

    const VnPlayDesc play = harkentest::MakePlayDesc(harkentest::ObjectId(1));
    VnVoiceHandle handle = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &handle));

    harkentest::Capture out;
    harkentest::PumpAndCapture(session.Engine(), 1, out);

    // 2 ms at 48 kHz = 96 fade frames.
    ASSERT_EQ(VN_OK, Vn_Stop(handle, 2));
    harkentest::PumpAndCapture(session.Engine(), 1, out);
    HARKENTEST_ASSERT_NON_SILENT(out.left);

    for (std::size_t i = 0; i < 96; ++i) {
        const float expected = static_cast<float>(96 - (i + 1)) / 96.0f;
        ASSERT_NEAR(expected, out.left[kBlock + i], 1e-6f)
            << "fade sample " << i;
    }
    for (std::size_t i = 96; i < kBlock; ++i) {
        ASSERT_EQ(0.0f, out.left[kBlock + i]) << "post-fade sample " << i;
    }

    // The voice ended: its slot is released and the old handle is stale.
    EXPECT_EQ(nullptr, session.Engine()->voices.Resolve(harkentest::RenderHandle(
        session.Engine(), handle)));
    EXPECT_EQ(VN_STALE_HANDLE, Vn_Stop(handle, 0));

#ifdef _DEBUG
    EXPECT_TRUE(harken::memguard::IsArmed());
#endif
    EXPECT_EQ(0u, harken::memguard::HitCount());
}

// --- high-ratio voice lifecycle (pitch decimation) ---
//
// A combined ratio far above unity makes the resampler read head jump past
// its write head, which the FreeFrames underflow turns into a permanent
// stall: the stage produces nothing further. Because the fade-stop ramp only
// advances on blocks that produce frames, a stalled voice can never be faded
// out — it becomes a zombie the host cannot stop, and a short source can
// never reach its natural end. These cases drive the whole engine at a ratio
// (60:1) that overshoots the history pad but stays within the pitch contract
// ceiling, and pin the post-fix lifecycle. Every pump loop is bounded, so a
// stall shows up as a failed release inside a finite block budget.

struct NotificationLog {
    std::vector<VnNotification> notifications;
    bool Saw(std::uint32_t type) const {
        for (const VnNotification& n : notifications) {
            if (n.type == type) {
                return true;
            }
        }
        return false;
    }
};

void RecordNotification(const VnNotification* notification, void* userData) {
    static_cast<NotificationLog*>(userData)->notifications.push_back(
        *notification);
}

VnConfig ConfigWithLog(NotificationLog* log) {
    VnConfig config = harkentest::MakeNullConfig(4, kBlock, 48000);
    config.onNotification = &RecordNotification;
    config.notificationUserData = log;
    return config;
}

// 60:1 sits within the pitch contract's (0, 64] range, far above the stall
// threshold, and is not a divisor of the feed chunk, so the read head
// overshoots the history pad — the ratio that triggers the stall.
constexpr float kDecimationPitch = 60.0f;

TEST(CascadeProtocol, HighRatioFadeStopReleasesStalledVoice) {
    NotificationLog log;
    harkentest::EngineSession session(ConfigWithLog(&log));
    ASSERT_EQ(VN_OK, session.InitResult());

    // Long enough that the fade ramp (2400 frames) completes before the
    // source itself ends once the stage produces normally again.
    const std::vector<float> dc = harkentest::MakeDC(300000, 1.0f);
    HARKENTEST_ASSERT_NON_SILENT(dc);
    const VnPCMDesc desc = harkentest::MonoDesc(dc, 48000);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(1), &desc));

    const VnPlayDesc play = harkentest::MakePlayDesc(harkentest::ObjectId(1), 0.0f, kDecimationPitch);
    VnVoiceHandle handle = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &handle));

    // A couple of blocks put the voice into the high-ratio starve state.
    session.Engine()->nullBackend.Pump(2);

    // 50 ms at 48 kHz = 2400 fade frames.
    ASSERT_EQ(VN_OK, Vn_Stop(handle, 50));

    constexpr int kMaxBlocks = 64;
    bool released = false;
    for (int block = 0; block < kMaxBlocks; ++block) {
        session.Engine()->nullBackend.Pump(1);
        if (session.Engine()->voices.Resolve(harkentest::RenderHandle(
                session.Engine(), handle)) == nullptr) {
            released = true;
            break;
        }
    }
    ASSERT_EQ(VN_OK, Vn_Update());

    EXPECT_TRUE(released)
        << "faded high-ratio voice never released within " << kMaxBlocks
        << " blocks (activeVoiceCount="
        << session.Engine()->voices.ActiveCount() << ")";
    EXPECT_EQ(0u, session.Engine()->voices.ActiveCount());
    EXPECT_TRUE(log.Saw(
        static_cast<std::uint32_t>(VN_NOTIFY_VOICE_STOPPED_BY_FADE)))
        << "fade completion did not emit stopped-by-fade";
}

TEST(CascadeProtocol, StarvedFadeBeyondUint32LimitCompletesWithoutWrap) {
    const std::vector<float> dc = harkentest::MakeDC(kBlock, 1.0f);
    CascadeHarness harness(dc);

    std::vector<float> streamStorage(kBlock, 0.0f);
    float* streamPlanes[harken::kMaxChannels] = {};
    streamPlanes[0] = streamStorage.data();
    harken::StreamRing stream;
    stream.Wire(streamPlanes, kBlock);
    stream.ResetForUse(1);

    harness.ctx.streamRing = &stream;
    harness.ctx.streamGateOpen = true;
    harness.ctx.fading = true;
    constexpr std::uint64_t total = (std::uint64_t{1} << 33) + 5;
    harness.ctx.fadeTotalFrames = total;
    harness.ctx.fadeDoneFrames = (std::uint64_t{1} << 32) - 3;

    const StageResult ongoing = harness.RenderBlock();
    EXPECT_EQ(0u, ongoing.framesProduced);
    EXPECT_EQ(SourcePhase::Active, ongoing.phase);
    EXPECT_EQ((std::uint64_t{1} << 32) - 3 + kBlock,
              harness.ctx.fadeDoneFrames);
    harness.ctx.fadeDoneFrames = total - 5;

    const StageResult result = harness.RenderBlock();

    EXPECT_EQ(0u, result.framesProduced);
    EXPECT_EQ(SourcePhase::Done, result.phase);
    EXPECT_EQ(harness.ctx.fadeTotalFrames, harness.ctx.fadeDoneFrames);
}

TEST(CascadeProtocol, LongFadePreservesAudibleClockAndExactEnd) {
    const auto dc = harkentest::MakeDC(2000, 1.0f);
    CascadeHarness harness(dc);
    constexpr std::uint64_t total = (std::uint64_t{1} << 33) + 100;
    harness.ctx.fading = true;
    harness.ctx.fadeTotalFrames = total;
    harness.ctx.fadeDoneFrames = (std::uint64_t{1} << 32) - 3;

    const auto ongoing = harness.RenderBlock();
    EXPECT_EQ(kBlock, ongoing.framesProduced);
    EXPECT_EQ(SourcePhase::Active, ongoing.phase);
    EXPECT_EQ((std::uint64_t{1} << 32) - 3 + kBlock,
              harness.ctx.fadeDoneFrames);
    EXPECT_NEAR(0.5f, harness.masterL[0], 1e-6f);

    harness.ctx.fadeDoneFrames = total - 100;
    const auto ended = harness.RenderBlock();
    EXPECT_EQ(100u, ended.framesProduced);
    EXPECT_EQ(SourcePhase::Done, ended.phase);
    EXPECT_EQ(total, harness.ctx.fadeDoneFrames);
    const float inverse = 1.0f / static_cast<float>(total);
    for (std::uint32_t i = 0; i < 100; ++i) {
        EXPECT_FLOAT_EQ(static_cast<float>(99 - i) * inverse,
                        harness.masterL[i]);
    }
    for (std::uint32_t i = 100; i < kBlock; ++i) {
        EXPECT_EQ(0.0f, harness.masterL[i]);
    }
}

TEST(CascadeProtocol, StarvedTailControlsSurviveUntilSourceRecovers) {
    const auto dc = harkentest::MakeDC(1024, 1.0f);
    for (const unsigned control : {0u, 1u, 2u}) {
        for (const unsigned available : {0u, 32u}) {
            SCOPED_TRACE(::testing::Message() << control << '/' << available);
            CascadeHarness harness(dc, 1.0, ResampleQuality::Linear);
            std::vector<float> storage(1024, 1.0f);
            float* planes[harken::kMaxChannels] = {storage.data()};
            harken::StreamRing stream;
            stream.Wire(planes, 1024);
            stream.ResetForUse(1);
            stream.PublishWrite(available);
            auto& ctx = harness.ctx;
            ctx.streamRing = &stream;
            ctx.streamGateOpen = true;
            ctx.timelineEvents.eventCount = 1;
            auto& event = ctx.timelineEvents.events[0];
            event = harken::VoiceTimelineEvent{control == 0
                ? harken::TimelineEventKind::Envelope : harken::TimelineEventKind::VariableWeight};
            event.offset = 64;
            if (control == 0) {
                event.frame = 64;
                event.endFrame = 512;
                event.envelopeDirection = harken::TimelineEnvelopeDirection::FadeOut;
            } else {
                event.Weight().variableWeight = {64, 512, 1.0f, 0.0f, 1, {3, 5}, {7, 11}};
                if (control == 2) {
                    event.Weight().variableWeightOwner = {101, 7, 1};
                    auto initial = event.Weight().variableWeight;
                    initial.segmentGeneration = 1;
                    event.Weight().variableWeight.segmentGeneration = 2;
                    initial.endWeight = 1.0f;
                    ASSERT_TRUE(ctx.ApplyVariableWeightControl(event.Weight().variableWeightOwner, initial));
                }
            }
            const auto first = harness.RenderBlock();
            ASSERT_EQ(SourcePhase::Active, first.phase);
            ASSERT_LT(first.framesProduced, 64u);
            for (unsigned frame = 0; frame < first.framesProduced; ++frame)
                EXPECT_FLOAT_EQ(1.0f, harness.masterL[frame]);
            ctx.timelineEvents.eventCount = 0;
            ctx.timelineEvents.quantumIndex = 1;
            stream.PublishWrite(512);
            ASSERT_EQ(kBlock, harness.RenderBlock().framesProduced);
            EXPECT_NEAR(1.0f - (256.0f - 64.0f) / 447.0f, harness.masterL[0], 1e-6f);
        }
    }
}

TEST(CascadeProtocol, StarvedTailStopKeepsItsExactFadeClock) {
    const auto dc = harkentest::MakeDC(1024, 1.0f);
    for (const unsigned available : {0u, 32u}) {
        CascadeHarness harness(dc, 1.0, ResampleQuality::Linear);
        std::vector<float> storage(1024, 1.0f);
        float* planes[harken::kMaxChannels] = {storage.data()};
        harken::StreamRing stream;
        stream.Wire(planes, 1024);
        stream.ResetForUse(1);
        stream.PublishWrite(available);
        auto& ctx = harness.ctx;
        ctx.engineSampleRate = 48000;
        ctx.streamRing = &stream;
        ctx.streamGateOpen = true;
        ctx.timelineEvents.eventCount = 1;
        auto& event = ctx.timelineEvents.events[0];
        event = harken::VoiceTimelineEvent{harken::TimelineEventKind::Stop};
        event.offset = 200;
        ASSERT_EQ(SourcePhase::Active, harness.RenderBlock().phase);
        EXPECT_EQ(56u, ctx.fadeDoneFrames);
        EXPECT_EQ(0u, ctx.fadeStartOffsetInBlock);
        ctx.timelineEvents.eventCount = 0;
        ctx.timelineEvents.quantumIndex = 1;
        ASSERT_EQ(SourcePhase::Done, harness.RenderBlock().phase);
        EXPECT_EQ(184u, ctx.stagedPlaybackEndOffset);
    }
}

TEST(CascadeProtocol, StarvedParkDoesNotAdoptControlsAfterItsEnd) {
    const auto dc = harkentest::MakeDC(kBlock, 1.0f);
    CascadeHarness harness(dc);
    std::vector<float> storage(kBlock, 0.0f);
    float* planes[harken::kMaxChannels] = {storage.data()};
    harken::StreamRing stream;
    stream.Wire(planes, kBlock);
    stream.ResetForUse(1);
    auto& ctx = harness.ctx;
    ctx.streamRing = &stream;
    ctx.streamGateOpen = true;
    ctx.streamParkActive = true;
    ctx.fading = true;
    ctx.fadeTotalFrames = 16;
    ctx.engineSampleRate = 48000;
    ctx.timelineEvents.eventCount = 1;
    auto& event = ctx.timelineEvents.events[0];
    event = harken::VoiceTimelineEvent{harken::TimelineEventKind::Stop};
    event.offset = 200;
    EXPECT_EQ(SourcePhase::Done, harness.RenderBlock().phase);
    EXPECT_EQ(16u, ctx.stagedPlaybackEndOffset);
    EXPECT_EQ(harken::SourceTerminalKind::Parked, ctx.stagedPlaybackEnd);
}

TEST(CascadeProtocol, HighRatioImmediateStopReleasesViaEscapeValve) {
    NotificationLog log;
    harkentest::EngineSession session(ConfigWithLog(&log));
    ASSERT_EQ(VN_OK, session.InitResult());

    const std::vector<float> dc = harkentest::MakeDC(300000, 1.0f);
    HARKENTEST_ASSERT_NON_SILENT(dc);
    const VnPCMDesc desc = harkentest::MonoDesc(dc, 48000);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(1), &desc));

    const VnPlayDesc play = harkentest::MakePlayDesc(harkentest::ObjectId(1), 0.0f, kDecimationPitch);
    VnVoiceHandle handle = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &handle));

    session.Engine()->nullBackend.Pump(2);

    // An immediate cut releases the slot directly, bypassing the
    // produce-gated fade path — the escape valve holds even while the stage
    // is stalled.
    ASSERT_EQ(VN_OK, Vn_Stop(handle, 0));
    session.Engine()->nullBackend.Pump(1);
    ASSERT_EQ(VN_OK, Vn_Update());

    EXPECT_EQ(nullptr, session.Engine()->voices.Resolve(harkentest::RenderHandle(
                           session.Engine(), handle)));
    EXPECT_EQ(0u, session.Engine()->voices.ActiveCount());
    EXPECT_TRUE(log.Saw(static_cast<std::uint32_t>(VN_NOTIFY_VOICE_ENDED)))
        << "immediate stop did not emit voice-ended";
}

TEST(CascadeProtocol, HighRatioShortSourceEndsNaturally) {
    NotificationLog log;
    harkentest::EngineSession session(ConfigWithLog(&log));
    ASSERT_EQ(VN_OK, session.InitResult());

    // 2048 frames at 60:1 decimate to ~34 output frames — the whole voice
    // fits inside the first block once the stage no longer stalls.
    const std::vector<float> dc = harkentest::MakeDC(2048, 1.0f);
    HARKENTEST_ASSERT_NON_SILENT(dc);
    const VnPCMDesc desc = harkentest::MonoDesc(dc, 48000);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(1), &desc));

    const VnPlayDesc play = harkentest::MakePlayDesc(harkentest::ObjectId(1), 0.0f, kDecimationPitch);
    VnVoiceHandle handle = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &handle));

    constexpr int kMaxBlocks = 64;
    bool ended = false;
    for (int block = 0; block < kMaxBlocks; ++block) {
        session.Engine()->nullBackend.Pump(1);
        if (session.Engine()->voices.Resolve(harkentest::RenderHandle(
                session.Engine(), handle)) == nullptr) {
            ended = true;
            break;
        }
    }
    ASSERT_EQ(VN_OK, Vn_Update());

    EXPECT_TRUE(ended)
        << "short high-ratio voice never ended within " << kMaxBlocks
        << " blocks (activeVoiceCount="
        << session.Engine()->voices.ActiveCount() << ")";
    EXPECT_EQ(0u, session.Engine()->voices.ActiveCount());
    EXPECT_TRUE(log.Saw(static_cast<std::uint32_t>(VN_NOTIFY_VOICE_ENDED)))
        << "natural end did not emit voice-ended";
}

} // namespace
