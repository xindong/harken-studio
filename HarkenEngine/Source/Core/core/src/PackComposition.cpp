#include "harken/core/LogicAllocCheckpoint.h"
#include <harken/core/BindingTransition.h>
#include "harken/core/PackComposition.h"

#include "harken/core/EngineConfig.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/core/VariableExecutionFingerprint.h"
#include "harken/core/detail/CurrentWorldValidation.h"
#include "harken/core/detail/MusicProgramInstall.h"
#include "harken/core/detail/MusicFingerprint.h"
#include "harken/param/ParamTargetTable.h"
#include "harken/param/VariableService.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <new>
#include <ranges>
#include <set>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace harken {

static bool BuildProgramCapabilitySummariesWithBudget(
    const ContainerWorldInstallViewV1* worlds, std::uint32_t worldCount,
    std::vector<ProgramCapabilitySummaryV1>& out, const detail::PackDecodeBudget& budget,
    bool forceSummary = false) {
    out.clear();
    if (worldCount != 0 && worlds == nullptr) return false;
    bool needsSummary = forceSummary;
    for (std::uint32_t w = 0; w < worldCount; ++w) {
        if (!IsReadablePackBodyVintage(worlds[w].sourceBodyVintage)) return false;
        needsSummary |= worlds[w].sourceBodyVintage == kCurrentWorldBodyVintageV19;
    }
    // A homogeneous legacy installation has no Entry19 dependency to cache.
    if (!needsSummary) return true;
    detail::PackDecodeCharge scratch(budget);
    struct Edge {
        std::size_t child = 0;
        bool initial = true;
    };
    struct Node {
        ProgramCapabilitySummaryV1 summary{};
        std::uint32_t vintage = 0;
        std::vector<Edge> children;
        std::size_t childSlots = 0;
        std::uint8_t state = 0;
        std::uint32_t height = 1;
    };
    std::vector<Node> nodes;
    std::size_t nodeSlots = 0;
    std::unordered_map<VnObjectId, std::size_t> index;
    const auto kindOf = [](playableproperties::ContentPropertyKindV1 kind) {
        using Kind = playableproperties::ContentPropertyKindV1;
        switch (kind) {
        case Kind::Sound: return PlayableKindV1::Sound;
        case Kind::Container: return PlayableKindV1::Container;
        case Kind::Track: return PlayableKindV1::Track;
        case Kind::Segment: return PlayableKindV1::Segment;
        default: return static_cast<PlayableKindV1>(UINT32_MAX);
        }
    };
    for (std::uint32_t w = 0; w < worldCount; ++w) {
        const auto& world = worlds[w];
        if (world.playablePropertyCount != 0 && world.playableProperties == nullptr)
            return false;
        for (std::uint32_t p = 0; p < world.playablePropertyCount; ++p) {
            const auto& property = world.playableProperties[p];
            const auto kind = kindOf(property.contentPropertyKind);
            if (static_cast<std::uint32_t>(kind) > 3) continue;
            if (!index.contains(property.stableId))
                scratch.AddRows<decltype(index)::value_type>(1);
            const auto [it, inserted] = index.emplace(property.stableId, nodes.size());
            if (!inserted) {
                const auto& existing = nodes[it->second];
                if (existing.summary.kind != kind ||
                    existing.summary.semanticFingerprint != property.programSemanticFingerprint ||
                    existing.vintage != world.sourceBodyVintage) return false;
                continue;
            }
            Node node{};
            node.summary = {property.stableId, property.programSemanticFingerprint, kind,
                world.sourceBodyVintage == kCurrentWorldBodyVintageV19
                    ? kProgramCapabilityEntrySchedulingV1 : 0u};
            node.vintage = world.sourceBodyVintage;
            detail::DecodeAppend(nodes, std::move(node), scratch, nodeSlots);
        }
    }
    const auto addEdge = [&](VnObjectId parent, const PlayableRefV1& child,
                             bool initial = true) {
        const auto p = index.find(parent);
        const auto c = index.find(child.stableId);
        if (p == index.end() || c == index.end() ||
            nodes[c->second].summary.kind != child.kind ||
            nodes[c->second].summary.semanticFingerprint !=
                child.expectedProgramSemanticFingerprint) return false;
        auto& parentNode = nodes[p->second];
        detail::DecodeAppend(parentNode.children, Edge{c->second, initial}, scratch, parentNode.childSlots);
        return true;
    };
    for (std::uint32_t w = 0; w < worldCount; ++w) {
        const auto& world = worlds[w];
        if ((world.trackScheduleCount != 0 && world.trackSchedules == nullptr) ||
            (world.segmentScheduleCount != 0 && world.segmentSchedules == nullptr) ||
            (world.containerCount != 0 && world.containers == nullptr)) return false;
        for (std::uint32_t t = 0; t < world.trackScheduleCount; ++t) {
            const auto& track = world.trackSchedules[t];
            if (track.placementCount != 0 && track.placements == nullptr) return false;
            for (std::uint32_t p = 0; p < track.placementCount; ++p)
                if (!addEdge(track.rootDefinition.stableId, track.placements[p].content))
                    return false;
        }
        for (std::uint32_t p = 0; p < world.segmentScheduleCount; ++p) {
            const auto& segment = world.segmentSchedules[p];
            if (segment.trackRefCount != 0 && segment.trackRefs == nullptr) return false;
            for (std::uint32_t t = 0; t < segment.trackRefCount; ++t)
                if (!addEdge(segment.rootDefinition.stableId, segment.trackRefs[t].trackDefinition))
                    return false;
        }
        for (std::uint32_t c = 0; c < world.containerCount; ++c) {
            const auto& container = world.containers[c];
            if (container.childCount != 0 && container.children == nullptr) return false;
            const bool fixedQueueEntry = container.mode == ContainerModeV1::SequenceQueue &&
                                         container.resumePosition == 0;
            std::uint32_t entryIndex = 0;
            if (fixedQueueEntry) {
                std::array<std::uint32_t, kHardContainerChildCapacity> scratchIndices;
                const auto order = detail::SequenceQueueChildIndices(container, scratchIndices);
                if (container.initialSequenceCursor >= order.size()) return false;
                entryIndex = order[container.initialSequenceCursor];
            }
            detail::PackDecodeCharge gridScratch(budget);
            std::unordered_set<std::uint32_t> gridChildren;
            const auto addGridChild = [&](std::uint32_t ordinal) {
                if (!gridChildren.contains(ordinal)) gridScratch.AddRows<std::uint32_t>(1);
                gridChildren.insert(ordinal);
            };
            if (container.mode == ContainerModeV1::VariableControl) {
                if ((container.discreteRowCount != 0 && container.discreteRows == nullptr) ||
                    (container.continuousRowCount != 0 && container.continuousRows == nullptr))
                    return false;
                for (std::uint32_t row = 0; row < container.discreteRowCount; ++row)
                    addGridChild(container.discreteRows[row].childStableOrdinal);
                for (std::uint32_t row = 0; row < container.continuousRowCount; ++row)
                    addGridChild(container.continuousRows[row].childStableOrdinal);
            }
            for (std::uint32_t child = 0; child < container.childCount; ++child) {
                const auto& row = container.children[child];
                const bool initial = fixedQueueEntry
                    ? child == entryIndex
                    : container.mode == ContainerModeV1::VariableControl
                        ? gridChildren.contains(row.stableChildOrdinal)
                        : container.mode != ContainerModeV1::Random ||
                          container.randomDiscipline != RandomDisciplineV1::Draw ||
                          row.frequencyWeight != 0;
                if (!addEdge(container.containerStableId, row.playable, initial))
                    return false;
            }
        }
    }
    const auto visit = [&](auto&& self, std::size_t n, std::uint32_t depth) -> bool {
        auto& node = nodes[n];
        if (node.state == 1 || depth > 64) return false;
        if (node.state == 2) return true;
        node.state = 1;
        for (const auto& edge : node.children) {
            if (!self(self, edge.child, depth + 1)) return false;
            node.height = std::max(node.height, nodes[edge.child].height + 1);
            if (node.height > 64) return false;
            if (edge.initial)
                node.summary.initialClosureCapabilities |=
                    nodes[edge.child].summary.initialClosureCapabilities;
        }
        node.state = 2;
        return true;
    };
    for (std::size_t n = 0; n < nodes.size(); ++n)
        if (!visit(visit, n, 1)) return false;
    std::vector<ProgramCapabilitySummaryV1> summaries;
    summaries.reserve(nodes.size());
    for (const auto& node : nodes) summaries.push_back(node.summary);
    std::sort(summaries.begin(), summaries.end(), [](const auto& a, const auto& b) {
        return std::pair(a.kind, a.stableId) < std::pair(b.kind, b.stableId);
    });
    out.swap(summaries);
    return true;
}

bool BuildProgramCapabilitySummariesV1(
    const ContainerWorldInstallViewV1* worlds, std::uint32_t worldCount,
    std::vector<ProgramCapabilitySummaryV1>& out) {
    return BuildProgramCapabilitySummariesWithBudget(worlds, worldCount, out, {});
}

