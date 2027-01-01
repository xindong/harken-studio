// StreamManager owns Pack media sources, slot cursors and ring publication.
// I/O lanes read immutable sources into private staging; retired slots remain
// pinned until physical completion. Audio touches StreamRing only.
#ifndef HARKEN_MEDIA_STREAM_MANAGER_H
#define HARKEN_MEDIA_STREAM_MANAGER_H

#include <harken/ObjectId.h>
#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "harken/core/EngineConfig.h"
#include "harken/core/StreamRing.h"
#include "harken/media/PackMediaRange.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/media/PackFormatV2.h"
#include "harken/media/StreamByteSource.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <vector>
#include "harken/core/GrowingRowStorage.h"

namespace harken {

namespace detail { struct StreamManagerTestAccess; struct HostPacingTestAccess; }
class VorbisCodec;

#if defined(HARKEN_TEST_CORE_INJECTION)
// Deterministic streaming-thread failures for internal boundary tests.
// Enqueue fails the request handoff itself; WorkerStartup makes the streaming
// thread die before it can serve anything; WorkerLoop makes it die after it has
// begun serving, with requests already in flight.
// WorkerStall holds the streaming thread inside its dispatch region, where it has
// released the request mutex. That is the one window in which a request can be
// observed sitting in the queue while the thread is not consuming it, which is
// what a shutdown racing a queued request needs in order to be tested at all
// rather than raced for.
enum class StreamRequestFault : std::uint32_t {
    None = 0,
    Enqueue = 1,
    WorkerStartup = 2,
    WorkerLoop = 3,
    WorkerStall = 4
};

void SetStreamRequestFaultForTests(StreamRequestFault fault) noexcept;
StreamRequestFault StreamRequestFaultForTests() noexcept;

// Releases a streaming thread held by WorkerStall. Set false before arming.
void SetStreamWorkerStallReleaseForTests(bool release) noexcept;
// Counts how many times the streaming thread has entered the stall, so a test
// can wait for the window to actually open instead of sleeping and hoping.
std::uint32_t StreamWorkerStallEntriesForTests() noexcept;
#endif

// Streaming-thread lifecycle, published by that thread and read by the logic
// thread. The audio thread never reads it: its only contact with streaming is
// the per-slot ring, and a dead streaming thread reaches it as end-of-data on
// the rings it was feeding, not as a state to interpret.
//
// Ready is published before the service loop begins accepting work, so a caller
// that observes it knows the thread got far enough to serve. Failed is terminal
// and one-way: the thread has stopped and will never serve again, so requests
// are refused instead of queued behind it. Stopping and Stopped mark ordinary
// teardown.
enum class StreamWorkerState : std::uint32_t {
    Starting = 0,
    Ready = 1,
    Failed = 2,
    Stopping = 3,
    Stopped = 4
};

class VorbisStreamMedia;
class StreamManager {
public:
    explicit StreamManager(const EngineConfig& config, VorbisCodec* codec = nullptr);
    ~StreamManager();

    StreamManager(const StreamManager&) = delete;
    StreamManager& operator=(const StreamManager&) = delete;

    struct StreamFacts {
        std::uint32_t dynamicFrameLimit = 0;
        std::uint32_t fileIndex = 0;
        std::uint32_t sampleRate = 0;
        std::uint32_t channelCount = 0;
        std::uint64_t frameCount = 0;
        std::uint64_t contentRevision = 0;
        std::uint64_t sourceGeneration = 0;
        std::uint32_t flags = 0;
        std::uint64_t loopStartFrame = 0;
        std::uint64_t loopEndFrame = 0;
    };

    // The control owner retains each request until adoption or cancellation.
    // The I/O lane publishes result and opened with a release store to complete.
    struct SourceOpen {
        std::shared_ptr<ExternalMediaLocator::Observer> observation;
        std::shared_ptr<const PackMediaRange> input;
        std::shared_ptr<const PackMediaRange> opened;
        std::shared_ptr<const VorbisStreamMedia> vorbis;
        bool compactCodebooks = false;
        std::atomic<bool> cancelled{false};
        std::atomic<bool> complete{false};
        VnResult result = VN_BACKPRESSURE;
    };
    // The manager outlives both the I/O producers and the timeline consumer.
    // Subscribe before checking readiness so a racing completion cannot be lost.
    StreamServiceWake& TimelineWake() noexcept { return m_timelineWake; }
    void WatchPreparation() noexcept { m_watchPreparation.exchange(true, std::memory_order_acq_rel); }
    bool PreparationAdvanced() const noexcept { return !m_watchPreparation.load(std::memory_order_acquire); }

