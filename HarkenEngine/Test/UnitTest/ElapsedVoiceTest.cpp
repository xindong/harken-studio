#include "UnitTest/CanonicalPackSetActivate.h"
#include "Common/ObjectIdTestSupport.h"
#include "Common/TestUtil.h"
#include "Common/MusicStreamSource.h"
#include "Common/VorbisFixture.h"
#include "Common/VoiceLimitFixture.h"
#include "Common/PackSoundContent.h"
#include "Engine.h"
#include "harken/core/VariableExecutionFingerprint.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace {
using harkentest::EngineSession;
using harkentest::packsound::RuntimeMediaReferenceFixture;

constexpr VnObjectId project{0x0102030405060708, 0x090a0b0c0d0e0f10};
constexpr VnObjectId action = harkentest::ObjectId(harkentest::packfoundation::kActionBase);
constexpr VnObjectId kSound = harkentest::ObjectId(8300);

std::uint64_t PackId(const std::string& suffix) {
    const auto path = "01234567-89ab-cdef-0123-456789abcdef/" + suffix;
    return harken::Fnv1a64(path.data(), path.size());
}

struct PathSet {
    std::filesystem::path directory;
    std::string init;
    std::string content;

    enum class Binding { None, Pitch, Gain };
    Binding binding;

    explicit PathSet(const char* name, Binding target = Binding::None)
        : directory(std::filesystem::path(HARKEN_TEMP_DIR) / name), binding(target) {
        const bool variable = target != Binding::None;
        using namespace harkentest::packfoundation;
        std::filesystem::create_directories(directory);
        init = (directory / "Init.pack").string();
        content = (directory / "Content.pack").string();
        const auto id = PackId("Init");
        const auto bus = DefaultRuntimeBusFixture();
        ImageBuilder image(HK_PACK_KIND_INIT);
        std::uint64_t size = 0;
        auto partition = PartitionPayload(id, 1, variable ? 1u : 0u, 0, &size, 64, project, bus.triple, kActionBase + 10);
        image.AddEntry(HK_PACK_ENTRY_KIND_PACK_REQUIREMENT_BLOCK, id,
            RequirementPayload(id, 1, 1, 0, size, bus.triple));
        image.AddEntry(HK_PACK_ENTRY_KIND_CANONICAL_DEFINITION_PARTITION, id, std::move(partition));
        if (variable) {
            using namespace harken;
            // The fixture's Init variable accepts both API and authored writes.
            std::uint64_t fingerprint = 0;
            EXPECT_TRUE(ComputeVariableExecutionFingerprintV1(kVariableId, 1, 1, 3,
                -1.f, 1.f, 0.f, nullptr, 0, &fingerprint));
            std::vector<std::uint8_t> policy(kPackBytes<HkPackVariablePolicyHeader> +
                kPackBytes<HkPackVariablePolicyRow> + kPackBytes<HkPackVariableAnchorCount> +
                kPackBytes<HkPackVariableLabelHeader>, 0);
            auto* cursor = policy.data();
            SerializePackRow<HkPackVariablePolicyHeader>(PackVariablePolicyHeader{1}, cursor);
            cursor += kPackBytes<HkPackVariablePolicyHeader>;
            SerializePackRow<HkPackVariablePolicyRow>(PackVariablePolicyRow{kVariableId, 3, fingerprint}, cursor);
            cursor += kPackBytes<HkPackVariablePolicyRow> + kPackBytes<HkPackVariableAnchorCount>;
            SerializePackRow<HkPackVariableLabelHeader>(PackVariableLabelHeader{
                ComputeVariableLabelMappingFingerprintV1(kVariableId, {}), 0}, cursor);
            image.AddEntry(HK_PACK_ENTRY_KIND_VARIABLE_POLICY_OVERLAY, 0, std::move(policy));
        }
        AppendRuntimeBusFixture(&image, bus);
        if (binding == Binding::Gain) {
            image.AddEntry(HK_PACK_ENTRY_KIND_VOICE_LIMITS, VnObjectId{},
                harkentest::limits::Image(1), HK_PACK_VOICE_LIMITS_VINTAGE);
        }
        EXPECT_TRUE(harkentest::WriteBytes(init, image.Build()));
    }

    static std::uint64_t ContentId() { return PackId("action_" + harken::ObjectIdString(action)); }

    VnResult Activate(VnByteSourceDescV1* provider = nullptr) const {
        std::array<VnCanonicalPackSetMemberV2, 2> members{};
        std::array<VnCanonicalPackSetMemberResultV1, 2> results{};
        for (unsigned i = 0; i < members.size(); ++i) {
            auto& row = members[i];
            row.structSize = sizeof(row);
            row.operation = VN_PACK_MEMBER_CONTENT;
            row.source.structSize = sizeof(row.source);
            row.source.packStableId = i ? ContentId() : PackId("Init");
            row.source.packKind = i ? VN_CANONICAL_PACK_SET_MEMBER_CONTENT : VN_CANONICAL_PACK_SET_MEMBER_INIT;
            if (i && provider) {
                row.source.flags = VN_CANONICAL_PACK_SET_MEMBER_BYTE_SOURCE;
                row.source.providerUserData = provider;
            } else {
                row.source.utf8Path = i ? content.c_str() : init.c_str();
            }
            results[i].structSize = sizeof(results[i]);
        }
        VnCanonicalPackSetActivationDescV2 desc{sizeof(desc)};
        desc.setRevision = 1;
        desc.memberCount = desc.outputMemberCapacity = 2;
        desc.memberStructSize = sizeof(members[0]);
        desc.members = members.data();
        desc.outputMemberStructSize = sizeof(results[0]);
        desc.outputMembers = results.data();
        VnCanonicalPackSetActivationReportV1 report{sizeof(report)};
        return Vn_ActivateCanonicalPackSetV2(&desc, &report);
    }
};

std::size_t Audible(const harkentest::Capture& capture) {
    for (std::size_t i = 0; i < capture.left.size(); ++i)
        if (capture.left[i] != 0.f || capture.right[i] != 0.f) return i;
    return capture.left.size();
}

void PumpFiring(harken::Engine* engine, std::uint32_t blocks, harkentest::Capture& capture) {
    for (unsigned i = 0; i < blocks; ++i) {
        ASSERT_EQ(VN_OK, engine->streams.SyncServe());
        harkentest::PumpAndCapture(engine, 1, capture);
        ASSERT_EQ(VN_OK, Vn_Update());
    }
}

struct ElapsedFixture {
    std::vector<float> planar;
    std::vector<std::uint8_t> bytes;
    bool compressed;

    explicit ElapsedFixture(bool encoded, unsigned rate = 48000, unsigned length = 144137,
                            unsigned loopStart = 0, unsigned loopEnd = 0) : compressed(encoded) {
        const auto fixture = harken::test::MakeIndexedStereoFixture(rate, length, loopStart, loopEnd);
        const auto frames = fixture.reference.size() / 2;
        planar.resize(2 * frames);
        for (std::size_t i = 0; i < frames; ++i) {
            planar[i] = fixture.reference[2 * i];
            planar[frames + i] = fixture.reference[2 * i + 1];
        }
        const harken::RuntimeMediaInfo info{rate, 2, compressed
            ? HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT : HK_PACK_SAMPLE_FORMAT_F32_PLANAR, frames, loopStart, loopEnd};
        const std::span<const std::uint8_t> pcm{
            reinterpret_cast<const std::uint8_t*>(planar.data()), planar.size() * sizeof(float)};
        EXPECT_EQ(VN_OK, harken::BuildRuntimeMedia(info, compressed
            ? std::span<const std::uint8_t>(fixture.media) : pcm, bytes));
    }

    void Load(PathSet& set, bool streamed, bool external = false, float db = 0.f,
              unsigned loops = 1, std::uint64_t delayNs = 0) const {
        ASSERT_GE(bytes.size(), sizeof(HkRuntimeMediaHeader));
        RuntimeMediaReferenceFixture ref{harkentest::ObjectId(compressed ? 8352 : 8351), external, streamed, bytes};
        ref.loopCount = loops;
        ref.volumeDb = db;
        ref.delayNs = delayNs;
        if (external) {
            const auto dir = set.directory / "Media";
            std::filesystem::create_directories(dir);
            const auto filename = harken::ObjectIdString(ref.mediaId) + ".smf";
            ASSERT_TRUE(harkentest::WriteBytes(dir / filename, bytes));
        }
        const bool gain = set.binding == PathSet::Binding::Gain;
        auto content = harkentest::packsound::BuildSoundContent(project, action, kSound, PackId("Init"),
            PathSet::ContentId(), 1, streamed, planar, 0, false, 0, nullptr, 0, 0.f, &ref, 0,
            gain ? harkentest::limits::Image(HK_PACK_VOICE_LIMIT_DEFAULT, {{kSound, {}}}) : harkentest::limits::Bytes{});
        if (set.binding != PathSet::Binding::None) {
            auto desc = harkentest::MakeCanonicalVoiceVolumeBindingDesc(harkentest::packfoundation::kVariableId);
            if (!gain) desc.targetId = harken::kTargetVoicePitch;
            desc.curve.points[0].y = 0.f;
            desc.curve.points[1].y = gain ? -90.f : 2400.f;
            desc.curve.handles[0] = harkentest::EndpointHandles(desc.curve.points[0], desc.curve.points[1]);
            harken::PackBindingAttachmentEntry attach{};
            attach.bindingId = harkentest::ObjectId(9183);
            attach.scopeKind = VN_TARGET_SCOPE_VOICE;
            attach.objectId = kSound;
            content = harkentest::WithCanonicalBindingRows(content, attach.bindingId, desc, &attach);
        }
        ASSERT_TRUE(harkentest::WriteBytes(set.content, content));
        ASSERT_EQ(VN_OK, set.Activate());
    }
};

VnConfig ElapsedConfig() {
    auto config = harkentest::MakeNullConfig(1, 256, 48000);
    config.maxTriggerDepth = 2;
    config.prebufferMs = 1;
    config.maxParkedVoices = 1;
    config.maxStreams = 1;
    config.audibilityParkEnabled = 1;
    config.elapsedVoiceParkEnabled = 1;
    config.streamReturnWindowFrames = 8192;
    return config;
}

struct RunningSound {
    VnVoiceHandle raw{};
    VnActionFiringHandle firing{};
    VnVoiceHandle source{};

    VnResult Start(bool direct, float db = 0.f, unsigned loops = 1, float ratio = 1.f) {
        auto play = harkentest::MakePlayDesc(kSound);
        play.volumeDb = db;
        play.loopCount = loops;
        play.pitchRatio = ratio;
        VnPostActionDesc post{sizeof(post)};
        post.actionId = action;
        return direct ? harkentest::PlayRaw(&play, &raw) : Vn_PostAction(&post, &firing);
    }

    void StartAndLocate(harken::Engine* engine, bool direct, harkentest::Capture& audio) {
        ASSERT_EQ(VN_OK, Start(direct));
        PumpFiring(engine, 10, audio);
        engine->ledger.ForEachResource([&](auto id, auto...) { source = id; });
        ASSERT_NE(0u, source);
        ASSERT_TRUE(engine->voices.HasRender(source));
        ASSERT_LT(Audible(audio), audio.left.size());
    }

    void StopAndRelease(harken::Engine* engine) {
        ASSERT_EQ(VN_OK, raw ? Vn_Stop(raw, 0) : Vn_StopActionFiring(firing, 0));
        harkentest::Capture drain;
        PumpFiring(engine, 10, drain);
        if (firing) ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
        EXPECT_FALSE(engine->voices.IsAlive(source));
        EXPECT_EQ(0u, engine->voices.StreamWaitCount());
        EXPECT_EQ(0u, engine->ledger.ParkedCount());
        EXPECT_EQ(0u, engine->voices.ActiveCount());
    }
};

VnConfig LogicalConfig(unsigned logical, unsigned renders = 1) {
    auto config = ElapsedConfig();
    config.maxVoices = renders;
    config.maxParkedVoices = 0;
    config.maxLogicalVoices = logical;
    return config;
}

TEST(DynamicVoice, LogicalCapacityDoesNotReserveDecodersRingsOrReturnSeats) {
    for (bool encoded : {false, true}) {
        const ElapsedFixture signal(encoded);
        for (bool stream : {false, true}) {
            SCOPED_TRACE(::testing::Message() << encoded << "/" << stream);
            EngineSession session(LogicalConfig(2));
            ASSERT_EQ(VN_OK, session.InitResult());
            auto* engine = session.Engine();
            PathSet set("dynamic-quiet-capacity");
            ASSERT_NO_FATAL_FAILURE(signal.Load(set, stream, false, -80.f, 0));
            for (unsigned pass = 0; pass < 3; ++pass) {
                harkentest::Capture audio;
                RunningSound a, b, extra;
                ASSERT_EQ(VN_OK, a.Start(false));
                ASSERT_EQ(VN_OK, b.Start(false));
                PumpFiring(engine, 10, audio);
                ASSERT_EQ(0u, engine->voices.ActiveCount());
                EXPECT_EQ(2u, engine->ledger.ParkedCount());
                EXPECT_EQ(1u, engine->streams.FreeSlotCount());
                EXPECT_EQ(0u, engine->streams.ReservedReturnCount());
                EXPECT_TRUE(engine->voices.HasFreeRender());
                EXPECT_EQ(audio.left.size(), Audible(audio));
                std::vector<VnVoiceHandle> handles;
                engine->ledger.ForEachResource([&](auto id, auto...) { handles.push_back(id); });
                ASSERT_EQ(2u, handles.size());
                for (auto id : handles) {
                    auto* voice = engine->voices.Resolve(id);
                    ASSERT_NE(nullptr, voice);
                    EXPECT_EQ(nullptr, voice->mediaDecoder);
                    EXPECT_EQ(nullptr, voice->streamRing);
                    EXPECT_GT(voice->resampler.SourceFrame(), 0u);
                    EXPECT_TRUE(engine->voices.IsVirtual(id));
                }
                const auto overflow = extra.Start(false);
                if (overflow == VN_OK) {
                    PumpFiring(engine, 6, audio);
                    VnActionFiringInfo info{sizeof(info)};
                    ASSERT_EQ(VN_OK, Vn_QueryActionFiring(extra.firing, &info));
                    EXPECT_EQ(VN_ACTION_FIRING_TERMINAL_RETAINED, info.state);
                    EXPECT_NE(VN_ACTION_OUTCOME_SUCCEEDED, info.outcome);
                    EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(extra.firing));
                } else EXPECT_EQ(VN_NO_VOICE, overflow);
                ASSERT_EQ(VN_OK, Vn_StopAll(0));
                PumpFiring(engine, 10, audio);
                EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(a.firing));
                EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(b.firing));
                for (auto id : handles) EXPECT_FALSE(engine->voices.IsAlive(id));
                EXPECT_EQ(0u, engine->voices.StreamWaitCount());
                EXPECT_EQ(0u, engine->ledger.ParkedCount());
            }
        }
    }
}

TEST(DynamicVoice, OlderLayoutsAndManualBudgetsKeepTheirReservationPolicy) {
    auto config = harkentest::MakeNullConfig();
    config.structSize = offsetof(VnConfig, maxLogicalVoices);
    harken::EngineConfig resolved;
    ASSERT_EQ(VN_OK, harken::ResolveConfig(&config, &resolved));
    EXPECT_FALSE(resolved.dynamicVoiceScheduling);
    EXPECT_FALSE(resolved.audibilityParkEnabled);
    EXPECT_FALSE(resolved.elapsedVoiceParkEnabled);
    EXPECT_EQ(0u, resolved.streamReturnWindowFrames);

    config = harkentest::MakeNullConfig(32);
    ASSERT_EQ(VN_OK, harken::ResolveConfig(&config, &resolved));
    EXPECT_FALSE(resolved.dynamicVoiceScheduling);
    EXPECT_FALSE(resolved.audibilityParkEnabled);

    config = harkentest::MakeNullConfig();
    config.maxLogicalVoices = 128;
    EXPECT_EQ(VN_INVALID_CONFIG, harken::ResolveConfig(&config, &resolved));
}