namespace {

constexpr std::uint64_t kIndexEntryBytes = 16 + 8 + 4 + 4;
std::atomic<std::uint64_t> nextOriginalPackIncarnation{1};
std::uint64_t IssueOriginalPackIncarnation() noexcept {
    auto next = nextOriginalPackIncarnation.load(std::memory_order_relaxed);
    while (next != 0) {
        const auto following = next == UINT64_MAX ? 0 : next + 1u;
        if (nextOriginalPackIncarnation.compare_exchange_weak(next, following,
                std::memory_order_relaxed)) return next;
    }
    return 0;
}

std::uint64_t ProviderClosureFingerprint(const PackComposition::PublishedOwner& owner,
    const detail::PackDecodeBudget& budget) {
    detail::PackDecodeCharge scratch(budget);
    using Revision = std::pair<std::uint64_t, std::uint64_t>;
    std::vector<Revision> required;
    std::size_t slots = 0;
    detail::DecodeAppend(required, Revision{owner.packStableId, owner.contentRevision}, scratch, slots);
    for (const auto& edge : owner.dependencyEdges) {
        if (edge.required01 != 0)
            detail::DecodeAppend(required, Revision{edge.prerequisitePackStableId,
                                  edge.expectedPrerequisiteContentRevision}, scratch, slots);
    }
    std::sort(required.begin(), required.end());
    required.erase(std::unique(required.begin(), required.end()), required.end());
    std::uint64_t hash = Fnv1a64(nullptr, 0);
    for (const auto& [id, revision] : required) {
        std::uint8_t bytes[16];
        StoreLE64(bytes, id);
        StoreLE64(bytes + 8, revision);
        hash = Fnv1a64(bytes, sizeof(bytes), hash);
    }
    return hash;
}

const PackComposition::IdentityIndexEntry* BinaryFind(
    const std::vector<PackComposition::IdentityIndexEntry>& index,
    VnObjectId stableId) noexcept {
    std::size_t lo = 0;
    std::size_t hi = index.size();
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2;
        const VnObjectId midId = index[mid].stableId;
        if (midId < stableId) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo < index.size() && index[lo].stableId == stableId
               ? &index[lo]
               : nullptr;
}

template <typename Predicate>
const PackComposition::IdentityIndexEntry* FindIdentityProvider(
    const PackComposition::PublishedView& published, VnObjectId stableId,
    Predicate acceptsSlot) noexcept {
    const auto* first = BinaryFind(published.index, stableId);
    if (first == nullptr) {
        return nullptr;
    }
    const auto* end = published.index.data() + published.index.size();
    for (const auto* hit = first; hit != end && hit->stableId == stableId; ++hit) {
        if (acceptsSlot(hit->packSlot)) {
            return hit;
        }
    }
    return nullptr;
}

const PackComposition::IdentityIndexEntry* FindIdentityInClosure(
    const PackComposition::PublishedView& published,
    const std::vector<std::uint8_t>& member,
    VnObjectId stableId) noexcept {
    return FindIdentityProvider(published, stableId, [&](std::uint32_t slot) {
        return slot < member.size() && member[slot] != 0;
    });
}

bool SameRef(const PlayableRefV1& a, const PlayableRefV1& b) noexcept {
    return a.kind == b.kind && a.stableId == b.stableId &&
           a.expectedProgramSemanticFingerprint ==
               b.expectedProgramSemanticFingerprint &&
           a.contentRevision == b.contentRevision &&
           a.routeStableId == b.routeStableId &&
           a.compatibilityFingerprint == b.compatibilityFingerprint;
}

bool PointerCountOk(std::uint32_t count, const void* pointer) noexcept {
    return count == 0 || pointer != nullptr;
}

const PlayablePropertyProgramViewV1* FindPlayableProperty(
    const ContainerWorldInstallViewV1& view,
    playableproperties::ContentPropertyKindV1 kind,
    VnObjectId stableId) noexcept {
    if (!PointerCountOk(view.playablePropertyCount, view.playableProperties) ||
        view.playablePropertyCount == 0) {
        return nullptr;
    }
    const auto key = std::pair(static_cast<std::uint32_t>(kind), stableId);
    const auto* begin = view.playableProperties;
    const auto* end = begin + view.playablePropertyCount;
    const auto* found = std::lower_bound(
        begin, end, key,
        [](const PlayablePropertyProgramViewV1& row,
           const std::pair<std::uint32_t, VnObjectId>& candidate) {
            return std::pair(static_cast<std::uint32_t>(row.contentPropertyKind),
                             row.stableId) < candidate;
        });
    if (found == end || found->contentPropertyKind != kind ||
        found->stableId != stableId) {
        return nullptr;
    }
    return found;
}

const ContainerProgramViewV3* FindContainerProgram(
    const ContainerWorldInstallViewV1& view, VnObjectId stableId) noexcept {
    if (!PointerCountOk(view.containerCount, view.containers) ||
        view.containerCount == 0) {
        return nullptr;
    }
    const auto* begin = view.containers;
    const auto* end = begin + view.containerCount;
    const auto* found = std::lower_bound(
        begin, end, stableId,
        [](const ContainerProgramViewV3& row, VnObjectId id) {
            return row.containerStableId < id;
        });
    if (found == end || found->containerStableId != stableId) {
        return nullptr;
    }
    return found;
}

const TrackScheduleProgramViewV1* FindTrackSchedule(
    const ContainerWorldInstallViewV1& view, VnObjectId stableId) noexcept {
    if (!PointerCountOk(view.trackScheduleCount, view.trackSchedules) ||
        view.trackScheduleCount == 0) {
        return nullptr;
    }
    const auto* begin = view.trackSchedules;
    const auto* end = begin + view.trackScheduleCount;
    const auto* found = std::lower_bound(
        begin, end, stableId,
        [](const TrackScheduleProgramViewV1& row, VnObjectId id) {
            return row.rootDefinition.stableId < id;
        });
    if (found == end || found->rootDefinition.stableId != stableId) {
        return nullptr;
    }
    return found;
}

const SegmentScheduleProgramViewV1* FindSegmentSchedule(
    const ContainerWorldInstallViewV1& view, VnObjectId stableId) noexcept {
    if (!PointerCountOk(view.segmentScheduleCount, view.segmentSchedules) ||
        view.segmentScheduleCount == 0) {
        return nullptr;
    }
    const auto* begin = view.segmentSchedules;
    const auto* end = begin + view.segmentScheduleCount;
    const auto* found = std::lower_bound(
        begin, end, stableId,
        [](const SegmentScheduleProgramViewV1& row, VnObjectId id) {
            return row.rootDefinition.stableId < id;
        });
    if (found == end || found->rootDefinition.stableId != stableId) {
        return nullptr;
    }
    return found;
}

std::uint32_t CountPropertiesOfKind(
    const ContainerWorldInstallViewV1& view,
    playableproperties::ContentPropertyKindV1 kind) noexcept {
    std::uint32_t count = 0;
    for (std::uint32_t i = 0; i < view.playablePropertyCount; ++i) {
        if (view.playableProperties[i].contentPropertyKind == kind) {
            ++count;
        }
    }
    return count;
}

std::uint32_t CountOccurrencesForParent(
    const ContainerWorldInstallViewV1& view,
    playableproperties::ContentPropertyKindV1 parentKind,
    VnObjectId parentStableId) noexcept {
    std::uint32_t count = 0;
    for (std::uint32_t i = 0; i < view.playableOccurrenceCount; ++i) {
        const PlayableOccurrencePropertyViewV1& row = view.playableOccurrences[i];
        if (row.parentKind == parentKind && row.parentStableId == parentStableId) {
            ++count;
        }
    }
    return count;
}

const PlayableOccurrencePropertyViewV1* FindOccurrence(
    const ContainerWorldInstallViewV1& view,
    playableproperties::ContentPropertyKindV1 parentKind,
    VnObjectId parentStableId, std::uint32_t ordinal) noexcept {
    if (!PointerCountOk(view.playableOccurrenceCount, view.playableOccurrences) ||
        view.playableOccurrenceCount == 0) {
        return nullptr;
    }
    for (std::uint32_t i = 0; i < view.playableOccurrenceCount; ++i) {
        const PlayableOccurrencePropertyViewV1& row = view.playableOccurrences[i];
        if (row.parentKind == parentKind && row.parentStableId == parentStableId &&
            row.stableOccurrenceOrdinal == ordinal) {
            return &row;
        }
    }
    return nullptr;
}

bool ScheduleRootMatchesProperty(
    const PlayableRefV1& root,
    const PlayablePropertyProgramViewV1& property) noexcept {
    return root.stableId == property.stableId &&
           root.expectedProgramSemanticFingerprint ==
               property.programSemanticFingerprint &&
           root.contentRevision == property.contentRevision &&
           root.routeStableId == property.routeStableId &&
           root.compatibilityFingerprint == property.compatibilityFingerprint;
}

PlayableRefV1 RefFromProperty(
    const PlayablePropertyProgramViewV1& property) noexcept {
    PlayableRefV1 ref{};
    ref.kind = static_cast<PlayableKindV1>(
        static_cast<std::uint32_t>(property.contentPropertyKind) - 1u);
    ref.stableId = property.stableId;
    ref.expectedProgramSemanticFingerprint =
        property.programSemanticFingerprint;
    ref.contentRevision = property.contentRevision;
    ref.routeStableId = property.routeStableId;
    ref.compatibilityFingerprint = property.compatibilityFingerprint;
    return ref;
}

bool CompanionTablesSorted(const ContainerWorldInstallViewV1& view) noexcept {
    if (!PointerCountOk(view.playablePropertyCount, view.playableProperties) ||
        !PointerCountOk(view.containerCount, view.containers) ||
        !PointerCountOk(view.trackScheduleCount, view.trackSchedules) ||
        !PointerCountOk(view.segmentScheduleCount, view.segmentSchedules) ||
        !PointerCountOk(view.playableOccurrenceCount, view.playableOccurrences) ||
        !PointerCountOk(view.transitionCount, view.transitions)) {
        return false;
    }
    for (std::uint32_t i = 1; i < view.playablePropertyCount; ++i) {
        const auto& prev = view.playableProperties[i - 1];
        const auto& cur = view.playableProperties[i];
        if (std::pair(static_cast<std::uint32_t>(prev.contentPropertyKind),
                      prev.stableId) >=
            std::pair(static_cast<std::uint32_t>(cur.contentPropertyKind),
                      cur.stableId)) {
            return false;
        }
    }
    for (std::uint32_t i = 1; i < view.containerCount; ++i) {
        if (view.containers[i - 1].containerStableId >=
            view.containers[i].containerStableId) {
            return false;
        }
    }
    for (std::uint32_t i = 1; i < view.trackScheduleCount; ++i) {
        if (view.trackSchedules[i - 1].rootDefinition.stableId >=
            view.trackSchedules[i].rootDefinition.stableId) {
            return false;
        }
    }
    for (std::uint32_t i = 1; i < view.segmentScheduleCount; ++i) {
        if (view.segmentSchedules[i - 1].rootDefinition.stableId >=
            view.segmentSchedules[i].rootDefinition.stableId) {
            return false;
        }
    }
    for (std::uint32_t i = 1; i < view.playableOccurrenceCount; ++i) {
        const auto& prev = view.playableOccurrences[i - 1];
        const auto& cur = view.playableOccurrences[i];
        if (std::pair(static_cast<std::uint32_t>(prev.parentKind),
                      prev.parentStableId) >
                std::pair(static_cast<std::uint32_t>(cur.parentKind),
                          cur.parentStableId) ||
            (prev.parentKind == cur.parentKind &&
             prev.parentStableId == cur.parentStableId &&
             prev.stableOccurrenceOrdinal >= cur.stableOccurrenceOrdinal)) {
            return false;
        }
    }
    for (std::uint32_t i = 1; i < view.transitionCount; ++i) {
        if (view.transitions[i - 1].ownerContainerStableId >=
            view.transitions[i].ownerContainerStableId) {
            return false;
        }
    }
    return true;
}

bool IdentityOwnedInSlot(const PackComposition::PublishedView& published,
                         std::uint32_t slot, VnObjectId stableId) noexcept {
    const PackComposition::IdentityIndexEntry* hit =
        FindIdentityProvider(published, stableId,
                             [slot](std::uint32_t candidate) { return candidate == slot; });
    return hit != nullptr;
}

bool TransitionEndpointIsDirectChild(const ContainerProgramViewV3& container,
                                     const PlayableRefV1& endpoint) noexcept {
    if (!PointerCountOk(container.childCount, container.children)) {
        return false;
    }
    for (std::uint32_t i = 0; i < container.childCount; ++i) {
        if (SameRef(container.children[i].playable, endpoint)) {
            return true;
        }
    }
    return false;
}

enum class BoundedTraversalStatus : std::uint8_t {
    Valid = 0,
    Invalid = 1,
    Exceeded = 2,
};

struct TraversalPathNode {
    const TraversalPathNode* parent;
    VnObjectId stableId;
};

using BoundedLeafCounts = std::map<
    std::tuple<VnObjectId, std::uint32_t, std::uint32_t>, std::uint32_t>;

const PackComposition::PublishedOwner* ResolvePlayableOwner(
    const PackComposition::PublishedView& published,
    const std::vector<std::uint8_t>& member,
    const PlayableRefV1& endpoint) noexcept {
    if (static_cast<std::uint32_t>(endpoint.kind) >
        static_cast<std::uint32_t>(PlayableKindV1::Segment)) {
        return nullptr;
    }
    const PackComposition::IdentityIndexEntry* hit =
        FindIdentityInClosure(published, member, endpoint.stableId);
    if (hit == nullptr || hit->identityClass != kInitCatalogIdentityClassPlayable ||
        hit->packSlot >= member.size() || member[hit->packSlot] == 0 ||
        hit->packSlot >= published.owners.size()) {
        return nullptr;
    }
    const PackComposition::PublishedOwner& owner =
        published.owners[hit->packSlot];
    if (owner.readiness != PackOwnerReadiness::Active ||
        owner.view.playableProperties == nullptr ||
        hit->localRow >= owner.view.playablePropertyCount) {
        return nullptr;
    }
    const PlayablePropertyProgramViewV1& property =
        owner.view.playableProperties[hit->localRow];
    const auto expectedKind =
        static_cast<playableproperties::ContentPropertyKindV1>(
            static_cast<std::uint32_t>(endpoint.kind) + 1u);
    if (property.contentPropertyKind != expectedKind ||
        !SameRef(endpoint, RefFromProperty(property))) {
        return nullptr;
    }
    return &owner;
}

BoundedTraversalStatus CountBoundedLeaves(
    const PackComposition::PublishedView& published,
    const std::vector<std::uint8_t>& member, const PlayableRefV1& endpoint,
    std::uint32_t containerDepth, std::uint32_t scheduleDepth,
    std::uint32_t* leafCount,
    std::uint32_t maxKnownScheduleLeaves,
    std::uint32_t maxContainerDepth,
    std::uint32_t maxTrackSegmentScheduleDepth,
    const TraversalPathNode* path, BoundedLeafCounts& leafCounts, detail::PackDecodeCharge& leafCharge) {
    if (leafCount == nullptr) {
        return BoundedTraversalStatus::Invalid;
    }
    *leafCount = 0;
    for (const auto* ancestor = path; ancestor != nullptr;
         ancestor = ancestor->parent) {
        if (ancestor->stableId == endpoint.stableId) {
            return BoundedTraversalStatus::Invalid;
        }
    }
    if (maxKnownScheduleLeaves == 0) {
        return BoundedTraversalStatus::Exceeded;
    }
    if (endpoint.kind == PlayableKindV1::Container &&
        (containerDepth == 0 || containerDepth > maxContainerDepth)) {
        return BoundedTraversalStatus::Exceeded;
    }
    if ((endpoint.kind == PlayableKindV1::Track ||
         endpoint.kind == PlayableKindV1::Segment) &&
        (scheduleDepth == 0 || scheduleDepth > maxTrackSegmentScheduleDepth)) {
        return BoundedTraversalStatus::Exceeded;
    }
    // Each node lives in its depth-bounded call frame; cycle checks allocate
    // nothing even when Container and Track/Segment levels are interleaved.
    const TraversalPathNode currentPath{path, endpoint.stableId};
    const PackComposition::PublishedOwner* owner =
        ResolvePlayableOwner(published, member, endpoint);
    if (owner == nullptr) {
        return BoundedTraversalStatus::Invalid;
    }
    const auto cacheKey = std::make_tuple(endpoint.stableId, containerDepth, scheduleDepth);
    if (const auto cached = leafCounts.find(cacheKey); cached != leafCounts.end()) {
        *leafCount = cached->second;
        return BoundedTraversalStatus::Valid;
    }
    const auto finish = [&]() {
        if (!leafCounts.contains(cacheKey)) leafCharge.AddRows<BoundedLeafCounts::value_type>(1);
        leafCounts.emplace(cacheKey, *leafCount);
        return BoundedTraversalStatus::Valid;
    };
    const ContainerWorldInstallViewV1& view = owner->view;
    if (endpoint.kind == PlayableKindV1::Sound) {
        *leafCount = 1;
        return finish();
    }
    if (endpoint.kind == PlayableKindV1::Container) {
        const ContainerProgramViewV3* container =
            FindContainerProgram(view, endpoint.stableId);
        if (container == nullptr ||
            container->programSemanticFingerprint !=
                endpoint.expectedProgramSemanticFingerprint ||
            !PointerCountOk(container->childCount, container->children) ||
            !PointerCountOk(container->discreteRowCount, container->discreteRows) ||
            !PointerCountOk(container->continuousRowCount, container->continuousRows) ||
            static_cast<std::uint32_t>(container->mode) >
                static_cast<std::uint32_t>(ContainerModeV1::VariableControl)) {
            return BoundedTraversalStatus::Invalid;
        }
        detail::PackDecodeCharge candidateCharge(leafCharge.Budget());
        std::map<std::uint32_t, std::uint32_t> candidateLeaves;
        for (std::uint32_t i = 0; i < container->childCount; ++i) {
            const PlayableRefV1& childRef = container->children[i].playable;
            const std::uint32_t childContainerDepth =
                childRef.kind == PlayableKindV1::Container
                    ? (containerDepth == UINT32_MAX ? UINT32_MAX
                                                    : containerDepth + 1u)
                    : containerDepth;
            const std::uint32_t childScheduleDepth =
                (childRef.kind == PlayableKindV1::Track ||
                 childRef.kind == PlayableKindV1::Segment)
                    ? (scheduleDepth == UINT32_MAX ? UINT32_MAX
                                                   : scheduleDepth + 1u)
                    : scheduleDepth;
            std::uint32_t childLeaves = 0;
            const BoundedTraversalStatus child = CountBoundedLeaves(
                published, member, childRef, childContainerDepth,
                childScheduleDepth, &childLeaves,
                maxKnownScheduleLeaves, maxContainerDepth,
                maxTrackSegmentScheduleDepth, &currentPath, leafCounts, leafCharge);
            if (child != BoundedTraversalStatus::Valid) {
                return child;
            }
            if (container->mode == ContainerModeV1::VariableControl) {
                if (!candidateLeaves.contains(container->children[i].stableChildOrdinal))
                    candidateCharge.AddRows<decltype(candidateLeaves)::value_type>(1);
                candidateLeaves.emplace(container->children[i].stableChildOrdinal, childLeaves);
            }
            else
                *leafCount = std::max(*leafCount, childLeaves);
        }
        if (container->mode == ContainerModeV1::VariableControl) {
            for (std::uint32_t i = 0; i < container->discreteRowCount; ++i) {
                const auto found = candidateLeaves.find(container->discreteRows[i].childStableOrdinal);
                if (found == candidateLeaves.end()) return BoundedTraversalStatus::Invalid;
                *leafCount = std::max(*leafCount, found->second);
            }
            detail::PackDecodeCharge continuousCharge(leafCharge.Budget());
            std::set<std::uint32_t> continuousChildren;
            for (std::uint32_t i = 0; i < container->continuousRowCount; ++i) {
                const auto ordinal = container->continuousRows[i].childStableOrdinal;
                const auto found = candidateLeaves.find(ordinal);
                if (found == candidateLeaves.end()) return BoundedTraversalStatus::Invalid;
                if (continuousChildren.contains(ordinal)) continue;
                continuousCharge.AddRows<std::uint32_t>(1);
                continuousChildren.insert(ordinal);
                if (found->second > maxKnownScheduleLeaves - *leafCount)
                    return BoundedTraversalStatus::Exceeded;
                *leafCount += found->second;
            }
        }
        // Empty subgraphs are bounded zero work, matching runtime ZeroWork.
        return finish();
    }
    if (endpoint.kind == PlayableKindV1::Track) {
        const TrackScheduleProgramViewV1* schedule =
            FindTrackSchedule(view, endpoint.stableId);
        if (schedule == nullptr ||
            !SameRef(schedule->rootDefinition, endpoint) ||
            !PointerCountOk(schedule->placementCount, schedule->placements)) {
            return BoundedTraversalStatus::Invalid;
        }
        for (std::uint32_t i = 0; i < schedule->placementCount; ++i) {
            const PlayableRefV1& childRef = schedule->placements[i].content;
            const std::uint32_t childContainerDepth =
                childRef.kind == PlayableKindV1::Container
                    ? (containerDepth == UINT32_MAX ? UINT32_MAX
                                                    : containerDepth + 1u)
                    : containerDepth;
            const std::uint32_t childScheduleDepth =
                (childRef.kind == PlayableKindV1::Track ||
                 childRef.kind == PlayableKindV1::Segment)
                    ? (scheduleDepth == UINT32_MAX ? UINT32_MAX
                                                   : scheduleDepth + 1u)
                    : scheduleDepth;
            std::uint32_t childLeaves = 0;
            const BoundedTraversalStatus child = CountBoundedLeaves(
                published, member, childRef, childContainerDepth,
                childScheduleDepth, &childLeaves,
                maxKnownScheduleLeaves, maxContainerDepth,
                maxTrackSegmentScheduleDepth, &currentPath, leafCounts, leafCharge);
            if (child != BoundedTraversalStatus::Valid) {
                return child;
            }
            if (childLeaves > maxKnownScheduleLeaves - *leafCount)
                return BoundedTraversalStatus::Exceeded;
            *leafCount += childLeaves;
        }
        // Empty subgraphs are bounded zero work, matching runtime ZeroWork.
        return finish();
    }
    const SegmentScheduleProgramViewV1* schedule =
        FindSegmentSchedule(view, endpoint.stableId);
    if (schedule == nullptr || !SameRef(schedule->rootDefinition, endpoint) ||
        !PointerCountOk(schedule->trackRefCount, schedule->trackRefs)) {
        return BoundedTraversalStatus::Invalid;
    }
    for (std::uint32_t i = 0; i < schedule->trackRefCount; ++i) {
        const PlayableRefV1& childRef = schedule->trackRefs[i].trackDefinition;
        const std::uint32_t childContainerDepth =
            childRef.kind == PlayableKindV1::Container
                ? (containerDepth == UINT32_MAX ? UINT32_MAX
                                                : containerDepth + 1u)
                : containerDepth;
        const std::uint32_t childScheduleDepth =
            (childRef.kind == PlayableKindV1::Track ||
             childRef.kind == PlayableKindV1::Segment)
                ? (scheduleDepth == UINT32_MAX ? UINT32_MAX
                                               : scheduleDepth + 1u)
                : scheduleDepth;
        std::uint32_t childLeaves = 0;
        const BoundedTraversalStatus child = CountBoundedLeaves(
            published, member, childRef, childContainerDepth,
            childScheduleDepth, &childLeaves,
            maxKnownScheduleLeaves, maxContainerDepth,
            maxTrackSegmentScheduleDepth, &currentPath, leafCounts, leafCharge);
        if (child != BoundedTraversalStatus::Valid) {
            return child;
        }
        if (childLeaves > maxKnownScheduleLeaves - *leafCount)
            return BoundedTraversalStatus::Exceeded;
        *leafCount += childLeaves;
    }
    // Empty subgraphs are bounded zero work, matching runtime ZeroWork.
    return finish();
}

BoundedTraversalStatus EndpointHasBoundedVoices(
    const PackComposition::PublishedView& published,
    const std::vector<std::uint8_t>& member,
    const ContainerWorldInstallViewV1& rootView,
    const PlayableRefV1& endpoint, BoundedLeafCounts& leafCounts, detail::PackDecodeCharge& leafCharge) {
    std::uint32_t leafCount = 0;
    const std::uint32_t containerDepth =
        endpoint.kind == PlayableKindV1::Container ? 1u : 0u;
    const std::uint32_t scheduleDepth =
        (endpoint.kind == PlayableKindV1::Track ||
         endpoint.kind == PlayableKindV1::Segment)
            ? 1u
            : 0u;
    return CountBoundedLeaves(
        published, member, endpoint, containerDepth, scheduleDepth, &leafCount,
        rootView.capacity.maxKnownScheduleLeaves,
        rootView.capacity.maxContainerDepth,
        rootView.capacity.maxTrackSegmentScheduleDepth, nullptr, leafCounts, leafCharge);
}

VnResult ValidateNonAnyEndpoint(
    const ContainerProgramViewV3& container, std::uint8_t any,
    const PlayableRefV1& endpoint) noexcept {
    if (any != 0) {
        return VN_OK;
    }
    return TransitionEndpointIsDirectChild(container, endpoint) ? VN_OK
                                                                : VN_BAD_PACK;
}

VnResult ValidateContainerCompanions(
    const ContainerWorldInstallViewV1& view) noexcept {
    if (CountPropertiesOfKind(
            view, playableproperties::ContentPropertyKindV1::Container) !=
        view.containerCount) {
        return VN_BAD_PACK;
    }
    for (std::uint32_t i = 0; i < view.containerCount; ++i) {
        const ContainerProgramViewV3& program = view.containers[i];
        const PlayablePropertyProgramViewV1* property = FindPlayableProperty(
            view, playableproperties::ContentPropertyKindV1::Container,
            program.containerStableId);
        if (property == nullptr || property->programSemanticFingerprint !=
                                       program.programSemanticFingerprint) {
            return VN_BAD_PACK;
        }
    }
    for (std::uint32_t i = 0; i < view.playablePropertyCount; ++i) {
        const PlayablePropertyProgramViewV1& property =
            view.playableProperties[i];
        if (property.contentPropertyKind !=
            playableproperties::ContentPropertyKindV1::Container) {
            continue;
        }
        const ContainerProgramViewV3* program =
            FindContainerProgram(view, property.stableId);
        if (program == nullptr || program->programSemanticFingerprint !=
                                      property.programSemanticFingerprint) {
            return VN_BAD_PACK;
        }
    }
    return VN_OK;
}

VnResult ValidateScheduleCompanions(
    const ContainerWorldInstallViewV1& view) noexcept {
    if (CountPropertiesOfKind(
            view, playableproperties::ContentPropertyKindV1::Track) !=
            view.trackScheduleCount ||
        CountPropertiesOfKind(
            view, playableproperties::ContentPropertyKindV1::Segment) !=
            view.segmentScheduleCount) {
        return VN_BAD_PACK;
    }
    for (std::uint32_t i = 0; i < view.trackScheduleCount; ++i) {
        const TrackScheduleProgramViewV1& schedule = view.trackSchedules[i];
        if (schedule.rootDefinition.kind != PlayableKindV1::Track) {
            return VN_BAD_PACK;
        }
        const PlayablePropertyProgramViewV1* property = FindPlayableProperty(
            view, playableproperties::ContentPropertyKindV1::Track,
            schedule.rootDefinition.stableId);
        if (property == nullptr ||
            !ScheduleRootMatchesProperty(schedule.rootDefinition, *property)) {
            return VN_BAD_PACK;
        }
    }
    for (std::uint32_t i = 0; i < view.segmentScheduleCount; ++i) {
        const SegmentScheduleProgramViewV1& schedule = view.segmentSchedules[i];
        if (schedule.rootDefinition.kind != PlayableKindV1::Segment) {
            return VN_BAD_PACK;
        }
        const PlayablePropertyProgramViewV1* property = FindPlayableProperty(
            view, playableproperties::ContentPropertyKindV1::Segment,
            schedule.rootDefinition.stableId);
        if (property == nullptr ||
            !ScheduleRootMatchesProperty(schedule.rootDefinition, *property)) {
            return VN_BAD_PACK;
        }
    }
    for (std::uint32_t i = 0; i < view.playablePropertyCount; ++i) {
        const PlayablePropertyProgramViewV1& property =
            view.playableProperties[i];
        if (property.contentPropertyKind ==
            playableproperties::ContentPropertyKindV1::Track) {
            const TrackScheduleProgramViewV1* schedule =
                FindTrackSchedule(view, property.stableId);
            if (schedule == nullptr ||
                !ScheduleRootMatchesProperty(schedule->rootDefinition,
                                             property)) {
                return VN_BAD_PACK;
            }
        } else if (property.contentPropertyKind ==
                   playableproperties::ContentPropertyKindV1::Segment) {
            const SegmentScheduleProgramViewV1* schedule =
                FindSegmentSchedule(view, property.stableId);
            if (schedule == nullptr ||
                !ScheduleRootMatchesProperty(schedule->rootDefinition,
                                             property)) {
                return VN_BAD_PACK;
            }
        }
    }
    return VN_OK;
}

VnResult ValidateOccurrences(
    const PackComposition::PublishedView& published, std::uint32_t slot,
    const ContainerWorldInstallViewV1& view) noexcept {
    for (std::uint32_t i = 0; i < view.playableOccurrenceCount; ++i) {
        const PlayableOccurrencePropertyViewV1& row =
            view.playableOccurrences[i];
        const PlayablePropertyProgramViewV1* parent =
            FindPlayableProperty(view, row.parentKind, row.parentStableId);
        if (parent == nullptr || parent->programSemanticFingerprint !=
                                     row.parentProgramSemanticFingerprint) {
            return VN_BAD_PACK;
        }
        if (!IdentityOwnedInSlot(published, slot, row.childPlayable.stableId)) {
            continue;
        }
        const PackComposition::IdentityIndexEntry* hit =
            FindIdentityProvider(published, row.childPlayable.stableId,
                [slot](std::uint32_t candidate) { return candidate == slot; });
        if (hit == nullptr ||
            hit->identityClass != kInitCatalogIdentityClassPlayable ||
            hit->localRow >= view.playablePropertyCount ||
            view.playableProperties == nullptr) {
            return VN_BAD_PACK;
        }
        const PlayablePropertyProgramViewV1& child =
            view.playableProperties[hit->localRow];
        if (child.stableId != row.childPlayable.stableId ||
            !SameRef(row.childPlayable, RefFromProperty(child))) {
            return VN_BAD_PACK;
        }
    }
    for (std::uint32_t i = 0; i < view.containerCount; ++i) {
        const ContainerProgramViewV3& program = view.containers[i];
        if (CountOccurrencesForParent(
                view, playableproperties::ContentPropertyKindV1::Container,
                program.containerStableId) != program.childCount) {
            return VN_BAD_PACK;
        }
        if (!PointerCountOk(program.childCount, program.children)) {
            return VN_BAD_PACK;
        }
        for (std::uint32_t c = 0; c < program.childCount; ++c) {
            const PlayableOccurrencePropertyViewV1* occurrence = FindOccurrence(
                view, playableproperties::ContentPropertyKindV1::Container,
                program.containerStableId, program.children[c].stableChildOrdinal);
            if (occurrence == nullptr ||
                !SameRef(occurrence->childPlayable, program.children[c].playable)) {
                return VN_BAD_PACK;
            }
        }
    }
    for (std::uint32_t i = 0; i < view.trackScheduleCount; ++i) {
        const TrackScheduleProgramViewV1& schedule = view.trackSchedules[i];
        if (CountOccurrencesForParent(
                view, playableproperties::ContentPropertyKindV1::Track,
                schedule.rootDefinition.stableId) != schedule.placementCount) {
            return VN_BAD_PACK;
        }
        if (!PointerCountOk(schedule.placementCount, schedule.placements)) {
            return VN_BAD_PACK;
        }
        for (std::uint32_t p = 0; p < schedule.placementCount; ++p) {
            const PlayableOccurrencePropertyViewV1* occurrence = FindOccurrence(
                view, playableproperties::ContentPropertyKindV1::Track,
                schedule.rootDefinition.stableId,
                schedule.placements[p].stableOccurrenceOrdinal);
            if (occurrence == nullptr ||
                !SameRef(occurrence->childPlayable,
                         schedule.placements[p].content)) {
                return VN_BAD_PACK;
            }
        }
    }
    return VN_OK;
}

VnResult ValidateTransitions(
    const PackComposition::PublishedView& published, std::uint32_t slot,
    const ContainerWorldInstallViewV1& view, const std::vector<std::uint8_t>& member) noexcept {
    for (std::uint32_t i = 0; i < view.transitionCount; ++i) {
        const TransitionProgramViewV1& transition = view.transitions[i];
        const ContainerProgramViewV3* container =
            FindContainerProgram(view, transition.ownerContainerStableId);
        if (container == nullptr || container->transitionProgramIndex != i) {
            return VN_BAD_PACK;
        }
        const TransitionProgramClassV1 classification =
            ClassifyTransitionProgramV1(transition);
        if (classification == TransitionProgramClassV1::Invalid) {
            return VN_BAD_PACK;
        }
        if (classification == TransitionProgramClassV1::Advanced &&
            !SupportsNativeMusicTransitionProgramV1(transition, *container)) return VN_CAPABILITY_UNAVAILABLE;
        if (container->childCount > view.capacity.maxChildrenPerContainer ||
            container->discreteRowCount > view.capacity.maxDiscreteRows)
            return VN_PACK_RESIDENT_CAPACITY;
        if (!PointerCountOk(container->discreteRowCount, container->discreteRows))
            return VN_BAD_PACK;
        const auto isDiscrete = [&](const auto& child) noexcept {
            if (container->mode == ContainerModeV1::SequenceQueue || container->mode == ContainerModeV1::RandomQueue) return true;
            for (std::uint32_t index = 0; index < container->discreteRowCount; ++index)
                if (container->discreteRows[index].childStableOrdinal == child.stableChildOrdinal) return true;
            return false;
        };
        if (classification == TransitionProgramClassV1::Advanced &&
            !detail::AllReachableTransitionPairs(*container, [&](auto sourceIndex, auto targetIndex) {
            if ((sourceIndex == targetIndex && container->mode == ContainerModeV1::VariableControl) ||
                !isDiscrete(container->children[sourceIndex]) || !isDiscrete(container->children[targetIndex])) return true;
            const auto* source = &container->children[sourceIndex].playable;
            const auto* target = &container->children[targetIndex].playable;
            const auto* rule = ResolveValidatedTransitionRuleV1(transition, *source, *target);
            if (rule == nullptr || rule->sourceExit <= TransitionSourceExitV1::NaturalEnd) return true;
            return detail::TransparentMusicSourceCompatibleV1(*source, *rule, [&](const auto& ref) noexcept {
                    const auto* owner = ResolvePlayableOwner(published, member, ref);
                    return detail::MusicSourceValidationOwnerV1{owner != nullptr ? &owner->view : nullptr, {}};
                });
        })) return VN_CAPABILITY_UNAVAILABLE;
        if (!PointerCountOk(transition.ruleCount, transition.rules)) {
            return VN_BAD_PACK;
        }
        for (std::uint32_t r = 0; r < transition.ruleCount; ++r) {
            const TransitionRuleViewV1& rule = transition.rules[r];
            const VnResult sourceOk =
                ValidateNonAnyEndpoint(*container, rule.sourceAny, rule.source);
            if (sourceOk != VN_OK) {
                return sourceOk;
            }
            const VnResult targetOk =
                ValidateNonAnyEndpoint(*container, rule.targetAny, rule.target);
            if (targetOk != VN_OK) {
                return targetOk;
            }
        }
    }
    for (std::uint32_t i = 0; i < view.containerCount; ++i) {
        const ContainerProgramViewV3& container = view.containers[i];
        if (container.transitionProgramIndex == UINT32_MAX) {
            continue;
        }
        if (container.transitionProgramIndex >= view.transitionCount ||
            view.transitions[container.transitionProgramIndex]
                    .ownerContainerStableId != container.containerStableId) {
            return VN_BAD_PACK;
        }
    }
    return VN_OK;
}

const PackComposition::PublishedOwner* FindActiveOwnerByPack(
    const PackComposition::PublishedView& published, std::uint64_t packStableId,
    std::uint32_t* outSlot) noexcept;

VnResult BuildDeclaredClosure(
    const PackComposition::PublishedView& published, std::uint32_t rootSlot,
    std::size_t maxPacks, std::vector<std::uint8_t>* member, detail::PackDecodeCharge& memberCharge);

VnResult ValidateContainerChildCapacity(
    const PackComposition::PublishedView& published,
    const ContainerWorldInstallViewV1& view,
    const std::vector<std::uint8_t>& member) {
    detail::PackDecodeCharge leafCharge(published.staging.Budget());
    BoundedLeafCounts leafCounts;
    for (std::uint32_t i = 0; i < view.containerCount; ++i) {
        const ContainerProgramViewV3& container = view.containers[i];
        if (!PointerCountOk(container.childCount, container.children)) {
            return VN_BAD_PACK;
        }
        for (std::uint32_t c = 0; c < container.childCount; ++c) {
            const ContainerChildProgramViewV2& child = container.children[c];
            const BoundedTraversalStatus bounded = EndpointHasBoundedVoices(
                published, member, view, child.playable, leafCounts, leafCharge);
            if (bounded == BoundedTraversalStatus::Invalid) {
                return VN_BAD_PACK;
            }
            if (bounded == BoundedTraversalStatus::Exceeded) {
                return VN_PACK_RESIDENT_CAPACITY;
            }
        }
    }
    return VN_OK;
}

VnResult ValidateSameOwnerCompanions(
    const PackComposition::PublishedView& published,
    std::size_t maxPacks) {
    for (std::uint32_t slot = 0; slot < published.owners.size(); ++slot) {
        const PackComposition::PublishedOwner& owner = published.owners[slot];
        if (owner.readiness != PackOwnerReadiness::Active) {
            continue;
        }
        const ContainerWorldInstallViewV1& view = owner.view;
        if (!CompanionTablesSorted(view)) {
            return VN_BAD_PACK;
        }
        // Music companions and occurrences are checked by ValidateMusicLocal.
        // A child may be in another member of the declared closure.
        if (!view.musicProgram) {
            const VnResult containers = ValidateContainerCompanions(view);
            if (containers != VN_OK) return containers;
            const VnResult schedules = ValidateScheduleCompanions(view);
            if (schedules != VN_OK) return schedules;
            const VnResult occurrences = ValidateOccurrences(published, slot, view);
            if (occurrences != VN_OK) return occurrences;
        }
        detail::PackDecodeCharge memberCharge(published.staging.Budget());
        std::vector<std::uint8_t> member;
        const VnResult closure =
            BuildDeclaredClosure(published, slot, maxPacks, &member, memberCharge);
        if (closure != VN_OK) {
            return closure;
        }
        const VnResult childCapacity =
            ValidateContainerChildCapacity(published, view, member);
        if (childCapacity != VN_OK) {
            return childCapacity;
        }
        const VnResult transitions = ValidateTransitions(published, slot, view, member);
        if (transitions != VN_OK) {
            return transitions;
        }
    }
    return VN_OK;
}

const PackComposition::PublishedOwner* FindActiveOwnerByPack(
    const PackComposition::PublishedView& published, std::uint64_t packStableId,
    std::uint32_t* outSlot) noexcept {
    for (std::uint32_t slot = 0; slot < published.owners.size(); ++slot) {
        const PackComposition::PublishedOwner& owner = published.owners[slot];
        if (owner.readiness == PackOwnerReadiness::Active &&
            owner.packStableId == packStableId) {
            if (outSlot != nullptr) {
                *outSlot = slot;
            }
            return &owner;
        }
    }
    return nullptr;
}

VnResult BuildDeclaredClosure(
    const PackComposition::PublishedView& published, std::uint32_t rootSlot,
    std::size_t maxPacks, std::vector<std::uint8_t>* member, detail::PackDecodeCharge& memberCharge) {
    detail::DecodeResize(*member, published.owners.size(), memberCharge);
    if (rootSlot >= published.owners.size()) {
        return VN_BAD_PACK;
    }
    if (maxPacks == 0) {
        return VN_PACK_RESIDENT_CAPACITY;
    }
    detail::PackDecodeCharge slotCharge(memberCharge.Budget());
    std::vector<std::uint32_t> slots;
    std::size_t requestedSlots = 0;
    detail::DecodeAppend(slots, rootSlot, slotCharge, requestedSlots);
    (*member)[rootSlot] = 1;
    for (std::size_t cursor = 0; cursor < slots.size(); ++cursor) {
        const PackComposition::PublishedOwner& owner =
            published.owners[slots[cursor]];
        for (const PackDependencyEdge& edge : owner.dependencyEdges) {
            const std::uint64_t providerId = edge.prerequisitePackStableId;
            std::uint32_t providerSlot = 0;
            const PackComposition::PublishedOwner* provider =
                FindActiveOwnerByPack(published, providerId, &providerSlot);
            if (provider == nullptr) {
                return VN_CONTENT_NOT_LOADED;
            }
            if (edge.expectedPrerequisiteContentRevision != 0 &&
                provider->contentRevision !=
                    edge.expectedPrerequisiteContentRevision) {
                return VN_PACK_STALE_REVISION;
            }
            if ((*member)[providerSlot] != 0) {
                continue;
            }
            if (slots.size() >= maxPacks) {
                return VN_PACK_RESIDENT_CAPACITY;
            }
            (*member)[providerSlot] = 1;
            detail::DecodeAppend(slots, providerSlot, slotCharge, requestedSlots);
        }
    }
    return VN_OK;
}

VnResult ResolveInDeclaredClosure(
    const PackComposition::PublishedView& published,
    const std::vector<std::uint8_t>& member, VnObjectId stableId,
    std::uint32_t expectedClass,
    const PackComposition::IdentityIndexEntry** outHit,
    const PackComposition::PublishedOwner** outOwner) noexcept {
    if (stableId == VnObjectId{}) {
        return VN_BAD_PACK;
    }
    const PackComposition::IdentityIndexEntry* hit =
        FindIdentityInClosure(published, member, stableId);
    if (hit == nullptr) {
        return VN_BAD_PACK;
    }
    if (hit->packSlot >= member.size() || member[hit->packSlot] == 0 ||
        hit->packSlot >= published.owners.size() ||
        hit->identityClass != expectedClass) {
        return VN_BAD_PACK;
    }
    const PackComposition::PublishedOwner& owner =
        published.owners[hit->packSlot];
    if (owner.readiness != PackOwnerReadiness::Active) {
        return VN_BAD_PACK;
    }
    *outHit = hit;
    *outOwner = &owner;
    return VN_OK;
}

const PlayablePropertyProgramViewV1* PropertyAtHit(
    const PackComposition::PublishedOwner& owner,
    const PackComposition::IdentityIndexEntry& hit) noexcept {
    if (owner.view.playableProperties == nullptr ||
        hit.localRow >= owner.view.playablePropertyCount) {
        return nullptr;
    }
    return &owner.view.playableProperties[hit.localRow];
}

const ActionProgramViewV1* ActionAtHit(
    const PackComposition::PublishedOwner& owner,
    const PackComposition::IdentityIndexEntry& hit) noexcept {
    if (owner.view.actions == nullptr || hit.localRow >= owner.view.actionCount) {
        return nullptr;
    }
    return &owner.view.actions[hit.localRow];
}

const VariableDefinitionV1* VariableAtHit(
    const PackComposition::PublishedOwner& owner,
    const PackComposition::IdentityIndexEntry& hit) noexcept {
    if (owner.view.variables == nullptr ||
        hit.localRow >= owner.view.variableCount) {
        return nullptr;
    }
    return &owner.view.variables[hit.localRow];
}

VnResult ResolveVariableDefinitionInClosure(
    const PackComposition::PublishedView& published,
    const std::vector<std::uint8_t>& member, VnObjectId variableId,
    const VariableDefinitionV1** outVariable) noexcept {
    const PackComposition::IdentityIndexEntry* hit = nullptr;
    const PackComposition::PublishedOwner* owner = nullptr;
    const VnResult resolved = ResolveInDeclaredClosure(
        published, member, variableId, kInitCatalogIdentityClassVariable,
        &hit, &owner);
    if (resolved != VN_OK) {
        return resolved;
    }
    const VariableDefinitionV1* variable = VariableAtHit(*owner, *hit);
    if (variable == nullptr || variable->variableId != variableId) {
        return VN_BAD_PACK;
    }
    *outVariable = variable;
    return VN_OK;
}

bool DiscreteRangeCanRoundToInt32(
    const VariableDefinitionV1& definition) noexcept {
    const double roundedMin =
        std::floor(static_cast<double>(definition.rangeMin) + 0.5);
    const double roundedMax =
        std::floor(static_cast<double>(definition.rangeMax) + 0.5);
    return roundedMin >=
               static_cast<double>((std::numeric_limits<std::int32_t>::min)()) &&
           roundedMax <=
               static_cast<double>((std::numeric_limits<std::int32_t>::max)());
}

VnResult ValidateGridVariablesInClosure(
    const PackComposition::PublishedView& published,
    const std::vector<std::uint8_t>& member,
    const ContainerProgramViewV3& container) noexcept {
    for (std::uint32_t i = 0; i < container.discreteAxisCount; ++i) {
        const VariableDefinitionV1* variable = nullptr;
        const VnResult resolved = ResolveVariableDefinitionInClosure(
            published, member, container.discreteAxes[i].variableId,
            &variable);
        if (resolved != VN_OK) {
            return resolved;
        }
        if (!DiscreteRangeCanRoundToInt32(*variable)) {
            return VN_BAD_PACK;
        }
    }
    for (std::uint32_t i = 0; i < container.continuousAxisCount; ++i) {
        const VariableDefinitionV1* variable = nullptr;
        const VnResult resolved = ResolveVariableDefinitionInClosure(
            published, member, container.continuousAxes[i].variableId,
            &variable);
        if (resolved != VN_OK) {
            return resolved;
        }
    }
    return VN_OK;
}

VnResult ValidateSetVariableInClosure(
    const PackComposition::PublishedView& published,
    const std::vector<std::uint8_t>& member,
    const ActionStepProgramViewV1& step) noexcept {
    const VariableDefinitionV1* variable = nullptr;
    const VnResult resolved = ResolveVariableDefinitionInClosure(
        published, member, step.target.stableId, &variable);
    if (resolved != VN_OK) {
        return resolved;
    }
    const float value = std::bit_cast<float>(step.valueBits);
    if (!std::isfinite(value) || (value == 0.0f && std::signbit(value)) ||
        value < variable->rangeMin || value > variable->rangeMax ||
        (step.scope != ActionScopeV1::Emitter &&
         step.scope != ActionScopeV1::Global) ||
        (variable->kind == VariableKindV1::Step &&
         (value < -16777216.0f || value > 16777216.0f ||
          value != std::floor(value)))) {
        return VN_BAD_PACK;
    }
    return VN_OK;
}

VnResult ValidatePlayableRefInClosure(
    const PackComposition::PublishedView& published,
    const std::vector<std::uint8_t>& member, const PlayableRefV1& ref) noexcept {
    const PackComposition::IdentityIndexEntry* hit = nullptr;
    const PackComposition::PublishedOwner* owner = nullptr;
    const VnResult resolved = ResolveInDeclaredClosure(
        published, member, ref.stableId, kInitCatalogIdentityClassPlayable,
        &hit, &owner);
    if (resolved != VN_OK) {
        return resolved;
    }
    const PlayablePropertyProgramViewV1* property = PropertyAtHit(*owner, *hit);
    if (property == nullptr ||
        !SameRef(ref, RefFromProperty(*property))) {
        return VN_BAD_PACK;
    }
    return VN_OK;
}

bool ActionKindIsPlayableOrAction(ActionTargetKindV1 kind) noexcept {
    return kind == ActionTargetKindV1::Sound ||
           kind == ActionTargetKindV1::Container ||
           kind == ActionTargetKindV1::Track ||
           kind == ActionTargetKindV1::Segment ||
           kind == ActionTargetKindV1::Action;
}

VnResult ValidateActionObjectRefInClosure(
    const PackComposition::PublishedView& published,
    const std::vector<std::uint8_t>& member,
    const ActionObjectRefV1& ref) noexcept {
    if (!ActionKindIsPlayableOrAction(ref.kind)) {
        return VN_OK;
    }
    const bool isAction = ref.kind == ActionTargetKindV1::Action;
    const PackComposition::IdentityIndexEntry* hit = nullptr;
    const PackComposition::PublishedOwner* owner = nullptr;
    const VnResult resolved = ResolveInDeclaredClosure(
        published, member, ref.stableId,
        isAction ? kInitCatalogIdentityClassAction
                 : kInitCatalogIdentityClassPlayable,
        &hit, &owner);
    if (resolved != VN_OK) {
        return resolved;
    }
    if (isAction) {
        const ActionProgramViewV1* action = ActionAtHit(*owner, *hit);
        if (action == nullptr || action->actionStableId != ref.stableId ||
            action->programSemanticFingerprint !=
                ref.expectedProgramSemanticFingerprint) {
            return VN_BAD_PACK;
        }
        return VN_OK;
    }
    const PlayablePropertyProgramViewV1* property = PropertyAtHit(*owner, *hit);
    const auto expectedKind =
        static_cast<playableproperties::ContentPropertyKindV1>(
            static_cast<std::uint32_t>(ref.kind) + 1u);
    if (property == nullptr || property->contentPropertyKind != expectedKind ||
        property->programSemanticFingerprint !=
            ref.expectedProgramSemanticFingerprint) {
        return VN_BAD_PACK;
    }
    return VN_OK;
}

VnResult ValidateActionControlReference(
    const PackComposition::PublishedView& published,
    const std::vector<std::uint8_t>& member,
    const ActionObjectRefV1& ref) noexcept {
    if (ref.reserved != 0 || ref.stableId == VnObjectId{} ||
        ref.expectedProgramSemanticFingerprint == 0 ||
        static_cast<std::uint32_t>(ref.kind) > static_cast<std::uint32_t>(ActionTargetKindV1::Segment))
        return VN_BAD_PACK;
    if (FindIdentityInClosure(published, member, ref.stableId) != nullptr)
        return ValidateActionObjectRefInClosure(published, member, ref);
    const auto* hit = BinaryFind(published.index, ref.stableId);
    if (hit == nullptr) return VN_OK;
    const auto kind = static_cast<playableproperties::ContentPropertyKindV1>(
        static_cast<std::uint32_t>(ref.kind) + 1u);
    const auto* end = published.index.data() + published.index.size();
    for (; hit != end && hit->stableId == ref.stableId; ++hit) {
        if (hit->identityClass != kInitCatalogIdentityClassPlayable ||
            hit->packSlot >= published.owners.size()) return VN_BAD_PACK;
        const auto* property = PropertyAtHit(published.owners[hit->packSlot], *hit);
        if (property != nullptr && property->contentPropertyKind == kind &&
            property->programSemanticFingerprint == ref.expectedProgramSemanticFingerprint) return VN_OK;
    }
    return VN_BAD_PACK;
}

VnResult ValidateScheduleKeyInClosure(
    const PackComposition::PublishedView& published,
    const std::vector<std::uint8_t>& member,
    const TrackSegmentScheduleKeyV1& key) noexcept {
    const PackComposition::IdentityIndexEntry* hit = nullptr;
    const PackComposition::PublishedOwner* owner = nullptr;
    const VnResult resolved = ResolveInDeclaredClosure(
        published, member, key.stableId, kInitCatalogIdentityClassPlayable,
        &hit, &owner);
    if (resolved != VN_OK) {
        return resolved;
    }
    const PlayablePropertyProgramViewV1* property = PropertyAtHit(*owner, *hit);
    if (property == nullptr) {
        return VN_BAD_PACK;
    }
    if (key.kind == PlayableKindV1::Track) {
        if (property->contentPropertyKind !=
            playableproperties::ContentPropertyKindV1::Track) {
            return VN_BAD_PACK;
        }
        const TrackScheduleProgramViewV1* schedule =
            FindTrackSchedule(owner->view, key.stableId);
        if (schedule == nullptr ||
            schedule->scheduleSemanticFingerprint !=
                key.scheduleSemanticFingerprint) {
            return VN_BAD_PACK;
        }
        return VN_OK;
    }
    if (key.kind != PlayableKindV1::Segment ||
        property->contentPropertyKind !=
            playableproperties::ContentPropertyKindV1::Segment) {
        return VN_BAD_PACK;
    }
    const SegmentScheduleProgramViewV1* schedule =
        FindSegmentSchedule(owner->view, key.stableId);
    if (schedule == nullptr || schedule->scheduleSemanticFingerprint !=
                                   key.scheduleSemanticFingerprint) {
        return VN_BAD_PACK;
    }
    return VN_OK;
}

VnResult ValidateSignalEndpointInClosure(
    const PackComposition::PublishedView& published,
    const std::vector<std::uint8_t>& member, const SignalEndpointRefV1& ref) noexcept {
    // Bus identities are resolved against the actual/prospective slot plan at
    // render-plan preparation, not against the playable definition catalog.
    if (ref.kind == SignalEndpointKindV1::Bus) return VN_OK;
    const PackComposition::IdentityIndexEntry* hit = nullptr;
    const PackComposition::PublishedOwner* owner = nullptr;
    const auto resolved = ResolveInDeclaredClosure(published, member, ref.stableId,
        kInitCatalogIdentityClassPlayable, &hit, &owner);
    if (resolved != VN_OK) return resolved;
    const auto* property = PropertyAtHit(*owner, *hit);
    const auto kind = ref.kind == SignalEndpointKindV1::Sound
        ? playableproperties::ContentPropertyKindV1::Sound
        : playableproperties::ContentPropertyKindV1::Container;
    if (property == nullptr || property->contentPropertyKind != kind ||
        property->programSemanticFingerprint != ref.expectedPropertyFingerprint)
        return VN_BAD_PACK;
    if (ref.kind == SignalEndpointKindV1::Container) {
        if (owner->view.musicProgram)
            return music::ProgramFingerprint(owner->view, ref.stableId) == ref.expectedProgramFingerprint
                ? VN_OK : VN_BAD_PACK;
        const auto* program = FindContainerProgram(owner->view, ref.stableId);
        if (program == nullptr || program->programSemanticFingerprint != ref.expectedProgramFingerprint)
            return VN_BAD_PACK;
    }
    return VN_OK;
}

VnResult ValidateSignalReceiverInClosure(
    const PackComposition::PublishedView& published,
    const std::vector<std::uint8_t>& member, const SignalEndpointRefV1& target) noexcept {
    const auto key = std::pair(target.kind, target.stableId);
    for (std::size_t slot = 0; slot < published.owners.size(); ++slot) {
        if (slot >= member.size() || !member[slot]) continue;
        const auto& owner = published.owners[slot];
        if (owner.readiness != PackOwnerReadiness::Active || !owner.view.signalReceiverCount)
            continue;
        const auto* end = owner.view.signalReceivers + owner.view.signalReceiverCount;
        const auto* row = std::lower_bound(owner.view.signalReceivers, end, key,
            [](const SignalReceiverV1& value, const auto& k) {
                return std::pair(value.target.kind, value.target.stableId) < k;
            });
        if (row != end && std::pair(row->target.kind, row->target.stableId) == key)
            return row->target == target ? VN_OK : VN_BAD_PACK;
    }
    return VN_BAD_PACK;
}

VnResult ValidateOwnerExternalRefs(
    const PackComposition::PublishedView& published, std::uint32_t slot,
    const std::vector<std::uint8_t>& member) noexcept {
    const ContainerWorldInstallViewV1& view = published.owners[slot].view;
    if (const auto* music = view.musicProgram) {
        for (const auto& child : music->children) {
            const auto status = ValidatePlayableRefInClosure(published, member, child.target);
            if (status != VN_OK) return status;
        }
        for (const auto& container : music->containers) {
            for (const auto& axis : music->axes.subspan(container.axes.first, container.axes.count)) {
                const VariableDefinitionV1* definition = nullptr;
                const auto status = ResolveVariableDefinitionInClosure(
                    published, member, axis.variable, &definition);
                if (status != VN_OK) return status;
                if (container.mode == music::Mode::Match && !DiscreteRangeCanRoundToInt32(*definition))
                    return VN_BAD_PACK;
            }
        }
    }
    for (std::uint32_t i = 0; i < view.signalRelationCount; ++i) {
        const auto& row = view.signalRelations[i];
        auto result = ValidateSignalEndpointInClosure(published, member, row.source);
        if (result != VN_OK) return result;
        result = ValidateSignalEndpointInClosure(published, member, row.target);
        if (result != VN_OK) return result;
        result = ValidateSignalReceiverInClosure(published, member, row.target);
        if (result != VN_OK) return result;
    }
    for (std::uint32_t i = 0; i < view.signalReceiverCount; ++i) {
        const auto result = ValidateSignalEndpointInClosure(published, member,
            view.signalReceivers[i].target);
        if (result != VN_OK) return result;
    }
    if (const auto& bindings = published.owners[slot].voiceBindings) {
        for (const auto& binding : *bindings) {
            if (UsesSharedInit(view.sourceBodyVintage)) {
                const bool init = published.owners[slot].packStableId == published.initPackStableId;
                const auto* host = FindIdentityProvider(published, binding.objectId,
                    [&](std::uint32_t candidate) { return init || candidate == slot; });
                if (host != nullptr && host->identityClass != kInitCatalogIdentityClassPlayable)
                    return VN_BAD_PACK;
                // Init holds the curves of Layers. Only a Layer has no definition in any Pack.
                const bool layer = host == nullptr ||
                    published.owners[host->packSlot].view.playableProperties[host->localRow].contentPropertyKind ==
                        playableproperties::ContentPropertyKindV1::Layer;
                if (layer != init) return VN_BAD_PACK;
            } else if (!IdentityOwnedInSlot(published, slot, binding.objectId)) {
                const auto* host = FindIdentityInClosure(
                    published, member, binding.objectId);
                if (host == nullptr ||
                    host->identityClass !=
                        kInitCatalogIdentityClassPlayable ||
                    host->packSlot >= published.owners.size() ||
                    published.owners[host->packSlot].packStableId !=
                        published.initPackStableId) {
                    return VN_BAD_PACK;
                }
            }
            const auto* variable = FindIdentityInClosure(
                published, member, binding.descriptor.variableId);
            if (variable == nullptr || variable->identityClass != kInitCatalogIdentityClassVariable) {
                return VN_BAD_PACK;
            }
        }
    }
    for (std::uint32_t i = 0; i < view.playablePropertyCount; ++i) {
        const PlayablePropertyProgramViewV1& property =
            view.playableProperties[i];
        for (std::uint32_t a = 0;
             a < property.organizationLayerAncestorCount; ++a) {
            const LayerAncestorRefV1& ancestor =
                property.organizationLayerAncestors[a];
            if (CarriesLayerSettings(property, view.sourceBodyVintage) &&
                FindIdentityInClosure(published, member, ancestor.layerStableId) == nullptr) continue;
            const PackComposition::IdentityIndexEntry* hit = nullptr;
            const PackComposition::PublishedOwner* owner = nullptr;
            const VnResult resolved = ResolveInDeclaredClosure(
                published, member, ancestor.layerStableId,
                kInitCatalogIdentityClassPlayable, &hit, &owner);
            if (resolved != VN_OK) {
                return resolved;
            }
            const PlayablePropertyProgramViewV1* layer =
                PropertyAtHit(*owner, *hit);
            if (layer == nullptr ||
                layer->contentPropertyKind !=
                    playableproperties::ContentPropertyKindV1::Layer ||
                layer->programSemanticFingerprint !=
                    ancestor.layerProgramSemanticFingerprint) {
                return VN_BAD_PACK;
            }
        }
    }
    for (std::uint32_t i = 0; i < view.playableOccurrenceCount; ++i) {
        const PlayableOccurrencePropertyViewV1& occurrence =
            view.playableOccurrences[i];
        const VnResult result = ValidatePlayableRefInClosure(
            published, member, occurrence.childPlayable);
        if (result != VN_OK) {
            return result;
        }
    }
    for (std::uint32_t i = 0; i < view.containerCount; ++i) {
        const ContainerProgramViewV3& program = view.containers[i];
        if (!PointerCountOk(program.childCount, program.children) ||
            !PointerCountOk(program.discreteAxisCount, program.discreteAxes) ||
            !PointerCountOk(program.continuousAxisCount,
                            program.continuousAxes)) {
            return VN_BAD_PACK;
        }
        const VnResult gridVariables =
            ValidateGridVariablesInClosure(published, member, program);
        if (gridVariables != VN_OK) {
            return gridVariables;
        }
        for (std::uint32_t c = 0; c < program.childCount; ++c) {
            const ContainerChildProgramViewV2& child = program.children[c];
            const VnResult playable = ValidatePlayableRefInClosure(
                published, member, child.playable);
            if (playable != VN_OK) {
                return playable;
            }
            if (child.timingHint.kind ==
                ChildTimingHintKindV2::ScheduleReference) {
                const VnResult schedule = ValidateScheduleKeyInClosure(
                    published, member, child.timingHint.payload.schedule);
                if (schedule != VN_OK) {
                    return schedule;
                }
                continue;
            }
            if (child.timingHint.kind != ChildTimingHintKindV2::Unknown &&
                child.timingHint.kind != ChildTimingHintKindV2::InlineSound) {
                return VN_BAD_PACK;
            }
        }
    }
    for (std::uint32_t i = 0; i < view.trackScheduleCount; ++i) {
        const TrackScheduleProgramViewV1& schedule = view.trackSchedules[i];
        if (!PointerCountOk(schedule.placementCount, schedule.placements)) {
            return VN_BAD_PACK;
        }
        for (std::uint32_t p = 0; p < schedule.placementCount; ++p) {
            const VnResult result = ValidatePlayableRefInClosure(
                published, member, schedule.placements[p].content);
            if (result != VN_OK) {
                return result;
            }
        }
    }
    for (std::uint32_t i = 0; i < view.segmentScheduleCount; ++i) {
        const SegmentScheduleProgramViewV1& schedule = view.segmentSchedules[i];
        if (!PointerCountOk(schedule.trackRefCount, schedule.trackRefs)) {
            return VN_BAD_PACK;
        }
        for (std::uint32_t t = 0; t < schedule.trackRefCount; ++t) {
            const VnResult result = ValidatePlayableRefInClosure(
                published, member, schedule.trackRefs[t].trackDefinition);
            if (result != VN_OK) {
                return result;
            }
            const PackComposition::IdentityIndexEntry* hit = nullptr;
            const PackComposition::PublishedOwner* owner = nullptr;
            const VnResult resolved = ResolveInDeclaredClosure(
                published, member,
                schedule.trackRefs[t].trackDefinition.stableId,
                kInitCatalogIdentityClassPlayable, &hit, &owner);
            if (resolved != VN_OK) {
                return resolved;
            }
            const TrackScheduleProgramViewV1* track = FindTrackSchedule(
                owner->view,
                schedule.trackRefs[t].trackDefinition.stableId);
            if (track == nullptr ||
                track->scheduleSemanticFingerprint !=
                    schedule.trackRefs[t].trackScheduleSemanticFingerprint) {
                return VN_BAD_PACK;
            }
        }
    }
    for (std::uint32_t i = 0; i < view.transitionCount; ++i) {
        const TransitionProgramViewV1& transition = view.transitions[i];
        if (!PointerCountOk(transition.ruleCount, transition.rules)) {
            return VN_BAD_PACK;
        }
        for (std::uint32_t r = 0; r < transition.ruleCount; ++r) {
            const TransitionRuleViewV1& rule = transition.rules[r];
            if (rule.sourceAny == 0) {
                const VnResult source = ValidatePlayableRefInClosure(
                    published, member, rule.source);
                if (source != VN_OK) {
                    return source;
                }
            }
            if (rule.targetAny == 0) {
                const VnResult target = ValidatePlayableRefInClosure(
                    published, member, rule.target);
                if (target != VN_OK) {
                    return target;
                }
            }
        }
    }
    if (!PointerCountOk(view.actionCount, view.actions)) {
        return VN_BAD_PACK;
    }
    for (std::uint32_t i = 0; i < view.actionCount; ++i) {
        const ActionProgramViewV1& action = view.actions[i];
        if (!PointerCountOk(action.stepCount, action.steps)) {
            return VN_BAD_PACK;
        }
        for (std::uint32_t s = 0; s < action.stepCount; ++s) {
            const ActionStepProgramViewV1& step = action.steps[s];
            if (step.opcode == ActionOpcodeV1::SetVariable) {
                const VnResult setValue =
                    ValidateSetVariableInClosure(published, member, step);
                if (setValue != VN_OK) {
                    return setValue;
                }
            }
            const VnResult target = step.opcode == ActionOpcodeV1::Stop
                ? ValidateActionControlReference(published, member, step.target)
                : ValidateActionObjectRefInClosure(published, member, step.target);
            if (target != VN_OK) {
                return target;
            }
            if (step.quantizeReference.stableId == VnObjectId{}) {
                continue;
            }
            const VnResult quantize = step.opcode == ActionOpcodeV1::Stop
                ? ValidateActionControlReference(published, member, step.quantizeReference)
                : ValidateActionObjectRefInClosure(published, member, step.quantizeReference);
            if (quantize != VN_OK) {
                return quantize;
            }
        }
    }
    return VN_OK;
}
bool SameFloatBits(float left, float right) noexcept {
    return std::bit_cast<std::uint32_t>(left) ==
           std::bit_cast<std::uint32_t>(right);
}

bool SamePayload(const PlayablePropertyPayloadViewV1& left,
                 const PlayablePropertyPayloadViewV1& right) noexcept {
    if (left.presentMask != right.presentMask ||
        left.sendCount != right.sendCount ||
        left.effectNodeCount != right.effectNodeCount ||
        left.effectEdgeCount != right.effectEdgeCount ||
        !PointerCountOk(left.sendCount, left.sends) ||
        !PointerCountOk(right.sendCount, right.sends) ||
        !PointerCountOk(left.effectNodeCount, left.effectNodes) ||
        !PointerCountOk(right.effectNodeCount, right.effectNodes) ||
        !PointerCountOk(left.effectEdgeCount, left.effectEdges) ||
        !PointerCountOk(right.effectEdgeCount, right.effectEdges)) {
        return false;
    }
    for (std::size_t i = 0; i < left.values.size(); ++i) {
        if (left.values[i].bits != right.values[i].bits) {
            return false;
        }
    }
    for (std::uint32_t i = 0; i < left.sendCount; ++i) {
        const SendV1& leftSend = left.sends[i];
        const SendV1& rightSend = right.sends[i];
        if (leftSend.stableSendOrdinal != rightSend.stableSendOrdinal ||
            leftSend.reserved != rightSend.reserved ||
            leftSend.targetBusId != rightSend.targetBusId ||
            !SameFloatBits(leftSend.sendLevel, rightSend.sendLevel) ||
            leftSend.reserved2 != rightSend.reserved2) {
            return false;
        }
    }
    for (std::uint32_t i = 0; i < left.effectNodeCount; ++i) {
        const EffectNodeV1& leftNode = left.effectNodes[i];
        const EffectNodeV1& rightNode = right.effectNodes[i];
        if (leftNode.nodeId != rightNode.nodeId ||
            leftNode.effectId != rightNode.effectId ||
            leftNode.effectType != rightNode.effectType ||
            leftNode.presetId != rightNode.presetId ||
            leftNode.flags != rightNode.flags ||
            leftNode.paramCount != rightNode.paramCount ||
            !PointerCountOk(leftNode.paramCount, leftNode.params) ||
            !PointerCountOk(rightNode.paramCount, rightNode.params)) {
            return false;
        }
        for (std::uint32_t p = 0; p < leftNode.paramCount; ++p) {
            if (leftNode.params[p].paramId != rightNode.params[p].paramId ||
                leftNode.params[p].valueBits !=
                    rightNode.params[p].valueBits) {
                return false;
            }
        }
    }
    for (std::uint32_t i = 0; i < left.effectEdgeCount; ++i) {
        if (left.effectEdges[i].fromNodeId !=
                right.effectEdges[i].fromNodeId ||
            left.effectEdges[i].toNodeId != right.effectEdges[i].toNodeId) {
            return false;
        }
    }
    return true;
}

VnResult ValidateStructuralAncestorRefs(
    const PackComposition::PublishedView& published,
    const std::vector<std::uint8_t>& member,
    const ContainerWorldInstallViewV1& view) noexcept {
    for (std::uint32_t i = 0; i < view.playablePropertyCount; ++i) {
        const PlayablePropertyProgramViewV1& property =
            view.playableProperties[i];
        for (std::uint32_t a = 0; a < property.structuralAncestorCount; ++a) {
            const StructuralAncestorRefV1& ancestor =
                property.structuralAncestors[a];
            const PackComposition::IdentityIndexEntry* hit =
                FindIdentityInClosure(published, member, ancestor.stableId);
            if (hit == nullptr) {
                // The inline payload remains authoritative while the ancestor
                // owner is unloaded and therefore absent from the composite.
                continue;
            }
            if (hit->packSlot >= member.size() ||
                member[hit->packSlot] == 0) {
                continue;
            }
            if (hit->identityClass != kInitCatalogIdentityClassPlayable ||
                hit->packSlot >= published.owners.size()) {
                return VN_BAD_PACK;
            }
            const PackComposition::PublishedOwner& owner =
                published.owners[hit->packSlot];
            if (owner.readiness != PackOwnerReadiness::Active) {
                return VN_BAD_PACK;
            }
            const PlayablePropertyProgramViewV1* current = PropertyAtHit(
                owner, *hit);
            if (current == nullptr ||
                current->contentPropertyKind != ancestor.contentPropertyKind ||
                current->programSemanticFingerprint !=
                    ancestor.programSemanticFingerprint ||
                !SamePayload(MakeStructuralAncestorPayloadV1(current->payload),
                             ancestor.payload)) {
                return VN_BAD_PACK;
            }
        }
    }
    return VN_OK;
}

struct CompositeWorldScratch {
    detail::PackDecodeCharge staging;
    detail::PackDecodeCharge signalStaging;
    ContainerWorldInstallViewV1 view{};
    std::vector<VariableDefinitionV1> variables;
    std::vector<PlayablePropertyProgramViewV1> properties;
    std::vector<PlayableOccurrencePropertyViewV1> occurrences;
    std::vector<TrackScheduleProgramViewV1> tracks;
    std::vector<SegmentScheduleProgramViewV1> segments;
    std::vector<ContainerProgramViewV3> containers;
    std::vector<TransitionProgramViewV1> transitions;
    std::vector<ActionProgramViewV1> actions;
    std::vector<SignalRelationV1> signalRelations;
    std::vector<SignalReceiverV1> signalReceivers;
    std::vector<music::DefinitionIdentity> musicDefinitions;
};

WorldInstallStatus EncodeIdentityDefinition(const PackComposition::PublishedOwner& owner,
                              const PackComposition::IdentityIndexEntry& entry,
                              std::vector<std::uint8_t>& bytes,
                              detail::PackDecodeCharge& staging, std::size_t& requestedSlots,
                              bool compareMediaVariants = false) {
    const auto& world = owner.view;
    ContainerWorldInstallViewV1 slice{};
    if (entry.identityClass == kInitCatalogIdentityClassVariable) {
        slice.variables = &world.variables[entry.localRow];
        slice.variableCount = 1;
    } else if (entry.identityClass == kInitCatalogIdentityClassAction) {
        slice.actions = &world.actions[entry.localRow];
        slice.actionCount = 1;
    } else {
        slice.playableProperties = &world.playableProperties[entry.localRow];
        slice.playablePropertyCount = 1;
    }
    detail::PackDecodeCharge scratch(staging.Budget());
    std::vector<PlayableOccurrencePropertyViewV1> occurrences;
    std::size_t occurrenceCount = 0;
    for (std::uint32_t i = 0; i < world.playableOccurrenceCount; ++i)
        occurrenceCount += world.playableOccurrences[i].parentStableId == entry.stableId;
    detail::DecodeReserve(occurrences, occurrenceCount, scratch);
    for (std::uint32_t i = 0; i < world.playableOccurrenceCount; ++i) {
        if (world.playableOccurrences[i].parentStableId == entry.stableId) {
            occurrences.push_back(world.playableOccurrences[i]);
        }
    }
    slice.playableOccurrences = occurrences.data();
    slice.playableOccurrenceCount = static_cast<std::uint32_t>(occurrences.size());
    slice.trackSchedules = FindTrackSchedule(world, entry.stableId);
    slice.trackScheduleCount = slice.trackSchedules != nullptr ? 1 : 0;
    slice.segmentSchedules = FindSegmentSchedule(world, entry.stableId);
    slice.segmentScheduleCount = slice.segmentSchedules != nullptr ? 1 : 0;
    for (std::uint32_t i = 0; i < world.transitionCount; ++i) {
        if (world.transitions[i].ownerContainerStableId == entry.stableId) {
            slice.transitions = &world.transitions[i];
            slice.transitionCount = 1;
            break;
        }
    }
    ContainerProgramViewV3 container{};
    if (const auto* original = FindContainerProgram(world, entry.stableId)) {
        container = *original;
        container.transitionProgramIndex = slice.transitionCount == 0 ? UINT32_MAX : 0;
        slice.containers = &container;
        slice.containerCount = 1;
    }
    // Normalize only the private comparison slice. Published definitions retain
    // their original media versions and all references are validated separately.
    PlayablePropertyProgramViewV1 property{};
    ActionProgramViewV1 action{};
    TrackScheduleProgramViewV1 track{};
    SegmentScheduleProgramViewV1 segment{};
    TransitionProgramViewV1 transition{};
    std::vector<ActionStepProgramViewV1> steps;
    std::vector<ScheduleClipPlacementV1> placements;
    std::vector<ScheduleTrackRefV1> tracks;
    std::vector<ContainerChildProgramViewV2> children;
    std::vector<TransitionRuleViewV1> rules;
    const auto copyRows = [&](auto& destination, const auto* source, std::uint32_t count) {
        if (!PointerCountOk(count, source)) return false;
        detail::DecodeReserve(destination, count, scratch);
        if (count != 0) destination.insert(destination.end(), source, source + count);
        return true;
    };
    const auto normalizeRef = [](PlayableRefV1& ref) {
        ref.expectedProgramSemanticFingerprint = 0;
        if (ref.kind == PlayableKindV1::Sound) ref.contentRevision = 0;
    };
    const auto normalizeActionRef = [](ActionObjectRefV1& ref) {
        if (ref.kind <= ActionTargetKindV1::Action) ref.expectedProgramSemanticFingerprint = 0;
    };
    if (compareMediaVariants) {
        if (slice.playablePropertyCount != 0) {
            property = *slice.playableProperties;
            property.programSemanticFingerprint = 0;
            if (property.contentPropertyKind == playableproperties::ContentPropertyKindV1::Sound)
                property.contentRevision = 0;
            slice.playableProperties = &property;
        }
        for (auto& occurrence : occurrences) {
            occurrence.parentProgramSemanticFingerprint = 0;
            occurrence.occurrenceSemanticFingerprint = 0;
            normalizeRef(occurrence.childPlayable);
        }
        if (slice.actionCount != 0) {
            action = *slice.actions;
            action.programSemanticFingerprint = 0;
            if (!copyRows(steps, action.steps, action.stepCount)) return WorldInstallStatus::InvalidWorld;
            for (auto& step : steps) {
                normalizeActionRef(step.target);
                normalizeActionRef(step.quantizeReference);
            }
            action.steps = steps.data();
            slice.actions = &action;
        }
        if (slice.trackScheduleCount != 0) {
            track = *slice.trackSchedules;
            normalizeRef(track.rootDefinition);
            track.scheduleSemanticFingerprint = 0;
            if (!copyRows(placements, track.placements, track.placementCount)) return WorldInstallStatus::InvalidWorld;
            for (auto& placement : placements) normalizeRef(placement.content);
            track.placements = placements.data();
            slice.trackSchedules = &track;
        }
        if (slice.segmentScheduleCount != 0) {
            segment = *slice.segmentSchedules;
            normalizeRef(segment.rootDefinition);
            segment.scheduleSemanticFingerprint = 0;
            if (!copyRows(tracks, segment.trackRefs, segment.trackRefCount)) return WorldInstallStatus::InvalidWorld;
            for (auto& row : tracks) {
                normalizeRef(row.trackDefinition);
                row.trackScheduleSemanticFingerprint = 0;
            }
            segment.trackRefs = tracks.data();
            slice.segmentSchedules = &segment;
        }
        if (slice.containerCount != 0) {
            container.programSemanticFingerprint = 0;
            if (!copyRows(children, container.children, container.childCount)) return WorldInstallStatus::InvalidWorld;
            for (auto& child : children) {
                normalizeRef(child.playable);
                if (child.timingHint.kind == ChildTimingHintKindV2::ScheduleReference)
                    child.timingHint.payload.schedule.scheduleSemanticFingerprint = 0;
            }
            container.children = children.data();
        }
        if (slice.transitionCount != 0) {
            transition = *slice.transitions;
            if (!copyRows(rules, transition.rules, transition.ruleCount))
                return WorldInstallStatus::InvalidWorld;
            for (auto& rule : rules) {
                normalizeRef(rule.source);
                normalizeRef(rule.target);
            }
            transition.rules = rules.data();
            slice.transitions = &transition;
        }
    }
    // Entry fields are part of a V19 definition's identity, including replicas.
    if (world.sourceBodyVintage == kCurrentWorldBodyVintageV19)
        slice.sourceBodyVintage = kCurrentWorldBodyVintageV19;
    const auto encoded = detail::EncodeCurrentWorldIdentityBodyWithBudget(
        slice, bytes, staging, requestedSlots);
    if (encoded != WorldInstallStatus::Ok) return encoded;
    if (const auto* program = world.musicProgram) {
        if (const auto* node = music::FindNode(*program, entry.stableId)) {
            auto identity = music::DefinitionAt(*program,
                static_cast<std::uint32_t>(node - program->nodes.data()));
            if (compareMediaVariants) {
                // Compare the local definition only. Each child definition is
                // compared independently, and each closure checks exact refs.
                auto normalized = *program;
                auto definition = *node;
                const auto direct = program->Children(*node);
                std::vector<music::Child> edges;
                if (!direct.empty() && !copyRows(edges, direct.data(), definition.children.count))
                    return WorldInstallStatus::InvalidWorld;
                for (auto& edge : edges) {
                    normalizeRef(edge.target);
                    edge.expectedMusicFingerprint = 0;
                }
                normalizeRef(definition.self);
                definition.children.first = 0;
                normalized.children = edges;
                identity.fingerprint = music::indexed::Program(normalized, definition,
                    normalized.curveFingerprints);
            }
            if (!identity.fingerprint) return WorldInstallStatus::InvalidWorld;
            for (auto field : {identity.fingerprint, identity.stemFingerprint})
                for (unsigned shift = 0; shift < 64; shift += 8)
                    detail::DecodeAppend(bytes, static_cast<std::uint8_t>(field >> shift), staging, requestedSlots);
        }
    }
    if (owner.voiceBindings != nullptr) {
        for (const PackVoiceBinding& binding : *owner.voiceBindings) {
            if (binding.objectId != entry.stableId) {
                continue;
            }
            const std::size_t offset = bytes.size();
            for (std::size_t i = 0; i < kPackBytes<HkPackBindingDefinition>; ++i)
                detail::DecodeAppend(bytes, std::uint8_t{0}, staging, requestedSlots);
            WritePackBindingDefinition(binding.bindingId, binding.descriptor,
                                              bytes.data() + offset);
        }
    }
    return WorldInstallStatus::Ok;
}

bool SameLocalSoundRelations(const PackComposition::PublishedOwner& left,
                             const PackComposition::PublishedOwner& right,
                             const PackComposition::IdentityIndexEntry& entry) {
    if (entry.identityClass != kInitCatalogIdentityClassPlayable ||
        left.view.playableProperties[entry.localRow].contentPropertyKind !=
            playableproperties::ContentPropertyKindV1::Sound) return true;
    const auto fromSound = [&](const SignalRelationV1& row) {
        return row.source.kind == SignalEndpointKindV1::Sound && row.source.stableId == entry.stableId;
    };
    const auto rows = [&](const ContainerWorldInstallViewV1& world) {
        return std::span(world.signalRelations, world.signalRelationCount) | std::views::filter(fromSound);
    };
    return std::ranges::equal(rows(left.view), rows(right.view),
        [](const SignalRelationV1& a, const SignalRelationV1& b) {
            // Both source references name this Sound. Their property fingerprints
            // are validated against their own partitions before composition.
            auto source = b.source;
            source.expectedPropertyFingerprint = a.source.expectedPropertyFingerprint;
            return a.stableId == b.stableId && a.source == source && a.target == b.target &&
                   a.consumer == b.consumer && SameFloatBits(a.sendGainDb, b.sendGainDb);
        });
}

template <typename T, typename Key>
void DeduplicateRows(std::vector<T>& rows, Key key) {
    rows.erase(std::unique(rows.begin(), rows.end(),
        [&](const T& left, const T& right) { return key(left) == key(right); }), rows.end());
}

template <typename T>
bool AppendRows(std::vector<T>* destination, const T* rows,
                std::uint32_t count) {
    if (count == 0) {
        return true;
    }
    if (!PointerCountOk(count, rows)) {
        return false;
    }
    destination->insert(destination->end(), rows, rows + count);
    return true;
}

// Every Pack declares the needs of its own content. A union has to meet each of them.
void ExtendCapacity(WorldCapacitySummaryV1& target, const WorldCapacitySummaryV1& source) noexcept {
    using Bounds = std::array<std::uint32_t, 37>;
    auto bounds = std::bit_cast<Bounds>(target);
    const auto required = std::bit_cast<Bounds>(source);
    for (std::size_t i = 0; i < bounds.size(); ++i) bounds[i] = std::max(bounds[i], required[i]);
    target = std::bit_cast<WorldCapacitySummaryV1>(bounds);
}

// The totals of a union follow from its rows. They are limited by the format, not by any one Pack.
void OpenCapacityTotals(WorldCapacitySummaryV1& capacity) noexcept {
    capacity.maxVariableDefinitions = kHardVariableDefinitionCapacity;
    capacity.maxContainerPrograms = kHardContainerProgramCapacity;
    capacity.maxPlayablePropertyPrograms = kHardPlayablePropertyProgramCapacity;
    capacity.maxPlayableOccurrencePropertyRows = kHardPlayableOccurrencePropertyCapacity;
    capacity.maxPlayablePropertySendsTotal = kHardPlayablePropertyChildRowCapacity;
    capacity.maxPlayablePropertyLayerAncestorRefsTotal = kHardPlayablePropertyChildRowCapacity;
    capacity.maxPlayablePropertyEffectNodesTotal = kHardPlayablePropertyChildRowCapacity;
    capacity.maxPlayablePropertyEffectParamsTotal = kHardPlayablePropertyEffectParamCapacity;
    capacity.maxPlayablePropertyEffectEdgesTotal = kHardPlayablePropertyEffectEdgeCapacity;
    capacity.maxTrackSchedulePrograms = kHardTrackScheduleProgramCapacity;
    capacity.maxSegmentSchedulePrograms = kHardSegmentScheduleProgramCapacity;
    capacity.maxScheduleTrackRefsTotal = kHardScheduleTrackRefCapacity;
    capacity.maxSchedulePlacementsTotal = kHardSchedulePlacementCapacity;
    capacity.maxScheduleMarkersTotal = kHardScheduleMarkerCapacity;
}

bool CheckedCompositeCount(std::uint64_t* total, std::uint32_t add,
                           std::uint32_t limit) noexcept {
    if (*total > UINT32_MAX - static_cast<std::uint64_t>(add)) {
        return false;
    }
    *total += add;
    return *total <= limit;
}

enum class CompositeActionStatus : std::uint8_t {
    Valid,
    Invalid,
    Exceeded,
};

CompositeActionStatus ValidateCompositeActions(
    const ContainerWorldInstallViewV1& world, const detail::PackDecodeBudget& budget) {
    detail::PackDecodeCharge scratch(budget);
    std::vector<std::uint8_t> state;
    std::vector<std::uint32_t> depth;
    detail::DecodeResize(state, world.actionCount, scratch);
    detail::DecodeResize(depth, world.actionCount, scratch);
    const auto visit = [&](auto&& self, std::uint32_t index,
            std::uint32_t traversalDepth) -> CompositeActionStatus {
        if (state[index] == 1) {
            return CompositeActionStatus::Invalid;
        }
        if (state[index] == 2) {
            return CompositeActionStatus::Valid;
        }
        state[index] = 1;
        const ActionProgramViewV1& action = world.actions[index];
        std::uint64_t expandedSteps = action.stepCount;
        std::uint64_t expandedFirings = 1;
        std::uint32_t transitiveMask = action.directFeatureMask;
        std::uint32_t actionDepth = 1;
        for (std::uint32_t stepIndex = 0; stepIndex < action.stepCount;
             ++stepIndex) {
            const ActionStepProgramViewV1& step = action.steps[stepIndex];
            if (step.opcode != ActionOpcodeV1::PostAction) {
                continue;
            }
            const ActionProgramViewV1* child = std::lower_bound(
                world.actions, world.actions + world.actionCount,
                step.target.stableId,
                [](const ActionProgramViewV1& candidate,
                   VnObjectId stableId) {
                    return candidate.actionStableId < stableId;
                });
            if (child == world.actions + world.actionCount ||
                child->actionStableId != step.target.stableId ||
                child->programSemanticFingerprint !=
                    step.target.expectedProgramSemanticFingerprint) {
                return CompositeActionStatus::Invalid;
            }
            const std::uint32_t childIndex =
                static_cast<std::uint32_t>(child - world.actions);
            if (traversalDepth >= world.capacity.maxActionTriggerDepth) {
                return CompositeActionStatus::Exceeded;
            }
            const CompositeActionStatus childStatus =
                self(self, childIndex, traversalDepth + 1u);
            if (childStatus != CompositeActionStatus::Valid) {
                return childStatus;
            }
            expandedSteps += child->expandedStepOccurrenceCount;
            expandedFirings += child->expandedFiringCount;
            transitiveMask |= child->transitiveFeatureMask;
            actionDepth = std::max(actionDepth, depth[childIndex] + 1u);
            if (expandedSteps > UINT32_MAX || expandedFirings > UINT32_MAX) {
                return CompositeActionStatus::Exceeded;
            }
        }
        if (expandedSteps != action.expandedStepOccurrenceCount ||
            expandedFirings != action.expandedFiringCount ||
            transitiveMask != action.transitiveFeatureMask) {
            return CompositeActionStatus::Invalid;
        }
        if (action.expandedStepOccurrenceCount >
                world.capacity.maxActionExpandedWork ||
            actionDepth > world.capacity.maxActionTriggerDepth) {
            return CompositeActionStatus::Exceeded;
        }
        depth[index] = actionDepth;
        state[index] = 2;
        return CompositeActionStatus::Valid;
    };
    for (std::uint32_t index = 0; index < world.actionCount; ++index) {
        const CompositeActionStatus status = visit(visit, index, 1);
        if (status != CompositeActionStatus::Valid) {
            return status;
        }
    }
    return CompositeActionStatus::Valid;
}

VnResult ValidateCompositeScope(
    PackComposition::PublishedView& published,
    std::uint64_t& worldSemanticFingerprint, const std::vector<std::uint8_t>* member) {
    worldSemanticFingerprint = 0;
    const PackComposition::PublishedOwner* first = nullptr;
    std::uint64_t variableCount = 0;
    std::uint64_t propertyCount = 0;
    std::uint64_t occurrenceCount = 0;
    std::uint64_t trackCount = 0;
    std::uint64_t segmentCount = 0;
    std::uint64_t containerCount = 0;
    std::uint64_t transitionCount = 0;
    std::uint64_t actionCount = 0;
    std::uint64_t signalRelationCount = 0, signalReceiverCount = 0, musicCount = 0;
    std::uint32_t signalsVintage = 0;
    bool entryVintage = false;
    detail::PackDecodeCharge vintageStaging(published.staging.Budget());
    std::map<VnObjectId, std::uint32_t> segmentVintages, actionVintages;
    for (const PackComposition::PublishedOwner& owner : published.owners) {
        if (owner.readiness != PackOwnerReadiness::Active ||
            (member != nullptr && (*member)[&owner - published.owners.data()] == 0)) {
            continue;
        }
        entryVintage |= owner.view.sourceBodyVintage == kCurrentWorldBodyVintageV19;
        if (HasSignalTables(owner.view.sourceBodyVintage))
            signalsVintage = std::max(signalsVintage, owner.view.sourceBodyVintage);
        if (owner.view.musicProgram && !CheckedCompositeCount(&musicCount,
                static_cast<std::uint32_t>(owner.view.musicProgram->nodes.size()), UINT32_MAX))
            return VN_PACK_RESIDENT_CAPACITY;
        if (first == nullptr) {
            first = &owner;
        } else if (first->view.identity.projectId != owner.view.identity.projectId) {
            return VN_PACK_INCOMPATIBLE;
        }
        if (!CheckedCompositeCount(&variableCount, owner.view.variableCount,
                                   UINT32_MAX) ||
            !CheckedCompositeCount(&propertyCount,
                                   owner.view.playablePropertyCount,
                                   UINT32_MAX) ||
            !CheckedCompositeCount(&occurrenceCount,
                                   owner.view.playableOccurrenceCount,
                                   UINT32_MAX) ||
            !CheckedCompositeCount(&trackCount, owner.view.trackScheduleCount,
                                   UINT32_MAX) ||
            !CheckedCompositeCount(&segmentCount, owner.view.segmentScheduleCount,
                                   UINT32_MAX) ||
            !CheckedCompositeCount(&containerCount, owner.view.containerCount,
                                   UINT32_MAX) ||
            !CheckedCompositeCount(&transitionCount,
                                   owner.view.transitionCount,
                                   UINT32_MAX) ||
            !CheckedCompositeCount(&actionCount, owner.view.actionCount,
                                   UINT32_MAX) ||
            !CheckedCompositeCount(&signalRelationCount, owner.view.signalRelationCount,
                                   UINT32_MAX) ||
            !CheckedCompositeCount(&signalReceiverCount, owner.view.signalReceiverCount,
                                   UINT32_MAX)) {
            return VN_PACK_RESIDENT_CAPACITY;
        }
    }
    if (first == nullptr) {
        return VN_OK;
    }

    CompositeWorldScratch scratch;
    scratch.staging = detail::PackDecodeCharge(published.staging.Budget());
    scratch.signalStaging = detail::PackDecodeCharge(published.staging.Budget());
    detail::DecodeReserve(scratch.variables, static_cast<std::size_t>(variableCount), scratch.staging);
    detail::DecodeReserve(scratch.properties, static_cast<std::size_t>(propertyCount), scratch.staging);
    detail::DecodeReserve(scratch.occurrences, static_cast<std::size_t>(occurrenceCount), scratch.staging);
    detail::DecodeReserve(scratch.tracks, static_cast<std::size_t>(trackCount), scratch.staging);
    detail::DecodeReserve(scratch.segments, static_cast<std::size_t>(segmentCount), scratch.staging);
    detail::DecodeReserve(scratch.containers, static_cast<std::size_t>(containerCount), scratch.staging);
    detail::DecodeReserve(scratch.transitions, static_cast<std::size_t>(transitionCount), scratch.staging);
    detail::DecodeReserve(scratch.actions, static_cast<std::size_t>(actionCount), scratch.staging);
    detail::DecodeReserve(scratch.signalRelations, static_cast<std::size_t>(signalRelationCount), scratch.signalStaging);
    detail::DecodeReserve(scratch.signalReceivers, static_cast<std::size_t>(signalReceiverCount), scratch.signalStaging);
    detail::DecodeReserve(scratch.musicDefinitions, static_cast<std::size_t>(musicCount), scratch.staging);
    if (signalsVintage) scratch.view.sourceBodyVintage = signalsVintage;
    else if (entryVintage) scratch.view.sourceBodyVintage = kCurrentWorldBodyVintageV19;
    scratch.view.identity.format = first->view.identity.format;
    scratch.view.identity.projectId = first->view.identity.projectId;
    scratch.view.capacity = first->view.capacity;
    OpenCapacityTotals(scratch.view.capacity);
    for (const PackComposition::PublishedOwner& owner : published.owners) {
        if (owner.readiness != PackOwnerReadiness::Active ||
            (member != nullptr && (*member)[&owner - published.owners.data()] == 0)) {
            continue;
        }
        ExtendCapacity(scratch.view.capacity, owner.view.capacity);
        if (const auto* music = owner.view.musicProgram) {
            for (std::uint32_t i = 0; i < music->nodes.size(); ++i)
                scratch.musicDefinitions.push_back(music::DefinitionAt(*music, i));
        }
        {
            for (std::uint32_t i = 0; i < owner.view.segmentScheduleCount; ++i) {
                if (!segmentVintages.contains(owner.view.segmentSchedules[i].rootDefinition.stableId))
                    vintageStaging.AddRows<decltype(segmentVintages)::value_type>(1);
                segmentVintages.emplace(owner.view.segmentSchedules[i].rootDefinition.stableId,
                                        owner.view.sourceBodyVintage);
            }
            for (std::uint32_t i = 0; i < owner.view.actionCount; ++i) {
                if (!actionVintages.contains(owner.view.actions[i].actionStableId))
                    vintageStaging.AddRows<decltype(actionVintages)::value_type>(1);
                actionVintages.emplace(owner.view.actions[i].actionStableId, owner.view.sourceBodyVintage);
            }
        }
        scratch.view.identity.capabilityMask |=
            owner.view.identity.capabilityMask;
        if (!AppendRows(&scratch.variables, owner.view.variables,
                        owner.view.variableCount) ||
            !AppendRows(&scratch.properties, owner.view.playableProperties,
                        owner.view.playablePropertyCount) ||
            !AppendRows(&scratch.occurrences, owner.view.playableOccurrences,
                        owner.view.playableOccurrenceCount) ||
            !AppendRows(&scratch.tracks, owner.view.trackSchedules,
                        owner.view.trackScheduleCount) ||
            !AppendRows(&scratch.segments, owner.view.segmentSchedules,
                        owner.view.segmentScheduleCount) ||
            !AppendRows(&scratch.containers, owner.view.containers,
                        owner.view.containerCount) ||
            !AppendRows(&scratch.transitions, owner.view.transitions,
                        owner.view.transitionCount) ||
            !AppendRows(&scratch.actions, owner.view.actions,
                        owner.view.actionCount) ||
            !AppendRows(&scratch.signalReceivers, owner.view.signalReceivers,
                        owner.view.signalReceiverCount)) {
            return VN_BAD_PACK;
        }
        for (const auto& relation : std::span(owner.view.signalRelations, owner.view.signalRelationCount)) {
            if (relation.source.kind == SignalEndpointKindV1::Sound &&
                FindPlayableProperty(owner.view, playableproperties::ContentPropertyKindV1::Sound,
                                     relation.source.stableId)) {
                const auto* firstProvider = member == nullptr ? BinaryFind(published.index, relation.source.stableId)
                    : FindIdentityInClosure(published, *member, relation.source.stableId);
                if (firstProvider == nullptr) return VN_BAD_PACK;
                if (&published.owners[firstProvider->packSlot] != &owner) continue;
            }
            scratch.signalRelations.push_back(relation);
        }
    }

    std::sort(scratch.variables.begin(), scratch.variables.end(),
              [](const VariableDefinitionV1& left,
                 const VariableDefinitionV1& right) {
                  return left.variableId < right.variableId;
              });
    std::sort(scratch.properties.begin(), scratch.properties.end(),
              [](const PlayablePropertyProgramViewV1& left,
                 const PlayablePropertyProgramViewV1& right) {
                  return std::pair(
                             static_cast<std::uint32_t>(
                                 left.contentPropertyKind),
                             left.stableId) <
                         std::pair(
                             static_cast<std::uint32_t>(
                                 right.contentPropertyKind),
                             right.stableId);
              });
    std::sort(scratch.occurrences.begin(), scratch.occurrences.end(),
              [](const PlayableOccurrencePropertyViewV1& left,
                 const PlayableOccurrencePropertyViewV1& right) {
                  return std::tuple(
                             static_cast<std::uint32_t>(left.parentKind),
                             left.parentStableId,
                             left.stableOccurrenceOrdinal) <
                         std::tuple(
                             static_cast<std::uint32_t>(right.parentKind),
                             right.parentStableId,
                             right.stableOccurrenceOrdinal);
              });
    std::sort(scratch.tracks.begin(), scratch.tracks.end(),
              [](const TrackScheduleProgramViewV1& left,
                 const TrackScheduleProgramViewV1& right) {
                  return left.rootDefinition.stableId <
                         right.rootDefinition.stableId;
              });
    std::sort(scratch.segments.begin(), scratch.segments.end(),
              [](const SegmentScheduleProgramViewV1& left,
                 const SegmentScheduleProgramViewV1& right) {
                  return left.rootDefinition.stableId <
                         right.rootDefinition.stableId;
              });
    std::sort(scratch.containers.begin(), scratch.containers.end(),
              [](const ContainerProgramViewV3& left,
                 const ContainerProgramViewV3& right) {
                  return left.containerStableId < right.containerStableId;
              });
    std::sort(scratch.transitions.begin(), scratch.transitions.end(),
              [](const TransitionProgramViewV1& left,
                 const TransitionProgramViewV1& right) {
                  return left.ownerContainerStableId <
                         right.ownerContainerStableId;
              });
    std::sort(scratch.actions.begin(), scratch.actions.end(),
              [](const ActionProgramViewV1& left,
                 const ActionProgramViewV1& right) {
                  return left.actionStableId < right.actionStableId;
              });

    std::sort(scratch.signalRelations.begin(), scratch.signalRelations.end(),
        [](const auto& a, const auto& b) { return a.stableId < b.stableId; });
    std::sort(scratch.signalReceivers.begin(), scratch.signalReceivers.end(),
        [](const auto& a, const auto& b) {
            return std::pair(a.target.kind, a.target.stableId) <
                   std::pair(b.target.kind, b.target.stableId);
        });
    DeduplicateRows(scratch.variables, [](const auto& row) { return row.variableId; });
    DeduplicateRows(scratch.properties, [](const auto& row) { return row.stableId; });
    DeduplicateRows(scratch.occurrences, [](const auto& row) {
        return std::tuple(row.parentKind, row.parentStableId, row.stableOccurrenceOrdinal);
    });
    DeduplicateRows(scratch.tracks, [](const auto& row) { return row.rootDefinition.stableId; });
    DeduplicateRows(scratch.segments, [](const auto& row) { return row.rootDefinition.stableId; });
    DeduplicateRows(scratch.containers, [](const auto& row) { return row.containerStableId; });
    DeduplicateRows(scratch.transitions, [](const auto& row) { return row.ownerContainerStableId; });
    DeduplicateRows(scratch.actions, [](const auto& row) { return row.actionStableId; });
    // Every Pack brings the receivers of its own relations.
    DeduplicateRows(scratch.signalReceivers, [](const auto& row) {
        return std::tuple(row.target.kind, row.target.stableId, row.algorithm, row.attackMs, row.releaseMs);
    });
    const auto& capacity = scratch.view.capacity;
    if (scratch.variables.size() > capacity.maxVariableDefinitions ||
        scratch.properties.size() > capacity.maxPlayablePropertyPrograms ||
        scratch.occurrences.size() > capacity.maxPlayableOccurrencePropertyRows ||
        scratch.tracks.size() > capacity.maxTrackSchedulePrograms ||
        scratch.segments.size() > capacity.maxSegmentSchedulePrograms ||
        scratch.containers.size() > capacity.maxContainerPrograms) {
        return VN_PACK_RESIDENT_CAPACITY;
    }
    // Each owner has already passed its partition's format bounds. The union is memory-budgeted.

    for (ContainerProgramViewV3& container : scratch.containers) {
        if (container.transitionProgramIndex == UINT32_MAX) {
            continue;
        }
        const auto transition = std::lower_bound(
            scratch.transitions.begin(), scratch.transitions.end(),
            container.containerStableId,
            [](const TransitionProgramViewV1& candidate,
               VnObjectId stableId) {
                return candidate.ownerContainerStableId < stableId;
            });
        if (transition == scratch.transitions.end() ||
            transition->ownerContainerStableId !=
                container.containerStableId) {
            return VN_BAD_PACK;
        }
        container.transitionProgramIndex = static_cast<std::uint32_t>(
            transition - scratch.transitions.begin());
    }

    scratch.view.variables = scratch.variables.empty()
                                 ? nullptr
                                 : scratch.variables.data();
    scratch.view.variableCount =
        static_cast<std::uint32_t>(scratch.variables.size());
    scratch.view.playableProperties = scratch.properties.empty()
                                          ? nullptr
                                          : scratch.properties.data();
    scratch.view.playablePropertyCount =
        static_cast<std::uint32_t>(scratch.properties.size());
    scratch.view.playableOccurrences = scratch.occurrences.empty()
                                           ? nullptr
                                           : scratch.occurrences.data();
    scratch.view.playableOccurrenceCount =
        static_cast<std::uint32_t>(scratch.occurrences.size());
    scratch.view.trackSchedules =
        scratch.tracks.empty() ? nullptr : scratch.tracks.data();
    scratch.view.trackScheduleCount =
        static_cast<std::uint32_t>(scratch.tracks.size());
    scratch.view.segmentSchedules =
        scratch.segments.empty() ? nullptr : scratch.segments.data();
    scratch.view.segmentScheduleCount =
        static_cast<std::uint32_t>(scratch.segments.size());
    scratch.view.containers =
        scratch.containers.empty() ? nullptr : scratch.containers.data();
    scratch.view.containerCount =
        static_cast<std::uint32_t>(scratch.containers.size());
    scratch.view.transitions =
        scratch.transitions.empty() ? nullptr : scratch.transitions.data();
    scratch.view.transitionCount =
        static_cast<std::uint32_t>(scratch.transitions.size());
    scratch.view.actions =
        scratch.actions.empty() ? nullptr : scratch.actions.data();
    scratch.view.actionCount =
        static_cast<std::uint32_t>(scratch.actions.size());
    scratch.view.signalRelations = scratch.signalRelations.empty()
        ? nullptr : scratch.signalRelations.data();
    scratch.view.signalRelationCount = static_cast<std::uint32_t>(scratch.signalRelations.size());
    scratch.view.signalReceivers = scratch.signalReceivers.empty()
        ? nullptr : scratch.signalReceivers.data();
    scratch.view.signalReceiverCount = static_cast<std::uint32_t>(scratch.signalReceivers.size());
    auto& definitions = scratch.musicDefinitions;
    std::sort(definitions.begin(), definitions.end(), [](const auto& a, const auto& b) {
        return std::pair(a.id, a.fingerprint) < std::pair(b.id, b.fingerprint);
    });
    for (std::size_t i = 1; i < definitions.size(); ++i) {
        const auto& a = definitions[i - 1];
        const auto& b = definitions[i];
        if (a.id == b.id && ((member && a.fingerprint != b.fingerprint) ||
                             a.stemFingerprint != b.stemFingerprint))
            return VN_BAD_PACK;
    }
    definitions.erase(std::unique(definitions.begin(), definitions.end(),
        [](const auto& a, const auto& b) { return a.id == b.id; }), definitions.end());
    scratch.view.musicDefinitions = definitions;
    scratch.view.identity.runtimeSemanticFingerprint =
        signalsVintage == kCurrentWorldBodyVintageV22 ? ComputeCurrentWorldFingerprintV8(scratch.view)
                       : signalsVintage ? ComputeCurrentWorldFingerprintV7(scratch.view)
                       : entryVintage ? ComputeCurrentWorldFingerprintV6(scratch.view)
                                      : ComputeCurrentWorldFingerprintV5(scratch.view);

    if (member != nullptr) {
        const auto actions = ValidateCompositeActions(scratch.view, published.staging.Budget());
        if (actions == CompositeActionStatus::Invalid) return VN_BAD_PACK;
        if (actions == CompositeActionStatus::Exceeded) return VN_PACK_RESIDENT_CAPACITY;
    } else {
        for (std::size_t i = 1; i < scratch.signalRelations.size(); ++i)
            if (scratch.signalRelations[i - 1].stableId == scratch.signalRelations[i].stableId) return VN_BAD_PACK;
        for (std::size_t i = 1; i < scratch.signalReceivers.size(); ++i) {
            const auto& left = scratch.signalReceivers[i - 1].target;
            const auto& right = scratch.signalReceivers[i].target;
            if (left.kind == right.kind && left.stableId == right.stableId) return VN_BAD_PACK;
        }
    }

    std::vector<std::uint32_t> segmentVersions, actionVersions;
    {
        detail::DecodeReserve(segmentVersions, scratch.segments.size(), vintageStaging);
        detail::DecodeReserve(actionVersions, scratch.actions.size(), vintageStaging);
        for (const auto& segment : scratch.segments)
            segmentVersions.push_back(segmentVintages.at(segment.rootDefinition.stableId));
        for (const auto& action : scratch.actions)
            actionVersions.push_back(actionVintages.at(action.actionStableId));
    }
    const detail::CompositeWorldVintagesV1 vintages{segmentVersions, actionVersions, entryVintage};
    const auto status = member == nullptr
        ? detail::ValidateCurrentWorldAggregateV1(scratch.view, published.staging.Budget())
        : detail::ValidateCurrentWorldCompositeV1(scratch.view, vintages, published.staging.Budget());
    switch (status) {
    case WorldInstallStatus::Ok:
        worldSemanticFingerprint =
            scratch.view.identity.runtimeSemanticFingerprint;
        if (member == nullptr) {
            published.signalRelations.swap(scratch.signalRelations);
            published.signalReceivers.swap(scratch.signalReceivers);
            published.staging.Merge(std::move(scratch.signalStaging));
        }
        return VN_OK;
    case WorldInstallStatus::InvalidFormat:
        return VN_PACK_INCOMPATIBLE;
    case WorldInstallStatus::Capacity:
        return VN_PACK_RESIDENT_CAPACITY;
    case WorldInstallStatus::CapabilityUnavailable:
        return VN_CAPABILITY_UNAVAILABLE;
    default:
        return VN_BAD_PACK;
    }
}

VnResult ValidateCompositeWorld(PackComposition::PublishedView& published,
                               std::uint64_t& worldSemanticFingerprint, std::size_t maxPacks) {
    for (std::uint32_t slot = 0; slot < published.owners.size(); ++slot) {
        if (published.owners[slot].readiness != PackOwnerReadiness::Active) continue;
        detail::PackDecodeCharge charge(published.staging.Budget());
        std::vector<std::uint8_t> member;
        const auto closure = BuildDeclaredClosure(published, slot, maxPacks, &member, charge);
        if (closure != VN_OK) return closure;
        std::uint64_t ignored = 0;
        const auto valid = ValidateCompositeScope(published, ignored, &member);
        if (valid != VN_OK) return valid;
    }
    const auto aggregate = ValidateCompositeScope(published, worldSemanticFingerprint, nullptr);
    if (aggregate != VN_OK) return aggregate;
    detail::PackDecodeCharge charge(published.staging.Budget());
    std::vector<const PackComposition::PublishedOwner*> owners;
    detail::DecodeReserve(owners, published.owners.size(), charge);
    for (const auto& owner : published.owners)
        if (owner.readiness == PackOwnerReadiness::Active) owners.push_back(&owner);
    std::sort(owners.begin(), owners.end(), [](const auto* a, const auto* b) {
        return a->packStableId < b->packStableId;
    });
    if (owners.empty()) { worldSemanticFingerprint = 0; return VN_OK; }
    std::uint64_t hash = Fnv1a64(nullptr, 0);
    for (const auto* owner : owners) {
        std::uint8_t bytes[24];
        StoreLE64(bytes, owner->packStableId);
        StoreLE64(bytes + 8, owner->view.identity.runtimeSemanticFingerprint);
        StoreLE64(bytes + 16, owner->view.sourceBodyVintage);
        hash = Fnv1a64(bytes, sizeof(bytes), hash);
    }
    worldSemanticFingerprint = hash;
    return VN_OK;
}

const PackCanonicalImage::VariablePolicyOverlay* FindVariablePolicyOverlay(
    const PackComposition::PublishedView& published, VnObjectId variableId) {
    for (const auto& overlay : published.catalog.variablePolicyOverlays) {
        if (overlay.variableId == variableId) {
            return &overlay;
        }
    }
    for (const auto& owner : published.owners) {
        if (!owner.hasVariablePolicyOverlay) {
            continue;
        }
        for (const auto& overlay : owner.variablePolicyOverlays) {
            if (overlay.variableId == variableId) {
                return &overlay;
            }
        }
    }
    return nullptr;
}

const VariableDefinitionV1* FindPublishedVariable(
    const PackComposition::PublishedView& published, VnObjectId variableId) {
    for (const auto& owner : published.owners) {
        if (owner.readiness != PackOwnerReadiness::Active ||
            owner.view.variables == nullptr) {
            continue;
        }
        for (std::uint32_t i = 0; i < owner.view.variableCount; ++i) {
            if (owner.view.variables[i].variableId == variableId) {
                return &owner.view.variables[i];
            }
        }
    }
    return nullptr;
}

const PackComposition::PublishedOwner* FindInitOwner(
    const PackComposition::PublishedView& published) {
    if (published.initPackStableId == 0) {
        return nullptr;
    }
    for (const auto& owner : published.owners) {
        if (owner.packStableId == published.initPackStableId) {
            return &owner;
        }
    }
    return nullptr;
}

VnResult ValidateInitVariablePolicy(
    const PackComposition::PublishedView& published) {
    const auto* initOwner = FindInitOwner(published);
    bool hasOverlay = published.catalog.hasVariablePolicyOverlay;
    detail::PackDecodeCharge scratch(published.staging.Budget());
    std::vector<const PackCanonicalImage::VariablePolicyOverlay*> overlayRows;
    std::size_t overlaySlots = 0;
    const auto addOverlays =
        [&overlayRows, &scratch, &overlaySlots](
            const std::vector<PackCanonicalImage::VariablePolicyOverlay>&
                rows) {
            for (const auto& row : rows) {
                bool seen = false;
                for (const auto* existing : overlayRows) {
                    if (existing->variableId == row.variableId) {
                        seen = true;
                        break;
                    }
                }
                if (!seen) {
                    detail::DecodeAppend(overlayRows, &row, scratch, overlaySlots);
                }
            }
        };
    addOverlays(published.catalog.variablePolicyOverlays);
    if (initOwner != nullptr && initOwner->hasVariablePolicyOverlay) {
        hasOverlay = true;
        addOverlays(initOwner->variablePolicyOverlays);
    }
    if (!hasOverlay) {
        if (initOwner != nullptr && UsesSharedInit(initOwner->view.sourceBodyVintage) &&
            initOwner->view.variableCount != 0) {
            return VN_VARIABLE_POLICY_INCOMPLETE;
        }
        return VN_OK;
    }

    std::vector<VnObjectId> initIds;
    if (initOwner != nullptr &&
        initOwner->readiness == PackOwnerReadiness::Active &&
        initOwner->view.variables != nullptr) {
        detail::DecodeReserve(initIds, initOwner->view.variableCount, scratch);
        for (std::uint32_t i = 0; i < initOwner->view.variableCount; ++i) {
            initIds.push_back(initOwner->view.variables[i].variableId);
        }
    }
    std::sort(initIds.begin(), initIds.end());
    initIds.erase(std::unique(initIds.begin(), initIds.end()), initIds.end());

    std::vector<VnObjectId> overlayIds;
    detail::DecodeReserve(overlayIds, overlayRows.size(), scratch);
    for (const auto* overlay : overlayRows) {
        overlayIds.push_back(overlay->variableId);
    }
    std::sort(overlayIds.begin(), overlayIds.end());
    if (initIds != overlayIds) {
        return VN_VARIABLE_POLICY_INCOMPLETE;
    }

    for (const auto* overlay : overlayRows) {
        const auto* variable =
            FindPublishedVariable(published, overlay->variableId);
        if (variable == nullptr) {
            return VN_VARIABLE_POLICY_INCOMPLETE;
        }
        for (const auto& label : overlay->labels)
            if (label.anchor < variable->rangeMin || label.anchor > variable->rangeMax)
                return VN_BAD_PACK;
        const std::int32_t* anchors =
            overlay->discreteAnchors.empty()
                ? nullptr
                : overlay->discreteAnchors.data();
        std::uint64_t recomputed = 0;
        if (!ComputeVariableExecutionFingerprintV1(
                variable->variableId,
                static_cast<std::uint8_t>(variable->kind),
                1,
                overlay->writers, variable->rangeMin, variable->rangeMax,
                variable->defaultValue, anchors,
                static_cast<std::uint32_t>(overlay->discreteAnchors.size()),
                &recomputed) ||
            recomputed != overlay->executionFingerprint) {
            return VN_BAD_PACK;
        }
    }
    return VN_OK;
}

VnResult ValidateVariableRequirements(
    const PackComposition::PublishedView& published) {
    for (const auto& owner : published.owners) {
        if (!owner.hasVariableRequirements) {
            continue;
        }
        for (const auto& requirement : owner.variableRequirements) {
            if (requirement.identityClass != 1) {
                return VN_BAD_PACK;
            }
            const auto* overlay =
                FindVariablePolicyOverlay(published, requirement.stableId);
            const auto* variable =
                FindPublishedVariable(published, requirement.stableId);
            if (overlay == nullptr || variable == nullptr) {
                return VN_BAD_PACK;
            }
            const std::int32_t* anchors =
                overlay->discreteAnchors.empty()
                    ? nullptr
                    : overlay->discreteAnchors.data();
            std::uint64_t recomputed = 0;
            if (!ComputeVariableExecutionFingerprintV1(
                    variable->variableId,
                    static_cast<std::uint8_t>(variable->kind),
                    1,
                    overlay->writers, variable->rangeMin, variable->rangeMax,
                    variable->defaultValue, anchors,
                    static_cast<std::uint32_t>(overlay->discreteAnchors.size()),
                    &recomputed) ||
                recomputed != requirement.expectedExecutionFingerprint
                || (requirement.expectedLabelMappingFingerprint != 0
                    && requirement.expectedLabelMappingFingerprint != overlay->labelMappingFingerprint)) {
                return VN_BAD_PACK;
            }
        }
    }
    return VN_OK;
}

VnResult ValidateCrossOwnerReferences(
    PackComposition::PublishedView& published, std::size_t maxPacks) {
    for (std::uint32_t slot = 0; slot < published.owners.size(); ++slot) {
        if (published.owners[slot].readiness != PackOwnerReadiness::Active) {
            continue;
        }
        detail::PackDecodeCharge memberCharge(published.staging.Budget());
        std::vector<std::uint8_t> member;
        const VnResult closure =
            BuildDeclaredClosure(published, slot, maxPacks, &member, memberCharge);
        if (closure != VN_OK) {
            return closure;
        }
        // A declared lookup range must never select between two versions of
        // one identity. Media variants are allowed only across independent owners.
        detail::PackDecodeCharge comparison(published.staging.Budget());
        std::vector<std::uint8_t> leftBytes, rightBytes;
        std::size_t leftSlots = 0, rightSlots = 0;
        const PackComposition::IdentityIndexEntry* previous = nullptr;
        for (const auto& entry : published.index) {
            if (member[entry.packSlot] == 0) continue;
            if (previous != nullptr && previous->stableId == entry.stableId) {
                const auto left = EncodeIdentityDefinition(published.owners[previous->packSlot],
                    *previous, leftBytes, comparison, leftSlots);
                const auto right = EncodeIdentityDefinition(published.owners[entry.packSlot],
                    entry, rightBytes, comparison, rightSlots);
                if (left == WorldInstallStatus::Capacity || right == WorldInstallStatus::Capacity)
                    return VN_PACK_RESIDENT_CAPACITY;
                if (left != WorldInstallStatus::Ok || right != WorldInstallStatus::Ok || leftBytes != rightBytes)
                    return VN_BAD_PACK;
            }
            previous = &entry;
        }
        const VnResult refs =
            ValidateOwnerExternalRefs(published, slot, member);
        if (refs != VN_OK) {
            return refs;
        }
        const VnResult ancestors = ValidateStructuralAncestorRefs(
            published, member, published.owners[slot].view);
        if (ancestors != VN_OK) {
            return ancestors;
        }
    }
    return VN_OK;
}

VnResult BuildPublishedResourceClosure(
    const PackComposition::PublishedView* published, const PackPartitionLease& lease,
    PackResourceRevisionToken* outTokens, std::size_t tokenCapacity,
    std::size_t* outTokenCount) noexcept {
    using PublishedOwner = PackComposition::PublishedOwner;
    if (outTokenCount == nullptr ||
        (tokenCapacity != 0 && outTokens == nullptr)) {
        return VN_INVALID_ARG;
    }
    *outTokenCount = 0;
    if (published == nullptr || lease.resourceToken == 0) {
        return VN_CONTENT_NOT_LOADED;
    }
    const auto ownerForToken = [&](PackResourceRevisionToken token)
        -> const PublishedOwner* {
        for (const PublishedOwner& owner : published->owners) {
            if (owner.readiness == PackOwnerReadiness::Active &&
                owner.resourceToken == token) {
                return &owner;
            }
        }
        return nullptr;
    };
    const PublishedOwner* root = ownerForToken(lease.resourceToken);
    if (root == nullptr || root->handle != lease.handle ||
        root->packStableId != lease.packStableId) {
        return VN_CONTENT_NOT_LOADED;
    }
    if (tokenCapacity == 0) {
        return VN_BACKPRESSURE;
    }
    outTokens[0] = root->resourceToken;
    std::size_t count = 1;
    for (std::size_t cursor = 0; cursor < count; ++cursor) {
        const PublishedOwner* consumer = ownerForToken(outTokens[cursor]);
        if (consumer == nullptr) {
            return VN_CONTENT_NOT_LOADED;
        }
        for (const PackDependencyEdge& edge : consumer->dependencyEdges) {
            const std::uint64_t providerStableId =
                edge.prerequisitePackStableId;
            const PublishedOwner* provider = nullptr;
            for (const PublishedOwner& candidate : published->owners) {
                if (candidate.readiness == PackOwnerReadiness::Active &&
                    candidate.packStableId == providerStableId) {
                    provider = &candidate;
                    break;
                }
            }
            if (provider == nullptr || provider->resourceToken == 0) {
                return VN_CONTENT_NOT_LOADED;
            }
            bool duplicate = false;
            for (std::size_t i = 0; i < count; ++i) {
                if (outTokens[i] == provider->resourceToken) {
                    duplicate = true;
                    break;
                }
            }
            if (duplicate) {
                continue;
            }
            if (count == tokenCapacity) {
                return VN_BACKPRESSURE;
            }
            outTokens[count++] = provider->resourceToken;
        }
    }
    *outTokenCount = count;
    return VN_OK;
}

VnResult ValidateEffectPresetReferences(const PackComposition::PublishedView& published) {
    for (const auto& owner : published.owners) {
        if (owner.readiness != PackOwnerReadiness::Active) continue;
        bool usesPreset = false;
        const auto validate = [&](const PlayablePropertyPayloadViewV1& payload) {
            for (std::uint32_t i = 0; i < payload.effectNodeCount; ++i) {
                const auto& node = payload.effectNodes[i];
                if (node.presetId == VnObjectId{}) continue;
                usesPreset = true;
                const auto found = std::find_if(published.catalog.effectPresets.begin(),
                    published.catalog.effectPresets.end(), [&](const auto& preset) {
                        return preset.header.presetId == node.presetId;
                    });
                if (found == published.catalog.effectPresets.end()) return false;
            }
            return true;
        };
        for (std::uint32_t i = 0; i < owner.view.playablePropertyCount; ++i) {
            const auto& property = owner.view.playableProperties[i];
            if (!validate(property.payload)) return VN_BAD_PACK;
            for (std::uint32_t a = 0; a < property.structuralAncestorCount; ++a)
                if (!validate(property.structuralAncestors[a].payload)) return VN_BAD_PACK;
        }
        for (std::uint32_t i = 0; i < owner.view.playableOccurrenceCount; ++i)
            if (!validate(owner.view.playableOccurrences[i].payload)) return VN_BAD_PACK;
        if (usesPreset && owner.packStableId != published.initPackStableId &&
            !std::any_of(owner.dependencyEdges.begin(), owner.dependencyEdges.end(),
                [&](const auto& edge) {
                    return edge.edgeKind == HK_PACK_DEPENDENCY_EDGE_KIND_INIT && edge.required01 == 1 &&
                        edge.prerequisitePackStableId == published.initPackStableId;
                })) return VN_BAD_PACK;
    }
    return VN_OK;
}

VnResult BuildPlaybackOwnerStore(PackComposition::PublishedView& published,
                                 std::size_t maxPacks,
                                 std::uint64_t worldSemanticFingerprint,
                                 const PackAttenuationBindingMapV1& attenuationBindings) {
    auto store = std::make_shared<PackPlaybackOwnerStore>();
    store->worldSemanticFingerprint = worldSemanticFingerprint;
    published.staging.AddRows<PackAttenuationBindingMapV1::Binding>(attenuationBindings.entries.size());
    store->attenuationBindings = attenuationBindings;
    store->effectPresetStaging = detail::PackDecodeCharge(published.staging.Budget());
    detail::DecodeReserve(store->effectPresets, published.catalog.effectPresets.size(), store->effectPresetStaging);
    for (const auto& source : published.catalog.effectPresets) {
        PackEffectPresetSnapshot preset;
        preset.presetId = source.header.presetId;
        preset.effectType = source.header.effectType;
        detail::DecodeReserve(preset.parameters, source.parameters.size(), store->effectPresetStaging);
        for (const auto& parameter : source.parameters)
            preset.parameters.push_back({parameter.paramId, parameter.valueBits});
        store->effectPresets.push_back(std::move(preset));
    }
    std::sort(store->effectPresets.begin(), store->effectPresets.end(),
        [](const auto& left, const auto& right) { return left.presetId < right.presetId; });
    store->owners.resize(published.owners.size());
    detail::PackDecodeCharge scratch(published.staging.Budget());
    const bool needsSummary = std::any_of(published.owners.begin(), published.owners.end(), [](const auto& owner) {
        return owner.readiness == PackOwnerReadiness::Active && owner.view.sourceBodyVintage == kCurrentWorldBodyVintageV19;
    });
    std::size_t summarySlots = 0;
    for (std::uint32_t slot = 0; slot < published.owners.size(); ++slot) {
        const PackComposition::PublishedOwner& owner = published.owners[slot];
        PackPlaybackOwnerStore::Owner& stored = store->owners[slot];
        stored.snapshot.packStableId = owner.packStableId;
        stored.snapshot.handle = owner.handle;
        stored.snapshot.contentRevision = owner.contentRevision;
        stored.snapshot.partitionRevision = owner.partitionRevision;
        stored.snapshot.resourceRevision = owner.resourceRevision;
        stored.snapshot.resourceToken = owner.resourceToken;
        stored.snapshot.definitionBody = owner.body;
        stored.snapshot.definitionView = owner.view;
        stored.snapshot.voiceBindings = owner.voiceBindings;
        if (owner.readiness != PackOwnerReadiness::Active) {
            continue;
        }
        detail::PackDecodeCharge memberCharge(published.staging.Budget());
        std::vector<std::uint8_t> member;
        const VnResult closure =
            BuildDeclaredClosure(published, slot, maxPacks, &member, memberCharge);
        if (closure != VN_OK) {
            return closure;
        }
        if (needsSummary) {
            std::vector<ContainerWorldInstallViewV1> worlds;
            std::vector<ProgramCapabilitySummaryV1> summaries;
            detail::DecodeReserve(worlds, published.owners.size(), memberCharge);
            for (std::size_t i = 0; i < member.size(); ++i)
                if (member[i] != 0) worlds.push_back(published.owners[i].view);
            if (worlds.size() > UINT32_MAX || !BuildProgramCapabilitySummariesWithBudget(
                    worlds.data(), static_cast<std::uint32_t>(worlds.size()), summaries,
                    published.staging.Budget(), true)) return VN_BAD_PACK;
            for (const auto& summary : summaries) {
                const auto found = std::find_if(store->programCapabilities.begin(), store->programCapabilities.end(),
                    [&](const auto& row) { return row.kind == summary.kind && row.stableId == summary.stableId; });
                if (found != store->programCapabilities.end()) {
                    if (found->initialClosureCapabilities != summary.initialClosureCapabilities) return VN_BAD_PACK;
                } else detail::DecodeAppend(store->programCapabilities, summary, published.staging, summarySlots);
            }
        }
        for (std::uint32_t ownerSlot = 0; ownerSlot < member.size();
             ++ownerSlot) {
            if (member[ownerSlot] != 0) {
                stored.closureOwnerSlots.push_back(ownerSlot);
            }
        }
        if (owner.resourceToken != 0) {
            auto tokens = std::make_shared<std::vector<PackResourceRevisionToken>>(stored.closureOwnerSlots.size());
            PackPartitionLease lease{};
            lease.handle = owner.handle;
            lease.packStableId = owner.packStableId;
            lease.resourceToken = owner.resourceToken;
            std::size_t count = 0;
            const auto resources = BuildPublishedResourceClosure(&published, lease, tokens->data(), tokens->size(), &count);
            if (resources == VN_OK) {
                tokens->resize(count);
                stored.resourceTokens = std::move(tokens);
            } else if (resources != VN_CONTENT_NOT_LOADED) return resources;
        }
    }
    std::sort(store->programCapabilities.begin(), store->programCapabilities.end(), [](const auto& a, const auto& b) {
        return std::pair(a.kind, a.stableId) < std::pair(b.kind, b.stableId);
    });
    const auto musicStatus = music::BuildMusicIndex(published, *store);
    if (musicStatus != VN_OK) return musicStatus;
    published.playbackStore = std::move(store);
    return VN_OK;
}

} // namespace

