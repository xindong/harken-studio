#ifndef HARKEN_MEDIA_EXTERNAL_MEDIA_FILE_H
#define HARKEN_MEDIA_EXTERNAL_MEDIA_FILE_H

#include "harken/media/PackFormat.h"
#include "harken/media/StreamByteSource.h"
#include <harken/Harken.h>

namespace harken {

inline constexpr char kExternalMediaMagic[] = "HKVCM001";
inline constexpr std::size_t kExternalMediaHeaderBytes = 96;

bool IsExternalMediaFile(const std::uint8_t* bytes, std::size_t size) noexcept;
VnResult ReadExternalMediaHeader(const StreamByteSource& source, VnSoundId expectedId,
    PackTocEntry& out, StreamReadCancellation cancellation = {});

} // namespace harken
#endif
