#pragma once
#include "harken/media/StreamByteSource.h"
#include <cstring>
#include <mutex>
#include <vector>

namespace harken {

// A trace image contains the bytes actually returned to the player. Unread
// regions retain zero padding so the original file length and offsets survive.
struct TraceRuntimeMediaImage {
    explicit TraceRuntimeMediaImage(std::size_t size) : bytes(size) {}
    std::vector<std::uint8_t> bytes;
    std::mutex mutex;
    // Background observations outlive the recorder when a trace stops mid-read.
    std::weak_ptr<const StreamByteSource> backgroundReader;
    VnResult openResult = VN_CONTENT_NOT_LOADED;
    bool captureFailed = false;
    bool readFailed = false;
    bool checksumFailed = false;
};

class TraceRuntimeMediaSource final : public StreamByteSource {
public:
    TraceRuntimeMediaSource(std::shared_ptr<const StreamByteSource> file, const std::shared_ptr<TraceRuntimeMediaImage>& image)
        : file_(std::move(file)), image_(image) {}
    std::uint64_t ByteCount() const noexcept override { return file_->ByteCount(); }
    StreamReadResult ReadAt(std::uint64_t offset, void* out, std::size_t count,
                            StreamReadCancellation cancel) const override {
        const auto result = file_->ReadAt(offset, out, count, cancel);
        if (result.status == StreamReadStatus::Cancelled && cancel.IsCancelled()) return result;
        if (auto image = image_.lock()) {
            std::lock_guard lock(image->mutex);
            if (result.status != StreamReadStatus::Ok || (count && !result.bytes) || result.bytes > count ||
                offset > image->bytes.size() || result.bytes > image->bytes.size() - offset) {
                image->readFailed = true;
            } else if (result.bytes) {
                std::memcpy(image->bytes.data() + offset, out, result.bytes);
            }
        }
        return result;
    }
    void NoteRuntimeMediaChecksumFailure() const noexcept override {
        if (auto image = image_.lock()) {
            std::lock_guard lock(image->mutex);
            image->checksumFailed = true;
        }
    }
private:
    std::shared_ptr<const StreamByteSource> file_;
    std::weak_ptr<TraceRuntimeMediaImage> image_;
};
} // namespace harken
