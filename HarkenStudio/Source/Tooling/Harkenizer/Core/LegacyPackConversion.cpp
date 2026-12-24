#include "Tooling/Harkenizer/Core/LegacyPackConversion.h"

#include "Components/VSelection.h"
#include "ContainerBehaviorSemantics.h"
#include "PartLayer.h"
#include "Timeline/TimelineCoordinates.h"
#include "Timeline/TimelineEditing.h"

#include <algorithm>
#include <functional>

namespace harken::studio::LegacyPack {
namespace {

using Type = ProjectItem::Type;

QString unsupported(const char* feature)
{
    return QStringLiteral("The engine does not support %1 yet").arg(QLatin1String(feature));
}

QString unsupported(const char* feature, const ProjectItem& item)
{
    return QStringLiteral("%1 ('%2')").arg(unsupported(feature), item.name());
}

std::int64_t packUnits(std::int64_t nanoseconds, const SegmentTimeSpec& time)
{
    return time.hasClock() ? TimelineCoordinates::nanosecondsToTicks(nanoseconds, time).value : nanoseconds;
}

struct Sections
{
    PlatformScope scope;
    const TimelineItemResolver& resolve;

    bool any(const ProjectItem& item, const std::function<bool(const ProjectItem&)>& matches) const
    {
        const auto* selection = item.comp<VSelection>();
        if (!selection) return matches(item);
        const auto rows = selection->activeRows(scope);
        return std::any_of(rows.begin(), rows.end(), [&](const auto& row) {
            const ProjectItem* child = resolve(row.childGuid);
            return child && any(*child, matches);
        });
    }

    bool hasPickup(const ProjectItem& item) const
    {
        return TimelineSemantics::nominalSpanOf(item, resolve).pickup > 0;
    }

