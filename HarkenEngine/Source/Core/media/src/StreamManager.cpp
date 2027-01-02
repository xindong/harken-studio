#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/media/StreamManager.h"
#include "harken/media/RuntimeMedia.h"
#include "ObservedStreamRead.h"
#include "harken/media/VorbisDecoder.h"
#include "harken/media/ExternalMediaRoot.h"

#include "harken/core/MonitorLifecycleSink.h"
#include "harken/core/LogRing.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <chrono>
#include <cstring>
#include <new>
#include <stdexcept>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace harken {

namespace {

#if defined(HARKEN_TEST_CORE_INJECTION)
std::atomic<StreamRequestFault> g_streamRequestFault{StreamRequestFault::None};
std::atomic<bool> g_streamWorkerStallRelease{false};
std::atomic<std::uint32_t> g_streamWorkerStallEntries{0};
#endif

// How often the streaming thread wakes on its own to top rings up when
// nothing kicked it. Two milliseconds keeps worst-case refill latency far
// inside what a prebuffered ring absorbs, at negligible idle cost.
constexpr std::chrono::milliseconds kServiceInterval{2};

std::uint64_t RoundUpPow2(std::uint64_t v) {
    std::uint64_t p = 1;
    while (p < v) {
        p <<= 1;
    }
    return p;
}

} // namespace

#if defined(HARKEN_TEST_CORE_INJECTION)
void SetStreamRequestFaultForTests(StreamRequestFault fault) noexcept {
    g_streamRequestFault.store(fault, std::memory_order_release);
}

StreamRequestFault StreamRequestFaultForTests() noexcept {
    return g_streamRequestFault.load(std::memory_order_acquire);
}

void SetStreamWorkerStallReleaseForTests(bool release) noexcept {
    g_streamWorkerStallRelease.store(release, std::memory_order_release);
}

std::uint32_t StreamWorkerStallEntriesForTests() noexcept {
    return g_streamWorkerStallEntries.load(std::memory_order_acquire);
}
#endif

std::size_t StreamManager::PendingRequestCountForTest() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_requests.size();
}

StreamManager::StreamManager(const EngineConfig& config, VorbisCodec* codec)
    : m_codec(codec),
      m_externalDecodeBudget(static_cast<std::size_t>(
          std::min<std::uint64_t>(config.maxPackDecodeStagingBytes, SIZE_MAX))),
      m_ringFrames(static_cast<std::uint32_t>(
          RoundUpPow2(config.streamRingFrames))),
      m_windowSpareBytes(config.streamWindowSpareBytes),
      m_prebufferMs(config.prebufferMs),
      m_slotLimit(config.maxStreams == 0 ? UINT32_MAX / m_ringFrames : config.maxStreams),
      // A source callback can block until cancellation. Split one hardware concurrency
      // budget between header and initial data reads. Even on a small or unknown
      // CPU allow a third request past two blocked readers, within the stream limit.
      m_startWidthLimit(static_cast<int>(std::min(m_slotLimit,
          std::max(3u, std::thread::hardware_concurrency() / 2)))) {
    for (auto& column : m_ringStorage) column.AlignSegments(m_ringFrames);
    if (!m_slots.ConstructThrough(config.maxStreams)) throw detail::LogicPreparationFailure{};
    for (std::uint32_t i = 0; i < m_slots.size(); ++i) {
        m_slots[i].ring.serviceWake = &m_serviceWake;
        m_slots[i].index = i;
        m_slots[i].ring.capacity = m_ringFrames;
    }
    try {
        // Cleanup, source opens, prebuffer and steady refill cannot borrow
        // one another's workers. Each read pool is bounded by stream capacity.
        m_ioLanes.resize(FirstSteadyLane() + BaseWidth());
        m_prepareCandidates.resize(m_startWidthLimit + 1);
        m_openReaders.width = m_prepareReaders.width = BaseWidth();
        StartIoLane(kCleanupIoLane);
        for (int i = 0; i < BaseWidth(); ++i) {
            StartIoLane(kFirstOpenLane + i);
            StartIoLane(FirstPreparationLane() + i);
            StartIoLane(FirstSteadyLane() + i);
        }
        m_thread = std::thread(&StreamManager::ThreadMain, this);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::StreamStorage); StopIo(); throw; }

    // Startup handshake. Synchronous callers require a running manager, so a
    // thread that died on the way up must refuse initialization. Wait until it has published a verdict; it always
    // publishes one, because both transitions are an atomic store followed by
    // a notify and neither can throw. The wait re-checks on a bounded interval
    // rather than trusting the notify, so a wake-up lost to the terminal path
    // (which may not be able to hold the mutex) still resolves.
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        while (m_workerState.load(std::memory_order_acquire) ==
               StreamWorkerState::Starting) {
            m_stateChanged.wait_for(lock, kServiceInterval);
        }
    }
    if (m_workerState.load(std::memory_order_acquire) ==
        StreamWorkerState::Failed) {
        // Join before throwing: destroying a joinable thread terminates. The
        // throw reaches Vn_Init's construction guard, which reports
        // VN_INVALID_CONFIG -- no half-alive engine whose stream calls hang.
        m_thread.join();
        StopIo();
        throw std::runtime_error("Harken streaming thread failed to start");
    }
}

StreamManager::~StreamManager() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_shutdown = true;
    }
    m_serviceWake.Signal();
    m_thread.join();
    StopIo();
    // The streaming thread is gone for good, so nothing can serve a request
    // that raced the shutdown in. Releasing them here keeps the destructor from
    // leaving a caller blocked on a completion that can never be posted.
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        FailQueuedRequestsLocked();
    }
    m_done.notify_all();
}

void StreamManager::PublishWorkerState(StreamWorkerState state) noexcept {
    m_workerState.store(state, std::memory_order_release);
    // Both the startup handshake and the request waiters gate on this state.
    m_stateChanged.notify_all();
    m_done.notify_all();
}

void StreamManager::FailQueuedRequestsLocked() noexcept {
    for (Request* request : m_requests) {
        request->result = VN_DEVICE_ERROR;
        request->done = true;
    }
    m_requests.clear();
}

void StreamManager::EndActiveStreamsOnFailure() noexcept {
    for (StreamSlot& slot : m_slots) {
        if (slot.ring.state.load(std::memory_order_acquire) ==
            StreamSlotState::Active) {
            // Terminal publication goes through the ring's own arbitration, so a
            // park the audio thread already claimed still wins and the reason is
            // recorded as producer failure rather than a content outcome.
            // The consumer needs no new state either way: it drains the
            // buffered remainder and then the source has ended.
            slot.ring.MarkEndOfData(StreamTerminalReason::ProducerFailure);
        }
    }
}

void StreamManager::HandleTerminalWorkerFailure() noexcept {
    std::lock_guard<std::mutex> lock(m_mutex);
    EndActiveStreamsOnFailure();
    CancelIo();
    FailQueuedRequestsLocked();
    for (auto* request : m_batch) { request->result = VN_DEVICE_ERROR; request->done = true; }
    m_batch.clear();
    PublishWorkerState(StreamWorkerState::Failed);
    NotifyPreparation();
}

void StreamManager::ReclaimAfterWorkerFailure() {
    if (WorkerState() != StreamWorkerState::Failed) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    EndActiveStreamsOnFailure();
    SettleIo();
    DetachRetiredSlots();
    CloseDrainedRetiringFiles();
    DispatchIo(); // Failed permits cleanup only.
}

bool StreamManager::ConsumeWorkerFailureForLog() noexcept {
    if (m_workerFailureLogged) {
        return false;
    }
    if (m_workerState.load(std::memory_order_acquire) !=
        StreamWorkerState::Failed) {
        return false;
    }
    m_workerFailureLogged = true;
    return true;
}

namespace {
bool NeedsVorbisPrefix(const PackMediaRange& range) noexcept {
    return !range.vorbis && range.runtimeMedia &&
        range.runtimeMedia->info.sampleFormat == HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT;
}
}

std::shared_ptr<const PackMediaRange> StreamManager::FindOpenedPackSource(
    const std::shared_ptr<const PackMediaRange>& range,
    std::shared_ptr<const VorbisStreamMedia>* preparedVorbis) const noexcept {
    std::lock_guard lock(m_mutex);
    for (std::size_t i = 0; i < m_files.size(); ++i) {
        const auto& file = m_files[i];
        if (!file || file->externalLocator != range->external) continue;
        if (!range->external) {
            if (file->packRange != range) continue;
        } else {
            // A retired slot may still have I/O to drain. Only a preparation,
            // pending start or active slot is entitled to reuse its generation.
            const bool pinned = file->packRange.use_count() > 1 ||
                file->pendingRefs.load(std::memory_order_relaxed) != 0;
            if (!pinned && !std::any_of(m_slots.begin(), m_slots.end(), [i](const StreamSlot& slot) {
                    return slot.fileIndex == i &&
                        slot.ring.state.load(std::memory_order_acquire) == StreamSlotState::Active;
                })) continue;
        }
        if (preparedVorbis) *preparedVorbis = file->vorbis;
        return file->packRange;
    }
    return {};
}

bool StreamManager::NeedsAsyncOpen(const std::shared_ptr<const PackMediaRange>& range,
                                   std::shared_ptr<const PackMediaRange>& hotLease) const noexcept {
    if (!range || (!range->external && !NeedsVorbisPrefix(*range))) return false;
    hotLease = FindOpenedPackSource(range, nullptr);
    return !hotLease;
}

VnResult StreamManager::ResolvePackSource(
    const std::shared_ptr<const PackMediaRange>& range, StreamFacts* out,
    std::shared_ptr<const PackMediaRange>* preparationLease, std::shared_ptr<SourceOpen>* pending) {
    return ResolvePackSource(range, out, preparationLease, pending, nullptr);
}

VnResult StreamManager::ResolvePackSource(
    const std::shared_ptr<const PackMediaRange>& range, StreamFacts* out,
    std::shared_ptr<const PackMediaRange>* preparationLease, std::shared_ptr<SourceOpen>* pending,
    bool* waitingForOpen) {
    if (waitingForOpen) *waitingForOpen = false;
    const auto waiting = [&] {
        if (waitingForOpen) *waitingForOpen = true;
        return VN_BACKPRESSURE;
    };
    if (!range) return VN_INVALID_ARG;
    if (!range->external && (!pending || !NeedsVorbisPrefix(*range))) return ResolveOpenedPackSource(range, out, {});
    if (!out || !preparationLease) return VN_INVALID_ARG;

    std::shared_ptr<const VorbisStreamMedia> preparedVorbis;
    auto opened = FindOpenedPackSource(range, &preparedVorbis);
    if (!opened && pending) {
        if (!*pending) {
            try {
                auto job = std::make_shared<SourceOpen>();
                job->input = range;
                job->compactCodebooks = m_codec && m_codec->settings.PrefersCompact();
                {
                    std::lock_guard lock(m_mutex);
                    if (m_shutdown || WorkerState() != StreamWorkerState::Ready) return VN_DEVICE_ERROR;
                    std::erase_if(m_sourceOpens, [](const auto& entry) { return entry.expired(); });
                    if (m_sourceOpens.size() >= m_slotLimit) return VN_BACKPRESSURE;
                    m_sourceOpens.emplace_back(job);
#if HARKEN_ENGINE_DEV
                    if (range->external) job->observation = range->external->BeginBackgroundObservation();
#endif
                }
                *pending = std::move(job);
                m_serviceWake.Signal();
            } catch (const std::bad_alloc&) { return VN_OUT_OF_MEMORY; }
            return waiting();
        }
        const auto& job = **pending;
        if (job.input != range || job.cancelled.load(std::memory_order_acquire)) return VN_INVALID_ARG;
        if (!job.complete.load(std::memory_order_acquire))
            return WorkerState() == StreamWorkerState::Ready ? waiting() : VN_DEVICE_ERROR;
        if (job.result != VN_OK) {
            const auto result = job.result;
            // A busy resolver needs a fresh attempt on the next service pass.
            if (result == VN_BACKPRESSURE) {
                pending->reset();
                return waiting();
            }
            return result;
        }
        opened = job.opened;
        preparedVorbis = job.vorbis;
        if (preparedVorbis && !m_codec->PrepareWorkspaces()) return VN_OUT_OF_MEMORY;
    }
    if (!opened) {
        const auto result = range->external->Acquire(m_codec, m_externalDecodeBudget, opened);
        if (result != VN_OK) return result;
    }
    const auto result = ResolveOpenedPackSource(opened, out, range->external, std::move(preparedVorbis));
    if (result == VN_OK && range->external) *preparationLease = std::move(opened);
    return result;
}

