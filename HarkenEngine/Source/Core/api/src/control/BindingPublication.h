#pragma once

#include "../playback/PlaybackTypes.h"

namespace harken {
VnResult UnregisterPackBinding(Engine& engine, BindingId id,
                               VnPackHandle owner);

std::uint64_t BusPublicationUnionCount(const Engine& engine,
    const PackPendingRevision* skip = nullptr,
    std::span<const BusPublicationTarget> extra = {}) noexcept;

} // namespace harken
