#pragma once

#include <harken/Harken.h>
#include <harken/core/detail/PackDecodeBudget.h>
#include <harken_pack/PackVoiceLimits.h>

#include <memory>
#include <span>
#include <vector>

namespace harken {

struct VoiceLimitNode {
    VnObjectId id{};
    std::uint32_t maximum{};
    std::uint16_t scope{};
    std::uint16_t behavior{};
    bool operator==(const VoiceLimitNode&) const = default;
};

struct VoiceLimitSound {
    VnObjectId id{};
    std::uint32_t first{};
    std::uint32_t count{};
};

struct VoiceLimitImage {
    VnObjectId platform{};
    std::uint32_t global = HK_PACK_VOICE_LIMIT_DEFAULT_GLOBAL;
    std::vector<VoiceLimitNode> nodes;
    std::vector<VoiceLimitSound> sounds;
    std::vector<std::uint32_t> links;

    std::uint64_t Bytes() const noexcept {
        return sizeof(*this) + nodes.size() * sizeof(VoiceLimitNode) +
            sounds.size() * sizeof(VoiceLimitSound) + links.size() * sizeof(std::uint32_t);
    }
};

enum class VoiceLimitSource { Init, Content, Preview };

VnResult DecodeVoiceLimits(std::span<const std::uint8_t> bytes, VoiceLimitSource source,
    detail::PackDecodeCharge& staging, std::shared_ptr<const VoiceLimitImage>& out);

} // namespace harken
