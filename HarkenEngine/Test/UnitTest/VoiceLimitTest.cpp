#include "Common/VoiceLimitFixture.h"
#include "Common/MusicPackFixture.h"
#include "Engine.h"
#include "PackLogicStore.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <set>
#include <thread>

#if defined(HARKEN_TEST_VOICE_RELEASE_HOOK)
namespace harken::detail {
extern thread_local void (*beforeRenderClaimForTest)(VnVoiceHandle);
}
#endif

namespace {
using namespace harkentest::limits;
using Firing = VnActionFiringHandle;
using Event = VnVoiceLimitEventV1;

VnConfig Config(unsigned render = 16, unsigned workers = 0) {
    auto config = harkentest::MakeNullConfig(render, 256, 48000);
    config.renderWorkerCount = workers;
    config.prebufferMs = 1;
    return config;
}

VnConfig ManagedConfig(unsigned render = 1) {
    auto config = Config(render);
    config.maxParkedVoices = 4;
    config.maxStreams = 2;
    config.audibilityParkEnabled = 1;
    config.elapsedVoiceParkEnabled = 1;
    config.streamReturnWindowFrames = 8192;
    config.voiceStealPolicy = 1;
    return config;
}

VnConfig DynamicConfig(unsigned render = 1, unsigned logical = 4) {
    auto config = ManagedConfig(render);
    config.maxLogicalVoices = logical;
    config.maxParkedVoices = 0;
    config.maxStreams = 1;
    config.voiceStealPolicy = 0;
    return config;
}

struct Mix : harkentest::EngineSession {
    using EngineSession::EngineSession;

    Firing Post(unsigned index = 0, VnEmitterHandle emitter = 0) {
        VnPostActionDesc post{sizeof(post)};
        post.actionId = Action(index);
        post.emitter = emitter;
        Firing result{};
        EXPECT_EQ(VN_OK, Vn_PostAction(&post, &result));
        EXPECT_NE(0u, result);
        return result;
    }

    harkentest::Capture Pump(unsigned blocks = 8) {
        harkentest::Capture capture;
        for (unsigned i = 0; i < blocks; ++i) {
            EXPECT_EQ(VN_OK, Engine()->streams.SyncServe());
            harkentest::PumpAndCapture(Engine(), 1, capture);
            EXPECT_EQ(VN_OK, Vn_Update());
        }
        return capture;
    }

    std::vector<Event> Drain() {
        std::vector<Event> rows;
        std::array<Event, 16> batch{};
        std::uint32_t count{};
        std::uint64_t dropped{};
        do {
            EXPECT_EQ(VN_OK, Vn_DrainVoiceLimitEvents(batch.data(), batch.size(), &count, &dropped));
            EXPECT_EQ(0u, dropped);
            rows.insert(rows.end(), batch.begin(), batch.begin() + count);
        } while (count == batch.size());
        return rows;
    }

    VnActionFiringInfo Info(Firing firing) {
        VnActionFiringInfo info{sizeof(info)};
        EXPECT_EQ(VN_OK, Vn_QueryActionFiring(firing, &info));
        return info;
    }

    void Release(Firing firing, bool success = true) {
        const auto info = Info(firing);
        EXPECT_EQ(VN_ACTION_FIRING_TERMINAL_RETAINED, info.state);
        if (success) EXPECT_EQ(VN_ACTION_OUTCOME_SUCCEEDED, info.outcome);
        EXPECT_EQ(info.directStepCount, info.directStepTerminalCount);
        EXPECT_EQ(0u, info.livePlayableCount);
        EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
        EXPECT_NE(VN_OK, Vn_ReleaseActionFiring(firing));
    }

    void Stop(std::initializer_list<Firing> remaining) {
        EXPECT_EQ(VN_OK, Vn_StopAll(0));
        Pump(16);
        for (auto handle : remaining) Release(handle, false);
        EXPECT_EQ(0u, Engine()->voices.ActiveCount());
        EXPECT_EQ(0u, Engine()->ledger.ParkedCount());
        EXPECT_EQ(0u, Engine()->voices.StreamWaitCount());
        EXPECT_TRUE(Drain().empty());
    }
};

constexpr Node rejectOne{group, 1};
constexpr Node replaceOne{group, 1, 0, HK_PACK_VOICE_LIMIT_STOP_OLDEST};

TEST(VoiceLimit, RejectIsSuccessfulOnceAndLeavesEarlierSamplesIntact) {
    for (auto workers : {0u, 2u}) {
        Mix mix(Config(8, workers));
        ASSERT_EQ(VN_OK, mix.InitResult());
        ASSERT_EQ(VN_OK, Activate(0, {{0, {rejectOne}}}));
        const auto a = mix.Post();
        const auto baseline = mix.Pump().left.back();
        ASSERT_GT(baseline, 0.f);
        EXPECT_TRUE(mix.Drain().empty());
        const auto b = mix.Post();
        const auto audio = mix.Pump();
        const auto rows = mix.Drain();
        ASSERT_EQ(1u, rows.size());
        const auto& event = rows.front();
        EXPECT_EQ(Sound(), event.soundId);
        EXPECT_EQ(group, event.limitId);
        EXPECT_EQ(0u, event.emitter);
        EXPECT_EQ(1u, event.maxInstances);
        EXPECT_EQ(VN_VOICE_LIMIT_REJECT_NEW, event.behavior);
        EXPECT_EQ(VN_VOICE_LIMIT_SCOPE_GLOBAL, event.scope);
        EXPECT_EQ(2u, event.order);
        EXPECT_NE(0u, event.instance);
        EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(a).state);
        EXPECT_TRUE(std::all_of(audio.left.begin(), audio.left.end(), [&](float v) { return v == baseline; }));
        mix.Release(b);
        mix.Stop({a});
    }
}

TEST(VoiceLimit, ReplacementOverlapsOnsetAndReportsTheOriginalVictim) {
    Mix mix(Config());
    ASSERT_EQ(VN_OK, mix.InitResult());
    ASSERT_EQ(VN_OK, Activate(1, {{0, {replaceOne}}, {1, {replaceOne}, 0.125f}}));
    const auto a = mix.Post();
    const auto base = mix.Pump().left.back();
    ASSERT_GT(base, 0.f);
    const auto b = mix.Post(1);
    const auto audio = mix.Pump();
    const auto rows = mix.Drain();
    ASSERT_EQ(1u, rows.size());
    EXPECT_EQ(VN_VOICE_LIMIT_STOP_OLDEST, rows[0].behavior);
    EXPECT_EQ(Sound(), rows[0].soundId);
    EXPECT_EQ(1u, rows[0].order);
    EXPECT_EQ(group, rows[0].limitId);
    EXPECT_GT(*std::max_element(audio.left.begin(), audio.left.end()), 2.8f * base);
    EXPECT_NEAR(2.f * base, audio.left.back(), 1e-6f);
    mix.Release(a);
    mix.Stop({b});
}

void CheckPerEmitterOuterVetoCancelsSharedInnerSelection(VnConfig config) {
    Mix mix(config);
    ASSERT_EQ(VN_OK, mix.InitResult());
    const Chain chain{{group, 3, 0, 1}, {outer, 2, 1, 0}};
    ASSERT_EQ(VN_OK, Activate(0, {{0, chain}}));
    VnEmitterHandle emitter{};
    ASSERT_EQ(VN_OK, Vn_CreateEmitter(&emitter));
    const auto a = mix.Post();
    mix.Pump();
    const auto b = mix.Post(0, emitter);
    const auto c = mix.Post(0, emitter);
    const auto base = mix.Pump().left.back();
    ASSERT_GT(base, 0.f);
    const auto denied = mix.Post(0, emitter);
    const auto audio = mix.Pump();
    const auto rows = mix.Drain();
    ASSERT_EQ(1u, rows.size());
    EXPECT_EQ(outer, rows[0].limitId);
    EXPECT_EQ(emitter, rows[0].emitter);
    EXPECT_EQ(VN_VOICE_LIMIT_SCOPE_EMITTER, rows[0].scope);
    EXPECT_EQ(VN_VOICE_LIMIT_REJECT_NEW, rows[0].behavior);
    EXPECT_EQ(4u, rows[0].order);
    EXPECT_TRUE(std::all_of(audio.left.begin(), audio.left.end(), [&](float v) { return v == base; }));
    mix.Release(denied);
    mix.Stop({a, b, c});
    EXPECT_EQ(VN_OK, Vn_DestroyEmitter(emitter));
}

TEST(VoiceLimit, PerEmitterOuterVetoCancelsSharedInnerSelection) {
    CheckPerEmitterOuterVetoCancelsSharedInnerSelection(Config());
}

TEST(DynamicVoice, PerEmitterOuterVetoCancelsSharedInnerSelection) {
    CheckPerEmitterOuterVetoCancelsSharedInnerSelection(DynamicConfig(4, 8));
}

TEST(VoiceLimit, CapacityAndCrossPackConflictsFailBeforePublication) {
    Mix mix(Config(4));
    ASSERT_EQ(VN_OK, mix.InitResult());
    EXPECT_EQ(VN_NO_VOICE, Activate(5, {{0, {rejectOne}}}));
    EXPECT_EQ(VN_BAD_PACK, Activate(4, {{0, {rejectOne}}, {1, {replaceOne}}}));
    EXPECT_EQ(VN_BAD_PACK, Activate(4, {{1, {replaceOne}}, {0, {rejectOne}}}));
    EXPECT_EQ(VN_BAD_PACK, Activate(4, {{0, {{group, 1001}}}}));
    ASSERT_EQ(VN_OK, Activate(4, {{0, {rejectOne}}}));
    const auto a = mix.Post();
    mix.Pump();
    EXPECT_EQ(VN_BAD_PACK, Activate(4, {{0, {{group, 0}}}}, 2));
    const auto b = mix.Post();
    mix.Pump();
    const auto rows = mix.Drain();
    ASSERT_EQ(1u, rows.size());
    EXPECT_EQ(group, rows[0].limitId);
    mix.Release(b);
    mix.Stop({a});
}

TEST(VoiceLimit, DefaultPlatformAcceptsEveryPostAndRejectsOnlyTheLastFourOnsets) {
    Mix mix(Config(256));
    ASSERT_EQ(VN_OK, mix.InitResult());
    ASSERT_EQ(VN_OK, Activate(HK_PACK_VOICE_LIMIT_DEFAULT, {{0, {}, 1.f / 1024, false, 240000}}));
    std::vector<Firing> handles;
    for (unsigned i = 0; i < 260; ++i) {
        handles.push_back(mix.Post());
        if (i % 4 == 3) mix.Pump(2);
    }
    EXPECT_EQ(260u, std::set<Firing>(handles.begin(), handles.end()).size());
    const auto audio = mix.Pump();
    EXPECT_EQ(256u, mix.Engine()->voices.ActiveCount());
    EXPECT_NEAR(.25f, audio.left.back(), .00001f);
    const auto rows = mix.Drain();
    ASSERT_EQ(4u, rows.size());
    for (unsigned i = 0; i < rows.size(); ++i) {
        EXPECT_EQ(platform, rows[i].limitId);
        EXPECT_EQ(256u, rows[i].maxInstances);
        EXPECT_EQ(257u + i, rows[i].order);
        EXPECT_EQ(VN_VOICE_LIMIT_REJECT_NEW, rows[i].behavior);
        EXPECT_EQ(VN_VOICE_LIMIT_SCOPE_PLATFORM, rows[i].scope);
        mix.Release(handles[256 + i]);
    }
    EXPECT_EQ(0.f, mix.Pump(960).left.back());
    EXPECT_EQ(0u, mix.Engine()->voices.ActiveCount());
    for (unsigned i = 0; i < 256; ++i) mix.Release(handles[i]);
    EXPECT_TRUE(mix.Drain().empty());
}

TEST(VoiceLimit, RepeatedBurstDoesNotDeferRejectedSoundsOrReorderReplacements) {
    for (auto replace : {false, true}) {
        Mix mix(Config());
        ASSERT_EQ(VN_OK, mix.InitResult());
        const Chain chain{{group, 3, 0, static_cast<std::uint16_t>(replace)}};
        ASSERT_EQ(VN_OK, Activate(0, {{0, chain, .03125f, false, 14400}}));
        std::array<Firing, 5> handles{};
        for (auto& handle : handles) handle = mix.Post();
        const auto audio = mix.Pump();
        EXPECT_NEAR(3 * .03125f, audio.left.back(), .00001f);
        const auto rows = mix.Drain();
        ASSERT_EQ(2u, rows.size());
        for (unsigned i = 0; i < rows.size(); ++i) {
            EXPECT_EQ(group, rows[i].limitId);
            EXPECT_EQ(i + (replace ? 1u : 4u), rows[i].order);
            EXPECT_EQ(replace ? VN_VOICE_LIMIT_STOP_OLDEST : VN_VOICE_LIMIT_REJECT_NEW, rows[i].behavior);
        }
        for (unsigned i = 0; i < 5; ++i)
            EXPECT_EQ((replace ? i < 2 : i >= 3) ? VN_ACTION_FIRING_TERMINAL_RETAINED :
                VN_ACTION_FIRING_ACTIVE, mix.Info(handles[i]).state) << i;
        const auto drain = mix.Pump(190);
        EXPECT_TRUE(std::all_of(drain.left.begin() + 14400, drain.left.end(), [](float v) { return v == 0; }));
        for (auto handle : handles) mix.Release(handle);
        const auto last = mix.Post();
        EXPECT_GT(mix.Pump().left.back(), 0.f);
        mix.Stop({last});
    }
}

TEST(VoiceLimit, CrossPackPoolIsSharedInEitherLoadOrder) {
    for (auto reverse : {false, true}) {
        Mix mix(Config());
        ASSERT_EQ(VN_OK, mix.InitResult());
        const Chain chain{{group, 3}};
        std::vector<Clip> packs{{0, chain}, {1, chain, .125f}};
        if (reverse) std::reverse(packs.begin(), packs.end());
        Handles owners;
        const auto init = PackId("Init");
        ASSERT_EQ(VN_OK, ActivateFiles({{init, Init(Image(0))}, {packs[0].Id(), packs[0].Build()}}, 1, &owners));
        ASSERT_EQ(VN_OK, ActivateFiles({{init, {}}, {packs[0].Id(), {}},
            {packs[1].Id(), packs[1].Build()}}, 2, &owners));
        const auto a = mix.Post(), b = mix.Post();
        const auto c = mix.Post(1), d = mix.Post(1);
        EXPECT_NEAR(.25f, mix.Pump().left.back(), 1e-6f);
        const auto rows = mix.Drain();
        ASSERT_EQ(1u, rows.size());
        EXPECT_EQ(group, rows[0].limitId);
        EXPECT_EQ(Sound(1), rows[0].soundId);
        EXPECT_EQ(4u, rows[0].order);
        mix.Release(d);
        mix.Stop({a, b, c});
    }
}

TEST(VoiceLimit, StopReturnsQuotaAtFadeOnsetButTheTailDoesNotReturnItAgain) {
    Mix mix(Config());
    ASSERT_EQ(VN_OK, mix.InitResult());
    ASSERT_EQ(VN_OK, Activate(1, {{0, {rejectOne}}}));
    const auto a = mix.Post();
    const auto base = mix.Pump().left.back();
    ASSERT_EQ(VN_OK, Vn_StopActionFiring(a, 100));
    const auto b = mix.Post();
    const auto tail = mix.Pump();
    EXPECT_GT(tail.left.back(), base);
    EXPECT_TRUE(mix.Drain().empty());
    EXPECT_NEAR(base, mix.Pump(30).left.back(), 1e-6f);
    mix.Release(a, false);
    const auto c = mix.Post();
    EXPECT_NEAR(base, mix.Pump().left.back(), 1e-6f);
    const auto rows = mix.Drain();
    ASSERT_EQ(1u, rows.size());
    EXPECT_EQ(3u, rows[0].order);
    mix.Release(c);
    mix.Stop({b});
}

TEST(VoiceLimit, PreviouslyUnlimitedVoicesRejoinOnChangeWithoutAnImmediateCut) {
    for (bool replace : {false, true}) {
        Mix mix(Config());
        ASSERT_EQ(VN_OK, mix.InitResult());
        Handles owners;
        const auto init = PackId("Init");
        Clip rain{0, {}, .03125f, false, 4800, 0, 0};
        ASSERT_EQ(VN_OK, ActivateFiles({{init, Init(Image(0))}, {rain.Id(), rain.Build()}}, 1, &owners));
        std::array<Firing, 5> old{};
        for (auto& handle : old) {
            handle = mix.Post();
            mix.Pump(5);
        }
        EXPECT_NEAR(5 * rain.sample, mix.Pump().left.back(), 1e-6f);
        rain.revision = 2;
        rain.chain = {{group, 3, 0, static_cast<std::uint16_t>(replace)}};
        ASSERT_EQ(VN_OK, ActivateFiles({{init, {}}, {rain.Id(), rain.Build()}}, 2, &owners));
        const auto change = mix.Pump();
        EXPECT_TRUE(std::all_of(change.left.begin(), change.left.end(),
            [&](float v) { return v == 5 * rain.sample; }));
        EXPECT_TRUE(mix.Drain().empty());
        Firing fresh{};
        if (replace) {
            fresh = mix.Post();
            EXPECT_NEAR(3 * rain.sample, mix.Pump().left.back(), 1e-6f);
            const auto rows = mix.Drain();
            ASSERT_EQ(3u, rows.size());
            for (unsigned i = 0; i < 3; ++i) {
                EXPECT_EQ(i + 1, rows[i].order);
                EXPECT_EQ(VN_VOICE_LIMIT_STOP_OLDEST, rows[i].behavior);
                mix.Release(old[i]);
            }
        } else {
            for (unsigned i = 0; i < 3; ++i) {
                const auto blocked = mix.Post();
                EXPECT_NEAR((5 - i) * rain.sample, mix.Pump().left.back(), 1e-6f);
                const auto rows = mix.Drain();
                ASSERT_EQ(1u, rows.size());
                EXPECT_EQ(VN_VOICE_LIMIT_REJECT_NEW, rows[0].behavior);
                mix.Release(blocked);
                ASSERT_EQ(VN_OK, Vn_StopActionFiring(old[i], 0));
                mix.Pump();
                mix.Release(old[i], false);
            }
            fresh = mix.Post();
            EXPECT_NEAR(3 * rain.sample, mix.Pump().left.back(), 1e-6f);
        }
        mix.Stop({old[3], old[4], fresh});
    }
}


VnVoiceHandle OnlySource(Mix& mix) {
    VnVoiceHandle result{};
    mix.Engine()->ledger.ForEachResource([&](auto id, auto...) { EXPECT_EQ(0u, result); result = id; });
    EXPECT_NE(0u, result);
    return result;
}

TEST(DynamicVoice, AStaleSourceOwnerCannotStopAVirtualSoundOrItsReplacement) {
    for (bool streamed : {false, true}) {
        SCOPED_TRACE(streamed);
        Mix mix(DynamicConfig(1, 2));
        ASSERT_EQ(VN_OK, mix.InitResult());
        ASSERT_EQ(VN_OK, Activate(0, {{0, {}, .03125f, streamed}, {1, {}, .125f, streamed}}));
        const auto a = mix.Post();
        ASSERT_EQ(.03125f, mix.Pump(12).left.back());
        const auto render = OnlySource(mix);
        auto& engine = *mix.Engine();
        engine.params.SetAttenuationSlot(render, harken::kTargetVoiceVolume, -80.f);
        ASSERT_EQ(0.f, mix.Pump().left.back());
        const auto b = mix.Post(1);
        ASSERT_EQ(.125f, mix.Pump(12).left.back());
        ASSERT_TRUE(engine.voices.IsVirtual(render));
        const auto owner = engine.ledger.OwnerForRender(render);
        ASSERT_TRUE(owner.live);
        const auto leaf = owner.parent.internalToken;
        auto* source = engine.sourceTerminals.At(engine.playableInstances.SourceRetirementSlot(leaf));
        ASSERT_NE(nullptr, source);
        ASSERT_TRUE(source->occupied);
        ASSERT_EQ(leaf, source->leaf);
        ASSERT_EQ(render, source->render);
        const auto saved = source->resourceOwner;
        ++source->resourceOwner.invocationGeneration;
        const auto denied = Vn_StopActionFiring(a, 0);
        source->resourceOwner = saved;
        ASSERT_EQ(VN_BACKPRESSURE, denied);
        EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(a).state);
        EXPECT_EQ(.125f, mix.Pump().left.back());
        EXPECT_TRUE(engine.voices.IsVirtual(render));
        harken::SourceTerminalRecord* peer = nullptr;
        for (std::uint32_t cursor = 0;;) {
            const auto token = engine.sourceTerminals.NextOccupied(&cursor);
            if (!token.Valid()) break;
            auto* candidate = engine.sourceTerminals.At(token.slot);
            if (candidate != source) peer = candidate;
        }
        ASSERT_NE(nullptr, peer);
        ASSERT_NE(nullptr, engine.ResolveSourceResourceOwner(peer->resourceOwner));
        std::swap(source->resourceOwner, peer->resourceOwner);
        const auto crossed = Vn_StopActionFiring(a, 0);
        std::swap(source->resourceOwner, peer->resourceOwner);
        ASSERT_EQ(VN_BACKPRESSURE, crossed);
        EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(a).state);
        EXPECT_EQ(.125f, mix.Pump().left.back());
        EXPECT_TRUE(engine.voices.IsVirtual(render));
        ASSERT_EQ(VN_OK, Vn_StopActionFiring(a, 0));
        EXPECT_EQ(.125f, mix.Pump(16).left.back());
        mix.Release(a, false);
        EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(b).state);
        mix.Stop({b});
    }
}

TEST(DynamicVoice, StopAllRecyclesInterleavedDeferredAndAudibleRoots) {
    Mix mix(DynamicConfig(4, 32));
    ASSERT_EQ(VN_OK, mix.InitResult());
    Clip delayed{1, {}, .03125f};
    delayed.delayNs = 1000000000;
    ASSERT_EQ(VN_OK, Activate(0, {{0, {}, .0625f}, delayed}));
    auto& engine = *mix.Engine();
    std::vector<Firing> prior;
    for (unsigned pass = 0; pass < 3; ++pass) {
        SCOPED_TRACE(pass);
        std::vector<Firing> pending, active;
        for (unsigned i = 0; i < 24; ++i) {
            pending.push_back(mix.Post(1));
            if (i % 6 == 0) active.push_back(mix.Post());
        }
        ASSERT_EQ(.25f, mix.Pump(8).left.back());
        ASSERT_EQ(pending.size(), engine.actionDeferredRecords.LiveCount());
        for (auto firing : prior) EXPECT_EQ(VN_STALE_HANDLE, Vn_StopActionFiring(firing, 0));
        for (unsigned i = 1; i < pending.size(); i += 3) {
            ASSERT_EQ(VN_OK, Vn_StopActionFiring(pending[i], 0));
            mix.Release(pending[i], false);
            pending[i] = mix.Post(1);
        }
        ASSERT_EQ(pending.size(), engine.actionDeferredRecords.LiveCount());
        EXPECT_EQ(.25f, mix.Pump(2).left.back());
        ASSERT_EQ(VN_OK, Vn_StopAll(0));
        ASSERT_EQ(0u, engine.actionDeferredRecords.LiveCount());
        ASSERT_EQ(VN_OK, Vn_StopAll(0));
        mix.Pump(4); // What was audible fades out for a few milliseconds.
        const auto silence = mix.Pump(200);
        EXPECT_TRUE(std::all_of(silence.left.begin(), silence.left.end(), [](float v) { return v == 0.f; }));
        EXPECT_TRUE(std::all_of(silence.right.begin(), silence.right.end(), [](float v) { return v == 0.f; }));
        pending.insert(pending.end(), active.begin(), active.end());
        for (auto firing : pending) {
            const auto info = mix.Info(firing);
            EXPECT_EQ(VN_ACTION_TERMINAL_STOP_REQUESTED, info.terminalReason);
            EXPECT_EQ(VN_ACTION_OUTCOME_CANCELLED, info.outcome);
            mix.Release(firing, false);
        }
        prior = std::move(pending);
        EXPECT_EQ(0u, engine.sourceTerminals.OccupiedCount());
        EXPECT_EQ(0u, engine.voices.ActiveCount());
    }
}

