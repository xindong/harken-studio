// Internal layout id of the CurrentWorld playback-program body. Shared by
// CanonicalDefinitionPartition and the DirectWorld preview envelope
// (VNCWORLD). Not a product schema; do not register in catalog.json.
#ifndef HARKEN_MEDIA_CURRENT_WORLD_BODY_VINTAGE_H
#define HARKEN_MEDIA_CURRENT_WORLD_BODY_VINTAGE_H

#include <cstdint>

#include <harken_pack/PackFile.h>

namespace harken {

inline constexpr std::uint32_t kCurrentWorldBodyVintageV5 = 5;
inline constexpr std::uint32_t kCurrentWorldBodyVintageV6 = 6;
inline constexpr std::uint32_t kCurrentWorldBodyVintageV7 = 7;
inline constexpr std::uint32_t kCurrentWorldBodyVintageV8 = 8;
inline constexpr std::uint32_t kCurrentWorldBodyVintageV9 = 9;
inline constexpr std::uint32_t kCurrentWorldBodyVintageV10 = 10;
inline constexpr std::uint32_t kCurrentWorldBodyVintageV11 = 11;
inline constexpr std::uint32_t kCurrentWorldBodyVintageV12 = 12;
inline constexpr std::uint32_t kCurrentWorldBodyVintageV13 = 13;
inline constexpr std::uint32_t kCurrentWorldBodyVintageV14 = 14;
inline constexpr std::uint32_t kCurrentWorldBodyVintageV15 = 15;
inline constexpr std::uint32_t kCurrentWorldBodyVintageV16 = 16;
inline constexpr std::uint32_t kCurrentWorldBodyVintageV17 = 17;
inline constexpr std::uint32_t kCurrentWorldBodyVintageV18 = 18;
inline constexpr std::uint32_t kCurrentWorldBodyVintageV19 = 19;
inline constexpr std::uint32_t kCurrentWorldBodyVintageV20 = 20;
inline constexpr std::uint32_t kCurrentWorldBodyVintageV21 = 21;
inline constexpr std::uint32_t kCurrentWorldBodyVintageV22 = 22;

inline constexpr bool UsesSharedInit(std::uint32_t vintage) noexcept {
    return vintage == kCurrentWorldBodyVintageV21 || vintage == kCurrentWorldBodyVintageV22;
}

inline constexpr bool HasSignalTables(std::uint32_t vintage) noexcept {
    return vintage == kCurrentWorldBodyVintageV20 || UsesSharedInit(vintage);
}
inline constexpr std::uint32_t kCurrentWorldShippingBodyVintage =
    HK_PACK_SHIPPING_BODY_VINTAGE;

inline constexpr bool IsReadableCurrentWorldBodyVintage(
    std::uint32_t vintage) noexcept {
    return vintage == kCurrentWorldBodyVintageV18 ||
           vintage == kCurrentWorldBodyVintageV19 ||
           vintage == kCurrentWorldBodyVintageV20;
}

// V21 belongs to Pack partitions only. The DirectWorld and replay formats do not change.
inline constexpr bool IsReadablePackBodyVintage(std::uint32_t vintage) noexcept {
    return IsReadableCurrentWorldBodyVintage(vintage) || vintage == kCurrentWorldBodyVintageV21;
}

inline constexpr bool UsesWorldFingerprintV7(std::uint32_t vintage) noexcept {
    return vintage == kCurrentWorldBodyVintageV20 || vintage == kCurrentWorldBodyVintageV21;
}

} // namespace harken

#endif // HARKEN_MEDIA_CURRENT_WORLD_BODY_VINTAGE_H
