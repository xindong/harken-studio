#ifndef HARKEN_API_MUSIC_REVISION_H
#define HARKEN_API_MUSIC_REVISION_H

#include "harken/core/PackPlaybackView.h"
#include "harken/core/PackReadinessContract.h"

namespace harken {
struct Engine;

namespace music {

struct MusicRevision {
    U64 compositeGeneration = 0, ownerStableId = 0, partitionRevision = 0;
    U64 contentRevision = 0, resourceRevision = 0, programFingerprint = 0;
    bool operator==(const MusicRevision&) const = default;
};

// Control-thread lease. The owner releases it after the last instance, rule,
// pending install and retirement ACK borrowing the view has completed.
struct MusicRevisionLease {
    PackPartitionLease lease{};
    PackPlaybackView view{};
    PlayableRefV1 ref{};
    MusicRevision revision{};
    explicit operator bool() const noexcept { return lease.leaseToken != 0; }
};

// Query does not pin the revision. Use the returned lease's revision as the
// authoritative generation when choosing a new instance or transition.
VnResult QueryMusicRevision(const Engine&, const PackPartitionLease& authority,
                            PlayableKindV1 kind, Id id, MusicRevision& out) noexcept;
VnResult AcquireMusicRevision(Engine&, const PackPartitionLease& authority,
                              PlayableKindV1 kind, Id id, MusicRevisionLease& out) noexcept;
VnResult ReleaseMusicRevision(Engine&, MusicRevisionLease&) noexcept;

} // namespace music
} // namespace harken

#endif
