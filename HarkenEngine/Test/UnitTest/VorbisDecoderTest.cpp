#include "Common/VorbisFixture.h"
#include "../../ThirdParty/vorbis-decoder/decoder.h"
#include "harken/core/AllocGuard.h"
#include "harken/media/VorbisDecoder.h"
#include "AllocationProbe.h"
#include <gtest/gtest.h>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <memory>
#include <vector>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
struct Memory {
    std::size_t allocations = 0, live = 0, failAt = 0;
    HvMemory Callbacks() {
        return {this, [](void* user, std::size_t n) -> void* {
            auto& m = *static_cast<Memory*>(user);
            if (++m.allocations == m.failAt) return nullptr;
            auto* p = std::malloc(n); if (p) ++m.live; return p;
        }, [](void* user, void* p) {
            if (p) { --static_cast<Memory*>(user)->live; std::free(p); }
        }};
    }
};
using Tables = std::unique_ptr<HvTables, decltype(&hv_tables_destroy)>;
using DecoderSetup = std::unique_ptr<HvSetup, decltype(&hv_setup_destroy)>;
using Backing = std::vector<std::max_align_t>;
Backing Storage(std::size_t bytes) { return Backing((bytes + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t)); }
constexpr std::size_t kSetupBudget = 64 * 1024 * 1024;

TEST(VorbisDecoder, FloorZeroIsExplicitlyUnsupportedInResourceAndFixturePreparation) {
    const auto fixture = harken::test::MakeVorbisFixture(1);
    harken::VorbisMedia media;
    ASSERT_TRUE(harken::ParseVorbisTestMedia(fixture.media.data(), fixture.media.size(), media));
    std::vector<std::uint8_t> setup{5, 'v', 'o', 'r', 'b', 'i', 's'};
    unsigned bit = 0;
    auto put = [&](std::uint32_t value, unsigned n) {
        for (unsigned i = 0; i < n; ++i, ++bit) {
            if ((bit & 7) == 0) setup.push_back(0);
            setup.back() |= ((value >> i) & 1) << (bit & 7);
        }
    };
    put(0,8); put(0x564342,24); put(1,16); put(1,24);
    put(0,1); put(0,1); put(0,5); put(1,4);
    put(0,32); put(0,32); put(0,4); put(0,1); put(0,1);
    put(0,6); put(0,16);
    put(0,6); put(0,16); put(1,8); put(48000,16); put(63,16);
    put(6,6); put(100,8); put(0,4); put(0,8);
    put(0,6); put(0,16); put(0,24); put(0,24); put(0,24);
    put(0,6); put(0,8); put(0,3); put(0,1);
    put(0,6); put(0,16); put(0,1); put(0,1); put(0,2); put(0,8); put(0,8); put(0,8);
    put(0,6); put(0,1); put(0,16); put(0,16); put(0,8); put(1,1);
    try {
        harken::test::ValidateVorbisFixtureSetup(media.ident, media.identBytes, setup.data(), setup.size());
        FAIL() << "floor zero accepted";
    } catch (const std::runtime_error& e) {
        EXPECT_STREQ(e.what(), "Unsupported Vorbis floor type");
    }
    Memory memory;
    Tables tables(hv_tables_create(memory.Callbacks(), kSetupBudget), hv_tables_destroy);
    HvResult result;
    DecoderSetup rejected(hv_setup_create(memory.Callbacks(), kSetupBudget, tables.get(), media.ident,
        media.identBytes, setup.data(), setup.size(), &result), hv_setup_destroy);
    EXPECT_EQ(rejected, nullptr); EXPECT_EQ(result, HV_UNSUPPORTED);
}