TEST(DynamicVoice, AResidentSoundWithoutALimitTableStopsBesideAnUnrelatedStream) {
    Mix mix(DynamicConfig(1, 2));
    ASSERT_EQ(VN_OK, mix.InitResult());
    const Clip resident{0, {}, .03125f};
    const Clip stream{1, {}, .125f, true};
    const Bytes empty;
    ASSERT_EQ(VN_OK, ActivateFiles({{PackId("Init"), Init(empty)},
        {resident.Id(), resident.Build(&empty)}, {stream.Id(), stream.Build(&empty)}}));
    const auto a = mix.Post();
    ASSERT_EQ(.03125f, mix.Pump(12).left.back());
    const auto render = OnlySource(mix);
    auto& engine = *mix.Engine();
    engine.params.SetAttenuationSlot(render, harken::kTargetVoiceVolume, -80.f);
    ASSERT_EQ(0.f, mix.Pump().left.back());
    const auto b = mix.Post(1);
    ASSERT_EQ(.125f, mix.Pump(12).left.back());
    ASSERT_TRUE(engine.voices.IsVirtual(render));
    const auto owner = engine.ledger.OwnerForRender(render);
    ASSERT_TRUE(owner.live);
    ASSERT_EQ(UINT32_MAX, engine.playableInstances.SourceRetirementSlot(owner.parent.internalToken));
    ASSERT_EQ(1u, engine.sourceTerminals.OccupiedCount());
    const auto token = [&] {
        std::uint32_t cursor = 0;
        return engine.sourceTerminals.NextOccupied(&cursor);
    }();
    ASSERT_TRUE(token.Valid());
    auto* peer = engine.sourceTerminals.At(token.slot);
    ASSERT_NE(nullptr, peer);
    harken::ActionFiringStepResult step{};
    ASSERT_TRUE(engine.actionFirings.CaptureStep(a, 0, &step));
    ASSERT_NE(UINT32_MAX, step.producedServiceSlot);
    const auto peerHandle = peer->render;
    const auto peerSlot = peer->resourceOwner.serviceSlot;
    for (bool collideRender : {true, false}) {
        SCOPED_TRACE(collideRender);
        if (collideRender) peer->render = render;
        else peer->resourceOwner.serviceSlot = step.producedServiceSlot;
        const auto result = Vn_StopActionFiring(a, 0);
        peer->render = peerHandle;
        peer->resourceOwner.serviceSlot = peerSlot;
        ASSERT_EQ(VN_BACKPRESSURE, result);
        EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(a).state);
        EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(b).state);
    }
    ASSERT_EQ(VN_OK, Vn_StopActionFiring(a, 0));
    const auto beside = mix.Pump(16);
    EXPECT_TRUE(std::all_of(beside.left.begin(), beside.left.end(), [](float v) { return v == .125f; }));
    EXPECT_TRUE(std::all_of(beside.right.begin(), beside.right.end(), [](float v) { return v == .125f; }));
    mix.Release(a, false);
    EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(b).state);
    mix.Stop({b});
}

TEST(DynamicVoice, QuietOwnerReturnsTheSeatButRetainsOnlyAuthoredMembership) {
    for (bool streamed : {false, true}) for (unsigned rule : {0u, 1u, 2u, 3u}) {
        SCOPED_TRACE(::testing::Message() << streamed << "/" << rule);
        Mix mix(DynamicConfig(1, 2));
        ASSERT_EQ(VN_OK, mix.InitResult());
        const auto chain = rule == 1 ? Chain{rejectOne} : rule == 3 ? Chain{replaceOne} : Chain{};
        ASSERT_EQ(VN_OK, Activate(rule == 2 ? 1 : 0, {{0, chain, .03125f, streamed}, {1, chain, .125f, streamed}}));
        const auto a = mix.Post();
        auto* engine = mix.Engine();
        ASSERT_EQ(.03125f, mix.Pump(12).left.back());
        const auto source = OnlySource(mix);
        ASSERT_EQ(harken::VoicePool::DynamicState::Live, engine->voices.DynamicStatus(source));
        engine->params.SetAttenuationSlot(source, harken::kTargetVoiceVolume, -80.f);
        ASSERT_EQ(0.f, mix.Pump(8).left.back());
        EXPECT_TRUE(engine->voices.IsVirtual(source));
        EXPECT_TRUE(engine->voices.HasFreeRender());
        EXPECT_EQ(1u, engine->streams.FreeSlotCount());
        EXPECT_EQ(0u, engine->streams.ReservedReturnCount());
        const auto b = mix.Post(1);
        const auto output = mix.Pump(12);
        const auto events = mix.Drain();
        if (rule == 3) {
            ASSERT_EQ(1u, events.size());
            EXPECT_EQ(VN_VOICE_LIMIT_STOP_OLDEST, events[0].behavior);
            EXPECT_EQ(.125f, output.left.back());
            mix.Release(a);
            mix.Stop({b});
            continue;
        }
        if (rule) {
            ASSERT_EQ(1u, events.size());
            EXPECT_EQ(VN_VOICE_LIMIT_REJECT_NEW, events[0].behavior);
            EXPECT_EQ(0.f, output.left.back());
            mix.Release(b);
        } else {
            EXPECT_TRUE(events.empty());
            ASSERT_EQ(.125f, output.left.back());
            ASSERT_EQ(VN_OK, Vn_StopActionFiring(b, 0));
            mix.Pump();
            mix.Release(b, false);
        }
        engine->params.ClearAttenuationSlot(source, harken::kTargetVoiceVolume);
        EXPECT_EQ(.03125f, mix.Pump(12).left.back());
        mix.Stop({a});
        EXPECT_EQ(1u, engine->streams.FreeSlotCount());
    }
}

TEST(DynamicVoice, FirstUpdateCanReassignAQueuedSeatBeforeTheFirstSample) {
    for (bool renderDuringPublish : {false, true}) {
        SCOPED_TRACE(renderDuringPublish);
        Mix mix(DynamicConfig(1, 2));
        ASSERT_EQ(VN_OK, mix.InitResult());
        ASSERT_EQ(VN_OK, Activate(0, {{0, {}, .03125f}, {1, {}, .125f}}));
        harkentest::Capture early;
        auto* engine = mix.Engine();
        if (renderDuringPublish) {
            engine->voiceCommandBatchPublishHookContextForTest = &early;
            engine->voiceCommandBatchPublishHookForTest = [](harken::Engine& e, void* ctx) {
                harkentest::PumpAndCapture(&e, 1, *static_cast<harkentest::Capture*>(ctx));
            };
        }
        const auto quiet = mix.Post();
        engine->voiceCommandBatchPublishHookForTest = nullptr;
        engine->voiceCommandBatchPublishHookContextForTest = nullptr;
        if (renderDuringPublish) EXPECT_EQ(std::vector<float>(256, 0.f), early.left);
        const auto first = OnlySource(mix);
        engine->params.SetAttenuationSlot(first, harken::kTargetVoiceVolume, -12.f);
        const auto loud = mix.Post(1);
        ASSERT_EQ(VN_OK, Vn_Update());
        const auto block = mix.Pump(1);
        ASSERT_EQ(256u, block.left.size());
        EXPECT_EQ(std::vector<float>(256, .125f), block.left);
        EXPECT_EQ(block.left, block.right);
        EXPECT_TRUE(engine->voices.IsVirtual(first));
        EXPECT_EQ(1u, engine->voices.ActiveCount());
        ASSERT_EQ(VN_OK, Vn_StopActionFiring(loud, 0));
        engine->params.ClearAttenuationSlot(first, harken::kTargetVoiceVolume);
        EXPECT_FLOAT_EQ(.03125f, mix.Pump(8).left.back());
        mix.Stop({quiet, loud});
    }
}

TEST(DynamicVoice, HysteresisAndStableRankPreserveCurrentOwnerUntilRealOvertake) {
    Mix mix(DynamicConfig());
    ASSERT_EQ(VN_OK, mix.InitResult());
    ASSERT_EQ(VN_OK, Activate(3, {{0, {}, .03125f}, {1, {}, .125f}}));
    auto* engine = mix.Engine();
    const auto a = mix.Post();
    ASSERT_EQ(.03125f, mix.Pump().left.back());
    const auto source = OnlySource(mix);
    const auto b = mix.Post(1);
    EXPECT_EQ(.03125f, mix.Pump().left.back());
    const auto change = [&](float db) {
        engine->params.SetAttenuationSlot(source, harken::kTargetVoiceVolume, db);
        return mix.Pump(10).left.back();
    };
    EXPECT_LT(change(-2.f), .03125f);
    EXPECT_FALSE(engine->voices.IsVirtual(source));
    EXPECT_EQ(.125f, change(-4.f));
    EXPECT_TRUE(engine->voices.IsVirtual(source));
    EXPECT_EQ(.125f, change(0.f));
    EXPECT_TRUE(mix.Drain().empty());
    ASSERT_EQ(VN_OK, Vn_StopActionFiring(b, 0));
    EXPECT_EQ(.03125f, mix.Pump().left.back());
    mix.Release(b, false);
    EXPECT_EQ(0.f, change(-61.f));
    EXPECT_EQ(0.f, change(-55.f));
    EXPECT_GT(change(-53.f), 0.f);
    mix.Stop({a});
}

TEST(DynamicVoice, AFullStreamPoolDoesNotBlockPcmOrExpireAnUnselectedLoop) {
    auto config = DynamicConfig(2, 4);
    config.streamReturnWindowFrames = 2048;
    Mix mix(config);
    ASSERT_EQ(VN_OK, mix.InitResult());
    ASSERT_EQ(VN_OK, Activate(0, {{0, {}, .03125f, true}, {1, {}, .125f, true}, {2, {}, .25f}}));
    auto& engine = *mix.Engine();
    const auto a = mix.Post();
    ASSERT_EQ(.03125f, mix.Pump(12).left.back());
    const auto first = OnlySource(mix);
    engine.params.SetAttenuationSlot(first, harken::kTargetVoiceVolume, -12.f);
    const auto low = mix.Pump(10).left.back();
    const auto b = mix.Post(1);
    const auto c = mix.Post(2);
    EXPECT_NEAR(low + .25f, mix.Pump(20).left.back(), .000001f);
    EXPECT_EQ(0u, engine.streams.FreeSlotCount());
    EXPECT_EQ(2u, engine.voices.ActiveCount());
    EXPECT_EQ(0u, engine.voices.ReturnTimeouts());
    EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(b).state);
    engine.params.SetAttenuationSlot(first, harken::kTargetVoiceVolume, -80.f);
    EXPECT_EQ(.375f, mix.Pump(12).left.back());
    EXPECT_EQ(0u, engine.voices.ReturnTimeouts());
    EXPECT_TRUE(mix.Drain().empty());
    mix.Stop({a, b, c});
    EXPECT_EQ(1u, engine.streams.FreeSlotCount());
}

TEST(DynamicVoice, AColdBirthJoinsTheHardLimitAtItsOwnFirstAudibleBlock) {
    Mix mix(DynamicConfig(2, 4));
    ASSERT_EQ(VN_OK, mix.InitResult());
    ASSERT_EQ(VN_OK, Activate(0, {{0, {rejectOne}, .03125f}, {1, {rejectOne}, .125f}}));
    const auto a = mix.Post();
    ASSERT_EQ(VN_OK, Vn_Update());
    const auto source = OnlySource(mix);
    auto& engine = *mix.Engine();
    engine.params.SetAttenuationSlot(source, harken::kTargetVoiceVolume, -80.f);
    ASSERT_EQ(VN_OK, Vn_Update());
    ASSERT_EQ(0.f, mix.Pump().left.back());
    const auto b = mix.Post(1);
    EXPECT_EQ(.125f, mix.Pump().left.back());
    EXPECT_TRUE(mix.Drain().empty());
    engine.params.ClearAttenuationSlot(source, harken::kTargetVoiceVolume);
    EXPECT_EQ(.125f, mix.Pump().left.back());
    const auto rows = mix.Drain();
    ASSERT_EQ(1u, rows.size());
    EXPECT_EQ(source, rows[0].instance);
    EXPECT_EQ(2u, rows[0].order);
    mix.Release(a);
    mix.Stop({b});
}

TEST(DynamicVoice, ReturningToAnOccupiedSeatDoesNotChargeItTwiceAgainstASimultaneousBirth) {
    Mix mix(DynamicConfig(2, 4));
    ASSERT_EQ(VN_OK, mix.InitResult());
    ASSERT_EQ(VN_OK, Activate(0, {{0, {}, .03125f}, {1, {}, .125f}, {2, {}, .25f}}));
    auto& engine = *mix.Engine();
    const auto a = mix.Post();
    ASSERT_EQ(.03125f, mix.Pump(12).left.back());
    const auto first = OnlySource(mix);
    engine.params.SetAttenuationSlot(first, harken::kTargetVoiceVolume, -80.f);
    ASSERT_EQ(0.f, mix.Pump().left.back());
    const auto b = mix.Post(1);
    ASSERT_EQ(.125f, mix.Pump().left.back());
    VnVoiceHandle second{};
    engine.ledger.ForEachResource([&](auto source, auto...) { if (source != first) second = source; });
    ASSERT_NE(0u, second);
    engine.params.SetAttenuationSlot(second, harken::kTargetVoiceVolume, -18.f);
    mix.Pump(8);
    // C takes the free seat. The already-admitted A overtakes B at the same cut.
    engine.params.SetAttenuationSlot(first, harken::kTargetVoiceVolume, -6.f);
    const auto c = mix.Post(2);
    const auto mixed = mix.Pump(16);
    EXPECT_GT(mixed.left.back(), .25f);
    EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(c).state);
    EXPECT_EQ(2u, engine.voices.ActiveCount());
    EXPECT_TRUE(engine.voices.IsVirtual(second));
    EXPECT_FALSE(engine.voices.IsVirtual(first));
    EXPECT_TRUE(mix.Drain().empty());
    mix.Stop({a, b, c});
}

TEST(DynamicVoice, AStarvedGrantBatchRetriesItsHardVetoAndItsIndependentWinnerTogether) {
    for (bool stop : {false, true}) {
        SCOPED_TRACE(stop);
        Mix mix(DynamicConfig(3, 4));
        ASSERT_EQ(VN_OK, mix.InitResult());
        auto& engine = *mix.Engine();
        ASSERT_EQ(VN_OK, Activate(0, {{0, {rejectOne}}, {1, {rejectOne}, .125f}, {2, {}, .25f}}));
        const auto a = mix.Post();
        ASSERT_EQ(.0625f, mix.Pump(12).left.back());
        const auto first = OnlySource(mix);
        auto& arena = engine.mixer.ArenaForTests();
        const auto bytes = arena.HighWaterBytes();
        const auto b = mix.Post(1);
        const auto c = mix.Post(2);
        ASSERT_EQ(VN_OK, Vn_Update());
        std::vector<VnVoiceHandle> quiet;
        engine.ledger.ForEachResource([&](auto id, auto...) { if (id != first) quiet.push_back(id); });
        ASSERT_EQ(2u, quiet.size());
        for (auto id : quiet) engine.params.SetAttenuationSlot(id, harken::kTargetVoiceVolume, -80.f);
        ASSERT_EQ(VN_OK, Vn_Update());
        ASSERT_EQ(.0625f, mix.Pump().left.back());
        for (auto id : quiet) engine.params.ClearAttenuationSlot(id, harken::kTargetVoiceVolume);
        ASSERT_EQ(VN_OK, Vn_Update());
        arena.SetCapacityForTests(bytes);
        harkentest::Capture failed;
        harkentest::PumpAndCapture(&engine, 1, failed);
        arena.RestoreCapacityForTests();
        EXPECT_TRUE(mix.Drain().empty());
        if (stop) ASSERT_EQ(VN_OK, Vn_StopActionFiring(a, 0));
        const auto after = mix.Pump(12);
        const auto rows = mix.Drain();
        if (stop) {
            EXPECT_TRUE(rows.empty());
            EXPECT_EQ(.375f, after.left.back());
            mix.Release(a, false);
            mix.Stop({b, c});
        } else {
            ASSERT_EQ(1u, rows.size());
            EXPECT_EQ(Sound(1), rows[0].soundId);
            EXPECT_EQ(VN_VOICE_LIMIT_REJECT_NEW, rows[0].behavior);
            EXPECT_EQ(.3125f, after.left.back());
            mix.Release(b);
            mix.Stop({a, c});
        }
    }
}

TEST(DynamicVoice, AReturningMemberCannotShortenTheOriginalStopOldestFade) {
    for (auto frames : {64u, 256u}) {
        SCOPED_TRACE(frames);
        std::vector<float> reference;
        for (bool compete : {false, true}) {
            auto config = DynamicConfig(2, 4);
            config.blockFrames = frames;
            Mix mix(config);
            ASSERT_EQ(VN_OK, mix.InitResult());
            auto& engine = *mix.Engine();
            // At 256 frames the replacement starts 192 samples into the block.
            ASSERT_EQ(VN_OK, Activate(0, {{0, {replaceOne}, .0625f},
                {1, {replaceOne}, .125f, false, 48000, frames == 256 ? 4000000u : 0u}, {2, {}, .25f}}));
            const auto a = mix.Post();
            ASSERT_EQ(.0625f, mix.Pump(12).left.back());
            const auto first = OnlySource(mix);
            const auto c = mix.Post(2);
            ASSERT_EQ(.3125f, mix.Pump(12).left.back());
            VnVoiceHandle returning{};
            engine.ledger.ForEachResource([&](auto id, auto...) { if (id != first) returning = id; });
            ASSERT_NE(0u, returning);
            engine.params.SetAttenuationSlot(returning, harken::kTargetVoiceVolume, -80.f);
            engine.params.SetAttenuationSlot(first, harken::kTargetVoiceVolume, -12.f);
            const auto low = mix.Pump(32).left.back();
            ASSERT_GT(low, 0.f);
            const auto b = mix.Post(1);
            std::vector<Event> events;
            for (unsigned i = 0; i < 12 && events.empty(); ++i) {
                mix.Pump(1);
                events = mix.Drain();
            }
            ASSERT_EQ(1u, events.size());
            ASSERT_EQ(VN_VOICE_LIMIT_STOP_OLDEST, events[0].behavior);
            EXPECT_EQ(first, events[0].instance);
            const auto* voice = engine.voices.Resolve(first);
            ASSERT_NE(nullptr, voice);
            ASSERT_TRUE(voice->fading);
            const auto progress = voice->fadeDoneFrames;
            ASSERT_EQ(64u, progress);
            if (compete) engine.params.ClearAttenuationSlot(returning, harken::kTargetVoiceVolume);
            ASSERT_EQ(VN_OK, Vn_Update());
            const auto tail = mix.Pump(12);
            if (!compete) {
                reference = tail.left;
                EXPECT_EQ(.125f, tail.left.back());
            } else {
                for (unsigned i = 0; i < 240 - progress; ++i)
                    ASSERT_EQ(reference[i], tail.left[i]) << i;
                EXPECT_EQ(.375f, tail.left.back());
            }
            mix.Release(a);
            mix.Stop({b, c});
        }
    }
}

VnVoiceHandle StartQuiet(Mix& mix, unsigned clip, Firing& firing, VnEmitterHandle emitter = 0) {
    auto& engine = *mix.Engine();
    std::set<VnVoiceHandle> prior;
    engine.ledger.ForEachResource([&](auto id, auto...) { prior.insert(id); });
    firing = mix.Post(clip, emitter);
    EXPECT_EQ(VN_OK, Vn_Update());
    VnVoiceHandle source{};
    engine.ledger.ForEachResource([&](auto id, auto...) {
        if (!prior.contains(id)) {
            EXPECT_EQ(0u, source);
            source = id;
        }
    });
    EXPECT_NE(0u, source);
    engine.params.SetAttenuationSlot(source, harken::kTargetVoiceVolume, -80.f);
    EXPECT_EQ(VN_OK, Vn_Update());
    mix.Pump(8);
    EXPECT_TRUE(engine.voices.IsVirtual(source));
    return source;
}

TEST(DynamicVoice, FirstStreamHandoffUsesTheProvedPrebufferAfterSkippingElapsedFrames) {
    auto config = DynamicConfig(1, 3);
    config.streamRingFrames = 4096;
    config.prebufferMs = 100;
    Mix mix(config);
    ASSERT_EQ(VN_OK, mix.InitResult());
    auto& engine = *mix.Engine();
    constexpr unsigned duration = 16384;
    ASSERT_EQ(VN_OK, Activate(0, {{0, {}}, {1, {}, .25f, true, duration}}));
    const auto a = mix.Post();
    ASSERT_EQ(.0625f, mix.Pump(12).left.back());
    const auto first = OnlySource(mix);
    engine.params.SetAttenuationSlot(first, harken::kTargetVoiceVolume, -18.f);
    Firing b{};
    const auto winner = StartQuiet(mix, 1, b);
    auto* voice = engine.voices.Resolve(winner);
    ASSERT_NE(nullptr, voice);
    ASSERT_FALSE(voice->streamGateOpen);
    ASSERT_EQ(4096u, voice->prebufferTargetFrames);
    engine.streams.SetThrottled(true);
    engine.params.ClearAttenuationSlot(winner, harken::kTargetVoiceVolume);
    ASSERT_EQ(VN_OK, Vn_Update());
    ASSERT_EQ(harken::VoicePool::DynamicState::Queued, engine.voices.DynamicStatus(winner));
    harkentest::Capture wait;
    harkentest::PumpAndCapture(&engine, 1, wait);
    ASSERT_FALSE(engine.voices.IsVirtual(first));
    EXPECT_GT(wait.left.back(), 0.f);
    ASSERT_EQ(0u, engine.streams.RingOf(0)->ReadAvailable());
    const auto position = voice->resampler.readIndex - harken::kResampleHistoryPad;
    ASSERT_GT(position, 256u);
    engine.streams.SetThrottled(false);
    ASSERT_EQ(VN_OK, engine.streams.SyncServe());
    auto* ring = engine.streams.RingOf(0);
    ASSERT_EQ(4096u, ring->ReadAvailable());
    engine.streams.SetThrottled(true);
    ASSERT_EQ(VN_OK, Vn_Update());
    harkentest::Capture resumed;
    harkentest::PumpAndCapture(&engine, 1, resumed);
    engine.streams.SetThrottled(false);
    ASSERT_TRUE(engine.voices.HasRender(winner));
    EXPECT_TRUE(voice->streamGateOpen);
    EXPECT_EQ(position + 256, voice->resampler.readIndex - harken::kResampleHistoryPad);
    EXPECT_EQ(.25f, resumed.left.back());
    const auto rest = mix.Pump(72);
    const auto remaining = duration - position - 256;
    ASSERT_LT(remaining, rest.left.size());
    EXPECT_EQ(.25f, rest.left[remaining - 1]);
    EXPECT_NE(.25f, rest.left[remaining]);
    EXPECT_EQ(0u, engine.voices.ReturnTimeouts());
    mix.Release(b);
    mix.Stop({a});
    EXPECT_EQ(1u, engine.streams.FreeSlotCount());
}

TEST(DynamicVoice, ARejectedArrivalCannotConsumeTheOnlySeatForAReplacementFade) {
    for (bool outerVeto : {false, true}) for (bool retry : {false, true}) {
        std::vector<float> reference;
        for (bool deny : {false, true}) {
            SCOPED_TRACE(::testing::Message() << outerVeto << "/" << retry << "/" << deny);
            Mix mix(DynamicConfig(2, 4));
            ASSERT_EQ(VN_OK, mix.InitResult());
            auto& engine = *mix.Engine();
            const Node parent{outer, 1};
            const Chain chain = outerVeto ? Chain{replaceOne, parent} : Chain{replaceOne};
            ASSERT_EQ(VN_OK, Activate(outerVeto ? 0 : 1, {{0, chain},
                {1, outerVeto ? Chain{parent} : Chain{}, .25f}, {2, chain, .125f}}));
            const auto a = mix.Post();
            ASSERT_EQ(.0625f, mix.Pump(12).left.back());
            const auto first = OnlySource(mix);
            engine.params.SetAttenuationSlot(first, harken::kTargetVoiceVolume, -18.f);
            Firing x{}, b{};
            const auto other = deny ? StartQuiet(mix, 1, x) : 0;
            const auto winner = StartQuiet(mix, 2, b);
            if (deny) engine.params.ClearAttenuationSlot(other, harken::kTargetVoiceVolume);
            engine.params.SetAttenuationSlot(winner, harken::kTargetVoiceVolume, -6.f);
            ASSERT_EQ(VN_OK, Vn_Update());
            if (retry) {
                auto& arena = engine.mixer.ArenaForTests();
                arena.SetCapacityForTests(arena.HighWaterBytes());
                harkentest::Capture failed;
                harkentest::PumpAndCapture(&engine, 1, failed);
                arena.RestoreCapacityForTests();
                ASSERT_TRUE(mix.Drain().empty());
                EXPECT_TRUE(engine.voices.IsAlive(first));
                if (deny) EXPECT_EQ(harken::VoicePool::DynamicState::Queued, engine.voices.DynamicStatus(other));
                EXPECT_EQ(harken::VoicePool::DynamicState::Queued, engine.voices.DynamicStatus(winner));
            }
            const auto cut = engine.mixer.BlocksRendered();
            const auto out = mix.Pump();
            const auto events = mix.Drain();
            ASSERT_EQ(deny ? 2u : 1u, events.size());
            ASSERT_EQ(first, events.back().instance);
            EXPECT_EQ(VN_VOICE_LIMIT_STOP_OLDEST, events.back().behavior);
            EXPECT_EQ(cut, events.back().blockIndex);
            EXPECT_EQ(0u, events.back().offsetFrames);
            EXPECT_TRUE(engine.voices.HasRender(winner));
            if (deny) {
                EXPECT_EQ(other, events.front().instance);
                EXPECT_EQ(VN_VOICE_LIMIT_REJECT_NEW, events.front().behavior);
                EXPECT_EQ(reference, out.left);
                mix.Release(x);
            } else {
                reference = out.left;
                EXPECT_GT(reference[0], .007f);
                EXPECT_GT(reference.back(), .06f);
            }
            mix.Release(a);
            mix.Stop({b});
        }
    }
}

