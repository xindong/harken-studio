// Per-stream SPSC frame ring: the only channel between the streaming
// thread (producer) and the audio thread (consumer). Planar float frames
// over preallocated storage, power-of-two capacity, absolute uint64
// indices with release/acquire pairing — the same lock-free discipline as
// the command queue, carrying sample frames instead of records.
//
// This lives in core because both sides consume it across the module
// boundary: media owns the slots and feeds them, render reads them. The
// audio thread never blocks, allocates, or locks here; the producer's only
// coupling to the consumer is the read index it observes.
//
// The ring also carries the slot's lifecycle word, because the audio
// thread must be able to give the slot back without touching any
// logic-side structure: Free -> Active is published by the logic thread
// once the slot is fully wired (release), Active -> Retired is stored by
// the audio thread when the voice releases (release), and the streaming
// thread detaches a Retired slot and returns it to Free.
#ifndef HARKEN_CORE_STREAM_RING_H
#define HARKEN_CORE_STREAM_RING_H

#include "harken/core/StreamServiceWake.h"
#include "harken/core/EngineConfig.h"

#include <atomic>
#include <algorithm>
#include <cstring>
#include <vector>
#include <cstdint>

namespace harken {

enum class StreamSlotState : std::uint32_t {
    Free = 0,    // unclaimed; invisible to both real-time threads
    Active = 1,  // wired to a voice; producer feeds, consumer drains
    Retired = 2  // voice released; producer detaches, then frees the slot
};

// Why a stream stopped producing. ProducerFailure is not a content outcome: the
// streaming thread died, so buffered frames are valid but nothing further is
// coming. It is kept distinct from NaturalEnd (which would claim the source
// finished) and from IntegrityAbort (which would claim the data was corrupt and
// send an integrator off to replace a file that is fine).
//
// Count is the tripwire for the mappings below: appending a reason and bumping it
// fails their static_asserts, so the mapping is updated deliberately rather than
// a new value silently landing in whatever branch happens to be last.
enum class StreamTerminalReason : std::uint32_t {
    None = 0,
    NaturalEnd = 1,
    IntegrityAbort = 2,
    ProducerFailure = 3,
    Count = 4
};

enum class StreamLifecycleWinner : std::uint32_t {
    Open = 0,
    NaturalEnd = 1,
    IntegrityAbort = 2,
    ParkPending = 3,
    Park = 4,
    ProducerFailure = 5,
    Count = 6
};

static_assert(static_cast<std::uint32_t>(StreamTerminalReason::Count) == 4,
              "a terminal reason was added: extend TerminalReasonForWinner and "
              "LifecycleWinnerForTerminalReason here, and "
              "ParkDispositionForTerminalReason in StreamParkMailbox.h, "
              "before bumping this");
static_assert(static_cast<std::uint32_t>(StreamLifecycleWinner::Count) == 6,
              "a lifecycle winner was added: extend TerminalReasonForWinner "
              "before bumping this");

// The one place a lifecycle winner becomes a terminal reason. Three separate
// ternary chains used to do this, which is how a newly added reason could be
// swallowed by the trailing branch of each. Exhaustive switch with no default,
// so the compiler flags an unhandled enumerator instead.
inline StreamTerminalReason TerminalReasonForWinner(
    StreamLifecycleWinner winner) {
    switch (winner) {
    case StreamLifecycleWinner::NaturalEnd:
        return StreamTerminalReason::NaturalEnd;
    case StreamLifecycleWinner::IntegrityAbort:
        return StreamTerminalReason::IntegrityAbort;
    case StreamLifecycleWinner::ProducerFailure:
        return StreamTerminalReason::ProducerFailure;
    case StreamLifecycleWinner::Open:
    case StreamLifecycleWinner::ParkPending:
    case StreamLifecycleWinner::Park:
    case StreamLifecycleWinner::Count:
        return StreamTerminalReason::None;
    }
    return StreamTerminalReason::None;
}

// The inverse, for publishing a terminal outcome.
inline StreamLifecycleWinner LifecycleWinnerForTerminalReason(
    StreamTerminalReason reason) {
    switch (reason) {
    case StreamTerminalReason::IntegrityAbort:
        return StreamLifecycleWinner::IntegrityAbort;
    case StreamTerminalReason::ProducerFailure:
        return StreamLifecycleWinner::ProducerFailure;
    case StreamTerminalReason::NaturalEnd:
    case StreamTerminalReason::None:
    case StreamTerminalReason::Count:
        return StreamLifecycleWinner::NaturalEnd;
    }
    return StreamLifecycleWinner::NaturalEnd;
}

class MediaDecoder;
struct StreamRing {
    StreamServiceWake* serviceWake = nullptr;
    // Byte cursors describe compressed records. The normal frame cursors count
    // their playable output, including samples still held in the decoder.
    MediaDecoder* packetDecoder = nullptr;
    std::vector<std::uint8_t> packetStorage, packetScratch;
    std::atomic<std::uint32_t> filledFrameLimit{UINT32_MAX};
    std::uint32_t PrebufferTarget(std::uint32_t requested) const noexcept {
        return std::min(requested, filledFrameLimit.load(std::memory_order_acquire));
    }
    std::atomic<std::uint64_t> packetWrite{0}, packetRead{0};
    void CopyIn(std::uint64_t at, const void* data, std::size_t bytes) {
        const auto pos = static_cast<std::size_t>(at % packetStorage.size());
        const auto first = std::min(bytes, packetStorage.size() - pos);
        std::memcpy(packetStorage.data() + pos, data, first);
        std::memcpy(packetStorage.data(), static_cast<const std::uint8_t*>(data) + first, bytes - first);
    }
    void CopyOut(std::uint64_t at, void* data, std::size_t bytes) const {
        const auto pos = static_cast<std::size_t>(at % packetStorage.size());
        const auto first = std::min(bytes, packetStorage.size() - pos);
        std::memcpy(data, packetStorage.data() + pos, first);
        std::memcpy(static_cast<std::uint8_t*>(data) + first, packetStorage.data(), bytes - first);
    }

