#include "MusicSelection.h"
#include "harken/core/detail/MusicSelectionRecovery.h"

#include "harken/core/CurrentSelection.h"
#include "harken/core/MediaContentRevision.h"
#include "harken/core/detail/MusicGain.h"

#include <algorithm>
#include <cmath>
#include <new>
#include <tuple>

namespace harken::music {
namespace {

bool SameStart(const SelectionTicket& a, const SelectionTicket& b) noexcept {
    return a.instance == b.instance && a.attempt == b.attempt;
}

// One start can settle several selectors, but a retained start cannot
// silently exchange one selector's reservation for a different key.
bool SameTicket(const SelectionTicket& a, const SelectionTicket& b) noexcept {
    return SameStart(a, b) && a.proposed.key == b.proposed.key;
}

bool UnexpectedSelector(const TreePlan& plan, const SelectionTicket& pending) noexcept {
    return std::none_of(plan.selections.begin(), plan.selections.end(),
        [&](const auto& t) { return SameTicket(t, pending); });
}

bool SameEvent(const Event& a, const Event& b) noexcept {
    return a.kind == b.kind && a.instance == b.instance && a.leaf == b.leaf &&
           a.attempt == b.attempt && a.frame == b.frame;
}

auto StateFor(auto& states, const SelectionKey& key) {
    return std::find_if(states.begin(), states.end(), [&](const auto& state) { return state.key == key; });
}

auto OrderAt(const SelectionTicket& t) noexcept {
    return std::tuple{t.mixFrame == forever ? t.start : t.mixFrame, t.sequence, t.ordinal};
}

// A retained draw can outlive a revision change elsewhere on its key.
// Match its own reservation, including both logical onset and physical order.
bool SameReservation(const SelectionTicket& a, const SelectionTicket& b) noexcept {
    return SameTicket(a, b) && a.row == b.row && a.depth == b.depth && a.within == b.within &&
        a.revision == b.revision && a.expectedVersion == b.expectedVersion &&
        a.expectedTrail == b.expectedTrail && a.start == b.start && OrderAt(a) == OrderAt(b) &&
        a.replay == b.replay;
}

auto OrderAt(const SelectionReset& r) noexcept {
    return std::tuple{r.mixFrame, r.commitSequence, r.executionOrdinal};
}

auto AppliedAt(const SelectionRevision& stamp) noexcept {
    return std::tuple{stamp.appliedFrame, stamp.appliedSequence, stamp.appliedOrdinal};
}

bool Continues(const SelectionTicket& t, const SelectionState* prior) noexcept {
    return t.expectedVersion == (prior ? prior->version : 0) && t.expectedTrail == (prior ? prior->trail : 0);
}

const SelectionHistory::PendingReset* PreviousReset(const SelectionHistory& h, const SelectionKey& key,
                                                    const SelectionTicket& t) noexcept {
    const auto prior = std::find_if(h.pendingResets.rbegin(), h.pendingResets.rend(), [&](const auto& r) {
        return r.key == key && OrderAt(r) < OrderAt(t);
    });
    return prior == h.pendingResets.rend() ? nullptr : &*prior;
}

void InvalidateAfter(const SelectionReset& reset, SelectionHistory& h) noexcept {
    const auto next = std::find_if(h.pendingResets.begin(), h.pendingResets.end(), [&](const auto& r) {
        return r.key == reset.key && OrderAt(r) > OrderAt(reset);
    });
    std::erase_if(h.pending, [&](const auto& t) {
        return t.proposed.key == reset.key && OrderAt(t) > OrderAt(reset) &&
            (next == h.pendingResets.end() || OrderAt(t) < OrderAt(*next));
    });
}

const Instance* InstanceAt(const TreePlan& plan, InstanceId id) noexcept {
    const auto i = std::lower_bound(plan.instances.begin(), plan.instances.end(), id,
        [](const auto& item, InstanceId key) { return item.id < key; });
    return i != plan.instances.end() && i->id == id ? &*i : nullptr;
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

} // namespace

SelectionKey SelectionKeyFor(const Identity& id, const ResolvedNode& node) noexcept {
    if (!node || node.handle->self.kind != PlayableKindV1::Container ||
        node.handle->detail >= node.program->containers.size()) return {};
    const auto& config = node.program->containers[node.handle->detail];
    return {id.project, node.handle->self.stableId, id.world,
        config.memoryScope == MemoryScopeV1::Global ? 0 : id.emitter, node.selectionFingerprint, config.memoryScope};
}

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
        if (read.choiceInputs && std::none_of(read.choiceInputs->begin(), read.choiceInputs->end(),
                [&](const auto& item) { return item.variable == axis.variable; }))
            read.choiceInputs->push_back({axis.variable, value});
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
    cells.reserve(count);
    for (const auto& row : rows) {
        if (row.conditions.count != config.axes.count || !row.conditions.Fits(view.blendCells.size()))
            return VN_INVALID_ARG;
        auto begin = cells.size();
        for (const auto& cell : view.blendCells.subspan(row.conditions.first, row.conditions.count)) {
            cells.push_back({cell.kind, cell.lower, cell.upper, cell.lowerInclusive != 0,
                             cell.upperInclusive != 0, 0, cell.leftCurve, cell.rightCurve});
        }
        continuous.push_back({row.stableRowOrdinal, row.authoredOrder, row.childOrdinal,
                              config.axes.count, count ? cells.data() + begin : nullptr});
    }
    adapter.continuousNormalization = config.normalization;
    adapter.continuousAxisCount = config.axes.count;
    adapter.continuousAxes = axes.data();
    adapter.continuousRowCount = config.rows.count;
    adapter.continuousRows = continuous.data();
    out.resize(rows.size());
    U32 written{};
    if (EvaluateMusicGrid(view, adapter, values.data(), config.axes.count, out.data(),
                          config.rows.count, &written) != GridEvaluationStatus::Ok)
        return VN_INVALID_ARG;
    out.resize(written);
    return VN_OK;
}

U32 Depth(const TreePlan& plan, InstanceId id) noexcept {
    U32 depth = 0;
    for (const auto* i = InstanceAt(plan, id); i; i = InstanceAt(plan, i->parent)) ++depth;
    return depth;
}

Place PlaceIn(const TreePlan& plan, InstanceId id, U64 first) noexcept {
    const auto* i = InstanceAt(plan, id);
    while (i && i->window.first >= first) i = InstanceAt(plan, i->parent);
    return i ? Place{Depth(plan, i->id), i->id} : Place{};
}

SelectionTicket Ticket(const Identity& id, U64 start, InstanceId instance, Place place) noexcept {
    SelectionTicket ticket;
    ticket.sequence = id.commitSequence;
    ticket.ordinal = id.executionOrdinal;
    ticket.instance = instance;
    ticket.attempt.op.root = id.root;
    ticket.attempt.transport = id.transport;
    ticket.start = start;
    ticket.mixFrame = start + std::min(forever - start, id.mixOffset);
    ticket.depth = place.depth;
    ticket.within = place.within;
    return ticket;
}

bool Earlier(const SelectionTicket& a, const SelectionTicket& b) noexcept {
    if (OrderAt(a) != OrderAt(b)) return OrderAt(a) < OrderAt(b);
    return std::tie(a.attempt.op.root, b.depth, a.within, a.instance) <
           std::tie(b.attempt.op.root, a.depth, b.within, b.instance);
}

bool SameSelectionInterval(const SelectionHistory& history, const SelectionTicket& a,
                           const SelectionTicket& b) noexcept {
    return PreviousReset(history, a.proposed.key, a) == PreviousReset(history, a.proposed.key, b);
}

// Earliest logical frame with the same selection inputs as this onset.
// A reset and a draw at the same mix frame still obey command order.
U64 SelectionWindowStart(const TreePlan& plan, const SelectionHistory& history, const SelectionKey& key,
                         U64 onset) noexcept {
    const auto& id = plan.origin.identity;
    const auto at = Ticket(id, onset, plan.nextInstance);
    U64 first = 0;
    if (const auto* reset = PreviousReset(history, key, at)) {
        first = reset->mixFrame;
        if (std::tie(reset->commitSequence, reset->executionOrdinal) >= std::tie(at.sequence, at.ordinal)) ++first;
    }
    auto sameFrame = at;
    const auto include = [&](const auto& draws) {
        for (const auto& draw : draws) {
            if (draw.proposed.key != key || !Earlier(draw, at)) continue;
            auto frame = draw.mixFrame == forever ? draw.start : draw.mixFrame;
            if (frame < first) continue;
            sameFrame.mixFrame = frame;
            first = frame + !Earlier(draw, sameFrame);
        }
    };
    include(history.pending);
    include(plan.selections);
    return first - std::min(first, id.mixOffset);
}

U64 RevisionFor(const SelectionHistory& history, const SelectionKey& key) noexcept {
    const auto stamp = StateFor(history.revisions, key);
    return stamp == history.revisions.end() ? 0 : stamp->value;
}

// An outstanding reservation survives a reset scheduled after its start.
// A new draw takes precedence over later reservations from other roots.
static const SelectionTicket* Predecessor(const SelectionHistory& history, const SelectionKey& key,
                                          const SelectionTicket& at, const TreePlan* plan) noexcept {
    const auto precedes = [&](const SelectionTicket& t) {
        return t.proposed.key == key && Earlier(t, at) && SameSelectionInterval(history, t, at);
    };
    const auto last = std::find_if(history.pending.rbegin(), history.pending.rend(), precedes);
    const auto* previous = last == history.pending.rend() ? nullptr : &*last;
    if (!plan) return previous;
    const auto committed = StateFor(history.committed, key);
    const auto base = committed == history.committed.end() || PreviousReset(history, key, at)
                    ? 0 : committed->version;
    const auto revision = RevisionFor(history, key);
    const SelectionTicket* local = nullptr;
    for (const auto& draw : plan->selections) {
        if (!precedes(draw) || (local && !Earlier(*local, draw))) continue;
        const auto* instance = InstanceAt(*plan, draw.instance);
        if (!instance || instance->actualStart != forever) continue;
        // Rebuilding assigns a new instance ID. Within a tie, only a current
        // stamp or an actual reservation can establish the preceding order.
        if (draw.revision != revision && (OrderAt(draw) == OrderAt(at) ||
            draw.expectedVersion != (local ? local->proposed.version : base))) continue;
        local = &draw;
    }
    if (!previous || (local && Earlier(*previous, *local))) return local;
    if (local && previous->attempt.op.root != at.attempt.op.root &&
        std::none_of(history.pending.begin(), history.pending.end(), [&](const auto& t) {
            return SameTicket(t, *local);
        })) return local;
    return previous;
}

const SelectionState* PriorSelection(const SelectionHistory& history, const SelectionKey& key,
                                     const SelectionTicket& at, const TreePlan* plan) noexcept {
    if (const auto* prior = Predecessor(history, key, at, plan)) return &prior->proposed;
    const auto committed = StateFor(history.committed, key);
    if (committed == history.committed.end() || PreviousReset(history, key, at)) return nullptr;
    return &*committed;
}

static SelectionState ProjectKey(const SelectionKey& key, const SelectionHistory& history,
                                 const SelectionTicket& at, const TreePlan* plan) {
    SelectionState state;
    state.key = key;
    if (const auto* prior = PriorSelection(history, key, at, plan)) state = *prior;
    else if (const auto* reset = PreviousReset(history, key, at)) state.resetInterval = reset->interval;
    return state;
}

SelectionState Project(const Identity& id, const ResolvedNode& node, const SelectionHistory& history,
                       const SelectionTicket& at, const TreePlan* plan) {
    const auto& config = node.program->containers[node.handle->detail];
    const auto key = SelectionKeyFor(id, node);
    auto state = ProjectKey(key, history, at, plan);
    if (!state.draws) state.cursor = config.initialCursor;
    return state;
}

VnResult PickRandom(const Identity& id, const ResolvedNode& node, RowsView<MusicPathStep> path,
                    RowsView<U32> sortedExcluded, SelectionState& state, U32& row) {
    const auto& config = node.program->containers[node.handle->detail];
    row = absent;
    if (sortedExcluded.size() >= config.rows.count) return VN_OK;
    const bool rotation = config.discipline == RandomDisciplineV1::Rotation;
    auto excluded = [&](U32 ordinal) { return std::ranges::binary_search(sortedExcluded, ordinal); };
    // With no avoidance window the saved permutation already has the
    // correct weighted order for this selection fingerprint.
    if (rotation && state.recent.empty()) {
        const auto next = std::find_if_not(state.remaining.begin(), state.remaining.end(), excluded);
        if (next != state.remaining.end()) {
            row = *next;
            return VN_OK;
        }
    }
    std::vector<SelectionChildV1> eligible;
    eligible.reserve(config.rows.count - sortedExcluded.size());
    for (const auto& candidate : node.program->Rows(config)) {
        const U32 ordinal = candidate.stableRowOrdinal;
        if (excluded(ordinal) || !(rotation ? candidate.orderWeight : candidate.frequencyWeight)) continue;
        eligible.push_back({ordinal, candidate.authoredOrder, rotation ? 0 : candidate.frequencyWeight,
                            rotation ? candidate.orderWeight : 0});
    }
    const auto n = static_cast<U32>(eligible.size());
    if (!n) return VN_OK;
    std::sort(eligible.begin(), eligible.end(), [](const auto& a, const auto& b) {
        return a.stableChildOrdinal < b.stableChildOrdinal;
    });
    auto contains = [&](U32 ordinal) {
        return std::ranges::binary_search(eligible, ordinal, {}, &SelectionChildV1::stableChildOrdinal);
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
    // A skipped row consumes no history. The order computed when the bag
    // was built may now expose a recent row before an unblocked one.
    const auto pick = std::find_if(state.remaining.begin(), state.remaining.end(), [&](U32 ordinal) {
        return contains(ordinal) && std::find(recent.begin(), recent.end(), ordinal) == recent.end();
    });
    if (pick != state.remaining.end()) {
        row = *pick;
        return VN_OK;
    }
    // All remaining candidates are recent. Relax the oldest restriction first.
    for (auto ordinal : recent) {
        if (std::find(state.remaining.begin(), state.remaining.end(), ordinal) != state.remaining.end()) {
            row = ordinal;
            return VN_OK;
        }
    }
    return VN_INVALID_ARG;
}

static void RecordDraw(U32 avoidLastN, U32 row, SelectionState& state, bool heard) {
    ++state.draws;
    ++state.version;
    // A list resumes at the row it last played.
    if (heard) state.lastRow = row;
    std::erase(state.remaining, row);
    std::erase(state.recent, row);
    if (avoidLastN) state.recent.push_back(row);
    if (state.recent.size() > avoidLastN) state.recent.erase(state.recent.begin());
    constexpr char domain[] = "Harken.Music.Trail.1";
    MediaContentRevisionHasherV1 hash(domain, sizeof domain);
    hash.AddU64(state.trail);
    for (const auto value : {row, state.lastRow, state.cursor}) hash.AddU32(value);
    for (const auto next : state.remaining) hash.AddU32(next);
    state.trail = hash.Finish();
}

void Record(const Container& config, U32 row, SelectionState& state, bool heard) {
    RecordDraw(config.avoidLastN, row, state, heard);
}

} // namespace detail

bool detail::StaleChoice(const TreePlan& plan, const SelectionHistory& history,
                         const SelectionTicket& t) noexcept {
    const auto* instance = InstanceAt(plan, t.instance);
    if (!instance || instance->attempt != t.attempt) return true;
    if (instance->actualStart != forever) return false;
    // A displaced published draw still has a receipt identity, but cannot
    // serve as a fresh prediction while its gate is open.
    if (t.revision == forever) return true;
    const auto& key = t.proposed.key;
    bool reserved = false;
    for (const auto& other : history.pending) {
        if (SameTicket(other, t)) {
            if (!SameReservation(other, t)) return true;
            // A later request can insert an earlier draw in this same root.
            reserved = true;
        } else if (SameStart(other, t) && UnexpectedSelector(plan, other)) return true;
    }
    if (!reserved && RevisionFor(history, key) != t.revision) return true;
    return !Continues(t, PriorSelection(history, key, t, &plan));
}

bool SelectionNeedsRefresh(const TreePlan& plan, const SelectionHistory& history, U64 through) noexcept {
    through = std::max(through, plan.origin.service.through);
    return detail::PendingSelectionChanged(plan, history) ||
        std::any_of(plan.selections.begin(), plan.selections.end(), [&](const auto& t) {
            return t.start < through && detail::StaleChoice(plan, history, t);
        });
}

static void AbandonMatching(SelectionHistory& history, const auto& matches) noexcept {
    // Every proposal behind a withdrawn draw needs a fresh projection.
    auto& pending = history.pending;
    std::size_t index = 0;
    while (index < pending.size()) {
        if (!matches(pending[index])) {
            ++index;
            continue;
        }
        const auto key = pending[index].proposed.key;
        const auto at = OrderAt(pending[index]);
        const auto next = std::find_if(history.pendingResets.begin(), history.pendingResets.end(),
            [&](const auto& reset) { return reset.key == key && OrderAt(reset) > at; });
        const auto stamp = StateFor(history.revisions, key);
        if (stamp != history.revisions.end() && stamp->value != forever) ++stamp->value;
        pending.erase(std::remove_if(pending.begin() + index, pending.end(), [&](const auto& t) {
            return t.proposed.key == key && (next == history.pendingResets.end() || OrderAt(t) < OrderAt(*next));
        }), pending.end());
    }
}

// A single operation can own several clips. Retain each reservation by
// its start instance, even when a sibling is replaced under the same owner.
// Planning and publication must invalidate exactly the same dependent draws.
const SelectionHistory& detail::ActiveHistory(const TreePlan& plan, const SelectionHistory& history,
                                              std::optional<SelectionHistory>& trial) {
    const auto removed = [&](const SelectionTicket& ticket) {
        return ticket.attempt.op.root == plan.origin.identity.root &&
               ticket.attempt.transport == plan.origin.identity.transport &&
               UnexpectedSelector(plan, ticket);
    };
    if (std::none_of(history.pending.begin(), history.pending.end(), removed)) return history;
    trial = history;
    AbandonMatching(*trial, removed);
    return *trial;
}

VnResult ReserveSelections(const TreePlan& plan, SelectionHistory& published) noexcept try {
    if (plan.paused || plan.moreWork) return VN_BACKPRESSURE;
    std::optional<SelectionHistory> trial;
    const auto& history = detail::ActiveHistory(plan, published, trial);
    if (trial) {
        for (const auto& draw : published.pending)
            if (UnexpectedSelector(plan, draw) && std::any_of(plan.selections.begin(), plan.selections.end(),
                    [&](const auto& t) { return SameStart(draw, t); })) return VN_STALE_HANDLE;
    }
    if (plan.selections.empty()) {
        if (trial) published = std::move(*trial);
        return VN_OK;
    }
    auto pending = trial ? std::move(trial->pending) : history.pending;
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
                    detail::Earlier(ticket, old) && detail::SameSelectionInterval(history, old, ticket);
            });
            const auto stamp = StateFor(revisions, key);
            if (stamp == revisions.end()) revisions.push_back({key});
            else if (displaced) {
                if (stamp->value == forever) return VN_BACKPRESSURE;
                ++stamp->value;
            }
            pending.push_back(ticket);
        } else if (!SameReservation(*found, ticket)) {
            return VN_STALE_HANDLE;
        }
    }
    std::sort(pending.begin(), pending.end(), detail::Earlier);
    // Check the full proposed sequence, including older forecasts for other roots.
    for (auto it = pending.begin(); it != pending.end(); ++it) {
        const auto& key = it->proposed.key;
        const auto stamp = StateFor(history.revisions, key);
        if (stamp != history.revisions.end() && stamp->appliedFrame != forever &&
            OrderAt(*it) < AppliedAt(*stamp)) return VN_STALE_HANDLE;
        const auto committed = StateFor(history.committed, key);
        const auto* prior = committed == history.committed.end() || PreviousReset(history, key, *it) ? nullptr : &*committed;
        for (auto prev = it; prev != pending.begin();) {
            if ((--prev)->proposed.key == key) {
                if (detail::SameSelectionInterval(history, *prev, *it)) prior = &prev->proposed;
                break;
            }
        }
        if (!Continues(*it, prior) || it->proposed.version <= it->expectedVersion) return VN_STALE_HANDLE;
    }
    published.pending.swap(pending);
    published.revisions.swap(revisions);
    return VN_OK;
} catch (...) { return VN_OUT_OF_MEMORY; }

