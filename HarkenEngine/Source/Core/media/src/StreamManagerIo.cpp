#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/media/StreamManager.h"
#include "harken/media/VorbisDecoder.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <new>

namespace harken {
namespace {
std::atomic<std::uint64_t> g_sourceRequestIdentity{0};
std::uint64_t NextSourceRequestIdentity() noexcept {
    auto previous = g_sourceRequestIdentity.load(std::memory_order_relaxed);
    while (previous != UINT64_MAX) {
        if (g_sourceRequestIdentity.compare_exchange_weak(previous, previous + 1,
                std::memory_order_relaxed)) return previous + 1;
    }
    return 0;
}
constexpr auto kIoPoll = std::chrono::milliseconds(2);
}

VnResult StreamManager::BeginSource(VnSoundId id,
    std::shared_ptr<const StreamByteSource> source, bool replace,
    std::uint64_t expected, SourceToken* out) {
    if (!source) return VN_INVALID_ARG;
    return BeginSourceImpl(id, std::move(source), nullptr, replace, expected, out);
}

VnResult StreamManager::BeginFileSource(VnSoundId id, const char* path,
    bool replace, std::uint64_t expected, SourceToken* out) {
    if (path == nullptr) return VN_INVALID_ARG;
    return BeginSourceImpl(id, {}, path, replace, expected, out);
}

VnResult StreamManager::BeginSourceImpl(VnSoundId id,
    std::shared_ptr<const StreamByteSource> source, const char* path,
    bool replace, std::uint64_t expected, SourceToken* out) {
    if (out == nullptr) return VN_INVALID_ARG;
    *out = {};
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_shutdown || WorkerState() != StreamWorkerState::Ready) return VN_DEVICE_ERROR;
    for (const auto& pending : m_sourceRequests)
        if (pending && !pending->discard && pending->soundId == id) return VN_IN_USE;
    StreamFile* current = nullptr;
    for (const auto& file : m_files) {
        if (!file || file->packRange) continue;
        if (!file->retiring && file->soundId == id) current = file.get();
        if (replace && file->retiring && file->retiredFromId == id) return VN_IN_USE;
    }
    if (!replace && current) return VN_IN_USE;
    if (replace && !current) return VN_UNKNOWN_ID;
    if (replace && expected != current->sourceGeneration) return VN_STALE_HANDLE;
    try {
        if (StreamRequestFaultForTests() == StreamRequestFault::Enqueue) return VN_BAD_STREAM_FILE;
        auto pending = std::make_unique<SourceRequest>();
        pending->candidate = std::make_unique<StreamFile>();
        pending->soundId = id;
        pending->candidate->soundId = id;
        pending->replace = replace;
        pending->expectedOldGeneration = expected;
        if (path) pending->path = path;
        auto position = std::find_if(m_sourceRequests.begin(), m_sourceRequests.end(),
                                    [](const auto& item) { return !item; });
        if (position == m_sourceRequests.end()) {
            m_sourceRequests.emplace_back();
            position = m_sourceRequests.end() - 1;
        }
        pending->generation = NextSourceRequestIdentity();
        if (pending->generation == 0) return VN_BACKPRESSURE;
        // No potentially failing operation follows this ownership transfer.
        pending->candidate->source = std::move(source);
        out->value = pending->generation;
        *position = std::move(pending);
        m_serviceWake.Signal();
        return VN_OK;
    } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::StreamStorage); return VN_BACKPRESSURE; }
}

StreamManager::PreparationState StreamManager::QuerySource(SourceToken token, VnResult* error,
    VnSoundId* soundId, bool* replace) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (error) *error = VN_STALE_HANDLE;
    for (const auto& request : m_sourceRequests) {
        if (!request || request->generation != token.value) continue;
        if (soundId) *soundId = request->soundId;
        if (replace) *replace = request->replace;
        if (error) *error = WorkerState() == StreamWorkerState::Failed ? VN_DEVICE_ERROR
            : (request->ioLane < 0 ? request->result : VN_OK);
        return request->state;
    }
    return PreparationState::Invalid;
}

bool StreamManager::HasPendingSource(VnSoundId id) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return std::any_of(m_sourceRequests.begin(), m_sourceRequests.end(), [&](const auto& request) {
        return request && !request->discard && request->soundId == id;
    });
}