    // A hot source stays pinned between the admission decision and preparation.
    bool NeedsAsyncOpen(const std::shared_ptr<const PackMediaRange>& range,
                        std::shared_ptr<const PackMediaRange>& hotLease) const noexcept;
    VnResult ResolvePackSource(const std::shared_ptr<const PackMediaRange>& range,
                               StreamFacts* out, std::shared_ptr<const PackMediaRange>* preparationLease = nullptr,
                               std::shared_ptr<SourceOpen>* pending = nullptr);
    // Only an outstanding read or a busy resolver is a media wait. Pool and
    // file admission failures retain their normal scheduling dependencies.
    VnResult ResolvePackSource(const std::shared_ptr<const PackMediaRange>& range,
                               StreamFacts* out, std::shared_ptr<const PackMediaRange>* preparationLease,
                               std::shared_ptr<SourceOpen>* pending, bool* waitingForOpen);

    // Facts by file index rather than id — the generation-pinned lookup a
    // deferred stream start uses so it begins on the file it was admitted
    // against, even if the id was replaced while it waited. Works for
    // retiring files. False when the index holds no open file. Logic thread
    // only.
    bool FactsForFileIndex(std::uint32_t fileIndex, StreamFacts* out) const;

    // A resolved external range must remain pinned across retries until
    // a pending start or a stream slot owns this exact source generation.
    bool NeedsPreparationLease(std::uint32_t fileIndex, std::uint64_t sourceGeneration) const noexcept;
    // A logical timeline keeps the file generation alive without promising a ring.
    bool PinFile(std::uint32_t fileIndex);
    void UnpinFile(std::uint32_t fileIndex);
    bool AcquirePendingRef(std::uint32_t fileIndex);
    void ReleasePendingRef(std::uint32_t fileIndex);
    // A detached elapsed source keeps exactly its own slot and file. Unlike
    // pending starts this needs no second descriptor, even at capacity one.
    bool ReserveReturn(std::uint32_t fileIndex, std::uint64_t ringToken);
    void ReleaseReturn(std::uint64_t reservation);
    std::uint32_t ReservedReturnCount() const noexcept;

    // Side-effect-free capacity peek: the index of a Free slot, or false
    // when every slot is taken. The API is externally synchronized and
    // only the logic thread claims, so a peeked slot stays Free until
    // ActivateSlot. Logic thread only.
    bool PeekFreeSlot(std::uint32_t* outSlot) const;

    // Prepare actual channel planes before an unaccepted start publishes a slot.
    bool PrepareSlotWorkingSet(std::uint32_t slot, std::uint32_t channels) noexcept;
    // A pending reference already holds the backing. Reap private rollback
    // rings if necessary, without growing storage after acceptance.
    bool PeekPreparedFreeSlot(std::uint32_t channels, std::uint32_t* outSlot);

    // Number of currently Free stream slots. The admission paths compare this
    // against the outstanding pending-start reservations so promised capacity
    // is never handed to a second claimant. Logic thread only.
    std::uint32_t FreeSlotCount() const;
    // Diagnostic bound only. Retiring rings must still be detached by
    // the worker before an actual claim can succeed.
    std::uint32_t FreeOrRetiringSlotCount() const noexcept;
    std::uint32_t RingFrames() const noexcept { return m_ringFrames; }

    // The slot's ring, for wiring into the voice render context.
    StreamRing* RingOf(std::uint32_t slot);

    // Usable frames in this installed dynamic window, or zero for a stale
    // token, a detached source or a ring with the legacy sizing policy.
    std::uint32_t InstalledWindowFrames(std::uint64_t ringToken) const noexcept;

