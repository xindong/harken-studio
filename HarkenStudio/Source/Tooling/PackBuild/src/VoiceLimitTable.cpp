#include "harken_studio_build/VoiceLimitTable.h"

#include "harken_studio_build/PackFormatV2.h"

#include <cstring>

namespace harken::studio::build {
namespace {

template <class Row>
void append(std::vector<std::uint8_t>& bytes, const Row& row)
{
    const auto* first = reinterpret_cast<const std::uint8_t*>(&row);
    bytes.insert(bytes.end(), first, first + sizeof row);
}

}

std::vector<std::uint8_t> EncodeVoiceLimits(const VoiceLimitTable& table)
{
    std::map<harken::studio::types::ObjectId, VoiceLimitRule> rules;
    std::uint32_t linkCount = 0;
    for (const auto& [sound, chain] : table.sounds) {
        for (const auto& rule : chain) rules.emplace(rule.owner, rule);
        linkCount += static_cast<std::uint32_t>(chain.size());
    }

    std::vector<std::uint8_t> bytes;
    append(bytes, HkPackVoiceLimitHeader{ToPackId(table.platformId), table.globalLimit,
        static_cast<std::uint32_t>(rules.size()),
        static_cast<std::uint32_t>(table.sounds.size()), linkCount});

    std::map<harken::studio::types::ObjectId, std::uint32_t> indices;
    for (const auto& [owner, rule] : rules) {
        indices.emplace(owner, static_cast<std::uint32_t>(indices.size()));
        append(bytes, HkPackVoiceLimitNode{ToPackId(owner), rule.maxInstances,
            rule.scope, rule.behavior});
    }
    std::uint32_t firstLink = 0;
    for (const auto& [sound, chain] : table.sounds) {
        const auto count = static_cast<std::uint32_t>(chain.size());
        append(bytes, HkPackVoiceLimitSound{ToPackId(sound), firstLink, count});
        firstLink += count;
    }
    for (const auto& [sound, chain] : table.sounds)
        for (const auto& rule : chain)
            append(bytes, HkPackVoiceLimitLink{indices.at(rule.owner)});
    return bytes;
}

bool VoiceLimitsWellFormed(std::span<const std::uint8_t> bytes, std::uint32_t packKind) noexcept
{
    HkPackVoiceLimitHeader header;
    if (bytes.size() < sizeof header) return false;
    std::memcpy(&header, bytes.data(), sizeof header);
    const auto expected = sizeof header
        + std::uint64_t{header.nodeCount} * sizeof(HkPackVoiceLimitNode)
        + std::uint64_t{header.soundCount} * sizeof(HkPackVoiceLimitSound)
        + std::uint64_t{header.linkCount} * sizeof(HkPackVoiceLimitLink);
    if (bytes.size() != expected || IsNull(FromPackId(header.platformId))) return false;
    return packKind == HK_PACK_KIND_INIT
        ? header.nodeCount == 0 && header.soundCount == 0 && header.linkCount == 0
        : header.globalLimit == HK_PACK_VOICE_LIMIT_DEFAULT;
}

}