TEST(DynamicVoice, AFailedReplacementRestoresTemporarilyIneligibleHandoffOwners) {
    std::vector<float> reference;
    for (bool compete : {false, true}) {
        SCOPED_TRACE(compete);
        Mix mix(DynamicConfig(3, 6));
        ASSERT_EQ(VN_OK, mix.InitResult());
        auto& engine = *mix.Engine();
        const Node perEmitter{outer, 1, HK_PACK_VOICE_LIMIT_PER_EMITTER, HK_PACK_VOICE_LIMIT_STOP_OLDEST};
        ASSERT_EQ(VN_OK, Activate(3, {{0, {replaceOne, perEmitter}}, {1, {perEmitter}, .125f}, {2, {}, .25f}}));
        VnEmitterHandle e1{}, e2{};
        ASSERT_EQ(VN_OK, Vn_CreateEmitter(&e1));
        ASSERT_EQ(VN_OK, Vn_CreateEmitter(&e2));
        Firing a{}, y{}, d{}, x{}, b{}, c{};
        const auto level = [&](VnVoiceHandle id, float db) {
            engine.params.SetAttenuationSlot(id, harken::kTargetVoiceVolume, db);
        };
        const auto shared = StartQuiet(mix, 0, a);
        level(shared, -30.f);
        mix.Pump();
        const auto left = StartQuiet(mix, 1, y, e1);
        level(left, -36.f);
        mix.Pump();
        const auto right = StartQuiet(mix, 1, d, e2);
        level(right, -24.f);
        mix.Pump();
        ASSERT_EQ(3u, engine.voices.ActiveCount());
        const auto denied = StartQuiet(mix, 2, x);
        const auto failed = compete ? StartQuiet(mix, 0, b, e1) : 0;
        const auto winner = StartQuiet(mix, 0, c, e2);
        ASSERT_TRUE(mix.Drain().empty());
        level(denied, 0.f);
        if (compete) level(failed, -6.f);
        level(winner, -12.f);
        ASSERT_EQ(VN_OK, Vn_Update());
        const auto cut = engine.mixer.BlocksRendered();
        const auto onset = mix.Pump(1);
        const auto rows = mix.Drain();
        ASSERT_EQ(3u, rows.size());
        EXPECT_EQ(denied, rows.front().instance);
        EXPECT_EQ(VN_VOICE_LIMIT_REJECT_NEW, rows[0].behavior);
        EXPECT_EQ(shared, rows[1].instance);
        EXPECT_EQ(right, rows[2].instance);
        for (unsigned i : {1u, 2u}) {
            EXPECT_EQ(VN_VOICE_LIMIT_STOP_OLDEST, rows[i].behavior);
            EXPECT_EQ(cut, rows[i].blockIndex);
            EXPECT_EQ(0u, rows[i].offsetFrames);
        }
        EXPECT_TRUE(engine.voices.IsVirtual(left));
        EXPECT_TRUE(engine.voices.HasRender(winner));
        if (compete) EXPECT_EQ(reference, onset.left);
        else reference = onset.left;
        mix.Pump(12);
        mix.Release(a);
        mix.Release(d);
        mix.Release(x);
        if (compete) {
            EXPECT_EQ(VN_ACTION_TERMINAL_CAPACITY, mix.Info(b).terminalReason);
            mix.Release(b, false);
        }
        mix.Stop({y, c});
        EXPECT_EQ(VN_OK, Vn_DestroyEmitter(e1));
        EXPECT_EQ(VN_OK, Vn_DestroyEmitter(e2));
    }
}

TEST(DynamicVoice, AReplacementCannotBorrowTheOnlySeatFromItsOwnFade) {
    Mix mix(DynamicConfig());
    ASSERT_EQ(VN_OK, mix.InitResult());
    auto& engine = *mix.Engine();
    ASSERT_EQ(VN_OK, Activate(1, {{0, {replaceOne}}, {1, {replaceOne}, .125f}}));
    const auto a = mix.Post();
    mix.Pump(12);
    const auto first = OnlySource(mix);
    engine.params.SetAttenuationSlot(first, harken::kTargetVoiceVolume, -18.f);
    const auto baseline = mix.Pump(12).left.back();
    const auto b = mix.Post(1);
    const auto out = mix.Pump(16);
    EXPECT_TRUE(std::all_of(out.left.begin(), out.left.end(), [=](float v) { return v == baseline; }));
    EXPECT_TRUE(engine.voices.HasRender(first));
    EXPECT_EQ(VN_ACTION_TERMINAL_CAPACITY, mix.Info(b).terminalReason);
    EXPECT_TRUE(mix.Drain().empty());
    mix.Release(b, false);
    mix.Stop({a});
}

TEST(DynamicVoice, APreparedReturnCannotTimeOutWhileItsSeatStillOwesAFade) {
    for (bool service : {false, true}) {
        SCOPED_TRACE(service);
        auto config = DynamicConfig(2, 4);
        config.blockFrames = 64;
        config.streamReturnWindowFrames = 128;
        Mix mix(config);
        ASSERT_EQ(VN_OK, mix.InitResult());
        auto& engine = *mix.Engine();
        ASSERT_EQ(VN_OK, Activate(0, {{0, {replaceOne}}, {1, {replaceOne}, .125f},
            {2, {}, .25f, true}}));
        const auto a = mix.Post();
        ASSERT_EQ(.0625f, mix.Pump(12).left.back());
        const auto first = OnlySource(mix);
        const auto c = mix.Post(2);
        ASSERT_EQ(.3125f, mix.Pump(16).left.back());
        auto* ring = engine.streams.RingOf(0);
        const auto originalGeneration = ring->generation.load();
        VnVoiceHandle returning{};
        engine.ledger.ForEachResource([&](auto id, auto...) { if (id != first) returning = id; });
        ASSERT_NE(0u, returning);
        engine.params.SetAttenuationSlot(returning, harken::kTargetVoiceVolume, -80.f);
        engine.params.SetAttenuationSlot(first, harken::kTargetVoiceVolume, -18.f);
        mix.Pump(20);
        ASSERT_TRUE(engine.voices.IsVirtual(returning));
        ASSERT_EQ(1u, engine.streams.FreeSlotCount());
        Firing b{};
        const auto winner = StartQuiet(mix, 1, b);
        engine.params.ClearAttenuationSlot(winner, harken::kTargetVoiceVolume);
        engine.params.SetAttenuationSlot(returning, harken::kTargetVoiceVolume, -6.f);
        ASSERT_EQ(VN_OK, Vn_Update());
        ASSERT_EQ(VN_OK, engine.streams.SyncServe());
        ASSERT_EQ(0u, engine.streams.FreeSlotCount());
        ASSERT_EQ(harken::VoicePool::DynamicState::Queued, engine.voices.DynamicStatus(returning));
        EXPECT_NE(originalGeneration, ring->generation.load());
        ASSERT_GE(ring->ReadAvailable(), 64u + 2u * harken::kResampleHistoryPad);
        const auto before = engine.voices.Resolve(returning)->resampler.readIndex;
        harkentest::Capture overlap;
        for (unsigned i = 0; i < 4; ++i) {
            harkentest::PumpAndCapture(&engine, 1, overlap);
            if (service) ASSERT_EQ(VN_OK, Vn_Update());
        }
        EXPECT_EQ(0u, engine.voices.ReturnTimeouts());
        ASSERT_TRUE(engine.voices.IsAlive(returning));
        EXPECT_EQ(before + 256, engine.voices.Resolve(returning)->resampler.readIndex);
        const auto events = mix.Drain();
        ASSERT_EQ(1u, events.size());
        EXPECT_EQ(first, events[0].instance);
        EXPECT_EQ(VN_VOICE_LIMIT_STOP_OLDEST, events[0].behavior);
        const auto returned = mix.Pump(24);
        ASSERT_TRUE(engine.voices.HasRender(returning));
        EXPECT_GT(returned.left.back(), .25f);
        EXPECT_EQ(0u, engine.voices.ReturnTimeouts());
        mix.Release(a);
        mix.Stop({b, c});
        EXPECT_EQ(1u, engine.streams.FreeSlotCount());
    }
}

TEST(DynamicVoice, ACompletedHandoffPrecedesALaterStopOldestInTheSameBlock) {
    for (auto delay : {5333333u, 6666666u}) {
        SCOPED_TRACE(delay);
        Mix mix(DynamicConfig(2, 4));
        ASSERT_EQ(VN_OK, mix.InitResult());
        auto& engine = *mix.Engine();
        ASSERT_EQ(VN_OK, Activate(0, {{0, {replaceOne}}, {1, {}, .25f, false, 48000, delay},
            {2, {replaceOne}, .125f, false, 48000, delay + 1333333u}}));
        const auto a = mix.Post();
        mix.Pump(12);
        const auto first = OnlySource(mix);
        engine.params.SetAttenuationSlot(first, harken::kTargetVoiceVolume, -18.f);
        const auto baseline = mix.Pump(12).left.back();
        // B wins the vacant seat by trigger order, but X takes A's seat
        // 64 frames before B becomes eligible for the shared hard limit.
        const auto b = mix.Post(2);
        const auto x = mix.Post(1);
        ASSERT_EQ(VN_OK, Vn_Update());
        const auto output = mix.Pump(12);
        const auto events = mix.Drain();
        ASSERT_EQ(1u, events.size());
        EXPECT_EQ(first, events[0].instance);
        EXPECT_EQ(VN_VOICE_LIMIT_STOP_OLDEST, events[0].behavior);
        EXPECT_EQ(delay == 5333333u ? 64u : 128u, events[0].offsetFrames);
        const auto start = std::find_if(output.left.begin(), output.left.end(),
            [&](float v) { return v != baseline; });
        ASSERT_GT(output.left.end() - start, 64);
        EXPECT_EQ(delay == 5333333u ? 0u : 64u, static_cast<unsigned>(start - output.left.begin()) % 256u);
        EXPECT_EQ(.25f, start[63]);
        EXPECT_EQ(.375f, start[64]);
        mix.Release(a);
        mix.Stop({x, b});
    }
}

TEST(DynamicVoice, AReadyShortWinnerPlaysAtItsOriginalOffsetWithinAnOccupiedBlock) {
    for (bool streamed : {false, true}) {
        SCOPED_TRACE(streamed);
        Mix mix(DynamicConfig());
        ASSERT_EQ(VN_OK, mix.InitResult());
        ASSERT_EQ(VN_OK, Activate(0, {{0, {}, .03125f, streamed}, {1, {}, .25f, false, 100, 1333333}}));
        const auto a = mix.Post();
        ASSERT_EQ(.03125f, mix.Pump(12).left.back());
        const auto source = OnlySource(mix);
        mix.Engine()->params.SetAttenuationSlot(source, harken::kTargetVoiceVolume, -12.f);
        const auto baseline = mix.Pump(10).left.back();
        const auto b = mix.Post(1);
        ASSERT_EQ(VN_OK, Vn_Update());
        const auto baseFrame = mix.Engine()->mixer.BlocksRendered() * 256;
        std::uint64_t scheduled = UINT64_MAX;
        mix.Engine()->ledger.ForEachResource([&](auto id, auto...) {
            if (id == source) return;
            harken::EngineTimelineVoiceInstallIdentity install{};
            ASSERT_TRUE(mix.Engine()->CaptureTimelineVoiceInstallIdentity(id, &install));
            const auto* arm = mix.Engine()->timelineArms.RowAt(install.startArm.slot);
            ASSERT_NE(nullptr, arm);
            scheduled = arm->startFrame;
        });
        ASSERT_NE(UINT64_MAX, scheduled);
        const auto output = mix.Pump(16);
        const auto first = std::find(output.left.begin(), output.left.end(), .25f);
        ASSERT_NE(first, output.left.end());
        EXPECT_EQ(scheduled, baseFrame + (first - output.left.begin()));
        EXPECT_EQ(64u, scheduled % 256);
        ASSERT_GE(output.left.end() - first, 100);
        EXPECT_TRUE(std::all_of(first, first + 100, [](float v) { return v == .25f; }));
        EXPECT_EQ(100u, std::count(output.left.begin(), output.left.end(), .25f));
        ASSERT_NE(first, output.left.begin());
        EXPECT_EQ(baseline, *(first - 1));
        EXPECT_EQ(baseline, output.left.back());
        mix.Release(b);
        mix.Stop({a});
    }
}

TEST(DynamicVoice, VetoOfALouderChallengerPreservesEverySampleOfTheIncumbent) {
    Mix mix(DynamicConfig());
    ASSERT_EQ(VN_OK, mix.InitResult());
    ASSERT_EQ(VN_OK, Activate(0, {{0, {rejectOne}, .03125f}, {1, {rejectOne}, .125f}}));
    const auto a = mix.Post();
    mix.Pump();
    const auto source = OnlySource(mix);
    mix.Engine()->params.SetAttenuationSlot(source, harken::kTargetVoiceVolume, -12.f);
    const auto baseline = mix.Pump(12).left.back();
    ASSERT_GT(baseline, 0.f);
    const auto b = mix.Post(1);
    const auto output = mix.Pump(12);
    EXPECT_TRUE(std::all_of(output.left.begin(), output.left.end(), [&](float s) { return s == baseline; }));
    const auto events = mix.Drain();
    ASSERT_EQ(1u, events.size());
    EXPECT_EQ(VN_VOICE_LIMIT_REJECT_NEW, events[0].behavior);
    EXPECT_TRUE(mix.Engine()->voices.HasRender(source));
    mix.Release(b);
    mix.Stop({a});
}

TEST(VoiceLimit, PressureCannotCreateItsOwnVacancyAndApprovedWaitNeverRestartsAfterStop) {
    for (bool shared : {false, true}) for (bool allow : {false, true}) {
        SCOPED_TRACE(::testing::Message() << "shared=" << shared << " allow=" << allow);
        Mix mix(ManagedConfig());
        ASSERT_EQ(VN_OK, mix.InitResult());
        const auto chain = shared ? Chain{{group, allow ? 2u : 1u}} : Chain{};
        ASSERT_EQ(VN_OK, Activate(shared || allow ? 0 : 1,
            {{0, chain, .03125f, true}, {1, chain, .125f, true}}));
        const auto a = mix.Post();
        ASSERT_EQ(.03125f, mix.Pump(12).left.back());
        const auto source = OnlySource(mix);
        auto* engine = mix.Engine();
        auto* voice = engine->voices.Resolve(source);
        ASSERT_NE(nullptr, voice);
        const auto before = voice->resampler.SourceFrame();
        const auto b = mix.Post(1);
        const auto next = mix.Pump(12);
        const auto rows = mix.Drain();
        ASSERT_TRUE(engine->voices.IsAlive(source));
        EXPECT_EQ(allow, engine->voices.IsVirtual(source));
        if (!allow) {
            ASSERT_EQ(1u, rows.size());
            EXPECT_EQ(shared ? group : platform, rows[0].limitId);
            EXPECT_EQ(Sound(1), rows[0].soundId);
            EXPECT_EQ(VN_VOICE_LIMIT_REJECT_NEW, rows[0].behavior);
            EXPECT_TRUE(std::all_of(next.left.begin(), next.left.end(), [](float v) { return v == .03125f; }));
            EXPECT_EQ(before + next.left.size(), voice->resampler.SourceFrame());
            EXPECT_EQ(1u, engine->streams.FreeSlotCount());
            mix.Release(b);
            mix.Stop({a});
        } else {
            EXPECT_TRUE(rows.empty());
            EXPECT_EQ(.125f, next.left.back());
            ASSERT_TRUE(voice->streamPressureWait);
            const auto frozen = voice->resampler.SourceFrame();
            for (auto db : {-80.f, -56.f, 0.f}) {
                engine->params.SetAttenuationSlot(source, harken::kTargetVoiceVolume, db);
                EXPECT_EQ(.125f, mix.Pump(4).left.back());
                EXPECT_EQ(frozen, voice->resampler.SourceFrame());
            }
            ASSERT_EQ(VN_OK, Vn_StopActionFiring(a, 0));
            mix.Pump();
            mix.Release(a, false);
            EXPECT_FALSE(engine->voices.IsAlive(source));
            mix.Stop({b});
            const auto late = mix.Pump(40);
            EXPECT_TRUE(std::all_of(late.left.begin(), late.left.end(), [](float v) { return v == 0; }));
        }
        EXPECT_EQ(2u, engine->streams.FreeSlotCount());
    }
}

TEST(VoiceLimit, QuietReturnKeepsOriginalAgeButSilentBirthJoinsOnlyWhenItCanBeHeard) {
    for (bool born : {false, true}) for (bool streamed : {false, true}) {
        SCOPED_TRACE(::testing::Message() << born << "/" << streamed);
        auto config = ManagedConfig(4);
        config.maxStreams = 4;
        Mix mix(config);
        ASSERT_EQ(VN_OK, mix.InitResult());
        const auto chain = born ? Chain{rejectOne} : Chain{{group, 2, 0, 1}};
        ASSERT_EQ(VN_OK, Activate(0, {{0, chain, .03125f, streamed}, {1, chain, .125f}}));
        const auto a = mix.Post();
        auto* engine = mix.Engine();
        ASSERT_EQ(VN_OK, Vn_Update());
        const auto source = OnlySource(mix);
        if (!born) EXPECT_EQ(.03125f, mix.Pump(12).left.back());
        engine->params.SetAttenuationSlot(source, harken::kTargetVoiceVolume, -80.f);
        ASSERT_EQ(VN_OK, Vn_Update());
        EXPECT_EQ(0.f, mix.Pump(12).left.back());
        ASSERT_TRUE(engine->voices.IsVirtual(source));
        const auto b = mix.Post(1);
        EXPECT_EQ(.125f, mix.Pump(12).left.back());
        EXPECT_TRUE(mix.Drain().empty());
        engine->params.ClearAttenuationSlot(source, harken::kTargetVoiceVolume);
        auto returned = mix.Pump(20);
        Firing c{};
        if (!born) {
            EXPECT_NEAR(.15625f, returned.left.back(), 1e-6f);
            EXPECT_TRUE(mix.Drain().empty());
            c = mix.Post(1);
            EXPECT_EQ(.25f, mix.Pump(12).left.back());
        } else {
            EXPECT_TRUE(std::all_of(returned.left.begin(), returned.left.end(), [](float v) { return v == .125f; }));
        }
        const auto rows = mix.Drain();
        ASSERT_EQ(1u, rows.size());
        EXPECT_EQ(Sound(), rows[0].soundId);
        EXPECT_EQ(born ? VN_VOICE_LIMIT_REJECT_NEW : VN_VOICE_LIMIT_STOP_OLDEST, rows[0].behavior);
        EXPECT_EQ(born ? 2u : 1u, rows[0].order);
        mix.Release(a);
        if (c) mix.Stop({b, c});
        else mix.Stop({b});
        EXPECT_EQ(4u, engine->streams.FreeSlotCount());
        EXPECT_EQ(0u, engine->streams.ReservedReturnCount());
    }
}

TEST(VoiceLimit, APhysicalFailureRollsBackTheProposedStopBeforeTheNextLeaf) {
    for (bool managed : {false, true}) {
        Mix mix(managed ? ManagedConfig() : Config(1));
        ASSERT_EQ(VN_OK, mix.InitResult());
        ASSERT_EQ(VN_OK, Activate(1, {{0, {replaceOne}}, {1, {}, .25f}}));
        const auto a = mix.Post();
        const auto base = mix.Pump().left.back();
        const auto source = OnlySource(mix);
        const auto b = mix.Post();
        const auto c = mix.Post(1);
        const auto block = mix.Pump(16);
        EXPECT_TRUE(std::all_of(block.left.begin(), block.left.end(), [&](float v) { return v == base; }));
        EXPECT_TRUE(mix.Engine()->voices.HasRender(source));
        EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(a).state);
        const auto fail = mix.Info(b);
        EXPECT_EQ(VN_ACTION_FIRING_TERMINAL_RETAINED, fail.state);
        EXPECT_NE(VN_ACTION_OUTCOME_SUCCEEDED, fail.outcome);
        EXPECT_EQ(VN_ACTION_TERMINAL_CAPACITY, fail.terminalReason);
        const auto rows = mix.Drain();
        ASSERT_EQ(1u, rows.size());
        EXPECT_EQ(platform, rows[0].limitId);
        EXPECT_EQ(Sound(1), rows[0].soundId);
        mix.Release(b, false);
        mix.Release(c);
        mix.Stop({a});
    }
}


using Mode = harken::ContainerModeV1;

// A single Action with ordered Play steps, or a real container over the
// same authored leaves. Independent levels identify each winning subset.
File SharedInit(std::uint32_t global = 0) {
    harkentest::musicpack::Fixture pack;
    pack.configureInit = [global](auto& image) {
        image.AddEntry(HK_PACK_ENTRY_KIND_VOICE_LIMITS, VnObjectId{}, Image(global), HK_PACK_VOICE_LIMITS_VINTAGE);
    };
    EXPECT_TRUE(pack.BuildInit());
    return {pack.initId, std::move(pack.init)};
}

File ActionFile(harkentest::musicpack::Fixture& pack, const std::vector<Leaf>& limits,
                const std::vector<harken::ActionStepProgramViewV1>& steps,
                const harken::ContainerProgramViewV3* container, bool streamFirst) {
    using namespace harken;
    using namespace harkentest::packfoundation;
    ActionProgramViewV1 action{};
    action.actionStableId = pack.actionId;
    action.stepCount = action.expandedStepOccurrenceCount = static_cast<std::uint32_t>(steps.size());
    action.steps = steps.data();
    action.expandedFiringCount = 1;
    for (const auto& step : steps)
        if (step.delay.numerator) action.directFeatureMask = action.transitiveFeatureMask = 1;
    action.programSemanticFingerprint = ComputeActionProgramFingerprintV1(action);
    ContainerWorldInstallViewV1 world{};
    world.identity.projectId = pack.project;
    world.sourceBodyVintage = kCurrentWorldBodyVintageV21;
    world.actions = &action;
    world.actionCount = 1;
    world.containers = container;
    world.containerCount = container ? 1 : 0;
    world.playableProperties = pack.properties.data();
    world.playablePropertyCount = static_cast<std::uint32_t>(pack.properties.size());
    world.playableOccurrences = pack.occurrences.empty() ? nullptr : pack.occurrences.data();
    world.playableOccurrenceCount = static_cast<std::uint32_t>(pack.occurrences.size());
    ImageBuilder image(HK_PACK_KIND_CANONICAL_CONTENT);
    EXPECT_TRUE(harkentest::musicpack::AddPartition(image, world, pack.contentId, 1));
    image.AddEntry(HK_PACK_ENTRY_KIND_PACK_DEPENDENCY_EDGE, VnObjectId{},
        DependencyPayload(pack.initId, 1, DefaultRuntimeBusFixture().triple), HK_PACK_PACK_DEPENDENCY_EDGE_VINTAGE);
    image.AddEntry(HK_PACK_ENTRY_KIND_VOICE_LIMITS, VnObjectId{}, Image(HK_PACK_VOICE_LIMIT_DEFAULT, limits),
        HK_PACK_VOICE_LIMITS_VINTAGE);
    EXPECT_TRUE(pack.AttachMedia(image, pack.soundId, pack.samples, streamFirst, true));
    for (const auto& row : pack.additionalMedia)
        EXPECT_TRUE(pack.AttachMedia(image, row.id, row.planar, false, true));
    return {pack.contentId, image.Build()};
}

enum class QueueSetup { WithIncumbent, Parallel, Single };

File Multiple(const std::vector<Chain>& chains, unsigned frames, const Mode* mode = nullptr,
              std::uint32_t avoid = 0, bool streamFirst = false, QueueSetup queue = QueueSetup::WithIncumbent,
              float baseLevel = 1.f / 64) {
    using namespace harken;
    using namespace harkentest::packfoundation;
    harkentest::musicpack::Fixture pack;
    pack.soundId = Sound();
    const auto count = static_cast<std::uint32_t>(chains.size());
    std::vector<Leaf> limits;
    std::vector<ActionStepProgramViewV1> steps;
    std::vector<ContainerChildProgramViewV2> children;
    ContainerProgramViewV3 container{};
    for (unsigned i = 0; i < count; ++i) {
        const auto level = (1u << i) * baseLevel;
        const auto sound = pack.AddSound(Sound(i), pack.Stereo(frames, level, level));
        auto& child = children.emplace_back();
        child.stableChildOrdinal = child.authoredStableOrder = i;
        child.playable = sound;
        child.frequencyWeight = mode && *mode == Mode::Random ? 1 : 0;
        if (mode && *mode == Mode::SequenceQueue) {
            child.queueStopPolicy = QueueStopPolicyV1::AdvanceQueue;
            AuthoredCompletionLeafV1 timing{};
            timing.content = sound;
            timing.startOffset = {AuthoredTimeDomainV1::SourceFrames, 0, 1};
            timing.duration = {AuthoredTimeDomainV1::NaturalMediaEnd, 0, 1};
            harkentest::CopyLeafTimingToHint(child, timing);
        }
        if (!mode) {
            steps.push_back(pack.Play(sound));
            steps.back().authoredEventIndex = i;
        }
        limits.push_back({sound.stableId, chains[i]});
    }
    if (mode) {
        if (*mode == Mode::SequenceQueue && queue == QueueSetup::WithIncumbent) {
            const auto hold = pack.AddSound(Sound(count), pack.Stereo(48000, .25f, .25f));
            steps.push_back(pack.Play(hold));
            limits.push_back({hold.stableId, {rejectOne}});
        }
        const auto root = pack.AddProperty(PlayableKindV1::Container, pack.rootId);
        for (unsigned i = 0; i < count; ++i) pack.AddOccurrence(root, children[i].playable, i);
        const auto plays = queue == QueueSetup::Parallel ? 2u : 1u;
        for (unsigned i = 0; i < plays; ++i) {
            steps.push_back(pack.Play(root));
            steps.back().authoredEventIndex = static_cast<unsigned>(steps.size() - 1);
        }
        container.containerStableId = root.stableId;
        container.programSemanticFingerprint = root.expectedProgramSemanticFingerprint;
        container.mode = *mode;
        container.avoidLastN = avoid;
        container.children = children.data();
        container.childCount = count;
    }
    return ActionFile(pack, limits, steps, mode ? &container : nullptr, streamFirst);
}

