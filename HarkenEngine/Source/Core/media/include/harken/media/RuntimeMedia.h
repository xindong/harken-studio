#ifndef HARKEN_MEDIA_RUNTIME_MEDIA_H
#define HARKEN_MEDIA_RUNTIME_MEDIA_H
#include "harken/media/StreamByteSource.h"
#include <harken/Harken.h>
#include <harken_pack/RuntimeMediaImage.h>
#include <span>
#include <vector>

namespace harken {
using RuntimeMediaInfo = runtime_media::Info;
struct RuntimeMedia {
    RuntimeMediaInfo info;
    std::uint32_t pcmChunkFrames = 0;
    std::uint64_t payloadChecksum = 0, metadataHash = 0, metadataBytes = 0;
    // All reads are relative to the payload. Reads verify the complete intersecting blocks.
    std::shared_ptr<const StreamByteSource> payload;
};
VnResult OpenRuntimeMedia(std::shared_ptr<const StreamByteSource> source,
    std::uint64_t mediaOffset, std::uint64_t mediaBytes, std::size_t metadataBudget,
    RuntimeMedia& out, StreamReadCancellation cancellation = {});
VnResult ReadRuntimeMediaPcmChunk(const RuntimeMedia& media, std::uint32_t chunk, std::span<float> staging,
    StreamReadCancellation cancellation = {});
// PCM input is whole-media little-endian planar float32. Vorbis input uses HkPackVorbisHeader.
VnResult BuildRuntimeMedia(const RuntimeMediaInfo& info, std::span<const std::uint8_t> input,
    std::vector<std::uint8_t>& out);
}
#endif