PackComposition::PackComposition(std::uint64_t generationFloor)
    : generationFloor_(generationFloor), originalLeaseIncarnation_(IssueOriginalPackIncarnation()) {}

bool PackComposition::PrepareLeaseStorage(std::uint32_t count) const noexcept {
    return leases_.ConstructThrough(count, [&](std::uint32_t required) noexcept {
        return originalLeaseRecords_.ConstructThrough(required) && frozenClosures_.ConstructThrough(required);
    });
}

PackComposition::~PackComposition() {
    for (auto& record : originalLeaseRecords_) {
        if (record.handle == nullptr) continue;
        record.handle->owner_ = nullptr;
        record.handle->lastPhase_ = OriginalLeasePhase::QuiescedDisposed;
        record.handle = nullptr;
    }
}

PackComposition::OriginalLeaseEpisode::~OriginalLeaseEpisode() { Detach(); }
PackComposition::OriginalLeaseEpisode::OriginalLeaseEpisode(OriginalLeaseEpisode&& other) noexcept {
    MoveFrom(other);
}
PackComposition::OriginalLeaseEpisode& PackComposition::OriginalLeaseEpisode::operator=(OriginalLeaseEpisode&& other) noexcept {
    if (this != &other) { Detach(); MoveFrom(other); }
    return *this;
}
void PackComposition::OriginalLeaseEpisode::MoveFrom(OriginalLeaseEpisode& other) noexcept {
    owner_ = other.owner_; index_ = other.index_; token_ = other.token_;
    incarnation_ = other.incarnation_; lastPhase_ = other.lastPhase_;
    if (owner_ != nullptr) {
        assert(owner_->MatchesOriginalLease(other));
        owner_->originalLeaseRecords_[index_].handle = this;
    }
    other.owner_ = nullptr; other.index_ = SIZE_MAX; other.token_ = 0;
    other.incarnation_ = 0; other.lastPhase_ = OriginalLeasePhase::Unissued;
}
void PackComposition::OriginalLeaseEpisode::Detach() noexcept {
    if (owner_ != nullptr && owner_->MatchesOriginalLease(*this)) {
        auto& record = owner_->originalLeaseRecords_[index_];
        record.handle = nullptr;
        record.phase = OriginalLeasePhase::Faulted;
        lastPhase_ = record.phase;
    }
    owner_ = nullptr; index_ = SIZE_MAX; token_ = 0; incarnation_ = 0;
}
bool PackComposition::OriginalLeaseEpisode::Valid() const noexcept {
    return owner_ != nullptr && owner_->MatchesOriginalLease(*this);
}
PackComposition::OriginalLeasePhase PackComposition::OriginalLeaseEpisode::Phase() const noexcept {
    return Valid() ? owner_->originalLeaseRecords_[index_].phase : lastPhase_;
}
PackPartitionLease PackComposition::OriginalLeaseEpisode::OriginalLease() const noexcept {
    return Valid() ? owner_->originalLeaseRecords_[index_].lease : PackPartitionLease{};
}
bool PackComposition::MatchesOriginalLease(const OriginalLeaseEpisode& original) const noexcept {
    if (original.owner_ != this || original.incarnation_ != originalLeaseIncarnation_ ||
        original.index_ >= originalLeaseRecords_.size()) return false;
    const auto& record = originalLeaseRecords_[original.index_];
    return record.active && record.handle == &original && record.lease.leaseToken == original.token_;
}
bool PackComposition::SameFullOriginalLease(const PackPartitionLease& a, const PackPartitionLease& b) noexcept {
    return SameLease(a, b) && a.compositeGeneration == b.compositeGeneration;
}
bool PackComposition::HasOriginalLeaseEpisode(const PackPartitionLease& lease) const noexcept {
    for (const auto& record : originalLeaseRecords_)
        if (record.active && SameLeaseIdentity(record.lease, lease)) return true;
    return false;
}
bool PackComposition::BindOriginalResources(OriginalLeaseEpisode& original, void* receiver,
    PackResourceClosureToken resource) const noexcept {
    if (!MatchesOriginalLease(original) || receiver == nullptr || resource == 0) return false;
    auto& record = originalLeaseRecords_[original.index_];
    if (record.phase != OriginalLeasePhase::Preparing || record.resourceReceiver != nullptr) return false;
    record.resourceReceiver = receiver; record.acquiredResource = resource;
    return true;
}
VnResult PackComposition::EndOriginalDefinition(std::size_t index) const noexcept {
    if (index >= originalLeaseRecords_.size()) return VN_STALE_HANDLE;
    auto& record = originalLeaseRecords_[index];
    if (!record.active || record.definitionEnded) return VN_STALE_HANDLE;
    auto& row = leases_[index];
    const bool prepared = row.state == LeaseState::Prepared && row.refs == 0;
    const bool live = row.state == LeaseState::Live && row.refs == 1;
    if ((!prepared && !live) || !SameFullOriginalLease(row.lease, record.lease)) {
        record.definitionResult = VN_STALE_HANDLE;
        record.phase = OriginalLeasePhase::Faulted;
        return record.definitionResult;
    }
    ClearLeaseRow(row);
    record.definitionEnded = true; record.definitionResult = VN_OK;
    if (record.phase != OriginalLeasePhase::Faulted) record.phase = OriginalLeasePhase::DefinitionEnded;
    return VN_OK;
}
VnResult PackComposition::DischargeOriginalLease(OriginalLeaseEpisode& original) const noexcept {
    if (!MatchesOriginalLease(original)) return VN_STALE_HANDLE;
    auto& record = originalLeaseRecords_[original.index_];
    if (!record.definitionEnded || (record.resourceReceiver != nullptr && !record.resourceReturned) ||
        record.phase == OriginalLeasePhase::Faulted) return VN_RUNTIME_RECREATE_REQUIRED;
    --SliceOccupied(record.tag);
    record.active = false; record.phase = OriginalLeasePhase::Released; record.handle = nullptr;
    original.lastPhase_ = record.phase; original.owner_ = nullptr;
    original.index_ = SIZE_MAX; original.token_ = 0; original.incarnation_ = 0;
    return VN_OK;
}
VnResult PackComposition::AbortOriginalPreparedLease(OriginalLeaseEpisode& original) const noexcept {
    if (!MatchesOriginalLease(original)) return VN_STALE_HANDLE;
    const auto& record = originalLeaseRecords_[original.index_];
    if (record.phase != OriginalLeasePhase::Preparing || record.resourceReceiver != nullptr) return VN_IN_USE;
    const auto ended = EndOriginalDefinition(original.index_);
    return ended == VN_OK ? DischargeOriginalLease(original) : ended;
}
void PackComposition::QuiesceOriginalLease(std::size_t index) const noexcept {
    auto& record = originalLeaseRecords_[index];
    if (!record.active) return;
    if (!record.definitionEnded) (void)EndOriginalDefinition(index);
    if (record.definitionEnded) --SliceOccupied(record.tag);
    if (record.handle != nullptr) {
        record.handle->owner_ = nullptr;
        record.handle->lastPhase_ = OriginalLeasePhase::QuiescedDisposed;
    }
    record.handle = nullptr; record.active = false;
    record.phase = OriginalLeasePhase::QuiescedDisposed;
}