    std::int64_t contentPastExit(const ProjectItem& item) const
    {
        const auto span = TimelineSemantics::nominalSpanOf(item, resolve);
        const auto time = TimelineEditing::timeSpecOf(item);
        return span ? packUnits(std::max<std::int64_t>(0, span.content.end), time) - packUnits(span.nominal.end, time) : 0;
    }
};

std::optional<QString> ruleLimitation(const VSelection& selection, bool contentPastExit)
{
    for (const TransitionRuleDef& rule : selection.transitions.rules) {
        const EffectiveTransitionRule effective = TransitionSemantics::effectiveRule(selection, rule);
        if (rule.source.isNone() || rule.target.isNone())
            return unsupported("transitions from or to None");
        switch (effective.exitAt.value) {
        case TransitionExitAt::Immediate: break;
        case TransitionExitAt::NextBeat: return unsupported("Exit At Next Beat");
        case TransitionExitAt::NextMeasure: return unsupported("Exit At Next Measure");
        case TransitionExitAt::ExitPoint:
            if (contentPastExit) return unsupported("transitions at an Exit Point before the end of the content");
            break;
        }
        if (effective.enterAt.value == TransitionEnterAt::SamePosition)
            return unsupported("Enter At Same Position");
        if (!effective.postExit.value) return unsupported("Post-Exit turned off");
        if (!effective.preEntry.value) return unsupported("Pre-Entry turned off");
        if (effective.whenLate.value == TransitionWhenLate::StayOnTime)
            return unsupported("When Late Stay on Time");
        if (effective.fadeOut.value.offsetSeconds != 0.0f || effective.fadeIn.value.offsetSeconds != 0.0f)
            return unsupported("fades that start away from the sync point");
    }
    return std::nullopt;
}

std::optional<QString> containerLimitation(const ProjectItem& item, const VSelection& selection,
                                           const Sections& sections)
{
    if (selection.isPart()) return unsupported("Containers inside a Segment");
    if (selection.isBlendByRegion()) return unsupported("Blend By Region");
    if (selection.mode == SelectionMode::Match) {
        const auto rows = selection.matchGrid(sections.scope).rows;
        if (std::any_of(rows.begin(), rows.end(), [](const auto& row) { return row.target.isNull(); }))
            return unsupported("None rows");
    }
    if (selection.rowsRepeat()) {
        const auto rows = selection.activeRows(sections.scope);
        if (std::any_of(rows.begin(), rows.end(), [](const auto& row) { return row.repeat != 1; }))
            return unsupported("Repeat");
    }
    const bool transitions = TransitionSemantics::applies(selection);
    if (!transitions && selection.mode != SelectionMode::Blend) return std::nullopt;

    if (sections.any(item, [&](const ProjectItem& section) { return sections.hasPickup(section); }))
        return unsupported("content before the Entry Point inside this Container");
    if (!transitions) return std::nullopt;
    if (sections.any(item, [&](const ProjectItem& section) {
            return section.type == Type::Track && sections.contentPastExit(section) != 0;
        }))
        return unsupported("Track Exit Points away from the end of the content");
    return ruleLimitation(selection, sections.any(item, [&](const ProjectItem& section) {
        return sections.contentPastExit(section) > 0;
    }));
}

}

Coordinates::Coordinates(const ProjectItem& timeline, const TimelineItemResolver& resolve)
    : time_(TimelineEditing::timeSpecOf(timeline))
{
    const ProjectItem* segment = PartLayer::owningSegment(timeline);
    shift_ = packUnits(TimelineSemantics::nominalSpanOf(segment ? *segment : timeline, resolve).pickup, time_);
}

std::int64_t Coordinates::position(std::int64_t stored) const
{
    return packUnits(TimelineCoordinates::toNanoseconds(stored, time_).value, time_) + shift_;
}

TimelineSpan Coordinates::clip(const Clip& clip) const
{
    const TimelineSpan span = TimelineSemantics::clipSpan(clip, time_);
    const std::int64_t start = packUnits(span.start, time_) + shift_;
    return {start, std::max(start + 1, packUnits(span.end, time_) + shift_)};
}

std::uint32_t loopCount(const ProjectItem& item, std::uint32_t authored)
{
    return ContainerBehaviorSemantics::hasLoop(item) ? authored : 1;
}

std::optional<QString> quantizeLimitation(const ProjectItem& reference, QuantizeTiming timing,
                                          PlatformScope scope, const TimelineItemResolver& resolve)
{
    const Sections sections{scope, resolve};
    if (timing == QuantizeTiming::ExitMarker)
        return sections.any(reference, [&](const ProjectItem& section) {
            return section.type == Type::Track && sections.contentPastExit(section) != 0;
        }) ? std::optional(unsupported("Track Exit Points away from the end of the content")) : std::nullopt;
    if (timing != QuantizeTiming::NextBeat && timing != QuantizeTiming::NextBar) return std::nullopt;
    const bool misaligned = sections.any(reference, [&](const ProjectItem& section) {
        if (section.type != Type::Segment) return false;
        const auto clock = TimelineEditing::timeSpecOf(section);
        const std::int64_t beat = TimelineSemantics::ticksPerBeat(clock);
        const std::int64_t unit = timing == QuantizeTiming::NextBeat
            ? beat : beat * clock.numerator;
        return packUnits(TimelineSemantics::nominalSpanOf(section, resolve).pickup, clock) % unit != 0;
    });
    if (!misaligned) return std::nullopt;
    return timing == QuantizeTiming::NextBeat
        ? unsupported("Next Beat on music whose pickup is not a whole number of beats")
        : unsupported("Next Bar on music whose pickup is not a whole number of bars");
}

std::optional<QString> limitation(const ProjectItem& item, PlatformScope scope,
                                  const TimelineItemResolver& resolve)
{
    const Sections sections{scope, resolve};
    if (const auto* selection = item.comp<VSelection>())
        return containerLimitation(item, *selection, sections);
    if (item.type == Type::Segment) {
        if (std::any_of(item.children().begin(), item.children().end(),
                [](const auto& child) { return child && child->type == Type::Container; }))
            return unsupported("Containers inside a Segment");
    }
    if (item.type == Type::Track) {
        if (item.parent() && item.parent()->type == Type::Container && PartLayer::isPart(item))
            return unsupported("Containers inside a Segment");
        for (const auto& child : item.children())
            if (child && sections.any(*child, [&](const ProjectItem& section) { return sections.hasPickup(section); }))
                return unsupported("Clips whose content starts before its Entry Point", *child);
    }
    return std::nullopt;
}

}
