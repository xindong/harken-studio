#include "Tooling/Harkenizer/Core/MusicDefinition.h"
#include "Tooling/Harkenizer/Core/CanonicalRuntimeProjectAdapterPrivate.h"

#include "Components/VSegment.h"
#include "Components/VSelection.h"
#include "Components/VTrack.h"
#include "Components/VVariable.h"
#include "ContainerBehaviorSemantics.h"
#include "PartLayer.h"
#include "PlayablePropertyAuthoringV1.h"
#include "Timeline/TimelineCoordinates.h"
#include "Timeline/TimelineEditing.h"
#include "Timeline/TimelineSemantics.h"
#include "TransitionSemantics.h"

#include <harken_studio_build/Curve.h>
#include <harken_studio_build/PackFormatV2.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <vector>

namespace harken::studio::MusicDefinition {
namespace {

using Type = ProjectItem::Type;
using Program = build::MusicProgram;
using Kind = build::PlayableKindV1;

// Live gain changes are smoothed over this many frames.
constexpr std::uint32_t kBlendEnvelopeFrames = 480;

// One sample at 8 kHz, the lowest rate a game mixes at. The engine refuses anything shorter.
constexpr std::int64_t kShortestNanoseconds = 125'000;

QString unsupported(const QString& feature)
{
    return QStringLiteral("The engine does not support %1 yet").arg(feature);
}

std::uint32_t kindOf(const ProjectItem& item)
{
    switch (item.type) {
    case Type::Container: return static_cast<std::uint32_t>(Kind::Container);
    case Type::Track: return static_cast<std::uint32_t>(Kind::Track);
    case Type::Segment: return static_cast<std::uint32_t>(Kind::Segment);
    default: return static_cast<std::uint32_t>(Kind::Sound);
    }
}

template <class Row>
std::uint32_t size(const std::vector<Row>& rows)
{
    return static_cast<std::uint32_t>(rows.size());
}

HkPackBodyMusicCount passes(std::uint32_t count)
{
    return {count, count == 0 ? 1u : 0u};
}

bool plays(const ProjectItem& parent, const ProjectItem& child, PlatformScope scope)
{
    if (const auto* selection = parent.comp<VSelection>()) {
        const auto rows = selection->activeRows(scope);
        return std::any_of(rows.begin(), rows.end(),
            [&](const SelectionEntry& row) { return row.childGuid == child.guid(); });
    }
    if (const auto* track = parent.comp<VTrack>())
        return std::any_of(track->clips.items.begin(), track->clips.items.end(),
            [&](const Clip& clip) { return clip.targetGuid == child.guid(); });
    return parent.type == Type::Segment;
}

class Builder
{
public:
    Builder(ProjectItem& item, const Source& source, QString* error)
        : item_(item), source_(source), error_(error), time_(TimelineEditing::timeSpecOf(item))
    {
    }

    std::optional<Program> build()
    {
        auto& node = program_.nodes.emplace_back();
        node = {};
        node.self.kind = kindOf(item_);
        node.self.stableId = build::ToPackId(item_.runtimeId());
        if (!placeInTree()) return std::nullopt;
        const bool defined = item_.type == Type::Segment ? defineSegment()
            : item_.type == Type::Track ? defineTrack() : defineContainer();
        if (!defined) return std::nullopt;
        node.children = {0, size(program_.children)};
        return std::move(program_);
    }

private:
    bool fail(const QString& message)
    {
        if (error_) *error_ = QStringLiteral("'%1': %2").arg(item_.name(), message);
        return false;
    }

    ProjectItem* find(const QUuid& guid) const
    {
        const auto found = source_.index.byQtGuid.find(guid);
        return found != source_.index.byQtGuid.end() && source_.included.count(found->second) != 0
            ? found->second : nullptr;
    }

    ProjectItem* parentOf(ProjectItem* item) const
    {
        const auto found = source_.index.parentDefinition.find(item);
        return found == source_.index.parentDefinition.end() ? nullptr : found->second;
    }

    TimelineItemResolver resolver() const
    {
        return [this](const QUuid& guid) -> const ProjectItem* {
            const auto found = source_.index.byQtGuid.find(guid);
            return found == source_.index.byQtGuid.end() ? nullptr : found->second;
        };
    }

