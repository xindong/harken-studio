#pragma once

#include "StopCommands.h"

namespace harken {
bool MakeSelectionMemoryResetKey(WorldGeneration world,
                                 const ContainerProgramViewV3& container,
                                 MemoryScopeV1 memoryScope,
                                 std::uint64_t emitter,
                                 SelectionMemoryKeyV1* out) noexcept;

QueueResetTargetV1 MakeQueueResetTarget(
    WorldGeneration world, const ContainerProgramViewV3& container,
    std::uint64_t emitter) noexcept;

QueueCheckpointKey MakeQueueCheckpointResetKey(
    Engine& engine, const QueueResetTargetV1& target) noexcept;

bool UsesCurrentPlayableWorld(const Engine& engine,
    const PlayableWorldViewV1& world) noexcept;

enum class PlayableCancellationIntent : std::uint8_t {
    Stop,
    ContentRevision,
    TransportReset,
};

PlayableControlStatus BeginPlayableCancellation(
    Engine& engine, PlayableInstanceHandle instance,
    std::uint32_t fadeMs, PlayableCancellationIntent intent,
    bool preflightOnly = false,
    std::uint32_t* outCommandCount = nullptr,
    bool preparedCommit = false,
    bool* outCancellationRequired = nullptr,
    bool serviceRegisteredCapture = false,
    bool aggregatePreflight = false,
    const MonitorControlCause& requestCause = {},
    PreparedPlayableStopCommands* externalCommands = nullptr,
    std::vector<CapturedStopTarget>* groupTargets = nullptr,
    EnginePlayableServiceRow* knownRoot = nullptr) noexcept;

bool ResumePendingPlayableCancellation(Engine& engine, EnginePlayableServiceRow& row) noexcept;

PlayableControlStatus ServiceRegisteredStopCapture(
    Engine& engine, PlayableInstanceHandle instance, std::uint32_t fadeMs,
    const MonitorControlCause& cause) noexcept;

} // namespace harken
