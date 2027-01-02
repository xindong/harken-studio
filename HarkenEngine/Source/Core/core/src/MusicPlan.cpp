#include "MusicPlanInternal.h"
#include "harken/core/detail/MusicGain.h"

#include <cmath>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace harken::music {
namespace {
using namespace detail;

struct Section {
    InstanceId id = 0;
    Instant entry{};
    U64 exit = forever, tail = forever;
    const Clock* clock = nullptr;
    I64 ticks = 0;
    bool sound = false;
    bool exhausted = false;
    U64 through = forever;
};

bool Started(const Change& change) noexcept {
    return change.actualStart != forever || change.actualSync != forever;
}

bool Cancelled(const Change& change) noexcept { return change.stage == ChangeStage::Cancelled; }

void SetClock(const Instance& i, Section& section) {
    if (i.ref.kind == Kind::Segment) {
        const auto& s = i.node.program->segments[i.node.handle->detail];
        section.clock = &s.clock;
        section.ticks = s.ticks.exit;
    } else if (i.node.segmentContext) {
        section.clock = &i.node.segmentContext->clock;
        section.ticks = i.node.segmentContext->ticks.exit;
    }
}

VnResult SoundCycle(const SoundFacts& facts, U64 now, Section& section) {
    section.sound = true;
    const auto& s = facts.source;
    if (s.loopCount == 1) return VN_OK;
    if (!ForecastablePitch(s)) return VN_CAPABILITY_UNAVAILABLE;
    Need start;
    if (const auto rc = MapSource(facts, 0, start); rc != VN_OK) return rc;
    const auto ratio = start.source.resolvedSourceRatio;
    // On a seam the outgoing pass owns the point. Compute the pass from
    // consumed phase, then round its two unfolded boundaries only once.
    const auto origin = section.entry;
    const auto elapsed = Limit(now) > origin.frame ? now - static_cast<U64>(origin.frame) : 0;
    SourcePhaseStep step;
    ExactSourcePhase phase;
    U64 consumed;
    if (!DecodeSourcePhaseStep(ratio, &step) ||
        !TryJumpSourcePhase(step, s.sourcePhase, elapsed ? elapsed - 1 : 0, &consumed, &phase))
        return VN_INVALID_ARG;
    const auto first = s.loopEndFrame - s.sourceStartFrame;
    const auto span = s.loopEndFrame - s.loopStartFrame;
    auto boundary = [&](U64 distance, Instant& result) {
        U64 frames;
        return FixedSourceOutputFrames(distance, ratio, &frames, s.sourcePhase) &&
               frames <= INT64_MAX && Add(origin, {Limit(frames)}, result);
    };
    auto end = first;
    if (consumed >= first) {
        const auto pass = (consumed - first) / span;
        const auto final = s.loopCount && pass >= s.loopCount - 2u;
        const auto begin = first + (final ? s.loopCount - 2u : pass) * span;
        if (!boundary(begin, section.entry)) return VN_INVALID_ARG;
        // The final finite pass plays to EOF, including the non-looping suffix.
        if (final) { section.tail = section.exit; return VN_OK; }
        if (span > UINT64_MAX - begin) return VN_INVALID_ARG;
        end = begin + span;
    }
    Instant finish;
    if (!boundary(end, finish)) return VN_INVALID_ARG;
    section.exit = section.tail = std::min(section.exit, Nonnegative(finish.frame));
    return VN_OK;
}

VnResult ResolveSection(const TreePlan& p, const Continuation& c, const Instance& owner,
                        InstanceId source, U64 now, Section& section, std::vector<InstanceId>& locks) {
    const auto stem = owner.role == Role::Stem;
    auto id = stem ? owner.segment : source;
    U64 through = forever;
    while (id) {
        const auto i = Find(p, id);
        const auto* anchor = GetAnchor(c, id);
        if (i == p.instances.end() || !anchor) return VN_STALE_HANDLE;
        const auto* config = Config(i->node);
        if (!stem && config && config->mode != Mode::Blend) {
            if (config->mode == Mode::Match && Live(config)) locks.push_back(id);
            const auto parent = id;
            id = CurrentChild(p, parent, now, true);
            // Once a pickup has actually started, an outer handoff may
            // lock the choice but cannot undo its scheduled clock change.
            for (const auto& change : p.changes) {
                if (change.attempt.op.owner == parent && change.source == id && change.target &&
                    !Cancelled(change) && Started(change) && change.sync >= now)
                    through = std::min(through, change.sync);
            }
            continue;
        }
        section = {id, anchor->entry, i->exit, anchor->naturalEnd};
        section.through = through;
        SetClock(*i, section);
        if (anchor->source) return SoundCycle(*anchor->source, now, section);
        break;
    }
    return VN_OK;
}

VnResult FirstSection(const Layout& layout, U64& exit, std::vector<std::size_t>& locks) {
    std::size_t at = 0;
    while (at < layout.nodes.size()) {
        const auto& d = layout.nodes[at];
        const auto* config = Config(d.node);
        if (!config || config->mode == Mode::Blend) {
            exit = d.exit.frame == INT64_MAX ? forever : Nonnegative(d.exit.frame);
            if (d.sound) {
                Section s{0, {}, exit};
                const auto rc = SoundCycle(*d.sound, 0, s);
                if (rc != VN_OK) return rc;
                exit = s.exit;
            }
            return VN_OK;
        }
        if (config->mode == Mode::Match && Live(config)) locks.push_back(at);
        if (at + 1 == layout.nodes.size() || layout.nodes[at + 1].parent != at) break;
        ++at;
    }
    exit = 0;
    return VN_OK;
}

VnResult TargetLayout(const ReadContext& read, const SelectionHistory& history, const TreePlan& p,
                      const Continuation& c, const Instance& owner, Endpoint target, U32 row, Service& service,
                      I64 position, Layout& layout, I64 first = INT64_MIN, U64 start = forever) {
    if (!layout.nodes.empty()) return LayoutTree(read, p.origin.identity, history, layout, service, &p);
    const auto* child = FindChild(*owner.node.program, *owner.node.handle, target.childOrdinal);
    if (!child) return VN_BAD_PACK;
    layout.path = Path(p, c, owner.id);
    layout.prefix = layout.path.size();
    layout.first = first;
    layout.seeking = first > 0;
    layout.now = start == forever ? service.now : start;
    layout.depth = Depth(p, owner.id) + 1;
    layout.outside = PlaceIn(p, owner.id, layout.now);
    const auto horizon = Limit(service.through - service.now);
    if (position > INT64_MAX - horizon) return VN_INVALID_ARG;
    layout.through = std::max<I64>(0, position) + horizon;
    auto& d = layout.nodes.emplace_back();
    d.ref = child->target;
    d.row = row;
    d.edge = {Kind::Container, owner.ref.stableId, target.childOrdinal, absent, {}, owner.resourceClosureToken};
    d.retained = Retained(c, owner.id);
    for (const auto& record : owner.node.program->Rows(*Config(owner.node))) {
        if (row == record.stableRowOrdinal) d.edge.occurrenceOrdinal = record.occurrenceOrdinal;
    }
    layout.path.push_back(d.edge);
    if (owner.role == Role::Stem) {
        auto segment = Find(p, owner.segment);
        if (segment == p.instances.end()) return VN_BAD_PACK;
        if (segment->ref.kind == Kind::Segment)
            d.segment = &segment->node.program->segments[segment->node.handle->detail];
        else d.isolated = segment->node.segmentContext;
        d.role = Role::Stem;
    } else if (Config(owner.node)->mode == Mode::Blend) {
        d.fixed = d.enterRule = true;
        d.floor = d.entry.frame;
    }
    layout.stack.emplace_back();
    return LayoutTree(read, p.origin.identity, history, layout, service, &p);
}

struct SourceGrid {
    const ReadContext& read;
    const SelectionHistory& history;
    TreePlan& plan;
    Continuation& continuation;
    const Instance& owner;
    Service service;

    VnResult Following(const Section& section, U64 edge, Change& change, Section& following) const {
        if (owner.role == Role::Stem || edge >= INT64_MAX) return VN_OK;
        // The old clock owns the seam, even if the target is audible.
        const auto probe = edge + 1;
        std::vector<InstanceId> locks;
        auto resolve = [&]() {
            following = {};
            locks.clear();
            return ResolveSection(plan, continuation, owner, change.source, probe, following, locks);
        };
        if (const auto rc = resolve(); rc != VN_OK) return rc;
        if ((!following.id || following.id == section.id) && probe < INT64_MAX &&
            std::any_of(continuation.queues.begin(), continuation.queues.end(), [&](const auto& q) {
                return Under(plan, q.owner, change.source) && Under(plan, section.id, q.previous);
            })) {
            auto lookahead = service;
            lookahead.through = std::max(lookahead.through, probe + 1);
            if (const auto rc = Grow(read, history, plan, continuation, lookahead); rc != VN_OK) return rc;
            if (const auto rc = resolve(); rc != VN_OK) return rc;
        }
        for (auto id : locks) {
            if (std::find(change.locked.begin(), change.locked.end(), id) == change.locked.end())
                change.locked.push_back(id);
        }
        return VN_OK;
    }

    VnResult Next(Section& section, U64 after, Change& change, bool& found) const {
        found = false;
        const auto bar = change.requestedExit == ExitAt::NextBar;
        auto active = section;
        while (active.clock) {
            Instant next;
            if (NextGrid(*active.clock, active.ticks, active.entry, read.mixRate, Limit(after), bar, next) &&
                Nonnegative(next.frame) <= active.through) {
                found = true;
                section = active;
                change.sync = Nonnegative(next.frame);
                break;
            }
            const auto edge = std::min(active.exit, active.through);
            if (edge == forever || (edge == active.exit && after < edge)) break;
            Section following;
            if (const auto rc = Following(active, edge, change, following); rc != VN_OK) return rc;
            if (!following.id || following.id == active.id ||
                std::min(following.exit, following.through) <= edge) break;
            active = following;
            after = std::max(after, edge);
        }
        return VN_OK;
    }
};

VnResult AudibleLead(const Layout& target, const RuleHandle& handle, U32 rate, I64 position, U64& lead) {
    const auto& rule = *handle.rule;
    const auto start = target.nodes.front().start.frame;
    const auto first = rule.preEntry ? start : std::max<I64>(0, start);
    std::optional<GainWindow> fade;
    const auto rc = MakeFade(rule.fadeIn, handle, rate, position, INT64_MIN, true, false, fade);
    if (rc != VN_OK) return rc;
    const auto actual = AudibleStart(target, 0, first, position, fade);
    if (actual < position) lead = static_cast<U64>(position) - static_cast<U64>(actual);
    return VN_OK;
}

VnResult BlendExit(const SourceGrid& grid, Section& section, Change& change, U32 row, bool first) {
    const auto member = Find(grid.plan, section.id);
    if (member == grid.plan.instances.end()) return VN_STALE_HANDLE;
    const auto* config = Config(member->node);
    if (!config || config->mode != Mode::Blend || member->end != EndKind::Unknown) return VN_OK;
    const auto& rule = *change.rule.rule;
    U64 lead = 0;
    // Entry pickups can start only where the target has audible material.
    // Same Position may instead use earlier body audio up to the fade offset.
    const bool same = change.requestedEnter == EnterAt::SamePosition && rule.fadeIn.enabled;
    if (change.to != none && rule.preEntry && !same && (!rule.fadeIn.enabled || rule.fadeIn.offsetNs < 0)) {
        Layout target;
        auto service = grid.service;
        service.through = service.now;
        auto targetRead = grid.read;
        const auto axes = change.inputs.size();
        targetRead.choiceInputs = &change.inputs;
        const auto rc = TargetLayout(targetRead, grid.history, grid.plan, grid.continuation, grid.owner,
                                     change.to, row, service, 0, target);
        if (rc != VN_OK) {
            if (grid.read.unavailableTarget) *grid.read.unavailableTarget = change;
            return rc;
        }
        if (grid.continuation.draft)
            PlanInputs::Merge(grid.continuation.draft->inputs.variables, change.inputs);
        change.inputs.resize(axes);
        if (const auto status = AudibleLead(target, change.rule, grid.read.mixRate, 0, lead); status != VN_OK)
            return status;
    }
    for (const auto* fade : {&rule.fadeOut, &rule.fadeIn}) {
        if (!fade->enabled || fade->offsetNs >= 0 || (fade == &rule.fadeIn && (!same || change.to == none)))
            continue;
        Instant offset;
        if (!ToInstant(fade->offsetNs, grid.read.mixRate, nullptr, offset)) return VN_INVALID_ARG;
        lead = std::max(lead, static_cast<U64>(-offset.frame));
    }
    auto wake = forever;
    const auto rc = ExtendBlend(grid.read, grid.history, grid.plan, grid.continuation, grid.service,
                                section.id, lead, first, wake);
    if (rc != VN_OK) return rc;
    const auto updated = Find(grid.plan, section.id);
    if (updated == grid.plan.instances.end()) return VN_STALE_HANDLE;
    section.exit = updated->exit;
    section.tail = updated->window.last;
    if (wake != forever) {
        change.sync = forever;
        grid.continuation.waitingBlends.push_back({change.attempt.op, row, wake});
    }
    return VN_OK;
}

VnResult SyncPoint(const SourceGrid& grid, Section& section, U64 now, Change& change, U32 row, bool first) {
    change.sync = now;
    change.actualExit = change.requestedExit;
    if (change.requestedExit == ExitAt::Immediate) return VN_OK;
    if (!section.id) change.exitReason = Reason::NoSection;
    else if (change.requestedExit == ExitAt::ExitPoint) {
        while (section.through < section.exit) {
            Section following;
            const auto rc = grid.Following(section, section.through, change, following);
            if (rc != VN_OK) return rc;
            if (!following.id || following.id == section.id || following.through <= section.through) {
                change.exitReason = Reason::NoExit;
                change.actualExit = ExitAt::Immediate;
                return VN_OK;
            }
            section = following;
        }
        if (section.exit == forever) {
            const auto rc = BlendExit(grid, section, change, row, first);
            if (rc != VN_OK || change.sync == forever) return rc;
        }
        if (section.exit == forever) change.exitReason = Reason::NoExit;
        else if (section.exit < now) change.exitReason = Reason::PastExit;
        else { change.sync = section.exit; return VN_OK; }
    } else if (!section.clock) change.exitReason = Reason::NoClock;
    else {
        bool found = false;
        // A beat must follow the motive strictly. A writable frame at the
        // same beat is still a valid place to start.
        const auto after = std::max(change.due, now ? now - 1 : 0);
        const auto rc = grid.Next(section, after, change, found);
        if (rc != VN_OK || found) return rc;
        change.exitReason = Reason::NoMoreBeats;
    }
    change.actualExit = ExitAt::Immediate;
    return VN_OK;
}

VnResult PositionAndLead(const Layout& target, const Section& section, U64 targetExit, U32 rate,
                         Change& change, bool stem, U64& lead) {
    const auto& rule = *change.rule.rule;
    lead = 0;
    change.actualEnter = stem ? EnterAt::SamePosition : change.requestedEnter;
    change.targetPosition = 0;
    change.enterReason = Reason::None;
    if (target.nodes.empty()) return VN_OK;
    if (change.actualEnter == EnterAt::SamePosition) {
        Instant p;
        if (!Subtract({Limit(change.sync)}, section.entry, p)) return VN_INVALID_ARG;
        if (!section.id || !targetExit) change.enterReason = Reason::NoPosition;
        else if (!stem && p.frame >= Limit(targetExit)) change.enterReason = Reason::TargetTooShort;
        else change.targetPosition = p.frame;
        if (change.enterReason != Reason::None) change.actualEnter = EnterAt::EntryPoint;
    }
    if (!rule.fadeIn.enabled && change.actualEnter == EnterAt::SamePosition) return VN_OK;
    return AudibleLead(target, change.rule, rate, change.targetPosition, lead);
}

static void ContinueFade(TreePlan& plan, Continuation& c, const Change& change, GainWindow& fade, U64 now) {
    if (fade.first > Limit(now) || fade.last <= fade.first) return;
    auto matches = [&](const GainWindow& old) {
        return old.transition && old.kind == GainKind::Restore && old.first <= Limit(now) &&
               Limit(now) < old.last &&
               old.owner.root == change.attempt.op.root && old.owner.owner == change.attempt.op.owner;
    };
    const GainWindow* undo = nullptr;
    // A later scheduled exit can overlap an earlier reversal. An inner
    // choice keeps its own exit. A new handoff continues only the latest
    // reversal and leaves any other contribution untouched.
    const auto priority = [&](const GainWindow& g) {
        return std::tuple{g.owner == change.attempt.op && g.sync == fade.sync, g.first, g.owner.sequence};
    };
    for (const auto& leaf : plan.leaves)
        for (const auto& gain : leaf.gains)
            if (matches(gain) && (!undo || priority(gain) > priority(*undo))) undo = &gain;
    if (!undo) return;
    const auto previous = undo->owner;
    // An internal reselection at the same seam never changes the running
    // envelope. Its phase cannot be inferred from a plateau or a repeated level.
    const bool sameExit = previous == change.attempt.op && fade.sync == undo->sync;
    const auto level = EvaluateGain(*undo, now);
    auto phase = sameExit ? GainPhase(*undo, now) : std::clamp(1.0f - level, 0.0f, 1.0f);
    if (!sameExit && fade.program && fade.curve != absent) {
        float low = 0, high = 1;
        for (unsigned i = 0; i < 25; ++i) {
            const auto candidate = (low + high) * .5f;
            float value;
            if (!EvaluateMusicCurve(*fade.program, fade.curve, candidate, value)) return;
            if (value > level) low = candidate;
            else high = candidate;
        }
        phase = high;
    }
    fade.replacedSequence = previous.sequence;
    if (fade.first == Limit(now)) {
        fade.phaseBegin = phase;
        const auto duration = fade.last - fade.first;
        const auto consumed = sameExit ? std::min(undo->last - Limit(now), duration) :
            phase == 1 ? duration : static_cast<I64>(std::llround(phase * static_cast<double>(duration)));
        fade.elapsedBefore = static_cast<U64>(consumed);
        fade.last = fade.originalLast = fade.first + (duration - consumed);
    }
    const auto replaced = [&](const GainWindow& g) { return g.owner == previous && matches(g); };
    for (auto& leaf : plan.leaves) std::erase_if(leaf.gains, replaced);
    for (auto& anchor : c.anchors) std::erase_if(anchor.inherited, replaced);
    std::erase_if(plan.events, [&](const auto& e) {
        return e.kind == EventKind::Restore && e.attempt.op == previous;
    });
}

struct LiveSlice {
    Service& budget;
    const Change& previous;
    const Continuation::TargetResume* saved;
};

struct TargetWindow {
    U32 row;
    LiveSlice* slice = nullptr;
    Layout tree;
    U64 exit = forever;
    std::vector<std::size_t> locks;
    I64 position = 0;
    U64 onset = forever;
    std::size_t originalInputs = 0;

