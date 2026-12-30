#ifndef HARKEN_MEDIA_DEFERRED_STREAM_BATCH_H
#define HARKEN_MEDIA_DEFERRED_STREAM_BATCH_H

#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/media/MusicMedia.h"
#include "harken/media/StreamManager.h"

#include <algorithm>
#include <new>
#include <optional>
#include <vector>

namespace harken {

// A mixed Play group can include independent publication paths (for example,
// a plain Sound and a variable-control frontier). During private reservation
// each selected leaf borrows a silent ring from this record. A retry returns
// the voices and their private reservations, without discarding the reads.
// No ring is handed to a published voice until all selected leaves are ready.
class DeferredStreamBatch {
    using Request = StreamManager::ReplacementRequest;
    using Stream = StreamManager::PreparedStream;
    struct Entry {
        Request request;
        Stream stream;
        std::uint32_t musicFirstBlockFrames{};
        bool primed{};
    };

    StreamManager& streams_;
    std::vector<Entry> entries_;
    std::size_t cursor_ = 0;
    std::optional<VnResult> readiness_;
    std::optional<std::uint32_t> waitingSlotReservations_;
    inline static thread_local DeferredStreamBatch* active_ = nullptr;

    static bool Matches(const Request& a, const Request& b) noexcept {
        return a.fileIndex == b.fileIndex && a.sourceGeneration == b.sourceGeneration &&
            a.contentRevision == b.contentRevision && a.targetFrame == b.targetFrame &&
            a.loopStartFrame == b.loopStartFrame && a.loopEndFrame == b.loopEndFrame &&
            a.loopCount == b.loopCount && a.prebufferTargetFrames == b.prebufferTargetFrames &&
            a.dynamicWindowFrames == b.dynamicWindowFrames;
    }

    void RetireFrom(std::size_t first) noexcept {
        while (entries_.size() > first) {
            const auto& stream = entries_.back().stream;
            (void)streams_.RetirePreparedSlot(stream.ring, stream.ringToken);
            entries_.pop_back();
        }
    }

public:
    explicit DeferredStreamBatch(StreamManager& streams) noexcept : streams_(streams) {}
    DeferredStreamBatch(const DeferredStreamBatch&) = delete;
    DeferredStreamBatch& operator=(const DeferredStreamBatch&) = delete;
    ~DeferredStreamBatch() { RetireFrom(0); }

    // A reservation is synchronous and confined to the logic thread.
    // Restrict loans to the matching manager and private rollback only.
    struct Scope {
        explicit Scope(DeferredStreamBatch* batch) noexcept : previous(active_) {
            active_ = batch;
            if (batch) {
                batch->cursor_ = 0;
                batch->Reselect();
            }
        }
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;
        ~Scope() { active_ = previous; }
        DeferredStreamBatch* previous;
    };

    static DeferredStreamBatch* Current(const StreamManager& streams) noexcept {
        return active_ && &active_->streams_ == &streams ? active_ : nullptr;
    }

    static bool Borrowed(const StreamRing* ring) noexcept {
        return active_ && std::any_of(active_->entries_.begin(), active_->entries_.end(),
            [&](const auto& entry) {
                return entry.stream.ring == ring &&
                    ring->generation.load(std::memory_order_acquire) == (entry.stream.ringToken >> 32);
            });
    }

    VnResult Borrow(const Request& request, Stream* result, std::uint32_t musicFirstBlockFrames = 0) noexcept {
        return Borrow(request, result, musicFirstBlockFrames, [](bool) { return VN_OK; });
    }