    // One plane per channel, `capacity` floats each, wired once at init
    // into pool-owned storage. Only the first channelCount planes carry
    // data for the current stream.
    float* planes[kMaxChannels] = {};
    std::uint32_t capacity = 0; // power of two
    std::uint32_t mask = 0;
    std::uint32_t channelCount = 0;
    // Absolute producer position where ordinary refill must resume for a loop boundary.
    std::atomic<std::uint64_t> pcmHalfRefillUntil{0};

    // Absolute frame counts; at 48 kHz a uint64 cannot wrap in practice.
    // writeIndex is producer-owned (consumer acquires), readIndex is
    // consumer-owned (producer acquires).
    std::atomic<std::uint64_t> writeIndex{0};
    std::atomic<std::uint64_t> readIndex{0};

    // The producer and audio thread compete on one generation-bound winner.
    // Producer terminal publication is release-ordered after the final write;
    // an audio-side park claim prevents a later producer terminal from
    // reopening or changing the retired generation.
    std::atomic<StreamLifecycleWinner> lifecycleWinner{
        StreamLifecycleWinner::Open};
    std::atomic<std::uint32_t> generation{1};
    std::atomic<std::uint32_t> winnerGeneration{0};

    std::atomic<StreamSlotState> state{StreamSlotState::Free};
    // Logic publishes steady-I/O admission separately from ring ownership.
    // Initial timeline starts observe this exact generation's promotion.
    std::atomic<bool> startPromoted{false};
    // One exact replacement application's audio receipt, reset with this ring.
    std::atomic<std::uint64_t> appliedFrame{UINT64_MAX};
    std::atomic<std::uint64_t> appliedAudioBlock{0};
    std::atomic<std::uint64_t> appliedReplacementSerial{0};
    std::atomic<std::uint64_t> observationRender{0};
    // Immutable for the Active generation; never reused before audio retirement.
    std::uint64_t sourceGeneration = 0;
    std::uint64_t contentRevision = 0;