std::uint64_t StreamManager::SourcePreparationBytes() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::uint64_t bytes = m_sourceRequests.capacity() * sizeof(std::unique_ptr<SourceRequest>);
    for (const auto& request : m_sourceRequests) {
        if (!request) continue;
        bytes += sizeof(SourceRequest) + request->path.capacity();
        bytes += request->metadataBytes.load(std::memory_order_acquire);
    }
    return bytes;
}

bool StreamManager::CancelSource(SourceToken token) {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& request : m_sourceRequests) {
        if (!request || request->generation != token.value || request->discard) continue;
        request->discard = true;
        request->state = PreparationState::Cancelled;
        request->cancelled.store(true, std::memory_order_release);
        m_serviceWake.Signal();
        return true;
    }
    return false;
}

VnResult StreamManager::TakeSource(SourceToken token, StreamFacts* out, VnResult authority) {
    if (out) *out = {};
    std::lock_guard<std::mutex> lock(m_mutex);
    if (WorkerState() != StreamWorkerState::Ready || m_shutdown) return VN_DEVICE_ERROR;
    for (auto& request : m_sourceRequests) {
        if (!request || request->generation != token.value) continue;
        if (request->state == PreparationState::Preparing) return VN_BACKPRESSURE;
        if (request->state == PreparationState::Failed) return request->result;
        if (request->state != PreparationState::Ready) return VN_STALE_HANDLE;
        VnResult refusal = VN_OK;
        bool retryable = false;
        StreamFile* previous = nullptr;
        for (auto& file : m_files) {
            if (!file || file->packRange) continue;
            if (!file->retiring && file->soundId == request->soundId) previous = file.get();
            if (request->replace && file->retiring && file->retiredFromId == request->soundId) {
                refusal = VN_IN_USE;
                retryable = true;
            }
        }
        if (WorkerState() != StreamWorkerState::Ready || m_shutdown) refusal = VN_DEVICE_ERROR;
        else if (request->replace && (!previous || previous->sourceGeneration != request->expectedOldGeneration))
            refusal = VN_STALE_HANDLE;
        else if (!request->replace && previous) refusal = VN_IN_USE;
        else if (m_lastSourceGeneration == UINT64_MAX) refusal = VN_BACKPRESSURE;
        if (authority != VN_OK) { refusal = authority; retryable = false; }
        if (refusal == VN_OK) {
            try {
                if (request->candidate->vorbis && !m_codec->PrepareWorkspaces()) return VN_BACKPRESSURE;
                auto empty = std::find_if(m_files.begin(), m_files.end(), [](const auto& file) { return !file; });
                if (empty == m_files.end()) {
                    if (m_files.size() == UINT32_MAX) throw std::bad_alloc{};
                    m_files.emplace_back();
                    empty = m_files.end() - 1;
                }
                auto& record = *request->candidate;
                record.sourceGeneration = ++m_lastSourceGeneration;
                if (previous) {
                    previous->retiring = true;
                    m_retiringFileCount.fetch_add(1, std::memory_order_relaxed);
                    previous->retiredFromId = previous->soundId;
                    previous->soundId = {};
                }
                if (out) {
                    out->fileIndex = static_cast<std::uint32_t>(empty - m_files.begin());
                    out->sourceGeneration = record.sourceGeneration;
                    out->contentRevision = record.contentRevision;
                    out->sampleRate = record.toc.sampleRate;
                    out->channelCount = record.toc.channelCount;
                    out->frameCount = record.toc.frameCount;
                    out->flags = record.toc.flags;
                    out->loopStartFrame = record.toc.loopStartFrame;
                    out->loopEndFrame = record.toc.loopEndFrame;
                }
                *empty = std::move(request->candidate);
                request.reset();
                m_serviceWake.Signal();
                return VN_OK;
            } catch (const std::bad_alloc&) { refusal = VN_BACKPRESSURE; }
        }
        if (refusal == VN_BACKPRESSURE || (retryable && refusal == VN_IN_USE)) return refusal;
        request->state = PreparationState::Failed;
        request->result = refusal;
        return refusal;
    }
    return VN_STALE_HANDLE;
}

