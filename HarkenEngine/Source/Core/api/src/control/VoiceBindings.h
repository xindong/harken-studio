#pragma once

#include "../playback/PlaybackTypes.h"

namespace harken {
bool VariableConsumerBlocked(const Engine& engine,
                             VnVariableId variableId) noexcept;

bool PrepareVoiceBindings(Engine& engine,
    std::vector<ParamSystem::PreparedBindingToken>& preparations, std::size_t count) noexcept;

} // namespace harken