TEST(VorbisDecoder, InspectionAndPlaybackRejectInvalidDimensionsAndIncompleteUnusedCodebooks) {
    const auto fixture = harken::test::MakeVorbisFixture(1);
    harken::VorbisMedia media;
    ASSERT_TRUE(harken::ParseVorbisTestMedia(fixture.media.data(), fixture.media.size(), media));
    Memory memory;
    Tables tables(hv_tables_create(memory.Callbacks(), kSetupBudget), hv_tables_destroy);
    ASSERT_NE(tables, nullptr);
    const auto tableAllocations = memory.live;
    for (unsigned map : {1u, 2u}) for (auto [dimension, length] :
         {std::pair{1u, 1u}, std::pair{0u, 1u}, std::pair{1u, 2u}}) {
        std::vector<std::uint8_t> setup{5, 'v', 'o', 'r', 'b', 'i', 's'};
        unsigned bit = 0;
        auto put = [&](std::uint32_t value, unsigned n) {
            for (unsigned i = 0; i < n; ++i, ++bit) {
                if ((bit & 7) == 0) setup.push_back(0);
                setup.back() |= ((value >> i) & 1) << (bit & 7);
            }
        };
        put(1,8);
        // The first mapped book is deliberately unused by floor and residue.
        put(0x564342,24); put(dimension,16); put(1,24);
        put(0,1); put(0,1); put(length - 1,5); put(map,4);
        put(0,32); put(0,32); put(0,4); put(0,1);
        if (dimension) put(0,1);
        put(0x564342,24); put(1,16); put(1,24);
        put(0,1); put(0,1); put(0,5); put(0,4);
        put(0,6); put(0,16);
        put(0,6); put(1,16); put(0,5); put(0,2); put(6,4);
        put(0,6); put(1,16); put(0,24); put(0,24); put(0,24);
        put(0,6); put(1,8); put(0,3); put(0,1);
        put(0,6); put(0,16); put(0,1); put(0,1); put(0,2); put(0,8); put(0,8); put(0,8);
        put(0,6); put(0,1); put(0,16); put(0,16); put(0,8); put(1,1);
        HvResult result;
        DecoderSetup decoded(hv_setup_create(memory.Callbacks(), kSetupBudget, tables.get(), media.ident,
            media.identBytes, setup.data(), setup.size(), &result), hv_setup_destroy);
        const bool valid = dimension != 0 && length == 1;
        EXPECT_EQ(result, valid ? HV_OK : HV_INVALID) << map;
        EXPECT_EQ(decoded != nullptr, valid) << map;
        const auto inspected = hv_inspect_packets(memory.Callbacks(), kSetupBudget, media.ident,
            media.identBytes, setup.data(), setup.size(),
            [](const HvSetup*, const void*) -> int { return 1; }, nullptr);
        EXPECT_EQ(inspected, result);
        decoded.reset();
        EXPECT_EQ(memory.live, tableAllocations);
    }
}

TEST(VorbisDecoder, PoolGrowsReusesRetiresAndReleasesSharedSetup) {
    const auto fixture = harken::test::MakeVorbisFixture(2);
    harken::VorbisMedia media;
    ASSERT_TRUE(harken::ParseVorbisTestMedia(fixture.media.data(), fixture.media.size(), media));
    harken::VorbisSettingsCache cache;
    ASSERT_TRUE(cache.Initialize(kSetupBudget));
    harken::VorbisPrepareResult result;
    auto a = cache.Prepare(media, kSetupBudget, result);
    ASSERT_NE(a, nullptr); ASSERT_EQ(result, harken::VorbisPrepareResult::Ok);
    auto b = cache.Prepare(media, kSetupBudget, result);
    ASSERT_EQ(a, b);
    const auto bytes = harken::VorbisStatePool::RequiredBytes(*a);
    harken::VorbisStatePool pool;
    auto* first = pool.Acquire(a); auto* second = pool.Acquire(b);
    ASSERT_NE(first, nullptr); ASSERT_NE(second, nullptr); ASSERT_NE(first, second);
    auto* third = pool.Acquire(a); ASSERT_NE(third, nullptr);
    EXPECT_EQ(pool.ActiveBytes(), bytes * 3);
    first->Retire(); pool.Collect(); EXPECT_EQ(pool.ActiveBytes(), bytes * 2);
    auto* reused = pool.Acquire(a); EXPECT_EQ(reused, first); EXPECT_EQ(pool.Bytes(), bytes * 3);
    std::weak_ptr<const harken::VorbisSettings> weak = a; a.reset(); b.reset();
    EXPECT_FALSE(weak.expired()); reused->Retire(); second->Retire(); third->Retire(); pool.Collect();
    EXPECT_TRUE(weak.expired()); EXPECT_EQ(pool.ActiveBytes(), 0u);
    EXPECT_EQ(pool.Bytes(), 0u);
    a = cache.Prepare(media, kSetupBudget, result); ASSERT_NE(a, nullptr);
    auto* cached = pool.Acquire(a);
    ASSERT_NE(cached, nullptr); EXPECT_EQ(pool.Bytes(), bytes);
    cached->Retire(); pool.Collect();
}

