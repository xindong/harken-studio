#include "MusicPlanInternal.h"
#include "harken/core/detail/MusicBlend.h"

#include <cmath>
#include <numeric>
#include <ranges>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace harken::music::detail {

const Anchor* GetAnchor(const Continuation& c, InstanceId id) noexcept {
    auto found = std::lower_bound(c.anchors.begin(), c.anchors.end(), id,
        [](const auto& item, InstanceId key) { return item.id < key; });
    return found != c.anchors.end() && found->id == id ? &*found : nullptr;
}

std::vector<MusicPathStep> Path(const TreePlan& plan, const Continuation& c, InstanceId id) {
    std::vector<MusicPathStep> path;
    while (id) {
        const auto i = Find(plan, id);
        const auto* anchor = GetAnchor(c, id);
        if (i == plan.instances.end() || !i->parent || !anchor) break;
        path.push_back(anchor->edge);
        id = i->parent;
    }
    std::reverse(path.begin(), path.end());
    return path;
}

VnResult MakeFade(const Fade& f, const RuleHandle& rule, U32 rate, I64 sync, I64 firstAllowed,
                  bool input, bool elastic, std::optional<GainWindow>& out) {
    out.reset();
    if (!f.enabled) return VN_OK;
    Instant offset, duration, first, end;
    if (f.durationNs > INT64_MAX || !ToInstant(f.offsetNs, rate, nullptr, offset) ||
        !ToInstant(static_cast<I64>(f.durationNs), rate, nullptr, duration) ||
        !Add({sync}, offset, first)) return VN_INVALID_ARG;
    if (!input && first.frame < firstAllowed) first = {firstAllowed};
    if (!Add(first, duration, end)) return VN_INVALID_ARG;
    GainWindow g;
    g.kind = input ? GainKind::FadeIn : GainKind::FadeOut;
    g.first = g.originalFirst = first.frame;
    g.last = g.originalLast = end.frame;
    g.sync = sync;
    g.from = input ? 0.0f : 1.0f;
    g.to = input ? 1.0f : 0.0f;
    g.program = rule.program;
    g.resourceClosureToken = rule.resourceClosureToken;
    g.curve = f.curve;
    g.transition = true;
    if (input && elastic && firstAllowed > g.first && g.first < sync) {
        g.first = std::min(sync, firstAllowed);
        if (g.last < sync) g.last = sync;
    }
    out = g;
    return VN_OK;
}

// The root is either the whole layout or its just-completed DFS suffix.
// Intersect the audible intervals of every ancestor without reading PCM.
I64 AudibleStart(const Layout& layout, std::size_t root, I64 begin, I64 end,
                 const std::optional<GainWindow>& fade) {
    auto earliest = end;
    for (auto k = root; k < layout.nodes.size() && begin < earliest; ++k) {
        const auto& leaf = layout.nodes[k];
        if (!leaf.sound || leaf.omitted) continue;
        auto low = std::max(begin, leaf.start.frame);
        auto high = std::min(earliest, leaf.tail.frame);
        auto trim = [&](const GainWindow& g) {
            if (!g.from && !g.to) { low = high; return; }
            if (!g.from) low = std::max(low, g.first);
            if (!g.to) high = std::min(high, g.last);
            if (!g.program || g.curve >= g.program->curves.size() || low >= g.last || low >= high) return;
            const auto& curve = g.program->curves[g.curve];
            if (!curve.points.Fits(g.program->points.size()) || !curve.handles.Fits(g.program->handles.size()) ||
                curve.handles.count + 1u != curve.points.count) return;
            const auto points = g.program->points.subspan(curve.points.first, curve.points.count);
            const auto handles = g.program->handles.subspan(curve.handles.first, curve.handles.count);
            auto frame = [&](float x) {
                return g.first + static_cast<I64>(std::llround(x * static_cast<double>(g.last - g.first)));
            };
            for (std::size_t j = 0; j < handles.size() && low < high; ++j) {
                const auto& h = handles[j];
                if (!points[j].y && !points[j + 1].y && !h.h1y && !h.h2y && frame(points[j].x) <= low)
                    low = std::max(low, frame(points[j + 1].x));
            }
        };
        while (low < high) {
            const auto candidate = low;
            if (fade) trim(*fade);
            for (auto at = k; low < high; at = layout.nodes[at].parent) {
                const auto& d = layout.nodes[at];
                if (d.omitted) { low = high; break; }
                low = std::max(low, d.floor);
                high = std::min(high, d.limit);
                for (const auto& gain : d.gains) trim(gain);
                if (at == root) break;
                if (d.join && d.join->in) trim(*d.join->in);
            }
            // Clipping to another ancestor can land inside a later zero span.
            if (candidate == low) {
                if (low < high) earliest = low;
                break;
            }
        }
    }
    return earliest;
}

namespace {

const Clock* Ticks(const Draft& d) noexcept {
    if (d.segment) return &d.segment->clock;
    return d.isolated ? &d.isolated->clock : nullptr;
}

const Bounds* InheritedBounds(const Draft& d) noexcept {
    if (d.segment) return &d.segment->ticks;
    return d.isolated ? &d.isolated->ticks : nullptr;
}

bool Stamp(Instant anchor, I64 value, U32 rate, const Clock* clock, Instant& stamp) noexcept {
    Instant relative;
    return ToInstant(value, rate, clock, relative) && Add(anchor, relative, stamp);
}

VnResult SetBounds(Draft& d, const Bounds& b, U32 rate) noexcept {
    if (b.contentEnd < b.contentStart || b.exit < 0 ||
        !Stamp(d.entry, b.contentStart, rate, Ticks(d), d.start) ||
        !Stamp(d.entry, b.exit, rate, Ticks(d), d.exit) ||
        !Stamp(d.entry, b.contentEnd, rate, Ticks(d), d.tail) ||
        (b.exit && d.exit.frame <= d.entry.frame)) return VN_INVALID_ARG;
    d.start = std::min(d.entry, d.start);
    d.tail = std::max(d.exit, d.tail);
    d.end = d.exit > d.entry ? EndKind::Finite : EndKind::Empty;
    return VN_OK;
}

VnResult SetTimelineBounds(Draft& d, U32 rate) noexcept {
    const auto& view = *d.node.program;
    const auto& node = *d.node.handle;
    if (d.ref.kind == Kind::Segment) {
        if (node.detail >= view.segments.size()) return VN_BAD_PACK;
        d.segment = &view.segments[node.detail];
        return SetBounds(d, d.segment->ticks, rate);
    }
    if (d.ref.kind == Kind::Track) {
        if (node.detail >= view.tracks.size()) return VN_BAD_PACK;
        const auto& track = view.tracks[node.detail];
        if (!track.clips.Fits(view.clips.size())) return VN_BAD_PACK;
        const auto* bounds = InheritedBounds(d);
        if (!bounds && track.ownBounds < view.trackBounds.size()) bounds = &view.trackBounds[track.ownBounds];
        return bounds ? SetBounds(d, *bounds, rate) : VN_BAD_PACK;
    }
    return VN_CAPABILITY_UNAVAILABLE;
}

// The instances are not mounted yet, but they will be numbered in the order
// of the layout.
Place PlaceAt(const Layout& layout, const TreePlan* plan, std::size_t index, I64 frame) noexcept {
    while (index != SIZE_MAX && layout.nodes[index].entry.frame >= frame) index = layout.nodes[index].parent;
    if (index == SIZE_MAX) return layout.outside;
    Place place{layout.depth, !index && layout.owner ? layout.owner : (plan ? plan->nextInstance : 1) + index};
    for (auto i = layout.nodes[index].parent; i != SIZE_MAX; i = layout.nodes[i].parent) ++place.depth;
    return place;
}

void Continuous(Draft& d, EndKind end = EndKind::Continuous) noexcept {
    d.exit = d.tail = {INT64_MAX};
    d.end = end;
}

U64 MixFrame(const Identity& id, U64 frame) noexcept {
    return frame + std::min(forever - frame, id.mixOffset);
}

U64 LogicalFrame(const Layout& layout, I64 frame) noexcept {
    const auto origin = layout.pickup ? layout.pickup->first : layout.first;
    const auto base = origin == INT64_MIN ? 0 : origin;
    const auto elapsed = frame > base ? static_cast<U64>(frame) - static_cast<U64>(base) : 0;
    return layout.now + std::min(forever - layout.now, elapsed);
}

U64 ChoiceFrame(const Layout& layout, I64 entry) noexcept {
    return layout.handoff && layout.handoff->entry == entry
        ? layout.handoff->onset : LogicalFrame(layout, entry);
}

const SelectionRow* Row(const Draft& d, U32 ordinal) noexcept {
    const auto& c = *Config(d.node);
    for (const auto& row : d.node.program->Rows(c)) if (row.stableRowOrdinal == ordinal) return &row;
    return nullptr;
}

bool UsesHistory(const Container& config) noexcept {
    return config.mode == Mode::Single ||
           (config.mode == Mode::Queue && (config.order == Order::Random || config.resumeFromLast));
}

PlanInputs::ChoiceVersion Version(const SelectionHistory& history, const SelectionKey& key) {
    const auto active = std::find_if(history.committed.begin(), history.committed.end(),
        [&](const auto& state) { return state.key == key; });
    // Replacing or abandoning a reservation advances its revision. Appending
    // a ticket or committing a draw can change the projection without doing so.
    const auto pending = std::count_if(history.pending.begin(), history.pending.end(),
        [&](const auto& t) { return t.proposed.key == key; });
    return {key, RevisionFor(history, key), active == history.committed.end() ? 0 : active->version,
            static_cast<std::size_t>(pending)};
}

void Observe(PlanInputs& inputs, const SelectionHistory& history, const SelectionKey& key) {
    if (std::none_of(inputs.choices.begin(), inputs.choices.end(), [&](const auto& v) { return v.key == key; }))
        inputs.choices.push_back(Version(history, key));
}

void StampInputs(PlanInputs& inputs, const ReadContext& read, const Identity& id) {
    inputs.token = read.resourceClosureToken;
    inputs.contentRevision = read.contentRevision;
    inputs.ruleRevision = read.ruleRevision;
    inputs.mixOffset = id.mixOffset;
}

// Projection also sees unstarted draws mounted by sibling queues, before
// ReserveSelections publishes them. An instance identifies one draw and
// its mix frame determines its position relative to resets and other draws.
auto PlannedDraws(const TreePlan& plan, const PlanInputs& inputs) {
    return plan.selections | std::views::filter([&](const auto& draw) {
        if (std::none_of(inputs.choices.begin(), inputs.choices.end(), [&](const auto& v) {
                return v.key == draw.proposed.key;
            })) return false;
        const auto instance = Find(plan, draw.instance);
        return instance != plan.instances.end() && instance->actualStart == forever;
    }) | std::views::transform([](const auto& draw) { return std::pair{draw.instance, draw.mixFrame}; });
}

void SaveDraws(PlanInputs& inputs, const TreePlan* plan) {
    if (!plan || inputs.choices.empty()) return;
    inputs.planned.clear();
    for (auto draw : PlannedDraws(*plan, inputs)) inputs.planned.push_back(draw);
}

bool SameChoices(const PlanInputs& inputs, const TreePlan& plan, const SelectionHistory& history) noexcept {
    if (inputs.choices.empty()) return true;
    return inputs.mixOffset == plan.origin.identity.mixOffset &&
           std::all_of(inputs.choices.begin(), inputs.choices.end(),
               [&](const auto& v) { return v == Version(history, v.key); }) &&
           std::ranges::equal(inputs.planned, PlannedDraws(plan, inputs));
}

bool CanResume(const PlanInputs& inputs, const ReadContext& read, const TreePlan& plan,
               const SelectionHistory& history) {
    if (inputs.token != read.resourceClosureToken || inputs.contentRevision != read.contentRevision ||
        inputs.ruleRevision != read.ruleRevision || !SameChoices(inputs, plan, history)) return false;
    for (const auto& input : inputs.variables) {
        float value;
        if (!read.variable || read.variable(read.context, input.variable, value) != VN_OK || value != input.value)
            return false;
    }
    return true;
}

} // namespace

bool CanResumeLayout(const Layout& layout, const ReadContext& read, const TreePlan& plan,
                     const SelectionHistory& history) {
    if (layout.inputs.mixOffset != plan.origin.identity.mixOffset || !CanResume(layout.inputs, read, plan, history) ||
        (layout.probe && !CanResume(layout.probe->inputs, read, plan, history))) return false;
    return std::all_of(layout.nodes.begin(), layout.nodes.end(), [&](const auto& node) {
        return !node.exitLead.inputs || CanResume(*node.exitLead.inputs, read, plan, history);
    });
}

PickupScan::Reach& PickupScan::At(std::size_t index) {
    const auto block = index / (width * width);
    if (blocks.size() <= block) blocks.resize(block + 1);
    const auto writable = []<class T>(std::shared_ptr<T>& slot) -> T& {
        if (!slot) slot = std::make_shared<T>();
        else if (slot.use_count() > 1) slot = std::make_shared<T>(*slot);
        return *slot;
    };
    auto& pages = writable(blocks[block]);
    return writable(pages[index / width % width])[index % width];
}