VnResult PackComposition::EnterPackAuthority() noexcept {
    if (authority_ == PackAuthorityMode::DirectWorld) {
        return VN_AUTHORITY_CONFLICT;
    }
    authority_ = PackAuthorityMode::Pack;
    return VN_OK;
}

VnResult PackComposition::EnterDirectWorldAuthority() noexcept {
    if (authority_ == PackAuthorityMode::Pack) {
        return VN_AUTHORITY_CONFLICT;
    }
    authority_ = PackAuthorityMode::DirectWorld;
    return VN_OK;
}

namespace {
void ChargeOverlays(detail::PackDecodeCharge& charge,
    const std::vector<PackCanonicalImage::VariablePolicyOverlay>& source) {
    charge.AddRows<PackCanonicalImage::VariablePolicyOverlay>(source.size());
    for (const auto& row : source) {
        charge.AddRows<std::int32_t>(row.discreteAnchors.size());
        charge.AddRows<VariableLabelDefinitionV1>(row.labels.size());
    }
}
template<class Owner>
void ChargeOwnerCopies(detail::PackDecodeCharge& charge, const Owner& source) {
    charge.AddRows<PackDependencyEdge>(source.dependencyEdges.size());
    ChargeOverlays(charge, source.variablePolicyOverlays);
    charge.AddRows<PackCanonicalImage::VariableRequirement>(source.variableRequirements.size());
    charge.AddRows<VnBindingId>(source.bindingManifest.definitionIds.size());
    charge.AddRows<PackBindingAttachmentEntry>(source.bindingManifest.attachments.size());
}
} // namespace