    bool NeedsNewChoice(const SourceGrid& grid, U64 start) const {
        const auto before = onset == forever ? tree.now : onset;
        if (before == start) return false;
        const auto moved = [&](const Draw& draw) {
            const auto& key = draw.proposed.key;
            return SelectionWindowStart(grid.plan, grid.history, key, start) !=
                   SelectionWindowStart(grid.plan, grid.history, key, before);
        };
        return std::any_of(tree.nodes.begin(), tree.nodes.end(), [&](const auto& d) {
            return (d.entry.frame == 0 && std::any_of(d.silent.begin(), d.silent.end(), moved)) ||
                   (d.proposal && tree.nodes[d.parent].entry.frame == 0 && moved(*d.proposal));
        });
    }

    VnResult Refresh(const SourceGrid& grid, const Section& section, Change& change) {
        if (change.to.kind != EndpointKind::Child) return VN_OK;
        const bool stem = grid.owner.role == Role::Stem;
        const bool bounded = grid.service.instances != forever || grid.service.leaves != forever;
        if (!tree.nodes.empty() && !bounded) return VN_OK;
        Instant offset;
        if (!Subtract({Limit(change.sync)}, section.entry, offset)) return VN_INVALID_ARG;
        I64 at = stem || change.requestedEnter == EnterAt::SamePosition ? offset.frame : 0;
        auto build = [&](Layout& layout, Service service, I64 entry, I64 first) {
            auto targetRead = grid.read;
            targetRead.choiceInputs = slice ? &layout.inputs.variables : &change.inputs;
            if (slice) service.work = slice->budget.work;
            const auto rc = TargetLayout(targetRead, grid.history, grid.plan, grid.continuation, grid.owner,
                                         change.to, row, service, entry, layout, first, change.sync);
            if (slice) {
                slice->budget.work = service.work;
                if (rc == VN_BACKPRESSURE && layout.workExhausted) {
                    grid.continuation.pendingTarget = std::make_shared<Continuation::TargetResume>(
                        Continuation::TargetResume{Continuation::LiveResume{slice->previous, row, entry},
                                                   std::move(layout)});
                    grid.plan.moreWork = true;
                    return rc;
                }
                PlanInputs::Merge(change.inputs, layout.inputs.variables);
            }
            if (grid.continuation.draft)
                PlanInputs::Merge(grid.continuation.draft->inputs.variables, change.inputs);
            if (rc != VN_OK) {
                if (grid.read.unavailableTarget) *grid.read.unavailableTarget = change;
                return rc;
            }
            locks.clear();
            return FirstSection(layout, exit, locks);
        };
        const Layout* bounds = nullptr;
        if (slice && slice->saved) {
            const auto& saved = *slice->saved;
            slice->saved = nullptr;
            const auto& draft = saved.partial;
            if (!draft.nodes.empty() && draft.now >= change.sync &&
                CanResumeLayout(draft, grid.read, grid.plan, grid.history)) {
                if (draft.boundsOnly) bounds = &draft;
                else {
                    tree = draft;
                    position = std::get<Continuation::LiveResume>(saved.placement).position;
                    if (tree.handoff) onset = tree.handoff->onset;
                    change.sync = tree.now;
                    if (tree.through - std::max<I64>(0, position) < Limit(grid.service.through - grid.service.now))
                        grid.plan.moreWork = true;
                    return build(tree, grid.service, position, tree.first);
                }
            }
        }
        if (bounded && at > 0 && !stem) {
            // A short first section falls back to Entry, even if a Queue
            // repeats forever. Resolve authored bounds without walking all
            // its clips or predicting repetitions up to the source position.
            if (tree.nodes.empty()) {
                Layout probe;
                if (bounds) probe = *bounds;
                probe.boundsOnly = true;
                auto service = grid.service;
                service.through = service.now;
                if (const auto rc = build(probe, service, 0, INT64_MIN); rc != VN_OK) return rc;
            }
            if (!section.id || !exit || at >= Limit(exit)) at = 0;
        }
        if (!tree.nodes.empty() && at == position) return VN_OK;
        I64 first = INT64_MIN;
        if (bounded && at > 0) {
            first = at;
            const auto& fade = change.rule.rule->fadeIn;
            if (fade.enabled && fade.offsetNs < 0) {
                Instant start;
                if (!ToInstant(fade.offsetNs, grid.read.mixRate, nullptr, start) || !Add({at}, start, start))
                    return VN_INVALID_ARG;
                first = std::min(first, start.frame);
            }
        }
        position = at;
        tree = {};
        if (onset != forever) tree.handoff = {0, onset};
        return build(tree, grid.service, at, first);
    }
};

VnResult Schedule(const SourceGrid& grid, Section& section, TargetWindow& target, bool stem,
                  U64 earliest, Change& change, std::optional<GainWindow>& in,
                  std::optional<GainWindow>& out, bool missedSync) {
    const auto& read = grid.read;
    const auto& rule = *change.rule.rule;
    auto previous = forever;
    auto earliestUngrid = forever;
    U64 lead = 0;
    for (;;) {
        // A late entrance can move to different clips, or back to Entry.
        if (const auto rc = target.Refresh(grid, section, change); rc != VN_OK) return rc;
        const auto status = PositionAndLead(target.tree, section, target.exit, read.mixRate, change, stem, lead);
        if (status != VN_OK) return status;
        if (lead > INT64_MAX - earliest) return VN_INVALID_ARG;
        const auto minimum = earliest + lead;
        if (earliestUngrid != forever && change.enterReason == Reason::TargetTooShort) {
            // Same Position ran out of target body while solving the lead.
            // Recompute from Entry once, keeping only the original exit bound.
            change.sync = std::max(earliestUngrid, minimum);
            break;
        }
        const bool elastic = !missedSync && rule.whenLate == Late::StayOnTime &&
                             change.actualExit != ExitAt::Immediate && change.sync >= earliest;
        if (change.sync >= minimum || elastic) {
            const auto start = std::max(earliest, change.sync - std::min(change.sync, lead));
            if (target.NeedsNewChoice(grid, start)) {
                target.onset = start;
                target.tree = {};
                change.inputs.resize(target.originalInputs);
                continue;
            }
            if (change.sync < minimum) change.timingReason = Reason::Elastic;
            break;
        }
        if (change.sync == previous) return VN_INVALID_ARG;
        previous = change.sync;
        if (change.actualExit != ExitAt::Immediate) change.timingReason = Reason::Postponed;
        if (section.clock && (change.actualExit == ExitAt::NextBeat || change.actualExit == ExitAt::NextBar)) {
            bool found = false;
            const auto rc = grid.Next(section, change.sync, change, found);
            if (rc != VN_OK) return rc;
            if (found) continue;
            section.exhausted = true;
        }
        if (earliestUngrid == forever) earliestUngrid = change.sync;
        change.sync = minimum;
        // Along Same Position both p and the available early content can
        // grow together. Move to the first limiting edge in one step.
        if (change.actualEnter == EnterAt::SamePosition && lead && rule.fadeIn.enabled &&
            rule.fadeIn.offsetNs < 0) {
            Instant offset;
            if (!ToInstant(rule.fadeIn.offsetNs, read.mixRate, nullptr, offset)) return VN_INVALID_ARG;
            const auto span = static_cast<U64>(-offset.frame);
            if (span > INT64_MAX - earliest) return VN_INVALID_ARG;
            const auto bound = target.exit == forever ? forever : Nonnegative(section.entry.frame) + target.exit;
            change.sync = std::max(change.sync, std::min(bound, earliest + span));
        }
    }
    change.lock = std::max(earliest, change.sync - std::min(change.sync, lead));
    if (change.to.kind == EndpointKind::Child) {
        const auto rc = MakeFade(rule.fadeIn, change.rule, read.mixRate, Limit(change.sync), Limit(earliest),
                                 true, change.timingReason == Reason::Elastic, in);
        if (rc != VN_OK) return rc;
        if (in) in->owner = change.attempt.op;
    }
    change.firstExecution = change.lock;
    if (!change.source) return VN_OK;
    const auto rc = MakeFade(rule.fadeOut, change.rule, read.mixRate, Limit(change.sync), Limit(earliest),
                             false, false, out);
    if (rc != VN_OK) return rc;
    U64 cut = change.sync;
    if (out) {
        out->owner = change.attempt.op;
        ContinueFade(grid.plan, grid.continuation, change, *out, earliest);
        cut = Nonnegative(out->last);
        change.firstExecution = std::min(change.firstExecution, Nonnegative(out->first));
    }
    const bool atExit = change.actualExit == ExitAt::ExitPoint || change.sync >= section.exit;
    if (atExit && section.id) {
        const auto end = rule.postExit ? section.tail :
            section.exit < change.due ? change.sync : std::max(earliest, section.exit);
        const bool stopAtExit = change.actualExit == ExitAt::ExitPoint || section.exhausted;
        if (!rule.postExit && stopAtExit) cut = std::min(cut, end);
        if (!out && rule.postExit) cut = stopAtExit ? end : std::max(cut, end);
        // On a beat or bar seam the next repetition still contributes
        // body audio. Cut handles Post-Exit separately for each old row.
        if (out && stopAtExit) cut = std::min(cut, end);
    }
    change.sourceEnd = std::min(change.sourceEnd, cut);
    return VN_OK;
}

auto Branch(const TreePlan& plan, InstanceId root) {
    std::unordered_set<InstanceId> ids;
    if (root) {
        ids.insert(root);
        for (const auto& i : plan.instances) if (ids.contains(i.parent)) ids.insert(i.id);
    }
    return ids;
}

void RemoveTarget(TreePlan& plan, Continuation& c, const Change& change) {
    auto ids = Branch(plan, change.target);
    // A target without a body has left only the moment of its draws.
    for (const auto& i : plan.instances) if (i.silent && i.attempt == change.attempt) ids.insert(i.id);
    const auto withdrawn = [&](const auto& e) {
        return e.attempt == change.attempt || ids.contains(e.instance) || ids.contains(e.attempt.op.owner);
    };
    std::erase_if(plan.events, withdrawn);
    std::erase_if(plan.leaves, [&](const auto& leaf) { return ids.contains(leaf.need.instance); });
    // Removing an earlier draw also changes every later choice in its interval.
    c.checkDraws |= std::erase_if(plan.selections, [&](const auto& t) { return ids.contains(t.instance); }) != 0;
    std::erase_if(plan.changes, [&](const auto& item) { return ids.contains(item.attempt.op.owner); });
    std::erase_if(plan.instances, [&](const auto& i) { return ids.contains(i.id); });
    std::erase_if(c.anchors, [&](const auto& a) { return ids.contains(a.id); });
    std::erase_if(c.emptyFixed, [&](const auto& clip) { return ids.contains(clip.parent); });
    std::erase_if(c.silentTargets, [&](const auto& silent) {
        return silent.by == change.attempt || ids.contains(silent.by.op.owner);
    });
    std::erase_if(c.queues, [&](const auto& q) { return ids.contains(q.owner); });
    std::erase_if(c.held, [&](const auto& held) { return ids.contains(held.by.op.owner); });
    for (auto& held : c.held) {
        std::erase_if(held.events, withdrawn);
        std::erase_if(held.leaves, [&](const auto& leaf) { return ids.contains(leaf.need.instance); });
        std::erase_if(held.selections, [&](const auto& t) { return ids.contains(t.instance); });
        std::erase_if(held.cuts, [&](const auto& cut) { return ids.contains(cut.id); });
    }
}

void ForEachLeaf(TreePlan& plan, Continuation& c, const auto& visit) {
    for (auto& leaf : plan.leaves) visit(leaf);
    for (auto& held : c.held) for (auto& leaf : held.leaves) visit(leaf);
}

void Cut(TreePlan& p, Continuation& c, Change& change, std::optional<GainWindow> fade,
         const Section& section, bool wholeRow = false) {
    const auto ids = Branch(p, change.source);
    // Another change can still be withdrawn. Do not rely on where it ends
    // a part, but on the part itself.
    const auto finalEnd = [&](const Instance& i) {
        const auto* anchor = GetAnchor(c, i.id);
        return anchor ? FinalEnd(c, *anchor) : i.window.last;
    };
    // An old tail can outlive the outgoing body. A forecast whose body
    // would start on the cutoff must not acquire a new pickup.
    const bool post = change.rule.rule->postExit != 0;
    const bool stopAtExit = !wholeRow && (change.actualExit == ExitAt::ExitPoint || section.exhausted);
    const U64 bodyLimit = stopAtExit ? section.exit :
        fade ? Nonnegative(fade->last) : change.sync;
    std::unordered_map<InstanceId, U64> ends;
    // A tail already playing at the motive may continue to Sync. A newly
    // crossed Exit must not introduce a tail, even through a finite Queue.
    auto withoutTail = [&](const Instance& i) {
        if (post || finalEnd(i) <= i.exit) return change.sourceEnd;
        const auto limit = i.exit < change.due ? change.sync :
            std::max({i.exit, change.decided, change.immutableThroughExclusive});
        return std::min(change.sourceEnd, limit);
    };
    U64 last = change.sourceEnd;
    for (auto& i : p.instances) {
        if (wholeRow) break;
        if (!ids.contains(i.id)) continue;
        if (i.id == change.source) last = withoutTail(i);
        const auto inherited = ends.find(i.parent);
        const auto* config = Config(i.node);
        if (inherited != ends.end()) ends.emplace(i.id, inherited->second);
        // A transparent wrapper is itself a Queue row. Suppress its Start
        // along with its body so a hidden pickup cannot commit a draw.
        else if (!config || config->mode == Mode::Blend || i.role == Role::Stem ||
                 (i.id != section.id && i.entry >= Limit(bodyLimit))) {
            auto end = withoutTail(i);
            if (i.id != section.id && i.entry >= Limit(bodyLimit)) {
                end = i.actualStart == forever ? std::min(i.window.first, bodyLimit) : bodyLimit;
            } else if (i.exit <= change.sync && finalEnd(i) > change.sync && post && !fade) {
                end = finalEnd(i);
            }
            ends.emplace(i.id, end);
            last = std::max(last, std::min(end, finalEnd(i)));
        }
    }
    change.sourceEnd = last;
    Continuation::Held held{change.attempt};
    for (const auto& i : p.instances) {
        if (!ids.contains(i.id)) continue;
        const auto found = ends.find(i.id);
        const auto* anchor = GetAnchor(c, i.id);
        const bool path = stopAtExit && anchor && !anchor->source && Under(p, section.id, i.id);
        held.cuts.push_back({i.id, found == ends.end() ? last : found->second, path ? section.exit : forever});
    }
    c.held.push_back(std::move(held));
    if (fade) {
        for (auto& anchor : c.anchors)
            if (ids.contains(anchor.id) && !anchor.source) anchor.inherited.push_back(*fade);
        ForEachLeaf(p, c, [&](auto& leaf) {
            if (ids.contains(leaf.need.instance) && Nonnegative(fade->first) < leaf.originalLast)
                leaf.gains.push_back(*fade);
        });
    }
    Withhold(p, c);
    if (fade) p.events.push_back({EventKind::Fade, change.attempt, change.source, 0, Nonnegative(fade->first)});
    p.events.push_back({EventKind::End, change.attempt, change.source, 0, change.sourceEnd});
}

// A reversible outer cut can suppress the next Queue pickup. On withdrawal
// resume only those withheld entries, using their original clocks and media.
// Ordinary late media still has to meet its original preparation deadline.
VnResult RejoinHeld(TreePlan& p, const Continuation& c, Continuation::Held& held, U64 now) {
    if (std::none_of(held.events.begin(), held.events.end(), [now](const auto& event) {
        return event.kind == EventKind::Start && event.frame <= now;
    })) return VN_OK;
    std::unordered_map<InstanceId, U64> audible;
    const auto silent = [&](InstanceId id) {
        const auto i = Find(p, id);
        return i != p.instances.end() && i->silent;
    };
    for (const auto& event : held.events)
        if (event.kind == EventKind::Start && !event.leaf && !silent(event.instance))
            audible.emplace(event.instance, forever);
    for (const auto& leaf : held.leaves) {
        const auto i = Find(p, leaf.need.instance);
        if (i == p.instances.end()) return VN_STALE_HANDLE;
        if (std::min(leaf.originalLast, i->window.last) > now)
            audible[i->id] = std::max(now, leaf.need.required.first);
    }
    // A standalone pickup clip may have finished during the cut. Keep the
    // choice open until the remaining sound starts, or Sync if it is silent.
    for (auto i = p.instances.rbegin(); i != p.instances.rend(); ++i) {
        const auto here = audible.find(i->id);
        if (here == audible.end()) continue;
        const auto* anchor = GetAnchor(c, i->id);
        if (!anchor) return VN_STALE_HANDLE;
        if (anchor->nextClip < i->window.last)
            here->second = std::min(here->second, std::max(now, anchor->nextClip));
        const auto parent = audible.find(i->parent);
        if (parent != audible.end()) parent->second = std::min(parent->second, here->second);
    }
    for (auto& link : p.changes) {
        if (!link.target || link.lock >= now || link.sync < now || Started(link) || Cancelled(link)) continue;
        const auto first = audible.find(link.target);
        if (first == audible.end()) continue;
        const auto i = Find(p, link.target);
        if (i == p.instances.end()) return VN_STALE_HANDLE;
        const auto lock = std::min(first->second, link.sync);
        link.firstExecution = link.firstExecution == link.lock ? lock : std::max(now, link.firstExecution);
        link.lock = lock;
        i->window.first = std::min(lock, i->window.last);
    }
    for (auto& i : p.instances) {
        if (!audible.contains(i.id)) continue;
        const auto parent = Find(p, i.parent);
        const auto first = parent == p.instances.end() ? now : std::max(now, parent->window.first);
        i.window.first = std::min(i.window.last, std::max(first, i.window.first));
    }
    for (auto& event : held.events) {
        if (event.kind != EventKind::Start || silent(event.instance)) continue;
        const auto i = Find(p, event.instance);
        if (i == p.instances.end()) return VN_STALE_HANDLE;
        event.frame = i->window.first < i->window.last ? i->window.first : forever;
    }
    std::erase_if(held.events, [](const auto& event) { return event.frame == forever; });
    for (auto& ticket : held.selections) {
        if (silent(ticket.instance)) continue;
        const auto i = Find(p, ticket.instance);
        if (i == p.instances.end()) return VN_STALE_HANDLE;
        ticket.start = i->window.first < i->window.last ? i->window.first : forever;
    }
    std::erase_if(held.selections, [](const auto& ticket) { return ticket.start == forever; });
    for (auto& leaf : held.leaves) {
        auto& need = leaf.need;
        const auto i = Find(p, need.instance);
        if (i == p.instances.end()) return VN_STALE_HANDLE;
        need.required.last = std::min(leaf.originalLast, i->window.last);
        if (need.required.first <= now) need.rejoinOwner = held.by.op.owner;
        if (need.required.first >= i->window.first) continue;
        need.required.first = i->window.first;
        if (need.required.first >= need.required.last) continue;
        const auto* anchor = GetAnchor(c, i->id);
        if (!anchor || !anchor->source || Limit(need.required.first) < i->entry) return VN_STALE_HANDLE;
        const auto elapsed = need.required.first - static_cast<U64>(i->entry);
        if (const auto rc = MapSource(*anchor->source, elapsed, need); rc != VN_OK) return rc;
    }
    std::erase_if(held.leaves, [](const auto& leaf) { return leaf.need.required.first >= leaf.need.required.last; });
    return VN_OK;
}

VnResult Cancel(TreePlan& p, Continuation& c, const Change& change, U64 now) {
    // A sibling can win its claim after this gate has been cancelled.
    // Only the new decision moves to the next writable frame. Rejoining
    // clips must continue the reversal from its original logical frame.
    if (change.committedWithdrawal != forever) now = change.committedWithdrawal;
    if (change.sync == forever && std::erase_if(c.waitingBlends, [&](const auto& wait) {
        return wait.op == change.attempt.op;
    })) {
        const auto owner = Find(p, change.attempt.op.owner);
        if (owner != p.instances.end()) owner->selected = change.from;
        std::erase_if(p.changes, [&](const auto& item) { return item.attempt == change.attempt; });
        return VN_OK;
    }
    RemoveTarget(p, c, change);
    // A Queue may replace its forecast without ever cutting the current
    // row. Such a withdrawal must not reopen a stem retired by a Live edit.
    const auto ids = Branch(p, change.source);
    for (auto& i : p.instances)
        if (i.id == change.attempt.op.owner && !i.schedulesRows) i.selected = change.from;
    for (auto& existing : p.changes) if (existing.attempt == change.attempt) {
        existing.stage = ChangeStage::Cancelled;
        existing.timingReason = Reason::Cancelled;
        existing.locked.clear();
    }
    const auto hold = std::find_if(c.held.begin(), c.held.end(), [&](const auto& item) {
        return item.by == change.attempt;
    });
    if (hold != c.held.end()) {
        auto held = std::move(*hold);
        c.held.erase(hold);
        // Each part plays on up to the next change that still cuts it.
        for (const auto& cut : held.cuts) {
            const auto i = Find(p, cut.id);
            const auto* anchor = GetAnchor(c, cut.id);
            if (i != p.instances.end() && anchor)
                i->window.last = std::max(i->window.first, std::min(anchor->naturalEnd, CutEnd(c, i->id)));
        }
        Withhold(p, c, held.events, held.selections, held.leaves);
        if (const auto rc = RejoinHeld(p, c, held, now); rc != VN_OK) return rc;
        for (auto& leaf : held.leaves) p.leaves.push_back(std::move(leaf));
        for (auto& event : held.events) p.events.push_back(event);
        if (!held.selections.empty()) {
            for (auto& selection : held.selections) p.selections.push_back(std::move(selection));
            // A pause or late rejoin can move the restored draws across a reset.
            if (const auto rc = RebaseSelectionClock(p, p.origin.identity.mixOffset); rc != VN_OK) return rc;
            c.checkDraws = true;
        }
    }
    bool restoring = false;
    const auto restore = [&](std::vector<GainWindow>& gains) {
        for (auto& g : gains) {
            if (!g.transition || g.owner != change.attempt.op || g.kind != GainKind::FadeOut) continue;
            if (g.first >= Limit(now)) continue;
            g.phaseBegin = GainPhase(g, now);
            const auto elapsed = static_cast<I64>(g.elapsedBefore) + (std::min(g.last, Limit(now)) - g.first);
            g.kind = GainKind::Restore;
            g.first = Limit(now);
            g.last = g.first + std::min(elapsed, INT64_MAX - g.first);
            restoring = true;
        }
        std::erase_if(gains, [&](const auto& g) {
            return g.transition && g.owner == change.attempt.op && g.kind == GainKind::FadeOut;
        });
    };
    for (auto& anchor : c.anchors) if (ids.contains(anchor.id)) restore(anchor.inherited);
    for (auto& leaf : p.leaves) {
        if (!ids.contains(leaf.need.instance)) continue;
        const auto instance = Find(p, leaf.need.instance);
        if (instance != p.instances.end())
            leaf.need.required.last = std::min(leaf.originalLast, instance->window.last);
    }
    ForEachLeaf(p, c, [&](auto& leaf) { if (ids.contains(leaf.need.instance)) restore(leaf.gains); });
    p.events.push_back({EventKind::Withdraw, change.attempt, change.attempt.op.owner, 0, now});
    if (restoring) p.events.push_back({EventKind::Restore, change.attempt, change.source, 0, now});
    return VN_OK;
}

bool Blocked(const TreePlan& p, InstanceId id, U64 now) {
    for (const auto& change : p.changes) {
        if (Cancelled(change) || change.attempt.op.owner == id) continue;
        if (change.actualSync == forever && !Started(change) && Under(p, id, change.target)) return true;
        if (change.actualSync == forever &&
            std::find(change.locked.begin(), change.locked.end(), id) != change.locked.end()) return true;
        if ((change.actualSync != forever || now >= change.sync) && Under(p, id, change.source))
            return true;
    }
    return false;
}

VnResult GridSelection(const ReadContext& read, const Instance& i, Endpoint& selected, U32& row) {
    std::vector<ContinuousGridWeight> grid;
    const auto rc = ReadGrid(read, i.node, grid);
    if (rc != VN_OK) return rc;
    selected = grid.empty() ? none : ChildEnd(grid.front().childStableOrdinal);
    row = grid.empty() ? absent : grid.front().stableRowOrdinal;
    return VN_OK;
}

bool RevisionChanged(const ReadContext& read, RowsView<GridPreview> checks) {
    return HasLatest(read) && std::any_of(checks.begin(), checks.end(), [&](const auto& grid) {
        return !grid.retained && grid.token != read.resourceClosureToken;
    });
}

const Continuation::SilentTarget* SilentPreview(const Continuation& c, const Change& change) {
    if (change.target || change.to.kind != EndpointKind::Child || change.sync == forever) return nullptr;
    for (const auto& silent : c.silentTargets)
        if (silent.by == change.attempt) return &silent;
    return nullptr;
}

VnResult GridsChanged(const ReadContext& read, RowsView<GridPreview> checks, bool& changed) {
    // The previous preview owns no lease. Replay from the live owner's
    // cursor rather than borrowing a possibly expired pack.
    if (RevisionChanged(read, checks)) {
        changed = true;
        return VN_OK;
    }
    for (const auto& old : checks) {
        if (old.revisionOnly) continue;
        auto ref = old.ref;
        ReadContext source;
        const auto rc = SelectTargetReader(read, old.token, ref, source, old.retained);
        if (rc != VN_OK) return rc;
        ResolvedNode node;
        if (!source.resolve) return VN_INVALID_ARG;
        if (const auto result = source.resolve(source.context, ref, node); result != VN_OK) return result;
        const auto* config = Config(node);
        if (!config || (config->mode != Mode::Match && config->mode != Mode::Blend)) return VN_BAD_PACK;
        std::vector<ContinuousGridWeight> grid;
        if (const auto result = ReadGrid(source, node, grid); result != VN_OK) return result;
        if (config->mode == Mode::Match)
            changed = old.selected != (grid.empty() ? none : ChildEnd(grid.front().childStableOrdinal));
        else
            changed = !std::equal(grid.begin(), grid.end(), old.blend.begin(), old.blend.end(),
                [](const auto& a, const auto& b) {
                    return a.childStableOrdinal == b.childStableOrdinal &&
                           a.stableRowOrdinal == b.stableRowOrdinal && a.weight == b.weight;
                });
        if (changed) break;
    }
    return VN_OK;
}

VnResult PendingChoiceChanged(const ReadContext& read, const TreePlan& plan, const Continuation& c,
                             const Instance& i, bool& changed) {
    const auto* anchor = GetAnchor(c, i.id);
    if (!anchor) return VN_STALE_HANDLE;
    if (HasLatest(read) && !anchor->retained) {
        Instance current;
        const auto status = Latest(read, i, current, changed);
        if (status != VN_OK || changed) return status;
    }
    if (anchor->source && anchor->source->source.endMutationPossible) {
        auto ref = i.ref;
        ReadContext reader;
        const auto rc = SelectTargetReader(read, i.resourceClosureToken, ref, reader, anchor->retained);
        if (rc != VN_OK) return rc;
        if (!reader.sound) return VN_INVALID_ARG;
        SoundFacts facts;
        const auto path = Path(plan, c, i.id);
        if (const auto status = reader.sound(reader.context, ref, path, facts); status != VN_OK) return status;
        changed = facts.source.resolvedSourceRatio != anchor->source->source.resolvedSourceRatio;
        if (changed) return VN_OK;
    }
    if (const auto rc = GridsChanged(read, anchor->grids, changed); rc != VN_OK || changed) return rc;
    if (anchor->after) {
        const auto rc = GridsChanged(read, anchor->after->skipped, changed);
        if (rc != VN_OK || changed) return rc;
    }
    const auto* config = Config(i.node);
    if (!config || config->mode != Mode::Match) return VN_OK;
    Endpoint endpoint;
    U32 row;
    const auto rc = GridSelection(read, i, endpoint, row);
    if (rc != VN_OK) return rc;
    changed = endpoint != i.selected;
    return VN_OK;
}

VnResult TargetChanged(const ReadContext& read, const TreePlan& p, const Continuation& c,
                       InstanceId target, bool& changed) {
    if (!target) return VN_OK;
    const auto ids = Branch(p, target);
    for (const auto& i : p.instances) {
        if (!ids.contains(i.id) || i.silent || i.actualStart != forever) continue;
        const auto rc = PendingChoiceChanged(read, p, c, i, changed);
        if (rc != VN_OK || changed) return rc;
    }
    return VN_OK;
}

// The choices on the way to the section that plays first. What changes inside
// of it neither moves the hand-over nor asks for another entrance.
VnResult PathChanged(const ReadContext& read, const TreePlan& p, const Continuation& c, InstanceId id, bool& changed) {
    while (!changed) {
        const auto i = Find(p, id);
        const auto* config = i == p.instances.end() ? nullptr : Config(i->node);
        if (!config || config->mode == Mode::Blend || i->role == Role::Stem) break;
        if (const auto rc = PendingChoiceChanged(read, p, c, *i, changed); rc != VN_OK) return rc;
        const auto child = std::find_if(p.instances.begin(), p.instances.end(), [&](const auto& item) {
            return item.parent == i->id && !item.silent;
        });
        if (child == p.instances.end()) break;
        id = child->id;
    }
    return VN_OK;
}

VnResult LockSource(TreePlan& p, Continuation& c, const Change& change, U64 earliest) {
    for (const auto id : change.locked) {
        const auto pending = std::find_if(p.changes.rbegin(), p.changes.rend(), [&](const auto& prior) {
            return !Started(prior) && !Cancelled(prior) && prior.attempt.op.owner == id;
        });
        if (pending != p.changes.rend()) {
            const auto prior = *pending;
            if (const auto rc = Cancel(p, c, prior, earliest); rc != VN_OK) return rc;
        }
    }
    return VN_OK;
}

// Waiting for media does not freeze the exit of a playing Sound. Match
// the old point exactly so a postponed sync or another pass cannot move.
bool FollowsSoundExit(const TreePlan& before, const Change& change, InstanceId id) noexcept {
    const auto sound = Find(before, id);
    if (sound == before.instances.end() || sound->exit != change.sync ||
        change.actualExit != ExitAt::ExitPoint || change.timingReason == Reason::Postponed) return false;
    const auto* anchor = GetAnchor(*before.continuation, id);
    return anchor && anchor->source && anchor->source->source.loopCount == 1 && Under(before, id, change.source);
}

VnResult Prepare(const ReadContext& read, const SelectionHistory& history, TreePlan& p, Continuation& c,
                 const Instance& owner, Endpoint target, U32 row, const Motive& motive,
                 const Change* replacing = nullptr, U64 readyAt = 0, const TreePlan* before = nullptr,
                 LiveSlice* slice = nullptr) {
    const auto earliest = std::max({motive.service.now, motive.due, motive.immutableThroughExclusive, readyAt});
    if (earliest > INT64_MAX || earliest >= owner.window.last) return VN_OK;
    const bool stem = owner.role == Role::Stem;
    Change change;
    // Keep just the selection axes of this owner and its projected target.
    // A failure must not reopen on an unrelated change in the surviving source.
    const auto axes = Config(owner.node)->axes;
    for (const auto& axis : owner.node.program->axes.subspan(axes.first, axes.count)) {
        float value = 0;
        if (!read.variable) return VN_INVALID_ARG;
        if (const auto rc = read.variable(read.context, axis.variable, value); rc != VN_OK) return rc;
        change.inputs.push_back({axis.variable, value});
    }
    if (c.draft) PlanInputs::Merge(c.draft->inputs.variables, change.inputs);
    change.received = motive.received;
    change.due = motive.due;
    change.decided = motive.service.now;
    change.immutableThroughExclusive = motive.immutableThroughExclusive;
    change.physical = replacing ? replacing->physical : motive.physical;
    if (replacing && change.physical.received != forever) {
        change.physical.decided = motive.physical.decided;
        change.physical.immutable = motive.physical.immutable;
    }
    // The target also has to go on if a change around it is withdrawn.
    const auto stop = std::min(owner.window.last, owner.hardEnd);
    const auto* carrier = GetAnchor(c, owner.id);
    if (!carrier) return VN_STALE_HANDLE;
    change.hardEnd = std::min(FinalEnd(c, *carrier), owner.hardEnd);
    change.to = target;
    change.source = replacing ? replacing->source : CurrentChild(p, owner.id, earliest, false);
    auto source = Find(p, change.source);
    // A covered handoff can still land exactly on the source's exclusive
    // end. Resolve the outgoing pass there only for the original decision.
    const bool atExit = !stem && readyAt && earliest && source != p.instances.end() &&
        source->window.last == earliest && std::any_of(motive.waiting.begin(), motive.waiting.end(),
            [&](const auto& prior) {
                return prior.attempt.op.owner == owner.id && prior.source == change.source &&
                    prior.to == target && ((prior.sync == earliest && prior.lock == earliest) ||
                        (prior.sync < earliest && prior.CanSlideToSourceEnd()));
            });
    // A part stays selected after its own end, but not after it was left.
    const bool over = source != p.instances.end() && source->window.last <= earliest &&
        (stem ? Find(p, owner.id)->selected != ChildEnd(source->childOrdinal) : !atExit);
    if (source == p.instances.end() || over) {
        change.source = 0;
        change.from = none;
    } else {
        change.from = ChildEnd(source->childOrdinal);
        const auto* anchor = GetAnchor(c, source->id);
        change.sourceEnd = anchor ? FinalEnd(c, *anchor) : source->window.last;
    }
    if (change.from == target && !replacing) {
        Find(p, owner.id)->selected = target;
        return VN_OK;
    }
    if (!replacing) {
        for (const auto& prior : motive.waiting) {
            if (prior.attempt.op.owner != owner.id || prior.from != change.from ||
                prior.to != target || prior.source != change.source) continue;
            replacing = &prior;
            change.received = prior.received;
            change.due = prior.due;
            change.physical.received = prior.physical.received;
            change.physical.due = prior.physical.due;
            break;
        }
    }
    if (replacing) {
        change.rule = replacing->rule;
        change.attempt = replacing->attempt;
        if (replacing->sync != forever) ++change.attempt.attempt;
        change.attempt.contentRevision = read.contentRevision;
    } else {
        change.attempt = NewAttempt(p, read, owner.id);
        auto active = owner.node;
        if (!HasLatest(read) && read.resolve && read.ruleRevision != owner.attempt.ruleRevision) {
            ResolvedNode latest;
            const auto rc = read.resolve(read.context, owner.ref, latest);
            if (rc != VN_OK) return rc;
            if (latest && Config(latest) && latest.selectionFingerprint == active.selectionFingerprint) {
                latest.role = active.role;
                active = latest;
            }
        }
        const auto rc = RuleFor(read, owner.resourceClosureToken, active, change.from, target, change.rule,
                                Retained(c, owner.id));
        if (rc != VN_OK) return rc;
    }
    change.requestedExit = change.rule.rule->exitAt;
    change.requestedEnter = change.rule.rule->enterAt;
    Section section;
    const auto resolved = ResolveSection(p, c, owner, change.source, atExit ? earliest - 1 : earliest, section, change.locked);
    if (resolved != VN_OK) return resolved;
    std::optional<SelectionHistory> trial;
    const auto& active = ActiveHistory(p, history, trial);
    const SourceGrid grid{read, active, p, c, owner, motive.service};
    // The current pass supplies both the Live exit and the elapsed
    // position. A Queue still sees the natural end of the final pass.
    U64 movedExit = forever;
    if (section.sound) {
        for (const auto& boundary : motive.pitchBoundaries) {
            if (boundary.instance != section.id || boundary.cycleExit == forever ||
                boundary.cycleExit < earliest) continue;
            const auto* anchor = GetAnchor(c, section.id);
            if (boundary.cycleEntry != forever) section.entry = {Limit(boundary.cycleEntry)};
            else {
                // A seek can admit a leaf in a later pass. Keep that
                // authored pass until the first wrap after admission.
                const auto sound = Find(p, section.id);
                section.entry = anchor->entry;
                if (sound->actualStart != forever && Limit(sound->actualStart) > section.entry.frame) {
                    const auto rc = SoundCycle(*anchor->source, sound->actualStart + 1, section);
                    if (rc != VN_OK) return rc;
                }
            }
            section.exit = section.tail = boundary.cycleExit;
            if (before && replacing && FollowsSoundExit(*before, *replacing, section.id)) movedExit = section.exit;
        }
    }
    const auto sync = SyncPoint(grid, section, earliest, change, row, !replacing);
    if (sync != VN_OK) return sync;
    if (change.sync == forever) {
        if (const auto rc = BindRevisions(read, change.rule, 0, change.attempt); rc != VN_OK) return rc;
        if (const auto rc = LockSource(p, c, change, earliest); rc != VN_OK) return rc;
        Find(p, owner.id)->selected = target;
        p.changes.push_back(std::move(change));
        return VN_OK;
    }
    if (replacing && change.sync != movedExit && replacing->sync != forever && replacing->sync >= earliest)
        change.sync = replacing->sync;
    TargetWindow preview{row, slice};
    preview.originalInputs = change.inputs.size();
    if (const auto rc = preview.Refresh(grid, section, change); rc != VN_OK) return rc;
    const auto& targetTree = preview.tree;
    const auto targetToken = targetTree.nodes.empty() ? 0 : targetTree.nodes.front().resourceClosureToken;
    if (const auto rc = BindRevisions(read, change.rule, targetToken, change.attempt); rc != VN_OK) return rc;
    std::optional<GainWindow> in, out;
    // A delayed read may still meet the original sync. Only a missed
    // handoff needs the full pickup on a later grid point.
    const bool missedSync = readyAt && (!replacing || replacing->sync != change.sync || earliest > replacing->sync);
    const auto timed = Schedule(grid, section, preview, stem, earliest, change, in, out, missedSync);
    if (timed != VN_OK) return timed;
    if (replacing && replacing->sync == change.sync && change.timingReason == Reason::None) {
        change.received = replacing->received;
        change.due = replacing->due;
        change.timingReason = replacing->timingReason;
    }
    if (replacing && !readyAt && (change.due != replacing->due || change.received != replacing->received))
        change.physical = motive.physical;
    if (change.lock >= stop && !stem) return VN_OK;
    if (readyAt && change.timingReason != Reason::Elastic) change.timingReason = Reason::LateMedia;
    const bool suppress = stem && change.lock >= section.exit;
    if (suppress) change.enterReason = Reason::SegmentEnded;
    if (const auto rc = LockSource(p, c, change, earliest); rc != VN_OK) return rc;
    if (change.source) Cut(p, c, change, out, section);
    if (!suppress && !targetTree.nodes.empty() && change.lock < stop) {
        MountOptions options;
        options.parent = owner.id;
        options.segment = owner.segment;
        options.attempt = change.attempt;
        if (!Subtract({Limit(change.sync)}, {change.targetPosition}, options.anchor)) return VN_INVALID_ARG;
        auto first = change.lock;
        if (!change.rule.rule->preEntry) first = std::max(first, Nonnegative(options.anchor.frame));
        options.window = {first, change.hardEnd};
        if (const auto* parent = GetAnchor(c, owner.id)) options.gains = parent->inherited;
        if (in) options.gains.push_back(*in);
        options.lockPath = preview.locks;
        options.locks = &change.locked;
        const auto firstNew = p.nextInstance;
        const auto rc = Mount(read, active, targetTree, options, p, c, change.target);
        if (rc != VN_OK) {
            change.target = 0;
            if (read.unavailableTarget) *read.unavailableTarget = change;
            return rc;
        }
        InheritCuts(p, c, owner.id, firstNew);
    }
    Find(p, owner.id)->selected = target;
    // The older source still leaves on its own schedule. Reaching the older
    // sync can no longer make a target that already left current again.
    for (const auto& older : p.changes) {
        if (Cancelled(older) || !change.source || older.target != change.source || change.sync >= older.sync)
            continue;
        std::erase_if(p.events, [&](const auto& e) {
            return e.kind == EventKind::Sync && e.attempt == older.attempt;
        });
    }
    if (change.sync <= change.hardEnd)
        p.events.push_back({EventKind::Sync, change.attempt, owner.id, 0, change.sync});
    p.changes.push_back(std::move(change));
    Withhold(p, c);
    return VN_OK;
}

// The old handoff owns the source cut, rule and sync. Copy both records
// before withdrawal removes the preview and invalidates instance iterators.
VnResult ReplaceLive(const ReadContext& read, const SelectionHistory& history, TreePlan& p,
                     Continuation& c, Service& service, Instance owner, Change previous, U32 row,
                     bool incremental = false, const Continuation::TargetResume* saved = nullptr) {
    Motive original;
    original.service = service;
    original.received = previous.received;
    original.due = previous.due;
    original.immutableThroughExclusive = previous.immutableThroughExclusive;
    original.physical = previous.physical;
    if (!saved) {
        if (const auto rc = Cancel(p, c, previous, service.now); rc != VN_OK) return rc;
    }
    LiveSlice slice{service, previous, saved};
    const auto rc = Prepare(read, history, p, c, owner, previous.to, row, original, &previous, 0, nullptr,
                            incremental ? &slice : nullptr);
    return rc == VN_BACKPRESSURE && c.pendingTarget ? VN_OK : rc;
}

VnResult Blend(const ReadContext& read, const SelectionHistory& history, TreePlan& p,
               Continuation& c, const Instance& owner, const Motive& motive, U64 now) {
    const auto& config = *Config(owner.node);
    const auto* carrier = GetAnchor(c, owner.id);
    if (!carrier) return VN_STALE_HANDLE;
    const auto previous = carrier->regions;
    const auto inherited = carrier->inherited;
    const auto natural = FinalEnd(c, *carrier);
    const auto live = Live(&config) && owner.role == Role::Paragraph;
    std::vector<ContinuousGridWeight> grid;
    if (const auto rc = ReadGrid(read, owner.node, grid); rc != VN_OK) return rc;
    auto adjust = [&](std::vector<GainWindow>& gains, InstanceId child, float value) {
        for (auto& gain : gains) {
            if (gain.kind != GainKind::Region || gain.owner.owner != owner.id ||
                gain.owner.sequence != child || gain.to == value) continue;
            gain.from = EvaluateGain(gain, now);
            gain.to = value;
            gain.first = Limit(now);
            gain.last = Limit(now + config.envelopeFrames);
            gain.originalFirst = gain.originalLast = gain.sync = 0;
        }
    };
    const auto levelFor = [&](U32 ordinal) {
        const auto member = std::find_if(grid.begin(), grid.end(), [&](const auto& g) {
            return g.childStableOrdinal == ordinal;
        });
        return member == grid.end() ? 0.0f : member->weight;
    };
    std::vector<InstanceId> left;
    for (const auto& i : p.instances) {
        if (i.parent != owner.id || (i.silent ? i.actualStart != forever || i.window.first < now : i.window.last <= now))
            continue;
        const float level = levelFor(i.childOrdinal);
        const auto ids = Branch(p, i.id);
        if (live && level == 0.0f) {
            // A member that left stays out, whatever is withdrawn later.
            auto& held = c.held.emplace_back();
            held.applied = true;
            for (const auto& child : p.instances)
                if (ids.contains(child.id)) held.cuts.push_back({child.id, now});
            left.push_back(i.id);
            std::erase_if(c.queues, [&](const auto& q) { return ids.contains(q.owner); });
            std::erase_if(c.emptyFixed, [&](const auto& slot) { return ids.contains(slot.parent); });
        } else {
            ForEachLeaf(p, c, [&](auto& leaf) {
                if (ids.contains(leaf.need.instance)) adjust(leaf.gains, i.id, level);
            });
            for (auto& a : c.anchors) if (ids.contains(a.id)) adjust(a.inherited, i.id, level);
        }
    }
    Withhold(p, c);
    for (const auto id : left) {
        const auto i = Find(p, id);
        if (!i->silent) p.events.push_back({EventKind::HardStop, i->attempt, id, 0, now});
    }
    if (!live) return VN_OK;
    std::erase_if(c.emptyFixed, [&](const auto& clip) {
        return clip.parent == owner.id && levelFor(clip.edge.childOrdinal) <= 0;
    });
    for (auto& clip : c.emptyFixed)
        if (clip.parent == owner.id) adjust(clip.fades, 0, levelFor(clip.edge.childOrdinal));
    std::vector<U32> active;
    std::optional<SelectionHistory> trial;
    const auto& remaining = ActiveHistory(p, history, trial);
    auto service = motive.service;
    for (const auto& weight : grid) {
        if (weight.weight <= 0) continue;
        active.push_back(weight.childStableOrdinal);
        if (std::find(previous.begin(), previous.end(), weight.childStableOrdinal) != previous.end()) continue;
        Layout layout;
        const auto rc = TargetLayout(read, remaining, p, c, owner, ChildEnd(weight.childStableOrdinal),
                                     weight.stableRowOrdinal, service, 0, layout, INT64_MIN, now);
        if (rc != VN_OK) return rc;
        MountOptions options;
        options.parent = owner.id;
        options.segment = owner.segment;
        options.attempt = NewAttempt(p, read, owner.id);
        if (const auto result = BindRevisions(read, {}, layout.nodes.front().resourceClosureToken, options.attempt);
            result != VN_OK) return result;
        options.anchor = {Limit(now)};
        options.window = {now, std::min(natural, owner.hardEnd)};
        options.gains = inherited;
        auto& region = layout.nodes.front().gains.emplace_back();
        region.kind = GainKind::Region;
        region.from = region.to = weight.weight;
        InstanceId added;
        const auto firstNew = p.nextInstance;
        const auto result = Mount(read, remaining, layout, options, p, c, added);
        if (result != VN_OK) return result;
        InheritCuts(p, c, owner.id, firstNew);
    }
    Withhold(p, c);
    for (auto& a : c.anchors) if (a.id == owner.id) a.regions = std::move(active);
    return VN_OK;
}

VnResult RemountFixed(const ReadContext& read, const SelectionHistory& history, TreePlan& p, Continuation& c,
                     Service& service, const FixedPlacement& clip, InstanceId previous,
                     bool incremental = false, const Continuation::TargetResume* resume = nullptr) {
    if (!previous) {
        std::erase_if(c.emptyFixed, [&](const auto& old) {
            return old.parent == clip.parent && (clip.edge.ownerKind == Kind::Track
                ? old.edge.clipId == clip.edge.clipId : old.edge.childOrdinal == clip.edge.childOrdinal);
        });
        previous = clip.silence;
    }
    const auto parent = Find(p, clip.parent);
    if (parent == p.instances.end()) return VN_OK;
    const auto* carrier = GetAnchor(c, clip.parent);
    if (!carrier || !parent->node) return VN_STALE_HANDLE;
    const auto* child = FindChild(*parent->node.program, *parent->node.handle, clip.edge.childOrdinal);
    if (!child) return VN_BAD_PACK;
    MountOptions placement;
    placement.parent = clip.parent;
    placement.segment = parent->segment;
    placement.window = {std::max({parent->window.first, service.now, Nonnegative(clip.entry.frame)}),
                        std::min(Reversible(c, clip.parent) ? FinalEnd(c, *carrier) : parent->window.last, clip.hardEnd)};
    if (placement.window.first >= placement.window.last) return VN_OK;
    placement.gains = carrier->inherited;
    const bool retained = carrier->retained || (previous && Retained(c, previous)) ||
        (resume && std::get<Continuation::FixedResume>(resume->placement).retained);
    if (previous) {
        Change replaced;
        replaced.target = previous;
        RemoveTarget(p, c, replaced);
    }
    std::optional<SelectionHistory> trial;
    const auto& active = ActiveHistory(p, history, trial);
    Layout layout;
    if (resume && !resume->partial.nodes.empty() && CanResumeLayout(resume->partial, read, p, active)) {
        layout = resume->partial;
        if (layout.through < Limit(service.through)) p.moreWork = true;
    } else {
        layout.path = Path(p, c, clip.parent);
        layout.path.push_back(clip.edge);
        layout.prefix = layout.path.size();
        layout.depth = Depth(p, clip.parent) + 1;
        layout.outside = PlaceIn(p, clip.parent, placement.window.first);
        // Same Position can trim a clip to a later parent start. Project
        // choices there while keeping the authored entry for source phase.
        layout.now = placement.window.first;
        layout.first = Limit(placement.window.first);
        layout.seeking = clip.entry.frame < layout.first;
        layout.through = Limit(service.through);
        auto& draft = layout.nodes.emplace_back();
        draft.fixed = draft.enterRule = true;
        draft.entry = clip.entry;
        draft.floor = clip.entry.frame;
        draft.limit = Limit(clip.hardEnd);
        draft.gains = clip.fades;
        draft.ref = child->target;
        draft.edge = clip.edge;
        draft.row = clip.row;
        draft.retained = retained;
        layout.stack.emplace_back();
    }
    const auto rc = LayoutTree(read, p.origin.identity, active, layout, service, &p);
    if (incremental && rc == VN_BACKPRESSURE && layout.workExhausted) {
        c.pendingTarget = std::make_shared<Continuation::TargetResume>(
            Continuation::TargetResume{Continuation::FixedResume{clip, retained}, std::move(layout)});
        p.moreWork = true;
        return VN_OK;
    }
    if (rc != VN_OK) return rc;
    placement.attempt = NewAttempt(p, read, clip.parent);
    if (const auto rc = BindRevisions(read, {}, layout.nodes.front().resourceClosureToken, placement.attempt);
        rc != VN_OK) return rc;
    const auto firstNew = p.nextInstance;
    InstanceId target;
    if (const auto rc = Mount(read, active, layout, placement, p, c, target); rc != VN_OK) return rc;
    InheritCuts(p, c, clip.parent, firstNew);
    Withhold(p, c);
    return VN_OK;
}

VnResult ReplaceFixed(const ReadContext& read, const SelectionHistory& history, TreePlan& p, Continuation& c,
                     Service& service, const Instance& previous, bool incremental = false) {
    const auto* anchor = GetAnchor(c, previous.id);
    if (!anchor) return VN_STALE_HANDLE;
    FixedPlacement clip{previous.parent, anchor->edge, anchor->entry, previous.hardEnd};
    clip.row = previous.row;
    const auto keepFades = [&](const auto& gains) {
        for (const auto& gain : gains)
            if (!gain.transition && gain.owner.owner == previous.parent) clip.fades.push_back(gain);
    };
    if (!anchor->source) keepFades(anchor->inherited);
    else for (const auto& leaf : p.leaves)
        if (leaf.need.instance == previous.id) keepFades(leaf.gains);
    return RemountFixed(read, history, p, c, service, clip, previous.id, incremental);
}

VnResult ReconsiderFixed(const ReadContext& read, const SelectionHistory& history, TreePlan& p,
                         Continuation& c, const Motive& motive) {
    auto service = motive.service;
    service.now = std::max({service.now, motive.due,
        std::min(motive.immutableThroughExclusive, motive.fixedWritableFrom)});
    // Instances are parent-first. Check each pending descendant only once,
    // even on a track containing many clips with independent selectors.
    struct Candidate { InstanceId id; bool changed; };
    std::vector<Candidate> targets;
    std::unordered_map<InstanceId, std::size_t> branch;
    for (const auto& i : p.instances) {
        if (!i.parent || i.silent || i.actualStart != forever || i.window.last <= service.now) continue;
        const auto origin = branch.find(i.parent);
        std::size_t index;
        if (origin != branch.end()) index = origin->second;
        else {
            if (i.ref.kind != Kind::Container || i.entry < Limit(service.now)) continue;
            const auto parent = Find(p, i.parent);
            if (parent == p.instances.end() || !FixedParent(*parent)) continue;
            index = targets.size();
            targets.push_back({i.id, false});
        }
        branch.emplace(i.id, index);
        auto& target = targets[index];
        if (target.changed) continue;
        if (const auto rc = PendingChoiceChanged(read, p, c, i, target.changed); rc != VN_OK) return rc;
    }
    std::vector<FixedPlacement> silent;
    for (const auto& clip : c.emptyFixed) {
        if (clip.first < service.now) continue;
        bool changed = false;
        if (const auto rc = GridsChanged(read, clip.grids, changed); rc != VN_OK) return rc;
        if (changed) silent.push_back(clip);
    }
    for (const auto& target : targets) {
        if (!target.changed) continue;
        const auto i = Find(p, target.id);
        if (i == p.instances.end()) continue;
        if (const auto rc = ReplaceFixed(read, history, p, c, service, *i); rc != VN_OK) return rc;
    }
    for (const auto& clip : silent)
        if (const auto rc = RemountFixed(read, history, p, c, service, clip, 0); rc != VN_OK) return rc;
    return VN_OK;
}

VnResult ReconsiderRow(const ReadContext& read, const SelectionHistory& history, TreePlan& p,
                       Continuation& c, InstanceId owner, const Motive& motive, U64 now,
                       bool force, InstanceId moved, InstanceId rewind = 0) {
    const auto source = std::find_if(p.instances.rbegin(), p.instances.rend(), [&](const auto& i) {
        if (rewind) return i.id == rewind;
        // The initial row can own the cursor before its first render receipt.
        return i.parent == owner && !i.silent && (i.actualStart != forever ||
            (motive.fixedWritableFrom != forever && i.window.Contains(motive.service.now)));
    });
    if (source == p.instances.rend()) return VN_OK;
    const auto sourceId = source->id;
    if (moved && sourceId != moved) return VN_OK;
    // What begins before the first writable frame is as good as started.
    bool started = false;
    if (!force && !moved) for (auto& change : p.changes) {
        if (change.attempt.op.owner != owner || change.lock >= now || Started(change) || Cancelled(change)) continue;
        change.missed = std::max(change.missed, motive.due);
        started |= change.source == sourceId;
    }
    if (started) return VN_OK;
    if (source->exit < now) return VN_OK;
    const auto* anchor = GetAnchor(c, sourceId);
    if (!anchor || !anchor->after || (anchor->after->terminal && !moved)) return VN_OK;
    const auto& cursor = *anchor->after;
    bool changed = force || moved;
    std::vector<Change> future;
    for (const auto& change : p.changes) {
        if (change.attempt.op.owner != owner || Cancelled(change) || Started(change) ||
            change.source < sourceId) continue;
        if (change.committedWithdrawal != forever) changed = true;
        if (change.target && !changed) {
            const auto rc = TargetChanged(read, p, c, change.target, changed);
            if (rc != VN_OK) return rc;
        }
        future.push_back(change);
    }
    if (!changed) {
        const auto rc = GridsChanged(read, cursor.skipped, changed);
        if (rc != VN_OK) return rc;
    }
    if (!changed) return VN_OK;
    // A new natural seam supersedes a predicted sync. Keep the rule and
    // operation identity, then let Join evaluate the available lead again.
    if (moved && !future.empty() && future.front().source == sourceId) {
        future.front().seam = future.front().sync = source->exit;
        future.front().timingReason = Reason::None;
    }
    for (const auto& item : future) {
        if (item.source == sourceId) {
            if (const auto rc = Cancel(p, c, item, now); rc != VN_OK) return rc;
        } else {
            RemoveTarget(p, c, item);
            std::erase_if(c.held, [&](const auto& held) { return held.by == item.attempt; });
            p.events.push_back({EventKind::Withdraw, item.attempt, owner, 0, now});
        }
        std::erase_if(p.changes, [&](const auto& ch) { return ch.attempt == item.attempt; });
    }
    const auto end = std::find_if(p.instances.begin(), p.instances.end(), [&](const auto& i) {
        return i.silent && i.parent == owner && i.id > sourceId && i.actualStart == forever;
    });
    if (end != p.instances.end()) {
        Change silent;
        silent.target = end->id;
        RemoveTarget(p, c, silent);
    }
    auto service = motive.service;
    service.now = now;
    std::optional<SelectionHistory> trial;
    return RevisitQueue(read, ActiveHistory(p, history, trial), p, c, service, owner, sourceId, future, rewind != 0);
}

VnResult ReconsiderQueue(const ReadContext& read, const SelectionHistory& history, TreePlan& p,
                         Continuation& c, const Instance& owner, const Motive& motive, U64 now,
                         bool force = false, InstanceId row = 0, InstanceId rewind = 0) {
    InstanceId queue = owner.id;
    while (queue) {
        // BoundOwner carries a changed end through transparent selectors.
        // Revisit the next outer queue only when its playing row moved.
        InstanceId ancestor = 0, child = queue;
        for (;;) {
            const auto current = Find(p, child);
            if (current == p.instances.end() || !current->parent) break;
            const auto parent = Find(p, current->parent);
            if (parent == p.instances.end()) break;
            const auto* config = Config(parent->node);
            if (!config || Live(config) || parent->role == Role::Stem) break;
            if (parent->schedulesRows) {
                ancestor = parent->id;
                break;
            }
            child = parent->id;
        }
        const auto* before = GetAnchor(c, child);
        const auto current = Find(p, child);
        if (!before || current == p.instances.end()) return VN_STALE_HANDLE;
        const auto end = current->end;
        const auto exit = before->exactExit;
        const auto tail = before->naturalEnd;
        const auto rc = ReconsiderRow(read, history, p, c, queue, motive, now, force, row, rewind);
        if (rc != VN_OK || !ancestor) return rc;
        const auto* after = GetAnchor(c, child);
        const auto updated = Find(p, child);
        if (!after || updated == p.instances.end() ||
            (end == updated->end && exit == after->exactExit && tail == after->naturalEnd)) break;
        // The next row can already be playing its pickup.
        if (rewind && std::any_of(p.changes.begin(), p.changes.end(), [&](const auto& change) {
                return change.source == child && Started(change) && !Cancelled(change);
            })) break;
        row = child;
        if (rewind) rewind = child;
        queue = ancestor;
    }
    return VN_OK;
}

VnResult FollowPitch(const ReadContext& read, const SelectionHistory& history, TreePlan& p,
                     Continuation& c, const Motive& motive, const PitchBoundary& boundary) {
    const auto sound = Find(p, boundary.instance);
    if (sound == p.instances.end() || sound->actualStart == forever ||
        sound->ref.kind != Kind::Sound || sound->end != EndKind::Finite ||
        sound->exit == boundary.end) return VN_OK;
    // A confirmed pitch cut can leave a shorter writable interval than
    // the ordinary queue lead. Only this playing row gets that interval.
    const auto now = std::max(motive.service.now, std::min(motive.immutableThroughExclusive, boundary.writableFrom));
    if (boundary.end < now || boundary.end > INT64_MAX || Blocked(p, sound->id, now)) return VN_OK;

    auto row = sound;
    auto queue = p.instances.end();
    while (row->parent) {
        const auto parent = Find(p, row->parent);
        if (parent == p.instances.end()) break;
        const auto* config = Config(parent->node);
        if (!config || Live(config) || parent->role == Role::Stem) break;
        if (parent->schedulesRows) {
            queue = parent;
            break;
        }
        row = parent;
    }
    if (queue != p.instances.end() && std::any_of(p.changes.begin(), p.changes.end(),
        [&](const auto& ch) { return ch.source == row->id && Started(ch) && !Cancelled(ch); }))
        return VN_OK;
    const Instant end{Limit(boundary.end)};
    BoundOwner(p, c, sound->id, EndKind::Finite, end, end);
    for (auto& leaf : p.leaves) if (leaf.need.instance == boundary.instance)
        leaf.originalLast = leaf.need.required.last = sound->window.last;
    if (queue == p.instances.end()) return VN_OK;
    return ReconsiderQueue(read, history, p, c, *queue, motive, now, true, row->id);
}

// Only reclaim a beat or bar that the normal preparation lead would skip.
// Other changes retain their launch time, including already viable elastic fades.
bool HasWritableGridPoint(const ReadContext& read, const TreePlan& plan, const Continuation& c,
                          const Instance& owner, Endpoint target, const Motive& motive, U64 first) {
    const auto id = CurrentChild(plan, owner.id, first, false);
    const auto source = Find(plan, id);
    const auto from = source == plan.instances.end() ? none : ChildEnd(source->childOrdinal);
    RuleHandle rule;
    if (RuleFor(read, owner.resourceClosureToken, owner.node, from, target, rule, Retained(c, owner.id)) != VN_OK)
        return false;
    const auto exit = rule.rule->exitAt;
    if (exit != ExitAt::NextBeat && exit != ExitAt::NextBar) return false;
    Section section;
    std::vector<InstanceId> locks;
    if (ResolveSection(plan, c, owner, id, first, section, locks) != VN_OK || !section.clock) return false;
    Instant point;
    const auto after = std::max(motive.due, first ? first - 1 : 0);
    return NextGrid(*section.clock, section.ticks, section.entry, read.mixRate, Limit(after),
                    exit == ExitAt::NextBar, point) &&
           owner.window.Contains(Nonnegative(point.frame)) && Nonnegative(point.frame) <= section.through &&
           Nonnegative(point.frame) < motive.immutableThroughExclusive;
}

VnResult Respond(const ReadContext& read, const SelectionHistory& history, TreePlan& p,
                 Continuation& c, InstanceId id, const Motive& motive, const TreePlan& before) {
    auto found = Find(p, id);
    if (found == p.instances.end()) return VN_OK;
    const Instance owner = *found;
    const auto mode = Config(owner.node)->mode;
    const auto writable = owner.schedulesRows ? std::min(motive.immutableThroughExclusive, motive.fixedWritableFrom)
                                              : motive.immutableThroughExclusive;
    auto now = std::max({motive.due, motive.service.now, writable, motive.mediaReadyAt});
    const auto first = std::max({motive.fixedWritableFrom, motive.due, motive.service.now});
    const bool canProbe = mode == Mode::Match && first < writable && !motive.mediaReadyAt &&
        motive.waiting.empty() && owner.window.Contains(first) && !Blocked(p, id, first);
    const bool active = owner.window.Contains(now) && !Blocked(p, id, now);
    if (!active && !canProbe) return VN_OK;
    if (mode == Mode::Blend) return Blend(read, history, p, c, owner, motive, now);
    if (owner.schedulesRows) return ReconsiderQueue(read, history, p, c, owner, motive, now);
    Endpoint endpoint;
    U32 row;
    const auto rc = GridSelection(read, owner, endpoint, row);
    if (rc != VN_OK) return rc;
    auto prior = std::find_if(p.changes.rbegin(), p.changes.rend(), [&](const auto& change) {
        return change.attempt.op.owner == id && !Started(change) && !Cancelled(change);
    });
    // Choose one cut for both withdrawal and replacement. A short Clip
    // may still contain this grid point even if the normal lead is past it.
    const bool fresh = prior == p.changes.rend() ? endpoint != owner.selected :
        endpoint != prior->to && endpoint != prior->from;
    const bool reclaim = canProbe && fresh && HasWritableGridPoint(read, p, c, owner, endpoint, motive, first);
    if (reclaim) now = first;
    else if (!active) return VN_OK;
    if (prior != p.changes.rend()) {
        const auto pending = *prior;
        if (endpoint == pending.to) {
            bool changed = false;
            if (const auto* silent = SilentPreview(c, pending)) {
                const auto rc = GridsChanged(read, silent->grids, changed);
                if (rc != VN_OK) return rc;
            }
            const auto status = TargetChanged(read, p, c, pending.target, changed);
            if (status != VN_OK) return status;
            // A newer inner choice can have released this attempt's decoder
            // while its source is still following the original fade. Even
            // selecting the old content again now requires a fresh attempt.
            auto previous = pending;
            for (const auto& waiting : motive.waiting) {
                if (waiting.attempt.op == pending.attempt.op &&
                    waiting.attempt.attempt > previous.attempt.attempt)
                    previous.attempt.attempt = waiting.attempt.attempt;
            }
            // A pending Exit Point is tied to the selected pass. Before
            // the target starts, a rate change can move that same point.
            if (pending.actualExit == ExitAt::ExitPoint && pending.sync >= now &&
                pending.timingReason != Reason::Postponed && !motive.pitchBoundaries.empty()) {
                Section section;
                std::vector<InstanceId> locks;
                const auto rc = ResolveSection(p, c, owner, pending.source, now, section, locks);
                if (rc != VN_OK) return rc;
                for (const auto& boundary : motive.pitchBoundaries) {
                    if (boundary.instance != section.id) continue;
                    if (pending.timingReason == Reason::LateMedia && !FollowsSoundExit(before, pending, section.id))
                        continue;
                    const auto exit = boundary.cycleExit;
                    if (exit < now || exit == forever || exit == pending.sync) continue;
                    previous.sync = exit;
                    changed = true;
                }
            }
            if (!changed && !pending.targetReleased && pending.committedWithdrawal == forever &&
                previous.attempt == pending.attempt) return VN_OK;
            // The hand-over stays where it is. If it begins before the first
            // writable frame, the change inside of it follows right after.
            if (pending.lock < now && pending.target && !pending.targetReleased && !motive.mediaReadyAt &&
                pending.committedWithdrawal == forever && previous.attempt == pending.attempt && previous.sync == pending.sync) {
                bool moved = false;
                if (const auto rc = PathChanged(read, p, c, pending.target, moved); rc != VN_OK) return rc;
                if (!moved) {
                    prior->missed = std::max(prior->missed, motive.due);
                    return VN_OK;
                }
            }
            if (const auto rc = Cancel(p, c, pending, now); rc != VN_OK) return rc;
            return Prepare(read, history, p, c, owner, endpoint, row, motive, &previous, motive.mediaReadyAt);
        }
        if (const auto rc = Cancel(p, c, pending, now); rc != VN_OK) return rc;
        if (endpoint == pending.from) return VN_OK;
    } else if (endpoint == owner.selected) return VN_OK;
    if (reclaim) {
        auto live = motive;
        live.immutableThroughExclusive = motive.fixedWritableFrom;
        live.physical.immutable = motive.fixedWritableMixFrame;
        return Prepare(read, history, p, c, owner, endpoint, row, live, nullptr, 0, &before);
    }
    return Prepare(read, history, p, c, owner, endpoint, row, motive, nullptr, motive.mediaReadyAt, &before);
}

} // namespace

