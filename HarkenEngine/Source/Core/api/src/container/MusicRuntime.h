#pragma once

#include "../Engine.h"
#include "../music/MusicRevision.h"
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif
#include "harken/core/MusicPlan.h"
#include "harken/media/MusicMedia.h"

#include <deque>
#include <map>
#include <memory>
#include <vector>

namespace harken {

// All of these objects are control-owned. Only the fully initialized audio
// descriptor (including its backing arrays and transport) crosses to the mixer.
struct EngineMusicLeaf {
    PackPartitionLease lease{};
    PackPlaybackView view{};
    music::PlannedLeaf planned;
    ResolvedPlayablePropertyCutStorageV1 cut;
    std::vector<const PackVoiceBinding*> bindings;
    music::MusicAudioBinding binding;
    const music::MusicTransport* transport = nullptr; // Owned by the tree containing this leaf.
    music::MusicLeafReceipt receipt;
    std::unique_ptr<music::MusicMediaReservation> media;
    music::MusicMediaProof proof;
    EngineScheduleAggregateChild* child = nullptr;
    bool installed = false;
    bool withdrawn = false;
    bool scheduledExit = false;
    bool missedAdmission = false;
    bool pendingVoice = false;
    // A pending child can retry until the admission window closes.
    VnResult admissionResult = VN_OK;
    // The latest accepted parameter page may precede its audio receipt.
    music::MusicPitchCursor projectedPitch{};
    // Logical frame of the last loop wrap at the saved cursor.
    std::uint64_t cycleEntry = music::forever;
};

enum class EngineMusicPurpose { Entry, Transition, SourceContinuation, Region, Recovery, Clock };
struct EngineMusicTakeover {
    music::MusicPlaybackKey previous{};
    music::Attempt incoming{};
    std::uint64_t frame{};
};

struct EngineMusicOperation {
    EngineMusicPurpose purpose = EngineMusicPurpose::Clock;
    std::vector<EngineMusicLeaf*> members;
    std::vector<music::GainWindow> regions;
    EngineMusicOperation* replaces = nullptr;
    std::vector<bool> acknowledged;
    music::InstanceId entryClip = 0;
    std::uint64_t anchor = music::forever;
    std::uint64_t releaseAfter = music::forever;
    music::MusicAudioOperation audio;
    music::MusicAudioDesc desc{};
    music::Attempt attempt{};
    std::vector<music::MusicAudioBinding> bindings;
    std::vector<std::vector<music::MusicGainSegment>> gains;
    std::deque<std::vector<music::MusicGainPoint>> points;
    std::vector<music::Event> events;
    bool published = false;
    bool retired = false;
    bool cancelled = false;
    bool targetDisarmed = false;
    bool withdrawnFromCurrentPlan = false;
    bool claimObserved = false;
};

struct EngineMusicWrite {
    VnVariableId variable{};
    VnEmitterHandle emitter{};
    std::uint64_t received = 0, due = 0;
    LogicCommitSequence sequence = 0;
    std::uint32_t ordinal = 0;
    std::uint64_t logicalReceived = music::forever, logicalDue = music::forever;
};

struct EngineMusicPrebuffer {
    music::Need need{};
    std::unique_ptr<music::MusicMediaReservation> reservation;
    music::MusicMediaProof proof{};
    // The decoder still belongs to an earlier attempt. Poll it to completion
    // but require a fresh window proof before installing the new attempt.
    bool preflight = false;
    // A replan may land in another Clip. The old plan must poll this
    // listener's new read without using it as proof for the old Clip.
    music::InstanceId pollingFor = 0;
    std::uint64_t readAt = 0, retryAt = 0;
};

struct EngineMusicRefusal {
    music::InstanceId owner = 0;
    std::vector<music::ChoiceInput> inputs;
};

struct EngineMusicProposal {
    music::TreePlan plan;
    std::vector<EngineMusicPrebuffer> media;
    std::uint64_t through = 0;
    bool deferred = false;
    std::optional<EngineMusicWrite> write;
    bool sourceAdvanced = false;
    bool hasPrefix = false;
    bool rejected = false;
    // Empty means the full write. A split keeps the private decoder
    // requests of the uncommitted listeners only.
    std::vector<music::InstanceId> listeners;
    // Some listeners moved on their own. The rows and clips which the write
    // also selects are still to come.
    bool split = false;
    music::InstanceId rejectedOwner = 0;
    // Rejected before Start. Keep their terminal journal entries distinct
    // from a user's reversal and never replay them when a sibling is ready.
    std::vector<music::Attempt> refused;
    // A clock-aligned sibling may need a new source offset. Its private
    // window survives service ticks without holding the other decoders.
    std::uint64_t retryAt = 0, independentAt = 0;
    std::vector<EngineMusicPrebuffer> independentMedia;
    // A decoder can finish on a later service tick. Keep the projected
    // seams with the write that owns them through proof and adoption.
    std::vector<music::PitchBoundary> pitchBoundaries;
};

struct EngineMusicSource {
    PackPartitionLease lease{};
    PackPlaybackView view{};
    music::ResolvedNode root{};
};

struct EngineMusicVersion {
    music::MusicRevisionLease pin;
    EngineMusicSource source;
};

// External locations carry no duration. Pin the resolved reader across
// planning retries and the transfer to a decoder for this exact closure.
struct EngineMusicLocation {
    std::uint64_t token = 0;
    VnObjectId sound{};
    std::shared_ptr<const PackMediaRange> locator;
    std::shared_ptr<const PackMediaRange> lease;
    std::shared_ptr<StreamManager::SourceOpen> pending;
    StreamManager::StreamFacts facts{};
    ~EngineMusicLocation() {
        if (pending) pending->cancelled.store(true, std::memory_order_release);
    }
};

struct EngineMusicLookup {
    music::OperationKey key{};
    VnObjectId sound{};
    std::uint64_t token = 0;
};

// The Action scheduler keeps its original deadlines and Stop ownership.
// Only music trees materialized later inherit this firing's transport.
struct DeferredMusicClock {
    std::uint64_t offset = 0, frozenAt = music::forever, controlAt = 0;
    std::uint64_t generation = 1;
    std::int64_t position = 0;
};

// Keep only identities across service calls. The proposal, source work and
// decoder reservations stay with their existing owners until receipt.
struct EngineMusicClaim {
    enum class Entry { Proposal, Prefix, Source, Independent, Withdrawal, Lookup };
    music::MusicPlaybackKey key{};
    music::Attempt attempt{};
    Entry entry = Entry::Proposal;
    music::Attempt withdrawing{};
    music::Withdrawal scope = music::Withdrawal::EntireChange;
    std::optional<EngineMusicWrite> write;
    std::vector<music::PitchBoundary> pitch;
};

struct EngineMusicTree : EngineMusicSource {
    EngineMusicTree() = default;
    explicit EngineMusicTree(const DeferredMusicClock& clock)
        : transport(clock.offset, clock.frozenAt), controlAt(clock.controlAt) {}
    // Keep the initial row's authority separate from later preview leases.
    EnginePlayableServiceReference service{};
    EngineMusicSource original;
    std::vector<std::shared_ptr<EngineMusicVersion>> versions;
    std::uint64_t observedGeneration = 0;
    std::shared_ptr<EngineMusicVersion> pendingRevision;
    music::TreePlan plan;
    std::unique_ptr<EngineMusicProposal> proposal;
    std::unique_ptr<EngineMusicProposal> sourceWork;
    music::MusicTransport transport;
    std::vector<std::unique_ptr<EngineMusicLocation>> locations;
    std::vector<std::unique_ptr<EngineMusicLeaf>> leaves;
    std::vector<std::shared_ptr<EngineMusicTree>> retiring;
    std::vector<std::unique_ptr<EngineMusicOperation>> operations;
    std::optional<EngineMusicClaim> claim;
    std::vector<EngineMusicTakeover> takeovers;
#if HARKEN_ENGINE_DEV && defined(HARKEN_TEST_CORE_INJECTION)
    void (*afterWithdrawalForTest)(EngineMusicTree&, EngineMusicOperation&) = nullptr;
    void (*afterReceiptForTest)(EngineMusicTree&, const EngineMusicOperation&, const music::MusicAudioReceipt&) = nullptr;
#endif
    std::uint64_t base = 0, through = 0, lastObserved = 0;
    // Public positions count from the original downbeat's pickup, even after a seek.
    std::int64_t contentStart = 0;
    std::int64_t contentEnd = INT64_MAX;
    std::uint64_t failureAt = music::forever;
    // A replacement is published before its effective frame. Earlier
    // starts still belong to this transport until their receipts arrive.
    std::uint64_t replacedAt = 0;
    std::uint64_t controlAt = 0, pauseAt = 0, pausedMixFrame = 0;
    VnResult controlResult = VN_OK;
    VnMusicActionState controlState = VN_MUSIC_ACTION_PLAYING;