namespace {

void RowOrder(const ResolvedNode& node, Work& work) {
    const auto rows = node.program->Rows(*Config(node));
    work.order.resize(rows.size());
    std::iota(work.order.begin(), work.order.end(), 0u);
    std::sort(work.order.begin(), work.order.end(), [&](U32 a, U32 b) {
        return rows[a].authoredOrder < rows[b].authoredOrder;
    });
}

// An empty row ends a Single's turn, and a Queue passes it in no time, but
// either was drawn. Until a body follows, keep one entry per selector with
// the version from before the first of these draws.
void Collect(std::vector<Draw>& draws, Draw next) {
    for (auto& old : draws) if (old.proposed.key == next.proposed.key) {
        old.replay.prefix.push_back({old.row, old.proposed.cursor});
        old.replay.prefix.insert(old.replay.prefix.end(), next.replay.prefix.begin(), next.replay.prefix.end());
        old.proposed = std::move(next.proposed);
        old.row = next.row;
        return;
    }
    draws.push_back(std::move(next));
}

void Collect(std::vector<Draw>& draws, std::vector<Draw>& later) {
    for (auto& draw : later) Collect(draws, std::move(draw));
    later.clear();
}

Draw Settle(const Container& config, U32 row, SelectionState state, U64 at, bool heard) {
    Draw draw{std::move(state), 0, 0, at, row};
    draw.replay.avoidLastN = config.avoidLastN;
    draw.replay.rotation = config.order == Order::Random && config.discipline == RandomDisciplineV1::Rotation;
    draw.replay.heard = heard;
    draw.expectedVersion = draw.proposed.version;
    draw.expectedTrail = draw.proposed.trail;
    Record(config, row, draw.proposed, heard);
    return draw;
}

// The next occurrence settles every draw which led nowhere before it.
void Attach(std::vector<Draw>& silent, Draft& next) {
    if (next.proposal) std::erase_if(silent, [&](const auto& draw) {
        if (draw.proposed.key != next.proposal->proposed.key) return false;
        next.proposal->replay.prefix = draw.replay.prefix;
        next.proposal->replay.prefix.push_back({draw.row, draw.proposed.cursor});
        next.proposal->expectedVersion = draw.expectedVersion;
        next.proposal->expectedTrail = draw.expectedTrail;
        return true;
    });
    Collect(silent, next.silent);
    next.silent = std::exchange(silent, {});
}

// A draw follows another one if it was made in the same reset interval.
bool Follows(const SelectionState& later, const SelectionState& state) noexcept {
    return later.resetInterval == state.resetInterval && later.version > state.version;
}

// Such draws stay on the path until a body follows, so later choices at the
// same moment already see them.
const SelectionState* Unsettled(const Layout& layout, const SelectionKey& key) noexcept {
    for (auto frame = layout.stack.rbegin(); frame != layout.stack.rend(); ++frame)
        for (const auto* draws : {&frame->silent, &layout.nodes[frame->index].silent})
            for (const auto& draw : *draws)
                if (draw.proposed.key == key) return &draw.proposed;
    return nullptr;
}

SelectionState ProjectChoice(const Identity& id, const ResolvedNode& node, const SelectionHistory& history,
                             const SelectionTicket& ticket, Layout& layout, const TreePlan* plan) {
    auto initial = Project(id, node, history, ticket, plan);
    // An unknown exit needs all reachable time intervals. An unmounted
    // draw can move with the start of a sliced Locate, even without a pause.
    const bool moving = !plan || (plan->continuation && plan->continuation->locateUntil);
    if ((layout.nextProjection || moving) && UsesHistory(*Config(node))) {
        auto consider = [&](U64 frame) {
            if (frame < ticket.mixFrame || frame == forever) return;
            // Same-frame order is resolved by Project. Also visit the first
            // frame on which all writes at the boundary have taken effect.
            const auto next = frame + (frame == ticket.mixFrame);
            if (layout.nextProjection)
                *layout.nextProjection = std::min(*layout.nextProjection, next - id.mixOffset);
            else layout.validFor = std::min(layout.validFor, next - ticket.mixFrame);
        };
        for (const auto& reset : history.pendingResets)
            if (reset.key == initial.key) consider(reset.mixFrame);
        auto draws = [&](const auto& selections) {
            for (const auto& t : selections)
                if (t.proposed.key == initial.key) consider(t.mixFrame == forever ? t.start : t.mixFrame);
        };
        draws(history.pending);
        if (plan && layout.nextProjection) draws(plan->selections);
        // Draft draws move with a sliced Locate. Only an unknown exit
        // can cross them without also moving the rest of the layout.
        if (layout.nextProjection) draws(layout.projections);
    }
    for (const auto& prior : layout.projections) {
        if (prior.proposed.key == initial.key && prior.mixFrame <= ticket.mixFrame &&
            SameSelectionInterval(history, prior, ticket))
            initial = prior.proposed;
    }
    if (const auto* silent = Unsettled(layout, initial.key); silent && Follows(*silent, initial)) initial = *silent;
    return initial;
}

void ExcludeRow(std::vector<U32>& excluded, U32 row) {
    excluded.insert(std::lower_bound(excluded.begin(), excluded.end(), row), row);
}

VnResult SelectSingle(const Identity& id, Layout& layout, SelectionState state) {
    auto& w = layout.stack.back();
    auto& d = layout.nodes[w.index];
    const auto& config = *Config(d.node);
    const SelectionRow* row;
    if (config.order == Order::Sequence) {
        if (state.stopped || !config.rows.count) return VN_OK;
        if (state.cursor >= config.rows.count) return VN_INVALID_ARG;
        // Keep positions in authored order, just like a sequential queue.
        // Mark each visit locally so a wrap cannot retry an empty row.
        if (w.order.empty()) RowOrder(d.node, w);
        auto& index = w.order[state.cursor];
        if (index == absent) return VN_OK;
        row = &d.node.program->Rows(config)[index];
        index = absent;
        if (state.cursor + 1 < config.rows.count) ++state.cursor;
        else if (config.sequenceEnd == SequenceEndPolicyV1::Wrap) state.cursor = 0;
        else state.stopped = true;
    } else {
        if (w.order.size() >= config.rows.count) return VN_OK;
        U32 picked = absent;
        const auto rc = PickRandom(id, d.node, layout.path, w.order, state, picked);
        if (rc != VN_OK || picked == absent) return rc;
        row = Row(d, picked);
        if (!row) return VN_BAD_PACK;
    }
    const auto ordinal = row->stableRowOrdinal;
    if (row->repeat.total != 1) {
        if (d.role == Role::Stem) return VN_BAD_PACK;
        // Once a body starts, pin this row for the rest of its repeats.
        auto& q = w.queue.emplace();
        q.row = ordinal;
        q.hasInfiniteRepeat = row->repeat.infinite != 0;
        q.lottery = std::move(state);
        w.next = d.entry;
    } else {
        w.members.push_back({ordinal, row->childOrdinal, 1.0f});
        w.single = std::move(state);
    }
    return VN_OK;
}

// Where a Queue picks up again, as an index into its authored order.
U32 ResumedRow(const Container& config, RowsView<SelectionRow> rows, const std::vector<U32>& order,
               const SelectionState& state) noexcept {
    if (!config.resumeFromLast || state.lastRow == absent) return absent;
    const auto row = std::find_if(order.begin(), order.end(), [&](U32 r) {
        return rows[r].stableRowOrdinal == state.lastRow;
    });
    return row == order.end() ? absent : static_cast<U32>(row - order.begin());
}

VnResult Initialize(const ReadContext& latest, const Identity& id, const SelectionHistory& history, Layout& layout,
                    const TreePlan* plan) {
    auto& work = layout.stack.back();
    auto& d = layout.nodes[work.index];
    ReadContext read;
    if (const auto rc = SelectTargetReader(latest, d.edge.ownerClosureToken, d.ref, read, d.retained);
        rc != VN_OK) return rc;
    read.choiceInputs = latest.choiceInputs;
    d.resourceClosureToken = read.resourceClosureToken;
    d.retained |= d.resourceClosureToken != latest.resourceClosureToken;
    d.start = d.exit = d.tail = d.entry;
    work.initialized = true;
    if (d.ref.kind == Kind::Sound) {
        // An occupancy probe needs no media, duration or voice reservation.
        if (layout.probing) { Continuous(d); return VN_OK; }
        if (!read.sound) return VN_INVALID_ARG;
        auto& facts = d.sound.emplace();
        const auto status = read.sound(read.context, d.ref, layout.path, facts);
        if (status != VN_OK) return status;
        if (!facts.contentRevision) facts.contentRevision = read.contentRevision;
        if (!facts.resourceClosureToken) facts.resourceClosureToken = read.resourceClosureToken;
        if (facts.source.mixRate != read.mixRate) return VN_INVALID_ARG;
        U64 frames{};
        const auto rc = Duration(facts, frames);
        if (rc == VN_CAPABILITY_UNAVAILABLE) { Continuous(d, EndKind::Unknown); return VN_OK; }
        if (rc != VN_OK) return rc;
        if (frames == forever) { Continuous(d); return VN_OK; }
        if (frames > INT64_MAX || !Add(d.entry, {static_cast<I64>(frames)}, d.exit)) return VN_INVALID_ARG;
        d.tail = d.exit;
        d.end = frames ? EndKind::Finite : EndKind::Empty;
        return VN_OK;
    }
    if (!read.resolve) return VN_INVALID_ARG;
    const auto status = read.resolve(read.context, d.ref, d.node);
    if (status != VN_OK) return status;
    if (!d.node || d.node.handle->self.stableId != d.ref.stableId || d.node.handle->self.kind != d.ref.kind)
        return VN_BAD_PACK;
    if (d.ref.kind != Kind::Segment && !d.segment && !d.isolated && d.node.segmentContext) {
        d.isolated = d.node.segmentContext;
        d.role = Role::Stem;
    }
    if (d.role == Role::Stem) d.enterRule = false;
    d.node.role = d.role;
    const auto& view = *d.node.program;
    const auto& node = *d.node.handle;
    if (!node.children.Fits(view.children.size())) return VN_BAD_PACK;
    if (d.ref.kind == Kind::Segment || d.ref.kind == Kind::Track)
        return SetTimelineBounds(d, read.mixRate);
    const auto* config = Config(d.node);
    if (!config || !config->rows.Fits(view.rows.size())) return VN_BAD_PACK;
    if (config->mode == Mode::Match || config->mode == Mode::Blend) {
        const auto rc = ReadGrid(read, d.node, work.members);
        if (rc != VN_OK) return rc;
        if (config->mode == Mode::Blend)
            d.grids.push_back({d.ref, d.resourceClosureToken, d.retained, none, work.members});
        if (StartsAllBlendChildren(*config, d.role)) {
            for (const auto& child : view.Children(node)) {
                if (std::none_of(work.members.begin(), work.members.end(), [&](const auto& member) {
                    return member.childStableOrdinal == child.ordinal;
                })) work.members.push_back({absent, child.ordinal, 0.0f});
            }
        }
        if (Live(config) && d.role != Role::Stem) {
            Continuous(d);
            d.exitLead = {};
        }
        return VN_OK;
    }
    const auto when = ChoiceFrame(layout, d.entry.frame);
    d.projectedAt = when;
    const auto ticket = Ticket(id, when, plan ? plan->nextInstance + work.index : work.index + 1,
                               PlaceAt(layout, plan, work.index, d.entry.frame));
    auto initial = ProjectChoice(id, d.node, history, ticket, layout, plan);
    if (layout.handoff && layout.handoff->entry == d.entry.frame && plan && UsesHistory(*config)) {
        // A different row may have a longer pickup. Do not let it reach
        // back across the very reset or draw that made this choice valid.
        const auto first = SelectionWindowStart(*plan, history, initial.key, when);
        const auto entry = LogicalFrame(layout, d.entry.frame);
        Instant start;
        if (!Add(d.entry, {Limit(first) - Limit(entry)}, start)) return VN_INVALID_ARG;
        d.floor = std::max(d.floor, start.frame);
    }
    if (config->mode == Mode::Single) return SelectSingle(id, layout, std::move(initial));
    if (config->mode != Mode::Queue) return VN_BAD_PACK;
    auto& q = work.queue.emplace();
    q.lottery = std::move(initial);
    q.loops = config->queueLoop;
    if (read.queueLoop) {
        const auto rc = read.queueLoop(read.context, d.ref, layout.path, q.loops);
        if (rc != VN_OK) return rc;
    }
    if (!q.loops.infinite && !q.loops.total) return VN_BAD_PACK;
    work.next = d.entry;
    const auto rows = view.Rows(*config);
    RowOrder(d.node, work);
    if (config->order == Order::Sequence && !work.order.empty()) {
        if (config->initialCursor >= work.order.size()) return VN_BAD_PACK;
        q.index = config->initialCursor;
        q.hasInfiniteRepeat = std::any_of(rows.begin(), rows.end(), [](const auto& row) {
            return row.repeat.infinite != 0;
        });
    }
    if (const auto last = ResumedRow(*config, rows, work.order, q.lottery); last < work.order.size()) {
        q.row = q.lottery.lastRow;
        if (config->order == Order::Sequence) q.index = last;
    }
    return VN_OK;
}

VnResult ChildAt(Layout& layout, U32 ordinal, U32 occurrence, Draft& child) {
    auto& work = layout.stack.back();
    const auto& d = layout.nodes[work.index];
    const auto* edge = FindChild(*d.node.program, *d.node.handle, ordinal);
    if (!edge) return VN_BAD_PACK;
    child.ref = edge->target;
    child.parent = work.index;
    child.edge = {d.ref.kind, d.ref.stableId, ordinal, occurrence, {}, d.resourceClosureToken};
    child.retained = d.retained;
    child.floor = d.floor;
    child.limit = d.limit;
    child.entry = d.entry;
    child.pickupThrough = std::max(d.pickupThrough, d.entry.frame);
    if (d.ref.kind != Kind::Track && (d.segment || d.isolated)) {
        child.segment = d.segment;
        child.isolated = d.isolated;
        child.role = Role::Stem;
    }
    return VN_OK;
}

// LayoutTree charges one step for each input, candidate or graph edge.
// Only the regular layout pass reads variables, chooses rows or opens media.
VnResult ScanPickup(const ReadContext& read, Layout& layout) {
    auto& scan = *layout.scan;
    const auto& work = layout.stack.back();
    auto& track = layout.nodes[work.index];
    const auto& view = *track.node.program;
    const auto& owner = *track.node.handle;
    const auto reach = [&](const Node* node) -> auto& {
        return scan.At(static_cast<std::size_t>(node - view.nodes.data()));
    };
    // Another program can own the selector. The enclosing clip's direct
    // link is still known, even when its descendants are not in this view.
    const auto branchLead = [&](const Child* edge) -> U64& {
        return scan.At(view.nodes.size() + static_cast<std::size_t>(edge - view.Children(owner).data())).lead;
    };
    if (scan.source < layout.nodes.size()) {
        const auto& source = layout.nodes[scan.source];
        if (source.parent == work.index)
            scan.branch = FindChild(view, owner, source.edge.childOrdinal);
        const auto& lead = source.exitLead;
        if (source.deferredExit && lead.candidateLead && lead.inputs && scan.choice < lead.inputs->choices.size()) {
            if (!scan.branch) return VN_BAD_PACK;
            auto& branch = branchLead(scan.branch);
            branch = std::max(branch, lead.candidateLead);
            scan.longest = std::max(scan.longest, branch);
            const auto& key = lead.inputs->choices[scan.choice++].key;
            if (const auto* node = FindNode(view, key.container)) {
                auto& frames = reach(node).lead;
                frames = std::max(frames, lead.candidateLead);
            }
        } else {
            ++scan.source;
            scan.choice = 0;
        }
        return VN_OK;
    }

    // Propagate the longest relevant fade through the graph. A cached
    // zero also rules out every later clip referencing the same subtree.
    const auto gap = [&] { return static_cast<U64>(scan.start.frame) - static_cast<U64>(layout.through); };
    const auto record = [&](U64 lead) {
        if (scan.current) {
            auto& parent = reach(scan.current).lead;
            parent = std::max(parent, lead);
        } else if (gap() < lead) {
            track.pickupThrough = std::max(track.pickupThrough, scan.start.frame + 1);
        }
    };
    const auto visit = [&](const PlayableRefV1& ref) {
        if (ref.kind == Kind::Sound) return;
        const auto* node = FindNode(view, ref.stableId);
        if (!node || !node->children.Fits(view.children.size())) return;
        auto& hit = reach(node);
        if (hit.next != absent || hit.lead == scan.longest) return record(hit.lead);
        hit.parent = scan.current;
        hit.next = 0;
        scan.current = node;
    };
    if (scan.current) {
        auto& top = reach(scan.current);
        if (top.lead == scan.longest || top.next == scan.current->children.count) {
            scan.current = top.parent;
            record(top.lead);
        } else {
            visit(view.Children(*scan.current)[top.next++].target);
        }
        return VN_OK;
    }

    const auto clips = view.Clips(view.tracks[owner.detail]);
    if (scan.longest && scan.clip < clips.size()) {
        const auto index = scan.clip++;
        const auto& clip = clips[work.order.empty() ? index : work.order[index]];
        if (!Stamp(track.entry, clip.start, read.mixRate, Ticks(track), scan.start)) return VN_INVALID_ARG;
        if (scan.start.frame < track.limit && gap() < scan.longest) {
            if (const auto* edge = FindChild(view, owner, clip.childOrdinal)) {
                const auto lead = branchLead(edge);
                if (gap() < lead) record(lead);
                else visit(edge->target);
            }
            return VN_OK;
        }
    }
    layout.scan.reset();
    return VN_OK;
}

bool ShuffleQueue(const Container& config) noexcept {
    return config.mode == Mode::Queue && config.order == Order::Random &&
           config.discipline == RandomDisciplineV1::Rotation;
}

void ProjectLottery(Cursor& cursor, SelectionState state) {
    // A shared selector can already have draws in the new interval.
    // Reset only the exclusions, never the number of remaining slots.
    if (cursor.lottery.resetInterval != state.resetInterval) cursor.excluded.clear();
    cursor.lottery = std::move(state);
}

VnResult NextChild(const ReadContext& read, const Identity& id, const SelectionHistory& history, Layout& layout,
                   Draft& child, const Work* probeOwner, const TreePlan* plan) {
    auto& w = layout.stack.back();
    auto& d = layout.nodes[w.index];
    if (d.sound || (layout.probing && (d.ref.kind != Kind::Container || d.role == Role::Stem ||
                                     d.end == EndKind::Continuous))) return VN_OK;
    const auto& view = *d.node.program;
    const auto& node = *d.node.handle;
    if (d.ref.kind == Kind::Segment) {
        if (w.position >= node.children.count) return VN_OK;
        const auto& edge = view.Children(node)[w.position++];
        return ChildAt(layout, edge.ordinal, absent, child);
    }
    if (d.ref.kind == Kind::Track) {
        if (layout.boundsOnly) return VN_OK;
        const auto clips = view.Clips(view.tracks[node.detail]);
        // Fixed placements consume shared draws in start order. Keep the
        // original order for ties and retain all authored clip identities.
        if (!w.position && !std::ranges::is_sorted(clips, {}, &Clip::start)) {
            w.order.resize(clips.size());
            std::iota(w.order.begin(), w.order.end(), 0u);
            std::stable_sort(w.order.begin(), w.order.end(), [&](U32 a, U32 b) {
                return clips[a].start < clips[b].start;
            });
        }
        while (w.position < clips.size()) {
            const auto index = w.position++;
            const auto& clip = clips[w.order.empty() ? index : w.order[index]];
            if (clip.duration <= 0 || clip.start > INT64_MAX - clip.duration) return VN_BAD_PACK;
            const auto* clock = Ticks(d);
            Instant first, last;
            if (!Stamp(d.entry, clip.start, read.mixRate, clock, first) ||
                !Stamp(d.entry, clip.start + clip.duration, read.mixRate, clock, last) ||
                first.frame >= last.frame) return VN_INVALID_ARG;
            if (last.frame <= std::max(layout.first, d.floor) || first.frame >= d.limit) continue;
            if (layout.pickup && first.frame >= layout.through) continue;
            if (!w.index && first.frame < layout.clipFrom) continue;
            // A later clip may own the draw that determines an earlier fade.
            // Only extend the contiguous prefix, including ties at its last frame.
            if (layout.rolling && first.frame >= std::max({layout.through, d.entry.frame, d.pickupThrough})) {
                if (w.pickupFrom < layout.nodes.size()) {
                    auto& scan = layout.scan.emplace();
                    scan.source = w.pickupFrom;
                    scan.clip = index;
                    w.pickupFrom = SIZE_MAX;
                    --w.position;
                    return VN_OK;
                }
                d.nextClip = first;
                return VN_OK;
            }
            const auto rc = ChildAt(layout, clip.childOrdinal, clip.occurrenceOrdinal, child);
            if (rc != VN_OK) return rc;
            child.entry = first;
            child.floor = std::max(child.floor, first.frame);
            child.limit = std::min(child.limit, last.frame);
            child.fixed = child.enterRule = true;
            child.edge.clipId = clip.clipId;
            for (bool input : {true, false}) {
                const I64 length = input ? clip.fadeIn : clip.fadeOut;
                if (!length) continue;
                if (length < 0 || length > clip.duration) return VN_BAD_PACK;
                Instant inner;
                if (!Stamp(d.entry, clip.start + (input ? length : clip.duration - length),
                           read.mixRate, clock, inner)) return VN_INVALID_ARG;
                GainWindow g;
                g.kind = input ? GainKind::FadeIn : GainKind::FadeOut;
                g.first = input ? first.frame : inner.frame;
                g.last = input ? inner.frame : last.frame;
                g.from = input ? 0 : 1;
                g.to = input ? 1 : 0;
                child.gains.push_back(g);
            }
            return VN_OK;
        }
        return VN_OK;
    }
    const auto& config = *Config(d.node);
    if (w.queue) {
        auto& q = *w.queue;
        if (q.terminal || w.next.frame >= d.limit) return VN_OK;
        if (layout.seeking && config.order == Order::Sequence && !q.index && !q.repeat)
            w.passStart = w.next;
        if (q.row == absent) {
            const auto& order = probeOwner ? probeOwner->order : w.order;
            if (order.empty()) return VN_OK;
            if (config.order == Order::Sequence) {
                q.row = view.Rows(config)[order[q.index]].stableRowOrdinal;
            } else {
                // The first draw was projected at entry. Later draws and
                // forecasts share the history at the next audible seam.
                // A seek uses its private permutation only to locate a body.
                if (!q.scan && (q.excluded.empty() || ShuffleQueue(config)) &&
                    (probeOwner || w.previous != SIZE_MAX)) {
                    const auto instance = (plan ? plan->nextInstance : 1) + layout.nodes.size();
                    const auto at = Ticket(id, ChoiceFrame(layout, w.next.frame), instance,
                                           PlaceAt(layout, plan, w.index, w.next.frame));
                    ProjectLottery(q, ProjectChoice(id, d.node, history, at, layout, plan));
                }
                const auto rc = PickRandom(id, d.node, layout.path, q.excluded, q.scan ? *q.scan : q.lottery, q.row);
                if (rc != VN_OK || q.row == absent) return rc;
            }
        }
        const auto* row = Row(d, q.row);
        if (!row || (!row->repeat.infinite && !row->repeat.total)) return VN_BAD_PACK;
        const auto rc = ChildAt(layout, row->childOrdinal, row->occurrenceOrdinal, child);
        if (rc != VN_OK) return rc;
        child.row = q.row;
        child.repeat = q.repeat;
        child.iteration = q.loop;
        child.entry = w.entrance ? w.entrance->entry : w.next;
        child.exitByParent = true;
        // The outgoing ramp can begin before the next row's first clip.
        // Include clips exactly on that seam in the same preparation group.
        if (w.previous != SIZE_MAX && child.entry.frame < INT64_MAX) {
            const auto& prior = layout.nodes[w.previous];
            RuleHandle rule;
            const auto status = RuleFor(read, d.resourceClosureToken, d.node,
                ChildEnd(prior.edge.childOrdinal), ChildEnd(child.edge.childOrdinal), rule, d.retained);
            if (status != VN_OK) return status;
            if (rule.rule->fadeOut.enabled && rule.rule->fadeOut.offsetNs < 0)
                child.pickupThrough = std::max(child.pickupThrough, child.entry.frame + 1);
        }
        return VN_OK;
    }
    while (w.position < w.members.size()) {
        const auto& weight = w.members[w.position++];
        const bool blend = config.mode == Mode::Blend;
        if (blend && !StartsAllBlendChildren(config, d.role) && weight.weight <= 0)
            continue;
        const auto* row = Row(d, weight.stableRowOrdinal);
        if (!row && !blend) return VN_BAD_PACK;
        const auto rc = ChildAt(layout, weight.childStableOrdinal, row ? row->occurrenceOrdinal : absent, child);
        if (rc != VN_OK) return rc;
        child.row = weight.stableRowOrdinal;
        if (blend) {
            if (d.role != Role::Stem) {
                child.fixed = child.enterRule = true;
                child.floor = std::max(child.floor, child.entry.frame);
            }
            auto& gain = child.gains.emplace_back();
            gain.kind = GainKind::Region;
            gain.from = gain.to = weight.weight;
        } else {
            d.selected = ChildEnd(row->childOrdinal);
            if (config.mode == Mode::Single || !Live(&config)) {
                child.enterRule = d.enterRule;
                child.exitByParent = d.exitByParent;
            }
        }
        return VN_OK;
    }
    return VN_OK;
}

bool Translate(Instant, I64, I64&) noexcept;
bool Translate(Instant, GainWindow&) noexcept;

// Preserve all choices and sample phases when the incoming pickup needs
// more time than the outgoing row provides. Parent clip bounds stay fixed.
bool Postpone(Layout& layout, std::size_t root, const Draft& owner, Instant delay) {
    auto move = [&](Instant& stamp) {
        return stamp.frame == INT64_MAX || Add(stamp, delay, stamp);
    };
    auto shift = [&](I64& frame) { return Translate(delay, frame, frame); };
    auto advance = [&](Transition& t) {
        return shift(t.motive) && shift(t.sync) && shift(t.lock) &&
               (t.end == INT64_MAX || shift(t.end)) &&
               (!t.in || Translate(delay, *t.in)) && (!t.out || Translate(delay, *t.out));
    };
    for (auto i = root; i < layout.nodes.size(); ++i) {
        auto& d = layout.nodes[i];
        if (!move(d.entry) || !move(d.start) || !move(d.exit) || !move(d.tail) || !move(d.nextClip)) return false;
        if (d.floor > owner.floor && !shift(d.floor)) return false;
        if (d.limit < owner.limit) {
            if (!shift(d.limit)) return false;
            d.limit = std::min(d.limit, owner.limit);
        }
        for (auto& gain : d.gains) if (!Translate(delay, gain)) return false;
        if (i != root && d.join && !advance(*d.join)) return false;
        if (d.leave && !advance(*d.leave)) return false;
    }
    return true;
}

VnResult Join(const ReadContext& read, Draft& owner, Draft* old, Draft* target,
              I64 sync, I64 motive, Transition& t, Layout& layout) {
    const auto from = old ? ChildEnd(old->edge.childOrdinal) : none;
    const auto to = target ? ChildEnd(target->edge.childOrdinal) : none;
    t.targetClosureToken = target ? target->resourceClosureToken : 0;
    const Change* retained = nullptr;
    if (owner.parent == SIZE_MAX && layout.upcoming < layout.reserved.size()) {
        const auto& original = layout.reserved[layout.upcoming++];
        if (layout.upcoming == 1 && old) motive = std::max(motive, Limit(layout.now));
        if (original.from == from && original.to == to) {
            // A pending descendant can reserve the operation before the
            // source has a finite exit. Only an actual sync can delay it,
            // and only while the source still ends where it did.
            if (layout.upcoming == 1 && original.sync != forever && original.sync >= layout.now &&
                (original.seam == forever || Limit(original.seam) == sync)) retained = &original;
            t.replacement = original.attempt;
            ++t.replacement.attempt;
            t.replacement.contentRevision = read.contentRevision;
            t.rule = original.rule;
        }
    }
    if (!t.rule.rule) {
        const auto status = RuleFor(read, owner.resourceClosureToken, owner.node, from, to, t.rule, owner.retained);
        if (status != VN_OK) return status;
    }
    const auto& rule = *t.rule.rule;
    t.motive = motive;
    t.seam = t.sync = t.lock = sync;
    if (target) {
        const auto index = static_cast<std::size_t>(target - layout.nodes.data());
        if (retained && Limit(retained->sync) > sync) {
            Instant delay;
            if (!Subtract({Limit(retained->sync)}, {sync}, delay) ||
                !Postpone(layout, index, owner, delay)) return VN_INVALID_ARG;
            sync = t.sync = Limit(retained->sync);
        }
        auto rc = MakeFade(rule.fadeIn, t.rule, read.mixRate, sync, motive, true, false, t.in);
        if (rc != VN_OK) return rc;
        const auto first = rule.preEntry && !(owner.fixed && !old)
            ? AudibleStart(layout, index, target->start.frame, sync, t.in) : sync;
        if (old && first < motive) {
            if (rule.whenLate == Late::StayOnTime) t.timing = Reason::Elastic;
            else {
                t.timing = Reason::Postponed;
                Instant delay;
                if (!Subtract({motive}, {first}, delay) || !Postpone(layout, index, owner, delay) ||
                    !Translate(delay, sync, sync)) return VN_INVALID_ARG;
                t.sync = sync;
            }
            rc = MakeFade(rule.fadeIn, t.rule, read.mixRate, sync, motive, true,
                          t.timing == Reason::Elastic, t.in);
            if (rc != VN_OK) return rc;
        } else if (retained) {
            t.motive = motive = Limit(retained->due);
            t.timing = retained->timingReason;
        }
        t.lock = std::max(first, motive);
        target->floor = std::max(target->floor, t.lock);
    }
    if (old) {
        const auto rc = MakeFade(rule.fadeOut, t.rule, read.mixRate, sync, motive, false, false, t.out);
        if (rc != VN_OK) return rc;
        t.end = rule.postExit ? old->tail.frame : old->exit.frame;
        if (t.out) t.end = std::min(t.end, t.out->last);
    }
    return VN_OK;
}

// A deterministic period can be skipped arithmetically. Its fractional
// part stays in the anchor so the Nth seam is rounded exactly once.
U64 SkipCount(Instant first, Instant period, I64 seek, U64 maxSkip) noexcept {
    if (first.frame >= seek || period.frame <= 0 || !maxSkip) return 0;
    const auto distance = static_cast<U64>(seek) - static_cast<U64>(first.frame);
    U64 low = 0, high = std::min(maxSkip, distance / static_cast<U64>(period.frame));
    while (low < high) {
        const auto n = low + (high - low) / 2 + 1;
        Instant offset, at;
        if (Scale(period, n, offset) && Add(first, offset, at) && at.frame <= seek) low = n;
        else high = n - 1;
    }
    return low;
}

void NextRow(Cursor& q, const Container& config) {
    if (config.mode == Mode::Single) {
        q.terminal = true;
        return;
    }
    // Every visited Shuffle row occupies one slot, even when it has
    // no body. Its ordinal is ineligible until the next pass.
    if (ShuffleQueue(config)) ExcludeRow(q.excluded, q.row);
    q.repeat = 0;
    q.recorded = false;
    q.row = absent;
    if (++q.index < config.rows.count) return;
    q.index = 0;
    ++q.loop;
    q.terminal = !q.occupied || (!q.loops.infinite && q.loop >= q.loops.total);
    q.occupied = false;
    q.excluded.clear();
}

void AdvanceRow(Cursor& cursor, const Container& config, const SelectionRow& row) {
    if (!row.repeat.infinite && cursor.repeat + 1 >= row.repeat.total) NextRow(cursor, config);
    else ++cursor.repeat;
}

// The cursor after the preceding body is still the pre-skip cursor.
std::vector<GridPreview>& SkippedGrids(Layout& layout) {
    auto& w = layout.stack.back();
    return w.previous == SIZE_MAX ? layout.nodes[w.index].grids : layout.nodes[w.previous].after->skipped;
}

// A row can be tried several times at one moment. Its grids stay the same.
void Preview(std::vector<GridPreview>& checks, GridPreview check) {
    if (std::none_of(checks.begin(), checks.end(), [&](const auto& old) {
            return old.ref.stableId == check.ref.stableId && old.token == check.token &&
                   old.revisionOnly == check.revisionOnly;
        })) checks.push_back(std::move(check));
}

void DiscardEmptyChild(Layout& layout) {
    auto& w = layout.stack.back();
    const auto& child = layout.nodes[w.child];
    // Preserve the actual draw order, including hidden nested selectors.
    auto& checks = SkippedGrids(layout);
    bool known = false;
    for (auto i = w.child; i < layout.nodes.size(); ++i) {
        auto& skipped = layout.nodes[i];
        if (const auto* mode = Config(skipped.node); mode && mode->mode == Mode::Match) {
            Preview(checks, {skipped.ref, skipped.resourceClosureToken, skipped.retained, skipped.selected});
            known = true;
        }
        known |= !skipped.grids.empty();
        for (auto& grid : skipped.grids) Preview(checks, std::move(grid));
    }
    if (!known) Preview(checks, {child.ref, child.resourceClosureToken, child.retained, none, {}, true});
    layout.leaves = w.priorLeaves;
    layout.nodes.resize(w.child);
}

// Rows are only counted up to a requested position. Passing one is not a
// draw, so a Single on the way looks for its next body at once.
bool Passing(const Layout& layout) noexcept {
    if (!layout.seeking && !layout.pickup) return false;
    const auto first = layout.pickup ? layout.pickup->first : layout.first;
    auto frame = layout.stack.rbegin();
    // A Single picks its row where it starts, whatever repeats are counted.
    if (Config(layout.nodes[frame->index].node)->mode == Mode::Single) ++frame;
    for (; frame != layout.stack.rend(); ++frame) {
        if (frame->queue) return frame->next.frame < first;
        if (!Config(layout.nodes[frame->index].node)) break;
    }
    return false;
}

void OpenRow(const ResolvedNode& node, const SelectionRow& row, U64 token, bool retained,
             std::vector<Candidate>& open) {
    const auto& config = *Config(node);
    if (config.order == Order::Random &&
        !(config.discipline == RandomDisciplineV1::Rotation ? row.orderWeight : row.frequencyWeight)) return;
    if (const auto* child = FindChild(*node.program, *node.handle, row.childOrdinal))
        open.push_back({child->target, {Kind::Container, node.handle->self.stableId, child->ordinal,
                                        row.occurrenceOrdinal, {}, token}, retained});
}

// An empty draw says nothing about the next one. Look for any body a later
// draw can still reach, reading every grid as it is now. Each call takes
// one candidate, so that LayoutTree can charge it and stop in between.
VnResult FindBody(const ReadContext& latest, const Identity& id, const SelectionHistory& history, Layout& layout,
                  const TreePlan* plan, BodySearch& search, std::vector<GridPreview>& checks) {
    auto& open = search.open;
    auto next = open.back();
    open.pop_back();
    if (next.ref.kind == Kind::Sound) {
        search.found = true;
        return VN_OK;
    }
    ReadContext read;
    if (const auto rc = SelectTargetReader(latest, next.edge.ownerClosureToken, next.ref, read, next.retained);
        rc != VN_OK) return rc;
    const auto token = read.resourceClosureToken;
    const bool retained = next.retained || token != latest.resourceClosureToken;
    ResolvedNode node;
    if (!read.resolve) return VN_INVALID_ARG;
    if (const auto rc = read.resolve(read.context, next.ref, node); rc != VN_OK) return rc;
    if (!node) return VN_BAD_PACK;
    if (!search.visited.insert(node.handle.programView).second) return VN_OK;
    const auto* config = Config(node);
    if (!config || node.segmentContext) {
        Draft timed;
        timed.ref = next.ref;
        timed.node = node;
        timed.isolated = node.segmentContext;
        const auto rc = config ? SetBounds(timed, timed.isolated->ticks, read.mixRate)
                               : SetTimelineBounds(timed, read.mixRate);
        if (rc != VN_OK) return rc;
        search.found = timed.end == EndKind::Finite;
        return VN_OK;
    }
    const auto rows = node.program->Rows(*config);
    if (config->mode == Mode::Match || config->mode == Mode::Blend) {
        if (Live(config)) {
            search.found = true;
            return VN_OK;
        }
        std::vector<ContinuousGridWeight> members;
        read.choiceInputs = latest.choiceInputs;
        if (const auto rc = ReadGrid(read, node, members); rc != VN_OK) return rc;
        const bool match = config->mode == Mode::Match, all = StartsAllBlendChildren(*config, Role::Paragraph);
        Preview(checks, {next.ref, token, retained,
                         match && !members.empty() ? ChildEnd(members.front().childStableOrdinal) : none,
                         match ? std::vector<ContinuousGridWeight>{} : members});
        for (const auto& child : node.program->Children(*node.handle)) {
            if (all || std::any_of(members.begin(), members.end(), [&](const auto& member) {
                    return member.childStableOrdinal == child.ordinal && member.weight > 0;
                })) open.push_back({child.target, {Kind::Container, next.ref.stableId, child.ordinal, absent, {}, token},
                                   retained});
        }
        return VN_OK;
    }
    U32 first = 0;
    Work order;
    RowOrder(node, order);
    if (config->order == Order::Sequence) {
        // A sequence may be over, and a single pass skips what comes
        // before the row it starts with.
        const auto state = ProjectChoice(id, node, history, search.at, layout, plan);
        if (UsesHistory(*config)) Observe(layout.inputs, history, state.key);
        if (config->mode == Mode::Single) {
            if (config->sequenceEnd != SequenceEndPolicyV1::Wrap)
                first = state.stopped ? config->rows.count : state.cursor;
        } else {
            auto loops = config->queueLoop;
            if (read.queueLoop) {
                const auto rc = read.queueLoop(read.context, next.ref, {&next.edge, 1}, loops);
                if (rc != VN_OK) return rc;
            }
            if (!loops.infinite && loops.total == 1) {
                first = ResumedRow(*config, rows, order.order, state);
                if (first == absent) first = config->initialCursor;
            }
        }
    }
    for (; first < order.order.size(); ++first)
        OpenRow(node, rows[order.order[first]], token, retained, open);
    return VN_OK;
}

// The row leaves nothing to hear. A pass without any body ends the list,
// unless the next one can still draw something else.
void LeaveRow(Layout& layout, const SelectionTicket& at) {
    auto& w = layout.stack.back();
    const auto& d = layout.nodes[w.index];
    auto& q = *w.queue;
    const auto& config = *Config(d.node);
    if (!q.recorded && (config.mode == Mode::Single || config.order == Order::Random)) {
        q.scan.reset();
        auto draw = Settle(config, q.row, std::move(q.lottery), at.start, false);
        q.lottery = draw.proposed;
        Collect(w.silent, std::move(draw));
    }
    if (config.mode == Mode::Queue && !q.occupied && q.index + 1 == config.rows.count &&
        (q.loops.infinite || q.loop + 1 < q.loops.total)) {
        auto& search = layout.search.emplace();
        search.scope = BodySearch::NextPass;
        search.at = at;
        for (const auto& other : d.node.program->Rows(config))
            OpenRow(d.node, other, d.resourceClosureToken, d.retained, search.open);
        return;
    }
    NextRow(q, config);
}

// An empty row takes no time, yet it was drawn like any other. Its next
// repeat draws again, unless nothing it could draw has a body either.
void SkipRow(const Identity& id, Layout& layout, const TreePlan* plan) {
    auto& w = layout.stack.back();
    const auto& d = layout.nodes[w.index];
    const auto& q = *w.queue;
    const auto& row = *Row(d, q.row);
    auto& child = layout.nodes[w.child];
    const auto at = Ticket(id, ChoiceFrame(layout, w.next.frame), (plan ? plan->nextInstance : 1) + w.child,
                           PlaceAt(layout, plan, w.index, w.next.frame));
    const bool again = !child.silent.empty() && (row.repeat.infinite || q.repeat + 1 < row.repeat.total);
    const Candidate same{child.ref, child.edge, child.retained};
    Collect(w.silent, child.silent);
    DiscardEmptyChild(layout);
    if (!again) return LeaveRow(layout, at);
    auto& search = layout.search.emplace();
    search.at = at;
    search.open.push_back(same);
}

VnResult ContinueSearch(const ReadContext& read, const Identity& id, const SelectionHistory& history,
                        Layout& layout, const TreePlan* plan) {
    if (!layout.search->Done()) {
        const auto rc = FindBody(read, id, history, layout, plan, *layout.search, SkippedGrids(layout));
        if (rc != VN_OK) return rc;
    }
    if (!layout.search->Done()) return VN_OK;
    const auto search = std::move(*layout.search);
    layout.search.reset();
    auto& w = layout.stack.back();
    auto& q = *w.queue;
    if (search.scope == BodySearch::NextPass) {
        q.occupied = search.found;
        NextRow(q, *Config(layout.nodes[w.index].node));
    } else if (search.found) {
        ++q.repeat;
    } else {
        LeaveRow(layout, search.at);
    }
    return VN_OK;
}

void IncludeBlendMember(EndKind& end, Instant& tail, EndKind member, Instant memberTail) noexcept {
    // A tail can extend the mix without supplying a body of its own.
    // Keep the body's end kind independent of the longest contributor.
    tail = std::max(tail, memberTail);
    if (end == EndKind::Empty || member == EndKind::Continuous ||
        (member == EndKind::Unknown && end != EndKind::Continuous)) end = member;
}

VnResult Returned(const ReadContext& read, const Identity& id, Layout& layout, const TreePlan* plan) {
    auto& w = layout.stack.back();
    auto& d = layout.nodes[w.index];
    auto& child = layout.nodes[w.child];
    const auto* config = Config(d.node);
    if (!config) return VN_OK;
    const bool empty = child.end == EndKind::Empty || child.exit <= child.entry;
    if (empty && config->mode == Mode::Single && w.previous == SIZE_MAX && (!w.queue || !w.queue->repeat) &&
        Passing(layout)) {
        if (config->order == Order::Random) ExcludeRow(w.order, child.row);
        DiscardEmptyChild(layout);
        auto state = w.queue ? std::move(w.queue->lottery) : std::move(*w.single);
        w.queue.reset();
        w.single.reset();
        w.members.clear();
        w.position = 0;
        d.selected = none;
        return SelectSingle(id, layout, std::move(state));
    }
    if (!w.queue) {
        if (w.single) {
            auto draw = Settle(*config, child.row, std::move(*w.single), d.projectedAt, !empty);
            w.single.reset();
            if (empty) {
                Collect(d.silent, std::move(draw));
                Collect(d.silent, child.silent);
                DiscardEmptyChild(layout);
                d.selected = none;
                return VN_OK;
            }
            child.proposal = std::move(draw);
        } else if (empty && !(Live(config) && config->mode == Mode::Blend && d.role == Role::Paragraph)) {
            // A live region keeps its own onset. Any other member settles
            // its draws with the start of the group.
            Collect(d.silent, child.silent);
        }
        if (config->mode == Mode::Blend) {
            if (!Live(config)) {
                d.deferred |= child.deferred;
                IncludeBlendMember(d.end, d.tail, child.end, child.tail);
                d.exit = d.tail;
            }
        } else {
            if (!layout.probing && Live(config) && d.enterRule) {
                auto& join = child.join.emplace();
                const auto rc = Join(read, d, nullptr, &child, child.entry.frame,
                                     std::min(child.entry.frame, child.start.frame), join, layout);
                if (rc != VN_OK) return rc;
            }
            d.start = {std::max(child.floor, child.start.frame)};
            if (!Live(config)) {
                d.tail = child.tail;
                d.exit = child.exit;
                d.end = child.end;
                d.deferred = child.deferred;
            }
        }
        return VN_OK;
    }
    auto& q = *w.queue;
    const auto* row = Row(d, q.row);
    if (!row) return VN_BAD_PACK;
    if (layout.pickup && layout.pickup->owner == w.index) {
        layout.first = layout.pickup->first;
        layout.through = layout.pickup->through;
        layout.projections = std::move(layout.pickup->projections);
        layout.pickup.reset();
        layout.seeking = true;
        if (!empty) {
            auto& old = layout.nodes[w.previous];
            Transition join;
            const auto rc = Join(read, d, &old, &child, child.entry.frame,
                                 std::max(old.floor, old.start.frame), join, layout);
            if (rc != VN_OK) return rc;
            // No occurrence, lottery ticket or media mapping from the probe
            // survives. Revisit this same row with its final exact entry.
            w.entrance = std::make_shared<Work::Entrance>(child.entry, std::move(join));
            layout.leaves = w.priorLeaves;
            layout.nodes.resize(w.child);
            return VN_OK;
        }
    }
    // A nested selector may resolve to a different length on each pass.
    // A Sound is fixed here, and a Track/Segment owns its authored bounds.
    if (child.ref.kind == Kind::Container || child.end != EndKind::Finite || child.deferred ||
        child.start < child.entry)
        w.passStart.reset();
    if (empty) {
        if (!Passing(layout)) {
            SkipRow(id, layout, plan);
            return VN_OK;
        }
        DiscardEmptyChild(layout);
        if (config->mode == Mode::Queue && config->order == Order::Random &&
            config->discipline == RandomDisciplineV1::Draw && !q.repeat) {
            // Look for a body in the same slot, unless a repeat has already
            // used it.
            ExcludeRow(q.excluded, q.row);
            q.row = absent;
            if (q.excluded.size() == config->rows.count) q.terminal = true;
        } else NextRow(q, *config);
        return VN_OK;
    }
    if (layout.probing) {
        // The ordinary selector and empty-row retry above have found a body.
        // Do not join, record a draw or expand any of its repeats.
        d.selected = ChildEnd(row->childOrdinal);
        d.end = child.end;
        d.exit = child.exit;
        d.tail = child.tail;
        q.terminal = true;
        return VN_OK;
    }
    if (child.end == EndKind::Unknown && !child.deferred && (row->repeat.infinite || row->repeat.total > 1 ||
        config->rows.count > 1 || q.loops.infinite || q.loops.total > 1)) return VN_CAPABILITY_UNAVAILABLE;
    const auto previous = w.previous;
    if (previous != SIZE_MAX || d.enterRule) {
        auto* old = previous == SIZE_MAX ? nullptr : &layout.nodes[previous];
        child.prior = previous;
        if (w.entrance) {
            child.join = w.entrance->join;
            child.floor = std::max(child.floor, child.join->lock);
            w.entrance.reset();
        } else {
            const auto rc = Join(read, d, old, &child, child.entry.frame,
                old ? std::max(old->floor, old->start.frame) : std::min(child.entry.frame, child.start.frame),
                child.join.emplace(), layout);
            if (rc != VN_OK) return rc;
        }
        // Settle each row's tail once its outgoing rule is known. An
        // earlier row may remain audible longer than the final row.
        if (old && !old->omitted) {
            const auto end = child.join->end;
            d.tail = std::max(d.tail, old->tail.frame > end ? Instant{end} : old->tail);
        }
    }
    q.occupied = true;
    const bool single = config->mode == Mode::Single;
    const bool lastRepeat = !row->repeat.infinite && q.repeat + 1 >= row->repeat.total;
    // A seek skips the tails of past rows. The last Single instance has
    // no successor, so its own release is still part of this selection.
    const auto through = single && lastRepeat ? std::max(child.exit.frame, child.tail.frame) : child.exit.frame;
    const bool elapsed = layout.seeking && child.end == EndKind::Finite && through <= layout.first;
    if (!q.recorded) {
        if (single || config->order == Order::Random || config->resumeFromLast) {
            if (elapsed) {
                if (!single && !q.repeat && config->order == Order::Random) {
                    if (!q.scan) q.scan = q.lottery;
                    Record(*config, q.row, *q.scan);
                }
            } else {
                q.scan.reset();
                child.proposal = Settle(*config, q.row, std::move(q.lottery), d.projectedAt, true);
                if (!single) q.lottery = child.proposal->proposed;
                q.recorded = true;
            }
        }
        if (!ShuffleQueue(*config)) q.excluded.clear();
    }
    Attach(w.silent, child);
    if (previous == SIZE_MAX && d.selected == none) {
        // Keep the first occurrence's pickup even when jumping over repeats.
        d.start = {std::max(child.start.frame, child.floor)};
        d.selected = ChildEnd(child.edge.childOrdinal);
    }
    if (elapsed && !lastRepeat &&
        (child.ref.kind == Kind::Track || child.ref.kind == Kind::Segment || child.ref.kind == Kind::Sound)) {
        Instant period, nextStart;
        if (!Subtract(child.exit, child.entry, period)) return VN_INVALID_ARG;
        // A Single's default seam cannot postpone a pickup that fits inside
        // the preceding body. Keep the current body and any incoming pickup.
        const bool fixedPeriod = child.start >= child.entry ||
            (single && child.floor <= child.entry.frame &&
             Add(child.start, period, nextStart) && nextStart >= child.entry);
        const U64 remaining = row->repeat.infinite ? forever - q.repeat : row->repeat.total - 1 - q.repeat;
        const U64 skip = fixedPeriod ? SkipCount(child.entry, period, layout.first, remaining) : 0;
        if (skip) {
            q.repeat += skip;
            if (!Scale(period, skip, period) || !Add(child.entry, period, w.next)) return VN_INVALID_ARG;
            layout.leaves = w.priorLeaves;
            layout.nodes.resize(w.child);
            return VN_OK;
        }
    }
    d.end = child.end;
    if (child.end != EndKind::Finite) d.tail = child.tail;
    d.exit = w.next = child.exit;
    w.previous = w.child;
    if (elapsed) child.omitted = true;
    if (child.exit.frame <= child.entry.frame) return VN_INVALID_ARG;
    AdvanceRow(q, *config, *row);
    if (child.omitted && w.passStart && !q.terminal && !q.index && !q.repeat) {
        Instant period;
        if (!Subtract(w.next, *w.passStart, period)) return VN_INVALID_ARG;
        const auto available = q.loops.infinite ? forever - q.loop : q.loops.total - 1 - q.loop;
        const auto passes = SkipCount(w.next, period, std::min(layout.first, d.limit), available);
        if (passes) {
            Instant delta;
            if (!Scale(period, passes, delta) || !Add(child.entry, delta, child.entry) ||
                !Add(child.start, delta, child.start) || !Add(child.exit, delta, child.exit) ||
                !Add(child.tail, delta, child.tail)) return VN_INVALID_ARG;
            child.iteration += passes;
            q.loop += passes;
            d.exit = w.next = child.exit;
        }
    }
    child.after = q;
    // An occupied infinite repeat has no natural handoff to its parent.
    // Keep planning local seams, without expanding the parent fade window.
    if (q.loops.infinite || row->repeat.infinite) d.exitLead = {};
    // A nested queue may yet replace an unstarted infinite row. Keep the
    // cursor after its parent occurrence, but do not forecast a successor.
    if (child.end != EndKind::Finite && !child.deferred) { q.terminal = true; return VN_OK; }
    // A sibling still to be visited can change which exit rule wins.
    // Mount the ordinary window first, then expand from the shared timeline.
    d.deferredExit = child.entry.frame > layout.through && d.exitLead.inputs &&
        !d.exitLead.inputs->choices.empty() && std::any_of(layout.stack.begin(), layout.stack.end(),
            [&](const auto& frame) {
                const auto& node = layout.nodes[frame.index];
                if (node.ref.kind == Kind::Track)
                    return frame.position < node.node.program->tracks[node.node.handle->detail].clips.count;
                if (node.ref.kind == Kind::Segment)
                    return frame.position < node.node.handle->children.count;
                return frame.position < frame.members.size();
            });
    if (d.deferredExit && d.exitLead.candidateLead) {
        // Revisit only tracks with new dependencies since their previous scan.
        for (auto& frame : layout.stack)
            if (layout.nodes[frame.index].ref.kind == Kind::Track)
                frame.pickupFrom = std::min(frame.pickupFrom, frame.child);
    }
    const auto beyond = d.deferredExit || (child.entry.frame > layout.through &&
        static_cast<U64>(child.entry.frame) - static_cast<U64>(layout.through) >
            d.exitLead.At(MixFrame(id, LogicalFrame(layout, child.entry.frame))));
    if (child.deferred || (!q.terminal && w.next.frame < d.limit && (beyond || w.next.frame >= layout.suspendAt))) {
        d.pending = q;
        d.deferred = true;
        Continuous(d, q.loops.infinite || row->repeat.infinite ? EndKind::Continuous : EndKind::Unknown);
        w.queue->terminal = true;
    }
    if (child.omitted) {
        // The next handoff needs only the immediately preceding row, not
        // a retained tree for every skipped draw on a long random seek.
        if (previous != SIZE_MAX && layout.nodes[previous].omitted) {
            layout.nodes[previous] = std::move(child);
            w.previous = previous;
        }
        layout.leaves = w.priorLeaves;
        layout.nodes.resize(w.previous + 1);
    }
    return VN_OK;
}

VnResult ApplyExitLead(const ReadContext& read, const Draft& owner, Draft& source, Endpoint to,
                       U64 first = 0, U64 last = forever) {
    if (to == none && owner.exitByParent) return VN_OK;
    RuleHandle rule;
    const auto rc = RuleFor(read, owner.resourceClosureToken, owner.node, ChildEnd(source.edge.childOrdinal),
                            to, rule, owner.retained);
    if (rc != VN_OK) return rc;
    const auto& fade = rule.rule->fadeOut;
    if (!fade.enabled || fade.offsetNs >= 0) return VN_OK;
    Instant offset;
    if (!ToInstant(fade.offsetNs, read.mixRate, nullptr, offset) || offset.frame == INT64_MIN)
        return VN_INVALID_ARG;
    const auto frames = static_cast<U64>(-offset.frame);
    auto& lead = source.exitLead;
    if (!first && last == forever) lead.fixed = std::max(lead.fixed, frames);
    else if (frames > lead.fixed && first < last) lead.timed.push_back({first, last, frames});
    return VN_OK;
}

// A final run of fixed bodies has an exact exit even before its later
// occurrences are mounted. Use the same fractional period as a seek.
std::optional<Instant> FixedExit(const Layout& layout, std::size_t index) {
    // A fixed Match or Single takes its exit directly from the selected child.
    while (!layout.stack[index].queue) {
        const auto* config = Config(layout.nodes[layout.stack[index].index].node);
        if (!config || Live(config) || config->mode == Mode::Blend || ++index == layout.stack.size()) return {};
    }
    const auto& frame = layout.stack[index];
    if (frame.child == SIZE_MAX) return {};
    const auto& body = layout.nodes[frame.child];
    if (body.end != EndKind::Finite || body.ref.kind == Kind::Container || body.start < body.entry) return {};
    const auto& source = layout.nodes[frame.index];
    const auto& cursor = *frame.queue;
    const auto& config = *Config(source.node);
    if (config.mode == Mode::Queue && (cursor.index + 1 != config.rows.count || cursor.loops.infinite ||
        cursor.loop + 1 != cursor.loops.total)) return {};
    // A published cursor has already advanced past this occurrence.
    if (layout.checkingExit && !cursor.repeat) return {};
    const auto* row = Row(source, body.row);
    if (!row || row->repeat.infinite || body.repeat >= row->repeat.total) return {};
    Instant period, run, exit;
    if (!Subtract(body.exit, body.entry, period) || !Scale(period, row->repeat.total - body.repeat, run) ||
        !Add(body.entry, run, exit)) return {};
    return exit;
}

void ProjectDraw(const Layout& layout, const Identity& id, const TreePlan* plan, std::size_t index, I64 frame,
                 const SelectionState& state, std::vector<SelectionTicket>& draws) {
    const auto earlier = std::find_if(draws.begin(), draws.end(), [&](const auto& t) {
        return t.proposed.key == state.key;
    });
    // Draws before an occurrence are settled with it, when those inside of
    // it are already known.
    if (earlier != draws.end() && Follows(earlier->proposed, state)) return;
    const auto start = LogicalFrame(layout, frame);
    auto& draw = earlier == draws.end() ? draws.emplace_back() : *earlier;
    draw = Ticket(id, start, plan ? plan->nextInstance + index : index + 1);
    draw.proposed = state;
}

// Only a populated queue about to suspend needs its ancestors' exit rules.
// Run the same layout loop on a private cursor through the first occupied
// successor. The real cursor, selection history and media remain untouched.
VnResult PrepareExit(const ReadContext& read, const Identity& id, const SelectionHistory& history,
                     Layout& layout, U64 projection, const TreePlan* plan) {
    for (std::size_t i = 1; i < layout.stack.size(); ++i) {
        auto& frame = layout.stack[i];
        if (frame.leadReady) continue;
        frame.leadReady = true;
        auto& source = layout.nodes[frame.index];
        if (source.ref.kind != Kind::Container || source.end == EndKind::Continuous) continue;
        auto& parent = layout.stack[i - 1];
        const auto& owner = layout.nodes[parent.index];
        if (!Config(owner.node)) continue;
        if (!parent.queue) {
            source.exitLead = owner.exitLead;
            continue;
        }
        const auto& q = *parent.queue;
        const auto* row = Row(owner, source.row);
        if (!row) return VN_BAD_PACK;
        if (projection == layout.now && !q.loops.infinite && !row->repeat.infinite)
            source.exitLead = owner.exitLead;
        const auto& config = *Config(owner.node);
        if (config.mode != Mode::Queue) continue;
        // A clip or transport cut owns an exact tie with the natural seam.
        // NextChild and Close cannot schedule either a successor or an outro.
        const auto exit = FixedExit(layout, i);
        if (exit && exit->frame >= owner.limit) {
            source.exitLead = {};
            continue;
        }
        // Only the active rule table is authoritative without a newer owner.
        if (owner.retained || !HasLatest(read) || !owner.resourceClosureToken ||
            owner.resourceClosureToken == read.resourceClosureToken) {
            if (!config.rules.Fits(owner.node.program->rules.size())) return VN_BAD_PACK;
            const auto rules = owner.node.program->Rules(config);
            I64 earliest = 0;
            for (const auto& rule : rules)
                if (rule.fadeOut.enabled && (rule.from.kind == EndpointKind::Any ||
                    rule.from == ChildEnd(row->childOrdinal)))
                    earliest = std::min(earliest, rule.fadeOut.offsetNs);
            if (!earliest) continue;
            Instant offset;
            if (!ToInstant(earliest, read.mixRate, nullptr, offset) || offset.frame == INT64_MIN)
                return VN_INVALID_ARG;
            // This bound only discovers sibling inputs. Only the winning
            // rule below can advance the queue or reserve a fade.
            auto& lead = source.exitLead.candidateLead;
            lead = std::max(lead, static_cast<U64>(-offset.frame));
        }
        auto cursor = q;
        if (!layout.checkingExit) {
            cursor.occupied = true;
            if (!ShuffleQueue(config)) cursor.excluded.clear();
            // The skipped permutation locates the current row. Beyond that
            // audible row, use the same selection history as playback.
            cursor.scan.reset();
            AdvanceRow(cursor, config, *row);
        }
        if (cursor.terminal) {
            if (const auto rc = ApplyExitLead(read, owner, source, none); rc != VN_OK) return rc;
            continue;
        }
        if (parent.order.empty()) RowOrder(owner.node, parent);
        layout.probe = std::make_shared<Layout>();
        layout.probeParent = i - 1;
        auto& probe = *layout.probe;
        probe.probing = true;
        const auto when = exit ? LogicalFrame(layout, exit->frame) : projection;
        probe.now = when;
        if (exit) probe.first = exit->frame;
        else probe.nextProjection = forever;
        // Inherit dependencies only along this branch. Sibling queues can
        // keep advancing while a different selection is reset.
        if (source.exitLead.inputs) probe.inputs = *source.exitLead.inputs;
        StampInputs(probe.inputs, read, id);
        // A direct target may itself have an incoming edge in the path.
        probe.path.assign(layout.path.begin(), layout.path.end() - (layout.stack.size() - i));
        probe.projections = layout.projections;
        // A repeat activates the child again. Its selector must see the
        // draws on the occupied path even before that path has unwound.
        if (!layout.checkingExit) {
            for (const auto& active : layout.stack) {
                const auto& owner = layout.nodes[active.index];
                const auto& child = layout.nodes[active.child];
                const auto start = std::max(child.floor, child.start.frame);
                const auto project = [&](const SelectionState& state) {
                    ProjectDraw(layout, id, plan, active.child, start, state, probe.projections);
                };
                for (const auto* silent : {&owner.silent, &active.silent, &child.silent})
                    for (const auto& draw : *silent) project(draw.proposed);
                if (child.proposal) {
                    project(child.proposal->proposed);
                } else if (active.single || (active.queue && !active.queue->recorded)) {
                    const auto& mode = *Config(owner.node);
                    if (!UsesHistory(mode)) continue;
                    auto draw = active.single ? *active.single : active.queue->lottery;
                    Record(mode, child.row, draw);
                    project(draw);
                }
            }
        }
        if (config.order == Order::Random) Observe(probe.inputs, history, cursor.lottery.key);
        auto& root = probe.nodes.emplace_back();
        root.ref = owner.ref;
        root.node = owner.node;
        root.resourceClosureToken = owner.resourceClosureToken;
        root.retained = owner.retained;
        root.segment = owner.segment;
        root.isolated = owner.isolated;
        if (exit) root.limit = owner.limit;
        else if (owner.limit != INT64_MAX) {
            const auto end = LogicalFrame(layout, owner.limit);
            root.limit = Limit(end - std::min(end, when));
        }
        auto& work = probe.stack.emplace_back();
        work.initialized = true;
        if (exit) work.next = *exit;
        work.queue = std::move(cursor);
        break;
    }
    return VN_OK;
}

// The old transport can still consume selection memory during a seek.
// Only the part before the requested position uses the private replay.
bool Replaying(const Layout& layout, const Draft& node) {
    const auto first = layout.pickup ? layout.pickup->first : layout.first;
    return (layout.seeking || layout.pickup) && node.entry.frame < first;
}

VnResult Close(const ReadContext& read, const Identity& id, const SelectionHistory& history,
               Layout& layout, const TreePlan* plan) {
    auto& w = layout.stack.back();
    auto& d = layout.nodes[w.index];
    d.schedulesRows = w.queue.has_value();
    if (w.queue && w.previous != SIZE_MAX && !d.pending && d.end == EndKind::Finite) {
        auto& old = layout.nodes[w.previous];
        auto end = old.tail;
        if (!d.exitByParent && !old.omitted && old.exit.frame < d.limit) {
            const auto rc = Join(read, d, &old, nullptr, old.exit.frame,
                                 std::max(old.floor, old.start.frame), old.leave.emplace(), layout);
            if (rc != VN_OK) return rc;
            if (old.leave->end < end.frame) end = {old.leave->end};
        }
        d.tail = std::max(d.tail, end);
    }
    if (d.role == Role::Stem && Config(d.node)) {
        const auto* bounds = InheritedBounds(d);
        if (!bounds) return VN_BAD_PACK;
        const auto rc = SetBounds(d, *bounds, read.mixRate);
        if (rc != VN_OK) return rc;
    }
    // A list which ends in silence settles its last draws at that point.
    if (w.previous == SIZE_MAX) Collect(d.silent, w.silent);
    else if (auto& last = layout.nodes[w.previous]; !layout.probing && !last.omitted) {
        Collect(last.silentAfter, w.silent);
        for (const auto& draw : last.silentAfter)
            ProjectDraw(layout, id, plan, w.previous, last.exit.frame, draw.proposed, layout.projections);
    }
    // The state of a list can also leave nothing to draw. Keep it with the
    // other previews before a containing queue can discard this branch.
    const auto* config = Config(d.node);
    if (!layout.probing && d.end == EndKind::Empty && config && UsesHistory(*config) &&
        !Unsettled(layout, SelectionKeyFor(id, d.node))) {
        const auto at = Ticket(id, d.projectedAt, (plan ? plan->nextInstance : 1) + w.index,
                               PlaceAt(layout, plan, w.index, d.entry.frame));
        auto input = ProjectChoice(id, d.node, history, at, layout, plan);
        d.grids.push_back({d.ref, d.resourceClosureToken, d.retained, none, {}, true,
                           std::make_shared<SelectionState>(std::move(input))});
    }
    if (w.index != 0) layout.path.pop_back();
    layout.stack.pop_back();
    return VN_OK;
}

} // namespace

