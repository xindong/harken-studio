#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/media/StreamManager.h"
#include "harken/media/SmfMedia.h"
#include "harken/media/VorbisDecoder.h"
#include "harken/media/ExternalMediaFile.h"
#include "harken/media/SmfMediaRoot.h"

#include "harken/core/MediaContentRevision.h"
#include "harken/core/MonitorLifecycleSink.h"
#include "harken/core/LogRing.h"
#include "harken/core/Utf8Path.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstring>
#include <filesystem>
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
// Keep the WinSDK alias from rewriting the StreamManager method definition.
#ifdef ReplaceFile
#undef ReplaceFile
#endif
#endif

namespace harken {

namespace {

std::atomic<StreamRequestFault> g_streamRequestFault{StreamRequestFault::None};
std::atomic<bool> g_streamWorkerStallRelease{false};
std::atomic<std::uint32_t> g_streamWorkerStallEntries{0};

// How often the streaming thread wakes on its own to top rings up when
// nothing kicked it. Two milliseconds keeps worst-case refill latency far
// inside what a prebuffered ring absorbs, at negligible idle cost.
constexpr std::chrono::milliseconds kServiceInterval{2};

// Registration-time sanity bound on a file's declared sample rate: no
// real recording exceeds 1 MHz, and bounding it keeps downstream frame
// math (prebuffer spans, resample ratios) inside 64-bit headroom.
constexpr std::uint32_t kMaxSaneSampleRate = 1'000'000;


std::uint64_t RoundUpPow2(std::uint64_t v) {
    std::uint64_t p = 1;
    while (p < v) {
        p <<= 1;
    }
    return p;
}

// Mirrors the pack loader's TOC validation posture: every bound is checked
// in an order that cannot wrap.
bool ValidateStreamEntry(const StreamHeader& header,
                            const StreamTocEntry& e,
                            std::uint64_t fileBytes) {
    if (e.sampleFormat != HK_PACK_SAMPLE_FORMAT_F32_PLANAR) {
        return false;
    }
    if ((e.flags & ~HK_PACK_STREAM_FILE_KNOWN_FLAGS) != 0) {
        return false;
    }
    if (e.sampleRate == 0 || e.sampleRate > kMaxSaneSampleRate ||
        e.channelCount == 0 || e.channelCount > kMaxChannels ||
        e.frameCount == 0) {
        return false;
    }
    // chunkCount must be exactly the count the chunk grid implies; the
    // explicit field exists to be cross-checked, not trusted.
    if (e.frameCount >
        static_cast<std::uint64_t>(header.chunkFrames) * 0xffffffffull) {
        return false; // chunk index space exceeded
    }
    if (e.chunkCount == 0 ||
        e.chunkCount != hkPackStreamFileChunkCount(e.frameCount,
                                            header.chunkFrames)) {
        return false;
    }
    const std::uint64_t checksumBytes =
        static_cast<std::uint64_t>(e.chunkCount) *
        HK_PACK_STREAM_FILE_CHUNK_CHECKSUM_BYTES;
    const std::uint64_t tocEnd =
        static_cast<std::uint64_t>(header.tocOffset) +
        HK_PACK_STREAM_FILE_TOC_ENTRY_BYTES;
    if (e.chunkChecksumOffset < tocEnd ||
        e.chunkChecksumOffset > fileBytes ||
        checksumBytes > fileBytes - e.chunkChecksumOffset) {
        return false;
    }
    if (e.payloadOffset % HK_PACK_STREAM_FILE_PAYLOAD_ALIGN != 0) {
        return false;
    }
    if (e.payloadOffset < e.chunkChecksumOffset + checksumBytes) {
        return false;
    }
    // Fixed-size framing: the payload is exactly chunkCount full chunks,
    // the last one zero-padded.
    const std::uint64_t chunkBytes =
        hkPackStreamFileChunkBytes(header.chunkFrames, e.channelCount);
    if (chunkBytes == 0 ||
        e.chunkCount > UINT64_MAX / chunkBytes) {
        return false;
    }
    if (e.payloadBytes !=
        static_cast<std::uint64_t>(e.chunkCount) * chunkBytes) {
        return false;
    }
    if (e.payloadOffset > fileBytes ||
        e.payloadBytes > fileBytes - e.payloadOffset) {
        return false;
    }
    if ((e.flags & HK_PACK_MEDIA_FLAG_LOOPABLE) != 0) {
        const std::uint64_t loopEnd =
            e.loopEndFrame == 0 ? e.frameCount : e.loopEndFrame;
        if (loopEnd > e.frameCount || e.loopStartFrame >= loopEnd) {
            return false;
        }
    } else if (e.loopStartFrame != 0 || e.loopEndFrame != 0) {
        return false;
    }
    return true;
}

} // namespace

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

std::size_t StreamManager::PendingRequestCountForTest() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_requests.size() + static_cast<std::size_t>(std::count_if(
        m_sourceRequests.begin(), m_sourceRequests.end(), [](const auto& request) {
            return request && !request->discard && request->state == PreparationState::Preparing;
        }));
}

