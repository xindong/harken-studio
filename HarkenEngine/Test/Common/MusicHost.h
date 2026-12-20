#pragma once

#include "Common/MusicPackFixture.h"
#include "Engine.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <thread>

namespace harkentest::musichost {
using namespace harkentest::musicpack;
constexpr unsigned rate = 48000, block = 256;

inline void BindVoice(Fixture& pack, VnObjectId id, unsigned target, float initial, float final,
                      unsigned ordinal, unsigned transitionMs = 0, VnVariableId variable = {}) {
    if (variable == VnVariableId{}) variable = pack.variableId;
    pack.configureContent = [=, previous = pack.configureContent](auto& builder) {
        if (previous) previous(builder);
        VnBindingDesc desc{};
        desc.structSize = sizeof(desc);
        desc.variableId = variable;
        desc.targetScopeKind = VN_TARGET_SCOPE_VOICE;
        desc.targetId = target;
        desc.transitionMs = transitionMs;
        desc.curve.structSize = sizeof(desc.curve);
        desc.curve.pointCount = 2;
        desc.curve.points[0] = {0, initial};
        desc.curve.points[1] = {1, final};
        desc.curve.handles[0] = harkentest::EndpointHandles(desc.curve.points[0], desc.curve.points[1]);
        PackBindingAttachmentEntry attachment{};
        attachment.bindingId = ObjectId(9200 + ordinal);
        attachment.objectId = id;
        attachment.scopeKind = desc.targetScopeKind;
        std::vector<std::uint8_t> definition(kPackBytes<HkPackBindingDefinition>);
        WritePackBindingDefinition(attachment.bindingId, desc, definition.data());
        builder.AddEntry(HK_PACK_ENTRY_KIND_BINDING_DEFINITION, attachment.bindingId, std::move(definition));
        std::vector<std::uint8_t> bytes(kPackBytes<HkPackBindingAttachment>);
        SerializePackRow<HkPackBindingAttachment>(attachment, bytes.data());
        const auto index = builder.AddEntry(HK_PACK_ENTRY_KIND_BINDING_ATTACHMENT, VnObjectId{}, std::move(bytes));
        builder.SetRelationOrdinal(index, ordinal);
    };
}

inline VnConfig HostConfig() {
    auto config = harkentest::MakeNullConfigLayout(0, block, rate, VN_CHANNEL_LAYOUT_STEREO, VN_CHANNEL_LAYOUT_STEREO);
    config.maxTriggerDepth = 2;
    config.deviceMode = VN_DEVICE_HOST;
    return config;
}

struct Host {
    Fixture pack;
    VnActionFiringHandle firing{};
    std::vector<float> pcm, right;
    std::array<float, block * 2> output{};

    void ActivateAndPlay(const char* path = nullptr) {
        ASSERT_TRUE(pack.Build());
        if (path) {
            std::filesystem::create_directories(std::filesystem::path(path).parent_path());
            std::ofstream out(path, std::ios::binary);
            ASSERT_TRUE(out.write(reinterpret_cast<const char*>(pack.content.data()), pack.content.size()));
        }
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(pack, report, path));
        VnPostActionDesc post{};
        post.structSize = sizeof(post);
        post.actionId = pack.actionId;
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
        ASSERT_NE(0, firing);
    }

    void Render(unsigned blocks, bool realtime = false) {
        pcm.reserve(pcm.size() + block * blocks);
        right.reserve(right.size() + block * blocks);
        const auto start = std::chrono::steady_clock::now();
        for (unsigned i = 0; i < blocks; ++i) {
            ASSERT_EQ(VN_OK, Vn_RenderHostOutput(output.data(), block, 2)) << "frame " << pcm.size();
            ASSERT_EQ(VN_OK, Vn_Update()) << "frame " << pcm.size();
            for (unsigned j = 0; j < block; ++j) {
                pcm.push_back(output[j * 2]);
                right.push_back(output[j * 2 + 1]);
            }
            if (realtime) std::this_thread::sleep_until(start + std::chrono::microseconds(
                static_cast<std::uint64_t>(i + 1) * block * 1000000 / rate));
        }
    }
    void RenderTo(std::uint64_t absoluteFrame) {
        if (absoluteFrame > pcm.size())
            Render(static_cast<unsigned>((absoluteFrame - pcm.size() + block - 1) / block));
    }
    void Stop() {
        ASSERT_EQ(VN_OK, Vn_StopActionFiring(firing, 0));
        ASSERT_NO_FATAL_FAILURE(Render(24));
        CheckEnd(VN_ACTION_OUTCOME_CANCELLED);
    }
    void CheckEnd(VnActionFiringOutcome expected) {
        VnActionFiringInfo info{};
        info.structSize = sizeof(info);
        ASSERT_EQ(VN_OK, Vn_QueryActionFiring(firing, &info));
        EXPECT_EQ(expected, info.outcome) << "reason " << info.terminalReason << " live " << info.livePlayableCount;
        EXPECT_EQ(0u, info.livePlayableCount);
        EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
    }

    std::size_t Onset(std::size_t offset = 0) const {
        return std::find_if(pcm.begin() + std::min(offset, pcm.size()), pcm.end(),
            [](float sample) { return std::abs(sample) > 0.00001f; }) - pcm.begin();
    }
    std::size_t Audible() const {
        return std::count_if(pcm.begin(), pcm.end(), [](float sample) { return std::abs(sample) > 0.00001f; });
    }
};
} // namespace harkentest::musichost
