#ifndef HARKEN_MEDIA_MUSIC_MEDIA_H
#define HARKEN_MEDIA_MUSIC_MEDIA_H

#include "harken/core/MusicAudio.h"
#include "harken/core/SourcePhase.h"
#include "harken/media/StreamManager.h"

namespace harken::music {

struct MusicMediaRequest {
    MusicPlaybackKey key{};
    std::uint64_t leaf{}, resourceClosureToken{}, contentRevision{};
    std::uint64_t sourceGeneration{}, decodeEpoch{};
    std::uint64_t sourceStartFrame{}, loopStartFrame{}, loopEndFrame{};
    std::uint32_t loopCount{1};
    ExactSourcePhase sourcePhase{};
    double sourcePerOutput{1.0};
    // The half-open output window is mandatory. The preferred source frame
    // count can be limited further by whole packet boundaries in the ring.
    std::uint64_t firstFrame{}, requiredThroughExclusive{};
    std::uint32_t lookaheadFrames{}, pendingSlotReservations{};
    VnObjectId sound{};
    std::uint32_t preferredPrebufferFrames{};
};

enum class MusicMediaState : std::uint8_t {
    Empty, Opening, Capacity, Buffering, Covered, Taken, Cancelled, Fault
};

struct MusicMediaProof {
    MusicPlaybackKey key{};
    std::uint64_t leaf{}, resourceClosureToken{}, contentRevision{};
    std::uint64_t sourceGeneration{}, decodeEpoch{};
    std::uint64_t firstSource{}, contiguousSourceFrames{}, firstFrame{}, coveredThroughExclusive{};
    std::uint64_t ringToken{}, preparationGeneration{}, decodedSourceFrames{};
    ExactSourcePhase sourcePhase{};
    std::uint32_t fileIndex{UINT32_MAX};
    bool crossesLoop{}, decoded{};
    StreamTerminalReason terminal{StreamTerminalReason::None};
    MusicMediaState state{MusicMediaState::Empty};
    VnResult result{VN_OK};
};

// One owner per selected leaf. A pending return always carries the current
// state in the proof. Cancel only retires storage still owned by this object.
class MusicMediaReservation {
public:
    MusicMediaReservation() noexcept;
    ~MusicMediaReservation();
    MusicMediaReservation(const MusicMediaReservation&) = delete;
    MusicMediaReservation& operator=(const MusicMediaReservation&) = delete;

    VnResult Prepare(StreamManager& streams, const MusicMediaRequest& request,
                     const std::shared_ptr<const PackMediaRange>& range, MusicMediaProof& proof) noexcept;
    VnResult Poll(const MusicPlaybackKey& key, MusicMediaProof& proof) noexcept;
    VnResult Poll(const MusicPlaybackKey& key, MusicMediaProof& proof, std::uint32_t pendingSlots) noexcept;
    bool HasSavedPrefix() const noexcept { return prefix_ != nullptr; }
    // A postponed handoff may keep its private stream, never another target's.
    VnResult Rebase(const MusicMediaRequest& next, MusicMediaProof& proof) noexcept;
    // Keep a private read at the same source cursor. Poll must prove the
    // new output window before Take can transfer it to a voice.
    bool Retime(const MusicMediaRequest& next, MusicMediaProof& proof) noexcept;
    std::unique_ptr<MusicMediaReservation> SaveUnheard(const MusicMediaRequest& next, MusicMediaProof& proof) const;
    // A still-private target can follow its original write when an active
    // queue advances first. The planner establishes the write identity.
    VnResult Retarget(const MusicMediaRequest& next, MusicMediaProof& proof) noexcept;
    VnResult Take(const MusicMediaProof& proof, StreamManager::PreparedStream& out) noexcept;
    void Cancel() noexcept;
    void Retire() noexcept;
    const StreamManager::StreamFacts& Facts() const noexcept { return facts_; }
    const MusicMediaRequest& Request() const noexcept { return request_; }
    const std::shared_ptr<const PackMediaRange>& Lease() const noexcept { return lease_; }
    bool MatchesRange(const std::shared_ptr<const PackMediaRange>& range) const noexcept;
private:
    friend class MusicInstallScope;
    VnResult MoveCoverage(const MusicMediaRequest& next, MusicMediaProof& proof) noexcept;
    void Drop() noexcept;
    StreamManager* streams_{};
    MusicMediaRequest request_{};
    MusicMediaProof proof_{};
    StreamManager::StreamFacts facts_{};
    StreamManager::PreparedToken token_{};
    std::shared_ptr<const PackMediaRange> range_, lease_;
    std::shared_ptr<const StreamManager::BufferedPrefix> prefix_;
    std::shared_ptr<StreamManager::SourceOpen> open_;
};

VnResult CheckResidentMusicWindow(const MusicMediaRequest& request, std::uint64_t sourceFrames,
                                  MusicMediaProof& proof) noexcept;

// Split the requested output window into the mandatory playback quantum
// (or shorter remaining clip) and the largest preferred source buffer.
VnResult BoundMusicMediaWindow(MusicMediaRequest& request, std::uint64_t sourceFrames,
                               std::uint32_t sourceCapacity, std::uint32_t minimumOutputFrames) noexcept;

// Control side only, before a prepared packet ring is transferred to audio.
VnResult PrimeMusicStreamPacket(StreamRing& ring, std::uint32_t& decodedFrames) noexcept;

// One synchronous, private Voice installation only. For resident media pass
// null reservation and proof. A successful installation writes binding.render.
class MusicInstallScope {
public:
    MusicInstallScope(MusicMediaReservation* reservation, const MusicMediaProof* proof,
                      MusicAudioBinding* binding, double sourcePerOutput = 1.0,
                      std::uint64_t mixEnd = kNoMusicFrame) noexcept;
    MusicInstallScope(const MusicInstallScope&) = delete;
    MusicInstallScope& operator=(const MusicInstallScope&) = delete;
    ~MusicInstallScope();
    static MusicInstallScope* Current() noexcept;
    const MusicMediaReservation* Reservation() const noexcept { return reservation_; }
    double SourcePerOutput() const noexcept { return sourcePerOutput_; }
    std::uint64_t MixEnd() const noexcept { return mixEnd_; }
    bool Binds(const MusicAudioBinding& binding) const noexcept { return binding_ == &binding; }
    VnResult InitialBuffer(StreamManager::ReplacementRequest& request, ExactSourcePhase phase,
                           std::uint64_t sourceFrames, const EngineConfig& config,
                           const StreamManager& streams, std::uint32_t& firstBlockFrames) const noexcept;
    // A refused private voice leaves the exact decoded prefix with the leaf.
    VnResult Borrow(StreamManager& streams, const StreamManager::ReplacementRequest& request,
                    ExactSourcePhase phase, StreamManager::PreparedStream& out) noexcept;
    static bool Borrowed(const StreamRing* ring) noexcept;
    VnResult Commit(VnVoiceHandle render) noexcept;
private:
    MusicInstallScope* previous_{};
    MusicMediaReservation* reservation_{};
    const MusicMediaProof* proof_{};
    MusicAudioBinding* binding_{};
    double sourcePerOutput_{};
    std::uint64_t mixEnd_{};
    StreamManager::PreparedStream borrowed_{};
    bool bound_{};
};

} // namespace harken::music
#endif
