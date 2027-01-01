#include "Common/ObjectIdTestSupport.h"
#include "Common/MusicScore.h"
#include "Common/VoiceLimitFixture.h"
#include "Engine.h"

#include "harken/core/CurrentWorld.h"
#include "harken/core/CurrentWorldCodec.h"
#include "harken/media/CanonicalBusSnapshot.h"
#include <harken/HarkenDevelopment.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

namespace {

class PreviewProjectTransaction : public testing::Test {
protected:
    void SetUp() override {
        config.structSize = sizeof(config);
        config.deviceMode = VN_DEVICE_NULL;
        config.sampleRate = 48000;
        config.blockFrames = 128;
        ASSERT_EQ(VN_OK, Vn_Init(&config));
        harken::ContainerWorldInstallViewV1 world{};
        world.identity.runtimeSemanticFingerprint = harken::ComputeCurrentWorldFingerprintV4(world);
        ASSERT_TRUE(harken::EncodeCurrentWorldShippingBody(world, body));
        desc.structSize = sizeof(desc);
        desc.bodyVintage = harken::kCurrentWorldShippingBodyVintage;
        desc.projectSessionId = 1;
        desc.authoringRevision = 1;
        desc.runtimeEpoch = 1;
        desc.submissionSerial = 1;
        desc.publishedBusFingerprint = 1;
        desc.compileTargetProfileFingerprint = 1;
        desc.ownerId = 1;
        desc.ownerRevision = 1;
        desc.body = body.data();
        desc.bodyBytes = body.size();
        desc.buses = &master;
        desc.busCount = 1;
    }

    void TearDown() override {
        VnPreview_CancelProject(handle);
        EXPECT_EQ(VN_OK, Vn_Term());
    }

    bool Opens(std::uint64_t generation) {
        for (int i = 0; i < 16 && !VnPreview_ProjectIsOpen(generation); ++i) {
            if (Vn_Update() != VN_OK) return false;
            VnPreview_PumpNullMixer(1);
            VnPreview_DrainProjectAcks();
        }
        return VnPreview_ProjectIsOpen(generation) != 0;
    }

    void OpenMusic(harkentest::musichost::Host& host, VnPreviewProjectDescV1& music,
                   std::vector<std::uint8_t>& bytes, std::uint64_t& generation);

