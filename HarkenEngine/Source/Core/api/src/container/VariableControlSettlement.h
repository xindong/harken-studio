#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../playback/PlaybackVisit.h"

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

inline RowStep ServiceVariableRetargets(PlaybackVisit& visit) noexcept {
    const auto& row = visit.row;
    if (row.variableControlDiscreteRetargetPrepared &&
        ServiceDiscreteRetarget(visit) == RowStep::Next) return RowStep::Next;
    if (ReconcileRetargetMembership(visit) == RowStep::Next) return RowStep::Next;
    // A live control can reach its next evaluation without a prepared change.
    if (row.variableControlRetargetPrepared || row.variableControlInstance.Valid())
        return ServiceContinuousRetarget(visit);
    return RowStep::Proceed;
}

} // namespace harken_api
