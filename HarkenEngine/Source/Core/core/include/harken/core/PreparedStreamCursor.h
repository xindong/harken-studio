#ifndef HARKEN_CORE_PREPARED_STREAM_CURSOR_H
#define HARKEN_CORE_PREPARED_STREAM_CURSOR_H

#include "harken/core/StreamPacket.h"
#include "harken/core/StreamRing.h"

namespace harken {

// The first consumer of an unplayed replacement ring may join inside its
// buffered window. For Vorbis only the preceding overlap packet and the
// packet containing the new cursor need synthesis. Published unread records
// belong to the consumer until it advances packetRead.
struct PreparedStreamCursor {
    std::uint64_t previous = 0;
    std::uint64_t current = 0;
    std::uint32_t discard = 0;
    std::uint32_t advance = 0;

    // The producer can only append while the grant is being considered.
    // Leave both cursors alone until routing and scratch have succeeded.
    void Commit(StreamRing& ring) const noexcept {
        if (!advance) return;
        if (ring.packetDecoder) {
            StreamPacketHeader overlap{}, packet{};
            ring.CopyOut(previous, &overlap, sizeof(overlap));
            ring.CopyOut(current, &packet, sizeof(packet));
            overlap = {overlap.packetBytes, 0, 0, 1};
            packet.discardFrames += discard;
            packet.frames -= discard;
            ring.CopyIn(previous, &overlap, sizeof(overlap));
            ring.CopyIn(current, &packet, sizeof(packet));
            ring.packetRead.store(previous, std::memory_order_release);
        }
        ring.AdvanceRead(advance);
    }
};

inline bool PrepareStreamCursor(const StreamRing& ring, std::uint32_t frames,
                                PreparedStreamCursor& cursor) noexcept {
    cursor = {};
    if (!frames) return true;
    if (ring.readIndex.load(std::memory_order_relaxed) || frames >= ring.ReadAvailable()) return false;
    if (!ring.packetDecoder) {
        cursor.advance = frames;
        return true;
    }
    const auto end = ring.packetWrite.load(std::memory_order_acquire);
    if (ring.packetRead.load(std::memory_order_relaxed) || end > ring.packetStorage.size()) return false;
    std::uint64_t pos = 0, previous = 0;
    auto left = frames;
    // A pathological sequence of tiny loop passes must not turn a late
    // return into an unbounded scan. Logic can seek a fresh ring instead.
    constexpr unsigned kMaxHeaders = 128;
    for (unsigned count = 0; count < kMaxHeaders && end - pos >= sizeof(StreamPacketHeader); ++count) {
        StreamPacketHeader current{};
        ring.CopyOut(pos, &current, sizeof(current));
        if (!current.packetBytes || current.packetBytes > end - pos - sizeof(current)) return false;
        if (left < current.frames) {
            if (!count || current.restart || current.discardFrames > UINT32_MAX - left) return false;
            cursor = {previous, pos, left, frames};
            return true;
        }
        left -= current.frames;
        previous = pos;
        pos += sizeof(current) + current.packetBytes;
    }
    return false;
}

} // namespace harken
#endif