void AbandonSelection(const Event& start, SelectionHistory& history) noexcept {
    if (start.kind != EventKind::Start || start.leaf) return;
    AbandonMatching(history, [&](const auto& ticket) {
        return ticket.attempt == start.attempt && ticket.instance == start.instance && ticket.start == start.frame;
    });
}

VnResult detail::WithdrawSelection(const Event& start, SelectionHistory& history,
                                    RowsView<PublishedStart> starts) noexcept try {
    if (start.kind != EventKind::Start || start.leaf) return VN_OK;
    const auto matches = [](const Event& event, const SelectionTicket& t) {
        return event.attempt == t.attempt && event.instance == t.instance && event.frame == t.start;
    };
    auto& pending = history.pending;

    // Keep the actual published row and cursor, but rebuild draws and
    // exclusions from the surviving prefix in physical Start order.
    struct Repair {
        SelectionTicket* ticket;
        SelectionTicket plan, reservation;
        bool claimed;
    };
    std::vector<Repair> repairs;
    for (auto first = pending.begin(); first != pending.end(); ++first) {
        if (!matches(start, *first)) continue;
        const auto before = repairs.size();
        const auto& key = first->proposed.key;
        for (auto it = std::next(first); it != pending.end(); ++it) {
            if (it->proposed.key != key || !SameSelectionInterval(history, *first, *it)) continue;
            const auto published = std::find_if(starts.begin(), starts.end(),
                [&](const auto& c) { return matches(*c.event, *it); });
            if (published == starts.end()) continue;
            auto& plan = *published->plan;
            const auto ticket = std::find_if(plan.selections.begin(), plan.selections.end(),
                [&](const auto& t) { return SameReservation(t, *it); });
            const auto instance = std::find_if(plan.instances.begin(), plan.instances.end(),
                [&](const auto& i) { return i.id == it->instance && i.attempt == it->attempt; });
            if (ticket == plan.selections.end() || ticket->proposed != it->proposed ||
                instance == plan.instances.end() || instance->actualStart != forever) return VN_STALE_HANDLE;
            auto actual = repairs.size() == before ? ProjectKey(key, history, *first, nullptr)
                                                   : repairs.back().reservation.proposed;
            if (it->replay.rotation && actual.remaining.empty()) {
                // Restore the bag before the first unplayed row.
                for (const auto& empty : first->replay.prefix) actual.remaining.push_back(empty.row);
                actual.remaining.push_back(first->row);
                actual.remaining.insert(actual.remaining.end(), first->proposed.remaining.begin(),
                                        first->proposed.remaining.end());
            }
            auto revised = *it;
            revised.expectedVersion = actual.version;
            revised.expectedTrail = actual.trail;
            for (const auto& empty : it->replay.prefix) {
                actual.cursor = empty.cursor;
                RecordDraw(it->replay.avoidLastN, empty.row, actual, false);
            }
            actual.cursor = it->proposed.cursor;
            actual.stopped = it->proposed.stopped;
            RecordDraw(it->replay.avoidLastN, it->row, actual, it->replay.heard);
            revised.proposed = std::move(actual);
            repairs.push_back({&*ticket, revised, std::move(revised), published->claimed});
        }
    }
    // All copies precede mutation. Erasing the suffix leaves room to
    // restore each published reservation without growing the pending list.
    AbandonSelection(start, history);
    for (auto& repair : repairs) {
        // Use the same stale revision as a clock rebase. Both copies still
        // match for an intervening Start; an unstarted draw must replan.
        repair.plan.revision = repair.reservation.revision =
            repair.claimed ? RevisionFor(history, repair.plan.proposed.key) : forever;
        *repair.ticket = std::move(repair.plan);
        const auto pos = std::lower_bound(pending.begin(), pending.end(), repair.reservation, Earlier);
        pending.insert(pos, std::move(repair.reservation));
    }
    return VN_OK;
} catch (...) { return VN_OUT_OF_MEMORY; }

