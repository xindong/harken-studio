#ifndef HARKEN_CORE_GROWING_ROW_STORAGE_H
#define HARKEN_CORE_GROWING_ROW_STORAGE_H

#include "harken/core/StableRowStorage.h"

#include <array>
#include <bit>
#include <iterator>

namespace harken {

// Serialized control-side growth adds stable segments without relocating rows.
// The directory covers the index representation, not a preallocated row quota.
template<class T>
class GrowingRowStorage {
public:
    GrowingRowStorage() = default;
    // Call before first use when adjacent elements form indivisible spans.
    void AlignSegments(std::uint32_t span) noexcept {
        assert(constructed_ == 0 && baseRows_ == 0 && std::has_single_bit(span));
        baseRows_ = span;
        baseShift_ = std::countr_zero(span);
    }
    GrowingRowStorage(const GrowingRowStorage&) = delete;
    GrowingRowStorage& operator=(const GrowingRowStorage&) = delete;
    ~GrowingRowStorage() {
        assert(growth_.heldRows == 0 && growth_.preparedUsers == 0);
    }

    template<class PrepareDependencies>
    bool ConstructThrough(std::uint32_t count, PrepareDependencies&& prepare) noexcept {
        if (growth_.preparedUsers != 0) return count <= constructed_;
        const auto required = static_cast<std::uint64_t>(count) + growth_.heldRows;
        if (required > UINT32_MAX) return false;
        if (memguard::IsAudioTagged()) return required <= constructed_;
        return ConstructUnheldThrough(static_cast<std::uint32_t>(required),
            std::forward<PrepareDependencies>(prepare));
    }

    bool PrechargeControlPrefix(std::uint32_t count) noexcept {
        if (memguard::IsAudioTagged() || HasPreparedBacking()) return false;
        return ExtendSegmentsThrough(count, [](auto& segment, auto localCount) {
            return segment.PrechargeControlPrefix(localCount);
        });
    }

    bool ConstructThrough(std::uint32_t count) noexcept {
        return ConstructThrough(count, [](std::uint32_t) noexcept { return true; });
    }

    // Reuse the first free identity. Only outstanding promises require counting
    // the remaining live rows before granting storage to a different producer.
    template<class Available, class Prepare>
    std::uint32_t FindFreeSlot(std::uint32_t limit, Available&& available, Prepare&& prepare) noexcept {
        const auto size = ConstructedCount();
        std::uint32_t slot = 0;
        while (slot < size && !available((*this)[slot])) ++slot;
        if (slot >= limit) return UINT32_MAX;
        auto required = slot + 1u;
        if (!PreparedUseActive() && HeldRows() != 0) {
            std::uint64_t free = 0;
            for (auto next = slot; next < size; ++next) {
                if (available((*this)[next]) && ++free > HeldRows()) return slot;
            }
            const auto occupied = size - static_cast<std::uint32_t>(free);
            if (HeldRows() >= limit - occupied) return UINT32_MAX;
            required = occupied + 1u;
        } else if (slot < size) {
            return slot;
        }
        return prepare(required) ? slot : UINT32_MAX;
    }

    template<class PrepareDependencies>
    bool PrepareBacking(std::uint32_t count, std::uint32_t occupiedPrefix,
        StableStoragePreparation* out, PrepareDependencies&& prepare) noexcept {
        if (out == nullptr || out->Valid() || occupiedPrefix > constructed_ ||
            memguard::IsAudioTagged() || growth_.preparedUsers != 0 ||
            growth_.heldRows > UINT32_MAX - static_cast<std::uint64_t>(occupiedPrefix) ||
            count > UINT32_MAX - occupiedPrefix - growth_.heldRows) return false;
        const auto required = static_cast<std::uint32_t>(occupiedPrefix + growth_.heldRows + count);
        if (!ConstructUnheldThrough(required, std::forward<PrepareDependencies>(prepare))) return false;
        growth_.heldRows += count;
        out->state_ = &growth_;
        out->count_ = count;
        return true;
    }

    bool PrepareBacking(std::uint32_t count, std::uint32_t occupiedPrefix,
        StableStoragePreparation* out) noexcept {
        return PrepareBacking(count, occupiedPrefix, out,
            [](std::uint32_t) noexcept { return true; });
    }

    bool PreparedUseActive() const noexcept { return growth_.preparedUsers != 0; }
    bool HasPreparedBacking() const noexcept { return growth_.heldRows != 0 || PreparedUseActive(); }
    std::uint64_t HeldRows() const noexcept { return growth_.heldRows; }
    std::uint32_t Capacity() const noexcept { return capacity_; }
    std::uint32_t ConstructedCount() const noexcept { return constructed_.load(std::memory_order_acquire); }
    std::uint32_t size() const noexcept { return ConstructedCount(); }

