#include "harken/render/DuckingReceiver.h"
#include "harken/render/SignalBlockExchange.h"

#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

namespace {

harken::DuckingPreparedParameters Parameters(std::uint32_t rate = 48000) {
    harken::DuckingPreparedParameters result;
    EXPECT_TRUE(harken::PrepareDuckingParameters(rate,
        harken::kDuckingDefaultAttackMs, harken::kDuckingDefaultReleaseMs, result));
    return result;
}

TEST(DuckingReceiver, OneWayDepthTracksRatioBelowFormerAbsoluteFloor) {
    for (float main : {1.f, .0625f, .00390625f}) {
        for (float ratio : {0.f, .5f, 1.f, 2.f}) {
            harken::DuckingReceiver receiver;
            receiver.SetParameters(Parameters());
            std::array<float, 256> a, b;
            a.fill(main * ratio);
            b.fill(main);
            const float* sides[]{a.data()};
            const float* mains[]{b.data()};
            std::array<double, 256> gains{};
            for (int block = 0; block < 160; ++block)
                ASSERT_TRUE(receiver.Process(mains, sides, 1, 256, nullptr, nullptr, 0, gains.data()));
            EXPECT_NEAR(gains.back(), std::max(0., 1.0 - .75 * ratio * ratio * ratio), 1e-9);
        }
    }
}

TEST(DuckingReceiver, OneWayFollowsRelativeCurveAndOneGainAcrossAllChannels) {
    harken::DuckingReceiver receiver;
    const auto params = Parameters();
    receiver.SetParameters(params);
    std::array<float, 256> mainLeft, mainRight, sideLeft, sideRight;
    std::array<double, 256> gains;
    mainLeft.fill(1); mainRight.fill(-.25f);
    sideLeft.fill(.2f); sideRight.fill(.3f);
    const float* main[]{mainLeft.data(), mainRight.data()};
    const float* side[]{sideLeft.data(), sideRight.data()};
    double expectedGain = 1, audible = 1, baseline = 0;
    std::uint32_t fastUntil = 1200;
    for (std::uint32_t block = 0; block < 200; ++block) {
        ASSERT_TRUE(receiver.Process(main, side, 2, 256, nullptr, nullptr, 0, gains.data()));
        for (std::uint32_t n = 0; n < 256; ++n) {
            const double energy = static_cast<double>(sideRight[0]) * sideRight[0] *
                (1 - std::pow(params.energyRise, block * 256.0 + n + 1));
            const double desired = 1 - .75 * energy * std::sqrt(energy);
            const double alpha = desired < expectedGain ? params.attack : params.release;
            expectedGain = desired + alpha * (expectedGain - desired);
            const auto frame = block * 256 + n;
            baseline = energy + std::exp(-1.0 / 2400) * (baseline - energy);
            if (energy * .5184 > .045 && energy > baseline * 5) fastUntil = frame + 1200;
            if (frame <= fastUntil) audible = expectedGain;
            else audible = expectedGain + std::exp(-1.0 / 1920) * (audible - expectedGain);
            ASSERT_NEAR(gains[n], audible, 2e-14);
        }
    }
    EXPECT_NEAR(gains.back(), 1.0 - .75 * std::pow(sideRight[0], 3), 2e-13);
    float* output[]{mainLeft.data(), mainRight.data()};
    harken::DuckingReceiver::Apply(output, 2, 256, gains.data());
    for (std::uint32_t n = 0; n < 256; ++n)
        EXPECT_FLOAT_EQ(mainRight[n], mainLeft[n] * -.25f);
}

TEST(DuckingReceiver, SustainedGainRejectsRippleButAnotherSendCanReattack) {
    using namespace harken;
    for (auto rate : {44100u, 48000u, 96000u}) {
        const auto p = Parameters(rate);
        DuckingSustain state;
        double hit = 0;
        const auto process = [&](double gain) {
            return state.Process(gain, gain, .09, p, &hit, 0, 1);
        };
        const auto ms = rate / 1000;
        for (unsigned i = 0; i < 100 * ms; ++i)
            EXPECT_EQ(process(.8), .8);
        for (unsigned i = 0; i < 10 * ms; ++i)
            ASSERT_GT(process(.1), .63);
        hit = 1;
        for (unsigned i = 0; i < 6 * ms; ++i) {
            process(.1);
            hit = 0;
        }
        EXPECT_DOUBLE_EQ(state.output, .1);
        for (unsigned i = 0; i < 22 * ms; ++i)
            process(.1);
        EXPECT_GT(process(.9), .09);
        EXPECT_LT(state.output, .11);
    }
}

TEST(DuckingReceiver, IndependentImpactSurvivesSignedCancellation) {
    using namespace harken;
    SignalBlockExchange exchange;
    const SignalConnectionInput routes[]{{0, 0, 1}, {1, 0, 1}};
    ASSERT_TRUE(exchange.Prepare({1, 256, 48000, VN_CHANNEL_LAYOUT_MONO}, 2, 1, routes));
    std::array<float, 256> a, b;
    a.fill(.5f); b.fill(-.5f);
    const float* x[]{a.data()};
    const float* y[]{b.data()};
    for (unsigned block = 0; block < 20; ++block) {
        ASSERT_TRUE(exchange.BeginBlock({1, 1, 1, block, block * 256, 256}));
        ASSERT_NE(exchange.Impacts(0), nullptr);
        EXPECT_EQ(exchange.Target(0, 0)[255], 0);
        EXPECT_EQ(exchange.Impacts(0)[255] > 0, block == 1 || block == 2);
        ASSERT_TRUE(exchange.Capture(0, x, 0, 256));
        ASSERT_TRUE(exchange.Capture(1, y, 0, 256));
        ASSERT_TRUE(exchange.CommitBlock());
    }
}

TEST(DuckingReceiver, ConnectedDecayingTailReleasesWithoutRegrab) {
    harken::DuckingReceiver receiver;
    const auto params = Parameters();
    receiver.SetParameters(params);
    constexpr std::uint32_t kBlock = 256, kBlocks = 188;
    constexpr double kTau = .1, kHz = 60;
    constexpr auto recoveryFrame = 48000 / 4;
    std::array<float, kBlock> main, side;
    main.fill(1);
    const float* mains[]{main.data()};
    const float* sides[]{side.data()};
    std::array<double, kBlock> gains;
    double previous = 1, deepest = 1;
    for (std::uint32_t block = 0; block < kBlocks; ++block) {
        for (std::uint32_t n = 0; n < kBlock; ++n) {
            const double t = (block * kBlock + n) / 48000.0;
            side[n] = static_cast<float>(std::exp(-t / kTau) * std::sin(2 * 3.14159265358979323846 * kHz * t));
        }
        ASSERT_TRUE(receiver.Process(mains, sides, 1, kBlock, nullptr, nullptr, 0, gains.data()));
        for (std::uint32_t n = 0; n < kBlock; ++n) {
            const auto frame = block * kBlock + n;
            deepest = std::min(deepest, gains[n]);
            if (frame > recoveryFrame)
                ASSERT_GE(gains[n], previous - 1e-14) << frame;
            previous = gains[n];
        }
    }
    EXPECT_LT(deepest, .9);
    EXPECT_GT(previous, .999);
}

TEST(DuckingReceiver, SilentTailReleasesFromAudibleGain) {
    harken::DuckingReceiver receiver;
    const auto p = Parameters();
    receiver.SetParameters(p);
    float one = 1, zero = 0;
    const float* main[]{&one};
    const float* silent[]{&zero};
    double gain = 1;
    for (int i = 0; i < 24000; ++i)
        ASSERT_TRUE(receiver.Process(main, main, 1, 1, nullptr, nullptr, 0, &gain));
    for (int i = 0; i < 4800; ++i) {
        const double previous = gain;
        ASSERT_TRUE(receiver.Process(main, silent, 1, 1, nullptr, nullptr, 0, &gain));
        ASSERT_GE(gain, previous);
        ASSERT_LE(gain, 1 + (previous - 1) * p.release + 1e-13) << i;
        if (i >= 960) ASSERT_NEAR(gain, 1 + (previous - 1) * p.release, 1e-13) << i;
    }
}

TEST(DuckingReceiver, ResumingDuringTailTransitionPreservesAudibleGain) {
    for (int gap : {864, 936, 960, 1008, 1152}) {
        harken::DuckingReceiver receiver;
        const auto p = Parameters();
        receiver.SetParameters(p);
        float main = .5f, side = .5f;
        const float* m[]{&main};
        const float* sc[]{&side};
        double gain = 1;
        for (int i = 0; i < 24000 + gap; ++i) {
            if (i == 24000) side = 0;
            ASSERT_TRUE(receiver.Process(m, sc, 1, 1, nullptr, nullptr, 0, &gain));
        }
        side = .5f;
        const double previous = gain;
        ASSERT_TRUE(receiver.Process(m, sc, 1, 1, nullptr, nullptr, 0, &gain));
        ASSERT_LE(std::abs(gain - previous), 1 - p.release) << gap;
    }
}

TEST(DuckingReceiver, MissingSourceReleasesAndResetClearsDetectionHistory) {
    harken::DuckingReceiver receiver;
    receiver.SetParameters(Parameters());
    std::array<float, 256> samples;
    samples.fill(1);
    const float* planes[]{samples.data()};
    std::array<double, 256> gains;
    for (int block = 0; block < 160; ++block)
        ASSERT_TRUE(receiver.Process(planes, planes, 1, 256, nullptr, nullptr, 0, gains.data()));
    EXPECT_NEAR(gains.back(), .25, 1e-10);
    const double before = gains.back();
    ASSERT_TRUE(receiver.Process(planes, nullptr, 1, 256, nullptr, nullptr, 0, gains.data()));
    for (std::uint32_t n = 0; n < 256; ++n)
        EXPECT_NEAR(gains[n], 1 + (before - 1) * std::pow(Parameters().release, n + 1), 2e-14);
    for (int block = 0; block < 220; ++block)
        ASSERT_TRUE(receiver.Process(planes, nullptr, 1, 256, nullptr, nullptr, 0, gains.data()));
    EXPECT_NEAR(gains.back(), 1, 1e-12);
    ASSERT_TRUE(receiver.Process(planes, planes, 1, 256, nullptr, nullptr, 0, gains.data()));
    receiver.Reset();
    ASSERT_TRUE(receiver.Process(planes, nullptr, 1, 256, nullptr, nullptr, 0, gains.data()));
    for (double gain : gains) EXPECT_EQ(gain, 1);
    ASSERT_TRUE(receiver.Process(planes, planes, 1, 256, nullptr, nullptr, 0, gains.data()));
    receiver.SetParameters(Parameters(44100));
    ASSERT_TRUE(receiver.Process(planes, nullptr, 1, 256, nullptr, nullptr, 0, gains.data()));
    EXPECT_EQ(gains.front(), 1);
}

TEST(DuckingReceiver, SilentSurroundChannelsPreserveDetectorHistoryAndReactivation) {
    harken::DuckingReceiver stereo, surround;
    stereo.SetParameters(Parameters());
    surround.SetParameters(Parameters());
    std::array<float, 67> left{}, right{}, sideLeft{}, sideRight{}, zero{};
    left.fill(1);
    const float* main2[]{left.data(), right.data()};
    const float* side2[]{sideLeft.data(), sideRight.data()};
    const float* main8[]{left.data(), zero.data(), zero.data(), zero.data(),
                        zero.data(), zero.data(), zero.data(), right.data()};
    const float* side8[]{sideLeft.data(), zero.data(), zero.data(), zero.data(),
                        zero.data(), zero.data(), zero.data(), sideRight.data()};
    std::array<double, 67> gain2{}, gain8{};
    for (unsigned block = 0; block < 160; ++block) {
        SCOPED_TRACE(block);
        sideLeft.fill(block >= 100 ? .3f : 0);
        sideRight.fill((block >= 8 && block < 16) || block >= 120 ? .5f : 0);
        right.fill(block >= 120 ? .5f : 0);
        ASSERT_TRUE(stereo.Process(main2, side2, 2, gain2.size(), nullptr, nullptr, 0, gain2.data()));
        ASSERT_TRUE(surround.Process(main8, side8, 8, gain8.size(), nullptr, nullptr, 0, gain8.data()));
        EXPECT_EQ(gain2, gain8);
        if (block == 16) EXPECT_LT(gain8.back(), 1);
    }
}

TEST(DuckingReceiver, ParametersRetainTimeConstantsAndRejectInvalidUpdates) {
    const auto p48 = Parameters();
    const auto p96 = Parameters(96000);
    EXPECT_NEAR(p48.attack, .995, 2e-9);
    EXPECT_NEAR(p48.release, std::exp(-1.0 / 1920), 1e-15);
    auto authored = p48;
    ASSERT_TRUE(harken::PrepareDuckingParameters(48000, harken::kDuckingDefaultAttackMs, 500, authored));
    EXPECT_EQ(authored.release, p48.release);
    EXPECT_NEAR(p96.mainFall * p96.mainFall, p48.mainFall, 1e-15);
    EXPECT_NEAR(p96.attack * p96.attack, p48.attack, 1e-15);
    auto output = p48;
    EXPECT_FALSE(harken::PrepareDuckingParameters(0, 1, 1, output));
    EXPECT_FALSE(harken::PrepareDuckingParameters(48000, .09f, 1, output));
    EXPECT_FALSE(harken::PrepareDuckingParameters(48000, 501, 1, output));
    EXPECT_FALSE(harken::PrepareDuckingParameters(48000, 1, 5001, output));
    EXPECT_FALSE(harken::PrepareDuckingParameters(48000,
        std::numeric_limits<float>::quiet_NaN(), 1, output));
    EXPECT_EQ(output.attack, p48.attack);
    EXPECT_EQ(output.sampleRate, p48.sampleRate);
}

TEST(DuckingReceiver, FeedbackReferenceAgesWhileReturnPathIsAbsent) {
    harken::DuckingReceiver switched, fresh;
    switched.SetParameters(Parameters());
    fresh.SetParameters(Parameters());
    std::array<float, 256> samples;
    samples.fill(1);
    const float* planes[]{samples.data()};
    std::array<double, 256> references, switchedGains, freshGains;
    references.fill(1e10);
    ASSERT_TRUE(switched.Process(planes, nullptr, 1, 256,
        references.data(), references.data(), 1, switchedGains.data()));
    for (int block = 0; block < 40; ++block)
        ASSERT_TRUE(switched.Process(planes, nullptr, 1, 256,
            nullptr, nullptr, 0, switchedGains.data()));
    references.fill(1);
    ASSERT_TRUE(switched.Process(planes, planes, 1, 256,
        references.data(), references.data(), 1, switchedGains.data()));
    ASSERT_TRUE(fresh.Process(planes, planes, 1, 256,
        references.data(), references.data(), 1, freshGains.data()));
    EXPECT_EQ(switchedGains, freshGains);
}

TEST(DuckingReceiver, ExtremeFiniteSamplesRetainDeepGainAndIntermediateHeadroom) {
    float left[]{std::numeric_limits<float>::max(), 4};
    float* output[]{left};
    const double gain[]{1e-40, .5};
    harken::DuckingReceiver::Apply(output, 1, 2, gain);
    EXPECT_FLOAT_EQ(left[0], .034028235f);
    EXPECT_EQ(left[1], 2);
    harken::DuckingReceiver receiver;
    receiver.SetParameters(Parameters());
    float main[]{std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};
    float side[]{std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};
    const float* m[]{main};
    const float* s[]{side};
    double gains[2];
    ASSERT_TRUE(receiver.Process(m, s, 1, 2, nullptr, nullptr, 0, gains));
    for (const double value : gains) {
        EXPECT_TRUE(std::isfinite(value));
        EXPECT_GT(value, 0);
        EXPECT_LE(value, 1);
    }
}

// Exercise the actual transport and receiver together. This is still below
// the production mixer/member installation layer, which needs its own tests.
TEST(DuckingReceiver, MutualFeedbackSettlesWithSignedBiasAndMemberCancellation) {
    for (const auto rate : {44100u, 48000u, 96000u})
    for (const auto frames : {64u, 256u, 512u})
    for (int scenario = 0; scenario < 3; ++scenario) {
        SCOPED_TRACE(::testing::Message() << rate << '/' << frames << '/' << scenario);
        const float mainValue = scenario == 2 ? .001f : 1;
        const float tapScale = scenario == 2 ? .5005f : 1;
        const float bias = scenario == 1 ? -.7f : 0;
        const double reference = scenario == 2 ? 1.999 : 1;
        const double slope = 1 / (1 / harken::kDuckingBaselineSlope + 1);
        harken::SignalBlockExchange exchange;
        const harken::SignalConnectionInput routes[]{{0, 1, 1}, {1, 0, 1}, {2, 0, 1}, {2, 1, 1}};
        ASSERT_TRUE(exchange.Prepare({1, frames, rate, VN_CHANNEL_LAYOUT_MONO}, 3, 2, routes));
        harken::DuckingReceiver receivers[2];
        for (auto& receiver : receivers) receiver.SetParameters(Parameters(rate));
        std::vector<float> main(frames, mainValue), source(frames), external(frames, bias);
        std::vector<double> bound(frames, reference), gains(frames);
        double final[2]{};
        for (std::uint32_t block = 0; block < rate * 2 / frames; ++block) {
            ASSERT_TRUE(exchange.BeginBlock({1, 1, 1, block,
                static_cast<std::uint64_t>(block) * frames, frames}));
            for (std::uint32_t target = 0; target < 2; ++target) {
                const float* mainPlanes[]{main.data()};
                const float* sidePlanes[]{exchange.Target(target, 0)};
                ASSERT_TRUE(receivers[target].Process(mainPlanes, sidePlanes, 1, frames,
                    bound.data(), bound.data(), slope, gains.data()));
                for (std::uint32_t n = 0; n < frames; ++n)
                    source[n] = static_cast<float>(tapScale * gains[n]);
                if (block == 0 && target == 0) source[0] *= .999999f;
                const float* sourcePlanes[]{source.data()};
                ASSERT_TRUE(exchange.Capture(target, sourcePlanes, 0, frames));
                final[target] = gains.back();
            }
            const float* externalPlanes[]{external.data()};
            ASSERT_TRUE(exchange.Capture(2, externalPlanes, 0, frames));
            ASSERT_TRUE(exchange.CommitBlock());
        }
        const double expected = (1 - slope * bias / reference) /
            (1 + slope * tapScale / reference);
        EXPECT_NEAR(final[0], expected, 3e-7);
        EXPECT_NEAR(final[1], expected, 3e-7);
        EXPECT_NEAR(final[0], final[1], 3e-7);
    }
}


TEST(DuckingReceiver, DormancyPreservesExactFixedPointAndRealBranch) {
    using namespace harken;
    DuckingReceiver receiver;
    receiver.SetParameters(Parameters());
    DuckingDormantState saved;
    EXPECT_FALSE(receiver.CaptureDormantState(2, true, false, 0, false, saved));
    DuckingDormantState fixed;
    fixed.channels = 2; fixed.sampleRate = 48000;
    fixed.gain = std::nextafter(1.0, 0.0);
    ASSERT_TRUE(receiver.RestoreDormantState(fixed));
    ASSERT_TRUE(receiver.CaptureDormantState(2, true, true, .5, true, saved));
    EXPECT_EQ(std::bit_cast<std::uint64_t>(fixed.gain), std::bit_cast<std::uint64_t>(saved.gain));
    EXPECT_FALSE(receiver.CaptureDormantState(1, true, false, 0, false, saved));
    DuckingReceiver restored;
    restored.SetParameters(Parameters());
    ASSERT_TRUE(restored.RestoreDormantState(saved));
    std::array<float, 64> main, side;
    main.fill(.5f); side.fill(.07f);
    const float* mains[]{main.data(), main.data()};
    const float* sides[]{side.data(), side.data()};
    std::array<double, 64> expected{}, actual{};
    ASSERT_TRUE(receiver.Process(mains, sides, 2, 64, nullptr, nullptr, 0, expected.data()));
    ASSERT_TRUE(restored.Process(mains, sides, 2, 64, nullptr, nullptr, 0, actual.data()));
    EXPECT_EQ(expected, actual);
    EXPECT_FALSE(receiver.CaptureDormantState(2, true, false, 0, false, saved));
    fixed.gain = .5;
    ASSERT_TRUE(receiver.RestoreDormantState(fixed));
    EXPECT_FALSE(receiver.CaptureDormantState(2, false, false, 0, false, saved));
    fixed.gain = std::numeric_limits<double>::quiet_NaN();
    ASSERT_TRUE(receiver.RestoreDormantState(fixed));
    EXPECT_FALSE(receiver.CaptureDormantState(2, false, false, 0, false, saved));
    // A frozen-energy fixture isolates the connected/null detector distinction.
    auto parameters = Parameters(); parameters.energyFall = 1;
    receiver.SetParameters(parameters);
    fixed.gain = 1; fixed.energy[0] = 1;
    ASSERT_TRUE(receiver.RestoreDormantState(fixed));
    EXPECT_TRUE(receiver.CaptureDormantState(2, false, false, 0, false, saved));
    EXPECT_FALSE(receiver.CaptureDormantState(2, true, false, 0, false, saved));
    restored.SetParameters(Parameters(44100));
    EXPECT_FALSE(restored.RestoreDormantState(saved));
}

} // namespace
