#pragma once

#include "PlaybackTypes.h"

namespace harken {
class CapturedTimelineVoiceInstallBuilder final {
public:
    template<class Populate>
    static PlayableStartStatus Build(std::uint32_t bindings, std::uint32_t path,
        std::uint32_t sends, std::uint32_t effects, Populate&& populate,
        CapturedTimelineVoiceInstall* out) noexcept {
        if (out == nullptr) return PlayableStartStatus::InvalidInput;
        CapturedTimelineVoiceInstall candidate;
        const auto reserved = Reserve(bindings, path, sends, effects, &candidate);
        if (reserved != PlayableStartStatus::Accepted) return reserved;
        const auto filled = Fill(bindings, path, sends, effects,
            std::forward<Populate>(populate), &candidate);
        if (filled != PlayableStartStatus::Accepted) return filled;
        *out = std::move(candidate);
        return PlayableStartStatus::Accepted;
    }

    static PlayableStartStatus Reserve(std::uint32_t bindings, std::uint32_t path,
        std::uint32_t sends, std::uint32_t effects,
        CapturedTimelineVoiceInstall* out) noexcept {
        if (out == nullptr || memguard::IsAudioTagged())
            return PlayableStartStatus::InvalidInput;
        using Owner = CapturedTimelineVoiceInstall;
        static_assert(std::is_nothrow_default_constructible_v<Owner::Header>);
        Owner::ColumnRange ranges[4]{};
        std::size_t bytes = 0;
        if (!Layout(bindings, path, sends, effects, ranges, bytes))
            return PlayableStartStatus::Capacity;
        if (out->AllocationBytes() >= bytes && out->ReferenceCount() <= 1u)
            return PlayableStartStatus::Accepted;
        void* allocation = nullptr;
        try {
            detail::LogicAllocCheckpoint(detail::LogicAllocSite::CapturedVoiceInstall);
            allocation = ::operator new(bytes, std::nothrow);
        } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
            return PlayableStartStatus::Capacity;
        }
        if (allocation == nullptr) {
            detail::RecordLogicAllocFailure(detail::LogicAllocSite::CapturedVoiceInstall);
            return PlayableStartStatus::Capacity;
        }
        // Fault in the complete private extent before any reader can see it.
        std::memset(allocation, 0, bytes);
        Owner candidate;
        candidate.allocation_ = std::construct_at(static_cast<Owner::Header*>(allocation));
        candidate.allocation_->allocationBytes = bytes;
        *out = std::move(candidate);
        return PlayableStartStatus::Accepted;
    }

    template<class Populate>
    static PlayableStartStatus Fill(std::uint32_t bindings, std::uint32_t path,
        std::uint32_t sends, std::uint32_t effects, Populate&& populate,
        CapturedTimelineVoiceInstall* out) noexcept {
        if (out == nullptr || memguard::IsAudioTagged())
            return PlayableStartStatus::InvalidInput;
        using Owner = CapturedTimelineVoiceInstall;
        Owner::ColumnRange ranges[4]{};
        std::size_t bytes = 0;
        if (!Layout(bindings, path, sends, effects, ranges, bytes) ||
            out->AllocationBytes() < bytes || out->ReferenceCount() != 1u)
            return PlayableStartStatus::Capacity;
        auto* allocation = out->allocation_;
        allocation->populated = false;
        allocation->facts = {};
        std::copy(std::begin(ranges), std::end(ranges), allocation->columns);
        const auto bindingRows = Construct<TimelineVoiceBindingInstall>(allocation, ranges[0]);
        const auto pathRows = Construct<PlaybackPathRow>(allocation, ranges[1]);
        const auto sendRows = Construct<TimelineVoiceSendInstall>(allocation, ranges[2]);
        const auto effectRows = Construct<TimelineVoiceEffectInstall>(allocation, ranges[3]);
        const auto status = populate(allocation->facts, bindingRows, pathRows, sendRows, effectRows);
        allocation->populated = status == PlayableStartStatus::Accepted;
        return status;
    }