TEST(DynamicVoice, RealAndVirtualLoopsHaveTheSameSourcePhaseAndDecodedOutputAfterReturn) {
    for (bool encoded : {false, true}) {
        const ElapsedFixture signal(encoded, 48000, 48037, 777, 9795);
        for (bool stream : {false, true}) for (bool automatic : {false, true}) {
            SCOPED_TRACE(::testing::Message() << encoded << "/" << stream << "/" << automatic);
            harkentest::Capture reference;
            PathSet set("dynamic-loop-reference");
            for (bool leave : {false, true}) {
                EngineSession session(automatic ? harkentest::MakeNullConfig(0, 256, 48000) : LogicalConfig(2));
                ASSERT_EQ(VN_OK, session.InitResult());
                auto* engine = session.Engine();
                ASSERT_TRUE(engine->config.dynamicVoiceScheduling);
                if (automatic) {
                    EXPECT_TRUE(engine->config.automaticRenderVoices);
                    EXPECT_EQ(0u, engine->config.maxStreams);
                    EXPECT_EQ(8192u, engine->config.streamReturnWindowFrames);
                }
                ASSERT_NO_FATAL_FAILURE(signal.Load(set, stream, stream, 0.f, 0));
                RunningSound a;
                harkentest::Capture out;
                ASSERT_NO_FATAL_FAILURE(a.StartAndLocate(engine, false, out));
                const auto* voice = engine->voices.Resolve(a.source);
                ASSERT_NE(nullptr, voice);
                const auto before = voice->resampler.SourceFrame();
                if (leave) engine->params.SetAttenuationSlot(a.source, harken::kTargetVoiceVolume, -80.f);
                PumpFiring(engine, 86, out);
                ASSERT_EQ(leave, engine->voices.IsVirtual(a.source));
                if (leave) {
                    EXPECT_EQ(nullptr, voice->mediaDecoder);
                    EXPECT_EQ(nullptr, voice->streamRing);
                    if (!automatic) EXPECT_EQ(1u, engine->streams.FreeSlotCount());
                    engine->params.ClearAttenuationSlot(a.source, harken::kTargetVoiceVolume);
                }
                PumpFiring(engine, 14, out);
                EXPECT_EQ(before + 100 * 256, voice->resampler.SourceFrame());
                ASSERT_TRUE(engine->voices.CanYieldRender(a.source));
                ASSERT_EQ(stream, voice->streamRing != nullptr);
                ASSERT_EQ(!stream && encoded, voice->mediaDecoder != nullptr);
                if (!leave) reference = out;
                else {
                    ASSERT_EQ(reference.left.size(), out.left.size());
                    for (auto i = out.left.size() - 512; i < out.left.size(); ++i) {
                        ASSERT_NEAR(reference.left[i], out.left[i], 0.00001f) << i;
                        ASSERT_NEAR(reference.right[i], out.right[i], 0.00001f) << i;
                    }
                }
                a.StopAndRelease(engine);
            }
        }
    }
}

TEST(DynamicVoice, OrdinarySoundKeepsItsAttackWhenRenderPrecedesTheFirstUpdate) {
    for (bool encoded : {false, true}) for (bool automatic : {true, false}) {
        SCOPED_TRACE(::testing::Message() << encoded << "/" << automatic);
        const ElapsedFixture signal(encoded, 48000, 4096);
        auto config = automatic ? harkentest::MakeNullConfig(0, 1024, 48000) : LogicalConfig(4);
        config.blockFrames = 1024;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = session.Engine();
        PathSet set("ordinary-sound-attack");
        ASSERT_NO_FATAL_FAILURE(signal.Load(set, false));
        auto capture = [&](bool updateFirst, harkentest::Capture& audio) {
            RunningSound sound;
            ASSERT_EQ(VN_OK, sound.Start(false));
            if (updateFirst) ASSERT_EQ(VN_OK, Vn_Update());
            PumpFiring(engine, 8, audio);
            ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(sound.firing));
        };
        harkentest::Capture expected, actual;
        ASSERT_NO_FATAL_FAILURE(capture(false, actual));
        ASSERT_NO_FATAL_FAILURE(capture(true, expected));
        ASSERT_LT(Audible(expected), 1024u);
        EXPECT_EQ(expected.left, actual.left);
        EXPECT_EQ(expected.right, actual.right);
    }
}

TEST(DynamicVoice, VacantSeatsStartEveryResidentTransientAtItsAuthoredFrame) {
    namespace clips = harkentest::limits;
    constexpr unsigned count = 16;
    std::vector<ElapsedFixture> signals;
    for (unsigned i = 0; i < count; ++i)
        signals.emplace_back(true, 32000 + i * 1000, 911 + i * 67);

    for (const auto offset : {0u, 48u}) {
        SCOPED_TRACE(offset);
        std::vector<clips::File> files{{PackId("Init"), clips::Init({})}};
        for (unsigned i = 0; i < count; ++i) {
            const auto id = clips::Clip{i}.Id();
            const auto& signal = signals[i];
            RuntimeMediaReferenceFixture ref{harkentest::ObjectId(18000 + i), false, false, signal.bytes};
            ref.volumeDb = -24.f;
            ref.delayNs = offset ? 1000000u : 0u;
            files.push_back({id, harkentest::packsound::BuildSoundContent(project, clips::Action(i),
                clips::Sound(i), PackId("Init"), id, 1, false, signal.planar, 0, false,
                0, nullptr, 0, 0.f, &ref, i)});
        }

        EngineSession session(LogicalConfig(32, count));
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = session.Engine();
        ASSERT_EQ(VN_OK, clips::ActivateFiles(std::move(files)));
        auto play = [&](unsigned first, unsigned n, unsigned period, harkentest::Capture& audio) {
            std::array<VnActionFiringHandle, count> firings{};
            for (unsigned i = 0; i < n; ++i) {
                VnPostActionDesc post{sizeof(post)};
                post.actionId = clips::Action(first + i);
                ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firings[i]));
            }
            for (unsigned block = 0; block < 24; ++block) {
                if (block % period == 0) ASSERT_EQ(VN_OK, Vn_Update());
                harkentest::PumpAndCapture(engine, 1, audio);
            }
            ASSERT_EQ(VN_OK, Vn_Update());
            for (unsigned i = 0; i < n; ++i) ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(firings[i]));
            EXPECT_EQ(0u, engine->vorbis.states.ActiveBytes());
            EXPECT_EQ(0u, engine->voices.ActiveCount());
            EXPECT_EQ(0u, engine->voices.ReturnTimeouts());
        };

        // Capture a cold pool before the individual reference plays warm it.
        harkentest::Capture cold, reference;
        ASSERT_NO_FATAL_FAILURE(play(0, count, 3, cold));
        reference.left.resize(cold.left.size());
        reference.right.resize(cold.right.size());
        for (unsigned i = 0; i < count; ++i) {
            harkentest::Capture solo;
            ASSERT_NO_FATAL_FAILURE(play(i, 1, 1, solo));
            ASSERT_LT(Audible(solo), solo.left.size());
            ASSERT_EQ(offset, Audible(solo) % 256);
            ASSERT_EQ(reference.left.size(), solo.left.size());
            for (std::size_t f = 0; f < solo.left.size(); ++f) {
                reference.left[f] += solo.left[f];
                reference.right[f] += solo.right[f];
            }
        }
        auto check = [&](const harkentest::Capture& audio) {
            ASSERT_EQ(Audible(reference), Audible(audio));
            ASSERT_EQ(reference.left.size(), audio.left.size());
            for (std::size_t f = 0; f < audio.left.size(); ++f) {
                ASSERT_NEAR(reference.left[f], audio.left[f], 1.e-5f) << f;
                ASSERT_NEAR(reference.right[f], audio.right[f], 1.e-5f) << f;
            }
        };
        check(cold);
        for (unsigned period : {1u, 3u, 4u}) {
            SCOPED_TRACE(period);
            harkentest::Capture warm;
            ASSERT_NO_FATAL_FAILURE(play(0, count, period, warm));
            check(warm);
        }
        EXPECT_EQ(count, engine->voices.HighWaterVoices());
    }
}

TEST(DynamicVoice, QuietBoundStartsLeaveTheSeatAndFirstAudibleLimitAvailable) {
    const ElapsedFixture signal(false);
    for (bool stream : {false, true}) for (bool sameFrame : {false, true}) {
        SCOPED_TRACE(::testing::Message() << stream << "/" << sameFrame);
        EngineSession session(sameFrame ? harkentest::MakeNullConfig(0, 256, 48000) : LogicalConfig(4));
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = session.Engine();
        PathSet set("quiet-gain-binding", PathSet::Binding::Gain);
        ASSERT_NO_FATAL_FAILURE(signal.Load(set, stream, true, 0.f, 0));
        VnEmitterHandle distant{};
        ASSERT_EQ(VN_OK, Vn_CreateEmitter(&distant));
        ASSERT_EQ(VN_OK, Vn_SetEmitterValue(distant, harkentest::packfoundation::kVariableId, 1.f));
        harkentest::Capture quiet;
        if (!sameFrame) PumpFiring(engine, 12, quiet);
        VnPostActionDesc post{sizeof(post)};
        post.actionId = action;
        post.emitter = distant;
        std::array<VnActionFiringHandle, 3> handles{};
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &handles[0]));
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &handles[1]));
        ASSERT_EQ(VN_OK, Vn_Update());
        PumpFiring(engine, 20, quiet);
        EXPECT_EQ(quiet.left.size(), Audible(quiet));
        EXPECT_EQ(0u, engine->voices.ActiveCount());
        post.emitter = 0;
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &handles[2]));
        harkentest::Capture near;
        PumpFiring(engine, 16, near);
        EXPECT_LT(Audible(near), near.left.size());
        EXPECT_EQ(1u, engine->voices.ActiveCount());
        for (auto handle : handles) {
            VnActionFiringInfo info{sizeof(info)};
            ASSERT_EQ(VN_OK, Vn_QueryActionFiring(handle, &info));
            EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, info.state);
        }
        VnVoiceLimitEventV1 events[4]{};
        std::uint32_t count{};
        std::uint64_t dropped{};
        ASSERT_EQ(VN_OK, Vn_DrainVoiceLimitEvents(events, 4, &count, &dropped));
        EXPECT_EQ(0u, count);
        EXPECT_EQ(0u, dropped);
        ASSERT_EQ(VN_OK, Vn_StopAll(0));
        PumpFiring(engine, 12, near);
        for (auto handle : handles) EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(handle));
        EXPECT_EQ(VN_OK, Vn_DestroyEmitter(distant));
    }
}

TEST(DynamicVoice, AutomaticStreamStartsDoNotSpendTheColdReturnBudget) {
    const ElapsedFixture signal(false);
    EngineSession session(harkentest::MakeNullConfig(0, 256, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    PathSet set("automatic-stream-burst");
    ASSERT_NO_FATAL_FAILURE(signal.Load(set, true, true, 0.f, 0));
    std::array<RunningSound, 12> clips{};
    for (auto& clip : clips) ASSERT_EQ(VN_OK, clip.Start(false));
    ASSERT_EQ(VN_OK, Vn_Update());
    // Wait for the file workers without running another control update.
    ASSERT_EQ(VN_OK, engine->streams.SyncServe());
    EXPECT_EQ(clips.size(), engine->streams.StreamHighWater());
    harkentest::Capture audio;
    PumpFiring(engine, 12, audio);
    EXPECT_LT(Audible(audio), audio.left.size());
    ASSERT_EQ(VN_OK, Vn_StopAll(0));
    PumpFiring(engine, 10, audio);
    for (auto& clip : clips) EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(clip.firing));
}

TEST(DynamicVoice, ACompressedBurstPreparesAtMostFourNewDecodersPerCompletedBlock) {
    constexpr unsigned renders = 10;
    const ElapsedFixture signal(true);
    EngineSession session(LogicalConfig(32, renders));
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    PathSet set("dynamic-burst");
    ASSERT_NO_FATAL_FAILURE(signal.Load(set, false, false, 0.f, 0));
    std::array<RunningSound, 24> clips{};
    for (auto& clip : clips) ASSERT_EQ(VN_OK, clip.Start(false));
    harkentest::Capture out;
    ASSERT_EQ(VN_OK, Vn_Update());
    std::vector<VnVoiceHandle> handles;
    engine->ledger.ForEachResource([&](auto id, auto...) { handles.push_back(id); });
    ASSERT_EQ(clips.size(), handles.size());
    for (auto id : handles) engine->params.SetAttenuationSlot(id, harken::kTargetVoiceVolume, -80.f);
    ASSERT_EQ(VN_OK, Vn_Update());
    PumpFiring(engine, 12, out);
    EXPECT_EQ(0u, engine->vorbis.states.ActiveBytes());
    for (auto id : handles) engine->params.ClearAttenuationSlot(id, harken::kTargetVoiceVolume);
    // Every voice uses the same resident source, so each decoder has the same footprint.
    const auto* voice = engine->voices.Resolve(handles.front());
    ASSERT_NE(nullptr, voice);
    const auto* resident = dynamic_cast<const harken::VorbisResident*>(voice->pcm.encoded);
    ASSERT_NE(nullptr, resident);
    const auto decoderBytes = harken::VorbisStatePool::RequiredBytes(resident->Settings());
    for (auto count : {4u, 8u, 10u}) {
        const auto block = engine->mixer.BlocksRendered();
        for (unsigned i = 0; i < 5; ++i) {
            ASSERT_EQ(VN_OK, Vn_Update());
            EXPECT_EQ(block, engine->mixer.BlocksRendered());
            EXPECT_EQ(count * decoderBytes, engine->vorbis.states.ActiveBytes());
        }
        harkentest::PumpAndCapture(engine, 1, out);
        EXPECT_EQ(count, engine->voices.ActiveCount());
        EXPECT_EQ(count, engine->voices.HighWaterVoices());
    }
    EXPECT_EQ(0u, engine->voices.ReturnTimeouts());
    ASSERT_EQ(VN_OK, Vn_StopAll(0));
    PumpFiring(engine, 12, out);
    for (const auto& clip : clips) EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(clip.firing));
    EXPECT_EQ(0u, engine->vorbis.states.ActiveBytes());
    EXPECT_EQ(0u, engine->voices.ActiveCount());
    EXPECT_EQ(renders, engine->voices.HighWaterVoices());
}

TEST(DynamicVoice, SilentOneShotExpiresWithoutEverAcquiringAStream) {
    const ElapsedFixture signal(true, 48000, 8192);
    for (bool streamed : {false, true}) {
        EngineSession session(LogicalConfig(2));
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = session.Engine();
        PathSet set("dynamic-one-shot");
        ASSERT_NO_FATAL_FAILURE(signal.Load(set, streamed, false, -80.f));
        RunningSound a;
        ASSERT_EQ(VN_OK, a.Start(false));
        harkentest::Capture out;
        PumpFiring(engine, 12, out);
        VnActionFiringInfo info{sizeof(info)};
        ASSERT_EQ(VN_OK, Vn_QueryActionFiring(a.firing, &info));
        EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, info.state);
        EXPECT_EQ(1u, engine->streams.FreeSlotCount());
        PumpFiring(engine, 32, out);
        ASSERT_EQ(VN_OK, Vn_QueryActionFiring(a.firing, &info));
        EXPECT_EQ(VN_ACTION_FIRING_TERMINAL_RETAINED, info.state);
        EXPECT_EQ(VN_ACTION_OUTCOME_SUCCEEDED, info.outcome);
        EXPECT_EQ(out.left.size(), Audible(out));
        EXPECT_EQ(0u, engine->voices.StreamWaitCount());
        EXPECT_EQ(0u, engine->ledger.ParkedCount());
        EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(a.firing));
    }
}

TEST(ElapsedVoice, RemainsLiveUnlessExplicitlyEnabled) {
    for (bool encoded : {false, true}) {
        const ElapsedFixture signal(encoded);
        for (bool direct : {false, true}) for (bool external : {false, true}) {
            for (unsigned mode = 0; mode != 5; ++mode) {
                SCOPED_TRACE(::testing::Message() << encoded << direct << external << "/" << mode);
                auto config = ElapsedConfig();
                if (mode == 0) config.structSize = offsetof(VnConfig, elapsedVoiceParkEnabled);
                if (mode == 1 || mode == 2) config.audibilityParkEnabled = 0;
                if (mode == 1 || mode == 3) config.elapsedVoiceParkEnabled = 0;
                if (mode == 4) config.streamReturnWindowFrames = 0;
                EngineSession session(config);
                ASSERT_EQ(VN_OK, session.InitResult());
                auto* engine = session.Engine();
                PathSet set("elapsed-compatibility");
                ASSERT_NO_FATAL_FAILURE(signal.Load(set, true, external));
                RunningSound sound;
                harkentest::Capture audio;
                ASSERT_NO_FATAL_FAILURE(sound.StartAndLocate(engine, direct, audio));
                const auto* voice = engine->voices.Resolve(sound.source);
                const auto token = voice->streamRingToken;
                ASSERT_NE(0u, token);
                for (float db : {-80.f, 0.f}) {
                    engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, db);
                    PumpFiring(engine, 6, audio);
                    EXPECT_FALSE(engine->voices.IsVirtual(sound.source));
                    EXPECT_NE(nullptr, voice->streamRing);
                    EXPECT_EQ(token, voice->streamRingToken);
                    EXPECT_EQ(0u, engine->streams.ReservedReturnCount());
                }
                sound.StopAndRelease(engine);
            }
        }
    }
}

