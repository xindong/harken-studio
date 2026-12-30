#include "harken_studio_build/MusicProgram.h"

#include "harken_studio_build/MediaContentRevision.h"
#include "harken_studio_build/PackFormatV2.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <set>
#include <type_traits>
#include <utility>

namespace harken::studio::build {
namespace {

using Id = harken::studio::types::ObjectId;
using Range = HkPackBodyMusicRange;

constexpr auto kTableCount = HK_PACK_STREAM_STEPS(hkPackStreamBodyMusic) - 1u;
static_assert(sizeof(HkPackBodyMusicHeader) ==
              2 * sizeof(std::uint64_t) + kTableCount * sizeof(std::uint32_t));

// Visits the tables in file order.
template <class Program, class Visit>
bool VisitTables(Program& program, Visit visit) {
    return visit(program.nodes) && visit(program.children) && visit(program.segments) &&
           visit(program.tracks) && visit(program.trackBounds) && visit(program.clips) &&
           visit(program.containers) && visit(program.rows) && visit(program.axes) &&
           visit(program.matchCells) && visit(program.blendCells) && visit(program.rules) &&
           visit(program.curves) && visit(program.points) && visit(program.handles) &&
           visit(program.isolatedContexts) && visit(program.isolatedStems) &&
           visit(program.ancestors);
}

template <class Row>
bool Fits(Range range, const std::vector<Row>& rows) noexcept {
    return range.first <= rows.size() && range.count <= rows.size() - range.first;
}

template <class Row>
std::span<const Row> Slice(const std::vector<Row>& rows, Range range) noexcept {
    return std::span(rows).subspan(range.first, range.count);
}

template <class Row>
std::uint32_t Size(const std::vector<Row>& rows) noexcept {
    return static_cast<std::uint32_t>(rows.size());
}

// Rows are stored in their file layout, so hashing the bytes of a field or of a run of fields is
// the same as hashing the fields one by one.
class Digest {
public:
    template <std::size_t Bytes>
    explicit Digest(const char (&domain)[Bytes]) noexcept : hash_(domain, Bytes) {}