    // The pause edge is the first logical frame covered by a queued
    // resume. Until one is scheduled, keep the pre-freeze projection.
    std::uint64_t ProjectedMixOffset() const noexcept {
        const auto edge = transport.ToMixFrame(pauseAt);
        return (edge == music::forever ? pausedMixFrame : edge) - pauseAt;
    }

    std::vector<EngineMusicWrite> writes;
    std::optional<EngineMusicWrite> retryWrite;
    // A scheduled handoff can be buffered well before its render window.
    // Only a matching attempt in this transport may consume its stream.
    std::vector<EngineMusicPrebuffer> buffered;
    std::vector<EngineMusicLookup> locating;
    std::vector<music::Change> waiting;
    std::vector<EngineMusicRefusal> refusals;
    std::vector<std::pair<VnVariableId, float>> retryValues;
    std::vector<VnVariableId> inputs;
    std::optional<EngineMusicWrite> refresh;
    std::uint64_t coalesced = 0;
    std::uint64_t nextService = 0;
    bool needsAudio = false;
    bool hasVoiceBindings = false;
    VnResult failureResult = VN_OK;
    std::uint64_t nextOperation = 1;
    std::uint32_t nextOrdinal = 0;
    bool selectionsReserved = false;
    bool activated = false;
    bool audioStopIssued = false;
    bool failed = false;
    bool cancelled = false;
    // Recomputed on each receipt pass. Even a stopped operation can still
    // own a real Start waiting for an earlier selection Reset.
    bool startDeferred = false;
#if HARKEN_ENGINE_DEV
    std::optional<music::Attempt> failedAttempt;
#endif