    VnConfig config{};
    VnPreviewBusV1 master{VN_BUS_MASTER, VN_BUS_MASTER};
    VnPreviewProjectDescV1 desc{};
    VnPreviewProjectHandle handle = 0;
    std::vector<std::uint8_t> body;
};

TEST_F(PreviewProjectTransaction, MusicUsesRegisteredMediaAndRespondsToLiveVariables) {
    using namespace harkentest::musichost;
    ASSERT_EQ(VN_OK, Vn_Term());
    config = HostConfig();
    ASSERT_EQ(VN_OK, Vn_Init(&config));
    Host host;
    auto& f = host.pack;
    // Each container adds a definition and an occurrence before the leaf.
    f.MakeMatch(Fixture::Stereo(rate, .25f, 0), false, kPlaybackPathRowCapacity / 2);
    f.music.containers.front().rules = {0, 1};
    f.music.rules.push_back({.stableRuleOrdinal = 1, .exitAt = m::ExitAt::Immediate});
    ASSERT_TRUE(f.Build());
    PackCanonicalImage content;
    ASSERT_EQ(VN_OK, ParsePackCanonicalImage(f.content.data(), f.content.size(), &content));
    CurrentWorldBodyImage decoded;
    ASSERT_TRUE(decoded.Decode(content.partitionBody.data(), content.partitionBody.size(), 22,
                              CurrentWorldDecodeMode::StrictPackPartition));
    auto world = *decoded.ProductionView();
    world.variables = &f.variable;
    world.variableCount = 1;
    world.identity.capabilityMask |= kWorldCapabilityVariableDefinitions;
    world.identity.runtimeSemanticFingerprint = ComputeCurrentWorldFingerprintV8(world);
    ASSERT_TRUE(EncodeCurrentWorldBodyV22(world, body));
    const auto original = body;
    desc.bodyVintage = kCurrentWorldBodyVintageV22;
    desc.body = body.data();
    desc.bodyBytes = body.size();
    auto bus = NeutralMasterSnapshotImage();
    auto& profile = bus.busDefinitionSnapshotHeader;
    profile.publicationCapabilityVintage = 5;
    master.parent = {};
    desc.compileTargetProfileFingerprint = profile.compileTargetProfileFingerprint;
    desc.publishedBusFingerprint = CanonicalVolumeBusFingerprint(bus);
    VnPreviewBusVolumeV2 volume{VN_BUS_MASTER, 0, 0};
    VnPreviewProjectDescV4 project{};
    desc.structSize = sizeof(project);
    project.base.base = {desc, &volume, 1, 0, profile.profileVintage, rate, profile.mixLayout,
                         profile.deviceLayout, profile.runtimeCapabilityMask};
    project.busFaderAfterSlots = &bus.busDefinitionBusesV2.front().faderAfterSlot;
    project.busFaderCount = 1;
    ASSERT_EQ(VN_PREVIEW_PREPARE_OK, VnPreview_PrepareProjectV4(&project, &handle));
    std::fill(body.begin(), body.end(), 0);
    const float* planes[] = {f.samples.data(), f.samples.data() + rate};
    VnPCMDesc pcm{sizeof(pcm), rate, 2, VN_PCM_LAYOUT_PLANAR, VN_PCM_POLICY_COPY, 0, rate, nullptr, planes};
    std::uint64_t revision = 0, generation = 0;
    EXPECT_EQ(VN_PREVIEW_COMMIT_INVALID, VnPreview_CommitProject(handle, &generation));
    EXPECT_EQ(0u, generation);
    EXPECT_FALSE(VnPreview_HasAction(f.actionId));
    ASSERT_EQ(VN_OK, VnPreview_RegisterPcm(f.soundId, &pcm, 0, 0, &revision));
    ASSERT_EQ(Fixture::MediaRevision(f.samples), revision);
    ASSERT_EQ(VN_PREVIEW_COMMIT_OK, VnPreview_CommitProject(handle, &generation));
    for (unsigned i = 0; i < 16 && !VnPreview_ProjectIsOpen(generation); ++i) {
        host.Render(1);
        VnPreview_DrainProjectAcks();
    }
    ASSERT_TRUE(VnPreview_ProjectIsOpen(generation));
    ASSERT_TRUE(VnPreview_HasAction(f.actionId));
    VnPostActionDesc post{sizeof(post), 0, f.actionId};
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &host.firing));
    host.Render(24);
    ASSERT_GT(host.pcm.back(), .1f);
    auto* engine = harken::detail::ActiveEngine();
    ASSERT_NE(nullptr, engine);
    VnVoiceHandle voice = 0;
    for (const auto& path : engine->playbackPaths) {
        if (path.soundId != f.soundId || !engine->voices.IsAlive(path.voiceInstance)) continue;
        ASSERT_GT(path.Rows().size(), kPlaybackPathRowCapacity);
        voice = path.voiceInstance;
        break;
    }
    ASSERT_NE(0u, voice);
    EXPECT_EQ(generation, VnPreview_QueryVoiceWorldGeneration(voice));
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1));
    host.Render(24);
    EXPECT_FLOAT_EQ(0, host.pcm.back());
    EXPECT_EQ(0u, VnPreview_QueryVoiceWorldGeneration(voice));
    ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 0));
    host.Render(24);
    EXPECT_GT(host.pcm.back(), .1f);

    VnPreviewPlayPlayableDescV2 play{sizeof(play), VN_PREVIEW_PLAYABLE_KIND_CONTAINER, f.rootId};
    VnPreviewResetPlayableDescV2 reset{sizeof(reset), VN_PREVIEW_PLAYABLE_KIND_CONTAINER, f.rootId};
    VnPreviewPlayableHandle instance = 0;
    engine->actionFirings.SetResultAllocationFailureForTests(true);
    EXPECT_EQ(VN_PREVIEW_NO_VOICE, VnPreview_PlayPlayable(&play, &instance));
    EXPECT_EQ(0u, instance);
    EXPECT_EQ(VN_PREVIEW_NO_VOICE, VnPreview_ResetPlayable(&reset));
    engine->actionFirings.SetResultAllocationFailureForTests(false);
    ASSERT_NO_FATAL_FAILURE(host.Stop());

    ASSERT_EQ(VN_PREVIEW_OK, VnPreview_PlayPlayable(&play, &instance));
    ASSERT_NE(0u, instance);
    VnPreviewPlayableStateV2 state{};
    state.structSize = sizeof(state);
    ASSERT_EQ(VN_PREVIEW_OK, VnPreview_QueryPlayable(instance, &state));
    EXPECT_EQ(f.rootId, state.stableId);
    EXPECT_EQ(generation, state.worldGeneration);
    host.Render(24);
    ASSERT_GT(host.pcm.back(), .1f);
    VnPreviewProjectHandle invalid = 0;
    EXPECT_EQ(VN_PREVIEW_PREPARE_INVALID_WORLD, VnPreview_PrepareProjectV4(&project, &invalid));
    EXPECT_EQ(0u, invalid);
    EXPECT_TRUE(VnPreview_ProjectIsOpen(generation));
    EXPECT_TRUE(VnPreview_HasAction(f.actionId));

    auto& retry = project.base.base.base;
    retry.body = original.data();
    retry.ownerBaseRevision = 1;
    retry.ownerRevision = retry.authoringRevision = retry.submissionSerial = 2;
    ASSERT_EQ(VN_PREVIEW_PREPARE_OK, VnPreview_PrepareProjectV4(&project, &handle));
    std::uint64_t same = 0;
    ASSERT_EQ(VN_PREVIEW_COMMIT_OK, VnPreview_CommitProject(handle, &same));
    EXPECT_EQ(generation, same);
    host.Render(16);
    VnPreview_DrainProjectAcks();
    EXPECT_TRUE(VnPreview_ProjectIsOpen(same));
    EXPECT_GT(host.pcm.back(), .1f);
    ASSERT_EQ(VN_PREVIEW_OK, VnPreview_QueryPlayable(instance, &state));
    EXPECT_EQ(generation, state.worldGeneration);
    ASSERT_EQ(VN_PREVIEW_OK, VnPreview_StopPlayable(instance, 0));
    host.Render(24);
    EXPECT_FLOAT_EQ(0, host.pcm.back());
    EXPECT_EQ(VN_PREVIEW_OK, VnPreview_ResetPlayable(&reset));
}

