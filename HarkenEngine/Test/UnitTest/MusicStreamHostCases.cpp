#include "Common/MusicHost.h"

#include <atomic>
#include <cstring>

namespace {
using namespace harkentest::musichost;
using harkentest::ObjectId;
using namespace std::chrono_literals;
constexpr float source = .125f, head = .25f, body = .0625f;
constexpr float seekMarker = .1875f;
constexpr float otherSource = .03125f, otherTarget = .015625f;
constexpr float otherSeek = .09375f;
constexpr float epsilon = .00001f;
constexpr unsigned frames = 4 * rate;

// Delay only the selected stream's actual payload, after Pack activation. The
// resident sibling shares the Pack and the Action, but has an independent root.
struct PackBytes {
    const std::vector<std::uint8_t>& data;
    const std::thread::id owner = std::this_thread::get_id();
    std::uint64_t first = 0, last = 0, seek = 0;
    std::atomic<bool> hold{false}, entered{false}, cancelled{false}, failed{false};
    std::atomic<bool> holdSeek{false}, enteredSeek{false};
    std::atomic<unsigned> releases{0}, heads{0};

    void Locate(const std::vector<float>& target) {
        std::vector<std::uint8_t> bytes;
        const RuntimeMediaInfo info{rate, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, target.size() / 2};
        ASSERT_EQ(VN_OK, BuildRuntimeMedia(info, {reinterpret_cast<const std::uint8_t*>(target.data()),
                                                 target.size() * sizeof(float)}, bytes));
        const auto p = std::search(data.begin(), data.end(), bytes.begin(), bytes.end());
        ASSERT_NE(data.end(), p);
        first = p - data.begin() + LoadLE64(bytes.data() + offsetof(HkRuntimeMediaHeader, payloadOffset));
        last = p - data.begin() + bytes.size();
        ASSERT_LT(first, last);
        const auto chunk = LoadLE32(bytes.data() + offsetof(HkRuntimeMediaHeader, pcmChunkFrames));
        ASSERT_GT(chunk, 0u);
        seek = first + (rate / chunk) * chunk * 2 * sizeof(float);
    }

    static std::int32_t Read(void* context, std::uint64_t offset, void* destination, std::uint32_t count,
                             std::uint32_t* read, const VnReadCancellationViewV1* cancel) {
        auto& file = *static_cast<PackBytes*>(context);
        *read = 0;
        if (offset > file.data.size() || count > file.data.size() - offset) return VN_BYTE_READ_IO_ERROR;
        const bool seeking = offset <= file.seek && offset + count > file.seek;
        auto& barrier = seeking ? file.holdSeek : file.hold;
        if (offset < file.last && offset + count > file.first && barrier.load()) {
            (seeking ? file.enteredSeek : file.entered).store(true);
            const auto limit = std::chrono::steady_clock::now() + 4s;
            while (barrier.load()) {
                if (cancel && cancel->isCancelled(cancel->context)) {
                    file.cancelled.store(true);
                    return VN_BYTE_READ_CANCELLED;
                }
                if (std::this_thread::get_id() == file.owner || std::chrono::steady_clock::now() >= limit) {
                    file.failed.store(true);
                    return VN_BYTE_READ_IO_ERROR;
                }
                std::this_thread::sleep_for(1ms);
            }
        }
        if (offset <= file.first && offset + count > file.first) ++file.heads;
        std::memcpy(destination, file.data.data() + offset, count);
        *read = count;
        return VN_BYTE_READ_OK;
    }