VnResult StreamManager::RegisterSourceAndWait(VnSoundId id, const char* path, bool replace) {
    StreamFacts current;
    if (replace && !FindFile(id, &current))
        return WorkerState() == StreamWorkerState::Ready ? VN_UNKNOWN_ID : VN_DEVICE_ERROR;
    SourceToken token;
    const auto accepted = BeginFileSource(id, path, replace, current.sourceGeneration, &token);
    if (accepted != VN_OK) return accepted;
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        for (;;) {
            bool preparing = false;
            for (const auto& request : m_sourceRequests)
                if (request && request->generation == token.value)
                    preparing = request->state == PreparationState::Preparing;
            if (!preparing || WorkerState() != StreamWorkerState::Ready || m_shutdown) break;
            m_done.wait_for(lock, kIoPoll);
        }
    }
    const auto result = WorkerState() == StreamWorkerState::Ready ? TakeSource(token) : VN_DEVICE_ERROR;
    if (result != VN_OK) CancelSource(token);
    return result;
}

void StreamManager::QueueCleanup(std::unique_ptr<StreamFile> file) noexcept {
    if (!file) return;
    if (file->retiring) m_retiringFileCount.fetch_sub(1, std::memory_order_relaxed);
    file->nextCleanup = std::move(m_cleanup);
    m_cleanup = std::move(file);
}

bool StreamManager::AdoptByteSource(std::shared_ptr<const StreamByteSource> source) noexcept {
    if (!source) return true;
    try {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& held : m_adoptedSources)
            if (held == source) return true;
        m_adoptedSources.push_back(std::move(source));
        return true;
    } catch (...) { return false; }
}

void StreamManager::QueueDrainedAdoptedSources() noexcept {
    // Only this list can hand out new references to a source it alone holds,
    // and it never does, so a count of one is final.
    bool queued = false;
    for (auto& source : m_adoptedSources) {
        if (source.use_count() != 1) continue;
        try {
            auto file = std::make_unique<StreamFile>();
            file->source = std::move(source);
            QueueCleanup(std::move(file));
            queued = true;
        } catch (...) { break; }
    }
    if (queued) std::erase(m_adoptedSources, nullptr);
}

void StreamManager::DrainCleanupAfterStop() noexcept {
    // All other lanes and the manager have joined before this final owner runs.
    decltype(m_adoptedSources) adopted;
    decltype(m_files) files;
    decltype(m_sourceRequests) requests;
    std::unique_ptr<StreamFile> cleanup;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        adopted.swap(m_adoptedSources);
        files.swap(m_files);
        m_retiringFileCount.store(0, std::memory_order_relaxed);
        requests.swap(m_sourceRequests);
        cleanup = std::move(m_cleanup);
    }
    while (cleanup) {
        auto file = std::move(cleanup);
        cleanup = std::move(file->nextCleanup);
    }
    // Pack media ranges in the registry still reference these sources and are
    // destroyed later on the control thread. Every reader has joined, so the
    // lease goes back here, on this I/O thread, exactly once.
    for (const auto& source : adopted) source->ReleaseLease();
}

void StreamManager::StopIo() noexcept {
    for (auto& lane : m_ioLanes) lane->cancelled.store(true, std::memory_order_release);
    for (auto& slot : m_slots) slot.io.cancelled.store(true, std::memory_order_release);
    for (auto& request : m_sourceRequests)
        if (request) request->cancelled.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(m_ioMutex);
        m_ioStop.store(true, std::memory_order_release);
    }
    m_ioWake.notify_all();
    m_steadyWake.notify_all();
    for (std::size_t i = 1; i < m_ioLanes.size(); ++i)
        if (m_ioLanes[i]->thread.joinable()) m_ioLanes[i]->thread.join();
    {
        std::lock_guard<std::mutex> lock(m_ioMutex);
        m_ioShutdownReady.store(true, std::memory_order_release);
    }
    m_ioWake.notify_all();
    if (!m_ioLanes.empty() && m_ioLanes[0]->thread.joinable()) m_ioLanes[0]->thread.join();
}