TEST_F(PreviewProjectTransaction, VoiceLimitsArePrivateUntilCommitAndKeepLiveSoundAge) {
    using namespace harkentest::musichost;
    using harkentest::limits::Image;
    using harkentest::limits::Node;
    ASSERT_EQ(VN_OK, Vn_Term());
    config = HostConfig();
    config.maxVoices = 8;
    ASSERT_EQ(VN_OK, Vn_Init(&config));
    Host host;
    auto& pack = host.pack;
    pack.MakeMatch(Fixture::Stereo(2 * rate, .125f, 0));
    ASSERT_TRUE(pack.Build());
    PackCanonicalImage content;
    ASSERT_EQ(VN_OK, ParsePackCanonicalImage(pack.content.data(), pack.content.size(), &content));
    CurrentWorldBodyImage decoded;
    ASSERT_TRUE(decoded.Decode(content.partitionBody.data(), content.partitionBody.size(), 22,
                               CurrentWorldDecodeMode::StrictPackPartition));
    auto world = *decoded.ProductionView();
    world.variables = &pack.variable;
    world.variableCount = 1;
    world.identity.capabilityMask |= kWorldCapabilityVariableDefinitions;
    world.identity.runtimeSemanticFingerprint = ComputeCurrentWorldFingerprintV8(world);
    ASSERT_TRUE(EncodeCurrentWorldBodyV22(world, body));
    auto bus = NeutralMasterSnapshotImage();
    auto& profile = bus.busDefinitionSnapshotHeader;
    profile.publicationCapabilityVintage = 5;
    master.parent = {};
    desc.compileTargetProfileFingerprint = profile.compileTargetProfileFingerprint;
    desc.publishedBusFingerprint = CanonicalVolumeBusFingerprint(bus);
    desc.bodyVintage = kCurrentWorldBodyVintageV22;
    desc.body = body.data();
    desc.bodyBytes = body.size();
    VnPreviewBusVolumeV2 volume{VN_BUS_MASTER, 0, 0};
    VnPreviewProjectDescV5 project{};
    desc.structSize = sizeof(project);
    project.base.base.base = {desc, &volume, 1, 0, profile.profileVintage, rate, profile.mixLayout,
                              profile.deviceLayout, profile.runtimeCapabilityMask};
    project.base.busFaderAfterSlots = &bus.busDefinitionBusesV2.front().faderAfterSlot;
    project.base.busFaderCount = 1;
    project.voiceLimitVintage = HK_PACK_VOICE_LIMITS_VINTAGE;
    auto prepare = [&](const std::vector<std::uint8_t>& bytes) {
        project.voiceLimits = bytes.data();
        project.voiceLimitBytes = bytes.size();
        return VnPreview_PrepareProjectV5(&project, &handle);
    };
    const float* planes[] = {pack.samples.data(), pack.samples.data() + 2 * rate};
    VnPCMDesc pcm{sizeof(pcm), rate, 2, VN_PCM_LAYOUT_PLANAR, VN_PCM_POLICY_COPY, 0, 2 * rate, nullptr, planes};
    std::uint64_t revision{}, generation{};
    ASSERT_EQ(VN_OK, VnPreview_RegisterPcm(pack.soundId, &pcm, 0, 0, &revision));
    ASSERT_EQ(VN_PREVIEW_PREPARE_CAPACITY, prepare(Image(9, {{pack.soundId, {}}})));
    EXPECT_EQ(0u, handle);
    ASSERT_EQ(VN_PREVIEW_PREPARE_INVALID_WORLD, prepare(Image(1, {{pack.rootId, {}}})));
    EXPECT_EQ(0u, handle);
    ASSERT_EQ(VN_PREVIEW_PREPARE_OK, prepare(Image(0, {{pack.soundId, {}}})));
    ASSERT_EQ(VN_PREVIEW_COMMIT_OK, VnPreview_CommitProject(handle, &generation));
    host.Render(8);
    VnPreview_DrainProjectAcks();
    ASSERT_TRUE(VnPreview_ProjectIsOpen(generation));
    const VnPostActionDesc post{sizeof(post), 0, pack.actionId};
    const auto start = [&]() {
        VnActionFiringHandle h{};
        EXPECT_EQ(VN_OK, Vn_PostAction(&post, &h));
        return h;
    };
    auto& state = project.base.base.base.base;
    state.ownerBaseRevision = 1;
    state.ownerRevision = state.authoringRevision = state.submissionSerial = 2;
    const auto first = start();
    host.Render(16);
    ASSERT_FLOAT_EQ(.125f, host.pcm.back());
    ASSERT_EQ(VN_PREVIEW_PREPARE_OK, prepare(Image(1, {{pack.soundId, {}}})));
    VnPreview_CancelProject(handle);
    std::uint64_t same{};
    EXPECT_EQ(VN_PREVIEW_COMMIT_INVALID, VnPreview_CommitProject(handle, &same));
    const auto second = start();
    host.Render(16);
    ASSERT_FLOAT_EQ(.25f, host.pcm.back());
    auto bytes = Image(1, {{pack.soundId, {Node{pack.rootId, 1, 0, 1}}}});
    ASSERT_EQ(VN_PREVIEW_PREPARE_OK, prepare(bytes));
    std::fill(bytes.begin(), bytes.end(), 0);
    ASSERT_EQ(VN_PREVIEW_COMMIT_OK, VnPreview_CommitProject(handle, &same));
    EXPECT_EQ(generation, same);
    host.Render(8);
    VnPreview_DrainProjectAcks();
    EXPECT_FLOAT_EQ(.25f, host.pcm.back());
    host.firing = start();
    host.Render(16);
    EXPECT_FLOAT_EQ(.125f, host.pcm.back());
    VnVoiceLimitEventV1 rows[3]{};
    std::uint32_t count{};
    std::uint64_t lost{};
    ASSERT_EQ(VN_OK, Vn_DrainVoiceLimitEvents(rows, 3, &count, &lost));
    ASSERT_EQ(2u, count);
    EXPECT_EQ(0u, lost);
    for (unsigned i = 0; i < 2; ++i) {
        EXPECT_EQ(pack.rootId, rows[i].limitId);
        EXPECT_EQ(i + 1, rows[i].order);
        EXPECT_EQ(0u, rows[i].emitter);
    }
    // A live Match keeps listening after its selected Sound retires.
    // It must not replay either replaced source or hold a physical voice.
    host.RenderTo(frame(2.5));
    EXPECT_EQ(0u, harken::detail::ActiveEngine()->voices.ActiveCount());
    EXPECT_FLOAT_EQ(0, host.pcm.back());
    for (auto firing : {first, second, host.firing})
        EXPECT_EQ(VN_OK, Vn_StopActionFiring(firing, 0));
    host.Render(32);
    for (auto firing : {first, second, host.firing})
        EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));

    state.ownerBaseRevision = 2;
    state.ownerRevision = state.authoringRevision = state.submissionSerial = 3;
    ASSERT_EQ(VN_PREVIEW_PREPARE_OK, prepare(Image(1, {{pack.soundId, {}}})));
    ASSERT_EQ(VN_PREVIEW_COMMIT_OK, VnPreview_CommitProject(handle, &same));
    host.Render(8);
    VnPreview_DrainProjectAcks();
    VnPreviewPlayPlayableDescV2 play{sizeof(play), VN_PREVIEW_PLAYABLE_KIND_SOUND, pack.soundId};
    VnPreviewPlayableHandle preview{};
    ASSERT_EQ(VN_PREVIEW_OK, VnPreview_PlayPlayable(&play, &preview));
    host.Render(16);
    ASSERT_FLOAT_EQ(.125f, host.pcm.back());
    host.firing = start();
    host.Render(16);
    EXPECT_FLOAT_EQ(.125f, host.pcm.back());
    ASSERT_EQ(VN_OK, Vn_DrainVoiceLimitEvents(rows, 3, &count, &lost));
    ASSERT_EQ(1u, count);
    EXPECT_EQ(VN_VOICE_LIMIT_SCOPE_PLATFORM, rows[0].scope);
    EXPECT_EQ(pack.soundId, rows[0].soundId);
    EXPECT_EQ(0u, lost);
    // Raw media audition bypasses authored admission, even when the same
    // registered Sound is already consuming the only platform seat.
    const auto raw = harkentest::MakePlayDesc(pack.soundId);
    VnVoiceHandle rawVoice{};
    ASSERT_EQ(VN_OK, VnPreview_PlayVoiceRaw(&raw, &rawVoice));
    host.Render(12);
    EXPECT_FLOAT_EQ(.25f, host.pcm.back());
    ASSERT_EQ(VN_OK, Vn_DrainVoiceLimitEvents(rows, 3, &count, &lost));
    EXPECT_EQ(0u, count);
    EXPECT_EQ(0u, lost);
    ASSERT_EQ(VN_OK, Vn_Stop(rawVoice, 0));
    host.Render(8);
    EXPECT_FLOAT_EQ(.125f, host.pcm.back());
    ASSERT_EQ(VN_PREVIEW_OK, VnPreview_StopPlayable(preview, 0));
    host.Stop();
}