TEST(VorbisDecoder, PoolReordersCanonicalChannelsWithoutAllocatingOnRenderRetirement) {
    harken::VorbisSettingsCache cache; ASSERT_TRUE(cache.Initialize(kSetupBudget));
    harken::VorbisWorkspace workspace; ASSERT_TRUE(workspace.Initialize());
    harken::VorbisStatePool pool;
    for (unsigned channels : {1u, 2u, 4u, 6u, 8u}) {
        const auto fixture = harken::test::MakeVorbisFixture(channels);
        harken::VorbisMedia media;
        ASSERT_TRUE(harken::ParseVorbisTestMedia(fixture.media.data(), fixture.media.size(), media));
        harken::VorbisPrepareResult status;
        auto settings = cache.Prepare(media, kSetupBudget, status); ASSERT_NE(settings, nullptr);
        auto* state = pool.Acquire(settings); ASSERT_NE(state, nullptr);
        std::vector<float> actual(media.frames * channels);
        bool ok = true; std::uint64_t frame = 0;
        allocation_probe::count = 0; allocation_probe::enabled = true;
        {
            harken::memguard::AudioThreadScope audio;
            for (std::uint64_t at = 0; at < media.packetBytes;) {
                const std::uint8_t* packet; std::uint32_t bytes;
                if (!media.Packet(at, packet, bytes)) { ok = false; break; }
                const float* pcm[8]{}; unsigned count = 0;
                if (!state->Decode(workspace, packet, bytes, pcm, count)) { ok = false; break; }
                for (unsigned i = 0; i < count && frame < media.frames; ++i, ++frame)
                    for (unsigned ch = 0; ch < channels; ++ch) actual[frame * channels + ch] = pcm[ch][i];
                at += bytes + 2;
            }
            state->Retire();
        }
        allocation_probe::enabled = false;
        EXPECT_EQ(allocation_probe::count, 0u); ASSERT_TRUE(ok); ASSERT_EQ(frame, media.frames);
        static constexpr unsigned map6[] = {0, 2, 1, 5, 3, 4};
        static constexpr unsigned map8[] = {0, 2, 1, 7, 5, 6, 3, 4};
        for (std::uint64_t i = 0; i < media.frames; ++i) for (unsigned ch = 0; ch < channels; ++ch)
            ASSERT_EQ(actual[i * channels + ch], fixture.reference[i * channels +
                (channels == 6 ? map6[ch] : channels == 8 ? map8[ch] : ch)]);
        pool.Collect(); EXPECT_EQ(pool.ActiveBytes(), 0u);
    }
}

TEST(VorbisDecoder, RateAndQualityMatrixMatchesIndependentReferenceAcrossSeekAndLoop) {
    harken::VorbisCodec codec(0);
    std::vector<std::pair<unsigned, unsigned>> specs;
    for (unsigned quality = 0; quality <= 10; ++quality) specs.emplace_back(48000, quality);
    for (unsigned rate : {22050u, 32000u, 44100u}) specs.emplace_back(rate, 4);
    for (const auto& [rate, quality] : specs) {
        const auto name = "stereo-" + std::to_string(rate) + "-q" + std::to_string(quality) + ".ogg";
        SCOPED_TRACE(name);
        const auto frames = rate + 137u;
        const auto loopStart = frames / 3 + 17, loopEnd = frames * 2 / 3 + 29;
        const auto fixture = harken::test::MakeVorbisFixture(name, false, loopStart, loopEnd);
        harken::VorbisPrepareResult result;
        auto source = harken::VorbisResident::Prepare(codec, fixture.media, kSetupBudget, result);
        ASSERT_NE(source, nullptr);
        ASSERT_EQ(rate, source->View().sampleRate);
        ASSERT_EQ(frames, source->View().frames);
        ASSERT_EQ(frames * 2u, fixture.reference.size());
        auto* decoder = source->Acquire(); ASSERT_NE(decoder, nullptr);
        const auto check = [&](std::uint64_t first, std::uint64_t end) {
            for (auto frame = first; frame < end;) {
                harken::PCMView output;
                ASSERT_TRUE(decoder->Read(frame, static_cast<unsigned>(std::min<std::uint64_t>(127, end - frame)), 0, output));
                ASSERT_GT(output.frames, 0u);
                for (unsigned i = 0; i < output.frames; ++i)
                    for (unsigned channel = 0; channel < 2; ++channel)
                        ASSERT_EQ(fixture.reference[(frame + i) * 2 + channel], static_cast<const float*>(output.channels[channel])[i * output.stride]) << frame + i;
                frame += output.frames;
            }
        };
        ASSERT_NO_FATAL_FAILURE(check(0, frames));
        for (auto first : {frames / 2 + 1, frames - 31, 1u, loopStart})
            ASSERT_NO_FATAL_FAILURE(check(first, std::min(frames, first + 511)));
        for (unsigned repeat = 0; repeat < 3; ++repeat)
            ASSERT_NO_FATAL_FAILURE(check(loopStart, loopEnd));
        decoder->Retire(); codec.states.Collect();
        EXPECT_EQ(0u, codec.states.Bytes());
        EXPECT_GT(*std::max_element(fixture.reference.begin(), fixture.reference.end()), 0.01f);
    }
}