    // Publishes a peeked slot as Active: resets the ring for the file's
    // channel count, binds the file, seeds the read cursor to startFrame (0 =
    // the file start, the original behavior; a nonzero value seeks there via the
    // serve loop's chunk-aligned read, honored by the first prebuffer fill), then
    // stores Active (release) so the streaming thread starts feeding it. Logic
    // thread only, after the voice context is fully wired.
    VnResult ActivateSlot(std::uint32_t slot, std::uint32_t fileIndex,
                          std::uint64_t startFrame,
                          std::uint64_t loopStartFrame,
                          std::uint64_t loopEndFrame,
                          std::uint32_t loopCount,
                          std::uint64_t* outRingToken = nullptr, std::uint32_t windowFrames = 0);

    // Prepares one replacement ring for an absolute, single-pass seek. The
    // returned token is slot-and-generation exact; the caller owns the Active
    // ring until it is transferred to a voice or retired.
    VnResult PrepareSeekSlot(std::uint32_t fileIndex,
                             std::uint64_t contentRevision,
                             std::uint64_t targetFrame,
                             std::uint32_t prebufferTargetFrames,
                             std::uint32_t* outSlot,
                             StreamRing** outRing,
                             std::uint64_t* outRingToken, std::uint32_t windowFrames = 0);
    bool RetirePreparedSlot(StreamRing* ring,
                            std::uint64_t ringToken) noexcept;

    struct ReplacementRequest {
        std::uint32_t fileIndex = 0;
        std::uint64_t sourceGeneration = 0;
        std::uint64_t contentRevision = 0;
        std::uint64_t targetFrame = 0;
        std::uint64_t loopStartFrame = 0;
        std::uint64_t loopEndFrame = 0;
        std::uint32_t loopCount = 1;
        std::uint32_t prebufferTargetFrames = 0;
        std::uint32_t pendingSlotReservations = 0;
        std::uint64_t returnReservation = 0;
        std::uint32_t dynamicWindowFrames = 0;
    };

    // Preparation ownership is independent of the ring generation: taking a
    // ring invalidates this handle even while that same ring remains Active.
    struct PreparedToken {
        std::uint32_t slot = UINT32_MAX;
        std::uint64_t generation = 0;
    };

    enum class PreparationState { Invalid, Preparing, Ready, Cancelled, Failed };

    struct PreparedStream {
        std::uint32_t slot = UINT32_MAX;
        StreamRing* ring = nullptr;
        std::uint64_t ringToken = 0;
    };

    // Internal, serialized logic-thread operations. Begin may prepare private
    // storage and take the manager lock, but never waits for I/O or readiness.
    // A live token pins the exact source until cancellation/retirement or Take.
    // Take transfers the Active ring exactly once; its recipient then owns the
    // existing RetirePreparedSlot/render retirement obligation.
    struct BufferedPrefix;
    std::shared_ptr<const BufferedPrefix> SaveUnheardPrefix(std::uint64_t ringToken,
        const ReplacementRequest& request) const;
    VnResult BeginReplacement(const ReplacementRequest& request, PreparedToken* out,
        const BufferedPrefix* prefix = nullptr);
    PreparationState QueryReplacement(PreparedToken token) const noexcept;

    // A coherent manager-owned identity/readiness projection. Logic thread only;
    // takes the existing manager lock and never promotes or prepares a stream.
    struct PlaybackObservation {
        std::uint64_t ringToken = 0;
        std::uint64_t preparationGeneration = 0;
        std::uint64_t sourceGeneration = 0;
        std::uint64_t contentRevision = 0;
        VnSoundId soundId{};
        std::uint64_t sourceFrame = 0;
        std::uint64_t appliedFrame = UINT64_MAX;
        std::uint64_t appliedAudioBlock = 0;
        std::uint64_t replacementSerial = 0;
        std::uint32_t bufferedFrames = 0;
        std::uint32_t prebufferTargetFrames = 0;
        PreparationState state = PreparationState::Invalid;
        StreamTerminalReason terminal = StreamTerminalReason::None;
        VnResult result = VN_OK;
    };
    bool CapturePlayback(std::uint64_t ringToken, PlaybackObservation* out) const;
    // Logic thread: emits current supply snapshots; readSequence identifies the completed job.
#if HARKEN_ENGINE_DEV
    void PublishPlaybackObservations();
#endif
    bool CancelReplacement(PreparedToken token) noexcept;
    // The caller may inspect the ready ring while the token still owns it.
    // No consumption or publication is allowed before TakeReplacement.
    VnResult BorrowReadyReplacement(PreparedToken token, PreparedStream* out) noexcept;
    VnResult TakeReplacement(PreparedToken token, PreparedStream* out) noexcept;