    template<class Allow>
    static PlayableStartStatus GrowPreservingInput(std::uint32_t bindings, std::uint32_t path,
        std::uint32_t sends, std::uint32_t effects, Allow&& allow,
        CapturedTimelineVoiceInstall* out) noexcept {
        if (out == nullptr) return PlayableStartStatus::InvalidInput;
        CapturedTimelineVoiceInstall::ColumnRange ranges[4]{};
        std::size_t bytes = 0;
        if (!Layout(bindings, path, sends, effects, ranges, bytes)) return PlayableStartStatus::Capacity;
        if (out->AllocationBytes() >= bytes) return PlayableStartStatus::Accepted;
        if (!allow()) return PlayableStartStatus::Capacity;
        CapturedTimelineVoiceInstall candidate;
        const auto reserved = Reserve(bindings, path, sends, effects, &candidate);
        if (reserved != PlayableStartStatus::Accepted) return reserved;
        if (out->Valid()) {
            const auto old = out->Input();
            const auto filled = Fill(static_cast<std::uint32_t>(old.bindings.size()),
                static_cast<std::uint32_t>(old.pathRows.size()), static_cast<std::uint32_t>(old.sends.size()),
                static_cast<std::uint32_t>(old.effects.size()),
                [&](auto& facts, auto bindingRows, auto pathRows, auto sendRows, auto effectRows) noexcept {
                    facts = *old.facts;
                    std::copy(old.bindings.begin(), old.bindings.end(), bindingRows.begin());
                    std::copy(old.pathRows.begin(), old.pathRows.end(), pathRows.begin());
                    std::copy(old.sends.begin(), old.sends.end(), sendRows.begin());
                    std::copy(old.effects.begin(), old.effects.end(), effectRows.begin());
                    return PlayableStartStatus::Accepted;
                }, &candidate);
            if (filled != PlayableStartStatus::Accepted) return filled;
        }
        *out = std::move(candidate);
        return PlayableStartStatus::Accepted;
    }

private:
    static bool Layout(std::uint32_t bindings, std::uint32_t path,
        std::uint32_t sends, std::uint32_t effects,
        CapturedTimelineVoiceInstall::ColumnRange (&ranges)[4], std::size_t& bytes) noexcept {
        if (path > kPlaybackPathRowCapacity ||
            effects > kTimelineMaxVoiceEffects) return false;
        bytes = sizeof(CapturedTimelineVoiceInstall::Header);
        return Append<TimelineVoiceBindingInstall>(bytes, bindings, ranges[0]) &&
            Append<PlaybackPathRow>(bytes, path, ranges[1]) &&
            Append<TimelineVoiceSendInstall>(bytes, sends, ranges[2]) &&
            Append<TimelineVoiceEffectInstall>(bytes, effects, ranges[3]);
    }

    template<class T>
    static bool Append(std::size_t& bytes, std::uint32_t count,
        CapturedTimelineVoiceInstall::ColumnRange& range) noexcept {
        static_assert(alignof(T) <= alignof(std::max_align_t));
        static_assert(std::is_nothrow_default_constructible_v<T>);
        static_assert(std::is_trivially_destructible_v<T>);
        constexpr auto limit = (std::numeric_limits<std::size_t>::max)();
        if (bytes > limit - (alignof(T) - 1u)) return false;
        const auto aligned = (bytes + alignof(T) - 1u) & ~(alignof(T) - 1u);
        if (aligned > UINT32_MAX || count > (limit - aligned) / sizeof(T)) return false;
        const auto end = aligned + static_cast<std::size_t>(count) * sizeof(T);
        if (end > UINT32_MAX) return false;
        range = {static_cast<std::uint32_t>(aligned), count};
        bytes = end;
        return true;
    }

    template<class T>
    static std::span<T> Construct(void* allocation,
        const CapturedTimelineVoiceInstall::ColumnRange& range) noexcept {
        if (range.count == 0) return {};
        auto* rows = reinterpret_cast<T*>(static_cast<std::byte*>(allocation) + range.offset);
        for (std::uint32_t index = 0; index < range.count; ++index)
            std::construct_at(rows + index);
        return {rows, range.count};
    }
};

bool PreparePendingControllerRows(Engine& engine, EngineActionPlayScratch& producer,
    StableStoragePreparation* out) noexcept;

} // namespace harken