    template<class Admit>
    VnResult Borrow(const Request& request, Stream* result, std::uint32_t musicFirstBlockFrames,
                    Admit admit) noexcept try {
        if (musicFirstBlockFrames > request.prebufferTargetFrames) return VN_INVALID_ARG;
        if (cursor_ < entries_.size() && !Matches(entries_[cursor_].request, request)) {
            // An authored Stop can remove a preceding Play while its
            // siblings still own prepared streams. Keep those exact reads
            // even if there is no spare slot for another replacement.
            const auto next = entries_.begin() + cursor_;
            const auto found = std::find_if(next + 1, entries_.end(),
                [&](const Entry& entry) { return Matches(entry.request, request); });
            if (found != entries_.end()) std::iter_swap(next, found);
            else RetireFrom(cursor_);
        }
        // A retry needs a new voice, but matching reads already own their slots.
        const bool needsStream = cursor_ == entries_.size();
        const auto admission = admit(needsStream);
        if (admission != VN_OK) return admission;
        if (needsStream) {
            if (streams_.FreeSlotCount() <= request.pendingSlotReservations) {
                // Render has finished with a retired ring, but only the stream
                // worker can detach it. Its notification can still resume this
                // Play on the same quantum, under the original install deadline.
                if (streams_.FreeOrRetiringSlotCount() <= request.pendingSlotReservations) return VN_NO_STREAM;
                waitingSlotReservations_ = request.pendingSlotReservations;
                readiness_ = VN_BACKPRESSURE;
                return VN_BACKPRESSURE;
            }
            entries_.push_back({request, {}});
            StreamManager::PreparedToken token{};
            auto status = streams_.BeginReplacement(request, &token);
            if (status == VN_OK) {
                status = streams_.TransferReplacement(token, &entries_.back().stream);
                if (status != VN_OK) (void)streams_.CancelReplacement(token);
            }
            if (status != VN_OK) {
                entries_.pop_back();
                return status;
            }
        }
        auto& selected = entries_[cursor_++];
        selected.musicFirstBlockFrames = musicFirstBlockFrames;
        *result = selected.stream;
        return VN_OK;
    } catch (const std::bad_alloc&) {
        detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::StreamStorage);
        return VN_OUT_OF_MEMORY;
    }

    bool HasStreams() const noexcept { return !entries_.empty(); }
    bool HasReadiness() const noexcept { return readiness_.has_value(); }
    bool Waiting() const noexcept { return readiness_ == VN_BACKPRESSURE; }

    // The next reservation has to match the remaining requests before
    // readiness can be tested again. Borrow keeps their existing streams.
    void Reselect() noexcept {
        readiness_.reset();
        waitingSlotReservations_.reset();
    }

    // A completion belongs to this selection. Observers may poll it more
    // than once before the action gets its turn to install the voices.
    VnResult Readiness() noexcept {
        if (readiness_ && !Waiting()) return *readiness_;
        if (waitingSlotReservations_) {
            const auto reserved = *waitingSlotReservations_;
            if (streams_.FreeOrRetiringSlotCount() > reserved && streams_.FreeSlotCount() <= reserved)
                return VN_BACKPRESSURE;
            // Retry admission even if a competing Play acquired the slot.
            waitingSlotReservations_.reset();
            readiness_ = VN_OK; // Keep completion visible until the next reservation.
        }
        RetireFrom(cursor_);
        if (entries_.empty()) return VN_OK;
        readiness_ = PollSelection();
        return *readiness_;
    }

    void TransferToVoices() noexcept {
        entries_.clear();
        readiness_.reset();
    }

private:
    VnResult PollSelection() noexcept {
        bool waiting = false;
        for (auto& entry : entries_) {
            const auto state = streams_.PromoteTransferredStream(entry.stream);
            if (state == StreamManager::PreparationState::Preparing) waiting = true;
            else if (state != StreamManager::PreparationState::Ready) return VN_DEVICE_ERROR;
            // A whole compressed packet may not fit the remaining space.
            // The ring then lowers its normal startup target, but that must
            // never shorten a music voice's mandatory first quantum.
            else if (entry.musicFirstBlockFrames && entry.musicFirstBlockFrames > entry.stream.ring->ReadAvailable())
                return VN_NO_STREAM;
            else if (entry.musicFirstBlockFrames && !entry.primed && entry.stream.ring->packetDecoder) {
                std::uint32_t frames{};
                const auto result = music::PrimeMusicStreamPacket(*entry.stream.ring, frames);
                if (result == VN_BACKPRESSURE) waiting = true;
                else if (result != VN_OK) return result;
                else entry.primed = true;
            }
        }
        return waiting ? VN_BACKPRESSURE : VN_OK;
    }
};
} // namespace harken
#endif