TEST(DynamicVoice, FastStreamsKeepTheSourceClockAcrossAColdReturn) {
    for (bool encoded : {false, true}) {
        const ElapsedFixture signal(encoded, 48000, 324137);
        enum class Change { Live, Parked, Preparing };
        for (unsigned frames : {256u, 1024u}) for (unsigned speed : {1u, 2u, 4u})
        for (auto change : {Change::Live, Change::Parked, Change::Preparing}) {
            if (change != Change::Live && (frames != 1024 || speed != 4)) continue;
            SCOPED_TRACE(static_cast<int>(change));
            SCOPED_TRACE(::testing::Message() << "Vorbis=" << encoded << " frames=" << frames << " speed=" << speed);
            PathSet set("dynamic-fast-stream", PathSet::Binding::Pitch);
            harkentest::Capture reference;
            const auto play = [&](bool leave, unsigned delay, harkentest::Capture& audio) {
                auto cfg = LogicalConfig(2);
                cfg.blockFrames = frames;
                cfg.streamRingFrames = leave ? 4096 : 16384;
                cfg.streamReturnWindowFrames = 16384;
                EngineSession session(cfg);
                ASSERT_EQ(VN_OK, session.InitResult());
                auto* engine = session.Engine();
                ASSERT_NO_FATAL_FAILURE(signal.Load(set, true, true, -12.f, 0));
                const auto variable = harkentest::packfoundation::kVariableId;
                RunningSound sound;
                ASSERT_NO_FATAL_FAILURE(sound.StartAndLocate(engine, false, audio));
                PumpFiring(engine, 6, audio);
                // A captured pitch read retains the original start reservation.
                ASSERT_EQ(harken::VoicePool::DynamicState::Off, engine->voices.DynamicStatus(sound.source));
                EXPECT_EQ(1u, engine->streams.StreamHighWater());
                const auto starved = engine->voices.VoiceStarvedCount();
                const auto value = speed == 4 ? 1.f : speed == 2 ? 0.5f : 0.f;
                if (change == Change::Live) ASSERT_EQ(VN_OK, Vn_SetValue(variable, value));
                PumpFiring(engine, 16, audio);
                EXPECT_EQ(starved, engine->voices.VoiceStarvedCount());
                if (leave) {
                    engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, -75.f);
                    ASSERT_EQ(VN_OK, Vn_Update());
                }
                PumpFiring(engine, 12, audio);
                if (change == Change::Parked) ASSERT_EQ(VN_OK, Vn_SetValue(variable, value));
                PumpFiring(engine, 12, audio);
                auto* render = engine->voices.Resolve(sound.source);
                ASSERT_NE(nullptr, render);
                ASSERT_DOUBLE_EQ(change == Change::Preparing ? 1u : speed, render->resampler.CurrentRatio());
                if (leave) {
                    EXPECT_TRUE(engine->voices.IsVirtual(sound.source));
                    EXPECT_EQ(1u, engine->streams.ReservedReturnCount());
                    EXPECT_EQ(harken::StreamSlotState::Free, engine->streams.RingOf(0)->state.load());
                    engine->streams.SetThrottled(delay != 0);
                    engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, 0.f);
                    ASSERT_EQ(VN_OK, Vn_Update());
                }
                if (change == Change::Preparing) ASSERT_EQ(VN_OK, Vn_SetValue(variable, value));
                PumpFiring(engine, delay, audio);
                engine->streams.SetThrottled(false);
                PumpFiring(engine, 24 - delay, audio);
                ASSERT_DOUBLE_EQ(speed, render->resampler.CurrentRatio());
                ASSERT_EQ(VN_OK, Vn_SetValue(variable, 0.f));
                PumpFiring(engine, 8, audio);
                ASSERT_DOUBLE_EQ(1., render->resampler.CurrentRatio());
                EXPECT_EQ(starved, engine->voices.VoiceStarvedCount());
                EXPECT_EQ(0u, engine->voices.ReturnTimeouts());
                EXPECT_EQ(0u, engine->streams.FreeSlotCount());
                ASSERT_TRUE(engine->voices.HasRender(sound.source));
                EXPECT_EQ(leave ? 4096u : 16384u, engine->streams.RingFrames());
                ASSERT_NO_FATAL_FAILURE(sound.StopAndRelease(engine));
                EXPECT_EQ(1u, engine->streams.FreeSlotCount());
            };
            ASSERT_NO_FATAL_FAILURE(play(false, 0, reference));
            for (unsigned delay : {0u, 1u}) {
                SCOPED_TRACE(delay);
                harkentest::Capture recovered;
                ASSERT_NO_FATAL_FAILURE(play(true, delay, recovered));
                ASSERT_EQ(reference.left.size(), recovered.left.size());
                for (auto i = 64u * frames; i < reference.left.size(); ++i) {
                    ASSERT_NEAR(reference.left[i], recovered.left[i], 0.00001f) << i;
                    ASSERT_NEAR(reference.right[i], recovered.right[i], 0.00001f) << i;
                }
            }
        }
    }
}

TEST(DynamicVoice, APartialPacketRefillCannotStrandAnAcceleratingStream) {
    const ElapsedFixture signal(true, 48000, 324137);
    PathSet set("dynamic-asynchronous-refill", PathSet::Binding::Pitch);
    auto config = LogicalConfig(2);
    config.deviceMode = VN_DEVICE_HOST;
    config.mixChannelLayout = config.deviceChannelLayout = VN_CHANNEL_LAYOUT_STEREO;
    config.blockFrames = 1024;
    config.streamRingFrames = 4096;
    config.streamReturnWindowFrames = 16384;
    config.prebufferMs = 1;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    ASSERT_NO_FATAL_FAILURE(signal.Load(set, true, true, -12.f, 0));
    RunningSound sound;
    ASSERT_EQ(VN_OK, sound.Start(false));
    std::array<float, 2048> output{};
    unsigned active = 0;
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (active < 36) {
        ASSERT_LT(std::chrono::steady_clock::now(), limit);
        if (active == 9) ASSERT_EQ(VN_OK, Vn_SetValue(harkentest::packfoundation::kVariableId, 1.f));
        ASSERT_EQ(VN_OK, Vn_Update());
        const auto* ring = engine->streams.RingOf(0);
        const auto buffered = ring->ReadAvailable();
        ASSERT_EQ(VN_OK, Vn_RenderHostOutput(output.data(), 1024, 2));
        ASSERT_EQ(0u, engine->voices.VoiceStarvedCount()) << active << " buffered=" << buffered;
        const auto nonzero = std::count_if(output.begin(), output.end(), [](float v) { return v != 0.f; });
        if (active || nonzero) {
            ASSERT_GT(nonzero, 1900) << active;
            ++active;
        }
        // Exercise the consumer wake on its own. A synchronous serve would
        // independently wake the worker and mask a stranded packet refill.
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
    auto* ring = engine->streams.RingOf(0);
    EXPECT_GT(ring->readIndex.load(), 80u * 1024u);
    ASSERT_EQ(VN_OK, Vn_StopActionFiring(sound.firing, 0));
    for (int i = 0; i < 16; ++i) {
        ASSERT_EQ(VN_OK, Vn_RenderHostOutput(output.data(), 1024, 2));
        ASSERT_EQ(VN_OK, Vn_Update());
    }
    ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(sound.firing));
}

TEST(DynamicVoice, ABlockedPayloadReadStillConsumesTheReturnDeadline) {
    const ElapsedFixture signal(false);
    PathSet set("dynamic-blocked-payload");
    RuntimeMediaReferenceFixture media{harkentest::ObjectId(8351), false, true, signal.bytes};
    media.loopCount = 0;
    const auto content = harkentest::packsound::BuildSoundContent(project, action, kSound, PackId("Init"),
        PathSet::ContentId(), 1, true, signal.planar, 0, false, 0, nullptr, 0, 0.f, &media);
    harkentest::musichost::PackBytes bytes{content};
    ASSERT_NO_FATAL_FAILURE(bytes.Locate(signal.planar));
    bytes.seek = UINT64_MAX;
    auto provider = bytes.Source();
    auto cfg = LogicalConfig(2);
    cfg.blockFrames = 1024;
    cfg.streamRingFrames = cfg.streamReturnWindowFrames = 4096;
    EngineSession session(cfg);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    ASSERT_EQ(VN_OK, set.Activate(&provider));
    RunningSound sound;
    harkentest::Capture initial;
    ASSERT_NO_FATAL_FAILURE(sound.StartAndLocate(engine, false, initial));
    engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, -75.f);
    PumpFiring(engine, 8, initial);
    ASSERT_EQ(1u, engine->streams.FreeSlotCount());
    const auto previous = engine->streams.RingOf(0)->generation.load();
    bytes.hold.store(true);
    engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, 0.f);
    ASSERT_EQ(VN_OK, Vn_Update());
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!bytes.entered.load() && std::chrono::steady_clock::now() < limit)
        std::this_thread::yield();
    EXPECT_TRUE(bytes.entered.load());
    EXPECT_NE(previous, engine->streams.RingOf(0)->generation.load());
    harkentest::Capture silence;
    for (unsigned i = 0; i < 6; ++i) {
        harkentest::PumpAndCapture(engine, 1, silence);
        EXPECT_EQ(VN_OK, Vn_Update());
        if (i < 3) EXPECT_EQ(0u, engine->voices.ReturnTimeouts());
    }
    bytes.hold.store(false);
    // Null pulls advance audio time faster than a cancelled read can exit.
    const auto retirement = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!engine->streams.FreeSlotCount() && std::chrono::steady_clock::now() < retirement)
        std::this_thread::yield();
    PumpFiring(engine, 8, silence);
    EXPECT_FALSE(bytes.failed.load());
    EXPECT_EQ(silence.left.size(), Audible(silence));
    EXPECT_EQ(1u, engine->voices.ReturnTimeouts());
    VnActionFiringInfo info{sizeof(info)};
    ASSERT_EQ(VN_OK, Vn_QueryActionFiring(sound.firing, &info));
    EXPECT_EQ(VN_ACTION_TERMINAL_DEADLINE, info.terminalReason);
    ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(sound.firing));
    EXPECT_EQ(1u, engine->streams.FreeSlotCount());
    EXPECT_EQ(0u, engine->voices.StreamWaitCount());
    RunningSound next;
    harkentest::Capture replay;
    ASSERT_NO_FATAL_FAILURE(next.StartAndLocate(engine, false, replay));
    next.StopAndRelease(engine);
}

TEST(DynamicVoice, AnUnserviceableRateWaitsOffSeatWithoutStartingTheIoDeadline) {
    const ElapsedFixture signal(false, 192000, 412137);
    PathSet set("dynamic-budget-limit");
    auto cfg = LogicalConfig(2);
    cfg.blockFrames = 1024;
    cfg.streamRingFrames = cfg.streamReturnWindowFrames = 4096;
    cfg.maxStreams = 31;
    EngineSession session(cfg);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    ASSERT_NO_FATAL_FAILURE(signal.Load(set, true, false, -12.f, 0));
    RunningSound sound;
    harkentest::Capture audio;
    ASSERT_NO_FATAL_FAILURE(sound.StartAndLocate(engine, false, audio));
    ASSERT_EQ(harken::VoicePool::DynamicState::Live, engine->voices.DynamicStatus(sound.source));
    const auto& facts = engine->voicePlayFacts[static_cast<std::uint32_t>(sound.source)];
    ASSERT_GE(facts.dynamicFrameLimit, 8208u);
    ASSERT_LT(facts.dynamicFrameLimit, 16400u);
    engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, -75.f);
    PumpFiring(engine, 6, audio);
    ASSERT_EQ(cfg.maxStreams, engine->streams.FreeSlotCount());
    const auto pitch = [&](float ratio, float cents) {
        engine->params.SetApiDirect(sound.source, harken::kTargetVoicePitch, cents);
        harken::CommandRecord message{};
        message.opcode = harken::kOpcodeSetVoicePitch;
        message.payload.setVoicePitch.handle = sound.source;
        message.payload.setVoicePitch.ratio = ratio;
        ASSERT_TRUE(engine->commands.TryPush(message));
    };
    pitch(4.f, 2400.f);
    engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, 0.f);
    const auto generation = engine->streams.RingOf(0)->generation.load();
    PumpFiring(engine, 12, audio);
    ASSERT_TRUE(engine->voices.IsVirtual(sound.source));
    EXPECT_EQ(cfg.maxStreams, engine->streams.FreeSlotCount());
    EXPECT_EQ(generation, engine->streams.RingOf(0)->generation.load());
    EXPECT_EQ(0u, engine->voices.OccupiedRenderCount());
    EXPECT_EQ(0u, engine->voices.ReturnTimeouts());
    const auto* ctx = engine->voices.Resolve(sound.source);
    ASSERT_NE(nullptr, ctx);
    EXPECT_DOUBLE_EQ(16., ctx->resampler.CurrentRatio());
    pitch(1.f, 0.f);
    harkentest::Capture recovered;
    PumpFiring(engine, 6, recovered);
    EXPECT_LT(Audible(recovered), recovered.left.size());
    EXPECT_EQ(0u, engine->voices.ReturnTimeouts());
    EXPECT_EQ(1u, engine->streams.StreamHighWater());
    sound.StopAndRelease(engine);
    EXPECT_EQ(cfg.maxStreams, engine->streams.FreeSlotCount());
}

TEST(DynamicVoice, DirectPitchUsesTheCurrentRingNotTheLargestPossibleAllocation) {
    for (bool encoded : {false, true}) {
        const ElapsedFixture signal(encoded, 48000, 412137);
        PathSet set("dynamic-active-limit");
        for (unsigned nominal : {4096u, 32768u}) {
            SCOPED_TRACE(::testing::Message() << "Vorbis=" << encoded << " nominal=" << nominal);
            auto cfg = LogicalConfig(2);
            cfg.blockFrames = 1024;
            cfg.streamRingFrames = nominal;
            EngineSession session(cfg);
            ASSERT_EQ(VN_OK, session.InitResult());
            auto* engine = session.Engine();
            ASSERT_NO_FATAL_FAILURE(signal.Load(set, true));
            RunningSound sound;
            harkentest::Capture audio;
            ASSERT_NO_FATAL_FAILURE(sound.StartAndLocate(engine, true, audio));
            const bool fits = nominal == 32768u;
            const auto* voice = engine->voices.Resolve(sound.source);
            ASSERT_NE(nullptr, voice);
            ASSERT_NE(nullptr, voice->streamRing);
            ASSERT_EQ(fits ? 32768u : 16384u, voice->streamRing->capacity);
            ASSERT_EQ(VN_OK, Vn_SetVoicePitch(sound.raw, 8.f));
            PumpFiring(engine, 4, audio);
            ASSERT_DOUBLE_EQ(8., voice->resampler.CurrentRatio());
            const auto old = engine->params.ResolvedValue(sound.source, harken::kTargetVoicePitch);
            EXPECT_EQ(fits ? VN_OK : VN_INVALID_CONFIG, Vn_SetVoicePitch(sound.raw, 16.f));
            if (!fits) EXPECT_FLOAT_EQ(old, engine->params.ResolvedValue(sound.source, harken::kTargetVoicePitch));
            harkentest::Capture next;
            PumpFiring(engine, 8, next);
            EXPECT_DOUBLE_EQ(fits ? 16. : 8., voice->resampler.CurrentRatio());
            EXPECT_LT(Audible(next), next.left.size());
            EXPECT_EQ(0u, engine->voices.VoiceStarvedCount());
            sound.StopAndRelease(engine);
        }
    }
}