    void Fail(VnResult result) noexcept {
        if (failed) return;
        failureResult = result;
        failed = true;
    }
};

#if HARKEN_ENGINE_DEV
struct MusicJournal {
    std::vector<VnMusicTransitionV1> records;
    std::uint64_t last = 0;
};
#endif

struct MusicSeekRoot {
    std::weak_ptr<EngineMusicTree> old;
    std::shared_ptr<EngineMusicTree> fresh;
    EngineMusicProposal proposed;
    music::TreePlan progress;
    std::unique_ptr<EngineMusicScheduleBatch> batch;
};

struct MusicSeekAction {
    VnActionFiringHandle firing{};
    std::int64_t position = 0;
    std::vector<MusicSeekRoot> roots;
    VnResult admission = VN_OK;
};

struct EngineMusicSession {
    std::map<VnActionFiringHandle, DeferredMusicClock> deferredClocks;
    std::vector<std::unique_ptr<MusicSeekAction>> seeks;
#if HARKEN_ENGINE_DEV
    MusicJournal journal;
    std::vector<VnActionFiringHandle> auditions;
#endif
    std::vector<std::shared_ptr<EngineMusicVersion>> versions;
    music::SelectionHistory history;
    std::uint64_t nextTree = 1;
    std::vector<std::shared_ptr<EngineMusicTree>> trees;
    std::uint64_t historyWorld = 0;
    std::uint32_t historyLeaseRevision = 0;
    bool historyDirty = false;
    TransportEpoch publicationEpoch = kInvalidTransportEpoch;
    std::uint64_t pendingPublicationThrough = 0;
};

} // namespace harken
