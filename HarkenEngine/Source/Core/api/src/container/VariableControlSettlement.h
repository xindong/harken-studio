#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"
#include "../playback/PlaybackTypes.h"

namespace harken_api {

bool BeginVariableSideCleanup(PlaybackVisit& visit,
        harken::DecisionToken decision,
        harken::ArmGroupToken group,
        const harken::TimelineArmToken* memberArms,
        std::uint32_t count,
        bool committed,
        bool& cleanupStarted) noexcept;

bool CancelPreparedVariableSide(PlaybackVisit& visit,
        harken::VariableControlInstanceToken instance,
        harken::VariableControlSide side,
        harken::DecisionToken decision,
        harken::ArmGroupToken& group,
        const harken::TimelineArmToken* memberArms,
        std::uint32_t count,
        bool committed,
        bool& cleanupStarted) noexcept;

void ReclaimVariableSides(PlaybackVisit& visit) noexcept;

RowStep RetireVariableRetargets(PlaybackVisit& visit) noexcept;

RowStep ServiceDiscreteRetarget(PlaybackVisit& visit) noexcept;

RowStep ReconcileRetargetMembership(PlaybackVisit& visit) noexcept;

RowStep ServiceContinuousRetarget(PlaybackVisit& visit) noexcept;

} // namespace harken_api