    // Transfers preparation ownership without making the stream ready to start.
    // The recipient must retire the exact ring; the token cannot cancel it again.
    // I/O stays on the preparation lane until an exact ready promotion succeeds.
    VnResult TransferReplacement(PreparedToken token, PreparedStream* out) noexcept;
    PreparationState PromoteTransferredStream(const PreparedStream& stream) noexcept;
    void ServiceTransferredPreparations() noexcept;

    // Logic thread. Keeps an engine-owned host byte source until the manager
    // holds the only reference, then destroys it on the source I/O lane, so the
    // host's Release never runs on a control or render stack. Sources still
    // held at shutdown are destroyed with the other cleanup after the lanes
    // join. False only when the list cannot grow.
    bool AdoptByteSource(std::shared_ptr<const StreamByteSource> source) noexcept;
    // A transaction supplies unique, newly created wrappers. All or none enter the list.
    bool AdoptNewByteSources(std::span<const std::shared_ptr<const StreamByteSource>> sources) noexcept;

    // Actual private storage for prefetch and the selected verified chunk.
    std::uint64_t ReadWindowBytes() const noexcept;

    static std::uint64_t RingToken(std::uint32_t slot,
                                   std::uint32_t generation) noexcept {
        return (static_cast<std::uint64_t>(generation) << 32u) | slot;
    }

    // Observability facts merged into snapshots at capture time (logic
    // thread): most slots ever Active at once, and the fullest any ring
    // has ever been (frames), measured by the producer after each write.
    std::uint64_t StreamHighWater() const { return m_streamHighWater; }
    std::uint64_t RingHighWaterFrames() const {
        return m_ringHighWaterFrames.load(std::memory_order_relaxed);
    }

    // --- deterministic test hooks ---
    // Throttled, the streaming thread still serves requests and detaches
    // retired slots but pushes no frames — rings drain and stay dry, so a
    // starvation drill is exact, not timing-luck. SyncServe posts a
    // request and blocks until one full service pass has run on the
    // streaming thread, so tests order "ring now filled" / "ring still
    // dry" against block pumping without sleeps.
    void SetThrottled(bool throttled) {
        m_throttled.store(throttled, std::memory_order_relaxed);
    }
    void SetMaxServeFramesForTest(std::uint32_t frames) {
        m_maxServeFramesForTest.store(frames, std::memory_order_relaxed);
    }
    // The next ActivateSlot seeds its read cursor to this frame instead of the
    // startFrame it is passed, then clears the override. This drives exact seek
    // independently of the stream-park acknowledgement path, the same way the
    // throttle and serve-budget hooks drive other stream facts.
    void SetActivationStartFrameForTest(std::uint64_t frame) {
        m_testActivationStartFrame.store(frame, std::memory_order_relaxed);
        m_testActivationStartFrameSet.store(true, std::memory_order_relaxed);
    }
    VnResult SyncServe();

    // Unclaimed control requests. Tests
    // use this to verify admission and removal when callers fail or shutdown.
    std::size_t PendingRequestCountForTest() const;

    // Logic thread. The streaming thread's own view of its lifecycle.
    StreamWorkerState WorkerState() const noexcept {
        return m_workerState.load(std::memory_order_acquire);
    }

    // Logic thread. True exactly once after the streaming thread has failed, so
    // the caller emits one log record for it. A dead streaming subsystem must
    // not be silent: without a record the integrator only sees sound stop.
    bool ConsumeWorkerFailureForLog() noexcept;