VnResult StreamManager::ResolveOpenedPackSource(
    const std::shared_ptr<const PackMediaRange>& range, StreamFacts* out,
    const std::shared_ptr<const ExternalMediaLocator>& locator,
    std::shared_ptr<const VorbisStreamMedia> preparedVorbis) {
    if (out == nullptr || range == nullptr || range->source == nullptr ||
        range->channelCount == 0 || range->channelCount > kMaxChannels ||
        range->chunkFrames == 0 || range->chunkFrames > HK_RUNTIME_MEDIA_PCM_CHUNK_FRAMES ||
        (!range->runtimeMedia && !range->vorbis && range->chunkChecksums.size() != PackMediaChunkCount(range->frameCount, range->chunkFrames)))
        return VN_INVALID_ARG;
    if (range->runtimeMedia) {
        const auto& runtimeMedia = *range->runtimeMedia;
        if (range->source != runtimeMedia.payload || range->blobOffset ||
            range->sampleRate != runtimeMedia.info.sampleRate || range->channelCount != runtimeMedia.info.channelCount ||
            range->frameCount != runtimeMedia.info.frameCount || range->loop.startFrame != runtimeMedia.info.loopStartFrame ||
            range->loop.endFrame != runtimeMedia.info.loopEndFrame ||
            (runtimeMedia.info.sampleFormat == HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT
                ? range->chunkFrames != HK_PACK_VORBIS_SEEK_GRAIN
                : (runtimeMedia.info.sampleFormat != HK_PACK_SAMPLE_FORMAT_F32_PLANAR || range->vorbis ||
                    range->chunkFrames != runtimeMedia.pcmChunkFrames)))
            return VN_INVALID_ARG;
    }
    std::unique_lock lock(m_mutex);
    if (m_shutdown || WorkerState() != StreamWorkerState::Ready) return VN_DEVICE_ERROR;
    const auto fill = [&](std::size_t index, const StreamFile& file) {
        out->fileIndex = static_cast<std::uint32_t>(index);
        out->dynamicFrameLimit = DynamicFrameLimit(file);
        out->sampleRate = file.packRange->sampleRate;
        out->channelCount = file.packRange->channelCount;
        out->frameCount = file.packRange->frameCount;
        out->contentRevision = file.contentRevision;
        out->sourceGeneration = file.sourceGeneration;
        out->flags = file.packRange->packFlags & HK_PACK_MEDIA_FLAG_LOOPABLE;
        out->loopStartFrame = file.packRange->loop.startFrame;
        out->loopEndFrame = file.packRange->loop.endFrame;
    };
    const auto reuse = [&] {
        for (std::size_t i = 0; i < m_files.size(); ++i) {
            const StreamFile* file = m_files[i].get();
            if (file && file->packRange == range) {
                fill(i, *file);
                return true;
            }
        }
        return false;
    };
    if (reuse()) return VN_OK;
    try {
        auto vorbis = preparedVorbis ? std::move(preparedVorbis) : range->vorbis;
        if (!vorbis && range->runtimeMedia && range->runtimeMedia->info.sampleFormat == HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT) {
            if (!m_codec) return VN_CAPABILITY_UNAVAILABLE;
            if (range->runtimeMedia->metadataBytes > m_externalDecodeBudget) return VN_PACK_RESIDENT_CAPACITY;
            // The logic thread may read from a user provider while preparing the first voice.
            // Leave the worker free to service other streams during this read.
            lock.unlock();
            VorbisPrepareResult status;
            vorbis = VorbisStreamMedia::PrepareRuntimeMedia(*m_codec, *range->runtimeMedia,
                m_externalDecodeBudget - static_cast<std::size_t>(range->runtimeMedia->metadataBytes), status);
            if (!vorbis) return status == VorbisPrepareResult::OutOfMemory ? VN_PACK_RESIDENT_CAPACITY : VN_BAD_PACK;
            lock.lock();
            if (m_shutdown || WorkerState() != StreamWorkerState::Ready) return VN_DEVICE_ERROR;
            if (reuse()) return VN_OK;
        }
        if (m_lastSourceGeneration == UINT64_MAX) return VN_BACKPRESSURE;
        auto record = std::make_unique<StreamFile>();
        record->packRange = range;
        record->externalLocator = locator;
        record->planar = !range->vorbis && !range->runtimeMedia;
        record->packBlobOffset = range->blobOffset;
        record->vorbis = std::move(vorbis);
        record->source = range->source;
        record->chunkFrames = range->chunkFrames;
        record->contentRevision = range->contentRevision;
        auto empty = std::find_if(m_files.begin(), m_files.end(), [](const auto& file) { return !file; });
        if (empty == m_files.end()) {
            if (m_files.size() == UINT32_MAX) return VN_BACKPRESSURE;
            m_files.emplace_back();
            empty = m_files.end() - 1;
        }
        record->sourceGeneration = ++m_lastSourceGeneration;
        const auto index = static_cast<std::size_t>(empty - m_files.begin());
        fill(index, *record);
        *empty = std::move(record);
        return VN_OK;
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::StreamStorage);
        return VN_BACKPRESSURE;
    }
}

bool StreamManager::FactsForFileIndex(std::uint32_t fileIndex,
                                      StreamFacts* out) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (fileIndex >= m_files.size() || m_files[fileIndex] == nullptr) {
        return false;
    }
    const StreamFile* file = m_files[fileIndex].get();
    out->fileIndex = fileIndex;
    out->dynamicFrameLimit = DynamicFrameLimit(*file);
    out->sampleRate = file->packRange->sampleRate;
    out->channelCount = file->packRange->channelCount;
    out->frameCount = file->packRange->frameCount;
    out->contentRevision = file->contentRevision;
    out->sourceGeneration = file->sourceGeneration;
    out->flags = file->packRange->packFlags & HK_PACK_MEDIA_FLAG_LOOPABLE;
    out->loopStartFrame = file->packRange->loop.startFrame;
    out->loopEndFrame = file->packRange->loop.endFrame;
    return true;
}

bool StreamManager::NeedsPreparationLease(std::uint32_t fileIndex, std::uint64_t sourceGeneration) const noexcept {
    std::lock_guard lock(m_mutex);
    if (fileIndex >= m_files.size() || !m_files[fileIndex]) return false;
    const auto& file = *m_files[fileIndex];
    return file.sourceGeneration == sourceGeneration &&
        file.activeStreams.load(std::memory_order_relaxed) == 0 &&
        file.pendingRefs.load(std::memory_order_relaxed) == 0;
}

bool StreamManager::PinFile(std::uint32_t fileIndex) {
    std::lock_guard lock(m_mutex);
    if (fileIndex >= m_files.size() || !m_files[fileIndex]) return false;
    m_files[fileIndex]->pendingRefs.fetch_add(1, std::memory_order_relaxed);
    return true;
}

void StreamManager::UnpinFile(std::uint32_t fileIndex) {
    std::lock_guard lock(m_mutex);
    assert(fileIndex < m_files.size() && m_files[fileIndex] &&
           m_files[fileIndex]->pendingRefs.load(std::memory_order_relaxed));
    m_files[fileIndex]->pendingRefs.fetch_sub(1, std::memory_order_relaxed);
}

bool StreamManager::AcquirePendingRef(std::uint32_t fileIndex) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (fileIndex >= m_files.size() || m_files[fileIndex] == nullptr) {
        return false;
    }
    const auto channels = m_files[fileIndex]->packRange->channelCount;
    for (std::uint32_t ch = 0; ch < channels; ++ch) {
        if (m_pendingRingSlots[ch] == UINT32_MAX) return false;
    }
    if (!PrepareRingStorage(OccupiedSlotPrefix(), channels, true)) return false;
    for (std::uint32_t ch = 0; ch < channels; ++ch) ++m_pendingRingSlots[ch];
    m_files[fileIndex]->pendingRefs.fetch_add(1, std::memory_order_relaxed);
    return true;
}

void StreamManager::ReleasePendingRef(std::uint32_t fileIndex) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (fileIndex >= m_files.size() || m_files[fileIndex] == nullptr) {
        return;
    }
    assert(m_files[fileIndex]->pendingRefs.load(std::memory_order_relaxed) != 0);
    for (std::uint32_t ch = 0; ch < m_files[fileIndex]->packRange->channelCount; ++ch) {
        assert(m_pendingRingSlots[ch] != 0);
        --m_pendingRingSlots[ch];
    }
    m_files[fileIndex]->pendingRefs.fetch_sub(1, std::memory_order_relaxed);
}

bool StreamManager::ReserveReturn(std::uint32_t fileIndex, std::uint64_t ringToken) {
    std::lock_guard lock(m_mutex);
    const auto index = static_cast<std::uint32_t>(ringToken);
    if (!ringToken || index >= m_slots.size()) return false;
    auto& slot = m_slots[index];
    if (slot.returnReservation || slot.fileIndex != fileIndex ||
        slot.ring.state.load(std::memory_order_acquire) != StreamSlotState::Active ||
        RingToken(index, slot.ring.generation.load(std::memory_order_relaxed)) != ringToken) return false;
    m_files[fileIndex]->pendingRefs.fetch_add(1, std::memory_order_relaxed);
    slot.returnReservation = ringToken;
    return true;
}

void StreamManager::ReleaseReturn(std::uint64_t reservation) {
    std::lock_guard lock(m_mutex);
    const auto index = static_cast<std::uint32_t>(reservation);
    if (!reservation || index >= m_slots.size()) return;
    auto& slot = m_slots[index];
    if (slot.returnReservation != reservation) return;
    m_files[slot.fileIndex]->pendingRefs.fetch_sub(1, std::memory_order_relaxed);
    slot.returnReservation = 0;
}

std::uint32_t StreamManager::ReservedReturnCount() const noexcept {
    std::uint32_t count = 0;
    for (const auto& slot : m_slots) count += slot.returnReservation != 0;
    return count;
}

bool StreamManager::PeekFreeSlot(std::uint32_t* outSlot) const {
    for (std::uint32_t s = 0; s < m_slots.size(); ++s) {
        if (!m_slots[s].returnReservation &&
            m_slots[s].ring.state.load(std::memory_order_acquire) == StreamSlotState::Free) {
            *outSlot = s;
            return true;
        }
    }
    if (m_slots.size() >= m_slotLimit) return false;
    *outSlot = m_slots.size();
    return true;
}

std::uint32_t StreamManager::FreeSlotCount() const {
    std::uint32_t count = m_slotLimit - m_slots.size();
    for (const StreamSlot& slot : m_slots) {
        if (!slot.returnReservation &&
            slot.ring.state.load(std::memory_order_acquire) == StreamSlotState::Free) {
            ++count;
        }
    }
    return count;
}

std::uint32_t StreamManager::FreeOrRetiringSlotCount() const noexcept {
    std::uint32_t count = m_slotLimit - m_slots.size();
    for (const auto& slot : m_slots) {
        if (!slot.returnReservation &&
            slot.ring.state.load(std::memory_order_acquire) != StreamSlotState::Active) ++count;
    }
    return count;
}

StreamRing* StreamManager::RingOf(std::uint32_t slot) {
    return &m_slots[slot].ring;
}

bool StreamManager::PrepareSlotWorkingSet(
    std::uint32_t slot, std::uint32_t channels) noexcept {
    return slot < m_slotLimit && channels != 0 &&
        PrepareRingStorage(std::max(slot + 1u, OccupiedSlotPrefix()), channels);
}

