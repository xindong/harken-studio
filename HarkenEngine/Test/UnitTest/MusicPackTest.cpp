#include "Common/MusicPackFixture.h"
#include "music/MusicRevision.h"

namespace {
using namespace harkentest::musicpack;

TEST(MusicPack, MixedInitAndMusicContent) {
    for (unsigned i = 0; i < 2; ++i) {
        SCOPED_TRACE(i);
        Fixture f;
        if (i) f.MakeSegment(std::vector<float>(48000, .5f), true);
        else f.MakeMatch(std::vector<float>(48000, .5f));
        ASSERT_TRUE(f.Build());
        for (const auto* bytes : {&f.init, &f.content}) {
            SCOPED_TRACE(bytes == &f.init ? "Init" : "Content");
            PackCanonicalImage image;
            ASSERT_EQ(VN_OK, ParsePackCanonicalImage(bytes->data(), bytes->size(), &image));
            CurrentWorldBodyImage body;
            ASSERT_TRUE(body.Decode(image.partitionBody.data(), image.partitionBody.size(),
                image.partitionHeader.bodyVintage, CurrentWorldDecodeMode::StrictPackPartition));
            ASSERT_NE(nullptr, body.ProductionView());
            EXPECT_EQ(WorldInstallStatus::Ok,
                detail::ValidateCurrentWorldPartitionLocalWithBudget(*body.ProductionView(), {}));
        }
        auto config = harkentest::MakeNullConfig();
        config.maxTriggerDepth = 2;
        const auto file = std::filesystem::path(HARKEN_TEMP_DIR) / "MusicPack" / "Mixed.stream.pack";
        const auto path = file.string();
        if (f.streamed) {
            std::filesystem::create_directories(file.parent_path());
            std::ofstream out(file, std::ios::binary);
            ASSERT_TRUE(out.write(reinterpret_cast<const char*>(f.content.data()), f.content.size()));
        }
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(f, report, f.streamed ? path.c_str() : nullptr));
        auto& packs = session.Engine()->packComposition;
        const auto action = packs.Lookup(f.actionId);
        ASSERT_EQ(VN_OK, action.result);
        PackPlaybackView world;
        ASSERT_TRUE(packs.PlaybackViewAtLease(action.lease, &world));
        m::ResolvedNode root;
        const auto& ref = f.music.nodes.front().self;
        ASSERT_EQ(VN_OK, ResolveMusicNode(world, ref, &root));
        EXPECT_EQ(f.contentId, root.handle.source.ownerStableId);
        EXPECT_EQ(kCurrentWorldBodyVintageV22, root.handle.source.sourceBodyVintage);
        EXPECT_EQ(f.streamed, root.demand.hasStreams);
        EXPECT_EQ(1u, root.demand.simultaneousVoices);
        EXPECT_EQ(i ? 4u : 3u, root.demand.maxFullRows);
        EXPECT_EQ(i ? 1u : 2u, root.demand.maxSignalRows);
        std::vector<m::MusicPathStep> steps;
        if (i) {
            m::ResolvedNode track;
            ASSERT_EQ(VN_OK, ResolveMusicNode(world, f.music.nodes.back().self, &track));
            ASSERT_EQ(m::Role::Stem, track.role);
            ASSERT_NE(nullptr, track.segmentContext);
            EXPECT_EQ(f.rootId, track.segmentContext->segmentId);
            steps = {{PlayableKindV1::Segment, f.rootId, 0},
                     {PlayableKindV1::Track, f.trackId, 0, 0, f.clipId}};
        } else steps = {{PlayableKindV1::Container, f.rootId, 0, 0}};
        ResolvedPlayablePropertyCutStorageV1 cut;
        ASSERT_TRUE(cut.Reset({}));
        ASSERT_EQ(ResolvedPlayablePropertyCutStatusV1::Ok, cut.ResolveMusic(world, ref, steps));
        EXPECT_EQ(root.demand.maxFullRows, cut.View().pathCount);
        auto wrong = ref;
        ++wrong.contentRevision;
        EXPECT_EQ(VN_BAD_PACK, ResolveMusicNode(world, wrong, &root));
        EXPECT_EQ(VN_UNKNOWN_ID, ResolveMusicNode(world, f.music.children.back().target, &root));
        EXPECT_EQ(VN_OK, packs.ReleaseLease(action.lease));
        EXPECT_FALSE(packs.PlaybackViewAtLease(action.lease, &world));
    }
}