    // Init-time wiring; both real-time threads exist only after this.
    void Wire(float* const* storage, std::uint32_t cap) {
        for (std::uint32_t ch = 0; ch < kMaxChannels; ++ch) {
            planes[ch] = storage[ch];
        }
        capacity = cap;
        mask = cap - 1;
    }

    // Claim-time reset, logic thread only, while state is Free — neither
    // real-time thread observes a Free slot, so plain stores suffice until
    // the Active publication (a release store by the caller) makes the
    // whole wiring visible.
    void ResetForUse(std::uint32_t channels) {
        std::uint32_t next =
            generation.load(std::memory_order_relaxed) + 1u;
        if (next == 0) {
            next = 1;
        }
        generation.store(next, std::memory_order_relaxed);
        filledFrameLimit.store(UINT32_MAX, std::memory_order_relaxed);
        startPromoted.store(false, std::memory_order_relaxed);
        appliedFrame.store(UINT64_MAX, std::memory_order_relaxed);
        appliedAudioBlock.store(0, std::memory_order_relaxed);
        appliedReplacementSerial.store(0, std::memory_order_relaxed);
        observationRender.store(0, std::memory_order_relaxed);
        channelCount = channels;
        pcmHalfRefillUntil.store(0, std::memory_order_relaxed);
        writeIndex.store(0, std::memory_order_relaxed);
        readIndex.store(0, std::memory_order_relaxed);
        winnerGeneration.store(next, std::memory_order_relaxed);
        lifecycleWinner.store(StreamLifecycleWinner::Open,
                              std::memory_order_relaxed);
    }

    // --- producer side (streaming thread) ---

    std::uint32_t WriteAvailable() const {
        const std::uint64_t w = writeIndex.load(std::memory_order_relaxed);
        const std::uint64_t r = readIndex.load(std::memory_order_acquire);
        return capacity - static_cast<std::uint32_t>(std::min<std::uint64_t>(capacity, w - r));
    }

    // Largest contiguous span writable from the current write position:
    // bounded by free space and by the wrap point. Fills outPlanes with
    // the write cursors of the first channelCount planes.
    std::uint32_t ContiguousWrite(float** outPlanes) {
        const std::uint32_t avail = WriteAvailable();
        const std::uint32_t pos = static_cast<std::uint32_t>(
                                      writeIndex.load(
                                          std::memory_order_relaxed)) &
                                  mask;
        const std::uint32_t untilWrap = capacity - pos;
        const std::uint32_t span = avail < untilWrap ? avail : untilWrap;
        for (std::uint32_t ch = 0; ch < channelCount; ++ch) {
            outPlanes[ch] = planes[ch] + pos;
        }
        return span;
    }

    void PublishWrite(std::uint32_t frames) {
        writeIndex.store(writeIndex.load(std::memory_order_relaxed) + frames,
                         std::memory_order_release);
    }

    bool MarkEndOfData(StreamTerminalReason reason) {
        const StreamLifecycleWinner desired =
            LifecycleWinnerForTerminalReason(reason);
        winnerGeneration.store(
            generation.load(std::memory_order_relaxed),
            std::memory_order_relaxed);
        StreamLifecycleWinner expected = StreamLifecycleWinner::Open;
        if (lifecycleWinner.compare_exchange_strong(
                expected, desired, std::memory_order_release,
                std::memory_order_acquire)) {
            return true;
        }
        if (expected != StreamLifecycleWinner::ParkPending) {
            return false;
        }
        return lifecycleWinner.compare_exchange_strong(
            expected, desired, std::memory_order_release,
            std::memory_order_acquire);
    }

    // --- consumer side (audio thread) ---

    std::uint32_t ReadAvailable() const {
        const std::uint64_t w = writeIndex.load(std::memory_order_acquire);
        const std::uint64_t r = readIndex.load(std::memory_order_relaxed);
        return static_cast<std::uint32_t>(w - r);
    }

