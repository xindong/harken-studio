#include "harken/core/MusicProgram.h"

#include "harken/core/MediaContentRevision.h"
#include "harken/core/detail/MusicFingerprint.h"
#include "harken/core/detail/MusicGain.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <type_traits>

namespace harken::music {
namespace {

struct Digest {
    MediaContentRevisionHasherV1 hash;
    explicit Digest(const char* domain) noexcept : hash(domain, std::strlen(domain) + 1) {}

    void Add(U32 v) noexcept { hash.AddU32(v); }
    void Add(U64 v) noexcept { hash.AddU64(v); }
    void Add(I64 v) noexcept { hash.AddU64(std::bit_cast<U64>(v)); }
    void Add(std::int32_t v) noexcept { hash.AddU32(std::bit_cast<U32>(v)); }
    void Add(float v) noexcept { hash.AddU32(std::bit_cast<U32>(v)); }
    void Add(Id v) noexcept {
        const auto bytes = ObjectIdBytes(v);
        hash.AddBytes(bytes.data(), bytes.size());
    }
    template<class T> requires std::is_enum_v<T>
    void Add(T v) noexcept { Add(static_cast<U32>(v)); }
    template<class... T> void operator()(const T&... values) noexcept { (Add(values), ...); }
    void Add(const Clock& v) noexcept { (*this)(v.microsPerQuarter, v.numerator, v.denominator); }
    void Add(const Bounds& v) noexcept { (*this)(v.contentStart, v.contentEnd, v.exit); }
    void Add(const Count& v) noexcept { (*this)(v.total, v.infinite); }
    void Add(const PlayableRefV1& v) noexcept {
        (*this)(v.kind, v.stableId, v.expectedProgramSemanticFingerprint, v.contentRevision,
                v.routeStableId, v.compatibilityFingerprint);
    }
    U64 Finish() const noexcept { return hash.Finish(); }
};

struct CurveReader {
    RowsView<U64> table{};
    U32 last = absent;
    U64 value = 0;