PackComposition::CandidateOwner PackComposition::Keep(const PublishedOwner& existing,
    const detail::PackDecodeBudget& budget) {
        CandidateOwner keep;
        keep.staging = detail::PackDecodeCharge(budget);
        ChargeOwnerCopies(keep.staging, existing);
        keep.packStableId = existing.packStableId;
        keep.contentHash = existing.contentHash;
        keep.setMember = existing.setMember;
        keep.handle = existing.handle;
        keep.contentRevision = existing.contentRevision;
        keep.partitionRevision = existing.partitionRevision;
        keep.resourceRevision = existing.resourceRevision;
        keep.resourceToken = existing.resourceToken;
        keep.slotIndex = existing.slotIndex;
        keep.readiness = PackOwnerReadiness::Active;
        keep.body = existing.body;
        keep.view = existing.view;
        keep.partitionBodyVintage = existing.view.sourceBodyVintage;
        keep.voiceLimits = existing.voiceLimits;
        keep.voiceBindings = existing.voiceBindings;
        keep.definitionBytes = existing.definitionBytes;
        keep.staging.AddRows<VnObjectId>(existing.residentSounds.size());
        keep.residentSounds = existing.residentSounds;
        keep.hasPartition = existing.body != nullptr;
        keep.dependencyEdges = existing.dependencyEdges;
        keep.variablePolicyOverlays = existing.variablePolicyOverlays;
        keep.hasVariablePolicyOverlay = existing.hasVariablePolicyOverlay;
        keep.variableRequirements = existing.variableRequirements;
        keep.hasVariableRequirements = existing.hasVariableRequirements;
        keep.hasBusDefinitionSnapshot = existing.hasBusDefinitionSnapshot;
        keep.busDefinitionSnapshotHeader = existing.busDefinitionSnapshotHeader;
        keep.requirementTriple = existing.requirementTriple;
        keep.partitionTriple = existing.partitionTriple;
        keep.bindingManifest = existing.bindingManifest;
        return keep;
    }

