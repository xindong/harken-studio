// The deferred-intent pool: intents accepted now that are due beyond the
// schedulable window, held until the window reaches them.
//
// An intent whose due frame is past the horizon cannot be filed as a scheduled
// transaction yet, and refusing it would make "how far ahead may I schedule" a
// question authors have to answer. So it waits here, stamped with its owner, and
// materializes into a transaction once the window covers it.
//
// The engine grows stable rows on the logic thread before publishing intents.
// Explicitly bounded pools also support a per-owner admission budget.
//
// Cancellation is by stamp rather than by search. An intent carries the owner's
// schedule epoch, so cancelling the owner invalidates every intent it queued
// without the canceller having to find them. Invalidated intents are dropped
// when the window reaches them, which keeps cancellation constant-time and
// leaves the pool's occupancy honest until then.
//
// Logic thread only.
#ifndef HARKEN_CORE_DEFERRED_INTENT_POOL_H
#define HARKEN_CORE_DEFERRED_INTENT_POOL_H

#include "harken/ObjectId.h"
#include "harken/core/LogicCommitCoordinator.h"
#include "harken/core/PlayableInstanceTable.h"

#include "harken/core/GrowingRowStorage.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace harken {

class ActionDeferredRecordTable;

enum class DeferredIntentOwnerDomain : std::uint8_t {
    Playable = 0,
    Action = 1,
};

enum class DeferredSoundTiming : std::uint8_t { Ordered, Relative, Fixed };
enum class DeferredMediaWait : std::uint8_t { None, Opening, Missed };

// Admission must prove that a Sound or a whole group has no other dependencies.
// The payload remains opaque to the pool.
struct DeferredIntent {
    DeferredIntentOwnerDomain ownerDomain =
        DeferredIntentOwnerDomain::Playable;
    DeferredSoundTiming soundTiming = DeferredSoundTiming::Ordered;
    DeferredMediaWait mediaWait = DeferredMediaWait::None;
    std::uint64_t ownerHandle = 0;
    std::uint64_t ownerEpoch = 0;
    std::uint64_t dueFrame = 0;
    // The long fade of a Stop begins this much before the frame it is due.
    std::uint64_t leadFrames = 0;
    std::uint64_t payload = 0;
    LogicCommitSequence commitSequence = 0;
    std::uint64_t executionOrdinal = 0;
    std::uint64_t notBeforeQuantum = 0;
    VnObjectId independentSound{};

    // Present only for an independent group. Includes the leader, sorted once at admission.
    std::shared_ptr<const std::vector<VnObjectId>> soundSet;
    bool IndependentOf(const DeferredIntent& other) const noexcept;
    bool CanYieldTo(const DeferredIntent& other) const noexcept {
        return mediaWait == DeferredMediaWait::Opening && IndependentOf(other);
    }

    bool OrdersSoundBefore(const DeferredIntent& other) const noexcept {
        return mediaWait != DeferredMediaWait::Missed && !IsNull(independentSound) &&
               !IsNull(other.independentSound) && !IndependentOf(other);
    }

    // A Stop has captured its target. Neither pages nor the other steps of its frame wait for it.
    bool HoldsNothing() const noexcept {
        return soundTiming == DeferredSoundTiming::Relative && dueFrame != 0;
    }

    // Give an untried peer a turn, then rotate outstanding independent opens.
    bool YieldsClaimTo(const DeferredIntent& other) const noexcept {
        return dueFrame == other.dueFrame && CanYieldTo(other) &&
               (other.mediaWait != DeferredMediaWait::Opening || notBeforeQuantum > other.notBeforeQuantum);
    }
};

enum class DeferredIntentRefusal : std::uint32_t {
    None = 0,
    PoolFull = 1,
    OwnerCapReached = 2,
    GenerationExhausted = 3,
    ProtocolViolation = 4,
    OutOfMemory = 5,
};

enum class DeferredIntentEntryState : std::uint8_t {
    Free = 0,
    Held = 1,
    Claimed = 2,
    Quarantined = 3,
    Prepared = 4,
};

struct DeferredIntentToken {
    std::uint32_t slot = UINT32_MAX;
    std::uint64_t generation = 0;

    bool Valid() const { return slot != UINT32_MAX && generation != 0; }
};

struct DeferredIntentRetryReservation {
    DeferredIntentToken poolToken{};
    std::uint32_t recordSlot = UINT32_MAX;
    std::uint64_t recordGeneration = 0;

    bool Valid() const noexcept {
        return poolToken.Valid() && recordSlot != UINT32_MAX &&
               recordGeneration != 0;
    }
};

struct DeferredIntentAddResult {
    DeferredIntentRefusal status = DeferredIntentRefusal::None;
    DeferredIntentToken token;
};

struct DeferredIntentClaim {
    DeferredIntentToken token;
    DeferredIntent intent;
};

struct StaleIntentSink {
    void* context = nullptr;
    void (*release)(void*, const DeferredIntentClaim&) = nullptr;
};