    VnByteSourceDescV1 Source() {
        VnByteSourceDescV1 out{};
        out.structSize = sizeof(out);
        out.byteLength = data.size();
        out.userData = this;
        out.readAt = &Read;
        out.release = [](void* ctx) { ++static_cast<PackBytes*>(ctx)->releases; };
        return out;
    }
};

void SecondRoot(Fixture& f) {
    const auto root = f.AddProperty(PlayableKindV1::Container, ObjectId(12001));
    const auto left = f.AddSound(ObjectId(12002), Fixture::Stereo(frames, otherSource, 0));
    auto selected = Fixture::Stereo(frames, otherTarget, 0);
    selected[rate] = otherSeek;
    const auto right = f.AddSound(ObjectId(12003), std::move(selected));
    f.AddOccurrence(root, left);
    f.AddOccurrence(root, right, 1);
    auto& p = f.music;
    p.nodes.push_back({root, {}, 0, {2, 2}, 1});
    p.children.push_back({0, left});
    p.children.push_back({1, right});
    auto second = p.containers.front();
    second.axes = {1, 1};
    second.rows = {2, 2};
    second.rules = {1, 1};
    p.containers.push_back(second);
    p.rules.push_back(p.rules.front());
    p.axes.push_back({0, 0, f.variableId});
    for (m::U32 i = 0; i < 2; ++i) {
        p.rows.push_back({i, i, i, i});
        p.rows.back().conditions = {2 + i, 1};
        p.matchCells.push_back({DiscreteCellKindV1::Exact, static_cast<std::int32_t>(i)});
    }
    f.steps = {f.Play(p.nodes.front().self), f.Play(root)};
}

struct ColdSwitch {
    Host host;
    PackBytes init{host.pack.init}, content{host.pack.content};

    void Start(bool sibling) {
        auto& f = host.pack;
        auto target = Fixture::Stereo(frames, 0, body);
        target[frames] = head;
        target[frames + rate] = seekMarker;
        f.MakeTwoSounds(Fixture::Stereo(frames, source, 0), std::move(target));
        f.additionalMedia.front().stream = true;
        f.music.containers.front().rules = {0, 1};
        f.music.rules.push_back({.stableRuleOrdinal = 1, .exitAt = m::ExitAt::Immediate});
        if (sibling) SecondRoot(f);
        ASSERT_TRUE(f.Build());
        ASSERT_NO_FATAL_FAILURE(content.Locate(f.additionalMedia.front().planar));
        VnByteSourceDescV1 providers[]{init.Source(), content.Source()};
        VnCanonicalPackSetMemberV2 members[2]{};
        VnCanonicalPackSetMemberResultV1 outputs[2]{};
        for (unsigned i = 0; i < 2; ++i) {
            auto& member = members[i];
            member.structSize = sizeof(member);
            member.operation = VN_PACK_MEMBER_CONTENT;
            auto& pack = member.source;
            pack.structSize = sizeof(pack);
            pack.packStableId = i ? f.contentId : f.initId;
            pack.packKind = i ? VN_CANONICAL_PACK_SET_MEMBER_CONTENT : VN_CANONICAL_PACK_SET_MEMBER_INIT;
            pack.flags = VN_CANONICAL_PACK_SET_MEMBER_BYTE_SOURCE;
            pack.providerUserData = &providers[i];
            outputs[i].structSize = sizeof(outputs[i]);
        }
        VnCanonicalPackSetActivationDescV2 desc{};
        desc.structSize = sizeof(desc);
        desc.setRevision = 1;
        desc.memberCount = desc.outputMemberCapacity = 2;
        desc.memberStructSize = sizeof(members[0]);
        desc.members = members;
        desc.outputMemberStructSize = sizeof(outputs[0]);
        desc.outputMembers = outputs;
        VnCanonicalPackSetActivationReportV1 report{};
        report.structSize = sizeof(report);
        ASSERT_EQ(VN_OK, Vn_ActivateCanonicalPackSetV2(&desc, &report));
        VnPostActionDesc post{};
        post.structSize = sizeof(post);
        post.actionId = f.actionId;
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &host.firing));
        host.pcm.reserve(rate * 2);
        host.right.reserve(rate * 2);
        ASSERT_NO_FATAL_FAILURE(host.Render(20));
        ASSERT_LT(host.Onset(), host.pcm.size());
        ASSERT_NEAR(source + (sibling ? otherSource : 0), host.pcm.back(), epsilon);
        content.heads.store(0);
        content.hold.store(true);
        ASSERT_EQ(VN_OK, Vn_SetValue(f.variableId, 1.f));
        for (unsigned i = 0; i < 160 && !content.entered.load(); ++i) {
            ASSERT_NO_FATAL_FAILURE(host.Render(1));
            std::this_thread::sleep_for(1ms);
        }
        ASSERT_TRUE(content.entered.load());
        ASSERT_NO_FATAL_FAILURE(host.Render(48));
        ASSERT_FALSE(content.failed.load());
        EXPECT_NEAR(source + (sibling ? otherTarget : 0), host.pcm.back(), epsilon);
        EXPECT_TRUE(std::all_of(host.right.begin(), host.right.end(), [](float v) { return v == 0; }));
    }

    void Finish(bool sibling) {
        const auto released = host.pcm.size();
        content.hold.store(false);
        for (unsigned i = 0; i < 192 && host.right.back() == 0; ++i) {
            ASSERT_NO_FATAL_FAILURE(host.Render(1));
            std::this_thread::sleep_for(1ms);
        }
        const auto first = std::find_if(host.right.begin(), host.right.end(), [](float v) { return v != 0; });
        EXPECT_EQ(1u, content.heads.load()) << "Reopened a covered stream during postponement";
        ASSERT_NE(host.right.end(), first);
        const auto onset = static_cast<std::size_t>(first - host.right.begin());
        ASSERT_GE(onset, released);
        ASSERT_NO_FATAL_FAILURE(host.Render(2));
        ASSERT_NEAR(head, host.right[onset], epsilon);
        EXPECT_NEAR(body, host.right[onset + 1], epsilon);
        EXPECT_NEAR(source + (sibling ? otherTarget : 0), host.pcm[onset - 1], epsilon);
        EXPECT_NEAR(sibling ? otherTarget : 0, host.pcm[onset], epsilon);
        for (auto i = host.Onset(); i < onset; ++i) {
            const float extra = host.pcm[i] - source;
            ASSERT_TRUE(std::abs(extra - (sibling ? otherSource : 0)) < epsilon ||
                        std::abs(extra - (sibling ? otherTarget : 0)) < epsilon) << i;
        }
        host.Stop();
    }
};