    // Largest contiguous span readable from the current read position.
    std::uint32_t ContiguousRead(const float** outPlanes) const {
        const std::uint32_t avail = ReadAvailable();
        const std::uint32_t pos = static_cast<std::uint32_t>(
                                      readIndex.load(
                                          std::memory_order_relaxed)) &
                                  mask;
        const std::uint32_t untilWrap = capacity - pos;
        const std::uint32_t span = avail < untilWrap ? avail : untilWrap;
        for (std::uint32_t ch = 0; ch < channelCount; ++ch) {
            outPlanes[ch] = planes[ch] + pos;
        }
        return span;
    }

    // Leave three quarters of the usable frame coverage for refill latency.
    // For compressed media the byte ring may be full before the frame ring.
    bool UsesPcmHalfRefill() const noexcept {
        const auto until = pcmHalfRefillUntil.load(std::memory_order_relaxed);
        return until != 0 && writeIndex.load(std::memory_order_relaxed) < until;
    }

    std::uint32_t RefillWatermark() const noexcept {
        if (UsesPcmHalfRefill()) return capacity / 2u;
        const auto usable = packetDecoder ? PrebufferTarget(capacity) : capacity;
        if (usable < 4u) return usable == 0u ? 0u : usable - 1u;
        return usable - usable / 4u;
    }

    void AdvanceRead(std::uint32_t frames) {
        const auto before = readIndex.load(std::memory_order_relaxed);
        const auto after = before + frames;
        readIndex.store(after, std::memory_order_release);
        if (!serviceWake || !frames) return;
        const auto left = writeIndex.load(std::memory_order_acquire) - after;
        const auto watermark = RefillWatermark();
        if (left > watermark) return;
        // A later read in this block can use up the headroom that allowed
        // the watermark crossing to be deferred.
        if (left <= frames) serviceWake->Signal();
        else if (left + frames > watermark) StreamRefillWakeBatch::Request(*serviceWake);
    }

    void Retire() noexcept {
        state.store(StreamSlotState::Retired, std::memory_order_release);
        if (serviceWake) serviceWake->Signal();
    }

    bool SourceEnded() const {
        return TerminalReason() != StreamTerminalReason::None;
    }

    StreamTerminalReason TerminalReason() const {
        const StreamLifecycleWinner winner =
            lifecycleWinner.load(std::memory_order_acquire);
        if (winnerGeneration.load(std::memory_order_relaxed) !=
            generation.load(std::memory_order_relaxed)) {
            return StreamTerminalReason::None;
        }
        return TerminalReasonForWinner(winner);
    }

    bool TryClaimPark(StreamTerminalReason* terminalWinner) {
        if (terminalWinner == nullptr) {
            return false;
        }
        winnerGeneration.store(
            generation.load(std::memory_order_relaxed),
            std::memory_order_relaxed);
        StreamLifecycleWinner expected = StreamLifecycleWinner::Open;
        if (lifecycleWinner.compare_exchange_strong(
                expected, StreamLifecycleWinner::ParkPending,
                std::memory_order_acq_rel, std::memory_order_acquire)) {
            *terminalWinner = StreamTerminalReason::None;
            return true;
        }
        *terminalWinner = TerminalReasonForWinner(expected);
        return false;
    }

    bool TryCommitPark(StreamTerminalReason* terminalWinner) {
        if (terminalWinner == nullptr) {
            return false;
        }
        StreamLifecycleWinner expected = StreamLifecycleWinner::ParkPending;
        if (lifecycleWinner.compare_exchange_strong(
                expected, StreamLifecycleWinner::Park,
                std::memory_order_acq_rel, std::memory_order_acquire)) {
            *terminalWinner = StreamTerminalReason::None;
            return true;
        }
        *terminalWinner = TerminalReasonForWinner(expected);
        return false;
    }
};

static_assert(std::atomic<StreamLifecycleWinner>::is_always_lock_free,
              "stream lifecycle arbitration must be lock-free");

} // namespace harken

#endif // HARKEN_CORE_STREAM_RING_H