VnResult PackComposition::PrepareCandidate(const PackCanonicalImage& image,
                                           VnPackHandle handle,
                                           CandidateOwner* out,
                                           PackResourceRevisionToken resourceToken) const {
    if (out == nullptr || !image.hasRequirement || image.packStableId == 0) {
        return VN_INVALID_ARG;
    }
    CandidateOwner candidate;
    candidate.staging = detail::PackDecodeCharge(image.staging.Budget());
    auto& staging = candidate.staging;
    if (image.hasPartition) staging.Add(image.partitionBody.size());
    const auto bindingCount = std::count_if(image.bindingAttachments.begin(), image.bindingAttachments.end(),
        [](const auto& row) { return row.scopeKind == VN_TARGET_SCOPE_VOICE; });
    staging.AddRows<std::vector<PackVoiceBinding>>(1);
    staging.AddRows<PackVoiceBinding>(static_cast<std::size_t>(bindingCount));
    staging.AddRows<VnBindingId>(image.bindingDefinitions.size());
    staging.AddRows<PackBindingAttachmentEntry>(image.bindingAttachments.size());
    const auto dependencyCount = std::count_if(image.dependencyEdges.begin(), image.dependencyEdges.end(),
        [](const auto& edge) { return edge.required01 != 0; });
    staging.AddRows<PackDependencyEdge>(static_cast<std::size_t>(dependencyCount));
    ChargeOverlays(staging, image.variablePolicyOverlays);
    staging.AddRows<PackCanonicalImage::VariableRequirement>(image.variableRequirements.size());
    candidate.packStableId = image.packStableId;
    candidate.handle = handle;
    candidate.contentRevision = image.requirement.packContentRevision;
    candidate.partitionRevision = image.requirement.definitionPartitionRevision;
    candidate.resourceRevision = image.requirement.resourceClosureRevision;
    candidate.resourceToken = resourceToken;
    candidate.slotIndex = static_cast<std::uint32_t>(handle);
    candidate.hasPartition = image.hasPartition;
    if (!image.soundMediaReferences.empty()) {
        detail::DecodeReserve(candidate.residentSounds, image.soundMediaReferences.size(), staging);
        for (const auto& ref : image.soundMediaReferences)
            if (ref.loadMode == HK_PACK_MEDIA_LOAD_RESIDENT) candidate.residentSounds.push_back(ref.soundId);
    } else {
        detail::DecodeReserve(candidate.residentSounds, image.media.size(), staging);
        for (const auto& media : image.media)
            if (!media.explicitMediaReference) candidate.residentSounds.push_back(media.soundId);
    }
    std::sort(candidate.residentSounds.begin(), candidate.residentSounds.end());
    if (image.hasPartition) {
        candidate.partitionBody = image.partitionBody;
        candidate.partitionBodyVintage = image.partitionHeader.bodyVintage;
    }
    auto bindings = std::make_shared<std::vector<PackVoiceBinding>>();
    bindings->reserve(static_cast<std::size_t>(bindingCount));
    for (const PackBindingAttachmentEntry& attachment : image.bindingAttachments) {
        if (attachment.scopeKind == VN_TARGET_SCOPE_VOICE_EFFECT_PARAM) {
            return VN_BAD_PACK;
        }
        if (attachment.scopeKind != VN_TARGET_SCOPE_VOICE) {
            continue;
        }
        if (!image.AllowsVoiceBinding(attachment.scopeKind)) {
            return VN_BAD_PACK;
        }
        const auto definition = std::find_if(image.bindingDefinitions.begin(),
            image.bindingDefinitions.end(), [&](const auto& value) {
                return value.id == attachment.bindingId;
            });
        if (definition == image.bindingDefinitions.end() ||
            definition->desc.targetScopeKind != VN_TARGET_SCOPE_VOICE) {
            return VN_BAD_PACK;
        }
        PackVoiceBinding binding;
        binding.objectId = attachment.objectId;
        binding.bindingId = attachment.bindingId;
        binding.descriptor = definition->desc;
        const auto& curve = definition->desc.curve;
        const auto* target = FindTargetMeta(VN_TARGET_SCOPE_VOICE, definition->desc.targetId);
        if (target == nullptr ||
            !IsValidBindingTransitionMs(definition->desc.transitionMs) ||
            (definition->desc.transitionMs != 0 && !target->supportsTransition) ||
            curve.pointCount == 0 || curve.pointCount > kMaxCurvePoints) {
            return VN_BAD_PACK;
        }
        CurvePoint points[kMaxCurvePoints]{};
        CurveHandlePair handles[kMaxCurvePoints - 1]{};
        for (std::uint32_t i = 0; i < curve.pointCount; ++i) {
            points[i] = {curve.points[i].x, curve.points[i].y};
        }
        for (std::uint32_t i = 0; i + 1 < curve.pointCount; ++i) {
            handles[i] = {curve.handles[i].h1x, curve.handles[i].h1y,
                          curve.handles[i].h2x, curve.handles[i].h2y};
        }
        if (!binding.curve.SetPoints(points, handles, curve.pointCount)) {
            return VN_BAD_PACK;
        }
        bindings->push_back(std::move(binding));
    }
    std::sort(bindings->begin(), bindings->end(), [](const auto& a, const auto& b) {
        return std::pair(a.objectId, a.bindingId) < std::pair(b.objectId, b.bindingId);
    });
    if (std::adjacent_find(bindings->begin(), bindings->end(), [](const auto& a, const auto& b) {
            return a.objectId == b.objectId && a.bindingId == b.bindingId;
        }) != bindings->end()) {
        return VN_BAD_PACK;
    }
    for (const auto& definition : image.bindingDefinitions) {
        if (definition.desc.targetScopeKind != VN_TARGET_SCOPE_VOICE &&
            definition.desc.targetScopeKind != VN_TARGET_SCOPE_VOICE_EFFECT_PARAM) {
            continue;
        }
        if (!image.AllowsVoiceBinding(definition.desc.targetScopeKind)) {
            return VN_BAD_PACK;
        }
        if (definition.desc.targetScopeKind != VN_TARGET_SCOPE_VOICE) {
            continue;
        }
        const bool attached = std::any_of(
            image.bindingAttachments.begin(), image.bindingAttachments.end(),
            [&](const PackBindingAttachmentEntry& attachment) {
                return attachment.bindingId == definition.id &&
                       attachment.scopeKind == VN_TARGET_SCOPE_VOICE;
            });
        if (!attached) {
            return VN_BAD_PACK;
        }
    }
    candidate.voiceLimits = image.voiceLimits;
    candidate.voiceBindings = std::move(bindings);
    candidate.bindingManifest.definitionIds.clear();
    candidate.bindingManifest.attachments.clear();
    candidate.bindingManifest.definitionIds.reserve(image.bindingDefinitions.size());
    candidate.bindingManifest.attachments.reserve(image.bindingAttachments.size());
    candidate.dependencyEdges.reserve(static_cast<std::size_t>(dependencyCount));
    const auto definitionEntersTable = [&](std::uint32_t scopeKind) {
        return image.packKind == HK_PACK_KIND_INIT &&
               (scopeKind == VN_TARGET_SCOPE_BUS ||
                scopeKind == VN_TARGET_SCOPE_BUS_EFFECT_PARAM);
    };
    const auto attachmentEntersTable = [&](std::uint32_t scopeKind) {
        return image.packKind == HK_PACK_KIND_INIT &&
               (scopeKind == VN_TARGET_SCOPE_BUS ||
                scopeKind == VN_TARGET_SCOPE_BUS_EFFECT_PARAM);
    };
    for (const auto& definition : image.bindingDefinitions) {
        if (!definitionEntersTable(definition.desc.targetScopeKind)) {
            continue;
        }
        candidate.bindingManifest.definitionIds.push_back(definition.id);
    }
    for (const auto& attachment : image.bindingAttachments) {
        if (!attachmentEntersTable(attachment.scopeKind)) {
            continue;
        }
        candidate.bindingManifest.attachments.push_back(attachment);
    }
    std::uint64_t bindingBytes = 0;
    if (!CheckedMulU64(candidate.voiceBindings->size(), sizeof(PackVoiceBinding), &bindingBytes) ||
        !CheckedAddU64(image.partitionBody.size(), bindingBytes, &candidate.definitionBytes) ||
        (image.voiceLimits && !CheckedAddU64(candidate.definitionBytes,
            image.voiceLimits->Bytes(), &candidate.definitionBytes))) {
        return VN_PACK_RESIDENT_CAPACITY;
    }
    candidate.variablePolicyOverlays = image.variablePolicyOverlays;
    candidate.hasVariablePolicyOverlay = image.hasVariablePolicyOverlay;
    candidate.variableRequirements = image.variableRequirements;
    candidate.hasVariableRequirements = image.hasVariableRequirements;
    for (const PackDependencyEdge& edge : image.dependencyEdges) {
        if (edge.required01 != 0) {
            candidate.dependencyEdges.push_back(edge);
        }
    }
    candidate.hasBusDefinitionSnapshot = image.hasBusDefinitionSnapshot;
    candidate.busDefinitionSnapshotHeader = image.busDefinitionSnapshotHeader;
    candidate.requirementTriple = RequirementBusTriple(image.requirement);
    if (image.hasPartition) {
        candidate.partitionTriple = PartitionBusTriple(image.partitionHeader);
    }
    *out = std::move(candidate);
    return VN_OK;
}

VnResult PackComposition::BuildIndex(PublishedView& view,
                                     PackOwnerLocalFacts* facts) const {
    view.index.clear();
    std::uint64_t loadedCount = 0;
    std::uint64_t loadedBytes = 0;
    for (std::uint32_t slot = 0; slot < view.owners.size(); ++slot) {
        PublishedOwner& owner = view.owners[slot];
        if (owner.readiness != PackOwnerReadiness::Active) {
            continue;
        }
        // Native candidates and decoded partitions have the same obligation.
        // Validate new tables before closure lookups rely on their ordering.
        if (owner.view.musicProgram || !owner.view.musicDefinitions.empty() ||
            HasSignalTables(owner.view.sourceBodyVintage) ||
            owner.view.sourceBodyVintage == kCurrentWorldBodyVintageV19) {
            const auto status = detail::ValidateCurrentWorldPartitionLocalWithBudget(
                owner.view, view.staging.Budget());
            if (status != WorldInstallStatus::Ok)
                return status == WorldInstallStatus::Capacity
                    ? VN_PACK_RESIDENT_CAPACITY : VN_BAD_PACK;
        }
        if (!CompanionTablesSorted(owner.view) ||
            !PointerCountOk(owner.view.variableCount, owner.view.variables) ||
            !PointerCountOk(owner.view.actionCount, owner.view.actions)) {
            return VN_BAD_PACK;
        }
        for (std::uint32_t prior = 0; prior < slot; ++prior) {
            if (view.owners[prior].packStableId == owner.packStableId) {
                return VN_BAD_PACK;
            }
        }
        if (owner.view.actionCount != 0 && owner.view.actions != nullptr) {
            for (std::uint32_t i = 0; i < owner.view.actionCount; ++i) {
                IdentityIndexEntry entry;
                entry.stableId = owner.view.actions[i].actionStableId;
                entry.packSlot = slot;
                entry.localRow = i;
                entry.identityClass = kInitCatalogIdentityClassAction;
                view.index.push_back(entry);
                ++loadedCount;
            }
        }
        if (owner.view.playablePropertyCount != 0 &&
            owner.view.playableProperties != nullptr) {
            for (std::uint32_t i = 0; i < owner.view.playablePropertyCount; ++i) {
                IdentityIndexEntry entry;
                entry.stableId = owner.view.playableProperties[i].stableId;
                entry.packSlot = slot;
                entry.localRow = i;
                entry.identityClass = kInitCatalogIdentityClassPlayable;
                view.index.push_back(entry);
                ++loadedCount;
            }
        }
        if (owner.view.variableCount != 0 && owner.view.variables != nullptr) {
            for (std::uint32_t i = 0; i < owner.view.variableCount; ++i) {
                IdentityIndexEntry entry;
                entry.stableId = owner.view.variables[i].variableId;
                entry.packSlot = slot;
                entry.localRow = i;
                entry.identityClass = kInitCatalogIdentityClassVariable;
                view.index.push_back(entry);
                ++loadedCount;
            }
        }
    }
    std::sort(view.index.begin(), view.index.end(),
              [&](const IdentityIndexEntry& a, const IdentityIndexEntry& b) {
                  return std::pair(a.stableId, view.owners[a.packSlot].packStableId) <
                         std::pair(b.stableId, view.owners[b.packSlot].packStableId);
              });
    detail::PackDecodeCharge comparisonStaging(view.staging.Budget());
    std::size_t leftSlots = 0, rightSlots = 0;
    std::vector<std::uint8_t> leftDefinition;
    std::vector<std::uint8_t> rightDefinition;
    std::vector<std::pair<const PackVoiceBinding*, std::uint64_t>> bindings;
    std::size_t bindingCount = 0;
    for (const auto& owner : view.owners)
        if (owner.voiceBindings) bindingCount += owner.voiceBindings->size();
    detail::DecodeReserve(bindings, bindingCount, comparisonStaging);
    for (const auto& owner : view.owners) {
        if (owner.voiceBindings == nullptr) continue;
        for (const auto& binding : *owner.voiceBindings) {
            bindings.emplace_back(&binding, owner.packStableId);
        }
    }
    std::sort(bindings.begin(), bindings.end(), [](const auto& a, const auto& b) {
        return std::pair(a.first->bindingId, a.second) < std::pair(b.first->bindingId, b.second);
    });
    for (std::size_t i = 1; i < bindings.size(); ++i) {
        const auto& left = bindings[i - 1];
        const auto& right = bindings[i];
        if (left.first->bindingId != right.first->bindingId) continue;
        leftDefinition.clear();
        rightDefinition.clear();
        for (std::size_t byte = 0; byte < kPackBytes<HkPackBindingDefinition>; ++byte) {
            detail::DecodeAppend(leftDefinition, std::uint8_t{0}, comparisonStaging, leftSlots);
            detail::DecodeAppend(rightDefinition, std::uint8_t{0}, comparisonStaging, rightSlots);
        }
        WritePackBindingDefinition(left.first->bindingId, left.first->descriptor,
                                         leftDefinition.data());
        WritePackBindingDefinition(right.first->bindingId, right.first->descriptor,
                                         rightDefinition.data());
        if (leftDefinition != rightDefinition) {
            facts->conflictingStableId = right.first->bindingId;
            facts->conflictingPackA = left.second;
            facts->conflictingPackB = right.second;
            return VN_BAD_PACK;
        }
    }
    for (std::size_t i = 1; i < view.index.size(); ++i) {
        const auto& left = view.index[i - 1];
        const auto& right = view.index[i];
        if (left.stableId == right.stableId) {
            const auto leftEncoded = EncodeIdentityDefinition(
                view.owners[left.packSlot], left, leftDefinition, comparisonStaging, leftSlots, true);
            if (leftEncoded == WorldInstallStatus::Capacity) return VN_PACK_RESIDENT_CAPACITY;
            const auto rightEncoded = EncodeIdentityDefinition(
                view.owners[right.packSlot], right, rightDefinition, comparisonStaging, rightSlots, true);
            if (rightEncoded == WorldInstallStatus::Capacity) return VN_PACK_RESIDENT_CAPACITY;
            if (left.packSlot == right.packSlot ||
                left.identityClass != right.identityClass ||
                leftEncoded != WorldInstallStatus::Ok || rightEncoded != WorldInstallStatus::Ok ||
                leftDefinition != rightDefinition ||
                !SameLocalSoundRelations(view.owners[left.packSlot], view.owners[right.packSlot], left)) {
                facts->conflictingStableId = right.stableId;
                facts->conflictingPackA = view.owners[left.packSlot].packStableId;
                facts->conflictingPackB = view.owners[right.packSlot].packStableId;
                return VN_BAD_PACK;
            }
            --loadedCount;
        }
    }
    loadedBytes = static_cast<std::uint64_t>(view.index.size()) * kIndexEntryBytes;
    facts->loadedCount = loadedCount;
    facts->loadedBytes = loadedBytes;
    if (facts->loadedCount > facts->highWaterLoadedCount) {
        facts->highWaterLoadedCount = facts->loadedCount;
    }
    if (facts->loadedBytes > facts->highWaterLoadedBytes) {
        facts->highWaterLoadedBytes = facts->loadedBytes;
    }
    return VN_OK;
}

VnResult PackComposition::Commit(std::vector<CandidateOwner> owners,
                                 const PackCanonicalImage* catalogOrNull,
                                 VnPackHandle initHandle,
                                 std::uint32_t maxActions,
                                 std::uint64_t serviceFrame) {
    PreparedCommit prepared;
    const VnResult result = PrepareCommit(
        std::move(owners), catalogOrNull, initHandle, maxActions,
        serviceFrame, &prepared);
    if (result == VN_OK) {
        CommitPrepared(&prepared);
    }
    return result;
}