    // Logic thread, after the streaming thread has failed: returns slots the
    // audio thread has retired to Free. That reclamation is normally the
    // streaming thread's job, so without this a failure would drain the stream
    // budget permanently. A no-op unless the worker has failed.
    void ReclaimAfterWorkerFailure();

private:
    struct StreamFile {
        // A Pack record shares its sealed checksums through the range. The
        // final owner is released off the manager after all reads drain.
        std::shared_ptr<const PackMediaRange> packRange;
        std::shared_ptr<const ExternalMediaLocator> externalLocator;
        std::shared_ptr<const VorbisStreamMedia> vorbis;
        bool planar = false;
        std::uint64_t packBlobOffset = 0;
        std::shared_ptr<const StreamByteSource> source;
        std::unique_ptr<StreamFile> nextCleanup;
        std::uint32_t PcmPlaneCount() const noexcept { return vorbis ? 0u : packRange->channelCount; }
        std::uint32_t chunkFrames = 0;
        std::uint64_t contentRevision = 0;
        std::uint64_t sourceGeneration = 0;
        // Slots currently bound to this file: incremented by the logic
        // thread at activate, decremented by the streaming thread at
        // detach; unregister refuses while non-zero.
        std::atomic<std::uint32_t> activeStreams{0};
        // Steal pending-start voices holding this file while they await a
        // render slot: incremented and decremented by the logic thread (under
        // the mutex); unregister refuses while non-zero so the source survives
        // the pending window and cannot be swapped.
        std::atomic<std::uint32_t> pendingRefs{0};
    };

    static constexpr std::uint32_t kNoChunk = 0xffffffffu;

    // One unit of streaming work: read a named chunk of a named file and prove
    // its integrity. Deciding WHICH chunk comes next is slot scheduling -- read
    // cursor, loop traversal, ring occupancy -- and stays with the streaming
    // thread that owns that state. This half touches only the file and the CPU
    // and reads no slot state at all, which is the seam: an asynchronous I/O
    // stage or a decoding job pool can take this over, submitting jobs and
    // collecting staged buffers, without the cursor and loop bookkeeping moving
    // with it.
    struct ChunkJob {
        StreamFile* file = nullptr;
        std::uint32_t chunkIndex = 0;
        std::uint32_t chunkFrames = 0;
        std::uint32_t channels = 0;
        std::uint64_t chunkBytes = 0;
        StreamReadCancellation cancellation;
        // The manager reserves unpublished space until this job settles.
        float* directMono = nullptr;
        std::uint32_t directFrames = 0;
        std::uint32_t verifiedFrames = 0;

        std::uint64_t WindowOffset() const noexcept;
    };
    struct SlotIoJob {
        ChunkJob input;
        std::atomic<unsigned> state{0}; // idle, queued, running, completed
        std::atomic<bool> cancelled{false};
        bool valid = false, exception = false;
#if HARKEN_ENGINE_DEV
        VnMonitorStreamFactV1 readFacts{};
#endif
    };

    struct ReadWindow {
        static constexpr std::size_t kCapacityBytes = 16 * 1024;
        // PCM storage is aligned. Compressed packet segments may begin at any byte.
        std::vector<float> storage;
        std::size_t selectedOffset = 0;
        std::size_t planeStride = 0;
        std::uint8_t* Bytes() noexcept { return reinterpret_cast<std::uint8_t*>(storage.data()); }
        const std::uint8_t* Selected() const noexcept {
            return reinterpret_cast<const std::uint8_t*>(storage.data()) + selectedOffset;
        }
        const float* Plane(std::uint32_t ch) const noexcept {
            return storage.data() + selectedOffset / sizeof(float) + ch * planeStride;
        }
        std::uint64_t offset = 0;
        std::size_t validBytes = 0;
        std::uint64_t nextPlanarFrame = 0;
        bool slowPacketSource = false;
        bool Resize(std::size_t size);
        void Release() noexcept;
        std::atomic<std::uint64_t> capacityBytes{0};
    };

    static constexpr int kCleanupIoLane = 0;
    static constexpr int kFirstOpenLane = 1;
    static constexpr int kSteadyIoOwner = 0; // Per-slot mailbox, never a preparation lane.
    int BaseWidth() const noexcept { return std::min(2, m_startWidthLimit); }
    int FirstPreparationLane() const noexcept { return kFirstOpenLane + m_startWidthLimit; }
    int FirstSteadyLane() const noexcept { return FirstPreparationLane() + m_startWidthLimit; }
    struct StartReaders {
        int width = 0;
        bool waiting = false;
        std::chrono::steady_clock::time_point saturatedSince{};
    };
    void AdjustStartReaders(StartReaders& pool, int first);
    void StartIoLane(int index);

