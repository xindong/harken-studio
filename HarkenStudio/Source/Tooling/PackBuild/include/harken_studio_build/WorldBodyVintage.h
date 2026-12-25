#ifndef HARKEN_STUDIO_BUILD_CURRENT_WORLD_BODY_VINTAGE_H
#define HARKEN_STUDIO_BUILD_CURRENT_WORLD_BODY_VINTAGE_H

#include <cstdint>

#include <harken_pack/PackFile.h>

namespace harken::studio::build {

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
inline constexpr std::uint32_t kCurrentWorldBodyVintageV20 = 20;
inline constexpr std::uint32_t kCurrentWorldBodyVintageV21 = 21;
inline constexpr std::uint32_t kCurrentWorldBodyVintageV22 = 22;
inline constexpr std::uint32_t kCurrentWorldShippingBodyVintage =
    HK_PACK_SHIPPING_BODY_VINTAGE;

inline constexpr bool IsReadableCurrentWorldBodyVintage(std::uint32_t vintage) noexcept {
    return vintage == kCurrentWorldShippingBodyVintage || vintage == kCurrentWorldBodyVintageV20 ||
           vintage == kCurrentWorldBodyVintageV21 || vintage == kCurrentWorldBodyVintageV22;
}

// Init alone owns the variables, and a partition omits the tables it leaves empty.
inline constexpr bool UsesSharedInit(std::uint32_t vintage) noexcept {
    return vintage == kCurrentWorldBodyVintageV21 || vintage == kCurrentWorldBodyVintageV22;
}

} // namespace harken::studio::build

#endif // HARKEN_STUDIO_BUILD_CURRENT_WORLD_BODY_VINTAGE_H
