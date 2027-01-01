#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../playback/ChildHandoff.h"
#include "../schedule/NativeTransition.h"

namespace harken_api {

void RestorePreparedVariableSide(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::VariableControlSide side, harken::DecisionToken attempted, harken::DecisionToken prior,
    bool& prepared) noexcept;

VariableRetargetPrepareStatus FatalRetarget(VnRuntimeFaultCategory category) noexcept;

bool IsFatalRetarget(VariableRetargetPrepareStatus status) noexcept;

VnRuntimeFaultCategory RetargetFailureCategory(VariableRetargetPrepareStatus status) noexcept;

VariableRetargetPrepareStatus PrepareVariableControlDiscreteExit(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& program,
    std::uint64_t observedAudioSequence) noexcept;

VariableRetargetPrepareStatus PrepareVariableControlDiscreteEntry(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const harken::ContainerProgramViewV3& program,
    std::uint64_t observedAudioSequence) noexcept;

bool CaptureCurrentContinuousMembers(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::array<harken::EnginePlayableMemberReference, 64>& references,
    std::array<harken::WeightSegmentV1, 64>& weights, std::uint32_t* count) noexcept;

} // namespace harken_api