VnResult PackComposition::PrepareCommit(
    std::vector<CandidateOwner> owners,
    const PackCanonicalImage* catalogOrNull, VnPackHandle initHandle,
    std::uint32_t /*maxActions*/, std::uint64_t serviceFrame,
    PreparedCommit* out,
    const PackAttenuationBindingMapV1* attenuationBindings,
    const CanonicalPackSetLedgerV1* ledger, bool clearInit,
    const detail::PackDecodeBudget& budget) try {
    if (out == nullptr) {
        return VN_INVALID_ARG;
    }
    *out = PreparedCommit{};
    if (authority_ == PackAuthorityMode::DirectWorld) {
        return VN_AUTHORITY_CONFLICT;
    }
    const std::uint64_t prior =
        published_ != nullptr ? published_->compositeGeneration : generationFloor_;
    if (prior == UINT64_MAX) {
        return VN_RUNTIME_RECREATE_REQUIRED;
    }
    detail::PackDecodeCharge effectiveStaging(budget);
    PackAttenuationBindingMapV1 effectiveBindings;
    if (attenuationBindings != nullptr) {
        effectiveStaging.AddRows<PackAttenuationBindingMapV1::Binding>(attenuationBindings->entries.size());
        effectiveBindings = *attenuationBindings;
    } else if (published_ != nullptr && published_->playbackStore != nullptr) {
        const auto& source = published_->playbackStore->attenuationBindings;
        effectiveStaging.AddRows<PackAttenuationBindingMapV1::Binding>(source.entries.size());
        effectiveBindings = source;
    }
    if (!effectiveBindings.Valid()) return VN_BAD_PACK;
    PreparedCommit prepared;
    prepared.facts_ = facts_;
    prepared.facts_.conflictingStableId = {};
    prepared.facts_.conflictingProjectId = {};
    prepared.facts_.conflictingPackA = 0;
    prepared.facts_.conflictingPackB = 0;
    detail::PackDecodeCharge allocation(budget);
    allocation.AddRows<PublishedView>(1);
    auto next = std::make_shared<PublishedView>();
    next->staging = std::move(allocation);
    next->compositeGeneration = prior + 1;
    detail::DecodeReserve(next->owners, owners.size(), next->staging);
    for (CandidateOwner& candidate : owners) {
        PublishedOwner owner;
        owner.staging = std::move(candidate.staging);
        owner.packStableId = candidate.packStableId;
        owner.contentHash = candidate.contentHash;
        owner.setMember = candidate.setMember;
        owner.handle = candidate.handle;
        owner.contentRevision = candidate.contentRevision;
        owner.partitionRevision = candidate.partitionRevision;
        owner.resourceRevision = candidate.resourceRevision;
        owner.resourceToken = candidate.resourceToken;
        owner.slotIndex = candidate.slotIndex;
        owner.readiness = candidate.readiness;
        owner.dependencyEdges = std::move(candidate.dependencyEdges);
        owner.providerClosureFingerprint = ProviderClosureFingerprint(owner, budget);
        owner.voiceLimits = std::move(candidate.voiceLimits);
        owner.voiceBindings = std::move(candidate.voiceBindings);
        owner.definitionBytes = candidate.definitionBytes;
        owner.residentSounds = std::move(candidate.residentSounds);
        if (candidate.body != nullptr) {
            if (candidate.body->ProductionView() == nullptr) {
                return VN_BAD_PACK;
            }
            owner.body = std::move(candidate.body);
            owner.view = *owner.body->ProductionView();
        } else if (candidate.hasPartition) {
            owner.staging.AddRows<CurrentWorldBodyImage>(1);
            auto decodedBody = std::make_shared<CurrentWorldBodyImage>();
            const CurrentWorldBodyDecodeResult decoded =
                decodedBody->DecodeWithBudget(
                    candidate.partitionBody.data(),
                    candidate.partitionBody.size(),
                    candidate.partitionBodyVintage,
                    CurrentWorldDecodeMode::StrictPackPartition, budget);
            if (decoded != CurrentWorldBodyDecodeResult::Ok) {
                return decoded == CurrentWorldBodyDecodeResult::Capacity
                           ? VN_PACK_RESIDENT_CAPACITY
                           : VN_BAD_PACK;
            }
            owner.body = std::move(decodedBody);
            owner.view = *owner.body->ProductionView();
        }
        owner.variablePolicyOverlays =
            std::move(candidate.variablePolicyOverlays);
        owner.hasVariablePolicyOverlay = candidate.hasVariablePolicyOverlay;
        owner.variableRequirements = std::move(candidate.variableRequirements);
        owner.hasVariableRequirements = candidate.hasVariableRequirements;
        owner.hasBusDefinitionSnapshot = candidate.hasBusDefinitionSnapshot;
        owner.busDefinitionSnapshotHeader = candidate.busDefinitionSnapshotHeader;
        owner.requirementTriple = candidate.requirementTriple;
        owner.partitionTriple = candidate.partitionTriple;
        owner.bindingManifest = std::move(candidate.bindingManifest);
        next->owners.push_back(std::move(owner));
    }
    if (ledger != nullptr) {
        next->staging.AddRows<CanonicalPackSetLedgerV1::AcceptedMember>(ledger->acceptedMembers.size());
        next->staging.Add(ledger->lastReport.size());
        next->staging.Add(ledger->lastMemberResults.size());
        for (const auto& member : ledger->acceptedMembers) {
            next->staging.Add(member.path.size() + 1);
            next->staging.Add(member.root.size() + 1);
        }
        next->ledger = *ledger;
    }
    if (clearInit) {
        next->catalog = {};
        next->initPackStableId = 0;
        next->initHandle = 0;
        next->attenuationBindings = {};
    } else if (catalogOrNull != nullptr) {
        next->catalog = CopyCanonicalImageWithBudget(*catalogOrNull, budget);
        next->initPackStableId = catalogOrNull->packStableId;
        next->initHandle = initHandle;
    } else if (published_ != nullptr) {
        next->catalog = CopyCanonicalImageWithBudget(published_->catalog, budget);
        next->initPackStableId = published_->initPackStableId;
        next->initHandle = published_->initHandle;
    }
    if (!clearInit) {
        next->staging.AddRows<PackAttenuationBindingMapV1::Binding>(effectiveBindings.entries.size());
        next->attenuationBindings = effectiveBindings;
    }
    for (const PublishedOwner& owner : next->owners) {
        if (owner.body == nullptr) continue;
        if (next->projectId != VnObjectId{} &&
            next->projectId != owner.view.identity.projectId) return VN_BAD_PACK;
        next->projectId = owner.view.identity.projectId;
    }
    const auto initOwner = std::find_if(next->owners.begin(), next->owners.end(),
        [&](const auto& owner) { return owner.handle == next->initHandle; });
    next->setActivated = !clearInit && initOwner != next->owners.end() &&
        initOwner->setMember;
    if (!clearInit && published_ != nullptr && published_->initHandle != 0 &&
        published_->setActivated != next->setActivated) return VN_AUTHORITY_CONFLICT;
    if (initOwner != next->owners.end() && !clearInit) {
        // Check the decoded owner, including KEEP and V1 single-member replacements.
        const bool sharedLayers = UsesSharedInit(initOwner->view.sourceBodyVintage);
        for (const auto& owner : next->owners) {
            if (next->setActivated && !owner.setMember) return VN_AUTHORITY_CONFLICT;
            if (owner.handle == next->initHandle) continue;
            const bool shared = UsesSharedInit(owner.view.sourceBodyVintage);
            if (!next->setActivated && !sharedLayers && !shared) continue;
            const auto edge = std::find_if(owner.dependencyEdges.begin(), owner.dependencyEdges.end(),
                [&](const auto& row) {
                    return row.edgeKind == HK_PACK_DEPENDENCY_EDGE_KIND_INIT && row.required01 == 1 &&
                           row.prerequisitePackStableId == next->initPackStableId;
                });
            if (edge == owner.dependencyEdges.end()) {
                if (next->setActivated || shared) return VN_BAD_PACK;
            } else if (sharedLayers || shared) {
                // A zero revision relaxes only the whole-Init version check.
                if (edge->expectedPrerequisiteContentRevision != 0 &&
                    edge->expectedPrerequisiteContentRevision != initOwner->contentRevision)
                    return VN_PACK_STALE_REVISION;
                if (shared && !MeetsBusExpectation(*edge, initOwner->busDefinitionSnapshotHeader))
                    return VN_PACK_STALE_REVISION;
            }
            if (sharedLayers != shared && (owner.body || (owner.voiceBindings && !owner.voiceBindings->empty())))
                return VN_PACK_INCOMPATIBLE;
        }
    }
    const VnResult effectPresets = ValidateEffectPresetReferences(*next);
    if (effectPresets != VN_OK) return effectPresets;
    const VnResult overlayPolicy = ValidateInitVariablePolicy(*next);
    if (overlayPolicy != VN_OK) {
        return overlayPolicy;
    }
    const VnResult requirements = ValidateVariableRequirements(*next);
    if (requirements != VN_OK) {
        return requirements;
    }
    const VnResult indexed = BuildIndex(*next, &prepared.facts_);
    if (indexed != VN_OK) {
        if (indexed == VN_PACK_RESIDENT_CAPACITY) return indexed;
        facts_.conflictingStableId = prepared.facts_.conflictingStableId;
        facts_.conflictingProjectId = next->projectId;
        facts_.conflictingPackA = prepared.facts_.conflictingPackA;
        facts_.conflictingPackB = prepared.facts_.conflictingPackB;
        return indexed;
    }
    const VnResult companions = ValidateSameOwnerCompanions(*next, next->owners.size());
    if (companions != VN_OK) {
        return companions;
    }
    const VnResult cross = ValidateCrossOwnerReferences(*next, next->owners.size());
    if (cross != VN_OK) {
        return cross;
    }
    std::uint64_t worldSemanticFingerprint = 0;
    const VnResult composite =
        ValidateCompositeWorld(*next, worldSemanticFingerprint, next->owners.size());
    if (composite != VN_OK) {
        return composite;
    }
    const VnResult playbackStore =
        BuildPlaybackOwnerStore(*next, next->owners.size(), worldSemanticFingerprint,
                                effectiveBindings);
    if (playbackStore != VN_OK) {
        return playbackStore;
    }
    const auto summaryCount = next->playbackStore->programCapabilities.capacity();
    if (summaryCount > (UINT64_MAX - prepared.facts_.loadedBytes) /
                           sizeof(ProgramCapabilitySummaryV1))
        return VN_PACK_RESIDENT_CAPACITY;
    prepared.facts_.loadedBytes += summaryCount * sizeof(ProgramCapabilitySummaryV1);
    prepared.facts_.highWaterLoadedBytes = std::max(
        prepared.facts_.highWaterLoadedBytes, prepared.facts_.loadedBytes);
    prepared.facts_.compositeGeneration = next->compositeGeneration;
    prepared.facts_.activationFrame = serviceFrame;
    prepared.owner_ = this;
    prepared.published_ = std::move(next);
    *out = std::move(prepared);
    return VN_OK;
} catch (const detail::PackDecodeCapacity&) {
    return VN_PACK_RESIDENT_CAPACITY;
} catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::PackStorage);
    if (budget) return VN_PACK_RESIDENT_CAPACITY;
    throw;
}


void PackComposition::CommitPrepared(PreparedCommit* prepared) noexcept {
    assert(prepared != nullptr && prepared->owner_ == this &&
           prepared->published_ != nullptr);
    if (prepared == nullptr || prepared->owner_ != this ||
        prepared->published_ == nullptr) {
        return;
    }
    prepared->published_->staging.Detach();
    prepared->published_->catalog.staging.Detach();
    for (auto& owner : prepared->published_->owners) {
        owner.staging.Detach();
        if (owner.body) owner.body->ReleaseDecodeStaging();
    }
    published_ = std::move(prepared->published_);
    authority_ = PackAuthorityMode::Pack;
    facts_ = prepared->facts_;
    prepared->owner_ = nullptr;
}

void PackComposition::RestorePublished(
    std::shared_ptr<const PublishedView> previous) noexcept {
    published_ = std::move(previous);
    facts_.compositeGeneration =
        published_ != nullptr ? published_->compositeGeneration : 0;
}

std::size_t PackComposition::LeaseIndex(const LeaseRow& row) const noexcept {
    return leases_.IndexOf(&row);
}

PackFrozenClosure& PackComposition::FrozenClosure(LeaseRow& row) const noexcept {
    return frozenClosures_[LeaseIndex(row)];
}

const PackFrozenClosure& PackComposition::FrozenClosure(
    const LeaseRow& row) const noexcept {
    return frozenClosures_[LeaseIndex(row)];
}

const ContainerWorldInstallViewV1* PackComposition::DefinitionView(
    const LeaseRow& row) const noexcept {
    const auto& closure = FrozenClosure(row);
    if (closure.ownerStore == nullptr ||
        closure.rootOwnerIndex >= closure.ownerStore->owners.size()) return nullptr;
    const auto& snapshot = closure.ownerStore->owners[closure.rootOwnerIndex].snapshot;
    return snapshot.definitionBody != nullptr ? &snapshot.definitionView : nullptr;
}

std::size_t& PackComposition::SliceOccupied(PackLeaseSlice slice) const noexcept {
    return slice == PackLeaseSlice::Playable ? playableOccupied_
                                             : sharedOccupied_;
}

void PackComposition::ClearLeaseRow(LeaseRow& row) const noexcept {
    if (row.state != LeaseState::Free) {
        retainedDefinitionsChanged_ = true;
        if (row.lease.compositeGeneration != CompositeGeneration()) ++retiredLeaseRevision_;
    }
    const auto index = LeaseIndex(row);
    if (index < originalLeaseRecords_.size() && originalLeaseRecords_[index].active) {
        FrozenClosure(row) = PackFrozenClosure{};
        row = LeaseRow{};
        return;
    }
    if (row.state == LeaseState::Free) {
        row = LeaseRow{};
        return;
    }
    --SliceOccupied(row.tag);
    FrozenClosure(row) = PackFrozenClosure{};
    row = LeaseRow{};
}

VnResult PackComposition::SnapshotFrozenClosure(
    const PublishedOwner& root, LeaseRow& row) const noexcept {
    FrozenClosure(row) = PackFrozenClosure{};
    if (published_ == nullptr) {
        return VN_CONTENT_NOT_LOADED;
    }
    if (published_->playbackStore == nullptr) {
        return VN_BACKPRESSURE;
    }
    std::size_t rootIndex = published_->owners.size();
    for (std::size_t index = 0; index < published_->owners.size(); ++index) {
        if (&published_->owners[index] == &root) {
            rootIndex = index;
            break;
        }
    }
    if (rootIndex > std::numeric_limits<std::uint32_t>::max() ||
        rootIndex >= published_->owners.size() ||
        rootIndex >= published_->playbackStore->owners.size()) {
        return VN_STALE_HANDLE;
    }
    PackFrozenClosure& closure = FrozenClosure(row);
    closure.compositeGeneration = published_->compositeGeneration;
    closure.rootPackStableId = root.packStableId;
    closure.ownerStore = published_->playbackStore;
    closure.rootOwnerIndex = static_cast<std::uint32_t>(rootIndex);
    closure.ownerCount = static_cast<std::uint32_t>(
        published_->playbackStore->owners[rootIndex].closureOwnerSlots.size());
    return VN_OK;
}

VnResult PackComposition::PrepareLease(const PublishedOwner& owner,
                                       PackLeaseSlice slice,
                                       PackPartitionLease* out,
                                       OriginalLeaseEpisode* original,
                                       const PackFrozenClosure* captured) const noexcept {
    if (original != nullptr && (original->owner_ != nullptr || originalLeasesQuiesced_ ||
        originalLeaseIncarnation_ == 0)) return VN_IN_USE;
    if (out == nullptr) {
        return VN_INVALID_ARG;
    }
    *out = {};
    if (leaseTokensExhausted_) {
        return VN_RUNTIME_RECREATE_REQUIRED;
    }
    std::size_t availableIndex = leases_.size();
    for (std::size_t i = 0; i < leases_.size(); ++i) {
        if (leases_[i].state == LeaseState::Free && !originalLeaseRecords_[i].active) {
            availableIndex = i;
            break;
        }
    }
    if (availableIndex == leases_.size() &&
        (availableIndex == UINT32_MAX || !PrepareLeaseStorage(static_cast<std::uint32_t>(availableIndex + 1)))) {
        return VN_BACKPRESSURE;
    }
    LeaseRow& available = leases_[availableIndex];
    const VnResult snapshotted = captured != nullptr ? VN_OK : SnapshotFrozenClosure(owner, available);
    if (captured != nullptr) FrozenClosure(available) = *captured;
    if (snapshotted != VN_OK) {
        FrozenClosure(available) = PackFrozenClosure{};
        return snapshotted;
    }

    PackPartitionLease lease;
    lease.handle = owner.handle;
    lease.packStableId = owner.packStableId;
    lease.contentRevision = owner.contentRevision;
    lease.partitionRevision = owner.partitionRevision;
    lease.resourceRevision = owner.resourceRevision;
    lease.resourceToken = owner.resourceToken;
    lease.compositeGeneration = FrozenClosure(available).compositeGeneration;
    lease.slotGeneration = static_cast<std::uint32_t>(owner.handle >> 32);
    lease.leaseToken = nextLeaseToken_;
    if (nextLeaseToken_ == std::numeric_limits<std::uint64_t>::max()) {
        leaseTokensExhausted_ = true;
    } else {
        ++nextLeaseToken_;
    }
    available.state = LeaseState::Prepared;
    retainedDefinitionsChanged_ = true;
    available.tag = slice;
    available.lease = lease;
    FrozenClosure(available).leaseIdentity = lease.leaseToken;
    available.refs = 0;
    ++SliceOccupied(slice);
    if (original != nullptr) {
        auto& record = originalLeaseRecords_[availableIndex];
        record = OriginalLeaseRecord{};
        record.active = true; record.phase = OriginalLeasePhase::Preparing;
        record.tag = slice; record.lease = lease; record.handle = original;
        original->owner_ = this; original->index_ = availableIndex;
        original->token_ = lease.leaseToken; original->incarnation_ = originalLeaseIncarnation_;
        original->lastPhase_ = OriginalLeasePhase::Preparing;
    }
    *out = lease;
    return VN_OK;
}

bool PackComposition::SameIdentity(const IdentityIndexEntry& a,
                                   const IdentityIndexEntry& b) noexcept {
    return a.stableId == b.stableId && a.identityClass == b.identityClass &&
           a.packSlot == b.packSlot && a.localRow == b.localRow;
}

bool PackComposition::SameLeaseIdentity(const PackPartitionLease& a,
                                        const PackPartitionLease& b) noexcept {
    return a.leaseToken == b.leaseToken && a.handle == b.handle &&
           a.packStableId == b.packStableId &&
           a.slotGeneration == b.slotGeneration &&
           a.contentRevision == b.contentRevision &&
           a.partitionRevision == b.partitionRevision &&
           a.resourceRevision == b.resourceRevision &&
           a.resourceToken == b.resourceToken;
}

bool PackComposition::SameLease(const PackPartitionLease& a,
                                const PackPartitionLease& b) noexcept {
    return SameLeaseIdentity(a, b) &&
           a.resourceClosureToken == b.resourceClosureToken;
}

VnResult PackComposition::CommitPreparedLease(
    PackPartitionLease* lease,
    PackResourceClosureToken resourceClosureToken,
    const OriginalLeaseEpisode* original) const noexcept {
    if (original != nullptr && !MatchesOriginalLease(*original)) return VN_STALE_HANDLE;
    if (lease == nullptr) {
        return VN_INVALID_ARG;
    }
    for (LeaseRow& row : leases_) {
        if (row.state != LeaseState::Prepared ||
            !SameLeaseIdentity(row.lease, *lease)) {
            continue;
        }
        auto& episode = originalLeaseRecords_[LeaseIndex(row)];
        if (episode.active && (original == nullptr || episode.handle != original ||
            !SameFullOriginalLease(episode.lease, *lease) || episode.phase != OriginalLeasePhase::Preparing ||
            episode.resourceReceiver == nullptr || episode.acquiredResource != resourceClosureToken)) return VN_IN_USE;
        if (!episode.active && original != nullptr) return VN_STALE_HANDLE;
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
        if (episode.active && std::exchange(refuseOriginalLeaseCommitOnceForTest, false)) return VN_BACKPRESSURE;
#endif
        row.lease.resourceClosureToken = resourceClosureToken;
        row.refs = 1;
        row.state = LeaseState::Live;
        lease->resourceClosureToken = resourceClosureToken;
        if (episode.active) { episode.lease = *lease; episode.phase = OriginalLeasePhase::Live; }
        return VN_OK;
    }
    return VN_STALE_HANDLE;
}

void PackComposition::AbandonPreparedLease(
    const PackPartitionLease& lease) const noexcept {
    for (LeaseRow& row : leases_) {
        if (row.state == LeaseState::Prepared &&
            SameLeaseIdentity(row.lease, lease)) {
            if (originalLeaseRecords_[LeaseIndex(row)].active) return;
            ClearLeaseRow(row);
            return;
        }
    }
}

VnResult PackComposition::ValidateLease(
    const PackPartitionLease& lease) const noexcept {
    for (const LeaseRow& row : leases_) {
        if (row.state == LeaseState::Live && SameLease(row.lease, lease)) {
            return row.refs != 0 ? VN_OK : VN_STALE_HANDLE;
        }
    }
    return VN_STALE_HANDLE;
}

VnResult PackComposition::ReleaseLease(const PackPartitionLease& lease) noexcept {
    for (LeaseRow& row : leases_) {
        if (row.state != LeaseState::Live || row.refs == 0 ||
            !SameLease(row.lease, lease)) {
            continue;
        }
        if (originalLeaseRecords_[LeaseIndex(row)].active) return VN_IN_USE;
        --row.refs;
        if (row.refs == 0) {
            ClearLeaseRow(row);
        }
        return VN_OK;
    }
    return VN_STALE_HANDLE;
}

VnResult PackComposition::RetagLiveLease(const PackPartitionLease& lease,
                                         PackLeaseSlice to,
                                         const OriginalLeaseEpisode* original) noexcept {
    if (to != PackLeaseSlice::Playable) {
        return VN_INVALID_ARG;
    }
    for (LeaseRow& row : leases_) {
        if (row.state != LeaseState::Live || !SameLease(row.lease, lease)) {
            continue;
        }
        if (row.refs == 0) {
            return VN_STALE_HANDLE;
        }
        if (row.tag != PackLeaseSlice::SharedActionAndDeferred) {
            return VN_INVALID_ARG;
        }
        auto& episode = originalLeaseRecords_[LeaseIndex(row)];
        if (episode.active && (original == nullptr || !MatchesOriginalLease(*original) ||
            episode.handle != original || !SameFullOriginalLease(episode.lease, lease) ||
            episode.phase != OriginalLeasePhase::Live)) return VN_IN_USE;
        if (!episode.active && original != nullptr) return VN_STALE_HANDLE;
#if defined(HARKEN_TEST_CORE_INJECTION)
        if (refuseRetagForTests) {
            ++retagBackpressureCountForTests_;
            return VN_BACKPRESSURE;
        }
#endif
        --SliceOccupied(row.tag);
        ++SliceOccupied(PackLeaseSlice::Playable);
        row.tag = PackLeaseSlice::Playable;
        if (episode.active) episode.tag = row.tag;
        return VN_OK;
    }
    return VN_STALE_HANDLE;
}

VnResult PackComposition::SetNextLeaseTokenForTests(
    std::uint64_t nextToken) noexcept {
    if (nextToken == 0 || nextToken < nextLeaseToken_ ||
        leaseTokensExhausted_) {
        return VN_INVALID_ARG;
    }
    for (const LeaseRow& row : leases_) {
        if (row.state != LeaseState::Free || originalLeaseRecords_[LeaseIndex(row)].active) {
            return VN_IN_USE;
        }
    }
    nextLeaseToken_ = nextToken;
    return VN_OK;
}

ActionProgramHandleV1 PackComposition::FindActionAtLease(
    const PackPartitionLease& lease, VnObjectId actionId) const noexcept {
    for (const LeaseRow& row : leases_) {
        if (row.state != LeaseState::Live || row.refs == 0 ||
            !SameLease(row.lease, lease)) {
            continue;
        }
        const auto* definition = DefinitionView(row);
        if (!definition) continue;
#if HARKEN_ENGINE_DEV
        // A typed audition has no authored Action. Both admission and ownership
        // transfer must resolve its single step against the same frozen root.
        if (audition_ && audition_->actionStableId == actionId &&
            definition->sourceBodyVintage == kCurrentWorldBodyVintageV22) {
            const auto& target = audition_->steps->target;
            using Property = playableproperties::ContentPropertyKindV1;
            const auto kind = static_cast<Property>(1 + static_cast<std::uint32_t>(target.kind));
            const auto* root = FindPlayableProperty(*definition, kind, actionId);
            if (!root || root->programSemanticFingerprint != target.expectedProgramSemanticFingerprint) return {};
            return {ProgramKindV1::Action, actionId, audition_->programSemanticFingerprint,
                    {lease.compositeGeneration, lease.packStableId, lease.partitionRevision,
                     lease.leaseToken, definition->sourceBodyVintage}, 0, audition_};
        }
#endif
        if (!definition->actions) continue;
        for (std::uint32_t i = 0; i < definition->actionCount; ++i) {
            const ActionProgramViewV1& action = definition->actions[i];
            if (action.actionStableId == actionId) {
                return {ProgramKindV1::Action, actionId, action.programSemanticFingerprint,
                        {lease.compositeGeneration, lease.packStableId, lease.partitionRevision,
                         lease.leaseToken, definition->sourceBodyVintage}, 0, &action};
            }
        }
        return {};
    }
    return {};
}

const ContainerProgramViewV3* PackComposition::FindContainerAtLease(
    const PackPartitionLease& lease,
    VnObjectId containerStableId) const noexcept {
    for (const LeaseRow& row : leases_) {
        if (row.state != LeaseState::Live || row.refs == 0 ||
            !SameLease(row.lease, lease)) {
            continue;
        }
        const auto* definition = DefinitionView(row);
        if (definition == nullptr || definition->containers == nullptr) continue;
        for (std::uint32_t i = 0; i < definition->containerCount; ++i) {
            const ContainerProgramViewV3& container =
                definition->containers[i];
            if (container.containerStableId == containerStableId) {
                return &container;
            }
        }
        return nullptr;
    }
    return nullptr;
}

bool PackComposition::PlayableWorldAtLease(
    const PackPartitionLease& lease, PlayableWorldViewV1* out) const noexcept {
    if (out == nullptr) {
        return false;
    }
    *out = {};
    for (const LeaseRow& row : leases_) {
        if (row.state != LeaseState::Live || row.refs == 0 ||
            !SameLease(row.lease, lease)) {
            continue;
        }
        const auto* definition = DefinitionView(row);
        if (definition == nullptr) continue;
        out->generation = lease.compositeGeneration;
        out->identity = definition->identity;
        out->sourceBodyVintage = definition->sourceBodyVintage;
        out->ownerRevision = lease.partitionRevision;
        out->leaseIdentity = lease.leaseToken;
        out->ownerStableId = lease.packStableId;
        out->properties = definition->playableProperties;
        out->propertyCount = definition->playablePropertyCount;
        out->occurrences = definition->playableOccurrences;
        out->occurrenceCount = definition->playableOccurrenceCount;
        out->trackSchedules = definition->trackSchedules;
        out->trackScheduleCount = definition->trackScheduleCount;
        out->segmentSchedules = definition->segmentSchedules;
        out->segmentScheduleCount = definition->segmentScheduleCount;
        out->maxKnownScheduleLeaves =
            definition->capacity.maxKnownScheduleLeaves;
        out->maxTrackSegmentScheduleDepth =
            definition->capacity.maxTrackSegmentScheduleDepth;
        out->containers = definition->containers;
        out->containerCount = definition->containerCount;
        out->transitions = definition->transitions;
        out->transitionCount = definition->transitionCount;
        return true;
    }
    return false;
}

VnResult PackComposition::PrepareLookup(
    VnObjectId stableId, PackIdentityLookup* out) const noexcept {
    return PrepareLookup(stableId, PackLeaseSlice::SharedActionAndDeferred, out);
}

VnResult PackComposition::PrepareLookup(
    VnObjectId stableId, PackLeaseSlice slice,
    PackIdentityLookup* out, OriginalLeaseEpisode* original,
    std::uint64_t ownerPackStableId, const PackPartitionLease* caller) const noexcept {
    if (original != nullptr && original->owner_ != nullptr) return VN_IN_USE;
    if (out == nullptr) {
        return VN_INVALID_ARG;
    }
    *out = {};
    if (caller != nullptr) {
        const LeaseRow* parent = nullptr;
        for (const auto& row : leases_)
            if (row.state == LeaseState::Live && row.refs != 0 && SameLease(row.lease, *caller)) { parent = &row; break; }
        if (parent == nullptr) return out->result = VN_STALE_HANDLE;
        const auto& source = FrozenClosure(*parent);
        if (source.ownerStore == nullptr || source.rootOwnerIndex >= source.ownerStore->owners.size())
            return out->result = VN_STALE_HANDLE;
        const auto& closure = source.ownerStore->owners[source.rootOwnerIndex].closureOwnerSlots;
        for (std::size_t i = 0; i <= closure.size(); ++i) {
            const auto index = i == 0 ? source.rootOwnerIndex : closure[i - 1];
            if (i != 0 && index == source.rootOwnerIndex) continue;
            if (index >= source.ownerStore->owners.size()) return out->result = VN_BAD_PACK;
            const auto& snapshot = source.ownerStore->owners[index].snapshot;
            const auto& world = snapshot.definitionView;
            const ActionProgramViewV1* action = nullptr;
            const PlayablePropertyProgramViewV1* property = nullptr;
            for (std::uint32_t row = 0; row < world.actionCount; ++row)
                if (world.actions[row].actionStableId == stableId) { action = &world.actions[row]; break; }
            for (std::uint32_t row = 0; row < world.playablePropertyCount; ++row)
                if (world.playableProperties[row].stableId == stableId) { property = &world.playableProperties[row]; break; }
            if (action == nullptr && property == nullptr) continue;
            PublishedOwner owner;
            owner.handle = snapshot.handle; owner.packStableId = snapshot.packStableId;
            owner.contentRevision = snapshot.contentRevision; owner.partitionRevision = snapshot.partitionRevision;
            owner.resourceRevision = snapshot.resourceRevision; owner.resourceToken = snapshot.resourceToken;
            PackFrozenClosure captured = source;
            captured.rootOwnerIndex = index;
            captured.rootPackStableId = snapshot.packStableId;
            captured.ownerCount = static_cast<std::uint32_t>(source.ownerStore->owners[index].closureOwnerSlots.size());
            out->result = PrepareLease(owner, slice, &out->lease, original, &captured);
            if (out->result != VN_OK) return out->result;
            out->readiness = PackIdentityReadiness::Active;
            out->action = action; out->playableRow = property;
            return VN_OK;
        }
        out->readiness = PackIdentityReadiness::Absent;
        return out->result = VN_UNKNOWN_ID;
    }
    if (published_ != nullptr) {
        const IdentityIndexEntry* hit = BinaryFind(published_->index, stableId);
        if (ownerPackStableId != 0) {
            const auto* end = published_->index.data() + published_->index.size();
            while (hit != nullptr && hit != end && hit->stableId == stableId &&
                   published_->owners[hit->packSlot].packStableId != ownerPackStableId) ++hit;
            if (hit == end || (hit != nullptr && hit->stableId != stableId)) hit = nullptr;
        }
        if (hit != nullptr && hit->packSlot < published_->owners.size()) {
            const PublishedOwner& owner = published_->owners[hit->packSlot];
            if (owner.readiness == PackOwnerReadiness::Active) {
                out->readiness = PackIdentityReadiness::Active;
                out->result = PrepareLease(owner, slice, &out->lease, original);
                if (out->result != VN_OK) {
                    return out->result;
                }
                if (hit->identityClass == kInitCatalogIdentityClassAction &&
                    hit->localRow < owner.view.actionCount) {
                    out->action = &owner.view.actions[hit->localRow];
                } else if (hit->identityClass ==
                               kInitCatalogIdentityClassPlayable &&
                           hit->localRow < owner.view.playablePropertyCount) {
                    out->playableRow =
                        &owner.view.playableProperties[hit->localRow];
                }
                return VN_OK;
            }
        }
    }
    out->readiness = PackIdentityReadiness::Absent;
    out->result = VN_UNKNOWN_ID;
    return out->result;
}

