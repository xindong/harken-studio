#include "harken/core/detail/MusicProgramInstall.h"
#include "harken/core/MusicTime.h"
#include "harken/core/detail/MusicBlend.h"
#include "harken/core/detail/MusicFingerprint.h"
#include "harken/core/detail/MusicPath.h"

#include <algorithm>
#include <tuple>

namespace harken::music {
namespace {
using Published = PackComposition::PublishedView;
using Property = playableproperties::ContentPropertyKindV1;
using Kind = PlayableKindV1;

struct Entry {
    U32 owner = 0;
    ResolvedNode* resolved = nullptr;
    const PlayablePropertyProgramViewV1* property = nullptr;
    const IsolatedStemBinding* binding = nullptr;
    Entry* parent = nullptr;
    U64 depth = 0;
    U32 voicesPerPass = 0;
    bool visiting = false, linked = false;
    const Node& Definition() const { return *resolved->handle; }
    Id Key() const { return Definition().self.stableId; }
};

using Entries = std::span<Entry>;
Entry* Find(Entries entries, Id id, const PackPlaybackOwnerStore::Owner* scope = nullptr) {
    const auto first = std::lower_bound(entries.begin(), entries.end(), id,
        [](const Entry& row, Id id) { return row.Key() < id; });
    for (auto it = first; it != entries.end() && it->Key() == id; ++it) {
        if (!scope || std::binary_search(scope->closureOwnerSlots.begin(),
                scope->closureOwnerSlots.end(), it->owner)) return &*it;
    }
    return nullptr;
}

bool InitializeOwner(U32 slot, Published& published, PackPlaybackOwnerStore& store,
                     std::vector<Entry>& entries) {
    auto& owner = store.owners[slot];
    const auto& world = owner.snapshot.definitionView;
    const auto& program = *world.musicProgram;
    detail::DecodeResize(owner.musicNodes, program.nodes.size(), published.staging);
    detail::DecodeResize(owner.musicContexts, program.segments.size(), published.staging);
    const auto props = std::span(world.playableProperties, world.playablePropertyCount);
    auto binding = program.isolatedStems.begin();
    for (U32 i = 0; i < program.nodes.size(); ++i) {
        const auto& node = program.nodes[i];
        const auto& self = node.self;
        const auto key = std::pair(static_cast<Property>(1 + static_cast<U32>(self.kind)), self.stableId);
        const auto property = std::lower_bound(props.begin(), props.end(), key, [](const auto& p, const auto& k) {
            return std::pair(p.contentPropertyKind, p.stableId) < k;
        });
        if (property == props.end() || property->stableId != self.stableId ||
            property->contentPropertyKind != key.first) return false;
        auto& resolved = owner.musicNodes[i];
        resolved.handle = {static_cast<ProgramKindV1>(self.kind), self.stableId,
                           node.programFingerprint, {}, 0, &node};
        resolved.program = &program;
        if (self.kind == Kind::Segment) {
            auto& context = owner.musicContexts[node.detail];
            const auto& segment = program.segments[node.detail];
            context = {self.stableId, segment.ticks, segment.clock};
            context.timingFingerprint = ComputeTimingFingerprint(context);
            resolved.segmentContext = &context;
        } else if (self.kind == Kind::Container) {
            resolved.selectionFingerprint = indexed::Selection(program, node, program.curveFingerprints);
            if (!resolved.selectionFingerprint) return false;
        }
        Entry entry{slot, &resolved, &*property};
        if (binding != program.isolatedStems.end() && binding->node == i) {
            entry.binding = &*binding;
            ++binding;
        }
        entries.push_back(entry);
    }
    return true;
}

bool Connect(Entries entries, const PackPlaybackOwnerStore& store) {
    for (auto& entry : entries) {
        const auto& scope = store.owners[entry.owner];
        const auto& node = entry.Definition();
        if (node.parent != Id{}) {
            entry.parent = Find(entries, node.parent, &scope);
            // An installed parent outside this member may corroborate the evidence
            // for a standalone stem, but it cannot supply the borrowed context.
            if (!entry.parent) entry.parent = Find(entries, node.parent);
        }
        for (const auto& edge : entry.resolved->program->Children(node)) {
            if (edge.target.kind == Kind::Sound) continue;
            const auto* child = Find(entries, edge.target.stableId, &scope);
            if (!child || child->Definition().parent != entry.Key() ||
                child->Definition().programFingerprint != edge.expectedMusicFingerprint) return false;
            Find(entries, edge.target.stableId)->linked = true;
        }
    }
    for (const auto& e : entries) {
        if (!e.parent || Find(entries, e.Key())->linked) continue;
        // A stem can be played directly even when its Container omits it.
        // SetRole still verifies the binding, lineage and Segment clock.
        if (!e.binding || e.parent->Definition().self.kind != Kind::Container) return false;
    }
    return true;
}

// A detached stem must attest the exact Segment -> Container* suffix.
// If a copy of an ancestor is installed, also compare its actual lineage.
bool CheckBinding(const Entry& entry, Entries entries) {
    const auto& binding = *entry.binding;
    const auto& view = *entry.resolved->program;
    const auto chain = view.ancestors.subspan(binding.ancestorChain.first, binding.ancestorChain.count);
    const auto& p = *entry.property;
    if (p.structuralAncestorCount < chain.size()) return false;
    const auto* suffix = p.structuralAncestors + p.structuralAncestorCount - chain.size();
    const auto& context = view.isolatedContexts[binding.segmentContext];
    for (std::size_t i = 0; i < chain.size(); ++i) {
        const auto kind = i ? Property::Container : Property::Segment;
        if (suffix[i].contentPropertyKind != kind || suffix[i].stableId != chain[i]) return false;
        if (const auto* ancestor = Find(entries, chain[i])) {
            if (ancestor->property->contentPropertyKind != kind ||
                ancestor->property->programSemanticFingerprint != suffix[i].programSemanticFingerprint ||
                (i && ancestor->Definition().parent != chain[i - 1]) ||
                (!i && ancestor->resolved->segmentContext->timingFingerprint != context.timingFingerprint))
                return false;
        }
    }
    return true;
}

bool SetRole(Entry& entry, Entries entries, const PackPlaybackOwnerStore& store) {
    auto& resolved = *entry.resolved;
    const auto& node = entry.Definition();
    const auto& view = *resolved.program;
    if (entry.binding && !CheckBinding(entry, entries)) return false;
    if (entry.parent) {
        const auto& parent = *entry.parent->resolved;
        const auto kind = parent.handle->self.kind;
        const bool stem = kind == Kind::Segment || (kind == Kind::Container && parent.role == Role::Stem);
        if (stem) {
            const auto& slots = store.owners[entry.owner].closureOwnerSlots;
            if (!std::binary_search(slots.begin(), slots.end(), entry.parent->owner) && !entry.binding)
                return false;
            if (entry.binding && parent.segmentContext->timingFingerprint != entry.binding->effectiveTimingFingerprint)
                return false;
            resolved.role = Role::Stem;
            resolved.segmentContext = entry.binding ? &view.isolatedContexts[entry.binding->segmentContext]
                                                    : parent.segmentContext;
        } else if (entry.binding) return false;
    } else if (entry.binding) {
        resolved.role = Role::Stem;
        resolved.segmentContext = &view.isolatedContexts[entry.binding->segmentContext];
    } else if (node.parent != Id{}) {
        const auto& p = *entry.property;
        if (!p.structuralAncestorCount || p.structuralAncestors[p.structuralAncestorCount - 1].stableId != node.parent)
            return false;
        for (U32 i = p.structuralAncestorCount; i; --i) {
            const auto kind = p.structuralAncestors[i - 1].contentPropertyKind;
            if (kind != Property::Container) {
                if (kind == Property::Segment) return false;
                break;
            }
        }
    }
    if (node.self.kind == Kind::Track)
        return (view.tracks[node.detail].ownBounds == absent) == (resolved.role == Role::Stem);
    if (resolved.role == Role::Stem) {
        if (node.self.kind != Kind::Container) return false;
        const auto& container = view.containers[node.detail];
        if (container.mode == Mode::Queue) return false;
        for (const auto& row : view.Rows(container))
            if (row.repeat.total != 1) return false;
        for (const auto& child : view.Children(node))
            if (child.target.kind != Kind::Container && child.target.kind != Kind::Track) return false;
    }
    return true;
}

bool ResolveRoles(Entries entries, const PackPlaybackOwnerStore& store,
                  std::vector<Entry*>& order, detail::PackDecodeCharge& scratch) {
    std::vector<Entry*> stack;
    detail::DecodeReserve(stack, entries.size(), scratch);
    detail::DecodeReserve(order, entries.size(), scratch);
    for (auto& row : entries) {
        auto* e = &row;
        while (e && !e->depth) {
            if (e->visiting) return false;
            e->visiting = true;
            stack.push_back(e);
            e = e->parent;
        }
        while (!stack.empty()) {
            e = stack.back();
            stack.pop_back();
            if (!SetRole(*e, entries, store)) return false;
            e->depth = e->parent ? e->parent->depth + 1 : 1;
            e->visiting = false;
            order.push_back(e);
        }
    }
    // Equal identities in distinct owners may be reached in a different order.
    std::sort(order.begin(), order.end(), [](auto* a, auto* b) { return a->depth > b->depth; });
    return true;
}

struct Amount {
    U64 paths = 0, rows = 0, voices = 0;
    bool Accumulate(Amount other) {
        if (other.paths > UINT32_MAX - paths || other.rows > UINT32_MAX - rows ||
            other.voices > UINT32_MAX - voices) return false;
        paths += other.paths;
        rows += other.rows;
        voices += other.voices;
        return true;
    }
    void Remove(Amount other) {
        paths -= other.paths;
        rows -= other.rows;
        voices -= other.voices;
    }
    void Max(Amount other) {
        paths = std::max(paths, other.paths);
        rows = std::max(rows, other.rows);
        voices = std::max(voices, other.voices);
    }
};

struct ClipBoundary {
    I64 at = 0;
    bool enter = false;
    Amount amount{};
};

MusicDemand SoundDemand(const Published& published, const PackPlaybackOwnerStore::Owner& scope, Id id) {
    MusicDemand sound{};
    sound.maxFullRows = sound.maxSignalRows = sound.simultaneousPaths = 1;
    sound.simultaneousRows = sound.simultaneousVoices = sound.preparationVoices = 1;
    sound.features = kBase;
    for (const auto slot : scope.closureOwnerSlots) {
        const auto& media = published.owners[slot].residentSounds;
        if (std::binary_search(media.begin(), media.end(), id)) {
            sound.hasStreams = false;
            break;
        }
    }
    return sound;
}

U32 BoundedVoices(U64 value) noexcept {
    return static_cast<U32>(std::min<U64>(value, UINT32_MAX));
}

U32 RepeatedVoices(U32 voices, Count count) noexcept {
    return BoundedVoices(U64{voices} * (count.infinite ? UINT32_MAX : count.total));
}

// The same Queue can be placed several times with different Loop overrides.
// Use the validated occurrence of this edge, not the child's root loop.
Count LoopAt(const ContainerWorldInstallViewV1& world, const Node& node, U32 ordinal, Count fallback) {
    const auto rows = std::span(world.playableOccurrences, world.playableOccurrenceCount);
    const auto key = std::tuple(static_cast<Property>(1 + static_cast<U32>(node.self.kind)), node.self.stableId, ordinal);
    const auto keyOf = [](const auto& row) {
        return std::tuple(row.parentKind, row.parentStableId, row.stableOccurrenceOrdinal);
    };
    const auto found = std::lower_bound(rows.begin(), rows.end(), key,
        [&](const auto& r, const auto& k) { return keyOf(r) < k; });
    return found != rows.end() && keyOf(*found) == key ? OccurrenceLoop(fallback, found->payload) : fallback;
}

// Measure one entry of this tree. Every separately prepared transition instance
// reserves its own demand, including an outgoing instance until its last ACK.
VnResult Measure(Entry& entry, Entries entries, const Published& published,
                 const PackPlaybackOwnerStore& store) {
    const auto& owner = store.owners[entry.owner];
    auto& resolved = *entry.resolved;
    const auto& node = entry.Definition();
    const auto& program = *resolved.program;
    auto& cost = resolved.demand;
    const bool container = node.self.kind == Kind::Container;
    const U64 rows = node.self.kind == Kind::Segment ? 1 : 2;
    cost.hasStreams = false;
    cost.features = kBase | (resolved.role == Role::Stem ? kStem : 0);
    cost.maxContainerDepth = cost.maxSignalRows = container ? 1 : 0;
    cost.maxFullRows = 1;
    const auto demandOf = [&](const Child& child, U32 occurrence = absent) {
        if (child.target.kind == Kind::Sound) return SoundDemand(published, owner, child.target.stableId);
        const auto* target = Find(entries, child.target.stableId, &owner);
        auto demand = target->resolved->demand;
        if (occurrence != absent && target->voicesPerPass) {
            const auto& queue = target->resolved->program->containers[target->Definition().detail];
            const auto count = LoopAt(owner.snapshot.definitionView, node, occurrence, queue.queueLoop);
            demand.preparationVoices = RepeatedVoices(target->voicesPerPass, count);
        }
        return demand;
    };
    const auto addVoices = [&](U32 count) {
        cost.preparationVoices = BoundedVoices(U64{cost.preparationVoices} + count);
    };
    const auto amountOf = [](const MusicDemand& child, U64 rows) {
        return Amount{child.simultaneousPaths, child.simultaneousRows + rows * child.simultaneousPaths,
                      child.simultaneousVoices};
    };
    // Grid rows for a Blend add their weights per child. Each such child
    // advances exactly once, even when several regions overlap.
    const auto children = program.Children(node);
    const auto* blend = container && program.containers[node.detail].mode == Mode::Blend
        ? &program.containers[node.detail] : nullptr;
    detail::PackDecodeCharge charge(published.staging.Budget());
    struct BlendChild { bool mapped = false; U32 voices = 0; };
    std::vector<BlendChild> mapped;
    if (blend) {
        // A stem with a stored ByRegion setting runs every child in phase.
        // Its role may only be known after composing several owners.
        if (blend->maxActiveRows && blend->maxActiveRows < children.size() &&
            StartsAllBlendChildren(*blend, resolved.role)) return VN_BAD_PACK;
        detail::DecodeResize(mapped, children.size(), charge);
        for (const auto& row : program.Rows(*blend)) {
            const auto* child = FindChild(program, node, row.childOrdinal);
            if (!child) return VN_BAD_PACK;
            auto& item = mapped[child - children.data()];
            item.mapped = true;
            item.voices = std::max(item.voices, demandOf(*child, row.occurrenceOrdinal).preparationVoices);
        }
    }
    Amount peak;
    for (std::size_t i = 0; i < children.size(); ++i) {
        const bool hasRow = !blend || mapped[i].mapped;
        if (!hasRow && !StartsAllBlendChildren(*blend, resolved.role)) continue;
        const auto pathRows = hasRow ? rows : 1u;
        const auto branch = demandOf(children[i]);
        cost.maxContainerDepth = std::max(cost.maxContainerDepth, branch.maxContainerDepth + container);
        cost.maxSelectionSteps = std::max(cost.maxSelectionSteps, branch.maxSelectionSteps + 1);
        cost.maxFullRows = std::max(cost.maxFullRows, branch.maxFullRows + pathRows);
        cost.maxSignalRows = std::max(cost.maxSignalRows, branch.maxSignalRows + container);
        cost.features |= branch.features;
        cost.hasStreams |= branch.hasStreams;
        if (node.self.kind == Kind::Segment || blend) {
            if (!peak.Accumulate(amountOf(branch, pathRows))) return VN_PACK_RESIDENT_CAPACITY;
            addVoices(blend && hasRow ? mapped[i].voices : branch.preparationVoices);
        }
    }
    if (container) {
        const auto& c = program.containers[node.detail];
        if (c.mode == Mode::Queue) cost.features |= kQueue | kTransition;
        if (c.mode == Mode::Blend) cost.features |= kBlend;
        if (c.response == Response::Live) cost.features |= kLive;
        if (c.mode == Mode::Match && c.response == Response::Live) cost.features |= kTransition;
        if (!blend) {
            const bool queue = c.mode == Mode::Queue;
            for (const auto& row : program.Rows(c)) {
                if (row.childOrdinal == absent) continue;
                const auto child = demandOf(*FindChild(program, node, row.childOrdinal), row.occurrenceOrdinal);
                peak.Max(amountOf(child, rows));
                const auto voices = RepeatedVoices(child.preparationVoices, row.repeat);
                if (queue && c.order == Order::Sequence) addVoices(voices);
                else cost.preparationVoices = std::max(cost.preparationVoices, voices);
            }
            if (queue) {
                // A random pass can draw the heaviest row on every draw.
                if (c.order == Order::Random)
                    cost.preparationVoices = BoundedVoices(U64{cost.preparationVoices} * c.rows.count);
                entry.voicesPerPass = cost.preparationVoices;
                cost.preparationVoices = RepeatedVoices(entry.voicesPerPass, c.queueLoop);
            }
        }
    } else if (node.self.kind == Kind::Track) {
        const auto clips = program.Clips(program.tracks[node.detail]);
        std::vector<ClipBoundary> boundaries;
        if (clips.size() > boundaries.max_size() / 2) return VN_PACK_RESIDENT_CAPACITY;
        detail::DecodeReserve(boundaries, 2 * clips.size(), charge);
        for (const auto& clip : clips) {
            const auto child = demandOf(*FindChild(program, node, clip.childOrdinal), clip.occurrenceOrdinal);
            addVoices(child.preparationVoices);
            const auto branch = amountOf(child, rows);
            boundaries.push_back({clip.start, true, branch});
            boundaries.push_back({clip.start + clip.duration, false, branch});
        }
        std::sort(boundaries.begin(), boundaries.end(), [](const auto& a, const auto& b) {
            // Intervals are half-open, so an exit at a shared boundary goes first.
            return std::pair(a.at, a.enter) < std::pair(b.at, b.enter);
        });
        Amount active;
        for (const auto& b : boundaries) {
            if (b.enter) {
                if (!active.Accumulate(b.amount)) return VN_PACK_RESIDENT_CAPACITY;
            } else active.Remove(b.amount);
            peak.Max(active);
        }
    }
    cost.simultaneousPaths = peak.paths;
    cost.simultaneousRows = peak.rows;
    cost.simultaneousVoices = peak.voices;
    return ValidateMusicExecution(cost, kKnownFeatures);
}

VnResult IncludeAncestors(Entry& entry) {
    const auto& p = *entry.property;
    auto& cost = entry.resolved->demand;
    const U64 prefix = p.structuralAncestorCount ? p.structuralAncestorCount
                                                  : p.organizationLayerAncestorCount;
    cost.maxFullRows += prefix;
    cost.simultaneousRows += prefix * cost.simultaneousPaths;
    for (U32 i = 0; i < p.structuralAncestorCount; ++i) {
        if (p.structuralAncestors[i].contentPropertyKind == Property::Container)
            ++cost.maxSignalRows;
    }
    return ValidateMusicExecution(cost, kKnownFeatures);
}

bool Representable(const Bounds& bounds, const Clock* clock, U32 rate) noexcept {
    Instant first, last, exit, span;
    return ToInstant(bounds.contentStart, rate, clock, first) &&
        ToInstant(bounds.contentEnd, rate, clock, last) && ToInstant(bounds.exit, rate, clock, exit) &&
        (!bounds.exit || exit.frame > 0) &&
        Subtract(std::max(last, exit), std::min(first, Instant{}), span) && span.frame < INT64_MAX;
}

bool Representable(const ResolvedNode& node, U32 rate) noexcept {
    if (node.handle->self.kind != Kind::Track) return true;
    const auto& data = *node.program;
    const auto& track = data.tracks[node.handle->detail];
    const auto* clock = node.segmentContext ? &node.segmentContext->clock : nullptr;
    if (!clock && !Representable(data.trackBounds[track.ownBounds], nullptr, rate)) return false;
    for (const auto& clip : data.Clips(track)) {
        // A repeated clip must span a sample at every fractional entry phase.
        Instant first, last, length;
        if (!ToInstant(clip.start, rate, clock, first) ||
            !ToInstant(clip.start + clip.duration, rate, clock, last) ||
            !Subtract(last, first, length) || length.frame < 1 || length.frame == INT64_MAX) return false;
    }
    return true;
}

} // namespace

VnResult ValidateMusicTiming(const Published& published, U32 rate) noexcept {
    if (!published.playbackStore) return VN_OK;
    for (const auto& owner : published.playbackStore->owners) {
        if (owner.musicNodes.empty()) continue;
        const auto& program = *owner.snapshot.definitionView.musicProgram;
        for (const auto& context : owner.musicContexts)
            if (!Representable(context.ticks, &context.clock, rate)) return VN_CAPABILITY_UNAVAILABLE;
        for (const auto& context : program.isolatedContexts)
            if (!Representable(context.ticks, &context.clock, rate)) return VN_CAPABILITY_UNAVAILABLE;
        for (const auto& node : owner.musicNodes)
            if (!Representable(node, rate)) return VN_CAPABILITY_UNAVAILABLE;
    }
    return VN_OK;
}

VnResult BuildMusicIndex(Published& published, PackPlaybackOwnerStore& store) {
    std::size_t count = 0;
    for (const auto& owner : published.owners) {
        if (owner.readiness != PackOwnerReadiness::Active || !owner.view.musicProgram) continue;
        const auto n = owner.view.musicProgram->nodes.size();
        if (n > UINT32_MAX - count) return VN_PACK_RESIDENT_CAPACITY;
        count += n;
    }
    if (!count) return VN_OK;
    detail::PackDecodeCharge scratch(published.staging.Budget());
    std::vector<Entry> entries;
    detail::DecodeReserve(entries, count, scratch);
    for (U32 slot = 0; slot < published.owners.size(); ++slot) {
        const auto& owner = published.owners[slot];
        if (owner.readiness != PackOwnerReadiness::Active || !owner.view.musicProgram) continue;
        if (!InitializeOwner(slot, published, store, entries)) return VN_BAD_PACK;
    }
    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
        return std::pair(a.Key(), a.owner) < std::pair(b.Key(), b.owner);
    });
    std::vector<Entry*> order;
    if (!Connect(entries, store) || !ResolveRoles(entries, store, order, scratch)) return VN_BAD_PACK;
    for (auto* entry : order) {
        const auto result = Measure(*entry, entries, published, store);
        if (result != VN_OK) return result;
    }
    // Only a root contributes its inline ancestry. Child definitions have
    // already inherited the path of the actual occurrence above them.
    for (auto& entry : entries) {
        const auto result = IncludeAncestors(entry);
        if (result != VN_OK) return result;
    }
    return VN_OK;
}
} // namespace harken::music