VnResult LayoutTree(const ReadContext& read, const Identity& id, const SelectionHistory& history,
                    Layout& active, Service& service, const TreePlan* plan) {
    active.workExhausted = false;
    active.rolling = service.instances != forever || service.leaves != forever;
    StampInputs(active.inputs, read, id);
    if ((!active.checkingExit && active.nodes.size() > service.instances) || active.leaves > service.leaves)
        return service.capacityResult;
    if (active.probe && active.probe.use_count() > 1) active.probe = std::make_shared<Layout>(*active.probe);
    while (!active.stack.empty()) {
        if (!service.work) {
            SaveDraws(active.inputs, plan);
            if (active.probe) SaveDraws(active.probe->inputs, plan);
            active.workExhausted = true;
            return VN_BACKPRESSURE;
        }
        if (service.work != forever) --service.work;
        if (active.probe && active.probe->stack.empty()) {
            const auto& parent = active.stack[active.probeParent];
            auto& source = active.nodes[parent.child];
            const auto next = active.probe->nextProjection.value_or(forever);
            const auto first = !active.probe->nextProjection || active.probe->now == active.now
                ? 0 : MixFrame(id, active.probe->now);
            const auto rc = ApplyExitLead(read, active.nodes[parent.index], source, active.probe->nodes[0].selected,
                                          first, MixFrame(id, next));
            if (rc != VN_OK) return rc;
            active.validFor = std::min(active.validFor, active.probe->validFor);
            SaveDraws(active.probe->inputs, plan);
            source.exitLead.inputs = std::make_shared<PlanInputs>(std::move(active.probe->inputs));
            active.probe.reset();
            if (next != forever) {
                active.stack[active.probeParent + 1].leadReady = false;
                if (const auto status = PrepareExit(read, id, history, active, next, plan); status != VN_OK) return status;
            }
            continue;
        }
        if (active.checkingExit && !active.probe) {
            const auto rc = PrepareExit(read, id, history, active, active.now, plan);
            if (rc != VN_OK || !active.probe) return rc;
            continue;
        }
        auto& layout = active.probe ? *active.probe : active;
        if (layout.scan) {
            if (const auto rc = ScanPickup(read, layout); rc != VN_OK) return rc;
            continue;
        }
        // A private layout and a caller tracking media retries both need
        // the grid inputs, even if the caller already saw an axis.
        const auto tracked = [&](auto&& visit) {
            auto reader = read;
            auto& variables = layout.inputs.variables;
            const auto first = variables.size();
            if (layout.probing || service.work != forever) reader.choiceInputs = &variables;
            const VnResult status = visit(reader);
            if (!layout.probing && read.choiceInputs && read.choiceInputs != &variables && first < variables.size())
                PlanInputs::Merge(*read.choiceInputs, RowsView<ChoiceInput>{variables}.subspan(first));
            return status;
        };
        if (layout.search) {
            const auto status = tracked([&](const ReadContext& reader) {
                return ContinueSearch(reader, id, history, layout, plan);
            });
            if (status != VN_OK) return status;
            continue;
        }
        if (!layout.stack.back().initialized) {
            const auto& node = layout.nodes[layout.stack.back().index];
            if (!layout.probing && node.ref.kind == Kind::Sound && layout.leaves >= service.leaves)
                return service.capacityResult;
            const auto status = tracked([&](const ReadContext& reader) {
                return Initialize(reader, id, history, layout, plan);
            });
            if (status != VN_OK) return status;
            if (layout.probing || (service.work != forever && !Replaying(active, node))) {
                if (const auto* config = Config(node.node); config && UsesHistory(*config))
                    Observe(layout.inputs, history, SelectionKeyFor(id, node.node));
            }
            if (node.sound && node.tail.frame > std::max(node.floor, layout.first)) ++layout.leaves;
            if (layout.seeking && layout.stack.size() > 1 &&
                (node.ref.kind == Kind::Container || (node.start < node.entry && node.start.frame < layout.first))) {
                const auto& parent = layout.stack[layout.stack.size() - 2];
                if (parent.queue && parent.previous != SIZE_MAX && !parent.entrance) {
                    // Determine the audible pickup before dropping elapsed
                    // clips. A short preceding row can postpone this entry.
                    layout.pickup.emplace(parent.index, layout.first, layout.through, layout.projections);
                    layout.first = INT64_MIN;
                    layout.through = node.entry.frame;
                    layout.seeking = false;
                }
            }
        }
        if (layout.stack.back().child != SIZE_MAX) {
            const auto index = layout.stack.back().child;
            const auto& frame = layout.stack.back();
            const auto& child = layout.nodes[index];
            // A seek's private pickup pass only measures the incoming edge.
            // Its rows are discarded before the audible window is laid out.
            if (!layout.probing && !layout.pickup && frame.queue && frame.index && !frame.leadReady &&
                child.end == EndKind::Finite && child.entry.frame > layout.through) {
                if (const auto rc = PrepareExit(read, id, history, layout, layout.now, plan); rc != VN_OK) return rc;
                if (layout.probe) continue;
            }
            const auto status = tracked([&](const ReadContext& reader) {
                return Returned(reader, id, layout, plan);
            });
            if (status != VN_OK) return status;
            if (index < layout.nodes.size()) {
                const auto& child = layout.nodes[index];
                const auto start = std::max(child.floor, child.start.frame);
                const bool heard = child.end != EndKind::Empty && child.tail.frame > std::max(child.floor, layout.first);
                if (!child.omitted && (heard || child.end == EndKind::Empty)) {
                    for (const auto& draw : child.silent)
                        ProjectDraw(layout, id, plan, index, start, draw.proposed, layout.projections);
                    if (child.proposal && heard)
                        ProjectDraw(layout, id, plan, index, start, child.proposal->proposed, layout.projections);
                }
            }
            layout.stack.back().child = SIZE_MAX;
            if (layout.search) continue;
        }
        Draft child;
        const auto* owner = layout.probing && layout.stack.size() == 1 ? &active.stack[active.probeParent] : nullptr;
        const auto status = NextChild(read, id, history, layout, child, owner, plan);
        if (status != VN_OK) return status;
        if (layout.scan) continue;
        if (child.parent == SIZE_MAX) {
            const auto rc = Close(read, id, history, layout, plan);
            if (rc != VN_OK) return rc;
            continue;
        }
        if (child.ref.kind != Kind::Sound && (child.ref.stableId == child.edge.ownerId ||
            std::any_of(layout.path.begin(), layout.path.end(),
            [&](const auto& edge) { return edge.ownerId == child.ref.stableId; }))) return VN_BAD_PACK;
        const auto index = layout.nodes.size();
        if (index >= service.instances) return service.capacityResult;
        layout.stack.back().priorLeaves = layout.leaves;
        layout.stack.back().child = index;
        layout.path.push_back(child.edge);
        layout.nodes.push_back(std::move(child));
        layout.stack.emplace_back().index = index;
    }
    return VN_OK;
}

} // namespace harken::music::detail