void PreviewProjectTransaction::OpenMusic(harkentest::musichost::Host& host, VnPreviewProjectDescV1& music,
                                          std::vector<std::uint8_t>& bytes, std::uint64_t& generation) {
    using namespace harkentest::musichost;
    auto& f = host.pack;
    const auto score = f.music.View();
    ContainerWorldInstallViewV1 world{};
    world.identity.projectId = f.project;
    world.sourceBodyVintage = kCurrentWorldBodyVintageV22;
    world.musicProgram = &score;
    world.playableProperties = f.properties.data();
    world.playablePropertyCount = static_cast<std::uint32_t>(f.properties.size());
    world.playableOccurrences = f.occurrences.data();
    world.playableOccurrenceCount = static_cast<std::uint32_t>(f.occurrences.size());
    world.identity.capabilityMask = detail::ComputeCurrentWorldLocalCapabilityMaskV1(world);
    world.identity.runtimeSemanticFingerprint = ComputeCurrentWorldFingerprintV8(world);
    ASSERT_TRUE(EncodeCurrentWorldBodyV22(world, bytes));
    music = desc;
    music.bodyVintage = kCurrentWorldBodyVintageV22;
    music.body = bytes.data();
    music.bodyBytes = bytes.size();
    ASSERT_EQ(VN_PREVIEW_PREPARE_OK, VnPreview_PrepareProject(&music, &handle));
    const float* planes[] = {f.samples.data(), f.samples.data() + rate};
    VnPCMDesc pcm{sizeof(pcm), rate, 2, VN_PCM_LAYOUT_PLANAR, VN_PCM_POLICY_COPY, 0, rate, nullptr, planes};
    std::uint64_t revision = 0;
    ASSERT_EQ(VN_OK, VnPreview_RegisterPcm(f.soundId, &pcm, 0, 0, &revision));
    ASSERT_EQ(VN_PREVIEW_COMMIT_OK, VnPreview_CommitProject(handle, &generation));
    host.Render(16);
    VnPreview_DrainProjectAcks();
    ASSERT_TRUE(VnPreview_ProjectIsOpen(generation));
}