void StreamManager::IoMain(std::size_t index) {
    if (index >= static_cast<std::size_t>(kSteadyIoOwner)) { SteadyIoMain(); return; }
    auto& lane = *m_ioLanes[index];
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(m_ioMutex);
            m_ioWake.wait(lock, [&] {
                return m_ioStop.load(std::memory_order_acquire) ||
                       lane.state.load(std::memory_order_acquire) == 1;
            });
            if (lane.state.load(std::memory_order_acquire) != 1) break;
            lane.state.store(2, std::memory_order_relaxed);
        }
        lane.exception = false;
        try {
            switch (lane.kind) {
            case IoLane::Kind::Chunk:
#if HARKEN_ENGINE_DEV
                lane.valid = RunChunkJob(lane.chunk, lane.slot->window, lane.readFacts);
#else
                lane.valid = RunChunkJob(lane.chunk, lane.slot->window);
#endif
                break;
            case IoLane::Kind::Source:
                ValidateSourceSlice(*lane.request);
                break;
            case IoLane::Kind::Cleanup:
                lane.cleanup.reset();
                break;
            }
        } catch (const std::bad_alloc&) {
            lane.exception = true;
            if (lane.kind == IoLane::Kind::Source) lane.request->result = VN_BACKPRESSURE;
        } catch (...) {
            lane.exception = true;
            if (lane.kind == IoLane::Kind::Source) lane.request->result = VN_BAD_STREAM_FILE;
        }
        lane.state.store(3, std::memory_order_release);
        m_serviceWake.Signal();
    }
    if (index == 0) {
        std::unique_lock<std::mutex> lock(m_ioMutex);
        m_ioWake.wait(lock, [&] { return m_ioShutdownReady.load(std::memory_order_acquire); });
        lock.unlock();
        DrainCleanupAfterStop();
    }
}

void StreamManager::SteadyIoMain() {
    unsigned completed = 0;
    for (;;) {
        StreamSlot* slot = nullptr;
        {
            std::unique_lock<std::mutex> lock(m_ioMutex);
            // Always publish the tail before sleeping. Other jobs may block;
            // the manager also polls every 2 ms while a slot has I/O in flight.
            if (completed && m_readySteady.empty()) {
                m_serviceWake.Signal();
                completed = 0;
            }
            m_steadyWake.wait(lock, [&] {
                return m_ioStop.load(std::memory_order_acquire) || !m_readySteady.empty();
            });
            if (m_readySteady.empty()) return;
            slot = m_readySteady.front();
            m_readySteady.pop_front();
        }
        auto& job = slot->io;
        job.state.store(2, std::memory_order_relaxed);
        job.exception = false;
        job.valid = false;
#if HARKEN_ENGINE_DEV
        job.readFacts = {};
#endif
        try {
            if (!job.cancelled.load(std::memory_order_acquire))
#if HARKEN_ENGINE_DEV
                job.valid = RunChunkJob(job.input, slot->window, job.readFacts);
#else
                job.valid = RunChunkJob(job.input, slot->window);
#endif
        } catch (...) { job.exception = true; }
        const bool urgent = !job.valid || job.exception || slot->ring.ReadAvailable() <=
            slot->ring.RefillWatermark() / 2u;
        job.state.store(3, std::memory_order_release);
        if (++completed == 4 || urgent) {
            m_serviceWake.Signal();
            completed = 0;
        }
        // The next independent slot needs no manager round trip. This job's
        // buffer remains owned by its slot until the manager consumes it.
    }
}