// Match the Queue pack's world vintage and give each additional action a
// distinct authored order when all content partitions are installed together.
File QueueCompanion(const Clip& clip) {
    harkentest::musicpack::Fixture pack;
    pack.soundId = Sound(clip.index);
    pack.actionId = Action(clip.index);
    pack.contentId = clip.Id();
    auto sound = pack.AddSound(pack.Stereo(clip.frames, clip.sample, clip.sample));
    auto& property = pack.properties.back();
    property.authoredStableOrder = 1 + clip.index;
    property.programSemanticFingerprint = harken::ComputePlayablePropertyFingerprintV1(property);
    sound.expectedProgramSemanticFingerprint = property.programSemanticFingerprint;
    return ActionFile(pack, {{sound.stableId, clip.chain}}, {pack.Play(sound, clip.delayNs)}, nullptr, clip.streamed);
}

TEST(VoiceLimit, MultiStepKeepsOnlyWinningLeavesWithSmallAndLargeRenderBudgets) {
    for (unsigned workers : {0u, 2u}) for (bool own : {false, true})
    for (bool replace : {false, true}) {
        SCOPED_TRACE(::testing::Message() << workers << "/" << own << "/" << replace);
        Mix mix(Config(replace ? 8 : 4, workers));
        ASSERT_EQ(VN_OK, mix.InitResult());
        const Chain common{{outer, 4, 0, static_cast<std::uint16_t>(replace)}};
        Chain low = common;
        if (own) low.insert(low.begin(), rejectOne);
        ASSERT_EQ(VN_OK, ActivateFiles({SharedInit(),
            Multiple({low, common, common}, 48000)}));
        const auto first = mix.Post();
        ASSERT_EQ(7.f / 64, mix.Pump(19).left.back());
        const auto second = mix.Post();
        const auto audio = mix.Pump();
        const auto rows = mix.Drain();
        ASSERT_EQ(2u, rows.size());
        EXPECT_EQ(4u, mix.Engine()->voices.ActiveCount());
        EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(first).state);
        EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(second).state);
        EXPECT_EQ(own ? group : outer, rows[0].limitId);
        EXPECT_EQ(outer, rows[1].limitId);
        EXPECT_EQ(Sound(own || replace ? 0 : 1), rows[0].soundId);
        EXPECT_EQ(Sound(replace ? (own ? 0 : 1) : 2), rows[1].soundId);
        EXPECT_EQ(own || !replace ? VN_VOICE_LIMIT_REJECT_NEW : VN_VOICE_LIMIT_STOP_OLDEST, rows[0].behavior);
        EXPECT_EQ(replace ? VN_VOICE_LIMIT_STOP_OLDEST : VN_VOICE_LIMIT_REJECT_NEW, rows[1].behavior);
        EXPECT_EQ((replace ? (own ? 12 : 11) : (own ? 9 : 8)) / 64.f, audio.left.back());
        mix.Stop({first, second});
    }
}

TEST(VoiceLimit, SameFrameReplacementsRespectAuthoredStepOrder) {
    for (auto workers : {0u, 2u}) {
        Mix mix(Config(4, workers));
        ASSERT_EQ(VN_OK, mix.InitResult());
        const Chain common{{outer, 2, 0, 1}};
        ASSERT_EQ(VN_OK, ActivateFiles({SharedInit(),
            Multiple({common, common, common}, 48000)}));
        const auto handle = mix.Post();
        const auto audio = mix.Pump();
        const auto rows = mix.Drain();
        ASSERT_EQ(1u, rows.size());
        EXPECT_EQ(Sound(), rows[0].soundId);
        EXPECT_EQ(1u, rows[0].order);
        EXPECT_EQ(6.f / 64, audio.left.back());
        mix.Stop({handle});
    }
}

TEST(VoiceLimit, RejectedSelectionsAdvanceSequenceAndSeededRandomAvoidance) {
    for (const auto mode : {Mode::Sequence, Mode::Random}) {
        std::vector<unsigned> reference;
        for (bool limit : {false, true}) {
            SCOPED_TRACE(::testing::Message() << static_cast<unsigned>(mode) << "/" << limit);
            Mix mix(Config());
            ASSERT_EQ(VN_OK, mix.InitResult());
            const Chain chain = limit ? Chain{rejectOne} : Chain{};
            ASSERT_EQ(VN_OK, ActivateFiles({SharedInit(),
                Multiple({chain, chain, chain, chain}, 12000, &mode, mode == Mode::Random ? 2 : 0)}));
            auto post = [&]() {
                VnPostActionDesc desc{sizeof(desc)};
                desc.actionId = Action();
                desc.callerSeed = 987654;
                Firing firing{};
                EXPECT_EQ(VN_OK, Vn_PostAction(&desc, &firing));
                return firing;
            };
            float base = 0;
            std::vector<unsigned> selected;
            std::vector<Firing> handles;
            for (unsigned i = 0; i < 4; ++i) {
                if (i == 3) { mix.Pump(180); base = 0; }
                handles.push_back(post());
                const auto value = mix.Pump().left.back();
                const auto rows = mix.Drain();
                if (limit && (i == 1 || i == 2)) {
                    ASSERT_EQ(1u, rows.size());
                    EXPECT_EQ(base, value);
                    for (unsigned j = 0; j < 4; ++j)
                        if (rows.front().soundId == Sound(j)) selected.push_back(j);
                } else {
                    ASSERT_TRUE(rows.empty());
                    for (unsigned j = 0; j < 4; ++j)
                        if ((value - base) == (1u << j) / 64.f) selected.push_back(j);
                }
                base = value;
            }
            ASSERT_EQ(4u, selected.size());
            if (mode == Mode::Sequence) EXPECT_EQ((std::vector<unsigned>{0, 1, 2, 3}), selected);
            else for (unsigned i = 1; i < 4; ++i) {
                EXPECT_NE(selected[i], selected[i - 1]);
                if (i >= 2) EXPECT_NE(selected[i], selected[i - 2]);
            }
            if (limit) EXPECT_EQ(reference, selected);
            else reference = selected;
            mix.Pump(60);
            for (auto handle : handles) mix.Release(handle);
            EXPECT_EQ(0u, mix.Engine()->voices.ActiveCount());
        }
    }
}

TEST(VoiceLimit, ObjectReplacementCanFreeAFullParentAndAFullPlatform) {
    for (bool globalFirst : {false, true}) for (bool threeGuns : {false, true}) {
        SCOPED_TRACE(::testing::Message() << globalFirst << "/" << threeGuns);
        Mix mix(Config(24));
        ASSERT_EQ(VN_OK, mix.InitResult());
        const Node sfx{outer, 8};
        const unsigned guns = threeGuns ? 3 : 2;
        const unsigned other = globalFirst ? 8 : 0;
        ASSERT_EQ(VN_OK, Activate(globalFirst ? 16 : 0,
            {{0, {sfx}, .015625f}, {1, {{group, 3, 0, 1}, sfx}, .03125f}, {2, {}, .0078125f}}));
        std::vector<Firing> old;
        for (unsigned i = 0; i < 8 - guns; ++i) old.push_back(mix.Post());
        for (unsigned i = 0; i < guns; ++i) old.push_back(mix.Post(1));
        for (unsigned i = 0; i < other; ++i) old.push_back(mix.Post(2));
        const auto base = mix.Pump().left.back();
        ASSERT_EQ(other + 8, mix.Engine()->voices.ActiveCount());
        const auto gun = mix.Post(1);
        EXPECT_EQ(base, mix.Pump().left.back());
        const auto rows = mix.Drain();
        ASSERT_EQ(1u, rows.size());
        EXPECT_EQ(threeGuns ? group : outer, rows[0].limitId);
        EXPECT_EQ(threeGuns ? VN_VOICE_LIMIT_STOP_OLDEST : VN_VOICE_LIMIT_REJECT_NEW, rows[0].behavior);
        if (threeGuns) {
            EXPECT_EQ(6u, rows[0].order);
            mix.Release(old[5]);
            old[5] = gun;
        } else mix.Release(gun);
        if (globalFirst) {
            const auto rain = mix.Post(2);
            EXPECT_EQ(base, mix.Pump().left.back());
            const auto report = mix.Drain();
            ASSERT_EQ(1u, report.size());
            EXPECT_EQ(platform, report.front().limitId);
            mix.Release(rain);
        }
        ASSERT_EQ(VN_OK, Vn_StopAll(0));
        mix.Pump(16);
        for (auto h : old) mix.Release(h, false);
        EXPECT_EQ(0u, mix.Engine()->voices.ActiveCount());
        EXPECT_TRUE(mix.Drain().empty());
    }
}

TEST(VoiceLimit, CutChainsStillCheckThePlatformAndNeverChargeTheSkippedParent) {
    for (bool share : {false, true}) {
        Mix mix(Config(16));
        ASSERT_EQ(VN_OK, mix.InitResult());
        const Node sfx{outer, 8};
        Chain gun{{group, 3}};
        if (share) gun.push_back(sfx);
        ASSERT_EQ(VN_OK, Activate(10, {{0, {sfx}}, {1, gun}, {2, {}}}));
        std::vector<Firing> handles;
        for (unsigned i = 0; i < 8; ++i) handles.push_back(mix.Post());
        mix.Pump();
        handles.push_back(mix.Post(1));
        handles.push_back(mix.Post());
        handles.push_back(mix.Post(2));
        handles.push_back(mix.Post(2));
        handles.push_back(mix.Post(2));
        EXPECT_EQ(.625f, mix.Pump().left.back());
        const auto rows = mix.Drain();
        ASSERT_EQ(3u, rows.size());
        EXPECT_EQ(Sound(share ? 1 : 0), rows[0].soundId);
        EXPECT_EQ(outer, rows[0].limitId);
        EXPECT_EQ(share ? outer : platform, rows[1].limitId);
        EXPECT_EQ(platform, rows[2].limitId);
        EXPECT_EQ(10u, mix.Engine()->voices.ActiveCount());
        ASSERT_EQ(VN_OK, Vn_StopAll(0));
        mix.Pump(16);
        for (auto handle : handles) mix.Release(handle, false);
    }
}

TEST(VoiceLimit, DefaultAndNamedEmittersEachOwnTwoGenerationalSeats) {
    for (bool useDefault : {false, true}) {
        auto config = Config();
        Mix mix(config);
        ASSERT_EQ(VN_OK, mix.InitResult());
        ASSERT_EQ(VN_OK, Activate(0, {{0, {{group, 2, 1}}}}));
        VnEmitterHandle first{}, second{};
        if (!useDefault) ASSERT_EQ(VN_OK, Vn_CreateEmitter(&first));
        ASSERT_EQ(VN_OK, Vn_CreateEmitter(&second));
        std::array<Firing, 6> fire{};
        for (unsigned i = 0; i < 6; ++i) fire[i] = mix.Post(0, i < 3 ? first : second);
        EXPECT_EQ(.25f, mix.Pump().left.back());
        const auto rows = mix.Drain();
        ASSERT_EQ(2u, rows.size());
        EXPECT_EQ(first, rows[0].emitter);
        EXPECT_EQ(second, rows[1].emitter);
        EXPECT_EQ(3u, rows[0].order);
        EXPECT_EQ(6u, rows[1].order);
        mix.Release(fire[2]);
        mix.Release(fire[5]);
        mix.Stop({fire[0], fire[1], fire[3], fire[4]});
        if (first) EXPECT_EQ(VN_OK, Vn_DestroyEmitter(first));
        EXPECT_EQ(VN_OK, Vn_DestroyEmitter(second));
    }
}

void CheckReusingAnEmitterSlotDoesNotInheritThePreviousGenerationsQuota(VnConfig config) {
    for (bool hot : {false, true}) {
        Mix mix(config);
        ASSERT_EQ(VN_OK, mix.InitResult());
        const Chain rules{{group, 1, HK_PACK_VOICE_LIMIT_PER_EMITTER}};
        Clip sound{0, hot ? Chain{} : rules};
        Handles owners;
        const auto init = PackId("Init");
        ASSERT_EQ(VN_OK, ActivateFiles({{init, Init(Image(0))}, {sound.Id(), sound.Build()}}, 1, &owners));
        VnEmitterHandle old{}, current{};
        ASSERT_EQ(VN_OK, Vn_CreateEmitter(&old));
        const auto a = mix.Post(0, old);
        ASSERT_EQ(sound.sample, mix.Pump().left.back());
        ASSERT_EQ(VN_OK, Vn_DestroyEmitter(old));
        ASSERT_EQ(VN_OK, Vn_CreateEmitter(&current));
        ASSERT_EQ(static_cast<std::uint32_t>(old), static_cast<std::uint32_t>(current));
        ASSERT_NE(old, current);
        if (hot) {
            sound.revision = 2;
            sound.chain = rules;
            ASSERT_EQ(VN_OK, ActivateFiles({{init, {}}, {sound.Id(), sound.Build()}}, 2, &owners));
        }
        const auto b = mix.Post(0, current);
        const auto c = mix.Post(0, current);
        const auto d = mix.Post();
        EXPECT_EQ(3 * sound.sample, mix.Pump().left.back());
        ASSERT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(a).state);
        const auto rows = mix.Drain();
        ASSERT_EQ(1u, rows.size());
        EXPECT_EQ(current, rows[0].emitter);
        EXPECT_EQ(3u, rows[0].order);
        EXPECT_EQ(VN_VOICE_LIMIT_SCOPE_EMITTER, rows[0].scope);
        mix.Release(c);
        mix.Stop({a, b, d});
        EXPECT_EQ(VN_OK, Vn_DestroyEmitter(current));
    }
}

TEST(VoiceLimit, ReusingAnEmitterSlotDoesNotInheritThePreviousGenerationsQuota) {
    CheckReusingAnEmitterSlotDoesNotInheritThePreviousGenerationsQuota(Config());
}

TEST(DynamicVoice, ReusingAnEmitterSlotDoesNotInheritThePreviousGenerationsQuota) {
    CheckReusingAnEmitterSlotDoesNotInheritThePreviousGenerationsQuota(DynamicConfig(4, 8));
}

TEST(VoiceLimit, ScheduledGunUsesTheRulesAtItsActualOnset) {
    for (bool change : {false, true}) {
        Mix mix(Config());
        ASSERT_EQ(VN_OK, mix.InitResult());
        Handles owners;
        const auto init = PackId("Init");
        const Chain common{{group, 3}};
        Clip slow{0, change ? Chain{} : common, .125f, false, 144000, 2'000'000'000};
        Clip gun{1, common, .03125f, false, 144000};
        ASSERT_EQ(VN_OK, ActivateFiles({{init, Init(Image(0))}, {slow.Id(), slow.Build()}, {gun.Id(), gun.Build()}},
            1, &owners));
        const auto pending = mix.Post();
        EXPECT_EQ(0.f, mix.Pump(94).left.back());
        const auto a = mix.Post(1), b = mix.Post(1), c = mix.Post(1);
        EXPECT_EQ(.09375f, mix.Pump(16).left.back());
        if (change) {
            slow.chain = common;
            slow.revision = 2;
            ASSERT_EQ(VN_OK, ActivateFiles({{init, {}}, {slow.Id(), slow.Build()}, {gun.Id(), {}}}, 2, &owners));
        }
        const auto before = mix.Pump(250);
        EXPECT_TRUE(mix.Drain().empty());
        EXPECT_TRUE(std::all_of(before.left.begin(), before.left.end(), [](float v) { return v == .09375f; }));
        const auto after = mix.Pump(32);
        EXPECT_TRUE(std::all_of(after.left.begin(), after.left.end(), [](float v) { return v == .09375f; }));
        const auto rows = mix.Drain();
        ASSERT_EQ(1u, rows.size());
        EXPECT_EQ(Sound(), rows[0].soundId);
        EXPECT_EQ(4u, rows[0].order);
        EXPECT_GE(rows[0].blockIndex * 256 + rows[0].offsetFrames, 96000u);
        mix.Release(pending);
        mix.Stop({a, b, c});
        EXPECT_EQ(0.f, mix.Pump(32).left.back());
    }
}

TEST(VoiceLimit, InitOverridesAreIndependentOfPhysicalSupplyAndFilesAreStable) {
    for (unsigned maximum : {16u, 24u, 32u}) {
        SCOPED_TRACE(maximum);
        Mix mix(Config(40));
        ASSERT_EQ(VN_OK, mix.InitResult());
        const Node footstep{group, maximum == 16 ? 2u : 4u};
        Clip steps{0, {footstep}, .0078125f};
        Clip free{1, {}, .0078125f};
        const auto id = harkentest::ObjectId(94000 + maximum);
        const auto init = Init(Image(maximum, {}, id));
        EXPECT_EQ(init, Init(Image(maximum, {}, id)));
        auto source = [&](const auto& clip) {
            const auto rules = Image(HK_PACK_VOICE_LIMIT_DEFAULT, {{Sound(clip.index), clip.chain}}, id);
            return File{clip.Id(), clip.Build(&rules)};
        };
        ASSERT_EQ(VN_OK, ActivateFiles({{PackId("Init"), init}, source(steps), source(free)}));
        std::vector<Firing> posted;
        for (unsigned i = 0; i < 5; ++i) posted.push_back(mix.Post());
        EXPECT_EQ(footstep.maximum * steps.sample, mix.Pump().left.back());
        EXPECT_EQ(5 - footstep.maximum, mix.Drain().size());
        for (unsigned i = 0; i < 40; ++i) {
            posted.push_back(mix.Post(1));
            if (i % 8 == 7) mix.Pump(3);
        }
        EXPECT_EQ(maximum * steps.sample, mix.Pump().left.back());
        const auto rows = mix.Drain();
        ASSERT_EQ(40 + footstep.maximum - maximum, rows.size());
        for (const auto& row : rows) {
            EXPECT_EQ(id, row.limitId);
            EXPECT_EQ(maximum, row.maxInstances);
            EXPECT_EQ(VN_VOICE_LIMIT_SCOPE_PLATFORM, row.scope);
        }
        ASSERT_EQ(VN_OK, Vn_StopAll(0));
        mix.Pump(16);
        for (auto handle : posted) mix.Release(handle, false);
        EXPECT_EQ(0u, mix.Engine()->voices.ActiveCount());
    }
}

void CheckOrdinaryQueuePreservesDurationsOfAllDeniedChildren(VnConfig config) {
    Mix mix(config);
    ASSERT_EQ(VN_OK, mix.InitResult());
    const auto mode = Mode::SequenceQueue;
    ASSERT_EQ(VN_OK, ActivateFiles({SharedInit(),
        Multiple({{rejectOne}, {rejectOne}, {}}, 6000, &mode)}));
    const auto handle = mix.Post();
    const auto audio = mix.Pump(220);
    const auto start = std::find(audio.left.begin(), audio.left.end(), .25f) - audio.left.begin();
    ASSERT_LT(start, 4096u);
    const auto rows = mix.Drain();
    ASSERT_EQ(2u, rows.size());
    for (unsigned i = 0; i < 2; ++i) {
        EXPECT_EQ(Sound(i), rows[i].soundId);
        EXPECT_EQ(start + i * 6000, rows[i].blockIndex * 256 + rows[i].offsetFrames);
    }
    EXPECT_TRUE(std::all_of(audio.left.begin() + start, audio.left.begin() + start + 12000,
                            [](float v) { return v == .25f; }));
    EXPECT_EQ(.3125f, audio.left[start + 12000]);
    EXPECT_EQ(.3125f, audio.left[start + 17999]);
    EXPECT_EQ(.25f, audio.left[start + 18000]);
    mix.Release(handle);
    EXPECT_EQ(0u, mix.Engine()->voices.ActiveCount());
}

TEST(VoiceLimit, OrdinaryQueuePreservesDurationsOfAllDeniedChildren) {
    CheckOrdinaryQueuePreservesDurationsOfAllDeniedChildren(Config());
}

TEST(DynamicVoice, OrdinaryQueuePreservesDurationsOfAllDeniedChildren) {
    CheckOrdinaryQueuePreservesDurationsOfAllDeniedChildren(DynamicConfig(4, 8));
}

TEST(VoiceLimit, SameSoundInTwoActionsSharesOneChainAndRejectsConflictingHotChanges) {
    for (bool reverse : {false, true}) {
        SCOPED_TRACE(reverse);
        Mix mix(Config());
        ASSERT_EQ(VN_OK, mix.InitResult());
        const Chain chain{{Sound(), 3}};
        Clip first{0, chain}, second{1, chain};
        second.sharedSound = 0;
        if (reverse) std::swap(first, second);
        const auto init = PackId("Init");
        Handles owners;
        ASSERT_EQ(VN_OK, ActivateFiles({{init, Init(Image(0))}, {first.Id(), first.Build()}}, 1, &owners));
        const auto a = mix.Post(first.index);
        const auto b = mix.Post(first.index);
        ASSERT_EQ(.125f, mix.Pump().left.back());
        auto bad = second;
        bad.chain.clear();
        EXPECT_EQ(VN_BAD_PACK, ActivateFiles({{init, {}}, {first.Id(), {}},
            {bad.Id(), bad.Build()}}, 2, &owners));
        EXPECT_EQ(.125f, mix.Pump().left.back());
        ASSERT_EQ(VN_OK, ActivateFiles({{init, {}}, {first.Id(), {}},
            {second.Id(), second.Build()}}, 2, &owners));
        const auto c = mix.Post(second.index);
        const auto d = mix.Post(second.index);
        EXPECT_EQ(.1875f, mix.Pump().left.back());
        const auto events = mix.Drain();
        ASSERT_EQ(1u, events.size());
        EXPECT_EQ(Sound(), events[0].limitId);
        EXPECT_EQ(Sound(), events[0].soundId);
        EXPECT_EQ(4u, events[0].order);
        mix.Release(d);
        mix.Stop({a, b, c});
    }
}

TEST(VoiceLimit, InvalidOrIncompleteImagesAndLateFailureNeverReplaceTheLiveRules) {
    Mix mix(Config());
    ASSERT_EQ(VN_OK, mix.InitResult());
    Clip clip{0, {rejectOne}, .125f, false, 8192};
    const auto init = PackId("Init");
    const auto platformImage = Init(Image(0));
    const auto raw = Image(HK_PACK_VOICE_LIMIT_DEFAULT, {{Sound(), {rejectOne}}});
    unsigned caseIndex = 0;
    auto invalid = [&](const Bytes& image) {
        SCOPED_TRACE(++caseIndex);
        EXPECT_EQ(VN_BAD_PACK, ActivateFiles({{init, platformImage}, {clip.Id(), clip.Build(&image)}}));
    };
    invalid({});
    invalid(Image(4, {{Sound(), {rejectOne}}}));
    invalid(Image(HK_PACK_VOICE_LIMIT_DEFAULT, {{Sound(), {rejectOne}}}, outer));
    invalid(Image(HK_PACK_VOICE_LIMIT_DEFAULT, {{Sound(1), {rejectOne}}}));
    invalid(Image(HK_PACK_VOICE_LIMIT_DEFAULT, {{Sound(), {rejectOne, rejectOne}}}));
    invalid(Image(HK_PACK_VOICE_LIMIT_DEFAULT, {{Sound(), {rejectOne}}, {Sound(), {}}}));
    invalid(Image(HK_PACK_VOICE_LIMIT_DEFAULT, {{Sound(), {{group, 1, 2, 0}}}}));
    invalid(Image(HK_PACK_VOICE_LIMIT_DEFAULT, {{Sound(), {{group, 1, 0, 2}}}}));
    auto truncated = raw;
    truncated.pop_back();
    invalid(truncated);
    for (auto field : {20u, 24u, 28u, 72u, 76u, 80u}) {
        auto malformed = raw;
        harken::StoreLE32(malformed.data() + field, UINT32_MAX);
        invalid(malformed);
    }
    EXPECT_EQ(VN_BAD_PACK, ActivateFiles({{init, Init({})}, {clip.Id(), clip.Build()}}));
    EXPECT_EQ(VN_BAD_PACK, Activate(HK_PACK_VOICE_LIMIT_MAX_GLOBAL + 1, {clip}));
    Handles owners;
    ASSERT_EQ(VN_OK, ActivateFiles({{init, platformImage}, {clip.Id(), clip.Build()}}, 1, &owners));
    const auto a = mix.Post();
    EXPECT_EQ(.125f, mix.Pump().left.back());
    clip.revision = 2;
    clip.chain = {replaceOne};
    harken::SetPackStagingFaultForTests(harken::PackStagingFault::AfterAllPreparedBeforeCommit);
    const auto result = ActivateFiles({{init, {}}, {clip.Id(), clip.Build()}}, 2, &owners);
    harken::SetPackStagingFaultForTests(harken::PackStagingFault::None);
    EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY, result);
    const auto b = mix.Post();
    EXPECT_EQ(.125f, mix.Pump().left.back());
    const auto rows = mix.Drain();
    ASSERT_EQ(1u, rows.size());
    EXPECT_EQ(VN_VOICE_LIMIT_REJECT_NEW, rows[0].behavior);
    EXPECT_EQ(2u, rows[0].order);
    mix.Release(b);
    mix.Stop({a});
}

