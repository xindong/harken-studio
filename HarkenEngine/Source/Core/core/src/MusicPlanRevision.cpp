#include "MusicPlanInternal.h"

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

bool CompatibleEdges(const ResolvedNode& a, const ResolvedNode& b) noexcept {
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

} // namespace

VnResult Latest(const ReadContext& read, const Instance& previous, Instance& current, bool& changed) {
    current = previous;
    changed = false;
    if (!read.latest || (previous.resourceClosureToken && previous.resourceClosureToken == read.resourceClosureToken &&
        previous.attempt.contentRevision == read.contentRevision && previous.attempt.ruleRevision == read.ruleRevision))
        return VN_OK;
    PlayableRefV1 ref;
    ResolvedNode node;
    const auto status = read.latest(read.context, previous.ref, ref, node);
    if (status != VN_OK) return status;
    if (ref.stableId != previous.ref.stableId || ref.kind != previous.ref.kind) return VN_STALE_HANDLE;
    current.ref = ref;
    current.resourceClosureToken = read.resourceClosureToken;
    changed = Different(ref, previous.ref);
    if (ref.kind == Kind::Sound) return VN_OK;
    const auto& old = previous.node;
    if (!node || !old || node.handle->self.kind != ref.kind || node.handle->self.stableId != ref.stableId ||
        !CompatibleEdges(old, node)) return VN_STALE_HANDLE;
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
        if (before->mode != after->mode || before->memoryScope != after->memoryScope ||
            before->order != after->order || before->rows.count != after->rows.count) return VN_STALE_HANDLE;
        if (!before->rows.Fits(x.rows.size()) || !after->rows.Fits(y.rows.size())) return VN_BAD_PACK;
        const auto left = x.Rows(*before), right = y.Rows(*after);
        for (std::size_t i = 0; i < left.size(); ++i) {
            if (left[i].stableRowOrdinal != right[i].stableRowOrdinal || left[i].childOrdinal != right[i].childOrdinal ||
                left[i].occurrenceOrdinal != right[i].occurrenceOrdinal) return VN_STALE_HANDLE;
        }
        changed |= old.selectionFingerprint != node.selectionFingerprint;
    }
    return VN_OK;
}

} // namespace harken::music::detail
