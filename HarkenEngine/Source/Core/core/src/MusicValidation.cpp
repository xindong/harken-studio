#include "harken/core/MusicProgramCodec.h"
#include "harken/core/detail/MusicFingerprint.h"

#include <algorithm>
#include <cmath>
#include <tuple>

namespace harken::music {
namespace {

using Status = WorldInstallStatus;
using Property = playableproperties::ContentPropertyKindV1;

bool Valid(const PlayableRefV1& ref) noexcept {
    return ref.kind <= PlayableKindV1::Segment && ref.reserved == 0 && ref.stableId != Id{} &&
           ref.expectedProgramSemanticFingerprint != 0 && ref.contentRevision != 0;
}
bool Same(const PlayableRefV1& a, const PlayableRefV1& b) noexcept {
    return a.kind == b.kind && a.stableId == b.stableId && !a.reserved && !b.reserved &&
        a.expectedProgramSemanticFingerprint == b.expectedProgramSemanticFingerprint &&
        a.contentRevision == b.contentRevision && a.routeStableId == b.routeStableId &&
        a.compatibilityFingerprint == b.compatibilityFingerprint;
}
bool Valid(const Clock& c) noexcept {
    return c.microsPerQuarter > 0 && c.numerator && c.denominator && 3840 % c.denominator == 0;
}
bool Valid(const Bounds& b) noexcept {
    return b.contentStart <= b.contentEnd && b.exit >= 0 &&
        (b.contentStart >= 0 || std::max(b.exit, b.contentEnd) <= INT64_MAX + b.contentStart);
}
bool Valid(Count count) noexcept {
    return (count.infinite == 1 && count.total == 0) || (!count.infinite && count.total != 0);
}

template<class T> struct Usage {
    RowsView<T> rows;
    std::vector<std::uint8_t> used;
    Usage(RowsView<T> source, detail::PackDecodeCharge& charge) : rows(source) {
        detail::DecodeResize(used, rows.size(), charge);
    }
    bool Mark(Range slice, bool shared = false) noexcept {
        if (!slice.Fits(rows.size())) return false;
        for (std::size_t i = 0; i < slice.count; ++i) {
            auto& flag = used[slice.first + i];
            if (!shared && flag) return false;
            flag = 1;
        }
        return true;
    }
    bool Mark(U32 index, bool shared = false) noexcept { return Mark({index, 1}, shared); }
    bool Complete() const noexcept { return std::find(used.begin(), used.end(), 0) == used.end(); }
};
template<class... Rows> bool Complete(const Rows&... rows) noexcept { return (rows.Complete() && ...); }

template<class Rows, class F>
bool Unique(const Rows& rows, F key, const detail::PackDecodeBudget& budget) {
    if (rows.size() < 2) return true;
    using Key = decltype(key(rows.front()));
    std::vector<Key> values;
    detail::PackDecodeCharge charge(budget);
    detail::DecodeReserve(values, rows.size(), charge);
    for (const auto& row : rows) values.push_back(key(row));
    std::sort(values.begin(), values.end());
    return std::adjacent_find(values.begin(), values.end()) == values.end();
}

bool ValidateCurve(const MusicProgramView& v, const GainCurve& curve) noexcept {
    if (curve.points.count < 2 || curve.handles.count != curve.points.count - 1 ||
        !curve.points.Fits(v.points.size()) || !curve.handles.Fits(v.handles.size())) return false;
    const auto points = v.points.subspan(curve.points.first, curve.points.count);
    const auto handles = v.handles.subspan(curve.handles.first, curve.handles.count);
    for (U32 i = 0; i < points.size(); ++i) {
        const auto& p = points[i];
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || p.y < 0 || p.y > 1) return false;
        if (i == 0) continue;
        const auto left = points[i - 1].x;
        const auto& h = handles[i - 1];
        if (!(left < p.x && left <= h.h1x && h.h1x <= p.x && left <= h.h2x && h.h2x <= p.x &&
              0 <= h.h1y && h.h1y <= 1 && 0 <= h.h2y && h.h2y <= 1)) return false;
    }
    return true;
}

bool ValidFade(const Fade& fade, bool incoming, const MusicProgramView& view,
               Usage<GainCurve>& curves) noexcept {
    if (!fade.enabled) return fade.durationNs == 0 && fade.offsetNs == 0 && fade.curve == absent;
    if (fade.enabled != 1 || fade.durationNs > INT64_MAX ||
        fade.offsetNs > INT64_MAX - static_cast<I64>(fade.durationNs)) return false;
    if (fade.curve == absent) return true;
    if (!curves.Mark(fade.curve, true)) return false;
    const auto points = view.curves[fade.curve].points;
    const auto& a = view.points[points.first];
    const auto& b = view.points[points.first + points.count - 1];
    return a.x == 0 && b.x == 1 && a.y == (incoming ? 0 : 1) && b.y == (incoming ? 1 : 0);
}

bool CheckRules(const MusicProgramView& view, const Node& node, const Container& c,
                Usage<GainCurve>& curves, const detail::PackDecodeBudget& budget) {
    if (!c.rules.count) return true;
    if (c.mode != Mode::Queue && !(c.mode == Mode::Match && c.response == Response::Live))
        return false;
    const auto valid = [&](Endpoint e) {
        return e.kind == EndpointKind::Child ? FindChild(view, node, e.childOrdinal) != nullptr :
               (e.kind == EndpointKind::Any || e.kind == EndpointKind::None) && e.childOrdinal == absent;
    };
    const auto rules = view.Rules(c);
    bool fallback = false;
    for (const auto& rule : rules) {
        if (rule.stableRuleOrdinal == absent || !valid(rule.from) || !valid(rule.to) ||
            (rule.from.kind == EndpointKind::None && rule.to.kind == EndpointKind::None) ||
            rule.exitAt > ExitAt::ExitPoint || rule.enterAt > EnterAt::SamePosition ||
            rule.whenLate > Late::StayOnTime || rule.postExit > 1 || rule.preEntry > 1 ||
            (c.mode == Mode::Queue && (rule.enterAt != EnterAt::EntryPoint ||
                rule.exitAt != (rule.from.kind == EndpointKind::None ? ExitAt::Immediate : ExitAt::ExitPoint))) ||
            !ValidFade(rule.fadeOut, false, view, curves) || !ValidFade(rule.fadeIn, true, view, curves)) return false;
        fallback |= rule.from.kind == EndpointKind::Any && rule.to.kind == EndpointKind::Any;
    }
    return fallback && Unique(rules, [](const Rule& r) { return r.stableRuleOrdinal; }, budget) &&
        Unique(rules, [](const Rule& r) {
            return std::tuple(r.from.kind, r.from.childOrdinal, r.to.kind, r.to.childOrdinal);
        }, budget);
}

bool CheckSettings(const Container& c) noexcept {
    if (c.mode > Mode::Blend || c.order > Order::Random || c.response > Response::Live ||
        c.blendPlay > BlendPlay::ByRegion || c.discipline > RandomDisciplineV1::Rotation ||
        c.memoryScope > MemoryScopeV1::Global || c.sequenceEnd > SequenceEndPolicyV1::StopAtEnd ||
        c.retrigger != RetriggerPolicyV1::CreateNewInstance || c.reset != ResetPolicyV1::ExplicitTypedResetOnly ||
        c.resumeFromLast > 1 || !Valid(c.queueLoop) ||
        (c.mode != Mode::Queue && (c.queueLoop.total != 1 || c.resumeFromLast))) return false;
    // V22 reacts to timestamped writes. The V21 polling period has no equivalent here.
    if (c.evaluationPeriodFrames) return false;
    if (c.mode == Mode::Blend) {
        if (c.normalization > 1 || c.envelopeFrames == 1 ||
            (c.response == Response::Fixed && c.envelopeFrames) ||
            (!c.maxActiveRows && c.maxLiveRows) || c.maxLiveRows < c.maxActiveRows) return false;
    } else if (c.blendPlay != BlendPlay::Simultaneous || c.normalization || c.envelopeFrames ||
               c.maxActiveRows || c.maxLiveRows) return false;
    if (c.mode == Mode::Match || c.mode == Mode::Blend)
        return c.order == Order::Sequence && c.memoryScope == MemoryScopeV1::Emitter &&
            c.discipline == RandomDisciplineV1::Draw && !c.initialCursor && !c.avoidLastN &&
            c.sequenceEnd == SequenceEndPolicyV1::Wrap;
    if (c.axes.count || c.response != Response::Fixed) return false;
    if (c.order == Order::Random)
        return !c.initialCursor && c.sequenceEnd == SequenceEndPolicyV1::Wrap;
    return c.discipline == RandomDisciplineV1::Draw && !c.avoidLastN &&
        (!c.initialCursor || c.initialCursor < c.rows.count) &&
        (c.mode == Mode::Single || c.sequenceEnd == SequenceEndPolicyV1::Wrap);
}

bool CheckContainer(const Container& c, const MusicProgramView& view, const Node& node,
                    const detail::PackDecodeBudget& budget) {
    if (!CheckSettings(c)) return false;
    const auto axes = view.axes.subspan(c.axes.first, c.axes.count);
    for (U32 i = 0; i < axes.size(); ++i) {
        if (axes[i].variable == Id{} || axes[i].stableAxisOrdinal == absent ||
            axes[i].columnOrder != i) return false;
    }
    if (!Unique(axes, [](const Axis& axis) { return axis.stableAxisOrdinal; }, budget) ||
        !Unique(axes, [](const Axis& axis) { return axis.variable; }, budget)) return false;
    const auto rows = view.Rows(c);
    const bool draw = c.order == Order::Random && c.discipline == RandomDisciplineV1::Draw;
    const bool rotation = c.order == Order::Random && c.discipline == RandomDisciplineV1::Rotation;
    // Inactive weights may be zero-filled or left at the native unit default.
    // An authored bias must belong to the selected random discipline.
    U32 eligible = 0;
    // A zero pair delegates sizing to the installed tree. Explicit declarations
    // count unique children, including the ones started silently in Simultaneous.
    detail::PackDecodeCharge charge(budget);
    std::vector<std::uint8_t> mapped;
    if (c.maxActiveRows && c.maxActiveRows < node.children.count) {
        if (c.blendPlay == BlendPlay::Simultaneous) return false;
        detail::DecodeResize(mapped, node.children.count, charge);
    }
    U32 distinct = 0;
    for (U32 i = 0; i < rows.size(); ++i) {
        const auto& row = rows[i];
        const auto* child = FindChild(view, node, row.childOrdinal);
        if (row.stableRowOrdinal == absent || (i && rows[i - 1].authoredOrder >= row.authoredOrder) ||
            row.stopPolicy != QueueStopPolicyV1::AdvanceQueue || !Valid(row.repeat) ||
            (!draw && row.frequencyWeight > 1) || (!rotation && row.orderWeight > 1) ||
            (rotation && !row.orderWeight) ||
            (c.mode != Mode::Queue && row.repeat.total != 1) ||
            (row.childOrdinal == absent && c.mode != Mode::Match) ||
            (row.childOrdinal == absent) != (row.occurrenceOrdinal == absent) ||
            (row.childOrdinal != absent && !child) ||
            row.conditions.count != c.axes.count) return false;
        if (rotation || (draw && row.frequencyWeight)) ++eligible;
        if (!mapped.empty()) {
            auto& seen = mapped[child - view.Children(node).data()];
            if (!seen && ++distinct > c.maxActiveRows) return false;
            seen = 1;
        }
    }
    if (c.order == Order::Random && (c.avoidLastN || !rows.empty()) && c.avoidLastN >= eligible)
        return false;
    return Unique(rows, [](const auto& row) { return row.stableRowOrdinal; }, budget);
}

Property PropertyKind(PlayableKindV1 kind) noexcept {
    return static_cast<Property>(static_cast<U32>(kind) + 1);
}

bool ValidateRows(const ContainerWorldInstallViewV1& world, const MusicProgramView& v,
                  const detail::PackDecodeBudget& budget) {
    if (world.trackScheduleCount || world.segmentScheduleCount || world.containerCount ||
        world.transitionCount || v.nodes.size() > kHardPlayablePropertyProgramCapacity ||
        v.clips.size() > world.playableOccurrenceCount ||
        v.isolatedStems.size() > v.nodes.size() || v.isolatedContexts.size() > v.isolatedStems.size() ||
        v.ancestors.size() > kHardPlayablePropertyChildRowCapacity ||
        v.trackBounds.size() > v.tracks.size() || v.curves.size() > v.handles.size() ||
        v.curves.size() > v.points.size() || v.handles.size() != v.points.size() - v.curves.size() ||
        world.playablePropertyCount > kHardPlayablePropertyProgramCapacity ||
        world.playableOccurrenceCount > kHardPlayableOccurrencePropertyCapacity ||
        (world.playablePropertyCount && !world.playableProperties) ||
        (world.playableOccurrenceCount && !world.playableOccurrences)) return false;
    detail::PackDecodeCharge charge(budget);
    Usage children(v.children, charge);
    Usage segments(v.segments, charge);
    Usage tracks(v.tracks, charge);
    Usage bounds(v.trackBounds, charge);
    Usage clips(v.clips, charge);
    Usage containers(v.containers, charge);
    Usage rows(v.rows, charge);
    Usage axes(v.axes, charge);
    Usage matchCells(v.matchCells, charge);
    Usage blendCells(v.blendCells, charge);
    Usage rules(v.rules, charge);
    Usage curves(v.curves, charge);
    Usage points(v.points, charge);
    Usage handles(v.handles, charge);
    Usage contexts(v.isolatedContexts, charge);
    Usage ancestors(v.ancestors, charge);
    Usage occurrences(RowsView<PlayableOccurrencePropertyViewV1>{
        world.playableOccurrences, world.playableOccurrenceCount}, charge);
    if (!v.curveFingerprints.empty() && v.curveFingerprints.size() != v.curves.size()) return false;
    std::vector<U64> curveFingerprints;
    detail::DecodeResize(curveFingerprints, v.curves.size(), charge);
    for (std::size_t i = 0; i < v.curves.size(); ++i) {
        const auto& curve = v.curves[i];
        if (curve.stableOrdinal == absent || !points.Mark(curve.points) || !handles.Mark(curve.handles) ||
            !ValidateCurve(v, curve)) return false;
        const auto value = indexed::Curve(v, static_cast<U32>(i));
        if (!value || (!v.curveFingerprints.empty() && v.curveFingerprints[i] != value)) return false;
        curveFingerprints[i] = value;
    }
    if (!Unique(v.curves, [](const auto& curve) { return curve.stableOrdinal; }, budget)) return false;
    for (const auto& cell : v.matchCells)
        if (cell.kind > DiscreteCellKindV1::Wildcard ||
            (cell.kind == DiscreteCellKindV1::Wildcard && cell.exact != 0)) return false;
    for (const auto& b : v.blendCells)
        if (b.kind > ContinuousCellKindV1::Interval || !std::isfinite(b.lower) ||
            !std::isfinite(b.upper) || b.lower > b.upper ||
            (b.kind == ContinuousCellKindV1::Unconstrained &&
             (b.lower != 0 || b.upper != 0 || b.lowerInclusive || b.upperInclusive ||
              b.leftCurve != absent || b.rightCurve != absent)) ||
            b.lowerInclusive > 1 || b.upperInclusive > 1 ||
            (b.leftCurve != absent && !curves.Mark(b.leftCurve, true)) ||
            (b.rightCurve != absent && !curves.Mark(b.rightCurve, true))) return false;
    for (std::size_t i = 0; i < v.nodes.size(); ++i) {
        const auto& n = v.nodes[i];
        if (!Valid(n.self) || n.self.kind == PlayableKindV1::Sound || !n.programFingerprint ||
            n.parent == n.self.stableId || (i && v.nodes[i - 1].self.stableId >= n.self.stableId) ||
            !children.Mark(n.children)) return false;
    }
    std::size_t definitions = 0;
    for (U32 i = 0; i < world.playablePropertyCount; ++i) {
        const auto& row = world.playableProperties[i];
        if (row.contentPropertyKind == Property::Layer || row.contentPropertyKind == Property::Sound) continue;
        ++definitions;
        const auto* node = FindNode(v, row.stableId);
        if (!node || PropertyKind(node->self.kind) != row.contentPropertyKind ||
            node->self.expectedProgramSemanticFingerprint != row.programSemanticFingerprint ||
            node->self.contentRevision != row.contentRevision || node->self.routeStableId != row.routeStableId ||
            node->self.compatibilityFingerprint != row.compatibilityFingerprint) return false;
    }
    if (definitions != v.nodes.size()) return false;
    for (const auto& n : v.nodes) {
        const auto direct = v.Children(n);
        if (!Unique(direct, [](const Child& c) { return c.target.stableId; }, budget)) return false;
        for (U32 i = 0; i < direct.size(); ++i) {
            const auto& child = direct[i];
            if (child.ordinal == absent || (i && direct[i - 1].ordinal >= child.ordinal) ||
                !Valid(child.target) || child.target.stableId == n.self.stableId ||
                (child.target.kind == PlayableKindV1::Sound) != (child.expectedMusicFingerprint == 0))
                return false;
            if (const auto* local = FindNode(v, child.target.stableId)) {
                if (local->parent != n.self.stableId || !Same(local->self, child.target) ||
                    local->programFingerprint != child.expectedMusicFingerprint) return false;
            }
            if (n.self.kind == PlayableKindV1::Segment && child.target.kind != PlayableKindV1::Track &&
                child.target.kind != PlayableKindV1::Container) return false;
            if (n.self.kind == PlayableKindV1::Track && child.target.kind == PlayableKindV1::Track)
                return false;
        }
        const auto occur = [&](U32 childOrdinal, U32 occurrenceOrdinal, bool shared) {
            const auto* child = FindChild(v, n, childOrdinal);
            if (!child || occurrenceOrdinal == absent) return false;
            const auto key = std::tuple(PropertyKind(n.self.kind), n.self.stableId, occurrenceOrdinal);
            const auto keyOf = [](const auto& row) {
                return std::tuple(row.parentKind, row.parentStableId, row.stableOccurrenceOrdinal);
            };
            const auto input = occurrences.rows;
            const auto row = std::lower_bound(input.begin(), input.end(), key,
                [&](const auto& r, const auto& k) { return keyOf(r) < k; });
            return row != input.end() && keyOf(*row) == key &&
                row->parentProgramSemanticFingerprint == n.self.expectedProgramSemanticFingerprint &&
                Same(row->childPlayable, child->target) &&
                occurrences.Mark(static_cast<U32>(row - input.begin()), shared);
        };
        if (n.self.kind == PlayableKindV1::Segment) {
            if (!segments.Mark(n.detail) || !Valid(v.segments[n.detail].ticks) ||
                !Valid(v.segments[n.detail].clock)) return false;
        } else if (n.self.kind == PlayableKindV1::Track) {
            if (!tracks.Mark(n.detail)) return false;
            const auto& track = v.tracks[n.detail];
            if (track.ownBounds != absent && (!bounds.Mark(track.ownBounds) ||
                !Valid(v.trackBounds[track.ownBounds]))) return false;
            if (!clips.Mark(track.clips)) return false;
            const auto content = v.Clips(track);
            if (!Unique(content, [](const Clip& clip) { return clip.clipId; }, budget) ||
                !Unique(content, [](const Clip& clip) { return clip.placementOrdinal; }, budget)) return false;
            for (const auto& clip : content)
                if (clip.clipId == Id{} || clip.placementOrdinal == absent || clip.duration <= 0 ||
                    clip.start > INT64_MAX - clip.duration || clip.fadeIn < 0 || clip.fadeOut < 0 ||
                    clip.fadeIn > clip.duration || clip.fadeOut > clip.duration ||
                    !occur(clip.childOrdinal, clip.occurrenceOrdinal, false)) return false;
        } else {
            if (!containers.Mark(n.detail)) return false;
            const auto& c = v.containers[n.detail];
            if (!rows.Mark(c.rows) || !axes.Mark(c.axes) || !rules.Mark(c.rules) ||
                !CheckContainer(c, v, n, budget) || !CheckRules(v, n, c, curves, budget)) return false;
            for (const auto& row : v.Rows(c)) {
                if (row.childOrdinal != absent && !occur(row.childOrdinal, row.occurrenceOrdinal, true))
                    return false;
                if (c.mode == Mode::Match && !matchCells.Mark(row.conditions)) return false;
                if (c.mode == Mode::Blend && !blendCells.Mark(row.conditions)) return false;
            }
        }
        if (n.programFingerprint != indexed::Program(v, n, curveFingerprints)) return false;
    }
    for (U32 i = 0; i < v.isolatedContexts.size(); ++i) {
        const auto& context = v.isolatedContexts[i];
        if (context.segmentId == Id{} || !Valid(context.clock) || !Valid(context.ticks) ||
            !context.timingFingerprint || context.timingFingerprint != ComputeTimingFingerprint(context) ||
            (i && v.isolatedContexts[i - 1].segmentId >= context.segmentId)) return false;
    }
    // Shared ancestor slices still require independent property evidence for
    // each bound node. Bound the total visits before traversing any long chain.
    U64 proofRows = 0;
    for (const auto& binding : v.isolatedStems) {
        proofRows += binding.ancestorChain.count;
        if (proofRows > kHardPlayablePropertyChildRowCapacity) return false;
    }
    for (U32 i = 0; i < v.isolatedStems.size(); ++i) {
        const auto& b = v.isolatedStems[i];
        if (b.node >= v.nodes.size() || v.nodes[b.node].self.kind == PlayableKindV1::Segment ||
            (i && v.isolatedStems[i - 1].node >= b.node) || !contexts.Mark(b.segmentContext, true) ||
            !b.ancestorChain.count || !ancestors.Mark(b.ancestorChain, true)) return false;
        const auto& ctx = v.isolatedContexts[b.segmentContext];
        const auto chain = v.ancestors.subspan(b.ancestorChain.first, b.ancestorChain.count);
        if (b.effectiveTimingFingerprint != ctx.timingFingerprint || chain.front() != ctx.segmentId ||
            chain.back() != v.nodes[b.node].parent || !Unique(chain, [](Id id) { return id; }, budget))
            return false;
        for (const auto id : chain) if (id == Id{} || id == v.nodes[b.node].self.stableId) return false;
    }
    return Complete(children, segments, tracks, bounds, clips, containers, rows, axes, matchCells,
                    blendCells, rules, curves, points, handles, contexts, ancestors, occurrences);
}

} // namespace

WorldInstallStatus ValidateMusicLocal(const ContainerWorldInstallViewV1& world,
                                      const detail::PackDecodeBudget& budget) noexcept {
    if (world.sourceBodyVintage != kCurrentWorldBodyVintageV22)
        return world.musicProgram ? Status::InvalidFormat : Status::Ok;
    try {
        return world.musicProgram && ValidateRows(world, *world.musicProgram, budget)
            ? Status::Ok : Status::InvalidWorld;
    } catch (const std::bad_alloc&) {
        return Status::Capacity;
    } catch (...) {
        return Status::InvalidWorld;
    }
}

} // namespace harken::music
