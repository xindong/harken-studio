#include "harken/core/MusicProgramCodec.h"
#include <harken_pack/PackMusicBody.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <type_traits>

namespace harken::music {
namespace {

static_assert(std::endian::native == std::endian::little);
constexpr auto kTableCount = HK_PACK_STREAM_STEPS(hkPackStreamBodyMusic) - 1u;
static_assert(sizeof(HkPackBodyMusicHeader) == 2 * sizeof(U64) + kTableCount * sizeof(U32));

template<class Tables, class F>
bool VisitTables(Tables& t, F visit) {
    return visit(t.nodes, sizeof(HkPackBodyMusicNode)) &&
           visit(t.children, sizeof(HkPackBodyMusicChild)) &&
           visit(t.segments, sizeof(HkPackBodyMusicSegment)) &&
           visit(t.tracks, sizeof(HkPackBodyMusicTrack)) &&
           visit(t.trackBounds, sizeof(HkPackBodyMusicBounds)) &&
           visit(t.clips, sizeof(HkPackBodyMusicClip)) &&
           visit(t.containers, sizeof(HkPackBodyMusicContainer)) &&
           visit(t.rows, sizeof(HkPackBodyMusicSelectionRow)) &&
           visit(t.axes, sizeof(HkPackBodyMusicAxis)) &&
           visit(t.matchCells, sizeof(HkPackBodyMusicMatchCell)) &&
           visit(t.blendCells, sizeof(HkPackBodyMusicBlendCell)) &&
           visit(t.rules, sizeof(HkPackBodyMusicRule)) &&
           visit(t.curves, sizeof(HkPackBodyMusicGainCurve)) &&
           visit(t.points, sizeof(HkPackBodyMusicCurvePoint)) &&
           visit(t.handles, sizeof(HkPackBodyMusicCurveHandlePair)) &&
           visit(t.isolatedContexts, sizeof(HkPackBodyMusicSegmentContext)) &&
           visit(t.isolatedStems, sizeof(HkPackBodyMusicIsolatedStemBinding)) &&
           visit(t.ancestors, sizeof(HkPackObjectId));
}

template<class Stream, class T>
bool Transfer(Stream& stream, T& row) noexcept {
    using Row = std::remove_cv_t<T>;
    const auto fields = [&stream](auto&... children) noexcept {
        return (Transfer(stream, children) && ...);
    };
    if constexpr (std::is_arithmetic_v<Row> || std::is_enum_v<Row>) {
        static_assert(sizeof(Row) == 4 || sizeof(Row) == 8);
        return stream.Scalar(row);
    } else if constexpr (std::is_same_v<Row, Id>) {
        return stream.Object(row);
    } else if constexpr (std::is_same_v<Row, PlayableRefV1>) {
        return fields(row.kind, row.reserved, row.stableId, row.expectedProgramSemanticFingerprint,
                      row.contentRevision, row.routeStableId, row.compatibilityFingerprint);
    } else if constexpr (std::is_same_v<Row, Range>) {
        return fields(row.first, row.count);
    } else if constexpr (std::is_same_v<Row, Node>) {
        return fields(row.self, row.parent, row.programFingerprint, row.children, row.detail);
    } else if constexpr (std::is_same_v<Row, Child>) {
        return fields(row.ordinal, row.target, row.expectedMusicFingerprint);
    } else if constexpr (std::is_same_v<Row, Bounds>) {
        return fields(row.contentStart, row.contentEnd, row.exit);
    } else if constexpr (std::is_same_v<Row, Clock>) {
        return fields(row.microsPerQuarter, row.numerator, row.denominator);
    } else if constexpr (std::is_same_v<Row, Segment>) {
        return fields(row.ticks, row.clock);
    } else if constexpr (std::is_same_v<Row, Track>) {
        return fields(row.ownBounds, row.clips);
    } else if constexpr (std::is_same_v<Row, Clip>) {
        return fields(row.clipId, row.guidHigh, row.guidLow, row.placementOrdinal, row.occurrenceOrdinal,
            row.childOrdinal, row.start, row.duration, row.fadeIn, row.fadeOut);
    } else if constexpr (std::is_same_v<Row, Count>) {
        return fields(row.total, row.infinite);
    } else if constexpr (std::is_same_v<Row, Container>) {
        return fields(row.mode, row.order, row.response, row.blendPlay, row.discipline, row.memoryScope,
            row.sequenceEnd, row.retrigger, row.reset, row.avoidLastN, row.initialCursor,
            row.resumeFromLast, row.queueLoop, row.normalization, row.evaluationPeriodFrames,
            row.envelopeFrames, row.maxActiveRows, row.maxLiveRows, row.rows, row.axes, row.rules);
    } else if constexpr (std::is_same_v<Row, SelectionRow>) {
        return fields(row.stableRowOrdinal, row.authoredOrder, row.childOrdinal, row.occurrenceOrdinal,
            row.frequencyWeight, row.orderWeight, row.stopPolicy, row.repeat, row.conditions);
    } else if constexpr (std::is_same_v<Row, Axis>) {
        return fields(row.stableAxisOrdinal, row.columnOrder, row.variable);
    } else if constexpr (std::is_same_v<Row, MatchCell>) {
        return fields(row.kind, row.exact);
    } else if constexpr (std::is_same_v<Row, BlendCell>) {
        return fields(row.kind, row.lower, row.upper, row.lowerInclusive, row.upperInclusive,
            row.leftCurve, row.rightCurve);
    } else if constexpr (std::is_same_v<Row, Endpoint>) {
        return fields(row.kind, row.childOrdinal);
    } else if constexpr (std::is_same_v<Row, GainCurve>) {
        return fields(row.stableOrdinal, row.points, row.handles);
    } else if constexpr (std::is_same_v<Row, Fade>) {
        return fields(row.enabled, row.curve, row.offsetNs, row.durationNs);
    } else if constexpr (std::is_same_v<Row, Rule>) {
        return fields(row.stableRuleOrdinal, row.from, row.to, row.exitAt, row.enterAt, row.whenLate,
            row.postExit, row.preEntry, row.fadeOut, row.fadeIn);
    } else if constexpr (std::is_same_v<Row, CurvePoint>) {
        return fields(row.x, row.y);
    } else if constexpr (std::is_same_v<Row, CurveHandlePair>) {
        return fields(row.h1x, row.h1y, row.h2x, row.h2y);
    } else if constexpr (std::is_same_v<Row, SegmentContext>) {
        return fields(row.segmentId, row.ticks, row.clock, row.timingFingerprint);
    } else if constexpr (std::is_same_v<Row, IsolatedStemBinding>) {
        return fields(row.node, row.segmentContext, row.ancestorChain, row.effectiveTimingFingerprint);
    } else {
        static_assert(sizeof(Row) == 0, "Missing music wire record");
    }
}

struct Read {
    RowsView<std::uint8_t> bytes;
    template<class T> bool Scalar(T& value) noexcept {
        if (bytes.size() < sizeof(T)) return false;
        std::memcpy(&value, bytes.data(), sizeof(T));
        bytes = bytes.subspan(sizeof(T));
        return true;
    }
    bool Object(Id& value) noexcept {
        if (bytes.size() < 16) return false;
        value = ObjectIdFromBytes(bytes.first<16>());
        bytes = bytes.subspan(16);
        return true;
    }
};

struct Write {
    std::span<std::uint8_t> bytes;
    template<class T> bool Scalar(const T& value) noexcept {
        if (bytes.size() < sizeof(T)) return false;
        std::memcpy(bytes.data(), &value, sizeof(T));
        bytes = bytes.subspan(sizeof(T));
        return true;
    }
    bool Object(Id value) noexcept { return Scalar(ObjectIdBytes(value)); }
};

struct Layout {
    U64 size = sizeof(HkPackBodyMusicHeader), features = 0;
    std::array<U32, kTableCount> counts{};
    template<class Stream> bool TransferHeader(Stream& stream) noexcept {
        return stream.Scalar(size) && stream.Scalar(features) && stream.Scalar(counts);
    }
};

} // namespace

MusicProgramView MusicProgramStorage::View() const noexcept {
    return {nodes, children, segments, tracks, trackBounds, clips, containers, rows, axes, matchCells,
        blendCells, rules, curves, points, handles, isolatedContexts, isolatedStems, ancestors};
}

U64 RequiredFeatures(const MusicProgramView& view) noexcept {
    U64 result = view.nodes.empty() ? 0 : kBase;
    for (const auto& c : view.containers) {
        if (c.mode == Mode::Queue) result |= kQueue | kTransition;
        if (c.mode == Mode::Blend) result |= kBlend;
        if (c.response == Response::Live) result |= kLive;
        if (c.mode == Mode::Match && c.response == Response::Live) result |= kTransition;
    }
    if (!view.isolatedStems.empty() ||
        std::any_of(view.nodes.begin(), view.nodes.end(), [](const Node& n) {
            return n.self.kind == PlayableKindV1::Segment && n.children.count;
        })) result |= kStem;
    return result;
}

bool AppendMusicBody(const MusicProgramView& view, std::vector<std::uint8_t>& out) {
    Layout layout;
    layout.features = RequiredFeatures(view);
    std::size_t index = 0;
    if (!VisitTables(view, [&](const auto& rows, U64 stride) {
            if (rows.size() > UINT32_MAX || rows.size() > (UINT64_MAX - layout.size) / stride) return false;
            layout.counts[index++] = static_cast<U32>(rows.size());
            layout.size += rows.size() * stride;
            return true;
        }) || layout.size > out.max_size() - out.size()) return false;
    const auto start = out.size();
    out.resize(start + static_cast<std::size_t>(layout.size));
    Write stream{std::span(out).subspan(start)};
    return layout.TransferHeader(stream) && VisitTables(view, [&](const auto& rows, U64) {
        for (const auto& row : rows)
            if (!Transfer(stream, row)) return false;
        return true;
    }) && stream.bytes.empty();
}

bool DecodeMusicBody(RowsView<std::uint8_t> bytes, MusicProgramStorage& storage,
                     detail::PackDecodeCharge& staging, std::size_t& consumed) {
    consumed = 0;
    Read stream{bytes};
    Layout layout;
    if (!layout.TransferHeader(stream) || layout.size < sizeof(HkPackBodyMusicHeader) ||
        layout.size > bytes.size() || (layout.features & ~kKnownFeatures)) return false;
    auto remaining = layout.size - sizeof(HkPackBodyMusicHeader);
    stream.bytes = stream.bytes.first(static_cast<std::size_t>(remaining));
    std::size_t index = 0;
    if (!VisitTables(storage, [&](const auto& rows, U64 stride) {
            const auto count = layout.counts[index++];
            if (count > rows.max_size() || count > remaining / stride) return false;
            remaining -= count * stride;
            return true;
        }) || remaining) return false;
    index = 0;
    if (!VisitTables(storage, [&](auto& rows, U64) {
            detail::DecodeResize(rows, layout.counts[index++], staging);
            for (auto& row : rows)
                if (!Transfer(stream, row)) return false;
            return true;
        }) || !stream.bytes.empty() || layout.features != RequiredFeatures(storage.View())) return false;
    consumed = static_cast<std::size_t>(layout.size);
    return true;
}

} // namespace harken::music