void StreamManager::SettleIo() {
    for (auto& pointer : m_ioLanes) {
        auto& lane = *pointer;
        if (lane.state.load(std::memory_order_acquire) != 3) continue;
        if (lane.kind == IoLane::Kind::Chunk) {
            auto& slot = *lane.slot;
#if HARKEN_ENGINE_DEV
            CompleteReadObservation(slot, lane.chunk, lane.readFacts, lane.valid, lane.exception);
#endif
            if (slot.ring.state.load(std::memory_order_acquire) == StreamSlotState::Active &&
                !lane.cancelled.load(std::memory_order_acquire)) {
                if (lane.exception) {
                    ++slot.exceptionSerial;
                    slot.passGoal = 0;
                } else CompleteChunk(slot, lane.chunk, lane.valid);
            }
            slot.ioLane = -1;
            lane.slot = nullptr;
        } else if (lane.kind == IoLane::Kind::Source) {
            auto& request = *lane.request;
            request.ioLane = -1;
            if (WorkerState() == StreamWorkerState::Failed) request.result = VN_DEVICE_ERROR;
            if (!request.discard && request.state == PreparationState::Preparing) {
                if (request.result != VN_OK) request.state = PreparationState::Failed;
                else if (request.phase == 3) request.state = PreparationState::Ready;
            }
            lane.request = nullptr;
            m_done.notify_all();
        }
        lane.state.store(0, std::memory_order_release);
    }
    for (auto& slot : m_slots) {
        if (slot.io.state.load(std::memory_order_acquire) != 3) continue;
#if HARKEN_ENGINE_DEV
        CompleteReadObservation(slot, slot.io.input, slot.io.readFacts, slot.io.valid, slot.io.exception);
#endif
        if (slot.ring.state.load(std::memory_order_acquire) == StreamSlotState::Active &&
            !slot.io.cancelled.load(std::memory_order_acquire)) {
            if (slot.io.exception) {
                ++slot.exceptionSerial;
                slot.passGoal = 0;
            } else CompleteChunk(slot, slot.io.input, slot.io.valid);
        }
        slot.ioLane = -1;
        slot.io.state.store(0, std::memory_order_release);
    }
    for (auto& request : m_sourceRequests) {
        if (request && request->discard && request->ioLane < 0) {
            QueueCleanup(std::move(request->candidate));
            request.reset();
        }
    }
}

void StreamManager::ServiceRequests() {
    for (auto iterator = m_batch.begin(); iterator != m_batch.end();) {
        auto& request = **iterator;
        if (request.kind == Request::Kind::Unregister) {
            HandleUnregister(request);
            request.done = true;
        } else if (request.kind == Request::Kind::Reap) {
            // Settle/detach/close already ran before request processing.
            request.done = true;
        } else {
            if (!request.started) {
                request.targets.reserve(m_slots.size());
                for (std::uint32_t i = 0; i < m_slots.size(); ++i) {
                    auto& slot = m_slots[i];
                    if (request.onlySlot != UINT32_MAX &&
                        (i != request.onlySlot || slot.ring.generation.load(std::memory_order_relaxed) !=
                         request.onlyGeneration)) continue;
                    if (slot.ring.state.load(std::memory_order_acquire) != StreamSlotState::Active) continue;
                    const auto frames = (!m_throttled.load(std::memory_order_relaxed) || request.forceServe)
                        ? BeginSlotService(slot).maxServeFrames : 0u;
                    request.targets.push_back({i, slot.ring.generation.load(std::memory_order_relaxed),
                        slot.ring.writeIndex.load(std::memory_order_relaxed) + frames, slot.exceptionSerial});
                }
                request.started = true;
            }
            request.done = true;
            for (const auto& target : request.targets) {
                const auto& slot = m_slots[target.slot];
                if (slot.ring.generation.load(std::memory_order_relaxed) != target.generation ||
                    slot.ring.state.load(std::memory_order_acquire) != StreamSlotState::Active) continue;
                if (slot.exceptionSerial != target.exceptionSerial) request.result = VN_BAD_STREAM_FILE;
                else if (slot.ioLane >= 0 || (!slot.feedStopped && !slot.packetCapacityLimited &&
                         slot.ring.writeIndex.load(std::memory_order_relaxed) < target.writeIndex)) request.done = false;
            }
            if (request.result != VN_OK) request.done = true;
        }
        if (request.done) { iterator = m_batch.erase(iterator); m_done.notify_all(); }
        else ++iterator;
    }
}