void RunCold(bool sibling, bool retract) {
    ColdSwitch test;
    {
        auto config = HostConfig();
        config.prebufferMs = 1;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NE(nullptr, harken::detail::ActiveEngine());
        ASSERT_NO_FATAL_FAILURE(test.Start(sibling));
        auto& host = test.host;
        if (retract) {
            ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 0.f));
            for (unsigned i = 0; i < 160 && !test.content.cancelled.load(); ++i) {
                ASSERT_NO_FATAL_FAILURE(host.Render(1));
                std::this_thread::sleep_for(1ms);
            }
            EXPECT_TRUE(test.content.cancelled.load());
            test.content.hold.store(false);
            ASSERT_NO_FATAL_FAILURE(host.Render(48));
            EXPECT_TRUE(std::all_of(host.right.begin(), host.right.end(), [](float v) { return v == 0; }));
            EXPECT_NEAR(source, host.pcm.back(), epsilon);
            ASSERT_EQ(VN_OK, Vn_SetValue(host.pack.variableId, 1.f));
        }
        ASSERT_NO_FATAL_FAILURE(test.Finish(sibling));
    }
    EXPECT_FALSE(test.content.failed.load());
    EXPECT_EQ(1u, test.init.releases.load());
    EXPECT_EQ(1u, test.content.releases.load());
}

VnResult Control(Host& host, VnMusicActionCommand command, VnMusicActionStatusV1& status,
                 std::uint64_t position = 0) {
    VnMusicActionControlV1 control{};
    control.structSize = sizeof(control);
    control.firing = host.firing;
    control.command = command;
    control.positionFrame = position;
    status = {};
    status.structSize = sizeof(status);
    return Vn_ControlMusicAction(&control, &status);
}