VnResult detail::ContinueTarget(const ReadContext& read, const SelectionHistory& history, TreePlan& p,
                                Continuation& c, Service& service, bool incremental) {
    const auto pending = std::move(c.pendingTarget);
    if (const auto* fixed = std::get_if<Continuation::FixedResume>(&pending->placement))
        return RemountFixed(read, history, p, c, service, fixed->clip, 0, incremental, pending.get());
    const auto& live = std::get<Continuation::LiveResume>(pending->placement);
    const auto owner = Find(p, live.previous.attempt.op.owner);
    if (owner == p.instances.end()) return VN_OK;
    return ReplaceLive(read, history, p, c, service, *owner, live.previous, live.row, incremental, pending.get());
}

std::optional<detail::DrawTarget> detail::TargetForDraw(const TreePlan& p, InstanceId instance) noexcept {
    for (auto child = Find(p, instance); child != p.instances.end() && child->actualStart == forever;
         child = Find(p, child->parent)) {
        const auto parent = Find(p, child->parent);
        if (parent == p.instances.end()) break;
        if (FixedParent(*parent)) return &*child;
        const auto* config = Config(parent->node);
        if (!parent->schedulesRows && !(Live(config) && config->mode == Mode::Match)) continue;
        if (child->silent && parent->schedulesRows) {
            // The list ends here. Choose again after its last row with a body.
            const auto last = std::find_if(p.instances.rbegin(), p.instances.rend(), [&](const auto& i) {
                return i.parent == parent->id && !i.silent;
            });
            if (last == p.instances.rend()) break;
            return QueueDraw{parent->id, last->id};
        }
        const auto seam = std::find_if(p.changes.begin(), p.changes.end(), [&](const auto& change) {
            return (child->silent ? change.attempt == child->attempt : change.target == child->id) &&
                   change.attempt.op.owner == parent->id && !Started(change) && !Cancelled(change);
        });
        if (seam == p.changes.end()) continue;
        if (!parent->schedulesRows) return LiveDraw{&*seam, child->row};
        if (seam->source) return QueueDraw{parent->id, seam->source};
    }
    return std::nullopt;
}

