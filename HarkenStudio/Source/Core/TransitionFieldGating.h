#pragma once

#include "TransitionSemantics.h"

#include <QString>

#include <cstdint>
#include <optional>
#include <utility>

namespace harken::studio {

struct ProjectItem;

enum class FieldAvail : uint8_t { Available, Unavailable };

struct TransitionFieldState
{
    enum class Kind : uint8_t { Editable, Locked, NotApplicable };

    Kind kind = Kind::Editable;
    QString reason;

    bool editable() const { return kind == Kind::Editable; }
    bool applies() const { return kind != Kind::NotApplicable; }
};

struct EffectiveTransition
{
    TransitionExitTiming exitAt = TransitionExitTiming::ExitMarker;
    TransitionExitTiming defaultExitAt = TransitionExitTiming::ExitMarker;
    TransitionEntryMode enterAt = TransitionEntryMode::EntryMarker;
    TransitionFieldState exitField;
    TransitionFieldState enterField;
    TransitionFieldState postExit;
    TransitionFieldState preEntry;
    TransitionFieldState fadeOut;
    TransitionFieldState fadeIn;
    TransitionFieldState lateStart;
};

struct TransitionLedgerGating
{
    FieldAvail addRule = FieldAvail::Unavailable;
    QString reasonAddRule;
    FieldAvail removeRule = FieldAvail::Unavailable;
    QString reasonRemoveRule;
};

namespace TransitionSemantics {

EffectiveTransition effectiveTransition(const ProjectItem& container, const TransitionRuleDef& rule);

using TransitionEndpoints = std::pair<std::optional<QUuid>, std::optional<QUuid>>;

std::optional<TransitionEndpoints> firstUnusedCombination(
    const ProjectItem& container, const TransitionTableDef& table,
    const TimelineItemResolver& resolve = {});

TransitionLedgerGating ledgerGatingFor(const ProjectItem& container,
                                       const TransitionTableDef& table,
                                       const TransitionRuleDef* selectedRule,
                                       const TimelineItemResolver& resolve = {});

QString defaultRuleEndpointReason();

}

}
