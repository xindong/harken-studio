#include "harken/media/VoiceLimitImage.h"

#include "harken/media/PackFormat.h"

#include <algorithm>

namespace harken {

VnResult DecodeVoiceLimits(std::span<const std::uint8_t> bytes, VoiceLimitSource source,
    detail::PackDecodeCharge& staging, std::shared_ptr<const VoiceLimitImage>& out) {
    if (bytes.size() < sizeof(HkPackVoiceLimitHeader)) return VN_BAD_PACK;
    const auto* p = bytes.data();
    const auto platform = ObjectIdFromBytes(std::span<const std::uint8_t, 16>(p, 16));
    const auto global = LoadLE32(p + 16);
    const auto nodes = LoadLE32(p + 20);
    const auto sounds = LoadLE32(p + 24);
    const auto links = LoadLE32(p + 28);
    const auto expected = sizeof(HkPackVoiceLimitHeader) +
        std::uint64_t{nodes} * sizeof(HkPackVoiceLimitNode) +
        std::uint64_t{sounds} * sizeof(HkPackVoiceLimitSound) +
        std::uint64_t{links} * sizeof(HkPackVoiceLimitLink);
    if (bytes.size() != expected || IsNull(platform) ||
        (source == VoiceLimitSource::Init && (nodes || sounds || links)) ||
        (source == VoiceLimitSource::Content && global != HK_PACK_VOICE_LIMIT_DEFAULT) ||
        (global != HK_PACK_VOICE_LIMIT_DEFAULT && global > HK_PACK_VOICE_LIMIT_MAX_GLOBAL) ||
        nodes > links) return VN_BAD_PACK;

    staging.Add(sizeof(VoiceLimitImage));
    auto image = std::make_shared<VoiceLimitImage>();
    image->platform = platform;
    if (global != HK_PACK_VOICE_LIMIT_DEFAULT) image->global = global;
    detail::DecodeResize(image->nodes, nodes, staging);
    detail::DecodeResize(image->sounds, sounds, staging);
    detail::DecodeResize(image->links, links, staging);
    detail::PackDecodeCharge scratch(staging.Budget());
    std::vector<std::uint32_t> seen;
    detail::DecodeResize(seen, nodes, scratch);

    p += sizeof(HkPackVoiceLimitHeader);
    VnObjectId previous{};
    for (auto& node : image->nodes) {
        node = {ObjectIdFromBytes(std::span<const std::uint8_t, 16>(p, 16)),
                LoadLE32(p + 16), LoadLE16(p + 20), LoadLE16(p + 22)};
        if (node.id <= previous || node.maximum == 0 ||
            node.maximum > HK_PACK_VOICE_LIMIT_MAX_INSTANCES ||
            node.scope > HK_PACK_VOICE_LIMIT_PER_EMITTER ||
            node.behavior > HK_PACK_VOICE_LIMIT_STOP_OLDEST) return VN_BAD_PACK;
        previous = node.id;
        p += sizeof(HkPackVoiceLimitNode);
    }
    previous = {};
    std::uint32_t first = 0;
    for (auto& sound : image->sounds) {
        sound = {ObjectIdFromBytes(std::span<const std::uint8_t, 16>(p, 16)),
                 LoadLE32(p + 16), LoadLE32(p + 20)};
        if (sound.id <= previous || sound.first != first ||
            sound.count > links - first || sound.count > nodes) return VN_BAD_PACK;
        first += sound.count;
        previous = sound.id;
        p += sizeof(HkPackVoiceLimitSound);
    }
    if (first != links) return VN_BAD_PACK;
    std::uint32_t ordinal = 0;
    for (const auto& sound : image->sounds) {
        ++ordinal;
        for (std::uint32_t i = 0; i < sound.count; ++i) {
            const auto node = LoadLE32(p);
            if (node >= nodes || seen[node] == ordinal) return VN_BAD_PACK;
            seen[node] = ordinal;
            image->links[sound.first + i] = node;
            p += sizeof(HkPackVoiceLimitLink);
        }
    }
    if (std::find(seen.begin(), seen.end(), 0u) != seen.end()) return VN_BAD_PACK;
    out = std::move(image);
    return VN_OK;
}

} // namespace harken
