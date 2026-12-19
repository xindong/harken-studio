#ifndef HARKEN_CORE_MUSIC_PROGRAM_H
#define HARKEN_CORE_MUSIC_PROGRAM_H

#include "harken/core/ProgramHandle.h"

#include <harken/Harken.h>
#include <span>

namespace harken {
class PackPlaybackView;

namespace music {
using U32 = std::uint32_t;
using U64 = std::uint64_t;
using I64 = std::int64_t;
using Id = VnObjectId;
template<class T> using RowsView = std::span<const T>;
inline constexpr U32 absent = UINT32_MAX;

struct Range {
    U32 first = 0, count = 0;
    constexpr bool Fits(std::size_t size) const noexcept {
        return first <= size && count <= size - first;
    }
};
enum class Role : U32 { Paragraph = 0, Stem = 1 };
struct Node {
    PlayableRefV1 self{};
    Id parent{};
    U64 programFingerprint = 0;
    Range children{};
    U32 detail = absent;
};
struct Child {
    U32 ordinal = 0;
    PlayableRefV1 target{};
    U64 expectedMusicFingerprint = 0;
};
struct Bounds {
    I64 contentStart = 0, contentEnd = 0, exit = 0;
};
struct Clock {
    I64 microsPerQuarter = 500000;
    U32 numerator = 4, denominator = 4;
};
struct Segment {
    Bounds ticks{};
    Clock clock{};
};
struct Track {
    U32 ownBounds = absent;
    Range clips{};
};
struct Clip {
    Id clipId{};
    U64 guidHigh = 0, guidLow = 0;
    U32 placementOrdinal = 0, occurrenceOrdinal = 0, childOrdinal = 0;
    I64 start = 0, duration = 0, fadeIn = 0, fadeOut = 0;
};

enum class Mode : U32 { Single = 0, Queue = 1, Match = 2, Blend = 3 };
enum class Order : U32 { Sequence = 0, Random = 1 };
enum class Response : U32 { Fixed = 0, Live = 1 };
enum class BlendPlay : U32 { Simultaneous = 0, ByRegion = 1 };
struct Count { U32 total = 1, infinite = 0; };

struct Container {
    Mode mode = Mode::Single;
    Order order = Order::Sequence;
    Response response = Response::Fixed;
    BlendPlay blendPlay = BlendPlay::Simultaneous;
    RandomDisciplineV1 discipline = RandomDisciplineV1::Draw;
    MemoryScopeV1 memoryScope = MemoryScopeV1::Emitter;
    SequenceEndPolicyV1 sequenceEnd = SequenceEndPolicyV1::Wrap;
    RetriggerPolicyV1 retrigger = RetriggerPolicyV1::CreateNewInstance;
    ResetPolicyV1 reset = ResetPolicyV1::ExplicitTypedResetOnly;
    U32 avoidLastN = 0, initialCursor = 0, resumeFromLast = 0;
    Count queueLoop{};
    U32 normalization = 0, evaluationPeriodFrames = 0, envelopeFrames = 0;
    U32 maxActiveRows = 0, maxLiveRows = 0;
    Range rows{}, axes{}, rules{};
};
struct SelectionRow {
    U32 stableRowOrdinal = 0, authoredOrder = 0;
    U32 childOrdinal = absent, occurrenceOrdinal = absent;
    U32 frequencyWeight = 1, orderWeight = 1;
    QueueStopPolicyV1 stopPolicy = QueueStopPolicyV1::AdvanceQueue;
    Count repeat{};
    Range conditions{};
};
struct Axis {
    U32 stableAxisOrdinal = 0, columnOrder = 0;
    VnVariableId variable{};
};
struct MatchCell {
    DiscreteCellKindV1 kind = DiscreteCellKindV1::Wildcard;
    std::int32_t exact = 0;
};
struct BlendCell {
    ContinuousCellKindV1 kind = ContinuousCellKindV1::Unconstrained;
    float lower = 0, upper = 0;
    U32 lowerInclusive = 0, upperInclusive = 0;
    U32 leftCurve = absent, rightCurve = absent;
};

enum class EndpointKind : U32 { Any = 0, None = 1, Child = 2 };
struct Endpoint {
    EndpointKind kind = EndpointKind::Any;
    U32 childOrdinal = absent;
    bool operator==(const Endpoint&) const = default;
};
enum class ExitAt : U32 { Immediate = 0, NextBeat = 1, NextMeasure = 2, ExitPoint = 3 };
enum class EnterAt : U32 { EntryPoint = 0, SamePosition = 1 };
enum class Late : U32 { Postpone = 0, StayOnTime = 1 };
struct GainCurve {
    U32 stableOrdinal = 0;
    Range points{}, handles{};
};
struct Fade {
    U32 enabled = 0, curve = absent;
    I64 offsetNs = 0;
    U64 durationNs = 0;
};
struct Rule {
    U32 stableRuleOrdinal = absent;
    Endpoint from{}, to{};
    ExitAt exitAt = ExitAt::ExitPoint;
    EnterAt enterAt = EnterAt::EntryPoint;
    Late whenLate = Late::Postpone;
    U32 postExit = 1, preEntry = 1;
    Fade fadeOut{}, fadeIn{};
};
struct SegmentContext {
    Id segmentId{};
    Bounds ticks{};
    Clock clock{};
    U64 timingFingerprint = 0;
};
struct IsolatedStemBinding {
    U32 node = absent, segmentContext = absent;
    Range ancestorChain{};
    U64 effectiveTimingFingerprint = 0;
};

struct MusicProgramView {
    RowsView<Node> nodes{};
    RowsView<Child> children{};
    RowsView<Segment> segments{};
    RowsView<Track> tracks{};
    RowsView<Bounds> trackBounds{};
    RowsView<Clip> clips{};
    RowsView<Container> containers{};
    RowsView<SelectionRow> rows{};
    RowsView<Axis> axes{};
    RowsView<MatchCell> matchCells{};
    RowsView<BlendCell> blendCells{};
    RowsView<Rule> rules{};
    RowsView<GainCurve> curves{};
    RowsView<CurvePoint> points{};
    RowsView<CurveHandlePair> handles{};
    RowsView<SegmentContext> isolatedContexts{};
    RowsView<IsolatedStemBinding> isolatedStems{};
    RowsView<Id> ancestors{};
    // Only an immutable, decoded image owns this index. Mutable authoring
    // storage and public fingerprint functions always use the source points.
    RowsView<U64> curveFingerprints{};