void AbandonSelections(const Attempt& attempt, SelectionHistory& history, U64 atOrAfter) noexcept {
    AbandonMatching(history, [&](const auto& t) {
        return t.attempt == attempt && std::get<0>(OrderAt(t)) >= atOrAfter;
    });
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
    state->resetInterval = stamp->value;
    state->key = key;
    std::erase_if(history.pending, [&](const auto& t) { return t.proposed.key == key; });
    return VN_OK;
} catch (...) { return VN_OUT_OF_MEMORY; }

VnResult ReserveSelectionReset(const SelectionReset& requested, SelectionHistory& history) noexcept try {
    const auto reset = requested;
    if (reset.mixFrame == forever || reset.key.container == Id{}) return VN_INVALID_ARG;
    auto& pending = history.pendingResets;
    if (std::find(pending.begin(), pending.end(), reset) != pending.end()) return VN_OK;
    auto stamp = StateFor(history.revisions, reset.key);
    if (stamp != history.revisions.end()) {
        if (stamp->appliedFrame != forever && OrderAt(reset) <= AppliedAt(*stamp)) return VN_STALE_HANDLE;
        if (stamp->value == forever) return VN_BACKPRESSURE;
    }
    pending.reserve(pending.size() + 1);
    if (stamp == history.revisions.end()) {
        history.revisions.push_back({reset.key});
        stamp = std::prev(history.revisions.end());
    }
    const auto pos = std::upper_bound(pending.begin(), pending.end(), reset,
        [](const auto& a, const auto& b) { return OrderAt(a) < OrderAt(b); });
    pending.insert(pos, SelectionHistory::PendingReset{reset, stamp->value + 1});
    ++stamp->value;
    InvalidateAfter(reset, history);
    return VN_OK;
} catch (...) { return VN_OUT_OF_MEMORY; }