VnResult detail::RewindDraw(const ReadContext& read, const SelectionHistory& history, TreePlan& p,
                            Continuation& c, Service& service, DrawTarget draw, bool incremental) {
    if (const auto* silent = std::get_if<const FixedPlacement*>(&draw)) {
        const auto clip = **silent;
        return RemountFixed(read, history, p, c, service, clip, 0, incremental);
    }
    if (const auto* fixed = std::get_if<const Instance*>(&draw)) {
        if (!(*fixed)->silent) return ReplaceFixed(read, history, p, c, service, **fixed, incremental);
        const auto clip = std::find_if(c.emptyFixed.begin(), c.emptyFixed.end(), [&](const auto& item) {
            return item.silence == (*fixed)->id;
        });
        if (clip == c.emptyFixed.end()) return VN_STALE_HANDLE;
        const auto copy = *clip;
        return RemountFixed(read, history, p, c, service, copy, 0, incremental);
    }
    if (const auto* live = std::get_if<LiveDraw>(&draw)) {
        const auto owner = Find(p, live->change->attempt.op.owner);
        if (owner == p.instances.end()) return VN_STALE_HANDLE;
        return ReplaceLive(read, history, p, c, service, *owner, *live->change, live->row, incremental);
    }
    const auto queue = std::get<QueueDraw>(draw);
    const auto owner = Find(p, queue.owner);
    if (owner == p.instances.end()) return VN_STALE_HANDLE;
    Motive motive;
    motive.service = service;
    return ReconsiderQueue(read, history, p, c, *owner, motive, service.now, true, 0, queue.source);
}