TEST(VorbisDecoder, DISABLED_DesktopDecodeTiming) {
    const bool memoryOnly = std::getenv("HARKEN_DECODER_MEMORY_ONLY") != nullptr;
    const auto threadMicros = []() -> double {
#if defined(_WIN32)
        FILETIME creation{}, exit{}, kernel{}, user{};
        if (!GetThreadTimes(GetCurrentThread(), &creation, &exit, &kernel, &user)) return -1;
        const auto ticks = [](FILETIME time) { return (static_cast<std::uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime; };
        return static_cast<double>(ticks(kernel) + ticks(user)) / 10;
#else
        return -1;
#endif
    };
    for (unsigned channels : {1u, 2u, 6u, 8u}) {
        SCOPED_TRACE(channels);
        const auto fixture = harken::test::MakeVorbisFixture(channels);
        harken::VorbisMedia media;
        ASSERT_TRUE(harken::ParseVorbisTestMedia(fixture.media.data(), fixture.media.size(), media));
        harken::VorbisSettingsCache cache; ASSERT_TRUE(cache.Initialize(kSetupBudget));
        harken::VorbisWorkspace workspace; ASSERT_TRUE(workspace.Initialize());
        harken::VorbisPrepareResult status;
        auto settings = cache.Prepare(media, kSetupBudget, status); ASSERT_NE(settings, nullptr);
        const auto stateBytes = harken::VorbisStatePool::RequiredBytes(*settings);
        std::printf("decoder_asset channels=%u rate=%u frames=%llu compressed_bytes=%zu pcm_float_bytes=%llu state_bytes=%zu setup_bytes=%zu tables_bytes=%zu workspace_bytes=%zu\n",
            channels, media.sampleRate, static_cast<unsigned long long>(media.frames), fixture.media.size(),
            static_cast<unsigned long long>(media.frames * channels * sizeof(float)), stateBytes, settings->Bytes(), cache.TableBytes(), workspace.Bytes());
        for (unsigned voices : {1u, 128u, 256u}) {
            harken::VorbisStatePool pool;
            std::vector<harken::VorbisStatePool::State*> states;
            states.reserve(voices);
            const auto acquireBegin = std::chrono::steady_clock::now();
            for (unsigned i = 0; i < voices; ++i) { states.push_back(pool.Acquire(settings)); ASSERT_NE(states.back(), nullptr); }
            const auto acquireUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - acquireBegin).count();
            EXPECT_EQ(pool.ActiveBytes(), stateBytes * voices);
            if (!memoryOnly) {
                std::vector<double> timings, periodShares;
                timings.reserve(media.packetBytes / 2 * 10); periodShares.reserve(timings.capacity());
                bool ok = true; std::uint64_t produced = 0;
                double cpuBegin = 0, cpuEnd = 0;
                for (unsigned repeat = 0; repeat < 12; ++repeat) {
                    if (repeat == 2) cpuBegin = threadMicros();
                    for (auto* state : states) state->Restart();
                    for (std::uint64_t at = 0; at < media.packetBytes;) {
                        const std::uint8_t* packet; std::uint32_t bytes; ASSERT_TRUE(media.Packet(at, packet, bytes));
                        unsigned count = 0;
                        const auto begin = std::chrono::steady_clock::now();
                        for (auto* state : states) {
                            const float* pcm[8]{};
                            if (!state->Decode(workspace, packet, bytes, pcm, count)) ok = false;
                            if (repeat >= 2) produced += count;
                        }
                        const auto us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin).count();
                        if (repeat >= 2) {
                            timings.push_back(us);
                            if (count != 0) periodShares.push_back(us * media.sampleRate / (count * 1000000.0));
                        }
                        at += bytes + 2;
                    }
                }
                cpuEnd = threadMicros();
                const auto cpuUs = cpuBegin >= 0 && cpuEnd >= cpuBegin ? cpuEnd - cpuBegin : -1;
                ASSERT_TRUE(ok); ASSERT_GT(produced, 0u); ASSERT_FALSE(periodShares.empty());
                double total = 0; for (auto time : timings) total += time;
                std::sort(timings.begin(), timings.end()); std::sort(periodShares.begin(), periodShares.end());
                std::printf("decoder_timing voices=%u channels=%u rate=%u batches=%zu mean_us=%.3f p50_us=%.3f p99_us=%.3f max_us=%.3f ns_per_source_frame=%.3f thread_cpu_us=%.3f packet_period_share_p50=%.6f packet_period_share_p99=%.6f packet_period_share_max=%.6f cold_acquire_us=%.3f workspace_peak=%zu\n",
                    voices, channels, media.sampleRate, timings.size(), total / timings.size(), timings[timings.size()/2], timings[timings.size()*99/100], timings.back(),
                    total * 1000 / produced, cpuUs, periodShares[periodShares.size()/2], periodShares[periodShares.size()*99/100], periodShares.back(), acquireUs, workspace.HighWater());
            }
            auto* prepared = pool.Acquire(settings); ASSERT_NE(nullptr, prepared);
            const auto preparedTotal = pool.Bytes();
            const auto retired = voices / 2;
            for (unsigned i = 0; i < retired; ++i) states[i]->Retire();
            const auto beforeCollect = pool.Bytes();
            pool.Collect();
            std::printf("decoder_lifecycle channels=%u voices=%u active_bytes=%zu prepared_bytes=%zu retired_before_collect_bytes=%zu pool_before_collect_bytes=%zu free_after_collect_bytes=%zu pool_high_water=%zu\n",
                channels, voices, (voices-retired)*stateBytes, stateBytes, retired*stateBytes, beforeCollect, pool.Bytes()-pool.ActiveBytes(), pool.HighWater());
            EXPECT_EQ(beforeCollect, preparedTotal);
            for (unsigned i = retired; i < voices; ++i) states[i]->Retire();
            prepared->Retire(); pool.Collect();
            EXPECT_EQ(0u, pool.ActiveBytes()); EXPECT_EQ(0u, pool.Bytes());
            std::printf("decoder_reclaimed channels=%u voices=%u pool_bytes=%zu active_bytes=%zu\n", channels, voices, pool.Bytes(), pool.ActiveBytes());
        }
    }
}