    struct StreamSlot {
        std::uint32_t index = 0;
        StreamRing ring;
        std::unique_ptr<float[]> expandedPlanes;
        // Publish the generation and the usable size together. The consumer
        // never reads mutable packet state to preflight a direct pitch change.
        std::atomic<std::uint64_t> installedWindow{0};
        std::uint64_t returnReservation = 0; // Logic-owned across IO retirement.
        bool promotionPending = false; // Logic-owned; not ring ownership.
        int ioLane = -1; // -1 idle, kSteadyIoOwner or the actual preparation lane.
        SlotIoJob io;
        ReadWindow window;
        std::uint64_t passGoal = 0;
        std::uint64_t packetOffset = 0, packetDiscard = 0;
        std::uint32_t packetPreviousBlock = 0;
        bool packetCapacityLimited = false;
        std::uint64_t exceptionSerial = 0;
#if HARKEN_ENGINE_DEV
        VnMonitorStreamFactV1 observation{};
#endif

        // Logic-owned preparation metadata. The worker never touches it,
        // including while returning a retired ring to Free.
        enum class PreparationOwner { None, Prepared, Cancelled };
        PreparationOwner preparationOwner = PreparationOwner::None;
        std::uint64_t preparationGeneration = 0;
        std::uint64_t preparedRingToken = 0;
        std::uint32_t prebufferTargetFrames = 0;
        // Written by the logic thread before the Active publication;
        // read by the streaming thread after it (release/acquire on
        // ring.state orders the two).
        std::uint32_t fileIndex = 0;
        // Manager-owned serve state; staging is lent exclusively to one I/O job.
        std::uint64_t nextFrame = 0;     // next source frame to push
        std::uint64_t loopStartFrame = 0;
        std::uint64_t loopEndFrame = 0;
        bool loopInfinite = false;
        std::uint32_t loopPassesRemaining = 1;
        std::uint32_t stagedChunk = kNoChunk;
        // The manager may issue one preparation read for multiple independent rings.
        std::uint32_t preparingChunk = kNoChunk;
        bool feedStopped = false;        // end reached or integrity abort
    };

    struct ServeTarget {
        std::uint32_t slot = 0, generation = 0;
        std::uint64_t writeIndex = 0, exceptionSerial = 0;
    };
    struct Request {
        enum class Kind { Serve, Reap } kind;
        VnResult result = VN_OK;
        bool done = false, started = false, forceServe = false;
        std::uint32_t onlySlot = UINT32_MAX, onlyGeneration = 0;
        std::vector<ServeTarget> targets;
    };

    void ThreadMain();
    std::chrono::milliseconds ServiceWaitInterval() const noexcept;
    VnResult PostAndWait(Request& request);
    static void SetPcmRefillInterval(StreamSlot& slot, const StreamFile& file) noexcept;
    std::uint32_t DynamicFrameLimit(const StreamFile& file) const noexcept;
    // The slot is private. Finish all storage preparation before publication.
    std::uint64_t InitializeSlot(std::uint32_t slot, std::uint32_t fileIndex,
                                StreamFile& file, std::uint64_t startFrame,
                                std::uint64_t loopStartFrame,
                                std::uint64_t loopEndFrame,
                                std::uint32_t loopCount, std::uint32_t windowFrames = 0);
    // Source validation and I/O are split into bounded execution steps.
    // Manager methods hold m_mutex; executors touch private job data only.
    void SettleIo();
    void SharePreparedChunk(const StreamSlot& owner, const ChunkJob& job);
#if HARKEN_ENGINE_DEV
    void CompleteReadObservation(StreamSlot& slot, const ChunkJob& job,
        const VnMonitorStreamFactV1& facts, bool valid, bool exception) noexcept;
    void PublishPlaybackObservation(StreamSlot& slot);
#endif
    void DispatchIo();
    void ServiceRequests();
    void IoMain(std::size_t laneIndex);
    void SteadyIoMain();
    void CancelIo() noexcept;
    void StopIo() noexcept;
    void QueueCleanup(std::unique_ptr<StreamFile> file) noexcept;
    void QueueDrainedAdoptedSources() noexcept;
    void DrainCleanupAfterStop() noexcept;
    std::uint32_t OccupiedSlotPrefix() const noexcept;
    bool PrepareRingStorage(std::uint32_t slotPrefix, std::uint32_t channels,
                            bool pending = false) noexcept;
    bool RingStorageReady(std::uint32_t slot, std::uint32_t channels) const noexcept;
    // Publishes a lifecycle transition and wakes both the constructor's
    // handshake and any request waiter, whose predicates both consult it.
    void PublishWorkerState(StreamWorkerState state) noexcept;
    // Completes every queued request with VN_DEVICE_ERROR. Caller holds the
    // mutex. Used when the streaming thread stops for any reason: a request
    // left un-completed is a caller blocked forever.
    void FailQueuedRequestsLocked() noexcept;
    // Publishes end-of-data on every slot the streaming thread was feeding, so
    // the audio thread drains what is buffered and ends those voices through
    // the path it already runs. Without this a stream voice whose producer died
    // stays Active and silent forever and never returns its slot. Lock-free:
    // one release store per slot into the ring the audio thread already reads.
    void EndActiveStreamsOnFailure() noexcept;
    // The streaming thread's terminal path: publish Failed, release every
    // waiter, and close out the rings. Must not throw -- it runs from the
    // thread-entry catch, where there is nowhere left to report.
    void HandleTerminalWorkerFailure() noexcept;
    void DetachRetiredSlots();
    // Closes retiring files whose active and pending counts both drained.
    // Streaming thread, under the mutex (m_files mutation).
    std::shared_ptr<const PackMediaRange> FindOpenedPackSource(
        const std::shared_ptr<const PackMediaRange>& range,
        std::shared_ptr<const VorbisStreamMedia>* preparedVorbis) const noexcept;
    VnResult ResolveOpenedPackSource(const std::shared_ptr<const PackMediaRange>& range, StreamFacts* out,
                                   const std::shared_ptr<const ExternalMediaLocator>& locator,
                                   std::shared_ptr<const VorbisStreamMedia> preparedVorbis = {});
    void CloseDrainedRetiringFiles();
    void ServeSlots();

