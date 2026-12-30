#ifndef HARKEN_STUDIO_BUILD_VOICE_LIMIT_TABLE_H
#define HARKEN_STUDIO_BUILD_VOICE_LIMIT_TABLE_H

#include <harken_pack/HarkenPack.h>
#include <harken_studio/ObjectId.h>

#include <cstdint>
#include <map>
#include <span>
#include <vector>

namespace harken::studio::build {

struct VoiceLimitRule {
    harken::studio::types::ObjectId owner{};
    std::uint32_t maxInstances = 0;
    std::uint16_t scope = HK_PACK_VOICE_LIMIT_GLOBAL;
    std::uint16_t behavior = HK_PACK_VOICE_LIMIT_REJECT_NEW;

    bool operator==(const VoiceLimitRule&) const = default;
};

// Limits resolved for one platform. Every Sound in the target has an entry,
// innermost rule first; a Sound without its own limits has an empty chain.
struct VoiceLimitTable {
    harken::studio::types::ObjectId platformId{};
    std::uint32_t globalLimit = HK_PACK_VOICE_LIMIT_DEFAULT;
    std::map<harken::studio::types::ObjectId, std::vector<VoiceLimitRule>> sounds;
};

[[nodiscard]] std::vector<std::uint8_t> EncodeVoiceLimits(const VoiceLimitTable& table);
[[nodiscard]] bool VoiceLimitsWellFormed(std::span<const std::uint8_t> bytes,
                                         std::uint32_t packKind) noexcept;

}

#endif
