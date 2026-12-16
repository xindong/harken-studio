#ifndef HARKEN_MEDIA_VORBIS_MEDIA_H
#define HARKEN_MEDIA_VORBIS_MEDIA_H

#include <cstddef>
#include <cstring>
#include <cstdint>
#include <vector>

namespace harken {

// Temporary test wire layout. No public Pack codec value accepts this format.
namespace vorbis_test_wire {
inline constexpr std::uint32_t kMediaMagic = 0x30425648;
inline constexpr std::uint16_t kVersion = 0;
inline constexpr std::size_t kHeaderBytes = 112;
inline constexpr std::size_t kSeekBytes = 20;
}

// The frame of a seek row is its index times the seek grain. Store the byte
// offset without alignment padding so long files keep their full 64-bit range.
struct VorbisSeekPoint {
    VorbisSeekPoint(std::uint64_t offset, std::uint16_t discard) noexcept : discardFrames(discard) {
        std::memcpy(offsetBytes, &offset, sizeof(offset));
    }
    std::uint64_t PacketOffset() const noexcept {
        std::uint64_t offset;
        std::memcpy(&offset, offsetBytes, sizeof(offset));
        return offset;
    }
    std::uint16_t discardFrames;
private:
    std::uint8_t offsetBytes[sizeof(std::uint64_t)];
};
static_assert(sizeof(VorbisSeekPoint) == 10);

// Parsed metadata borrows immutable bytes from its resource owner. Parsing
// and index allocation happen during preparation, never during rendering.
struct VorbisMedia {
    std::uint32_t sampleRate = 0;
    std::uint16_t channels = 0, blockShort = 0, blockLong = 0;
    std::uint64_t frames = 0, revision = 0;
    std::uint64_t prerollFrames = 0, tailFrames = 0;
    unsigned packetPrefixBytes = 2;
    std::uint32_t seekGranularity = 0;
    std::uint64_t loopStart = 0, loopEnd = 0;
    std::uint64_t loopStartPacket = 0, loopEndPacket = 0;
    std::uint32_t loopDiscard = 0, loopTrim = 0;
    const std::uint8_t* ident = nullptr;
    const std::uint8_t* setup = nullptr;
    const std::uint8_t* packets = nullptr;
    std::uint32_t identBytes = 0, setupBytes = 0;
    std::uint64_t packetBytes = 0;
    std::uint64_t packetChecksum = 0;
    // Segment checksums bind the complete metadata prefix as well as payload.
    std::uint64_t segmentChecksumSeed = 0;
    std::vector<VorbisSeekPoint> seek;
    std::vector<std::uint64_t> segmentChecksums;

    bool Packet(std::uint64_t offset, const std::uint8_t*& data,
                std::uint32_t& bytes) const noexcept;
    const VorbisSeekPoint* Seek(std::uint64_t frame) const noexcept;
    bool VerifySegment(std::size_t index) const noexcept;
};

bool ParsePackVorbisPrefix(const void* data, std::size_t prefixBytes, std::uint64_t bytes,
                           VorbisMedia& output, std::size_t indexBudget);

// A supplied checksum must have been computed over this exact immutable span.
bool ParseResidentVorbis(const void* data, std::size_t bytes, VorbisMedia& output,
                        std::size_t indexBudget = SIZE_MAX,
                        const std::uint64_t* computedChecksum = nullptr);
bool ParseVorbisTestMedia(const void* data, std::size_t bytes, VorbisMedia& output);

} // namespace harken
#endif