StreamManager::StreamManager(const EngineConfig& config, VorbisCodec* codec)
    : m_codec(codec),
      m_externalDecodeBudget(static_cast<std::size_t>(
          std::min<std::uint64_t>(config.maxPackDecodeStagingBytes, SIZE_MAX))),
      m_ringFrames(static_cast<std::uint32_t>(
          RoundUpPow2(config.streamRingFrames))),
      m_prebufferMs(config.prebufferMs),
      m_slotLimit(config.maxStreams == 0 ? UINT32_MAX / m_ringFrames : config.maxStreams) {
    for (auto& column : m_ringStorage) column.AlignSegments(m_ringFrames);
    if (!m_slots.ConstructThrough(config.maxStreams)) throw detail::LogicPreparationFailure{};
    for (std::uint32_t i = 0; i < m_slots.size(); ++i) {
        m_slots[i].ring.serviceWake = &m_serviceWake;
        m_slots[i].index = i;
        m_slots[i].ring.capacity = m_ringFrames;
    }
    try {
        // Source validation/cleanup cannot occupy slot prebuffer execution,
        // and neither preparation domain borrows a steady refill worker.
        const auto lanes = 2u + std::min(2u, m_slotLimit);
        for (unsigned i = 0; i < lanes; ++i) m_ioLanes.push_back(std::make_unique<IoLane>());
        for (unsigned i = 0; i < lanes; ++i)
            m_ioLanes[i]->thread = std::thread(&StreamManager::IoMain, this, i);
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
    for (auto& lane : m_ioLanes) lane->cancelled.store(true, std::memory_order_release);
    for (auto& slot : m_slots) slot.io.cancelled.store(true, std::memory_order_release);
    for (auto& request : m_sourceRequests) {
        if (!request) continue;
        request->cancelled.store(true, std::memory_order_release);
        if (request->state == PreparationState::Preparing || request->state == PreparationState::Ready) {
            request->state = PreparationState::Failed;
            if (request->ioLane < 0) request->result = VN_DEVICE_ERROR;
        }
    }
    FailQueuedRequestsLocked();
    for (auto* request : m_batch) { request->result = VN_DEVICE_ERROR; request->done = true; }
    m_batch.clear();
    PublishWorkerState(StreamWorkerState::Failed);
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

VnResult StreamManager::RegisterFile(VnSoundId soundId, const char* utf8Path) {
    return RegisterSourceAndWait(soundId, utf8Path, false);
}
VnResult StreamManager::UnregisterFile(VnSoundId soundId) {
    Request request;
    request.kind = Request::Kind::Unregister;
    request.soundId = soundId;
    return PostAndWait(request);
}
VnResult StreamManager::ReplaceFile(VnSoundId soundId, const char* utf8Path) {
    return RegisterSourceAndWait(soundId, utf8Path, true);
}

bool StreamManager::FindFile(VnSoundId soundId, StreamFacts* out) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (std::size_t i = 0; i < m_files.size(); ++i) {
        const StreamFile* file = m_files[i].get();
        if (file == nullptr || file->retiring || file->packRange ||
            file->soundId != soundId) {
            continue;
        }
        out->fileIndex = static_cast<std::uint32_t>(i);
        out->sampleRate = file->toc.sampleRate;
        out->channelCount = file->toc.channelCount;
        out->frameCount = file->toc.frameCount;
        out->contentRevision = file->contentRevision;
        out->sourceGeneration = file->sourceGeneration;
        out->flags = file->toc.flags;
        out->loopStartFrame = file->toc.loopStartFrame;
        out->loopEndFrame = file->toc.loopEndFrame;
        return true;
    }
    return false;
}

VnResult StreamManager::ResolvePackSource(
    const std::shared_ptr<const PackMediaRange>& range, StreamFacts* out,
    std::shared_ptr<const PackMediaRange>* preparationLease) {
    if (!range || !range->external) return ResolveOpenedPackSource(range, out, {});
    if (!out || !preparationLease) return VN_INVALID_ARG;

    std::shared_ptr<const PackMediaRange> opened;
    {
        std::lock_guard lock(m_mutex);
        for (std::size_t i = 0; i < m_files.size(); ++i) {
            const auto& file = m_files[i];
            if (!file || file->externalLocator != range->external) continue;
            // A retired slot may still have I/O to drain. Only a preparation,
            // pending start or active slot is entitled to reuse its generation.
            const bool pinned = file->packRange.use_count() > 1 ||
                file->pendingRefs.load(std::memory_order_relaxed) != 0;
            if (pinned || std::any_of(m_slots.begin(), m_slots.end(), [i](const StreamSlot& slot) {
                    return slot.fileIndex == i &&
                        slot.ring.state.load(std::memory_order_acquire) == StreamSlotState::Active;
                })) {
                opened = file->packRange;
                break;
            }
        }
    }
    if (!opened) {
        const auto result = range->external->Acquire(m_codec, m_externalDecodeBudget, opened);
        if (result != VN_OK) return result;
    }
    const auto result = ResolveOpenedPackSource(opened, out, range->external);
    if (result == VN_OK) *preparationLease = std::move(opened);
    return result;
}

VnResult StreamManager::ResolveOpenedPackSource(
    const std::shared_ptr<const PackMediaRange>& range, StreamFacts* out,
    const std::shared_ptr<const SmfExternalLocator>& locator) {
    if (out == nullptr || range == nullptr || range->source == nullptr ||
        range->channelCount == 0 || range->channelCount > kMaxChannels ||
        range->chunkFrames == 0 || range->chunkFrames > HK_PACK_STREAM_FILE_MAX_CHUNK_FRAMES ||
        (!range->smf && !range->vorbis && range->chunkChecksums.size() != PackMediaChunkCount(range->frameCount, range->chunkFrames)))
        return VN_INVALID_ARG;
    if (range->smf) {
        const auto& smf = *range->smf;
        if (range->source != smf.payload || range->blobOffset ||
            range->sampleRate != smf.info.sampleRate || range->channelCount != smf.info.channelCount ||
            range->frameCount != smf.info.frameCount || range->loop.startFrame != smf.info.loopStartFrame ||
            range->loop.endFrame != smf.info.loopEndFrame ||
            (smf.info.sampleFormat == HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT
                ? range->chunkFrames != HK_PACK_VORBIS_SEEK_GRAIN
                : (smf.info.sampleFormat != HK_PACK_SAMPLE_FORMAT_F32_PLANAR || range->vorbis ||
                    range->chunkFrames != smf.pcmChunkFrames)))
            return VN_INVALID_ARG;
    }
    std::unique_lock lock(m_mutex);
    if (m_shutdown || WorkerState() != StreamWorkerState::Ready) return VN_DEVICE_ERROR;
    const auto fill = [&](std::size_t index, const StreamFile& file) {
        out->fileIndex = static_cast<std::uint32_t>(index);
        out->sampleRate = file.toc.sampleRate;
        out->channelCount = file.toc.channelCount;
        out->frameCount = file.toc.frameCount;
        out->contentRevision = file.contentRevision;
        out->sourceGeneration = file.sourceGeneration;
        out->flags = file.toc.flags;
        out->loopStartFrame = file.toc.loopStartFrame;
        out->loopEndFrame = file.toc.loopEndFrame;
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
        auto vorbis = range->vorbis;
        if (!vorbis && range->smf && range->smf->info.sampleFormat == HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT) {
            if (!m_codec) return VN_CAPABILITY_UNAVAILABLE;
            if (range->smf->metadataBytes > m_externalDecodeBudget) return VN_PACK_RESIDENT_CAPACITY;
            // The logic thread may read from a user provider while preparing the first voice.
            // Leave the worker free to service other streams during this read.
            lock.unlock();
            VorbisPrepareResult status;
            vorbis = VorbisStreamMedia::PrepareSmf(*m_codec, *range->smf,
                m_externalDecodeBudget - static_cast<std::size_t>(range->smf->metadataBytes), status);
            if (!vorbis) return status == VorbisPrepareResult::OutOfMemory ? VN_PACK_RESIDENT_CAPACITY : VN_BAD_PACK;
            lock.lock();
            if (m_shutdown || WorkerState() != StreamWorkerState::Ready) return VN_DEVICE_ERROR;
            if (reuse()) return VN_OK;
        }
        if (m_lastSourceGeneration == UINT64_MAX) return VN_BACKPRESSURE;
        auto record = std::make_unique<StreamFile>();
        record->packRange = range;
        record->externalLocator = locator;
        record->planar = !range->vorbis && !range->smf;
        record->packBlobOffset = range->blobOffset;
        record->vorbis = std::move(vorbis);
        record->source = range->source;
        record->toc.sampleRate = range->sampleRate;
        record->toc.channelCount = static_cast<std::uint16_t>(range->channelCount);
        record->toc.sampleFormat = HK_PACK_SAMPLE_FORMAT_F32_PLANAR;
        record->toc.frameCount = range->frameCount;
        record->toc.chunkCount = PackMediaChunkCount(range->frameCount, range->chunkFrames);
        record->toc.flags = range->packFlags & HK_PACK_STREAM_FILE_KNOWN_FLAGS;
        record->toc.loopStartFrame = range->loop.startFrame;
        record->toc.loopEndFrame = range->loop.endFrame;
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
    out->sampleRate = file->toc.sampleRate;
    out->channelCount = file->toc.channelCount;
    out->frameCount = file->toc.frameCount;
    out->contentRevision = file->contentRevision;
    out->sourceGeneration = file->sourceGeneration;
    out->flags = file->toc.flags;
    out->loopStartFrame = file->toc.loopStartFrame;
    out->loopEndFrame = file->toc.loopEndFrame;
    return true;
}

std::uint32_t StreamManager::RetiringFileCount() const {
    return m_retiringFileCount.load(std::memory_order_relaxed);
}

bool StreamManager::HasRetiringFor(VnSoundId soundId) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const std::unique_ptr<StreamFile>& file : m_files) {
        if (file != nullptr && file->retiring &&
            file->retiredFromId == soundId) {
            return true;
        }
    }
    return false;
}