TEST(MusicStreamHost, AReadyTargetCannotStartWhileThePendingSwitchIsFrozen) {
    ColdSwitch test;
    auto config = HostConfig();
    config.prebufferMs = 1;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(test.Start(false));
    auto& host = test.host;
    VnMusicActionStatusV1 status;
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
    const auto pause = status.effectiveMixFrame;
    ASSERT_GE(pause, host.pcm.size());
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    ASSERT_LT(pause, host.pcm.size());
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
    ASSERT_EQ(VN_MUSIC_ACTION_PAUSED, status.state);
    const auto position = status.positionFrame;
    test.content.hold.store(false);
    for (unsigned i = 0; i < 160 && !test.content.heads.load(); ++i)
        std::this_thread::sleep_for(1ms);
    ASSERT_EQ(1u, test.content.heads.load());
    ASSERT_NO_FATAL_FAILURE(host.Render(96));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
    EXPECT_EQ(position, status.positionFrame);
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
    const auto resume = status.effectiveMixFrame;
    ASSERT_GE(resume, host.pcm.size());
    ASSERT_NO_FATAL_FAILURE(host.Render(48));
    ASSERT_LT(resume, host.pcm.size());
    ASSERT_NEAR(source, host.pcm[pause - 1], epsilon);
    EXPECT_TRUE(std::all_of(host.pcm.begin() + pause, host.pcm.begin() + resume, [](float x) { return x == 0; }));
    const auto first = std::find_if(host.right.begin(), host.right.end(), [](float x) { return x != 0; });
    ASSERT_NE(host.right.end(), first);
    ASSERT_GE(static_cast<unsigned>(first - host.right.begin()), resume);
    EXPECT_NEAR(head, *first, epsilon);
    EXPECT_EQ(1u, test.content.heads.load());
    host.Stop();
}