class DeferredIntentPool {
public:
    // capacity bounds the whole pool; maxPerOwner bounds any single owner. A
    // maxPerOwner of 0 means an owner may use the whole pool, which is only
    // sensible in a single-owner test.
    DeferredIntentPool() = default;
    DeferredIntentPool(std::uint32_t capacity, std::uint32_t maxPerOwner);
    DeferredIntentPool(const DeferredIntentPool&) = delete;
    DeferredIntentPool& operator=(const DeferredIntentPool&) = delete;
    DeferredIntentPool(DeferredIntentPool&&) = delete;
    DeferredIntentPool& operator=(DeferredIntentPool&&) = delete;
    ~DeferredIntentPool();

    std::uint32_t Capacity() const {
        return static_cast<std::uint32_t>(m_entries.size());
    }
    std::uint32_t MaxPerOwner() const { return m_maxPerOwner; }

    bool PrepareAvailable(std::uint32_t count) noexcept;
    void SetCommitPageLimitForTests(std::size_t pages) noexcept { m_entries.SetCommitPageLimitForTests(pages); }

    DeferredIntentAddResult AddPrepared(const DeferredIntent& intent);
    bool CommitPrepared(DeferredIntentToken token);
    bool AbandonPrepared(DeferredIntentToken token);
    DeferredIntentAddResult AddClaimable(const DeferredIntent& intent);
    DeferredIntentRefusal Add(const DeferredIntent& intent) {
        return AddClaimable(intent).status;
    }

    std::uint32_t ClaimDue(std::uint64_t windowEndFrame,
                           const PlayableInstanceTable& instances,
                           DeferredIntentClaim* out, std::uint32_t capacity,
                           std::uint32_t* staleDropped = nullptr,
                           std::uint32_t* dueCount = nullptr,
                           std::uint64_t currentQuantum = UINT64_MAX,
                           StaleIntentSink stale = {});
    DeferredIntentRefusal Retry(DeferredIntentToken token,
                                std::uint64_t notBeforeQuantum = 0,
                                bool waitingForOpen = false);
    DeferredIntentAddResult Replace(DeferredIntentToken token,
                                    const DeferredIntent& intent);
    bool Release(DeferredIntentToken token);
    bool Cancel(DeferredIntentToken token);
    bool CanResetForTransport(bool* generationExhausted = nullptr) const noexcept;
    bool ResetForTransport() noexcept;

    // Intents held, and held for one owner.
    std::uint32_t Count() const { return m_count; }
    std::uint32_t PreparedCount() const { return m_preparedCount; }
    std::uint32_t CountForOwner(PlayableInstanceHandle owner) const;
    std::uint32_t CountForOwner(DeferredIntentOwnerDomain domain,
                                std::uint64_t ownerHandle) const;
    std::uint32_t HighWater() const { return m_highWater; }
    std::uint64_t EarliestHeldDueBefore(std::uint64_t cutoffFrame) const;
    bool SetGenerationForTests(std::uint32_t slot,
                               std::uint64_t generation);
    bool SetTokenGenerationForTests(DeferredIntentToken token,
                                    std::uint64_t generation,
                                    DeferredIntentToken* outToken);

    // Releases every intent due before windowEndFrame, appending the ones whose
    // owner stamp still validates to out and dropping the rest. When provided,
    // droppedPayloads receives the opaque payload of each stale intent so its
    // caller-owned side storage can be reclaimed. Returns the stale count.
    std::uint32_t Materialize(std::uint64_t windowEndFrame,
                              const PlayableInstanceTable& instances,
                              std::vector<DeferredIntent>* out,
                              std::vector<std::uint64_t>* droppedPayloads =
                                  nullptr);

    // Drops every intent whose owner stamp no longer validates, without waiting
    // for the window. Returns how many were dropped. Reclaiming room early is
    // optional: correctness does not depend on it, only occupancy does.
    std::uint32_t DropStale(
        const PlayableInstanceTable& instances,
        std::vector<std::uint64_t>* droppedPayloads = nullptr,
        StaleIntentSink stale = {});

private:
    friend class ActionDeferredRecordTable;

    struct Entry {
        DeferredIntentEntryState state = DeferredIntentEntryState::Free;
        std::uint64_t generation = 1;
        DeferredIntent intent;
        DeferredIntentRetryReservation retryReservation{};
        const ActionDeferredRecordTable* preparedPairOwner = nullptr;
        std::uint64_t preparedPairMarker = 0;
    };

    Entry* Validate(DeferredIntentToken token,
                    DeferredIntentEntryState expected);
    void CommitValidatedPrepared(Entry& entry) noexcept;
    std::uint32_t OccupancyForOwner(DeferredIntentOwnerDomain domain,
                                    std::uint64_t ownerHandle) const;
    void FreeEntry(Entry& entry);
    void HoldForRetry(Entry& entry, std::uint64_t notBeforeQuantum, bool waitingForOpen) noexcept;

    GrowingRowStorage<Entry> m_entries;
    std::uint32_t m_limit = UINT32_MAX;
    std::uint32_t m_quarantined = 0;
    std::uint32_t m_maxPerOwner = 0;
    std::uint32_t m_count = 0;
    std::uint32_t m_preparedCount = 0;
    std::uint32_t m_highWater = 0;
    // Conservative lower bound, refreshed only on reaching an open's deadline.
    std::uint64_t m_firstOpeningFrame = UINT64_MAX;
};

} // namespace harken

#endif // HARKEN_CORE_DEFERRED_INTENT_POOL_H
