#include "music/MusicRevision.h"

#include "Engine.h"

#include <algorithm>

namespace harken::music {
namespace {
using Property = playableproperties::ContentPropertyKindV1;

Property PropertyKind(PlayableKindV1 kind) noexcept {
    return static_cast<Property>(static_cast<U32>(kind) + 1);
}

const PackComposition::PublishedOwner* ActiveOwner(const PackComposition::PublishedView& published,
                                                    U64 stableId) noexcept {
    for (const auto& owner : published.owners)
        if (owner.packStableId == stableId && owner.readiness == PackOwnerReadiness::Active)
            return &owner;
    return nullptr;
}

} // namespace

VnResult QueryMusicRevision(const Engine& engine, const PackPartitionLease& authority,
                            PlayableKindV1 kind, Id id, MusicRevision& out) noexcept {
    out = {};
    if (kind > PlayableKindV1::Segment || id == Id{}) return VN_INVALID_ARG;
    const auto& packs = engine.packComposition;
    PackPlaybackView previous;
    if (!packs.PlaybackViewAtLease(authority, &previous) ||
        engine.packs.ValidateResourceClosure(authority.resourceClosureToken) != VN_OK)
        return VN_STALE_HANDLE;
    const auto source = previous.ResolveProgramSource(PropertyKind(kind), id);
    if (!source.ownerStableId) return VN_UNKNOWN_ID;
    const auto* current = packs.Published();
    if (!current || !current->playbackStore) return VN_CONTENT_NOT_LOADED;
    if (current->projectId != previous.ProjectId()) return VN_AUTHORITY_CONFLICT;
    const auto* root = ActiveOwner(*current, authority.packStableId);
    const auto* provider = ActiveOwner(*current, source.ownerStableId);
    if (!root || !provider) return VN_CONTENT_NOT_LOADED;
    const auto rootSlot = static_cast<std::size_t>(root - current->owners.data());
    const auto slot = static_cast<U32>(provider - current->owners.data());
    if (rootSlot >= current->playbackStore->owners.size()) return VN_BAD_PACK;
    const auto& closure = current->playbackStore->owners[rootSlot].closureOwnerSlots;
    if (!std::binary_search(closure.begin(), closure.end(), slot)) return VN_AUTHORITY_CONFLICT;

    const auto& world = provider->view;
    const auto rows = std::span(world.playableProperties, world.playablePropertyCount);
    const auto key = std::pair(PropertyKind(kind), id);
    const auto property = std::lower_bound(rows.begin(), rows.end(), key, [](const auto& row, const auto& k) {
        return std::pair(row.contentPropertyKind, row.stableId) < k;
    });
    if (property == rows.end() || property->contentPropertyKind != key.first || property->stableId != id)
        return VN_UNKNOWN_ID;
    const U64 program = kind == PlayableKindV1::Sound
        ? property->programSemanticFingerprint : ProgramFingerprint(world, id);
    if (!program || (kind != PlayableKindV1::Sound && source.sourceBodyVintage != kCurrentWorldBodyVintageV22))
        return VN_PACK_INCOMPATIBLE;
    out = {current->compositeGeneration, provider->packStableId, provider->partitionRevision,
           provider->contentRevision, provider->resourceRevision, program};
    return VN_OK;
}

VnResult AcquireMusicRevision(Engine& engine, const PackPartitionLease& authority,
                              PlayableKindV1 kind, Id id, MusicRevisionLease& out) noexcept {
    if (out) return VN_IN_USE;
    MusicRevision revision;
    const auto queried = QueryMusicRevision(engine, authority, kind, id, revision);
    if (queried != VN_OK) return queried;

    // Do not pass authority as caller: that lookup intentionally stays inside
    // the old generation. Pin the verified owner in the new generation instead.
    PackIdentityLookup current;
    const auto acquired = engine.AcquirePackIdentityLease(id, PackLeaseSlice::Playable, &current,
                                                         nullptr, revision.ownerStableId);
    if (acquired != VN_OK) return acquired;
    const auto fail = [&](VnResult result) {
        return engine.ReleasePackIdentityLease(current.lease) == VN_OK ? result : VN_RUNTIME_RECREATE_REQUIRED;
    };
    PackPlaybackView view;
    if (!engine.packComposition.PlaybackViewAtLease(current.lease, &view) ||
        view.CompositeGeneration() != revision.compositeGeneration)
        return fail(VN_PACK_STALE_REVISION);
    const auto* property = view.ResolveProperty(PropertyKind(kind), id);
    const auto source = view.ResolveProgramSource(PropertyKind(kind), id);
    if (!property || property != current.playableRow || source.ownerStableId != revision.ownerStableId ||
        source.ownerRevision != revision.partitionRevision) return fail(VN_PACK_STALE_REVISION);
    const PlayableRefV1 ref{kind, 0, id, property->programSemanticFingerprint, property->contentRevision,
                            property->routeStableId, property->compatibilityFingerprint};
    if (kind != PlayableKindV1::Sound) {
        ResolvedNode node;
        if (ResolveMusicNode(view, ref, &node) != VN_OK ||
            node.handle.semanticFingerprint != revision.programFingerprint) return fail(VN_BAD_PACK);
    }
    out = {current.lease, view, ref, revision};
    return VN_OK;
}

VnResult ReleaseMusicRevision(Engine& engine, MusicRevisionLease& pin) noexcept {
    if (!pin) return VN_OK;
    const auto result = engine.ReleasePackIdentityLease(pin.lease);
    if (result == VN_OK) pin = {};
    return result;
}
} // namespace harken::music