TEST(VoiceLimit, StoppingAnInaudibleIncumbentNeverIssuesAReturn) {
    for (bool streamed : {false, true}) {
        SCOPED_TRACE(streamed);
        Mix mix(ManagedConfig(1));
        ASSERT_EQ(VN_OK, mix.InitResult());
        ASSERT_EQ(VN_OK, Activate(0, {{0, {replaceOne}, .03125f, streamed},
                                      {1, {replaceOne}, .125f}}));
        auto& engine = *mix.Engine();
        const auto a = mix.Post();
        ASSERT_EQ(.03125f, mix.Pump(12).left.back());
        const auto source = OnlySource(mix);
        engine.params.SetAttenuationSlot(source, harken::kTargetVoiceVolume, -80.f);
        ASSERT_EQ(VN_OK, Vn_Update());
        ASSERT_EQ(0.f, mix.Pump(12).left.back());
        ASSERT_TRUE(engine.voices.IsVirtual(source));
        const auto b = mix.Post(1);
        EXPECT_EQ(.125f, mix.Pump(12).left.back());
        const auto rows = mix.Drain();
        ASSERT_EQ(1u, rows.size());
        EXPECT_EQ(VN_VOICE_LIMIT_STOP_OLDEST, rows[0].behavior);
        EXPECT_EQ(1u, rows[0].order);
        EXPECT_FALSE(engine.voices.IsAlive(source));
        mix.Release(a);
        mix.Stop({b});
        const auto tail = mix.Pump(48);
        EXPECT_TRUE(std::all_of(tail.left.begin(), tail.left.end(), [](float v) { return !v; }));
        EXPECT_EQ(2u, engine.streams.FreeSlotCount());
        EXPECT_EQ(0u, engine.streams.ReservedReturnCount());
    }
}

TEST(VoiceLimit, AllDeniedQueueLeavesKeepTheirNominalCadenceButNoRenderSeats) {
    for (bool managed : {false, true}) {
        SCOPED_TRACE(managed);
        auto config = managed ? ManagedConfig(4) : Config(4);
        config.renderWorkerCount = managed ? 2 : 0;
        Mix mix(config);
        ASSERT_EQ(VN_OK, mix.InitResult());
        const auto mode = Mode::SequenceQueue;
        ASSERT_EQ(VN_OK, ActivateFiles({SharedInit(),
            Multiple({{rejectOne}, {rejectOne}, {rejectOne}}, 6000, &mode)}));
        const auto handle = mix.Post();
        const auto intro = mix.Pump(12);
        const auto start = std::find(intro.left.begin(), intro.left.end(), .25f) - intro.left.begin();
        ASSERT_LT(start, intro.left.size());
        const auto first = mix.Drain();
        ASSERT_EQ(1u, first.size());
        EXPECT_EQ(Sound(), first.front().soundId);
        EXPECT_EQ(start, first.front().blockIndex * 256 + first.front().offsetFrames);
        EXPECT_LE(mix.Engine()->voices.ActiveCount(), 2u); // Hold and one prearmed successor.
        const auto body = mix.Pump(100);
        EXPECT_TRUE(std::all_of(body.left.begin(), body.left.end(), [](float v) { return v == .25f; }));
        const auto rows = mix.Drain();
        ASSERT_EQ(2u, rows.size());
        for (unsigned i = 1; i <= 2; ++i) {
            EXPECT_EQ(Sound(i), rows[i-1].soundId);
            EXPECT_EQ(start + i * 6000, rows[i-1].blockIndex * 256 + rows[i-1].offsetFrames);
        }
        EXPECT_EQ(1u, mix.Engine()->voices.ActiveCount());
        EXPECT_EQ(0.f, mix.Pump(100).left.back());
        mix.Release(handle);
        EXPECT_TRUE(mix.Drain().empty());
        EXPECT_EQ(0u, mix.Engine()->voices.ActiveCount());
    }
}

TEST(VoiceLimit, ReplacedQueueLeafFadesButItsSuccessorKeepsTheOriginalSample) {
    Mix mix(Config());
    ASSERT_EQ(VN_OK, mix.InitResult());
    const auto mode = Mode::SequenceQueue;
    const Node firstLimit{outer, 1, 0, HK_PACK_VOICE_LIMIT_STOP_OLDEST};
    ASSERT_EQ(VN_OK, ActivateFiles({SharedInit(),
        Multiple({{firstLimit}, {}, {}}, 10000, &mode)}));
    const auto a = mix.Post();
    const auto first = mix.Pump(16);
    const auto start = std::find(first.left.begin(), first.left.end(), .265625f) - first.left.begin();
    ASSERT_LT(start, first.left.size());
    const auto b = mix.Post();
    const auto body = mix.Pump(220);
    const auto events = mix.Drain();
    ASSERT_EQ(2u, events.size());
    const auto replaced = std::find_if(events.begin(), events.end(), [](const auto& row) {
        return row.behavior == VN_VOICE_LIMIT_STOP_OLDEST;
    });
    ASSERT_NE(events.end(), replaced);
    EXPECT_EQ(Sound(), replaced->soundId);
    const auto offset = replaced->blockIndex * 256 + replaced->offsetFrames - first.left.size();
    const auto next = start + 10000 - first.left.size();
    ASSERT_LT(offset + 240, next);
    EXPECT_EQ(.265625f, body.left[offset - 1]);
    EXPECT_NEAR(.265625f + .015625f * 239 / 240, body.left[offset], 1e-6f);
    EXPECT_EQ(.265625f, body.left[offset + 239]);
    EXPECT_EQ(.265625f, body.left[next - 1]);
    EXPECT_EQ(.296875f, body.left[next]);
    mix.Release(a);
    mix.Release(b);
    EXPECT_EQ(0u, mix.Engine()->voices.ActiveCount());
}

TEST(VoiceLimit, StreamQueueDenialReturnsTheOnlyRingAndPreservesTheNaturalHandoff) {
    std::uint64_t reference = 0;
    for (bool reject : {false, true}) {
        SCOPED_TRACE(reject);
        auto config = ManagedConfig(8);
        config.maxStreams = 1;
        Mix mix(config);
        ASSERT_EQ(VN_OK, mix.InitResult());
        const auto mode = Mode::SequenceQueue;
        ASSERT_EQ(VN_OK, ActivateFiles({SharedInit(),
            Multiple({reject ? Chain{rejectOne} : Chain{}, {}}, 12000, &mode, 0, true)}));
        const auto firing = mix.Post();
        const auto intro = mix.Pump(22);
        EXPECT_EQ(reject ? .25f : .265625f, intro.left.back());
        EXPECT_EQ(reject ? 1u : 0u, mix.Engine()->streams.FreeSlotCount());
        const auto body = mix.Pump(200);
        const auto next = std::find(body.left.begin(), body.left.end(), .28125f);
        ASSERT_NE(body.left.end(), next);
        if (!reject) reference = next - body.left.begin();
        else EXPECT_EQ(reference, next - body.left.begin());
        EXPECT_EQ(reject ? 1u : 0u, mix.Drain().size());
        mix.Release(firing);
        EXPECT_EQ(1u, mix.Engine()->streams.FreeSlotCount());
        EXPECT_EQ(0u, mix.Engine()->voices.ActiveCount());
    }
}

TEST(VoiceLimit, EventBacklogNeverConsumesOrReleasesABusinessSeat) {
    Mix mix(Config());
    ASSERT_EQ(VN_OK, mix.InitResult());
    Clip longOne{0, {rejectOne}, .125f, false, 3200};
    longOne.loops = 0;
    ASSERT_EQ(VN_OK, Activate(0, {longOne}));
    const auto a = mix.Post();
    ASSERT_EQ(.125f, mix.Pump().left.back());
    const auto source = OnlySource(mix);
    const auto count = std::max(1024u, 2 * mix.Engine()->voices.BackingCapacity());
    std::uint32_t size = 0;
    std::uint64_t dropped = 0;
    ASSERT_LT(count, 8192u);
    std::array<Firing, 8> latest{};
    const auto attempts = (count + 23u) / latest.size() * latest.size();
    for (unsigned i = 0; i < attempts; i += latest.size()) {
        for (auto& handle : latest) handle = mix.Post();
        const auto block = mix.Pump();
        ASSERT_TRUE(std::all_of(block.left.begin(), block.left.end(), [](float v) { return v == .125f; }));
        for (auto handle : latest) mix.Release(handle);
    }
    ASSERT_TRUE(mix.Engine()->voices.IsAlive(source));
    EXPECT_EQ(VN_INVALID_ARG, Vn_DrainVoiceLimitEvents(nullptr, 1, &size, &dropped));
    EXPECT_EQ(VN_INVALID_ARG, Vn_DrainVoiceLimitEvents(nullptr, 0, nullptr, &dropped));
    EXPECT_EQ(VN_INVALID_ARG, Vn_DrainVoiceLimitEvents(nullptr, 0, &size, nullptr));
    ASSERT_EQ(VN_OK, Vn_DrainVoiceLimitEvents(nullptr, 0, &size, &dropped));
    ASSERT_EQ(0u, size);
    ASSERT_EQ(attempts - count, dropped);
    std::vector<Event> records(count);
    ASSERT_EQ(VN_OK, Vn_DrainVoiceLimitEvents(records.data(), count, &size, &dropped));
    ASSERT_EQ(count, size);
    for (unsigned i = 0; i < count; ++i) {
        EXPECT_EQ(i + 2u, records[i].order);
        EXPECT_EQ(group, records[i].limitId);
        EXPECT_EQ(VN_VOICE_LIMIT_REJECT_NEW, records[i].behavior);
    }
    const auto final = mix.Post();
    ASSERT_EQ(.125f, mix.Pump().left.back());
    ASSERT_EQ(VN_OK, Vn_DrainVoiceLimitEvents(records.data(), count, &size, &dropped));
    ASSERT_EQ(1u, size);
    EXPECT_EQ(attempts + 2, records[0].order);
    EXPECT_EQ(attempts - count, dropped);
    mix.Release(final);
    ASSERT_EQ(VN_OK, Vn_StopAll(0));
    mix.Pump(16);
    mix.Release(a, false);
    EXPECT_EQ(0u, mix.Engine()->voices.ActiveCount());
}

TEST(VoiceLimit, PressureWaitIsCountedAcrossReplacementAndReturnRetainsItsAge) {
    for (bool wait : {false, true}) {
        SCOPED_TRACE(wait);
        Mix mix(ManagedConfig(3));
        ASSERT_EQ(VN_OK, mix.InitResult());
        const auto init = PackId("Init");
        const Chain limited{{group, 2, 0, HK_PACK_VOICE_LIMIT_STOP_OLDEST}};
        Clip a{0, {}, .03125f, true};
        Clip filler{1, {}, .0625f, false, 8192};
        Clip b{2, {}, .125f};
        Clip pressure{3, {}, .25f, false, 8192};
        Clip c{4, limited, .5f};
        Handles owners;
        ASSERT_EQ(VN_OK, ActivateFiles({{init, Init(Image(0))}, {a.Id(), a.Build()},
            {filler.Id(), filler.Build()}, {b.Id(), b.Build()}, {pressure.Id(), pressure.Build()},
            {c.Id(), c.Build()}}, 1, &owners));
        auto& engine = *mix.Engine();
        const auto first = mix.Post();
        ASSERT_EQ(.03125f, mix.Pump(10).left.back());
        const auto original = OnlySource(mix);
        const auto shortOne = mix.Post(1);
        ASSERT_EQ(.09375f, mix.Pump(4).left.back());
        const auto second = mix.Post(2);
        ASSERT_EQ(.21875f, mix.Pump(4).left.back());
        const auto shortTwo = mix.Post(3);
        ASSERT_EQ(.4375f, mix.Pump(5).left.back());
        ASSERT_TRUE(engine.voices.IsVirtual(original));
        const auto frozen = engine.voices.Resolve(original)->resampler.SourceFrame();
        a.chain = b.chain = limited;
        a.revision = b.revision = 2;
        ASSERT_EQ(VN_OK, ActivateFiles({{init, {}}, {a.Id(), a.Build()}, {filler.Id(), {}},
            {b.Id(), b.Build()}, {pressure.Id(), {}}, {c.Id(), {}}}, 2, &owners));
        EXPECT_EQ(.4375f, mix.Pump(3).left.back());
        ASSERT_TRUE(engine.voices.IsVirtual(original));
        EXPECT_EQ(frozen, engine.voices.Resolve(original)->resampler.SourceFrame());
        if (!wait) {
            ASSERT_EQ(.15625f, mix.Pump(48).left.back());
            ASSERT_TRUE(engine.voices.HasRender(original));
            EXPECT_GT(engine.voices.Resolve(original)->resampler.SourceFrame(), frozen);
        }
        EXPECT_TRUE(mix.Drain().empty());
        const auto third = mix.Post(4);
        const auto change = mix.Pump(8);
        const auto events = mix.Drain();
        ASSERT_EQ(1u, events.size());
        EXPECT_EQ(1u, events[0].order);
        EXPECT_EQ(original, events[0].instance);
        EXPECT_EQ(Sound(), events[0].soundId);
        EXPECT_EQ(VN_VOICE_LIMIT_STOP_OLDEST, events[0].behavior);
        EXPECT_EQ(wait ? .875f : .625f, change.left.back());
        EXPECT_FALSE(engine.voices.IsAlive(original));
        mix.Release(first);
        EXPECT_EQ(.625f, mix.Pump(64).left.back());
        mix.Release(shortOne);
        mix.Release(shortTwo);
        mix.Stop({second, third});
        EXPECT_EQ(2u, engine.streams.FreeSlotCount());
        EXPECT_EQ(0u, engine.streams.ReservedReturnCount());
    }
}

void CheckFirstReturnOfQuietBirthReadsTheNewRevisionExactlyOnce(VnConfig config) {
    for (bool allow : {false, true}) {
        Mix mix(config);
        ASSERT_EQ(VN_OK, mix.InitResult());
        auto& engine = *mix.Engine();
        Clip a{0, {rejectOne}, .03125f, true}, b{1, {rejectOne}, .125f};
        Handles owners;
        const auto init = PackId("Init");
        ASSERT_EQ(VN_OK, ActivateFiles({{init, Init(Image(0))}, {a.Id(), a.Build()},
            {b.Id(), b.Build()}}, 1, &owners));
        const auto first = mix.Post();
        ASSERT_EQ(VN_OK, Vn_Update());
        const auto original = OnlySource(mix);
        engine.params.SetAttenuationSlot(original, harken::kTargetVoiceVolume, -80.f);
        ASSERT_EQ(VN_OK, Vn_Update());
        ASSERT_EQ(0.f, mix.Pump(10).left.back());
        ASSERT_TRUE(engine.voices.IsVirtual(original));
        const auto second = mix.Post(1);
        ASSERT_EQ(.125f, mix.Pump(8).left.back());
        a.chain = b.chain = {{group, allow ? 2u : 1u}};
        a.revision = b.revision = 2;
        ASSERT_EQ(VN_OK, ActivateFiles({{init, {}}, {a.Id(), a.Build()},
            {b.Id(), b.Build()}}, 2, &owners));
        ASSERT_TRUE(mix.Drain().empty());
        engine.params.ClearAttenuationSlot(original, harken::kTargetVoiceVolume);
        EXPECT_EQ(allow ? .15625f : .125f, mix.Pump(32).left.back());
        const auto events = mix.Drain();
        if (allow) {
            EXPECT_TRUE(events.empty());
            ASSERT_TRUE(engine.voices.HasRender(original));
            EXPECT_EQ(2u, engine.voices.Resolve(original)->authoredVoice.order);
            mix.Stop({first, second});
        } else {
            ASSERT_EQ(1u, events.size());
            EXPECT_EQ(original, events[0].instance);
            EXPECT_EQ(2u, events[0].order);
            EXPECT_EQ(VN_VOICE_LIMIT_REJECT_NEW, events[0].behavior);
            mix.Release(first);
            mix.Stop({second});
        }
        EXPECT_EQ(2u, engine.streams.FreeSlotCount());
    }
}

TEST(VoiceLimit, FirstReturnOfQuietBirthReadsTheNewRevisionExactlyOnce) {
    CheckFirstReturnOfQuietBirthReadsTheNewRevisionExactlyOnce(ManagedConfig(4));
}

TEST(DynamicVoice, FirstReturnOfQuietBirthReadsTheNewRevisionExactlyOnce) {
    auto config = DynamicConfig(2, 4);
    config.maxStreams = 2;
    CheckFirstReturnOfQuietBirthReadsTheNewRevisionExactlyOnce(config);
}

TEST(VoiceLimit, ScratchOnlyCoversTheWinnerAndCannotChargeAVetoedSibling) {
    for (bool managed : {false, true}) for (bool replace : {false, true}) {
        SCOPED_TRACE(::testing::Message() << managed << "/" << replace);
        Mix mix(managed ? ManagedConfig(8) : Config(8));
        ASSERT_EQ(VN_OK, mix.InitResult());
        auto& engine = *mix.Engine();
        const auto rule = replace ? replaceOne : rejectOne;
        ASSERT_EQ(VN_OK, Activate(1, {{0, {rule}}, {1, {rule}, .25f}}));
        const auto a = mix.Post();
        ASSERT_EQ(.0625f, mix.Pump(16).left.back());
        const auto source = OnlySource(mix);
        auto& arena = engine.mixer.ArenaForTests();
        const auto bytes = arena.HighWaterBytes(); // Stereo mix and one incumbent.
        const auto b = mix.Post(1);
        ASSERT_EQ(VN_OK, Vn_Update());
        arena.SetCapacityForTests(bytes);
        const auto refused = mix.Pump(8);
        arena.RestoreCapacityForTests();
        EXPECT_TRUE(std::all_of(refused.left.begin(), refused.left.end(),
                                [](float sample) { return sample == .0625f; }));
        ASSERT_TRUE(engine.voices.HasRender(source));
        EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(a).state);
        const auto info = mix.Info(b);
        EXPECT_EQ(VN_ACTION_FIRING_TERMINAL_RETAINED, info.state);
        const auto diagnostics = mix.Drain();
        if (replace) {
            EXPECT_NE(VN_ACTION_OUTCOME_SUCCEEDED, info.outcome);
            EXPECT_EQ(VN_ACTION_TERMINAL_CAPACITY, info.terminalReason);
            EXPECT_TRUE(diagnostics.empty());
        } else {
            ASSERT_EQ(1u, diagnostics.size());
            EXPECT_EQ(VN_VOICE_LIMIT_REJECT_NEW, diagnostics.front().behavior);
            EXPECT_EQ(group, diagnostics.front().limitId);
        }
        mix.Release(b, !replace);
        EXPECT_EQ(.0625f, mix.Pump(12).left.back());
        if (!replace) {
            mix.Stop({a});
            continue;
        }
        const auto c = mix.Post(1);
        EXPECT_EQ(.25f, mix.Pump(8).left.back());
        const auto success = mix.Drain();
        ASSERT_EQ(1u, success.size());
        EXPECT_EQ(source, success.front().instance);
        EXPECT_EQ(VN_VOICE_LIMIT_STOP_OLDEST, success.front().behavior);
        mix.Release(a);
        mix.Stop({c});
    }
}

TEST(VoiceLimit, KnownQueueSeamsReturnCapacityBeforeTheSameSampleSuccessor) {
    for (bool managed : {false, true}) {
        SCOPED_TRACE(managed);
        Mix mix(managed ? ManagedConfig(2) : Config(2));
        ASSERT_EQ(VN_OK, mix.InitResult());
        const Node serial{outer, 1};
        const auto mode = Mode::SequenceQueue;
        ASSERT_EQ(VN_OK, ActivateFiles({SharedInit(2),
            Multiple({{serial}, {serial}, {serial}}, 6000, &mode)}));
        const auto firing = mix.Post();
        const auto audio = mix.Pump(220);
        const auto start = std::find(audio.left.begin(), audio.left.end(), .265625f) - audio.left.begin();
        ASSERT_LT(start, 4096u);
        EXPECT_EQ(.265625f, audio.left[start + 5999]);
        EXPECT_EQ(.28125f, audio.left[start + 6000]);
        EXPECT_EQ(.28125f, audio.left[start + 11999]);
        EXPECT_EQ(.3125f, audio.left[start + 12000]);
        EXPECT_EQ(.3125f, audio.left[start + 17999]);
        EXPECT_EQ(.25f, audio.left[start + 18000]);
        EXPECT_TRUE(mix.Drain().empty());
        mix.Release(firing);
        EXPECT_EQ(0u, mix.Engine()->voices.ActiveCount());
    }
}

TEST(VoiceLimit, AQueueExitCannotLendAPromisedSeatBeforeTheClaimantsCut) {
    // X ends at frame 8048, offset 112. The Queue's second leaf is
    // rejected by the separate holder. Both real seats back later starts.
    enum class Claim { Delayed, Cancelled, Rejected, Accepted, EarlierVeto, Control };
    for (auto claim : {Claim::Delayed, Claim::Cancelled, Claim::Rejected, Claim::Accepted,
                       Claim::EarlierVeto, Claim::Control})
        for (int gap : {0, 15, 16, 32, 288}) {
            if (claim == Claim::Control && gap) continue;
            SCOPED_TRACE(::testing::Message() << static_cast<int>(claim) << '/' << gap);
            auto config = ManagedConfig(2);
            config.maxParkedVoices = 8;
            config.voiceStealPolicy = 2;
            Mix mix(config);
            ASSERT_EQ(VN_OK, mix.InitResult());
            const auto mode = Mode::SequenceQueue;
            const auto at = [](int offset) { return (3952ull + offset) * 1000000000 / 48000; };
            const bool swapped = claim == Claim::EarlierVeto;
            const bool veto = claim == Claim::Rejected || swapped;
            const bool atQueueExit = veto || claim == Claim::Accepted;
            const bool cancel = claim == Claim::Cancelled;
            ASSERT_EQ(VN_OK, ActivateFiles({SharedInit(), Multiple({{}, {rejectOne}}, 6000, &mode),
                QueueCompanion({4, {}, .0625f, false, 48000, 300000000}),
                QueueCompanion({6, veto ? Chain{rejectOne} : Chain{}, .5f, false, 48000,
                                atQueueExit ? at(16) : 300000000}),
                QueueCompanion({5, {}, .125f, false, 48000, at(gap)})}));
            const auto queue = mix.Post();
            const auto intro = mix.Pump(12);
            ASSERT_EQ(2048, std::find(intro.left.begin(), intro.left.end(), .265625f) - intro.left.begin());
            const auto before = mix.Post(swapped ? 6 : 4);
            const auto after = mix.Post(swapped ? 4 : 6);
            const auto first = swapped ? after : before;
            const auto owner = swapped ? before : after;
            const auto later = claim == Claim::Control ? Firing{} : mix.Post(5);
            mix.Pump(2);

            VnVoiceHandle original{}, reserved{};
            auto& engine = *mix.Engine();
            engine.ledger.ForEachResource([&](auto id, auto...) {
                const auto* voice = engine.voices.Resolve(id);
                if (!voice) return;
                if (voice->authoredVoice.sound == Sound()) original = id;
                if (voice->authoredVoice.sound == Sound(swapped ? 4 : 6)) reserved = voice->yieldSource;
                if (voice->authoredVoice.sound == Sound(5)) EXPECT_EQ(0u, voice->yieldSource);
            });
            ASSERT_NE(0u, original);
            ASSERT_EQ(original, reserved);
            if (cancel) ASSERT_EQ(VN_OK, Vn_StopActionFiring(owner, 0));

            const auto audio = mix.Pump(76);
            const bool take = cancel || (veto && gap >= 16);
            const bool keep = !cancel && !veto;
            if (later) EXPECT_EQ(take ? 0 : VN_ACTION_TERMINAL_CAPACITY, mix.Info(later).terminalReason);
            EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(first).state);
            if (keep) EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(owner).state);
            if (cancel) EXPECT_EQ(VN_ACTION_OUTCOME_CANCELLED, mix.Info(owner).outcome);
            if (veto) EXPECT_EQ(VN_ACTION_OUTCOME_SUCCEEDED, mix.Info(owner).outcome);
            const auto events = mix.Drain();
            ASSERT_EQ(veto ? 2u : 1u, events.size());
            EXPECT_EQ(Sound(1), events[0].soundId);
            EXPECT_EQ(31u, events[0].blockIndex);
            EXPECT_EQ(112u, events[0].offsetFrames);
            if (veto) {
                EXPECT_EQ(Sound(6), events[1].soundId);
                EXPECT_EQ(128u, events[1].offsetFrames);
            }
            for (const auto* side : {&audio.left, &audio.right}) {
                for (unsigned i = 0; i < side->size(); ++i) {
                    const auto frame = 14 * 256 + i;
                    const bool overlap = frame >= 18496 && (keep || take);
                    const float expected = (frame < 8048 ? .015625f : 0.f) +
                        (overlap ? 0.f : .25f) + (frame >= 18496 ? .0625f : 0.f) +
                        (keep && frame >= (atQueueExit ? 8064 : 18496) ? .5f : 0.f) +
                        (take && frame >= 8048u + gap ? .125f : 0.f);
                    ASSERT_EQ(expected, (*side)[i]) << frame;
                }
            }
            if (later) mix.Stop({queue, first, owner, later});
            else mix.Stop({queue, first, owner});
            EXPECT_EQ(0u, engine.voices.ReservedVirtualCount());
            EXPECT_EQ(0u, engine.sourceTerminals.OccupiedCount());
        }
}