    // Ticks inside a Segment, where every part shares its clock, and nanoseconds elsewhere.
    std::int64_t position(std::int64_t nanoseconds) const
    {
        return time_.hasClock() ? TimelineCoordinates::nanosecondsToTicks(nanoseconds, time_).value : nanoseconds;
    }

    std::int64_t shortest() const { return std::max<std::int64_t>(1, position(kShortestNanoseconds)); }

    std::optional<HkPackBodyMusicBounds> bounds(const ProjectItem& timeline)
    {
        const auto span = TimelineSemantics::nominalSpanOf(timeline, resolver());
        if (!span) {
            fail(span.validation.message);
            return std::nullopt;
        }
        return HkPackBodyMusicBounds{position(span.content.start), position(span.content.end),
            span.nominal.end > 0 ? std::max(shortest(), position(span.nominal.end)) : 0};
    }

    HkPackBodyMusicClock clock() const
    {
        return {time_.microsecondsPerQuarter, static_cast<std::uint32_t>(time_.numerator),
                static_cast<std::uint32_t>(time_.denominator)};
    }

    // A part names its Segment in every Pack, not only where the Segment is missing, so that all
    // copies of its definition stay identical.
    bool placeInTree()
    {
        auto& node = program_.nodes.front();
        ProjectItem* parent = parentOf(&item_);
        if (!PartLayer::isPart(item_)) {
            if (parent && parent->type != Type::Layer && source_.included.count(parent) != 0
                && plays(*parent, item_, source_.scope))
                node.parent = build::ToPackId(parent->runtimeId());
            return true;
        }
        for (; parent && parent->type == Type::Container; parent = parentOf(parent))
            if (source_.included.count(parent) != 0)
                program_.ancestors.push_back(build::ToPackId(parent->runtimeId()));
        const auto timing = bounds(*parent);
        if (!timing) return false;
        const auto segment = build::ToPackId(parent->runtimeId());
        program_.ancestors.push_back(segment);
        std::reverse(program_.ancestors.begin(), program_.ancestors.end());
        node.parent = program_.ancestors.back();
        program_.isolatedContexts.push_back({segment, *timing, clock(), 0});
        program_.isolatedStems.push_back({0, 0, {0, size(program_.ancestors)}, 0});
        return true;
    }

    // Children are listed once, in the order of their ordinals.
    void setChildren(const std::map<std::uint32_t, const ProjectItem*>& children)
    {
        for (const auto& [ordinal, child] : children) {
            HkPackBodyMusicChild row{};
            row.ordinal = ordinal;
            row.target.kind = kindOf(*child);
            row.target.stableId = build::ToPackId(child->runtimeId());
            program_.children.push_back(row);
            ordinals_.emplace(child, ordinal);
        }
    }

    // The first occurrence of a child in its list or Track also numbers the child.
    void setChildren(const std::vector<std::pair<std::uint32_t, const ProjectItem*>>& occurrences)
    {
        std::map<const ProjectItem*, std::uint32_t> first;
        for (const auto& [ordinal, child] : occurrences) {
            const auto [known, added] = first.emplace(child, ordinal);
            if (!added) known->second = std::min(known->second, ordinal);
        }
        std::map<std::uint32_t, const ProjectItem*> children;
        for (const auto& [child, ordinal] : first) children.emplace(ordinal, child);
        setChildren(children);
    }

    bool defineSegment()
    {
        const auto timing = bounds(item_);
        if (!timing) return false;
        program_.segments.push_back({*timing, clock()});
        std::map<std::uint32_t, const ProjectItem*> parts;
        if (const auto children = source_.index.children.find(&item_); children != source_.index.children.end()) {
            std::uint32_t ordinal = 0;
            for (ProjectItem* child : children->second) {
                if (source_.included.count(child) != 0) parts.emplace(ordinal, child);
                ++ordinal;
            }
        }
        setChildren(parts);
        return true;
    }

