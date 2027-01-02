#ifndef HARKEN_MUSIC_PLAN_INTERNAL_H
#define HARKEN_MUSIC_PLAN_INTERNAL_H

#include "MusicSelection.h"
#include "harken/core/MusicTime.h"

#include <algorithm>
#include <array>
#include <optional>
#include <unordered_set>
#include <variant>

namespace harken::music {
namespace detail {

using Kind = PlayableKindV1;
inline constexpr Endpoint none{EndpointKind::None};
inline Endpoint ChildEnd(U32 ordinal) noexcept { return {EndpointKind::Child, ordinal}; }
inline U64 Nonnegative(I64 x) noexcept { return x <= 0 ? 0 : static_cast<U64>(x); }
inline I64 Limit(U64 x) noexcept { return x > INT64_MAX ? INT64_MAX : static_cast<I64>(x); }
inline bool Valid(Service service) noexcept {
    return service.now <= service.through && service.through <= INT64_MAX && service.capacityResult != VN_OK;
}
inline const Container* Config(const ResolvedNode& node) noexcept {
    return node && node.handle->self.kind == Kind::Container &&
        node.handle->detail < node.program->containers.size() ? &node.program->containers[node.handle->detail] : nullptr;
}
inline bool Live(const Container* c) noexcept {
    return c && c->response == Response::Live && (c->mode == Mode::Match ||
        (c->mode == Mode::Blend && c->blendPlay == BlendPlay::ByRegion));
}
// Track clips and live regions both have a fixed onset and an inherited
// window. Remount the occurrence without reevaluating the parent's grid.
inline bool FixedParent(const Instance& parent) noexcept {
    const auto* config = Config(parent.node);
    return parent.ref.kind == Kind::Track ||
        (parent.role == Role::Paragraph && Live(config) && config->mode == Mode::Blend);
}

inline auto Find(auto& plan, InstanceId id) noexcept {
    const auto it = std::lower_bound(plan.instances.begin(), plan.instances.end(), id,
        [](const auto& item, InstanceId value) { return item.id < value; });
    return it != plan.instances.end() && it->id == id ? it : plan.instances.end();
}
inline bool Under(const TreePlan& p, InstanceId child, InstanceId parent) noexcept {
    while (child) {
        if (child == parent) return true;
        const auto item = Find(p, child);
        if (item == p.instances.end()) break;
        child = item->parent;
    }
    return false;
}
InstanceId CurrentChild(const TreePlan&, InstanceId owner, U64 now, bool nested) noexcept;
inline Attempt NewAttempt(TreePlan& p, const ReadContext& read, InstanceId owner) noexcept {
    return {{p.origin.identity.root, owner, p.nextSequence++}, p.origin.identity.transport, 1,
            read.contentRevision, read.ruleRevision};
}

// A discarded preview has no instance or selection ticket. Keep only
// enough to detect a changed grid, never pointers into a discarded tree.
struct GridPreview {
    PlayableRefV1 ref{};
    U64 token = 0;
    bool retained = false;
    Endpoint selected = none;
    std::vector<ContinuousGridWeight> blend;
    bool revisionOnly = false;
    std::shared_ptr<const SelectionState> choice;
};
struct FixedPlacement {
    InstanceId parent = 0;
    MusicPathStep edge{};
    Instant entry{};
    U64 hardEnd = forever;
    std::vector<GainWindow> fades;
    std::vector<GridPreview> grids;
    U32 row = absent;
    U64 first = 0;
    InstanceId order = 0;
    // The silent instance that settles its draws, if it made any.
    InstanceId silence = 0;
};
// What a selector has drawn by the time an occurrence starts. Draws that
// reached no body are settled together with the next one that does.
struct Draw {
    SelectionState proposed{};
    U64 expectedVersion = 0, expectedTrail = 0, projectedAt = forever;
    U32 row = absent;
    SelectionReplay replay;
};
struct Cursor {
    U64 loop = 0, repeat = 0;
    U32 index = 0, row = absent;
    bool occupied = false, terminal = false, recorded = false, hasInfiniteRepeat = false;
    Count loops{};
    SelectionState lottery{};
    // A seek counts through rows on a private permutation. Only an
    // occurrence actually mounted into the new tree may advance lottery.
    std::optional<SelectionState> scan;
    std::vector<U32> excluded;
    std::vector<GridPreview> skipped;
};
// A private plan and a pending handoff are valid only for the inputs
// they read. Playback can continue while either is waiting for work.
struct PlanInputs {
    struct ChoiceVersion {
        SelectionKey key;
        U64 revision, committed;
        std::size_t pending;
        bool operator==(const ChoiceVersion&) const = default;
    };
    U64 token = 0, contentRevision = 0, ruleRevision = 0, mixOffset = 0;
    std::vector<ChoiceVersion> choices;
    std::vector<std::pair<InstanceId, U64>> planned;
    std::vector<ChoiceInput> variables;
    static void Merge(std::vector<ChoiceInput>& into, RowsView<ChoiceInput> values) {
        for (const auto& v : values)
            if (std::none_of(into.begin(), into.end(),
                    [&](const auto& old) { return old.variable == v.variable; })) into.push_back(v);
    }
};
// Timed choices constrain the handoff itself, not the start of the fade.
// Most transitions have a single unconditional lead and need no intervals.
struct ExitLead {
    struct Window { U64 first, last, frames; };
    U64 fixed = 0;
    U64 candidateLead = 0;
    std::vector<Window> timed;
    std::shared_ptr<const PlanInputs> inputs;