TEST(VorbisDecoder, ExactAcrossLayoutsSeeksRestartsAndSharedSettings) {
    Memory memory;
    {
        Tables tables(hv_tables_create(memory.Callbacks(), kSetupBudget), hv_tables_destroy);
        ASSERT_NE(tables, nullptr);
        auto scratch = Storage(hv_workspace_bytes());
        auto* workspace = hv_workspace_init(scratch.data(), scratch.size() * sizeof(std::max_align_t));
        ASSERT_NE(workspace, nullptr);
        for (unsigned channels : {1u, 2u, 4u, 6u, 8u}) {
            SCOPED_TRACE(channels);
            auto fixture = harken::test::MakeVorbisFixture(channels, true, 48713, 95019);
            harken::VorbisMedia media;
            ASSERT_TRUE(harken::ParseVorbisTestMedia(fixture.media.data(), fixture.media.size(), media));
            HvResult result = HV_INVALID;
            DecoderSetup setup(hv_setup_create(memory.Callbacks(), kSetupBudget, tables.get(), media.ident,
                media.identBytes, media.setup, media.setupBytes, &result), hv_setup_destroy);
            ASSERT_EQ(result, HV_OK); ASSERT_NE(setup, nullptr);
            auto backing = Storage(hv_state_bytes(setup.get()));
            auto* state = hv_state_init(backing.data(), backing.size() * sizeof(std::max_align_t), setup.get());
            ASSERT_NE(state, nullptr);
            for (auto target : {0ull, 48713ull, 4095ull, 95018ull, 143001ull, 1ull}) {
                SCOPED_TRACE(target);
                hv_state_restart(state);
                const auto* point = media.Seek(target);
                auto skip = point->discardFrames + target % media.seekGranularity;
                auto offset = point->PacketOffset();
                std::uint64_t frame = target;
                while (frame < media.frames) {
                    const std::uint8_t* packet; std::uint32_t bytes;
                    ASSERT_TRUE(media.Packet(offset, packet, bytes));
                    float** pcm = nullptr; unsigned count = 0;
                    ASSERT_EQ(hv_decode_packet(state, workspace, packet, bytes, &pcm, &count), HV_OK);
                    const auto discard = std::min<std::uint64_t>(skip, count); skip -= discard;
                    for (unsigned i = static_cast<unsigned>(discard); i < count && frame < media.frames; ++i, ++frame)
                        for (unsigned ch = 0; ch < channels; ++ch)
                            ASSERT_EQ(pcm[ch][i], fixture.reference[frame * channels + ch]) << frame << '/' << ch;
                    offset += bytes + 2;
                }
            }
            std::printf("decoder_memory channels=%u tables=%zu setup=%zu setup_peak=%zu state=%zu workspace_capacity=%zu workspace_high_water=%zu\n",
                channels, hv_tables_bytes(tables.get()), hv_setup_bytes(setup.get()), hv_setup_peak_bytes(setup.get()),
                hv_state_bytes(setup.get()), hv_workspace_bytes(), hv_workspace_high_water(workspace));
        }
    }
    EXPECT_EQ(memory.live, 0u);
}