    struct IoLane {
        enum class Kind { Chunk, Cleanup, Open } kind = Kind::Chunk;
        std::shared_ptr<SourceOpen> open;
        // The worker owns open until completion. The manager keeps only
        // a cancellation handle so it never races the worker's release.
        std::weak_ptr<SourceOpen> runningOpen;
        std::condition_variable wake;
        bool retire = false; // Under m_ioMutex, only after the manager has settled the job.
        std::chrono::steady_clock::time_point idleSince{};
        std::atomic<unsigned> state{0}; // idle, queued, running, completed
        std::atomic<bool> cancelled{false};
        ChunkJob chunk;
        StreamSlot* slot = nullptr;
        std::unique_ptr<StreamFile> cleanup;
        bool valid = false, exception = false;
#if HARKEN_ENGINE_DEV
        VnMonitorStreamFactV1 readFacts{};
#endif
        std::thread thread;
    };
    // Selects and verifies one whole chunk in the slot-owned window. False on a short read or a
    // checksum mismatch; the caller decides what that means for the slot, since
    // only the caller knows the slot. Static: the job depends on nothing but its
    // arguments, which is what makes it relocatable.
#if HARKEN_ENGINE_DEV
    static bool RunChunkJob(ChunkJob& job, ReadWindow& window,
                            VnMonitorStreamFactV1& readFacts);
#else
    static bool RunChunkJob(ChunkJob& job, ReadWindow& window);
#endif
    static bool ReadDirectMono(ChunkJob& job, const StreamByteSource& source, StreamReadStatus& readStatus);
    static bool ReadChunk(const ChunkJob& job, ReadWindow& window,
                          const StreamByteSource& source);
    static bool SelectWindowChunk(const ChunkJob& job, ReadWindow& window) noexcept;
    static bool ValidateChunk(const ChunkJob& job, const ReadWindow& window);
    void FinishFeed(StreamSlot& slot, StreamTerminalReason reason) noexcept;
    void RecordRingWrite(const StreamSlot& slot) noexcept;
    void CompleteChunk(StreamSlot& slot, const ChunkJob& job,
                              bool valid);

    struct ServiceCursor {
        StreamSlot* slot = nullptr;
        std::uint32_t maxServeFrames = 0;
        std::uint32_t framesServed = 0;
        // A borrowed window is valid only during this service pass under m_mutex.
        const StreamSlot* staging = nullptr;
    };
    ServiceCursor BeginSlotService(StreamSlot& slot) const;
    static void ResetPacketCursor(StreamSlot&, const StreamFile&);
    bool AdvancePacketSlot(ServiceCursor&, ChunkJob*);
    bool AdvanceSlot(ServiceCursor& cursor, ChunkJob* job);