bool StreamManager::PeekPreparedFreeSlot(
    std::uint32_t channels, std::uint32_t* outSlot) {
    if (channels == 0 || !PeekFreeSlot(outSlot)) return false;
    if (RingStorageReady(*outSlot, channels)) return true;
    // A failed private installation may still occupy a retired ring. Finish
    // that detach before reusing the pending reference's protected prefix.
    Request request;
    request.kind = Request::Kind::Reap;
    if (PostAndWait(request) != VN_OK) {
        ReclaimAfterWorkerFailure();
        return false;
    }
    return PeekFreeSlot(outSlot) && RingStorageReady(*outSlot, channels);
}

VnResult StreamManager::ActivateSlot(std::uint32_t slot,
                                     std::uint32_t fileIndex,
                                     std::uint64_t startFrame,
                                     std::uint64_t loopStartFrame,
                                     std::uint64_t loopEndFrame,
                                     std::uint32_t loopCount,
                                     std::uint64_t* outRingToken, std::uint32_t windowFrames) {
    if (outRingToken != nullptr) *outRingToken = 0;
    Request request;
    request.kind = Request::Kind::Serve;
    request.onlySlot = slot;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (slot >= m_slots.size() || fileIndex >= m_files.size() ||
            m_files[fileIndex] == nullptr ||
            m_slots[slot].returnReservation ||
            !RingStorageReady(slot, m_files[fileIndex]->PcmPlaneCount()) ||
            ((loopCount != 1u) && loopStartFrame >= loopEndFrame) ||
            m_slots[slot].ring.state.load(std::memory_order_acquire) !=
                StreamSlotState::Free) {
            return VN_DEVICE_ERROR;
        }
        StreamFile& file = *m_files[fileIndex];
        file.activeStreams.fetch_add(1, std::memory_order_relaxed);
        const auto token = InitializeSlot(slot, fileIndex, file, startFrame,
                                         loopStartFrame, loopEndFrame, loopCount, windowFrames);
        if (!token) {
            file.activeStreams.fetch_sub(1, std::memory_order_relaxed);
            return VN_BACKPRESSURE;
        }
        request.onlyGeneration = m_slots[slot].ring.generation.load(std::memory_order_relaxed);
        if (outRingToken != nullptr) *outRingToken = token;
    }
    const auto result = PostAndWait(request);
    m_slots[slot].ring.startPromoted.store(true, std::memory_order_release);
    return result;
}

void StreamManager::SetPcmRefillInterval(StreamSlot& slot, const StreamFile& file) noexcept {
    auto& ring = slot.ring;
    const auto chunk = file.chunkFrames;
    const auto written = ring.writeIndex.load(std::memory_order_relaxed);
    std::uint64_t until = 0;
    if ((file.planar || (file.packRange && file.packRange->runtimeMedia && !file.vorbis &&
            std::endian::native == std::endian::little)) && file.packRange->channelCount == 1 &&
        file.packRange->sampleRate <= 48000u && ring.capacity == 16384u && chunk != 0 &&
        chunk <= ring.capacity / 4u && ring.capacity % (2 * chunk) == 0 &&
        written % chunk == slot.nextFrame % chunk) {
        until = UINT64_MAX;
        if ((slot.loopInfinite || slot.loopPassesRemaining > 1) &&
            (slot.loopStartFrame % chunk != 0 || slot.loopEndFrame % chunk != 0)) {
            // Switch a full ring before the wrap. The ordinary window can then
            // supply the short tail and the next pass with its normal latency margin.
            const auto remaining = slot.loopEndFrame > slot.nextFrame ? slot.loopEndFrame - slot.nextFrame : 0;
            until = remaining > ring.capacity ? written + remaining - ring.capacity : 0;
        }
    }
    ring.pcmHalfRefillUntil.store(until, std::memory_order_relaxed);
}

static std::size_t PacketWindowBytes(const VorbisStreamMedia& source, std::uint32_t frames,
                                     bool oneShot) noexcept {
    const auto& media = source.Media();
    // Include both straddling seek segments and a preroll packet.
    const auto segments = std::uint64_t(frames) / media.seekGranularity + 3;
    const auto headers = (std::uint64_t(frames) / (media.blockShort / 2) + 5) * sizeof(StreamPacketHeader);
    if (source.maxSegmentBytes > (SIZE_MAX - headers) / segments) return 0;
    const auto bytes = static_cast<std::size_t>(segments * source.maxSegmentBytes + headers);
    // A loop can repeat preroll before draining the window.
    return oneShot && segments <= VorbisStreamMedia::kMeasuredSegments
        ? std::min(bytes, source.MaxWindowRecordBytes()) : bytes;
}

static std::uint32_t PacketSlackFrames(const VorbisStreamMedia& source) noexcept {
    // Two adjacent long blocks emit at most blockLong / 2 frames. A whole
    // packet can leave up to one less than that unused at the window tail.
    return source.Media().blockLong / 2u - 1u;
}

std::uint32_t StreamManager::InstalledWindowFrames(std::uint64_t ringToken) const noexcept {
    const auto index = static_cast<std::uint32_t>(ringToken);
    if (!ringToken || index >= m_slots.size()) return 0;
    const auto& slot = m_slots[index];
    if (slot.ring.state.load(std::memory_order_acquire) != StreamSlotState::Active) return 0;
    const auto window = slot.installedWindow.load(std::memory_order_acquire);
    return (window >> 32) == (ringToken >> 32) ? static_cast<std::uint32_t>(window) : 0;
}

std::uint32_t StreamManager::DynamicFrameLimit(const StreamFile& file) const noexcept {
    // Charge the entire extra allocation. A nominal plane may already exist
    // from an earlier generation and remains reusable by a different source.
    constexpr std::uint32_t ceiling = 1u << 22;
    if (!file.vorbis) {
        const auto bytesPerFrame = file.PcmPlaneCount() * sizeof(float);
        const auto frames = std::min<std::uint64_t>(ceiling, m_windowSpareBytes / bytesPerFrame);
        return std::max(m_ringFrames, static_cast<std::uint32_t>(std::bit_floor(frames)));
    }
    auto capacity = std::max<std::uint32_t>(m_ringFrames, file.vorbis->Media().blockLong);
    while (capacity < ceiling) {
        const auto bytes = PacketWindowBytes(*file.vorbis, capacity * 2, false);
        if (!bytes || bytes > m_windowSpareBytes) break;
        capacity *= 2;
    }
    // A final packet may not fit. Return a usable frame count to admission.
    return capacity - PacketSlackFrames(*file.vorbis);
}

std::uint64_t StreamManager::InitializeSlot(
    std::uint32_t slot, std::uint32_t fileIndex, StreamFile& file,
    std::uint64_t startFrame, std::uint64_t loopStartFrame,
    std::uint64_t loopEndFrame, std::uint32_t loopCount, std::uint32_t windowFrames) {
    StreamSlot& s = m_slots[slot];
    auto capacity = m_ringFrames;
    if (windowFrames) {
        if (windowFrames > DynamicFrameLimit(file)) return 0;
        const auto slack = file.vorbis ? PacketSlackFrames(*file.vorbis) : 0u;
        const auto requested = std::bit_ceil(windowFrames + slack);
        if (requested > capacity && (!file.vorbis ||
            PacketWindowBytes(*file.vorbis, requested, false) <= m_windowSpareBytes))
            capacity = requested;
    }
    // One contiguous window for cursor validation, commit and subsequent
    // refills. This generation is still private and never resizes in flight.
    float* planes[kMaxChannels]{};
    if (!file.vorbis && capacity > m_ringFrames) {
        s.expandedPlanes.reset(new (std::nothrow) float[std::size_t{capacity} * file.PcmPlaneCount()]);
        if (!s.expandedPlanes) return 0;
    }
    for (std::uint32_t ch = 0; ch < file.PcmPlaneCount(); ++ch)
        planes[ch] = s.expandedPlanes ? s.expandedPlanes.get() + ch * capacity
                                      : m_ringStorage[ch].TryAt(slot * m_ringFrames);
    s.ring.Wire(planes, capacity);
    if (file.vorbis) {
        const auto frameLimit = std::max<std::uint32_t>(capacity, file.vorbis->Media().blockLong);
        const auto recordCapacity = PacketWindowBytes(*file.vorbis, frameLimit, loopCount == 1);
        if (!recordCapacity) return 0;
        try {
            std::vector<std::uint8_t> storage(recordCapacity);
            std::vector<std::uint8_t> scratch(file.vorbis->maxPacketBytes);
            s.ring.packetDecoder = file.vorbis->Acquire();
            if (!s.ring.packetDecoder) return 0;
            s.ring.packetStorage.swap(storage);
            s.ring.packetScratch.swap(scratch);
        } catch (const std::bad_alloc&) { return 0; }
        s.ring.capacity = frameLimit;
        s.ring.packetRead.store(0, std::memory_order_relaxed);
        s.ring.packetWrite.store(0, std::memory_order_relaxed);
    }

#if HARKEN_ENGINE_DEV
    PublishPlaybackObservation(s);
#endif
    // The slot is Free: neither real-time thread observes it, so these
    // writes are private until Active publishes them. The source reference
    // was acquired under m_mutex, so retirement cannot close it in between.
    s.window.validBytes = 0;
    s.window.slowPacketSource = false;
    if (s.promotionPending) {
        assert(m_pendingPromotionCount != 0);
        --m_pendingPromotionCount;
        s.promotionPending = false;
    }
    s.passGoal = 0;
    s.packetCapacityLimited = false;
    s.preparationOwner = StreamSlot::PreparationOwner::None;
    s.preparationGeneration = 0;
    s.fileIndex = fileIndex;
    // Seed the source read position. 0 is start-at-file (the original
    // behavior); a nonzero startFrame begins decoding there — the first prebuffer
    // fill reads from it, and the serve loop's chunk-aligned seek + intra-chunk
    // skip honor any frame, so a start inside the loop region resumes as if
    // playback had advanced there. Set before the Active release-store, so the
    // streaming thread's first serve pass observes it. A one-shot test override
    // (consumed here) substitutes its frame when present.
    std::uint64_t effectiveStart = startFrame;
    if (m_testActivationStartFrameSet.exchange(false,
                                               std::memory_order_relaxed)) {
        effectiveStart =
            m_testActivationStartFrame.load(std::memory_order_relaxed);
    }
    s.nextFrame = effectiveStart;
    if (file.vorbis) ResetPacketCursor(s, file);
    s.loopStartFrame = loopStartFrame;
    s.loopEndFrame = loopEndFrame;
    s.loopInfinite = (loopCount == 0);
    s.loopPassesRemaining = loopCount;
    assert((loopCount == 1) || loopStartFrame < loopEndFrame);
    s.stagedChunk = kNoChunk;
    s.preparingChunk = kNoChunk;
    s.feedStopped = false;
    s.ring.ResetForUse(file.packRange->channelCount);
    SetPcmRefillInterval(s, file);

    s.ring.sourceGeneration = file.sourceGeneration;
    s.ring.contentRevision = file.contentRevision;
    s.prebufferTargetFrames = static_cast<std::uint32_t>(std::min<std::uint64_t>(s.ring.capacity,
        std::max<std::uint64_t>(1, (static_cast<std::uint64_t>(m_prebufferMs) * file.packRange->sampleRate + 999) / 1000)));
#if HARKEN_ENGINE_DEV
    s.observation = {};
    s.observation.structSize = sizeof(s.observation);
    s.observation.factKind = VN_MONITOR_FACT_STREAM_OBSERVATION;
    s.observation.sourceGeneration = file.sourceGeneration;
    s.observation.contentRevision = file.contentRevision;
    s.observation.ringToken = RingToken(slot, s.ring.generation.load(std::memory_order_relaxed));
    s.observation.sourceFrameBegin = s.observation.sourceFrameEnd = effectiveStart;
    s.observation.appliedFrame = UINT64_MAX;
    s.observation.flags = VN_MONITOR_STREAM_FACT_SUPPLY;
#endif
    const std::uint32_t ringGeneration =
        s.ring.generation.load(std::memory_order_relaxed);
    const auto usable = s.ring.capacity - (file.vorbis ? PacketSlackFrames(*file.vorbis) : 0u);
    s.installedWindow.store(windowFrames ? (std::uint64_t{ringGeneration} << 32) | usable : 0,
                            std::memory_order_release);
    const std::uint32_t nowActive =
        m_activeSlots.fetch_add(1, std::memory_order_relaxed) + 1;
    if (nowActive > m_streamHighWater) {
        m_streamHighWater = nowActive;
    }
    s.ring.state.store(StreamSlotState::Active, std::memory_order_release);
    return RingToken(slot, ringGeneration);
}

