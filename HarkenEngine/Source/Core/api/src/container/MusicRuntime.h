#pragma once

#include "../Engine.h"
#include "harken/core/MusicPlan.h"
#include "harken/media/MusicMedia.h"

#include <deque>
#include <memory>
#include <vector>

namespace harken {

// All of these objects are control-owned. Only the fully initialized audio
// descriptor (including its backing arrays and transport) crosses to the mixer.
struct EngineMusicLeaf {
    music::PlannedLeaf planned;
    ResolvedPlayablePropertyCutStorageV1 cut;
    music::MusicAudioBinding binding;
    music::MusicLeafReceipt receipt;
    std::unique_ptr<music::MusicMediaReservation> media;
    music::MusicMediaProof proof;
    EngineScheduleAggregateChild* child = nullptr;
    bool installed = false;
    bool withdrawn = false;
    bool scheduledExit = false;
};

enum class EngineMusicPurpose { Entry, Transition, Region, Clock };
struct EngineMusicOperation {
    EngineMusicPurpose purpose = EngineMusicPurpose::Clock;
    std::vector<EngineMusicLeaf*> members;
    std::vector<music::OperationKey> gainOwners;
    std::vector<bool> acknowledged;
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
};

struct EngineMusicWrite {
    VnVariableId variable{};
    VnEmitterHandle emitter{};
    std::uint64_t received = 0, due = 0;
    LogicCommitSequence sequence = 0;
    std::uint32_t ordinal = 0;
};

struct EngineMusicPrebuffer {
    music::Need need{};
    std::unique_ptr<music::MusicMediaReservation> reservation;
    music::MusicMediaProof proof{};
};

struct EngineMusicProposal {
    music::TreePlan plan;
    std::vector<EngineMusicPrebuffer> media;
    std::uint64_t through = 0;
    bool deferred = false;
};

struct EngineMusicTree {
    // A public service row pins the exact playable closure. References held
    // past retirement by the mixer contain self-contained audio data only.
    PackPartitionLease lease{};
    PackPlaybackView view{};
    music::ResolvedNode root{};
    music::TreePlan plan;
    std::unique_ptr<EngineMusicProposal> proposal;
    music::MusicTransport transport;
    std::vector<std::unique_ptr<EngineMusicLeaf>> leaves;
    std::vector<std::unique_ptr<EngineMusicOperation>> operations;
    std::uint64_t base = 0, through = 0, lastObserved = 0;
    std::vector<EngineMusicWrite> writes;
    std::vector<VnVariableId> inputs;
    std::optional<EngineMusicWrite> refresh;
    std::uint64_t coalesced = 0;
    std::uint64_t nextService = 0;
    bool needsAudio = false;
    std::uint64_t nextOperation = 1;
    std::uint32_t nextOrdinal = 0;
    bool selectionsReserved = false;
    bool activated = false;
    bool failed = false;
    bool cancelled = false;
};

struct EngineMusicSession {
    music::SelectionHistory history;
    std::uint64_t nextTree = 1;
    std::vector<std::shared_ptr<EngineMusicTree>> trees;
};

} // namespace harken