TEST(DynamicVoice, LiveSeekPreservesTheReadWindowAfterABoundPitchChange) {
    for (bool encoded : {false, true}) {
        SCOPED_TRACE(encoded);
        const ElapsedFixture signal(encoded, 48000, 412137);
        PathSet set("dynamic-active-seek", PathSet::Binding::Pitch);
        auto cfg = LogicalConfig(2);
        cfg.maxStreams = 2;
        cfg.blockFrames = 1024;
        cfg.streamRingFrames = 4096;
        EngineSession session(cfg);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = session.Engine();
        ASSERT_NO_FATAL_FAILURE(signal.Load(set, true, true, -12.f, 1));
        RunningSound sound;
        harkentest::Capture audio;
        ASSERT_NO_FATAL_FAILURE(sound.StartAndLocate(engine, false, audio));
        ASSERT_EQ(VN_OK, Vn_SetValue(harkentest::packfoundation::kVariableId, 1.f));
        PumpFiring(engine, 12, audio);
        const auto* voice = engine->voices.Resolve(sound.source);
        ASSERT_NE(nullptr, voice);
        ASSERT_NE(nullptr, voice->streamRing);
        ASSERT_DOUBLE_EQ(4., voice->resampler.CurrentRatio());
        const auto token = voice->streamRingToken;
        const auto capacity = voice->streamRing->capacity;
        ASSERT_EQ(16384u, capacity);
        const auto window = engine->streams.InstalledWindowFrames(token);
        ASSERT_GT(window, 4096u);
        EXPECT_EQ(0u, engine->streams.InstalledWindowFrames(token + (std::uint64_t{1} << 32)));
        VnActionSeekDescV1 desc{sizeof(desc), 0, sound.firing, 500., VN_ACTION_SEEK_ABSOLUTE};
        VnActionSeekTicket ticket{};
        ASSERT_EQ(VN_OK, Vn_SeekActionFiring(&desc, &ticket));
        harkentest::Capture moved;
        PumpFiring(engine, 12, moved);
        VnActionSeekInfoV1 info{sizeof(info)};
        ASSERT_EQ(VN_OK, Vn_QueryActionSeek(ticket, &info));
        ASSERT_EQ(VN_ACTION_SEEK_APPLIED, info.state);
        EXPECT_EQ(24000u, info.minimumAppliedSourceFrame);
        EXPECT_NE(token, voice->streamRingToken);
        ASSERT_NE(nullptr, voice->streamRing);
        EXPECT_EQ(capacity, voice->streamRing->capacity);
        EXPECT_EQ(window, engine->streams.InstalledWindowFrames(voice->streamRingToken));
        EXPECT_EQ(0u, engine->streams.InstalledWindowFrames(token));
        EXPECT_DOUBLE_EQ(4., voice->resampler.CurrentRatio());
        EXPECT_EQ(0u, engine->voices.VoiceStarvedCount());
        EXPECT_EQ(0u, engine->voices.ReturnTimeouts());
        ASSERT_EQ(0u, Audible(moved));
        const auto gain = audio.left[Audible(audio) + 511] / signal.planar[511];
        for (std::size_t i = 0; i < moved.left.size(); ++i) {
            const auto frame = 24000u + 4u * i;
            ASSERT_NEAR(signal.planar[frame] * gain, moved.left[i], .00005f) << i;
            ASSERT_NEAR(signal.planar[signal.planar.size() / 2 + frame] * gain, moved.right[i], .00005f) << i;
        }
        ASSERT_EQ(VN_OK, Vn_ReleaseActionSeek(ticket));
        sound.StopAndRelease(engine);
        EXPECT_EQ(2u, engine->streams.FreeSlotCount());
    }
}

TEST(DynamicVoice, DirectVorbisPitchCountsOnlyWholePacketsAtTheStreamBudget) {
    const ElapsedFixture signal(true, 48000, 412137);
    PathSet set("dynamic-packet-budget");
    // With 31 slots the last two configurations cannot grow the 4096-frame
    // ring. At logical capacity 133 all spare window bytes are spoken for.
    for (unsigned logical : {2u, 125u, 131u, 133u}) {
        SCOPED_TRACE(logical);
        auto cfg = LogicalConfig(logical);
        cfg.blockFrames = 1024;
        cfg.streamRingFrames = 4096;
        cfg.maxStreams = 31;
        EngineSession session(cfg);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = session.Engine();
        ASSERT_NO_FATAL_FAILURE(signal.Load(set, true));
        RunningSound sound;
        harkentest::Capture audio;
        ASSERT_NO_FATAL_FAILURE(sound.StartAndLocate(engine, true, audio));
        const bool fits = logical <= 125;
        const auto* ring = engine->streams.RingOf(0);
        ASSERT_NE(nullptr, ring);
        ASSERT_EQ(fits, ring->capacity > 4096u);
        if (logical == 133) EXPECT_EQ(0u, engine->config.streamWindowSpareBytes);
        const auto value = [&] { return engine->params.ResolvedValue(sound.source, harken::kTargetVoicePitch); };
        const auto original = value();
        const auto changed = Vn_SetVoicePitch(sound.raw, 3.875f);
        ASSERT_EQ(fits ? VN_OK : VN_INVALID_CONFIG, changed);
        if (!fits) EXPECT_FLOAT_EQ(original, value());
        PumpFiring(engine, 16, audio);
        EXPECT_EQ(0u, engine->voices.VoiceStarvedCount());
        if (!fits) {
            // A smaller live change still fits the guaranteed packet coverage.
            ASSERT_EQ(VN_OK, Vn_SetVoicePitch(sound.raw, 2.f));
            PumpFiring(engine, 8, audio);
        }
        engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, -75.f);
        PumpFiring(engine, 8, audio);
        EXPECT_TRUE(engine->voices.IsVirtual(sound.source));
        engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, 0.f);
        harkentest::Capture back;
        PumpFiring(engine, 18, back);
        EXPECT_LT(Audible(back), back.left.size());
        EXPECT_EQ(0u, engine->voices.ReturnTimeouts());
        EXPECT_EQ(0u, engine->voices.VoiceStarvedCount());
        const auto* ctx = engine->voices.Resolve(sound.source);
        ASSERT_NE(nullptr, ctx);
        EXPECT_NEAR(fits ? 3.875 : 2., ctx->resampler.CurrentRatio(), 1.e-5);
        sound.StopAndRelease(engine);
        EXPECT_EQ(cfg.maxStreams, engine->streams.FreeSlotCount());
    }
}

TEST(DynamicVoice, DirectPitchRefusesAnImpossibleWindowBeforeMutatingTheVoice) {
    for (unsigned rate : {48000u, 192000u}) {
        const ElapsedFixture signal(false, rate, 412137);
        PathSet set("dynamic-direct-stream");
        auto cfg = LogicalConfig(2);
        cfg.blockFrames = 1024;
        cfg.streamRingFrames = 4096;
        cfg.maxStreams = 31;
        EngineSession session(cfg);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = session.Engine();
        ASSERT_NO_FATAL_FAILURE(signal.Load(set, true));
        RunningSound sound;
        harkentest::Capture audio;
        ASSERT_NO_FATAL_FAILURE(sound.StartAndLocate(engine, true, audio));
        const bool fits = rate == 48000;
        const auto original = engine->params.ResolvedValue(sound.source, harken::kTargetVoicePitch);
        EXPECT_EQ(fits ? VN_OK : VN_INVALID_CONFIG, Vn_SetVoicePitch(sound.raw, 4.f));
        PumpFiring(engine, 8, audio);
        EXPECT_FLOAT_EQ(fits ? 2400.f : original, engine->params.ResolvedValue(sound.source, harken::kTargetVoicePitch));
        const auto* voice = engine->voices.Resolve(sound.source);
        ASSERT_NE(nullptr, voice);
        EXPECT_DOUBLE_EQ(4., voice->resampler.CurrentRatio());
        EXPECT_EQ(0u, engine->voices.VoiceStarvedCount());
        engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, -75.f);
        PumpFiring(engine, 8, audio);
        EXPECT_TRUE(engine->voices.IsVirtual(sound.source));
        engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, 0.f);
        harkentest::Capture back;
        PumpFiring(engine, 12, back);
        EXPECT_LT(Audible(back), back.left.size());
        EXPECT_EQ(0u, engine->voices.ReturnTimeouts());
        sound.StopAndRelease(engine);
        EXPECT_EQ(cfg.maxStreams, engine->streams.FreeSlotCount());
    }
}

TEST(ElapsedVoice, QuietReturnUsesElapsedAudioAndProtectsTheOriginalSeat) {
    for (bool compressed : {false, true}) {
        const ElapsedFixture signal(compressed);
        for (bool streamed : {false, true}) for (bool direct : {false, true}) {
            for (bool external : {false, true}) {
                if (external && !streamed) continue;
                SCOPED_TRACE(::testing::Message() << "Vorbis=" << compressed << " stream=" << streamed
                    << " direct=" << direct << " external=" << external);
                PathSet set(compressed ? "elapsed-vorbis-return" : "elapsed-pcm-return");
                harkentest::Capture reference;
                {
                    auto config = ElapsedConfig();
                    config.elapsedVoiceParkEnabled = 0;
                    EngineSession session(config);
                    ASSERT_EQ(VN_OK, session.InitResult());
                    auto* engine = session.Engine();
                    ASSERT_NO_FATAL_FAILURE(signal.Load(set, streamed, external));
                    RunningSound sound;
                    ASSERT_NO_FATAL_FAILURE(sound.StartAndLocate(engine, direct, reference));
                    PumpFiring(engine, 64, reference);
                    sound.StopAndRelease(engine);
                }
                EngineSession session(ElapsedConfig());
                ASSERT_EQ(VN_OK, session.InitResult());
                auto* engine = session.Engine();
                ASSERT_NO_FATAL_FAILURE(signal.Load(set, streamed, external));
                RunningSound sound;
                harkentest::Capture audio;
                ASSERT_NO_FATAL_FAILURE(sound.StartAndLocate(engine, direct, audio));
                const auto level = [&](float db, unsigned blocks) {
                    engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, db);
                    PumpFiring(engine, blocks, audio);
                };
                const auto* voice = engine->voices.Resolve(sound.source);
                ASSERT_NE(nullptr, voice);
                const auto before = voice->resampler.SourceFrame();
                level(-61, 5);
                ASSERT_TRUE(engine->voices.IsVirtual(sound.source));
                EXPECT_FALSE(engine->voices.HasFreeRender());
                EXPECT_EQ(0u, engine->voices.ActiveCount());
                EXPECT_EQ(1u, engine->ledger.ParkedCount());
                if (streamed) {
                    EXPECT_EQ(nullptr, voice->streamRing);
                    EXPECT_EQ(1u, engine->voices.StreamWaitCount());
                    EXPECT_EQ(harken::StreamSlotState::Free, engine->streams.RingOf(0)->state.load());
                }
                RunningSound contender;
                EXPECT_EQ(VN_NO_VOICE, contender.Start(true));
                level(-58, 5);
                level(-55, 9);
                ASSERT_TRUE(engine->voices.IsVirtual(sound.source));
                EXPECT_EQ(before + 19 * 256, voice->resampler.SourceFrame());
                for (auto i = audio.left.size() - 256; i < audio.left.size(); ++i) {
                    ASSERT_EQ(0.f, audio.left[i]);
                    ASSERT_EQ(0.f, audio.right[i]);
                }
                level(0, 16);
                ASSERT_TRUE(engine->voices.CanYieldRender(sound.source));
                EXPECT_EQ(0u, engine->ledger.ParkedCount());
                EXPECT_EQ(0u, engine->voices.StreamWaitCount());
                EXPECT_EQ(before + 35 * 256, voice->resampler.SourceFrame());
                for (auto i = audio.left.size() - 512; i < audio.left.size(); ++i) {
                    ASSERT_NEAR(reference.left[i], audio.left[i], 0.00001f) << i;
                    ASSERT_NEAR(reference.right[i], audio.right[i], 0.00001f) << i;
                }
                sound.StopAndRelease(engine);
                EXPECT_EQ(1u, engine->streams.FreeSlotCount());
            }
        }
    }
}

TEST(ElapsedVoice, VirtualStartKeepsBothCapacitiesAndEndsOnce) {
    const ElapsedFixture fixture(true, 48000, 12007);
    for (bool streamed : {false, true}) for (bool direct : {false, true}) {
        for (unsigned stop : {0u, 1u, 2u}) {
            SCOPED_TRACE(::testing::Message() << streamed << direct << stop);
            EngineSession session(ElapsedConfig());
            ASSERT_EQ(VN_OK, session.InitResult());
            auto* engine = session.Engine();
            PathSet set("elapsed-start");
            ASSERT_NO_FATAL_FAILURE(fixture.Load(set, streamed, false, -80.f));
            RunningSound sound;
            ASSERT_EQ(VN_OK, sound.Start(direct, -80.f));
            const auto cancel = [&] {
                return direct ? Vn_Stop(sound.raw, 0) : Vn_StopActionFiring(sound.firing, 0);
            };
            if (!stop) ASSERT_EQ(VN_OK, cancel());
            harkentest::Capture audio;
            PumpFiring(engine, 8, audio);
            if (stop) {
                engine->ledger.ForEachResource([&](auto id, auto...) { sound.source = id; });
                ASSERT_NE(0u, sound.source);
                EXPECT_TRUE(engine->voices.IsVirtual(sound.source));
                EXPECT_EQ(1u, engine->voices.OccupiedRenderCount());
                EXPECT_EQ(0u, engine->voices.ActiveCount());
                EXPECT_EQ(1u, engine->ledger.ParkedCount());
                EXPECT_EQ(streamed ? 1u : 0u, engine->streams.ReservedReturnCount());
                EXPECT_EQ(streamed ? 0u : 1u, engine->streams.FreeOrRetiringSlotCount());
                RunningSound newcomer;
                EXPECT_EQ(VN_NO_VOICE, newcomer.Start(true, 0.f, 0));
                if (stop == 1) ASSERT_EQ(VN_OK, cancel());
            }
            PumpFiring(engine, 60, audio);
            EXPECT_EQ(audio.left.size(), Audible(audio));
            if (sound.firing) ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(sound.firing));
            EXPECT_EQ(0u, engine->voices.OccupiedRenderCount());
            EXPECT_EQ(0u, engine->voices.StreamWaitCount());
            EXPECT_EQ(0u, engine->streams.ReservedReturnCount());
            EXPECT_EQ(0u, engine->ledger.ParkedCount());
            EXPECT_EQ(1u, engine->streams.FreeSlotCount());
            EXPECT_EQ(0u, engine->voices.ReturnTimeouts());
        }
    }
}

