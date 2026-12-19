#include "Common/MusicPackFixture.h"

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
} // namespace