VnResult ApplySelectionReset(const SelectionReset& requested, SelectionHistory& history) noexcept try {
    const auto reset = requested;
    auto& pending = history.pendingResets;
    const auto it = std::find(pending.begin(), pending.end(), reset);
    if (it == pending.end()) return VN_STALE_HANDLE;
    const auto stamp = StateFor(history.revisions, reset.key);
    if (stamp == history.revisions.end()) return VN_STALE_HANDLE;
    if (std::any_of(pending.begin(), it, [&](const auto& r) { return r.key == reset.key; }) ||
        std::any_of(history.pending.begin(), history.pending.end(), [&](const auto& t) {
            return t.proposed.key == reset.key && OrderAt(t) < OrderAt(reset);
        })) return VN_BACKPRESSURE;
    auto state = StateFor(history.committed, reset.key);
    SelectionState fresh{.key = reset.key, .resetInterval = it->interval};
    if (state == history.committed.end()) history.committed.push_back(std::move(fresh));
    else *state = std::move(fresh);
    std::tie(stamp->appliedFrame, stamp->appliedSequence, stamp->appliedOrdinal) = OrderAt(reset);
    pending.erase(it);
    return VN_OK;
} catch (...) { return VN_OUT_OF_MEMORY; }

void AbandonSelectionReset(const SelectionReset& requested, SelectionHistory& history) noexcept {
    const auto reset = requested;
    auto& pending = history.pendingResets;
    const auto it = std::find(pending.begin(), pending.end(), reset);
    if (it == pending.end()) return;
    pending.erase(it);
    const auto stamp = StateFor(history.revisions, reset.key);
    if (stamp != history.revisions.end() && stamp->value != forever) ++stamp->value;
    InvalidateAfter(reset, history);
}

