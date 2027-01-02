#ifndef HARKEN_CORE_MUSIC_PLAN_H
#define HARKEN_CORE_MUSIC_PLAN_H

#include "harken/core/KnownCompletion.h"
#include "harken/core/MusicProgram.h"

#include <memory>
#include <vector>

namespace harken::music {

// All windows are half open. Absolute output frames are nonnegative.
// Local positions and virtual Entry anchors may precede output frame zero.
using InstanceId = U64;
inline constexpr U64 forever = UINT64_MAX;
struct MixWindow {
    U64 first = 0, last = forever;
    bool Contains(U64 frame) const noexcept { return first <= frame && frame < last; }
    bool operator==(const MixWindow&) const = default;
};
struct OperationKey {
    U64 root = 0;
    InstanceId owner = 0;
    U64 sequence = 0;
    bool operator==(const OperationKey&) const = default;
};
struct Attempt {
    OperationKey op{};
    U64 transport = 0, attempt = 0, contentRevision = 0, ruleRevision = 0;
    bool operator==(const Attempt&) const = default;
};
struct LeafRef {
    U64 id = 0;
    Id sound{}, clipId{};
    U32 occurrenceOrdinal = absent;
    bool operator==(const LeafRef&) const = default;
};
struct SoundFacts {
    KnownCompletionFactsV1 source{};
    U64 contentRevision = 0, resourceClosureToken = 0;
    U64 sourceGeneration = 0, decodeEpoch = 0, decodePrerollFrames = 0;
};
struct SourceRange {
    U64 first = 0, last = 0;
};
struct Need {
    Attempt attempt{};
    InstanceId instance = 0;
    LeafRef leaf{};
    // Already mapped through crop, loop and source rate exactly once.
    KnownCompletionFactsV1 source{};
    U64 contentRevision = 0, resourceClosureToken = 0;
    U64 sourceGeneration = 0, decodeEpoch = 0, prerollStartFrame = 0;
    SourceRange range{};
    MixWindow required{};
    // Only a held pickup explicitly restored after an outer withdrawal
    // may rejoin at a later sample before its original downbeat.
    InstanceId rejoinOwner = 0;
};

struct ChoiceInput {
    VnVariableId variable{};
    float value = 0;
};
struct Change;
// The caller owns all immutable programs until every plan referencing
// their original closures retires. Callback contexts are borrowed per call.
struct ReadContext {
    const void* context = nullptr;
    U32 mixRate = 0;
    U64 resourceClosureToken = 0, contentRevision = 0, ruleRevision = 0;
    VnResult (*resolve)(const void*, const PlayableRefV1&, ResolvedNode&) noexcept = nullptr;
    VnResult (*variable)(const void*, VnVariableId, float&) noexcept = nullptr;
    VnResult (*sound)(const void*, const PlayableRefV1&, RowsView<MusicPathStep>, SoundFacts&) noexcept = nullptr;
    VnResult (*queueLoop)(const void*, const PlayableRefV1&, RowsView<MusicPathStep>, Count&) noexcept = nullptr;
    // Resolve a compatible current definition without relaxing old-lease reads.
    // Sound returns a ref and an empty node.
    VnResult (*latest)(const void*, const PlayableRefV1& previous, PlayableRefV1& current,
                       ResolvedNode& node) noexcept = nullptr;
    // The prior owner may itself have been introduced after the original Play.
    VnResult (*latestFrom)(const void*, U64 previousClosureToken, const PlayableRefV1& previous,
                           PlayableRefV1& current, ResolvedNode& node) noexcept = nullptr;
    // When a retained owner still names a removed child, borrow its original
    // complete reader for that subtree without changing the variable cut.
    VnResult (*forClosure)(const void*, U64 token, ReadContext& out) noexcept = nullptr;
    // Filled only when a Live target could not finish its private layout.
    // No instance, draw or audio command is committed on that path.
    Change* unavailableTarget = nullptr;
    // Borrowed only while projecting an incoming Live subtree.
    std::vector<ChoiceInput>* choiceInputs = nullptr;
};
struct Identity {
    Id project{};
    U64 world = 0, emitter = 0, callerSeed = 0, firing = 0, root = 0, transport = 1;
    U64 commitSequence = 0;
    U32 executionOrdinal = 0;
    // Logical plan frames plus this transport offset give physical mix frames.
    U64 mixOffset = 0;
};
struct Service {
    // Preparation covers [now, through). An event at through is still pending.
    U64 now = 0, through = 0;
    // These are control work and storage budgets, not nesting limits.
    U64 work = forever, instances = forever, leaves = forever;
    // A host with fixed storage must not retry a layout that cannot fit.
    VnResult capacityResult = VN_BACKPRESSURE;
};
enum class StartMode : U32 { Direct, Position, Fixed };
struct Locate {
    PlayableRefV1 root{};
    Identity identity{};
    Service service{};
    StartMode mode = StartMode::Direct;
    I64 position = 0;
    U64 hardEnd = forever;
};
// Absolute facts from an accepted control write survive transport changes.
// Queue-generated motives have no external write and use the transport clock.
struct DecisionFrames {
    U64 received = forever, due = forever, decided = forever, immutable = forever;
};
struct PitchBoundary {
    InstanceId instance{};
    U64 end{};
    // A projected parameter page can prove a shorter lead for this row.
    // Without that proof the normal immutable boundary still applies.
    U64 writableFrom = forever;
    // A Live handoff uses the current pass, not the full Queue lifetime.
    // No wrap since admission leaves the authored entry in force.
    U64 cycleEntry = forever, cycleExit = forever;
};
struct SelectionKey {
    Id project{}, container{};
    U64 world = 0, scope = 0, fingerprint = 0;
    MemoryScopeV1 memoryScope = MemoryScopeV1::Emitter;
    bool operator==(const SelectionKey&) const = default;
};
struct SelectionState {
    SelectionKey key{};
    U64 version = 0, draws = 0;
    // Tells apart states with equal counts that came from different draws.
    U64 trail = 0;
    // Stable across draws and reservation churn within one reset interval.
    U64 resetInterval = 0;
    U32 cursor = 0, lastRow = absent;
    std::vector<U32> recent, remaining;
    bool stopped = false;
    bool operator==(const SelectionState&) const = default;
};
// A Start can settle empty rows from selectors with no surviving instance.
// Keep their choices, not pointers into the discarded planning layout.
struct SelectionReplay {
    struct EmptyRow {
        U32 row, cursor;
        bool operator==(const EmptyRow&) const = default;
    };
    std::vector<EmptyRow> prefix;
    U32 avoidLastN = 0;
    bool rotation = false, heard = true;
    bool operator==(const SelectionReplay&) const = default;
};
struct SelectionTicket {
    Attempt attempt{};
    InstanceId instance = 0;
    U64 start = 0, sequence = 0, expectedVersion = 0;
    U32 ordinal = 0, row = absent;
    SelectionState proposed{};
    U64 revision = 0;
    U64 mixFrame = forever;
    U64 expectedTrail = 0;
    // What was already running when it was made. A list ends before anything
    // that follows it at the same frame, and the inner lists end first.
    U32 depth = 0;
    InstanceId within = 0;
    SelectionReplay replay;
};
struct SelectionReset {
    SelectionKey key{};
    U64 mixFrame = 0, commitSequence = 0;
    U32 executionOrdinal = 0;
    bool operator==(const SelectionReset&) const = default;
};
struct SelectionRevision {
    SelectionKey key{};
    U64 value = 0;
    U64 appliedFrame = forever, appliedSequence = 0;
    U32 appliedOrdinal = 0;
};
struct SelectionHistory {
    std::vector<SelectionState> committed;
    std::vector<SelectionTicket> pending;
    // One invalidation stamp per key, independent of committed draw counts.
    std::vector<SelectionRevision> revisions;
    // The reservation owns the interval ID. Applying it keeps the same
    // identity that earlier forecasts observed, even after other resets.
    struct PendingReset : SelectionReset { U64 interval = 0; };
    std::vector<PendingReset> pendingResets;
};

enum class GainKind : U32 { Constant, FadeIn, FadeOut, Restore, Region };
struct GainWindow {
    GainKind kind = GainKind::Constant;
    OperationKey owner{};
    I64 first = 0, last = 0, sync = 0;
    // Original curve coordinates survive cropping and pre-sync compression.
    I64 originalFirst = 0, originalLast = 0;
    float from = 1.0f, to = 1.0f;
    const MusicProgramView* program = nullptr;
    U32 curve = absent;
    bool transition = false;
    // A replacement may enter a curve at the previous audible level.
    float phaseBegin = 0;
    U64 resourceClosureToken = 0;
    // Virtual progress before a replacement fade and the reversal it took over.
    U64 elapsedBefore = 0, replacedSequence = 0;
};
struct PlannedLeaf {
    Need need{};
    std::vector<MusicPathStep> path;
    std::vector<GainWindow> gains;
    // The media lease covers the uncut window so withdrawal can restore it.
    U64 originalLast = forever;
    U64 hardEnd = forever;
};
enum class EndKind : U32 { Empty, Finite, Continuous, Unknown };
struct Instance {
    InstanceId id = 0, parent = 0, segment = 0;
    PlayableRefV1 ref{};
    ResolvedNode node{};
    Attempt attempt{};
    MixWindow window{};
    I64 entry = 0;
    U64 exit = forever, hardEnd = forever, actualStart = forever;
    EndKind end = EndKind::Unknown;
    Role role = Role::Paragraph;
    U32 childOrdinal = absent, row = absent;
    U64 iteration = 0, repeat = 0;
    Endpoint selected{EndpointKind::None};
    // Queue and a Single that picked a repeating row own their child seams.
    bool schedulesRows = false;
    // A moment with nothing to play. It only settles the draws made there.
    bool silent = false;
    U64 resourceClosureToken = 0;
};
enum class Reason : U32 {
    None, NoSection, NoClock, NoMoreBeats, NoExit, PastExit, NoPosition,
    TargetTooShort, FixedOnset, Postponed, Elastic, LateMedia, SegmentEnded,
    Superseded, Cancelled, HardEnd
};
enum class ChangeStage : U32 { Prepared, Started, Synced, Complete, Cancelled };
struct Change {
    Attempt attempt{};
    InstanceId source = 0, target = 0;
    Endpoint from{}, to{};
    RuleHandle rule{};
    ExitAt requestedExit = ExitAt::ExitPoint, actualExit = ExitAt::ExitPoint;
    EnterAt requestedEnter = EnterAt::EntryPoint, actualEnter = EnterAt::EntryPoint;
    Reason exitReason = Reason::None, enterReason = Reason::None, timingReason = Reason::None;
    ChangeStage stage = ChangeStage::Prepared;
    U64 received = 0, due = 0, decided = 0, immutableThroughExclusive = 0;
    U64 firstExecution = forever, lock = forever, sync = forever;
    // Where a Queue row ended when its handoff was planned.
    U64 seam = forever;
    U64 sourceEnd = forever, hardEnd = forever, actualStart = forever, actualSync = forever;
    // An earlier gate in a partially adopted plan has already reversed.
    U64 committedWithdrawal = forever;
    I64 targetPosition = 0;
    std::vector<InstanceId> locked;
    DecisionFrames physical{};
    bool targetReleased = false;
    // Due time of the last write that came too late to change the target.
    U64 missed = 0;
    std::vector<ChoiceInput> inputs;