TEST(VorbisDecoder, RenderUsesNoAllocatorAndExistingAudioMemoryGuard) {
    Memory memory;
    Tables tables(hv_tables_create(memory.Callbacks(), kSetupBudget), hv_tables_destroy);
    ASSERT_NE(tables, nullptr);
    const auto fixture = harken::test::MakeVorbisFixture(8);
    harken::VorbisMedia media;
    ASSERT_TRUE(harken::ParseVorbisTestMedia(fixture.media.data(), fixture.media.size(), media));
    HvResult result;
    DecoderSetup setup(hv_setup_create(memory.Callbacks(), kSetupBudget, tables.get(), media.ident,
        media.identBytes, media.setup, media.setupBytes, &result), hv_setup_destroy);
    ASSERT_EQ(result, HV_OK); ASSERT_NE(setup, nullptr);
    auto backing = Storage(hv_state_bytes(setup.get())); auto scratch = Storage(hv_workspace_bytes());
    auto* state = hv_state_init(backing.data(), backing.size() * sizeof(std::max_align_t), setup.get());
    auto* workspace = hv_workspace_init(scratch.data(), scratch.size() * sizeof(std::max_align_t));
    ASSERT_NE(state, nullptr); ASSERT_NE(workspace, nullptr);
    const auto before = memory.allocations;
    const bool wasArmed = harken::memguard::IsArmed(); harken::memguard::Install();
    harken::memguard::AllocationObservation observed{};
    bool ok = true; allocation_probe::count = 0; allocation_probe::enabled = true;
    {
        harken::memguard::AllocationObservationScope observation(observed);
        harken::memguard::AudioThreadScope audio;
        for (unsigned repeat = 0; repeat < 3 && ok; ++repeat) {
            hv_state_restart(state);
            for (std::uint64_t offset = 0; offset < media.packetBytes;) {
                const std::uint8_t* packet; std::uint32_t bytes;
                if (!media.Packet(offset, packet, bytes)) { ok = false; break; }
                float** pcm = nullptr; unsigned count = 0;
                if (hv_decode_packet(state, workspace, packet, bytes, &pcm, &count) != HV_OK) { ok = false; break; }
                offset += bytes + 2;
            }
        }
    }
    allocation_probe::enabled = false;
    if (!wasArmed) harken::memguard::Uninstall();
    EXPECT_TRUE(ok); EXPECT_EQ(memory.allocations, before); EXPECT_EQ(allocation_probe::count, 0u);
    EXPECT_EQ(observed.audio.allocations + observed.audio.reallocations, 0u);
#if defined(_DEBUG) && defined(_MSC_VER)
    EXPECT_TRUE(observed.available);
#endif
    std::printf("decoder_audio_guard available=%d allocator_calls=%zu cpp_allocations=%zu\n",
        observed.available, memory.allocations - before, allocation_probe::count);
}