void StreamManager::ServeSlots() {
    // Admit several short cache hits per pass. Bound both bytes and elapsed
    // time under the control mutex, with at most one 16 KiB check in flight.
    std::size_t cachedBytesRemaining = 8 * ReadWindow::kCapacityBytes;
    const auto cacheDeadline = std::chrono::steady_clock::now() + std::chrono::microseconds(40);
    for (auto& slot : m_slots) {
        if (slot.ioLane >= 0 || slot.ring.state.load(std::memory_order_acquire) != StreamSlotState::Active) continue;
        const auto generation = slot.ring.generation.load(std::memory_order_relaxed);
        auto cursor = BeginSlotService(slot);
        const auto written = slot.ring.writeIndex.load(std::memory_order_relaxed);
        // Complete an outstanding pass first. A packet-limited pass already
        // filled the physical byte ring and can await consumption.
        if (m_batch.empty() && slot.ring.startPromoted.load(std::memory_order_acquire) &&
            (slot.passGoal <= written || slot.packetCapacityLimited)) {
            // A wake for one packet stream can also refill its neighbours before
            // they reach their individual wake thresholds. Keep the safety
            // watermark itself unchanged so an isolated reader wakes on time.
            auto threshold = slot.ring.RefillWatermark();
            if (slot.ring.packetDecoder) {
                const auto usable = slot.ring.PrebufferTarget(slot.ring.capacity);
                threshold += (usable - threshold) * 3u / 4u;
            }
            if (slot.ring.ReadAvailable() > threshold) continue;
        }
        if (slot.passGoal <= written) {
            std::uint64_t target = written;
            if (!m_throttled.load(std::memory_order_relaxed)) {
                auto frames = cursor.maxServeFrames;
                const auto& file = *m_files[slot.fileIndex];
                // A normal refill stops at the last complete PCM chunk.
                // Explicit serve requests below keep their exact frame goal.
                if (m_batch.empty() && slot.ring.UsesPcmHalfRefill() &&
                    slot.ring.startPromoted.load(std::memory_order_acquire) &&
                    written % file.chunkFrames == 0 && slot.nextFrame % file.chunkFrames == 0 &&
                    frames >= file.chunkFrames)
                    frames -= frames % file.chunkFrames;
                target += frames;
            }
            const auto index = slot.index;
            for (const auto* request : m_batch)
                if (request->kind == Request::Kind::Serve)
                    for (const auto& wanted : request->targets)
                        if (wanted.slot == index && wanted.generation == slot.ring.generation.load(std::memory_order_relaxed))
                            target = std::max(target, wanted.writeIndex);
            slot.passGoal = target;
        }
        cursor.maxServeFrames = static_cast<std::uint32_t>(std::min<std::uint64_t>(
            cursor.maxServeFrames, slot.passGoal > written ? slot.passGoal - written : 0));
        ChunkJob job;
        // A steady window hit needs no executor or allocation. Keep the same
        // finite cursor so newly verified staging is published in this pass;
        // misses and exhausted byte budget retain the normal dispatch path.
        while (cursor.maxServeFrames != 0 && AdvanceSlot(cursor, &job)) {
            if (!slot.ring.startPromoted.load(std::memory_order_acquire) ||
                job.chunkBytes > ReadWindow::kCapacityBytes || job.chunkBytes > cachedBytesRemaining ||
                std::chrono::steady_clock::now() >= cacheDeadline ||
                slot.ring.state.load(std::memory_order_acquire) != StreamSlotState::Active ||
                slot.ring.generation.load(std::memory_order_relaxed) != generation ||
                !SelectWindowChunk(job, slot.window)) break;
            cachedBytesRemaining -= static_cast<std::size_t>(job.chunkBytes);
            slot.stagedChunk = kNoChunk;
            const bool valid = ValidateChunk(job, slot.window);
            if (slot.ring.state.load(std::memory_order_acquire) != StreamSlotState::Active ||
                slot.ring.generation.load(std::memory_order_relaxed) != generation) break;
#if HARKEN_ENGINE_DEV
            CompleteReadObservation(slot, job, {}, valid, false);
#endif
            CompleteChunk(slot, job, valid);
            if (!valid) break;
        }
    }
}

