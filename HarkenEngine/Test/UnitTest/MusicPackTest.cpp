#include "Common/MusicPackFixture.h"
#include "harken/core/detail/MusicPath.h"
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
        EXPECT_EQ(root.demand.maxFullRows, MusicPathRows(world, ref, steps));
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

TEST(MusicPack, ForwardClockPlaysAQuarterEvenWhenEachTickIsHalfAFrame) {
    Fixture f;
    f.MakeSegment(f.Stereo(4096, .25f, 0));
    f.music.segments[0].clock.microsPerQuarter = 10'000;
    ASSERT_TRUE(f.Build());
    auto config = harkentest::MakeNullConfig(8, 256, 48000);
    config.maxTriggerDepth = 2;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(f, report));
    VnPostActionDesc post{};
    post.structSize = sizeof(post);
    post.actionId = f.actionId;
    VnActionFiringHandle firing = 0;
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
    harkentest::Capture pcm;
    for (unsigned i = 0; i < 24; ++i) {
        harkentest::PumpAndCapture(session.Engine(), 1, pcm);
        ASSERT_EQ(VN_OK, Vn_Update());
    }
    EXPECT_EQ(480, std::count_if(pcm.left.begin(), pcm.left.end(), [](float value) { return value > .001f; }));
    EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
}

TEST(MusicPack, MinimumPlayableClipUsesTheDestinationRate) {
    Fixture f;
    f.MakeSegment(f.Stereo(4096, .25f, 0));
    f.music.segments.front().clock.microsPerQuarter = 10'000;
    f.music.clips.front().duration = 2;
    ASSERT_TRUE(f.Build());
    for (auto rate : {44100u, 48000u}) {
        SCOPED_TRACE(rate);
        auto config = harkentest::MakeNullConfig(8, 256, rate);
        config.maxTriggerDepth = 2;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        VnCanonicalPackSetActivationReportV1 report{};
        EXPECT_EQ(rate == 48000 ? VN_OK : VN_CAPABILITY_UNAVAILABLE, Activate(f, report));
    }
}

