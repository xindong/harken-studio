#include "MusicSelection.h"

#include "harken/core/CurrentSelection.h"
#include "harken/core/MediaContentRevision.h"

#include <algorithm>
#include <cmath>
#include <new>
#include <tuple>

namespace harken::music {
namespace {

bool SameTicket(const SelectionTicket& a, const SelectionTicket& b) noexcept {
    return a.instance == b.instance && a.attempt == b.attempt;
}

bool SameEvent(const Event& a, const Event& b) noexcept {
    return a.kind == b.kind && a.instance == b.instance && a.leaf == b.leaf &&
           a.attempt == b.attempt && a.frame == b.frame;
}

auto StateFor(auto& states, const SelectionKey& key) {
    return std::find_if(states.begin(), states.end(), [&](const auto& state) { return state.key == key; });
}

U64 DrawSeed(const Identity& id, const SelectionState& state, RowsView<MusicPathStep> path) noexcept {
    constexpr char domain[] = "Harken.Music.Draw.1";
    MediaContentRevisionHasherV1 hash(domain, sizeof domain);
    auto object = [&](Id value) {
        const auto bytes = ObjectIdBytes(value);
        hash.AddBytes(bytes.data(), bytes.size());
    };
    object(id.project);
    object(state.key.container);
    hash.AddU64(id.callerSeed ? id.callerSeed : SplitMix64::kDefaultSeed);
    hash.AddU64(id.world);
    hash.AddU64(id.firing);
    hash.AddU64(state.key.scope);
    hash.AddU64(state.key.fingerprint);
    hash.AddU64(state.draws);
    hash.AddU32(id.executionOrdinal);
    for (const auto& edge : path) {
        object(edge.ownerId);
        hash.AddU32(edge.childOrdinal);
        hash.AddU32(edge.occurrenceOrdinal);
        object(edge.clipId);
    }
    return hash.Finish();
}

bool AddCurve(const MusicProgramView& view, U32 index, std::vector<CurveV1>& curves) {
    if (index == absent) return true;
    if (index >= view.curves.size()) return false;
    const auto where = std::lower_bound(curves.begin(), curves.end(), index,
        [](const CurveV1& curve, U32 id) { return curve.curveLocalId < id; });
    if (where != curves.end() && where->curveLocalId == index) return true;
    const auto& ref = view.curves[index];
    CurveV1 curve{index};
    if (ref.points.count == 0 || ref.handles.count != ref.points.count - 1 ||
        !ref.points.Fits(view.points.size()) || !ref.handles.Fits(view.handles.size()) ||
        !curve.curve.SetPoints(view.points.data() + ref.points.first,
            ref.handles.count ? view.handles.data() + ref.handles.first : nullptr, ref.points.count))
        return false;
    curves.insert(where, curve);
    return true;
}

} // namespace

namespace detail {

VnResult ReadGrid(const ReadContext& read, const ResolvedNode& node, std::vector<ContinuousGridWeight>& out) {
    const auto& view = *node.program;
    const auto& config = view.containers[node.handle->detail];
    if (!config.axes.Fits(view.axes.size()) || !config.rows.Fits(view.rows.size()) ||
        (config.axes.count && !read.variable)) return VN_INVALID_ARG;
    std::vector<GridAxisV1> axes;
    std::vector<float> values(config.axes.count);
    for (const auto& axis : view.axes.subspan(config.axes.first, config.axes.count)) {
        auto& value = values[axes.size()];
        if (const auto rc = read.variable(read.context, axis.variable, value); rc != VN_OK) return rc;
        if (!std::isfinite(value)) return VN_INVALID_ARG;
        axes.push_back({axis.stableAxisOrdinal, axis.columnOrder, axis.variable});
    }
    ContainerProgramViewV3 adapter{};
    const auto rows = view.Rows(config);
    out.clear();
    std::size_t count = static_cast<std::size_t>(config.axes.count) * config.rows.count;
    if (config.mode == Mode::Match) {
        if (count > view.matchCells.size()) return VN_INVALID_ARG;
        std::vector<DiscreteGridCellV1> cells;
        std::vector<DiscreteGridRowViewV1> discrete;
        cells.reserve(count);
        for (const auto& row : rows) {
            if (row.conditions.count != config.axes.count || !row.conditions.Fits(view.matchCells.size()))
                return VN_INVALID_ARG;
            auto begin = cells.size();
            for (const auto& cell : view.matchCells.subspan(row.conditions.first, row.conditions.count))
                cells.push_back({cell.kind, cell.exact});
            discrete.push_back({row.stableRowOrdinal, row.authoredOrder, row.childOrdinal,
                                config.axes.count, count ? cells.data() + begin : nullptr});
        }
        std::sort(discrete.begin(), discrete.end(), [](const auto& a, const auto& b) {
            return a.authoredStableOrder < b.authoredStableOrder;
        });
        adapter.discreteAxisCount = config.axes.count;
        adapter.discreteAxes = axes.data();
        adapter.discreteRowCount = config.rows.count;
        adapter.discreteRows = discrete.data();
        DiscreteGridSelection match{};
        if (EvaluateDiscreteGrid(adapter, values.data(), config.axes.count, &match) != GridEvaluationStatus::Ok)
            return VN_INVALID_ARG;
        if (match.matched && match.childStableOrdinal != absent)
            out.push_back({match.stableRowOrdinal, match.childStableOrdinal, 1.0f});
        return VN_OK;
    }
    if (config.mode != Mode::Blend || count > view.blendCells.size()) return VN_INVALID_ARG;
    std::vector<ContinuousGridCellV1> cells;
    std::vector<ContinuousGridRowViewV1> continuous;
    std::vector<CurveV1> curves;
    cells.reserve(count);
    for (const auto& row : rows) {
        if (row.conditions.count != config.axes.count || !row.conditions.Fits(view.blendCells.size()))
            return VN_INVALID_ARG;
        auto begin = cells.size();
        for (const auto& cell : view.blendCells.subspan(row.conditions.first, row.conditions.count)) {
            if (!AddCurve(view, cell.leftCurve, curves) || !AddCurve(view, cell.rightCurve, curves))
                return VN_INVALID_ARG;
            cells.push_back({cell.kind, cell.lower, cell.upper, cell.lowerInclusive != 0,
                             cell.upperInclusive != 0, 0, cell.leftCurve, cell.rightCurve});
        }
        continuous.push_back({row.stableRowOrdinal, row.authoredOrder, row.childOrdinal,
                              config.axes.count, count ? cells.data() + begin : nullptr});
    }
    adapter.curves = curves.data();
    adapter.curveCount = static_cast<U32>(curves.size());
    adapter.continuousNormalization = config.normalization;
    adapter.continuousAxisCount = config.axes.count;
    adapter.continuousAxes = axes.data();
    adapter.continuousRowCount = config.rows.count;
    adapter.continuousRows = continuous.data();
    out.resize(rows.size());
    U32 written{};
    if (EvaluateContinuousGrid(adapter, values.data(), config.axes.count, out.data(),
                               config.rows.count, &written) != GridEvaluationStatus::Ok)
        return VN_INVALID_ARG;
    out.resize(written);
    return VN_OK;
}

bool Earlier(const SelectionTicket& a, const SelectionTicket& b) noexcept {
    return std::tie(a.start, a.sequence, a.ordinal, a.attempt.op.root, a.instance) <
           std::tie(b.start, b.sequence, b.ordinal, b.attempt.op.root, b.instance);
}

U64 RevisionFor(const SelectionHistory& history, const SelectionKey& key) noexcept {
    const auto stamp = StateFor(history.revisions, key);
    return stamp == history.revisions.end() ? 0 : stamp->value;
}

SelectionState Project(const Identity& id, const ResolvedNode& node, const SelectionHistory& history,
                       const SelectionTicket& at) {
    const auto& config = node.program->containers[node.handle->detail];
    const SelectionKey key{id.project, node.handle->self.stableId, id.world,
        config.memoryScope == MemoryScopeV1::Global ? 0 : id.emitter, node.selectionFingerprint, config.memoryScope};
    auto committed = StateFor(history.committed, key);
    SelectionState state;
    state.key = key;
    if (committed != history.committed.end()) state = *committed;
    for (const auto& ticket : history.pending) {
        if (ticket.proposed.key == key && !SameTicket(ticket, at) && Earlier(ticket, at) &&
            ticket.expectedVersion == state.version) state = ticket.proposed;
    }
    if (!state.draws) state.cursor = config.initialCursor;
    return state;
}

VnResult Pick(const Identity& id, const ResolvedNode& node, RowsView<MusicPathStep> path,
              RowsView<U32> excluded, SelectionState& state, U32& row) {
    const auto& config = node.program->containers[node.handle->detail];
    row = absent;
    std::vector<SelectionChildV1> eligible;
    const bool rotation = config.discipline == RandomDisciplineV1::Rotation;
    for (const auto& candidate : node.program->Rows(config)) {
        const U32 ordinal = candidate.stableRowOrdinal;
        if (std::find(excluded.begin(), excluded.end(), ordinal) != excluded.end()) continue;
        if (config.order == Order::Random && !(rotation ? candidate.orderWeight : candidate.frequencyWeight))
            continue;
        eligible.push_back({ordinal, candidate.authoredOrder, rotation ? 0 : candidate.frequencyWeight,
                            rotation ? candidate.orderWeight : 0});
    }
    const auto n = static_cast<U32>(eligible.size());
    if (!n) return VN_OK;
    std::sort(eligible.begin(), eligible.end(), [](const auto& a, const auto& b) {
        return a.stableChildOrdinal < b.stableChildOrdinal;
    });
    if (config.order == Order::Sequence) {
        SequenceSelectionV1 next{};
        const auto rc = SelectSequenceV1(eligible.data(), n, state.cursor, state.stopped, config.sequenceEnd, &next);
        if (rc == SelectionStatusV1::SequenceComplete) return VN_OK;
        if (rc != SelectionStatusV1::Ok) return VN_INVALID_ARG;
        state.cursor = next.nextCursor;
        state.stopped = next.stopped;
        row = next.selectedChildOrdinal;
        return VN_OK;
    }
    auto contains = [&](U32 ordinal) {
        return std::any_of(eligible.begin(), eligible.end(), [&](const auto& child) {
            return child.stableChildOrdinal == ordinal;
        });
    };
    std::vector<U32> recent;
    for (auto ordinal : state.recent) if (contains(ordinal)) recent.push_back(ordinal);
    if (recent.size() >= n) recent.erase(recent.begin(), recent.end() - (n - 1));
    SplitMix64 rng(DrawSeed(id, state, path));
    const auto avoid = static_cast<U32>(recent.size());
    if (!rotation) return SelectRandomDrawV1(eligible.data(), n, recent.data(), avoid, &rng, &row) ==
        SelectionStatusV1::Ok ? VN_OK : VN_INVALID_ARG;
    if (std::none_of(state.remaining.begin(), state.remaining.end(), contains)) {
        state.remaining.resize(n);
        std::vector<U32> scratch(n);
        if (BuildRandomRotationV1(eligible.data(), n, recent.data(), avoid, &rng,
            scratch.data(), n, state.remaining.data(), n) != SelectionStatusV1::Ok) return VN_INVALID_ARG;
    }
    const auto pick = std::find_if(state.remaining.begin(), state.remaining.end(), contains);
    if (pick == state.remaining.end()) return VN_INVALID_ARG;
    row = *pick;
    return VN_OK;
}

void Record(const Container& config, U32 row, SelectionState& state) {
    ++state.draws;
    ++state.version;
    state.lastRow = row;
    std::erase(state.remaining, row);
    std::erase(state.recent, row);
    if (config.avoidLastN) state.recent.push_back(row);
    if (state.recent.size() > config.avoidLastN) state.recent.erase(state.recent.begin());
}

} // namespace detail

bool SelectionNeedsRefresh(const TreePlan& plan, const SelectionHistory& history) noexcept {
    for (const auto& t : plan.selections) {
        if (t.start >= plan.origin.service.through) continue;
        const auto instance = std::find_if(plan.instances.begin(), plan.instances.end(), [&](const auto& i) {
            return i.id == t.instance && i.attempt == t.attempt;
        });
        if (instance == plan.instances.end()) return true;
        if (instance->actualStart != forever) continue;
        const auto& key = t.proposed.key;
        const SelectionTicket* previous = nullptr;
        bool reserved = false;
        auto check = [&](const auto& candidate) {
            if (candidate.proposed.key == key && detail::Earlier(candidate, t) &&
                (!previous || detail::Earlier(*previous, candidate))) previous = &candidate;
        };
        for (const auto& other : history.pending) {
            if (SameTicket(other, t)) {
                if (other.revision != t.revision || other.row != t.row || other.proposed.key != key ||
                    other.start != t.start || other.expectedVersion != t.expectedVersion) return true;
                reserved = true;
            }
            check(other);
        }
        if (reserved) continue;
        if (detail::RevisionFor(history, key) != t.revision) return true;
        const auto committed = StateFor(history.committed, key);
        auto version = committed == history.committed.end() ? 0 : committed->version;
        for (const auto& other : plan.selections) if (other.proposed.version > version) check(other);
        if (previous) version = previous->proposed.version;
        if (t.expectedVersion != version) return true;
    }
    return false;
}

VnResult ReserveSelections(const TreePlan& plan, SelectionHistory& history) noexcept try {
    if (plan.paused || plan.moreWork) return VN_BACKPRESSURE;
    if (plan.selections.empty()) return VN_OK;
    auto pending = history.pending;
    auto revisions = history.revisions;
    for (const auto& ticket : plan.selections) {
        if (ticket.start >= plan.origin.service.through) continue;
        const auto instance = std::find_if(plan.instances.begin(), plan.instances.end(), [&](const auto& i) {
            return i.id == ticket.instance && ticket.attempt == i.attempt;
        });
        if (instance == plan.instances.end()) return VN_STALE_HANDLE;
        if (instance->actualStart != forever) continue;
        const auto found = std::find_if(pending.begin(), pending.end(), [&](const auto& existing) {
            return SameTicket(existing, ticket);
        });
        if (found == pending.end()) {
            const auto& key = ticket.proposed.key;
            if (detail::RevisionFor(history, key) != ticket.revision || ticket.revision == forever)
                return VN_STALE_HANDLE;
            // An older Action can arrive after a future start was prepared.
            // Invalidate only dependent, unstarted reservations on other roots.
            // The original arrays survive if any proposal subsequently fails.
            const auto displaced = std::erase_if(pending, [&](const auto& old) {
                return old.proposed.key == key && old.attempt.op.root != ticket.attempt.op.root &&
                    detail::Earlier(ticket, old);
            });
            const auto stamp = StateFor(revisions, key);
            if (stamp == revisions.end()) revisions.push_back({key});
            else if (displaced) {
                if (stamp->value == forever) return VN_BACKPRESSURE;
                ++stamp->value;
            }
            pending.push_back(ticket);
        } else if (found->revision != ticket.revision ||
                 found->expectedVersion != ticket.expectedVersion || found->row != ticket.row ||
                 found->proposed.key != ticket.proposed.key || found->start != ticket.start)
            return VN_STALE_HANDLE;
    }
    std::sort(pending.begin(), pending.end(), detail::Earlier);
    // Check the full proposed sequence, including older forecasts for other roots.
    for (auto it = pending.begin(); it != pending.end(); ++it) {
        const auto& key = it->proposed.key;
        const auto committed = StateFor(history.committed, key);
        auto version = committed == history.committed.end() ? 0 : committed->version;
        for (auto prev = it; prev != pending.begin();) {
            if ((--prev)->proposed.key == key) { version = prev->proposed.version; break; }
        }
        if (it->expectedVersion != version || version == forever || it->proposed.version != version + 1)
            return VN_STALE_HANDLE;
    }
    history.pending.swap(pending);
    history.revisions.swap(revisions);
    return VN_OK;
} catch (...) { return VN_OUT_OF_MEMORY; }

void AbandonSelections(const Attempt& attempt, SelectionHistory& history) noexcept {
    // Every proposal behind a withdrawn draw needs a fresh projection.
    auto& pending = history.pending;
    std::size_t index = 0;
    while (index < pending.size()) {
        if (pending[index].attempt != attempt) { ++index; continue; }
        const auto key = pending[index].proposed.key;
        const auto stamp = StateFor(history.revisions, key);
        if (stamp != history.revisions.end() && stamp->value != forever) ++stamp->value;
        pending.erase(std::remove_if(pending.begin() + index, pending.end(), [&](const auto& t) {
            return t.proposed.key == key;
        }), pending.end());
    }
}

VnResult ResetSelection(const SelectionKey& oldKey, SelectionHistory& history) noexcept try {
    const auto key = oldKey;
    auto state = StateFor(history.committed, key);
    auto stamp = StateFor(history.revisions, key);
    if ((state != history.committed.end() && state->version == forever) ||
        (stamp != history.revisions.end() && stamp->value == forever)) return VN_BACKPRESSURE;
    if (stamp == history.revisions.end()) {
        history.revisions.push_back({key});
        stamp = std::prev(history.revisions.end());
    }
    if (state == history.committed.end()) {
        history.committed.push_back({key});
        state = std::prev(history.committed.end());
    }
    ++stamp->value;
    const auto version = state->version;
    *state = {};
    state->version = version + 1;
    state->key = key;
    std::erase_if(history.pending, [&](const auto& t) { return t.proposed.key == key; });
    return VN_OK;
} catch (...) { return VN_OUT_OF_MEMORY; }

VnResult ApplyReceipt(TreePlan& plan, const Receipt& receipt, SelectionHistory& history) noexcept try {
    const auto& event = receipt.event;
    if (receipt.actualFrame < event.frame || event.attempt.transport != plan.origin.identity.transport ||
        !std::any_of(plan.events.begin(), plan.events.end(), [&](const auto& candidate) {
            return SameEvent(event, candidate);
        })) return VN_STALE_HANDLE;
    if (event.kind == EventKind::Start && event.leaf == 0) {
        auto instance = std::find_if(plan.instances.begin(), plan.instances.end(), [&](const auto& i) {
            return i.id == event.instance && i.attempt == event.attempt;
        });
        if (instance == plan.instances.end()) return VN_STALE_HANDLE;
        if (instance->actualStart != forever)
            return instance->actualStart == receipt.actualFrame ? VN_OK : VN_STALE_HANDLE;
        const auto proposal = std::find_if(plan.selections.begin(), plan.selections.end(), [&](const auto& t) {
            return t.attempt == event.attempt && t.instance == event.instance && t.start == event.frame;
        });
        if (proposal != plan.selections.end()) {
            const auto& key = proposal->proposed.key;
            auto it = std::find_if(history.pending.begin(), history.pending.end(), [&](const auto& t) {
                return t.proposed.key == key;
            });
            if (it == history.pending.end() || !SameTicket(*proposal, *it) || it->row != proposal->row ||
                it->start != proposal->start || it->expectedVersion != proposal->expectedVersion ||
                it->revision != proposal->revision)
                return VN_STALE_HANDLE;
            auto state = StateFor(history.committed, key);
            if (it->expectedVersion != (state == history.committed.end() ? 0 : state->version))
                return VN_STALE_HANDLE;
            if (state == history.committed.end()) history.committed.push_back(std::move(it->proposed));
            else *state = std::move(it->proposed);
            history.pending.erase(it);
        }
        instance->actualStart = receipt.actualFrame;
    }
    for (auto& change : plan.changes) {
        if (change.attempt != event.attempt || change.stage == ChangeStage::Cancelled) continue;
        if (event.kind == EventKind::Start && !event.leaf && event.instance == change.target) {
            change.actualStart = receipt.actualFrame;
            if (change.stage == ChangeStage::Prepared) change.stage = ChangeStage::Started;
        }
        if (event.kind == EventKind::Sync && event.instance == change.attempt.op.owner) {
            change.actualSync = receipt.actualFrame;
            if (change.stage != ChangeStage::Complete) change.stage = ChangeStage::Synced;
        }
        if (event.kind == EventKind::End && event.instance == change.source)
            change.stage = ChangeStage::Complete;
    }
    return VN_OK;
} catch (...) { return VN_OUT_OF_MEMORY; }

} // namespace harken::music
