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
        EXPECT_EQ(VN_OK, Activate(f, report, f.streamed ? path.c_str() : nullptr));
    }
}
} // namespace