// A postponed start keeps validated input and its producer cursor, never a
// decoder, a live ring, or a claim on the next slot generation.
struct StreamManager::BufferedPrefix {
    ReplacementRequest source;
    std::vector<float> pcm;
    std::vector<std::uint8_t> packets;
    std::uint64_t nextFrame{}, packetOffset{}, packetDiscard{};
    std::uint32_t frames{}, loopPassesRemaining{}, packetPreviousBlock{};
    bool ended{};
};

std::shared_ptr<const StreamManager::BufferedPrefix> StreamManager::SaveUnheardPrefix(
    std::uint64_t token, const ReplacementRequest& request) const {
    std::lock_guard lock(m_mutex);
    const auto index = static_cast<std::uint32_t>(token);
    if (index >= m_slots.size()) return {};
    const auto& slot = m_slots[index];
    const auto& ring = slot.ring;
    if (ring.state.load() != StreamSlotState::Active || RingToken(index, ring.generation.load()) != token ||
        slot.fileIndex != request.fileIndex || ring.sourceGeneration != request.sourceGeneration ||
        ring.contentRevision != request.contentRevision || ring.readIndex.load() != 0 ||
        !ring.writeIndex.load() || ring.writeIndex.load() > ring.capacity ||
        (slot.feedStopped && ring.TerminalReason() != StreamTerminalReason::NaturalEnd)) return {};
    auto prefix = std::make_shared<BufferedPrefix>();
    prefix->source = request;
    prefix->frames = static_cast<std::uint32_t>(ring.writeIndex.load());
    prefix->nextFrame = slot.nextFrame;
    prefix->loopPassesRemaining = slot.loopPassesRemaining;
    prefix->ended = slot.feedStopped;
    if (ring.packetDecoder) {
        const auto bytes = ring.packetWrite.load();
        if (bytes > ring.packetStorage.size()) return {};
        prefix->packets.assign(ring.packetStorage.begin(), ring.packetStorage.begin() + bytes);
        prefix->packetOffset = slot.packetOffset;
        prefix->packetDiscard = slot.packetDiscard;
        prefix->packetPreviousBlock = slot.packetPreviousBlock;
    } else {
        prefix->pcm.reserve(std::size_t{ring.channelCount} * prefix->frames);
        for (std::uint32_t ch = 0; ch < ring.channelCount; ++ch)
            prefix->pcm.insert(prefix->pcm.end(), ring.planes[ch], ring.planes[ch] + prefix->frames);
    }
    return prefix;
}

VnResult StreamManager::BeginReplacement(
    const ReplacementRequest& request, PreparedToken* out, const BufferedPrefix* prefix) {
    if (out == nullptr) return VN_INVALID_ARG;
    *out = {};
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (WorkerState() != StreamWorkerState::Ready || m_shutdown)
            return VN_DEVICE_ERROR;
        if (request.fileIndex >= m_files.size() ||
            m_files[request.fileIndex] == nullptr) return VN_STALE_HANDLE;
        StreamFile& file = *m_files[request.fileIndex];
        if (request.sourceGeneration == 0 ||
            file.sourceGeneration != request.sourceGeneration ||
            file.contentRevision != request.contentRevision) return VN_STALE_HANDLE;
        if (request.targetFrame > file.packRange->frameCount ||
            request.loopStartFrame > request.loopEndFrame ||
            request.loopEndFrame > file.packRange->frameCount ||
            (request.loopCount != 1 &&
             (request.loopStartFrame == request.loopEndFrame ||
              request.targetFrame >= request.loopEndFrame))) return VN_INVALID_ARG;
        std::uint32_t slot = 0;
        if (m_lastPreparationGeneration == UINT64_MAX) return VN_BACKPRESSURE;
        if (request.returnReservation) {
            slot = static_cast<std::uint32_t>(request.returnReservation);
            if (slot >= m_slots.size() || m_slots[slot].returnReservation != request.returnReservation ||
                m_slots[slot].fileIndex != request.fileIndex) return VN_STALE_HANDLE;
            if (m_slots[slot].ring.state.load(std::memory_order_acquire) != StreamSlotState::Free)
                return VN_BACKPRESSURE;
        } else if (FreeSlotCount() <= request.pendingSlotReservations ||
                   !PeekFreeSlot(&slot)) return VN_BACKPRESSURE;

        // Pin before private storage preparation. Both failure and publication
        // happen under the same lock that protects retiring file destruction.
        file.activeStreams.fetch_add(1, std::memory_order_relaxed);
        // Packet streams need a slot descriptor but consume their packet ring
        // directly. Only PCM streams require float planes here.
        const auto planeChannels = file.PcmPlaneCount();
        if (!PrepareRingStorage(std::max(slot + 1u, OccupiedSlotPrefix()), planeChannels)) {
            file.activeStreams.fetch_sub(1, std::memory_order_relaxed);
            return VN_BACKPRESSURE;
        }
        const auto ringToken = InitializeSlot(
            slot, request.fileIndex, file, request.targetFrame,
            request.loopStartFrame, request.loopEndFrame, request.loopCount, request.dynamicWindowFrames);
        if (!ringToken) {
            file.activeStreams.fetch_sub(1, std::memory_order_relaxed);
            return VN_BACKPRESSURE;
        }
        auto& prepared = m_slots[slot];
        if (prefix) {
            auto& ring = prepared.ring;
            const auto& prior = prefix->source;
            if (prior.fileIndex == request.fileIndex && prior.sourceGeneration == request.sourceGeneration &&
                prior.contentRevision == request.contentRevision && prior.targetFrame == request.targetFrame &&
                prior.loopStartFrame == request.loopStartFrame && prior.loopEndFrame == request.loopEndFrame &&
                prior.loopCount == request.loopCount && prefix->frames <= ring.capacity &&
                (ring.packetDecoder ? !prefix->packets.empty() && prefix->packets.size() <= ring.packetStorage.size()
                                    : prefix->pcm.size() == std::size_t{ring.channelCount} * prefix->frames)) {
                if (ring.packetDecoder) {
                    ring.CopyIn(0, prefix->packets.data(), prefix->packets.size());
                    ring.packetWrite.store(prefix->packets.size());
                    prepared.packetOffset = prefix->packetOffset;
                    prepared.packetDiscard = prefix->packetDiscard;
                    prepared.packetPreviousBlock = prefix->packetPreviousBlock;
                } else {
                    for (std::uint32_t ch = 0; ch < ring.channelCount; ++ch)
                        std::copy_n(prefix->pcm.data() + std::size_t{ch} * prefix->frames, prefix->frames, ring.planes[ch]);
                }
                prepared.nextFrame = prefix->nextFrame;
                prepared.loopPassesRemaining = prefix->loopPassesRemaining;
                ring.PublishWrite(prefix->frames);
                SetPcmRefillInterval(prepared, file);
                if (prefix->ended) {
                    ring.MarkEndOfData(StreamTerminalReason::NaturalEnd);
                    prepared.feedStopped = true;
                }
            }
        }
        prepared.preparationGeneration = ++m_lastPreparationGeneration;
        prepared.preparationOwner = StreamSlot::PreparationOwner::Prepared;
        prepared.preparedRingToken = ringToken;
        prepared.prebufferTargetFrames = std::min(
            std::max(1u, request.prebufferTargetFrames), prepared.ring.capacity);
        *out = {slot, prepared.preparationGeneration};
    }
    m_serviceWake.Signal();
    return VN_OK;
}

StreamManager::PreparationState StreamManager::QueryReplacement(
    PreparedToken token) const noexcept {
    if (token.slot >= m_slots.size() || token.generation == 0)
        return PreparationState::Invalid;
    const auto& slot = m_slots[token.slot];
    if (slot.preparationGeneration != token.generation)
        return PreparationState::Invalid;
    if (slot.preparationOwner == StreamSlot::PreparationOwner::Cancelled)
        return PreparationState::Cancelled;
    if (slot.preparationOwner != StreamSlot::PreparationOwner::Prepared ||
        slot.ring.state.load(std::memory_order_acquire) != StreamSlotState::Active ||
        slot.ring.generation.load(std::memory_order_relaxed) !=
            static_cast<std::uint32_t>(slot.preparedRingToken >> 32u))
        return PreparationState::Invalid;
    if (WorkerState() != StreamWorkerState::Ready) return PreparationState::Failed;
    const auto terminal = slot.ring.TerminalReason();
    if (terminal == StreamTerminalReason::IntegrityAbort ||
        terminal == StreamTerminalReason::ProducerFailure) return PreparationState::Failed;
    if (terminal == StreamTerminalReason::NaturalEnd ||
        slot.ring.ReadAvailable() >= slot.ring.PrebufferTarget(slot.prebufferTargetFrames))
        return PreparationState::Ready;
    return PreparationState::Preparing;
}

bool StreamManager::CancelReplacement(PreparedToken token) noexcept {
    const auto state = QueryReplacement(token);
    if (state == PreparationState::Invalid || state == PreparationState::Cancelled)
        return false;
    auto& slot = m_slots[token.slot];
    if (!RetirePreparedSlot(&slot.ring, slot.preparedRingToken)) return false;
    slot.preparationOwner = StreamSlot::PreparationOwner::Cancelled;
    return true;
}

bool StreamManager::CapturePlayback(std::uint64_t token, PlaybackObservation* out) const {
    if (out == nullptr || token == 0) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto index = static_cast<std::uint32_t>(token);
    if (index >= m_slots.size()) return false;
    const auto& slot = m_slots[index];
    if (slot.ring.generation.load(std::memory_order_acquire) != static_cast<std::uint32_t>(token >> 32) ||
        slot.ring.state.load(std::memory_order_acquire) != StreamSlotState::Active ||
        slot.fileIndex >= m_files.size() || !m_files[slot.fileIndex]) return false;
    const auto& file = *m_files[slot.fileIndex];
    PlaybackObservation value{};
    value.ringToken = token;
    value.preparationGeneration = slot.preparationGeneration;
    value.sourceGeneration = file.sourceGeneration;
    value.contentRevision = file.contentRevision;
    value.sourceFrame = slot.nextFrame;
    value.appliedAudioBlock = slot.ring.appliedAudioBlock.load(std::memory_order_acquire);
    if (value.appliedAudioBlock != 0) {
        value.appliedFrame = slot.ring.appliedFrame.load(std::memory_order_relaxed);
        value.replacementSerial = slot.ring.appliedReplacementSerial.load(std::memory_order_relaxed);
    }
    // With the manager excluded, the write cursor is fixed and the audio
    // consumer can only reduce occupancy. This read is one real sample.
    const auto read = slot.ring.readIndex.load(std::memory_order_acquire);
    const auto written = slot.ring.writeIndex.load(std::memory_order_acquire);
    value.bufferedFrames = static_cast<std::uint32_t>(written - read);
    value.prebufferTargetFrames = slot.ring.PrebufferTarget(slot.prebufferTargetFrames);
    value.terminal = slot.ring.TerminalReason();
    if (value.terminal == StreamTerminalReason::IntegrityAbort ||
        value.terminal == StreamTerminalReason::ProducerFailure || WorkerState() == StreamWorkerState::Failed) {
        value.state = PreparationState::Failed;
        value.result = value.terminal == StreamTerminalReason::IntegrityAbort ? VN_BAD_STREAM_FILE : VN_DEVICE_ERROR;
    } else if (slot.preparationOwner == StreamSlot::PreparationOwner::Cancelled) {
        value.state = PreparationState::Cancelled;
    } else {
        value.state = value.terminal == StreamTerminalReason::NaturalEnd ||
            value.bufferedFrames >= value.prebufferTargetFrames ? PreparationState::Ready : PreparationState::Preparing;
    }
    *out = value;
    return true;
}

