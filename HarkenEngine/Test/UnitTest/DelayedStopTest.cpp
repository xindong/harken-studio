#include "Common/MusicScore.h"
#include "Common/MusicStreamSource.h"

#include <string>
#include <tuple>
#include <utility>

namespace {
using namespace harkentest::musichost;

enum class Content { Sound, Queue, Segment, Music, StreamedMusic };
struct Timing { double delay, fade; };
// The Stop follows the Play in one Action, or another Action stops what is already playing.
using Case = std::tuple<Content, bool, Timing>;

constexpr float level = .5f;
constexpr auto ramp = frame(.005);

ActionStepProgramViewV1 StopStep(Ref target, Timing timing) {
    auto step = Fixture::Play(target, frame(timing.delay) * 1000000000 / rate);
    step.opcode = ActionOpcodeV1::Stop;
    step.fade = {AuthoredTimeDomainV1::AbsoluteNanoseconds, static_cast<std::int64_t>(timing.fade * 1e9 + .5), 1};
    return step;
}

struct Session {
    Host host;
    ScoreBuilder score{host.pack};
    Ref root, marker;
    std::vector<ActionStepProgramViewV1> others;
    ActionProgramViewV1 other{};
    PackBytes init{host.pack.init}, bytes{host.pack.content};
    std::unique_ptr<harkentest::EngineSession> engine;
    VnPostActionDesc post{};

    void Make(Content content) {
        if (content == Content::Sound) root = score.Sound(5, level, 0);
        if (content == Content::Queue) root = score.Loop(score.Sound(5, level, 0));
        if (content == Content::Segment) root = score.Part(level, 0, 5);
        if (content == Content::Music || content == Content::StreamedMusic) root = score.Loop(score.Part(level, 0, 5));
        marker = score.Sound(.1, 0, level);
        host.pack.rootId = root.stableId;
        host.pack.streamed = content == Content::StreamedMusic;
    }
    void Start(std::vector<ActionStepProgramViewV1> first, std::vector<ActionStepProgramViewV1> second) {
        ASSERT_TRUE(host.pack.RefreshReferences());
        host.pack.steps = std::move(second);
        ASSERT_TRUE(host.pack.RefreshReferences());
        others = std::exchange(host.pack.steps, std::move(first));
        ASSERT_TRUE(host.pack.RefreshReferences());
        for (std::uint32_t i = 0; i < others.size(); ++i) others[i].authoredEventIndex = i;
        other.actionStableId = ObjectId(harkentest::packfoundation::kActionBase + 1);
        other.steps = others.data();
        other.stepCount = other.expandedStepOccurrenceCount = static_cast<std::uint32_t>(others.size());
        other.expandedFiringCount = 1;
        other.directFeatureMask = other.transitiveFeatureMask = 1;
        other.programSemanticFingerprint = ComputeActionProgramFingerprintV1(other);
        ASSERT_TRUE(host.pack.Build(false, &other));
        engine = std::make_unique<harkentest::EngineSession>(HostConfig());
        ASSERT_EQ(VN_OK, engine->InitResult());
        ASSERT_NO_FATAL_FAILURE(ActivateMusicBytes(host, init, bytes));
        post.structSize = sizeof(post);
        post.actionId = host.pack.actionId;
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &host.firing));
        ASSERT_EQ(VN_OK, Vn_Update());
    }
};

class DelayedStop : public ::testing::TestWithParam<Case> {};