namespace harken::music::detail {
namespace {

struct Placement {
    InstanceId id = 0, segment = 0;
    Attempt attempt{};
    MixWindow window{};
    U64 hardEnd = forever;
    std::vector<GainWindow> gains;
};

bool Translate(Instant anchor, I64 value, I64& out) noexcept {
    Instant result;
    if (!Add(anchor, {value}, result)) return false;
    out = result.frame;
    return true;
}

bool Translate(Instant anchor, GainWindow& g) noexcept {
    return Translate(anchor, g.first, g.first) && Translate(anchor, g.last, g.last) &&
           Translate(anchor, g.sync, g.sync) && Translate(anchor, g.originalFirst, g.originalFirst) &&
           Translate(anchor, g.originalLast, g.originalLast);
}

VnResult PlaceJoin(const ReadContext& read, TreePlan& p, Continuation& c,
                   const Transition& join, InstanceId parent,
                   InstanceId old, InstanceId target, U32 ordinal, const MountOptions& options,
                   Placement& placed) {
    const auto source = Find(p, old);
    auto attempt = join.replacement.op.sequence ? join.replacement : NewAttempt(p, read, parent);
    if (const auto rc = BindRevisions(read, join.rule, join.targetClosureToken, attempt); rc != VN_OK) return rc;
    Change change;
    change.attempt = attempt;
    change.source = old;
    change.target = target;
    change.from = source == p.instances.end() ? none : ChildEnd(source->childOrdinal);
    change.to = target ? ChildEnd(ordinal) : none;
    change.rule = join.rule;
    const auto& rule = *join.rule.rule;
    change.requestedExit = rule.exitAt;
    change.actualExit = old ? ExitAt::ExitPoint : ExitAt::Immediate;
    change.requestedEnter = rule.enterAt;
    change.actualEnter = EnterAt::EntryPoint;
    change.timingReason = join.timing;
    I64 motive, seam, sync, lock;
    if (!Translate(options.anchor, join.sync, sync) || !Translate(options.anchor, join.lock, lock) ||
        !Translate(options.anchor, join.motive, motive) || !Translate(options.anchor, join.seam, seam))
        return VN_INVALID_ARG;
    change.decided = change.received = change.due = Nonnegative(motive);
    change.seam = Nonnegative(seam);
    change.sync = Nonnegative(sync);
    change.firstExecution = change.lock = std::max(options.window.first, Nonnegative(lock));
    change.hardEnd = placed.hardEnd;
    if (source != p.instances.end()) {
        I64 end = INT64_MAX;
        if (join.end != INT64_MAX && !Translate(options.anchor, join.end, end)) return VN_INVALID_ARG;
        change.sourceEnd = std::min(source->window.last, Nonnegative(end));
        auto fade = join.out;
        if (fade) {
            auto& g = *fade;
            if (!Translate(options.anchor, g)) return VN_INVALID_ARG;
            g.owner = attempt.op;
            const auto start = std::max(options.window.first, Nonnegative(g.first));
            change.firstExecution = std::min(start, change.firstExecution);
        }
        ApplyQueueExit(p, c, change, fade, std::max(options.now, p.origin.service.now));
    }
    if (target) {
        placed.attempt = attempt;
        if (join.in) {
            auto g = *join.in;
            if (!Translate(options.anchor, g)) return VN_INVALID_ARG;
            g.owner = attempt.op;
            placed.gains.push_back(g);
        }
    }
    if (sync >= Limit(options.window.first) && change.sync <= change.hardEnd) {
        p.events.push_back({EventKind::Sync, attempt, parent, 0, change.sync});
        p.changes.push_back(std::move(change));
    }
    return VN_OK;
}

void AddTicket(const SelectionHistory& history, const Layout& layout, const Draft& d, const Draw& draw,
               const Placement& placed, TreePlan& p, Continuation& c, const ResolvedNode* replayed = nullptr) {
    auto t = Ticket(p.origin.identity, placed.window.first, placed.id, PlaceIn(p, placed.id, placed.window.first));
    t.attempt = placed.attempt;
    if (replayed) {
        // Only the audible rows of a replay consume current reservations.
        t.proposed = Project(p.origin.identity, *replayed, history, t, &p);
        t.expectedVersion = t.proposed.version;
        t.expectedTrail = t.proposed.trail;
        t.proposed.remaining = draw.proposed.remaining;
        t.proposed.cursor = draw.proposed.cursor;
        t.proposed.stopped = draw.proposed.stopped;
        t.replay.avoidLastN = draw.replay.avoidLastN;
        t.replay.rotation = draw.replay.rotation;
        Record(*Config(*replayed), draw.row, t.proposed);
    } else {
        // Keep the state that actually chose this row. Re-projecting only
        // the version on mount can silently certify an out-of-order selection.
        t.proposed = draw.proposed;
        t.replay = draw.replay;
        t.expectedVersion = draw.expectedVersion;
        t.expectedTrail = draw.expectedTrail;
    }
    t.revision = RevisionFor(history, t.proposed.key);
    t.row = draw.row;
    // A normal, chronological append cannot displace another reservation.
    // Check only batches that changed order or crossed a timed input.
    const bool reordered = !p.selections.empty() && Earlier(t, p.selections.back());
    // A queue can produce several rows from a single projection.
    const bool timed = !history.pending.empty() || !history.pendingResets.empty() ||
                       t.start != LogicalFrame(layout, d.entry.frame);
    c.checkDraws |= c.HasPreviews() || reordered || (timed && draw.projectedAt != t.start &&
        SelectionWindowStart(p, history, t.proposed.key, draw.projectedAt) !=
        SelectionWindowStart(p, history, t.proposed.key, t.start));
    p.selections.push_back(std::move(t));
}

// Draws after which nothing starts have a moment of their own. It takes no
// time and sounds nothing, but follows every cut of the list around it.
VnResult AddSilence(const SelectionHistory& history, const Layout& layout, const Draft& d, RowsView<Draw> draws,
                    Placement placed, U64 at, TreePlan& p, Continuation& c) {
    if (draws.empty() || at >= placed.hardEnd) return VN_OK;
    if (p.instances.size() >= p.origin.service.instances) return p.origin.service.capacityResult;
    auto& i = p.instances.emplace_back();
    i.parent = placed.id;
    i.id = placed.id = p.nextInstance++;
    i.segment = placed.segment;
    i.ref = d.ref;
    i.attempt = placed.attempt;
    i.window = placed.window = {at, at};
    i.entry = Limit(at);
    i.exit = at;
    i.hardEnd = placed.hardEnd;
    i.end = EndKind::Empty;
    i.row = d.row;
    i.childOrdinal = d.edge.childOrdinal;
    i.resourceClosureToken = d.resourceClosureToken;
    i.silent = true;
    p.events.push_back({EventKind::Start, i.attempt, i.id, 0, at});
    for (const auto& draw : draws) AddTicket(history, layout, d, draw, placed, p, c);
    return VN_OK;
}

VnResult PlaceLeaf(const Draft& d, const Placement& placed, const Instance& i, TreePlan& p,
                   const Continuation& c) {
    PlannedLeaf leaf;
    leaf.path = Path(p, c, i.id);
    leaf.gains = placed.gains;
    leaf.originalLast = placed.window.last;
    leaf.hardEnd = placed.hardEnd;
    auto& n = leaf.need;
    n.required = placed.window;
    n.instance = i.id;
    n.attempt = i.attempt;
    n.leaf = {p.nextLeaf++, d.ref.stableId, {}, d.edge.occurrenceOrdinal};
    for (const auto& step : leaf.path) if (step.clipId != Id{}) n.leaf.clipId = step.clipId;
    if (Limit(n.required.first) < i.entry) return VN_INVALID_ARG;
    const auto elapsed = n.required.first - static_cast<U64>(i.entry);
    if (const auto rc = MapSource(*d.sound, elapsed, n); rc != VN_OK) return rc;
    p.events.push_back({EventKind::Start, n.attempt, i.id, n.leaf.id, n.required.first});
    p.leaves.push_back(std::move(leaf));
    return VN_OK;
}

bool EndAt(Instant anchor, Instant end, U64& at) noexcept {
    if (end.frame == INT64_MAX) { at = forever; return true; }
    Instant stamp;
    if (!Add(anchor, end, stamp)) return false;
    at = Nonnegative(stamp.frame);
    return true;
}

} // namespace

// A finished layout can be mounted before its siblings finish. Keep only
// external dependencies of the batch, not the layout or its private draws.
static void RetainInputs(Continuation& c, const Layout& layout, U64 now) {
    if (!c.draft) return;
    auto& saved = c.draft->inputs;
    const auto add = [&](const PlanInputs& inputs) {
        PlanInputs::Merge(saved.variables, inputs.variables);
        for (const auto& v : inputs.choices)
            if (std::none_of(saved.choices.begin(), saved.choices.end(),
                    [&](const auto& old) { return old.key == v.key; })) saved.choices.push_back(v);
    };
    add(layout.inputs);
    for (const auto& node : layout.nodes)
        if (node.exitLead.inputs) add(*node.exitLead.inputs);
    if (c.locateUntil && layout.validFor < forever - now)
        *c.locateUntil = std::min(*c.locateUntil, now + layout.validFor);
}

VnResult Mount(const ReadContext& read, const SelectionHistory& history, const Layout& layout,
               const MountOptions& options, TreePlan& p, Continuation& c, InstanceId& root) {
    RetainInputs(c, layout, p.origin.service.now);
    const auto joinBegin = p.changes.size();
    const auto observe = [&](RowsView<GridPreview> grids) {
        if (std::any_of(grids.begin(), grids.end(), [](const auto& grid) { return !!grid.choice; }))
            c.embeddedChoices = c.checkDraws = true;
    };
    const auto& nodes = layout.nodes;
    std::vector<Placement> positions(nodes.size());
    std::vector<std::size_t> previous(nodes.size(), SIZE_MAX);
    root = 0;
    Placement outer{options.parent, options.segment, options.attempt, options.window, options.window.last,
                    options.gains};
    for (std::size_t k = 0; k < nodes.size(); ++k) {
        const auto& d = nodes[k];
        auto& placed = positions[k];
        const auto& parent = k == 0 ? outer : positions[d.parent];
        if (d.omitted || (k && !parent.id)) continue;
        placed = parent;
        placed.id = 0;
        if (options.replaceOwner && (!k || (k == 1 && options.previous))) {
            const auto id = k ? options.previous : options.replaceOwner;
            const auto found = Find(p, id);
            if (found == p.instances.end()) return VN_STALE_HANDLE;
            placed.id = id;
            placed.attempt = found->attempt;
            placed.window = k ? found->window : options.window;
            placed.hardEnd = found->hardEnd;
            const auto anchor = std::lower_bound(c.anchors.begin(), c.anchors.end(), id,
                [](const auto& a, InstanceId key) { return a.id < key; });
            if (anchor == c.anchors.end() || anchor->id != id) return VN_STALE_HANDLE;
            if (k == 0) root = id;
            else {
                if (!anchor->after || !d.after) return VN_STALE_HANDLE;
                anchor->after->skipped = d.after->skipped;
                observe(anchor->after->skipped);
                const auto rc = AddSilence(history, layout, d, d.silentAfter, parent, Nonnegative(d.exit.frame), p, c);
                if (rc != VN_OK) return rc;
            }
            continue;
        }
        Instant entry, start;
        if (!Add(options.anchor, d.start, start) || !Add(options.anchor, d.entry, entry)) return VN_INVALID_ARG;
        I64 floor = INT64_MIN, limit = INT64_MAX;
        if ((d.floor != INT64_MIN && !Translate(options.anchor, d.floor, floor)) ||
            (d.limit != INT64_MAX && !Translate(options.anchor, d.limit, limit))) return VN_INVALID_ARG;
        placed.window.first = std::max(parent.window.first, Nonnegative(std::max(start.frame, floor)));
        U64 tail, exit;
        if (!EndAt(options.anchor, d.tail, tail) || !EndAt(options.anchor, d.exit, exit)) return VN_INVALID_ARG;
        if (limit != INT64_MAX) placed.hardEnd = std::min(placed.hardEnd, Nonnegative(limit));
        placed.window.last = std::min({parent.window.last, placed.hardEnd, tail});
        const auto collectGrids = [&](std::vector<GridPreview>& grids) {
            const auto before = grids.size();
            for (auto j = k; j < nodes.size() && (j == k || nodes[j].parent >= k); ++j) {
                const auto& item = nodes[j];
                if (const auto* mode = Config(item.node); mode && mode->mode == Mode::Match)
                    grids.push_back({item.ref, item.resourceClosureToken, item.retained, item.selected});
                grids.insert(grids.end(), item.grids.begin(), item.grids.end());
            }
            // A zero-row list can acquire its first row on a later revision.
            if (grids.size() == before)
                grids.push_back({d.ref, d.resourceClosureToken, d.retained, none, {}, true});
        };
        const auto fixed = d.end == EndKind::Empty && parent.id ? Find(p, parent.id) : p.instances.end();
        const auto first = std::max(parent.window.first, Nonnegative(std::max(entry.frame, floor)));
        if (fixed != p.instances.end() && FixedParent(*fixed) && d.ref.kind == Kind::Container &&
            first >= p.origin.service.now && first < placed.hardEnd) {
            // A silent occurrence has an ordering position, but owns no
            // instance or reservation. Keep its original phase and envelope.
            FixedPlacement clip{parent.id, d.edge, entry, placed.hardEnd, d.gains};
            clip.row = d.row;
            clip.first = first;
            clip.order = p.nextInstance;
            for (auto& fade : clip.fades) {
                if (!Translate(options.anchor, fade)) return VN_INVALID_ARG;
                fade.owner = {p.origin.identity.root, parent.id, 0};
            }
            collectGrids(clip.grids);
            if (!d.silent.empty()) clip.silence = p.nextInstance;
            c.emptyFixed.push_back(std::move(clip));
            c.checkDraws = true;
            auto here = parent;
            here.attempt = fixed->attempt;
            here.hardEnd = placed.hardEnd;
            if (const auto rc = AddSilence(history, layout, d, d.silent, here, first, p, c); rc != VN_OK) return rc;
        } else if (d.end == EndKind::Empty && d.ref.kind == Kind::Container && parent.id) {
            // No voice or clock is acquired for a silent preview.
            if (!k && options.locks) {
                Continuation::SilentTarget silent{options.attempt, d.row};
                silent.first = ChoiceFrame(layout, d.entry.frame);
                silent.order = p.nextInstance;
                collectGrids(silent.grids);
                c.silentTargets.push_back(std::move(silent));
                c.checkDraws = true;
                const auto rc = AddSilence(history, layout, d, d.silent, parent, placed.window.first, p, c);
                if (rc != VN_OK) return rc;
            } else if (k && d.edge.ownerKind == Kind::Container) {
                auto anchor = std::lower_bound(c.anchors.begin(), c.anchors.end(), parent.id,
                    [](const auto& a, InstanceId id) { return a.id < id; });
                if (anchor != c.anchors.end() && anchor->id == parent.id) {
                    collectGrids(anchor->grids);
                    observe(anchor->grids);
                }
            }
        }
        if (placed.window.first >= placed.window.last && (k || options.parent)) continue;
        if (!k && !options.parent && placed.window.last <= placed.window.first)
            placed.window.last = placed.window.first = options.window.first;
        if (p.instances.size() >= p.origin.service.instances ||
            (d.sound && p.leaves.size() >= p.origin.service.leaves)) return p.origin.service.capacityResult;
        placed.id = p.nextInstance++;
        if (options.locks && std::binary_search(options.lockPath.begin(), options.lockPath.end(), k))
            options.locks->push_back(placed.id);
        if (!k) {
            root = placed.id;
            if (!placed.attempt.op.sequence) placed.attempt = NewAttempt(p, read, root);
        }
        if (d.ref.kind == Kind::Segment || (d.isolated && !placed.segment)) placed.segment = placed.id;
        if (k) previous[d.parent] = k;
        if (d.join) {
            const auto old = d.prior == SIZE_MAX ? 0 : positions[d.prior].id;
            const auto rc = PlaceJoin(read, p, c, *d.join, parent.id, old, placed.id,
                                      d.edge.childOrdinal, options, placed);
            if (rc != VN_OK) return rc;
        }
        for (auto g : d.gains) {
            if (!Translate(options.anchor, g)) return VN_INVALID_ARG;
            g.owner = {p.origin.identity.root, parent.id, placed.id};
            placed.gains.push_back(g);
        }
        auto& i = p.instances.emplace_back();
        i.id = placed.id;
        i.parent = parent.id;
        i.segment = placed.segment;
        i.ref = d.ref;
        i.node = d.node;
        i.attempt = placed.attempt;
        i.resourceClosureToken = d.sound ? d.sound->resourceClosureToken : d.resourceClosureToken;
        i.window = placed.window;
        i.entry = entry.frame;
        i.exit = exit;
        i.end = d.end;
        i.hardEnd = placed.hardEnd;
        i.selected = d.selected;
        i.schedulesRows = d.schedulesRows;
        i.role = d.role;
        i.row = d.row;
        i.childOrdinal = d.edge.childOrdinal;
        i.repeat = d.repeat;
        i.iteration = d.iteration;
        i.silent = !i.parent && d.end == EndKind::Empty && i.window.first == i.window.last;
        c.anchors.push_back({i.id, entry, d.edge, i.window.last, d.sound});
        auto& anchor = c.anchors.back();
        if (!EndAt(options.anchor, d.nextClip, anchor.nextClip)) return VN_INVALID_ARG;
        if (anchor.nextClip >= anchor.naturalEnd) anchor.nextClip = forever;
        anchor.retained = d.retained;
        anchor.exitByParent = d.exitByParent;
        anchor.after = d.after;
        anchor.grids = d.grids;
        observe(anchor.grids);
        if (anchor.after) observe(anchor.after->skipped);
        if (d.exit.frame == INT64_MAX) anchor.exactExit = d.exit;
        else if (!Add(options.anchor, d.exit, anchor.exactExit)) return VN_INVALID_ARG;
        if (d.tail.frame == INT64_MAX) anchor.exactTail = d.tail;
        else if (!Add(options.anchor, d.tail, anchor.exactTail)) return VN_INVALID_ARG;
        if (!d.sound) c.anchors.back().inherited = placed.gains;
        if (const auto* config = Config(d.node); Live(config) && config->mode == Mode::Blend &&
            i.role == Role::Paragraph && !d.grids.empty()) {
            for (const auto& member : d.grids.front().blend)
                if (member.weight > 0) anchor.regions.push_back(member.childStableOrdinal);
        }
        p.events.push_back({EventKind::Start, i.attempt, i.id, 0, i.window.first});
        if (i.window.last != forever)
            p.events.push_back({i.window.last == i.hardEnd ? EventKind::HardStop : EventKind::End,
                                i.attempt, i.id, 0, i.window.last});
        for (const auto& draw : d.silent) AddTicket(history, layout, d, draw, placed, p, c);
        if (k && d.proposal) AddTicket(history, layout, d, *d.proposal, placed, p, c,
                                       Replaying(layout, d) ? &nodes[d.parent].node : nullptr);
        if (d.sound && i.window.first < i.window.last) {
            const auto rc = PlaceLeaf(d, placed, i, p, c);
            if (rc != VN_OK) return rc;
        }
        if (const auto rc = AddSilence(history, layout, d, d.silentAfter, parent, exit, p, c); rc != VN_OK) return rc;
    }
    for (std::size_t k = 0; k < nodes.size(); ++k) {
        const auto& d = nodes[k];
        auto& placed = positions[k];
        if (!placed.id) continue;
        if (d.pending && previous[k] != SIZE_MAX) {
            const auto last = previous[k];
            Instant next;
            if (nodes[last].exit.frame == INT64_MAX) next = nodes[last].exit;
            else if (!Add(options.anchor, nodes[last].exit, next)) return VN_INVALID_ARG;
            c.deferredExits |= d.deferredExit;
            auto& queue = c.queues.emplace_back(placed.id, positions[last].id, next, *d.pending);
            if (!k && layout.upcoming < layout.reserved.size())
                queue.reserved.assign(layout.reserved.begin() + layout.upcoming, layout.reserved.end());
            const auto owner = Find(p, placed.id);
            if (owner->parent && owner->end != EndKind::Continuous) {
                queue.exitLead = d.exitLead;
                if (!queue.exitLead.inputs) {
                    PlanInputs inputs;
                    StampInputs(inputs, read, p.origin.identity);
                    queue.exitLead.inputs = std::make_shared<PlanInputs>(std::move(inputs));
                }
            }
        }
        if (d.leave) {
            const auto status = PlaceJoin(read, p, c, *d.leave, positions[d.parent].id,
                                          placed.id, 0, absent, options, placed);
            if (status != VN_OK) return status;
        }
    }
    // A Queue pickup follows the same clock path as an explicit Match target.
    for (std::size_t n = joinBegin; n < p.changes.size(); ++n) {
        auto& join = p.changes[n];
        if (!join.target || join.lock >= join.sync) continue;
        for (auto child = Find(p, join.target); child != p.instances.end();) {
            const auto* config = Config(child->node);
            if (!config || config->mode == Mode::Blend || child->role == Role::Stem) break;
            if (Live(config)) join.locked.push_back(child->id);
            const auto parent = child->id;
            ++child;
            if (child == p.instances.end() || child->parent != parent) break;
        }
    }
    return VN_OK;
}

static const Continuation::Held::Cut* CutOf(const Continuation::Held& held, InstanceId id) noexcept {
    const auto cut = std::lower_bound(held.cuts.begin(), held.cuts.end(), id,
        [](const auto& item, InstanceId key) { return item.id < key; });
    return cut != held.cuts.end() && cut->id == id ? &*cut : nullptr;
}

U64 CutEnd(const Continuation& c, InstanceId id, const Attempt* except) noexcept {
    U64 last = forever;
    for (const auto& held : c.held) {
        const auto* cut = except && held.by == *except ? nullptr : CutOf(held, id);
        if (cut) last = std::min(last, cut->last);
    }
    return last;
}

U64 FinalEnd(const Continuation& c, const Anchor& anchor) noexcept {
    auto last = anchor.naturalEnd;
    for (const auto& held : c.held) {
        const auto* cut = held.applied ? CutOf(held, anchor.id) : nullptr;
        if (cut) last = std::min(last, cut->last);
    }
    return last;
}

bool Reversible(const Continuation& c, InstanceId id) noexcept {
    return std::any_of(c.held.begin(), c.held.end(), [id](const auto& held) {
        return !held.applied && CutOf(held, id);
    });
}

static U64 AdvanceEnd(const Continuation& c, InstanceId id) noexcept {
    U64 last = forever;
    for (const auto& held : c.held)
        if (const auto* cut = CutOf(held, id)) last = std::min(last, cut->advanceUntil);
    return last;
}

void InheritCuts(const TreePlan& plan, Continuation& c, InstanceId parent, InstanceId firstNew, U64 next) {
    for (auto& held : c.held) {
        const auto* cut = CutOf(held, parent);
        if (!cut) continue;
        const auto last = next < std::min(cut->last, cut->advanceUntil) ? cut->last : 0;
        for (const auto& i : plan.instances) if (i.id >= firstNew) held.cuts.push_back({i.id, last});
    }
}

// Where something at this frame belongs, if it lies behind a cut. A final
// cut comes first, since nothing behind it can return.
static Continuation::Held* Withholding(Continuation& c, const auto& behind) noexcept {
    Continuation::Held* found = nullptr;
    for (auto& held : c.held) {
        if (!behind(held)) continue;
        if (held.applied) return &held;
        if (!found) found = &held;
    }
    return found;
}

static Continuation::Held* Withholding(const TreePlan& plan, Continuation& c, const Event& e) noexcept {
    const auto link = std::find_if(plan.changes.begin(), plan.changes.end(), [&](const auto& change) {
        return e.kind == EventKind::Sync && change.attempt == e.attempt && change.target;
    });
    return Withholding(c, [&](const auto& held) {
        if (held.by == e.attempt) return false;
        // A row that is left out takes the seam before it along.
        const auto* row = link == plan.changes.end() ? nullptr : CutOf(held, link->target);
        if (row && !row->last) return true;
        const auto* cut = CutOf(held, e.instance);
        if (!cut || e.frame < cut->last) return false;
        // The end of the part itself stays.
        return !held.applied || e.frame > cut->last || (e.kind != EventKind::End && e.kind != EventKind::HardStop);
    });
}

void Withhold(const TreePlan& plan, Continuation& c, std::vector<Event>& events,
              std::vector<SelectionTicket>& selections, std::vector<PlannedLeaf>& leaves) {
    const auto behind = [](InstanceId id, U64 frame) {
        return [=](const auto& held) {
            const auto* cut = CutOf(held, id);
            return cut && frame >= cut->last;
        };
    };
    std::erase_if(events, [&](auto& e) {
        auto* held = Withholding(plan, c, e);
        if (held && !held->applied) held->events.push_back(e);
        return held != nullptr;
    });
    c.checkDraws |= std::erase_if(selections, [&](auto& t) {
        auto* held = Withholding(c, behind(t.instance, t.start));
        if (held && !held->applied) held->selections.push_back(std::move(t));
        return held != nullptr;
    }) != 0;
    std::erase_if(leaves, [&](auto& leaf) {
        auto* held = Withholding(c, behind(leaf.need.instance, leaf.need.required.first));
        if (held && !held->applied) held->leaves.push_back(std::move(leaf));
        return held != nullptr;
    });
}

void Withhold(TreePlan& plan, Continuation& c) {
    for (auto& i : plan.instances)
        i.window.last = std::max(i.window.first, std::min(i.window.last, CutEnd(c, i.id)));
    Withhold(plan, c, plan.events, plan.selections, plan.leaves);
    for (auto& leaf : plan.leaves) {
        const auto i = Find(plan, leaf.need.instance);
        if (i != plan.instances.end())
            leaf.need.required.last = std::min(leaf.need.required.last, i->window.last);
    }
}

static VnResult Finalize(TreePlan& p, std::shared_ptr<Continuation> c, const SelectionHistory& history) {
    if (const auto rc = RebaseSelectionClock(p, p.origin.identity.mixOffset); rc != VN_OK) return rc;
    const auto& service = p.origin.service;
    // A later layout can be the first to encounter a time-sensitive draw.
    if (c->locateUntil && c->draft && c->draft->publishAt >= *c->locateUntil) p.moreWork = true;
    if (!p.moreWork) {
        c->locateUntil.reset();
        c->draft.reset();
        c->seekWithdrawals.reset();
    }
    std::sort(p.selections.begin(), p.selections.end(), Earlier);
    // Starts at the same frame commit their draws in the order they were made.
    std::unordered_map<InstanceId, std::size_t> order;
    for (std::size_t n = 0; n < p.selections.size(); ++n) order.emplace(p.selections[n].instance, n + 1);
    const auto rank = [&](const Event& e) {
        const auto found = e.kind == EventKind::Start ? order.find(e.instance) : order.end();
        return found == order.end() ? 0 : found->second;
    };
    std::stable_sort(p.events.begin(), p.events.end(), [&](const auto& a, const auto& b) {
        if (a.frame != b.frame) return a.frame < b.frame;
        if (a.kind != b.kind) return a.kind < b.kind;
        return rank(a) < rank(b);
    });
    if (c->draft) {
        // Individual rebuilds may have excluded different superseded tickets.
        // Compare the next slice against the same externally supplied history.
        for (auto& v : c->draft->inputs.choices) v = Version(history, v.key);
        SaveDraws(c->draft->inputs, &p);
    }
    p.continuation = std::move(c);
    p.nextBoundary = p.moreWork ? service.now : forever;
    for (const auto& wait : p.continuation->waitingBlends)
        p.nextBoundary = std::min(p.nextBoundary, wait.boundary);
    for (const auto& queue : p.continuation->queues) {
        const auto* owner = GetAnchor(*p.continuation, queue.owner);
        if (!owner || (!queue.exitLead.fixed && queue.exitLead.timed.empty())) continue;
        const auto instance = Find(p, queue.owner);
        if (instance == p.instances.end()) continue;
        const auto prior = Find(p, queue.previous);
        // Unknown rows are blocked on their descendants. Only the cursor
        // that can actually advance should contribute an earlier wake.
        if (prior == p.instances.end() || prior->end != EndKind::Finite) continue;
        // ExtendQueue retains cursors behind a reversible cut for withdrawal.
        // They cannot advance until the cut changes.
        const auto next = queue.next.frame == INT64_MAX ? Limit(prior->exit) : queue.next.frame;
        if (next >= Limit(std::min(instance->window.last, AdvanceEnd(*p.continuation, queue.owner)))) continue;
        const auto lead = queue.exitLead.At(MixFrame(p.origin.identity, prior->window.first));
        if (lead && prior->window.first > lead)
            p.nextBoundary = std::min(p.nextBoundary, prior->window.first - lead);
    }
    for (const auto& anchor : p.continuation->anchors)
        p.nextBoundary = std::min(p.nextBoundary, anchor.nextClip);
    for (const auto& event : p.events) if (event.frame >= service.through) {
        p.nextBoundary = std::min(p.nextBoundary, event.frame);
        break;
    }
    return VN_OK;
}

static VnResult BeginLocate(const Locate& request, Layout& layout) {
    layout.now = request.service.now;
    // A container's pickup depends on the current selection, media duration
    // and entrance fade. Lay it out like a direct start only for negative
    // seeks. At or after Entry, expired clips can be skipped altogether.
    layout.seeking = request.mode == StartMode::Position &&
                     (request.root.kind != Kind::Container || request.position >= 0);
    layout.first = layout.seeking ? request.position : request.mode == StartMode::Fixed ? 0 : INT64_MIN;
    const auto start = layout.seeking ? request.position : 0;
    if (!Translate({start}, Limit(request.service.through - request.service.now), layout.through))
        return VN_INVALID_ARG;
    auto& root = layout.nodes.emplace_back();
    root.ref = request.root;
    root.fixed = request.mode == StartMode::Fixed;
    // A seek keeps the phase of the original entrance. PlaceJoin filters
    // past sync events independently of the envelope on the active leaf.
    root.enterRule = true;
    if (request.hardEnd != forever && !Translate({start}, Limit(request.hardEnd - request.service.now), root.limit))
        return VN_INVALID_ARG;
    layout.stack.emplace_back();
    return VN_OK;
}

VnResult CompleteLocate(const ReadContext& read, const SelectionHistory& history, Layout& layout, TreePlan& p,
                        std::shared_ptr<Continuation> c) {
    const auto& request = p.origin;
    auto budget = request.service;
    if (layout.nodes.empty()) {
        if (const auto rc = BeginLocate(request, layout); rc != VN_OK) return rc;
    }
    auto status = LayoutTree(read, request.identity, history, layout, budget);
    // Only a resumed pass can have moved. Restart once at the final anchor
    // with the remaining work, before any selection or media is published.
    if (status == VN_OK && request.service.now - layout.now >= layout.validFor) {
        layout = {};
        if (const auto rc = BeginLocate(request, layout); rc != VN_OK) return rc;
        status = LayoutTree(read, request.identity, history, layout, budget);
    }
    if (status == VN_BACKPRESSURE && layout.workExhausted) {
        c->unfinished = std::make_shared<Layout>(std::move(layout));
        p.moreWork = true;
        p.continuation = std::move(c);
        p.nextBoundary = request.service.now;
        return VN_OK;
    }
    if (status != VN_OK) return status;
    c->locateUntil = layout.now + std::min(forever - layout.now, layout.validFor);
    if (request.service.work != forever) c->draft.emplace(read, request.identity);
    p.continuation = c;
    const auto first = std::min<I64>(0, layout.nodes.front().start.frame);
    if (request.mode == StartMode::Position && request.root.kind == Kind::Container)
        p.origin.position = std::max(request.position, first);
    const auto position = request.mode == StartMode::Direct ? first
                        : request.mode == StartMode::Position ? request.position : 0;
    MountOptions options;
    options.window = {request.service.now, request.hardEnd};
    if (!Subtract({Limit(request.service.now)}, {position}, options.anchor)) return VN_INVALID_ARG;
    InstanceId root;
    if (const auto rc = Mount(read, history, layout, options, p, *c, root); rc != VN_OK) return rc;
    // A resumed Locate uses relative coordinates. Cover any additional
    // service time from the mounted cursors using only the remaining budget.
    const auto start = layout.seeking ? request.position : 0;
    if (layout.through - start < Limit(request.service.through - request.service.now)) {
        if (const auto rc = Grow(read, history, p, *c, budget, true); rc != VN_OK) return rc;
    }
    return FinishPlanning(read, history, p, budget, std::move(c), true);
}

} // namespace harken::music::detail