    template <class... Values>
    void operator()(Values... values) noexcept {
        static_assert((std::is_trivially_copyable_v<Values> && ...));
        (hash_.AddBytes(&values, sizeof values), ...);
    }
    template <class Row>
    void Prefix(const Row& row, std::size_t bytes) noexcept {
        hash_.AddBytes(&row, bytes);
    }
    void Ref(HkPackBodyWorldPlayableRef ref) noexcept {
        (*this)(ref.kind, ref.stableId, ref.expectedProgramSemanticFingerprint, ref.contentRevision,
                ref.routeStableId, ref.compatibilityFingerprint);
    }
    std::uint64_t Finish() const noexcept { return hash_.Finish(); }

private:
    MediaContentRevisionHasherV1 hash_;
};

bool HashCurve(Digest& digest, const MusicProgram& program, std::uint32_t index) noexcept {
    if (index == HK_PACK_MUSIC_ABSENT) {
        digest(index);
        return true;
    }
    if (index >= program.curves.size()) return false;
    const auto curve = program.curves[index];
    if (!Fits(curve.points, program.points) || !Fits(curve.handles, program.handles)) return false;
    Digest gain("Harken.Music.GainCurve.1");
    gain(curve.points.count, curve.handles.count);
    for (const auto& point : Slice(program.points, curve.points)) gain(point);
    for (const auto& handle : Slice(program.handles, curve.handles)) gain(handle);
    digest(std::uint32_t{0}, gain.Finish());
    return true;
}

bool HashRule(Digest& digest, const MusicProgram& program, const HkPackBodyMusicRule& row) noexcept {
    Digest rule("Harken.Music.Rule.1");
    rule.Prefix(row, offsetof(HkPackBodyMusicRule, fadeOut));
    for (const HkPackBodyMusicFade fade : {row.fadeOut, row.fadeIn}) {
        rule(fade.enabled, fade.offsetNs, fade.durationNs);
        if (!HashCurve(rule, program, fade.curve)) return false;
    }
    digest(rule.Finish());
    return true;
}

bool HashContainer(Digest& digest, const MusicProgram& program,
                   const HkPackBodyMusicContainer& container) noexcept {
    if (!Fits(container.axes, program.axes) || !Fits(container.rows, program.rows) ||
        !Fits(container.rules, program.rules)) return false;
    digest.Prefix(container, offsetof(HkPackBodyMusicContainer, rows));
    digest(container.axes.count, container.rows.count);
    for (const auto& axis : Slice(program.axes, container.axes)) digest(axis);
    for (const auto& row : Slice(program.rows, container.rows)) {
        digest.Prefix(row, offsetof(HkPackBodyMusicSelectionRow, conditions));
        digest(row.conditions.count);
        if (container.mode == HK_PACK_MUSIC_MODE_MATCH) {
            if (!Fits(row.conditions, program.matchCells)) return false;
            for (const auto& cell : Slice(program.matchCells, row.conditions)) digest(cell);
        } else if (container.mode == HK_PACK_MUSIC_MODE_BLEND) {
            if (!Fits(row.conditions, program.blendCells)) return false;
            for (const auto& cell : Slice(program.blendCells, row.conditions)) {
                digest.Prefix(cell, offsetof(HkPackBodyMusicBlendCell, leftCurve));
                if (!HashCurve(digest, program, cell.leftCurve) ||
                    !HashCurve(digest, program, cell.rightCurve)) return false;
            }
        }
    }
    digest(container.rules.count);
    for (const auto& rule : Slice(program.rules, container.rules))
        if (!HashRule(digest, program, rule)) return false;
    return true;
}

bool HashTrack(Digest& digest, const MusicProgram& program, HkPackBodyMusicTrack track) noexcept {
    if (!Fits(track.clips, program.clips)) return false;
    const bool bounded = track.ownBounds != HK_PACK_MUSIC_ABSENT;
    digest(std::uint32_t{bounded});
    if (bounded) {
        if (track.ownBounds >= program.trackBounds.size()) return false;
        digest(program.trackBounds[track.ownBounds]);
    }
    digest(track.clips.count);
    for (const auto& clip : Slice(program.clips, track.clips)) digest(clip);
    return true;
}

std::uint32_t Rebase(std::uint32_t index, std::size_t base) noexcept {
    return index == HK_PACK_MUSIC_ABSENT ? index : index + static_cast<std::uint32_t>(base);
}

Range Rebase(Range range, std::size_t base) noexcept {
    return {range.first + static_cast<std::uint32_t>(base), range.count};
}

template <class Row, class Move>
void Append(std::vector<Row>& target, const std::vector<Row>& source, Move move) {
    for (Row row : source) {
        move(row);
        target.push_back(row);
    }
}

void AppendDefinition(MusicProgram& target, const MusicProgram& source) {
    const auto keep = [](auto&) {};
    const auto node = Size(target.nodes);
    const auto curves = target.curves.size();
    const std::size_t details[] = {0, target.containers.size(), target.tracks.size(), target.segments.size()};
    Append(target.nodes, source.nodes, [&](auto& row) {
        row.children = Rebase(row.children, target.children.size());
        row.detail = Rebase(row.detail, details[row.self.kind]);
    });
    Append(target.children, source.children, keep);
    Append(target.segments, source.segments, keep);
    Append(target.tracks, source.tracks, [&](auto& row) {
        row.ownBounds = Rebase(row.ownBounds, target.trackBounds.size());
        row.clips = Rebase(row.clips, target.clips.size());
    });
    Append(target.trackBounds, source.trackBounds, keep);
    Append(target.clips, source.clips, keep);
    for (auto container : source.containers) {
        const auto cells = container.mode == HK_PACK_MUSIC_MODE_MATCH ? target.matchCells.size()
                         : container.mode == HK_PACK_MUSIC_MODE_BLEND ? target.blendCells.size() : 0;
        container.rows = Rebase(container.rows, target.rows.size());
        container.axes = Rebase(container.axes, target.axes.size());
        container.rules = Rebase(container.rules, target.rules.size());
        target.containers.push_back(container);
        Append(target.rows, source.rows, [&](auto& row) { row.conditions = Rebase(row.conditions, cells); });
    }
    Append(target.axes, source.axes, keep);
    Append(target.matchCells, source.matchCells, keep);
    Append(target.blendCells, source.blendCells, [&](auto& row) {
        row.leftCurve = Rebase(row.leftCurve, curves);
        row.rightCurve = Rebase(row.rightCurve, curves);
    });
    Append(target.rules, source.rules, [&](auto& row) {
        row.fadeOut.curve = Rebase(row.fadeOut.curve, curves);
        row.fadeIn.curve = Rebase(row.fadeIn.curve, curves);
    });
    Append(target.curves, source.curves, [&](auto& row) {
        row.stableOrdinal = Size(target.curves);
        row.points = Rebase(row.points, target.points.size());
        row.handles = Rebase(row.handles, target.handles.size());
    });
    Append(target.points, source.points, keep);
    Append(target.handles, source.handles, keep);
    for (const auto& stem : source.isolatedStems) {
        const auto context = source.isolatedContexts[stem.segmentContext];
        auto shared = std::find_if(target.isolatedContexts.begin(), target.isolatedContexts.end(),
            [&](const auto& row) { return FromPackId(row.segmentId) == FromPackId(context.segmentId); });
        if (shared == target.isolatedContexts.end())
            shared = target.isolatedContexts.insert(shared, context);
        target.isolatedStems.push_back({node, static_cast<std::uint32_t>(shared - target.isolatedContexts.begin()),
            Rebase(stem.ancestorChain, target.ancestors.size()), 0});
    }
    Append(target.ancestors, source.ancestors, keep);
}

// The file lists contexts by Segment, whatever order the definitions brought them in.
void SortContexts(MusicProgram& program) {
    auto& contexts = program.isolatedContexts;
    std::vector<std::uint32_t> order(contexts.size());
    for (std::uint32_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b) {
        return FromPackId(contexts[a].segmentId) < FromPackId(contexts[b].segmentId);
    });
    std::vector<HkPackBodyMusicSegmentContext> sorted;
    std::vector<std::uint32_t> position(order.size());
    for (const auto index : order) {
        position[index] = Size(sorted);
        auto& context = sorted.emplace_back(contexts[index]);
        context.timingFingerprint = ComputeMusicTimingFingerprint(context);
    }
    contexts = std::move(sorted);
    for (auto& stem : program.isolatedStems) {
        stem.segmentContext = position[stem.segmentContext];
        stem.effectiveTimingFingerprint = contexts[stem.segmentContext].timingFingerprint;
    }
}

std::uint64_t RequiredFeatures(const MusicProgram& program) noexcept {
    std::uint64_t features = program.nodes.empty() ? 0 : HK_PACK_MUSIC_FEATURE_BASE;
    for (const auto& container : program.containers) {
        const bool live = container.response == HK_PACK_MUSIC_RESPONSE_LIVE;
        if (live) features |= HK_PACK_MUSIC_FEATURE_LIVE;
        if (container.mode == HK_PACK_MUSIC_MODE_QUEUE)
            features |= HK_PACK_MUSIC_FEATURE_QUEUE | HK_PACK_MUSIC_FEATURE_TRANSITION;
        if (container.mode == HK_PACK_MUSIC_MODE_BLEND) features |= HK_PACK_MUSIC_FEATURE_BLEND;
        if (container.mode == HK_PACK_MUSIC_MODE_MATCH && live) features |= HK_PACK_MUSIC_FEATURE_TRANSITION;
    }
    const auto parts = [](const HkPackBodyMusicNode& node) {
        return node.self.kind == static_cast<std::uint32_t>(PlayableKindV1::Segment) && node.children.count != 0;
    };
    if (!program.isolatedStems.empty() || std::any_of(program.nodes.begin(), program.nodes.end(), parts))
        features |= HK_PACK_MUSIC_FEATURE_STEM;
    return features;
}

HkPackBodyWorldPlayableRef Reference(const PlayablePropertyProgramViewV1& property) noexcept {
    return {static_cast<std::uint32_t>(property.contentPropertyKind) - 1u, 0, ToPackId(property.stableId),
            property.programSemanticFingerprint, property.contentRevision, ToPackId(property.routeStableId),
            property.compatibilityFingerprint};
}

bool Same(const HkPackBodyWorldPlayableRef& a, const HkPackBodyWorldPlayableRef& b) noexcept {
    return std::memcmp(&a, &b, sizeof a) == 0;
}

} // namespace