VnResult detail::ResolveBlendExits(const ReadContext& read, const SelectionHistory& history, TreePlan& p,
                                   Continuation& c, Service service) {
    if (c.waitingBlends.empty()) return VN_OK;
    auto waiting = std::move(c.waitingBlends);
    c.waitingBlends.clear();
    for (const auto& wait : waiting) {
        const auto prior = std::find_if(p.changes.begin(), p.changes.end(), [&](const auto& change) {
            return change.attempt.op == wait.op && change.sync == forever && !Cancelled(change);
        });
        if (prior == p.changes.end()) continue;
        const auto pending = std::move(*prior);
        p.changes.erase(prior);
        const auto found = Find(p, wait.op.owner);
        if (found == p.instances.end() || found->window.last <= service.now) continue;
        const auto owner = *found;
        Motive motive;
        motive.service = service;
        motive.received = pending.received;
        motive.due = pending.due;
        motive.physical = pending.physical;
        motive.immutableThroughExclusive = pending.immutableThroughExclusive;
        const auto rc = Prepare(read, history, p, c, owner, pending.to, wait.row, motive, &pending);
        if (rc != VN_OK) return rc;
    }
    return VN_OK;
}

VnResult WithdrawUnstarted(const ReadContext& read, const TreePlan& plan, const Attempt& attempt, U64 at,
                           const SelectionHistory& history, TreePlan& out, Withdrawal scope) noexcept try {
    if (!plan.continuation || plan.paused || plan.moreWork || at > INT64_MAX) return VN_INVALID_ARG;
    const auto pending = std::find_if(plan.changes.begin(), plan.changes.end(), [&](const auto& change) {
        return change.attempt == attempt && !Started(change) && !Cancelled(change);
    });
    if (pending == plan.changes.end()) return VN_STALE_HANDLE;
    TreePlan next = plan;
    auto c = std::make_shared<Continuation>(*plan.continuation);
    if (scope == Withdrawal::UnheardTarget) {
        // Keep the parent's running source envelope, never the old target's
        // later clips, pending selections, descendant queues or events.
        RemoveTarget(next, *c, *pending);
        for (auto& change : next.changes) if (change.attempt == attempt) {
            change.target = 0;
            change.targetReleased = true;
            std::erase_if(change.locked, [&](auto id) { return Find(next, id) == next.instances.end(); });
        }
    } else if (const auto rc = Cancel(next, *c, *pending, at); rc != VN_OK) return rc;
    // Withdrawal is synchronous. Retain the window and storage limits, but
    // the preceding locate or advance slice has already spent its work budget.
    auto service = plan.origin.service;
    service.work = forever;
    service.now = std::max(service.now, at);
    service.through = std::max(service.through, service.now);
    const auto status = detail::FinishPlanning(read, history, next, service, std::move(c));
    if (status == VN_OK) out = std::move(next);
    return status;
} catch (...) { return VN_OUT_OF_MEMORY; }