void CheckDetachedSeekInvalidatesAPreparedRingAndKeepsTheSameFiring(bool dynamic) {
    for (bool encoded : {false, true}) {
        SCOPED_TRACE(encoded);
        const ElapsedFixture signal(encoded);
        PathSet set("elapsed-seek");
        EngineSession session(dynamic ? LogicalConfig(2) : ElapsedConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = session.Engine();
        ASSERT_NO_FATAL_FAILURE(signal.Load(set, true));
        RunningSound sound;
        harkentest::Capture audio;
        ASSERT_NO_FATAL_FAILURE(sound.StartAndLocate(engine, false, audio));
        auto* voice = engine->voices.Resolve(sound.source);
        const auto initialToken = voice->streamRingToken;
        engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, -80.f);
        PumpFiring(engine, 6, audio);
        ASSERT_TRUE(engine->voices.IsVirtual(sound.source));
        ASSERT_EQ(nullptr, voice->streamRing);
        ASSERT_EQ(dynamic ? 0u : 1u, engine->streams.ReservedReturnCount());
        const auto seek = [&](unsigned ms) {
            VnActionSeekDescV1 desc{sizeof(desc), 0, sound.firing, static_cast<double>(ms), VN_ACTION_SEEK_ABSOLUTE};
            VnActionSeekTicket ticket{}, duplicate{};
            ASSERT_EQ(VN_OK, Vn_SeekActionFiring(&desc, &ticket));
            ASSERT_EQ(VN_IN_USE, Vn_SeekActionFiring(&desc, &duplicate));
            PumpFiring(engine, 1, audio);
            VnActionSeekInfoV1 info{sizeof(info)};
            ASSERT_EQ(VN_OK, Vn_QueryActionSeek(ticket, &info));
            ASSERT_EQ(VN_ACTION_SEEK_APPLIED, info.state);
            EXPECT_EQ(48u * ms, info.minimumAppliedSourceFrame);
            EXPECT_EQ(48u * ms, voice->streamActivationStartFrame);
            EXPECT_EQ(256u + harken::kResampleHistoryPad, voice->resampler.SourceFrame());
            ASSERT_EQ(VN_IN_USE, Vn_SeekActionFiring(&desc, &duplicate));
            ASSERT_EQ(VN_OK, Vn_ReleaseActionSeek(ticket));
        };
        ASSERT_NO_FATAL_FAILURE(seek(250));
        ASSERT_NO_FATAL_FAILURE(seek(750));
        engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, 0.f);
        ASSERT_EQ(VN_OK, Vn_Update());
        ASSERT_EQ(VN_OK, engine->streams.SyncServe());
        auto* ready = engine->streams.RingOf(0);
        ASSERT_GT(ready->ReadAvailable(), 0u);
        const auto previousGeneration = ready->generation.load();
        // A late failure on the superseded read must not poison the new seek.
        if (encoded) ASSERT_TRUE(ready->MarkEndOfData(harken::StreamTerminalReason::ProducerFailure));
        const auto start = audio.left.size();
        ASSERT_NO_FATAL_FAILURE(seek(1500));
        ASSERT_EQ(nullptr, voice->streamRing);
        PumpFiring(engine, 12, audio);
        ASSERT_NE(nullptr, voice->streamRing);
        ASSERT_NE(previousGeneration, voice->streamRing->generation.load());
        ASSERT_NE(initialToken, voice->streamRingToken);
        ASSERT_EQ(0u, engine->streams.ReservedReturnCount());
        ASSERT_TRUE(engine->voices.CanYieldRender(sound.source));
        const auto mixGain = audio.left[Audible(audio) + 511] / signal.planar[511];
        auto first = start;
        while (first < audio.left.size() && audio.left[first] == 0.f && audio.right[first] == 0.f) ++first;
        ASSERT_GE(first, start + 256);
        ASSERT_LE(first + 512, audio.left.size());
        ASSERT_EQ(0u, (first - start) % 256);
        // Check the entire re-entry ramp. A stale FIFO prefix would be
        // invisible if we only compared samples after the new ring settled.
        for (auto i = first; i < audio.left.size(); ++i) {
            const auto frame = 72000u + i - start;
            const auto gain = mixGain * std::min(1.f, (i - first + 1.f) / 240.f);
            ASSERT_NEAR(signal.planar[frame] * gain, audio.left[i], 0.00005f) << i;
            ASSERT_NEAR(signal.planar[signal.planar.size() / 2 + frame] * gain, audio.right[i], 0.00005f) << i;
        }
        sound.StopAndRelease(engine);
    }
}

TEST(ElapsedVoice, DetachedSeekInvalidatesAPreparedRingAndKeepsTheSameFiring) {
    CheckDetachedSeekInvalidatesAPreparedRingAndKeepsTheSameFiring(false);
}

TEST(DynamicVoice, DetachedSeekInvalidatesAPreparedRingAndKeepsTheSameFiring) {
    CheckDetachedSeekInvalidatesAPreparedRingAndKeepsTheSameFiring(true);
}

TEST(ElapsedVoice, ReturnDeadlineIsMeasuredAtTheFirstAudibleSample) {
    for (bool encoded : {false, true}) {
        const ElapsedFixture signal(encoded);
        for (unsigned delay : {0u, 1u, 8u, 31u, 32u, 33u}) {
            SCOPED_TRACE(::testing::Message() << encoded << "/" << delay);
            auto cfg = ElapsedConfig();
            cfg.streamRingFrames = 16384;
            EngineSession session(cfg);
            ASSERT_EQ(VN_OK, session.InitResult());
            auto* engine = session.Engine();
            PathSet set("elapsed-deadline");
            ASSERT_NO_FATAL_FAILURE(signal.Load(set, true));
            RunningSound sound;
            harkentest::Capture prefix;
            ASSERT_NO_FATAL_FAILURE(sound.StartAndLocate(engine, false, prefix));
            engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, -70.f);
            PumpFiring(engine, 6, prefix);
            ASSERT_TRUE(engine->voices.IsVirtual(sound.source));
            const auto* voice = engine->voices.Resolve(sound.source);
            const auto initial = voice->resampler.SourceFrame() - harken::kResampleHistoryPad;
            engine->streams.SetThrottled(true);
            engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, 0.f);
            ASSERT_EQ(VN_OK, Vn_Update());
            harkentest::Capture recovered;
            PumpFiring(engine, delay, recovered);
            ASSERT_EQ(recovered.left.size(), Audible(recovered));
            if (delay == 8) {
                const auto position = voice->resampler.SourceFrame();
                const auto left = voice->returnFramesLeft;
                ASSERT_EQ(VN_OK, Vn_Suspend());
                engine->streams.SetThrottled(false);
                ASSERT_EQ(VN_OK, engine->streams.SyncServe());
                ASSERT_GT(engine->streams.RingOf(0)->ReadAvailable(), 9u * 256);
                engine->nullBackend.Pump(50);
                ASSERT_EQ(VN_OK, Vn_Resume());
                EXPECT_EQ(position, voice->resampler.SourceFrame());
                EXPECT_EQ(left, voice->returnFramesLeft);
            }
            engine->streams.SetThrottled(false);
            PumpFiring(engine, 14, recovered);
            if (delay < 32) {
                EXPECT_EQ(0u, engine->voices.ReturnTimeouts());
                ASSERT_TRUE(engine->voices.CanYieldRender(sound.source));
                const auto begin = Audible(recovered);
                ASSERT_EQ(delay * 256u, begin);
                const auto scale = prefix.left[Audible(prefix) + 511] / signal.planar[511];
                for (auto i = begin; i < begin + 512; ++i) {
                    const auto gain = scale * std::min(1.f, (i - begin + 1.f) / 240.f);
                    ASSERT_NEAR(signal.planar[initial + i] * gain, recovered.left[i], 0.00004f) << i;
                    ASSERT_NEAR(signal.planar[signal.planar.size() / 2 + initial + i] * gain,
                                recovered.right[i], 0.00004f) << i;
                }
                sound.StopAndRelease(engine);
            } else {
                EXPECT_EQ(1u, engine->voices.ReturnTimeouts());
                EXPECT_EQ(recovered.left.size(), Audible(recovered));
                EXPECT_FALSE(engine->voices.IsAlive(sound.source));
                VnActionFiringInfo info{sizeof(info)};
                ASSERT_EQ(VN_OK, Vn_QueryActionFiring(sound.firing, &info));
                EXPECT_EQ(VN_ACTION_OUTCOME_FAILED, info.outcome);
                EXPECT_EQ(VN_ACTION_TERMINAL_DEADLINE, info.terminalReason);
                VnActionStepResult step{sizeof(step)};
                ASSERT_EQ(VN_OK, Vn_QueryActionStep(sound.firing, 0, &step));
                EXPECT_EQ(VN_BACKPRESSURE, step.result);
                ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(sound.firing));
            }
            EXPECT_EQ(0u, engine->streams.ReservedReturnCount());
            EXPECT_EQ(1u, engine->streams.FreeSlotCount());
        }
    }
}

TEST(ElapsedVoice, AFullReturnRingCanCoverAMovingPlayhead) {
    for (bool encoded : {false, true}) {
        const ElapsedFixture signal(encoded);
        for (bool direct : {false, true}) {
            SCOPED_TRACE(::testing::Message() << encoded << "/" << direct);
            auto cfg = ElapsedConfig();
            cfg.streamRingFrames = 4096;
            cfg.prebufferMs = 0;
            EngineSession session(cfg);
            ASSERT_EQ(VN_OK, session.InitResult());
            auto* engine = session.Engine();
            ASSERT_EQ(100u, engine->config.prebufferMs);
            PathSet set("elapsed-saturated");
            ASSERT_NO_FATAL_FAILURE(signal.Load(set, true));
            RunningSound sound;
            harkentest::Capture prefix;
            ASSERT_NO_FATAL_FAILURE(sound.StartAndLocate(engine, direct, prefix));
            auto* voice = engine->voices.Resolve(sound.source);
            ASSERT_EQ(4096u, voice->prebufferTargetFrames);
            engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, -70.f);
            PumpFiring(engine, 6, prefix);
            ASSERT_TRUE(engine->voices.IsVirtual(sound.source));
            const auto start = voice->resampler.SourceFrame() - harken::kResampleHistoryPad;
            engine->streams.SetThrottled(true);
            engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, 0.f);
            ASSERT_EQ(VN_OK, Vn_Update());
            harkentest::Capture recovered;
            PumpFiring(engine, 1, recovered);
            auto* ring = engine->streams.RingOf(0);
            const auto generation = ring->generation.load();
            ASSERT_EQ(0u, ring->ReadAvailable());
            engine->streams.SetThrottled(false);
            ASSERT_EQ(VN_OK, engine->streams.SyncServe());
            // A whole compressed packet can limit the usable capacity.
            ASSERT_EQ(ring->PrebufferTarget(ring->capacity), ring->ReadAvailable());
            ASSERT_GT(ring->ReadAvailable(), 1024u);
            PumpFiring(engine, 4, recovered);
            ASSERT_EQ(generation, ring->generation.load());
            EXPECT_EQ(0u, engine->voices.ReturnTimeouts());
            ASSERT_TRUE(engine->voices.CanYieldRender(sound.source));
            const auto begin = Audible(recovered);
            ASSERT_EQ(256u, begin);
            const auto scale = prefix.left[Audible(prefix) + 511] / signal.planar[511];
            for (auto i = begin; i < begin + 512; ++i) {
                const auto gain = scale * std::min(1.f, (i - begin + 1.f) / 240.f);
                ASSERT_NEAR(signal.planar[start + i] * gain, recovered.left[i], 0.00004f) << i;
                ASSERT_NEAR(signal.planar[signal.planar.size() / 2 + start + i] * gain,
                            recovered.right[i], 0.00004f) << i;
            }
            sound.StopAndRelease(engine);
        }
    }
}

TEST(ElapsedVoice, RateRampAndUnalignedLoopMatchAContinuousReference) {
    for (const auto rate : {44100u, 48000u, 96000u}) for (bool encoded : {false, true}) {
        const ElapsedFixture signal(encoded, rate, 36055u, 571u, 10421u);
        for (bool streamed : {false, true}) for (const auto ratio : {.5f, 1.f, 2.f, 0.f}) {
            SCOPED_TRACE(::testing::Message() << rate << " Vorbis=" << encoded << " stream=" << streamed
                << " pitch=" << ratio);
            PathSet set("elapsed-phase");
            harkentest::Capture reference;
            std::uint64_t frame{}, high{}, low{};
            for (bool enabled : {false, true}) {
                auto config = ElapsedConfig();
                config.elapsedVoiceParkEnabled = enabled;
                EngineSession session(config);
                ASSERT_EQ(VN_OK, session.InitResult());
                auto* engine = session.Engine();
                ASSERT_NO_FATAL_FAILURE(signal.Load(set, streamed));
                RunningSound sound;
                ASSERT_EQ(VN_OK, sound.Start(true, 0.f, 0, ratio == 0.f ? .75f : ratio));
                sound.source = harkentest::RenderHandle(engine, sound.raw);
                ASSERT_NE(0u, sound.source);
                harkentest::Capture audio;
                PumpFiring(engine, 10, audio);
                ASSERT_LT(Audible(audio), audio.left.size());
                if (enabled) {
                    engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, -70.f);
                    ASSERT_EQ(VN_OK, Vn_Update());
                }
                PumpFiring(engine, 24, audio);
                EXPECT_EQ(enabled, engine->voices.IsVirtual(sound.source));
                if (!ratio) ASSERT_EQ(VN_OK, Vn_SetVoicePitch(sound.raw, 1.81f));
                PumpFiring(engine, 63, audio);
                const auto* voice = engine->voices.Resolve(sound.source);
                ASSERT_NE(nullptr, voice);
                const auto& rs = voice->resampler;
                if (enabled) {
                    EXPECT_EQ(frame, rs.SourceFrame());
                    EXPECT_EQ(high, rs.phaseHigh);
                    EXPECT_EQ(low, rs.phaseLow);
                    engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, 0.f);
                    ASSERT_EQ(VN_OK, Vn_Update());
                } else {
                    frame = rs.SourceFrame();
                    high = rs.phaseHigh;
                    low = rs.phaseLow;
                }
                PumpFiring(engine, 12, audio);
                ASSERT_TRUE(engine->voices.HasRender(sound.source));
                ASSERT_EQ(0u, engine->voices.ReturnTimeouts());
                if (!enabled) reference = std::move(audio);
                else {
                    ASSERT_EQ(reference.left.size(), audio.left.size());
                    const auto first = audio.left.size() - 12 * config.blockFrames;
                    for (auto i = first; i < audio.left.size(); ++i) {
                        const auto gain = std::min(1.f, (i - first + 1.f) / 240.f);
                        ASSERT_NEAR(reference.left[i] * gain, audio.left[i], 0.00005f) << i;
                        ASSERT_NEAR(reference.right[i] * gain, audio.right[i], 0.00005f) << i;
                    }
                }
                sound.StopAndRelease(engine);
            }
        }
    }
}

TEST(ElapsedVoice, AnInfiniteContenderCannotSpendAnElapsedReturnTwice) {
    const ElapsedFixture signal(true);
    for (const auto [seats, slots] : {std::pair{1u, 2u}, {2u, 1u}, {2u, 2u}, {0u, 0u}}) {
        for (bool bornQuiet : {false, true}) {
            SCOPED_TRACE(::testing::Message() << seats << "/" << slots << " start=" << bornQuiet);
            auto config = ElapsedConfig();
            config.maxVoices = seats;
            config.maxStreams = slots;
            EngineSession session(config);
            ASSERT_EQ(VN_OK, session.InitResult());
            auto* engine = session.Engine();
            PathSet set("elapsed-contender");
            ASSERT_NO_FATAL_FAILURE(signal.Load(set, true, false, 0.f, 0));
            RunningSound first, second;
            harkentest::Capture audio;
            ASSERT_EQ(VN_OK, first.Start(bornQuiet, bornQuiet ? -80.f : 0.f, 0));
            PumpFiring(engine, 8, audio);
            engine->ledger.ForEachResource([&](auto id, auto...) { first.source = id; });
            ASSERT_NE(0u, first.source);
            if (!bornQuiet) {
                engine->params.SetApiDirect(first.source, harken::kTargetVoiceVolume, -70.f);
                PumpFiring(engine, 5, audio);
            }
            ASSERT_TRUE(engine->voices.IsVirtual(first.source));
            ASSERT_EQ(1u, engine->streams.ReservedReturnCount());
            ASSERT_EQ(1u, engine->voices.OccupiedRenderCount());
            const auto result = second.Start(false);
            const auto expected = seats == 1 ? VN_NO_VOICE : slots == 1 ? VN_NO_STREAM : VN_OK;
            EXPECT_EQ(expected, result);
            PumpFiring(engine, 8, audio);
            if (result == VN_OK) {
                engine->ledger.ForEachResource([&](auto id, auto...) {
                    if (id != first.source) second.source = id;
                });
                ASSERT_NE(0u, second.source);
                ASSERT_TRUE(engine->voices.CanYieldRender(second.source));
                engine->params.SetApiDirect(second.source, harken::kTargetVoiceVolume, -80.f);
                PumpFiring(engine, 4, audio);
                EXPECT_TRUE(engine->voices.HasRender(second.source));
                EXPECT_EQ(1u, engine->ledger.ParkedCount());
                engine->params.SetApiDirect(second.source, harken::kTargetVoiceVolume, 0.f);
            }
            if (bornQuiet) ASSERT_EQ(VN_OK, Vn_SetVoiceVolume(first.raw, 80.f, 0));
            else engine->params.SetApiDirect(first.source, harken::kTargetVoiceVolume, 0.f);
            PumpFiring(engine, 12, audio);
            ASSERT_TRUE(engine->voices.CanYieldRender(first.source));
            EXPECT_EQ(0u, engine->streams.ReservedReturnCount());
            EXPECT_EQ(0u, engine->voices.ReturnTimeouts());
            EXPECT_EQ(result == VN_OK ? 2u : 1u, engine->voices.ActiveCount());
            ASSERT_EQ(VN_OK, Vn_StopAll(0));
            PumpFiring(engine, 12, audio);
            if (first.firing) EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(first.firing));
            if (second.firing) EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(second.firing));
            EXPECT_EQ(0u, engine->voices.ActiveCount());
            EXPECT_EQ(0u, engine->voices.StreamWaitCount());
            EXPECT_EQ(0u, engine->voices.OccupiedRenderCount());
            if (slots) EXPECT_EQ(slots, engine->streams.FreeSlotCount());
        }
    }
}