VnResult PackComposition::PreparedResourceClosureBacking(const PackPartitionLease& lease,
    std::shared_ptr<const std::vector<PackResourceRevisionToken>>* out) const noexcept {
    if (out == nullptr) return VN_INVALID_ARG;
    out->reset();
    for (const auto& row : leases_) {
        if (row.state != LeaseState::Prepared || !SameLeaseIdentity(row.lease, lease)) continue;
        const auto& closure = FrozenClosure(row);
        if (closure.ownerStore == nullptr || closure.rootOwnerIndex >= closure.ownerStore->owners.size() ||
            closure.compositeGeneration != lease.compositeGeneration) return VN_CONTENT_NOT_LOADED;
        const auto& owner = closure.ownerStore->owners[closure.rootOwnerIndex];
        if (owner.snapshot.handle != lease.handle || owner.snapshot.packStableId != lease.packStableId ||
            owner.snapshot.resourceToken != lease.resourceToken || owner.resourceTokens == nullptr ||
            owner.resourceTokens->empty()) return VN_CONTENT_NOT_LOADED;
        *out = owner.resourceTokens;
        return VN_OK;
    }
    return VN_STALE_HANDLE;
}

PackIdentityLookup PackComposition::Lookup(VnObjectId stableId) const noexcept {
    PackIdentityLookup result;
    const VnResult prepared = PrepareLookup(stableId, &result);
    if (prepared != VN_OK) {
        return result;
    }
    result.result = CommitPreparedLease(&result.lease, 0);
    if (result.result != VN_OK) {
        AbandonPreparedLease(result.lease);
        result.action = nullptr;
        result.playableRow = nullptr;
    }
    return result;
}

ActionProgramHandleV1 PackComposition::FindActionIn(
    const PublishedView& view, VnObjectId actionId) const noexcept {
    const IdentityIndexEntry* hit = BinaryFind(view.index, actionId);
    if (hit == nullptr || hit->packSlot >= view.owners.size() ||
        hit->identityClass != kInitCatalogIdentityClassAction) {
        return {};
    }
    const PublishedOwner& owner = view.owners[hit->packSlot];
    if (owner.readiness != PackOwnerReadiness::Active ||
        hit->localRow >= owner.view.actionCount ||
        owner.view.actions == nullptr) {
        return {};
    }
    const auto& action = owner.view.actions[hit->localRow];
    return {ProgramKindV1::Action, actionId, action.programSemanticFingerprint,
            {view.compositeGeneration, owner.packStableId, owner.partitionRevision,
             0, owner.view.sourceBodyVintage}, 0, &action};
}

ActionProgramHandleV1 PackComposition::ResolveAction(
    VnObjectId actionId) const noexcept {
    if (published_ == nullptr) {
        return {};
    }
    return FindActionIn(*published_, actionId);
}

const ActionProgramViewV1* PackComposition::FindAction(
    VnObjectId actionId) const noexcept {
    return ResolveAction(actionId).programView;
}

const ContainerProgramViewV3* PackComposition::FindContainer(
    VnObjectId containerStableId) const noexcept {
    if (published_ == nullptr) {
        return nullptr;
    }
    const IdentityIndexEntry* hit =
        BinaryFind(published_->index, containerStableId);
    if (hit == nullptr ||
        hit->identityClass != kInitCatalogIdentityClassPlayable ||
        hit->packSlot >= published_->owners.size()) {
        return nullptr;
    }
    const PublishedOwner& owner = published_->owners[hit->packSlot];
    if (owner.readiness != PackOwnerReadiness::Active ||
        owner.view.playableProperties == nullptr ||
        hit->localRow >= owner.view.playablePropertyCount) {
        return nullptr;
    }
    const PlayablePropertyProgramViewV1& property =
        owner.view.playableProperties[hit->localRow];
    if (property.contentPropertyKind !=
            playableproperties::ContentPropertyKindV1::Container ||
        property.stableId != containerStableId) {
        return nullptr;
    }
    return FindContainerProgram(owner.view, containerStableId);
}

bool PackComposition::RequiredConsumerExists(std::uint64_t providerStableId,
                                             std::uint64_t* outConsumer) const
    noexcept {
    if (published_ == nullptr || providerStableId == 0) {
        return false;
    }
    for (const PublishedOwner& owner : published_->owners) {
        if (owner.readiness != PackOwnerReadiness::Active) {
            continue;
        }
        for (const PackDependencyEdge& edge : owner.dependencyEdges) {
            if (edge.prerequisitePackStableId == providerStableId) {
                if (outConsumer != nullptr) {
                    *outConsumer = owner.packStableId;
                }
                return true;
            }
        }
    }
    return false;
}

bool PackComposition::HasRetainedGeneration(std::uint64_t generation) const noexcept {
    for (const auto& row : leases_) {
        if (row.lease.compositeGeneration == generation &&
            (row.state == LeaseState::Prepared || (row.state == LeaseState::Live && row.refs))) return true;
    }
    return false;
}

bool PackComposition::HasLiveLease(std::uint64_t packStableId,
                                   std::uint64_t partitionRevision,
                                   std::uint64_t resourceRevision) const
    noexcept {
    for (const LeaseRow& row : leases_) {
        if (row.state != LeaseState::Live || row.refs == 0) {
            continue;
        }
        if (row.lease.packStableId == packStableId &&
            row.lease.partitionRevision == partitionRevision &&
            row.lease.resourceRevision == resourceRevision) {
            return true;
        }
        const PackFrozenClosure& closure = FrozenClosure(row);
        if (closure.ownerStore == nullptr ||
            closure.rootOwnerIndex >= closure.ownerStore->owners.size()) {
            continue;
        }
        const auto& rootOwner =
            closure.ownerStore->owners[closure.rootOwnerIndex];
        const std::uint32_t ownerCount = closure.ownerCount;
        for (std::uint32_t i = 0; i < ownerCount; ++i) {
            if (i >= rootOwner.closureOwnerSlots.size()) {
                break;
            }
            const auto ownerSlot = rootOwner.closureOwnerSlots[i];
            if (ownerSlot >= closure.ownerStore->owners.size()) {
                continue;
            }
            const auto& owner = closure.ownerStore->owners[ownerSlot].snapshot;
            if (owner.packStableId == packStableId &&
                owner.partitionRevision == partitionRevision &&
                owner.resourceRevision == resourceRevision) {
                return true;
            }
        }
    }
    return false;
}

bool PackComposition::HasLiveAttenuationGeneration(
    VnAttenuationId id, std::uint64_t generation) const noexcept {
    if (id == VnObjectId{} || generation == 0) return false;
    for (const LeaseRow& row : leases_) {
        if (row.state != LeaseState::Live || row.refs == 0) continue;
        const auto& closure = FrozenClosure(row);
        if (closure.ownerStore != nullptr &&
            closure.ownerStore->attenuationBindings.GenerationFor(id) == generation) {
            return true;
        }
    }
    return false;
}

bool PackComposition::HasLiveResourceToken(
    PackResourceRevisionToken resourceToken) const noexcept {
    if (resourceToken == 0) {
        return false;
    }
    for (const LeaseRow& row : leases_) {
        if (row.state != LeaseState::Live || row.refs == 0) {
            continue;
        }
        if (row.lease.resourceToken == resourceToken) {
            return true;
        }
        const PackFrozenClosure& closure = FrozenClosure(row);
        if (closure.ownerStore == nullptr ||
            closure.rootOwnerIndex >= closure.ownerStore->owners.size()) {
            continue;
        }
        const auto& rootOwner =
            closure.ownerStore->owners[closure.rootOwnerIndex];
        const std::uint32_t ownerCount = closure.ownerCount;
        for (std::uint32_t i = 0; i < ownerCount; ++i) {
            if (i >= rootOwner.closureOwnerSlots.size()) {
                break;
            }
            const auto ownerSlot = rootOwner.closureOwnerSlots[i];
            if (ownerSlot >= closure.ownerStore->owners.size()) {
                continue;
            }
            if (closure.ownerStore->owners[ownerSlot]
                    .snapshot.resourceToken == resourceToken) {
                return true;
            }
        }
    }
    return false;
}

void PackComposition::NoteRefusal(std::uint64_t required,
                                  std::uint64_t configured,
                                  VnResult result) noexcept {
    facts_.lastRefusalRequired = required;
    facts_.lastRefusalConfigured = configured;
    facts_.lastRefusalResult = result;
}

bool PackComposition::PlaybackViewAtLease(const PackPartitionLease& lease,
                                          PackPlaybackView* out) const noexcept {
    if (out == nullptr) {
        return false;
    }
    *out = PackPlaybackView{};
    for (const LeaseRow& row : leases_) {
        if (row.state != LeaseState::Live || row.refs == 0 ||
            !SameLease(row.lease, lease)) {
            continue;
        }
        out->closure_ = &FrozenClosure(row);
        out->ownerStore_ = FrozenClosure(row).ownerStore.get();
        return FrozenClosure(row).ownerCount == 0 ||
               (out->ownerStore_ != nullptr &&
                FrozenClosure(row).rootOwnerIndex <
                    out->ownerStore_->owners.size());
    }
    return false;
}

void PackComposition::ForEachRetainedDefinition(void* context,
    void (*visit)(void*, const PackPlaybackView&, const PackClosureOwnerSnapshot&,
                  const ProgramSourceIdentityV1&)) const {
    for (const auto& row : leases_) {
        if (row.state != LeaseState::Prepared && (row.state != LeaseState::Live || row.refs == 0)) continue;
        const auto& closure = FrozenClosure(row);
        if (!closure.ownerStore || closure.rootOwnerIndex >= closure.ownerStore->owners.size()) continue;
        PackPlaybackView view;
        view.closure_ = &closure;
        view.ownerStore_ = closure.ownerStore.get();
        const auto& slots = closure.ownerStore->owners[closure.rootOwnerIndex].closureOwnerSlots;
        for (const auto index : slots) {
            const auto& owner = closure.ownerStore->owners[index].snapshot;
            if (owner.definitionBody) visit(context, view, owner, view.SourceOf(owner));
        }
    }
}

VnObjectId PackComposition::ProjectIdAtLease(const PackPartitionLease& lease) const noexcept {
    PackPlaybackView view;
    return PlaybackViewAtLease(lease, &view) ? view.ProjectId() : VnObjectId{};
}

std::uint64_t PackPlaybackView::AttenuationGeneration(VnAttenuationId id) const noexcept {
    return ownerStore_ != nullptr
        ? ownerStore_->attenuationBindings.GenerationFor(id) : 0;
}

const PackEffectPresetSnapshot* PackPlaybackView::ResolveEffectPreset(VnObjectId id) const noexcept {
    if (ownerStore_ == nullptr || id == VnObjectId{}) return nullptr;
    const auto& presets = ownerStore_->effectPresets;
    const auto found = std::lower_bound(presets.begin(), presets.end(), id,
        [](const auto& preset, VnObjectId wanted) { return preset.presetId < wanted; });
    return found != presets.end() && found->presetId == id ? &*found : nullptr;
}

VnObjectId PackPlaybackView::ProjectId() const noexcept {
    if (closure_ == nullptr || ownerStore_ == nullptr ||
        closure_->rootOwnerIndex >= ownerStore_->owners.size()) return {};
    return ownerStore_->owners[closure_->rootOwnerIndex].snapshot.definitionView.identity.projectId;
}

std::uint64_t PackPlaybackView::CompositeGeneration() const noexcept {
    return closure_ != nullptr ? closure_->compositeGeneration : 0;
}

std::uint64_t PackPlaybackView::WorldSemanticFingerprint() const noexcept {
    return ownerStore_ != nullptr ? ownerStore_->worldSemanticFingerprint : 0;
}

std::uint32_t PackPlaybackView::OwnerCount() const noexcept {
    return closure_ != nullptr ? closure_->ownerCount : 0;
}

const PackPlaybackOwnerStore::Owner* PackPlaybackView::OwnerAt(
    std::uint32_t closureIndex) const noexcept {
    if (closure_ == nullptr || ownerStore_ == nullptr ||
        closure_->rootOwnerIndex >= ownerStore_->owners.size()) {
        return nullptr;
    }
    const auto& root = ownerStore_->owners[closure_->rootOwnerIndex];
    if (closureIndex >= root.closureOwnerSlots.size()) {
        return nullptr;
    }
    const std::uint32_t ownerSlot = root.closureOwnerSlots[closureIndex];
    if (ownerSlot >= ownerStore_->owners.size()) {
        return nullptr;
    }
    return &ownerStore_->owners[ownerSlot];
}

namespace {

bool FingerprintMatches(std::uint64_t expected, std::uint64_t actual) noexcept {
    return expected == 0 || expected == actual;
}

const TransitionProgramViewV1* FindTransitionProgram(
    const ContainerWorldInstallViewV1& view, VnObjectId ownerId) noexcept {
    if (!PointerCountOk(view.transitionCount, view.transitions) ||
        view.transitionCount == 0) {
        return nullptr;
    }
    const auto* begin = view.transitions;
    const auto* end = begin + view.transitionCount;
    const auto* found = std::lower_bound(
        begin, end, ownerId,
        [](const TransitionProgramViewV1& row, VnObjectId id) {
            return row.ownerContainerStableId < id;
        });
    if (found == end || found->ownerContainerStableId != ownerId) {
        return nullptr;
    }
    return found;
}

const PlayableOccurrencePropertyViewV1* FindOccurrenceKey(
    const ContainerWorldInstallViewV1& view,
    playableproperties::ContentPropertyKindV1 parentKind,
    VnObjectId parentStableId, std::uint32_t ordinal) noexcept {
    if (!PointerCountOk(view.playableOccurrenceCount, view.playableOccurrences) ||
        view.playableOccurrenceCount == 0) {
        return nullptr;
    }
    const auto key = std::tuple(static_cast<std::uint32_t>(parentKind),
                                parentStableId, ordinal);
    const auto* begin = view.playableOccurrences;
    const auto* end = begin + view.playableOccurrenceCount;
    const auto* found = std::lower_bound(
        begin, end, key,
        [](const PlayableOccurrencePropertyViewV1& row, const auto& candidate) {
            return std::tuple(static_cast<std::uint32_t>(row.parentKind),
                              row.parentStableId,
                              row.stableOccurrenceOrdinal) < candidate;
        });
    if (found == end || found->parentKind != parentKind ||
        found->parentStableId != parentStableId ||
        found->stableOccurrenceOrdinal != ordinal) {
        return nullptr;
    }
    return found;
}

} // namespace

const PlayablePropertyProgramViewV1* PackPlaybackView::ResolveProperty(
    playableproperties::ContentPropertyKindV1 kind,
    VnObjectId stableId) const noexcept {
    if (closure_ == nullptr || ownerStore_ == nullptr) {
        return nullptr;
    }
    for (std::uint32_t i = 0; i < closure_->ownerCount; ++i) {
        const auto* owner = OwnerAt(i);
        if (owner == nullptr) {
            return nullptr;
        }
        const PlayablePropertyProgramViewV1* property =
            FindPlayableProperty(owner->snapshot.definitionView, kind, stableId);
        if (property != nullptr) {
            return property;
        }
    }
    return nullptr;
}

ProgramSourceIdentityV1 PackPlaybackView::SourceOf(
    const PackClosureOwnerSnapshot& owner) const noexcept {
    return {closure_->compositeGeneration, owner.packStableId, owner.partitionRevision,
            closure_->leaseIdentity, owner.definitionView.sourceBodyVintage};
}

ProgramSourceIdentityV1 PackPlaybackView::ResolveProgramSource(
    playableproperties::ContentPropertyKindV1 kind, VnObjectId stableId) const noexcept {
    if (closure_ == nullptr || ownerStore_ == nullptr) return {};
    for (std::uint32_t i = 0; i < closure_->ownerCount; ++i) {
        const auto* owner = OwnerAt(i);
        if (owner == nullptr) return {};
        if (FindPlayableProperty(owner->snapshot.definitionView, kind, stableId) != nullptr)
            return SourceOf(owner->snapshot);
    }
    return {};
}

std::uint32_t PackPlaybackView::InitialClosureCapabilities(
    PlayableKindV1 kind, VnObjectId stableId) const noexcept {
    if (ownerStore_ == nullptr) return 0;
    const auto& summaries = ownerStore_->programCapabilities;
    const auto key = std::pair(kind, stableId);
    const auto found = std::lower_bound(summaries.begin(), summaries.end(), key,
        [](const auto& row, const auto& value) {
            return std::pair(row.kind, row.stableId) < value;
        });
    return found != summaries.end() && found->kind == kind && found->stableId == stableId
        ? found->initialClosureCapabilities : 0;
}

VnResult music::ResolveMusicNode(const PackPlaybackView& world, const PlayableRefV1& ref,
                                 ResolvedNode* out) noexcept {
    if (!out) return VN_INVALID_ARG;
    *out = {};
    if (!world.closure_ || !world.ownerStore_ || ref.reserved != 0 ||
        ref.stableId == Id{} || ref.kind > PlayableKindV1::Segment) return VN_BAD_PACK;
    const auto kind = static_cast<playableproperties::ContentPropertyKindV1>(
        static_cast<U32>(ref.kind) + 1);
    for (U32 index = 0; index < world.closure_->ownerCount; ++index) {
        const auto* owner = world.OwnerAt(index);
        if (!owner) return VN_BAD_PACK;
        const auto& view = owner->snapshot.definitionView;
        const auto* property = FindPlayableProperty(view, kind, ref.stableId);
        if (!property) continue;
        if (!SameRef(ref, RefFromProperty(*property))) return VN_BAD_PACK;
        if (ref.kind == PlayableKindV1::Sound || view.sourceBodyVintage != kCurrentWorldBodyVintageV22)
            return VN_UNKNOWN_ID;
        if (!view.musicProgram) return VN_BAD_PACK;
        const auto* node = FindNode(*view.musicProgram, ref.stableId);
        if (!node || !SameRef(ref, node->self)) return VN_BAD_PACK;
        const auto slot = static_cast<std::size_t>(node - view.musicProgram->nodes.data());
        if (slot >= owner->musicNodes.size()) return VN_BAD_PACK;
        const auto& resolved = owner->musicNodes[slot];
        if (resolved.handle.programView != node || resolved.program != view.musicProgram ||
            resolved.handle.semanticFingerprint != node->programFingerprint) return VN_BAD_PACK;
        *out = resolved;
        out->handle.source = world.SourceOf(owner->snapshot);
        out->handle.initialClosureCapabilities = world.InitialClosureCapabilities(ref.kind, ref.stableId);
        return VN_OK;
    }
    return VN_BAD_PACK;
}

ContainerProgramHandleV1 PackPlaybackView::ResolveContainer(
    VnObjectId stableId, std::uint64_t expectedFingerprint) const noexcept {
    if (closure_ == nullptr || ownerStore_ == nullptr) {
        return {};
    }
    for (std::uint32_t i = 0; i < closure_->ownerCount; ++i) {
        const auto* owner = OwnerAt(i);
        if (owner == nullptr) {
            return {};
        }
        const PlayablePropertyProgramViewV1* property = FindPlayableProperty(
            owner->snapshot.definitionView,
            playableproperties::ContentPropertyKindV1::Container, stableId);
        if (property == nullptr) {
            continue;
        }
        const ContainerProgramViewV3* program =
            FindContainerProgram(owner->snapshot.definitionView, stableId);
        if (program != nullptr &&
            FingerprintMatches(expectedFingerprint,
                               program->programSemanticFingerprint)) {
            return {ProgramKindV1::Container, stableId, program->programSemanticFingerprint,
                    SourceOf(owner->snapshot),
                    InitialClosureCapabilities(PlayableKindV1::Container, stableId), program};
        }
        return {};
    }
    return {};
}

TrackProgramHandleV1 PackPlaybackView::ResolveTrack(
    VnObjectId stableId,
    std::uint64_t expectedScheduleFingerprint) const noexcept {
    if (closure_ == nullptr || ownerStore_ == nullptr) {
        return {};
    }
    for (std::uint32_t i = 0; i < closure_->ownerCount; ++i) {
        const auto* owner = OwnerAt(i);
        if (owner == nullptr) {
            return {};
        }
        const TrackScheduleProgramViewV1* schedule =
            FindTrackSchedule(owner->snapshot.definitionView, stableId);
        if (schedule != nullptr &&
            FingerprintMatches(expectedScheduleFingerprint,
                               schedule->scheduleSemanticFingerprint)) {
            return {ProgramKindV1::Track, stableId, schedule->scheduleSemanticFingerprint,
                    SourceOf(owner->snapshot),
                    InitialClosureCapabilities(PlayableKindV1::Track, stableId), schedule};
        }
    }
    return {};
}

SegmentProgramHandleV1 PackPlaybackView::ResolveSegment(
    VnObjectId stableId,
    std::uint64_t expectedScheduleFingerprint) const noexcept {
    if (closure_ == nullptr || ownerStore_ == nullptr) {
        return {};
    }
    for (std::uint32_t i = 0; i < closure_->ownerCount; ++i) {
        const auto* owner = OwnerAt(i);
        if (owner == nullptr) {
            return {};
        }
        const SegmentScheduleProgramViewV1* schedule =
            FindSegmentSchedule(owner->snapshot.definitionView, stableId);
        if (schedule != nullptr &&
            FingerprintMatches(expectedScheduleFingerprint,
                               schedule->scheduleSemanticFingerprint)) {
            return {ProgramKindV1::Segment, stableId, schedule->scheduleSemanticFingerprint,
                    SourceOf(owner->snapshot),
                    InitialClosureCapabilities(PlayableKindV1::Segment, stableId), schedule};
        }
    }
    return {};
}

const PlayableOccurrencePropertyViewV1* PackPlaybackView::ResolveOccurrence(
    playableproperties::ContentPropertyKindV1 parentKind,
    VnObjectId parentStableId, std::uint32_t ordinal) const noexcept {
    if (closure_ == nullptr || ownerStore_ == nullptr) {
        return nullptr;
    }
    for (std::uint32_t i = 0; i < closure_->ownerCount; ++i) {
        const auto* owner = OwnerAt(i);
        if (owner == nullptr) {
            return nullptr;
        }
        const PlayableOccurrencePropertyViewV1* occurrence = FindOccurrenceKey(
            owner->snapshot.definitionView, parentKind, parentStableId, ordinal);
        if (occurrence != nullptr) {
            return occurrence;
        }
    }
    return nullptr;
}

const ActionProgramViewV1* PackPlaybackView::ResolveActionDefinition(VnObjectId id) const noexcept {
    for (std::uint32_t i = 0; i < OwnerCount(); ++i) {
        const auto* owner = OwnerAt(i);
        if (!owner) return nullptr;
        const auto& world = owner->snapshot.definitionView;
        for (std::uint32_t j = 0; j < world.actionCount; ++j) {
            if (world.actions[j].actionStableId == id) return &world.actions[j];
        }
    }
    return nullptr;
}

const TransitionProgramViewV1* PackPlaybackView::ResolveTransition(
    VnObjectId ownerContainerStableId) const noexcept {
    if (closure_ == nullptr || ownerStore_ == nullptr) {
        return nullptr;
    }
    for (std::uint32_t i = 0; i < closure_->ownerCount; ++i) {
        const auto* owner = OwnerAt(i);
        if (owner == nullptr) {
            return nullptr;
        }
        const TransitionProgramViewV1* transition = FindTransitionProgram(
            owner->snapshot.definitionView, ownerContainerStableId);
        if (transition != nullptr) {
            return transition;
        }
    }
    return nullptr;
}

std::uint32_t PackPlaybackView::ResolveVoiceBindings(
    VnObjectId objectId, const PackVoiceBinding** out,
    std::uint32_t capacity) const noexcept {
    for (std::uint32_t i = 0; i < OwnerCount(); ++i) {
        const auto* owner = OwnerAt(i);
        if (owner == nullptr || owner->snapshot.voiceBindings == nullptr) {
            continue;
        }
        const auto& rows = *owner->snapshot.voiceBindings;
        const auto first = std::lower_bound(rows.begin(), rows.end(), objectId,
            [](const PackVoiceBinding& row, VnObjectId object) { return row.objectId < object; });
        const auto last = std::upper_bound(first, rows.end(), objectId,
            [](VnObjectId object, const PackVoiceBinding& row) { return object < row.objectId; });
        const auto count = static_cast<std::uint32_t>(last - first);
        for (std::uint32_t j = 0; out != nullptr && j < std::min(count, capacity); ++j)
            out[j] = &first[j];
        if (count != 0) {
            return count;
        }
    }
    return 0;
}

namespace {

using VoiceBindingLookup = std::uint32_t (*)(
    const void*, VnObjectId, const PackVoiceBinding**, std::uint32_t);

std::uint32_t LookupCatalogVoiceBindings(
    const void* ctx, VnObjectId objectId, const PackVoiceBinding** out,
    std::uint32_t capacity) noexcept {
    const auto* catalog = static_cast<const std::pair<const PackVoiceBinding*,
                                                      std::uint32_t>*>(ctx);
    std::uint32_t count = 0;
    for (std::uint32_t i = 0; i < catalog->second; ++i) {
        if (catalog->first[i].objectId != objectId) {
            continue;
        }
        if (out != nullptr && count < capacity) {
            out[count] = &catalog->first[i];
        }
        ++count;
    }
    return count;
}

std::uint32_t LookupViewVoiceBindings(
    const void* ctx, VnObjectId objectId, const PackVoiceBinding** out,
    std::uint32_t capacity) noexcept {
    return static_cast<const PackPlaybackView*>(ctx)->ResolveVoiceBindings(
        objectId, out, capacity);
}

std::uint32_t CollectCutVoiceBindingsWithLookup(
    const ResolvedPlayablePathRowV1* path, std::uint32_t pathCount,
    VoiceBindingLookup lookup, const void* ctx, const PackVoiceBinding** out,
    std::uint32_t capacity) noexcept {
    if (lookup == nullptr || (pathCount != 0 && path == nullptr)) {
        return 0;
    }
    for (std::uint32_t i = pathCount; i != 0; --i) {
        const PackVoiceBinding* first = nullptr;
        const auto object = path[i - 1].stableId;
        const auto count = lookup(ctx, object, &first, 1);
        if (count == 0) continue;
        if (count == 1 && first->bindingId == VnObjectId{}) return 0;
        if (out != nullptr && capacity != 0) {
            if (count == 1 || capacity == 1) out[0] = first;
            else lookup(ctx, object, out, capacity);
        }
        return count;
    }
    return 0;
}

} // namespace

std::uint32_t CollectCutVoiceBindings(
    const ResolvedPlayablePathRowV1* path, std::uint32_t pathCount,
    const PackVoiceBinding* catalog, std::uint32_t catalogCount,
    const PackVoiceBinding** out, std::uint32_t capacity) noexcept {
    std::pair<const PackVoiceBinding*, std::uint32_t> ctx{catalog, catalogCount};
    return CollectCutVoiceBindingsWithLookup(
        path, pathCount, LookupCatalogVoiceBindings, &ctx, out, capacity);
}

std::uint32_t PackPlaybackView::CollectCutVoiceBindings(
    const ResolvedPlayablePathRowV1* path, std::uint32_t pathCount,
    const PackVoiceBinding** out, std::uint32_t capacity) const noexcept {
    return CollectCutVoiceBindingsWithLookup(
        path, pathCount, LookupViewVoiceBindings, this, out, capacity);
}

} // namespace harken