    // Acquire the published prefix before reading immutable directory entries.
    // Capacity, byte accounting, growth and Swap remain control-side only.
    T* TryAt(std::uint32_t slot) noexcept {
        if (slot >= ConstructedCount()) return nullptr;
        const auto segment = slot < baseRows_ ? 0u : SegmentFor(slot);
        return &(*segments_[segment])[slot - SegmentBegin(segment)];
    }
    const T* TryAt(std::uint32_t slot) const noexcept {
        if (slot >= ConstructedCount()) return nullptr;
        const auto segment = slot < baseRows_ ? 0u : SegmentFor(slot);
        return &(*segments_[segment])[slot - SegmentBegin(segment)];
    }

    T& operator[](std::uint32_t slot) noexcept {
        auto* row = TryAt(slot);
        assert(row != nullptr);
        return *row;
    }
    const T& operator[](std::uint32_t slot) const noexcept {
        const auto* row = TryAt(slot);
        assert(row != nullptr);
        return *row;
    }

    // Only directories covered by the acquired prefix are visible to a concurrent reader.
    std::uint32_t IndexOf(const T* row) const noexcept {
        const auto address = reinterpret_cast<std::uintptr_t>(row);
        const auto published = ConstructedCount();
        if (published == 0) return UINT32_MAX;
        for (std::uint32_t i = 0; i <= SegmentFor(published - 1u); ++i) {
            const auto begin = reinterpret_cast<std::uintptr_t>(segments_[i]->data());
            const auto bytes = std::uint64_t{segments_[i]->ConstructedCount()} * sizeof(T);
            if (address >= begin && address - begin < bytes && (address - begin) % sizeof(T) == 0) {
                const auto index = SegmentBegin(i) + static_cast<std::uint32_t>((address - begin) / sizeof(T));
                if (index < published) return index;
            }
        }
        return UINT32_MAX;
    }

    template<bool Const>
    class Iterator {
        using Owner = std::conditional_t<Const, const GrowingRowStorage, GrowingRowStorage>;
    public:
        using value_type = T;
        using reference = std::conditional_t<Const, const T&, T&>;
        using pointer = std::conditional_t<Const, const T*, T*>;
        using difference_type = std::ptrdiff_t;
        using iterator_category = std::random_access_iterator_tag;
        Iterator() = default;
        Iterator(Owner* owner, std::uint32_t slot) noexcept : owner_(owner), slot_(slot) {}
        reference operator*() const noexcept { return (*owner_)[slot_]; }
        pointer operator->() const noexcept { return &**this; }
        Iterator& operator++() noexcept { ++slot_; return *this; }
        Iterator operator++(int) noexcept { auto old = *this; ++*this; return old; }
        Iterator& operator--() noexcept { --slot_; return *this; }
        Iterator operator--(int) noexcept { auto old = *this; --*this; return old; }
        Iterator& operator+=(difference_type offset) noexcept { slot_ = static_cast<std::uint32_t>(slot_ + offset); return *this; }
        Iterator& operator-=(difference_type offset) noexcept { return *this += -offset; }
        friend Iterator operator+(Iterator it, difference_type n) noexcept { return it += n; }
        friend Iterator operator+(difference_type n, Iterator it) noexcept { return it += n; }
        friend Iterator operator-(Iterator it, difference_type n) noexcept { return it -= n; }
        difference_type operator-(const Iterator& other) const noexcept { return static_cast<difference_type>(slot_) - other.slot_; }
        reference operator[](difference_type n) const noexcept { return *(*this + n); }
        auto operator<=>(const Iterator& other) const noexcept { return slot_ <=> other.slot_; }
        bool operator==(const Iterator& other) const noexcept {
            return owner_ == other.owner_ && slot_ == other.slot_;
        }
    private:
        Owner* owner_ = nullptr;
        std::uint32_t slot_ = 0;
    };
    Iterator<false> begin() noexcept { return {this, 0}; }
    Iterator<false> end() noexcept { return {this, ConstructedCount()}; }
    Iterator<true> begin() const noexcept { return {this, 0}; }
    Iterator<true> end() const noexcept { return {this, ConstructedCount()}; }

    std::size_t RequestedBytes() const noexcept {
        std::size_t bytes = 0;
        for (const auto& segment : segments_)
            if (segment) bytes += sizeof(*segment) + segment->RequestedBytes();
        return bytes;
    }
    std::size_t ReservedBytes() const noexcept {
        std::size_t bytes = 0;
        for (const auto& segment : segments_) if (segment) bytes += segment->ReservedBytes();
        return bytes;
    }
    std::size_t CommittedBytes() const noexcept {
        std::size_t bytes = 0;
        for (const auto& segment : segments_) if (segment) bytes += segment->CommittedBytes();
        return bytes;
    }
    void SetCommitPageLimitForTests(std::size_t pages) noexcept { remainingPagesForTests_ = pages; }