TEST(VoiceLimit, WithdrawingAQueueClaimPreservesEveryEarlierStartAndTheOrderOfLiveSources) {
    // Two real seats are occupied. A third source exercises the case
    // where a veto leaves more pressure origins than pending starts.
    const auto kind = Mode::SequenceQueue;
    for (unsigned seats : {2u, 3u}) for (unsigned rank = 0; rank < seats; ++rank)
        for (bool two : {false, true}) for (bool afterEndBlock : {false, true}) {
            SCOPED_TRACE(::testing::Message() << seats << '/' << rank << '/' << two << '/' << afterEndBlock);
            harkentest::Capture control;
            for (unsigned order : {0u, 1u, 2u}) {
                SCOPED_TRACE(order);
                auto config = ManagedConfig(seats);
                config.maxParkedVoices = 10;
                config.voiceStealPolicy = 1;
                Mix mix(config);
                ASSERT_EQ(VN_OK, mix.InitResult());
                // The warm engine has a shorter scheduling lookahead. Check
                // the observed end against the diagnostics in both setups.
                const unsigned queueStart = seats == 2 ? 2048 : 1024;
                const auto end = queueStart + 6000;
                const auto delay = [&](unsigned extra) {
                    return (end - 4096ull + (afterEndBlock ? 256 : 0) + extra) * 1000000000 / 48000;
                };
                ASSERT_EQ(VN_OK, ActivateFiles({SharedInit(), Multiple({{}, {rejectOne}}, 6000, &kind),
                    QueueCompanion({4, {}, .0625f, false, 48000, 300000000}),
                    QueueCompanion({5, {}, .125f, false, 48000, delay(32)}),
                    QueueCompanion({6, {rejectOne}, .5f, false, 48000, delay(16)}),
                    QueueCompanion({7, {}, .03125f})}));
                const auto other = seats == 3 ? mix.Post(7) : Firing{};
                if (other) mix.Pump(6);
                const auto queue = mix.Post();
                const auto lead = mix.Pump(12);
                ASSERT_EQ(queueStart, std::find_if(lead.left.begin(), lead.left.end(),
                    [](float sample) { return sample >= .265625f; }) - lead.left.begin());

                auto& engine = *mix.Engine();
                std::array<VnVoiceHandle, 3> sources{};
                engine.ledger.ForEachResource([&](auto id, auto...) {
                    const auto* voice = engine.voices.Resolve(id);
                    if (!voice || !voice->authoredVoice.order) return;
                    const auto sound = voice->authoredVoice.sound;
                    if (sound == Sound()) sources[rank] = id;
                    if (sound == Sound(2)) sources[rank == 0 ? 1 : 0] = id;
                    if (sound == Sound(7)) sources[rank == 2 ? 1 : 2] = id;
                });
                for (unsigned i = 0; i < seats; ++i) {
                    ASSERT_NE(0u, sources[i]);
                    engine.params.SetAttenuationSlot(sources[i], harken::kTargetVoiceVolume, -3.f * (seats - i));
                }
                ASSERT_EQ(VN_OK, Vn_Update());
                auto veto = order == 1 ? mix.Post(6) : Firing{};
                const auto first = mix.Post(4);
                if (order == 2) veto = mix.Post(6);
                const auto second = two ? mix.Post(4) : Firing{};
                if (two) ASSERT_NE(first, second);
                const auto later = mix.Post(5);
                const auto output = mix.Pump(79);
                if (order == 0) control = output;
                EXPECT_TRUE(control.left == output.left && control.right == output.right);
                EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(first).state);
                if (second) EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(second).state);
                if (two && seats == 2) EXPECT_EQ(VN_ACTION_TERMINAL_CAPACITY, mix.Info(later).terminalReason);
                else EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(later).state);
                const auto events = mix.Drain();
                ASSERT_EQ(veto ? 2u : 1u, events.size());
                EXPECT_EQ(Sound(1), events.front().soundId);
                EXPECT_EQ(end % 256, events.front().offsetFrames);
                if (veto) {
                    EXPECT_EQ(Sound(6), events.back().soundId);
                    EXPECT_EQ(events.front().blockIndex + unsigned(afterEndBlock), events.back().blockIndex);
                    EXPECT_EQ(128u, events.back().offsetFrames);
                    mix.Release(veto);
                }
                ASSERT_EQ(VN_OK, Vn_StopAll(0));
                mix.Pump(32);
                for (auto handle : {queue, other, first, second, later}) if (handle) mix.Release(handle, false);
                EXPECT_EQ(0u, engine.voices.ActiveCount());
                EXPECT_EQ(0u, engine.voices.ReservedVirtualCount());
                EXPECT_EQ(0u, engine.sourceTerminals.OccupiedCount());
                EXPECT_TRUE(mix.Drain().empty());
            }
        }
}

TEST(VoiceLimit, ColdQueueFirstHandoffMatchesSerialAfterReinitialization) {
    // The first 6000-frame successor crosses block 28, including the lead-in.
    constexpr unsigned blocks = 32, frames = 256, emitters = 128;
    const auto queue = Mode::SequenceQueue;
    const Node node{outer, 1, 1};
    std::array<std::array<float, frames * 2>, blocks> reference{};
    for (unsigned workers : {0u, 2u, 4u}) {
        SCOPED_TRACE(workers);
        auto config = ManagedConfig(256);
        config.commandQueueDepth = 8192;
        config.notificationQueueDepth = 8192;
        config.maxParkedVoices = 512;
        config.scheduleLeadBlocks = 4;
        config.maxTransactionSpanFrames = 8192;
        config.scheduleHorizonFrames = 32768;
        config.maxControlCommandsPerQuantum = 8192;
        config.renderWorkerCount = workers;
        Mix mix(config);
        ASSERT_EQ(VN_OK, mix.InitResult());
        ASSERT_EQ(VN_OK, ActivateFiles({SharedInit(256),
            Multiple({{node}, {node}, {node}}, 6000, &queue, 0, false, QueueSetup::Single, 1.f / 1024)}));
        for (unsigned i = 0; i < emitters; ++i) {
            VnEmitterHandle emitter{};
            ASSERT_EQ(VN_OK, Vn_CreateEmitter(&emitter));
            ASSERT_NE(0u, mix.Post(0, emitter));
        }
        auto& engine = *mix.Engine();
        for (unsigned block = 0; block < blocks; ++block) {
            SCOPED_TRACE(block);
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            for (;;) {
                engine.nullBackend.Pump(1);
                const auto* pcm = engine.nullBackend.LastBlock();
                const auto rendered = engine.mixer.BlocksRendered();
                if (rendered == block) {
                    ASSERT_NE(0u, workers);
                    ASSERT_TRUE(std::all_of(pcm, pcm + frames * 2, [](float x) { return x == 0; }));
                    ASSERT_LT(std::chrono::steady_clock::now(), end);
                    std::this_thread::yield();
                    continue;
                }
                ASSERT_EQ(block + 1, rendered);
                auto& expected = reference[block];
                if (workers == 0) std::copy_n(pcm, expected.size(), expected.begin());
                else ASSERT_TRUE(std::equal(expected.begin(), expected.end(), pcm));
                break;
            }
            ASSERT_EQ(VN_OK, Vn_Update());
        }
        ASSERT_GT(reference[5].front(), 0.f);
        ASSERT_GT(reference[28].back(), reference[27].back());
        ASSERT_TRUE(std::all_of(reference[28].begin(), reference[28].end(),
                                [](float x) { return x > 0; }));
    }
}

TEST(VoiceLimit, SimultaneousQueueExitsCannotAssignTheSameFreeSeatTwice) {
    // One successor starts with a granted seat, the other is provisional.
    // Both hit the same reject pool, releasing one free seat at the seam.
    const auto kind = Mode::SequenceQueue;
    for (unsigned liveRank : {1u, 2u}) {
        harkentest::Capture reference;
        for (bool insert : {false, true}) {
            SCOPED_TRACE(::testing::Message() << liveRank << '/' << insert);
            auto config = ManagedConfig(4);
            config.maxParkedVoices = 16;
            config.voiceStealPolicy = 1;
            Mix mix(config);
            ASSERT_EQ(VN_OK, mix.InitResult());
            const auto at = [](unsigned offset) { return (2928ull + offset) * 1000000000 / 48000; };
            ASSERT_EQ(VN_OK, ActivateFiles({SharedInit(),
                Multiple({{}, {rejectOne}}, 6000, &kind, 0, false, QueueSetup::Parallel),
                QueueCompanion({8, {rejectOne}, .25f}),
                QueueCompanion({4, {}, .0625f, false, 48000, 300000000}),
                QueueCompanion({5, {}, .125f, false, 48000, at(32)}),
                QueueCompanion({6, {rejectOne}, .5f, false, 48000, at(16)}),
                QueueCompanion({7, {}, .03125f, false, 48000, at(33)})}));
            const auto original = mix.Post(8);
            mix.Pump(6);
            const auto queues = mix.Post();
            const auto start = mix.Pump(12);
            ASSERT_EQ(.25f, start.left[1023]);
            ASSERT_EQ(.28125f, start.left[1024]);
            auto& engine = *mix.Engine();
            unsigned successors = 0, granted = 0;
            std::array<VnVoiceHandle, 3> sources{};
            engine.ledger.ForEachResource([&](auto id, auto...) {
                const auto* voice = engine.voices.Resolve(id);
                if (!voice) return;
                const auto sound = voice->authoredVoice.sound;
                if (sound == Sound(1)) {
                    ++successors;
                    if (voice->startSeat == harken::VoiceStartSeat::Granted) ++granted;
                } else if (sound == Sound()) {
                    EXPECT_EQ(6000u, voice->authoredVoice.predictedFrames);
                    sources[sources[0] ? 3 - liveRank : 0] = id;
                } else if (sound == Sound(8)) sources[liveRank] = id;
            });
            ASSERT_EQ(2u, successors);
            ASSERT_EQ(1u, granted);
            for (unsigned i = 0; i < sources.size(); ++i) {
                ASSERT_NE(0u, sources[i]);
                engine.params.SetAttenuationSlot(sources[i], harken::kTargetVoiceVolume, -3.f * (3 - i));
            }
            ASSERT_EQ(VN_OK, Vn_Update());
            auto veto = insert && liveRank == 2 ? mix.Post(6) : Firing{};
            const auto d1 = mix.Post(4);
            if (insert && !veto) veto = mix.Post(6);
            const auto d2 = mix.Post(4);
            ASSERT_NE(d1, d2);
            const auto first = mix.Post(5);
            const auto second = liveRank == 2 ? mix.Post(7) : Firing{};
            const auto out = mix.Pump(79);
            if (!insert) reference = out;
            EXPECT_TRUE(out.left == reference.left && out.right == reference.right);
            constexpr unsigned cut = 7024 + 32 - 12 * 256;
            if (second) {
                EXPECT_GT(out.left[cut], .125f);
                EXPECT_EQ(.15625f, out.left[cut + 1]);
            } else {
                EXPECT_EQ(.125f, out.left[cut]);
            }
            for (auto h : {d1, d2, first, second}) if (h) EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(h).state);
            const auto events = mix.Drain();
            ASSERT_EQ(insert ? 3u : 2u, events.size());
            for (unsigned i : {0u, 1u}) {
                EXPECT_EQ(Sound(1), events[i].soundId);
                EXPECT_EQ(events[0].blockIndex, events[i].blockIndex);
                EXPECT_EQ(112u, events[i].offsetFrames);
            }
            if (insert) {
                EXPECT_EQ(Sound(6), events[2].soundId);
                EXPECT_EQ(events[0].blockIndex, events[2].blockIndex);
                EXPECT_EQ(128u, events[2].offsetFrames);
                mix.Release(veto);
            }
            ASSERT_EQ(VN_OK, Vn_StopAll(0));
            mix.Pump(32);
            for (auto h : {original, queues, d1, d2, first, second}) if (h) mix.Release(h, false);
            EXPECT_EQ(0u, engine.voices.ActiveCount());
            EXPECT_EQ(0u, engine.voices.ReservedVirtualCount());
            EXPECT_EQ(0u, engine.sourceTerminals.OccupiedCount());
        }
    }
}

TEST(VoiceLimit, ASecondClaimCannotStealTheFadePromisedToTheFirstWinner) {
    for (unsigned slots : {2u, 3u}) for (bool reversed : {false, true}) {
        SCOPED_TRACE(::testing::Message() << slots << "/" << reversed);
        Mix mix(ManagedConfig(slots));
        ASSERT_EQ(VN_OK, mix.InitResult());
        ASSERT_EQ(VN_OK, Activate(0, {{0, {replaceOne}}, {1, {replaceOne}, .125f}, {2, {}, .25f}}));
        const auto a = mix.Post();
        ASSERT_EQ(.0625f, mix.Pump().left.back());
        const auto first = mix.Post(reversed ? 2 : 1);
        const auto second = mix.Post(reversed ? 1 : 2);
        const auto audio = mix.Pump(12);
        const auto rows = mix.Drain();
        const auto replaces = slots == 3 || !reversed;
        ASSERT_EQ(replaces ? 1u : 0u, rows.size());
        if (replaces) EXPECT_EQ(Sound(), rows.front().soundId);
        EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(first).state);
        if (slots == 2) {
            EXPECT_EQ(VN_ACTION_TERMINAL_CAPACITY, mix.Info(second).terminalReason);
            EXPECT_EQ(reversed ? .3125f : .125f, audio.left.back());
        } else {
            EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(second).state);
            EXPECT_EQ(.375f, audio.left.back());
        }
        if (replaces) {
            const auto peak = *std::max_element(audio.left.begin(), audio.left.end());
            EXPECT_GT(peak, audio.left.back() + .05f);
            EXPECT_LT(peak, audio.left.back() + .0625f);
        }
        EXPECT_EQ(0u, mix.Engine()->ledger.ParkedCount());
        mix.Stop({a, first, second});
    }
}

TEST(VoiceLimit, RealResourceFailureInAnAuthoredGroupCannotStrandTheFiring) {
    for (bool queue : {false, true}) {
        SCOPED_TRACE(queue);
        Mix mix(Config(1));
        ASSERT_EQ(VN_OK, mix.InitResult());
        const auto mode = Mode::SequenceQueue;
        ASSERT_EQ(VN_OK, ActivateFiles({SharedInit(),
            Multiple({{}, {}, {}}, 6000, queue ? &mode : nullptr)}));
        const auto firing = mix.Post();
        mix.Pump(260);
        const auto info = mix.Info(firing);
        EXPECT_EQ(VN_ACTION_FIRING_TERMINAL_RETAINED, info.state);
        EXPECT_NE(VN_ACTION_OUTCOME_SUCCEEDED, info.outcome);
        EXPECT_EQ(VN_ACTION_TERMINAL_CAPACITY, info.terminalReason);
        EXPECT_TRUE(mix.Drain().empty());
        mix.Release(firing, false);
        EXPECT_EQ(0u, mix.Engine()->voices.ActiveCount());
    }
}

TEST(VoiceLimit, OnlyAReadyStreamMayDisplaceTheOldSound) {
    for (bool cancel : {false, true}) {
        Mix mix(ManagedConfig(4));
        ASSERT_EQ(VN_OK, mix.InitResult());
        ASSERT_EQ(VN_OK, Activate(1, {{0, {replaceOne}}, {1, {replaceOne}, .125f, true}, {2, {}, .25f}}));
        auto& e = *mix.Engine();
        const auto a = mix.Post();
        EXPECT_EQ(.0625f, mix.Pump(12).left.back());
        const auto old = OnlySource(mix);
        e.streams.SetThrottled(true);
        ASSERT_EQ(VN_OK, e.streams.SyncServe());
        const auto b = mix.Post(1);
        const auto c = mix.Post(2);
        const auto dry = mix.Pump();
        EXPECT_TRUE(std::all_of(dry.left.begin(), dry.left.end(), [](float x) { return x == .0625f; }));
        EXPECT_TRUE(e.voices.HasRender(old));
        EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(b).state);
        const auto before = mix.Drain();
        ASSERT_EQ(1u, before.size());
        EXPECT_EQ(platform, before[0].limitId);
        EXPECT_EQ(Sound(2), before[0].soundId);
        EXPECT_EQ(2u, before[0].order);
        mix.Release(c);
        if (cancel) {
            ASSERT_EQ(VN_OK, Vn_StopActionFiring(b, 0));
        }
        e.streams.SetThrottled(false);
        ASSERT_EQ(VN_OK, e.streams.SyncServe());
        const auto begin = e.mixer.BlocksRendered();
        const auto audio = mix.Pump(20);
        const auto rows = mix.Drain();
        if (cancel) {
            EXPECT_TRUE(rows.empty());
            EXPECT_TRUE(std::all_of(audio.left.begin(), audio.left.end(), [](float x) { return x == .0625f; }));
        } else {
            EXPECT_EQ(.125f, audio.left.back());
            ASSERT_EQ(1u, rows.size());
            EXPECT_EQ(Sound(), rows[0].soundId);
            EXPECT_EQ(1u, rows[0].order);
            EXPECT_EQ(VN_VOICE_LIMIT_STOP_OLDEST, rows[0].behavior);
            const auto onset = std::find_if(audio.left.begin(), audio.left.end(),
                [](float x) { return x != .0625f; });
            EXPECT_EQ((rows[0].blockIndex - begin) * 256 + rows[0].offsetFrames, onset - audio.left.begin());
        }
        mix.Stop({a, b});
        EXPECT_EQ(2u, e.streams.FreeSlotCount());
        EXPECT_EQ(0u, e.sourceTerminals.OccupiedCount());
    }
}

TEST(VoiceLimit, RemovingTheBookCannotExemptAnAlreadyFiledStartFromRenderCapacity) {
    for (bool managed : {false, true}) for (unsigned seats : {1u, 2u}) {
        SCOPED_TRACE(::testing::Message() << managed << "/" << seats);
        auto config = managed ? ManagedConfig(seats) : Config(seats);
        config.voiceStealPolicy = 0;
        Mix mix(config);
        ASSERT_EQ(VN_OK, mix.InitResult());
        auto& pool = mix.Engine()->voices;
        Clip clip{0, {rejectOne}, .03125f, false, 24000, 0, 0};
        const auto init = PackId("Init");
        const Bytes none;
        Handles owners;
        ASSERT_EQ(VN_OK, ActivateFiles({{init, Init(Image(1))}, {clip.Id(), clip.Build()}}, 1, &owners));
        const auto a = mix.Post();
        ASSERT_EQ(.03125f, mix.Pump().left.back());
        const auto original = OnlySource(mix);
        const auto b = mix.Post();
        ASSERT_EQ(2u, pool.OccupiedRenderCount());
        clip.revision = 2;
        ASSERT_EQ(VN_OK, ActivateFiles({{init, Init({})}, {clip.Id(), clip.Build(&none)}}, 2, &owners));
        const auto audio = mix.Pump(12);
        const auto info = mix.Info(b);
        if (seats == 1) {
            EXPECT_EQ(VN_ACTION_FIRING_TERMINAL_RETAINED, info.state);
            EXPECT_EQ(VN_ACTION_TERMINAL_CAPACITY, info.terminalReason);
            EXPECT_TRUE(std::all_of(audio.left.begin(), audio.left.end(), [](float v) { return v == .03125f; }));
        } else {
            EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, info.state);
            EXPECT_EQ(.0625f, audio.left.back());
        }
        EXPECT_EQ(seats, pool.ActiveCount());
        EXPECT_TRUE(pool.HasRender(original));
        EXPECT_TRUE(mix.Drain().empty());
        mix.Stop({a, b});
        const auto fresh = mix.Post();
        EXPECT_EQ(.03125f, mix.Pump().left.back());
        mix.Stop({fresh});
    }
}

TEST(VoiceLimit, LegacyAdmissionCountsHighSlotSurvivorsAfterLimitRemoval) {
    for (bool streamed : {false, true}) {
        SCOPED_TRACE(streamed);
        auto cfg = Config(2);
        cfg.maxStreams = 4;
        Mix mix(cfg);
        ASSERT_EQ(VN_OK, mix.InitResult());
        auto& engine = *mix.Engine();
        auto& pool = engine.voices;
        Clip base{0, {rejectOne}, .03125f, false, 24000, 0, 0};
        Clip extra{1, {}, .125f, streamed, 24000, 0, 0};
        const auto init = PackId("Init");
        const Bytes none;
        Handles owners;
        ASSERT_EQ(VN_OK, ActivateFiles({{init, Init(Image(0))}, {base.Id(), base.Build()},
            {extra.Id(), extra.Build()}}, 1, &owners));
        const auto a = mix.Post();
        ASSERT_EQ(.03125f, mix.Pump().left.back());
        const auto b = mix.Post();
        const auto c = mix.Post(1);
        ASSERT_EQ(.15625f, mix.Pump(16).left.back());
        const auto rows = mix.Drain();
        ASSERT_EQ(1u, rows.size());
        ASSERT_EQ(VN_VOICE_LIMIT_REJECT_NEW, rows[0].behavior);
        mix.Release(b);
        bool high = false;
        engine.ledger.ForEachResource([&](auto handle, auto...) {
            high |= static_cast<std::uint32_t>(handle) >= pool.RenderCapacity();
        });
        ASSERT_TRUE(high);
        base.revision = extra.revision = 2;
        ASSERT_EQ(VN_OK, ActivateFiles({{init, Init({})}, {base.Id(), base.Build(&none)},
            {extra.Id(), extra.Build(&none)}}, 2, &owners));
        VnPostActionDesc post{sizeof(post)};
        post.actionId = Action(1);
        Firing d{};
        EXPECT_FALSE(pool.HasFreeRender());
        EXPECT_EQ(0u, pool.AvailableSlotCount());
        EXPECT_FALSE(pool.HasFreeSlot());
        EXPECT_EQ(VN_NO_VOICE, pool.CheckCapacityForPlay());
        std::uint32_t generation{};
        EXPECT_FALSE(pool.FreeSlotGeneration(1, &generation));
        EXPECT_EQ(VN_NO_VOICE, Vn_PostAction(&post, &d));
        EXPECT_EQ(0u, d);
        const auto samples = mix.Pump(16);
        EXPECT_TRUE(std::all_of(samples.left.begin(), samples.left.end(), [](float v) { return v == .15625f; }));
        EXPECT_EQ(2u, pool.ActiveCount());
        EXPECT_FALSE(pool.HasFreeRender());
        EXPECT_TRUE(mix.Drain().empty());
        if (d) {
            mix.Stop({a, c, d});
            continue;
        }
        ASSERT_EQ(VN_OK, Vn_StopActionFiring(a, 0));
        ASSERT_EQ(.125f, mix.Pump(8).left.back());
        mix.Release(a, false);
        EXPECT_EQ(1u, pool.AvailableSlotCount());
        EXPECT_TRUE(pool.HasFreeRender());
        const auto successor = mix.Post(1);
        EXPECT_EQ(.25f, mix.Pump(16).left.back());
        EXPECT_EQ(2u, pool.ActiveCount());
        mix.Stop({c, successor});
        EXPECT_EQ(4u, engine.streams.FreeSlotCount());
    }
}

TEST(VoiceLimit, VetoedPressureGrantDoesNotBlockAnIndependentSameBlockStart) {
    for (bool streamed : {false, true}) for (bool delayed : {false, true}) {
        std::vector<float> left, right;
        for (auto mode : {0u, 1u, 2u}) {
            SCOPED_TRACE(::testing::Message() << streamed << "/" << delayed << "/" << mode);
            Mix mix(ManagedConfig(1));
            ASSERT_EQ(VN_OK, mix.InitResult());
            const auto rule = mode == 2 ? replaceOne : rejectOne;
            ASSERT_EQ(VN_OK, Activate(0, {{0, {rule}, .03125f, streamed},
                {1, {rule}, .0625f, false, 48000, delayed ? 1000000u : 0u},
                {2, {}, .25f, false, 48000, delayed ? 3000000u : 0u}}));
            const auto a = mix.Post();
            ASSERT_EQ(.03125f, mix.Pump(12).left.back());
            const auto source = OnlySource(mix);
            const auto b = mode ? mix.Post(1) : Firing{};
            const auto c = mix.Post(2);
            const auto audio = mix.Pump(12);
            auto& pool = mix.Engine()->voices;
            EXPECT_TRUE(pool.IsVirtual(source));
            EXPECT_EQ(1u, pool.ActiveCount());
            EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(c).state);
            ASSERT_EQ(.25f, audio.left.back());
            const auto onset = std::find(audio.left.begin(), audio.left.end(), .25f);
            EXPECT_EQ(delayed ? 144u : 0u, (onset - audio.left.begin()) % 256);
            EXPECT_TRUE(std::all_of(audio.left.begin(), onset, [](float v) { return v == .03125f; }));
            const auto events = mix.Drain();
            ASSERT_EQ(mode == 1 ? 1u : 0u, events.size());
            if (!mode) {
                left = audio.left;
                right = audio.right;
            } else {
                EXPECT_TRUE(left == audio.left && right == audio.right);
                if (mode == 1) {
                    EXPECT_EQ(Sound(1), events[0].soundId);
                    EXPECT_EQ(delayed ? 48u : 0u, events[0].offsetFrames);
                } else {
                    EXPECT_EQ(VN_ACTION_TERMINAL_CAPACITY, mix.Info(b).terminalReason);
                }
                mix.Release(b, mode == 1);
            }
            EXPECT_EQ(VN_OK, Vn_StopActionFiring(c, 0));
            EXPECT_EQ(.03125f, mix.Pump(24).left.back());
            EXPECT_TRUE(pool.HasRender(source));
            mix.Release(c, false);
            mix.Stop({a});
            EXPECT_EQ(2u, mix.Engine()->streams.FreeSlotCount());
        }
    }
}