TEST(MusicPack, UnrepresentableClockAndClipFailBeforePublishingTheReplacement) {
    Fixture f;
    f.MakeSegment(f.Stereo(4096, .25f, 0));
    ASSERT_TRUE(f.Build());
    auto config = harkentest::MakeNullConfig(8, 256, 48000);
    config.maxTriggerDepth = 2;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    VnCanonicalPackSetActivationReportV1 report{};
    VnPackHandle content = 0;
    ASSERT_EQ(VN_OK, Activate(f, report, nullptr, &content));
    const auto generation = session.Engine()->packComposition.CompositeGeneration();
    const auto reject = [&] {
        f.revision = 2;
        ASSERT_TRUE(f.Build());
        ASSERT_EQ(VN_CAPABILITY_UNAVAILABLE, Activate(f, report, nullptr, &content));
        EXPECT_EQ(generation, session.Engine()->packComposition.CompositeGeneration());
    };
    auto& segment = f.music.segments.front();
    auto& clip = f.music.clips.front();
    segment.ticks.exit = INT64_MAX;
    ASSERT_NO_FATAL_FAILURE(reject());
    segment.ticks.exit = 960;
    clip.start = INT64_MAX - clip.duration;
    ASSERT_NO_FATAL_FAILURE(reject());
    clip.start = 0;
    segment.clock.microsPerQuarter = 10'000;
    segment.ticks.exit = 1;
    ASSERT_NO_FATAL_FAILURE(reject());
    segment.ticks.exit = 960;
    clip.duration = 1;
    ASSERT_NO_FATAL_FAILURE(reject());
    clip.duration = 2;
    ASSERT_TRUE(f.Build());
    ASSERT_EQ(VN_OK, Activate(f, report, nullptr, &content));
    EXPECT_NE(generation, session.Engine()->packComposition.CompositeGeneration());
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

TEST(MusicPack, RejectsInactiveSelectionSettingsAndPreservesEffectiveChoices) {
    Fixture f;
    f.MakeTwoSounds(f.Stereo(256, .25f, 0), f.Stereo(256, 0, .25f));
    auto& p = f.music;
    auto& c = p.containers.front();
    const auto bad = [&](auto& field, auto value) {
        const auto saved = field;
        field = value;
        const bool rejected = !f.Build();
        field = saved;
        return rejected;
    };
    ASSERT_TRUE(f.Build());
    EXPECT_TRUE(bad(c.retrigger, RetriggerPolicyV1::RestartExisting));
    EXPECT_TRUE(bad(c.evaluationPeriodFrames, 128u));
    EXPECT_TRUE(bad(c.memoryScope, MemoryScopeV1::Global));
    EXPECT_TRUE(bad(p.axes.front().columnOrder, 7u));
    EXPECT_TRUE(bad(c.order, m::Order::Random));
    EXPECT_TRUE(bad(c.normalization, 1u));
    EXPECT_TRUE(bad(c.envelopeFrames, 32u));
    EXPECT_TRUE(bad(c.maxLiveRows, 1u));
    EXPECT_TRUE(bad(p.rows[0].stopPolicy, QueueStopPolicyV1::AbortOwningQueue));
    EXPECT_TRUE(bad(p.rows[0].frequencyWeight, 7u));
    p.axes.clear();
    p.matchCells.clear();
    for (auto& row : p.rows) row.conditions = {};
    c = {.mode = m::Mode::Queue, .rows = {0, 2}};
    c.resumeFromLast = 1;
    c.memoryScope = MemoryScopeV1::Global;
    c.initialCursor = 1;
    ASSERT_TRUE(f.Build());
    EXPECT_TRUE(bad(c.sequenceEnd, SequenceEndPolicyV1::StopAtEnd));
    EXPECT_TRUE(bad(c.discipline, RandomDisciplineV1::Rotation));
    EXPECT_TRUE(bad(c.avoidLastN, 1u));
    EXPECT_TRUE(bad(p.rows[0].stopPolicy, QueueStopPolicyV1::AbortOwningQueue));
    c = {.mode = m::Mode::Single, .sequenceEnd = SequenceEndPolicyV1::StopAtEnd,
         .initialCursor = 1, .rows = {0, 2}};
    ASSERT_TRUE(f.Build());
    for (const auto mode : {m::Mode::Single, m::Mode::Queue}) {
        c = {.mode = mode, .order = m::Order::Random, .rows = {0, 2}};
        p.rows[0].frequencyWeight = 0;
        ASSERT_TRUE(f.Build());
        EXPECT_TRUE(bad(c.initialCursor, 1u));
        EXPECT_TRUE(bad(c.avoidLastN, 1u));
        EXPECT_TRUE(bad(p.rows[1].frequencyWeight, 0u));
        EXPECT_TRUE(bad(p.rows[1].orderWeight, 7u));
        p.rows[0].frequencyWeight = 1;
        c.discipline = RandomDisciplineV1::Rotation;
        c.avoidLastN = 1;
        p.rows[0].orderWeight = 7;
        ASSERT_TRUE(f.Build());
        EXPECT_TRUE(bad(p.rows[0].orderWeight, 0u));
        EXPECT_TRUE(bad(c.avoidLastN, 2u));
        p.rows[0].orderWeight = 1;
    }
}

TEST(MusicPack, BlendLimitsAccountForDistinctAndImplicitChildren) {
    Fixture f;
    f.MakeTwoSounds(f.Stereo(256, .25f, 0), f.Stereo(256, 0, .25f));
    auto& p = f.music;
    auto& c = p.containers.front();
    c.mode = m::Mode::Blend;
    c.blendPlay = m::BlendPlay::ByRegion;
    c.maxActiveRows = 1;
    c.maxLiveRows = 2;
    c.envelopeFrames = 64;
    p.matchCells.clear();
    p.blendCells.resize(2);
    EXPECT_FALSE(f.Build());
    p.rows[1].childOrdinal = p.rows[1].occurrenceOrdinal = 0;
    f.occurrences.resize(1);
    ASSERT_TRUE(f.Build());
    c.blendPlay = m::BlendPlay::Simultaneous;
    EXPECT_FALSE(f.Build());
    c.maxActiveRows = 2;
    ASSERT_TRUE(f.Build());
    c.maxLiveRows = 1;
    EXPECT_FALSE(f.Build());
    c.maxActiveRows = c.maxLiveRows = 0;
    c.envelopeFrames = 1;
    EXPECT_FALSE(f.Build());
    c.envelopeFrames = 0;
    p.blendCells[0].upper = 1;
    EXPECT_FALSE(f.Build());
    p.blendCells[0].kind = ContinuousCellKindV1::Interval;
    EXPECT_TRUE(f.Build());
}

TEST(MusicPack, SharedLongCurveIsIndexedOnlyOnTheDecodedImage) {
    Fixture f;
    f.MakeMatch(f.Stereo(256, .25f, 0));
    auto& p = f.music;
    auto& c = p.containers.front();
    constexpr m::U32 count = 4096;
    c.mode = m::Mode::Blend;
    c.rows.count = count;
    p.rows.clear();
    p.matchCells.clear();
    p.curves.push_back({43, {0, count + 1}, {0, count}});
    p.points.push_back({0, 0});
    for (m::U32 i = 0; i < count; ++i) {
        p.rows.push_back({i, i, 0, 0});
        p.rows.back().conditions = {i, 1};
        p.blendCells.push_back({ContinuousCellKindV1::Interval, 0, 1, 1, 1, 0});
        const auto x = float(i) / count, y = float(i + 1) / count;
        p.points.push_back({y, y});
        p.handles.push_back({x, x, y, y});
    }
    ASSERT_TRUE(f.Build());
    ASSERT_TRUE(p.View().curveFingerprints.empty());
    PackCanonicalImage image;
    ASSERT_EQ(VN_OK, ParsePackCanonicalImage(f.content.data(), f.content.size(), &image));
    CurrentWorldBodyImage body;
    ASSERT_TRUE(body.Decode(image.partitionBody.data(), image.partitionBody.size(), 22,
                            CurrentWorldDecodeMode::StrictPackPartition));
    const auto* world = body.ProductionView();
    ASSERT_NE(nullptr, world);
    ASSERT_NE(nullptr, world->musicProgram);
    const auto& decoded = *world->musicProgram;
    ASSERT_EQ(1u, decoded.curveFingerprints.size());
    const auto original = decoded.nodes[0].programFingerprint;
    ASSERT_EQ(original, ComputeMusicProgramFingerprint(p.View(), p.nodes[0]));
    EXPECT_EQ(WorldInstallStatus::Ok, m::ValidateMusicLocal(*world));
    auto edited = p;
    edited.points[count - 1].y *= .5f;
    auto changed = edited.View();
    ASSERT_TRUE(changed.curveFingerprints.empty());
    const auto revision = ComputeMusicProgramFingerprint(changed, changed.nodes[0]);
    ASSERT_NE(original, revision);
    changed.curveFingerprints = decoded.curveFingerprints;
    EXPECT_EQ(revision, ComputeMusicProgramFingerprint(changed, changed.nodes[0]));
    auto invalid = *world;
    invalid.musicProgram = &changed;
    EXPECT_EQ(WorldInstallStatus::InvalidWorld, m::ValidateMusicLocal(invalid));
    edited.nodes[0].programFingerprint = revision;
    EXPECT_EQ(WorldInstallStatus::InvalidWorld, m::ValidateMusicLocal(invalid));
    changed.curveFingerprints = {};
    EXPECT_EQ(WorldInstallStatus::Ok, m::ValidateMusicLocal(invalid));
    EXPECT_EQ(original, ComputeMusicProgramFingerprint(decoded, decoded.nodes[0]));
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
    const auto sibling = f.AddSound(f.secondSoundId, f.Stereo(1024, 0, .5f));
    f.AddOccurrence(f.music.nodes.front().self, sibling, 1);
    f.music.children.insert(f.music.children.begin() + 1, m::Child{1, sibling});
    f.music.nodes.front().children.count = 2;
    for (unsigned i = 1; i < depth; ++i) ++f.music.nodes[i].children.first;
    f.music.rows[1].childOrdinal = f.music.rows[1].occurrenceOrdinal = 1;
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
    EXPECT_EQ(cost.maxFullRows, MusicPathRows(world, root, path));
    ResolvedPlayablePropertyCutStorageV1 cut;
    const m::MusicPathStep shallow{root.kind, root.stableId, 1, 1};
    const auto shortRows = m::MusicPathRows(world, root, {&shallow, 1});
    ASSERT_EQ(3u, shortRows);
    ASSERT_TRUE(cut.Reset({.maxPathRows = static_cast<m::U32>(shortRows)}));
    ASSERT_EQ(ResolvedPlayablePropertyCutStatusV1::Ok, cut.ResolveMusic(world, root, {&shallow, 1}));
    EXPECT_EQ(f.secondSoundId, cut.View().leaf.stableId);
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

TEST(MusicPack, BlendCountsDistinctChildrenAndKeepsUnmappedSimultaneousVoicesInPhase) {
    enum class Shape { RepeatedRegion, UnmappedTogether, UnmappedByRegion };
    for (auto shape : {Shape::RepeatedRegion, Shape::UnmappedTogether, Shape::UnmappedByRegion}) {
        SCOPED_TRACE(static_cast<unsigned>(shape));
        Fixture f;
        f.MakeTwoSounds(f.Stereo(512, .25f, 0), f.Stereo(512, 0, .25f));
        auto& p = f.music;
        auto& blend = p.containers.front();
        blend.mode = m::Mode::Blend;
        blend.blendPlay = shape == Shape::UnmappedTogether ?
            m::BlendPlay::Simultaneous : m::BlendPlay::ByRegion;
        p.matchCells.clear();
        if (shape == Shape::RepeatedRegion) {
            p.rows.push_back({2, 2, 0, 0});
            p.rows.back().conditions = {2, 1};
        } else {
            p.rows.resize(1);
            f.occurrences.resize(1);
        }
        blend.rows.count = static_cast<m::U32>(p.rows.size());
        p.blendCells.resize(p.rows.size());
        ASSERT_TRUE(f.Build());
        harkentest::EngineSession session(harkentest::MakeNullConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(f, report));
        auto& packs = session.Engine()->packComposition;
        const auto action = packs.Lookup(f.actionId);
        ASSERT_EQ(VN_OK, action.result);
        PackPlaybackView world;
        ASSERT_TRUE(packs.PlaybackViewAtLease(action.lease, &world));
        const auto& root = p.nodes.front().self;
        m::ResolvedNode node;
        ASSERT_EQ(VN_OK, ResolveMusicNode(world, root, &node));
        const auto voices = shape == Shape::UnmappedByRegion ? 1u : 2u;
        EXPECT_EQ(voices, node.demand.simultaneousVoices);
        EXPECT_EQ(voices, node.demand.simultaneousPaths);
        EXPECT_EQ(3 * voices - (shape == Shape::UnmappedTogether), node.demand.simultaneousRows);
        ResolvedPlayablePropertyCutStorageV1 cut;
        ASSERT_TRUE(cut.Reset({.maxPathRows = 3}));
        using Status = ResolvedPlayablePropertyCutStatusV1;
        m::MusicPathStep path[]{{root.kind, root.stableId, 1, m::absent}};
        if (shape == Shape::UnmappedTogether) {
            EXPECT_EQ(2u, MusicPathRows(world, root, path));
            EXPECT_EQ(3u, node.demand.maxFullRows);
            EXPECT_EQ(Status::Ok, cut.ResolveMusic(world, root, path));
            EXPECT_EQ(2u, cut.View().pathCount);
            EXPECT_EQ(f.secondSoundId, cut.View().leaf.stableId);
        } else {
            EXPECT_EQ(Status::PathMismatch, cut.ResolveMusic(world, root, path));
        }
        // A missing occurrence cannot bypass authored overrides on a mapped child.
        path[0].childOrdinal = 0;
        EXPECT_EQ(Status::PathMismatch, cut.ResolveMusic(world, root, path));
        EXPECT_EQ(VN_OK, packs.ReleaseLease(action.lease));
    }
}

TEST(MusicPack, UnmappedSimultaneousQueueUsesItsOwnLoopAndRejectsFabricatedEdges) {
    Fixture f;
    f.MakeMatch(f.Stereo(256, .25f, 0), false, 2);
    auto& p = f.music;
    p.containers[0] = {.mode = m::Mode::Blend};
    p.containers[1] = {.mode = m::Mode::Queue, .queueLoop = {3, 0}, .rows = {0, 1}};
    p.rows = {{0, 0, 0, 0}};
    p.axes.clear();
    p.matchCells.clear();
    f.occurrences.erase(f.occurrences.begin());
    ASSERT_TRUE(f.Build());
    harkentest::EngineSession session(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(f, report));
    auto& packs = session.Engine()->packComposition;
    const auto action = packs.Lookup(f.actionId);
    ASSERT_EQ(VN_OK, action.result);
    PackPlaybackView view;
    ASSERT_TRUE(packs.PlaybackViewAtLease(action.lease, &view));
    m::ResolvedNode nested;
    ASSERT_EQ(VN_OK, ResolveMusicNode(view, p.nodes[1].self, &nested));
    m::MusicPathStep step{PlayableKindV1::Container, f.rootId, 0, m::absent};
    m::Count loops;
    ASSERT_EQ(VN_OK, ResolveQueueLoop(view, nested, &step, loops));
    EXPECT_EQ(3u, loops.total);
    step.childOrdinal = 1;
    EXPECT_EQ(VN_BAD_PACK, ResolveQueueLoop(view, nested, &step, loops));
    step.childOrdinal = step.occurrenceOrdinal = 0;
    EXPECT_EQ(VN_BAD_PACK, ResolveQueueLoop(view, nested, &step, loops));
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

TEST(MusicPack, ReplacementCannotBorrowAnIdenticallyNamedPlayableFromAnUnrelatedAction) {
    Fixture a, b;
    a.MakeMatch(a.Stereo(256, .25f, 0));
    b.MakeMatch(b.Stereo(256, 0, .5f));
    b.actionId = harkentest::ObjectId(100134);
    b.contentId = PackId("action_" + ObjectIdString(b.actionId));
    ASSERT_TRUE(a.Build());
    ASSERT_TRUE(b.Build());
    harkentest::EngineSession session(harkentest::MakeNullConfig(8, 256, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    VnCanonicalPackSetActivationReportV1 report{};
    VnPackHandle first{}, second{};
    ASSERT_EQ(VN_OK, Activate(a, report, nullptr, &first));
    PackIdentityLookup oldRoot, newRoot;
    ASSERT_EQ(VN_OK, engine.AcquirePackIdentityLease(a.actionId, &oldRoot));
    m::MusicRevision revision;
    m::MusicRevisionLease pin;
    const auto kind = PlayableKindV1::Container;
    ASSERT_EQ(VN_OK, QueryMusicRevision(engine, oldRoot.lease, kind, a.rootId, revision));
    EXPECT_EQ(a.contentId, revision.ownerStableId);
    ASSERT_EQ(VN_OK, Activate(b, report, nullptr, &second));
    ASSERT_EQ(VN_OK, engine.AcquirePackIdentityLease(b.actionId, &newRoot));
    EXPECT_EQ(VN_CONTENT_NOT_LOADED, QueryMusicRevision(engine, oldRoot.lease, kind, a.rootId, revision));
    EXPECT_EQ(VN_CONTENT_NOT_LOADED, AcquireMusicRevision(engine, oldRoot.lease, kind, a.rootId, pin));
    EXPECT_FALSE(pin);
    ASSERT_EQ(VN_OK, AcquireMusicRevision(engine, newRoot.lease, kind, b.rootId, pin));
    EXPECT_EQ(b.contentId, pin.revision.ownerStableId);
    EXPECT_EQ(VN_OK, ReleaseMusicRevision(engine, pin));
    EXPECT_EQ(VN_OK, engine.ReleasePackIdentityLease(oldRoot.lease));
    EXPECT_EQ(VN_OK, engine.ReleasePackIdentityLease(newRoot.lease));
}

TEST(MusicPack, SignalSourceUsesTheExactContainerDefinition) {
    Fixture f;
    f.MakeMatch(f.Stereo(256, .25f, 0));
    ASSERT_TRUE(f.RefreshReferences());
    const auto& root = f.music.nodes.front();
    SignalReceiverV1 receiver;
    receiver.target.stableId = VN_BUS_MASTER;
    SignalRelationV1 relation;
    relation.stableId = harkentest::ObjectId(100148);
    relation.source = {SignalEndpointKindV1::Container, 0, f.rootId,
                       root.self.expectedProgramSemanticFingerprint, root.programFingerprint};
    relation.target = receiver.target;
    f.receivers = {receiver};
    f.relations = {relation};
    ASSERT_TRUE(f.Build());
    harkentest::EngineSession session(harkentest::MakeNullConfig(8, 256, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    VnCanonicalPackSetActivationReportV1 report{};
    VnPackHandle content{};
    ASSERT_EQ(VN_OK, Activate(f, report, nullptr, &content));
    const auto published = session.Engine()->packComposition.CompositeGeneration();
    ++f.relations.front().source.expectedProgramFingerprint;
    ASSERT_TRUE(f.Build());
    EXPECT_EQ(VN_BAD_PACK, Activate(f, report, nullptr, &content));
    EXPECT_EQ(published, session.Engine()->packComposition.CompositeGeneration());
}

TEST(MusicPack, RejectsLegacyTableCountsBeforeStagingAnyV22Rows) {
    Fixture f;
    f.MakeSegment(f.Stereo(256, .5f, .5f));
    ASSERT_TRUE(f.Build());
    PackCanonicalImage image;
    ASSERT_EQ(VN_OK, ParsePackCanonicalImage(f.content.data(), f.content.size(), &image));
    using Result = CurrentWorldBodyDecodeResult;
    using Prefix = CurrentWorldV3PrefixValues;
    constexpr auto mode = CurrentWorldDecodeMode::StrictPackPartition;
    constexpr auto vintage = kCurrentWorldBodyVintageV22;
    const auto& body = image.partitionBody;
    CurrentWorldBodyImage valid;
    const auto measured = detail::MakePackDecodeBudget(UINT64_MAX);
    ASSERT_EQ(Result::Ok, valid.DecodeWithBudget(body.data(), body.size(), vintage, mode, measured));
    ASSERT_NE(nullptr, valid.ProductionView());

    // An empty input reaches the header only after the image itself has been
    // admitted. Find that exact budget without assuming a platform object size.
    CurrentWorldBodyImage probe;
    std::uint64_t low = 0, high = measured->live;
    ASSERT_NE(0u, high);
    while (low < high) {
        const auto mid = low + (high - low) / 2;
        const auto result = probe.DecodeWithBudget(body.data(), 0, vintage, mode, detail::MakePackDecodeBudget(mid));
        if (result == Result::Capacity) low = mid + 1;
        else high = mid;
    }
    const auto tight = detail::MakePackDecodeBudget(low);
    ASSERT_EQ(Result::Invalid, probe.DecodeWithBudget(body.data(), 0, vintage, mode, tight));
    for (bool hasVariables : {false, true}) {
        SCOPED_TRACE(hasVariables);
        auto world = *valid.ProductionView();
        if (hasVariables) {
            world.variables = &f.variable;
            world.variableCount = 1;
            world.identity.capabilityMask |= kWorldCapabilityVariableDefinitions;
            world.identity.runtimeSemanticFingerprint = ComputeCurrentWorldFingerprintV8(world);
        }
        std::vector<std::uint8_t> bytes;
        ASSERT_TRUE(EncodeCurrentWorldBodyV22(world, bytes));
        ASSERT_EQ(Result::Ok, probe.DecodeWithResult(bytes.data(), bytes.size(), vintage, mode));
        ASSERT_EQ(Result::Capacity, probe.DecodeWithBudget(bytes.data(), bytes.size(), vintage, mode, tight));
        Prefix prefix;
        ASSERT_TRUE(TryBuildCurrentWorldV3Prefix(world, false, &prefix));
        ASSERT_NE(0u, prefix.maxTrackSchedulePrograms);
        ASSERT_NE(0u, prefix.maxTransitionRules);
        ASSERT_EQ(hasVariables, prefix.variableCount != 0);
        const auto reject = [&](const Prefix& malformed) {
            auto changed = bytes;
            PackWireBuffer<std::uint8_t> writer{changed.data(), changed.size()};
            PackWorldHeaderFields fields{writer};
            // The shared Init layout only writes variableCount when advertised.
            VisitCurrentWorldV3Prefix(malformed, fields, vintage);
            ASSERT_TRUE(fields.valid);
            ASSERT_NE(bytes, changed);
            EXPECT_EQ(Result::Invalid, probe.DecodeWithBudget(changed.data(), changed.size(), vintage, mode, tight));
            EXPECT_EQ(0u, tight->live);
        };
        auto missing = prefix;
        missing.capabilityMask &= ~kWorldCapabilityMusic;
        reject(missing);
        const auto counts = {&Prefix::trackScheduleCount, &Prefix::segmentScheduleCount, &Prefix::containerCount,
            &Prefix::transitionProgramCount, &Prefix::scheduleTrackRefCount, &Prefix::schedulePlacementCount,
            &Prefix::scheduleMarkerCount};
        unsigned index = 0;
        for (auto field : counts) {
            SCOPED_TRACE(index++);
            auto bad = prefix;
            bad.*field = 1;
            reject(bad);
        }
    }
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
    // Reject impossible counts before staging or walking either native table.
    auto oversized = *world;
    oversized.playablePropertyCount = kHardPlayablePropertyProgramCapacity + 1;
    const auto tiny = detail::MakePackDecodeBudget(1);
    EXPECT_EQ(WorldInstallStatus::InvalidWorld, m::ValidateMusicLocal(oversized, tiny));
    oversized = *world;
    oversized.playableOccurrenceCount = kHardPlayableOccurrencePropertyCapacity + 1;
    EXPECT_EQ(WorldInstallStatus::InvalidWorld, m::ValidateMusicLocal(oversized, tiny));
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

TEST(MusicPack, NestedClipPeaksAreMeasuredWithoutExpandingThePlaybackTree) {
    // Two concurrent clips per Track double the number of leaves at each
    // level. A Single between consecutive Tracks keeps every edge legal.
    const auto make = [](Fixture& f, m::U32 levels) {
        const auto sound = f.AddSound(f.Stereo(128, .25f, 0));
        auto& p = f.music;
        const m::U32 count = levels * 2 - 1;
        for (m::U32 i = 0; i < count; ++i) {
            const auto kind = i % 2 ? PlayableKindV1::Container : PlayableKindV1::Track;
            const auto self = f.AddProperty(kind, harkentest::ObjectId(25000 + i));
            p.nodes.push_back({self, i ? p.nodes.back().self.stableId : VnObjectId{}, 0, {i, 1}, i / 2});
        }
        for (m::U32 i = 0; i < count; ++i) {
            const auto target = i + 1 == count ? sound : p.nodes[i + 1].self;
            p.children.push_back({0, target});
            f.AddOccurrence(p.nodes[i].self, target, 0);
            if (i % 2) {
                p.containers.push_back({.rows = {i / 2, 1}});
                p.rows.push_back({0, 0, 0, 0});
                continue;
            }
            f.AddOccurrence(p.nodes[i].self, target, 1);
            p.trackBounds.push_back({0, 1000000, 1000000});
            p.tracks.push_back({i / 2, {i, 2}});
            for (m::U32 j = 0; j < 2; ++j)
                p.clips.push_back({harkentest::ObjectId(30000 + i + j), 1, i + j + 1, j, j, 0, 0, 1000000});
        }
    };
    Fixture fitting, oversized;
    make(fitting, 25);
    make(oversized, 26);
    PackComposition packs;
    ASSERT_EQ(VN_OK, packs.Commit({MusicCandidate(1, fitting)}, nullptr, 0, 8, 0));
    const auto generation = packs.CompositeGeneration();
    const auto& root = fitting.music.nodes.front().self;
    const auto lookup = packs.Lookup(root.stableId);
    ASSERT_EQ(VN_OK, lookup.result);
    PackPlaybackView world;
    ASSERT_TRUE(packs.PlaybackViewAtLease(lookup.lease, &world));
    m::ResolvedNode node;
    ASSERT_EQ(VN_OK, ResolveMusicNode(world, root, &node));
    EXPECT_EQ(1ull << 25, node.demand.simultaneousVoices);
    EXPECT_EQ(99ull << 25, node.demand.simultaneousRows);
    EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY,
        packs.Commit({MusicCandidate(1, oversized)}, nullptr, 0, 8, 0));
    EXPECT_EQ(generation, packs.CompositeGeneration());
    EXPECT_EQ(VN_OK, ResolveMusicNode(world, root, &node));
    EXPECT_EQ(VN_OK, packs.ReleaseLease(lookup.lease));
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

TEST(MusicPack, StandaloneStemProvesItsAncestorAndCatchesAnIncompatibleParent) {
    Fixture track, parent;
    track.MakeSegment(track.Stereo(2048, .25f, .25f));
    parent.properties.push_back(track.properties.back());
    parent.music.nodes.push_back(track.music.nodes.front());
    parent.music.segments = track.music.segments;
    const auto& segment = parent.properties.back();
    const StructuralAncestorRefV1 ancestor{Property::Segment, 0, segment.stableId,
        segment.programSemanticFingerprint, MakeStructuralAncestorPayloadV1(segment.payload)};
    track.properties.pop_back();
    track.properties.back().structuralAncestors = &ancestor;
    track.properties.back().structuralAncestorCount = 1;
    track.music.nodes.erase(track.music.nodes.begin());
    track.music.nodes[0].children.first = 0;
    track.music.children.erase(track.music.children.begin());
    track.music.segments.clear();
    auto& context = track.music.isolatedContexts.emplace_back();
    context.segmentId = segment.stableId;
    context.ticks = parent.music.segments[0].ticks;
    context.clock = parent.music.segments[0].clock;
    context.timingFingerprint = ComputeTimingFingerprint(context);
    track.music.isolatedStems.push_back({0, 0, {0, 1}, context.timingFingerprint});
    track.music.ancestors.push_back(segment.stableId);
    track.rootId = track.trackId;

    PackComposition packs;
    ASSERT_EQ(VN_OK, packs.Commit({MusicCandidate(1, track)}, nullptr, 0, 8, 0));
    const auto lookup = packs.Lookup(track.trackId);
    ASSERT_EQ(VN_OK, lookup.result);
    PackPlaybackView old;
    ASSERT_TRUE(packs.PlaybackViewAtLease(lookup.lease, &old));
    m::ResolvedNode stem;
    ASSERT_EQ(VN_OK, ResolveMusicNode(old, track.music.nodes.front().self, &stem));
    ASSERT_EQ(m::Role::Stem, stem.role);
    ASSERT_NE(nullptr, stem.segmentContext);
    EXPECT_EQ(context.timingFingerprint, stem.segmentContext->timingFingerprint);
    EXPECT_EQ(4u, stem.demand.maxFullRows);
    const m::MusicPathStep step{PlayableKindV1::Track, track.trackId, 0, 0, track.clipId};
    EXPECT_EQ(4u, m::MusicPathRows(old, stem.handle->self, {&step, 1}));
    ResolvedPlayablePropertyCutStorageV1 cut;
    ASSERT_TRUE(cut.Reset({}));
    ASSERT_EQ(ResolvedPlayablePropertyCutStatusV1::Ok, cut.ResolveMusic(
        old, stem.handle->self, {&step, 1}));
    EXPECT_EQ(segment.stableId, cut.View().path[0].stableId);
    EXPECT_EQ(4u, cut.View().pathCount);

    parent.music.children.push_back({0, track.music.nodes[0].self, track.music.nodes[0].programFingerprint});
    EXPECT_NE(VN_OK, packs.Commit({MusicCandidate(1, track), MusicCandidate(2, parent)}, nullptr, 0, 8, 0));
    ASSERT_EQ(VN_OK, packs.Commit({MusicCandidate(1, track), MusicCandidate(2, parent, 1)}, nullptr, 0, 8, 0));
    const auto ready = packs.CompositeGeneration();
    parent.music.segments[0].clock.microsPerQuarter = 750000;
    EXPECT_EQ(VN_BAD_PACK, packs.Commit({MusicCandidate(1, track), MusicCandidate(2, parent, 1)}, nullptr, 0, 8, 0));
    EXPECT_EQ(ready, packs.CompositeGeneration());
    EXPECT_EQ(500000, stem.segmentContext->clock.microsPerQuarter);
    EXPECT_EQ(VN_OK, packs.ReleaseLease(lookup.lease));
    track.music.isolatedStems.clear();
    track.music.isolatedContexts.clear();
    track.music.ancestors.clear();
    EXPECT_EQ(VN_BAD_PACK, packs.Commit({MusicCandidate(1, track)}, nullptr, 0, 8, 0));
}

TEST(MusicPack, VariableReferencesAndStemRolesCheckedBeforeAnUnselectedBranchCanRun) {
    auto config = harkentest::MakeNullConfig();
    config.maxTriggerDepth = 2;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    Fixture f;
    f.MakeMatch(f.Stereo(256, .125f, .25f), false, 2);
    f.variable.defaultValue = 1;
    f.music.axes[1].variable = harkentest::ObjectId(92771);
    ASSERT_TRUE(f.Build());
    VnCanonicalPackSetActivationReportV1 report{};
    EXPECT_NE(VN_OK, Activate(f, report));
    f.variables.push_back(harkentest::MakeVariableDefinition(f.music.axes[1].variable,
                          VariableKindV1::Step, 0, 1, 0));
    ASSERT_TRUE(f.Build());
    VnPackHandle content = 0;
    ASSERT_EQ(VN_OK, Activate(f, report, nullptr, &content));
    const auto generation = session.Engine()->packComposition.CompositeGeneration();
    Fixture bad;
    bad.MakeSegment(bad.Stereo(256, .5f, 0));
    bad.revision = 2;
    bad.music.trackBounds.push_back({0, 1, 1});
    bad.music.tracks[0].ownBounds = 0;
    ASSERT_TRUE(bad.Build());
    EXPECT_EQ(VN_BAD_PACK, Activate(bad, report, nullptr, &content));
    EXPECT_EQ(generation, session.Engine()->packComposition.CompositeGeneration());
}
void MakeNestedQueue(Fixture& f) {
    f.MakeMatch(f.Stereo(256, .25f, 0), false, 2);
    auto& queue = f.music.containers.back();
    queue = {};
    queue.mode = m::Mode::Queue;
    queue.queueLoop = {3, 0};
    queue.rows = {2, 1};
    f.music.rows.resize(3);
    f.music.rows.back().conditions = {};
    f.music.rows.back().repeat = {2, 0};
    f.music.axes.resize(1);
    f.music.matchCells.resize(2);
    const auto set = [](PlayablePropertyPayloadViewV1& payload, unsigned id, float value) {
        payload.presentMask |= UINT64_C(1) << (id - 1);
        payload.values[id - 1].bits = std::bit_cast<std::uint32_t>(value);
    };
    set(f.properties[0].payload, HK_PACK_PROPERTY_VOLUME, -1);
    set(f.properties[0].payload, HK_PACK_PROPERTY_SPATIAL_PANNING, .25f);
    set(f.properties[1].payload, HK_PACK_PROPERTY_VOLUME, -2);
    set(f.properties[2].payload, HK_PACK_PROPERTY_PITCH, 300);
    set(f.occurrences[0].payload, HK_PACK_PROPERTY_PITCH, -100);
    set(f.occurrences[1].payload, HK_PACK_PROPERTY_VOLUME, -3);
    for (auto& row : f.occurrences) row.payload.presentMask |= 1u << (HK_PACK_PROPERTY_LOOP_COUNT - 1);
    f.occurrences[0].payload.values[HK_PACK_PROPERTY_LOOP_COUNT - 1].bits = 0;
    f.occurrences[1].payload.values[HK_PACK_PROPERTY_LOOP_COUNT - 1].bits = 5;
}

TEST(MusicPack, QueueAndSoundOverridesAreLocalToTheirOwnOccurrences) {
    Fixture f;
    MakeNestedQueue(f);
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
    PackPlaybackView view;
    ASSERT_TRUE(packs.PlaybackViewAtLease(action.lease, &view));
    m::ResolvedNode nested;
    ASSERT_EQ(VN_OK, ResolveMusicNode(view, f.music.nodes[1].self, &nested));
    const m::MusicPathStep path[] = {{PlayableKindV1::Container, f.rootId, 0, 0},
                                     {PlayableKindV1::Container, nested.handle.stableId, 0, 0}};
    m::Count loops;
    ASSERT_EQ(VN_OK, ResolveQueueLoop(view, nested, nullptr, loops));
    EXPECT_EQ(3u, loops.total);
    EXPECT_EQ(0u, loops.infinite);
    ASSERT_EQ(VN_OK, ResolveQueueLoop(view, nested, &path[0], loops));
    EXPECT_EQ(0u, loops.total);
    EXPECT_EQ(1u, loops.infinite);
    auto wrong = path[0];
    ++wrong.childOrdinal;
    EXPECT_EQ(VN_BAD_PACK, ResolveQueueLoop(view, nested, &wrong, loops));
    ResolvedPlayablePropertyCutStorageV1 cut;
    ASSERT_TRUE(cut.Reset({}));
    ASSERT_EQ(ResolvedPlayablePropertyCutStatusV1::Ok, cut.ResolveMusic(view, f.music.nodes[0].self, path));
    EXPECT_EQ(5u, cut.View().loopCount);
    EXPECT_EQ(5u, cut.View().pathCount);
    EXPECT_FLOAT_EQ(-6.f, cut.View().volumeDb);
    EXPECT_FLOAT_EQ(200.f, cut.View().pitchCents);
    EXPECT_FLOAT_EQ(.25f, cut.View().spatial.panning);
    EXPECT_EQ(VN_BUS_MASTER, cut.View().outputBusRef);
    EXPECT_EQ(VN_OK, packs.ReleaseLease(action.lease));
}

TEST(MusicPack, RetainedParentOwnsItsOverrideWhileNewQueueOwnsTheRemainingPath) {
    Fixture f;
    MakeNestedQueue(f);
    ASSERT_TRUE(f.Build());
    auto config = harkentest::MakeNullConfig();
    config.maxTriggerDepth = 2;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    VnCanonicalPackSetActivationReportV1 report{};
    VnPackHandle content = 0;
    ASSERT_EQ(VN_OK, Activate(f, report, nullptr, &content));
    auto& packs = session.Engine()->packComposition;
    const auto old = packs.Lookup(f.actionId);
    ASSERT_EQ(VN_OK, old.result);
    PackPlaybackView previous;
    ASSERT_TRUE(packs.PlaybackViewAtLease(old.lease, &previous));

    f.revision = 2;
    f.samples = f.Stereo(256, 0, .5f);
    f.properties[0].payload.values[HK_PACK_PROPERTY_VOLUME - 1].bits = std::bit_cast<std::uint32_t>(-11.f);
    f.properties[1].payload.values[HK_PACK_PROPERTY_VOLUME - 1].bits = std::bit_cast<std::uint32_t>(-4.f);
    f.occurrences[0].payload.values[HK_PACK_PROPERTY_LOOP_COUNT - 1].bits = 4;
    f.occurrences[1].payload.values[HK_PACK_PROPERTY_LOOP_COUNT - 1].bits = 6;
    ASSERT_TRUE(f.Build());
    ASSERT_EQ(VN_OK, Activate(f, report, nullptr, &content));
    const auto now = packs.Lookup(f.actionId);
    ASSERT_EQ(VN_OK, now.result);
    PackPlaybackView current;
    ASSERT_TRUE(packs.PlaybackViewAtLease(now.lease, &current));
    m::ResolvedNode nested;
    ASSERT_EQ(VN_OK, ResolveMusicNode(current, f.music.nodes[1].self, &nested));
    const auto& root = f.music.nodes.front().self;
    m::MusicPathStep path[] = {{PlayableKindV1::Container, f.rootId, 0, 0, {}, 1},
                               {PlayableKindV1::Container, nested.handle.stableId, 0, 0, {}, 2}};
    const PackPlaybackView* views[]{&previous, &current};
    const m::MusicPathSources sources{views, [](const void* opaque, m::U64 token) noexcept {
        return token == 1 || token == 2 ? static_cast<const PackPlaybackView* const*>(opaque)[token - 1] : nullptr;
    }};
    m::Count loops;
    ASSERT_EQ(VN_OK, ResolveQueueLoop(current, nested, &path[0], loops, sources));
    EXPECT_EQ(1u, loops.infinite);
    ASSERT_EQ(VN_OK, ResolveQueueLoop(current, nested, &path[0], loops));
    EXPECT_EQ(4u, loops.total);
    ResolvedPlayablePropertyCutStorageV1 cut;
    ASSERT_TRUE(cut.Reset({}));
    using Status = ResolvedPlayablePropertyCutStatusV1;
    EXPECT_EQ(5u, m::MusicPathRows(current, root, path, sources));
    ASSERT_EQ(Status::Ok, cut.ResolveMusic(current, root, path));
    EXPECT_FLOAT_EQ(-4.f - 3.f - 11.f, cut.View().volumeDb);
    ASSERT_EQ(Status::Ok, cut.ResolveMusic(current, root, path, sources));
    EXPECT_FLOAT_EQ(-2.f - 3.f - 11.f, cut.View().volumeDb);
    EXPECT_EQ(6u, cut.View().loopCount);
    ASSERT_EQ(5u, cut.View().pathCount);
    EXPECT_EQ(1u, cut.View().path[1].source.ownerRevision);
    EXPECT_EQ(2u, cut.View().path[2].source.ownerRevision);
    EXPECT_EQ(2u, cut.View().path[4].source.ownerRevision);
    path[0].ownerClosureToken = 3;
    EXPECT_EQ(0u, m::MusicPathRows(current, root, path, sources));
    EXPECT_EQ(Status::PathMismatch, cut.ResolveMusic(current, root, path, sources));
    EXPECT_EQ(VN_BAD_PACK, ResolveQueueLoop(current, nested, &path[0], loops, sources));
    EXPECT_FLOAT_EQ(-2.f - 3.f - 11.f, cut.View().volumeDb);
    EXPECT_EQ(VN_OK, packs.ReleaseLease(old.lease));
    EXPECT_EQ(VN_OK, packs.ReleaseLease(now.lease));
}
} // namespace