// The marker starts together with the Stop, on the other side.
TEST_P(DelayedStop, FadesFromItsDelayOnAndThenEnds) {
    const auto [content, same, timing] = GetParam();
    Session session;
    session.Make(content);
    auto& host = session.host;
    const auto play = Fixture::Play(session.root);
    const auto stop = StopStep(session.root, timing);
    const auto marker = Fixture::Play(session.marker, stop.delay.numerator);
    if (same) ASSERT_NO_FATAL_FAILURE(session.Start({play, stop, marker}, {stop, marker}));
    else ASSERT_NO_FATAL_FAILURE(session.Start({play}, {stop, marker}));
    VnActionFiringHandle second = 0;
    if (!same) {
        ASSERT_NO_FATAL_FAILURE(host.Render(120, host.pack.streamed));
        session.post.actionId = session.other.actionStableId;
        ASSERT_EQ(VN_OK, Vn_PostAction(&session.post, &second));
    }
    ASSERT_NO_FATAL_FAILURE(host.Render(static_cast<unsigned>(frame(timing.delay + timing.fade + .3) / block), host.pack.streamed));
    const auto start = host.Onset();
    const auto begin = static_cast<std::size_t>(std::find_if(host.right.begin(), host.right.end(),
        [](float value) { return value != 0; }) - host.right.begin());
    ASSERT_LT(begin, host.right.size());
    const auto fade = std::max(frame(timing.fade), ramp);
    const auto end = static_cast<std::size_t>(host.pcm.rend() - std::find_if(host.pcm.rbegin(), host.pcm.rend(),
        [](float value) { return value != 0; }));
    EXPECT_NEAR(begin + fade, end, block + 1);
    float largest = 0;
    for (auto i = start + 1; i < std::min(end + 1, host.pcm.size()); ++i) {
        const auto expected = i <= begin ? 1. : std::max(0., 1. - static_cast<double>(i - begin) / fade);
        ASSERT_NEAR(level * expected, host.pcm[i], level * (block + 1.) / fade) << "frame " << i << " from " << begin;
        largest = std::max(largest, std::abs(host.pcm[i] - host.pcm[i - 1]));
    }
    EXPECT_LT(largest, 1.1f * level / ramp);
    host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
    host.firing = second;
    if (!same) host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
    EXPECT_EQ(0u, session.engine->Engine()->voices.ActiveCount());
}

std::string CaseName(const ::testing::TestParamInfo<Case>& info) {
    constexpr const char* contents[] = {"Sound", "Queue", "Segment", "Music", "StreamedMusic"};
    const auto [content, same, timing] = info.param;
    return std::string(contents[static_cast<int>(content)]) + (same ? "_SameAction" : "_OtherAction") +
        "_Delay" + std::to_string(std::lround(timing.delay * 1000)) + "_Fade" + std::to_string(std::lround(timing.fade * 1000));
}

INSTANTIATE_TEST_SUITE_P(Playback, DelayedStop, ::testing::Combine(
    ::testing::Values(Content::Sound, Content::Queue, Content::Segment, Content::Music, Content::StreamedMusic),
    ::testing::Bool(), ::testing::Values(Timing{.1, 0}, Timing{.3, .1}, Timing{.3, .5}, Timing{.65, .1}, Timing{1, .5}, Timing{.5, 2})),
    CaseName);

TEST(DelayedStop, ALateOneStillStops) {
    for (const double fade : {0., .5}) {
        SCOPED_TRACE(fade);
        Session session;
        session.Make(Content::Music);
        const auto stop = StopStep(session.root, {1, fade});
        ASSERT_NO_FATAL_FAILURE(session.Start({Fixture::Play(session.root), stop}, {stop}));
        ASSERT_NO_FATAL_FAILURE(session.host.Render(20));
        // The audio goes on for longer than the Stop takes while nobody can serve the timeline.
        std::array<float, block * 2> output{};
        {
            const std::lock_guard busy(harken::detail::TimelineControlMutex());
            for (unsigned i = 0; i < frame(1.8) / block; ++i)
                ASSERT_EQ(VN_OK, Vn_RenderHostOutput(output.data(), block, 2));
        }
        EXPECT_NE(0, output[0]);
        ASSERT_NO_FATAL_FAILURE(session.host.Render(40));
        EXPECT_EQ(0, session.host.pcm.back());
        session.host.CheckEnd(VN_ACTION_OUTCOME_SUCCEEDED);
    }
}
} // namespace
