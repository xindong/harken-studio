#ifndef HARKEN_CORE_MUSIC_AUDIO_H
#define HARKEN_CORE_MUSIC_AUDIO_H

#include <harken/Harken.h>
#include <atomic>
#include <cstdint>
#include <memory>
#include <span>

namespace harken::music {

inline constexpr std::uint64_t kNoMusicFrame = UINT64_MAX;

// Use value identities across control/decoder/audio boundaries. An attempt is
// unique within a handoff, including when both endpoints name the same object.
struct MusicPlaybackKey {
    std::uint64_t session{}, world{}, treeGeneration{}, cancellationEpoch{};
    VnActionFiringHandle firing{};
    std::uint32_t ownerSlot{};
    std::uint64_t ownerGeneration{}, sequence{}, transportEpoch{}, attempt{};
    std::uint64_t contentRevision{}, ruleRevision{};
    bool operator==(const MusicPlaybackKey&) const = default;
};

// Frames on a new transport initially coincide with absolute mixer frames.
// Only one freeze/resume request may be outstanding. A tree seek uses a new
// transport. The control owner keeps it alive until all operations retire.
class MusicTransport {
public:
    MusicTransport() = default;
    // A later member may be published after the shared pause edge has
    // already passed. Start with that mapping before the first quantum.
    MusicTransport(std::uint64_t offset, std::uint64_t frozenAt) noexcept
        : changed_(frozenAt), frozenAt_(frozenAt), offset_(offset) {}

    // A private transport can be primed before publication. Once running,
    // schedule all roots of a firing through MusicAudioQueue as one batch.
    VnResult FreezeAt(std::uint64_t mixFrame) noexcept;
    VnResult ResumeAt(std::uint64_t mixFrame) noexcept;
    bool Frozen() const noexcept;
    std::uint64_t LastChangeFrame() const noexcept;
    std::uint64_t ToMixFrame(std::uint64_t logicalFrame) const noexcept;
    std::uint64_t ToLogicalFrame(std::uint64_t mixFrame) const noexcept;
private:
    friend class MusicAudioQueue;
    struct Clock { std::uint64_t frozenAt, offset, changed, resumeAt; };
    Clock ReadClock() const noexcept;
    void Advance(std::uint64_t first, std::uint32_t frames, std::uint64_t batch) noexcept;
    std::atomic<std::uint64_t> clockVersion_{0}, changed_{kNoMusicFrame};
    std::atomic<std::uint64_t> queuedAt_{kNoMusicFrame}, queuedBatch_{0};
    std::atomic<std::uint64_t> request_{kNoMusicFrame}, frozenAt_{kNoMusicFrame}, offset_{0};
    std::uint64_t block_{kNoMusicFrame}, blockOffset_{}, activeBegin_{}, activeEnd_{};
};

// Normalized time, actual linear gain. Adjacent points are connected by a
// cubic using the outgoing handle of a and the incoming handle of b.
struct MusicGainPoint {
    double x{}, gain{}, inX{}, inGain{}, outX{}, outGain{};
};

struct MusicGainSegment {
    std::uint64_t beginFrame{}, endFrame{};
    float from{1.0f}, to{1.0f};
    double phaseBegin{}, phaseEnd{1.0};
    std::span<const MusicGainPoint> points{};
    bool reversible{};
    // Segments of a curve are sorted by time. Different curves multiply.
    std::uint32_t curveId{};
    // Preserve frame precision when reversing an already running fade.
    std::uint64_t elapsedBefore{};
};

enum class MusicVoiceRole : std::uint8_t { Source, Target, Gain };

struct MusicPitchCursor {
    std::uint64_t after{}, consumed{}, phaseHigh{}, phaseLow{};
    double ratio{}, target{}, step{};
    std::uint32_t ramp{};
};

struct MusicLeafReceipt {
    // One quantum writer. A racing control read retries on the next service tick.
    bool followPitch{};
    void PublishPitch(const MusicPitchCursor&) noexcept;
    bool ReadPitch(MusicPitchCursor&) const noexcept;
    std::atomic<std::uint64_t> revision{}, after{}, consumed{}, phaseHigh{}, phaseLow{};
    std::atomic<double> ratio{}, target{}, step{};
    std::atomic<std::uint32_t> ramp{};
    std::atomic<std::uint64_t> firstRendered{kNoMusicFrame};
    std::atomic<std::uint64_t> firstNonzero{kNoMusicFrame};
    std::atomic<std::uint64_t> faultFrame{kNoMusicFrame};
};

// A live source can acquire additional contributions by publishing a new
// operation with its exact render handle. Gains on one leaf multiply.
struct MusicAudioBinding {
    VnVoiceHandle render{};
    MusicVoiceRole role{MusicVoiceRole::Target};
    std::uint64_t beginFrame{}, endFrame{kNoMusicFrame};
    std::span<const MusicGainSegment> gains{};
    MusicLeafReceipt* receipt{};
};

struct MusicAudioDesc {
    MusicPlaybackKey key{};
    std::uint64_t sourceFrame{kNoMusicFrame}, targetFrame{kNoMusicFrame};
    std::uint64_t syncFrame{kNoMusicFrame}, hardEndFrame{kNoMusicFrame};
    std::span<const MusicAudioBinding> bindings{};
    MusicTransport* transport{};
};

enum class MusicAudioFault : std::uint8_t { None, Deadline, Unavailable };

struct MusicAudioReceipt {
    MusicPlaybackKey key{};
    std::uint64_t sourceApplied{kNoMusicFrame}, targetStarted{kNoMusicFrame};
    std::uint64_t synced{kNoMusicFrame}, stopped{kNoMusicFrame};
    std::uint64_t invalidated{kNoMusicFrame}, faultFrame{kNoMusicFrame};
    bool locked{};
    MusicAudioFault fault{};