bool StreamManager::AcquirePendingRef(std::uint32_t fileIndex) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (fileIndex >= m_files.size() || m_files[fileIndex] == nullptr) {
        return false;
    }
    const auto channels = m_files[fileIndex]->toc.channelCount;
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
    for (std::uint32_t ch = 0; ch < m_files[fileIndex]->toc.channelCount; ++ch) {
        assert(m_pendingRingSlots[ch] != 0);
        --m_pendingRingSlots[ch];
    }
    m_files[fileIndex]->pendingRefs.fetch_sub(1, std::memory_order_relaxed);
}

bool StreamManager::PeekFreeSlot(std::uint32_t* outSlot) const {
    for (std::uint32_t s = 0; s < m_slots.size(); ++s) {
        if (m_slots[s].ring.state.load(std::memory_order_acquire) ==
            StreamSlotState::Free) {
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
        if (slot.ring.state.load(std::memory_order_acquire) ==
            StreamSlotState::Free) {
            ++count;
        }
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
                                     std::uint64_t* outRingToken) {
    if (outRingToken != nullptr) *outRingToken = 0;
    Request request;
    request.kind = Request::Kind::Serve;
    request.onlySlot = slot;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (slot >= m_slots.size() || fileIndex >= m_files.size() ||
            m_files[fileIndex] == nullptr ||
            !RingStorageReady(slot, m_files[fileIndex]->PcmPlaneCount()) ||
            ((loopCount != 1u) && loopStartFrame >= loopEndFrame) ||
            m_slots[slot].ring.state.load(std::memory_order_acquire) !=
                StreamSlotState::Free) {
            return VN_DEVICE_ERROR;
        }
        StreamFile& file = *m_files[fileIndex];
        file.activeStreams.fetch_add(1, std::memory_order_relaxed);
        const auto token = InitializeSlot(slot, fileIndex, file, startFrame,
                                         loopStartFrame, loopEndFrame, loopCount);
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
    if ((file.planar || (file.packRange && file.packRange->smf && !file.vorbis &&
            std::endian::native == std::endian::little)) && file.toc.channelCount == 1 &&
        file.toc.sampleRate <= 48000u && ring.capacity == 16384u && chunk != 0 &&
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

std::uint64_t StreamManager::InitializeSlot(
    std::uint32_t slot, std::uint32_t fileIndex, StreamFile& file,
    std::uint64_t startFrame, std::uint64_t loopStartFrame,
    std::uint64_t loopEndFrame, std::uint32_t loopCount) {
    StreamSlot& s = m_slots[slot];
    float* planes[kMaxChannels]{};
    for (std::uint32_t ch = 0; ch < file.PcmPlaneCount(); ++ch)
        planes[ch] = m_ringStorage[ch].TryAt(slot * m_ringFrames);
    s.ring.Wire(planes, m_ringFrames);
    if (file.vorbis) {
        const auto& media = file.vorbis->Media();
        const auto frameLimit = std::max<std::uint32_t>(m_ringFrames, media.blockLong);
        // Include the two seek segments straddling the window and a preroll packet.
        const auto segments = std::uint64_t(frameLimit) / media.seekGranularity + 3;
        const auto headers = (std::uint64_t(frameLimit) / (media.blockShort / 2) + 5) * sizeof(StreamPacketHeader);
        if (file.vorbis->maxSegmentBytes > (SIZE_MAX - headers) / segments) return 0;
        auto recordCapacity = static_cast<std::size_t>(segments * file.vorbis->maxSegmentBytes + headers);
        // A one-shot consumes consecutive segments even after an arbitrary initial seek.
        // A loop can repeat its preroll before draining the window.
        if (loopCount == 1 && segments <= VorbisStreamMedia::kMeasuredSegments)
            recordCapacity = std::min(recordCapacity, file.vorbis->MaxWindowRecordBytes());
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
    s.feedStopped = false;
    s.ring.ResetForUse(file.toc.channelCount);
    SetPcmRefillInterval(s, file);

    s.ring.sourceGeneration = file.sourceGeneration;
    s.ring.contentRevision = file.contentRevision;
    s.prebufferTargetFrames = static_cast<std::uint32_t>(std::min<std::uint64_t>(s.ring.capacity,
        std::max<std::uint64_t>(1, (static_cast<std::uint64_t>(m_prebufferMs) * file.toc.sampleRate + 999) / 1000)));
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
    const std::uint32_t nowActive =
        m_activeSlots.fetch_add(1, std::memory_order_relaxed) + 1;
    if (nowActive > m_streamHighWater) {
        m_streamHighWater = nowActive;
    }
    s.ring.state.store(StreamSlotState::Active, std::memory_order_release);
    return RingToken(slot, ringGeneration);
}

VnResult StreamManager::BeginReplacement(
    const ReplacementRequest& request, PreparedToken* out) {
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
        if (request.targetFrame > file.toc.frameCount ||
            request.loopStartFrame > request.loopEndFrame ||
            request.loopEndFrame > file.toc.frameCount ||
            (request.loopCount != 1 &&
             (request.loopStartFrame == request.loopEndFrame ||
              request.targetFrame >= request.loopEndFrame))) return VN_INVALID_ARG;
        std::uint32_t slot = 0;
        if (m_lastPreparationGeneration == UINT64_MAX ||
            FreeSlotCount() <= request.pendingSlotReservations ||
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
            request.loopStartFrame, request.loopEndFrame, request.loopCount);
        if (!ringToken) {
            file.activeStreams.fetch_sub(1, std::memory_order_relaxed);
            return VN_BACKPRESSURE;
        }
        auto& prepared = m_slots[slot];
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
    value.soundId = file.toc.soundId;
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

VnResult StreamManager::TakeReplacement(
    PreparedToken token, PreparedStream* out) noexcept {
    if (out == nullptr) return VN_INVALID_ARG;
    *out = {};
    const auto state = QueryReplacement(token);
    if (state == PreparationState::Preparing) return VN_BACKPRESSURE;
    if (state == PreparationState::Failed) return VN_DEVICE_ERROR;
    if (state != PreparationState::Ready) return VN_STALE_HANDLE;
    auto& slot = m_slots[token.slot];
    *out = {token.slot, &slot.ring, slot.preparedRingToken};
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
    std::uint64_t* outRingToken) {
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
        frameCount = file.toc.frameCount;
        if (file.contentRevision != contentRevision || targetFrame > frameCount) return VN_STALE_HANDLE;
        if (!PeekFreeSlot(&slot) ||
            !PrepareRingStorage(std::max(slot + 1u, OccupiedSlotPrefix()), file.PcmPlaneCount()))
            return VN_BACKPRESSURE;
    }
    std::uint64_t token = 0;
    const VnResult activated = ActivateSlot(
        slot, fileIndex, targetFrame, 0, frameCount, 1, &token);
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

void StreamManager::SyncServe() {
    Request request;
    request.kind = Request::Kind::Serve;
    (void)PostAndWait(request);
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
        if (StreamRequestFaultForTests() == StreamRequestFault::Enqueue) {
            throw std::bad_alloc{};
        }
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

std::chrono::milliseconds StreamManager::ServiceWaitInterval() const noexcept {
    bool buffered = false;
    for (const auto& slot : m_slots) {
        if (slot.ring.state.load(std::memory_order_acquire) != StreamSlotState::Active)
            continue;
        buffered = buffered || !slot.feedStopped;
        if (!slot.feedStopped && (!slot.ring.startPromoted.load(std::memory_order_acquire) ||
            slot.ioLane >= 0 ||
            slot.ring.ReadAvailable() <= slot.ring.capacity / 2u))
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
        if (StreamRequestFaultForTests() == StreamRequestFault::WorkerStartup) throw std::bad_alloc{};
        PublishWorkerState(StreamWorkerState::Ready);
        for (;;) {
            if (StreamRequestFaultForTests() == StreamRequestFault::WorkerLoop) throw std::bad_alloc{};
            const auto interval = ServiceWaitInterval();
            lock.unlock();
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
            if (StreamRequestFaultForTests() == StreamRequestFault::WorkerStall) {
                lock.unlock();
                g_streamWorkerStallEntries.fetch_add(1, std::memory_order_acq_rel);
                for (int spin = 0; spin < 2000 &&
                     !g_streamWorkerStallRelease.load(std::memory_order_acquire); ++spin)
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                lock.lock();
                if (m_shutdown) continue;
            }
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
    while (count != 0 && m_slots[count - 1u].ring.state.load(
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

VnResult StreamManager::BeginExternalSource(SourceRequest& request, StreamReadCancellation cancel) {
    auto& record = *request.candidate;
    PackTocEntry media;
    const auto result = ReadExternalMediaHeader(*record.source, request.soundId, media, cancel);
    if (result != VN_OK) return result;
    record.packBlobOffset = media.blobOffset;
    auto& toc = record.toc;
    toc.soundId = media.soundId;
    toc.sampleRate = media.sampleRate;
    toc.channelCount = media.channelCount;
    toc.sampleFormat = media.sampleFormat;
    toc.frameCount = media.frameCount;
    toc.flags = media.flags & HK_PACK_STREAM_FILE_KNOWN_FLAGS;
    toc.loopStartFrame = media.loopStartFrame;
    toc.loopEndFrame = media.loopEndFrame;
    toc.payloadBytes = media.blobBytes;
    if (media.sampleFormat == HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT) {
        if (!m_codec) return VN_CAPABILITY_UNAVAILABLE;
        if (!m_externalSettings) m_externalSettings = std::make_unique<VorbisSettingsCache>(
            m_externalDecodeBudget < EngineConfig::kDefaultPackDecodeStagingBytes);
        VorbisPrepareResult status;
        auto encoded = VorbisStreamMedia::PrepareWithSettings(*m_codec, *m_externalSettings, *record.source,
            media.blobOffset, media.blobBytes, media.blobChecksum, m_externalDecodeBudget, status, cancel);
        if (!encoded) return status == VorbisPrepareResult::OutOfMemory ? VN_BACKPRESSURE : VN_BAD_STREAM_FILE;
        const auto& bitstream = encoded->Media();
        if (bitstream.frames != media.frameCount || bitstream.channels != media.channelCount ||
            bitstream.sampleRate != media.sampleRate || bitstream.loopStart != media.loopStartFrame ||
            bitstream.loopEnd != media.loopEndFrame) return VN_BAD_STREAM_FILE;
        record.chunkFrames = bitstream.seekGranularity;
        record.contentRevision = bitstream.revision;
        request.metadataBytes.store(sizeof(StreamFile) + encoded->MetadataBytes(), std::memory_order_release);
        record.vorbis = std::move(encoded);
        request.phase = 3;
        return VN_OK;
    }

    record.planar = true;
    record.chunkFrames = kPackMediaRangeChunkFrames;
    toc.chunkCount = PackMediaChunkCount(media.frameCount, record.chunkFrames);
    if (!toc.chunkCount) return VN_BAD_STREAM_FILE;
    const auto tableBytes = std::uint64_t(toc.chunkCount) * sizeof(std::uint64_t);
    const auto stageSamples = std::size_t(media.channelCount) * record.chunkFrames;
    if (tableBytes + stageSamples * sizeof(float) > m_externalDecodeBudget) return VN_BACKPRESSURE;
    auto pcm = std::make_unique<SourceRequest::ExternalPcmValidation>();
    if (!pcm->chunks.Begin(media.frameCount, media.channelCount, record.chunkFrames)) return VN_BAD_STREAM_FILE;
    pcm->expectedChecksum = media.blobChecksum;
    pcm->staging.resize(stageSamples);
    request.checksum = HK_PACK_FNV1A64_OFFSET_BASIS;
    request.metadataBytes.store(sizeof(StreamFile) + tableBytes + stageSamples * sizeof(float),
                                std::memory_order_release);
    request.pcm = std::move(pcm);
    return VN_OK;
}

VnResult StreamManager::ValidateExternalPcmSlice(SourceRequest& request, StreamReadCancellation cancel) {
    auto& record = *request.candidate;
    auto& pcm = *request.pcm;
    const auto& toc = record.toc;
    const MediaPcmContentRevisionInputV1 identity{toc.sampleRate, toc.channelCount, toc.frameCount,
        nullptr, 1, toc.loopStartFrame, toc.loopEndFrame};
    if (pcm.position < toc.payloadBytes) {
        // The whole-file checksum covers physical channel order. Record evidence per padded chunk
        // during that pass so the second pass cannot accept bytes changed in between.
        auto* bytes = reinterpret_cast<std::uint8_t*>(pcm.staging.data());
        const auto size = static_cast<std::size_t>(std::min<std::uint64_t>(
            pcm.staging.size() * sizeof(float), toc.payloadBytes - pcm.position));
        if (ReadStreamBytes(*record.source, record.packBlobOffset + pcm.position, bytes, size, cancel)
                != StreamReadStatus::Ok) return VN_BAD_STREAM_FILE;
        request.checksum = Fnv1a64(bytes, size, request.checksum);
        pcm.chunks.Add(bytes, size);
        pcm.position += size;
        if (pcm.position == toc.payloadBytes) {
            if (request.checksum != pcm.expectedChecksum || !pcm.chunks.Complete()) return VN_BAD_STREAM_FILE;
            record.chunkChecksums = pcm.chunks.Take();
            request.revision = detail::BeginMediaPcmRevisionV1(identity);
        }
        return VN_OK;
    }

    const auto chunk = request.checksumsRead;
    const auto frames = record.chunkFrames;
    if (ReadPlanarMediaChunk(*record.source, record.packBlobOffset, toc.frameCount, toc.channelCount,
            frames, chunk, pcm.staging.data(), cancel) != StreamReadStatus::Ok ||
        Fnv1a64(pcm.staging.data(), pcm.staging.size() * sizeof(float)) != record.chunkChecksums[chunk])
        return VN_BAD_STREAM_FILE;
    record.chunkChecksums[chunk] = PackPcmChunkFingerprint(pcm.staging.data(), pcm.staging.size());
    const auto valid = hkPackStreamFileChunkValidFrames(chunk, frames, toc.frameCount);
    for (std::uint32_t frame = 0; frame < valid; ++frame) {
        for (std::uint32_t ch = 0; ch < toc.channelCount; ++ch) {
            std::uint32_t bits;
            if (!detail::ReadMediaPcmRevisionBitsV1(pcm.staging.data() + ch * frames, frame, &bits))
                return VN_BAD_STREAM_FILE;
            request.revision->AddU32(bits);
        }
    }
    if (++request.checksumsRead == toc.chunkCount) {
        record.contentRevision = detail::FinishMediaPcmRevisionV1(*request.revision, identity);
        request.pcm.reset();
        request.metadataBytes.store(sizeof(StreamFile) + record.chunkChecksums.capacity() * sizeof(std::uint64_t),
                                    std::memory_order_release);
        request.phase = 3;
    }
    return VN_OK;
}

void StreamManager::ValidateSourceSlice(SourceRequest& request) {
    auto& record = *request.candidate;
    const StreamReadCancellation cancel{&request.cancelled};
    if (cancel.IsCancelled()) return;
    if (request.pcm) {
        request.result = ValidateExternalPcmSlice(request, cancel);
        return;
    }
    if (request.phase == 0) {
        if (!record.source) record.source = OpenStreamByteSource(request.path.c_str());
        if (!record.source) { request.result = VN_BAD_STREAM_FILE; return; }
        std::array<std::uint8_t, HK_PACK_STREAM_FILE_HEADER_BYTES> bytes{};
        if (ReadStreamBytes(*record.source, 0, bytes.data(), bytes.size(), cancel) != StreamReadStatus::Ok) {
            request.result = VN_BAD_STREAM_FILE; return;
        }
        if (IsExternalMediaFile(bytes.data(), bytes.size())) {
            request.result = BeginExternalSource(request, cancel);
            return;
        }
        if (!ParseStreamHeader(bytes.data(), &request.header)) {
            request.result = VN_BAD_STREAM_FILE; return;
        }
        const auto& header = request.header;
        const auto length = record.source->ByteCount();
        if (header.formatVersion != HK_PACK_STREAM_FILE_FORMAT_VERSION || header.headerBytes != HK_PACK_STREAM_FILE_HEADER_BYTES ||
            header.fileBytes != length || header.entryCount != HK_PACK_STREAM_FILE_ENTRY_COUNT ||
            header.chunkFrames == 0 || header.chunkFrames > HK_PACK_STREAM_FILE_MAX_CHUNK_FRAMES ||
            header.tocOffset < header.headerBytes || header.tocOffset > length ||
            HK_PACK_STREAM_FILE_TOC_ENTRY_BYTES > length - header.tocOffset) {
            request.result = VN_BAD_STREAM_FILE; return;
        }
        request.phase = 1;
        return;
    }
    if (request.phase == 1) {
        std::array<std::uint8_t, HK_PACK_STREAM_FILE_TOC_ENTRY_BYTES> bytes{};
        if (ReadStreamBytes(*record.source, request.header.tocOffset, bytes.data(), bytes.size(), cancel)
            != StreamReadStatus::Ok) { request.result = VN_BAD_STREAM_FILE; return; }
        record.toc = ParseStreamTocEntry(bytes.data());
        const auto& entry = record.toc;
        const std::uint64_t checksumBytes = static_cast<std::uint64_t>(entry.chunkCount) * sizeof(std::uint64_t);
        if (!ValidateStreamEntry(request.header, entry, record.source->ByteCount()) ||
            entry.soundId != request.soundId || checksumBytes > SIZE_MAX) {
            request.result = VN_BAD_STREAM_FILE; return;
        }
        record.chunkFrames = request.header.chunkFrames;
        record.chunkChecksums.resize(entry.chunkCount);
        request.metadataBytes.store(sizeof(StreamFile) +
            static_cast<std::uint64_t>(record.chunkChecksums.capacity()) * sizeof(std::uint64_t),
            std::memory_order_release);
        request.checksum = Fnv1a64(bytes.data(), bytes.size());
        request.semantic = {entry.sampleRate, entry.channelCount, entry.frameCount, entry.sampleFormat,
            request.header.formatVersion, record.chunkFrames, entry.chunkCount,
            (entry.flags & HK_PACK_MEDIA_FLAG_LOOPABLE) != 0 ? entry.loopStartFrame : 0,
            (entry.flags & HK_PACK_MEDIA_FLAG_LOOPABLE) != 0
                ? (entry.loopEndFrame == 0 ? entry.frameCount : entry.loopEndFrame) : 0};
        request.revision = BeginMediaStreamContentRevisionV1(request.semantic);
        request.phase = 2;
        return;
    }
    // Only scratch is bounded by the work quantum; the final table is charged
    // to the actual source metadata and may contain any validated chunk count.
    std::array<std::uint8_t, 64 * 1024> bytes{};
    const auto count = std::min<std::uint32_t>(record.toc.chunkCount - request.checksumsRead,
        static_cast<std::uint32_t>(bytes.size() / HK_PACK_STREAM_FILE_CHUNK_CHECKSUM_BYTES));
    const auto size = static_cast<std::size_t>(count) * HK_PACK_STREAM_FILE_CHUNK_CHECKSUM_BYTES;
    const auto offset = record.toc.chunkChecksumOffset +
        static_cast<std::uint64_t>(request.checksumsRead) * HK_PACK_STREAM_FILE_CHUNK_CHECKSUM_BYTES;
    if (ReadStreamBytes(*record.source, offset, bytes.data(), size, cancel) != StreamReadStatus::Ok) {
        request.result = VN_BAD_STREAM_FILE; return;
    }
    request.checksum = Fnv1a64(bytes.data(), size, request.checksum);
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto checksum = LoadLE64(bytes.data() + i * HK_PACK_STREAM_FILE_CHUNK_CHECKSUM_BYTES);
        record.chunkChecksums[request.checksumsRead + i] = checksum;
        request.revision->AddU64(checksum);
    }
    request.checksumsRead += count;
    if (request.checksumsRead == record.toc.chunkCount) {
        if (request.checksum != request.header.tocChecksum) { request.result = VN_BAD_STREAM_FILE; return; }
        record.contentRevision = FinishMediaStreamContentRevisionV1(*request.revision, request.semantic);
        request.phase = 3;
    }
}

void StreamManager::CloseDrainedRetiringFiles() {
    for (std::unique_ptr<StreamFile>& file : m_files) {
        if (file != nullptr && (file->retiring || file->packRange.use_count() == 1) &&
            file->activeStreams.load(std::memory_order_relaxed) == 0 &&
            file->pendingRefs.load(std::memory_order_relaxed) == 0) {
            QueueCleanup(std::move(file));
        }
    }
}

void StreamManager::HandleUnregister(Request& request) {
    for (std::unique_ptr<StreamFile>& file : m_files) {
        if (file == nullptr || file->retiring || file->packRange ||
            file->soundId != request.soundId) {
            continue;
        }
        if (file->activeStreams.load(std::memory_order_relaxed) != 0 ||
            file->pendingRefs.load(std::memory_order_relaxed) != 0) {
            request.result = VN_IN_USE;
            return;
        }
        QueueCleanup(std::move(file));
        request.result = VN_OK;
        return;
    }
    request.result = VN_UNKNOWN_ID;
}

void StreamManager::DetachRetiredSlots() {
    for (StreamSlot& slot : m_slots) {
        if (slot.ring.state.load(std::memory_order_acquire) !=
            StreamSlotState::Retired) {
            continue;
        }
        if (slot.ioLane >= 0) {
            if (slot.ioLane == kPreparationIoLane)
                m_ioLanes[kPreparationIoLane]->cancelled.store(true, std::memory_order_release);
            else slot.io.cancelled.store(true, std::memory_order_release);
            continue;
        }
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
    }
}

#if HARKEN_ENGINE_DEV
namespace {
// A stack adapter measures the actual provider boundary, including planar and
// short-read retries. It owns no source and changes neither bytes nor outcomes.
class ObservedStreamRead final : public StreamByteSource {
public:
    ObservedStreamRead(const StreamByteSource& source, VnMonitorStreamFactV1& facts)
        : source_(source), facts_(facts) {}
    std::uint64_t ByteCount() const noexcept override { return source_.ByteCount(); }
    StreamReadResult ReadAt(std::uint64_t offset, void* destination, std::size_t bytes,
        StreamReadCancellation cancellation) const override {
        const auto begin = LogTimestampNs();
        if (facts_.readCalls == 0) facts_.readBeginNs = begin;
        ++facts_.readCalls;
        facts_.readOffset = offset;
        facts_.readRequestedBytes = bytes;
        facts_.lastReadBytes = 0;
        try {
            const auto result = source_.ReadAt(offset, destination, bytes, cancellation);
            facts_.readEndNs = LogTimestampNs();
            facts_.readCostNs += facts_.readEndNs - begin;
            facts_.lastReadBytes = result.bytes;
            facts_.readBytes += result.bytes;
            facts_.readStatus = result.status == StreamReadStatus::Cancelled ? 5u :
                result.status != StreamReadStatus::Ok || result.bytes == 0 || result.bytes > bytes ? 2u : 1u;
            return result;
        } catch (...) {
            facts_.readEndNs = LogTimestampNs();
            facts_.readCostNs += facts_.readEndNs - begin;
            facts_.readStatus = 4;
            throw;
        }
    }
private:
    const StreamByteSource& source_;
    VnMonitorStreamFactV1& facts_;
};
} // namespace

bool StreamManager::RunChunkJob(ChunkJob& job, ReadWindow& window, VnMonitorStreamFactV1& facts) {
    facts = {};
    ObservedStreamRead source(*job.file->source, facts);
    if (job.directMono) {
        StreamReadStatus readStatus = StreamReadStatus::Ok;
        const auto ok = ReadDirectMono(job, source, readStatus);
        if (!ok) {
            if (job.cancellation.IsCancelled() || readStatus == StreamReadStatus::Cancelled) facts.readStatus = 5;
            else facts.readStatus = readStatus == StreamReadStatus::Ok ? 3u : 2u;
        }
        return ok;
    }
    if (!ReadChunk(job, window, source)) {
        if (job.cancellation.IsCancelled()) facts.readStatus = 5;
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
    value.sourceFrameEnd = std::min(value.sourceFrameBegin + checked, job.file->toc.frameCount);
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
    return hkPackStreamFileChunkOffset(file->toc.payloadOffset, chunkIndex, chunkBytes);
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
        const auto total = job.file->toc.frameCount;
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
    if (job.file->vorbis && job.file->packRange && job.file->packRange->smf &&
        window.validBytes - (offset - window.offset) - job.chunkBytes < job.file->vorbis->SmfLookaheadBytes(job.chunkIndex))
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
        // The SMF source already verified all bytes read directly into the unpublished ring reservation.
        if (file.packRange && file.packRange->smf) {
            if (!AllSamplesFinite(samples, job.chunkFrames)) return false;
        } else if (!MatchesFinitePackPcmChunk(samples, job.chunkFrames,
                       file.Checksums()[job.chunkIndex + at / job.chunkFrames])) return false;
        job.verifiedFrames += job.chunkFrames;
    }
    return true;
}

bool StreamManager::ReadChunk(const ChunkJob& job, ReadWindow& window, const StreamByteSource& source) {
    const auto required = static_cast<std::size_t>(job.chunkBytes);
    if (job.cancellation.IsCancelled()) return false;
    if (job.file->packRange && job.file->packRange->smf && !job.file->vorbis) {
        window.validBytes = window.selectedOffset = 0;
        window.planeStride = job.chunkFrames;
        return window.Resize(required) &&
            ReadSmfPcmChunk(*job.file->packRange->smf, job.chunkIndex, window.storage, job.cancellation) == VN_OK;
    }
    if (job.file->packRange && job.file->packRange->smf && job.file->vorbis) {
        // The verified source reads whole SMF blocks. Keep those bytes for all
        // segments within this playback window, including the next warmup header.
        const auto offset = job.WindowOffset();
        const auto length = source.ByteCount();
        if (offset > length || required > length - offset) return false;
        const auto end = offset + required;
        if (SelectWindowChunk(job, window)) return true;
        const auto lookahead = job.file->vorbis->SmfLookaheadBytes(job.chunkIndex);
        if (lookahead > length - end) return false;
        const auto needed = end + lookahead;
        constexpr auto block = HK_SMF_CHECK_BLOCK_BYTES;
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
        const auto total = job.file->toc.frameCount;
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
    if (file.packRange && file.packRange->smf) {
        if (!file.vorbis) return true;
        const auto available = window.validBytes ? window.validBytes - window.selectedOffset : bytes;
        return file.vorbis->ValidateSmfSegment(job.chunkIndex, window.Selected(), available);
    }
    if (file.vorbis)
        return PackStreamSegmentFingerprint(window.Selected(), bytes) == file.vorbis->Media().segmentChecksums[job.chunkIndex];
    const auto expected = file.Checksums()[job.chunkIndex];
    if (file.planar) {
        const auto data = std::span<const float>(window.storage).subspan(window.selectedOffset / sizeof(float));
        if (!MatchesPackPcmWindow(data, job.chunkFrames, job.channels, window.planeStride, expected)) return false;
    } else if (Fnv1a64(window.Selected(), bytes) != expected) {
        return false;
    }
    // A valid checksum does not make NaN/Infinity safe for persistent DSP.
    // Check every real sample before publishing any of this chunk; unused
    // final-chunk padding is checksummed above but is never sent to the ring.
    const std::uint32_t validFrames = hkPackStreamFileChunkValidFrames(
        job.chunkIndex, job.chunkFrames, file.toc.frameCount);
    for (std::uint32_t ch = 0; ch < job.channels; ++ch) {
        if (!AllSamplesFinite(window.Plane(ch), validFrames)) return false;
    }
    return true;
}

StreamManager::ServiceCursor StreamManager::BeginSlotService(StreamSlot& slot) const {
    const auto limit = m_maxServeFramesForTest.load(std::memory_order_relaxed);
    const auto available = slot.ring.WriteAvailable();
    return {&slot, limit == 0 ? available : std::min(available, limit), 0, false};
}

void StreamManager::RecordRingHighWater(const StreamRing& ring) noexcept {
    const auto occupancy = ring.ReadAvailable();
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
            RecordRingHighWater(slot.ring);
        }
        if (valid) {
            if (!slot.loopInfinite && slot.loopPassesRemaining <= 1 && slot.nextFrame == job.file->toc.frameCount) {
                slot.ring.MarkEndOfData(StreamTerminalReason::NaturalEnd);
                slot.feedStopped = true;
            }
            return;
        }
    }
    if (valid) {
        slot.stagedChunk = job.chunkIndex;
    } else {
        // Already published material was verified and drains normally.
        slot.ring.MarkEndOfData(StreamTerminalReason::IntegrityAbort);
        slot.feedStopped = true;
    }
}

void StreamManager::ResetPacketCursor(StreamSlot& slot, const StreamFile& file) {
    const auto& media = file.vorbis->Media();
    if (file.packRange && file.packRange->smf) {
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
        ring.MarkEndOfData(StreamTerminalReason::IntegrityAbort);
        slot.feedStopped = true;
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
            ring.MarkEndOfData(StreamTerminalReason::NaturalEnd);
            slot.feedStopped = true;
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
        if (slot.stagedChunk != index) {
            *job = {&file, index, media.seekGranularity, media.channels, end - begin};
            return true;
        }
        const auto offset = slot.packetOffset - begin;
        const auto* data = slot.window.Selected();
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
            if (buffered) ring.filledFrameLimit.store(buffered, std::memory_order_release);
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
        RecordRingHighWater(ring);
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
    const std::uint64_t frameCount = file.toc.frameCount;
    const std::uint64_t chunkBytes =
        hkPackStreamFileChunkBytes(chunkFrames, file.toc.channelCount);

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
            ring.MarkEndOfData(StreamTerminalReason::NaturalEnd);
            slot.feedStopped = true;
            return false;
        }
        if (cursor.framesServed >= cursor.maxServeFrames) return false;
        const HkPackStreamFileSeek seek =
            hkPackStreamFileSeekToFrame(slot.nextFrame, chunkFrames);
        if (slot.stagedChunk != seek.chunkIndex) {
            // Stage and verify the whole chunk before any of it becomes
            // eligible for the ring: frames the audio thread can see have
            // always passed their checksum and finite-sample validation.
            *job = {&file, seek.chunkIndex, chunkFrames, channels, chunkBytes};
            // Preparation follows the existing chunk-by-chunk publication order.
            // Transfer to direct reads only when its last prefetched chunk was consumed.
            const bool exhausted = !slot.window.validBytes ||
                slot.nextFrame >= slot.window.offset + slot.window.validBytes / sizeof(float);
            if (ring.UsesPcmHalfRefill() && ring.startPromoted.load(std::memory_order_acquire) &&
                exhausted && seek.frameInChunk == 0 && chunkFrames <= 16384u &&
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
        const std::uint32_t valid = hkPackStreamFileChunkValidFrames(
            seek.chunkIndex, chunkFrames, frameCount);
        const std::uint32_t remainInChunk = valid - seek.frameInChunk;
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
                        slot.window.Plane(ch) + seek.frameInChunk,
                        static_cast<std::size_t>(n) * sizeof(float));
        }
        ring.PublishWrite(n);
        slot.nextFrame += n;
        cursor.framesServed += n;

        RecordRingHighWater(ring);
    }
}

} // namespace harken