TEST_F(PreviewProjectTransaction, DirectAuditionsSeekOnlyTheSelectedInstance) {
    using namespace harkentest::musichost;
    ASSERT_EQ(VN_OK, Vn_Term());
    config = HostConfig();
    ASSERT_EQ(VN_OK, Vn_Init(&config));
    Host host;
    auto& f = host.pack;
    auto samples = Fixture::Stereo(rate, .125f, 0);
    std::fill_n(samples.begin() + rate / 4, rate / 4, .375f);
    f.MakeSegment(std::move(samples));
    ScoreBuilder builder(f);
    builder.Group({f.music.nodes.front().self}, {}, {});
    f.music.containers.back().mode = m::Mode::Single;
    ASSERT_TRUE(f.RefreshReferences());
    VnPreviewProjectDescV1 music{};
    std::vector<std::uint8_t> bytes;
    std::uint64_t generation = 0;
    ASSERT_NO_FATAL_FAILURE(OpenMusic(host, music, bytes, generation));

    VnActionFiringHandle firing = 99;
    EXPECT_EQ(VN_PREVIEW_INVALID_ARG, VnPreview_QueryPlayableFiring(0, &firing));
    EXPECT_EQ(0u, firing);
    for (const auto& node : f.music.nodes) {
        SCOPED_TRACE(static_cast<unsigned>(node.self.kind));
        VnPreviewPlayPlayableDescV2 play{sizeof(play), static_cast<std::uint32_t>(node.self.kind), node.self.stableId};
        VnPreviewPlayableHandle first = 0, second = 0;
        ASSERT_EQ(VN_PREVIEW_OK, VnPreview_PlayPlayable(&play, &first));
        ASSERT_EQ(VN_PREVIEW_OK, VnPreview_PlayPlayable(&play, &second));
        ASSERT_NO_FATAL_FAILURE(host.Render(12));
        ASSERT_FLOAT_EQ(.25f, host.pcm.back());
        VnActionFiringHandle other = 0;
        ASSERT_EQ(VN_PREVIEW_OK, VnPreview_QueryPlayableFiring(first, &other));
        ASSERT_EQ(VN_PREVIEW_OK, VnPreview_QueryPlayableFiring(second, &firing));
        ASSERT_NE(other, firing);
        // The first quarter-second is .125 and the next is .375. Seeking
        // only the second instance must leave the first contribution intact.
        VnMusicActionControlV1 control{sizeof(control), VN_MUSIC_ACTION_SEEK, firing, rate / 4};
        VnMusicActionStatusV1 status{sizeof(status)};
        ASSERT_EQ(VN_OK, Vn_ControlMusicAction(&control, &status));
        ASSERT_NO_FATAL_FAILURE(host.Render(16));
        control.command = VN_MUSIC_ACTION_QUERY;
        control.positionFrame = 0;
        ASSERT_EQ(VN_OK, Vn_ControlMusicAction(&control, &status));
        EXPECT_EQ(VN_MUSIC_ACTION_PLAYING, status.state);
        EXPECT_EQ(VN_OK, status.result);
        EXPECT_GE(status.positionFrame, rate / 4);
        EXPECT_FLOAT_EQ(.5f, host.pcm.back());
        control.firing = other;
        ASSERT_EQ(VN_OK, Vn_ControlMusicAction(&control, &status));
        EXPECT_LT(status.positionFrame, rate / 4);
        ASSERT_EQ(VN_PREVIEW_OK, VnPreview_StopPlayable(second, 0));
        ASSERT_NO_FATAL_FAILURE(host.Render(12));
        EXPECT_FLOAT_EQ(.125f, host.pcm.back());
        EXPECT_EQ(VN_PREVIEW_STALE_HANDLE, VnPreview_QueryPlayableFiring(second, &firing));
        EXPECT_EQ(0u, firing);
        ASSERT_EQ(VN_PREVIEW_OK, VnPreview_StopPlayable(first, 0));
        ASSERT_NO_FATAL_FAILURE(host.Render(16));
    }

    VnPreviewPlayPlayableDescV2 sound{sizeof(sound), VN_PREVIEW_PLAYABLE_KIND_SOUND, f.soundId};
    VnPreviewPlayableHandle instance = 0;
    ASSERT_EQ(VN_PREVIEW_OK, VnPreview_PlayPlayable(&sound, &instance));
    ASSERT_NO_FATAL_FAILURE(host.Render(12));
    ASSERT_EQ(VN_PREVIEW_OK, VnPreview_QueryPlayableFiring(instance, &firing));
    VnActionSeekDescV1 seek{sizeof(seek), 0, firing, 250.0, VN_ACTION_SEEK_ABSOLUTE};
    VnActionSeekTicket ticket = 0;
    ASSERT_EQ(VN_OK, Vn_SeekActionFiring(&seek, &ticket));
    ASSERT_NO_FATAL_FAILURE(host.Render(16));
    VnActionSeekInfoV1 info{sizeof(info)};
    ASSERT_EQ(VN_OK, Vn_QueryActionSeek(ticket, &info));
    EXPECT_EQ(VN_ACTION_SEEK_APPLIED, info.state);
    EXPECT_FLOAT_EQ(.375f, host.pcm.back());
    EXPECT_EQ(VN_OK, Vn_ReleaseActionSeek(ticket));
    EXPECT_EQ(VN_PREVIEW_OK, VnPreview_StopPlayable(instance, 0));
    ASSERT_NO_FATAL_FAILURE(host.Render(16));
    EXPECT_EQ(VN_PREVIEW_STALE_HANDLE, VnPreview_QueryPlayableFiring(instance, &firing));
    EXPECT_EQ(0u, firing);
}