TEST(ElapsedVoice, StopAllFadesOnlyTheAudibleSourceAndReleasesTheQuietReservation) {
    const ElapsedFixture signal(true);
    for (bool streamed : {false, true}) for (bool direct : {false, true}) {
        SCOPED_TRACE(::testing::Message() << streamed << "/" << direct);
        PathSet set("elapsed-silent-fade");
        auto config = ElapsedConfig();
        config.maxVoices = config.maxStreams = 2;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = session.Engine();
        ASSERT_NO_FATAL_FAILURE(signal.Load(set, streamed));
        RunningSound quiet, live;
        harkentest::Capture audio;
        ASSERT_NO_FATAL_FAILURE(quiet.StartAndLocate(engine, direct, audio));
        engine->params.SetApiDirect(quiet.source, harken::kTargetVoiceVolume, -80.f);
        ASSERT_EQ(VN_OK, live.Start(direct));
        PumpFiring(engine, 10, audio);
        ASSERT_TRUE(engine->voices.IsVirtual(quiet.source));
        ASSERT_EQ(2u, engine->voices.OccupiedRenderCount());
        ASSERT_EQ(streamed ? 1u : 0u, engine->streams.ReservedReturnCount());

        // A prepared return must lose to the accepted group stop. Only
        // the other, still audible source needs the full fade duration.
        engine->params.SetApiDirect(quiet.source, harken::kTargetVoiceVolume, 0.f);
        ASSERT_EQ(VN_OK, Vn_Update());
        ASSERT_EQ(VN_OK, engine->streams.SyncServe());
        ASSERT_EQ(VN_OK, Vn_StopAll(240));
        harkentest::Capture tail;
        PumpFiring(engine, 12, tail);
        ASSERT_FALSE(engine->voices.IsAlive(quiet.source));
        EXPECT_EQ(0u, engine->voices.StreamWaitCount());
        EXPECT_EQ(0u, engine->streams.ReservedReturnCount());
        EXPECT_EQ(1u, engine->voices.OccupiedRenderCount());
        EXPECT_LT(Audible(tail), tail.left.size());
        if (!direct) ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(quiet.firing));
        PumpFiring(engine, 48, tail);
        EXPECT_EQ(0u, engine->voices.OccupiedRenderCount());
        EXPECT_EQ(2u, engine->streams.FreeSlotCount());
        if (!direct) ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(live.firing));
    }
}

void CheckCancelTransferredRingBeforeAttachmentAndIgnoreItsStaleToken(bool dynamic) {
    const ElapsedFixture signal(false);
    for (bool direct : {false, true}) for (unsigned mode = 0; mode < 3; ++mode) {
        if (direct && dynamic) continue;
        SCOPED_TRACE(::testing::Message() << direct << "/" << mode);
        PathSet set("elapsed-stop-transfer");
        EngineSession session(dynamic ? LogicalConfig(2) : ElapsedConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = session.Engine();
        ASSERT_NO_FATAL_FAILURE(signal.Load(set, true));
        RunningSound sound;
        harkentest::Capture audio;
        ASSERT_NO_FATAL_FAILURE(sound.StartAndLocate(engine, direct, audio));
        engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, -70.f);
        PumpFiring(engine, 6, audio);
        ASSERT_TRUE(engine->voices.IsVirtual(sound.source));
        auto* ring = engine->streams.RingOf(0);
        engine->streams.SetThrottled(true);
        engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, 0.f);
        ASSERT_EQ(VN_OK, Vn_Update());
        ASSERT_EQ(harken::StreamSlotState::Active, ring->state.load());
        ASSERT_EQ(nullptr, engine->voices.Resolve(sound.source)->streamRing);
        const auto token = harken::StreamManager::RingToken(0, ring->generation.load());
        if (mode == 0) {
            harken::CommandRecord filler{};
            filler.opcode = harken::kOpcodeStop;
            filler.payload.stop.handle = UINT64_MAX;
            while (engine->commands.HasRoom(1)) ASSERT_TRUE(engine->commands.TryPush(filler));
            const auto head = engine->commands.PublishedHead();
            EXPECT_EQ(VN_BACKPRESSURE, Vn_StopAll(0));
            EXPECT_EQ(head, engine->commands.PublishedHead());
            EXPECT_FALSE(engine->ledger.IsTerminating(sound.source));
            EXPECT_EQ(dynamic ? 0u : 1u, engine->streams.ReservedReturnCount());
            EXPECT_TRUE(engine->voices.IsVirtual(sound.source));
            while (engine->commands.TryPop(filler)) {}
            ASSERT_EQ(VN_OK, Vn_StopAll(0));
        } else if (mode == 1) {
            ASSERT_EQ(VN_OK, direct ? Vn_Stop(sound.raw, 0) : Vn_StopActionFiring(sound.firing, 0));
        } else {
            engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, -80.f);
            ASSERT_EQ(VN_OK, Vn_Update());
        }
        engine->streams.SetThrottled(false);
        harkentest::Capture silence;
        PumpFiring(engine, 12, silence);
        ASSERT_EQ(silence.left.size(), Audible(silence));
        ASSERT_EQ(harken::StreamSlotState::Free, ring->state.load());
        if (mode == 2) {
            ASSERT_TRUE(engine->voices.IsVirtual(sound.source));
            ASSERT_EQ(dynamic ? 0u : 1u, engine->streams.ReservedReturnCount());
            sound.StopAndRelease(engine);
        } else if (!direct) ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(sound.firing));
        ASSERT_EQ(0u, engine->voices.StreamWaitCount());
        ASSERT_EQ(0u, engine->streams.ReservedReturnCount());
        ASSERT_EQ(1u, engine->streams.FreeSlotCount());
        RunningSound successor;
        ASSERT_NO_FATAL_FAILURE(successor.StartAndLocate(engine, direct, audio));
        EXPECT_NE(sound.source, successor.source);
        ASSERT_EQ(ring, engine->voices.Resolve(successor.source)->streamRing);
        EXPECT_FALSE(engine->streams.RetirePreparedSlot(ring, token));
        engine->streams.ReleaseReturn(token);
        harkentest::Capture next;
        PumpFiring(engine, 3, next);
        ASSERT_LT(Audible(next), next.left.size());
        successor.StopAndRelease(engine);
    }
}

TEST(ElapsedVoice, CancelTransferredRingBeforeAttachmentAndIgnoreItsStaleToken) {
    CheckCancelTransferredRingBeforeAttachmentAndIgnoreItsStaleToken(false);
}

TEST(DynamicVoice, CancelTransferredRingBeforeAttachmentAndIgnoreItsStaleToken) {
    CheckCancelTransferredRingBeforeAttachmentAndIgnoreItsStaleToken(true);
}

TEST(ElapsedVoice, PressureSeekDropsTheFrozenFifoAndAnUnheardReplacement) {
    const ElapsedFixture signal(true);
    for (bool prepared : {false, true}) for (bool atEnd : {false, true}) {
        SCOPED_TRACE(::testing::Message() << prepared << "/" << atEnd);
        auto config = ElapsedConfig();
        config.maxStreams = 2;
        config.voiceStealPolicy = 1;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = session.Engine();
        PathSet set("elapsed-pressure-seek");
        ASSERT_NO_FATAL_FAILURE(signal.Load(set, true));
        RunningSound original;
        harkentest::Capture prefix;
        ASSERT_NO_FATAL_FAILURE(original.StartAndLocate(engine, false, prefix));
        auto* voice = engine->voices.Resolve(original.source);
        auto other = harkentest::MakePlayDesc(kSound);
        other.priority = 128;
        VnVoiceHandle newcomer{};
        ASSERT_EQ(VN_OK, harkentest::PlayRaw(&other, &newcomer));
        PumpFiring(engine, 6, prefix);
        ASSERT_TRUE(engine->voices.IsVirtual(original.source));
        ASSERT_TRUE(voice->streamPressureWait);
        ASSERT_FALSE(voice->elapsedVirtual);
        ASSERT_EQ(0u, engine->streams.ReservedReturnCount());
        const auto frozen = voice->resampler.SourceFrame();
        for (auto db : {-80.f, -56.f, 0.f}) {
            engine->params.SetApiDirect(original.source, harken::kTargetVoiceVolume, db);
            PumpFiring(engine, 3, prefix);
            EXPECT_EQ(frozen, voice->resampler.SourceFrame());
        }
        if (prepared) {
            ASSERT_TRUE(engine->voices.PrepareStreamReturn(original.source, engine->streams, 0));
            ASSERT_EQ(0u, engine->streams.FreeSlotCount());
        }
        const auto target = atEnd ? signal.planar.size() / 2 : 48000u;
        // Keep the request inside the duration even after conversion to ms.
        const auto ms = atEnd ? (target - .1) / 48. : 1000.;
        VnActionSeekDescV1 seek{sizeof(seek), 0, original.firing, ms, VN_ACTION_SEEK_ABSOLUTE};
        VnActionSeekTicket ticket{};
        ASSERT_EQ(VN_OK, Vn_SeekActionFiring(&seek, &ticket));
        PumpFiring(engine, 3, prefix);
        VnActionSeekInfoV1 info{sizeof(info)};
        ASSERT_EQ(VN_OK, Vn_QueryActionSeek(ticket, &info));
        ASSERT_EQ(VN_ACTION_SEEK_APPLIED, info.state);
        ASSERT_EQ(target, info.minimumAppliedSourceFrame);
        ASSERT_EQ(VN_OK, Vn_ReleaseActionSeek(ticket));
        if (atEnd) {
            ASSERT_FALSE(engine->voices.IsAlive(original.source));
            ASSERT_EQ(0u, engine->voices.StreamWaitCount());
            ASSERT_EQ(0u, engine->streams.ReservedReturnCount());
            VnActionFiringInfo ended{sizeof(ended)};
            ASSERT_EQ(VN_OK, Vn_QueryActionFiring(original.firing, &ended));
            EXPECT_EQ(VN_ACTION_OUTCOME_SUCCEEDED, ended.outcome);
            ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(original.firing));
            ASSERT_EQ(VN_OK, Vn_Stop(newcomer, 0));
            PumpFiring(engine, 8, prefix);
            EXPECT_EQ(2u, engine->streams.FreeSlotCount());
            continue;
        }
        EXPECT_EQ(harken::kResampleHistoryPad, voice->resampler.SourceFrame());
        ASSERT_EQ(VN_OK, Vn_Stop(newcomer, 0));
        harkentest::Capture returned;
        PumpFiring(engine, 16, returned);
        ASSERT_TRUE(engine->voices.CanYieldRender(original.source));
        ASSERT_EQ(0u, engine->voices.StreamWaitCount());
        ASSERT_EQ(0u, engine->streams.ReservedReturnCount());
        const auto resumed = voice->resampler.SourceFrame() - harken::kResampleHistoryPad;
        ASSERT_GE(resumed, 1024u);
        ASSERT_LE(resumed, returned.left.size());
        const auto begin = returned.left.size() - resumed;
        for (unsigned i = 0; i < 1024; ++i) {
            ASSERT_NEAR(signal.planar[48000 + i], returned.left[begin + i], .00004f) << i;
            ASSERT_NEAR(signal.planar[signal.planar.size() / 2 + 48000 + i], returned.right[begin + i], .00004f) << i;
        }
        original.StopAndRelease(engine);
    }
}

TEST(ElapsedVoice, PressureSeekSupersedesAReadySingleSlotInTheGrantBlock) {
    constexpr auto blocker = harkentest::ObjectId(8382);
    const std::vector<float> silence(16 * 256, 0.f);
    for (bool encoded : {false, true}) {
        const ElapsedFixture signal(encoded);
        for (bool prepared : {false, true}) {
            SCOPED_TRACE(::testing::Message() << encoded << "/" << prepared);
            auto config = ElapsedConfig();
            config.voiceStealPolicy = 1;
            EngineSession session(config);
            ASSERT_EQ(VN_OK, session.InitResult());
            auto* engine = session.Engine();
            PathSet set("elapsed-pressure-single");
            ASSERT_NO_FATAL_FAILURE(signal.Load(set, true));
            auto media = harkentest::MonoDesc(silence, 48000);
            ASSERT_EQ(VN_OK, Vn_RegisterPCM(blocker, &media));
            RunningSound sound;
            harkentest::Capture prefix;
            ASSERT_NO_FATAL_FAILURE(sound.StartAndLocate(engine, false, prefix));
            const auto* voice = engine->voices.Resolve(sound.source);
            auto play = harkentest::MakePlayDesc(blocker);
            play.priority = 128;
            VnVoiceHandle occupant{};
            ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &occupant));
            const auto holder = harkentest::RenderHandle(engine, occupant);
            ASSERT_NE(0u, holder);
            PumpFiring(engine, 6, prefix);
            ASSERT_TRUE(engine->voices.IsVirtual(sound.source));
            ASSERT_TRUE(voice->streamPressureWait);
            ASSERT_FALSE(voice->elapsedVirtual);
            ASSERT_EQ(1u, engine->streams.FreeSlotCount());
            VnActionSeekDescV1 seek{sizeof(seek), 0, sound.firing, 500., VN_ACTION_SEEK_ABSOLUTE};
            VnActionSeekTicket ticket{};
            VnActionSeekInfoV1 info{sizeof(info)};
            if (!prepared) {
                ASSERT_EQ(VN_OK, Vn_SeekActionFiring(&seek, &ticket));
                PumpFiring(engine, 3, prefix);
                ASSERT_EQ(VN_OK, Vn_QueryActionSeek(ticket, &info));
                ASSERT_EQ(VN_ACTION_SEEK_APPLIED, info.state);
                ASSERT_EQ(24000u, info.minimumAppliedSourceFrame);
                ASSERT_EQ(harken::kResampleHistoryPad, voice->resampler.SourceFrame());
                VnActionSeekTicket denied{};
                ASSERT_EQ(VN_IN_USE, Vn_SeekActionFiring(&seek, &denied));
                ASSERT_EQ(VN_OK, Vn_ReleaseActionSeek(ticket));
            }
            auto* ring = engine->streams.RingOf(0);
            if (prepared) {
                // Let the resident occupant finish naturally. The old feed has
                // a grant but cannot produce until this test admits its I/O.
                engine->streams.SetThrottled(true);
                for (int n = 0; n < 16 && !engine->voices.PendingReturnRingToken(sound.source); ++n)
                    PumpFiring(engine, 1, prefix);
                ASSERT_FALSE(engine->voices.IsAlive(holder));
                ASSERT_TRUE(engine->voices.HasRender(sound.source));
                ASSERT_FALSE(engine->voices.CanYieldRender(sound.source));
                ASSERT_TRUE(voice->virtualized);
                ASSERT_TRUE(voice->streamPressureWait);
                ASSERT_EQ(0u, engine->streams.FreeSlotCount());
                ASSERT_EQ(0u, ring->ReadAvailable());
            }
            const auto prior = ring->generation.load();
            seek.positionMs = 1000.;
            ASSERT_EQ(VN_OK, Vn_SeekActionFiring(&seek, &ticket));
            if (prepared) {
                engine->streams.SetThrottled(false);
                ASSERT_EQ(VN_OK, engine->streams.SyncServe());
                ASSERT_GE(ring->ReadAvailable(), 1024u);
                ASSERT_EQ(prior, engine->voices.PendingReturnRingToken(sound.source) >> 32);
            }
            harkentest::Capture audio;
            PumpFiring(engine, 1, audio);
            ASSERT_EQ(VN_OK, Vn_QueryActionSeek(ticket, &info));
            ASSERT_EQ(VN_ACTION_SEEK_APPLIED, info.state);
            ASSERT_EQ(48000u, info.minimumAppliedSourceFrame);
            ASSERT_EQ(VN_OK, Vn_ReleaseActionSeek(ticket));
            ASSERT_EQ(audio.left.size(), Audible(audio));
            ASSERT_EQ(harken::kResampleHistoryPad, voice->resampler.SourceFrame());
            ASSERT_NE(prior, engine->voices.PendingReturnRingToken(sound.source) >> 32);
            PumpFiring(engine, 20, audio);
            ASSERT_TRUE(engine->voices.CanYieldRender(sound.source));
            ASSERT_NE(prior, ring->generation.load());
            ASSERT_EQ(ring->generation.load(), voice->streamRingToken >> 32);
            ASSERT_EQ(0u, engine->voices.StreamWaitCount());
            const auto begin = Audible(audio);
            ASSERT_GE(audio.left.size(), begin + 1024);
            for (unsigned i = 0; i < 1024; ++i) {
                ASSERT_NEAR(signal.planar[48000 + i], audio.left[begin + i], .00004f) << i;
                ASSERT_NEAR(signal.planar[signal.planar.size() / 2 + 48000 + i], audio.right[begin + i], .00004f) << i;
            }
            sound.StopAndRelease(engine);
            ASSERT_EQ(1u, engine->streams.FreeSlotCount());
        }
    }
}