    VorbisCodec* const m_codec;
    const std::size_t m_externalDecodeBudget;
    std::uint32_t m_ringFrames = 0; // per-slot capacity, power of two
    const std::uint64_t m_windowSpareBytes;
    const std::uint32_t m_prebufferMs;

    // Registered files. Publication and retirement share m_mutex with logic.
    // Records stay stable while slots or pending starts hold references.
    std::vector<std::unique_ptr<StreamFile>> m_files;
    // Monotonic identities; exhaustion refuses publication rather than reuse.
    std::uint64_t m_lastSourceGeneration = 0; // under m_mutex
    std::uint64_t m_lastPreparationGeneration = 0; // logic thread only

    const std::uint32_t m_slotLimit;
    GrowingRowStorage<StreamSlot> m_slots;
    std::uint32_t m_pendingPromotionCount = 0;
    const int m_startWidthLimit;
    StartReaders m_openReaders, m_prepareReaders;
    std::vector<std::unique_ptr<IoLane>> m_ioLanes;
    std::atomic<bool> m_ioStop{false};
    std::atomic<bool> m_ioShutdownReady{false};
    std::mutex m_ioMutex;
    std::condition_variable m_steadyWake;
    std::deque<StreamSlot*> m_readySteady; // one entry per outstanding steady slot
    VnResult OpenSource(SourceOpen& job);
    std::deque<std::weak_ptr<SourceOpen>> m_sourceOpens;
    std::unique_ptr<StreamFile> m_cleanup;
    struct RefillCandidate {
        StreamSlot* slot;
        double remainingSeconds;
    };
    std::vector<RefillCandidate> m_refillCandidates, m_prepareCandidates;
    std::vector<std::shared_ptr<const StreamByteSource>> m_adoptedSources;
    std::size_t m_slotCursor = 0;
    friend struct detail::StreamManagerTestAccess;
    friend struct detail::HostPacingTestAccess;
    std::array<GrowingRowStorage<float>, kMaxChannels> m_ringStorage;
    // Logic-owned backing demand follows the existing file pending references.
    std::array<std::uint32_t, kMaxChannels> m_pendingRingSlots{};

    // Request transport between the logic and streaming threads. The
    // audio thread never touches any of this.
    mutable std::mutex m_mutex;
    void NotifyPreparation() noexcept {
        if (m_watchPreparation.exchange(false, std::memory_order_acq_rel)) m_timelineWake.Signal();
    }
    std::atomic<bool> m_watchPreparation{false};
    StreamServiceWake m_timelineWake;
    StreamServiceWake m_serviceWake;
    std::condition_variable m_done;  // requesters wait here
    std::deque<Request*> m_requests;
    bool m_shutdown = false;

    // Active finite service barriers. Callers own them until completion;
    // asynchronous I/O jobs never borrow the callers' stack storage.
    std::deque<Request*> m_batch;

    std::atomic<StreamWorkerState> m_workerState{StreamWorkerState::Starting};
    // Signals lifecycle transitions to the constructor's startup handshake.
    std::condition_variable m_stateChanged;
    // Logic thread only: whether the failure has been reported to the log sink,
    // so one record is emitted rather than one per Update.
    bool m_workerFailureLogged = false;

    std::atomic<bool> m_throttled{false};
    std::atomic<std::uint32_t> m_maxServeFramesForTest{0};
    std::atomic<std::uint64_t> m_testActivationStartFrame{0};
    std::atomic<bool> m_testActivationStartFrameSet{false};

    // Most slots ever Active at once. Claimed on the logic thread only,
    // so the high-water is logic-owned plain state; the live count is
    // atomic because the streaming thread decrements at detach.
    std::atomic<std::uint32_t> m_activeSlots{0};
    std::uint64_t m_streamHighWater = 0;

    // Fullest any ring has been, in frames; producer-updated (occupancy
    // peaks right after a write, so the producer-side max is exact).
    std::atomic<std::uint64_t> m_ringHighWaterFrames{0};

    std::thread m_thread; // last: joins in the destructor
};

} // namespace harken

#endif // HARKEN_MEDIA_STREAM_MANAGER_H