U64 MissedWrite(const TreePlan& plan, const Event& event) noexcept {
    for (const auto& change : plan.changes) {
        if (change.attempt != event.attempt || event.leaf) continue;
        // A target without a body only reaches the sync.
        const bool started = change.target ? event.kind == EventKind::Start && event.instance == change.target
                                           : event.kind == EventKind::Sync;
        if (started) return change.missed;
    }
    return 0;
}

bool NeedsUnlockRefresh(const TreePlan& plan, const Event& event) noexcept {
    if (event.kind != EventKind::Sync || plan.paused || plan.moreWork) return false;
    for (const auto& change : plan.changes) {
        if (change.attempt != event.attempt || change.attempt.op.owner != event.instance ||
            change.sync != event.frame || change.actualSync == forever || !change.target ||
            Cancelled(change)) continue;
        for (const auto id : change.locked) {
            const auto i = detail::Find(plan, id);
            if (i != plan.instances.end() && i->window.Contains(change.actualSync) &&
                detail::Under(plan, id, change.target) && !Blocked(plan, id, change.actualSync)) return true;
        }
    }
    return false;
}

void detail::ApplyQueueExit(TreePlan& plan, Continuation& c, Change& change,
                            std::optional<GainWindow> fade, U64 now) {
    const auto old = Find(plan, change.source);
    if (old == plan.instances.end() || (!fade && change.sourceEnd >= old->window.last)) return;
    if (fade) {
        ContinueFade(plan, c, change, *fade, now);
        change.sourceEnd = std::min(change.sourceEnd, Nonnegative(fade->last));
    }
    Cut(plan, c, change, fade, {}, true);
}