TEST(MusicPack, MatchWithTwoSoundsAndActionWrites) {
    Fixture f;
    f.MakeTwoSounds(f.Stereo(2048, .25f, 0), f.Stereo(4096, 0, .5f));
    const auto other = harkentest::ObjectId(9990);
    f.variables.push_back(harkentest::MakeVariableDefinition(other, VariableKindV1::Step, 0, 2, 1));
    const auto root = f.music.nodes.front().self;
    f.steps = {f.Play(root), f.Set(f.variableId, 1), f.Play(root), f.Set(other, 2)};
    ASSERT_TRUE(f.Build());
    auto config = harkentest::MakeNullConfig();
    config.maxTriggerDepth = 2;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(f, report));
    auto& engine = *session.Engine();
    EXPECT_EQ(2u, engine.variables.DefinitionCount());
    const auto action = engine.packComposition.Lookup(f.actionId);
    ASSERT_EQ(VN_OK, action.result);
    ASSERT_EQ(4u, action.action->stepCount);
    EXPECT_EQ(ActionOpcodeV1::SetVariable, action.action->steps[1].opcode);
    EXPECT_EQ(ActionOpcodeV1::Play, action.action->steps[2].opcode);
    EXPECT_EQ(f.rootId, action.action->steps[2].target.stableId);
    EXPECT_TRUE(engine.registry.Lookup(f.soundId).Valid());
    EXPECT_TRUE(engine.registry.Lookup(f.secondSoundId).Valid());
    EXPECT_EQ(VN_OK, engine.packComposition.ReleaseLease(action.lease));
}

TEST(MusicPack, DeepLiveBranchesUseActualRows) {
    constexpr unsigned depth = 73;
    Fixture f;
    f.MakeMatch(std::vector<float>(2048, .25f), false, depth);
    auto& occurrence = f.occurrences.back();
    occurrence.payload.presentMask = 1u | (1u << 3);
    occurrence.payload.values[0].bits = std::bit_cast<std::uint32_t>(-3.f);
    occurrence.payload.values[3].bits = 4;
    occurrence.occurrenceSemanticFingerprint = ComputePlayableOccurrenceFingerprintV1(occurrence);
    ASSERT_TRUE(f.Build());
    auto config = harkentest::MakeNullConfig();
    config.maxTriggerDepth = 2;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(f, report));
    auto& packs = session.Engine()->packComposition;
    const auto action = packs.Lookup(f.actionId);
    ASSERT_EQ(VN_OK, action.result);
    PackPlaybackView world;
    ASSERT_TRUE(packs.PlaybackViewAtLease(action.lease, &world));
    const auto root = f.music.nodes[0].self;
    m::ResolvedNode node;
    ASSERT_EQ(VN_OK, ResolveMusicNode(world, root, &node));
    const auto& cost = node.demand;
    EXPECT_EQ(depth, cost.maxContainerDepth);
    EXPECT_EQ(depth, cost.maxSelectionSteps);
    EXPECT_EQ(depth + 1, cost.maxSignalRows);
    EXPECT_EQ(2 * depth + 1, cost.maxFullRows);
    EXPECT_EQ(1u, cost.simultaneousVoices);
    EXPECT_EQ(cost.maxFullRows, cost.simultaneousRows);
    EXPECT_EQ(VN_CAPABILITY_UNAVAILABLE, ValidateMusicExecution(cost, m::kBase));
    EXPECT_EQ(VN_OK, ValidateMusicExecution(cost, m::kBase | m::kLive | m::kTransition));
    std::vector<m::MusicPathStep> path;
    for (const auto& row : f.music.nodes)
        path.push_back({row.self.kind, row.self.stableId, 0, 0});
    ResolvedPlayablePropertyCutStorageV1 cut;
    ASSERT_TRUE(cut.Reset({}));
    EXPECT_EQ(ResolvedPlayablePropertyCutStatusV1::Capacity, cut.ResolveMusic(world, root, path));
    ASSERT_TRUE(cut.Reset({.maxPathRows = 2 * depth + 1}));
    ASSERT_EQ(ResolvedPlayablePropertyCutStatusV1::Ok, cut.ResolveMusic(world, root, path));
    EXPECT_EQ(cost.maxFullRows, cut.View().pathCount);
    EXPECT_EQ(f.soundId, cut.View().leaf.stableId);
    EXPECT_FLOAT_EQ(-3.f, cut.View().volumeDb);
    EXPECT_EQ(4u, cut.View().loopCount);
    path.back().occurrenceOrdinal = 9;
    EXPECT_EQ(ResolvedPlayablePropertyCutStatusV1::PathMismatch, cut.ResolveMusic(world, root, path));
    EXPECT_EQ(cost.maxFullRows, cut.View().pathCount);
    EXPECT_EQ(VN_OK, packs.ReleaseLease(action.lease));
}