void StreamManager::DispatchIo() {
    if (m_ioLanes.empty()) return;
    auto dispatch = [&](IoLane& lane) {
        {
            std::lock_guard<std::mutex> lock(m_ioMutex);
            lane.cancelled.store(false, std::memory_order_relaxed);
            lane.state.store(1, std::memory_order_release);
        }
        // The two mailboxes share this condition variable but have different
        // predicates. Wake both so the owner of this job always observes it.
        m_ioWake.notify_all();
    };
    QueueDrainedAdoptedSources();
    auto& sourceLane = *m_ioLanes[kSourceIoLane];
    if (sourceLane.state.load(std::memory_order_acquire) == 0 && m_cleanup) {
        sourceLane.kind = IoLane::Kind::Cleanup;
        sourceLane.cleanup = std::move(m_cleanup);
        m_cleanup = std::move(sourceLane.cleanup->nextCleanup);
        dispatch(sourceLane);
    }
    if (WorkerState() != StreamWorkerState::Ready) return;
    auto source = [&] {
        if (sourceLane.state.load(std::memory_order_acquire) != 0) return false;
        for (std::size_t n = 0; n < m_sourceRequests.size(); ++n) {
            const auto i = (m_sourceCursor + n) % m_sourceRequests.size();
            auto& request = m_sourceRequests[i];
            if (!request || request->discard || request->ioLane >= 0 ||
                request->state != PreparationState::Preparing) continue;
            request->ioLane = kSourceIoLane;
            sourceLane.kind = IoLane::Kind::Source;
            sourceLane.request = request.get();
            m_sourceCursor = i + 1;
            dispatch(sourceLane);
            return true;
        }
        return false;
    };
    (void)source();
    if (m_slots.size() == 0) return;
    auto& prepare = *m_ioLanes[kPreparationIoLane];
    std::size_t queuedSteady = 0;
    m_refillCandidates.clear();
    StreamSlot* preparation = nullptr;
    double leastTime = std::numeric_limits<double>::infinity();
    for (std::size_t n = 0; n < m_slots.size(); ++n) {
        auto& slot = m_slots[(m_slotCursor + n) % m_slots.size()];
        if (slot.ioLane >= 0 || slot.feedStopped || slot.packetCapacityLimited ||
            slot.ring.state.load(std::memory_order_acquire) != StreamSlotState::Active ||
            slot.passGoal <= slot.ring.writeIndex.load(std::memory_order_relaxed)) continue;
        const double time = static_cast<double>(slot.ring.ReadAvailable()) / m_files[slot.fileIndex]->toc.sampleRate;
        if (slot.ring.startPromoted.load(std::memory_order_acquire)) {
            m_refillCandidates.push_back({&slot, time});
        } else if (time < leastTime) {
            preparation = &slot;
            leastTime = time;
        }
    }
    std::sort(m_refillCandidates.begin(), m_refillCandidates.end(),
        [](const RefillCandidate& a, const RefillCandidate& b) {
            if (a.remainingSeconds != b.remainingSeconds) return a.remainingSeconds < b.remainingSeconds;
            return a.slot->index < b.slot->index;
        });
    const auto submit = [&](StreamSlot& slot, bool steady) {
        auto cursor = BeginSlotService(slot);
        cursor.maxServeFrames = static_cast<std::uint32_t>(std::min<std::uint64_t>(
            cursor.maxServeFrames, slot.passGoal - slot.ring.writeIndex.load(std::memory_order_relaxed)));
        ChunkJob job;
        if (!AdvanceSlot(cursor, &job)) return;
        slot.stagedChunk = kNoChunk;
        m_slotCursor = static_cast<std::size_t>(slot.index) + 1;
        if (steady) {
            std::lock_guard<std::mutex> lock(m_ioMutex);
            // Queue insertion is the only fallible step. No ownership is
            // published if it fails; the manager can retry that missing chunk.
            m_readySteady.push_back(&slot);
            slot.ioLane = kSteadyIoOwner;
            slot.io.cancelled.store(false, std::memory_order_relaxed);
            job.cancellation = {&slot.io.cancelled};
            slot.io.input = job;
            slot.io.state.store(1, std::memory_order_release);
            if (queuedSteady == 0) m_steadyWake.notify_one();
            ++queuedSteady;
        } else {
            slot.ioLane = kPreparationIoLane;
            prepare.kind = IoLane::Kind::Chunk;
            prepare.slot = &slot;
            job.cancellation = {&prepare.cancelled};
            prepare.chunk = job;
            dispatch(prepare);
        }
    };
    if (preparation && prepare.state.load(std::memory_order_acquire) == 0)
        submit(*preparation, false);
    for (auto begin = m_refillCandidates.begin(); begin != m_refillCandidates.end();) {
        const auto end = std::find_if(begin + 1, m_refillCandidates.end(),
            [&](const auto& c) { return c.remainingSeconds != begin->remainingSeconds; });
        const auto first = std::lower_bound(begin, end, m_slotCursor,
            [](const auto& c, std::size_t cursor) { return c.slot->index < cursor; });
        for (auto it = first; it != end; ++it) submit(*it->slot, true);
        for (auto it = begin; it != first; ++it) submit(*it->slot, true);
        begin = end;
    }
    if (queuedSteady > 1) m_steadyWake.notify_one();
}

} // namespace harken