TEST(VoiceLimit, RetryingPressureUsesTheFirstEligibleGrantOnlyOnce) {
    for (auto policy : {1u, 2u}) for (auto winners : {1u, 2u, 3u}) {
        SCOPED_TRACE(::testing::Message() << policy << "/" << winners);
        auto config = ManagedConfig(2);
        config.voiceStealPolicy = policy;
        Mix mix(config);
        ASSERT_EQ(VN_OK, mix.InitResult());
        ASSERT_EQ(VN_OK, Activate(0, {{0, {rejectOne}, .03125f}, {1, {}, .0625f},
                                      {2, {rejectOne}, .125f}, {3, {}, .25f}}));
        const auto first = mix.Post();
        ASSERT_EQ(.03125f, mix.Pump().left.back());
        const auto source = OnlySource(mix);
        const auto second = mix.Post(1);
        ASSERT_EQ(.09375f, mix.Pump().left.back());
        const auto denied = mix.Post(2);
        const auto c = mix.Post(3);
        const auto d = winners > 1 ? mix.Post(3) : Firing{};
        const auto extra = winners > 2 ? mix.Post(3) : Firing{};
        const auto output = mix.Pump().left;
        const auto events = mix.Drain();
        ASSERT_EQ(1u, events.size());
        EXPECT_EQ(Sound(2), events[0].soundId);
        mix.Release(denied);
        auto& e = *mix.Engine();
        EXPECT_TRUE(e.voices.IsVirtual(source));
        EXPECT_EQ(std::min(winners, 2u), e.ledger.ParkedCount());
        EXPECT_EQ(2u, e.voices.ActiveCount());
        EXPECT_EQ(winners == 1 ? .3125f : .5f, output.back());
        EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(c).state);
        if (d) EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(d).state);
        if (extra) {
            EXPECT_EQ(VN_ACTION_TERMINAL_CAPACITY, mix.Info(extra).terminalReason);
            mix.Release(extra, false);
        }
        EXPECT_EQ(VN_OK, Vn_StopActionFiring(c, 0));
        if (d) EXPECT_EQ(VN_OK, Vn_StopActionFiring(d, 0));
        EXPECT_EQ(.09375f, mix.Pump(16).left.back());
        EXPECT_TRUE(e.voices.HasRender(source));
        EXPECT_EQ(0u, e.ledger.ParkedCount());
        mix.Release(c, false);
        if (d) mix.Release(d, false);
        mix.Stop({first, second});
    }
}

TEST(VoiceLimit, ReplacementCanYieldAnotherSourceRegardlessOfRejectedOrCancelledSiblings) {
    for (auto policy : {1u, 2u}) for (bool stream : {false, true}) {
        std::vector<float> left, right;
        for (auto mode : {0u, 1u, 2u, 3u}) {
            SCOPED_TRACE(::testing::Message() << policy << "/" << stream << "/" << mode);
            auto config = ManagedConfig(2);
            config.voiceStealPolicy = policy;
            Mix mix(config);
            ASSERT_EQ(VN_OK, mix.InitResult());
            ASSERT_EQ(VN_OK, Activate(2, {{0, {replaceOne}, .03125f}, {1, {}, .0625f, stream},
                                          {2, {}, .125f}, {3, {replaceOne}, .25f}}));
            const auto a = mix.Post();
            ASSERT_EQ(.03125f, mix.Pump().left.back());
            const auto oldest = OnlySource(mix);
            const auto x = mix.Post(1);
            ASSERT_EQ(.09375f, mix.Pump().left.back());

            // A must fade and X must yield. Adding an unrelated request
            // before or after C cannot change the eligible set or the cut.
            auto sibling = mode == 1 ? mix.Post(2) : Firing{};
            const auto c = mix.Post(3);
            if (mode >= 2) sibling = mix.Post(2);
            if (mode == 3) ASSERT_EQ(VN_OK, Vn_StopActionFiring(sibling, 0));
            const auto audio = mix.Pump(24);
            const auto events = mix.Drain();
            const bool rejected = mode == 1 || mode == 2;
            ASSERT_EQ(rejected ? 2u : 1u, events.size());
            const auto& stopped = events[mode == 1 ? 1 : 0];
            EXPECT_EQ(VN_VOICE_LIMIT_STOP_OLDEST, stopped.behavior);
            EXPECT_EQ(oldest, stopped.instance);
            EXPECT_EQ(group, stopped.limitId);
            if (rejected) {
                const auto& denied = events[mode == 1 ? 0 : 1];
                EXPECT_EQ(VN_VOICE_LIMIT_REJECT_NEW, denied.behavior);
                EXPECT_EQ(platform, denied.limitId);
                EXPECT_EQ(Sound(2), denied.soundId);
            }
            EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(c).state);
            EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(x).state);
            EXPECT_GT(audio.left.front(), .28f);
            EXPECT_EQ(.25f, audio.left[255]);
            EXPECT_EQ(.3125f, audio.left.back());
            if (!mode) {
                left = audio.left;
                right = audio.right;
            } else {
                EXPECT_TRUE(left == audio.left && right == audio.right);
                if (!rejected) EXPECT_EQ(VN_ACTION_OUTCOME_CANCELLED, mix.Info(sibling).outcome);
                mix.Release(sibling, rejected);
            }
            EXPECT_EQ(2u, mix.Engine()->voices.ActiveCount());
            EXPECT_EQ(0u, mix.Engine()->ledger.ParkedCount());
            mix.Release(a);
            mix.Stop({x, c});
            EXPECT_EQ(2u, mix.Engine()->streams.FreeSlotCount());
        }
    }
}

TEST(VoiceLimit, OnePressureBudgetSkipsEveryFadeOfATightenedRule) {
    for (bool spare : {false, true}) {
        auto config = ManagedConfig(spare ? 4 : 3);
        config.maxParkedVoices = 1;
        Mix mix(config);
        ASSERT_EQ(VN_OK, mix.InitResult());
        Clip first{0, {}, .03125f}, other{1, {}, .0625f};
        const auto init = PackId("Init");
        Handles owners;
        ASSERT_EQ(VN_OK, ActivateFiles({{init, Init(Image(0))}, {first.Id(), first.Build()},
                                        {other.Id(), other.Build()}}, 1, &owners));
        std::array<Firing, 3> old{};
        for (auto& firing : old) {
            firing = mix.Post();
            mix.Pump(4);
        }
        const auto x = spare ? mix.Post(1) : Firing{};
        const auto baseline = spare ? .15625f : .09375f;
        ASSERT_EQ(baseline, mix.Pump().left.back());
        first.chain = {replaceOne};
        first.revision = 2;
        first.sample = .25f;
        ASSERT_EQ(VN_OK, ActivateFiles({{init, {}}, {first.Id(), first.Build()},
                                        {other.Id(), {}}}, 2, &owners));
        ASSERT_EQ(baseline, mix.Pump().left.back());
        const auto c = mix.Post();
        const auto audio = mix.Pump(16);
        const auto rows = mix.Drain();
        if (spare) {
            ASSERT_EQ(3u, rows.size());
            for (unsigned i = 0; i < rows.size(); ++i) {
                EXPECT_EQ(i + 1, rows[i].order);
                EXPECT_EQ(VN_VOICE_LIMIT_STOP_OLDEST, rows[i].behavior);
                mix.Release(old[i]);
            }
            EXPECT_GT(audio.left.front(), .34f);
            EXPECT_EQ(.25f, audio.left[255]);
            EXPECT_EQ(.3125f, audio.left.back());
            mix.Stop({x, c});
        } else {
            EXPECT_TRUE(rows.empty());
            EXPECT_EQ(VN_ACTION_TERMINAL_CAPACITY, mix.Info(c).terminalReason);
            EXPECT_TRUE(std::all_of(audio.left.begin(), audio.left.end(),
                                    [baseline](float v) { return v == baseline; }));
            mix.Release(c, false);
            mix.Stop({old[0], old[1], old[2]});
        }
    }
}

#if defined(HARKEN_TEST_VOICE_RELEASE_HOOK)
void FinishBeforeClaim(VnVoiceHandle incumbent) {
    auto& e = *harken::detail::EngineForCurrentOperation();
    EXPECT_TRUE(e.voices.CanYieldRender(incumbent));
    for (unsigned i = 0; i < 12; ++i) e.nullBackend.Pump(1);
    EXPECT_FALSE(e.voices.IsAlive(incumbent));
    EXPECT_EQ(0u, e.voices.OccupiedRenderCount());
}

TEST(VoiceLimit, AFinishedIncumbentReleasesItsSeatToTheSamePost) {
    for (bool rollback : {false, true}) {
        SCOPED_TRACE(rollback);
        Mix mix(ManagedConfig(1));
        ASSERT_EQ(VN_OK, mix.InitResult());
        ASSERT_EQ(VN_OK, Activate(0, {{0, {}, .03125f, false, 4096}, {1, {}, .125f}}));
        auto& engine = *mix.Engine();
        const auto first = mix.Post();
        ASSERT_EQ(.03125f, mix.Pump().left.back());
        const auto original = OnlySource(mix);
        ASSERT_TRUE(engine.voices.CanYieldRender(original));
        const auto refusals = engine.voices.NoVoiceCount();
        engine.forceTimelineInheritedStopPreparationRefusalForTest = rollback;
        harken::detail::beforeRenderClaimForTest = FinishBeforeClaim;
        VnPostActionDesc post{sizeof(post)};
        post.actionId = Action(1);
        Firing next{};
        const auto result = Vn_PostAction(&post, &next);
        harken::detail::beforeRenderClaimForTest = nullptr;
        ASSERT_FALSE(engine.voices.IsAlive(original));
        EXPECT_EQ(refusals, engine.voices.NoVoiceCount());
        if (rollback) {
            ASSERT_EQ(VN_BACKPRESSURE, result);
            EXPECT_EQ(0u, next);
            EXPECT_EQ(0u, engine.voices.OccupiedRenderCount());
            next = mix.Post(1);
        } else {
            ASSERT_EQ(VN_OK, result);
        }
        ASSERT_NE(0u, next);
        EXPECT_EQ(1u, engine.voices.OccupiedRenderCount());
        const auto audio = mix.Pump();
        EXPECT_EQ(.125f, audio.left.back());
        EXPECT_EQ(audio.left, audio.right);
        EXPECT_EQ(0u, engine.voices.ReservedVirtualCount());
        mix.Release(first);
        mix.Stop({next});
    }
}

TEST(VoiceLimit, AStaleChoiceWithNoVacancyPreservesEarlierHoldsAndReselectsOnlyEligibleOwners) {
    for (bool alternate : {false, true}) {
        SCOPED_TRACE(alternate);
        auto config = ManagedConfig(alternate ? 3 : 2);
        config.voiceStealPolicy = 2;
        Mix mix(config);
        ASSERT_EQ(VN_OK, mix.InitResult());
        ASSERT_EQ(VN_OK, Activate(0, {{0, {}, .03125f}, {1, {}, .0625f, false, 4096},
            {2, {}, .125f}, {3, {}, .25f, false, 48000, 300000000u}, {4, {}, .5f}}));
        auto& engine = *mix.Engine();
        auto& pool = engine.voices;
        const auto first = mix.Post();
        mix.Pump();
        const auto held = OnlySource(mix);
        const auto shortClip = mix.Post(1);
        const auto other = alternate ? mix.Post(2) : Firing{};
        mix.Pump();
        VnVoiceHandle ending{}, last{};
        engine.ledger.ForEachResource([&](auto id, auto...) {
            if (id == held) return;
            if (pool.Resolve(id)->pcm.frames == 4096) ending = id;
            else last = id;
        });
        const auto refusals = pool.NoVoiceCount();
        Firing delayed{}, next{};
        {
            // The first request holds one owner. The next candidate retires
            // before its sibling consults the same snapshot.
            const harken::VoiceManager::Batch batch(engine.voiceManager);
            delayed = mix.Post(3);
            ASSERT_FALSE(pool.CanYieldRender(held));
            ASSERT_TRUE(pool.CanYieldRender(ending));
            if (alternate) ASSERT_TRUE(pool.CanYieldRender(last));
            for (unsigned i = 0; i < 12; ++i) engine.nullBackend.Pump(1);
            ASSERT_FALSE(pool.IsAlive(ending));
            ASSERT_GE(pool.OccupiedRenderCount(), pool.RenderCapacity());
            next = mix.Post(4);
        }
        ASSERT_NE(0u, next);
        EXPECT_EQ(refusals, pool.NoVoiceCount());
        EXPECT_FALSE(pool.CanYieldRender(held));
        if (alternate) EXPECT_FALSE(pool.CanYieldRender(last));
        EXPECT_EQ(alternate ? .875f : .75f, mix.Pump(52).left.back());
        EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(next).state);
        mix.Release(shortClip);
        if (alternate) mix.Stop({first, other, delayed, next});
        else mix.Stop({first, delayed, next});
    }
}

TEST(VoiceLimit, ADirectStartCanUseTheSeatReleasedDuringItsOwnTransfer) {
    const std::vector<float> pcm(8192, .125f);
    Mix mix(ManagedConfig(1));
    ASSERT_EQ(VN_OK, mix.InitResult());
    ASSERT_EQ(VN_OK, Activate(0, {{0, {}, .03125f, false, 4096}}));
    const auto sound = harkentest::ObjectId(1);
    const auto desc = harkentest::MonoDesc(pcm, 48000);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(sound, &desc));
    auto& engine = *mix.Engine();
    const auto first = mix.Post();
    ASSERT_EQ(.03125f, mix.Pump().left.back());
    const auto original = OnlySource(mix);
    auto play = harkentest::MakePlayDesc(sound);
    play.priority = 255;
    VnVoiceHandle next{};
    const auto refusals = engine.voices.NoVoiceCount();
    harken::detail::beforeRenderClaimForTest = FinishBeforeClaim;
    const auto result = harkentest::PlayRaw(&play, &next);
    harken::detail::beforeRenderClaimForTest = nullptr;
    ASSERT_FALSE(engine.voices.IsAlive(original));
    ASSERT_EQ(VN_OK, result);
    EXPECT_NE(0u, next);
    EXPECT_EQ(refusals, engine.voices.NoVoiceCount());
    EXPECT_GT(mix.Pump().left.back(), 0.f);
    EXPECT_EQ(1u, engine.voices.OccupiedRenderCount());
    mix.Release(first);
    mix.Stop({});
}
#endif

TEST(VoiceLimit, CancelledPrivateGrantCannotHideAnIncumbentOnSameHandleReuse) {
    for (bool throughOwner : {false, true}) {
        SCOPED_TRACE(throughOwner);
        Mix mix(ManagedConfig(1));
        ASSERT_EQ(VN_OK, mix.InitResult());
        ASSERT_EQ(VN_OK, Activate(0, {{0, {}, .03125f}}));
        const auto a = mix.Post();
        ASSERT_EQ(.03125f, mix.Pump().left.back());
        const auto old = OnlySource(mix);
        auto& pool = mix.Engine()->voices;
        const auto pcm = pool.Resolve(old)->pcm;
        const auto prepare = [&](VnVoiceHandle& handle) {
            return pool.Play(pcm, 0.f, 1., 0, false, 0, 0, 0,
                harken::ResolvePanGains(mix.Engine()->config.mixChannelLayout, 0.f),
                0, pcm.frames, 1, harken::ResampleProfile::LegacyCompatibility,
                &handle, 1, UINT32_MAX, 0, true, 0.f, 1.f, true, true, {}, {0, true});
        };
        harken::VoicePool::PreparedCommitInput claim{};
        ASSERT_EQ(VN_OK, prepare(claim.renderHandle));
        pool.Resolve(claim.renderHandle)->authoredVoice.sound = Sound();
        ASSERT_TRUE(pool.GrantPreparedRender(claim.renderHandle, {old}));
        ASSERT_FALSE(pool.CanYieldRender(old));
        ASSERT_TRUE(pool.CaptureReleaseObserver(claim.renderHandle, &claim.originalRelease));
        harken::VoicePool::OriginalVoiceOwner owner;
        if (throughOwner) {
            ASSERT_TRUE(pool.CapturePreparedRoutingV1(claim.renderHandle, &claim.routing));
            harken::VoicePool::PreparedCommitProof proof;
            ASSERT_TRUE(pool.ProvePreparedCommit(claim, &proof));
            ASSERT_TRUE(pool.IssueOriginalVoiceOwner(proof, &owner));
            proof.Release();
            ASSERT_TRUE(pool.CancelOriginalPreparedVoice(owner));
        } else {
            ASSERT_TRUE(pool.CancelPreparedVoice(claim.renderHandle));
        }
        ASSERT_TRUE(pool.ReleaseObserved(claim.originalRelease));
        ASSERT_TRUE(pool.CanYieldRender(old));

        // Private cancellation advances the release sequence, not the handle.
        VnVoiceHandle reused{};
        ASSERT_EQ(VN_OK, prepare(reused));
        ASSERT_EQ(claim.renderHandle, reused);
        harken::VoiceReleaseObserver next{};
        ASSERT_TRUE(pool.CaptureReleaseObserver(reused, &next));
        EXPECT_EQ(claim.originalRelease.targetSequence + 1, next.targetSequence);
        EXPECT_TRUE(pool.CanYieldRender(old));
        pool.Resolve(reused)->authoredVoice.sound = Sound();
        const bool granted = pool.GrantPreparedRender(reused, {old});
        EXPECT_TRUE(granted);
        if (throughOwner) {
            EXPECT_TRUE(pool.CancelOriginalPreparedVoice(owner));
            EXPECT_FALSE(pool.ReleaseObserved(next));
            EXPECT_FALSE(pool.CanYieldRender(old));
        }
        ASSERT_TRUE(pool.CancelPreparedVoice(reused));
        EXPECT_TRUE(pool.ReleaseObserved(next));
        EXPECT_TRUE(pool.CanYieldRender(old));
        EXPECT_EQ(.03125f, mix.Pump().left.back());
        mix.Stop({a});
    }
}

TEST(VoiceLimit, UnpublishedStartFailureReturnsPressureToTheNextAction) {
    for (bool stream : {false, true}) {
        SCOPED_TRACE(stream);
        Mix mix(ManagedConfig(1));
        ASSERT_EQ(VN_OK, mix.InitResult());
        ASSERT_EQ(VN_OK, Activate(0, {{0, {}, .03125f, stream}, {1, {}, .125f}, {2, {}, .25f}}));
        const auto a = mix.Post();
        ASSERT_EQ(.03125f, mix.Pump(12).left.back());
        const auto old = OnlySource(mix);
        auto& engine = *mix.Engine();
        VnPostActionDesc post{sizeof(post)};
        post.actionId = Action(1);
        Firing b{};
        engine.forceTimelineInheritedStopPreparationRefusalForTest = true;
        ASSERT_EQ(VN_BACKPRESSURE, Vn_PostAction(&post, &b));
        EXPECT_FALSE(engine.forceTimelineInheritedStopPreparationRefusalForTest);
        EXPECT_EQ(0u, b);
        ASSERT_EQ(old, OnlySource(mix));

        const auto c = mix.Post(2);
        const auto audio = mix.Pump(12);
        EXPECT_TRUE(std::all_of(audio.left.begin(), audio.left.end(), [](float v) { return v == .25f; }));
        EXPECT_EQ(audio.left, audio.right);
        EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(c).state);
        EXPECT_TRUE(engine.voices.IsVirtual(old));
        EXPECT_TRUE(mix.Drain().empty());
        EXPECT_EQ(VN_OK, Vn_StopActionFiring(c, 0));
        EXPECT_EQ(.03125f, mix.Pump(24).left.back());
        EXPECT_TRUE(engine.voices.HasRender(old));
        mix.Release(c, false);
        mix.Stop({a});
        EXPECT_EQ(2u, engine.streams.FreeSlotCount());
    }
}

TEST(VoiceLimit, AFailedLaterRequestCannotRerankAnEarlierLiveOrVacatedReservation) {
    enum class Later { None, FailedPreparation, Rejected, Cancelled };
    for (bool ends : {false, true}) {
        harkentest::Capture control;
        for (auto later : {Later::None, Later::FailedPreparation, Later::Rejected, Later::Cancelled}) {
            SCOPED_TRACE(::testing::Message() << ends << '/' << static_cast<int>(later));
            Mix mix(ManagedConfig(2));
            ASSERT_EQ(VN_OK, mix.InitResult());
            ASSERT_EQ(VN_OK, Activate(0, {{0, {}, .03125f, false, ends ? 8192u : 48000u},
                {1, {rejectOne}, .25f}, {2, {}, .5f, false, 48000, 300000000u}, {3, {rejectOne}, .125f}}));
            auto& engine = *mix.Engine();
            const auto first = mix.Post();
            mix.Pump(8);
            const auto original = OnlySource(mix);
            const auto second = mix.Post(1);
            mix.Pump(4);
            VnVoiceHandle other{};
            engine.ledger.ForEachResource([&](auto id, auto...) { if (id != original) other = id; });
            ASSERT_NE(0u, other);
            const auto delayed = mix.Post(2);
            ASSERT_FALSE(engine.voices.CanYieldRender(original));
            ASSERT_TRUE(engine.voices.CanYieldRender(other));
            mix.Pump(32);
            ASSERT_EQ(!ends, engine.voices.IsAlive(original));

            // Refresh the candidate list at different gains after the first
            // grant. Only the second voice can be offered to this request.
            engine.params.SetAttenuationSlot(other, harken::kTargetVoiceVolume, -8.f);
            ASSERT_EQ(VN_OK, Vn_Update());
            Firing extra{};
            if (later == Later::FailedPreparation) {
                VnPostActionDesc post{sizeof(post)};
                post.actionId = Action(3);
                engine.forceImmediateLaneReservationFailureForTest = true;
                ASSERT_EQ(VN_BACKPRESSURE, Vn_PostAction(&post, &extra));
                ASSERT_EQ(0u, extra);
                ASSERT_FALSE(engine.forceImmediateLaneReservationFailureForTest);
                ASSERT_TRUE(engine.voices.CanYieldRender(other));
            } else if (later != Later::None) {
                extra = mix.Post(3);
                ASSERT_FALSE(engine.voices.CanYieldRender(other));
                if (later == Later::Cancelled) ASSERT_EQ(VN_OK, Vn_StopActionFiring(extra, 0));
            }

            // The immediate lead and the authored delay put the cut at
            // frame 15424. Observe the handoff before the next rebalance.
            auto audio = mix.Pump(28);
            ASSERT_EQ(VN_OK, engine.streams.SyncServe());
            harkentest::PumpAndCapture(&engine, 1, audio);
            EXPECT_FALSE(engine.voices.IsVirtual(other));
            if (!ends) EXPECT_TRUE(engine.voices.IsVirtual(original));
            EXPECT_EQ(2u, engine.voices.OccupiedRenderCount());
            constexpr unsigned cut = 15424 - 32 * 256;
            ASSERT_EQ(29u * 256, audio.left.size());
            ASSERT_EQ(audio.left.size(), audio.right.size());
            EXPECT_NEAR(.5f + .25f * std::pow(10.f, -8.f / 20.f), audio.left[cut], 1e-6f);
            EXPECT_EQ(audio.left[cut], audio.right[cut]);
            if (later == Later::None) control = audio;
            else {
                EXPECT_TRUE(control.left == audio.left);
                EXPECT_TRUE(control.right == audio.right);
            }
            ASSERT_EQ(VN_OK, Vn_Update());
            EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(delayed).state);
            EXPECT_EQ(later == Later::Rejected ? 1u : 0u, mix.Drain().size());
            if (extra) mix.Release(extra, later == Later::Rejected);
            mix.Stop({first, second, delayed});
            EXPECT_EQ(0u, engine.voices.ReservedVirtualCount());
            EXPECT_EQ(0u, engine.sourceTerminals.OccupiedCount());
        }
    }
}