TEST(MusicPack, OverlapPeakCountsOnlySimultaneousClips) {
    for (bool overlap : {false, true}) {
        Fixture f;
        f.MakeSegment(std::vector<float>(4096, .25f));
        f.music.clips.front().duration = 480;
        auto clip = f.music.clips.front();
        clip.clipId = harkentest::ObjectId(9978);
        ++clip.guidLow;
        clip.placementOrdinal = clip.occurrenceOrdinal = 1;
        clip.start = overlap ? 479 : 480;
        f.music.clips.push_back(clip);
        f.music.tracks.front().clips.count = 2;
        f.AddOccurrence(f.music.nodes.back().self, f.music.children.back().target, 1);
        ASSERT_TRUE(f.Build());
        auto config = harkentest::MakeNullConfig();
        config.maxTriggerDepth = 2;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(f, report));
        auto& packs = session.Engine()->packComposition;
        const auto action = packs.Lookup(f.actionId);
        ASSERT_EQ(VN_OK, action.result);
        PackPlaybackView world;
        ASSERT_TRUE(packs.PlaybackViewAtLease(action.lease, &world));
        m::ResolvedNode root;
        ASSERT_EQ(VN_OK, ResolveMusicNode(world, f.music.nodes.front().self, &root));
        EXPECT_EQ(overlap ? 2u : 1u, root.demand.simultaneousVoices);
        EXPECT_EQ(overlap ? 8u : 4u, root.demand.simultaneousRows);
        EXPECT_EQ(VN_OK, packs.ReleaseLease(action.lease));
    }
}
TEST(MusicPack, ReplaceKeepsScheduledRuleAndPlayingSamplesUntilReleased) {
    Fixture f;
    f.MakeMatch(f.Stereo(12288, .25f, 0));
    f.steps = {f.Play(f.music.children.front().target)};
    f.music.rules.push_back({.stableRuleOrdinal = 6, .exitAt = m::ExitAt::NextMeasure});
    f.music.containers.front().rules = {0, 1};
    ASSERT_TRUE(f.Build());
    auto config = harkentest::MakeNullConfig(8, 256, 48000);
    config.maxTriggerDepth = 2;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    VnCanonicalPackSetActivationReportV1 report{};
    VnPackHandle content = 0;
    ASSERT_EQ(VN_OK, Activate(f, report, nullptr, &content));
    PackIdentityLookup root;
    ASSERT_EQ(VN_OK, engine.AcquirePackIdentityLease(f.actionId, &root));
    m::MusicRevisionLease original;
    ASSERT_EQ(VN_OK, AcquireMusicRevision(engine, root.lease, PlayableKindV1::Container, f.rootId, original));
    EXPECT_EQ(VN_IN_USE, AcquireMusicRevision(engine, root.lease, PlayableKindV1::Container, f.rootId, original));
    m::ResolvedNode before;
    ASSERT_EQ(VN_OK, ResolveMusicNode(original.view, original.ref, &before));
    const m::Endpoint sound{m::EndpointKind::Child, 0}, none{m::EndpointKind::None};
    m::RuleHandle scheduled;
    ASSERT_EQ(VN_OK, ResolveMusicRule(before, sound, none, scheduled));
    ASSERT_EQ(m::ExitAt::NextMeasure, scheduled.rule->exitAt);

    VnPostActionDesc play{};
    play.structSize = sizeof(play);
    play.actionId = f.actionId;
    VnActionFiringHandle first = 0, second = 0;
    ASSERT_EQ(VN_OK, Vn_PostAction(&play, &first));
    const auto pump = [&](unsigned count) {
        harkentest::Capture output;
        for (unsigned i = 0; i < count; ++i) {
            harkentest::PumpAndCapture(&engine, 1, output);
            EXPECT_EQ(VN_OK, Vn_Update());
        }
        return output;
    };
    const auto old = pump(6);
    ASSERT_GT(old.left.back(), .1f);
    EXPECT_FLOAT_EQ(0, old.right.back());

    f.revision = 2;
    f.samples = f.Stereo(12288, 0, .5f);
    f.music.rules.front().exitAt = m::ExitAt::Immediate;
    ASSERT_TRUE(f.Build());
    f.content.pop_back();
    EXPECT_NE(VN_OK, Activate(f, report, nullptr, &content));
    m::MusicRevision revision;
    ASSERT_EQ(VN_OK, QueryMusicRevision(engine, root.lease, PlayableKindV1::Container, f.rootId, revision));
    EXPECT_EQ(original.revision, revision);
    ASSERT_TRUE(f.Build());
    ASSERT_EQ(VN_OK, Activate(f, report, nullptr, &content));
    ASSERT_EQ(VN_OK, QueryMusicRevision(engine, root.lease, PlayableKindV1::Container, f.rootId, revision));
    EXPECT_EQ(2u, revision.partitionRevision);
    EXPECT_NE(original.revision.compositeGeneration, revision.compositeGeneration);
    EXPECT_NE(original.revision.programFingerprint, revision.programFingerprint);
    m::MusicRevisionLease successor;
    ASSERT_EQ(VN_OK, AcquireMusicRevision(engine, root.lease, PlayableKindV1::Container, f.rootId, successor));
    EXPECT_EQ(revision, successor.revision);
    m::ResolvedNode after;
    ASSERT_EQ(VN_OK, ResolveMusicNode(successor.view, successor.ref, &after));
    m::RuleHandle next;
    ASSERT_EQ(VN_OK, ResolveMusicRule(after, sound, none, next));
    EXPECT_EQ(m::ExitAt::NextMeasure, scheduled.rule->exitAt);
    EXPECT_EQ(m::ExitAt::Immediate, next.rule->exitAt);
    EXPECT_NE(next.ruleRevision, scheduled.ruleRevision);
    EXPECT_EQ(before.selectionFingerprint, after.selectionFingerprint);
    PCMView oldMedia, newMedia;
    ASSERT_EQ(VN_OK, engine.packs.LookupExactClosure(original.lease.resourceClosureToken,
        f.soundId, engine.registry, &oldMedia));
    ASSERT_EQ(VN_OK, engine.packs.LookupExactClosure(successor.lease.resourceClosureToken,
        f.soundId, engine.registry, &newMedia));
    ASSERT_TRUE(oldMedia.Valid() && newMedia.Valid());
    EXPECT_FLOAT_EQ(.25f, oldMedia.ReadSample(0, 725));
    EXPECT_FLOAT_EQ(.5f, newMedia.ReadSample(1, 725));
    const auto held = pump(4);
    EXPECT_FLOAT_EQ(old.left.back(), held.left.back());
    EXPECT_FLOAT_EQ(0, held.right.back());
    ASSERT_EQ(VN_OK, Vn_PostAction(&play, &second));
    const auto both = pump(5);
    EXPECT_FLOAT_EQ(old.left.back(), both.left.back());
    EXPECT_GT(both.right.back(), .25f);
    const auto expired = original.lease;
    EXPECT_EQ(VN_OK, ReleaseMusicRevision(engine, original));
    EXPECT_EQ(VN_OK, ReleaseMusicRevision(engine, original));
    EXPECT_EQ(VN_STALE_HANDLE, QueryMusicRevision(engine, expired, PlayableKindV1::Container, f.rootId, revision));
    EXPECT_EQ(VN_UNKNOWN_ID, QueryMusicRevision(engine, root.lease, PlayableKindV1::Track, f.rootId, revision));
    EXPECT_EQ(VN_OK, ReleaseMusicRevision(engine, successor));
    EXPECT_EQ(VN_OK, engine.ReleasePackIdentityLease(root.lease));
    const auto tail = pump(36);
    EXPECT_FLOAT_EQ(0, tail.left.back());
    EXPECT_GT(tail.right.back(), .25f);
    pump(20);
    EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(first));
    EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(second));
}