    bool defineTrack()
    {
        HkPackBodyMusicTrack track{HK_PACK_MUSIC_ABSENT, {}};
        if (!PartLayer::isPart(item_)) {
            const auto own = bounds(item_);
            if (!own) return false;
            track.ownBounds = 0;
            program_.trackBounds.push_back(*own);
        }
        std::vector<std::pair<std::uint32_t, const ProjectItem*>> occurrences;
        for (const Clip& clip : item_.comp<VTrack>()->clips.items)
            if (const auto* child = find(clip.targetGuid))
                occurrences.emplace_back(clip.stableOccurrenceOrdinal, child);
        setChildren(occurrences);
        for (const Clip& clip : item_.comp<VTrack>()->clips.items) {
            const auto* child = find(clip.targetGuid);
            if (!child) continue;
            const auto guid = clip.runtimeId();
            const auto span = TimelineSemantics::clipSpan(clip, time_);
            const auto start = position(span.start);
            HkPackBodyMusicClip row{};
            row.clipId = build::ToPackId(guid);
            row.guidHigh = guid.high;
            row.guidLow = guid.low;
            row.occurrenceOrdinal = clip.stableOccurrenceOrdinal;
            row.childOrdinal = ordinals_.at(child);
            row.start = start;
            row.duration = std::max(shortest(), position(span.end) - start);
            program_.clips.push_back(row);
        }
        std::sort(program_.clips.begin(), program_.clips.end(), [](const auto& a, const auto& b) {
            return std::pair(std::int64_t{a.start}, std::uint32_t{a.occurrenceOrdinal})
                < std::pair(std::int64_t{b.start}, std::uint32_t{b.occurrenceOrdinal});
        });
        for (std::uint32_t i = 0; i < program_.clips.size(); ++i) program_.clips[i].placementOrdinal = i;
        track.clips = {0, size(program_.clips)};
        program_.tracks.push_back(track);
        return true;
    }

    bool defineContainer()
    {
        const auto& selection = *item_.comp<VSelection>();
        std::vector<std::pair<std::uint32_t, const ProjectItem*>> occurrences;
        for (const SelectionEntry& row : selection.activeRows(source_.scope))
            if (const auto* child = find(row.childGuid))
                occurrences.emplace_back(row.stableOccurrenceOrdinal, child);
        setChildren(occurrences);

        HkPackBodyMusicContainer container{};
        container.queueLoop = passes(1);
        bool defined = false;
        switch (selection.mode) {
        case SelectionMode::Random:
        case SelectionMode::Sequence: defined = defineList(selection, container); break;
        case SelectionMode::Match: defined = defineMatch(selection, container); break;
        case SelectionMode::Blend: defined = defineBlend(selection, container); break;
        }
        if (!defined || !defineRules(selection)) return false;
        container.rows = {0, size(program_.rows)};
        container.axes = {0, size(program_.axes)};
        container.rules = {0, size(program_.rules)};
        program_.containers.push_back(container);
        return true;
    }

    HkPackBodyMusicSelectionRow& addRow(std::uint32_t stableOrdinal, std::uint32_t order, const ProjectItem* child)
    {
        auto& row = program_.rows.emplace_back();
        row = {};
        row.stableRowOrdinal = stableOrdinal;
        row.authoredOrder = order;
        row.childOrdinal = row.occurrenceOrdinal = child ? ordinals_.at(child) : HK_PACK_MUSIC_ABSENT;
        row.frequencyWeight = row.orderWeight = 1;
        row.repeat = passes(1);
        return row;
    }

    bool defineList(const VSelection& selection, HkPackBodyMusicContainer& container)
    {
        const bool queue = selection.isQueue();
        const bool random = selection.mode == SelectionMode::Random;
        const bool rotation = random && (queue || selection.behavior.discipline == RandomDiscipline::Shuffle);
        container.mode = queue ? HK_PACK_MUSIC_MODE_QUEUE : HK_PACK_MUSIC_MODE_SINGLE;
        container.order = random ? HK_PACK_MUSIC_ORDER_RANDOM : HK_PACK_MUSIC_ORDER_SEQUENCE;
        container.discipline = static_cast<std::uint32_t>(
            rotation ? build::RandomDisciplineV1::Rotation : build::RandomDisciplineV1::Draw);
        if (queue) {
            const auto locator = PlayablePropertyAuthoringV1::definitionLocator(item_);
            const auto loop = locator
                ? PlayablePropertyAuthoringV1::readProperty(item_, *locator, 4, source_.scope) : std::nullopt;
            if (!loop) return fail(QStringLiteral("Queue loop count is unavailable"));
            container.queueLoop = passes(static_cast<std::uint32_t>(loop->value.toInteger()));
            container.resumeFromLast = selection.behavior.resumeFromLast ? 1u : 0u;
        } else if (selection.behavior.memoryScope == SelectionMemoryScope::Global) {
            container.memoryScope = static_cast<std::uint32_t>(build::MemoryScopeV1::Global);
        }
        std::uint32_t eligible = 0;
        std::uint32_t order = 0;
        for (const SelectionEntry& entry : selection.activeRows(source_.scope)) {
            const auto position = order++;
            const auto* child = find(entry.childGuid);
            if (!child) continue;
            auto& row = addRow(entry.stableOccurrenceOrdinal, position, child);
            row.occurrenceOrdinal = entry.stableOccurrenceOrdinal;
            const auto weight = static_cast<std::uint32_t>(ContainerBehaviorSemantics::effectiveChildWeight(
                selection, entry.stableOccurrenceOrdinal, source_.scope));
            if (rotation) row.orderWeight = weight;
            else if (random) row.frequencyWeight = weight;
            if (weight != 0) ++eligible;
            if (selection.rowsRepeat()) row.repeat = passes(entry.repeat);
        }
        if (!random || program_.rows.empty()) return true;
        if (selection.behavior.avoidRepeat < 0) return fail(QStringLiteral("Container avoid-repeat is invalid"));
        if (eligible == 0) return fail(QStringLiteral("No available child has a positive weight"));
        container.avoidLastN = std::min(eligible - 1, static_cast<std::uint32_t>(
            ContainerBehaviorSemantics::effectiveAvoidRepeat(selection, source_.scope)));
        return true;
    }