VnResult RebaseSelectionClock(TreePlan& plan, U64 mixOffset) noexcept {
    if (mixOffset == forever || std::any_of(plan.selections.begin(), plan.selections.end(),
        [&](const auto& t) { return t.start >= forever - mixOffset; })) return VN_INVALID_ARG;
    const bool moved = plan.origin.identity.mixOffset != mixOffset;
    plan.origin.identity.mixOffset = mixOffset;
    for (auto& t : plan.selections) {
        const auto* instance = InstanceAt(plan, t.instance);
        if (instance && instance->actualStart != forever) continue;
        t.mixFrame = t.start + mixOffset;
        if (moved) t.revision = forever;
    }
    return VN_OK;
}

static VnResult RecordReceipt(TreePlan& plan, const Receipt& receipt, SelectionHistory* commit) noexcept try {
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
        if (commit) {
            auto& history = *commit;
            const auto settled = [&](const SelectionTicket& t) {
                return t.attempt == event.attempt && t.instance == event.instance && t.start == event.frame;
            };
            const auto next = [&](const SelectionTicket& t) {
                return std::find_if(history.pending.begin(), history.pending.end(), [&](const auto& other) {
                    return other.proposed.key == t.proposed.key;
                });
            };
            // Either all draws settled by this start are committed, or none.
            std::size_t newKeys = 0;
            for (const auto& t : plan.selections) {
                if (!settled(t)) continue;
                const auto& key = t.proposed.key;
                if (PreviousReset(history, key, t)) return VN_BACKPRESSURE;
                const auto it = next(t);
                if (it == history.pending.end() || !SameReservation(*it, t))
                    return VN_STALE_HANDLE;
                const auto state = StateFor(history.committed, key);
                if (!Continues(*it, state == history.committed.end() ? nullptr : &*state))
                    return VN_STALE_HANDLE;
                if (state == history.committed.end()) ++newKeys;
            }
            history.committed.reserve(history.committed.size() + newKeys);
            for (const auto& t : plan.selections) {
                if (!settled(t)) continue;
                const auto it = next(t);
                const auto stamp = StateFor(history.revisions, t.proposed.key);
                if (stamp != history.revisions.end())
                    std::tie(stamp->appliedFrame, stamp->appliedSequence, stamp->appliedOrdinal) = OrderAt(*it);
                const auto state = StateFor(history.committed, t.proposed.key);
                if (state == history.committed.end()) history.committed.push_back(std::move(it->proposed));
                else *state = std::move(it->proposed);
                history.pending.erase(it);
            }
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

VnResult ApplyReceipt(TreePlan& plan, const Receipt& receipt, SelectionHistory& history) noexcept {
    return RecordReceipt(plan, receipt, &history);
}

void ReflectReceipt(TreePlan& plan, const Receipt& receipt) noexcept {
    // A continuation may already have pruned this event. Only exact matches
    // inherit its state, without consuming another selection ticket.
    (void)RecordReceipt(plan, receipt, nullptr);
}

} // namespace harken::music
