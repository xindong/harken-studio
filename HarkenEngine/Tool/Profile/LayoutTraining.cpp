#include "Engine.h"
#include <array>
#include <chrono>
#include <thread>
#include <charconv>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
void Require(bool ok, const char* operation) {
    if (!ok) throw std::runtime_error(operation);
}

uint64_t Number(std::string_view value) {
    uint64_t result{};
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
    Require(parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size(), "invalid numeric ID");
    return result;
}

void Train(char** args) {
    VnConfig config{};
    config.structSize = sizeof(config);
    config.deviceMode = VN_DEVICE_NULL;
    config.sampleRate = 48000;
    config.blockFrames = 256;
    config.onNotification = [](const VnNotification*, void*) {};
    config.maxStreams = 16;
    config.maxVoices = 256;
    config.maxPacks = 16;
    config.maxActions = 256;
    config.maxActionFirings = 512;
    Require(Vn_Init(&config) == VN_OK, "init");
    struct Session { ~Session() { Vn_Term(); } } session;

    std::array<VnCanonicalPackSetMemberV2, 2> members{};
    std::array<VnCanonicalPackSetMemberResultV1, 2> results{};
    for (unsigned i = 0; i < members.size(); ++i) {
        auto& member = members[i];
        member.structSize = sizeof(member);
        member.operation = VN_PACK_MEMBER_CONTENT;
        member.source.structSize = sizeof(member.source);
        member.source.utf8Path = args[i * 2];
        member.source.packStableId = Number(args[i * 2 + 1]);
        member.source.packKind = i == 0 ? VN_CANONICAL_PACK_SET_MEMBER_INIT : VN_CANONICAL_PACK_SET_MEMBER_CONTENT;
        results[i].structSize = sizeof(results[i]);
    }
    VnCanonicalPackSetActivationDescV2 desc{};
    desc.structSize = sizeof(desc);
    desc.setRevision = 1;
    desc.memberCount = desc.outputMemberCapacity = static_cast<uint32_t>(members.size());
    desc.members = members.data();
    desc.memberStructSize = sizeof(members[0]);
    desc.outputMembers = results.data();
    desc.outputMemberStructSize = sizeof(results[0]);
    VnCanonicalPackSetActivationReportV1 report{};
    report.structSize = sizeof(report);
    Require(Vn_ActivateCanonicalPackSetV2(&desc, &report) == VN_OK, "activate pack");
    VnPostActionDesc post{};
    post.structSize = sizeof(post);
    post.actionId = VN_OBJECT_ID(Number(args[4]), Number(args[5]));
    VnActionFiringHandle firing{};
    Require(Vn_PostAction(&post, &firing) == VN_OK, "post action");
    auto& engine = *harken::detail::ActiveEngine();
    bool audible = false;
    auto pump = [&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        Require(Vn_Update() == VN_OK, "update");
        engine.nullBackend.Pump(1);
        Require(Vn_Update() == VN_OK, "post-render update");
    };
    for (unsigned block = 0; block < 96; ++block) {
        pump();
        for (unsigned sample = 0; sample < config.blockFrames * 2; ++sample)
            audible |= engine.nullBackend.LastBlock()[sample] != 0.0f;
    }
    Require(audible, "training action produced no audio");
    Require(Vn_StopActionFiring(firing, 0) == VN_OK, "stop");
    VnActionFiringInfo info{};
    info.structSize = sizeof(info);
    for (unsigned block = 0; block < 96; ++block) {
        pump();
        Require(Vn_QueryActionFiring(firing, &info) == VN_OK, "query action");
        if (info.state == VN_ACTION_FIRING_TERMINAL_RETAINED) break;
    }
    if (info.state != VN_ACTION_FIRING_TERMINAL_RETAINED)
        std::fprintf(stderr, "stop state=%u live=%u reason=%u\n", info.state, info.livePlayableCount, info.terminalReason);
    Require(info.state == VN_ACTION_FIRING_TERMINAL_RETAINED, "action did not stop");
    Require(Vn_ReleaseActionFiring(firing) == VN_OK, "release");
    VnCanonicalPackSetUnloadDescV1 unload{};
    unload.structSize = sizeof(unload);
    unload.expectedInitHandle = report.initHandle;
    unload.baseSetRevision = 1;
    unload.unloadRevision = 2;
    Require(Vn_UnloadCanonicalPackSetV1(&unload) == VN_OK, "unload pack");
}
}

int main(int argc, char** argv) {
    if (argc != 7) return 2;
    try {
        Train(argv + 1);
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Layout training failed: %s\n", e.what());
        return 1;
    }
}