// The thread that calls the engine can be busy for a while. An audition goes on, as a game does.
TEST_F(PreviewProjectTransaction, AnAuditionStartsAndLoopsWithoutUpdates) {
    using namespace harkentest::musichost;
    ASSERT_EQ(VN_OK, Vn_Term());
    config = HostConfig();
    ASSERT_EQ(VN_OK, Vn_Init(&config));
    Host host;
    ScoreBuilder score(host.pack);
    const auto root = score.Loop(score.Part(.25f, 0, 1));
    ASSERT_TRUE(host.pack.RefreshReferences());
    VnPreviewProjectDescV1 music{};
    std::vector<std::uint8_t> bytes;
    std::uint64_t generation = 0;
    ASSERT_NO_FATAL_FAILURE(OpenMusic(host, music, bytes, generation));
    host.pcm.clear();
    const VnPreviewPlayPlayableDescV2 play{sizeof(play), VN_PREVIEW_PLAYABLE_KIND_CONTAINER, root.stableId};
    VnPreviewPlayableHandle audition = 0;
    ASSERT_EQ(VN_PREVIEW_OK, VnPreview_PlayPlayable(&play, &audition));
    while (host.pcm.size() < 4 * rate) {
        ASSERT_EQ(VN_OK, Vn_RenderHostOutput(host.output.data(), block, 2));
        for (unsigned i = 0; i < block; ++i) host.pcm.push_back(host.output[2 * i]);
        ASSERT_NO_FATAL_FAILURE(harkentest::ElapseHostFrames(block));
    }
    ASSERT_LT(host.Onset(), 16 * block);
    EXPECT_TRUE(std::all_of(host.pcm.begin() + host.Onset(), host.pcm.end(), [](float v) { return v == .25f; }));
    EXPECT_EQ(VN_PREVIEW_OK, VnPreview_StopPlayable(audition, 0));
    ASSERT_NO_FATAL_FAILURE(host.Render(16));
    EXPECT_EQ(0, host.pcm.back());
}