    bool Add(Digest& digest, const MusicProgramView& view, U32 index) noexcept {
        if (index == absent) {
            digest(absent);
            return true;
        }
        if (index >= view.curves.size()) return false;
        if (last != index) {
            if (!table.empty() && table.size() != view.curves.size()) return false;
            value = table.empty() ? indexed::Curve(view, index) : table[index];
            last = index;
        }
        if (!value) return false;
        digest(U32{0}, value);
        return true;
    }
};

U64 RuleFingerprint(const MusicProgramView& view, const Rule& rule, CurveReader& curves) noexcept {
    Digest h("Harken.Music.Rule.1");
    h(rule.stableRuleOrdinal, rule.from.kind, rule.from.childOrdinal, rule.to.kind, rule.to.childOrdinal,
      rule.exitAt, rule.enterAt, rule.whenLate, rule.postExit, rule.preEntry);
    for (const auto* fade : {&rule.fadeOut, &rule.fadeIn}) {
        h(fade->enabled, fade->offsetNs, fade->durationNs);
        if (!curves.Add(h, view, fade->curve)) return 0;
    }
    return h.Finish();
}

bool HashSelection(Digest& h, const MusicProgramView& view, const Container& c, CurveReader& curves) noexcept {
    if (!c.axes.Fits(view.axes.size()) || !c.rows.Fits(view.rows.size())) return false;
    h(c.mode, c.order, c.response, c.blendPlay, c.discipline, c.memoryScope, c.sequenceEnd,
      c.retrigger, c.reset, c.avoidLastN, c.initialCursor, c.resumeFromLast, c.queueLoop,
      c.normalization, c.evaluationPeriodFrames, c.envelopeFrames, c.maxActiveRows,
      c.maxLiveRows, c.axes.count, c.rows.count);
    for (const auto& a : view.axes.subspan(c.axes.first, c.axes.count))
        h(a.stableAxisOrdinal, a.columnOrder, a.variable);
    for (const auto& r : view.Rows(c)) {
        h(r.stableRowOrdinal, r.authoredOrder, r.childOrdinal, r.occurrenceOrdinal, r.frequencyWeight,
          r.orderWeight, r.stopPolicy, r.repeat, r.conditions.count);
        if (c.mode == Mode::Match) {
            if (!r.conditions.Fits(view.matchCells.size())) return false;
            for (const auto& m : view.matchCells.subspan(r.conditions.first, r.conditions.count))
                h(m.kind, m.exact);
        } else if (c.mode == Mode::Blend) {
            if (!r.conditions.Fits(view.blendCells.size())) return false;
            for (const auto& b : view.blendCells.subspan(r.conditions.first, r.conditions.count)) {
                h(b.kind, b.lower, b.upper, b.lowerInclusive, b.upperInclusive);
                if (!curves.Add(h, view, b.leftCurve) || !curves.Add(h, view, b.rightCurve)) return false;
            }
        }
    }
    return true;
}

constexpr Rule kParagraphDefault{};
constexpr Rule kStemDefault{absent, {}, {}, ExitAt::NextBeat, EnterAt::SamePosition};

} // namespace

U64 indexed::Curve(const MusicProgramView& view, U32 index) noexcept {
    if (index >= view.curves.size()) return 0;
    const auto& curve = view.curves[index];
    if (!curve.points.Fits(view.points.size()) || !curve.handles.Fits(view.handles.size())) return 0;
    Digest digest("Harken.Music.GainCurve.1");
    digest(curve.points.count, curve.handles.count);
    for (const auto& p : view.points.subspan(curve.points.first, curve.points.count)) digest(p.x, p.y);
    for (const auto& h : view.handles.subspan(curve.handles.first, curve.handles.count))
        digest(h.h1x, h.h1y, h.h2x, h.h2y);
    return digest.Finish();
}

const Node* FindNode(const MusicProgramView& view, Id id) noexcept {
    const auto it = std::lower_bound(view.nodes.begin(), view.nodes.end(), id,
        [](const Node& n, Id key) { return n.self.stableId < key; });
    return it != view.nodes.end() && it->self.stableId == id ? &*it : nullptr;
}

const Child* FindChild(const MusicProgramView& view, const Node& node, U32 ordinal) noexcept {
    if (ordinal == absent || !node.children.Fits(view.children.size())) return nullptr;
    const auto children = view.Children(node);
    const auto it = std::lower_bound(children.begin(), children.end(), ordinal,
        [](const Child& child, U32 key) { return child.ordinal < key; });
    return it != children.end() && it->ordinal == ordinal ? &*it : nullptr;
}

bool EvaluateMusicCurve(const MusicProgramView& view, U32 curveIndex, float x, float& y) noexcept {
    if (curveIndex >= view.curves.size() || !std::isfinite(x)) return false;
    const auto& curve = view.curves[curveIndex];
    if (curve.points.count < 2 || curve.handles.count != curve.points.count - 1 ||
        !curve.points.Fits(view.points.size()) || !curve.handles.Fits(view.handles.size())) return false;
    const auto points = view.points.subspan(curve.points.first, curve.points.count);
    const auto handles = view.handles.subspan(curve.handles.first, curve.handles.count);
    // Search only interior knots. The first and last segment clamp outside
    // the authored domain exactly as the existing parameter evaluator does.
    const auto end = std::lower_bound(points.begin() + 1, points.end() - 1, x,
        [](const CurvePoint& p, float value) { return p.x < value; });
    const auto i = end - points.begin() - 1;
    Curve segment{};
    if (!segment.SetPoints(points.data() + i, handles.data() + i, 2)) return false;
    y = segment.Eval(x);
    return std::isfinite(y);
}

U64 ComputeTimingFingerprint(const SegmentContext& context) noexcept {
    Digest h("Harken.Music.Timing.1");
    h(context.segmentId, context.ticks, context.clock);
    return h.Finish();
}

DefinitionIdentity DefinitionAt(const MusicProgramView& view, U32 index) noexcept {
    if (index >= view.nodes.size()) return {};
    const auto& node = view.nodes[index];
    DefinitionIdentity result{node.self.stableId, node.programFingerprint};
    const auto it = std::lower_bound(view.isolatedStems.begin(), view.isolatedStems.end(), index,
        [](const auto& b, U32 i) { return b.node < i; });
    if (it != view.isolatedStems.end() && it->node == index) {
        if (it->segmentContext >= view.isolatedContexts.size() || !it->ancestorChain.Fits(view.ancestors.size()))
            return {};
        Digest h("Harken.Music.Stem.1");
        h(view.isolatedContexts[it->segmentContext].segmentId, it->effectiveTimingFingerprint,
          it->ancestorChain.count);
        for (const auto& id : view.ancestors.subspan(it->ancestorChain.first, it->ancestorChain.count)) h(id);
        result.stemFingerprint = h.Finish();
    }
    return result;
}

U64 ProgramFingerprint(const ContainerWorldInstallViewV1& world, Id id) noexcept {
    if (world.musicProgram) {
        const auto* node = FindNode(*world.musicProgram, id);
        return node ? node->programFingerprint : 0;
    }
    const auto rows = world.musicDefinitions;
    const auto it = std::lower_bound(rows.begin(), rows.end(), id,
        [](const auto& row, Id key) { return row.id < key; });
    return it != rows.end() && it->id == id ? it->fingerprint : 0;
}

U64 ComputeSelectionFingerprint(const MusicProgramView& view, const Node& node) noexcept {
    return indexed::Selection(view, node, {});
}

U64 indexed::Selection(const MusicProgramView& view, const Node& node, RowsView<U64> table) noexcept {
    if (node.self.kind != PlayableKindV1::Container || node.detail >= view.containers.size() ||
        !node.children.Fits(view.children.size())) return 0;
    Digest h("Harken.Music.Selection.1");
    h(node.self.stableId, node.children.count);
    for (const auto& child : view.Children(node))
        h(child.ordinal, child.target.kind, child.target.stableId);
    CurveReader curves{table};
    return HashSelection(h, view, view.containers[node.detail], curves) ? h.Finish() : 0;
}

U64 ComputeMusicProgramFingerprint(const MusicProgramView& view, const Node& node) noexcept {
    return indexed::Program(view, node, {});
}

U64 indexed::Program(const MusicProgramView& view, const Node& node, RowsView<U64> table) noexcept {
    if (!node.children.Fits(view.children.size())) return 0;
    Digest h("Harken.Music.Program.1");
    h(node.self, node.parent, node.children.count);
    for (const auto& child : view.Children(node))
        h(child.ordinal, child.target, child.expectedMusicFingerprint);
    switch (node.self.kind) {
    case PlayableKindV1::Container: {
        if (node.detail >= view.containers.size()) return 0;
        const auto& c = view.containers[node.detail];
        CurveReader curves{table};
        if (!HashSelection(h, view, c, curves) || !c.rules.Fits(view.rules.size())) return 0;
        h(c.rules.count);
        for (const auto& rule : view.Rules(c)) {
            const auto fingerprint = RuleFingerprint(view, rule, curves);
            if (!fingerprint) return 0;
            h(fingerprint);
        }
        break;
    }
    case PlayableKindV1::Track: {
        if (node.detail >= view.tracks.size()) return 0;
        const auto& track = view.tracks[node.detail];
        if (!track.clips.Fits(view.clips.size())) return 0;
        h(U32(track.ownBounds != absent));
        if (track.ownBounds != absent) {
            if (track.ownBounds >= view.trackBounds.size()) return 0;
            h(view.trackBounds[track.ownBounds]);
        }
        h(track.clips.count);
        for (const auto& clip : view.Clips(track))
            h(clip.clipId, clip.guidHigh, clip.guidLow, clip.placementOrdinal, clip.occurrenceOrdinal,
              clip.childOrdinal, clip.start, clip.duration, clip.fadeIn, clip.fadeOut);
        break;
    }
    case PlayableKindV1::Segment:
        if (node.detail >= view.segments.size()) return 0;
        h(view.segments[node.detail].ticks, view.segments[node.detail].clock);
        break;
    default:
        return 0;
    }
    return h.Finish();
}

VnResult ResolveMusicRule(const ResolvedNode& owner, Endpoint from, Endpoint to, RuleHandle& out) noexcept {
    out = {};
    if (!owner || owner.handle->self.kind != PlayableKindV1::Container ||
        owner.handle->detail >= owner.program->containers.size()) return VN_INVALID_ARG;
    const auto& view = *owner.program;
    const auto& c = view.containers[owner.handle->detail];
    if (c.mode == Mode::Single) {
        // Only the default seams of a repeated paragraph are meaningful.
        const auto child = from.kind == EndpointKind::None ? to : from;
        if (owner.role != Role::Paragraph || c.rules.count || !c.rows.Fits(view.rows.size()) ||
            (to.kind != EndpointKind::None && to != child)) return VN_CAPABILITY_UNAVAILABLE;
        const auto rows = view.Rows(c);
        if (std::none_of(rows.begin(), rows.end(), [&](const auto& row) {
            return row.childOrdinal == child.childOrdinal && row.repeat.total != 1;
        })) return VN_CAPABILITY_UNAVAILABLE;
    } else if (c.mode != Mode::Queue && !(c.mode == Mode::Match && c.response == Response::Live))
        return VN_CAPABILITY_UNAVAILABLE;
    if (from.kind == EndpointKind::None && to.kind == EndpointKind::None) return VN_INVALID_ARG;
    for (const auto endpoint : {from, to}) {
        if (endpoint.kind == EndpointKind::None && endpoint.childOrdinal == absent) continue;
        if (endpoint.kind != EndpointKind::Child || !FindChild(view, *owner.handle, endpoint.childOrdinal))
            return VN_INVALID_ARG;
    }
    if (!c.rules.Fits(view.rules.size())) return VN_BAD_PACK;
    const Rule* best = nullptr;
    unsigned score = 0;
    for (const auto& rule : view.Rules(c)) {
        if ((rule.from.kind != EndpointKind::Any && rule.from != from) ||
            (rule.to.kind != EndpointKind::Any && rule.to != to)) continue;
        const unsigned priority = 1u + (rule.from == from ? 2u : 0u) + (rule.to == to ? 1u : 0u);
        if (priority > score) {
            score = priority;
            best = &rule;
        }
    }
    if (!best) {
        if (c.rules.count) return VN_BAD_PACK;
        best = owner.role == Role::Stem ? &kStemDefault : &kParagraphDefault;
    }
    CurveReader curves{owner.handle.source.sourceBodyVintage == kCurrentWorldBodyVintageV22
        ? view.curveFingerprints : RowsView<U64>{}};
    const auto revision = RuleFingerprint(view, *best, curves);
    if (!revision) return VN_BAD_PACK;
    out = {owner.handle, best->stableRuleOrdinal, revision, best, owner.program};
    return VN_OK;
}

VnResult ValidateMusicExecution(const MusicDemand& demand, U64 features) noexcept {
    if ((demand.features & ~features) || (demand.features & ~kKnownFeatures)) return VN_CAPABILITY_UNAVAILABLE;
    if (demand.maxContainerDepth > UINT32_MAX || demand.maxSelectionSteps > UINT32_MAX ||
        demand.maxFullRows > UINT32_MAX || demand.maxSignalRows > UINT32_MAX ||
        demand.simultaneousPaths > UINT32_MAX || demand.simultaneousRows > UINT32_MAX ||
        demand.simultaneousVoices > UINT32_MAX) return VN_PACK_RESIDENT_CAPACITY;
    return VN_OK;
}

} // namespace harken::music
