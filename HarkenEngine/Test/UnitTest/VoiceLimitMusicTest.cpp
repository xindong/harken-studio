#include "Common/MusicScore.h"
#include "Common/VoiceLimitFixture.h"

#include <gtest/gtest.h>

namespace {
using namespace harkentest::musichost;
using harkentest::limits::Chain;
using harkentest::limits::Image;
using harkentest::limits::Leaf;

void Limit(Fixture& pack, std::vector<Leaf> leaves) {
    pack.configureInit = [](auto& image) {
        image.AddEntry(HK_PACK_ENTRY_KIND_VOICE_LIMITS, VnObjectId{}, Image(0), HK_PACK_VOICE_LIMITS_VINTAGE);
    };
    pack.configureContent = [rows = std::move(leaves)](auto& image) {
        image.AddEntry(HK_PACK_ENTRY_KIND_VOICE_LIMITS, VnObjectId{},
            Image(HK_PACK_VOICE_LIMIT_DEFAULT, rows), HK_PACK_VOICE_LIMITS_VINTAGE);
    };
}

std::vector<VnVoiceLimitEventV1> Drain() {
    std::vector<VnVoiceLimitEventV1> rows(16);
    std::uint32_t count{};
    std::uint64_t dropped{};
    EXPECT_EQ(VN_OK, Vn_DrainVoiceLimitEvents(rows.data(), static_cast<unsigned>(rows.size()), &count, &dropped));
    EXPECT_EQ(0u, dropped);
    rows.resize(count);
    return rows;
}

TEST(VoiceLimitMusic, ConsecutiveDeniedQueueItemsKeepBothSeamsAndTheSuccessor) {
    Host host;
    auto& f = host.pack;
    ScoreBuilder score(f);
    const auto anchor = score.Sound(1, .125f, 0);
    const auto a = score.Sound(.25, 0, .25f);
    const auto b = score.Sound(.25, 0, .375f);
    const auto c = score.Sound(.25, 0, .5f);
    const auto queue = score.Group({a, b, c}, {}, {});
    f.rootId = queue.stableId;
    f.steps = {f.Play(anchor), f.Play(queue)};
    const Chain common{{queue.stableId, 1}};
    Limit(f, {{anchor.stableId, common}, {a.stableId, common}, {b.stableId, common}, {c.stableId, {}}});
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(frame(1.25)));
    const auto start = host.Onset();
    ASSERT_LT(start, frame(.1));
    const auto rows = Drain();
    ASSERT_EQ(2u, rows.size());
    EXPECT_EQ(a.stableId, rows[0].soundId);
    EXPECT_EQ(b.stableId, rows[1].soundId);
    EXPECT_EQ(start, rows[0].blockIndex * block + rows[0].offsetFrames);
    EXPECT_EQ(start + frame(.25), rows[1].blockIndex * block + rows[1].offsetFrames);
    EXPECT_TRUE(std::all_of(host.right.begin(), host.right.begin() + start + frame(.5),
                            [](float v) { return v == 0; }));
    Sample(host, start + frame(.5), .125f, .5f);
    Sample(host, start + frame(.75) - 1, .125f, .5f);
    Sample(host, start + frame(.75), .125f, 0);
    Sample(host, start + rate, 0, 0);
    host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
    EXPECT_EQ(0u, session.Engine()->sourceTerminals.OccupiedCount());
    EXPECT_EQ(0u, session.Engine()->voices.ActiveCount());
}

TEST(VoiceLimitMusic, LateBrassUsesRealEntryAndCannotMoveTheDrumOrTheMarker) {
    for (bool replace : {false, true}) {
        SCOPED_TRACE(replace);
        Host host;
        auto& f = host.pack;
        ScoreBuilder score(f);
        const auto segment = score.Stems(3, {.125f, 0}, {0, .25f});
        auto& clip = f.music.clips[1];
        clip.start = 3840;
        clip.duration = 1920;
        const auto brass = f.additionalMedia.front().id;
        const auto solo = score.Sound(1.5, 0, .0625f);
        const auto hit = score.Sound(.125, 0, .5f);
        f.rootId = segment.stableId;
        f.steps = {f.Play(segment), f.Play(solo, 1'000'000'000), f.Play(hit)};
        const Chain pool{{brass, 1, 0, static_cast<std::uint16_t>(replace)}};
        Limit(f, {{f.soundId, {}}, {brass, pool}, {solo.stableId, pool}, {hit.stableId, {}}});
        ASSERT_TRUE(f.RefreshReferences());
        auto step = f.steps.back();
        f.steps.pop_back();
        step.quantizeTiming = ActionQuantizeTimingV1::NextMarker;
        step.quantizeReference = f.steps.front().target;
        step.ifSilent = ActionIfSilentV1::Drop;
        ActionProgramViewV1 marker{};
        marker.actionStableId = harkentest::limits::Action(1);
        marker.steps = &step;
        marker.stepCount = marker.expandedStepOccurrenceCount = marker.expandedFiringCount = 1;
        marker.directFeatureMask = marker.transitiveFeatureMask = 2 | 8;
        marker.programSemanticFingerprint = ComputeActionProgramFingerprintV1(marker);

        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_TRUE(f.Build(false, &marker));
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(f, report));
        VnPostActionDesc post{sizeof(post), 0, f.actionId};
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &host.firing));
        ASSERT_NO_FATAL_FAILURE(host.Render(32));
        const auto start = host.Onset();
        ASSERT_LT(start, host.pcm.size());
        post.actionId = marker.actionStableId;
        VnActionFiringHandle quantized{};
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &quantized));
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(start + frame(1.9)));
        EXPECT_TRUE(Drain().empty());
        Sample(host, start + frame(1.25), .125f, .0625f);
        ASSERT_NO_FATAL_FAILURE(host.RenderTo(start + frame(3.25)));
        const auto rows = Drain();
        ASSERT_EQ(1u, rows.size());
        const auto at = start + 2 * rate;
        EXPECT_EQ(at, rows[0].blockIndex * block + rows[0].offsetFrames);
        EXPECT_EQ(brass, rows[0].limitId);
        EXPECT_EQ(replace ? solo.stableId : brass, rows[0].soundId);
        EXPECT_EQ(replace ? VN_VOICE_LIMIT_STOP_OLDEST : VN_VOICE_LIMIT_REJECT_NEW, rows[0].behavior);
        Sample(host, at - 1, .125f, .0625f);
        Sample(host, at + 256, .125f, replace ? .25f : .0625f);
        Sample(host, at + frame(.75), .125f, replace ? .25f : 0);
        EXPECT_TRUE(std::all_of(host.pcm.begin() + start, host.pcm.begin() + start + 3 * rate,
            [](float sample) { return sample == .125f; }));
        Sample(host, start + 3 * rate - 1, .125f, replace ? .25f : 0);
        Sample(host, start + 3 * rate, 0, .5f);
        host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
        EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(quantized));
        EXPECT_EQ(0u, session.Engine()->voices.ActiveCount());
    }
}
} // namespace