namespace harken::music {

Continuation::Draft::Draft(const ReadContext& read, const Identity& id) {
    detail::StampInputs(inputs, read, id);
}

VnResult detail::LocateRoot(const ReadContext& read, const Locate& request, const SelectionHistory& history,
                            const TreePlan* previous, TreePlan& out) {
    using namespace detail;
    if (!read.mixRate || !Valid(request.service) || request.hardEnd < request.service.now ||
        !request.identity.transport || request.root.stableId == Id{}) return VN_INVALID_ARG;
    TreePlan candidate;
    candidate.origin = request;
    auto c = std::make_shared<Continuation>();
    const bool seek = previous && previous->origin.identity.transport != request.identity.transport;
    if (previous) c->seekWithdrawals = previous->continuation->seekWithdrawals;
    if (seek && !previous->selections.empty() && request.service.work != forever) {
        auto withdrawn = std::make_shared<std::vector<Attempt>>();
        if (c->seekWithdrawals) *withdrawn = *c->seekWithdrawals;
        for (const auto& t : previous->selections) withdrawn->push_back(t.attempt);
        c->seekWithdrawals = std::move(withdrawn);
    }
    if (previous && !seek) {
        candidate.nextInstance = previous->nextInstance;
        candidate.nextLeaf = previous->nextLeaf;
        candidate.nextSequence = previous->nextSequence;
    }
    // A replacement has no mounted draws yet. Exclude its old reservations
    // on every slice, before validating the saved layout or reading a choice.
    std::optional<SelectionHistory> trial;
    const auto& active = previous ? ActiveHistory(candidate, history, trial) : history;
    Layout layout;
    if (previous && !seek && previous->moreWork && previous->instances.empty() && previous->continuation->unfinished) {
        const auto& saved = *previous->continuation->unfinished;
        if (CanResumeLayout(saved, read, *previous, active)) layout = saved;
    }
    const auto rc = CompleteLocate(read, active, layout, candidate, std::move(c));
    if (rc == VN_OK) out = std::move(candidate);
    return rc;
}

U64 SourceCut(const TreePlan& plan, const Change& change, InstanceId id) noexcept {
    auto last = change.sourceEnd;
    if (plan.continuation) for (const auto& held : plan.continuation->held) {
        const auto* cut = held.by == change.attempt ? detail::CutOf(held, id) : nullptr;
        if (cut) last = std::min(last, cut->last);
    }
    return last;
}

VnResult TimelineBounds(const ResolvedNode& node, U32 rate, I64& start, I64& end) noexcept {
    if (!node || !rate) return VN_INVALID_ARG;
    detail::Draft root;
    root.node = node;
    root.ref = node.handle->self;
    root.isolated = node.segmentContext;
    const auto result = detail::SetTimelineBounds(root, rate);
    if (result != VN_OK) return result;
    start = root.start.frame;
    end = root.tail.frame;
    return VN_OK;
}

VnResult LocateAt(const ReadContext& read, const Locate& request, const SelectionHistory& history,
                  TreePlan& out) noexcept try {
    return detail::LocateRoot(read, request, history, nullptr, out);
} catch (...) { return VN_OUT_OF_MEMORY; }

} // namespace harken::music

