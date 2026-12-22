#pragma once

#if HARKEN_ENGINE_DEV
#include "harken/core/LogRing.h"
#include "harken/media/StreamByteSource.h"
#include <harken/HarkenDevelopment.h>

namespace harken {

// A stack adapter measures the actual provider boundary, including planar and
// short-read retries. It owns no source and changes neither bytes nor outcomes.
class ObservedStreamRead final : public StreamByteSource {
public:
    ObservedStreamRead(const StreamByteSource& source, VnMonitorStreamFactV1& facts)
        : source_(source), facts_(facts) {}
    std::uint64_t ByteCount() const noexcept override { return source_.ByteCount(); }
    StreamReadResult ReadAt(std::uint64_t offset, void* destination, std::size_t bytes,
        StreamReadCancellation cancellation) const override {
        const auto begin = LogTimestampNs();
        if (facts_.readCalls == 0) facts_.readBeginNs = begin;
        ++facts_.readCalls;
        facts_.readOffset = offset;
        facts_.readRequestedBytes = bytes;
        facts_.lastReadBytes = 0;
        try {
            const auto result = source_.ReadAt(offset, destination, bytes, cancellation);
            facts_.readEndNs = LogTimestampNs();
            facts_.readCostNs += facts_.readEndNs - begin;
            facts_.lastReadBytes = result.bytes;
            facts_.readBytes += result.bytes;
            facts_.readStatus = result.status == StreamReadStatus::Cancelled ? 5u :
                result.status != StreamReadStatus::Ok || result.bytes == 0 || result.bytes > bytes ? 2u : 1u;
            return result;
        } catch (...) {
            facts_.readEndNs = LogTimestampNs();
            facts_.readCostNs += facts_.readEndNs - begin;
            facts_.readStatus = 4;
            throw;
        }
    }
private:
    const StreamByteSource& source_;
    VnMonitorStreamFactV1& facts_;
};

// Only reads of the active runtime media job go through its physical provider observer.
class ScopedRuntimeMediaReadObservation {
public:
    explicit ScopedRuntimeMediaReadObservation(VnMonitorStreamFactV1* facts) noexcept
        : previous_(current_) { current_ = facts; }
    ~ScopedRuntimeMediaReadObservation() { current_ = previous_; }
    ScopedRuntimeMediaReadObservation(const ScopedRuntimeMediaReadObservation&) = delete;
    ScopedRuntimeMediaReadObservation& operator=(const ScopedRuntimeMediaReadObservation&) = delete;
    static VnMonitorStreamFactV1* Current() noexcept { return current_; }

private:
    VnMonitorStreamFactV1* previous_;
    inline static thread_local VnMonitorStreamFactV1* current_ = nullptr;
};

} // namespace harken
#endif