std::uint64_t ComputeMusicProgramFingerprint(const MusicProgram& program,
                                             const HkPackBodyMusicNode& node) noexcept {
    if (!Fits(node.children, program.children)) return 0;
    Digest digest("Harken.Music.Program.1");
    digest.Ref(node.self);
    digest(node.parent, node.children.count);
    for (const auto& child : Slice(program.children, node.children)) {
        digest(child.ordinal);
        digest.Ref(child.target);
        digest(child.expectedMusicFingerprint);
    }
    bool valid = false;
    switch (static_cast<PlayableKindV1>(node.self.kind)) {
    case PlayableKindV1::Container:
        valid = node.detail < program.containers.size() &&
                HashContainer(digest, program, program.containers[node.detail]);
        break;
    case PlayableKindV1::Track:
        valid = node.detail < program.tracks.size() && HashTrack(digest, program, program.tracks[node.detail]);
        break;
    case PlayableKindV1::Segment:
        valid = node.detail < program.segments.size();
        if (valid) digest(program.segments[node.detail]);
        break;
    case PlayableKindV1::Sound:
        break;
    }
    return valid ? digest.Finish() : 0;
}

std::uint64_t ComputeMusicTimingFingerprint(const HkPackBodyMusicSegmentContext& context) noexcept {
    Digest digest("Harken.Music.Timing.1");
    digest(context.segmentId, context.ticks, context.clock);
    return digest.Finish();
}