TEST(VorbisDecoder, PreparationFailureReleasesEveryAllocationAndRejectsUnsupportedChannels) {
    const auto fixture = harken::test::MakeVorbisFixture(2);
    harken::VorbisMedia media;
    ASSERT_TRUE(harken::ParseVorbisTestMedia(fixture.media.data(), fixture.media.size(), media));
    Memory memory;
    Tables tables(hv_tables_create(memory.Callbacks(), kSetupBudget), hv_tables_destroy);
    ASSERT_NE(tables, nullptr);
    const auto baselineLive = memory.live;
    HvResult result;
    {
        DecoderSetup setup(hv_setup_create(memory.Callbacks(), 1, tables.get(), media.ident,
            media.identBytes, media.setup, media.setupBytes, &result), hv_setup_destroy);
        EXPECT_EQ(setup, nullptr); EXPECT_EQ(result, HV_MEMORY);
    }
    const auto before = memory.allocations;
    {
        DecoderSetup valid(hv_setup_create(memory.Callbacks(), kSetupBudget, tables.get(), media.ident,
            media.identBytes, media.setup, media.setupBytes, &result), hv_setup_destroy);
        ASSERT_EQ(result, HV_OK); ASSERT_NE(valid, nullptr);
    }
    const auto preparationAllocations = memory.allocations - before;
    for (std::size_t fail = 1; fail <= preparationAllocations; ++fail) {
        memory.failAt = memory.allocations + fail;
        DecoderSetup setup(hv_setup_create(memory.Callbacks(), kSetupBudget, tables.get(), media.ident,
            media.identBytes, media.setup, media.setupBytes, &result), hv_setup_destroy);
        EXPECT_EQ(setup, nullptr); EXPECT_EQ(result, HV_MEMORY);
        EXPECT_EQ(memory.live, baselineLive) << fail;
    }
    memory.failAt = 0;
    std::vector<std::uint8_t> ident(media.ident, media.ident + media.identBytes);
    for (unsigned channel : {3u, 5u, 7u}) {
        ident[11] = static_cast<std::uint8_t>(channel);
        DecoderSetup setup(hv_setup_create(memory.Callbacks(), kSetupBudget, tables.get(), ident.data(), ident.size(),
            media.setup, media.setupBytes, &result), hv_setup_destroy);
        EXPECT_EQ(setup, nullptr); EXPECT_EQ(result, HV_UNSUPPORTED); EXPECT_EQ(memory.live, baselineLive);
    }
}

TEST(VorbisDecoder, IndependentResidentVoicesRetainTheirOwnSeekAndOverlapHistory) {
    const auto fixture = harken::test::MakeVorbisFixture(2);
    harken::VorbisCodec codec(0);
    harken::VorbisPrepareResult result;
    auto source = harken::VorbisResident::Prepare(codec, fixture.media, kSetupBudget, result);
    ASSERT_NE(source, nullptr);
    auto* first = source->Acquire();
    auto* second = source->Acquire();
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);

    const auto check = [&](harken::MediaDecoder* decoder, std::uint64_t frame, std::uint32_t request = 256) {
        harken::PCMView audio;
        ASSERT_TRUE(decoder->Read(frame, request, 0, audio));
        ASSERT_GT(audio.frames, 0u);
        ASSERT_EQ(audio.channelCount, 2u);
        for (unsigned n = 0; n < audio.frames; ++n)
            for (unsigned ch = 0; ch < 2; ++ch)
                ASSERT_EQ(static_cast<const float*>(audio.channels[ch])[n], fixture.reference[(frame + n) * 2 + ch]);
    };
    for (auto start : {0u, 8065u, 382u, 4112u, 0u}) {
        for (unsigned i = 0; i < 8; ++i) {
            check(first, start + i * 256);
            check(second, start + (i > 2 ? i * 256 : 1741 + i * 256));
        }
    }
    // A continuous reader can leave an unfinished transform in the shared
    // workspace. Interleave another reader and a seek while it is pending.
    for (unsigned block = 0; block < 96; ++block) {
        const auto frame = block * 128u;
        check(first, frame, 128);
        if (block % 13 == 7) check(second, frame + 3072u, 128);
        if (block % 23 == 19) check(first, 9183u, 128);
    }
    first->Retire();
    second->Retire();
    codec.states.Collect();
    EXPECT_EQ(codec.states.ActiveBytes(), 0u);
}