    RowsView<Child> Children(const Node& node) const noexcept {
        return children.subspan(node.children.first, node.children.count);
    }
    RowsView<SelectionRow> Rows(const Container& container) const noexcept {
        return rows.subspan(container.rows.first, container.rows.count);
    }
    RowsView<Clip> Clips(const Track& track) const noexcept {
        return clips.subspan(track.clips.first, track.clips.count);
    }
    RowsView<Rule> Rules(const Container& container) const noexcept {
        return rules.subspan(container.rules.first, container.rules.count);
    }
};

inline constexpr U64 kBase = UINT64_C(1) << 0;
inline constexpr U64 kQueue = UINT64_C(1) << 1;
inline constexpr U64 kLive = UINT64_C(1) << 2;
inline constexpr U64 kBlend = UINT64_C(1) << 3;
inline constexpr U64 kTransition = UINT64_C(1) << 4;
inline constexpr U64 kStem = UINT64_C(1) << 5;
inline constexpr U64 kKnownFeatures = kBase | kQueue | kLive | kBlend | kTransition | kStem;

struct MusicDemand {
    U64 maxContainerDepth = 0, maxSelectionSteps = 0, maxFullRows = 0, maxSignalRows = 0;
    U64 simultaneousPaths = 0, simultaneousRows = 0, simultaneousVoices = 0;
    U64 features = 0;
    bool hasStreams = true;
    // A single preparation window may open several disjoint clips or
    // queue rows. This bound saturates before applying the device limit.
    U32 preparationVoices = 0;
};
struct ResolvedNode {
    ProgramHandleV1<Node> handle{};
    const MusicProgramView* program = nullptr;
    const SegmentContext* segmentContext = nullptr;
    Role role = Role::Paragraph;
    U64 selectionFingerprint = 0;
    MusicDemand demand{};
    explicit operator bool() const noexcept { return handle && program != nullptr; }
};
struct RuleHandle {
    ProgramHandleV1<Node> owner{};
    U32 ordinal = absent;
    U64 ruleRevision = 0;
    const Rule* rule = nullptr;
    const MusicProgramView* program = nullptr;
    U64 resourceClosureToken = 0;
};
struct MusicPathStep {
    PlayableKindV1 ownerKind = PlayableKindV1::Container;
    Id ownerId{};
    U32 childOrdinal = absent, occurrenceOrdinal = absent;
    Id clipId{};
    // A retained parent may select a child from a later installation.
    U64 ownerClosureToken = 0;
};
VnResult ResolveMusicNode(const PackPlaybackView&, const PlayableRefV1&, ResolvedNode* out) noexcept;
VnResult ResolveMusicRule(const ResolvedNode&, Endpoint from, Endpoint to, RuleHandle& out) noexcept;
VnResult ResolveQueueLoop(const PackPlaybackView&, const ResolvedNode&,
                          const MusicPathStep* parent, Count& out) noexcept;
VnResult ValidateMusicExecution(const MusicDemand&, U64 features) noexcept;
const Node* FindNode(const MusicProgramView&, Id id) noexcept;
const Child* FindChild(const MusicProgramView&, const Node&, U32 ordinal) noexcept;
U64 ComputeMusicProgramFingerprint(const MusicProgramView&, const Node&) noexcept;
U64 ComputeSelectionFingerprint(const MusicProgramView&, const Node&) noexcept;
U64 ComputeTimingFingerprint(const SegmentContext&) noexcept;
DefinitionIdentity DefinitionAt(const MusicProgramView&, U32 index) noexcept;
U64 ProgramFingerprint(const ContainerWorldInstallViewV1&, Id) noexcept;

} // namespace music
} // namespace harken

#endif