TEST(MusicPack, MusicPayloadDoesNotLeakIntoLegacyBodiesOrReplay) {
    Fixture f;
    f.MakeSegment(f.Stereo(256, .5f, .5f));
    ASSERT_TRUE(f.Build());
    PackCanonicalImage image;
    ASSERT_EQ(VN_OK, ParsePackCanonicalImage(f.content.data(), f.content.size(), &image));
    const auto& bytes = image.partitionBody;
    const auto strict = CurrentWorldDecodeMode::StrictPackPartition;
    CurrentWorldBodyImage body;
    ASSERT_TRUE(body.Decode(bytes.data(), bytes.size(), 22, strict));
    const auto* world = body.ProductionView();
    ASSERT_NE(nullptr, world);
    ASSERT_NE(nullptr, world->musicProgram);
    EXPECT_EQ(WorldInstallStatus::InvalidFormat, ValidateCurrentWorldV1(*world));
    std::vector<std::uint8_t> roundtrip;
    ASSERT_TRUE(EncodeCurrentWorldBodyV22(*world, roundtrip));
    EXPECT_EQ(bytes, roundtrip);
    ContainerWorldInstallViewV1 legacy;
    legacy.musicProgram = world->musicProgram;
    EXPECT_FALSE(EncodeCurrentWorldShippingBody(legacy, roundtrip));
    EXPECT_FALSE(EncodeCurrentWorldShippingBodyRawAttempt(legacy, roundtrip));
    legacy.sourceBodyVintage = 19;
    EXPECT_FALSE(EncodeCurrentWorldBodyV19(legacy, roundtrip));
    legacy.sourceBodyVintage = 21;
    EXPECT_FALSE(EncodeCurrentWorldBodyV21(legacy, roundtrip));
    CurrentWorldBodyImage rejected;
    for (auto mode : {CurrentWorldDecodeMode::StrictArtifact, CurrentWorldDecodeMode::ReplayRawAttempt,
                      CurrentWorldDecodeMode::ReplayCurrentAttempt})
        EXPECT_FALSE(rejected.Decode(bytes.data(), bytes.size(), 22, mode));
    EXPECT_FALSE(rejected.Decode(bytes.data(), bytes.size(), 21, strict));
    EXPECT_FALSE(rejected.Decode(bytes.data(), bytes.size() - 1, 22, strict));
    EXPECT_EQ(CurrentWorldBodyDecodeResult::Capacity, rejected.DecodeWithBudget(bytes.data(),
        bytes.size(), 22, strict, detail::MakePackDecodeBudget(64)));
    std::vector<std::uint8_t> section;
    ASSERT_TRUE(AppendMusicBody(*world->musicProgram, section));
    ASSERT_LE(section.size(), bytes.size());
    const auto offset = bytes.size() - section.size();
    ASSERT_TRUE(std::equal(section.begin(), section.end(), bytes.begin() + offset));
    for (const auto position : {offsetof(HkPackBodyMusicHeader, byteCount),
                               offsetof(HkPackBodyMusicHeader, features),
                               offsetof(HkPackBodyMusicHeader, nodesCount),
                               sizeof(HkPackBodyMusicHeader), section.size() - 1}) {
        auto broken = bytes;
        broken[offset + position] ^= 0x40;
        EXPECT_FALSE(rejected.Decode(broken.data(), broken.size(), 22, strict)) << position;
    }
}