VnResult StreamManager::BorrowReadyReplacement(
    PreparedToken token, PreparedStream* out) noexcept {
    if (out == nullptr) return VN_INVALID_ARG;
    *out = {};
    const auto state = QueryReplacement(token);
    if (state == PreparationState::Preparing) return VN_BACKPRESSURE;
    if (state == PreparationState::Failed) return VN_DEVICE_ERROR;
    if (state != PreparationState::Ready) return VN_STALE_HANDLE;
    auto& slot = m_slots[token.slot];
    *out = {token.slot, &slot.ring, slot.preparedRingToken};
    return VN_OK;
}

VnResult StreamManager::TakeReplacement(
    PreparedToken token, PreparedStream* out) noexcept {
    const auto status = BorrowReadyReplacement(token, out);
    if (status != VN_OK) return status;
    auto& slot = m_slots[token.slot];
    slot.preparationOwner = StreamSlot::PreparationOwner::None;
    slot.ring.startPromoted.store(true, std::memory_order_release);
    return VN_OK;
}

VnResult StreamManager::TransferReplacement(
    PreparedToken token, PreparedStream* out) noexcept {
    if (out == nullptr) return VN_INVALID_ARG;
    *out = {};
    const auto state = QueryReplacement(token);
    if (state == PreparationState::Failed) return VN_DEVICE_ERROR;
    if (state != PreparationState::Preparing && state != PreparationState::Ready)
        return VN_STALE_HANDLE;
    auto& slot = m_slots[token.slot];
    *out = {token.slot, &slot.ring, slot.preparedRingToken};
    slot.preparationOwner = StreamSlot::PreparationOwner::None;
    assert(!slot.promotionPending);
    slot.promotionPending = true;
    ++m_pendingPromotionCount;
    return VN_OK;
}

StreamManager::PreparationState StreamManager::PromoteTransferredStream(
    const PreparedStream& stream) noexcept {
    if (stream.slot >= m_slots.size() || stream.ringToken == 0)
        return PreparationState::Invalid;
    auto& slot = m_slots[stream.slot];
    if (stream.ring != &slot.ring || stream.ringToken != slot.preparedRingToken ||
        slot.preparationOwner != StreamSlot::PreparationOwner::None ||
        slot.ring.state.load(std::memory_order_acquire) != StreamSlotState::Active ||
        slot.ring.generation.load(std::memory_order_acquire) !=
            static_cast<std::uint32_t>(stream.ringToken >> 32u))
        return PreparationState::Invalid;
    if (WorkerState() != StreamWorkerState::Ready) return PreparationState::Failed;
    const auto terminal = slot.ring.TerminalReason();
    if (terminal == StreamTerminalReason::IntegrityAbort ||
        terminal == StreamTerminalReason::ProducerFailure) return PreparationState::Failed;
    if (terminal != StreamTerminalReason::NaturalEnd &&
        slot.ring.ReadAvailable() < slot.ring.PrebufferTarget(slot.prebufferTargetFrames))
        return PreparationState::Preparing;
    slot.ring.startPromoted.store(true, std::memory_order_release);
    if (slot.promotionPending) {
        assert(m_pendingPromotionCount != 0);
        --m_pendingPromotionCount;
        slot.promotionPending = false;
    }
    return PreparationState::Ready;
}

void StreamManager::ServiceTransferredPreparations() noexcept {
    if (m_pendingPromotionCount == 0) return;
    for (std::uint32_t index = 0; index < m_slots.size(); ++index) {
        auto& slot = m_slots[index];
        if (!slot.promotionPending) continue;
        const auto status = PromoteTransferredStream({index, &slot.ring, slot.preparedRingToken});
        if (status == PreparationState::Invalid || status == PreparationState::Failed) {
            assert(m_pendingPromotionCount != 0);
            --m_pendingPromotionCount;
            slot.promotionPending = false;
        }
    }
}

VnResult StreamManager::PrepareSeekSlot(
    std::uint32_t fileIndex, std::uint64_t contentRevision,
    std::uint64_t targetFrame, std::uint32_t prebufferTargetFrames,
    std::uint32_t* outSlot, StreamRing** outRing,
    std::uint64_t* outRingToken, std::uint32_t windowFrames) {
    if (outSlot == nullptr || outRing == nullptr || outRingToken == nullptr) {
        return VN_INVALID_ARG;
    }
    *outSlot = UINT32_MAX;
    *outRing = nullptr;
    *outRingToken = 0;
    std::uint32_t slot = 0;
    std::uint64_t frameCount = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (fileIndex >= m_files.size() || !m_files[fileIndex]) return VN_STALE_HANDLE;
        const auto& file = *m_files[fileIndex];
        frameCount = file.packRange->frameCount;
        if (file.contentRevision != contentRevision || targetFrame > frameCount) return VN_STALE_HANDLE;
        if (!PeekFreeSlot(&slot) ||
            !PrepareRingStorage(std::max(slot + 1u, OccupiedSlotPrefix()), file.PcmPlaneCount()))
            return VN_BACKPRESSURE;
    }
    std::uint64_t token = 0;
    const VnResult activated = ActivateSlot(
        slot, fileIndex, targetFrame, 0, frameCount, 1, &token, windowFrames);
    if (activated != VN_OK) {
        StreamRing* ring = RingOf(slot);
        (void)RetirePreparedSlot(ring, token);
        if (m_workerState.load(std::memory_order_acquire) ==
            StreamWorkerState::Failed) {
            ReclaimAfterWorkerFailure();
        }
        return activated;
    }

    StreamRing* ring = RingOf(slot);
    const std::uint32_t required =
        ring->PrebufferTarget(std::min(prebufferTargetFrames, ring->capacity));
    const StreamTerminalReason terminal = ring->TerminalReason();
    if ((terminal == StreamTerminalReason::IntegrityAbort ||
         terminal == StreamTerminalReason::ProducerFailure) ||
        (ring->ReadAvailable() < required &&
         terminal == StreamTerminalReason::None)) {
        ring->Retire();
        return terminal == StreamTerminalReason::None ? VN_BACKPRESSURE
                                                       : VN_DEVICE_ERROR;
    }
    *outSlot = slot;
    *outRing = ring;
    *outRingToken = token;
    return VN_OK;
}

bool StreamManager::RetirePreparedSlot(
    StreamRing* ring, std::uint64_t ringToken) noexcept {
    if (ring == nullptr || ringToken == 0 ||
        ring->generation.load(std::memory_order_acquire) !=
            static_cast<std::uint32_t>(ringToken >> 32u) ||
        ring->state.load(std::memory_order_acquire) !=
            StreamSlotState::Active) {
        return false;
    }
    ring->Retire();
    return true;
}

VnResult StreamManager::SyncServe() {
    Request request;
    request.kind = Request::Kind::Serve;
    return PostAndWait(request);
}

VnResult StreamManager::PostAndWait(Request& request) {
    std::unique_lock<std::mutex> lock(m_mutex);
    // Refuse up front once the streaming thread has stopped: queueing behind a
    // thread that will never run again is a caller blocked forever, and the
    // subsystem being dead is a system failure rather than a bad file.
    if (m_workerState.load(std::memory_order_acquire) !=
        StreamWorkerState::Ready) {
        request.result = VN_DEVICE_ERROR;
        return request.result;
    }
    try {
#if defined(HARKEN_TEST_CORE_INJECTION)
        if (StreamRequestFaultForTests() == StreamRequestFault::Enqueue) {
            throw std::bad_alloc{};
        }
#endif
        m_requests.push_back(&request);
    } catch (...) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::StreamStorage);
        request.result = VN_BAD_STREAM_FILE;
        return request.result;
    }
    m_serviceWake.Signal();
    // Waiting on `done` alone strands the caller if the streaming thread dies
    // before posting it, so the wait also watches the lifecycle state. The
    // bounded re-check is deliberate: a terminal streaming thread may be unable
    // to take the mutex to signal, and a notify issued while this thread is
    // between predicate check and block can be missed. This does not time the
    // request out -- a healthy thread is waited on indefinitely -- it only
    // guarantees the loop cannot outlive the thread it is waiting for.
    while (!request.done) {
        if (m_workerState.load(std::memory_order_acquire) ==
            StreamWorkerState::Failed) {
            // Drop the entry before unwinding: `request` lives on the caller's
            // stack, so leaving a pointer to it queued would hand a dangling
            // pointer to whoever drains the queue next.
            for (auto it = m_requests.begin(); it != m_requests.end(); ++it) {
                if (*it == &request) {
                    m_requests.erase(it);
                    break;
                }
            }
            request.result = VN_DEVICE_ERROR;
            return request.result;
        }
        m_done.wait_for(lock, kServiceInterval);
    }
    return request.result;
}

void StreamManager::StartIoLane(int index) {
    auto& lane = m_ioLanes[index];
    auto created = std::make_unique<IoLane>();
    created->idleSince = std::chrono::steady_clock::now();
    {
        std::lock_guard lock(m_ioMutex);
        lane = std::move(created);
    }
    lane->thread = std::thread(&StreamManager::IoMain, this, index);
}

void StreamManager::AdjustStartReaders(StartReaders& pool, int first) {
    // Only the manager changes pool membership, and publishes it under m_ioMutex.
    // No engine mutex is held during thread creation or join. Never interrupt a
    // partial read to free a worker.
    const auto now = std::chrono::steady_clock::now();
    if (pool.waiting) {
        if (pool.width == m_startWidthLimit) return;
        if (pool.saturatedSince == std::chrono::steady_clock::time_point{}) pool.saturatedSince = now;
        if (now - pool.saturatedSince < kServiceInterval) return;
        pool.saturatedSince = now;
        int index = first + BaseWidth();
        while (index < first + m_startWidthLimit && m_ioLanes[index]) ++index;
        if (index == first + m_startWidthLimit) return;
        try {
            StartIoLane(index);
        } catch (...) {
            // Keep existing readers and deadlines. Do not retry thread creation
            // on every service tick while system resources are exhausted.
            {
                std::lock_guard lock(m_ioMutex);
                m_ioLanes[index].reset();
            }
            pool.saturatedSince = std::chrono::steady_clock::now() + std::chrono::milliseconds(128);
            return;
        }
        {
            std::lock_guard lock(m_ioMutex);
            ++pool.width;
        }
        m_serviceWake.Signal();
        return;
    }
    // A future timestamp carries a creation backoff across short idle gaps.
    if (now >= pool.saturatedSince) pool.saturatedSince = {};
    // A blocked high-numbered reader must not pin earlier idle readers.
    // Preserve physical lane IDs while a slot still owns an in-flight read.
    for (int i = BaseWidth(); pool.width > BaseWidth() && i < m_startWidthLimit; ++i) {
        auto& lane = m_ioLanes[first + i];
        if (!lane || lane->state.load(std::memory_order_acquire) != 0 ||
            now - lane->idleSince < std::chrono::milliseconds(128)) continue;
        {
            std::lock_guard lock(m_ioMutex);
            lane->retire = true;
        }
        lane->wake.notify_one();
        lane->thread.join();
        std::unique_ptr<IoLane> retired;
        std::lock_guard lock(m_ioMutex);
        retired = std::move(lane);
        --pool.width;
    }
}

std::chrono::milliseconds StreamManager::ServiceWaitInterval() const noexcept {
    if (m_openReaders.waiting && m_openReaders.width < m_startWidthLimit &&
        std::chrono::steady_clock::now() >= m_openReaders.saturatedSince) return kServiceInterval;
    bool buffered = false;
    for (const auto& slot : m_slots) {
        if (slot.ring.state.load(std::memory_order_acquire) != StreamSlotState::Active)
            continue;
        buffered = buffered || !slot.feedStopped;
        // The consumer signals a crossing, not every read below the watermark.
        // A late refill may finish below it without another crossing to wake us.
        if (!slot.feedStopped && (!slot.ring.startPromoted.load(std::memory_order_acquire) ||
            slot.ioLane >= 0 || slot.ring.ReadAvailable() <= slot.ring.RefillWatermark()))
            return kServiceInterval;
    }
    // Buffered consumption, retirement, submissions and I/O completion signal
    // immediately. Keep a bounded watchdog for external lifecycle failures.
    return std::chrono::milliseconds(buffered ? 128 : 32);
}