    bool addAxis(const QUuid& guid)
    {
        const auto found = source_.index.byQtGuid.find(guid);
        if (found == source_.index.byQtGuid.end() || found->second->type != Type::Variable)
            return fail(QStringLiteral("A selection Variable is missing"));
        const auto index = size(program_.axes);
        program_.axes.push_back({index, index, build::ToPackId(found->second->runtimeId())});
        return true;
    }

    bool defineMatch(const VSelection& selection, HkPackBodyMusicContainer& container)
    {
        container.mode = HK_PACK_MUSIC_MODE_MATCH;
        container.response = selection.isMatchLive() ? HK_PACK_MUSIC_RESPONSE_LIVE : HK_PACK_MUSIC_RESPONSE_FIXED;
        const auto grid = selection.matchGrid(source_.scope);
        for (const QUuid& axis : grid.axes)
            if (!addAxis(axis)) return false;
        std::uint32_t order = 0;
        for (const auto& source : grid.rows) {
            const auto position = order++;
            const auto* child = find(source.target);
            if (!child && !source.target.isNull()) continue;
            addRow(*source.stableRuleOrdinal, position, child).conditions =
                {size(program_.matchCells), size(program_.axes)};
            for (std::size_t axis = 0; axis < grid.axes.size(); ++axis) {
                HkPackBodyMusicMatchCell cell{static_cast<std::uint32_t>(build::DiscreteCellKindV1::Wildcard), 0};
                if (const auto& label = source.cells[axis]) {
                    const auto* variable = source_.index.byQtGuid.at(grid.axes[axis])->comp<VVariable>();
                    const auto value = GridSemantics::discreteCellValue(*label, variable);
                    if (!value || *value < variable->rangeMin || *value > variable->rangeMax)
                        return fail(QStringLiteral("Row %1 column %2 references a missing or out-of-range Label")
                                        .arg(position + 1).arg(axis + 1));
                    cell = {static_cast<std::uint32_t>(build::DiscreteCellKindV1::Exact), *value};
                }
                program_.matchCells.push_back(cell);
            }
        }
        return true;
    }