TEST(ElapsedVoice, SidechainAndLiveInsertsAreProtectedButBusSilenceIsNotAVoiceMetric) {
    std::vector<float> samples(48000, .2f);
    auto config = ElapsedConfig();
    config.fxSlotsPerVoice = config.fxSlotsPerBus = 1;
    config.compressorEffectPoolCapacity = 1;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    const auto media = harkentest::MonoDesc(samples, 48000);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(kSound, &media));
    const auto attenuation = harkentest::ObjectId(8353);
    auto profile = harkentest::MakeAttenuationDesc(1.f, 100.f);
    profile.coneEnabled = 1;
    profile.coneInnerDeg = 30.f;
    profile.coneOuterDeg = 90.f;
    profile.coneOuterGainDb = -32.f;
    profile.coneOuterLowpassHz = 20000.f;
    ASSERT_EQ(VN_OK, Vn_RegisterAttenuation(attenuation, &profile));
    const auto bus = harkentest::ObjectId(8354);
    ASSERT_EQ(VN_OK, Vn_CreateBus(bus, VN_BUS_MASTER));
    VnCompressorDesc compressor{sizeof(compressor)};
    compressor.thresholdDb = -40.f;
    compressor.ratio = 20.f;
    compressor.attackMs = .1f;
    compressor.releaseMs = 100.f;
    ASSERT_EQ(VN_OK, Vn_SetBusEffect(bus, 0, VN_EFFECT_COMPRESSOR,
        reinterpret_cast<const VnEffectDesc*>(&compressor)));
    auto play = harkentest::MakePlayDesc3D(kSound, 1.f, 0.f, 0.f);
    VnVoiceHandle handle{};
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &handle));
    ASSERT_EQ(VN_OK, Vn_BindVoiceAttenuation(handle, attenuation));
    ASSERT_EQ(VN_OK, Vn_SetVoiceOrientation(handle, {-1.f, 0.f, 0.f}));
    ASSERT_EQ(VN_OK, Vn_SetVoiceSend(handle, 0, bus, -12.f));
    const auto source = harkentest::RenderHandle(engine, handle);
    ASSERT_NE(0u, source);
    harkentest::Capture audio;
    ASSERT_EQ(VN_OK, Vn_SetBusVolume(VN_BUS_MASTER, -90.f, 0));
    PumpFiring(engine, 4, audio);
    ASSERT_TRUE(engine->voices.CanYieldRender(source));
    ASSERT_EQ(VN_OK, Vn_SetBusVolume(VN_BUS_MASTER, 0.f, 0));
    VnEffectDynamicRouteDesc route{sizeof(route)};
    route.signalForm = VN_DYNAMIC_SIGNAL_RAW_AUDIO;
    route.sourceKind = VN_DYNAMIC_SOURCE_VOICE;
    route.tap = VN_DYNAMIC_TAP_VOICE_POST_GAIN_PRE_SPATIAL;
    route.sourceVoiceHandle = handle;
    route.expectedEffectType = VN_EFFECT_COMPRESSOR;
    ASSERT_EQ(VN_OK, Vn_SetBusEffectDynamicRoute(bus, 0, 0, &route));
    ASSERT_EQ(VN_OK, Vn_SetVoicePosition(handle, {110.f, 0.f, 0.f}));
    PumpFiring(engine, 4, audio);
    EXPECT_TRUE(engine->voices.CanYieldRender(source));
    ASSERT_EQ(VN_OK, Vn_ClearBusEffectDynamicRoute(bus, 0, 0, VN_EFFECT_COMPRESSOR));
    VnFeedbackDelayDesc delay{sizeof(delay)};
    delay.delayMs = 10.f;
    delay.feedback = .5f;
    delay.wet = delay.dry = 1.f;
    ASSERT_EQ(VN_OK, Vn_SetVoiceEffect(handle, 0, VN_EFFECT_FEEDBACK_DELAY,
        reinterpret_cast<const VnEffectDesc*>(&delay)));
    PumpFiring(engine, 6, audio);
    EXPECT_TRUE(engine->voices.CanYieldRender(source));
    ASSERT_EQ(VN_OK, Vn_ClearVoiceEffect(handle, 0));
    PumpFiring(engine, 6, audio);
    ASSERT_TRUE(engine->voices.IsVirtual(source));
    ASSERT_EQ(VN_OK, Vn_SetVoicePosition(handle, {1.f, 0.f, 0.f}));
    ASSERT_EQ(VN_OK, Vn_SetVoiceVolume(handle, -36.f, 0));
    ASSERT_EQ(VN_OK, Vn_SetVoiceOrientation(handle, {1.f, 0.f, 0.f}));
    PumpFiring(engine, 6, audio);
    EXPECT_TRUE(engine->voices.IsVirtual(source));
    ASSERT_EQ(VN_OK, Vn_SetVoiceOrientation(handle, {-1.f, 0.f, 0.f}));
    harkentest::Capture resumed;
    PumpFiring(engine, 8, resumed);
    EXPECT_TRUE(engine->voices.CanYieldRender(source));
    EXPECT_LT(Audible(resumed), resumed.left.size());
    ASSERT_EQ(VN_OK, Vn_Stop(handle, 0));
    PumpFiring(engine, 8, audio);
    EXPECT_FALSE(engine->voices.IsAlive(source));
}

void CheckOneFrameShortTimesOutWithoutControlUpdatesAndLogsOnceAfterDrain(bool dynamic) {
    const ElapsedFixture signal(false);
    auto cfg = dynamic ? LogicalConfig(2) : ElapsedConfig();
    std::vector<std::string> notices;
    cfg.logUserData = &notices;
    cfg.logCallback = [](void* user, std::uint32_t, std::uint32_t code, const char* msg) {
        if (code == harken::kLogCodeStreamReturnTimeout)
            static_cast<std::vector<std::string>*>(user)->emplace_back(msg);
    };
    EngineSession session(cfg);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    PathSet set("elapsed-short");
    ASSERT_NO_FATAL_FAILURE(signal.Load(set, true));
    RunningSound sound;
    harkentest::Capture audio;
    ASSERT_NO_FATAL_FAILURE(sound.StartAndLocate(engine, false, audio));
    engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, -70.f);
    PumpFiring(engine, 6, audio);
    ASSERT_TRUE(engine->voices.IsVirtual(sound.source));
    const auto* voice = engine->voices.Resolve(sound.source);
    const auto needed = voice->prebufferTargetFrames;
    ASSERT_GT(needed, 1u);
    engine->streams.SetMaxServeFramesForTest(needed - 1);
    engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, 0.f);
    ASSERT_EQ(VN_OK, Vn_Update());
    ASSERT_EQ(VN_OK, engine->streams.SyncServe());
    auto* ring = engine->streams.RingOf(0);
    ASSERT_EQ(needed - 1, ring->ReadAvailable());
    engine->streams.SetThrottled(true);
    harkentest::Capture output;
    harkentest::PumpAndCapture(engine, 31, output);
    EXPECT_EQ(256u, voice->returnFramesLeft);
    EXPECT_EQ(0u, engine->voices.ReturnTimeouts());
    harkentest::PumpAndCapture(engine, 2, output);
    EXPECT_EQ(1u, engine->voices.ReturnTimeouts());
    EXPECT_TRUE(notices.empty());
    engine->streams.SetThrottled(false);
    engine->streams.SetMaxServeFramesForTest(0);
    PumpFiring(engine, 16, output);
    ASSERT_EQ(output.left.size(), Audible(output));
    EXPECT_FALSE(engine->voices.IsAlive(sound.source));
    EXPECT_EQ(1u, engine->voices.ReturnTimeouts());
    ASSERT_EQ(1u, notices.size());
    EXPECT_NE(std::string::npos, notices[0].find(std::to_string(sound.source)));
    EXPECT_NE(std::string::npos, notices[0].find("8192"));
    EXPECT_EQ(1u, engine->streams.FreeSlotCount());
    EXPECT_EQ(0u, engine->streams.ReservedReturnCount());
    ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(sound.firing));
}

TEST(ElapsedVoice, OneFrameShortTimesOutWithoutControlUpdatesAndLogsOnceAfterDrain) {
    CheckOneFrameShortTimesOutWithoutControlUpdatesAndLogsOnceAfterDrain(false);
}

TEST(DynamicVoice, OneFrameShortTimesOutWithoutControlUpdatesAndLogsOnceAfterDrain) {
    CheckOneFrameShortTimesOutWithoutControlUpdatesAndLogsOnceAfterDrain(true);
}

TEST(ElapsedVoice, ScheduledSoundUsesTheLastResolvedLevelBeforeItsFirstSample) {
    for (bool encoded : {false, true}) for (bool delayed : {false, true}) {
        const ElapsedFixture signal(encoded);
        for (bool stream : {false, true}) for (bool returnBeforeStart : {false, true}) {
            SCOPED_TRACE(::testing::Message() << encoded << stream << delayed << returnBeforeStart);
            harkentest::Capture reference;
            for (bool enabled : {false, true}) {
                auto config = ElapsedConfig();
                config.audibilityParkEnabled = config.elapsedVoiceParkEnabled = enabled;
                EngineSession session(config);
                ASSERT_EQ(VN_OK, session.InitResult());
                auto* engine = session.Engine();
                PathSet set("elapsed-level-before-start");
                ASSERT_NO_FATAL_FAILURE(signal.Load(set, stream, false, 0.f, 1, delayed ? 300000000 : 0));
                RunningSound sound;
                ASSERT_EQ(VN_OK, sound.Start(false));
                harkentest::Capture output;
                if (delayed) PumpFiring(engine, 14, output);
                ASSERT_EQ(VN_OK, Vn_Update());
                engine->ledger.ForEachResource([&](auto id, auto...) { sound.source = id; });
                ASSERT_NE(0u, sound.source);
                ASSERT_EQ(delayed ? harken::kVoiceSnapshotPreparing : harken::kVoiceSnapshotInactive,
                          engine->voices.RenderedState(sound.source));
                engine->params.SetAttenuationSlot(sound.source, harken::kTargetVoiceVolume, -80.f);
                ASSERT_EQ(VN_OK, Vn_Update());
                if (delayed) PumpFiring(engine, 12, output);
                EXPECT_EQ(enabled, engine->voices.HoldsElapsedSeat(sound.source));
                if (returnBeforeStart) {
                    engine->params.ClearAttenuationSlot(sound.source, harken::kTargetVoiceVolume);
                }
                ASSERT_EQ(VN_OK, Vn_Update());
                if (delayed) PumpFiring(engine, 28, output);
                ASSERT_EQ(output.left.size(), Audible(output));
                EXPECT_EQ(0u, engine->voiceParkedCount);
                EXPECT_EQ(0u, engine->voiceReturnedCount);
                EXPECT_EQ(0u, engine->streams.ReservedReturnCount());
                PumpFiring(engine, 18, output);
                if (!enabled) {
                    reference = output;
                } else if (returnBeforeStart) {
                    ASSERT_LT(Audible(reference), reference.left.size());
                    EXPECT_EQ(Audible(reference), Audible(output));
                    EXPECT_TRUE(reference.left == output.left);
                    EXPECT_TRUE(reference.right == output.right);
                    EXPECT_EQ(0u, engine->voiceParkedCount);
                } else {
                    EXPECT_EQ(output.left.size(), Audible(output));
                    EXPECT_TRUE(engine->voices.IsVirtual(sound.source));
                    EXPECT_EQ(1u, engine->voiceParkedCount);
                }
                EXPECT_EQ(0u, engine->voiceReturnedCount);
                sound.StopAndRelease(engine);
            }
        }
    }
}

TEST(ElapsedVoice, DeferredQuietStartDoesNotAdvanceBeforeItsOffsetOrOutliveCancellation) {
    const ElapsedFixture signal(true, 48000, 12007);
    for (unsigned stopAt : {0u, 14u, 64u, 108u}) {
        SCOPED_TRACE(stopAt);
        EngineSession session(ElapsedConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = session.Engine();
        PathSet set("elapsed-delayed");
        ASSERT_NO_FATAL_FAILURE(signal.Load(set, true, false, -80.f, 1, 300000000));
        RunningSound sound;
        ASSERT_EQ(VN_OK, sound.Start(false));
        harkentest::Capture audio;
        for (unsigned i = 0; i < 128; ++i) {
            if (i == stopAt && stopAt != 108) ASSERT_EQ(VN_OK, Vn_StopActionFiring(sound.firing, 0));
            PumpFiring(engine, 1, audio);
            if (i == 30 && stopAt <= 14) {
                // The scheduled page may still owe a withdrawal acknowledgement.
                // Its voice, stream and prebuffer must already have been returned.
                EXPECT_EQ(0u, engine->voices.OccupiedRenderCount());
                EXPECT_EQ(0u, engine->streams.ReservedReturnCount());
                EXPECT_EQ(1u, engine->streams.FreeSlotCount());
            }
            if (i < 56) EXPECT_EQ(0u, engine->streams.ReservedReturnCount());
            if (i == 62 && stopAt > 14) {
                engine->ledger.ForEachResource([&](auto id, auto...) { sound.source = id; });
                ASSERT_NE(0u, sound.source);
                EXPECT_TRUE(engine->voices.IsVirtual(sound.source));
                EXPECT_EQ(1u, engine->streams.ReservedReturnCount());
                const auto position = engine->voices.Resolve(sound.source)->resampler.SourceFrame();
                EXPECT_GT(position, harken::kResampleHistoryPad);
                EXPECT_LE(position - harken::kResampleHistoryPad, 63 * 256 - 14400);
            }
        }
        ASSERT_EQ(audio.left.size(), Audible(audio));
        VnActionFiringInfo info{sizeof(info)};
        ASSERT_EQ(VN_OK, Vn_QueryActionFiring(sound.firing, &info));
        EXPECT_EQ(stopAt == 108 ? VN_ACTION_OUTCOME_SUCCEEDED : VN_ACTION_OUTCOME_CANCELLED, info.outcome);
        ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(sound.firing));
        EXPECT_EQ(0u, engine->voices.OccupiedRenderCount());
        EXPECT_EQ(0u, engine->voices.StreamWaitCount());
        EXPECT_EQ(0u, engine->streams.ReservedReturnCount());
        EXPECT_EQ(1u, engine->streams.FreeSlotCount());
    }
}

TEST(ElapsedVoice, ReturnedSamplesStraddleIndexAndTrimBoundaries) {
    const ElapsedFixture signal(true);
    for (bool streamed : {false, true}) {
        for (unsigned frame : {3922u, 3923u, 3924u, 4095u, 4096u, 4097u}) {
            SCOPED_TRACE(::testing::Message() << streamed << " frame=" << frame);
            EngineSession session(ElapsedConfig());
            ASSERT_EQ(VN_OK, session.InitResult());
            auto* engine = session.Engine();
            PathSet set("elapsed-index");
            ASSERT_NO_FATAL_FAILURE(signal.Load(set, streamed));
            RunningSound sound;
            harkentest::Capture audio;
            ASSERT_NO_FATAL_FAILURE(sound.StartAndLocate(engine, false, audio));
            const auto gain = audio.left[Audible(audio) + 511] / signal.planar[511];
            engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, -80.f);
            PumpFiring(engine, 6, audio);
            ASSERT_TRUE(engine->voices.IsVirtual(sound.source));
            VnActionSeekDescV1 seek{sizeof(seek), 0, sound.firing, (frame - 256u) / 48., VN_ACTION_SEEK_ABSOLUTE};
            VnActionSeekTicket ticket{};
            ASSERT_EQ(VN_OK, Vn_SeekActionFiring(&seek, &ticket));
            PumpFiring(engine, 1, audio);
            VnActionSeekInfoV1 applied{sizeof(applied)};
            ASSERT_EQ(VN_OK, Vn_QueryActionSeek(ticket, &applied));
            ASSERT_EQ(VN_ACTION_SEEK_APPLIED, applied.state);
            ASSERT_EQ(frame - 256u, applied.minimumAppliedSourceFrame);
            ASSERT_EQ(VN_OK, Vn_ReleaseActionSeek(ticket));
            engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, 0.f);
            ASSERT_EQ(VN_OK, Vn_Update());
            harkentest::Capture output;
            PumpFiring(engine, 4, output);
            ASSERT_EQ(0u, Audible(output));
            for (unsigned i = 0; i < 1024; ++i) {
                const auto scale = gain * std::min(1.f, (i + 1.f) / 240.f);
                ASSERT_NEAR(signal.planar[frame + i] * scale, output.left[i], .00004f) << i;
                ASSERT_NEAR(signal.planar[signal.planar.size() / 2 + frame + i] * scale,
                            output.right[i], .00004f) << i;
            }
            sound.StopAndRelease(engine);
        }
    }
}