void StreamManager::ThreadMain() {
#ifdef _WIN32
    SetThreadDescription(GetCurrentThread(), L"HarkenStreaming");
#endif
    try {
        std::unique_lock<std::mutex> lock(m_mutex);
#if defined(HARKEN_TEST_CORE_INJECTION)
        if (StreamRequestFaultForTests() == StreamRequestFault::WorkerStartup) throw std::bad_alloc{};
#endif
        PublishWorkerState(StreamWorkerState::Ready);
        for (;;) {
#if defined(HARKEN_TEST_CORE_INJECTION)
            if (StreamRequestFaultForTests() == StreamRequestFault::WorkerLoop) throw std::bad_alloc{};
#endif
            const auto interval = ServiceWaitInterval();
            lock.unlock();
            AdjustStartReaders(m_openReaders, kFirstOpenLane);
            AdjustStartReaders(m_prepareReaders, FirstPreparationLane());
            m_serviceWake.Wait(interval);
            lock.lock();
            if (m_shutdown) {
                PublishWorkerState(StreamWorkerState::Stopping);
                FailQueuedRequestsLocked();
                for (auto* request : m_batch) { request->result = VN_DEVICE_ERROR; request->done = true; }
                m_batch.clear();
                m_done.notify_all();
                break;
            }
#if defined(HARKEN_TEST_CORE_INJECTION)
            if (StreamRequestFaultForTests() == StreamRequestFault::WorkerStall) {
                lock.unlock();
                g_streamWorkerStallEntries.fetch_add(1, std::memory_order_acq_rel);
                for (int spin = 0; spin < 2000 &&
                     !g_streamWorkerStallRelease.load(std::memory_order_acquire); ++spin)
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                lock.lock();
                if (m_shutdown) continue;
            }
#endif
            try {
                SettleIo();
                DetachRetiredSlots();
                CloseDrainedRetiringFiles();
                while (!m_requests.empty()) {
                    m_batch.push_back(m_requests.front());
                    m_requests.pop_front();
                }
                ServiceRequests();
                ServeSlots();
                ServiceRequests();
                DispatchIo();
            } catch (...) {
                for (auto* request : m_batch) { request->result = VN_BAD_STREAM_FILE; request->done = true; }
                m_batch.clear();
                m_done.notify_all();
            }
        }
        PublishWorkerState(StreamWorkerState::Stopped);
    } catch (...) { HandleTerminalWorkerFailure(); }
}

std::uint32_t StreamManager::OccupiedSlotPrefix() const noexcept {
    auto count = static_cast<std::uint32_t>(m_slots.size());
    while (count != 0 && !m_slots[count - 1u].returnReservation && m_slots[count - 1u].ring.state.load(
               std::memory_order_acquire) == StreamSlotState::Free) --count;
    return count;
}

bool StreamManager::PrepareRingStorage(
    std::uint32_t slotPrefix, std::uint32_t channels, bool pending) noexcept {
    if (memguard::IsAudioTagged() || slotPrefix > m_slotLimit ||
        channels > kMaxChannels) return false;
    // One control owner constructs stable descriptors before the IO thread can see
    // an active generation. Accepted pending starts also own this backing.
    const auto needed = std::min<std::uint64_t>(m_slotLimit,
        std::uint64_t{slotPrefix} + m_pendingRingSlots[0] + (pending ? 1u : 0u));
    const auto previous = m_slots.size();
    if (!m_slots.ConstructThrough(static_cast<std::uint32_t>(needed))) return false;
    for (auto i = previous; i < needed; ++i) {
        m_slots[i].ring.serviceWake = &m_serviceWake;
        m_slots[i].index = i;
        m_slots[i].ring.capacity = m_ringFrames;
    }
    for (std::uint32_t ch = 0; ch < kMaxChannels; ++ch) {
        if (ch >= channels && m_pendingRingSlots[ch] == 0) continue;
        const auto required = std::min<std::uint64_t>(m_slotLimit,
            static_cast<std::uint64_t>(slotPrefix) + m_pendingRingSlots[ch] +
                (pending && ch < channels ? 1u : 0u));
        if (!m_ringStorage[ch].ConstructThrough(
                static_cast<std::uint32_t>(required * m_ringFrames))) return false;
    }
    return true;
}

bool StreamManager::RingStorageReady(
    std::uint32_t slot, std::uint32_t channels) const noexcept {
    if (slot >= m_slots.size() || channels > kMaxChannels) return false;
    const auto samples = (static_cast<std::uint64_t>(slot) + 1u) * m_ringFrames;
    for (std::uint32_t ch = 0; ch < channels; ++ch) {
        if (m_ringStorage[ch].ConstructedCount() < samples) return false;
    }
    return true;
}

void StreamManager::CloseDrainedRetiringFiles() {
    for (std::unique_ptr<StreamFile>& file : m_files) {
        if (file != nullptr && file->packRange.use_count() == 1 &&
            file->activeStreams.load(std::memory_order_relaxed) == 0 &&
            file->pendingRefs.load(std::memory_order_relaxed) == 0) {
            QueueCleanup(std::move(file));
        }
    }
}

void StreamManager::DetachRetiredSlots() {
    for (StreamSlot& slot : m_slots) {
        if (slot.ring.state.load(std::memory_order_acquire) !=
            StreamSlotState::Retired) {
            continue;
        }
        if (slot.ioLane >= 0) {
            if (slot.ioLane != kSteadyIoOwner)
                m_ioLanes[slot.ioLane]->cancelled.store(true, std::memory_order_release);
            else slot.io.cancelled.store(true, std::memory_order_release);
            continue;
        }
        slot.expandedPlanes.reset();
        if (slot.ring.packetDecoder) {
            slot.ring.packetDecoder->Retire();
            slot.ring.packetDecoder = nullptr;
            std::vector<std::uint8_t>().swap(slot.ring.packetStorage);
            std::vector<std::uint8_t>().swap(slot.ring.packetScratch);
        }
        m_files[slot.fileIndex]->activeStreams.fetch_sub(
            1, std::memory_order_relaxed);
        slot.window.Release();
        slot.stagedChunk = kNoChunk;
        slot.feedStopped = false;
        slot.nextFrame = 0;
        slot.loopStartFrame = 0;
        slot.loopEndFrame = 0;
        slot.loopInfinite = false;
        slot.loopPassesRemaining = 1;
        m_activeSlots.fetch_sub(1, std::memory_order_relaxed);
        slot.ring.state.store(StreamSlotState::Free,
                              std::memory_order_release);
        NotifyPreparation();
    }
}

#if HARKEN_ENGINE_DEV
bool StreamManager::RunChunkJob(ChunkJob& job, ReadWindow& window, VnMonitorStreamFactV1& facts) {
    facts = {};
    const bool runtimeMedia = job.file->packRange && job.file->packRange->runtimeMedia;
    ScopedRuntimeMediaReadObservation scope(runtimeMedia ? &facts : nullptr);
    ObservedStreamRead observed(*job.file->source, facts);
    const StreamByteSource& source = runtimeMedia ? *job.file->source : observed;
    if (job.directMono) {
        StreamReadStatus readStatus = StreamReadStatus::Ok;
        const auto ok = ReadDirectMono(job, source, readStatus);
        if (!ok) {
            if (job.cancellation.IsCancelled() || readStatus == StreamReadStatus::Cancelled) facts.readStatus = 5;
            else facts.readStatus = readStatus == StreamReadStatus::Ok || (runtimeMedia && facts.readStatus == 1) ? 3u : 2u;
        }
        return ok;
    }
    if (!ReadChunk(job, window, source)) {
        if (job.cancellation.IsCancelled()) facts.readStatus = 5;
        else if (runtimeMedia && facts.readStatus == 1) facts.readStatus = 3;
        else if (facts.readStatus == 0 || facts.readStatus == 1) facts.readStatus = 2;
        return false;
    }
    const bool valid = ValidateChunk(job, window);
    if (!valid) facts.readStatus = 3;
    return valid;
}

void StreamManager::CompleteReadObservation(StreamSlot& slot, const ChunkJob& job,
    const VnMonitorStreamFactV1& facts, bool valid, bool exception) noexcept {
    auto& value = slot.observation;
    ++value.readSequence;
    value.sourceFrameBegin = static_cast<std::uint64_t>(job.chunkIndex) * job.chunkFrames;
    const auto checked = job.directMono ? std::min(job.directFrames,
        job.verifiedFrames + (valid ? 0u : job.chunkFrames)) : job.chunkFrames;
    value.sourceFrameEnd = std::min(value.sourceFrameBegin + checked, job.file->packRange->frameCount);
    value.readOffset = facts.readOffset;
    value.readRequestedBytes = facts.readRequestedBytes;
    value.lastReadBytes = facts.lastReadBytes;
    value.readCalls = facts.readCalls;
    value.readBytes = facts.readBytes;
    value.readCostNs = facts.readCostNs;
    value.readBeginNs = facts.readBeginNs;
    value.readEndNs = facts.readEndNs;
    value.readStatus = exception ? 4u : !valid && facts.readStatus == 0
        ? (job.cancellation.IsCancelled() ? 5u : 3u) : facts.readStatus;
    value.totalReadCalls += facts.readCalls;
    value.totalReadBytes += facts.readBytes;
    value.totalReadCostNs += facts.readCostNs;
}

void StreamManager::PublishPlaybackObservation(StreamSlot& slot) {
    auto& value = slot.observation;
    if (value.ringToken == 0 || !MonitorStreamObservationEnabled()) return;
    const auto state = slot.ring.state.load(std::memory_order_acquire);
    value.preparationGeneration = slot.preparationGeneration;
    value.renderActivation = slot.ring.observationRender.load(std::memory_order_acquire);
    value.ringReadIndex = slot.ring.readIndex.load(std::memory_order_acquire);
    value.ringWriteIndex = slot.ring.writeIndex.load(std::memory_order_acquire);
    value.bufferedFrames = static_cast<std::uint32_t>(value.ringWriteIndex - value.ringReadIndex);
    value.prebufferTargetFrames = slot.ring.PrebufferTarget(slot.prebufferTargetFrames);
    value.terminalReason = static_cast<std::uint32_t>(slot.ring.TerminalReason());
    const bool failed = value.terminalReason == static_cast<std::uint32_t>(StreamTerminalReason::IntegrityAbort) ||
        value.terminalReason == static_cast<std::uint32_t>(StreamTerminalReason::ProducerFailure);
    value.state = failed ? VN_PLAYBACK_READINESS_FAILED : state != StreamSlotState::Active ? VN_PLAYBACK_READINESS_TERMINAL :
        value.terminalReason == static_cast<std::uint32_t>(StreamTerminalReason::NaturalEnd) ||
        value.bufferedFrames >= value.prebufferTargetFrames ? VN_PLAYBACK_READINESS_READY : VN_PLAYBACK_READINESS_PREPARING;
    value.result = !failed ? VN_OK : value.terminalReason == static_cast<std::uint32_t>(StreamTerminalReason::IntegrityAbort)
        ? VN_BAD_STREAM_FILE : VN_DEVICE_ERROR;
    ObserveMonitorStream(value);
    // A Free slot has settled its I/O and returned source ownership. Do not
    // keep replaying a completed generation on every later logic update.
    if (state == StreamSlotState::Free) value.ringToken = 0;
}

void StreamManager::PublishPlaybackObservations() {
    if (!MonitorStreamObservationEnabled()) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& slot : m_slots) PublishPlaybackObservation(slot);
}
#else
bool StreamManager::RunChunkJob(ChunkJob& job, ReadWindow& window) {
    if (job.directMono) {
        StreamReadStatus readStatus = StreamReadStatus::Ok;
        return ReadDirectMono(job, *job.file->source, readStatus);
    }
    return ReadChunk(job, window, *job.file->source) &&
        ValidateChunk(job, window);
}
#endif

std::uint64_t StreamManager::ReadWindowBytes() const noexcept {
    std::uint64_t bytes = 0;
    for (const auto& slot : m_slots)
        bytes += slot.window.capacityBytes.load(std::memory_order_acquire);
    return bytes;
}