    bool defineBlend(const VSelection& selection, HkPackBodyMusicContainer& container)
    {
        const bool live = selection.variableResponse() == VariableResponse::Live;
        container.mode = HK_PACK_MUSIC_MODE_BLEND;
        container.response = live ? HK_PACK_MUSIC_RESPONSE_LIVE : HK_PACK_MUSIC_RESPONSE_FIXED;
        container.blendPlay = selection.isBlendByRegion()
            ? HK_PACK_MUSIC_BLEND_BY_REGION : HK_PACK_MUSIC_BLEND_SIMULTANEOUS;
        container.envelopeFrames = live ? kBlendEnvelopeFrames : 0;
        const auto mixing = selection.mixing(source_.scope);
        for (const auto& row : mixing.rows)
            if (!row.variable.isNull() && !addAxis(row.variable)) return false;
        std::map<const ProjectItem*, std::uint32_t> cells;
        std::uint32_t axis = 0;
        for (const auto& row : mixing.rows) {
            for (const auto& entry : row.children) {
                const auto* child = find(entry.target);
                if (!child) continue;
                const auto [first, added] = cells.emplace(child, size(program_.blendCells));
                if (added) {
                    addRow(ordinals_.at(child), size(program_.rows), child).conditions =
                        {first->second, size(program_.axes)};
                    program_.blendCells.resize(program_.blendCells.size() + program_.axes.size(),
                        {static_cast<std::uint32_t>(build::ContinuousCellKindV1::Unconstrained), 0, 0, 0, 0,
                         HK_PACK_MUSIC_ABSENT, HK_PACK_MUSIC_ABSENT});
                }
                if (row.variable.isNull()) continue;
                const auto curve = addCurve(entry.points, entry.handles, false);
                if (!curve) return fail(QStringLiteral("A blend curve is invalid"));
                program_.blendCells[first->second + axis] = {
                    static_cast<std::uint32_t>(build::ContinuousCellKindV1::Interval),
                    entry.points.front().x, entry.points.back().x, 1, 1, *curve, HK_PACK_MUSIC_ABSENT};
            }
            if (!row.variable.isNull()) ++axis;
        }
        return true;
    }

    std::optional<std::uint32_t> addCurve(const QVector<CurvePointDef>& points,
                                          const QVector<CurveHandlePairDef>& handles, bool falling)
    {
        std::vector<build::CurvePoint> shape;
        std::vector<build::CurveHandlePair> controls;
        for (const auto& point : points) shape.push_back({point.x, falling ? 1 - point.value : point.value});
        for (const auto& handle : handles)
            controls.push_back({handle.h1x, falling ? 1 - handle.h1y : handle.h1y,
                                handle.h2x, falling ? 1 - handle.h2y : handle.h2y});
        build::Curve valid;
        if (shape.size() < 2 || controls.size() + 1 != shape.size()
            || !valid.SetPoints(shape.data(), controls.data(), size(shape)))
            return std::nullopt;
        const auto index = size(program_.curves);
        program_.curves.push_back({index, {size(program_.points), size(shape)},
                                   {size(program_.handles), size(controls)}});
        for (const auto& point : shape) program_.points.push_back({point.x, point.y});
        for (const auto& handle : controls)
            program_.handles.push_back({handle.h1x, handle.h1y, handle.h2x, handle.h2y});
        return index;
    }

    // Studio stores both fades as progress from 0 to 1. A Pack stores gain, so Fade-Out falls.
    bool defineFade(const TransitionFadeDef& source, bool falling, HkPackBodyMusicFade& fade)
    {
        fade = {0, HK_PACK_MUSIC_ABSENT, 0, 0};
        if (source.durationSeconds <= 0) return true;
        if (source.curve.front() != CurvePointDef{0, 0} || source.curve.back() != CurvePointDef{1, 1})
            return fail(unsupported(QStringLiteral("a transition fade that does not run from 0 to 1")));
        const auto curve = addCurve(source.curve, source.handles, falling);
        if (!curve) return fail(QStringLiteral("A transition fade curve is invalid"));
        const auto nanoseconds = [](float seconds) {
            return std::llround(static_cast<double>(seconds) * TimelineCoordinates::kNanosecondsPerSecond);
        };
        fade = {1, *curve, nanoseconds(source.offsetSeconds),
                static_cast<std::uint64_t>(nanoseconds(source.durationSeconds))};
        return true;
    }

    // An endpoint the list does not play here can never match, so its rule is left out.
    bool defineEndpoint(const TransitionEndpoint& source, HkPackBodyMusicEndpoint& endpoint) const
    {
        endpoint = {source.isNone() ? HK_PACK_MUSIC_ENDPOINT_NONE : HK_PACK_MUSIC_ENDPOINT_ANY, HK_PACK_MUSIC_ABSENT};
        if (!source.isChild()) return true;
        const auto child = ordinals_.find(find(source.child));
        if (child == ordinals_.end()) return false;
        endpoint = {HK_PACK_MUSIC_ENDPOINT_CHILD, child->second};
        return true;
    }