TEST_F(PreviewProjectTransaction, MusicRootsWithoutActionsRetireBeforeReturningToLegacyPreview) {
    using namespace harkentest::musichost;
    ASSERT_EQ(VN_OK, Vn_Term());
    config = HostConfig();
    ASSERT_EQ(VN_OK, Vn_Init(&config));
    Host host;
    auto& f = host.pack;
    f.MakeSegment(Fixture::Stereo(rate, .25f, 0));
    ScoreBuilder builder(f);
    const auto single = builder.Group({f.music.nodes.front().self}, {}, {});
    f.music.containers.back().mode = m::Mode::Single;
    f.music.rows.back().repeat = {2, 0};
    ASSERT_TRUE(f.RefreshReferences());
    VnPreviewProjectDescV1 music{};
    std::vector<std::uint8_t> bytes;
    std::uint64_t generation = 0;
    ASSERT_NO_FATAL_FAILURE(OpenMusic(host, music, bytes, generation));
    const auto score = f.music.View();
    for (const auto& node : score.nodes) {
        SCOPED_TRACE(static_cast<unsigned>(node.self.kind));
        VnPreviewPlayPlayableDescV2 play{sizeof(play), static_cast<std::uint32_t>(node.self.kind), node.self.stableId};
        VnPreviewPlayableHandle instance = 0;
        ASSERT_EQ(VN_PREVIEW_OK, VnPreview_PlayPlayable(&play, &instance));
        const auto before = host.Audible();
        host.Render(224);
        const auto expected = node.self.stableId == single.stableId ? rate : rate / 2;
        EXPECT_EQ(expected, host.Audible() - before);
    }
    for (const auto& item : {f.music.nodes[0].self, f.music.nodes[1].self, f.music.children[1].target}) {
        SCOPED_TRACE(static_cast<unsigned>(item.kind));
        VnPreviewPlayPlayableDescV2 play{sizeof(play), static_cast<std::uint32_t>(item.kind), item.stableId};
        VnPreviewPlayableHandle instance = 0;
        const auto before = host.Audible();
        ASSERT_EQ(VN_PREVIEW_OK, VnPreview_PlayPlayableAtPosition(&play, rate / 4, &instance));
        VnActionFiringHandle borrowed = 0;
        ASSERT_EQ(VN_PREVIEW_OK, VnPreview_QueryPlayableFiring(instance, &borrowed));
        if (item.kind != Kind::Sound) {
            VnMusicActionControlV1 query{sizeof(query), VN_MUSIC_ACTION_QUERY, borrowed, 0};
            VnMusicActionStatusV1 state{};
            state.structSize = sizeof(state);
            ASSERT_EQ(VN_OK, Vn_ControlMusicAction(&query, &state));
            EXPECT_EQ(rate / 4, state.positionFrame);
        }
        ASSERT_NE(0u, instance);
        ASSERT_NO_FATAL_FAILURE(host.Render(160));
        EXPECT_EQ(item.kind == Kind::Sound ? rate * 3 / 4 : rate / 4, host.Audible() - before);
    }
    desc.ownerBaseRevision = 1;
    desc.ownerRevision = desc.authoringRevision = desc.submissionSerial = 2;
    ASSERT_EQ(VN_PREVIEW_PREPARE_OK, VnPreview_PrepareProject(&desc, &handle));
    std::uint64_t next = 0;
    ASSERT_EQ(VN_PREVIEW_COMMIT_OK, VnPreview_CommitProject(handle, &next));
    host.Render(16);
    VnPreview_DrainProjectAcks();
    EXPECT_TRUE(VnPreview_ProjectIsOpen(next));
    EXPECT_FALSE(VnPreview_HasWorldGeneration(generation));

    music.ownerBaseRevision = 2;
    music.ownerRevision = music.authoringRevision = music.submissionSerial = 3;
    ASSERT_EQ(VN_PREVIEW_PREPARE_OK, VnPreview_PrepareProject(&music, &handle));
    ASSERT_EQ(VN_PREVIEW_COMMIT_OK, VnPreview_CommitProject(handle, &generation));
    host.Render(16);
    VnPreview_DrainProjectAcks();
    ASSERT_GT(generation, next);
    ASSERT_TRUE(VnPreview_ProjectIsOpen(generation));
    VnPreviewPlayPlayableDescV2 play{sizeof(play), VN_PREVIEW_PLAYABLE_KIND_SEGMENT, f.rootId};
    VnPreviewPlayableHandle instance = 0;
    ASSERT_EQ(VN_PREVIEW_OK, VnPreview_PlayPlayable(&play, &instance));
    VnPreviewPlayableStateV2 state{};
    state.structSize = sizeof(state);
    ASSERT_EQ(VN_PREVIEW_OK, VnPreview_QueryPlayable(instance, &state));
    EXPECT_EQ(generation, state.worldGeneration);
}