TEST(VorbisDecoder, ResidentCodecSeekAndRetirementUseNoAudioThreadAllocation) {
    const auto fixture = harken::test::MakeVorbisFixture(6, false, 257, 1023);
    harken::VorbisCodec codec(0);
    harken::VorbisPrepareResult result;
    auto source = harken::VorbisResident::Prepare(codec, fixture.media, kSetupBudget, result);
    ASSERT_NE(source, nullptr);
    auto* decoder = source->Acquire(); ASSERT_NE(decoder, nullptr);
    const bool armed = harken::memguard::IsArmed(); harken::memguard::Install();
    harken::memguard::AllocationObservation observed{};
    bool ok = true;
    allocation_probe::count = 0; allocation_probe::enabled = true;
    {
        harken::memguard::AllocationObservationScope observation(observed);
        harken::memguard::AudioThreadScope audio;
        for (std::uint64_t start : {0u, 517u, 257u, 9001u, 0u}) {
            auto at = start;
            while (at < start + 1024) {
                harken::PCMView output;
                if (!decoder->Read(at, 64, 0, output) || !output.frames) { ok = false; break; }
                at += output.frames;
            }
        }
        decoder->Retire();
    }
    allocation_probe::enabled = false;
    if (!armed) harken::memguard::Uninstall();
    EXPECT_TRUE(ok); EXPECT_EQ(allocation_probe::count, 0u);
    EXPECT_EQ(observed.audio.allocations + observed.audio.reallocations, 0u);
#if defined(_DEBUG) && defined(_MSC_VER)
    EXPECT_TRUE(observed.available);
#endif
    codec.states.Collect(); EXPECT_EQ(codec.states.ActiveBytes(), 0u);
}

TEST(VorbisDecoder, RejectsSeekLoopAndDurationMetadataThatDisagreesWithPackets) {
    const auto fixture = harken::test::MakeVorbisFixture(2, true, 48713, 95019);
    harken::VorbisMedia media;
    ASSERT_TRUE(harken::ParseVorbisTestMedia(fixture.media.data(), fixture.media.size(), media));
    harken::VorbisSettingsCache cache; ASSERT_TRUE(cache.Initialize(kSetupBudget));
    harken::VorbisPrepareResult result;
    auto valid = cache.Prepare(media, kSetupBudget, result); ASSERT_NE(valid, nullptr);
    EXPECT_TRUE(valid->ValidateResident(media));
    auto bad = media; ++bad.seek[1].discardFrames;
    EXPECT_FALSE(valid->ValidateResident(bad));
    bad = media; ++bad.loopTrim;
    EXPECT_FALSE(valid->ValidateResident(bad));
    bad = media; ++bad.loopDiscard;
    EXPECT_FALSE(valid->ValidateResident(bad));
    bad = media; bad.frames -= 4096;
    EXPECT_FALSE(valid->ValidateResident(bad));
    EXPECT_EQ(cache.Prepare(media, kSetupBudget, result), valid);
}

}


TEST(VorbisDecoder, PackSeeksUseAudibleFramesAfterLeadingAndTrailingTrim) {
    harken::VorbisCodec codec(0);
    for (auto channels : {1u, 2u, 4u, 6u, 8u}) {
        SCOPED_TRACE(channels);
        const auto fixture = harken::test::MakeVorbisFixture(channels, false, 6503, 11997, 4096, true, 173);
        harken::VorbisPrepareResult status;
        auto resident = harken::VorbisResident::Prepare(codec, fixture.media, 8u << 20, status, true);
        ASSERT_TRUE(resident);
        const auto view = resident->View();
        ASSERT_EQ(fixture.reference.size(), view.frames * channels);
        auto* decoder = resident->Acquire();
        ASSERT_NE(decoder, nullptr);
        const unsigned surround6[] = {0, 2, 1, 5, 3, 4};
        const unsigned surround8[] = {0, 2, 1, 7, 5, 6, 3, 4};
        for (auto frame : std::array<std::uint64_t, 6>{0, 4095, 8243, 6503, view.frames - 17, 0}) {
            harken::PCMView block;
            ASSERT_TRUE(decoder->Read(frame, 17, 0, block));
            for (unsigned ch = 0; ch < channels; ++ch) {
                const auto referenceChannel = channels == 6 ? surround6[ch] : channels == 8 ? surround8[ch] : ch;
                for (unsigned i = 0; i < block.frames; ++i)
                    ASSERT_NEAR(static_cast<const float*>(block.channels[ch])[i], fixture.reference[(frame+i)*channels+referenceChannel], 2e-5f);
            }
        }
        decoder->Retire();
        codec.states.Collect();
        EXPECT_EQ(codec.states.ActiveBytes(), 0u);
    }
}
