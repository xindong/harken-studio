#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"

namespace harken_api {

void ServiceDirtyPlayableStarts(harken::Engine& engine,
                           std::uint64_t observedAudioSequence,
                           std::uint64_t* blockingFrame,
                           std::uint64_t* requiredPublicationFrame) noexcept;

} // namespace harken_api