TEST(VoiceLimit, AReservedFadeUsesTheCurrentQuietestAlternateWithOrWithoutALaterVeto) {
    // The original victim needs a real fade. Of the other two voices, the
    // last becomes quieter after the grant and before the scheduled cut.
    enum class Extra { None, AfterGain, BeforeGain, Cancelled };
    for (auto blocks : {0u, 32u, 60u}) {
        // At zero both claims are filed together for the very same sample.
        // Otherwise the extra claim is due immediately, before the fade.
        const auto delay = blocks ? 0u : 300000000u;
        harkentest::Capture control;
        for (auto mode : {Extra::None, Extra::AfterGain, Extra::BeforeGain, Extra::Cancelled}) {
            SCOPED_TRACE(::testing::Message() << blocks << '/' << static_cast<int>(mode));
            Mix mix(ManagedConfig(3));
            ASSERT_EQ(VN_OK, mix.InitResult());
            ASSERT_EQ(VN_OK, Activate(3, {{0, {replaceOne}, .03125f}, {1, {}, .25f},
                {2, {replaceOne}, .5f, false, 48000, 300000000u}, {3, {}, .125f, false, 48000, delay}, {4, {}, .0625f}}));
            auto& engine = *mix.Engine();
            const auto first = mix.Post();
            mix.Pump(8);
            const auto original = OnlySource(mix);
            const auto second = mix.Post(1);
            mix.Pump(4);
            const auto third = mix.Post(4);
            mix.Pump(4);
            VnVoiceHandle loud{}, quiet{};
            engine.ledger.ForEachResource([&](auto id, auto...) {
                const auto* source = engine.voices.Resolve(id);
                ASSERT_NE(nullptr, source);
                if (source->authoredVoice.sound == Sound(1)) loud = id;
                if (source->authoredVoice.sound == Sound(4)) quiet = id;
            });
            ASSERT_TRUE(loud && quiet);
            const auto delayed = mix.Post(2);
            ASSERT_FALSE(engine.voices.CanYieldRender(original));
            mix.Pump(blocks);
            Firing extra{};
            if (mode == Extra::BeforeGain || mode == Extra::Cancelled) {
                ASSERT_TRUE(engine.voices.CanYieldRender(loud));
                extra = mix.Post(3);
                ASSERT_FALSE(engine.voices.CanYieldRender(loud));
                ASSERT_TRUE(engine.voices.CanYieldRender(quiet));
            }
            engine.params.SetAttenuationSlot(quiet, harken::kTargetVoiceVolume, -8.f);
            ASSERT_EQ(VN_OK, Vn_Update());
            if (mode == Extra::AfterGain) extra = mix.Post(3);
            if (mode == Extra::Cancelled) ASSERT_EQ(VN_OK, Vn_StopActionFiring(extra, 0));
            auto audio = mix.Pump(60 - blocks);
            ASSERT_EQ(VN_OK, engine.streams.SyncServe());
            harkentest::PumpAndCapture(&engine, 1, audio);
            EXPECT_FALSE(engine.voices.IsVirtual(original));
            EXPECT_FALSE(engine.voices.IsVirtual(loud));
            EXPECT_TRUE(engine.voices.IsVirtual(quiet));
            EXPECT_EQ(3u, engine.voices.OccupiedRenderCount());
            constexpr float firstFadeSample = .03125f * 239.f / 240.f;
            const auto cut = 15424 - blocks * 256;
            ASSERT_LT(cut, audio.left.size());
            EXPECT_NEAR(.75f + firstFadeSample, audio.left[cut], 1e-6f);
            EXPECT_EQ(audio.left, audio.right);
            if (!extra) control = audio;
            else EXPECT_TRUE(control.left == audio.left && control.right == audio.right);
            ASSERT_EQ(VN_OK, Vn_Update());
            mix.Pump(12);
            auto events = mix.Drain();
            const bool veto = extra && mode != Extra::Cancelled;
            ASSERT_EQ(veto ? 2u : 1u, events.size());
            auto fade = events.front();
            auto rejected = events.back();
            if (fade.behavior == VN_VOICE_LIMIT_REJECT_NEW) std::swap(fade, rejected);
            EXPECT_EQ(VN_VOICE_LIMIT_STOP_OLDEST, fade.behavior);
            EXPECT_EQ(64u, fade.offsetFrames);
            if (veto) {
                EXPECT_EQ(VN_VOICE_LIMIT_REJECT_NEW, rejected.behavior);
                EXPECT_EQ(rejected.blockIndex + (blocks ? 60 - blocks : 0), fade.blockIndex);
                EXPECT_EQ(blocks ? 0u : 64u, rejected.offsetFrames);
            }
            if (extra) mix.Release(extra, veto);
            mix.Stop({first, second, third, delayed});
        }
    }
}

TEST(VoiceLimit, CancelBeforeFirstCallbackReleasesExactlyOnePressurePlace) {
    for (auto policy : {1u, 2u}) for (bool stream : {false, true}) {
        std::vector<float> left, right;
        for (bool cancel : {false, true}) {
            auto config = ManagedConfig(2);
            config.voiceStealPolicy = policy;
            Mix mix(config);
            ASSERT_EQ(VN_OK, mix.InitResult());
            ASSERT_EQ(VN_OK, Activate(0, {{0, {}, .03125f, stream}, {1, {}, .0625f},
                                          {2, {}, .125f}, {3, {}, .5f, false, 48000, 300000000},
                                          {4, {}, .25f}, {5, {}, .375f}}));
            auto& engine = *mix.Engine();
            const auto a = mix.Post();
            ASSERT_EQ(.03125f, mix.Pump().left.back());
            const auto original = OnlySource(mix);
            const auto x = mix.Post(1);
            ASSERT_EQ(.09375f, mix.Pump().left.back());

            // Compare with the same queue with no cancelled request. The
            // earliest remaining reservation protects the first eligible owner.
            const auto b = cancel ? mix.Post(2) : Firing{};
            const auto future = mix.Post(3);
            const auto c = mix.Post(4);
            const auto d = mix.Post(5);
            if (b) ASSERT_EQ(VN_OK, Vn_StopActionFiring(b, 0));
            const auto audio = mix.Pump(12);
            for (const auto* samples : {&audio.left, &audio.right})
                EXPECT_TRUE(std::all_of(samples->begin(), samples->end(), [](float s) { return s == .28125f; }));
            if (b) {
                EXPECT_EQ(VN_ACTION_OUTCOME_CANCELLED, mix.Info(b).outcome);
                EXPECT_TRUE(left == audio.left && right == audio.right);
                mix.Release(b, false);
            } else {
                left = audio.left;
                right = audio.right;
            }
            EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(c).state);
            EXPECT_EQ(VN_ACTION_TERMINAL_CAPACITY, mix.Info(d).terminalReason);
            EXPECT_EQ(1u, engine.ledger.ParkedCount());
            EXPECT_FALSE(engine.voices.IsVirtual(original));
            EXPECT_FALSE(engine.voices.CanYieldRender(original));
            EXPECT_EQ(2u, engine.voices.ReservedVirtualCount());
            EXPECT_TRUE(mix.Drain().empty());
            mix.Release(d, false);
            EXPECT_EQ(VN_OK, Vn_StopActionFiring(future, 0));
            EXPECT_EQ(VN_OK, Vn_StopActionFiring(c, 0));
            EXPECT_EQ(.09375f, mix.Pump(24).left.back());
            EXPECT_TRUE(engine.voices.HasRender(original));
            // The physical seat returns before the firing's timeline fence.
            const auto rest = mix.Pump(40);
            for (const auto* samples : {&rest.left, &rest.right})
                EXPECT_TRUE(std::all_of(samples->begin(), samples->end(), [](float s) { return s == .09375f; }));
            EXPECT_EQ(VN_ACTION_OUTCOME_CANCELLED, mix.Info(future).outcome);
            mix.Release(future, false);
            mix.Release(c, false);
            mix.Stop({a, x});
            EXPECT_EQ(2u, engine.streams.FreeSlotCount());
        }
    }
}

TEST(VoiceLimit, UnusedPressurePlaceFollowsThePendingStartToItsOwnCut) {
    for (bool stream : {false, true}) {
        std::vector<float> left, right;
        for (auto mode : {0u, 1u, 2u, 3u}) {
            Mix mix(ManagedConfig());
            ASSERT_EQ(VN_OK, mix.InitResult());
            const auto rule = mode == 3 ? replaceOne : rejectOne;
            ASSERT_EQ(VN_OK, Activate(0, {{0, {rule}, .03125f}, {1, {rule}, .125f},
                                          {2, {}, .25f, stream, 48000, 3000000}}));
            const auto a = mix.Post();
            ASSERT_EQ(.03125f, mix.Pump().left.back());
            const auto old = OnlySource(mix);
            const auto b = mode ? mix.Post(1) : Firing{};
            const auto c = mix.Post(2);
            if (mode == 1) ASSERT_EQ(VN_OK, Vn_StopActionFiring(b, 0));
            const auto audio = mix.Pump(16);
            const auto cut = std::find(audio.left.begin(), audio.left.end(), .25f);
            ASSERT_NE(audio.left.end(), cut);
            EXPECT_EQ(144, (cut - audio.left.begin()) % 256);
            EXPECT_TRUE(std::all_of(audio.left.begin(), cut, [](float s) { return s == .03125f; }));
            EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(c).state);
            EXPECT_TRUE(mix.Engine()->voices.IsVirtual(old));
            EXPECT_EQ(mode == 2 ? 1u : 0u, mix.Drain().size());
            if (!mode) {
                left = audio.left;
                right = audio.right;
            } else {
                EXPECT_TRUE(left == audio.left && right == audio.right);
                if (mode == 1) EXPECT_EQ(VN_ACTION_OUTCOME_CANCELLED, mix.Info(b).outcome);
                if (mode == 3) EXPECT_EQ(VN_ACTION_TERMINAL_CAPACITY, mix.Info(b).terminalReason);
                mix.Release(b, mode == 2);
            }
            ASSERT_EQ(VN_OK, Vn_StopActionFiring(c, 0));
            EXPECT_EQ(.03125f, mix.Pump().left.back());
            EXPECT_TRUE(mix.Engine()->voices.HasRender(old));
            mix.Release(c, false);
            mix.Stop({a});
            EXPECT_EQ(2u, mix.Engine()->streams.FreeSlotCount());
        }
    }
}

TEST(VoiceLimit, APrecedingFailedRequestCannotReverseAnExistingReservation) {
    for (bool delayedFirst : {false, true}) {
        std::vector<float> left, right;
        for (auto mode : {0u, 1u, 2u, 3u}) {
            Mix mix(ManagedConfig());
            ASSERT_EQ(VN_OK, mix.InitResult());
            const auto rule = mode == 3 ? replaceOne : rejectOne;
            ASSERT_EQ(VN_OK, Activate(0, {{0, {rule}, .03125f}, {1, {rule}, .125f},
                                          {2, {}, .25f, false, 48000, 3000000}, {3, {}, .5f}}));
            const auto a = mix.Post();
            ASSERT_EQ(.03125f, mix.Pump().left.back());
            const auto b = mode ? mix.Post(1) : Firing{};
            const auto first = mix.Post(delayedFirst ? 2 : 3);
            const auto second = mix.Post(delayedFirst ? 3 : 2);
            if (mode == 1) ASSERT_EQ(VN_OK, Vn_StopActionFiring(b, 0));
            const auto audio = mix.Pump(16);
            EXPECT_EQ(delayedFirst ? .03125f : .5f, audio.left.front());
            EXPECT_EQ(delayedFirst ? .25f : .5f, audio.left.back());
            EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(first).state);
            EXPECT_EQ(VN_ACTION_TERMINAL_CAPACITY, mix.Info(second).terminalReason);
            EXPECT_EQ(mode == 2 ? 1u : 0u, mix.Drain().size());
            if (!mode) {
                left = audio.left;
                right = audio.right;
            } else {
                EXPECT_TRUE(left == audio.left && right == audio.right);
                mix.Release(b, mode == 2);
            }
            mix.Release(second, false);
            mix.Stop({a, first});
        }
    }
}

TEST(VoiceLimit, EarlierFailedOfferCannotChangeDeferredStopOldestWithAnotherStartWaiting) {
    for (bool deny : {false, true}) for (bool stream : {false, true}) {
        std::vector<float> left, right;
        for (bool interfere : {false, true}) {
            SCOPED_TRACE(::testing::Message() << deny << "/" << stream << "/" << interfere);
            auto config = ManagedConfig(2);
            config.voiceStealPolicy = 2;
            Mix mix(config);
            ASSERT_EQ(VN_OK, mix.InitResult());
            ASSERT_EQ(VN_OK, Activate(deny ? 2 : 0, {{0, {}, .03125f, stream},
                {1, {replaceOne}, .0625f}, {2, {}, .125f}, {3, {replaceOne}, .25f, false, 48000, 3000000},
                {4, {}, .5f, false, 48000, 300000000}}));
            auto& engine = *mix.Engine();
            const auto a = mix.Post();
            ASSERT_EQ(.03125f, mix.Pump(12).left.back());
            const auto oldest = OnlySource(mix);
            const auto x = mix.Post(1);
            ASSERT_EQ(.09375f, mix.Pump(12).left.back());
            VnVoiceHandle victim{};
            engine.ledger.ForEachResource([&](auto id, auto...) { if (id != oldest) victim = id; });
            ASSERT_NE(0u, victim);
            const auto b = interfere ? mix.Post(2) : Firing{};
            const auto c = mix.Post(3);
            const auto future = mix.Post(4);
            if (b && !deny) ASSERT_EQ(VN_OK, Vn_StopActionFiring(b, 0));

            // No physical transfer before the cut. C needs the first
            // origin because the second one must play its entire fade.
            const auto start = engine.mixer.BlocksRendered();
            const auto waiting = mix.Pump(4);
            for (const auto* side : {&waiting.left, &waiting.right})
                EXPECT_TRUE(std::all_of(side->begin(), side->end(), [](float s) { return s == .09375f; }));
            EXPECT_FALSE(engine.voices.IsVirtual(oldest));
            EXPECT_FALSE(engine.voices.IsVirtual(victim));
            EXPECT_EQ(2u, engine.voices.ReservedVirtualCount());
            const auto out = mix.Pump(8);
            const auto events = mix.Drain();
            ASSERT_EQ(b && deny ? 2u : 1u, events.size());
            if (b && deny) {
                EXPECT_EQ(platform, events.front().limitId);
                EXPECT_EQ(VN_VOICE_LIMIT_REJECT_NEW, events.front().behavior);
            }
            EXPECT_EQ(victim, events.back().instance);
            EXPECT_EQ(VN_VOICE_LIMIT_STOP_OLDEST, events.back().behavior);
            EXPECT_EQ(start + 4, events.back().blockIndex);
            EXPECT_EQ(144u, events.back().offsetFrames);
            EXPECT_TRUE(engine.voices.IsVirtual(oldest));
            EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(c).state);
            EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(future).state);
            EXPECT_EQ(.09375f, out.left[143]);
            EXPECT_GT(out.left[144], .31f);
            EXPECT_EQ(.25f, out.left.back());
            if (b) {
                EXPECT_TRUE(left == out.left && right == out.right);
                if (!deny) EXPECT_EQ(VN_ACTION_OUTCOME_CANCELLED, mix.Info(b).outcome);
                mix.Release(b, deny);
            } else {
                left = out.left;
                right = out.right;
            }
            ASSERT_EQ(VN_OK, Vn_StopActionFiring(future, 0));
            ASSERT_EQ(VN_OK, Vn_StopActionFiring(c, 0));
            EXPECT_EQ(.03125f, mix.Pump(64).left.back());
            EXPECT_TRUE(engine.voices.HasRender(oldest));
            EXPECT_EQ(0u, engine.voices.ReservedVirtualCount());
            mix.Release(future, false);
            mix.Release(c, false);
            mix.Release(x);
            mix.Stop({a});
            EXPECT_EQ(2u, engine.streams.FreeSlotCount());
            EXPECT_EQ(0u, engine.sourceTerminals.OccupiedCount());
        }
    }
}

TEST(VoiceLimit, FutureReservationCannotSupplyAnEarlierCutWithNoIndependentCredit) {
    for (bool delayedFirst : {false, true}) for (bool cancel : {false, true}) {
        Mix mix(ManagedConfig());
        ASSERT_EQ(VN_OK, mix.InitResult());
        ASSERT_EQ(VN_OK, Activate(0, {{0, {}, .03125f}, {1, {}, .125f}, {2, {}, .25f},
                                      {3, {}, .5f, false, 48000, 300000000}}));
        const auto a = mix.Post();
        ASSERT_EQ(.03125f, mix.Pump().left.back());
        const auto original = OnlySource(mix);
        const auto b = cancel ? mix.Post(1) : Firing{};
        const auto first = mix.Post(delayedFirst ? 3 : 2);
        const auto second = mix.Post(delayedFirst ? 2 : 3);
        if (b) ASSERT_EQ(VN_OK, Vn_StopActionFiring(b, 0));
        const auto before = mix.Pump(12);
        for (const auto* side : {&before.left, &before.right})
            EXPECT_TRUE(std::all_of(side->begin(), side->end(), [=](float sample) {
                return sample == (delayedFirst ? .03125f : .25f);
            }));
        EXPECT_EQ(1u, mix.Engine()->voices.ReservedVirtualCount());
        EXPECT_EQ(!delayedFirst, mix.Engine()->voices.IsVirtual(original));
        EXPECT_EQ(delayedFirst ? .5f : .25f, mix.Pump(64).left.back());
        EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(first).state);
        EXPECT_EQ(VN_ACTION_TERMINAL_CAPACITY, mix.Info(second).terminalReason);
        EXPECT_TRUE(mix.Drain().empty());
        EXPECT_EQ(1u, mix.Engine()->ledger.ParkedCount());
        ASSERT_EQ(VN_OK, Vn_StopActionFiring(first, 0));
        EXPECT_EQ(.03125f, mix.Pump(24).left.back());
        EXPECT_TRUE(mix.Engine()->voices.HasRender(original));
        if (b) mix.Release(b, false);
        mix.Release(first, false);
        mix.Release(second, false);
        mix.Stop({a});
    }
}

TEST(VoiceLimit, DelayedSeatRemainsReservedIfItsIncumbentEndsBeforeTheCut) {
    // Exercise a granted free seat, a stopped or naturally finished
    // incumbent, and a second incumbent that must overlap a replacement.
    enum class Setup { Free, Stop, Natural, Replacement };
    for (auto setup : {Setup::Free, Setup::Stop, Setup::Natural, Setup::Replacement})
        for (unsigned blocks : {24u, 60u}) for (bool cancel : {false, true}) {
            SCOPED_TRACE(::testing::Message() << static_cast<int>(setup) << '/' << blocks << '/' << cancel);
            const bool replace = setup == Setup::Replacement;
            auto config = ManagedConfig(replace ? 2 : 1);
            config.voiceStealPolicy = 2;
            Mix mix(config);
            ASSERT_EQ(VN_OK, mix.InitResult());
            ASSERT_EQ(VN_OK, Activate(0, {{0, {}, .03125f, false, setup == Setup::Natural ? 5120u : 48000u},
                {1, {replaceOne}, .0625f}, {2, {}, .125f}, {3, {replaceOne}, .25f, false, 48000, 3000000},
                {4, {}, .5f, false, 48000, 300000000}}));
            const auto a = setup == Setup::Free ? Firing{} : mix.Post();
            if (a) ASSERT_EQ(.03125f, mix.Pump(12).left.back());
            const auto x = replace ? mix.Post(1) : Firing{};
            if (x) ASSERT_EQ(.09375f, mix.Pump(12).left.back());
            const auto c = replace ? mix.Post(3) : Firing{};
            const auto future = mix.Post(4);
            mix.Pump(2);
            if (setup == Setup::Stop) ASSERT_EQ(VN_OK, Vn_StopActionFiring(a, 0));
            ASSERT_EQ(replace ? .25f : 0.f, mix.Pump(blocks - 2).left.back());
            if (cancel) ASSERT_EQ(VN_OK, Vn_StopActionFiring(future, 0));
            const auto later = mix.Post(2);
            const auto audio = mix.Pump(80 - blocks);

            // Frame 15424 is 64 frames into block 60. A new arrival may
            // yield the other source, but cannot borrow even that prefix.
            const float prior = replace && cancel ? .25f : 0.f;
            const float base = prior + (cancel || replace ? .125f : 0.f);
            for (const auto* side : {&audio.left, &audio.right}) {
                const auto cut = side->begin() + (15424 - blocks * 256);
                EXPECT_TRUE(std::all_of(side->begin(), cut, [=](float v) { return v == base; }));
                EXPECT_TRUE(std::all_of(cut, side->end(), [=](float v) { return v == base + (cancel ? 0.f : .5f); }));
            }
            if (cancel) EXPECT_EQ(VN_ACTION_OUTCOME_CANCELLED, mix.Info(future).outcome);
            else EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(future).state);
            if (cancel || replace) EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(later).state);
            else EXPECT_EQ(VN_ACTION_TERMINAL_CAPACITY, mix.Info(later).terminalReason);
            const auto events = mix.Drain();
            ASSERT_EQ(replace ? 1u : 0u, events.size());
            if (replace) EXPECT_EQ(Sound(1), events.front().soundId);
            ASSERT_EQ(VN_OK, Vn_StopAll(0));
            mix.Pump(32);
            for (auto h : {a, x, c, future, later}) if (h) mix.Release(h, false);
            EXPECT_EQ(0u, mix.Engine()->voices.ActiveCount());
            EXPECT_EQ(0u, mix.Engine()->voices.ReservedVirtualCount());
            EXPECT_EQ(0u, mix.Engine()->sourceTerminals.OccupiedCount());
        }
}

TEST(VoiceLimit, RejectedReservationIsAvailableOnlyFromItsOwnCut) {
    for (bool before : {false, true}) {
        auto config = ManagedConfig(2);
        config.voiceStealPolicy = 0;
        Mix mix(config);
        ASSERT_EQ(VN_OK, mix.InitResult());
        ASSERT_EQ(VN_OK, Activate(0, {{0, {rejectOne}, .03125f},
            {1, {rejectOne}, .5f, false, 48000, 300000000},
            {2, {}, .125f, false, 48000, before ? 299000000u : 301000000u}}));
        const auto a = mix.Post();
        ASSERT_EQ(.03125f, mix.Pump(12).left.back());
        const auto future = mix.Post(1);
        const auto competitor = mix.Post(2);
        const auto audio = mix.Pump(72);
        for (const auto* side : {&audio.left, &audio.right}) {
            const auto cut = before ? side->end() : side->begin() + 15472;
            EXPECT_TRUE(std::all_of(side->begin(), cut, [](float v) { return v == .03125f; }));
            EXPECT_TRUE(std::all_of(cut, side->end(), [](float v) { return v == .15625f; }));
        }
        const auto events = mix.Drain();
        ASSERT_EQ(1u, events.size());
        EXPECT_EQ(Sound(1), events.front().soundId);
        EXPECT_EQ(64u, events.front().offsetFrames);
        mix.Release(future);
        if (before) EXPECT_EQ(VN_ACTION_TERMINAL_CAPACITY, mix.Info(competitor).terminalReason);
        else EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(competitor).state);
        mix.Stop({a, competitor});
    }
}

TEST(VoiceLimit, VacantSeatReturnsToFirstPendingStartBeforeItsPressureGrantIsReused) {
    for (auto policy : {0u, 2u}) for (auto gap : {0u, 8u}) {
        std::vector<float> control;
        for (unsigned mode : {0u, 1u, 2u}) {
            SCOPED_TRACE(::testing::Message() << policy << '/' << gap << '/' << mode);
            auto config = ManagedConfig(2);
            config.voiceStealPolicy = policy;
            Mix mix(config);
            ASSERT_EQ(VN_OK, mix.InitResult());
            ASSERT_EQ(VN_OK, Activate(0, {{0, {rejectOne}, .03125f}, {1, {rejectOne}, .0625f},
                {2, {}, .125f}, {3, {}, .5f, false, 48000, 300000000}}));
            const auto a = mix.Post();
            ASSERT_EQ(.03125f, mix.Pump(12).left.back());
            const auto b = mode ? mix.Post(1) : Firing{};
            const auto future = mix.Post(3);
            if (mode == 1 && gap) ASSERT_EQ(VN_OK, Vn_StopActionFiring(b, 0));
            mix.Pump(gap);
            const auto later = mix.Post(2);
            if (mode == 1 && !gap) ASSERT_EQ(VN_OK, Vn_StopActionFiring(b, 0));
            const auto audio = mix.Pump(80 - gap);
            if (!mode) control = audio.left;
            EXPECT_TRUE(control == audio.left && control == audio.right);
            EXPECT_EQ(policy ? .125f : .03125f, audio.left.front());
            EXPECT_EQ(policy ? .625f : .53125f, audio.left.back());
            EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(future).state);
            if (policy) EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, mix.Info(later).state);
            else EXPECT_EQ(VN_ACTION_TERMINAL_CAPACITY, mix.Info(later).terminalReason);
            EXPECT_EQ(mode == 2 ? 1u : 0u, mix.Drain().size());
            if (b) mix.Release(b, mode == 2);
            mix.Stop({a, future, later});
        }
    }
}

TEST(VoiceLimit, EquallyRankedNewArrivalCannotDivertAnExistingDelayedGrant) {
    for (bool cancelled : {false, true}) {
        Mix mix(ManagedConfig(2));
        ASSERT_EQ(VN_OK, mix.InitResult());
        ASSERT_EQ(VN_OK, Activate(0, {{0, {}, .03125f}, {1, {}, .0625f},
            {2, {}, .125f, false, 48000, 300000000}, {3, {}, .25f}, {4, {}, .5f, false, 48000, 3000000}}));
        const auto a = mix.Post();
        ASSERT_EQ(.03125f, mix.Pump().left.back());
        const auto b = cancelled ? mix.Post(1) : Firing{};
        const auto c = mix.Post(3);
        if (b) ASSERT_EQ(VN_OK, Vn_StopActionFiring(b, 0));
        ASSERT_EQ(.28125f, mix.Pump().left.back());
        const auto first = mix.Post(4);
        const auto second = mix.Post(2);
        // The first arrival can occupy the lower slot left by b. Both
        // candidates still have identical policy rank at the second cut.
        ASSERT_EQ(.75f, mix.Pump(60).left.back());
        const auto audio = mix.Pump(1);
        for (const auto* side : {&audio.left, &audio.right}) {
            EXPECT_TRUE(std::all_of(side->begin(), side->begin() + 64, [](float s) { return s == .75f; }));
            EXPECT_TRUE(std::all_of(side->begin() + 64, side->end(), [](float s) { return s == .625f; }));
        }
        if (b) mix.Release(b, false);
        mix.Stop({a, c, first, second});
    }
}

} // namespace