TEST(MusicStreamHost, SeekingWhileTheSwitchWaitsInvalidatesTheOldStartAndRejectsConcurrentControls) {
    ColdSwitch test;
    auto config = HostConfig();
    config.prebufferMs = 1;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(test.Start(false));
    auto& host = test.host;
    VnMusicActionStatusV1 status;
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
    const auto generation = status.transportGeneration;
    test.content.holdSeek.store(true);
    // Complete the old I/O while its result is still private. Submit the
    // new control before allowing another service window to adopt the old one.
    test.content.hold.store(false);
    for (unsigned i = 0; i < 160 && !test.content.heads.load(); ++i)
        std::this_thread::sleep_for(1ms);
    ASSERT_EQ(1u, test.content.heads.load());
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_SEEK, status, rate));
    ASSERT_EQ(VN_MUSIC_ACTION_SEEKING, status.state);
    EXPECT_EQ(VN_IN_USE, Control(host, VN_MUSIC_ACTION_PAUSE, status));
    EXPECT_EQ(VN_IN_USE, Control(host, VN_MUSIC_ACTION_SEEK, status, 2 * rate));
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    EXPECT_NEAR(source, host.pcm.back(), epsilon);
    for (unsigned i = 0; i < 160 && !test.content.enteredSeek.load(); ++i) {
        ASSERT_NO_FATAL_FAILURE(host.Render(1));
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_TRUE(test.content.enteredSeek.load());
    ASSERT_NO_FATAL_FAILURE(host.Render(32));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
    EXPECT_EQ(VN_MUSIC_ACTION_SEEKING, status.state);
    EXPECT_NEAR(source, host.pcm.back(), epsilon);
    const auto release = host.pcm.size();
    test.content.holdSeek.store(false);
    for (unsigned i = 0; i < 192; ++i) {
        ASSERT_NO_FATAL_FAILURE(host.Render(1));
        ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
        if (status.state != VN_MUSIC_ACTION_SEEKING) break;
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_EQ(VN_OK, status.result);
    ASSERT_EQ(VN_MUSIC_ACTION_PLAYING, status.state);
    ASSERT_GT(status.transportGeneration, generation);
    const auto at = status.effectiveMixFrame;
    ASSERT_GE(at, release);
    ASSERT_LT(at, host.pcm.size());
    ASSERT_NO_FATAL_FAILURE(host.Render(8));
    EXPECT_TRUE(std::all_of(host.right.begin(), host.right.begin() + at, [](float value) { return value == 0; }));
    EXPECT_NEAR(source, host.pcm[at - 1], epsilon);
    EXPECT_NEAR(0.f, host.pcm[at], epsilon);
    EXPECT_NEAR(seekMarker, host.right[at], epsilon);
    EXPECT_NEAR(body, host.right[at + 1], epsilon);
    EXPECT_EQ(host.right.end(), std::find(host.right.begin(), host.right.end(), head));
    host.Stop();
}

TEST(MusicStreamHost, SeekingWhileFrozenRestartsBothRootsAtOneResumeSample) {
    ColdSwitch test;
    auto config = HostConfig();
    config.prebufferMs = 1;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_NE(nullptr, harken::detail::ActiveEngine());
    ASSERT_NO_FATAL_FAILURE(test.Start(true));
    auto& host = test.host;
    VnMusicActionStatusV1 status;
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_PAUSE, status));
    const auto pause = status.effectiveMixFrame;
    ASSERT_EQ(2u, status.rootCount);
    const auto generation = status.transportGeneration;
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    ASSERT_LT(pause, host.pcm.size());
    test.content.holdSeek.store(true);
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_SEEK, status, rate));
    ASSERT_EQ(VN_MUSIC_ACTION_SEEKING, status.state);
    EXPECT_EQ(VN_IN_USE, Control(host, VN_MUSIC_ACTION_RESUME, status));
    EXPECT_EQ(VN_IN_USE, Control(host, VN_MUSIC_ACTION_SEEK, status, rate / 2));
    ASSERT_NO_FATAL_FAILURE(host.Render(32));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
    ASSERT_EQ(VN_MUSIC_ACTION_SEEKING, status.state);
    test.content.hold.store(false);
    test.content.holdSeek.store(false);
    for (unsigned i = 0; i < 192; ++i) {
        ASSERT_NO_FATAL_FAILURE(host.Render(1));
        ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_QUERY, status));
        if (status.state != VN_MUSIC_ACTION_SEEKING) break;
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_EQ(VN_OK, status.result);
    ASSERT_EQ(VN_MUSIC_ACTION_PAUSED, status.state);
    EXPECT_EQ(2u, status.rootCount);
    EXPECT_EQ(rate, status.positionFrame);
    EXPECT_GT(status.transportGeneration, generation);
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    ASSERT_EQ(VN_OK, Control(host, VN_MUSIC_ACTION_RESUME, status));
    const auto resume = status.effectiveMixFrame;
    ASSERT_GE(resume, host.pcm.size());
    ASSERT_NO_FATAL_FAILURE(host.Render(24));
    ASSERT_LT(resume + 1, host.pcm.size());
    EXPECT_TRUE(std::all_of(host.pcm.begin() + pause, host.pcm.begin() + resume, [](float x) { return x == 0; }));
    EXPECT_TRUE(std::all_of(host.right.begin(), host.right.begin() + resume, [](float x) { return x == 0; }));
    EXPECT_NEAR(otherSeek, host.pcm[resume], epsilon);
    EXPECT_NEAR(seekMarker, host.right[resume], epsilon);
    EXPECT_NEAR(otherTarget, host.pcm[resume + 1], epsilon);
    EXPECT_NEAR(body, host.right[resume + 1], epsilon);
    host.Stop();
}

TEST(MusicStreamHost, LateTargetKeepsSourceAndTransfersTheExactFirstSample) {
    RunCold(false, false);
}

TEST(MusicStreamHost, ReversingWhileThePayloadIsBlockedCancelsAndCanRetry) {
    RunCold(false, true);
}

TEST(MusicStreamHost, ResidentRootSwitchesWhileItsSiblingIsStillBuffering) {
    RunCold(true, false);
}
} // namespace