    void Swap(GrowingRowStorage& other) noexcept {
        if (memguard::IsAudioTagged()) std::terminate();
        assert(!HasPreparedBacking() && !other.HasPreparedBacking());
        segments_.swap(other.segments_);
        std::swap(baseRows_, other.baseRows_);
        std::swap(baseShift_, other.baseShift_);
        std::swap(pageBytes_, other.pageBytes_);
        std::swap(capacity_, other.capacity_);
        // The caller excludes all readers before swapping stable directories.
        const auto previous = constructed_.load(std::memory_order_relaxed);
        constructed_.store(other.constructed_.load(std::memory_order_relaxed), std::memory_order_relaxed);
        other.constructed_.store(previous, std::memory_order_relaxed);
        std::swap(remainingPagesForTests_, other.remainingPagesForTests_);
    }

private:
    std::uint32_t SegmentFor(std::uint32_t slot) const noexcept {
        return static_cast<std::uint32_t>(std::bit_width(
            static_cast<std::uint64_t>(slot >> baseShift_) + 1u) - 1u);
    }
    std::uint32_t SegmentBegin(std::uint32_t segment) const noexcept {
        return static_cast<std::uint32_t>(static_cast<std::uint64_t>(baseRows_) *
            ((UINT64_C(1) << segment) - 1u));
    }

    template<class PrepareDependencies>
    bool ConstructUnheldThrough(std::uint32_t count, PrepareDependencies&& prepare) noexcept {
        if (count <= constructed_) return true;
        if (memguard::IsAudioTagged() || growth_.preparedUsers != 0 || !prepare(count)) return false;
        if (!ExtendSegmentsThrough(count, [](auto& segment, auto localCount) {
                return segment.ConstructThrough(localCount);
            })) return false;
        // Publish only after all newly constructed rows and their dependencies are ready.
        constructed_.store(count, std::memory_order_release);
        return true;
    }

    template<class ExtendSegment>
    bool ExtendSegmentsThrough(std::uint32_t count, ExtendSegment&& extend) noexcept {
        if (count <= ConstructedCount()) return true;
        if (pageBytes_ == 0) {
            pageBytes_ = detail::StablePageReservation::SystemPageBytes();
            if (pageBytes_ == 0) return false;
            baseRows_ = std::max(baseRows_, std::bit_floor(static_cast<std::uint32_t>(
                std::max<std::size_t>(1u, std::min<std::size_t>(UINT32_MAX, pageBytes_ / sizeof(T))))));
            baseShift_ = std::countr_zero(baseRows_);
        }
        auto cursor = ConstructedCount();
        while (cursor < count) {
            const auto index = SegmentFor(cursor);
            const auto first = SegmentBegin(index);
            const auto segmentCapacity = static_cast<std::uint32_t>(std::min<std::uint64_t>(
                static_cast<std::uint64_t>(baseRows_) << index,
                static_cast<std::uint64_t>(UINT32_MAX) - first));
            if (!segments_[index]) {
                try {
                    auto candidate = std::make_unique<StableRowStorage<T>>();
                    if (!candidate->Reserve(segmentCapacity)) return false;
                    segments_[index] = std::move(candidate);
                } catch (...) { detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::EngineStorage); return false; }
                capacity_ = first + segmentCapacity;
            }
            auto& segment = *segments_[index];
            segment.SetCommitPageLimitForTests(remainingPagesForTests_);
            const auto previousBytes = segment.CommittedBytes();
            const auto localCount = std::min(count - first, segmentCapacity);
            const bool ready = extend(segment, localCount);
            if (remainingPagesForTests_ != SIZE_MAX)
                remainingPagesForTests_ -= (segment.CommittedBytes() - previousBytes) / pageBytes_;
            if (!ready) return false;
            cursor = first + localCount;
        }
        return true;
    }

    std::array<std::unique_ptr<StableRowStorage<T>>, std::numeric_limits<std::uint32_t>::digits> segments_{};
    StableStorageGrowthState growth_;
    std::uint32_t baseRows_ = 0;
    std::uint32_t baseShift_ = 0;
    std::uint32_t capacity_ = 0;
    std::atomic<std::uint32_t> constructed_{0};
    std::size_t pageBytes_ = 0;
    std::size_t remainingPagesForTests_ = SIZE_MAX;
};

} // namespace harken

#endif