PackComposition::CandidateOwner MusicCandidate(m::U32 id, Fixture& f, m::U32 dependency = 0) {
    EXPECT_TRUE(f.RefreshReferences());
    auto program = f.music.View();
    ContainerWorldInstallViewV1 world{};
    world.identity.projectId = f.project;
    world.sourceBodyVintage = 22;
    world.musicProgram = &program;
    world.playableProperties = f.properties.data();
    world.playablePropertyCount = static_cast<m::U32>(f.properties.size());
    world.playableOccurrences = f.occurrences.empty() ? nullptr : f.occurrences.data();
    world.playableOccurrenceCount = static_cast<m::U32>(f.occurrences.size());
    world.identity.capabilityMask = detail::ComputeCurrentWorldLocalCapabilityMaskV1(world);
    world.identity.runtimeSemanticFingerprint = ComputeCurrentWorldFingerprintV8(world);
    PackComposition::CandidateOwner owner{};
    owner.packStableId = owner.contentHash = owner.slotIndex = id;
    owner.handle = (UINT64_C(1) << 32) | id;
    owner.contentRevision = owner.resourceRevision = owner.partitionRevision = 1;
    owner.hasPartition = true;
    owner.partitionBodyVintage = 22;
    EXPECT_TRUE(EncodeCurrentWorldBodyV22(world, owner.partitionBody));
    owner.definitionBytes = owner.partitionBody.size();
    if (dependency) {
        PackDependencyEdge edge;
        edge.prerequisitePackStableId = dependency;
        edge.required01 = 1;
        edge.expectedPrerequisiteContentRevision = 1;
        owner.dependencyEdges.push_back(edge);
    }
    return owner;
}

TEST(MusicPack, IndependentOwnersCanUseDistinctMediaButNotAmbiguousOrDifferentPrograms) {
    Fixture a, b;
    a.MakeSegment(a.Stereo(256, .5f, 0));
    b.MakeSegment(b.Stereo(256, 0, .25f));
    PackComposition packs;
    ASSERT_EQ(VN_OK, packs.Commit({MusicCandidate(1, a), MusicCandidate(2, b)}, nullptr, 0, 8, 0));
    const auto live = packs.CompositeGeneration();
    EXPECT_EQ(VN_BAD_PACK, packs.Commit({MusicCandidate(1, a), MusicCandidate(2, b, 1)}, nullptr, 0, 8, 0));
    EXPECT_EQ(live, packs.CompositeGeneration());
    b.music.segments[0].clock.microsPerQuarter = 400000;
    EXPECT_EQ(VN_BAD_PACK, packs.Commit({MusicCandidate(1, a), MusicCandidate(2, b)}, nullptr, 0, 8, 0));
    EXPECT_EQ(live, packs.CompositeGeneration());
}
} // namespace
