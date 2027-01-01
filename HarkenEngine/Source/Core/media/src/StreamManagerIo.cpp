#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/media/StreamManager.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/media/RuntimeMedia.h"
#include "harken/media/VorbisDecoder.h"

#include <algorithm>
#include <chrono>
#include <new>
#include <span>

namespace harken {
void StreamManager::QueueCleanup(std::unique_ptr<StreamFile> file) noexcept {
    if (!file) return;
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

bool StreamManager::AdoptNewByteSources(
    std::span<const std::shared_ptr<const StreamByteSource>> sources) noexcept {
    if (sources.empty()) return true;
    try {
        std::lock_guard lock(m_mutex);
        if (sources.size() > m_adoptedSources.max_size() - m_adoptedSources.size()) return false;
        detail::LogicAllocCheckpoint(detail::LogicAllocSite::StreamStorage);
        m_adoptedSources.reserve(m_adoptedSources.size() + sources.size());
        for (const auto& source : sources) m_adoptedSources.push_back(source);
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
    std::unique_ptr<StreamFile> cleanup;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        adopted.swap(m_adoptedSources);
        files.swap(m_files);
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

void StreamManager::CancelIo() noexcept {
    for (auto& lane : m_ioLanes) {
        if (!lane) continue;
        lane->cancelled.store(true, std::memory_order_release);
        if (auto job = lane->runningOpen.lock()) job->cancelled.store(true, std::memory_order_release);
    }
    for (auto& slot : m_slots) slot.io.cancelled.store(true, std::memory_order_release);
}

void StreamManager::StopIo() noexcept {
    CancelIo();
    {
        std::lock_guard<std::mutex> lock(m_ioMutex);
        m_ioStop.store(true, std::memory_order_release);
    }
    for (auto& lane : m_ioLanes) if (lane) lane->wake.notify_one();
    m_steadyWake.notify_all();
    for (std::size_t i = 1; i < m_ioLanes.size(); ++i)
        if (m_ioLanes[i] && m_ioLanes[i]->thread.joinable()) m_ioLanes[i]->thread.join();
    {
        std::lock_guard<std::mutex> lock(m_ioMutex);
        m_ioShutdownReady.store(true, std::memory_order_release);
    }
    if (!m_ioLanes.empty() && m_ioLanes[0] && m_ioLanes[0]->thread.joinable()) {
        m_ioLanes[0]->wake.notify_one();
        m_ioLanes[0]->thread.join();
    }
}

VnResult StreamManager::OpenSource(SourceOpen& job) {
    const StreamReadCancellation cancel{&job.cancelled};
    if (job.input->external) {
        const auto result = job.input->external->Acquire(m_codec, m_externalDecodeBudget, job.opened, cancel, std::move(job.observation));
        if (result != VN_OK) return result;
    } else {
        // Keep the original Pack identity for reuse even after reading its lazy prefix.
        job.opened = job.input;
    }
    if (!job.opened || !job.opened->runtimeMedia) return VN_BAD_PACK;
    const auto& media = *job.opened->runtimeMedia;
    if (media.info.sampleFormat != HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT) return VN_OK;
    if (!m_codec) return VN_CAPABILITY_UNAVAILABLE;
    if (!media.payload) return VN_BAD_PACK;
    if (media.metadataBytes > m_externalDecodeBudget) return VN_PACK_RESIDENT_CAPACITY;
    if (cancel.IsCancelled()) return VN_CONTENT_NOT_LOADED;
    // Never touch the render owner's settings cache or workspaces on the I/O lane.
    VorbisSettingsCache settings(job.compactCodebooks);
    VorbisPrepareResult status;
    auto vorbis = VorbisStreamMedia::PrepareWithSettings(*m_codec, settings, *media.payload,
        0, media.payload->ByteCount(), media.metadataHash, m_externalDecodeBudget - media.metadataBytes,
        status, cancel, nullptr, &media);
    if (!vorbis) return status == VorbisPrepareResult::OutOfMemory ? VN_PACK_RESIDENT_CAPACITY : VN_BAD_PACK;
    job.vorbis = std::move(vorbis);
    return VN_OK;
}

void StreamManager::IoMain(std::size_t index) {
    if (index >= static_cast<std::size_t>(FirstSteadyLane())) { SteadyIoMain(); return; }
    auto& lane = *m_ioLanes[index];
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(m_ioMutex);
            lane.wake.wait(lock, [&] {
                return lane.retire || m_ioStop.load(std::memory_order_acquire) ||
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
            case IoLane::Kind::Open:
                lane.open->result = OpenSource(*lane.open);
                break;
            case IoLane::Kind::Cleanup:
                lane.cleanup.reset();
                break;
            }
        } catch (...) { lane.exception = true; }
        if (lane.kind == IoLane::Kind::Open) {
            if (lane.exception) lane.open->result = VN_DEVICE_ERROR;
            lane.open->complete.store(true, std::memory_order_release);
            NotifyPreparation();
            lane.open.reset();
        }
        lane.state.store(3, std::memory_order_release);
        m_serviceWake.Signal();
    }
    if (index == 0) {
        std::unique_lock<std::mutex> lock(m_ioMutex);
        lane.wake.wait(lock, [&] { return m_ioShutdownReady.load(std::memory_order_acquire); });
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

// A preparation owns its I/O until completion. Only a valid window may
// supply other rings; failed or cancelled owners leave those reads queued.
void StreamManager::SharePreparedChunk(const StreamSlot& owner, const ChunkJob& job) {
    if (job.file->activeStreams.load(std::memory_order_relaxed) < 2) return;
    for (auto& peer : m_slots) {
        if (peer.ioLane >= 0 || peer.preparingChunk != job.chunkIndex || peer.fileIndex != owner.fileIndex ||
            peer.ring.state.load(std::memory_order_acquire) != StreamSlotState::Active ||
            peer.ring.startPromoted.load(std::memory_order_acquire)) continue;
        const auto written = peer.ring.writeIndex.load(std::memory_order_relaxed);
        if (peer.passGoal <= written) continue;
        auto cursor = BeginSlotService(peer);
        cursor.maxServeFrames = static_cast<std::uint32_t>(std::min<std::uint64_t>(
            cursor.maxServeFrames, peer.passGoal - written));
        // Keep the recipient's seek position, loop count, packet history and
        // write limit. No pointer to the owner's window survives AdvanceSlot.
        cursor.staging = &owner;
        peer.preparingChunk = kNoChunk;
        peer.stagedChunk = kNoChunk;
#if HARKEN_ENGINE_DEV
        CompleteReadObservation(peer, job, {}, true, false);
#endif
        ChunkJob next;
        (void)AdvanceSlot(cursor, &next);
    }
}

void StreamManager::SettleIo() {
    for (auto& pointer : m_ioLanes) {
        if (!pointer) continue;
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
                } else {
                    CompleteChunk(slot, lane.chunk, lane.valid);
                    if (lane.valid && !lane.chunk.directMono) SharePreparedChunk(slot, lane.chunk);
                }
            }
            slot.ioLane = -1;
            lane.slot = nullptr;
        } else if (lane.kind == IoLane::Kind::Open) {
            lane.runningOpen.reset();
        }
        lane.idleSince = std::chrono::steady_clock::now();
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
}

void StreamManager::ServiceRequests() {
    for (auto iterator = m_batch.begin(); iterator != m_batch.end();) {
        auto& request = **iterator;
        if (request.kind == Request::Kind::Reap) {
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
        slot.preparingChunk = kNoChunk;
        auto cursor = BeginSlotService(slot);
        const auto written = slot.ring.writeIndex.load(std::memory_order_relaxed);
        // Complete an outstanding pass first. A packet-limited pass already
        // filled the physical byte ring and can await consumption.
        const bool passComplete = slot.passGoal <= written || slot.packetCapacityLimited;
        if (passComplete && m_batch.empty() && slot.ring.startPromoted.load(std::memory_order_acquire)) {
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
        // A full packet ring can end a pass just short of its frame goal.
        // After consumption, size the next pass from the space available now.
        // Finishing only the old tail can leave the consumer below its wake threshold.
        if (passComplete) {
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
            if (!slot.ring.startPromoted.load(std::memory_order_acquire)) {
                slot.preparingChunk = job.chunkIndex;
                break;
            }
            if (job.chunkBytes > ReadWindow::kCapacityBytes || job.chunkBytes > cachedBytesRemaining ||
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
        lane.wake.notify_one();
    };
    QueueDrainedAdoptedSources();
    auto& cleanupLane = *m_ioLanes[kCleanupIoLane];
    if (cleanupLane.state.load(std::memory_order_acquire) == 0 && m_cleanup) {
        cleanupLane.kind = IoLane::Kind::Cleanup;
        cleanupLane.cleanup = std::move(m_cleanup);
        m_cleanup = std::move(cleanupLane.cleanup->nextCleanup);
        dispatch(cleanupLane);
    }
    if (WorkerState() != StreamWorkerState::Ready) return;
    m_openReaders.waiting = m_prepareReaders.waiting = false;
    for (int i = kFirstOpenLane; i < kFirstOpenLane + m_startWidthLimit && !m_sourceOpens.empty(); ++i) {
        if (!m_ioLanes[i]) continue;
        auto& lane = *m_ioLanes[i];
        if (lane.state.load(std::memory_order_acquire) != 0) continue;
        while (!m_sourceOpens.empty()) {
            auto job = m_sourceOpens.front().lock();
            m_sourceOpens.pop_front();
            if (!job || job->cancelled.load(std::memory_order_acquire)) continue;
            lane.kind = IoLane::Kind::Open;
            lane.runningOpen = job;
            lane.open = std::move(job);
            dispatch(lane);
            break;
        }
    }
    while (!m_sourceOpens.empty()) {
        const auto next = m_sourceOpens.front().lock();
        if (next && !next->cancelled.load(std::memory_order_acquire)) {
            m_openReaders.waiting = true;
            break;
        }
        m_sourceOpens.pop_front();
    }
    if (m_slots.size() == 0) return;
    std::size_t queuedSteady = 0;
    m_refillCandidates.clear();
    // Keep one overflow candidate to distinguish saturation from a full but
    // sufficient service pass. Shared chunks only count once.
    auto preparations = std::span(m_prepareCandidates).first(m_prepareReaders.width + 1);
    std::fill(preparations.begin(), preparations.end(), RefillCandidate{});
    // Retired slots leave holes. Trim the unused tail once before walking all candidates.
    int prepareEnd = FirstPreparationLane() + (m_prepareReaders.width == BaseWidth() ? BaseWidth() : m_startWidthLimit);
    while (prepareEnd > FirstPreparationLane() + BaseWidth() && !m_ioLanes[prepareEnd - 1]) --prepareEnd;
    for (std::size_t n = 0; n < m_slots.size(); ++n) {
        auto& slot = m_slots[(m_slotCursor + n) % m_slots.size()];
        if (slot.ioLane >= 0 || slot.feedStopped || slot.packetCapacityLimited ||
            slot.ring.state.load(std::memory_order_acquire) != StreamSlotState::Active ||
            slot.passGoal <= slot.ring.writeIndex.load(std::memory_order_relaxed)) continue;
        const double time = static_cast<double>(slot.ring.ReadAvailable()) / m_files[slot.fileIndex]->packRange->sampleRate;
        if (slot.ring.startPromoted.load(std::memory_order_acquire)) {
            m_refillCandidates.push_back({&slot, time});
        } else {
            // Slots pin their file generation. Keep one lane per requested
            // chunk, including reads already in flight, before truncating
            // the candidate list. An unrelated source can then use the other lane.
            const auto same = [&](const StreamSlot* other) {
                // A retired read can still be inside a non-cooperative provider.
                // Its late completion cannot supply this slot.
                return other && other->fileIndex == slot.fileIndex && other->preparingChunk == slot.preparingChunk &&
                    other->ring.state.load(std::memory_order_acquire) == StreamSlotState::Active;
            };
            bool inFlight = false;
            for (int i = FirstPreparationLane(); i < prepareEnd; ++i)
                if (m_ioLanes[i] && same(m_ioLanes[i]->slot)) inFlight = true;
            if (inFlight) continue;
            const auto prior = std::find_if(preparations.begin(), preparations.end(),
                [&](const auto& item) { return same(item.slot); });
            if (prior != preparations.end()) {
                if (prior->remainingSeconds <= time) continue;
                *prior = {};
            }
            // Keep the shortest buffers first and retain cursor order for ties.
            RefillCandidate candidate{&slot, time};
            for (auto& prior : preparations) {
                if (!prior.slot || candidate.remainingSeconds < prior.remainingSeconds)
                    std::swap(prior, candidate);
                if (!candidate.slot) break;
            }
        }
    }
    std::sort(m_refillCandidates.begin(), m_refillCandidates.end(),
        [](const RefillCandidate& a, const RefillCandidate& b) {
            if (a.remainingSeconds != b.remainingSeconds) return a.remainingSeconds < b.remainingSeconds;
            return a.slot->index < b.slot->index;
        });
    const auto submit = [&](StreamSlot& slot, int owner) {
        auto cursor = BeginSlotService(slot);
        cursor.maxServeFrames = static_cast<std::uint32_t>(std::min<std::uint64_t>(
            cursor.maxServeFrames, slot.passGoal - slot.ring.writeIndex.load(std::memory_order_relaxed)));
        ChunkJob job;
        if (!AdvanceSlot(cursor, &job)) return;
        slot.stagedChunk = kNoChunk;
        m_slotCursor = static_cast<std::size_t>(slot.index) + 1;
        if (owner == kSteadyIoOwner) {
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
            slot.ioLane = owner;
            auto& prepare = *m_ioLanes[owner];
            prepare.kind = IoLane::Kind::Chunk;
            prepare.slot = &slot;
            job.cancellation = {&prepare.cancelled};
            prepare.chunk = job;
            dispatch(prepare);
        }
    };
    auto next = preparations.begin();
    for (int i = FirstPreparationLane(); i < prepareEnd && next != preparations.end() && next->slot; ++i) {
        if (!m_ioLanes[i] || m_ioLanes[i]->state.load(std::memory_order_acquire) != 0) continue;
        submit(*next->slot, i);
        ++next;
    }
    m_prepareReaders.waiting = next != preparations.end() && next->slot;
    for (auto begin = m_refillCandidates.begin(); begin != m_refillCandidates.end();) {
        const auto end = std::find_if(begin + 1, m_refillCandidates.end(),
            [&](const auto& c) { return c.remainingSeconds != begin->remainingSeconds; });
        const auto first = std::lower_bound(begin, end, m_slotCursor,
            [](const auto& c, std::size_t cursor) { return c.slot->index < cursor; });
        for (auto it = first; it != end; ++it) submit(*it->slot, kSteadyIoOwner);
        for (auto it = begin; it != first; ++it) submit(*it->slot, kSteadyIoOwner);
        begin = end;
    }
    if (queuedSteady > 1) m_steadyWake.notify_one();
}

} // namespace harken