    U64 At(U64 earliest) const noexcept {
        auto lead = fixed;
        for (const auto& w : timed) {
            if (earliest >= w.last) continue;
            const auto wait = w.first - std::min(w.first, earliest);
            if (w.frames > wait) lead = std::max(lead, w.frames - wait);
        }
        return lead;
    }
};
struct Layout;
struct ResumePoint {
    InstanceId owner = 0, previous = 0;
    Instant next{};
    Cursor cursor;
    std::shared_ptr<const Layout> partial{};
    ExitLead exitLead;
    std::vector<Change> reserved;
    // Re-evaluate the natural end even if the new row is unbounded.
    // An existing outer cut is reapplied only after the new rows mount.
    struct Reselection { bool keepLock; };
    std::optional<Reselection> reselect;
};
struct Anchor {
    InstanceId id = 0;
    Instant entry{};
    MusicPathStep edge{};
    // Without the cuts of any change.
    U64 naturalEnd = forever;
    std::optional<SoundFacts> source;
    std::vector<GainWindow> inherited;
    std::vector<U32> regions;
    std::vector<GridPreview> grids;
    std::optional<Cursor> after;
    Instant exactExit{}, exactTail{};
    bool retained = false, exitByParent = false;
    U64 nextClip = forever;
};
struct Transition {
    RuleHandle rule{};
    U64 targetClosureToken = 0;
    Attempt replacement{};
    // The seam is where the source ends, the sync can be later.
    I64 motive = 0, seam = 0, sync = 0, lock = 0, end = INT64_MAX;
    std::optional<GainWindow> in, out;
    Reason timing = Reason::None;
};
struct Draft {
    PlayableRefV1 ref{};
    ResolvedNode node{};
    MusicPathStep edge{};
    U64 resourceClosureToken = 0;
    std::size_t parent = SIZE_MAX, prior = SIZE_MAX;
    Instant entry{}, start{}, exit{}, tail{};
    Instant nextClip{INT64_MAX};
    I64 pickupThrough = INT64_MIN;
    ExitLead exitLead;
    I64 floor = INT64_MIN, limit = INT64_MAX;
    EndKind end = EndKind::Empty;
    Endpoint selected = none;
    Role role = Role::Paragraph;
    const Segment* segment = nullptr;
    const SegmentContext* isolated = nullptr;
    std::optional<SoundFacts> sound;
    U64 projectedAt = forever;
    std::optional<Draw> proposal;
    // Draws without a body, before this occurrence and after the last one.
    std::vector<Draw> silent, silentAfter;
    std::optional<Transition> join, leave;
    std::optional<Cursor> pending;
    std::optional<Cursor> after;
    std::vector<GainWindow> gains;
    std::vector<GridPreview> grids;
    U64 iteration = 0, repeat = 0;
    U32 row = absent;
    bool omitted = false, fixed = false, enterRule = false, deferred = false;
    bool schedulesRows = false;
    bool retained = false, exitByParent = false, deferredExit = false;
};
struct Work {
    std::size_t index = 0, child = SIZE_MAX, previous = SIZE_MAX;
    U32 position = 0;
    std::size_t pickupFrom = SIZE_MAX;
    bool initialized = false;
    std::optional<Cursor> queue;
    std::optional<SelectionState> single;
    std::vector<Draw> silent;
    std::vector<ContinuousGridWeight> members;
    std::vector<U32> order;
    bool leadReady = false;
    Instant next{};
    std::optional<Instant> passStart;
    U64 priorLeaves = 0;
    struct Entrance {
        Instant entry{};
        Transition join{};
    };
    std::shared_ptr<const Entrance> entrance;
};
// A track scans one immutable program and one set of pending choices at
// a time. A later prefix can introduce more choices and starts a new scan.
struct PickupScan {
    struct Reach {
        const Node* parent = nullptr;
        U64 lead = 0;
        U32 next = absent;
    };
    std::size_t source = 0, choice = 0;
    U32 clip = 0;
    Instant start{};
    U64 longest = 0;
    const Node* current = nullptr;
    const Child* branch = nullptr;