TEST_F(PreviewProjectTransaction, PreparedInputIsOwnedAndCommitsOnlyOnce) {
    ASSERT_EQ(VN_PREVIEW_PREPARE_OK, VnPreview_PrepareProject(&desc, &handle));
    ASSERT_NE(0u, handle);
    std::fill(body.begin(), body.end(), 0);
    master = {};
    std::uint64_t generation = 0;
    ASSERT_EQ(VN_PREVIEW_COMMIT_OK, VnPreview_CommitProject(handle, &generation));
    ASSERT_NE(0u, generation);
    EXPECT_TRUE(Opens(generation));
    std::uint64_t revision = 0;
    EXPECT_TRUE(VnPreview_QueryOwnerRevision(desc.ownerId, &revision));
    EXPECT_EQ(desc.ownerRevision, revision);
    EXPECT_NE(VN_PREVIEW_COMMIT_OK, VnPreview_CommitProject(handle, &generation));
    EXPECT_EQ(0u, generation);
}

TEST_F(PreviewProjectTransaction, CancelAndRestartInvalidateEarlierHandles) {
    for (int i = 0; i < 64; ++i) {
        ASSERT_EQ(VN_PREVIEW_PREPARE_OK, VnPreview_PrepareProject(&desc, &handle));
        VnPreview_CancelProject(handle);
        std::uint64_t generation = 99;
        EXPECT_NE(VN_PREVIEW_COMMIT_OK, VnPreview_CommitProject(handle, &generation));
        EXPECT_EQ(0u, generation);
    }
    ASSERT_EQ(VN_PREVIEW_PREPARE_OK, VnPreview_PrepareProject(&desc, &handle));
    ASSERT_EQ(VN_OK, Vn_Term());
    ASSERT_EQ(VN_OK, Vn_Init(&config));
    std::uint64_t generation = 99;
    EXPECT_NE(VN_PREVIEW_COMMIT_OK, VnPreview_CommitProject(handle, &generation));
    EXPECT_EQ(0u, generation);
}

TEST_F(PreviewProjectTransaction, RefusedCommitLeavesThePublishedProjectIntact) {
    ASSERT_EQ(VN_PREVIEW_PREPARE_OK, VnPreview_PrepareProject(&desc, &handle));
    std::uint64_t first = 0;
    ASSERT_EQ(VN_PREVIEW_COMMIT_OK, VnPreview_CommitProject(handle, &first));
    handle = 0;
    ASSERT_TRUE(Opens(first));

    desc.ownerBaseRevision = 1;
    desc.ownerRevision = 2;
    desc.authoringRevision = 2;
    desc.submissionSerial = 2;
    ASSERT_EQ(VN_PREVIEW_PREPARE_OK, VnPreview_PrepareProject(&desc, &handle));
    ASSERT_EQ(VN_OK, Vn_CreateBus(harkentest::ObjectId(91), VN_BUS_MASTER));
    VnPreview_PumpNullMixer(1);
    ASSERT_EQ(VN_OK, Vn_Update());
    std::uint64_t refused = 99;
    EXPECT_NE(VN_PREVIEW_COMMIT_OK, VnPreview_CommitProject(handle, &refused));
    EXPECT_EQ(0u, refused);
    EXPECT_TRUE(VnPreview_ProjectIsOpen(first));
    std::uint64_t revision = 0;
    ASSERT_TRUE(VnPreview_QueryOwnerRevision(desc.ownerId, &revision));
    EXPECT_EQ(1u, revision);
}

TEST_F(PreviewProjectTransaction, InvalidDescriptorsDoNotReserveAHandle) {
    handle = 99;
    EXPECT_NE(VN_PREVIEW_PREPARE_OK, VnPreview_PrepareProject(nullptr, &handle));
    EXPECT_EQ(0u, handle);
    EXPECT_NE(VN_PREVIEW_PREPARE_OK, VnPreview_PrepareProject(&desc, nullptr));
    --desc.structSize;
    EXPECT_NE(VN_PREVIEW_PREPARE_OK, VnPreview_PrepareProject(&desc, &handle));
    ++desc.structSize;
    const auto size = desc.bodyBytes;
    desc.bodyBytes = 1;
    EXPECT_NE(VN_PREVIEW_PREPARE_OK, VnPreview_PrepareProject(&desc, &handle));
    desc.bodyBytes = size;
    std::array<VnPreviewBusV1, 2> duplicate{master, master};
    desc.buses = duplicate.data();
    desc.busCount = 2;
    EXPECT_NE(VN_PREVIEW_PREPARE_OK, VnPreview_PrepareProject(&desc, &handle));
    EXPECT_EQ(0u, handle);
    duplicate[1] = {harkentest::ObjectId(9), VN_BUS_MASTER};
    const std::array<VnPreviewBusSendV1, 2> sends{{
        {duplicate[1].id, VN_BUS_MASTER}, {duplicate[1].id, VN_BUS_MASTER}}};
    desc.sends = sends.data();
    desc.sendCount = 2;
    EXPECT_NE(VN_PREVIEW_PREPARE_OK, VnPreview_PrepareProject(&desc, &handle));
    EXPECT_EQ(0u, handle);
    desc.sends = nullptr;
    desc.sendCount = 0;
    desc.buses = &master;
    desc.busCount = 1;
    ASSERT_EQ(VN_PREVIEW_PREPARE_OK, VnPreview_PrepareProject(&desc, &handle));
}

}