namespace harken::music::detail {
namespace {

// Preserve fractional timestamps across lazy expansion; only an actual
// hard stop or an applied transition replaces the authored tail.
Instant AudibleTail(const Continuation& c, const Instance& child) {
    const auto* anchor = GetAnchor(c, child.id);
    if (anchor && Nonnegative(anchor->exactTail.frame) == child.window.last) return anchor->exactTail;
    return {Limit(child.window.last)};
}

} // namespace

void BoundOwner(TreePlan& plan, Continuation& c, InstanceId id, EndKind end, Instant exit, Instant tail) {
    const auto initial = id;
    const auto source = Find(plan, initial);
    // A pitch receipt replaces the source clock and the Live exit will be
    // scheduled again from it. A queue replacement keeps the existing cut.
    const bool retiming = source != plan.instances.end() && source->ref.kind == Kind::Sound;
    while (id) {
        auto instance = Find(plan, id);
        if (instance == plan.instances.end()) break;
        const auto* config = Config(instance->node);
        const bool sound = id == initial && retiming;
        if (!sound && (!config || Live(config) || instance->role == Role::Stem ||
            (id != initial && instance->schedulesRows))) break;
        if (config && config->mode == Mode::Blend) {
            // The parent queue can advance only once every simultaneous
            // child has a known end, including any audible tails.
            for (const auto& sibling : plan.instances) {
                if (sibling.parent == id)
                    IncludeBlendMember(end, tail, sibling.end, AudibleTail(c, sibling));
            }
            exit = tail;
        }
        const bool finite = end == EndKind::Finite;
        if (!finite) exit = tail = {INT64_MAX};
        instance->end = end;
        instance->exit = finite ? Nonnegative(exit.frame) : forever;
        instance->window.last = finite ? std::min(instance->hardEnd, Nonnegative(tail.frame)) : instance->hardEnd;
        for (auto& anchor : c.anchors) if (anchor.id == id) {
            anchor.naturalEnd = instance->window.last;
            anchor.exactExit = exit;
            anchor.exactTail = tail;
        }
        const auto oldEnd = [id, attempt = instance->attempt](const auto& e) {
            return e.instance == id && e.attempt == attempt &&
                   (e.kind == EventKind::End || e.kind == EventKind::HardStop);
        };
        std::erase_if(plan.events, oldEnd);
        for (auto& held : c.held) std::erase_if(held.events, oldEnd);
        // The natural end follows the selected row, but every transparent
        // ancestor remains clipped until the enclosing change is withdrawn.
        const auto natural = instance->window.last;
        const Event ends{natural == instance->hardEnd ? EventKind::HardStop : EventKind::End,
                         instance->attempt, id, 0, natural};
        auto* held = retiming ? nullptr : Withholding(plan, c, ends);
        if (!retiming) instance->window.last = std::max(instance->window.first, std::min(natural, CutEnd(c, id)));
        if (natural != forever && (!held || !held->applied)) (held ? held->events : plan.events).push_back(ends);
        id = instance->parent;
    }
}

namespace {

// Resume the track itself, retaining its clock, cut and closure. The cursor
// is a time boundary, not a row index: authoring order need not be temporal.
VnResult ExtendTrack(const ReadContext& read, const SelectionHistory& history, TreePlan& plan, Continuation& c,
                     Service& service, Anchor& anchor, const Layout* partial, bool incremental) {
    const auto owner = Find(plan, anchor.id);
    if (owner == plan.instances.end() || owner->ref.kind != Kind::Track) return VN_STALE_HANDLE;
    const auto until = Reversible(c, owner->id) ? FinalEnd(c, anchor) : owner->window.last;
    if (anchor.nextClip >= until || service.now >= until) {
        anchor.nextClip = forever;
        return VN_OK;
    }
    Layout layout;
    if (partial && partial->owner == owner->id && partial->clipFrom == Limit(anchor.nextClip) &&
        partial->nodes.front().limit == Limit(until) && CanResumeLayout(*partial, read, plan, history)) {
        layout = *partial;
        if (layout.through < Limit(service.through)) plan.moreWork = true;
    } else {
        layout.owner = owner->id;
        layout.depth = Depth(plan, owner->id);
        layout.now = service.now;
        layout.first = Limit(service.now);
        layout.through = Limit(service.through);
        layout.clipFrom = Limit(anchor.nextClip);
        layout.seeking = anchor.nextClip < service.now;
        layout.path = Path(plan, c, owner->id);
        layout.prefix = layout.path.size();
        auto& root = layout.nodes.emplace_back();
        root.ref = owner->ref;
        root.node = owner->node;
        root.resourceClosureToken = owner->resourceClosureToken;
        root.retained = anchor.retained;
        root.entry = anchor.entry;
        root.floor = Limit(owner->window.first);
        root.limit = Limit(until);
        root.role = owner->role;
        if (root.role == Role::Stem) {
            const auto segment = Find(plan, owner->segment);
            if (segment == plan.instances.end()) return VN_STALE_HANDLE;
            if (segment->ref.kind == Kind::Segment)
                root.segment = &segment->node.program->segments[segment->node.handle->detail];
            else root.isolated = segment->node.segmentContext;
            if (!Ticks(root)) return VN_BAD_PACK;
        }
        layout.stack.emplace_back().initialized = true;
    }
    const auto work = LayoutTree(read, plan.origin.identity, history, layout, service, &plan);
    if (incremental && work == VN_BACKPRESSURE && layout.workExhausted) {
        c.unfinished = std::make_shared<Layout>(std::move(layout));
        plan.moreWork = true;
        return VN_OK;
    }
    if (work != VN_OK) return work;
    if (!EndAt({}, layout.nodes.front().nextClip, anchor.nextClip)) return VN_INVALID_ARG;
    if (layout.nodes.size() == 1) return VN_OK;
    MountOptions options;
    options.replaceOwner = owner->id;
    options.window = {std::max(service.now, owner->window.first), until};
    options.segment = owner->segment;
    options.attempt = owner->attempt;
    options.gains = anchor.inherited;
    const auto firstNew = plan.nextInstance;
    InstanceId result;
    if (const auto rc = Mount(read, history, layout, options, plan, c, result); rc != VN_OK) return rc;
    InheritCuts(plan, c, result, firstNew);
    Withhold(plan, c);
    return VN_OK;
}

VnResult ExtendQueue(const ReadContext& read, const SelectionHistory& history, TreePlan& plan, Continuation& c,
                     Service& service, ResumePoint resume, bool incremental = false) {
    const auto owner = Find(plan, resume.owner), previous = Find(plan, resume.previous);
    const auto* anchor = GetAnchor(c, resume.owner);
    const auto* prior = GetAnchor(c, resume.previous);
    if (owner == plan.instances.end() || previous == plan.instances.end() || !anchor || !prior)
        return VN_STALE_HANDLE;
    const auto& reselect = resume.reselect;
    const auto natural = FinalEnd(c, *anchor);
    const auto until = reselect ? std::min(owner->hardEnd, natural)
                                : std::min(owner->window.last, AdvanceEnd(c, owner->id));
    const bool reversible = Reversible(c, owner->id) && (reselect || until < natural);
    if (resume.next.frame >= Limit(until)) {
        if (reversible) c.queues.push_back(std::move(resume));
        return VN_OK;
    }
    // The saved cursor indexes the active queue, even if a newer queue
    // has a different order or no longer has the same mode.
    const auto& current = *owner;
    const auto* config = Config(current.node);
    if (!config || !current.schedulesRows) return VN_BAD_PACK;
    Layout layout;
    // A partial layout owns drafts from one reader and one cutoff. A new
    // revision must restart at the last published cursor, never mix drafts.
    if (resume.partial && resume.partial->suspendAt == Limit(until) &&
        CanResumeLayout(*resume.partial, read, plan, history)) {
        layout = *resume.partial;
        // A child may already have closed at the original horizon. Finish
        // this pass unchanged and catch up from its mounted cursors.
        if (layout.through < Limit(service.through)) plan.moreWork = true;
    } else {
        // The handoff, including the winning rule, survives slicing and
        // hot reload. Its lock is also the clock for reselecting the row,
        // unless the rows before it no longer end where they did.
        const auto onset = (reselect && !reselect->keepLock) || resume.reserved.empty() ||
                resume.reserved.front().seam != Nonnegative(resume.next.frame)
            ? forever : resume.reserved.front().lock;
        if (incremental && service.work != forever) layout.reserved = resume.reserved;
        else layout.reserved = std::move(resume.reserved);
        layout.now = service.now;
        layout.first = Limit(service.now);
        layout.through = Limit(service.through);
        layout.owner = owner->id;
        layout.depth = Depth(plan, owner->id);
        layout.path = Path(plan, c, owner->id);
        layout.prefix = layout.path.size();
        layout.nodes.resize(2);
        auto& root = layout.nodes[0];
        root.ref = current.ref;
        root.node = current.node;
        root.resourceClosureToken = current.resourceClosureToken;
        root.retained = anchor->retained;
        root.exitByParent = anchor->exitByParent;
        root.exitLead = resume.exitLead;
        root.entry = anchor->entry;
        root.start = {Limit(owner->window.first)};
        // The temporary cutoff is not an authored clip end. While a handoff
        // remains reversible, preserve the exact cursor and uncut leaf extents.
        root.limit = Limit(reselect ? until : (reversible ? natural : owner->window.last));
        layout.suspendAt = Limit(until);
        root.floor = root.start.frame;
        root.end = EndKind::Finite;
        root.exit = resume.next;
        auto& before = layout.nodes[1];
        before.ref = previous->ref;
        before.parent = 0;
        before.entry = prior->entry;
        before.start = {Limit(previous->window.first)};
        before.exit = resume.next;
        before.tail = AudibleTail(c, *previous);
        root.tail = root.entry;
        for (const auto& row : plan.instances) {
            if (row.parent == owner->id && row.id != previous->id)
                root.tail = std::max(root.tail, AudibleTail(c, row));
        }
        before.edge = prior->edge;
        before.after.emplace();
        auto& w = layout.stack.emplace_back();
        w.initialized = true;
        w.previous = 1;
        w.next = resume.next;
        if (onset != forever) layout.handoff = {w.next.frame, onset};
        if (incremental && service.work != forever) w.queue = resume.cursor;
        else w.queue = std::move(resume.cursor);
        // The cursor owns the repeat and list position. Selection memory is
        // shared; a reset or a different root can change it between seams.
        if (config->mode == Mode::Queue) {
            if (config->order == Order::Random || config->resumeFromLast) {
                const auto start = ChoiceFrame(layout, w.next.frame);
                root.projectedAt = start;
                // Repeats belong to the interval that selected their row. The
                // next Shuffle draw projects fresh history after the last repeat.
                if (!ShuffleQueue(*config) || !w.queue->recorded) {
                    const auto at = Ticket(plan.origin.identity, start, plan.nextInstance, {layout.depth, owner->id});
                    ProjectLottery(*w.queue, Project(plan.origin.identity, current.node, history, at, &plan));
                }
                if (onset != forever) {
                    const auto first = SelectionWindowStart(plan, history, w.queue->lottery.key, start);
                    root.floor = std::max(root.floor, Limit(first));
                }
                if (incremental && service.work != forever) Observe(layout.inputs, history, w.queue->lottery.key);
            }
            RowOrder(current.node, w);
        }
    }
    const auto work = LayoutTree(read, plan.origin.identity, history, layout, service, &plan);
    if (incremental && work == VN_BACKPRESSURE && layout.workExhausted) {
        resume.partial = std::make_shared<Layout>(std::move(layout));
        c.queues.push_back(std::move(resume));
        plan.moreWork = true;
        return VN_OK;
    }
    if (work != VN_OK) return work;
    MountOptions options;
    options.previous = previous->id;
    options.replaceOwner = owner->id;
    options.window = owner->window;
    if (reselect || reversible) options.window.last = natural;
    options.segment = owner->segment;
    options.attempt = owner->attempt;
    options.gains = anchor->inherited;
    options.now = service.now;
    const auto firstNew = plan.nextInstance;
    InstanceId result;
    if (const auto rc = Mount(read, history, layout, options, plan, c, result); rc != VN_OK) return rc;
    const auto& branch = layout.nodes.front();
    // Normal lookahead must not reopen an outgoing source at the end of
    // its fade. Only reselection can invalidate an existing finite seam.
    if (branch.end == EndKind::Finite || reselect)
        BoundOwner(plan, c, result, branch.end, branch.exit, branch.tail);
    else if (branch.end == EndKind::Continuous) {
        // A later draw can prove that an unknown end does not exist. The
        // timestamps stay unbounded, and any outer cutoff must stay intact.
        auto i = Find(plan, result);
        while (i != plan.instances.end() && i->end == EndKind::Unknown &&
               Config(i->node) && i->role != Role::Stem) {
            i->end = EndKind::Continuous;
            i = Find(plan, i->parent);
        }
    }
    InheritCuts(plan, c, result, firstNew, Nonnegative(resume.next.frame));
    Withhold(plan, c);
    return VN_OK;
}

} // namespace

// A deferred child holds the cursor immediately after its occurrence.
// Reopen only the path to that cursor, never the audio or a past selection.
static VnResult OpenExitPath(const TreePlan& plan, const Continuation& c, const ResumePoint& queue,
                             U64 now, Layout& layout) {
    layout.checkingExit = true;
    layout.first = Limit(now);
    layout.now = now;
    layout.path = Path(plan, c, queue.owner);
    const Anchor* child = nullptr;
    for (auto id = queue.previous; id;) {
        const auto instance = Find(plan, id);
        const auto* anchor = GetAnchor(c, id);
        if (instance == plan.instances.end() || !anchor) return VN_STALE_HANDLE;
        if (id != queue.previous && id != queue.owner &&
            (!Config(instance->node) || Live(Config(instance->node)) || instance->role == Role::Stem)) break;
        auto& node = layout.nodes.emplace_back();
        node.ref = instance->ref;
        node.node = instance->node;
        node.edge = anchor->edge;
        node.resourceClosureToken = instance->resourceClosureToken;
        node.retained = anchor->retained;
        node.exitByParent = anchor->exitByParent;
        node.end = instance->end;
        node.entry = anchor->entry;
        node.limit = Limit(instance->hardEnd);
        node.start = {Limit(instance->window.first)};
        node.exit = anchor->exactExit;
        node.row = instance->row;
        node.repeat = instance->repeat;
        if (id != queue.previous) {
            auto& frame = layout.stack.emplace_back();
            if (id == queue.owner) frame.queue = queue.cursor;
            else if (instance->schedulesRows) {
                if (!child || !child->after) return VN_STALE_HANDLE;
                frame.queue = *child->after;
            }
        }
        child = anchor;
        id = instance->parent;
    }
    std::reverse(layout.nodes.begin(), layout.nodes.end());
    std::reverse(layout.stack.begin(), layout.stack.end());
    for (std::size_t i = 0; i < layout.stack.size(); ++i) {
        layout.stack[i].index = i;
        layout.stack[i].child = i + 1;
    }
    return VN_OK;
}

static bool NeedsExit(const TreePlan& plan, const ResumePoint& queue) noexcept {
    const auto owner = Find(plan, queue.owner);
    return owner != plan.instances.end() && owner->parent && owner->end != EndKind::Continuous;
}

static bool QueueSelectionChanged(const TreePlan& plan, const SelectionHistory& history,
                                  const Continuation& c) noexcept {
    for (const auto& q : c.queues) {
        const auto& inputs = q.exitLead.inputs;
        if (inputs && SameChoices(*inputs, plan, history)) continue;
        if (!NeedsExit(plan, q)) continue;
        const auto prior = Find(plan, q.previous);
        if (prior != plan.instances.end() && prior->end == EndKind::Finite) return true;
    }
    return false;
}

// Empty previews do not advance selection history. Compare the actual
// predecessor at their original position, including same-frame ordering.
static std::optional<DrawTarget> StaleSilent(const TreePlan& plan, const SelectionHistory& history,
                                             const Continuation& c, U64 now) noexcept {
    std::optional<DrawTarget> stale;
    U64 earliest = forever;
    const auto changed = [&](RowsView<GridPreview> grids, U64 first, InstanceId order, InstanceId owner) {
        if (first < now || first >= earliest) return false;
        const auto at = Ticket(plan.origin.identity, first, order, PlaceIn(plan, owner, first));
        for (const auto& grid : grids) {
            if (!grid.choice) continue;
            const auto* prior = PriorSelection(history, grid.choice->key, at, &plan);
            // Applied resets store a zero-draw state. Its cursor is filled
            // from the owner only when the next projection is made.
            if (prior && prior->draws ? *prior != *grid.choice : grid.choice->draws != 0) return true;
        }
        return false;
    };
    for (const auto& clip : c.emptyFixed) {
        if (!changed(clip.grids, clip.first, clip.order, clip.parent)) continue;
        earliest = clip.first;
        stale = &clip;
    }
    for (const auto& target : c.silentTargets) {
        if (!changed(target.grids, target.first, target.order, target.by.op.owner)) continue;
        const auto op = std::find_if(plan.changes.begin(), plan.changes.end(), [&](const auto& item) {
            return item.attempt == target.by && !item.target && item.stage != ChangeStage::Cancelled &&
                   item.actualStart == forever && item.actualSync == forever;
        });
        if (op == plan.changes.end()) continue;
        earliest = target.first;
        stale = LiveDraw{&*op, target.row};
    }
    if (c.embeddedChoices) {
        for (const auto& anchor : c.anchors) {
            const auto& after = anchor.after;
            if (anchor.grids.empty() && (!after || after->skipped.empty())) continue;
            const auto owner = Find(plan, anchor.id);
            if (owner == plan.instances.end()) continue;
            // Skips after an audible body belong to its outgoing cursor,
            // including the case where no later row was mounted.
            if (after && !after->terminal && changed(after->skipped, owner->exit, owner->id + 1, owner->parent) &&
                std::none_of(c.queues.begin(), c.queues.end(), [&](const auto& q) { return q.previous == owner->id; })) {
                earliest = owner->exit;
                stale = QueueDraw{owner->parent, owner->id};
            }
            if (owner->actualStart != forever || owner->window.first >= owner->window.last ||
                !changed(anchor.grids, owner->window.first, owner->id, owner->id)) continue;
            // A sibling can keep a Blend audible. Rebuild the enclosing
            // occurrence just as for an invalidated audible draw.
            if (auto target = TargetForDraw(plan, owner->id)) {
                earliest = owner->window.first;
                stale = target;
            }
        }
    }
    return stale;
}

bool PendingSelectionChanged(const TreePlan& plan, const SelectionHistory& history) noexcept {
    return plan.continuation && (QueueSelectionChanged(plan, history, *plan.continuation) ||
        StaleSilent(plan, history, *plan.continuation, plan.origin.service.now));
}

static VnResult RefreshExit(const ReadContext& read, const SelectionHistory& history, TreePlan& plan,
                            Continuation& c, Service& service, ResumePoint& queue, bool incremental) {
    const auto& inputs = queue.exitLead.inputs;
    if ((inputs && CanResume(*inputs, read, plan, history)) || !NeedsExit(plan, queue)) {
        if (queue.partial && queue.partial->checkingExit) queue.partial.reset();
        return VN_OK;
    }
    if (incremental && !service.work) {
        plan.moreWork = true;
        return VN_OK;
    }
    Layout layout;
    if (queue.partial && queue.partial->checkingExit &&
        CanResumeLayout(*queue.partial, read, plan, history)) layout = *queue.partial;
    else if (const auto rc = OpenExitPath(plan, c, queue, service.now, layout); rc != VN_OK) return rc;
    const auto rc = LayoutTree(read, plan.origin.identity, history, layout, service, &plan);
    if (incremental && rc == VN_BACKPRESSURE && layout.workExhausted) {
        queue.partial = std::make_shared<Layout>(std::move(layout));
        plan.moreWork = true;
        return VN_OK;
    }
    if (rc != VN_OK) return rc;
    RetainInputs(c, layout, plan.origin.service.now);
    queue.exitLead = std::move(layout.nodes[layout.stack.back().index].exitLead);
    if (!queue.exitLead.inputs) queue.exitLead.inputs = std::make_shared<PlanInputs>(std::move(layout.inputs));
    queue.partial.reset();
    return VN_OK;
}

VnResult RevisitQueue(const ReadContext& read, const SelectionHistory& history, TreePlan& p, Continuation& c,
                      Service service, InstanceId owner, InstanceId source, RowsView<Change> existing, bool rewind) {
    const auto* before = GetAnchor(c, source);
    const auto container = Find(p, owner);
    if (!before || !before->after || container == p.instances.end()) return VN_STALE_HANDLE;
    auto cursor = *before->after;
    cursor.skipped.clear();
    const auto exit = before->exactExit;
    std::erase_if(c.queues, [owner](const auto& q) { return q.owner == owner; });
    ResumePoint resume{owner, source, exit, std::move(cursor)};
    resume.reserved.assign(existing.begin(), existing.end());
    resume.reselect = ResumePoint::Reselection{rewind};
    if (exit.frame == INT64_MAX) {
        // No finite seam exists yet. A lazy child may finish on a later
        // Advance, while an infinite one can become finite on reselection.
        const auto prior = Find(p, source);
        if (prior == p.instances.end()) return VN_STALE_HANDLE;
        const auto kind = prior->end;
        if (kind == EndKind::Unknown || std::any_of(c.queues.begin(), c.queues.end(),
                [&](const auto& q) { return Under(p, q.owner, source); }))
            c.queues.push_back(std::move(resume));
        BoundOwner(p, c, owner, kind, exit, exit);
        return VN_OK;
    }
    // The old end belonged to the old selection. Re-evaluate against the
    // ancestor clip, never against the duration of an unplayed candidate.
    BoundOwner(p, c, owner, EndKind::Unknown, {INT64_MAX}, {INT64_MAX});
    if (rewind || (c.draft && c.draft->retry == ReconcileRevision)) {
        c.queues.push_back(std::move(resume));
        return VN_OK;
    }
    if (const auto rc = RefreshExit(read, history, p, c, service, resume, false); rc != VN_OK) return rc;
    return ExtendQueue(read, history, p, c, service, std::move(resume));
}

InstanceId CurrentChild(const TreePlan& p, InstanceId owner, U64 now, bool nested) noexcept {
    InstanceId id = 0;
    for (const auto& child : p.instances) {
        if (child.parent != owner || child.silent || child.window.first > now) continue;
        if (!id || (child.window.Contains(now) && child.entry < Limit(now))) id = child.id;
    }
    for (const auto& change : p.changes) {
        if (change.attempt.op.owner != owner || change.stage == ChangeStage::Cancelled) continue;
        if (nested) {
            if (change.sync < now || (!change.source && change.lock <= now)) {
                if (change.target || change.sourceEnd <= now) id = change.target;
            } else if (change.source && change.sync == now) id = change.source;
        } else if (change.actualStart != forever || change.actualSync != forever) id = change.target;
    }
    return id;
}
static void Retire(TreePlan& plan, Continuation& c, U64 now) {
    if (!now || plan.instances.empty()) return;
    const auto recovered = [now](const auto& g) {
        return g.kind == GainKind::Restore && g.last <= Limit(now);
    };
    for (auto& anchor : c.anchors) std::erase_if(anchor.inherited, recovered);
    for (auto& leaf : plan.leaves) std::erase_if(leaf.gains, recovered);
    std::unordered_set<InstanceId> protectedIds;
    protectedIds.insert(plan.instances.front().id);
    std::erase_if(c.queues, [&](const auto& cursor) {
        const auto owner = Find(plan, cursor.owner);
        return owner == plan.instances.end() || owner->hardEnd <= now;
    });
    for (const auto& cursor : c.queues) protectedIds.insert(cursor.previous);
    // The outgoing clock owns the seam even if its audio faded out earlier.
    for (const auto& change : plan.changes) {
        if (change.stage == ChangeStage::Cancelled || !change.source || change.sync < now ||
            (change.sync > now && change.sourceEnd > now) || change.hardEnd <= now) continue;
        auto id = change.source;
        while (id) {
            const auto i = Find(plan, id);
            if (i == plan.instances.end() || i->hardEnd <= now) break;
            protectedIds.insert(id);
            const auto* config = Config(i->node);
            if (!config || config->mode == Mode::Blend) break;
            id = CurrentChild(plan, id, now, true);
        }
    }
    for (const auto& t : plan.selections) {
        const auto found = Find(plan, t.instance);
        if (found != plan.instances.end() && found->actualStart == forever) protectedIds.insert(t.instance);
    }
    for (auto& held : c.held) {
        if (held.applied) continue;
        const auto link = std::find_if(plan.changes.begin(), plan.changes.end(), [&](const auto& change) {
            return change.attempt == held.by;
        });
        if (link == plan.changes.end() || link->hardEnd <= now ||
            link->actualStart != forever || link->actualSync != forever) {
            held = {held.by, std::move(held.cuts)};
            held.applied = true;
            continue;
        }
        for (const auto& cut : held.cuts) protectedIds.insert(cut.id);
    }
    // Keep the path to every surviving endpoint, including an unacknowledged
    // selection and the last item needed to calculate a Queue seam.
    for (auto i = plan.instances.rbegin(); i != plan.instances.rend(); ++i) {
        if (i->window.last > now || protectedIds.contains(i->id)) protectedIds.insert(i->parent);
    }
    std::unordered_set<InstanceId> removed;
    for (const auto& i : plan.instances) {
        const bool expired = i.id != plan.instances.front().id && i.hardEnd <= now;
        if (expired || (i.window.last <= now && !protectedIds.contains(i.id))) removed.insert(i.id);
    }
    std::erase_if(plan.changes, [&](const auto& change) {
        if (removed.contains(change.attempt.op.owner)) return true;
        if (change.stage == ChangeStage::Cancelled) return change.decided < now;
        // An earlier second handoff can retire the incoming pickup before
        // this handoff's outgoing source has finished fading.
        return change.sync < now && (!change.source || change.sourceEnd <= now) &&
            (!change.target || removed.contains(change.target) || Find(plan, change.target) == plan.instances.end());
    });
    std::erase_if(plan.events, [&](const auto& e) {
        return removed.contains(e.instance) || removed.contains(e.attempt.op.owner) ||
            (e.frame < now && (e.kind == EventKind::Withdraw || e.kind == EventKind::Restore)) ||
            (e.kind == EventKind::Sync && e.frame < now && !std::any_of(plan.changes.begin(), plan.changes.end(),
                [&](const auto& x) { return x.attempt == e.attempt; }));
    });
    std::erase_if(plan.leaves, [&](const auto& leaf) { return removed.contains(leaf.need.instance); });
    std::erase_if(plan.selections, [&](const auto& t) { return removed.contains(t.instance); });
    std::erase_if(plan.instances, [&](const auto& i) { return removed.contains(i.id); });
    // A hard clip end retires its contents even while an outer cut remains
    // reversible. A later withdrawal must not resurrect an expired pickup.
    if (!removed.empty()) for (auto& held : c.held) {
        std::erase_if(held.cuts, [&](const auto& cut) { return removed.contains(cut.id); });
        std::erase_if(held.events, [&](const auto& event) {
            return removed.contains(event.instance) || removed.contains(event.attempt.op.owner);
        });
        std::erase_if(held.leaves, [&](const auto& leaf) { return removed.contains(leaf.need.instance); });
        std::erase_if(held.selections, [&](const auto& ticket) { return removed.contains(ticket.instance); });
    }
    std::erase_if(c.held, [](const auto& held) { return held.applied && held.cuts.empty(); });
    std::erase_if(c.anchors, [&](const auto& a) { return removed.contains(a.id); });
    std::erase_if(c.emptyFixed, [&](const auto& clip) {
        return removed.contains(clip.parent) || clip.first < now;
    });
    std::erase_if(c.queues, [&](const auto& q) { return removed.contains(q.owner); });
    std::erase_if(c.silentTargets, [&](const auto& silent) {
        return std::none_of(plan.changes.begin(), plan.changes.end(), [&](const auto& change) {
            return change.attempt == silent.by && change.stage != ChangeStage::Cancelled &&
                change.actualStart == forever && change.actualSync == forever;
        });
    });
}

static bool SetsBlendEnd(const TreePlan& plan, InstanceId owner, InstanceId blend) {
    while (owner && owner != blend) {
        const auto i = Find(plan, owner);
        if (i == plan.instances.end() || !Config(i->node) || i->role == Role::Stem) return false;
        owner = i->parent;
    }
    return owner == blend;
}

static VnResult GrowQueues(const ReadContext& read, const SelectionHistory& history, TreePlan& plan,
                           Continuation& c, Service& service, InstanceId blend = 0, bool first = false,
                           bool incremental = false) {
    auto previous = std::move(c.queues);
    c.queues.clear();
    std::sort(previous.begin(), previous.end(), [](const auto& a, const auto& b) { return a.owner > b.owner; });
    for (auto& queue : previous) {
        const auto prior = Find(plan, queue.previous);
        if (prior == plan.instances.end()) continue;
        if (blend && !SetsBlendEnd(plan, queue.owner, blend)) {
            c.queues.push_back(std::move(queue));
            continue;
        }
        if (queue.next.frame == INT64_MAX) {
            if (prior->end != EndKind::Finite) {
                if (queue.reselect && prior->end == EndKind::Continuous) {
                    const auto owner = Find(plan, queue.owner);
                    if (owner != plan.instances.end() && owner->end != prior->end)
                        BoundOwner(plan, c, queue.owner, prior->end, {INT64_MAX}, {INT64_MAX});
                }
                c.queues.push_back(std::move(queue));
                continue;
            }
            const auto* anchor = GetAnchor(c, prior->id);
            if (!anchor) return VN_STALE_HANDLE;
            queue.next = anchor->exactExit;
        }
        if (const auto rc = RefreshExit(read, history, plan, c, service, queue, incremental); rc != VN_OK) return rc;
        const auto lead = queue.exitLead.At(MixFrame(plan.origin.identity, prior->window.first));
        if ((queue.partial && queue.partial->checkingExit) ||
            (!first && !queue.reselect && !queue.partial && prior->window.first >= service.through + lead)) {
            c.queues.push_back(std::move(queue));
            continue;
        }
        if (incremental && !service.work) {
            plan.moreWork = true;
            c.queues.push_back(std::move(queue));
            continue;
        }
        const auto rc = ExtendQueue(read, history, plan, c, service, std::move(queue), incremental);
        if (rc != VN_OK) return rc;
    }
    return VN_OK;
}

// A pickup can cross a reset and overlapping clips can reach a selector
// out of traversal order. Check the actual onsets with the same predicate
// used by the host, then reopen only the affected, unheard row.
static VnResult OrderDraws(const ReadContext& read, const SelectionHistory& history, TreePlan& plan,
                           Continuation& c, Service& service, bool incremental) {
    auto& draws = plan.selections;
    if (c.pendingTarget) {
        const auto rc = ContinueTarget(read, history, plan, c, service, incremental);
        if (rc != VN_OK || c.pendingTarget) return rc;
        c.checkDraws = true;
    }
    while (c.checkDraws) {
        c.checkDraws = false;
        std::sort(draws.begin(), draws.end(), Earlier);
        // A clip replacement can change the selected sound without
        // changing the ticket count. Instance IDs still advance.
        const auto before = draws.size();
        const auto next = plan.nextInstance;
        const auto changed = [&] { return draws.size() != before || plan.nextInstance != next; };
        std::optional<SelectionHistory> trial;
        const auto& active = ActiveHistory(plan, history, trial);
        for (const auto& draw : draws) {
            if (!StaleChoice(plan, active, draw)) continue;
            const auto target = TargetForDraw(plan, draw.instance);
            if (!target) continue;
            if (incremental && !service.work) {
                plan.moreWork = c.checkDraws = true;
                return VN_OK;
            }
            const auto rc = RewindDraw(read, history, plan, c, service, *target, incremental);
            if (rc != VN_OK || c.pendingTarget) return rc;
            if (changed()) break;
        }
        if (!changed()) {
            const auto silent = StaleSilent(plan, active, c, service.now);
            if (!silent) break;
            if (incremental && !service.work) {
                plan.moreWork = c.checkDraws = true;
                return VN_OK;
            }
            const auto rc = RewindDraw(read, history, plan, c, service, *silent, incremental);
            if (rc != VN_OK || c.pendingTarget) return rc;
        }
        c.checkDraws = true;
        std::optional<SelectionHistory> updated;
        const auto rc = GrowQueues(read, ActiveHistory(plan, history, updated), plan, c, service, 0, false, incremental);
        if (rc != VN_OK) return rc;
    }
    return VN_OK;
}

// Live listeners, deferred targets and revision refreshes can add draws
// after the source window was grown. Settle the whole batch before publication.
VnResult FinishPlanning(const ReadContext& read, const SelectionHistory& history, TreePlan& p, Service budget,
                        std::shared_ptr<Continuation> c, bool incremental) {
    while (!p.moreWork) {
        if (c->checkDraws) {
            const auto rc = OrderDraws(read, history, p, *c, budget, incremental);
            if (rc != VN_OK) return rc;
        }
        if (p.moreWork || c->queues.empty()) break;
        // A withdrawal can change an unmounted successor even if no ticket
        // needed reordering. Derive the same history that publication will use.
        std::optional<SelectionHistory> trial;
        const auto& active = ActiveHistory(p, history, trial);
        if (!c->deferredExits && !QueueSelectionChanged(p, active, *c)) break;
        c->deferredExits = false;
        const auto before = p.nextInstance;
        const auto rc = GrowQueues(read, active, p, *c, budget, 0, false, incremental);
        if (rc != VN_OK) return rc;
        if (before == p.nextInstance && !c->checkDraws) break;
    }
    return Finalize(p, std::move(c), history);
}

static bool HasInfiniteRepeat(const ReadContext& read, const SelectionHistory& history, const TreePlan& plan,
                              const Continuation& c, const ResumePoint& queue, Service service) {
    const auto& cursor = queue.cursor;
    if (!cursor.hasInfiniteRepeat || cursor.terminal) return false;
    const auto owner = Find(plan, queue.owner);
    if (owner == plan.instances.end()) return false;
    const auto& node = owner->node;
    const auto* config = Config(node);
    if (!config || !owner->schedulesRows) return false;
    const auto rows = node.program->Rows(*config);
    // Packed rows are in authored order. A later pass can still reach a
    // row before the current cursor, even after a very long finite repeat.
    const auto first = cursor.loop + 1 < cursor.loops.total ? 0u : cursor.index;
    for (auto index = first; index < rows.size(); ++index) {
        const auto& row = rows[index];
        if (!row.repeat.infinite || (config->mode == Mode::Single && row.stableRowOrdinal != cursor.row))
            continue;
        // A row without any body is skipped, even with an infinite repeat.
        BodySearch search;
        search.at = Ticket(plan.origin.identity, service.now, plan.nextInstance);
        OpenRow(node, row, owner->resourceClosureToken, Retained(c, owner->id), search.open);
        Layout layout;
        layout.now = service.now;
        std::vector<GridPreview> checks;
        while (!search.Done() &&
               FindBody(read, plan.origin.identity, history, layout, &plan, search, checks) == VN_OK) {}
        if (search.found) return true;
    }
    return false;
}

VnResult ExtendBlend(const ReadContext& read, const SelectionHistory& history, TreePlan& plan,
                     Continuation& c, Service service, InstanceId blend, U64 lead, bool first, U64& wake) {
    auto boundary = [&](const TreePlan& tree, const Continuation& state) {
        const auto member = Find(tree, blend);
        if (member == tree.instances.end() || member->end != EndKind::Unknown) return forever;
        auto next = forever;
        for (const auto& queue : state.queues) {
            if (!SetsBlendEnd(tree, queue.owner, blend)) continue;
            const auto prior = Find(tree, queue.previous);
            if (prior == tree.instances.end()) continue;
            if (prior->end == EndKind::Continuous || HasInfiniteRepeat(read, history, tree, state, queue, service))
                return forever;
            if (prior->end == EndKind::Finite) next = std::min(next, prior->window.first);
        }
        return next;
    };
    auto next = boundary(plan, c);
    if (next == forever) return VN_OK;
    service.through += std::min<U64>(INT64_MAX - service.through, lead);
    if (next < service.through) {
        if (const auto rc = GrowQueues(read, history, plan, c, service, blend); rc != VN_OK) return rc;
        next = boundary(plan, c);
    } else if (first && plan.leaves.size() < service.leaves && plan.instances.size() < service.instances) {
        // Probe one more seam per branch. Keep it only if it settles the
        // entire exit, so cancelling and reissuing cannot walk a long list.
        auto probe = plan;
        auto state = c;
        const auto rc = GrowQueues(read, history, probe, state, service, blend, true);
        if (rc != VN_OK && rc != service.capacityResult && rc != VN_BACKPRESSURE) return rc;
        if (rc == VN_OK && boundary(probe, state) == forever &&
            probe.leaves.size() < service.leaves && probe.instances.size() < service.instances) {
            plan = std::move(probe);
            c = std::move(state);
            return VN_OK;
        }
    }
    if (next != forever) wake = next - std::min(next, lead);
    return VN_OK;
}

static VnResult GrowWindow(const ReadContext& read, const SelectionHistory& history, TreePlan& plan,
                           Continuation& c, Service& service, bool incremental) {
    std::vector<std::size_t> due;
    for (std::size_t k = 0; k < c.anchors.size(); ++k)
        if (c.anchors[k].nextClip < service.through) due.push_back(k);
    std::stable_sort(due.begin(), due.end(), [&](auto a, auto b) {
        return c.anchors[a].nextClip < c.anchors[b].nextClip;
    });
    // One service budget permits at most one interrupted track. The initial
    // layout has already mounted, so its private slot is free for this pass.
    auto partial = std::move(c.unfinished);
    std::optional<SelectionHistory> trial;
    const auto& active = due.empty() && c.queues.empty() ? history : ActiveHistory(plan, history, trial);
    for (const auto k : due) {
        if (incremental && !service.work) {
            c.unfinished = std::move(partial);
            plan.moreWork = true;
            return VN_OK;
        }
        const auto rc = ExtendTrack(read, active, plan, c, service, c.anchors[k], partial.get(), incremental);
        if (rc != VN_OK || c.unfinished) return rc;
    }
    if (const auto rc = GrowQueues(read, active, plan, c, service, 0, false, incremental); rc != VN_OK) return rc;
    return OrderDraws(read, history, plan, c, service, incremental);
}

VnResult Grow(const ReadContext& read, const SelectionHistory& history, TreePlan& plan, Continuation& c,
              Service& service, bool incremental) {
    Retire(plan, c, service.now);
    const auto rc = GrowWindow(read, history, plan, c, service, incremental);
    if (rc != VN_OK || !incremental || !plan.moreWork || !service.work) return rc;
    // Only a completed, narrower pass can leave work and budget together.
    plan.moreWork = false;
    return GrowWindow(read, history, plan, c, service, true);
}

} // namespace harken::music::detail