    // A delayed Entry with no pickup can use the source's exact end
    // without changing the decoder cursor or requiring an earlier page.
    bool CanSlideToSourceEnd() const noexcept {
        return requestedExit == ExitAt::Immediate && requestedEnter == EnterAt::EntryPoint &&
            source && sync == firstExecution && sync == lock;
    }
};
enum class EventKind : U32 { HardStop, Withdraw, Restore, Fade, Start, Sync, End };
struct Event {
    EventKind kind = EventKind::Start;
    Attempt attempt{};
    InstanceId instance = 0;
    U64 leaf = 0, frame = 0;
};
struct Receipt {
    Event event{};
    U64 actualFrame = 0;
};
struct Continuation;
struct Motive {
    Service service{};
    U64 received = 0, due = 0, immutableThroughExclusive = 0;
    U64 sequence = 0;
    U32 ordinal = 0;
    DecisionFrames physical{};
    // Set only when replaying a blocked write against a source that advanced.
    // Decoder delay must not be treated as late user input.
    U64 mediaReadyAt = 0;
    // A busy decoder holds its own handoff, never an unrelated listener.
    // On retry the original cut applies only to the remaining listeners.
    RowsView<InstanceId> listeners{};
    // Private operations have no published target yet. A new variable cut
    // can still select one of them without replacing the original motive.
    RowsView<Change> waiting{};
    // A terminal refusal is retried only after its own selection changes.
    RowsView<InstanceId> refused{};
    RowsView<PitchBoundary> pitchBoundaries{};
    // Fixed entries and resident beat grids can still use unpublished pages.
    U64 fixedWritableFrom = forever;
    U64 fixedWritableMixFrame = forever;
};

struct TreePlan {
    Locate origin{};
    std::vector<Instance> instances;
    std::vector<PlannedLeaf> leaves;
    std::vector<Change> changes;
    std::vector<Event> events;
    std::vector<SelectionTicket> selections;
    U64 nextBoundary = forever, nextInstance = 1, nextLeaf = 1, nextSequence = 1;
    bool paused = false, moreWork = false;
    std::shared_ptr<const Continuation> continuation;
};

// Entry-relative bounds of a Segment or Track, without resolving its Clips.
VnResult TimelineBounds(const ResolvedNode& node, U32 rate, I64& start, I64& end) noexcept;

// These functions prepare a private candidate. On refusal the input plan
// and committed history remain valid. Only ApplyReceipt commits a draw.
VnResult LocateAt(const ReadContext&, const Locate&, const SelectionHistory&, TreePlan&) noexcept;
VnResult Advance(const ReadContext&, const TreePlan&, Service, const SelectionHistory&, TreePlan&) noexcept;
// Follow the audible source's clock while a listener still owns a private target.
VnResult AdvanceSource(const ReadContext&, const TreePlan&, const Motive&, const SelectionHistory&, TreePlan&) noexcept;
VnResult Reconcile(const ReadContext&, const TreePlan&, const Motive&, const SelectionHistory&, TreePlan&) noexcept;
enum class Withdrawal { EntireChange, UnheardTarget };
VnResult WithdrawUnstarted(const ReadContext&, const TreePlan&, const Attempt&, U64 at,
                           const SelectionHistory&, TreePlan&, Withdrawal = Withdrawal::EntireChange) noexcept;
VnResult ReconcileRevision(const ReadContext&, const TreePlan&, Service, const SelectionHistory&, TreePlan&) noexcept;
struct MediaDeadline {
    // Logical frames. Decide by the earliest audible action before the
    // target starts. A movable source may still end before the next grid.
    U64 firstRequired = forever, decisionBy = forever, sourceLimit = forever;
    bool canDefer = false;
    bool liveTarget = false;
    // A new Blend row or a restored pickup follows the moving clock.
    // Reconcile the original write when the decoder becomes ready.
    bool reapplyWrite = false;
    // A withdrawn outer exit may restore a suppressed pickup. A new
    // reading position can be calculated up to the original seam. The
    // current proof and all fixed starts still keep their own deadlines.
    U64 rejoinThrough = 0;
    InstanceId owner = 0;
};
const Need* HeldSourceNeed(const TreePlan&, const Need&, InstanceId owner = 0) noexcept;
VnResult CheckMediaDeadline(const TreePlan&, const Attempt&, MediaDeadline&, U64 leafId = 0) noexcept;
VnResult DeferUntil(const ReadContext&, const TreePlan&, const Attempt&, U64 readyAt,
                    Service, const SelectionHistory&, TreePlan&) noexcept;
VnResult Seek(const ReadContext&, const TreePlan&, I64 position, Service,
              const SelectionHistory&, TreePlan&) noexcept;
VnResult Pause(const TreePlan&, U64 now, TreePlan&) noexcept;
VnResult Resume(const TreePlan&, U64 now, TreePlan&) noexcept;
VnResult Stop(const TreePlan&, U64 now, TreePlan&) noexcept;
// Atomically replace this root's reservations for the same transport.
VnResult ReserveSelections(const TreePlan&, SelectionHistory&) noexcept;
bool SelectionNeedsRefresh(const TreePlan&, const SelectionHistory&, U64 through = 0) noexcept;
VnResult RefreshSelections(const ReadContext&, const TreePlan&, Service,
                           const SelectionHistory&, TreePlan&) noexcept;
void AbandonSelection(const Event& start, SelectionHistory&) noexcept;
void AbandonSelections(const Attempt&, SelectionHistory&, U64 atOrAfter = 0) noexcept;
VnResult ResetSelection(const SelectionKey&, SelectionHistory&) noexcept;
SelectionKey SelectionKeyFor(const Identity&, const ResolvedNode&) noexcept;
// Reserve in the candidate history, then apply in physical order with starts.
// A not-yet-applied earlier operation on this key returns VN_BACKPRESSURE.
VnResult ReserveSelectionReset(const SelectionReset&, SelectionHistory&) noexcept;
VnResult ApplySelectionReset(const SelectionReset&, SelectionHistory&) noexcept;
void AbandonSelectionReset(const SelectionReset&, SelectionHistory&) noexcept;
VnResult RebaseSelectionClock(TreePlan&, U64 mixOffset) noexcept;
VnResult ApplyReceipt(TreePlan&, const Receipt&, SelectionHistory&) noexcept;
// Carry an already committed event into an in-flight continuation of the same plan.
void ReflectReceipt(TreePlan&, const Receipt&) noexcept;
// After a successful Sync receipt, re-read the latest variable cut if this
// event released a still-live target path. Other operations retain their locks.
bool NeedsUnlockRefresh(const TreePlan&, const Event&) noexcept;
// The write that the target started by this event has missed, or zero. The
// variables have to be read again from there.
U64 MissedWrite(const TreePlan&, const Event&) noexcept;
// Where this change alone ends a part of its source. Other changes can end it
// earlier, and still be withdrawn.
U64 SourceCut(const TreePlan&, const Change&, InstanceId) noexcept;
float EvaluateGain(const GainWindow&, U64 frame) noexcept;
float GainPhase(const GainWindow&, U64 frame) noexcept;
float EvaluateGain(const PlannedLeaf&, U64 frame) noexcept;

} // namespace harken::music
#endif