static VnResult ProjectSource(const ReadContext& read, const TreePlan& plan, const Motive& motive,
                              const SelectionHistory& history, TreePlan& next, std::shared_ptr<Continuation>& c) {
    if (!detail::Valid(motive.service) || !plan.continuation || plan.paused || plan.moreWork ||
        motive.due > INT64_MAX || motive.immutableThroughExclusive > INT64_MAX || motive.mediaReadyAt > INT64_MAX)
        return VN_INVALID_ARG;
    next = plan;
    next.origin.service = motive.service;
    c = std::make_shared<Continuation>(*plan.continuation);
    for (const auto& boundary : motive.pitchBoundaries) {
        const auto rc = FollowPitch(read, history, next, *c, motive, boundary);
        if (rc != VN_OK) return rc;
    }
    auto budget = motive.service;
    return detail::Grow(read, history, next, *c, budget);
}

VnResult AdvanceSource(const ReadContext& read, const TreePlan& plan, const Motive& motive,
                       const SelectionHistory& history, TreePlan& out) noexcept try {
    TreePlan next;
    std::shared_ptr<Continuation> c;
    if (const auto rc = ProjectSource(read, plan, motive, history, next, c); rc != VN_OK) return rc;
    if (const auto rc = ResolveBlendExits(read, history, next, *c, motive.service); rc != VN_OK) return rc;
    const auto status = detail::FinishPlanning(read, history, next, motive.service, std::move(c));
    if (status == VN_OK) out = std::move(next);
    return status;
} catch (...) { return VN_OUT_OF_MEMORY; }

VnResult Reconcile(const ReadContext& read, const TreePlan& plan, const Motive& motive,
                   const SelectionHistory& history, TreePlan& out) noexcept try {
    TreePlan next;
    std::shared_ptr<Continuation> c;
    if (const auto rc = ProjectSource(read, plan, motive, history, next, c); rc != VN_OK) return rc;
    std::vector<InstanceId> listeners;
    for (const auto& i : next.instances) {
        const auto* config = detail::Config(i.node);
        if (config && (i.schedulesRows ||
            ((config->mode == Mode::Match || config->mode == Mode::Blend) && config->response == Response::Live)))
            listeners.push_back(i.id);
    }
    for (const auto id : listeners) {
        if (!motive.listeners.empty() &&
            std::find(motive.listeners.begin(), motive.listeners.end(), id) == motive.listeners.end()) continue;
        if (std::find(motive.refused.begin(), motive.refused.end(), id) != motive.refused.end()) continue;
        const auto rc = Respond(read, history, next, *c, id, motive, plan);
        if (rc != VN_OK) return rc;
    }
    if (motive.listeners.empty()) {
        if (const auto rc = ReconsiderFixed(read, history, next, *c, motive); rc != VN_OK) return rc;
    }
    if (const auto rc = ResolveBlendExits(read, history, next, *c, motive.service); rc != VN_OK) return rc;
    const auto status = detail::FinishPlanning(read, history, next, motive.service, std::move(c));
    if (status == VN_OK) out = std::move(next);
    return status;
} catch (...) { return VN_OUT_OF_MEMORY; }

} // namespace harken::music

namespace harken::music {
namespace {

void Bump(TreePlan& plan, const Attempt& attempt) {
    for (auto& i : plan.instances) if (i.attempt == attempt) ++i.attempt.attempt;
    for (auto& e : plan.events) if (e.attempt == attempt) ++e.attempt.attempt;
    for (auto& t : plan.selections) if (t.attempt == attempt) ++t.attempt.attempt;
    for (auto& c : plan.changes) if (c.attempt == attempt) ++c.attempt.attempt;
    for (auto& l : plan.leaves) if (l.need.attempt == attempt) ++l.need.attempt.attempt;
}

VnResult MediaBoundary(const TreePlan& plan, const Attempt& attempt, U64 leafId, MediaDeadline& deadline,
                       const Change*& movable) noexcept {
    if (!plan.continuation || plan.instances.empty() || plan.paused || plan.moreWork) return VN_INVALID_ARG;
    deadline = {};
    movable = nullptr;
    const Need* chosen = nullptr;
    for (const auto& leaf : plan.leaves) {
        const auto& need = leaf.need;
        if (need.attempt != attempt || (leafId && leafId != need.leaf.id) ||
            need.required.first >= deadline.firstRequired) continue;
        const auto i = Find(plan, need.instance);
        if (i == plan.instances.end() || i->actualStart != forever) continue;
        chosen = &need;
        deadline.firstRequired = need.required.first;
    }
    if (!chosen) return VN_STALE_HANDLE;
    deadline.decisionBy = deadline.firstRequired;
    const auto& root = plan.instances.front();
    if (root.actualStart == forever && root.window.first == deadline.firstRequired &&
        plan.origin.mode == StartMode::Direct && plan.origin.hardEnd == forever) {
        deadline.canDefer = true;
        return VN_OK;
    }
    const auto& c = *plan.continuation;
    for (auto it = plan.changes.rbegin(); it != plan.changes.rend(); ++it) {
        if (!it->target || Started(*it) || Cancelled(*it) || it->sync < deadline.firstRequired ||
            !Under(plan, chosen->instance, it->target)) continue;
        if (chosen->rejoinOwner && deadline.firstRequired < it->sync) {
            // The return is a continuation of the withheld pickup. It
            // can skip the elapsed part, never move the original seam.
            deadline.reapplyWrite = true;
            deadline.owner = chosen->rejoinOwner;
            deadline.sourceLimit = deadline.decisionBy;
            deadline.rejoinThrough = std::min(it->sync, chosen->required.last);
            return VN_OK;
        }
        // A fade that has already begun does not wait for another target.
        const auto fade = it->firstExecution < plan.origin.service.now ? it->lock : it->firstExecution;
        deadline.decisionBy = std::min({deadline.decisionBy, it->lock, fade, it->source ? it->sourceEnd : forever});
        const auto owner = Find(plan, it->attempt.op.owner);
        if (movable || owner == plan.instances.end() || !Live(Config(owner->node))) continue;
        movable = &*it;
        deadline.liveTarget = true;
        deadline.owner = owner->id;
        deadline.sourceLimit = it->hardEnd;
        if (it->source) {
            const auto* source = GetAnchor(c, it->source);
            if (!source) return VN_STALE_HANDLE;
            deadline.sourceLimit = std::min({deadline.sourceLimit, source->naturalEnd,
                                             CutEnd(c, it->source, &it->attempt)});
        }
    }
    if (!movable) {
        deadline.sourceLimit = deadline.decisionBy;
        // A dynamically entered region owns a separate attempt. Initial
        // members inherit their parent's attempt. Later Clips and Queue
        // seams inside an already running row keep their fixed deadlines.
        auto member = Find(plan, chosen->instance);
        while (member != plan.instances.end() && member->actualStart == forever &&
               member->window.first == deadline.firstRequired && member->parent) {
            const auto owner = Find(plan, member->parent);
            if (owner == plan.instances.end()) return VN_STALE_HANDLE;
            const auto* config = Config(owner->node);
            if (member->attempt.op.owner == owner->id && member->attempt != owner->attempt &&
                owner->role == Role::Paragraph && Live(config) && config->mode == Mode::Blend) {
                deadline.liveTarget = true;
                deadline.reapplyWrite = true;
                deadline.owner = owner->id;
                deadline.sourceLimit = std::min(owner->window.last, owner->hardEnd);
                break;
            }
            member = owner;
        }
    }
    deadline.canDefer = movable && deadline.sourceLimit > deadline.firstRequired;
    return VN_OK;
}

} // namespace

// A pitch projection can renumber an unheard leaf. Only its original
// operation and clip occurrence may supply a read for the new window.
const Need* HeldSourceNeed(const TreePlan& plan, const Need& prior, InstanceId owner) noexcept {
    if (!plan.continuation) return nullptr;
    const Need* match = nullptr;
    bool ambiguous = false;
    for (const auto& held : plan.continuation->held) {
        if (owner && held.by.op.owner != owner) continue;
        for (const auto& leaf : held.leaves) {
            const auto& need = leaf.need;
            if (need.attempt.op != prior.attempt.op || need.leaf.sound != prior.leaf.sound ||
                need.leaf.clipId != prior.leaf.clipId || need.leaf.occurrenceOrdinal != prior.leaf.occurrenceOrdinal)
                continue;
            if (std::none_of(plan.changes.begin(), plan.changes.end(), [&](const auto& change) {
                return change.attempt == held.by && change.stage == ChangeStage::Prepared;
            })) continue;
            if (need.attempt == prior.attempt && need.instance == prior.instance && need.leaf == prior.leaf)
                return &need;
            ambiguous |= match != nullptr;
            match = &need;
        }
    }
    return ambiguous ? nullptr : match;
}

VnResult CheckMediaDeadline(const TreePlan& plan, const Attempt& attempt, MediaDeadline& deadline,
                            U64 leafId) noexcept {
    const Change* ignored = nullptr;
    return MediaBoundary(plan, attempt, leafId, deadline, ignored);
}

VnResult DeferUntil(const ReadContext& read, const TreePlan& plan, const Attempt& attempt, U64 readyAt,
                    Service service, const SelectionHistory& history, TreePlan& out) noexcept try {
    if (!Valid(service) || readyAt > INT64_MAX || !plan.continuation || plan.instances.empty() ||
        plan.paused || plan.moreWork) return VN_INVALID_ARG;
    MediaDeadline deadline;
    const Change* transition = nullptr;
    if (const auto rc = MediaBoundary(plan, attempt, 0, deadline, transition); rc != VN_OK) return rc;
    if (readyAt <= deadline.firstRequired) return VN_STALE_HANDLE;
    // A missed fixed seam is a preparation failure. It is not a seek and
    // must never be made to look successful by discarding source frames.
    if (!deadline.canDefer || readyAt > deadline.sourceLimit) return VN_CAPABILITY_UNAVAILABLE;
    const auto& root = plan.instances.front();
    TreePlan next;
    if (!transition) {
        TreePlan frozen;
        if (const auto rc = Pause(plan, root.window.first, frozen); rc != VN_OK) return rc;
        if (const auto rc = Resume(frozen, readyAt, next); rc != VN_OK) return rc;
        std::vector<Attempt> changed;
        for (const auto& i : next.instances) {
            if (std::find(changed.begin(), changed.end(), i.attempt) == changed.end()) changed.push_back(i.attempt);
        }
        for (const auto& pending : changed) Bump(next, pending);
        for (auto& change : next.changes) change.timingReason = Reason::LateMedia;
    } else next = plan;
    next.origin.service = service;
    auto c = std::make_shared<Continuation>(*next.continuation);
    if (transition) {
        const auto owner = Find(plan, transition->attempt.op.owner);
        const auto target = Find(plan, transition->target);
        if (target == plan.instances.end()) return VN_STALE_HANDLE;
        Motive motive;
        motive.service = service;
        motive.received = transition->received;
        motive.due = transition->due;
        motive.immutableThroughExclusive = transition->immutableThroughExclusive;
        if (const auto rc = Cancel(next, *c, *transition, service.now); rc != VN_OK) return rc;
        const auto status = Prepare(read, history, next, *c, *owner, transition->to, target->row,
                                    motive, transition, readyAt);
        if (status != VN_OK) return status;
        if (next.changes.empty()) return VN_CAPABILITY_UNAVAILABLE;
        const auto& moved = next.changes.back();
        if (moved.attempt.op != transition->attempt.op || Cancelled(moved) || moved.lock > deadline.sourceLimit ||
            (moved.source && moved.sourceEnd < moved.lock)) return VN_CAPABILITY_UNAVAILABLE;
    }
    const auto result = FinishPlanning(read, history, next, service, std::move(c));
    if (result == VN_OK) out = std::move(next);
    return result;
} catch (...) { return VN_OUT_OF_MEMORY; }

} // namespace harken::music