TEST(ElapsedVoice, FiniteLoopsKeepTheirRemainingPassesAndEndOnTheReferenceBlock) {
    for (unsigned rate : {44100u, 48000u, 96000u}) for (bool encoded : {false, true}) {
        const ElapsedFixture signal(encoded, rate, 24037u, 117u, 5616u);
        for (bool stream : {false, true}) for (float ratio : {.5f, 1.f, 2.f}) {
            SCOPED_TRACE(::testing::Message() << rate << "/" << encoded << stream << "/" << ratio);
            harkentest::Capture reference;
            unsigned expectedEnd = 0;
            for (bool park : {false, true}) {
                auto config = ElapsedConfig();
                config.elapsedVoiceParkEnabled = park;
                EngineSession session(config);
                ASSERT_EQ(VN_OK, session.InitResult());
                auto* engine = session.Engine();
                PathSet set("elapsed-loop-count");
                ASSERT_NO_FATAL_FAILURE(signal.Load(set, stream));
                RunningSound sound;
                ASSERT_EQ(VN_OK, sound.Start(true, 0.f, 4, ratio));
                sound.source = harkentest::RenderHandle(engine, sound.raw);
                ASSERT_NE(0u, sound.source);
                harkentest::Capture audio;
                PumpFiring(engine, 3, audio);
                ASSERT_LT(Audible(audio), audio.left.size());
                if (park) {
                    engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, -80.f);
                    ASSERT_EQ(VN_OK, Vn_Update());
                }
                const unsigned virtualBlocks = static_cast<unsigned>(13000. * 48000. / (rate * ratio * 256)) - 3;
                PumpFiring(engine, virtualBlocks, audio);
                ASSERT_EQ(park, engine->voices.IsVirtual(sound.source));
                if (park) {
                    engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, 0.f);
                    ASSERT_EQ(VN_OK, Vn_Update());
                }
                harkentest::Capture tail;
                unsigned block = 0;
                while (engine->voices.IsAlive(sound.source) && block < 500) {
                    PumpFiring(engine, 1, tail);
                    ++block;
                }
                EXPECT_LT(block, 500u);
                if (!park) {
                    expectedEnd = block;
                    reference = std::move(tail);
                } else {
                    ASSERT_EQ(expectedEnd, block);
                    ASSERT_EQ(reference.left.size(), tail.left.size());
                    ASSERT_EQ(0u, Audible(tail));
                    for (unsigned i = 0; i < tail.left.size(); ++i) {
                        const float fade = std::min(1.f, (1.f + i) / 240.f);
                        ASSERT_NEAR(reference.left[i] * fade, tail.left[i], .00005f) << i;
                        ASSERT_NEAR(reference.right[i] * fade, tail.right[i], .00005f) << i;
                    }
                }
            }
        }
    }
}

void CheckFailedReturnDoesNotCompleteAnActionSuccessfullyOrReuseTheFailedRing(bool dynamic) {
    for (auto reason : {harken::StreamTerminalReason::ProducerFailure,
                        harken::StreamTerminalReason::IntegrityAbort}) {
        SCOPED_TRACE(static_cast<unsigned>(reason));
        const ElapsedFixture fixture(true);
        PathSet set("elapsed-return-failure");
        EngineSession session(dynamic ? LogicalConfig(2) : ElapsedConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = session.Engine();
        ASSERT_NO_FATAL_FAILURE(fixture.Load(set, true));
        RunningSound sound;
        harkentest::Capture audio;
        ASSERT_NO_FATAL_FAILURE(sound.StartAndLocate(engine, false, audio));
        engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, -80.f);
        PumpFiring(engine, 8, audio);
        ASSERT_TRUE(engine->voices.IsVirtual(sound.source));
        engine->streams.SetThrottled(true);
        engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, 0.f);
        ASSERT_EQ(VN_OK, Vn_Update());
        auto* ring = engine->streams.RingOf(0);
        ASSERT_EQ(harken::StreamSlotState::Active, ring->state.load());
        const auto failed = ring->generation.load();
        ASSERT_TRUE(ring->MarkEndOfData(reason));
        engine->streams.SetThrottled(false);
        harkentest::Capture silent;
        PumpFiring(engine, 16, silent);
        EXPECT_EQ(silent.left.size(), Audible(silent));
        VnActionFiringInfo info{sizeof(info)};
        ASSERT_EQ(VN_OK, Vn_QueryActionFiring(sound.firing, &info));
        EXPECT_EQ(VN_ACTION_OUTCOME_FAILED, info.outcome);
        EXPECT_NE(VN_ACTION_TERMINAL_DEADLINE, info.terminalReason);
        ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(sound.firing));
        EXPECT_EQ(0u, engine->voices.ReturnTimeouts());
        EXPECT_EQ(0u, engine->voices.StreamWaitCount());
        EXPECT_EQ(0u, engine->streams.ReservedReturnCount());
        EXPECT_EQ(1u, engine->streams.FreeSlotCount());
        EXPECT_EQ(0u, engine->vorbis.states.ActiveBytes());
        RunningSound next;
        harkentest::Capture replay;
        ASSERT_NO_FATAL_FAILURE(next.StartAndLocate(engine, false, replay));
        EXPECT_NE(failed, ring->generation.load());
        next.StopAndRelease(engine);
    }
}

TEST(ElapsedVoice, FailedReturnDoesNotCompleteAnActionSuccessfullyOrReuseTheFailedRing) {
    CheckFailedReturnDoesNotCompleteAnActionSuccessfullyOrReuseTheFailedRing(false);
}

TEST(DynamicVoice, FailedReturnDoesNotCompleteAnActionSuccessfullyOrReuseTheFailedRing) {
    CheckFailedReturnDoesNotCompleteAnActionSuccessfullyOrReuseTheFailedRing(true);
}

void CheckScratchFailureLeavesThePreparedCursorUntouchedUntilACompleteReturn(bool dynamic) {
    const ElapsedFixture fixture(true);
    PathSet set("elapsed-scratch");
    auto config = dynamic ? LogicalConfig(2) : ElapsedConfig();
    if (dynamic) config.streamReturnWindowFrames = config.blockFrames;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    ASSERT_NO_FATAL_FAILURE(fixture.Load(set, true));
    RunningSound sound;
    harkentest::Capture audio;
    ASSERT_NO_FATAL_FAILURE(sound.StartAndLocate(engine, false, audio));
    engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, -80.f);
    PumpFiring(engine, 8, audio);
    ASSERT_TRUE(engine->voices.IsVirtual(sound.source));
    engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, 0.f);
    ASSERT_EQ(VN_OK, Vn_Update());
    auto* ring = engine->streams.RingOf(0);
    auto* voice = engine->voices.Resolve(sound.source);
    ASSERT_EQ(VN_OK, engine->streams.SyncServe());
    ASSERT_GT(ring->ReadAvailable(), 512u);
    const auto position = voice->resampler.SourceFrame();
    const auto generation = ring->generation.load();
    // Enough for the stereo output, but no room for the returning source.
    engine->mixer.ArenaForTests().SetCapacityForTests(2 * 256 * sizeof(float));
    harkentest::Capture silent;
    harkentest::PumpAndCapture(engine, 1, silent);
    engine->mixer.ArenaForTests().RestoreCapacityForTests();
    EXPECT_EQ(silent.left.size(), Audible(silent));
    ASSERT_EQ(0u, engine->voices.ReturnTimeouts());
    ASSERT_TRUE(engine->voices.IsAlive(sound.source));
    ASSERT_TRUE(voice->virtualized);
    EXPECT_EQ(nullptr, voice->streamRing);
    EXPECT_EQ(position + 256, voice->resampler.SourceFrame());
    EXPECT_EQ(0u, ring->readIndex.load());
    EXPECT_EQ(0u, ring->packetRead.load());
    ASSERT_EQ(VN_OK, Vn_Update());
    harkentest::Capture awake;
    PumpFiring(engine, 2, awake);
    ASSERT_TRUE(engine->voices.CanYieldRender(sound.source));
    EXPECT_EQ(generation, ring->generation.load());
    ASSERT_EQ(0u, Audible(awake));
    const auto gain = audio.left[Audible(audio) + 511] / fixture.planar[511];
    for (unsigned i = 0; i < 512; ++i) {
        const auto frame = position - harken::kResampleHistoryPad + 256 + i;
        const auto scale = gain * std::min(1.f, (i + 1.f) / 240.f);
        ASSERT_NEAR(awake.left[i], scale * fixture.planar[frame], 0.00004f) << i;
        ASSERT_NEAR(awake.right[i], scale * fixture.planar[fixture.planar.size() / 2 + frame], 0.00004f) << i;
    }
    sound.StopAndRelease(engine);
}

TEST(ElapsedVoice, ScratchFailureLeavesThePreparedCursorUntouchedUntilACompleteReturn) {
    CheckScratchFailureLeavesThePreparedCursorUntouchedUntilACompleteReturn(false);
}

TEST(DynamicVoice, ScratchFailureLeavesThePreparedCursorUntouchedUntilACompleteReturn) {
    CheckScratchFailureLeavesThePreparedCursorUntouchedUntilACompleteReturn(true);
}

TEST(ElapsedVoice, AShortRingCannotJustifyAFullReturnBlock) {
    const ElapsedFixture fixture(false);
    for (bool direct : {false, true}) for (auto blocks : {1u, 2u}) {
        SCOPED_TRACE(::testing::Message() << direct << "/" << blocks);
        PathSet set("elapsed-short-ring");
        auto config = ElapsedConfig();
        config.streamRingFrames = blocks * config.blockFrames;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = session.Engine();
        ASSERT_NO_FATAL_FAILURE(fixture.Load(set, true));
        RunningSound sound;
        harkentest::Capture audio;
        ASSERT_NO_FATAL_FAILURE(sound.StartAndLocate(engine, direct, audio));
        const auto* voice = engine->voices.Resolve(sound.source);
        const auto old = voice->streamRingToken;
        engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, -80.f);
        PumpFiring(engine, 8, audio);
        ASSERT_TRUE(engine->voices.CanYieldRender(sound.source));
        EXPECT_EQ(0u, engine->streams.ReservedReturnCount());
        engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, 0.f);
        PumpFiring(engine, 2, audio);
        EXPECT_EQ(old, voice->streamRingToken);
        EXPECT_FALSE(voice->starvedThisBlock);
        sound.StopAndRelease(engine);
    }
    PathSet set("elapsed-return-pitch");
    auto config = ElapsedConfig();
    config.streamRingFrames = 2 * config.blockFrames + 1; // Rounded to 1024 frames.
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    ASSERT_NO_FATAL_FAILURE(fixture.Load(set, true));
    RunningSound sound;
    harkentest::Capture audio;
    ASSERT_NO_FATAL_FAILURE(sound.StartAndLocate(engine, true, audio));
    const auto* voice = engine->voices.Resolve(sound.source);
    engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, -80.f);
    PumpFiring(engine, 6, audio);
    ASSERT_TRUE(engine->voices.IsVirtual(sound.source));
    // Pitch changes while virtual. A 4x block leaves no room for history.
    ASSERT_EQ(VN_OK, Vn_SetVoicePitch(sound.raw, 4.f));
    PumpFiring(engine, 6, audio);
    engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, 0.f);
    ASSERT_EQ(VN_OK, Vn_Update());
    harkentest::Capture silent;
    PumpFiring(engine, 2, silent);
    EXPECT_EQ(silent.left.size(), Audible(silent));
    ASSERT_TRUE(engine->voices.IsVirtual(sound.source));
    ASSERT_EQ(VN_OK, Vn_SetVoicePitch(sound.raw, 1.f));
    PumpFiring(engine, 8, audio);
    ASSERT_TRUE(engine->voices.CanYieldRender(sound.source));
    EXPECT_FALSE(voice->starvedThisBlock);
    EXPECT_EQ(0u, engine->voices.ReturnTimeouts());
    sound.StopAndRelease(engine);
}

void CheckPlaybackReadinessTracksTheReturnGenerationAndItsActualBlock(bool dynamic) {
    const ElapsedFixture fixture(true);
    PathSet set("elapsed-receipt");
    EngineSession session(dynamic ? LogicalConfig(2) : ElapsedConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    ASSERT_NO_FATAL_FAILURE(fixture.Load(set, true, true));
    RunningSound sound;
    harkentest::Capture audio;
    ASSERT_NO_FATAL_FAILURE(sound.StartAndLocate(engine, false, audio));
    const auto read = [&] {
        VnActionPlaybackReadinessV1 info{sizeof(info)};
        VnPlaybackReadinessMemberV1 member{};
        EXPECT_EQ(VN_OK, Vn_QueryActionPlaybackReadiness(sound.firing, &info, &member, 1));
        EXPECT_EQ(1u, info.memberCount);
        EXPECT_EQ(sound.source, member.renderActivation);
        return member;
    };
    const auto old = read();
    ASSERT_EQ(VN_PLAYBACK_READINESS_APPLIED, old.state);
    ASSERT_NE(0u, old.ringToken);
    engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, -80.f);
    PumpFiring(engine, 8, audio);
    ASSERT_TRUE(engine->voices.IsVirtual(sound.source));
    const auto quiet = read();
    EXPECT_EQ(VN_PLAYBACK_READINESS_UNKNOWN, quiet.state);
    EXPECT_EQ(0u, quiet.ringToken);
    EXPECT_EQ(UINT64_MAX, quiet.appliedFrame);
    engine->streams.SetThrottled(true);
    engine->params.SetApiDirect(sound.source, harken::kTargetVoiceVolume, 0.f);
    ASSERT_EQ(VN_OK, Vn_Update());
    const auto pending = read();
    EXPECT_EQ(VN_PLAYBACK_READINESS_PREPARING, pending.state);
    EXPECT_NE(0u, pending.ringToken);
    EXPECT_NE(old.ringToken, pending.ringToken);
    EXPECT_EQ(old.sourceGeneration, pending.sourceGeneration);
    EXPECT_EQ(UINT64_MAX, pending.appliedFrame);
    EXPECT_EQ(0u, pending.appliedAudioBlock);
    PumpFiring(engine, 2, audio);
    engine->streams.SetThrottled(false);
    ASSERT_EQ(VN_OK, engine->streams.SyncServe());
    const auto ready = read();
    EXPECT_EQ(VN_PLAYBACK_READINESS_READY, ready.state);
    EXPECT_EQ(pending.ringToken, ready.ringToken);
    EXPECT_EQ(UINT64_MAX, ready.appliedFrame);
    EXPECT_EQ(UINT64_MAX, ready.scheduledFrame);
    const auto block = engine->mixer.BlocksRendered();
    harkentest::Capture returned;
    PumpFiring(engine, 1, returned);
    ASSERT_EQ(0u, Audible(returned));
    const auto applied = read();
    EXPECT_EQ(VN_PLAYBACK_READINESS_APPLIED, applied.state);
    EXPECT_EQ(ready.ringToken, applied.ringToken);
    EXPECT_EQ(block * 256, applied.appliedFrame);
    EXPECT_EQ(applied.appliedFrame, applied.scheduledFrame);
    EXPECT_EQ(block + 1, applied.appliedAudioBlock);
    EXPECT_EQ(old.playableInstance, applied.playableInstance);
    sound.StopAndRelease(engine);
}

TEST(ElapsedVoice, PlaybackReadinessTracksTheReturnGenerationAndItsActualBlock) {
    CheckPlaybackReadinessTracksTheReturnGenerationAndItsActualBlock(false);
}

TEST(DynamicVoice, PlaybackReadinessTracksTheReturnGenerationAndItsActualBlock) {
    CheckPlaybackReadinessTracksTheReturnGenerationAndItsActualBlock(true);
}

} // namespace