const HkPackBodyMusicNode* FindMusicNode(const MusicProgram& program, Id id) noexcept {
    const auto found = std::lower_bound(program.nodes.begin(), program.nodes.end(), id,
        [](const HkPackBodyMusicNode& node, Id key) { return FromPackId(node.self.stableId) < key; });
    return found != program.nodes.end() && FromPackId(found->self.stableId) == id ? &*found : nullptr;
}

MusicDefinitionIdentity MusicDefinitionAt(const MusicProgram& program, std::size_t index) noexcept {
    const auto& node = program.nodes[index];
    MusicDefinitionIdentity identity{FromPackId(node.self.stableId), node.programFingerprint, 0};
    const auto stem = std::lower_bound(program.isolatedStems.begin(), program.isolatedStems.end(), index,
        [](const HkPackBodyMusicIsolatedStemBinding& row, std::size_t key) { return row.node < key; });
    if (stem == program.isolatedStems.end() || stem->node != index) return identity;
    Digest digest("Harken.Music.Stem.1");
    digest(program.isolatedContexts[stem->segmentContext].segmentId, stem->effectiveTimingFingerprint,
           stem->ancestorChain.count);
    for (const auto& id : Slice(program.ancestors, stem->ancestorChain)) digest(id);
    identity.stemFingerprint = digest.Finish();
    return identity;
}

bool BuildMusicProgram(const MusicDefinitions& definitions,
                       std::span<const PlayablePropertyProgramViewV1> properties,
                       MusicProgram* out, Id* relatedId) {
    using Kind = playableproperties::ContentPropertyKindV1;
    MusicProgram program;
    std::map<Id, const PlayablePropertyProgramViewV1*> published;
    for (const auto& property : properties) published.emplace(property.stableId, &property);
    for (const auto& [id, property] : published) {
        if (property->contentPropertyKind == Kind::Layer || property->contentPropertyKind == Kind::Sound)
            continue;
        const auto definition = definitions.find(id);
        if (definition == definitions.end()) {
            *relatedId = id;
            return false;
        }
        AppendDefinition(program, definition->second);
        program.nodes.back().self = Reference(*property);
    }
    SortContexts(program);
    for (auto& child : program.children) {
        const auto id = FromPackId(child.target.stableId);
        const auto target = published.find(id);
        if (target == published.end()) {
            *relatedId = id;
            return false;
        }
        child.target = Reference(*target->second);
    }

    // A parent covers the fingerprints of its children, so children are finished first.
    std::set<Id> pending;
    const auto finish = [&](HkPackBodyMusicNode& node, const auto& self) -> bool {
        if (node.programFingerprint != 0) return true;
        const auto id = FromPackId(node.self.stableId);
        *relatedId = id;
        if (!pending.insert(id).second) return false;
        for (std::uint32_t i = 0; i < node.children.count; ++i) {
            auto& child = program.children[node.children.first + i];
            if (child.target.kind == static_cast<std::uint32_t>(PlayableKindV1::Sound)) continue;
            auto& target = const_cast<HkPackBodyMusicNode&>(*FindMusicNode(program, FromPackId(child.target.stableId)));
            if (!self(target, self)) return false;
            child.expectedMusicFingerprint = target.programFingerprint;
        }
        *relatedId = id;
        node.programFingerprint = ComputeMusicProgramFingerprint(program, node);
        return node.programFingerprint != 0;
    };
    for (auto& node : program.nodes)
        if (!finish(node, finish)) return false;
    *relatedId = {};
    *out = std::move(program);
    return true;
}