    // The engine knows the default rules of both layers, so an untouched table is not written.
    bool defineRules(const VSelection& selection)
    {
        if (!TransitionSemantics::applies(selection) || selection.transitions == canonicalTransitionTable())
            return true;
        const auto& rules = selection.transitions.rules;
        for (std::uint32_t i = 0; i < rules.size(); ++i) {
            HkPackBodyMusicRule rule{};
            if (!defineEndpoint(rules[i].source, rule.from) || !defineEndpoint(rules[i].target, rule.to)) continue;
            const auto effective = TransitionSemantics::effectiveRule(selection, rules[i]);
            rule.stableRuleOrdinal = i;
            rule.exitAt = static_cast<std::uint32_t>(effective.exitAt.value);
            rule.enterAt = static_cast<std::uint32_t>(effective.enterAt.value);
            rule.whenLate = static_cast<std::uint32_t>(effective.whenLate.value);
            rule.postExit = effective.postExit.value ? 1u : 0u;
            rule.preEntry = effective.preEntry.value ? 1u : 0u;
            if (!defineFade(effective.fadeOut.value, true, rule.fadeOut)
                || !defineFade(effective.fadeIn.value, false, rule.fadeIn)) return false;
            program_.rules.push_back(rule);
        }
        return true;
    }

    ProjectItem& item_;
    const Source& source_;
    QString* error_;
    const SegmentTimeSpec time_;
    std::map<const ProjectItem*, std::uint32_t> ordinals_;
    Program program_;
};

static_assert(static_cast<unsigned>(TransitionExitAt::Immediate) == HK_PACK_MUSIC_EXIT_IMMEDIATE);
static_assert(static_cast<unsigned>(TransitionExitAt::NextBeat) == HK_PACK_MUSIC_EXIT_NEXT_BEAT);
static_assert(static_cast<unsigned>(TransitionExitAt::NextMeasure) == HK_PACK_MUSIC_EXIT_NEXT_MEASURE);
static_assert(static_cast<unsigned>(TransitionExitAt::ExitPoint) == HK_PACK_MUSIC_EXIT_POINT);
static_assert(static_cast<unsigned>(TransitionEnterAt::EntryPoint) == HK_PACK_MUSIC_ENTER_ENTRY_POINT);
static_assert(static_cast<unsigned>(TransitionEnterAt::SamePosition) == HK_PACK_MUSIC_ENTER_SAME_POSITION);
static_assert(static_cast<unsigned>(TransitionWhenLate::Postpone) == HK_PACK_MUSIC_LATE_POSTPONE);
static_assert(static_cast<unsigned>(TransitionWhenLate::StayOnTime) == HK_PACK_MUSIC_LATE_STAY_ON_TIME);

}

std::optional<QString> limitation(const ProjectItem& item, const Source& source)
{
    if (const auto* selection = item.comp<VSelection>(); selection && selection->rowsRepeat() && !selection->isQueue()) {
        const auto rows = selection->activeRows(source.scope);
        if (std::any_of(rows.begin(), rows.end(), [](const SelectionEntry& row) { return row.repeat != 1; }))
            return QStringLiteral("'%1': %2").arg(item.name(),
                unsupported(QStringLiteral("Repeat on a Container that plays a single child")));
    }
    const ProjectItem* parent = item.parent();
    if (PartLayer::isPart(item) && parent->type == Type::Container && !plays(*parent, item, source.scope))
        return QStringLiteral("'%1': The engine cannot play it on its own yet, because '%2' does not use it on this platform")
            .arg(item.name(), parent->name());
    return std::nullopt;
}

std::optional<QString> quantizeLimitation(const ProjectItem& reference, QuantizeTiming timing)
{
    const auto* segment = reference.comp<VSegment>();
    const auto custom = [](const Marker& marker) { return marker.kind == MarkerKind::Custom; };
    if (timing != QuantizeTiming::NextMarker || !segment
        || std::none_of(segment->markers.items.begin(), segment->markers.items.end(), custom))
        return std::nullopt;
    return unsupported(QStringLiteral("Next Marker on custom Markers ('%1')").arg(reference.name()));
}

bool isSupported(ProjectItem& item, const Source& source)
{
    if (item.type == Type::Layer || item.type == Type::Sound) return true;
    return !limitation(item, source) && define(item, source, nullptr);
}

bool isConnected(const ProjectItem& item, const Source& source)
{
    for (const ProjectItem* child = &item; PartLayer::isPart(*child); child = child->parent())
        if (source.included.count(child->parent()) == 0 || !plays(*child->parent(), *child, source.scope))
            return false;
    return true;
}

std::optional<build::MusicProgram> define(ProjectItem& item, const Source& source, QString* error)
{
    return Builder(item, source, error).build();
}

}
