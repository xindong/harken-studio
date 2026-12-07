#ifndef HARKEN_MEDIA_STREAM_BYTE_SOURCE_H
#define HARKEN_MEDIA_STREAM_BYTE_SOURCE_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <filesystem>

namespace harken {

struct StreamReadCancellation {
    const std::atomic<bool>* requested = nullptr;
    bool IsCancelled() const noexcept {
        return requested != nullptr && requested->load(std::memory_order_acquire);
    }
};

enum class StreamReadStatus { Ok, Cancelled, IoError };
struct StreamReadResult {
    StreamReadStatus status = StreamReadStatus::IoError;
    std::size_t bytes = 0;
};

// An immutable opened byte identity. Reads of the same source may overlap;
// implementations must not share a mutable seek position or reenter Runtime.
// Destination and cancellation are borrowed only for the duration of ReadAt.
class StreamByteSource {
public:
    virtual ~StreamByteSource() = default;
    // Gives back a lease the host handed over, at most once, ahead of the
    // destructor. The owner calls it only when no reader can still use the
    // source. Plain sources hold no lease.
    virtual void ReleaseLease() const noexcept {}
    virtual void NoteRuntimeMediaChecksumFailure() const noexcept {}
    virtual std::uint64_t ByteCount() const noexcept = 0;
    virtual StreamReadResult ReadAt(std::uint64_t offset, void* destination,
        std::size_t bytes, StreamReadCancellation cancellation) const = 0;
};

StreamReadStatus ReadStreamBytes(const StreamByteSource& source,
    std::uint64_t offset, void* destination, std::size_t bytes,
    StreamReadCancellation cancellation);

// Opens once and obtains length from that same handle. Called on an I/O lane.
std::shared_ptr<const StreamByteSource> OpenStreamByteSource(const char* utf8Path);
// Opens a regular file beneath a configured canonical root. The two remaining
// components have already been validated as single, unqualified names.
std::shared_ptr<const StreamByteSource> OpenContainedMediaSource(const std::filesystem::path& root,
    const std::filesystem::path& language, const std::filesystem::path& filename);
// A read-cache lease breaks when an external writer changes this opened file.
// An unavailable or broken lease requires comparing the prepared bytes again.
class StreamFileReadLease {
public:
    virtual ~StreamFileReadLease() = default;
    virtual bool Intact() const noexcept = 0;
};
std::shared_ptr<const StreamByteSource> OpenStreamByteSource(
    const char* utf8Path, std::unique_ptr<StreamFileReadLease>* lease);


} // namespace harken
#endif