bool ValidateMusicPartition(const ContainerWorldInstallViewV1& world) noexcept {
    if (world.sourceBodyVintage != kCurrentWorldBodyVintageV22) return world.musicProgram == nullptr;
    if (world.musicProgram == nullptr || !(world.identity.capabilityMask & kWorldCapabilityMusic) ||
        world.trackScheduleCount || world.segmentScheduleCount || world.containerCount || world.transitionCount)
        return false;
    const auto& program = *world.musicProgram;
    std::size_t next = 0;
    for (std::uint32_t i = 0; i < world.playablePropertyCount; ++i) {
        const auto& property = world.playableProperties[i];
        if (property.contentPropertyKind == playableproperties::ContentPropertyKindV1::Layer ||
            property.contentPropertyKind == playableproperties::ContentPropertyKindV1::Sound) continue;
        const auto* node = FindMusicNode(program, property.stableId);
        if (node == nullptr || !Same(node->self, Reference(property))) return false;
        ++next;
    }
    if (next != program.nodes.size()) return false;
    for (std::size_t i = 0; i < program.nodes.size(); ++i) {
        const auto& node = program.nodes[i];
        if ((i != 0 && !(FromPackId(program.nodes[i - 1].self.stableId) < FromPackId(node.self.stableId))) ||
            node.programFingerprint == 0 ||
            node.programFingerprint != ComputeMusicProgramFingerprint(program, node)) return false;
        for (const auto& child : Slice(program.children, node.children)) {
            const auto* target = FindMusicNode(program, FromPackId(child.target.stableId));
            if (target != nullptr && (FromPackId(target->parent) != FromPackId(node.self.stableId) ||
                                      !Same(target->self, child.target) ||
                                      target->programFingerprint != child.expectedMusicFingerprint)) return false;
        }
    }
    for (std::size_t i = 0; i < program.isolatedContexts.size(); ++i) {
        const auto& context = program.isolatedContexts[i];
        if (context.timingFingerprint != ComputeMusicTimingFingerprint(context) ||
            (i != 0 && !(FromPackId(program.isolatedContexts[i - 1].segmentId) < FromPackId(context.segmentId))))
            return false;
    }
    for (std::size_t i = 0; i < program.isolatedStems.size(); ++i) {
        const auto& stem = program.isolatedStems[i];
        if (stem.node >= program.nodes.size() || stem.segmentContext >= program.isolatedContexts.size() ||
            !Fits(stem.ancestorChain, program.ancestors) || (i != 0 && program.isolatedStems[i - 1].node >= stem.node) ||
            stem.effectiveTimingFingerprint != program.isolatedContexts[stem.segmentContext].timingFingerprint)
            return false;
    }
    return true;
}

bool AppendMusicBody(const MusicProgram& program, std::vector<std::uint8_t>& out) {
    std::uint64_t bytes = sizeof(HkPackBodyMusicHeader);
    std::array<std::uint32_t, kTableCount> counts{};
    std::size_t table = 0;
    if (!VisitTables(program, [&](const auto& rows) {
            if (rows.size() > UINT32_MAX) return false;
            counts[table++] = Size(rows);
            bytes += rows.size() * sizeof(rows.front());
            return true;
        }) || bytes > out.max_size() - out.size()) return false;
    const auto offset = out.size();
    out.resize(offset + static_cast<std::size_t>(bytes));
    auto* cursor = out.data() + offset;
    const auto write = [&](const void* data, std::size_t size) {
        if (size != 0) std::memcpy(cursor, data, size);
        cursor += size;
    };
    const auto features = RequiredFeatures(program);
    write(&bytes, sizeof bytes);
    write(&features, sizeof features);
    write(counts.data(), sizeof counts);
    return VisitTables(program, [&](const auto& rows) {
        write(rows.data(), rows.size() * sizeof(rows.front()));
        return true;
    });
}

bool ReadMusicBody(std::span<const std::uint8_t> bytes, MusicProgram* out, std::size_t* consumed) {
    std::uint64_t size = 0, features = 0;
    std::array<std::uint32_t, kTableCount> counts{};
    if (bytes.size() < sizeof(HkPackBodyMusicHeader)) return false;
    std::memcpy(&size, bytes.data(), sizeof size);
    std::memcpy(&features, bytes.data() + sizeof size, sizeof features);
    std::memcpy(counts.data(), bytes.data() + sizeof size + sizeof features, sizeof counts);
    if (size < sizeof(HkPackBodyMusicHeader) || size > bytes.size()) return false;
    auto remaining = bytes.first(static_cast<std::size_t>(size)).subspan(sizeof(HkPackBodyMusicHeader));
    MusicProgram program;
    std::size_t table = 0;
    if (!VisitTables(program, [&](auto& rows) {
            const auto count = counts[table++];
            if (count > remaining.size() / sizeof(rows.front())) return false;
            rows.resize(count);
            const auto rowBytes = count * sizeof(rows.front());
            if (rowBytes != 0) std::memcpy(rows.data(), remaining.data(), rowBytes);
            remaining = remaining.subspan(rowBytes);
            return true;
        }) || !remaining.empty() || features != RequiredFeatures(program)) return false;
    *consumed = static_cast<std::size_t>(size);
    *out = std::move(program);
    return true;
}

} // namespace harken::studio::build
