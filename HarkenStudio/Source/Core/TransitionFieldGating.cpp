#include "TransitionFieldGating.h"

#include "AuthoringPolicy.h"
#include "Components/VAudio.h"
#include "PlacementContext.h"
#include "ProjectTypes.h"
#include "Timeline/TimelineSemantics.h"

#include <QCoreApplication>

#include <algorithm>
#include <optional>
#include <vector>

namespace harken::studio {

const TransitionOptionEffect& TransitionFieldGating::exit(TransitionExitTiming timing) const
{
    switch (timing) {
        case TransitionExitTiming::Immediate:   return immediate;
        case TransitionExitTiming::NaturalEnd:  return naturalEnd;
        case TransitionExitTiming::NextBeat:    return nextBeat;
        case TransitionExitTiming::NextMeasure: return nextMeasure;
        case TransitionExitTiming::ExitMarker:  return exitMarker;
    }
    return immediate;
}

const TransitionOptionEffect& TransitionFieldGating::entry(TransitionEntryMode mode) const
{
    return mode == TransitionEntryMode::EntryMarker ? entryMarker : initialPosition;
}

namespace TransitionSemantics {
namespace {

QString trText(const char* source)
{
    return QCoreApplication::translate("TransitionFieldGating", source);
}

FieldAvail lift(bool present)
{
    return present ? FieldAvail::Available : FieldAvail::Unavailable;
}

FieldAvail merge(FieldAvail left, FieldAvail right)
{
    return left == right ? left : FieldAvail::Uncertain;
}

bool loopsForever(const ProjectItem& item)
{
    const auto* audio = item.comp<VAudio>();
    return audio && audio->loopCount == 0;
}

struct EndpointTraits
{
    bool resolved = true;
    FieldAvail clock = FieldAvail::Unavailable;
    FieldAvail exitMarker = FieldAvail::Unavailable;
    FieldAvail entryMarker = FieldAvail::Unavailable;
    FieldAvail finiteEnd = FieldAvail::Available;
};

EndpointTraits traitsOf(const ProjectItem& item);

EndpointTraits childrenTraits(const ProjectItem& container)
{
    std::optional<EndpointTraits> merged;
    for (const auto& child : container.children) {
        if (!child) continue;
        const EndpointTraits traits = traitsOf(*child);
        if (!merged) {
            merged = traits;
            continue;
        }
        merged->clock = merge(merged->clock, traits.clock);
        merged->exitMarker = merge(merged->exitMarker, traits.exitMarker);
        merged->entryMarker = merge(merged->entryMarker, traits.entryMarker);
        merged->finiteEnd = merge(merged->finiteEnd, traits.finiteEnd);
    }
    return merged.value_or(EndpointTraits{});
}

EndpointTraits traitsOf(const ProjectItem& item)
{
    EndpointTraits traits;
    if (item.type == ProjectItem::Type::Segment) {
        traits.clock = lift(TimelineSemantics::hasMusicalClock(item));
        traits.exitMarker = lift(TimelineSemantics::hasMarkerKind(item, MarkerKind::Exit));
        traits.entryMarker = lift(TimelineSemantics::hasMarkerKind(item, MarkerKind::Entry));
    } else if (item.type == ProjectItem::Type::Container) {
        traits = childrenTraits(item);
    }
    if (loopsForever(item))
        traits.finiteEnd = FieldAvail::Unavailable;
    return traits;
}

EndpointTraits endpointTraits(const ProjectItem& container, const std::optional<QUuid>& endpoint,
                              const TimelineItemResolver& resolve)
{
    if (!endpoint)
        return childrenTraits(container);
    const ProjectItem* item = resolve ? resolve(*endpoint) : nullptr;
    if (!item) {
        EndpointTraits traits;
        traits.resolved = false;
        return traits;
    }
    return traitsOf(*item);
}

bool inheritsClock(const ProjectItem& container, const PlacementContext* placement,
                   const TimelineItemResolver& resolve)
{
    const ProjectItem* segment =
        resolveWatchReference(nullptr, container, placement, resolve).referenceSegment;
    return segment && TimelineSemantics::hasMusicalClock(*segment);
}

TransitionOptionEffect option(FieldAvail effect, const QString& unavailable, const QString& uncertain)
{
    if (effect == FieldAvail::Unavailable) return {effect, unavailable};
    if (effect == FieldAvail::Uncertain) return {effect, uncertain};
    return {};
}

}

TransitionFieldGating gatingFor(const ProjectItem& container,
                                const TransitionRuleDef& rule,
                                const PlacementContext* placement,
                                const TimelineItemResolver& resolve)
{
    EndpointTraits source = endpointTraits(container, rule.source, resolve);
    const EndpointTraits target = endpointTraits(container, rule.target, resolve);
    if (inheritsClock(container, placement, resolve))
        source.clock = FieldAvail::Available;
    TransitionFieldGating gating;

    gating.naturalEnd = option(source.finiteEnd,
        trText("The source loops forever and never reaches its end, so this transition never happens."),
        trText("Depends on the playing child: for a child that loops forever, this transition never happens."));
    const TransitionOptionEffect musical = source.resolved
        ? option(source.clock,
                 trText("No musical clock in reach of the source; acts as Immediate."),
                 trText("Depends on the playing child: without a musical clock it acts as Immediate."))
        : TransitionOptionEffect{FieldAvail::Unavailable,
                                 trText("The source reference is missing; acts as Immediate.")};
    gating.nextBeat = musical;
    gating.nextMeasure = musical;
    gating.exitMarker = source.resolved
        ? option(source.exitMarker,
                 trText("The source has no exit marker; acts as Natural End."),
                 trText("Depends on the playing child: without an exit marker it acts as Natural End."))
        : TransitionOptionEffect{FieldAvail::Unavailable,
                                 trText("The source reference is missing; acts as Natural End.")};
    gating.entryMarker = target.resolved
        ? option(target.entryMarker,
                 trText("The target has no entry marker; acts as Initial Position."),
                 trText("Depends on the chosen child: without an entry marker it acts as Initial Position."))
        : TransitionOptionEffect{FieldAvail::Unavailable,
                                 trText("The target reference is missing; acts as Initial Position.")};

    if (rule.exitTiming != TransitionExitTiming::ExitMarker)
        gating.sourceTail = {FieldAvail::Unavailable,
            trText("Source Tail only plays with the Exit Marker exit; here it counts as 0 seconds.")};
    else
        gating.sourceTail = option(gating.exitMarker.effect,
            trText("The source has no exit marker, so its tail counts as 0 seconds."),
            trText("Depends on the playing child: without an exit marker the tail counts as 0 seconds."));
    if (rule.entryMode != TransitionEntryMode::EntryMarker)
        gating.targetLeadIn = {FieldAvail::Unavailable,
            trText("Target Lead-In only plays with the Entry Marker entry; here it counts as 0 seconds.")};
    else
        gating.targetLeadIn = option(gating.entryMarker.effect,
            trText("The target has no entry marker, so its lead-in counts as 0 seconds."),
            trText("Depends on the chosen child: without an entry marker the lead-in counts as 0 seconds."));
    return gating;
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

    for (const ProjectItem* source : children) {
        for (const ProjectItem* target : children) {
            const TransitionEndpoints combo{source->guid, target->guid};
            if (!occupied(combo))
                return combo;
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

}