std::uint64_t StreamManager::ChunkJob::WindowOffset() const noexcept {
    if (const auto& encoded = file->vorbis) {
        const auto packet = chunkIndex ? encoded->Media().seek[chunkIndex].PacketOffset() : 0;
        return file->packBlobOffset + encoded->prefixBytes + packet;
    }
    return static_cast<std::uint64_t>(chunkIndex) * chunkBytes;
}

void StreamManager::ReadWindow::Release() noexcept {
    validBytes = 0;
    std::vector<float>().swap(storage);
    capacityBytes.store(0, std::memory_order_release);
}

bool StreamManager::ReadWindow::Resize(std::size_t size) {
    try {
        storage.resize(size / sizeof(float) + (size % sizeof(float) != 0));
        capacityBytes.store(storage.capacity() * sizeof(float), std::memory_order_release);
        return true;
    } catch (const std::bad_alloc&) { return false; }
}

bool StreamManager::SelectWindowChunk(const ChunkJob& job, ReadWindow& window) noexcept {
    if (!window.validBytes || job.chunkBytes == 0 ||
        window.validBytes > window.storage.size() * sizeof(float)) return false;
    if (job.file->planar) {
        const auto first = std::uint64_t(job.chunkIndex) * job.chunkFrames;
        const auto total = job.file->packRange->frameCount;
        if (first < window.nextPlanarFrame || first >= total) return false;
        const auto planeFrames = window.validBytes / sizeof(float) / job.channels;
        const auto available = std::min<std::uint64_t>(job.chunkFrames, total - first);
        const auto inWindow = first - window.offset;
        if (inWindow > planeFrames || available > planeFrames - inWindow) return false;
        // The final padded chunk is read directly so its fingerprint includes zeros.
        if (available != job.chunkFrames) return false;
        window.selectedOffset = static_cast<std::size_t>(inWindow) * sizeof(float);
        window.planeStride = planeFrames;
        window.nextPlanarFrame = first + available;
        return true;
    }
    const auto offset = job.WindowOffset();
    if (offset < window.offset || offset - window.offset > window.validBytes ||
        job.chunkBytes > window.validBytes - (offset - window.offset)) return false;
    if (job.file->vorbis && job.file->packRange && job.file->packRange->runtimeMedia &&
        window.validBytes - (offset - window.offset) - job.chunkBytes < job.file->vorbis->RuntimeMediaLookaheadBytes(job.chunkIndex))
        return false;
    window.selectedOffset = static_cast<std::size_t>(offset - window.offset);
    window.planeStride = job.chunkFrames;
    return true;
}

namespace {
bool AllSamplesFinite(const float* samples, std::uint32_t frames) noexcept {
    unsigned invalid = 0;
    for (std::uint32_t i = 0; i < frames; ++i) {
        std::uint32_t bits;
        std::memcpy(&bits, samples + i, sizeof(bits));
        invalid |= (bits & 0x7f800000u) == 0x7f800000u;
    }
    return !invalid;
}
}

bool StreamManager::ReadDirectMono(ChunkJob& job, const StreamByteSource& source, StreamReadStatus& readStatus) {
    const auto& file = *job.file;
    const auto first = std::uint64_t(job.chunkIndex) * job.chunkFrames;
    const auto offset = file.packBlobOffset + first * sizeof(float);
    if (offset < file.packBlobOffset) {
        readStatus = StreamReadStatus::IoError;
        return false;
    }
    auto frames = job.directFrames;
    readStatus = ReadStreamBytes(source, offset, job.directMono, std::size_t(frames) * sizeof(float), job.cancellation);
    if (readStatus != StreamReadStatus::Ok) {
        // Future chunks are optional. Retry exactly the required first chunk.
        if (readStatus == StreamReadStatus::Cancelled || job.cancellation.IsCancelled() || frames == job.chunkFrames)
            return false;
        frames = job.chunkFrames;
        readStatus = ReadStreamBytes(source, offset, job.directMono, std::size_t(frames) * sizeof(float), job.cancellation);
        if (readStatus != StreamReadStatus::Ok) return false;
    }
    for (std::uint32_t at = 0; at < frames; at += job.chunkFrames) {
        if (job.cancellation.IsCancelled()) return false;
        const auto* samples = job.directMono + at;
        // The runtime media source already verified all bytes read directly into the unpublished ring reservation.
        if (file.packRange && file.packRange->runtimeMedia) {
            if (!AllSamplesFinite(samples, job.chunkFrames)) return false;
        } else if (!MatchesFinitePackPcmChunk(samples, job.chunkFrames,
                       file.packRange->chunkChecksums[job.chunkIndex + at / job.chunkFrames])) return false;
        job.verifiedFrames += job.chunkFrames;
    }
    return true;
}

bool StreamManager::ReadChunk(const ChunkJob& job, ReadWindow& window, const StreamByteSource& source) {
    const auto required = static_cast<std::size_t>(job.chunkBytes);
    if (job.cancellation.IsCancelled()) return false;
    if (job.file->packRange && job.file->packRange->runtimeMedia && !job.file->vorbis) {
        window.validBytes = window.selectedOffset = 0;
        window.planeStride = job.chunkFrames;
        return window.Resize(required) &&
            ReadRuntimeMediaPcmChunk(*job.file->packRange->runtimeMedia, job.chunkIndex, window.storage, job.cancellation) == VN_OK;
    }
    if (job.file->packRange && job.file->packRange->runtimeMedia && job.file->vorbis) {
        // The verified source reads whole runtime media blocks. Keep those bytes for all
        // segments within this playback window, including the next warmup header.
        const auto offset = job.WindowOffset();
        const auto length = source.ByteCount();
        if (offset > length || required > length - offset) return false;
        const auto end = offset + required;
        if (SelectWindowChunk(job, window)) return true;
        const auto lookahead = job.file->vorbis->RuntimeMediaLookaheadBytes(job.chunkIndex);
        if (lookahead > length - end) return false;
        const auto needed = end + lookahead;
        constexpr auto block = HK_RUNTIME_MEDIA_CHECK_BLOCK_BYTES;
        const auto begin = offset - offset % block;
        const auto padding = (block - needed % block) % block;
        const auto limit = needed + std::min<std::uint64_t>(padding, length - needed);
        if (limit - begin > SIZE_MAX) return false;
        const auto count = static_cast<std::size_t>(limit - begin);
        std::size_t retained = 0;
        if (begin >= window.offset && begin - window.offset < window.validBytes) {
            const auto consumed = static_cast<std::size_t>(begin - window.offset);
            retained = std::min(count, window.validBytes - consumed);
            std::memmove(window.Bytes(), window.Bytes() + consumed, retained);
        }
        window.validBytes = 0;
        if (!window.Resize(count) || ReadStreamBytes(source, begin + retained, window.Bytes() + retained,
            count - retained, job.cancellation) != StreamReadStatus::Ok) return false;
        window.offset = begin;
        window.validBytes = count;
        return SelectWindowChunk(job, window) && !job.cancellation.IsCancelled();
    }
    if (SelectWindowChunk(job, window)) return !job.cancellation.IsCancelled();
    window.validBytes = 0;
    window.selectedOffset = 0;
    window.planeStride = job.chunkFrames;
    if (job.file->planar) {
        const auto total = job.file->packRange->frameCount;
        const auto first = std::uint64_t(job.chunkIndex) * job.chunkFrames;
        const auto direct = [&] {
            return window.Resize(required) && ReadPlanarMediaChunk(source, job.file->packBlobOffset, total,
                job.channels, job.chunkFrames, job.chunkIndex, window.storage.data(), job.cancellation)
                == StreamReadStatus::Ok && !job.cancellation.IsCancelled();
        };
        if (first >= total || total - first <= job.chunkFrames ||
            (job.channels > 1 && job.chunkFrames % 8 != 0)) return direct();
        // Read adjacent planar chunks in one request per channel. Limit the
        // window retained by each voice while keeping the shared byte ceiling.
        constexpr std::size_t perChannelFrames = 64u * 1024u / sizeof(float);
        constexpr auto maxSamples = 2u * kMaxChannels * kPackMediaRangeChunkFrames;
        const auto frames = static_cast<std::size_t>(std::min<std::uint64_t>({
            total - first, 16ULL * job.chunkFrames, maxSamples / job.channels, perChannelFrames}));
        const auto planeBytes = frames * sizeof(float);
        if (frames <= job.chunkFrames || !window.Resize(planeBytes * job.channels)) return direct();
        for (std::size_t ch = 0; ch < job.channels; ++ch) {
            const auto offset = job.file->packBlobOffset + (ch * total + first) * sizeof(float);
            const auto result = source.ReadAt(offset, window.Bytes() + ch * planeBytes,
                                              planeBytes, job.cancellation);
            if (job.cancellation.IsCancelled() || result.status == StreamReadStatus::Cancelled) return false;
            if (result.status != StreamReadStatus::Ok || result.bytes != planeBytes) return direct();
        }
        window.offset = first;
        window.nextPlanarFrame = first;
        window.validBytes = planeBytes * job.channels;
        return SelectWindowChunk(job, window) && !job.cancellation.IsCancelled();
    }
    const auto offset = job.WindowOffset();
    const auto direct = [&] {
        return window.Resize(required) && ReadStreamBytes(source, offset, window.Bytes(), required, job.cancellation) == StreamReadStatus::Ok;
    };
    const auto& encoded = job.file->vorbis;
    const auto length = encoded ? job.file->packBlobOffset + encoded->prefixBytes + encoded->Media().packetBytes
                                : source.ByteCount();
    if (required >= ReadWindow::kCapacityBytes || offset > length || required > length - offset) return direct();
    // Small compressed segments on a fast source need little read-ahead.
    // When one read takes a service interval, amortize subsequent waits with
    // the full window. The frame target and the integrity unit stay the same.
    const bool measure = encoded && !window.slowPacketSource;
    const auto cap = measure ? std::clamp<std::size_t>(2 * required, 8192, ReadWindow::kCapacityBytes)
                             : ReadWindow::kCapacityBytes;
    const auto capacity = static_cast<std::size_t>(std::min<std::uint64_t>(cap, length - offset));
    auto wanted = capacity;
    if (encoded && wanted > required && wanted < length - offset) {
        // A partial following segment cannot be validated or served. Stop at
        // the last complete segment while retaining the fixed window backing.
        const auto& seek = encoded->Media().seek;
        const auto begin = job.chunkIndex ? seek[job.chunkIndex].PacketOffset() : 0;
        const auto first = seek.begin() + job.chunkIndex + 1u;
        const auto next = std::upper_bound(first, seek.end(),
            begin + wanted, [](std::uint64_t limit, const VorbisSeekPoint& point) {
                return limit < point.PacketOffset();
            });
        if (next != first)
            wanted = static_cast<std::size_t>((next - 1)->PacketOffset() - begin);
    }
    if (capacity <= required) return direct();
    if (!window.Resize(capacity)) return direct();
    std::size_t received = 0;
    const auto started = measure ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    while (received < required) {
        if (job.cancellation.IsCancelled()) return false;
        const auto result = source.ReadAt(offset + received, window.Bytes() + received,
                                          wanted - received, job.cancellation);
        if (job.cancellation.IsCancelled() || result.status == StreamReadStatus::Cancelled) return false;
        if (result.status != StreamReadStatus::Ok || result.bytes == 0 || result.bytes > wanted - received) {
            // Ahead bytes are optional. Discard the failed attempt and retry
            // exactly the required chunk once, never a canceled operation.
            return wanted > required && direct();
        }
        received += result.bytes;
    }
    window.offset = offset;
    window.validBytes = received;
    if (measure && std::chrono::steady_clock::now() - started >= kServiceInterval)
        window.slowPacketSource = true;
    return !job.cancellation.IsCancelled();
}

