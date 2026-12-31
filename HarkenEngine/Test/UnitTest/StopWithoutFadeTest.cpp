#include "Common/MusicScore.h"
#include "Common/MusicStreamSource.h"

#include <string>
#include <tuple>

namespace {
using namespace harkentest::musichost;

enum class Content { Sound, StreamedSound, Queue, Segment, Music, StreamedMusic };
enum class Way { ActionFiring, Emitter, All, Step, LaterStep, StepAtBeat };
using Stop = std::tuple<Content, Way>;

constexpr float level = .5f;
constexpr auto ramp = frame(.005);

class StopWithoutFade : public ::testing::TestWithParam<Stop> {};

// Everything plays at a constant level, so the output shows how it ends.
TEST_P(StopWithoutFade, EndsSoonAndWithoutAClick) {
    const auto [content, way] = GetParam();
    const bool streamed = content == Content::StreamedSound || content == Content::StreamedMusic;
    Host host;
    ScoreBuilder score(host.pack);
    Ref root;
    if (content == Content::Sound || content == Content::StreamedSound) root = score.Sound(2, level, level);
    if (content == Content::Queue) root = score.Loop(score.Sound(2, level, level));
    if (content == Content::Segment) root = score.Part(level, level, 2);
    if (content == Content::Music || content == Content::StreamedMusic) root = score.Loop(score.Part(level, level, 2));
    host.pack.rootId = root.stableId;
    host.pack.streamed = streamed;
    host.pack.steps = {Fixture::Play(root)};
    if (way == Way::LaterStep) {
        host.pack.steps.push_back(Fixture::Play(root, 1500000000));
        host.pack.steps.back().opcode = ActionOpcodeV1::Stop;
    }
    ASSERT_TRUE(host.pack.RefreshReferences());
    auto step = host.pack.steps.front();
    step.opcode = ActionOpcodeV1::Stop;
    if (way == Way::StepAtBeat) {
        step.quantizeTiming = ActionQuantizeTimingV1::NextBeat;
        step.quantizeReference = step.target;
    }
    ActionProgramViewV1 stop{};
    stop.actionStableId = ObjectId(harkentest::packfoundation::kActionBase + 1);
    stop.steps = &step;
    stop.stepCount = stop.expandedStepOccurrenceCount = stop.expandedFiringCount = 1;
    stop.directFeatureMask = stop.transitiveFeatureMask = way == Way::StepAtBeat ? 2 : 0;
    stop.programSemanticFingerprint = ComputeActionProgramFingerprintV1(stop);
    ASSERT_TRUE(host.pack.Build(false, &stop));
    PackBytes init{host.pack.init}, bytes{host.pack.content};
    harkentest::EngineSession session(HostConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NO_FATAL_FAILURE(ActivateMusicBytes(host, init, bytes));
    VnPostActionDesc post{};
    post.structSize = sizeof(post);
    post.actionId = host.pack.actionId;
    ASSERT_EQ(VN_OK, Vn_CreateEmitter(&post.emitter));
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &host.firing));
    ASSERT_NO_FATAL_FAILURE(host.Render(120, streamed));
    const auto start = host.Onset(), before = host.pcm.size();
    ASSERT_LT(start, before);
    VnActionFiringHandle other{};
    if (way == Way::ActionFiring) ASSERT_EQ(VN_OK, Vn_StopActionFiring(host.firing, 0));
    if (way == Way::Emitter) ASSERT_EQ(VN_OK, Vn_StopEmitter(post.emitter, 0));
    if (way == Way::All) ASSERT_EQ(VN_OK, Vn_StopAll(0));
    if (way == Way::Step || way == Way::StepAtBeat) {
        post.actionId = stop.actionStableId;
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &other));
    }
    ASSERT_NO_FATAL_FAILURE(host.Render(way == Way::LaterStep ? 200 : 100, streamed));
    const auto silent = [](float value) { return value == 0; };
    const auto end = static_cast<std::size_t>(std::find_if(host.pcm.begin() + start, host.pcm.end(), silent) - host.pcm.begin());
    ASSERT_GT(end, start + ramp);
    ASSERT_LT(end, host.pcm.size());
    if (way == Way::LaterStep) {
        // The step counts from the post, and a stream may begin later than planned.
        EXPECT_LE(end, start + frame(1.5) + ramp + block + 1);
        if (!streamed) EXPECT_GE(end + block + 1, start + frame(1.5) + ramp);
    } else if (way == Way::StepAtBeat) EXPECT_NEAR(start + frame(1) + ramp, end, 1);
    else EXPECT_LE(end, before + ramp + 4 * block);
    EXPECT_TRUE(std::all_of(host.pcm.begin() + end, host.pcm.end(), silent));
    EXPECT_FLOAT_EQ(level, host.pcm[end - ramp - 2]);
    float largest = 0;
    for (auto i = start + 1; i <= end; ++i) largest = std::max(largest, std::abs(host.pcm[i] - host.pcm[i - 1]));
    EXPECT_LT(largest, 1.1f * level / ramp);
    host.CheckEnd(way == Way::ActionFiring || way == Way::All ? VN_ACTION_OUTCOME_CANCELLED : VN_ACTION_OUTCOME_SUCCEEDED);
    EXPECT_EQ(0u, session.Engine()->voices.ActiveCount());
}

std::vector<Stop> Stops() {
    std::vector<Stop> out;
    for (auto content : {Content::Sound, Content::StreamedSound, Content::Queue, Content::Segment, Content::Music, Content::StreamedMusic})
        for (auto way : {Way::ActionFiring, Way::Emitter, Way::All, Way::Step, Way::LaterStep}) out.push_back({content, way});
    out.push_back({Content::Segment, Way::StepAtBeat});
    return out;
}

std::string StopName(const ::testing::TestParamInfo<Stop>& info) {
    constexpr const char* contents[] = {"Sound", "StreamedSound", "Queue", "Segment", "Music", "StreamedMusic"};
    constexpr const char* ways[] = {"ActionFiring", "Emitter", "All", "Step", "LaterStep", "StepAtBeat"};
    return std::string(contents[static_cast<int>(std::get<0>(info.param))]) + "_" + ways[static_cast<int>(std::get<1>(info.param))];
}

INSTANTIATE_TEST_SUITE_P(Playback, StopWithoutFade, ::testing::ValuesIn(Stops()), StopName);

TEST(StopBeforeTheFirstSample, StaysSilent) {
    for (const bool music : {false, true}) {
        SCOPED_TRACE(music);
        Host host;
        ScoreBuilder score(host.pack);
        const auto root = music ? score.Loop(score.Part(level, level, 2)) : score.Sound(2, level, level);
        host.pack.rootId = root.stableId;
        host.pack.steps = {Fixture::Play(root)};
        harkentest::EngineSession session(HostConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(host.ActivateAndPlay());
        ASSERT_EQ(VN_OK, Vn_StopActionFiring(host.firing, 0));
        ASSERT_NO_FATAL_FAILURE(host.Render(40));
        EXPECT_EQ(0, host.Audible());
        host.CheckEnd(VN_ACTION_OUTCOME_CANCELLED);
    }
}
}