namespace harken::music {

static VnResult ShiftTimeline(TreePlan& next, const std::shared_ptr<Continuation>& c, U64 offset);

// Published voices can start or finish while a private batch is being built.
// Carry only receipts for the same occurrence across a retry. The selection
// history has already consumed them.
static void CarryReceipts(const TreePlan& current, TreePlan& restored) {
    for (auto& instance : restored.instances) {
        if (instance.actualStart != forever) continue;
        const auto i = detail::Find(current, instance.id);
        if (i != current.instances.end() && i->attempt == instance.attempt) instance.actualStart = i->actualStart;
    }
    for (auto& change : restored.changes) {
        if (change.stage == ChangeStage::Cancelled || change.stage == ChangeStage::Complete) continue;
        const auto newer = std::find_if(current.changes.begin(), current.changes.end(), [&](const auto& candidate) {
            return candidate.attempt == change.attempt && candidate.source == change.source &&
                   candidate.target == change.target && candidate.stage != ChangeStage::Cancelled;
        });
        if (newer == current.changes.end()) continue;
        change.actualStart = newer->actualStart;
        change.actualSync = newer->actualSync;
        change.stage = newer->stage;
    }
}

VnResult Advance(const ReadContext& read, const TreePlan& plan, Service service,
                 const SelectionHistory& published, TreePlan& out) noexcept try {
    using namespace detail;
    if (!Valid(service) || !plan.continuation || plan.paused || service.now < plan.origin.service.now)
        return VN_INVALID_ARG;
    const auto& prior = *plan.continuation;
    std::optional<SelectionHistory> seek;
    if (prior.seekWithdrawals) {
        seek = published;
        for (const auto& attempt : *prior.seekWithdrawals) AbandonSelections(attempt, *seek);
    }
    const auto& external = seek ? *seek : published;
    std::optional<SelectionHistory> trial;
    const auto& history = prior.locateUntil ? ActiveHistory(plan, external, trial) : external;
    if (prior.draft) {
        const auto& inputs = prior.draft->inputs;
        if (inputs.mixOffset != plan.origin.identity.mixOffset || !CanResume(inputs, read, plan, history)) {
            // An initial locate owns the entire tree. Rolling work must
            // preserve every previously published occurrence and receipt.
            if (const auto& base = prior.draft->published) {
                auto restored = *base;
                CarryReceipts(plan, restored);
                const auto rc = RebaseSelectionClock(restored, plan.origin.identity.mixOffset);
                if (rc != VN_OK) return rc;
                return prior.draft->retry(read, restored, service, history, out);
            }
            auto request = plan.origin;
            request.service = service;
            return LocateRoot(read, request, history, &plan, out);
        }
    }
    if (plan.moreWork && plan.instances.empty()) {
        auto request = plan.origin;
        request.service = service;
        return LocateRoot(read, request, history, &plan, out);
    }
    // Keep the private mount on its original clock until the last work slice.
    // Crossing a selection boundary requires a new projection before publication.
    const auto delay = plan.continuation->locateUntil ? service.now - plan.origin.service.now : 0;
    if (delay && (service.now >= *plan.continuation->locateUntil || plan.origin.hardEnd != forever)) {
        auto request = plan.origin;
        request.service = service;
        return LocateRoot(read, request, history, &plan, out);
    }
    const auto publishAt = service.now;
    service.now -= delay;
    service.through -= delay;
    TreePlan next = plan;
    next.origin.service = service;
    auto c = std::make_shared<Continuation>(*plan.continuation);
    if (!plan.moreWork && service.work != forever) c->draft.emplace(read, plan.origin.identity);
    if (c->draft) c->draft->publishAt = publishAt;
    next.moreWork = false;
    if (c->draft && c->draft->replacements) {
        const auto rc = ContinueRevision(read, history, *c->draft->published, next, *c, service);
        if (rc != VN_OK) return rc;
    }
    if (!next.moreWork) {
        if (const auto status = Grow(read, history, next, *c, service, true); status != VN_OK) return status;
    }
    if (!next.moreWork && std::any_of(c->waitingBlends.begin(), c->waitingBlends.end(),
                    [&](const auto& wait) { return wait.boundary < service.through; })) {
        if (const auto rc = ResolveBlendExits(read, history, next, *c, service); rc != VN_OK) return rc;
    }
    if (const auto status = FinishPlanning(read, history, next, service, c, true); status != VN_OK) return status;
    if (next.moreWork && c->draft && !c->locateUntil && !c->draft->published)
        c->draft->published = std::make_shared<TreePlan>(plan);
    if (delay && !next.moreWork) {
        if (const auto rc = ShiftTimeline(next, c, delay); rc != VN_OK) return rc;
    }
    out = std::move(next);
    return VN_OK;
} catch (...) { return VN_OUT_OF_MEMORY; }

VnResult Seek(const ReadContext& read, const TreePlan& plan, I64 position, Service service,
              const SelectionHistory& history, TreePlan& out) noexcept try {
    if (!plan.continuation || plan.origin.identity.transport == forever) return VN_INVALID_ARG;
    auto request = plan.origin;
    request.mode = StartMode::Position;
    request.service = service;
    request.position = position;
    ++request.identity.transport;
    SelectionHistory trial = history;
    for (const auto& selection : plan.selections) AbandonSelections(selection.attempt, trial);
    TreePlan next;
    if (plan.continuation->seekWithdrawals)
        for (const auto& attempt : *plan.continuation->seekWithdrawals) AbandonSelections(attempt, trial);
    if (const auto rc = detail::LocateRoot(read, request, trial, &plan, next); rc != VN_OK) return rc;
    if (plan.paused && !next.moreWork) return Pause(next, service.now, out);
    out = std::move(next);
    return VN_OK;
} catch (...) { return VN_OUT_OF_MEMORY; }

VnResult Pause(const TreePlan& plan, U64 now, TreePlan& out) noexcept try {
    if (!plan.continuation || plan.paused || now < plan.origin.service.now || now > INT64_MAX)
        return VN_INVALID_ARG;
    auto c = std::make_shared<Continuation>(*plan.continuation);
    TreePlan next = plan;
    c->pausedAt = now;
    next.paused = true;
    next.continuation = std::move(c);
    out = std::move(next);
    return VN_OK;
} catch (...) { return VN_OUT_OF_MEMORY; }

VnResult Resume(const TreePlan& plan, U64 now, TreePlan& out) noexcept try {
    using namespace detail;
    if (!plan.continuation || !plan.paused || now < plan.continuation->pausedAt || now > INT64_MAX)
        return VN_INVALID_ARG;
    const auto offset = now - plan.continuation->pausedAt;
    auto c = std::make_shared<Continuation>(*plan.continuation);
    TreePlan next = plan;
    if (const auto rc = ShiftTimeline(next, c, offset); rc != VN_OK) return rc;
    next.paused = false;
    c->pausedAt = 0;
    next.continuation = std::move(c);
    out = std::move(next);
    return VN_OK;
} catch (...) { return VN_OUT_OF_MEMORY; }

static VnResult ShiftTimeline(TreePlan& next, const std::shared_ptr<Continuation>& c, U64 offset) {
    using namespace detail;
    bool ok = true;
    auto shift = [&](U64& value) {
        if (value == forever) return;
        if (value > INT64_MAX - offset) ok = false;
        else value += offset;
    };
    const Instant moved{Limit(offset)};
    for (auto& i : next.instances) {
        shift(i.window.first);
        shift(i.window.last);
        shift(i.exit);
        shift(i.hardEnd);
        if (!Translate(moved, i.entry, i.entry)) return VN_INVALID_ARG;
    }
    const auto shiftLeaf = [&](PlannedLeaf& leaf) {
        shift(leaf.need.required.first);
        shift(leaf.need.required.last);
        shift(leaf.originalLast);
        shift(leaf.hardEnd);
        shift(leaf.need.source.absoluteLogicalStartFrame);
        for (auto& g : leaf.gains) if (!Translate(moved, g)) return false;
        return true;
    };
    for (auto& leaf : next.leaves) if (!shiftLeaf(leaf)) return VN_INVALID_ARG;
    const auto shiftChange = [&](Change& change) {
        shift(change.firstExecution);
        shift(change.lock);
        shift(change.seam);
        shift(change.sync);
        shift(change.sourceEnd);
        shift(change.hardEnd);
    };
    for (auto& change : next.changes) shiftChange(change);
    for (auto& ticket : next.selections) shift(ticket.start);
    if (const auto rc = RebaseSelectionClock(next, next.origin.identity.mixOffset); rc != VN_OK) return rc;
    for (auto& event : next.events) shift(event.frame);
    for (auto& a : c->anchors) {
        if (!Add(a.entry, moved, a.entry)) return VN_INVALID_ARG;
        if (a.exactExit.frame != INT64_MAX && !Add(a.exactExit, moved, a.exactExit)) return VN_INVALID_ARG;
        if (a.exactTail.frame != INT64_MAX && !Add(a.exactTail, moved, a.exactTail)) return VN_INVALID_ARG;
        shift(a.naturalEnd);
        shift(a.nextClip);
        for (auto& g : a.inherited) if (!Translate(moved, g)) return VN_INVALID_ARG;
    }
    const auto shiftClip = [&](FixedPlacement& clip) {
        if (!Add(clip.entry, moved, clip.entry)) return false;
        shift(clip.first);
        shift(clip.hardEnd);
        for (auto& fade : clip.fades) if (!Translate(moved, fade)) return false;
        return true;
    };
    if (offset) {
        // A reversible cut can restore these events and leaves after resume.
        for (auto& held : c->held) {
            for (auto& cut : held.cuts) {
                if (cut.last) shift(cut.last);
                shift(cut.advanceUntil);
            }
            for (auto& event : held.events) shift(event.frame);
            for (auto& leaf : held.leaves) if (!shiftLeaf(leaf)) return VN_INVALID_ARG;
            for (auto& ticket : held.selections) shift(ticket.start);
        }
        c->unfinished.reset();
        for (auto& clip : c->emptyFixed) if (!shiftClip(clip)) return VN_INVALID_ARG;
        for (auto& target : c->silentTargets) shift(target.first);
        if (c->pendingTarget) {
            auto pending = std::make_shared<Continuation::TargetResume>(
                Continuation::TargetResume{c->pendingTarget->placement, {}});
            if (auto* fixed = std::get_if<Continuation::FixedResume>(&pending->placement)) {
                if (!shiftClip(fixed->clip)) return VN_INVALID_ARG;
            } else shiftChange(std::get<Continuation::LiveResume>(pending->placement).previous);
            c->pendingTarget = std::move(pending);
        }
    }
    for (auto& q : c->queues) {
        if (q.next.frame != INT64_MAX && !Add(q.next, moved, q.next)) return VN_INVALID_ARG;
        for (auto& change : q.reserved) {
            shiftChange(change);
            // Queue motives follow the transport, unlike external writes.
            shift(change.received);
            shift(change.due);
            shift(change.decided);
        }
        // Rolling drafts use absolute frames. Rebuild from the translated
        // published cursor instead of moving a second, private timeline.
        if (offset) {
            q.partial.reset();
            if (q.exitLead.inputs && !q.exitLead.inputs->choices.empty()) q.exitLead.inputs.reset();
        }
    }
    for (auto& wait : c->waitingBlends) shift(wait.boundary);
    shift(next.nextBoundary);
    shift(next.origin.hardEnd);
    shift(next.origin.service.now);
    shift(next.origin.service.through);
    if (c->locateUntil) shift(*c->locateUntil);
    if (offset && c->draft && c->draft->published) {
        auto base = std::make_shared<TreePlan>(*c->draft->published);
        auto state = std::make_shared<Continuation>(*base->continuation);
        if (const auto rc = ShiftTimeline(*base, state, offset); rc != VN_OK) return rc;
        base->continuation = std::move(state);
        c->draft->published = std::move(base);
    }
    return ok ? VN_OK : VN_INVALID_ARG;
}

VnResult Stop(const TreePlan& plan, U64 now, TreePlan& out) noexcept try {
    if (now > INT64_MAX || plan.origin.identity.transport == forever) return VN_INVALID_ARG;
    TreePlan stopped;
    stopped.origin = plan.origin;
    ++stopped.origin.identity.transport;
    stopped.origin.hardEnd = now;
    stopped.origin.service.now = stopped.origin.service.through = now;
    if (!plan.instances.empty()) {
        auto& root = stopped.instances.emplace_back(plan.instances.front());
        root.attempt.transport = stopped.origin.identity.transport;
        root.window = {now, now};
        root.end = EndKind::Empty;
        root.exit = root.hardEnd = now;
        stopped.events.push_back({EventKind::HardStop, root.attempt, root.id, 0, now});
    }
    out = std::move(stopped);
    return VN_OK;
} catch (...) { return VN_OUT_OF_MEMORY; }

} // namespace harken::music
