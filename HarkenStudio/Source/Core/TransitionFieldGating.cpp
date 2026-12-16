#include "TransitionFieldGating.h"

#include "AuthoringPolicy.h"
#include "Components/VSelection.h"
#include "ProjectTypes.h"
#include "VoiceLayer.h"

#include <QCoreApplication>

#include <algorithm>
#include <optional>
#include <vector>

namespace harken::studio::TransitionSemantics {
namespace {

QString trText(const char* source)
{
    return QCoreApplication::translate("TransitionFieldGating", source);
}

TransitionFieldState locked(const char* reason)
{
    return {TransitionFieldState::Kind::Locked, trText(reason)};
}

TransitionFieldState notApplicable(const char* reason)
{
    return {TransitionFieldState::Kind::NotApplicable, trText(reason)};
}

}

EffectiveTransition effectiveTransition(const ProjectItem& container, const TransitionRuleDef& rule)
{
    const bool voice = VoiceLayer::owningSegment(container) != nullptr;
    const auto* selection = container.comp<VSelection>();
    const bool queue = selection && selection->isQueue() && !voice;

    EffectiveTransition result;
    result.exitAt = rule.exitAuthored ? rule.exitTiming
        : voice ? TransitionExitTiming::NextBeat : TransitionExitTiming::ExitMarker;
    result.enterAt = rule.entryMode;
    if (queue) {
        result.exitAt = TransitionExitTiming::ExitMarker;
        result.exitField = locked("A Queue moves on when the source has finished, so it always leaves at the Exit Point.");
        result.enterAt = TransitionEntryMode::EntryMarker;
        result.enterField = locked("Every item of a Queue starts at its Entry Point.");
    } else if (voice) {
        result.enterAt = TransitionEntryMode::SamePosition;
        result.enterField = locked("Voices of one Segment share its time, so the new voice always joins at the current position.");
    }
    if (isNoneEndpoint(rule.source)) {
        if (!voice) {
            result.exitAt = TransitionExitTiming::Immediate;
            result.exitField = locked("Nothing is playing yet, so there is nothing to wait for.");
            result.enterAt = TransitionEntryMode::EntryMarker;
            result.enterField = locked("Nothing is playing yet, so there is no position to match.");
        }
        result.postExit = notApplicable("The source is None.");
        result.fadeOut = notApplicable("The source is None, so there is nothing to fade out.");
    }
    if (isNoneEndpoint(rule.target)) {
        result.enterField = notApplicable("The target is None, so nothing enters.");
        result.preEntry = notApplicable("The target is None.");
        result.fadeIn = notApplicable("The target is None, so there is nothing to fade in.");
        result.lateStart = notApplicable("The target is None, so nothing has to start early.");
    } else if (result.exitAt == TransitionExitTiming::Immediate) {
        result.lateStart = notApplicable("With Immediate, the sync point already waits for what the target plays first.");
    }
    return result;
}

QString defaultRuleEndpointReason()
{
    return trText(
        "Default rule - its endpoints are fixed at Any and cannot be changed.");
}

std::optional<TransitionEndpoints> firstUnusedCombination(
    const ProjectItem& container, const TransitionTableDef& table,
    const TimelineItemResolver& resolve)
{
    std::vector<const ProjectItem*> children;
    children.reserve(container.children.size());
    for (const auto& child : container.children) {
        if (child && AuthoringPolicy::validateNewSubtree(*child, nullptr, resolve))
            children.push_back(child.get());
    }
    if (children.empty())
        return std::nullopt;

    const auto occupied = [&table](const TransitionEndpoints& combo) {
        return std::any_of(table.rules.begin(), table.rules.end(),
            [&combo](const TransitionRuleDef& rule) {
                return rule.source == combo.first && rule.target == combo.second;
            });
    };

    for (const bool repeated : {false, true}) {
        for (const ProjectItem* source : children) {
            for (const ProjectItem* target : children) {
                const TransitionEndpoints combo{source->guid, target->guid};
                if ((source == target) == repeated && !occupied(combo))
                    return combo;
            }
        }
    }
    for (const ProjectItem* source : children) {
        const TransitionEndpoints combo{source->guid, std::nullopt};
        if (!occupied(combo))
            return combo;
    }
    for (const ProjectItem* target : children) {
        const TransitionEndpoints combo{std::nullopt, target->guid};
        if (!occupied(combo))
            return combo;
    }
    return std::nullopt;
}

TransitionLedgerGating ledgerGatingFor(const ProjectItem& container,
                                       const TransitionTableDef& table,
                                       const TransitionRuleDef* selectedRule,
                                       const TimelineItemResolver& resolve)
{
    TransitionLedgerGating ledger;

    const bool hasChildren = std::any_of(
        container.children.begin(), container.children.end(),
        [&resolve](const std::shared_ptr<ProjectItem>& child) {
            return child && AuthoringPolicy::validateNewSubtree(*child, nullptr, resolve);
        });
    if (!hasChildren) {
        ledger.reasonAddRule = container.children.empty()
            ? trText("This Container has no children to reference.")
            : trText("This Container has no supported children to reference.");
    } else if (!firstUnusedCombination(container, table, resolve)) {
        ledger.reasonAddRule =
            trText("Every source and target combination already has a rule.");
    } else {
        ledger.addRule = FieldAvail::Available;
    }

    if (!selectedRule)
        ledger.reasonRemoveRule = trText("Select an override rule to remove it.");
    else if (selectedRule->isDefault())
        ledger.reasonRemoveRule = trText("The default rule cannot be removed.");
    else
        ledger.removeRule = FieldAvail::Available;

    return ledger;
}

}
