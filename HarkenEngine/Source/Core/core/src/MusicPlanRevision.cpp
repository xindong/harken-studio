#include "MusicPlanInternal.h"
#include "MusicRevisionIdentity.h"

namespace harken::music::detail {
namespace {

bool Different(Bounds x, Bounds y) noexcept {
    return x.contentStart != y.contentStart || x.contentEnd != y.contentEnd || x.exit != y.exit;
}

bool Different(Clock x, Clock y) noexcept {
    return x.microsPerQuarter != y.microsPerQuarter || x.numerator != y.numerator || x.denominator != y.denominator;
}

bool Different(const Clip& x, const Clip& y) noexcept {
    return x.clipId != y.clipId || x.guidHigh != y.guidHigh || x.guidLow != y.guidLow ||
        x.placementOrdinal != y.placementOrdinal || x.occurrenceOrdinal != y.occurrenceOrdinal ||
        x.childOrdinal != y.childOrdinal || x.start != y.start || x.duration != y.duration ||
        x.fadeIn != y.fadeIn || x.fadeOut != y.fadeOut;
}

bool Different(const PlayableRefV1& a, const PlayableRefV1& b) noexcept {
    return a.contentRevision != b.contentRevision || a.expectedProgramSemanticFingerprint != b.expectedProgramSemanticFingerprint ||
        a.routeStableId != b.routeStableId || a.compatibilityFingerprint != b.compatibilityFingerprint;
}

bool SameEdges(const ResolvedNode& a, const ResolvedNode& b) noexcept {
    if (a.handle->parent != b.handle->parent || a.handle->children.count != b.handle->children.count ||
        !a.handle->children.Fits(a.program->children.size()) || !b.handle->children.Fits(b.program->children.size()))
        return false;
    const auto was = a.program->Children(*a.handle);
    const auto is = b.program->Children(*b.handle);
    for (std::size_t index = 0; index < was.size(); ++index) {
        const auto& lhs = was[index];
        const auto& rhs = is[index];
        if (lhs.ordinal != rhs.ordinal || lhs.target.stableId != rhs.target.stableId ||
            lhs.target.kind != rhs.target.kind) return false;
    }
    return true;
}

VnResult BorrowReader(const ReadContext& read, U64 token, ReadContext& out) noexcept {
    const auto rc = read.forClosure(read.context, token, out);
    if (rc != VN_OK) return rc;
    return out.resourceClosureToken == token && out.mixRate == read.mixRate ? VN_OK : VN_STALE_HANDLE;
}

VnResult ResolveLatest(const ReadContext& read, U64 prior, const PlayableRefV1& previous,
                       PlayableRefV1& ref, ResolvedNode& node, const ResolvedNode* original = nullptr) noexcept {
    const auto status = read.latestFrom ? read.latestFrom(read.context, prior, previous, ref, node)
                                       : read.latest(read.context, previous, ref, node);
    if (status != VN_OK) return status;
    if (ref.stableId != previous.stableId || ref.kind != previous.kind) return VN_STALE_HANDLE;
    if (ref.kind != Kind::Sound && (!node || node.handle->self.kind != ref.kind ||
                                    node.handle->self.stableId != ref.stableId)) return VN_BAD_PACK;
    if (ref.kind != Kind::Sound && read.forClosure && prior && prior != read.resourceClosureToken) {
        ResolvedNode before;
        if (!original) {
            ReadContext previousReader;
            const auto rc = BorrowReader(read, prior, previousReader);
            if (rc != VN_OK) return rc;
            if (!previousReader.resolve) return VN_INVALID_ARG;
            const auto resolved = previousReader.resolve(previousReader.context, previous, before);
            if (resolved != VN_OK) return resolved;
            original = &before;
        }
        if (!SameMusicPlacement(*original, node)) return VN_STALE_HANDLE;
    }
    return VN_OK;
}

bool Unavailable(VnResult status) noexcept {
    return status == VN_STALE_HANDLE || status == VN_UNKNOWN_ID;
}

bool TranslateEndpoint(const ResolvedNode& prior, const ResolvedNode& latest, Endpoint& endpoint) noexcept {
    if (endpoint.kind != EndpointKind::Child) return true;
    const auto* edge = FindChild(*prior.program, *prior.handle, endpoint.childOrdinal);
    if (!edge || !latest.handle->children.Fits(latest.program->children.size())) return false;
    for (const auto& child : latest.program->Children(*latest.handle)) {
        if (child.target.kind != edge->target.kind || child.target.stableId != edge->target.stableId) continue;
        endpoint.childOrdinal = child.ordinal;
        return true;
    }
    return false;
}

} // namespace

VnResult SelectTargetReader(const ReadContext& read, U64 token, PlayableRefV1& target, ReadContext& out,
                            bool retained) {
    out = read;
    if (!token || token == read.resourceClosureToken) return VN_OK;
    if (retained) return read.forClosure ? BorrowReader(read, token, out) : VN_STALE_HANDLE;
    if (!HasLatest(read)) return VN_OK;
    PlayableRefV1 updated;
    ResolvedNode node;
    const auto status = ResolveLatest(read, token, target, updated, node);
    if (status == VN_OK) {
        target = updated;
        return VN_OK;
    }
    if (!Unavailable(status) || !read.forClosure) return status;
    return BorrowReader(read, token, out);
}

// The operation key is also carried by media requests and journal records.
// A retained rule and the target content can name different revisions.
VnResult BindRevisions(const ReadContext& read, const RuleHandle& rule, U64 target, Attempt& attempt) {
    if (!read.forClosure) return VN_OK;
    const auto source = rule.rule ? rule.resourceClosureToken : target;
    if (!target) target = source;
    ReadContext prior;
    if (source && source != read.resourceClosureToken) {
        if (const auto rc = BorrowReader(read, source, prior); rc != VN_OK) return rc;
        attempt.ruleRevision = prior.ruleRevision;
    }
    if (target && target != read.resourceClosureToken) {
        if (target != source) {
            if (const auto rc = BorrowReader(read, target, prior); rc != VN_OK) return rc;
        }
        attempt.contentRevision = prior.contentRevision;
    }
    return VN_OK;
}

// A running owner keeps its selection and timeline. Only a new join may
// read newer rules, translated by direct child identity rather than index.
VnResult RuleFor(const ReadContext& read, U64 token, const ResolvedNode& owner,
                 Endpoint from, Endpoint to, RuleHandle& rule, bool retained) {
    auto source = owner;
    // A Single has no authored rules. Its repeat belongs to the original draw.
    const auto* config = Config(owner);
    if (!retained && config && config->mode != Mode::Single && HasLatest(read) && token &&
        token != read.resourceClosureToken) {
        ResolvedNode latest;
        PlayableRefV1 ref;
        const auto status = ResolveLatest(read, token, owner.handle->self, ref, latest, &owner);
        if (status != VN_OK && !Unavailable(status)) return status;
        auto a = from, b = to;
        if (status == VN_OK && Config(latest) && Config(latest)->mode == config->mode &&
            (Config(latest)->mode != Mode::Match || Live(Config(latest))) &&
            latest.handle->parent == owner.handle->parent &&
            TranslateEndpoint(owner, latest, a) && TranslateEndpoint(owner, latest, b)) {
            latest.role = owner.role;
            source = latest;
            token = read.resourceClosureToken;
            from = a;
            to = b;
        }
    }
    const auto rc = ResolveMusicRule(source, from, to, rule);
    if (rc == VN_OK) rule.resourceClosureToken = token;
    return rc;
}

VnResult Latest(const ReadContext& read, const Instance& previous, Instance& current, bool& changed) {
    current = previous;
    changed = false;
    if (!HasLatest(read) || (previous.resourceClosureToken && previous.resourceClosureToken == read.resourceClosureToken &&
        previous.attempt.contentRevision == read.contentRevision && previous.attempt.ruleRevision == read.ruleRevision))
        return VN_OK;
    PlayableRefV1 ref;
    ResolvedNode node;
    const auto status = ResolveLatest(read, previous.resourceClosureToken, previous.ref, ref, node, &previous.node);
    if (Unavailable(status) && read.forClosure && previous.parent) {
        ReadContext retained;
        return BorrowReader(read, previous.resourceClosureToken, retained);
    }
    if (status != VN_OK) return status;
    current.ref = ref;
    current.resourceClosureToken = read.resourceClosureToken;
    changed = Different(ref, previous.ref);
    if (ref.kind == Kind::Sound) {
        // External media can be replaced without changing the Sound property
        // fingerprint. A new closure owns a distinct reader and its lifetime.
        changed |= read.forClosure && previous.resourceClosureToken != read.resourceClosureToken;
        return VN_OK;
    }
    const auto& old = previous.node;
    if (!old || old.handle->parent != node.handle->parent) return VN_STALE_HANDLE;
    changed |= !SameEdges(old, node);
    if ((old.segmentContext == nullptr) != (node.segmentContext == nullptr)) return VN_STALE_HANDLE;
    if (old.segmentContext) {
        if (old.segmentContext->segmentId != node.segmentContext->segmentId) return VN_STALE_HANDLE;
        changed |= Different(old.segmentContext->clock, node.segmentContext->clock) ||
                   Different(old.segmentContext->ticks, node.segmentContext->ticks);
    }
    // Role is determined by the occurrence path inside a segment.
    node.role = previous.role;
    current.node = node;
    const auto& x = *old.program;
    const auto& y = *node.program;
    auto a = old.handle->detail;
    auto b = node.handle->detail;
    if (ref.kind == Kind::Segment) {
        if (a >= x.segments.size() || b >= y.segments.size()) return VN_BAD_PACK;
        changed |= Different(x.segments[a].ticks, y.segments[b].ticks) ||
                   Different(x.segments[a].clock, y.segments[b].clock);
    } else if (ref.kind == Kind::Track) {
        if (a >= x.tracks.size() || b >= y.tracks.size()) return VN_BAD_PACK;
        const auto& before = x.tracks[a];
        const auto& after = y.tracks[b];
        if ((before.ownBounds == absent) != (after.ownBounds == absent)) return VN_STALE_HANDLE;
        if (before.ownBounds != absent) {
            if (before.ownBounds >= x.trackBounds.size() || after.ownBounds >= y.trackBounds.size())
                return VN_BAD_PACK;
            changed |= Different(x.trackBounds[before.ownBounds], y.trackBounds[after.ownBounds]);
        }
        if (!before.clips.Fits(x.clips.size()) || !after.clips.Fits(y.clips.size())) return VN_BAD_PACK;
        auto lhs = x.Clips(before), rhs = y.Clips(after);
        changed |= lhs.size() != rhs.size();
        for (std::size_t i = 0; i < std::min(lhs.size(), rhs.size()); ++i) changed |= Different(lhs[i], rhs[i]);
    } else {
        const auto* before = Config(old);
        const auto* after = Config(node);
        if (!before || !after) return VN_BAD_PACK;
        changed |= before->mode != after->mode || before->memoryScope != after->memoryScope ||
                   before->order != after->order || before->rows.count != after->rows.count;
        if (!before->rows.Fits(x.rows.size()) || !after->rows.Fits(y.rows.size())) return VN_BAD_PACK;
        const auto left = x.Rows(*before), right = y.Rows(*after);
        for (std::size_t i = 0; i < std::min(left.size(), right.size()); ++i) {
            changed |= left[i].stableRowOrdinal != right[i].stableRowOrdinal ||
                       left[i].childOrdinal != right[i].childOrdinal ||
                       left[i].occurrenceOrdinal != right[i].occurrenceOrdinal;
        }
        changed |= old.selectionFingerprint != node.selectionFingerprint;
    }
    return VN_OK;
}

} // namespace harken::music::detail