    // A resumed layout owns its cursor but shares untouched pages with
    // the previous plan. Do not copy a growing graph on every work slice.
    static constexpr std::size_t width = 32;
    using Page = std::array<Reach, width>;
    using Block = std::array<std::shared_ptr<Page>, width>;
    std::vector<std::shared_ptr<Block>> blocks;
    Reach& At(std::size_t index);
};
struct Candidate {
    PlayableRefV1 ref{};
    MusicPathStep edge{};
    bool retained = false;
};
// Whether a later draw of the list on top of the stack can reach a body.
struct BodySearch {
    enum Scope { SameRow, NextPass } scope = SameRow;
    SelectionTicket at{};
    std::vector<Candidate> open;
    std::unordered_set<const Node*> visited;
    bool found = false;
    bool Done() const noexcept { return found || open.empty(); }
};
struct Layout {
    PlanInputs inputs;
    std::optional<PickupScan> scan;
    std::optional<BodySearch> search;
    bool checkingExit = false;
    // A private first-body pass uses the same cursor and work budget.
    std::shared_ptr<Layout> probe;
    std::size_t probeParent = 0;
    bool probing = false;
    std::optional<U64> nextProjection;
    std::vector<Draft> nodes;
    std::vector<Work> stack;
    std::vector<MusicPathStep> path;
    std::vector<SelectionTicket> projections;
    std::size_t prefix = 0;
    I64 first = 0, through = 0;
    // The running instance that this layout continues, if any. Otherwise the
    // front node starts in the given place.
    InstanceId owner = 0;
    U32 depth = 1;
    Place outside{};
    I64 clipFrom = INT64_MIN;
    I64 suspendAt = INT64_MAX;
    U64 now = 0;
    // An already measured pickup can precede the authored entry.
    struct Handoff { I64 entry; U64 onset; };
    std::optional<Handoff> handoff;
    // Delay until an unmounted draw can cross a scheduled history change.
    U64 validFor = forever;
    bool seeking = false, workExhausted = false;
    bool rolling = false, boundsOnly = false;
    U64 leaves = 0;
    // A pending Queue seam may move an apparently past clip across Seek.
    // Keep this private pass on the same resumable, non-recursive stack.
    struct Pickup {
        std::size_t owner;
        I64 first, through;
        std::vector<SelectionTicket> projections;
    };
    std::optional<Pickup> pickup;
    std::vector<Change> reserved;
    std::size_t upcoming = 0;
};
VnResult LocateRoot(const ReadContext&, const Locate&, const SelectionHistory&,
                    const TreePlan* previous, TreePlan&);
struct MountOptions {
    InstanceId parent = 0, segment = 0;
    Instant anchor{};
    MixWindow window{};
    Attempt attempt{};
    std::vector<GainWindow> gains;
    InstanceId previous = 0;
    InstanceId replaceOwner = 0;
    U64 now = 0;
    RowsView<std::size_t> lockPath{};
    std::vector<InstanceId>* locks = nullptr;
};

const Anchor* GetAnchor(const Continuation&, InstanceId) noexcept;
inline bool Retained(const Continuation& c, InstanceId id) noexcept {
    const auto* anchor = GetAnchor(c, id);
    return anchor && anchor->retained;
}
std::vector<MusicPathStep> Path(const TreePlan&, const Continuation&, InstanceId);
VnResult MakeFade(const Fade&, const RuleHandle&, U32 rate, I64 sync, I64 firstAllowed,
                  bool input, bool elastic, std::optional<GainWindow>& out);
I64 AudibleStart(const Layout&, std::size_t root, I64 begin, I64 end, const std::optional<GainWindow>& fade);
void ApplyQueueExit(TreePlan&, Continuation&, Change&, std::optional<GainWindow>, U64 now);
// Where the changes end a part, whatever its own end is.
U64 CutEnd(const Continuation&, InstanceId, const Attempt* except = nullptr) noexcept;
// Its end if every change that can still be withdrawn is.
U64 FinalEnd(const Continuation&, const Anchor&) noexcept;
bool Reversible(const Continuation&, InstanceId) noexcept;
// Parts added under another one are cut with it. Rows are left out
// altogether if the list may not advance to them any more.
void InheritCuts(const TreePlan&, Continuation&, InstanceId parent, InstanceId firstNew, U64 next = 0);
// Moves everything behind a cut to the change that made it.
void Withhold(TreePlan&, Continuation&);
void Withhold(const TreePlan&, Continuation&, std::vector<Event>&, std::vector<SelectionTicket>&,
              std::vector<PlannedLeaf>&);
VnResult LayoutTree(const ReadContext&, const Identity&, const SelectionHistory&, Layout&, Service&,
                    const TreePlan* plan = nullptr);
VnResult Mount(const ReadContext&, const SelectionHistory&, const Layout&, const MountOptions&,
               TreePlan&, Continuation&, InstanceId& out);
VnResult FinishPlanning(const ReadContext&, const SelectionHistory&, TreePlan&, Service,
                        std::shared_ptr<Continuation>, bool incremental = false);
void BoundOwner(TreePlan&, Continuation&, InstanceId, EndKind, Instant, Instant);
VnResult Grow(const ReadContext&, const SelectionHistory&, TreePlan&, Continuation&, Service&, bool incremental = false);
VnResult ExtendBlend(const ReadContext&, const SelectionHistory&, TreePlan&, Continuation&, Service,
                     InstanceId blend, U64 lead, bool first, U64& boundary);
VnResult ResolveBlendExits(const ReadContext&, const SelectionHistory&, TreePlan&, Continuation&, Service);
VnResult RevisitQueue(const ReadContext&, const SelectionHistory&, TreePlan&, Continuation&,
                      Service, InstanceId owner, InstanceId source, RowsView<Change> existing, bool rewind = false);
bool CanResumeLayout(const Layout&, const ReadContext&, const TreePlan&, const SelectionHistory&);
// A selection can belong to a fixed occurrence or a scheduled handoff.
// The pointers are borrowed only until the rebuild starts.
struct LiveDraw { const Change* change; U32 row; };
struct QueueDraw { InstanceId owner, source; };
using DrawTarget = std::variant<const FixedPlacement*, const Instance*, LiveDraw, QueueDraw>;
std::optional<DrawTarget> TargetForDraw(const TreePlan&, InstanceId) noexcept;
VnResult RewindDraw(const ReadContext&, const SelectionHistory&, TreePlan&, Continuation&,
                    Service&, DrawTarget, bool incremental);
VnResult ContinueRevision(const ReadContext&, const SelectionHistory&, const TreePlan&, TreePlan&,
                          Continuation&, Service&);
VnResult ContinueTarget(const ReadContext&, const SelectionHistory&, TreePlan&, Continuation&, Service&, bool);
VnResult Latest(const ReadContext&, const Instance& previous, Instance& current, bool& changed);
inline bool HasLatest(const ReadContext& read) noexcept { return read.latestFrom || read.latest; }
VnResult SelectTargetReader(const ReadContext&, U64 ownerClosureToken, PlayableRefV1&, ReadContext&, bool retained);
VnResult BindRevisions(const ReadContext&, const RuleHandle&, U64 targetClosureToken, Attempt&);
VnResult RuleFor(const ReadContext&, U64 ownerClosureToken, const ResolvedNode& owner,
                 Endpoint from, Endpoint to, RuleHandle& rule, bool retained);
} // namespace detail

struct Continuation {
    struct BlendWait {
        OperationKey op;
        U32 row;
        U64 boundary;
    };
    std::vector<BlendWait> waitingBlends;
    std::vector<detail::Anchor> anchors;
    std::vector<detail::FixedPlacement> emptyFixed;
    struct SilentTarget {
        Attempt by{};
        U32 row = absent;
        std::vector<detail::GridPreview> grids;
        U64 first = 0;
        InstanceId order = 0;
    };
    std::vector<SilentTarget> silentTargets;
    bool embeddedChoices = false;
    bool HasPreviews() const noexcept {
        return !emptyFixed.empty() || !silentTargets.empty() || embeddedChoices;
    }
    std::vector<detail::ResumePoint> queues;
    bool checkDraws = false, deferredExits = false;
    // Until the first plan is published, elapsed service time delays its origin.
    std::optional<U64> locateUntil;
    // Indices refer to the immutable published plan, never to a partial tree.
    struct Replacement {
        enum Kind { Live, Fixed, Silent } kind;
        std::size_t index;
        U32 row = absent;
    };
    // Rolling work may need to replay the original operation from its
    // published tree. A locate instead restarts from its root request.
    struct Draft {
        explicit Draft(const ReadContext&, const Identity&);
        decltype(&Advance) retry = Advance;
        detail::PlanInputs inputs;
        std::shared_ptr<const TreePlan> published;
        std::shared_ptr<const std::vector<Replacement>> replacements;
        std::size_t nextReplacement = 0;
        U64 publishAt = 0;
    };
    std::optional<Draft> draft;
    std::shared_ptr<const std::vector<Attempt>> seekWithdrawals;
    struct FixedResume {
        detail::FixedPlacement clip;
        bool retained;
    };
    struct LiveResume {
        Change previous;
        U32 row;
        I64 position;
    };
    struct TargetResume {
        std::variant<FixedResume, LiveResume> placement;
        detail::Layout partial;
    };
    std::shared_ptr<const TargetResume> pendingTarget;
    std::shared_ptr<const detail::Layout> unfinished;
    U64 pausedAt = 0;
    // What a change takes away from the parts that play before it. Several
    // changes can cut the same part, and be withdrawn in any order.
    struct Held {
        Attempt by{};
        struct Cut {
            InstanceId id = 0;
            // A list may not advance to a row at or after the second frame.
            U64 last = forever, advanceUntil = forever;
        };
        std::vector<Cut> cuts;
        std::vector<Event> events;
        std::vector<PlannedLeaf> leaves;
        std::vector<SelectionTicket> selections;
        // The change has started. It keeps its cuts, but nothing comes back.
        bool applied = false;
    };
    std::vector<Held> held;
};

} // namespace harken::music
#endif
