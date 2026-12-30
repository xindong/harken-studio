#pragma once

#include "Common/PackSoundContent.h"
#include "Common/TestUtil.h"
#include "Common/TestPackWriter.h"
#include "Common/TestTempPath.h"
#include "harken/media/VoiceLimitImage.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace harkentest::limits {

using Bytes = std::vector<std::uint8_t>;
using Node = harken::VoiceLimitNode;
using Chain = std::vector<Node>;
constexpr VnObjectId project{0x0102030405060708, 0x090a0b0c0d0e0f10};
constexpr auto platform = ObjectId(91001);
constexpr auto group = ObjectId(91002);
constexpr auto outer = ObjectId(91003);
constexpr auto Sound(unsigned n = 0) { return ObjectId(8300 + n); }
constexpr auto Action(unsigned n = 0) { return ObjectId(packfoundation::kActionBase + n); }

struct Leaf {
    VnSoundId sound;
    Chain chain;
};

inline Bytes Image(std::uint32_t global, std::vector<Leaf> leaves = {}, VnObjectId target = platform) {
    using namespace harken;
    std::vector<Node> nodes;
    std::uint32_t links = 0;
    for (const auto& leaf : leaves) {
        for (const auto& node : leaf.chain) {
            ++links;
            if (std::none_of(nodes.begin(), nodes.end(), [&](auto n) { return n.id == node.id; }))
                nodes.push_back(node);
        }
    }
    std::sort(nodes.begin(), nodes.end(), [](auto x, auto y) { return x.id < y.id; });
    std::sort(leaves.begin(), leaves.end(), [](const auto& x, const auto& y) { return x.sound < y.sound; });
    Bytes bytes(sizeof(HkPackVoiceLimitHeader) + sizeof(HkPackVoiceLimitNode) * nodes.size() +
        sizeof(HkPackVoiceLimitSound) * leaves.size() + links * sizeof(HkPackVoiceLimitLink));
    auto* p = bytes.data();
    StoreObjectId(p, target);
    StoreLE32(p + 16, global);
    StoreLE32(p + 20, static_cast<std::uint32_t>(nodes.size()));
    StoreLE32(p + 24, static_cast<std::uint32_t>(leaves.size()));
    StoreLE32(p + 28, links);
    p += sizeof(HkPackVoiceLimitHeader);
    for (const auto& node : nodes) {
        StoreObjectId(p, node.id);
        StoreLE32(p + 16, node.maximum);
        StoreLE16(p + 20, node.scope);
        StoreLE16(p + 22, node.behavior);
        p += sizeof(HkPackVoiceLimitNode);
    }
    std::uint32_t first = 0;
    for (const auto& leaf : leaves) {
        StoreObjectId(p, leaf.sound);
        StoreLE32(p + 16, first);
        StoreLE32(p + 20, static_cast<std::uint32_t>(leaf.chain.size()));
        first += static_cast<std::uint32_t>(leaf.chain.size());
        p += sizeof(HkPackVoiceLimitSound);
    }
    for (const auto& leaf : leaves) {
        for (const auto& node : leaf.chain) {
            const auto it = std::find_if(nodes.begin(), nodes.end(), [&](auto n) { return n.id == node.id; });
            StoreLE32(p, static_cast<std::uint32_t>(it - nodes.begin()));
            p += sizeof(HkPackVoiceLimitLink);
        }
    }
    EXPECT_EQ(bytes.data() + bytes.size(), p);
    return bytes;
}

inline std::uint64_t PackId(const std::string& suffix) {
    const auto path = "01234567-89ab-cdef-0123-456789abcdef/" + suffix;
    return harken::Fnv1a64(path.data(), path.size());
}

inline Bytes Init(Bytes limits) {
    using namespace packfoundation;
    const auto id = PackId("Init");
    const auto bus = DefaultRuntimeBusFixture();
    ImageBuilder image(HK_PACK_KIND_INIT);
    std::uint64_t size = 0;
    auto partition = PartitionPayload(id, 1, 0, 0, &size, 64, project, bus.triple);
    image.AddEntry(HK_PACK_ENTRY_KIND_PACK_REQUIREMENT_BLOCK, id,
        RequirementPayload(id, 1, 1, 0, size, bus.triple));
    image.AddEntry(HK_PACK_ENTRY_KIND_CANONICAL_DEFINITION_PARTITION, id, std::move(partition));
    AppendRuntimeBusFixture(&image, bus);
    if (!limits.empty()) image.AddEntry(HK_PACK_ENTRY_KIND_VOICE_LIMITS, VnObjectId{},
        std::move(limits), HK_PACK_VOICE_LIMITS_VINTAGE);
    return image.Build();
}