bool StreamManager::ValidateChunk(const ChunkJob& job,
                                  const ReadWindow& window) {
    const StreamFile& file = *job.file;
    const auto bytes = static_cast<std::size_t>(job.chunkBytes);
    if (file.packRange && file.packRange->runtimeMedia) {
        if (!file.vorbis) return true;
        const auto available = window.validBytes ? window.validBytes - window.selectedOffset : bytes;
        return file.vorbis->ValidateRuntimeMediaSegment(job.chunkIndex, window.Selected(), available);
    }
    if (file.vorbis)
        return PackStreamSegmentFingerprint(window.Selected(), bytes) == file.vorbis->Media().segmentChecksums[job.chunkIndex];
    const auto expected = file.packRange->chunkChecksums[job.chunkIndex];
    const auto data = std::span<const float>(window.storage).subspan(window.selectedOffset / sizeof(float));
    if (!MatchesPackPcmWindow(data, job.chunkFrames, job.channels, window.planeStride, expected)) return false;
    // A valid checksum does not make NaN/Infinity safe for persistent DSP.
    // Check every real sample before publishing any of this chunk; unused
    // final-chunk padding is checksummed above but is never sent to the ring.
    const std::uint32_t validFrames = static_cast<std::uint32_t>(std::min<std::uint64_t>(
        job.chunkFrames, file.packRange->frameCount - std::uint64_t(job.chunkIndex) * job.chunkFrames));
    for (std::uint32_t ch = 0; ch < job.channels; ++ch) {
        if (!AllSamplesFinite(window.Plane(ch), validFrames)) return false;
    }
    return true;
}

StreamManager::ServiceCursor StreamManager::BeginSlotService(StreamSlot& slot) const {
    const auto limit = m_maxServeFramesForTest.load(std::memory_order_relaxed);
    const auto available = slot.ring.WriteAvailable();
    return {&slot, limit == 0 ? available : std::min(available, limit), 0, &slot};
}

void StreamManager::FinishFeed(StreamSlot& slot, StreamTerminalReason reason) noexcept {
    slot.ring.MarkEndOfData(reason);
    slot.feedStopped = true;
    if (!slot.ring.startPromoted.load(std::memory_order_acquire)) NotifyPreparation();
}

void StreamManager::RecordRingWrite(const StreamSlot& slot) noexcept {
    const auto& ring = slot.ring;
    const auto occupancy = ring.ReadAvailable();
    if (!ring.startPromoted.load(std::memory_order_acquire) &&
        occupancy >= ring.PrebufferTarget(slot.prebufferTargetFrames)) NotifyPreparation();
    auto seen = m_ringHighWaterFrames.load(std::memory_order_relaxed);
    while (occupancy > seen && !m_ringHighWaterFrames.compare_exchange_weak(
        seen, occupancy, std::memory_order_relaxed)) {}
}

void StreamManager::CompleteChunk(StreamSlot& slot, const ChunkJob& job,
                                   bool valid) {
    if (job.directMono) {
        if (job.verifiedFrames) {
            slot.ring.PublishWrite(job.verifiedFrames);
            slot.nextFrame += job.verifiedFrames;
            RecordRingWrite(slot);
        }
        if (valid) {
            if (!slot.loopInfinite && slot.loopPassesRemaining <= 1 && slot.nextFrame == job.file->packRange->frameCount) {
                FinishFeed(slot, StreamTerminalReason::NaturalEnd);
            }
            return;
        }
    }
    if (valid) {
        slot.stagedChunk = job.chunkIndex;
    } else {
        // Already published material was verified and drains normally.
        FinishFeed(slot, StreamTerminalReason::IntegrityAbort);
    }
}

void StreamManager::ResetPacketCursor(StreamSlot& slot, const StreamFile& file) {
    const auto& media = file.vorbis->Media();
    if (file.packRange && file.packRange->runtimeMedia) {
        slot.window.validBytes = 0;
        slot.stagedChunk = UINT32_MAX;
    }
    slot.packetPreviousBlock = 0;
    slot.packetOffset = media.packetBytes;
    slot.packetDiscard = 0;
    if (const auto* seek = media.Seek(slot.nextFrame)) {
        slot.packetOffset = seek->PacketOffset();
        slot.packetDiscard = slot.nextFrame % media.seekGranularity + seek->discardFrames;
        if (slot.nextFrame == media.loopStart && media.loopEnd) {
            slot.packetOffset = media.loopStartPacket;
            slot.packetDiscard = media.loopDiscard;
        }
    }
}

bool StreamManager::AdvancePacketSlot(ServiceCursor& cursor, ChunkJob* job) {
    auto& slot = *cursor.slot;
    auto& ring = slot.ring;
    auto& file = *m_files[slot.fileIndex];
    const auto& media = file.vorbis->Media();
    slot.packetCapacityLimited = false;
    const auto fail = [&]() {
        FinishFeed(slot, StreamTerminalReason::IntegrityAbort);
        return false;
    };
    while (!slot.feedStopped) {
        const bool wrap = slot.loopInfinite || slot.loopPassesRemaining > 1;
        const auto limit = wrap ? slot.loopEndFrame : media.frames;
        if (slot.nextFrame >= limit) {
            if (wrap) {
                slot.nextFrame = slot.loopStartFrame;
                if (!slot.loopInfinite) --slot.loopPassesRemaining;
                ResetPacketCursor(slot, file);
                continue;
            }
            FinishFeed(slot, StreamTerminalReason::NaturalEnd);
            return false;
        }
        if (cursor.framesServed >= cursor.maxServeFrames) return false;
        if (slot.packetOffset >= media.packetBytes) return fail();
        const auto point = std::upper_bound(media.seek.begin(), media.seek.end(), slot.packetOffset,
            [](std::uint64_t offset, const VorbisSeekPoint& entry) { return offset < entry.PacketOffset(); });
        if (point == media.seek.begin()) return fail();
        const auto index = static_cast<std::uint32_t>(point - media.seek.begin() - 1);
        const auto begin = index ? media.seek[index].PacketOffset() : 0;
        const auto end = point == media.seek.end() ? media.packetBytes : point->PacketOffset();
        if (cursor.staging->stagedChunk != index) {
            *job = {&file, index, media.seekGranularity, media.channels, end - begin};
            return true;
        }
        const auto offset = slot.packetOffset - begin;
        const auto* data = cursor.staging->window.Selected();
        const auto available = end - slot.packetOffset;
        if (available < 4) return fail();
        const auto bytes = LoadLE32(data + offset);
        if (!bytes || bytes > available - 4) return fail();
        const auto block = file.vorbis->Settings().PacketBlock(data + offset + 4, bytes);
        if (block <= 0) return fail();
        const auto decoded = slot.packetPreviousBlock ? (slot.packetPreviousBlock + block) / 4 : 0;
        const auto discard = std::min<std::uint64_t>(slot.packetDiscard, decoded);
        const auto frames = static_cast<std::uint32_t>(std::min<std::uint64_t>(decoded - discard, limit - slot.nextFrame));
        const auto recordBytes = sizeof(StreamPacketHeader) + std::uint64_t(bytes);
        const auto at = ring.packetWrite.load(std::memory_order_relaxed);
        const auto used = at - ring.packetRead.load(std::memory_order_acquire);
        if (recordBytes > ring.packetStorage.size() - used || frames > ring.WriteAvailable()) {
            const auto buffered = ring.ReadAvailable();
            if (buffered && ring.filledFrameLimit.exchange(buffered, std::memory_order_acq_rel) != buffered &&
            !ring.startPromoted.load(std::memory_order_acquire)) NotifyPreparation();
            slot.packetCapacityLimited = true;
            return false;
        }
        const StreamPacketHeader header{bytes, frames, static_cast<std::uint32_t>(discard),
            slot.packetPreviousBlock ? 0u : 1u};
        ring.CopyIn(at, &header, sizeof(header));
        ring.CopyIn(at + sizeof(header), data + offset + 4, bytes);
        ring.packetWrite.store(at + recordBytes, std::memory_order_release);
        ring.PublishWrite(frames);
        slot.packetPreviousBlock = static_cast<std::uint32_t>(block);
        slot.packetDiscard -= discard;
        slot.packetOffset += std::uint64_t(bytes) + 4;
        slot.nextFrame += frames;
        cursor.framesServed += frames;
        RecordRingWrite(slot);
    }
    return false;
}

bool StreamManager::AdvanceSlot(ServiceCursor& cursor, ChunkJob* job) {
    StreamSlot& slot = *cursor.slot;
    if (m_files[slot.fileIndex]->vorbis) return AdvancePacketSlot(cursor, job);
    if (slot.feedStopped) {
        return false;
    }
    StreamRing& ring = slot.ring;
    StreamFile& file = *m_files[slot.fileIndex];
    const std::uint32_t chunkFrames = file.chunkFrames;
    const std::uint32_t channels = ring.channelCount;
    const std::uint64_t frameCount = file.packRange->frameCount;
    const std::uint64_t chunkBytes =
        file.packRange->ChunkBytes();

    for (;;) {
        const bool wrapAtLimit =
            slot.loopInfinite || slot.loopPassesRemaining > 1;
        const std::uint64_t limit =
            wrapAtLimit ? slot.loopEndFrame : frameCount;
        if (slot.nextFrame >= limit) {
            if (wrapAtLimit) {
                // The stream thread owns loop traversal. It presents the
                // audio thread with one continuous byte stream by moving
                // the source cursor back to the loop start before any
                // end-of-data signal exists.
                slot.nextFrame = slot.loopStartFrame;
                if (!slot.loopInfinite) {
                    --slot.loopPassesRemaining;
                }
                SetPcmRefillInterval(slot, file);
                continue;
            }
            // Every real frame is in the ring; the consumer drains the
            // remainder and the source ends.
            FinishFeed(slot, StreamTerminalReason::NaturalEnd);
            return false;
        }
        if (cursor.framesServed >= cursor.maxServeFrames) return false;
        const auto chunkIndex = static_cast<std::uint32_t>(slot.nextFrame / chunkFrames);
        const auto frameInChunk = static_cast<std::uint32_t>(slot.nextFrame % chunkFrames);
        if (cursor.staging->stagedChunk != chunkIndex) {
            // Stage and verify the whole chunk before any of it becomes
            // eligible for the ring: frames the audio thread can see have
            // always passed their checksum and finite-sample validation.
            *job = {&file, chunkIndex, chunkFrames, channels, chunkBytes};
            // Preparation follows the existing chunk-by-chunk publication order.
            // Transfer to direct reads only when its last prefetched chunk was consumed.
            const bool exhausted = !slot.window.validBytes ||
                slot.nextFrame >= slot.window.offset + slot.window.validBytes / sizeof(float);
            if (ring.UsesPcmHalfRefill() && ring.startPromoted.load(std::memory_order_acquire) &&
                exhausted && frameInChunk == 0 && chunkFrames <= 16384u &&
                limit - slot.nextFrame >= chunkFrames) {
                float* planes[kMaxChannels];
                const auto contiguous = ring.ContiguousWrite(planes);
                const auto available = std::min<std::uint64_t>({contiguous,
                    cursor.maxServeFrames - cursor.framesServed, limit - slot.nextFrame, 16384u});
                const auto frames = static_cast<std::uint32_t>(available) / chunkFrames * chunkFrames;
                if (frames) {
                    if (!slot.window.storage.empty()) slot.window.Release();
                    job->directMono = planes[0];
                    job->directFrames = frames;
                }
            }
            return true;
        }
        const auto remainInChunk = chunkFrames - frameInChunk;
        const std::uint32_t remainToLimit = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(limit - slot.nextFrame, remainInChunk));
        float* dst[kMaxChannels];
        const std::uint32_t span = ring.ContiguousWrite(dst);
        if (span == 0) {
            return false; // ring full; the next pass resumes here
        }
        const std::uint32_t serveBudget =
            std::min(span, cursor.maxServeFrames - cursor.framesServed);
        const std::uint32_t n =
            std::min({serveBudget, remainInChunk, remainToLimit});
        for (std::uint32_t ch = 0; ch < channels; ++ch) {
            std::memcpy(dst[ch],
                        cursor.staging->window.Plane(ch) + frameInChunk,
                        static_cast<std::size_t>(n) * sizeof(float));
        }
        ring.PublishWrite(n);
        slot.nextFrame += n;
        cursor.framesServed += n;

        RecordRingWrite(slot);
    }
}

} // namespace harken