namespace harken::music {

VnResult detail::ContinueRevision(const ReadContext& read, const SelectionHistory& history, const TreePlan& base,
                                  TreePlan& next, Continuation& c, Service& service) {
    if (c.pendingTarget) {
        const auto rc = ContinueTarget(read, history, next, c, service, true);
        if (rc != VN_OK || next.moreWork) return rc;
    }
    using Job = Continuation::Replacement;
    auto& draft = *c.draft;
    while (draft.nextReplacement < draft.replacements->size()) {
        if (!service.work) {
            next.moreWork = true;
            return VN_OK;
        }
        const auto job = (*draft.replacements)[draft.nextReplacement++];
        // An earlier parent replacement can retire a child queued below it.
        VnResult rc;
        if (job.kind == Job::Live) {
            const auto& old = base.changes[job.index];
            const auto owner = Find(next, old.attempt.op.owner);
            if (owner == next.instances.end()) continue;
            const auto current = std::find_if(next.changes.begin(), next.changes.end(), [&](const auto& change) {
                return change.attempt == old.attempt && change.stage == ChangeStage::Prepared && !Started(change);
            });
            if (current == next.changes.end()) continue;
            rc = ReplaceLive(read, history, next, c, service, *owner, *current, job.row, true);
        } else if (job.kind == Job::Fixed) {
            const auto i = Find(next, base.instances[job.index].id);
            if (i == next.instances.end() || i->actualStart != forever) continue;
            rc = ReplaceFixed(read, history, next, c, service, *i, true);
        } else {
            const auto& old = base.continuation->emptyFixed[job.index];
            const auto current = std::find_if(c.emptyFixed.begin(), c.emptyFixed.end(), [&](const auto& clip) {
                return clip.parent == old.parent && clip.order == old.order && clip.first >= service.now &&
                       clip.edge.childOrdinal == old.edge.childOrdinal && clip.edge.clipId == old.edge.clipId;
            });
            if (current == c.emptyFixed.end()) continue;
            const auto clip = *current;
            rc = RemountFixed(read, history, next, c, service, clip, 0, true);
        }
        if (rc != VN_OK || next.moreWork) return rc;
    }
    draft.replacements.reset();
    return VN_OK;
}

static VnResult RebuildPending(const ReadContext& read, const TreePlan& plan, Service service,
                               const SelectionHistory& history, TreePlan& out, bool choices) try {
    if ((!choices && !HasLatest(read)) || !plan.continuation || !Valid(service) || plan.instances.empty())
        return VN_INVALID_ARG;
    if (plan.moreWork || plan.paused) return VN_BACKPRESSURE;
    // A replaced subtree is evaluated from its new root. Its old descendants
    // can disappear entirely and need no matching definition in the new pack.
    // Choice changes share the resumable onset-ordered pass with silent
    // previews. The revision walk below only replaces changed definitions.
    const bool stale = choices && std::any_of(plan.selections.begin(), plan.selections.end(), [&](const auto& t) {
        return t.start < service.through && StaleChoice(plan, history, t);
    });
    std::unordered_set<InstanceId> changed;
    Instance root;
    std::unordered_set<InstanceId> replaced, retained, skippedRows;
    for (const auto& i : plan.instances) {
        if (replaced.contains(i.parent)) {
            replaced.insert(i.id);
            continue;
        }
        if (i.parent && i.silent) continue;
        // An owner missing from the new pack keeps its complete reader. Its
        // descendant IDs can still exist in unrelated branches of that pack.
        if (i.parent && read.forClosure && (retained.contains(i.parent) || Retained(*plan.continuation, i.id))) {
            retained.insert(i.id);
            continue;
        }
        if (i.parent && i.actualStart != forever) {
            if (i.ref.kind != Kind::Sound && read.forClosure && HasLatest(read) &&
                i.resourceClosureToken != read.resourceClosureToken) {
                auto ref = i.ref;
                ReadContext source;
                const auto rc = SelectTargetReader(read, i.resourceClosureToken, ref, source, false);
                if (rc != VN_OK) return rc;
                if (source.resourceClosureToken != read.resourceClosureToken) retained.insert(i.id);
            }
            if (!choices) {
                const auto* anchor = GetAnchor(*plan.continuation, i.id);
                if (anchor && anchor->after && RevisionChanged(read, anchor->after->skipped))
                    skippedRows.insert(i.parent);
            }
            continue;
        }
        Instance current;
        bool different;
        if (const auto rc = Latest(read, i, current, different); rc != VN_OK) return rc;
        if (!i.parent) root = current;
        else if (read.forClosure && HasLatest(read) && current.resourceClosureToken != read.resourceClosureToken)
            retained.insert(i.id);
        // A retained preview can sit below a target whose own definition
        // did not change. It has no mounted child for Latest() to compare.
        if (!choices && !different && i.actualStart == forever && !retained.contains(i.id)) {
            const auto* anchor = GetAnchor(*plan.continuation, i.id);
            different = anchor && (RevisionChanged(read, anchor->grids) ||
                (anchor->after && RevisionChanged(read, anchor->after->skipped)));
        }
        if (different && i.actualStart == forever) {
            changed.insert(i.id);
            replaced.insert(i.id);
        }
    }
    if ((stale || !changed.empty()) && root.actualStart == forever &&
        std::none_of(plan.instances.begin(), plan.instances.end(), [](const auto& i) {
            return i.actualStart != forever;
        })) {
        auto origin = plan.origin;
        origin.root = root.ref;
        // Rebuild at the scheduled onset using this call's work and capacity.
        origin.service = service;
        origin.service.now = plan.origin.service.now;
        return LocateRoot(read, origin, history, &plan, out);
    }
    TreePlan next = plan;
    next.origin.root = root.ref;
    next.origin.service = service;
    auto c = std::make_shared<Continuation>(*plan.continuation);
    if (service.work != forever)
        c->draft.emplace(read, plan.origin.identity).retry = choices ? RefreshSelections : ReconcileRevision;
    if (!retained.empty()) {
        for (auto& anchor : c->anchors) anchor.retained |= retained.contains(anchor.id);
    }
    Motive motive;
    motive.service = service;
    motive.due = motive.received = service.now;
    std::unordered_set<InstanceId> refreshed;
    const bool sliced = !choices && service.work != forever;
    using Job = Continuation::Replacement;
    std::vector<Job> jobs;
    // Outer owners are visited in tree order. When an outer branch is
    // rebuilt its old child IDs disappear, including any pending inner ops.
    for (const auto& instance : plan.instances) {
        const auto* config = Config(instance.node);
        if (!config || (!instance.schedulesRows && !(config->mode == Mode::Match && Live(config))) ||
            Find(next, instance.id) == next.instances.end()) continue;
        // A silent choice has no live instance for Latest() to visit.
        // Only replay a preview still owned by this unstarted operation.
        if (instance.schedulesRows && skippedRows.contains(instance.id) &&
            !retained.contains(instance.id)) {
            const auto rc = ReconsiderQueue(read, history, next, *c, instance, motive, service.now, true);
            if (rc != VN_OK) return rc;
            continue;
        }
        for (std::size_t j = 0; j < plan.changes.size(); ++j) {
            const auto& previous = plan.changes[j];
            if (previous.attempt.op.owner != instance.id || Started(previous) || Cancelled(previous)) continue;
            U32 row;
            if (!previous.target) {
                const auto* silent = SilentPreview(*c, previous);
                if (choices || !silent || retained.contains(instance.id) ||
                    !RevisionChanged(read, silent->grids)) continue;
                row = silent->row;
            } else {
                const auto target = Find(next, previous.target);
                if (target == next.instances.end() ||
                    std::none_of(changed.begin(), changed.end(), [&](InstanceId id) {
                        return Under(plan, id, previous.target);
                    })) continue;
                row = target->row;
            }
            const auto& owner = instance;
            if (instance.schedulesRows) {
                if (refreshed.insert(instance.id).second) {
                    const auto rc = ReconsiderQueue(read, history, next, *c, owner, motive, service.now, true);
                    if (rc != VN_OK) return rc;
                }
            } else if (sliced) {
                jobs.push_back({Job::Live, j, row});
            } else {
                const auto rc = ReplaceLive(read, history, next, *c, service, owner, previous, row);
                if (rc != VN_OK) return rc;
            }
        }
    }
    // Future clips and regions inside a running parent have a fixed anchor.
    // Rebuild only that occurrence, keeping its crop and inherited curves.
    for (std::size_t j = 0; j < plan.instances.size(); ++j) {
        const auto& i = plan.instances[j];
        if (!i.parent || i.silent || i.actualStart != forever || Find(next, i.id) == next.instances.end()) continue;
        const auto parent = Find(plan, i.parent);
        if (parent == plan.instances.end() || !FixedParent(*parent)) continue;
        if (std::none_of(changed.begin(), changed.end(), [&](InstanceId id) { return Under(plan, id, i.id); }))
            continue;
        if (sliced) jobs.push_back({Job::Fixed, j});
        else if (const auto rc = ReplaceFixed(read, history, next, *c, service, i); rc != VN_OK) return rc;
    }
    if (sliced) {
        const auto& empty = plan.continuation->emptyFixed;
        for (std::size_t i = 0; i < empty.size(); ++i)
            if (empty[i].first >= service.now && !Retained(*c, empty[i].parent) &&
                RevisionChanged(read, empty[i].grids)) jobs.push_back({Job::Silent, i});
        if (!jobs.empty()) {
            c->draft->replacements = std::make_shared<const std::vector<Job>>(std::move(jobs));
            const auto rc = ContinueRevision(read, history, plan, next, *c, service);
            if (rc != VN_OK) return rc;
        }
    }
    c->checkDraws |= stale || c->HasPreviews();
    if (!next.moreWork && (!choices || PendingSelectionChanged(plan, history)) && !c->queues.empty()) {
        if (const auto rc = Grow(read, history, next, *c, service, true); rc != VN_OK) return rc;
    }
    if (!choices && !sliced) {
        std::vector<FixedPlacement> pending;
        for (const auto& clip : c->emptyFixed)
            if (clip.first >= service.now && !Retained(*c, clip.parent) &&
                RevisionChanged(read, clip.grids)) pending.push_back(clip);
        for (const auto& clip : pending)
            if (const auto rc = RemountFixed(read, history, next, *c, service, clip, 0); rc != VN_OK) return rc;
    }
    if (!choices && !next.moreWork) {
        if (const auto rc = ResolveBlendExits(read, history, next, *c, service); rc != VN_OK) return rc;
    }
    if (const auto rc = FinishPlanning(read, history, next, service, c, choices || sliced); rc != VN_OK) return rc;
    if (next.moreWork && c->draft) c->draft->published = std::make_shared<TreePlan>(plan);
    out = std::move(next);
    return VN_OK;
} catch (...) { return VN_OUT_OF_MEMORY; }

VnResult ReconcileRevision(const ReadContext& read, const TreePlan& plan, Service service,
                           const SelectionHistory& history, TreePlan& out) noexcept {
    return RebuildPending(read, plan, service, history, out, false);
}

VnResult RefreshSelections(const ReadContext& read, const TreePlan& plan, Service service,
                           const SelectionHistory& history, TreePlan& out) noexcept {
    return RebuildPending(read, plan, service, history, out, true);
}

} // namespace harken::music