struct Clip {
    unsigned index{};
    Chain chain;
    float sample = 0.0625f;
    bool streamed = false;
    std::uint32_t frames = 48000;
    std::uint64_t delayNs = 0;
    std::uint32_t loops = 1;
    std::uint64_t revision = 1;
    unsigned sharedSound = UINT32_MAX;

    std::uint64_t Id() const { return PackId("action_" + harken::ObjectIdString(Action(index))); }

    Bytes Build(const Bytes* overrideLimits = nullptr) const {
        const std::vector<float> samples(frames * 2, sample);
        const auto* src = reinterpret_cast<const std::uint8_t*>(samples.data());
        Bytes media;
        EXPECT_EQ(VN_OK, harken::BuildRuntimeMedia(
            {48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, frames}, {src, samples.size() * sizeof(float)}, media));
        const auto source = sharedSound == UINT32_MAX ? index : sharedSound;
        packsound::RuntimeMediaReferenceFixture ref{ObjectId(18000 + source), false, streamed, media};
        ref.delayNs = delayNs;
        ref.loopCount = loops;
        return packsound::BuildSoundContent(project, Action(index), Sound(source), PackId("Init"), Id(),
            revision, streamed, samples, 0, false, 0, nullptr, 0, 0, &ref, source,
            overrideLimits ? *overrideLimits : Image(HK_PACK_VOICE_LIMIT_DEFAULT, {{Sound(source), chain}}));
    }
};

struct File {
    std::uint64_t id;
    Bytes bytes;
};

using Handles = std::map<std::uint64_t, VnPackHandle>;

inline VnResult ActivateFiles(std::vector<File> files, std::uint64_t revision = 1, Handles* handles = nullptr) {
    // The public transaction ABI requires stable id order, independent of
    // which owners were loaded first in previous revisions.
    std::sort(files.begin() + 1, files.end(), [](const auto& x, const auto& y) { return x.id < y.id; });
    // Independent scenarios reuse stable pack IDs and revision numbers.
    const auto directory = TestTempDirectory(std::filesystem::path(HARKEN_TEMP_DIR) / "voice-limits");
    std::vector<std::string> paths(files.size());
    std::vector<VnCanonicalPackSetMemberV2> members(files.size());
    std::vector<VnCanonicalPackSetMemberResultV1> results(files.size());
    for (std::size_t i = 0; i < members.size(); ++i) {
        paths[i] = (directory / (std::to_string(files[i].id) + "-" + std::to_string(revision) + ".pack")).string();
        if (!files[i].bytes.empty()) EXPECT_TRUE(testpack::WriteBytes(paths[i], files[i].bytes));
        auto& row = members[i];
        row.structSize = sizeof(row);
        row.operation = files[i].bytes.empty() ? VN_PACK_MEMBER_KEEP : VN_PACK_MEMBER_CONTENT;
        if (handles && handles->contains(files[i].id)) row.source.expectedHandle = handles->at(files[i].id);
        row.source.structSize = sizeof(row.source);
        row.source.packStableId = files[i].id;
        row.source.packKind = i ? VN_CANONICAL_PACK_SET_MEMBER_CONTENT : VN_CANONICAL_PACK_SET_MEMBER_INIT;
        if (row.operation == VN_PACK_MEMBER_CONTENT) row.source.utf8Path = paths[i].c_str();
        results[i].structSize = sizeof(results[i]);
    }
    VnCanonicalPackSetActivationDescV2 desc{sizeof(desc)};
    desc.expectedCurrentInitHandle = members.front().source.expectedHandle;
    desc.baseSetRevision = revision - 1;
    desc.setRevision = revision;
    desc.memberCount = desc.outputMemberCapacity = static_cast<std::uint32_t>(members.size());
    desc.memberStructSize = sizeof(members[0]);
    desc.members = members.data();
    desc.outputMemberStructSize = sizeof(results[0]);
    desc.outputMembers = results.data();
    VnCanonicalPackSetActivationReportV1 report{sizeof(report)};
    const auto result = Vn_ActivateCanonicalPackSetV2(&desc, &report);
    if (result == VN_OK && handles) {
        handles->clear();
        for (std::size_t i = 0; i < files.size(); ++i) handles->emplace(files[i].id, results[i].handle);
    }
    return result;
}

inline VnResult Activate(std::uint32_t global, const std::vector<Clip>& clips, std::uint64_t revision = 1) {
    std::vector<File> files{{PackId("Init"), Init(Image(global))}};
    for (const auto& clip : clips) files.push_back({clip.Id(), clip.Build()});
    return ActivateFiles(std::move(files), revision);
}

} // namespace harkentest::limits