    VnResult Result() const noexcept {
        if (fault == MusicAudioFault::None) return VN_OK;
        return fault == MusicAudioFault::Deadline ? VN_BACKPRESSURE : VN_DEVICE_ERROR;
    }
};

class MusicAudioOperation {
public:
    // Descriptor spans and this object remain stable until Reusable().
    VnResult Prepare(const MusicAudioDesc& desc) noexcept;
    // Release an unheard target while retaining the source's scheduled
    // fade. A subsequent cancellation chooses replacement or recovery.
    VnResult DisarmTarget(const MusicPlaybackKey& key) noexcept;
    // Keep an unheard render alive while replacing its published handoff.
    // A failed control transaction must release the hold before retrying.
    VnResult HoldTarget(const MusicPlaybackKey& key) noexcept;
    void ReleaseTargetHold() noexcept;
    // Cancel uses the transport clock. Stop always uses absolute mixer time.
    VnResult Cancel(const MusicPlaybackKey& key, std::uint64_t frame) noexcept;
    VnResult CancelAndReplace(const MusicPlaybackKey& key, std::uint64_t frame) noexcept;
    VnResult Stop(const MusicPlaybackKey& key, std::uint64_t frame) noexcept;
    MusicAudioReceipt Receipt() const noexcept;
    // Once the source's reversed fade is inaudible its operation may retire,
    // even if that source is an infinite loop and the voice itself stays live.
    bool RecoveryComplete() const noexcept { return recovered_.load(); }
    bool Reusable() const noexcept;
    bool TargetHeld() const noexcept;
private:
    friend class MusicAudioQueue;
    friend struct MusicVoiceView;
    VnResult RequestCancel(const MusicPlaybackKey& key, std::uint64_t frame, bool replace) noexcept;
    MusicAudioDesc desc_{};
    std::atomic<std::uint64_t> gate_{kNoMusicFrame}, stop_{kNoMusicFrame};
    std::atomic<std::uint64_t> source_{kNoMusicFrame}, target_{kNoMusicFrame}, sync_{kNoMusicFrame};
    std::atomic<std::uint64_t> stopped_{kNoMusicFrame}, cancelled_{kNoMusicFrame}, fault_{kNoMusicFrame};
    std::uint64_t cancelledLogical_{kNoMusicFrame};
    std::atomic<std::uint64_t> replaceAt_{kNoMusicFrame};
    std::uint32_t pins_{};
    std::atomic<bool> recovered_{false};
    bool prepared_{}, published_{};
    MusicAudioFault faultType_{};
};

struct MusicVoicePart;
struct MusicVoiceView {
    const MusicVoicePart* parts{};
    std::uint32_t count{};
    bool Valid() const noexcept { return count != 0; }
    // Half-open physical interval in this quantum. A frozen interval is
    // silent without consuming source samples or advancing effect state.
    void Window(std::uint64_t& begin, std::uint64_t& end, bool& terminal,
                bool* natural = nullptr) const noexcept;
    float Gain(std::uint64_t mixFrame) const noexcept;
    void ObservePitch(MusicPitchCursor cursor) const noexcept;
    void Observe(std::uint64_t firstFrame, std::uint64_t firstNonzero, bool failed) const noexcept;
};

struct MusicAudioStop {
    MusicAudioOperation* op{};
    MusicPlaybackKey key{};
    std::uint64_t mixFrame{};
};

// A logical cutoff belongs to the same snapshot as its incoming binding.
struct MusicAudioTakeover {
    MusicAudioOperation* previous{};
    MusicPlaybackKey previousKey{};
    MusicAudioOperation* incoming{};
    MusicPlaybackKey incomingKey{};
    std::uint64_t frame{};
};

class MusicAudioQueue;
class MusicAudioPublication {
public:
    MusicAudioPublication() noexcept = default;
    ~MusicAudioPublication();
    MusicAudioPublication(const MusicAudioPublication&) = delete;
    MusicAudioPublication& operator=(const MusicAudioPublication&) = delete;
private:
    friend class MusicAudioQueue;
    MusicAudioQueue* owner_{};
};

class MusicAudioQueue {
public:
    MusicAudioQueue() noexcept;
    ~MusicAudioQueue();
    MusicAudioQueue(const MusicAudioQueue&) = delete;
    MusicAudioQueue& operator=(const MusicAudioQueue&) = delete;
    // Serialized control side. A publication swaps a whole immutable view.
    VnResult Publish(MusicAudioOperation& operation) noexcept;
    VnResult Publish(std::span<MusicAudioOperation* const> operations) noexcept;
    // One exclusive control reservation. Stops and removals share the same
    // audio linearization point as the incoming bindings.
    VnResult PreparePublish(std::span<MusicAudioOperation* const> operations,
                            MusicAudioPublication& ticket,
                            std::span<const MusicAudioStop> stops = {},
                            std::span<MusicAudioOperation* const> remove = {},
                            std::span<const MusicAudioTakeover> takeovers = {}) noexcept;
    bool IsCurrent(const MusicAudioPublication& ticket) const noexcept;
    void Commit(MusicAudioPublication&& ticket) noexcept;
    void Cancel(MusicAudioPublication& ticket) noexcept;
    VnResult Retire(MusicAudioOperation& operation) noexcept;
    void Collect() noexcept;
    // Exclusive mix-frame limit shared by all receipts in one control pass.
    std::uint64_t CompletedThrough() const noexcept {
        return completedThrough_.load(std::memory_order_acquire);
    }
    // After disarming future entries, a claimed target owns a voice fade
    // even if its first quantum has not yet published a receipt.
    bool TargetClaimed(VnVoiceHandle render) const noexcept;
    // Each live transport must keep at least one operation published. A
    // rejected batch leaves all current clocks and earlier requests intact.
    VnResult ScheduleTransport(std::span<MusicTransport* const> transports,
                               bool pause, std::uint64_t mixFrame) noexcept;

    // Single mixer owner. Deferred worker batches retain this exact snapshot.
    using CheckStart = MusicAudioFault (*)(void*, VnVoiceHandle, std::uint64_t frame) noexcept;
    void BeginQuantum(std::uint64_t first, std::uint32_t frames,
                      CheckStart check = nullptr, void* context = nullptr) noexcept;
    MusicVoiceView View(VnVoiceHandle render) const noexcept;
    void EndQuantum() noexcept;

private:
    struct Snapshot;
    std::unique_ptr<Snapshot> owned_, retired_, pending_;
    MusicAudioPublication* ticket_{};
    std::atomic<Snapshot*> published_{nullptr};
    // Exclusive physical end of the last claimed quantum. The sentinel also
    // protects the short publication pointer acquisition against reclamation.
    std::atomic<std::uint64_t> claimedThrough_{0};
    std::atomic<std::uint64_t> completedThrough_{0};
    Snapshot* current_{};
};

} // namespace harken::music
#endif
