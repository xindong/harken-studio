#include <harken_pack/RuntimeMediaImage.h>
#include <harken/HarkenDevelopment.h>
#include "AllocationProbe.h"
#include "Common/ObjectIdTestSupport.h"
#include "Common/StreamBuilder.h"
#include "Common/VorbisFixture.h"
#include "Common/TestUtil.h"
#include "Common/MonitorExecutionTestSupport.h"

#include "harken/media/PackFormatV2.h"
#include "harken/media/RuntimeMediaPlayback.h"
#include "harken/media/StreamManager.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#undef ReplaceFile
#endif

#ifndef HARKEN_TEMP_DIR
#error "HARKEN_TEMP_DIR must point at the repository's .temp directory"
#endif

namespace harken::detail {
struct StreamManagerTestAccess {
    static void SetCommitPageLimit(StreamManager& manager, std::size_t pages) {
        for (auto& column : manager.m_ringStorage) column.SetCommitPageLimitForTests(pages);
    }
    static void SetSlotCommitPageLimit(StreamManager& manager, std::size_t pages) {
        manager.m_slots.SetCommitPageLimitForTests(pages);
    }
    static std::size_t CommittedBytes(const StreamManager& manager) {
        std::size_t bytes = 0;
        for (const auto& column : manager.m_ringStorage) bytes += column.CommittedBytes();
        return bytes;
    }
    static void ServeSlots(StreamManager& manager) {
        StreamManager::Request request;
        request.kind = StreamManager::Request::Kind::Serve;
        request.forceServe = true;
        EXPECT_EQ(VN_OK, manager.PostAndWait(request));
    }
    static VnResult ServeAndWait(StreamManager& manager) {
        StreamManager::Request request;
        request.kind = StreamManager::Request::Kind::Serve;
        return manager.PostAndWait(request);
    }
    static void ExhaustSourceGenerations(StreamManager& manager) {
        std::lock_guard<std::mutex> lock(manager.m_mutex);
        manager.m_lastSourceGeneration = UINT64_MAX;
    }
    static bool StagedDataMatchesVerifiedChunk(const StreamManager& manager,
                                               std::uint32_t slot) {
        const auto& source = manager.m_slots[slot];
        if (source.stagedChunk == StreamManager::kNoChunk) return true;
        const auto& file = *manager.m_files[source.fileIndex];
        const auto data = std::span<const float>(source.window.storage).subspan(source.window.selectedOffset / sizeof(float));
        return source.stagedChunk < file.packRange->chunkChecksums.size() &&
            MatchesPackPcmWindow(data, file.chunkFrames, file.packRange->channelCount, source.window.planeStride,
                file.packRange->chunkChecksums[source.stagedChunk]);
    }
};
} // namespace harken::detail

namespace {

using harkentest::EngineSession;
using harkentest::MakeNullConfig;
using harkentest::StreamSpec;
using harkentest::WriteFileBytes;

constexpr std::uint32_t kRate = 48000;

std::string TempPath(const std::string& name) {
    return std::string(HARKEN_TEMP_DIR "/") + name;
}

std::vector<float> ServiceSamples(std::size_t frames, unsigned bias) {
    std::vector<float> samples(frames);
    for (std::size_t i = 0; i < frames; ++i)
        samples[i] = static_cast<float>(bias + i + 1) * 0x1p-10f;
    return samples;
}

void ExpectAndConsume(harken::StreamRing& ring, const std::vector<float>& expected,
                       std::size_t& position, std::uint32_t count) {
    ASSERT_LE(position + count, expected.size());
    ASSERT_GE(ring.ReadAvailable(), count);
    while (count != 0) {
        const float* planes[harken::kMaxChannels]{};
        const auto span = std::min(count, ring.ContiguousRead(planes));
        ASSERT_GT(span, 0u);
        for (std::uint32_t i = 0; i < span; ++i)
            EXPECT_EQ(expected[position + i], planes[0][i]) << position + i;
        ring.AdvanceRead(span);
        position += span;
        count -= span;
    }
}

harken::StreamManager::ReplacementRequest ReplacementAt(
    const harken::StreamManager::StreamFacts& facts, std::uint64_t frame = 0) {
    harken::StreamManager::ReplacementRequest request;
    request.fileIndex = facts.fileIndex;
    request.sourceGeneration = facts.sourceGeneration;
    request.contentRevision = facts.contentRevision;
    request.targetFrame = frame;
    request.loopEndFrame = facts.frameCount;
    return request;
}

template<class Predicate> bool WaitUntil(Predicate predicate) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (!predicate() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return predicate();
}

struct ReadGate {
    std::atomic<bool> entered{false}, release{false};
    std::atomic<std::uint64_t> offset{UINT64_MAX};
};
struct ReleaseReadGate {
    ReadGate& gate;
    ~ReleaseReadGate() { gate.release.store(true, std::memory_order_release); }
};
class ControlledSource : public harken::StreamByteSource {
public:
    std::vector<std::uint8_t> bytes;
    std::shared_ptr<ReadGate> gate = std::make_shared<ReadGate>();
    std::shared_ptr<std::atomic<unsigned>> destroyed = std::make_shared<std::atomic<unsigned>>(0);
    std::size_t maxRead = SIZE_MAX;
    mutable std::atomic<unsigned> reads{0};
    bool cooperate = false;
    ~ControlledSource() override { destroyed->fetch_add(1); }
    std::uint64_t ByteCount() const noexcept override { return bytes.size(); }
    harken::StreamReadResult ReadAt(std::uint64_t offset, void* destination, std::size_t count,
                                    harken::StreamReadCancellation cancellation) const override {
        reads.fetch_add(1, std::memory_order_relaxed);
        if (offset == gate->offset.load(std::memory_order_acquire)) {
            gate->entered.store(true, std::memory_order_release);
            while (!gate->release.load(std::memory_order_acquire)) {
                if (cooperate && cancellation.IsCancelled()) return {harken::StreamReadStatus::Cancelled, 0};
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        if (cancellation.IsCancelled()) return {harken::StreamReadStatus::Cancelled, 0};
        if (offset > bytes.size() || count > bytes.size() - offset) return {};
        count = std::min(count, maxRead);
        std::memcpy(destination, bytes.data() + offset, count);
        return {harken::StreamReadStatus::Ok, count};
    }
};

class ObservedSource final : public ControlledSource {
    friend class ReadObserver;
    mutable std::mutex mutex_;
    std::function<void()> callback_;
    const bool* failReads_ = nullptr;
    bool afterRead_ = false;
    std::size_t observedMaxRead_ = SIZE_MAX;
public:
    harken::StreamReadResult ReadAt(std::uint64_t offset, void* data, std::size_t size,
                                   harken::StreamReadCancellation cancel) const override {
        std::lock_guard lock(mutex_);
        if (!callback_) return ControlledSource::ReadAt(offset, data, size, cancel);
        if (!afterRead_) callback_();
        if (failReads_ && *failReads_) return {};
        const auto result = ControlledSource::ReadAt(offset, data, std::min(size, observedMaxRead_), cancel);
        if (afterRead_) callback_();
        return result;
    }
};

class ReadObserver final {
public:
    ReadObserver(std::shared_ptr<ObservedSource> source, std::function<void()> callback,
                 const bool* failReads = nullptr, bool afterRead = false, std::size_t maxRead = SIZE_MAX)
        : source_(std::move(source)) {
        std::lock_guard lock(source_->mutex_);
        source_->callback_ = std::move(callback);
        source_->failReads_ = failReads;
        source_->afterRead_ = afterRead;
        source_->observedMaxRead_ = maxRead;
    }
    ReadObserver(const ReadObserver&) = delete;
    ReadObserver& operator=(const ReadObserver&) = delete;
    ~ReadObserver() {
        std::lock_guard lock(source_->mutex_);
        source_->callback_ = {};
        source_->failReads_ = nullptr;
    }
private:
    std::shared_ptr<ObservedSource> source_;
};

std::shared_ptr<harken::PackMediaRange> PcmRange(const std::vector<float>& samples, unsigned chunk,
    const std::shared_ptr<ControlledSource>& source = std::make_shared<ControlledSource>(), unsigned channels = 1) {
    auto range = std::make_shared<harken::PackMediaRange>();
    range->source = source;
    range->sampleRate = kRate;
    range->channelCount = channels;
    range->frameCount = samples.size() / channels;
    range->chunkFrames = chunk;
    source->bytes.resize(samples.size() * sizeof(float));
    std::memcpy(source->bytes.data(), samples.data(), source->bytes.size());
    std::vector<float> block(chunk * channels);
    for (std::size_t first = 0; first < range->frameCount; first += chunk) {
        std::fill(block.begin(), block.end(), 0.0f);
        const auto count = std::min<std::size_t>(chunk, range->frameCount - first);
        for (unsigned ch = 0; ch < channels; ++ch) {
            std::copy_n(samples.data() + ch * range->frameCount + first, count, block.data() + ch * chunk);
        }
        range->chunkChecksums.push_back(harken::PackPcmChunkFingerprint(block.data(), block.size()));
    }
    range->contentRevision = harken::Fnv1a64(source->bytes.data(), source->bytes.size());
    return range;
}

TEST(StreamRegister, SixtyFourStreamsRecoverTheirOwnOutputAndReleaseEverySlot) {
    auto config = MakeNullConfig(64, 64, 48000);
    config.renderWorkerCount = 0;
    config.maxStreams = 0;
    config.streamRingFrames = 256;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    auto& streams = engine.streams;
    const auto initialFree = streams.FreeSlotCount();
    std::vector<harken::StreamRing*> rings;
    std::vector<VnVoiceHandle> voices;
    float expectedMix = 0;
    for (unsigned index = 0; index < 64; ++index) {
        const float value = 0.0001f * (index + 1);
        expectedMix += value;
        const auto range = PcmRange(std::vector<float>(1024, value), 128);
        harken::StreamManager::StreamFacts facts;
        ASSERT_EQ(VN_OK, streams.ResolvePackSource(range, &facts));
        std::uint32_t slot = UINT32_MAX;
        ASSERT_TRUE(streams.PeekFreeSlot(&slot));
        ASSERT_TRUE(streams.PrepareSlotWorkingSet(slot, 1));
        std::uint64_t token = 0;
        ASSERT_EQ(VN_OK, streams.ActivateSlot(slot, facts.fileIndex, 0, 128, 512, 0, &token));
        auto* ring = streams.RingOf(slot);
        VnVoiceHandle voice = 0;
        ASSERT_EQ(VN_OK, engine.voices.PlayStream(ring, 1, 48000, 0, 0, 1, 0, false, 0, 0, 0,
            harken::ResolvePanGains(engine.config.mixChannelLayout, 0), 0, 1024, 128, 512, 0,
            harken::ResampleProfile::LegacyCompatibility, &voice));
        ASSERT_TRUE(engine.voices.BindStreamRingToken(voice, ring, token));
        engine.voices.ApplyPlay(voice, voice, 0, engine.mixer.BlocksRendered());
        rings.push_back(ring); voices.push_back(voice);
        EXPECT_EQ(rings.front(), streams.RingOf(0));
    }
    ASSERT_EQ(64u, engine.voices.ActiveCount());
    for (unsigned pass = 0; pass < 32; ++pass) {
        streams.SyncServe();
        for (unsigned index = 0; index < rings.size(); ++index) {
            auto& ring = *rings[index];
            ASSERT_GE(ring.ReadAvailable(), config.blockFrames);
            for (unsigned frame = 0; frame < config.blockFrames; ++frame)
                ASSERT_FLOAT_EQ(0.0001f * (index + 1), ring.planes[0][(ring.readIndex.load() + frame) & (ring.capacity - 1)])
                    << index << '/' << pass;
        }
        const auto before = engine.mixer.BlocksRendered();
        allocation_probe::count = 0;
        allocation_probe::enabled = true;
        engine.nullBackend.Pump(1);
        allocation_probe::enabled = false;
        EXPECT_EQ(0u, allocation_probe::count);
        ASSERT_EQ(before + 1, engine.mixer.BlocksRendered());
        for (unsigned sample = 0; sample < config.blockFrames * 2; ++sample)
            ASSERT_NEAR(expectedMix, engine.nullBackend.LastBlock()[sample], 1e-6f);
    }
    streams.SetThrottled(true); streams.SyncServe();
    for (unsigned block = 0; block < 16; ++block) engine.nullBackend.Pump(1);
    for (unsigned index = 0; index < rings.size(); ++index) {
        EXPECT_EQ(0u, rings[index]->ReadAvailable());
        ASSERT_NE(nullptr, engine.voices.Resolve(voices[index]));
        EXPECT_TRUE(engine.voices.Resolve(voices[index])->starvedThisBlock);
    }
    streams.SetThrottled(false);
    for (unsigned block = 0; block < 16; ++block) {
        streams.SyncServe();
        const auto before = engine.mixer.BlocksRendered();
        allocation_probe::count = 0;
        allocation_probe::enabled = true;
        engine.nullBackend.Pump(1);
        allocation_probe::enabled = false;
        EXPECT_EQ(0u, allocation_probe::count);
        ASSERT_EQ(before + 1, engine.mixer.BlocksRendered());
    }
    for (auto voice : voices) EXPECT_FALSE(engine.voices.Resolve(voice)->starvedThisBlock);
    for (unsigned sample = 0; sample < config.blockFrames * 2; ++sample)
        ASSERT_NEAR(expectedMix, engine.nullBackend.LastBlock()[sample], 1e-6f);
    for (auto voice : voices)
        engine.voices.ApplyStop(voice, 0, 0, engine.notifications, engine.mixer.BlocksRendered());
    streams.SyncServe();
    ASSERT_TRUE(WaitUntil([&] { return streams.FreeSlotCount() == initialFree; }));
    EXPECT_EQ(0u, engine.voices.ActiveCount());
}

TEST(StreamRegister, RecreatedEngineRejectsPreviousStreamSeekToken) {
    std::uint64_t old = 0;
    harken::StreamRing ring;
    ring.generation.store(1);
    for (unsigned run = 0; run < 2; ++run) {
        harkentest::EngineSession session(harkentest::MakeNullConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        ring.state.store(harken::StreamSlotState::Active);
        auto& table = session.Engine()->streamSeekHandoffs;
        std::uint64_t token = 0;
        ASSERT_TRUE(table.Prepare(1, 1, 1, &ring, UINT64_C(1) << 32, 0, 1, 0, 4096, 48000, 0, &token));
        harken::StreamSeekHandoffSnapshot snapshot;
        ASSERT_TRUE(table.CanApply(token, 1, 1, &snapshot));
        if (run) {
            EXPECT_NE(old, token);
            EXPECT_FALSE(table.CanApply(old, 1, 1, &snapshot));
        }
        old = token;
    }
}


TEST(StreamRegister, SharedChunkKeepsSeparateSeekAndLoopCursorsAndAFreeLaneForAnotherOffset) {
    using Manager = harken::StreamManager;
    using State = Manager::PreparationState;
    harken::EngineConfig config{};
    config.maxStreams = 3;
    config.streamRingFrames = 64;
    Manager streams(config);
    const auto samples = ServiceSamples(512, 0);
    auto source = std::make_shared<ControlledSource>();
    const auto range = PcmRange(samples, 128, source);
    Manager::StreamFacts facts{};
    ASSERT_EQ(VN_OK, streams.ResolvePackSource(range, &facts));
    ReleaseReadGate release{*source->gate};
    source->gate->offset.store(0);
    Manager::PreparedToken tokens[3]{};
    auto request = ReplacementAt(facts, 7);
    request.prebufferTargetFrames = 64;
    ASSERT_EQ(VN_OK, streams.BeginReplacement(request, &tokens[0]));
    ASSERT_TRUE(WaitUntil([&] { return source->gate->entered.load(); }));
    auto loop = request;
    loop.targetFrame = 37;
    loop.loopStartFrame = 34;
    loop.loopEndFrame = 49;
    loop.loopCount = 4;
    ASSERT_EQ(VN_OK, streams.BeginReplacement(loop, &tokens[1]));
    request.targetFrame = 292;
    ASSERT_EQ(VN_OK, streams.BeginReplacement(request, &tokens[2]));
    ASSERT_TRUE(WaitUntil([&] { return streams.QueryReplacement(tokens[2]) == State::Ready; }));
    EXPECT_EQ(State::Preparing, streams.QueryReplacement(tokens[0]));
    EXPECT_EQ(State::Preparing, streams.QueryReplacement(tokens[1]));
    source->gate->release.store(true);
    ASSERT_TRUE(WaitUntil([&] { return streams.QueryReplacement(tokens[0]) == State::Ready &&
                                      streams.QueryReplacement(tokens[1]) == State::Ready; }));
    EXPECT_EQ(2u, source->reads.load());

    std::vector<float> looped(samples.begin() + 37, samples.begin() + 49);
    for (unsigned i = 0; i < 2; ++i)
        looped.insert(looped.end(), samples.begin() + 34, samples.begin() + 49);
    looped.insert(looped.end(), samples.begin() + 34, samples.begin() + 56);
    std::size_t positions[]{7, 0, 292};
    for (unsigned i = 0; i < 3; ++i) {
        Manager::PreparedStream stream{};
        ASSERT_EQ(VN_OK, streams.TakeReplacement(tokens[i], &stream));
        ExpectAndConsume(*stream.ring, i == 1 ? looped : samples, positions[i], 64);
        EXPECT_TRUE(streams.RetirePreparedSlot(stream.ring, stream.ringToken));
    }
    ASSERT_TRUE(WaitUntil([&] { return streams.FreeSlotCount() == 3; }));
}

TEST(StreamRegister, CancelledReadCannotKeepTheNextPreparationWaitingForItsProvider) {
    using Manager = harken::StreamManager;
    harken::EngineConfig config{};
    config.maxStreams = 2;
    config.streamRingFrames = 64;
    Manager streams(config);
    const auto samples = ServiceSamples(256, 0);
    auto source = std::make_shared<ControlledSource>();
    const auto range = PcmRange(samples, 128, source);
    Manager::StreamFacts facts{};
    ASSERT_EQ(VN_OK, streams.ResolvePackSource(range, &facts));
    ReleaseReadGate release{*source->gate};
    source->gate->offset.store(0);
    auto request = ReplacementAt(facts, 7);
    request.prebufferTargetFrames = 64;
    Manager::PreparedToken first{}, replay{};
    ASSERT_EQ(VN_OK, streams.BeginReplacement(request, &first));
    ASSERT_TRUE(WaitUntil([&] { return source->gate->entered.load(); }));
    // The old callback is still inside the gate and ignores cancellation.
    // A second call for the same bytes can already succeed.
    source->gate->offset.store(UINT64_MAX);
    ASSERT_TRUE(streams.CancelReplacement(first));
    ASSERT_EQ(VN_OK, streams.BeginReplacement(request, &replay));
    ASSERT_TRUE(WaitUntil([&] { return streams.QueryReplacement(replay) == Manager::PreparationState::Ready; }));
    EXPECT_EQ(0u, streams.FreeSlotCount());
    Manager::PreparedStream stream{};
    ASSERT_EQ(VN_OK, streams.TakeReplacement(replay, &stream));
    std::size_t position = 7;
    ExpectAndConsume(*stream.ring, samples, position, 64);
    EXPECT_TRUE(streams.RetirePreparedSlot(stream.ring, stream.ringToken));
    source->gate->release.store(true);
    ASSERT_TRUE(WaitUntil([&] { return streams.FreeSlotCount() == 2; }));
}

TEST(StreamRegister, SlowSameSourceActiveReadDoesNotBlockHealthyInstanceOrReleaseEarly) {
    using Manager = harken::StreamManager;
    for (const bool failWorker : {false, true}) {
    SCOPED_TRACE(failWorker);
    harken::EngineConfig config{};
    config.maxStreams = 3;
    config.streamRingFrames = 64;
    Manager streams(config);
    auto source = std::make_shared<ControlledSource>();
    source->maxRead = 16 * sizeof(float);
    const auto samples = ServiceSamples(4096, 0);
    const auto range = PcmRange(samples, 16, source);
    Manager::StreamFacts facts;
    ASSERT_EQ(VN_OK, streams.ResolvePackSource(range, &facts));
    std::uint64_t tokens[3]{};
    for (unsigned i = 0; i < 2; ++i) {
        ASSERT_TRUE(streams.PrepareSlotWorkingSet(i, 1));
        ASSERT_EQ(VN_OK, streams.ActivateSlot(i, facts.fileIndex, i * 1024, 0, 4096, 1, &tokens[i]));
    }
    source->gate->offset.store(1088 * sizeof(float));
    ReleaseReadGate release{*source->gate};
    streams.RingOf(1)->AdvanceRead(64);
    ASSERT_TRUE(WaitUntil([&] { return source->gate->entered.load(); }));
    ASSERT_TRUE(streams.PrepareSlotWorkingSet(2, 1));
    std::atomic<bool> activated{false};
    VnResult activation = VN_DEVICE_ERROR;
    std::thread activate([&] {
        activation = streams.ActivateSlot(2, facts.fileIndex, 2048, 0, 4096, 1, &tokens[2]);
        activated.store(true, std::memory_order_release);
    });
    const bool independent = WaitUntil([&] { return activated.load(std::memory_order_acquire); });
    if (!independent) source->gate->release.store(true);
    activate.join();
    ASSERT_TRUE(independent);
    ASSERT_EQ(VN_OK, activation);
    std::size_t newPosition = 2048;
    ExpectAndConsume(*streams.RingOf(2), samples, newPosition, 64);
    std::size_t consumed = 0;
    for (unsigned pass = 0; pass < 4; ++pass) {
        ASSERT_TRUE(WaitUntil([&] { return streams.RingOf(0)->ReadAvailable() == 64; }));
        ExpectAndConsume(*streams.RingOf(0), samples, consumed, 64);
    }
    if (failWorker) {
        harken::SetStreamRequestFaultForTests(harken::StreamRequestFault::WorkerLoop);
        const bool failed = WaitUntil([&] { return streams.WorkerState() == harken::StreamWorkerState::Failed; });
        harken::SetStreamRequestFaultForTests(harken::StreamRequestFault::None);
        EXPECT_TRUE(failed);
    }
    for (unsigned i = 0; i < 3; ++i)
        EXPECT_TRUE(streams.RetirePreparedSlot(streams.RingOf(i), tokens[i]));
    streams.SyncServe();
    streams.ReclaimAfterWorkerFailure();
    EXPECT_LT(streams.FreeSlotCount(), 3u);
    source->gate->release.store(true);
    ASSERT_TRUE(WaitUntil([&] { streams.ReclaimAfterWorkerFailure(); return streams.FreeSlotCount() == 3; }));
    }
}

TEST(StreamRegister, PrivateReadWindowsReduceReadsAndDiscardReboundSourceBytes) {
    using Manager = harken::StreamManager;
    for (const auto ringFrames : {256u, 8192u}) {
    SCOPED_TRACE(ringFrames);
    const auto totalFrames = std::max(8192u, ringFrames * 8);
    harken::EngineConfig config{};
    config.maxStreams = 2;
    config.streamRingFrames = ringFrames;
    Manager streams(config);
    EXPECT_EQ(0u, streams.ReadWindowBytes());
    std::array<std::shared_ptr<ControlledSource>, 2> sources;
    std::array<std::vector<float>, 2> samples;
    Manager::StreamFacts facts[2]{};
    std::uint64_t tokens[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        sources[i] = std::make_shared<ControlledSource>();
        samples[i] = ServiceSamples(totalFrames, i * 16384);
        const auto range = PcmRange(samples[i], 64, sources[i]);
        ASSERT_EQ(VN_OK, streams.ResolvePackSource(range, &facts[i]));
        sources[i]->reads.store(0);
        ASSERT_TRUE(streams.PrepareSlotWorkingSet(i, 1));
        ASSERT_EQ(VN_OK, streams.ActivateSlot(i, facts[i].fileIndex, 0, 0, facts[i].frameCount, 1, &tokens[i]));
    }
    std::size_t positions[2]{};
    for (unsigned round = 0; round < 4; ++round) {
        for (unsigned i = 0; i < 2; ++i) ExpectAndConsume(*streams.RingOf(i), samples[i], positions[i], ringFrames);
        streams.SyncServe();
    }
    for (unsigned i = 0; i < 2; ++i) EXPECT_LT(sources[i]->reads.load(), positions[i] / 64);
    EXPECT_GT(streams.ReadWindowBytes(), 0u);
    ASSERT_TRUE(streams.RetirePreparedSlot(streams.RingOf(0), tokens[0]));
    streams.SyncServe();
    auto replacement = std::make_shared<ControlledSource>();
    auto changed = ServiceSamples(totalFrames, 32768);
    const auto changedRange = PcmRange(changed, 64, replacement);
    ASSERT_EQ(VN_OK, streams.ResolvePackSource(changedRange, &facts[0]));
    ASSERT_EQ(VN_OK, streams.ActivateSlot(0, facts[0].fileIndex, 0, 0, facts[0].frameCount, 1, &tokens[0]));
    std::size_t changedPosition = 0;
    ExpectAndConsume(*streams.RingOf(0), changed, changedPosition, ringFrames);
    for (unsigned i = 0; i < 2; ++i) EXPECT_TRUE(streams.RetirePreparedSlot(streams.RingOf(i), tokens[i]));
    streams.SyncServe();
    EXPECT_TRUE(WaitUntil([&] { return streams.ReadWindowBytes() == 0; }));
    }
}

TEST(StreamRegister, CompressedSegmentIntegrityIncludesUnalignedTailBytes) {
    std::array<std::uint8_t, 131> storage{};
    auto* bytes = storage.data() + 1;
    for (std::size_t i = 0; i < storage.size() - 1; ++i)
        bytes[i] = static_cast<std::uint8_t>(i + 1);
    for (const auto size : {1u, 15u, 16u, 17u, 62u, 63u, 64u, 65u, 129u}) {
        const auto expected = harken::PackStreamSegmentFingerprint(bytes, size);
        for (std::size_t i = 0; i < size; ++i) {
            bytes[i] ^= 0x80;
            EXPECT_NE(harken::PackStreamSegmentFingerprint(bytes, size), expected);
            bytes[i] ^= 0x80;
        }
        bytes[size] ^= 0x80;
        EXPECT_EQ(harken::PackStreamSegmentFingerprint(bytes, size), expected);
        bytes[size] ^= 0x80;
    }
}

TEST(StreamRegister, FiniteChunkChecksEveryBitAndRejectsNonFinitePayloads) {
    // Exercise the vector boundary, scalar tail and unaligned input.
    auto samples = ServiceSamples(66, 0);
    auto* data = samples.data() + 1;
    for (const auto frames : {1u, 15u, 16u, 17u, 63u, 64u, 65u}) {
        const auto good = harken::PackPcmChunkFingerprint(data, frames);
        ASSERT_TRUE(harken::MatchesFinitePackPcmChunk(data, frames, good));
        const auto saved = data[frames - 1];
        data[frames - 1] = saved == 0.25f ? 0.5f : 0.25f;
        EXPECT_FALSE(harken::MatchesFinitePackPcmChunk(data, frames, good));
        for (const auto bits : {0x7f800000u, 0xff800000u, 0x7fc00001u}) {
            std::memcpy(data + frames - 1, &bits, sizeof(bits));
            EXPECT_FALSE(harken::MatchesFinitePackPcmChunk(data, frames, good));
            const auto bad = harken::PackPcmChunkFingerprint(data, frames);
            EXPECT_FALSE(harken::MatchesFinitePackPcmChunk(data, frames, bad));
        }
        data[frames - 1] = saved;
    }
}

TEST(StreamRegister, StridedVerificationMatchesContiguousBitsAndRejectsInvalidGeometry) {
    const auto data = ServiceSamples(40, 0);
    const auto window = std::span<const float>(data).subspan(1);
    std::vector<float> packed(window.begin(), window.begin() + 8);
    packed.insert(packed.end(), window.begin() + 13, window.begin() + 21);
    const auto expected = harken::PackPcmChunkFingerprint(packed.data(), packed.size());
    EXPECT_TRUE(harken::MatchesPackPcmWindow(window, 8, 2, 13, expected));
    EXPECT_FALSE(harken::MatchesPackPcmWindow(window.subspan(1), 8, 2, 13, expected));
    EXPECT_FALSE(harken::MatchesPackPcmWindow(window.first(20), 8, 2, 13, expected));
    EXPECT_FALSE(harken::MatchesPackPcmWindow(window, 3, 3, 5, expected));
    EXPECT_FALSE(harken::MatchesPackPcmWindow(window, 8, 2, 7, expected));
    EXPECT_FALSE(harken::MatchesPackPcmWindow(window, 0, 2, 0, expected));
}

namespace {
constexpr std::uint32_t kDirectChunk = 4096;
constexpr std::uint32_t kDirectRing = 4 * kDirectChunk;
struct MonoRingFixture {
    std::shared_ptr<ControlledSource> source = std::make_shared<ControlledSource>();
    std::shared_ptr<harken::PackMediaRange> range = std::make_shared<harken::PackMediaRange>();
    std::vector<float> samples;
    explicit MonoRingFixture(std::uint32_t frames, std::uint32_t bias = 0)
        : samples(ServiceSamples(frames, bias)) {
        source->bytes.resize(samples.size() * sizeof(float));
        std::memcpy(source->bytes.data(), samples.data(), source->bytes.size());
        range->source = source;
        range->frameCount = frames;
        range->channelCount = 1;
        range->sampleRate = kRate;
        range->chunkFrames = kDirectChunk;
        for (unsigned i = 0; i < frames; i += kDirectChunk)
            range->chunkChecksums.push_back(harken::PackPcmChunkFingerprint(samples.data() + i, kDirectChunk));
    }
    void Activate(harken::StreamManager& streams, std::uint64_t& token,
                  std::shared_ptr<const harken::PackMediaRange> playbackRange = {}) const {
        if (!playbackRange) playbackRange = range;
        harken::StreamManager::StreamFacts facts{};
        ASSERT_EQ(VN_OK, streams.ResolvePackSource(playbackRange, &facts));
        ASSERT_TRUE(streams.PrepareSlotWorkingSet(0, 1));
        ASSERT_EQ(VN_OK, streams.ActivateSlot(0, facts.fileIndex, 0, 0, facts.frameCount, 1, &token));
    }
};

void CheckDirectMonoRefill(bool runtimeMedia) {
    for (bool corrupt : {false, true}) {
        SCOPED_TRACE(corrupt);
        harken::EngineConfig config{};
        config.maxStreams = 1;
        config.streamRingFrames = kDirectRing;
        harken::StreamManager streams(config);
        MonoRingFixture input(2 * kDirectRing);
        // The second chunk of the direct half is bad; its preceding chunk is playable.
        std::shared_ptr<const harken::PackMediaRange> playbackRange;
        if (runtimeMedia) {
            const auto bytes = input.samples.size() * sizeof(float);
            const harken::RuntimeMediaInfo info{kRate, 1, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, input.samples.size()};
            ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info,
                {reinterpret_cast<const std::uint8_t*>(input.samples.data()), bytes}, input.source->bytes));
            harken::RuntimeMedia media;
            ASSERT_EQ(VN_OK, harken::OpenRuntimeMedia(input.source, 0, input.source->ByteCount(), SIZE_MAX, media));
            ASSERT_EQ(VN_OK, harken::PrepareRuntimeMediaRange(nullptr, media, SIZE_MAX, playbackRange));
            if (corrupt) {
                const auto payloadOffset = input.source->ByteCount() - media.payload->ByteCount();
                input.source->bytes[payloadOffset + 5 * kDirectChunk * sizeof(float)] ^= 1;
            }
        } else if (corrupt) {
            input.range->chunkChecksums[5] ^= 1;
        }
        std::uint64_t token = 0;
        ASSERT_NO_FATAL_FAILURE(input.Activate(streams, token, std::move(playbackRange)));
        input.range.reset();
        auto& ring = *streams.RingOf(0);
        ASSERT_EQ(kDirectRing, ring.ReadAvailable());
        ASSERT_GT(streams.ReadWindowBytes(), 0u);
        const float* initial[harken::kMaxChannels]{};
        ASSERT_GE(ring.ContiguousRead(initial), kDirectRing / 2);
        ASSERT_EQ(0, std::memcmp(initial[0], input.samples.data(), kDirectRing / 2 * sizeof(float)));
        ring.AdvanceRead(kDirectRing / 2);
        ASSERT_TRUE(WaitUntil([&] {
            return corrupt ? ring.SourceEnded() : ring.ReadAvailable() == kDirectRing;
        }));
        EXPECT_EQ(0u, streams.ReadWindowBytes());
        const auto verified = corrupt ? 5 * kDirectChunk : 2 * kDirectRing;
        for (unsigned frame = kDirectRing / 2; frame < verified;) {
            streams.SyncServe();
            const float* planes[harken::kMaxChannels]{};
            const auto count = ring.ContiguousRead(planes);
            ASSERT_GT(count, 0u);
            ASSERT_LE(frame + count, verified);
            ASSERT_EQ(0, std::memcmp(planes[0], input.samples.data() + frame, count * sizeof(float)));
            ring.AdvanceRead(count);
            frame += count;
        }
        streams.SyncServe();
        EXPECT_EQ(0u, ring.ReadAvailable());
        EXPECT_EQ(corrupt ? harken::StreamTerminalReason::IntegrityAbort : harken::StreamTerminalReason::NaturalEnd,
            ring.TerminalReason());
    }
}
}

TEST(StreamRegister, DirectMonoRefillPublishesOnlyVerifiedSamplesAndReleasesPreparationWindow) {
    CheckDirectMonoRefill(false);
}

TEST(StreamRegister, RuntimeMediaMonoRefillPublishesOnlyVerifiedSamplesAndReleasesPreparationWindow) {
    CheckDirectMonoRefill(true);
}

TEST(StreamRegister, MonoPrebufferStopsAtFirstDamagedChunkAndRetainsVerifiedPrefix) {
    harken::EngineConfig config{};
    config.maxStreams = 1;
    config.streamRingFrames = kDirectRing;
    harken::StreamManager streams(config);
    MonoRingFixture input(2 * kDirectRing);
    input.range->chunkChecksums[2] ^= 1;
    std::uint64_t token{};
    ASSERT_NO_FATAL_FAILURE(input.Activate(streams, token));

    auto& ring = *streams.RingOf(0);
    ASSERT_EQ(harken::StreamTerminalReason::IntegrityAbort, ring.TerminalReason());
    ASSERT_EQ(2 * kDirectChunk, ring.ReadAvailable());
    const float* planes[harken::kMaxChannels]{};
    ASSERT_EQ(2 * kDirectChunk, ring.ContiguousRead(planes));
    EXPECT_EQ(0, std::memcmp(planes[0], input.samples.data(), 2 * kDirectChunk * sizeof(float)));
}

TEST(StreamRegister, UnloadedPackRemainsReadableFromPendingStartUntilVoiceRetires) {
    harken::EngineConfig config{};
    config.maxStreams = 1;
    config.streamRingFrames = kDirectRing;
    harken::StreamManager streams(config);
    MonoRingFixture input(2 * kDirectRing);
    harken::StreamManager::StreamFacts facts{};
    ASSERT_EQ(VN_OK, streams.ResolvePackSource(input.range, &facts));
    ASSERT_TRUE(streams.AcquirePendingRef(facts.fileIndex));
    input.range.reset();
    streams.SyncServe();

    std::uint64_t token = 0;
    ASSERT_TRUE(streams.PrepareSlotWorkingSet(0, 1));
    ASSERT_EQ(VN_OK, streams.ActivateSlot(0, facts.fileIndex, 0, 0, input.samples.size(), 1, &token));
    streams.ReleasePendingRef(facts.fileIndex);
    auto& ring = *streams.RingOf(0);
    const float* planes[harken::kMaxChannels]{};
    ASSERT_EQ(kDirectRing, ring.ContiguousRead(planes));
    EXPECT_EQ(0, std::memcmp(planes[0], input.samples.data(), kDirectRing * sizeof(float)));
    ASSERT_TRUE(streams.RetirePreparedSlot(&ring, token));
    EXPECT_TRUE(WaitUntil([&] {
        streams.SyncServe();
        harken::StreamManager::StreamFacts remaining{};
        return !streams.FactsForFileIndex(facts.fileIndex, &remaining);
    }));
}

TEST(StreamRegister, RetiredDirectMonoReadKeepsTheOldRingUntilProviderReturns) {
    harken::EngineConfig config{};
    config.maxStreams = 1;
    config.streamRingFrames = kDirectRing;
    harken::StreamManager streams(config);
    MonoRingFixture first(2 * kDirectRing), next(2 * kDirectRing, 29);
    std::uint64_t token = 0;
    ASSERT_NO_FATAL_FAILURE(first.Activate(streams, token));
    auto& ring = *streams.RingOf(0);
    first.source->gate->offset.store(kDirectRing * sizeof(float));
    ReleaseReadGate release{*first.source->gate};
    ring.AdvanceRead(kDirectRing / 2);
    ASSERT_TRUE(WaitUntil([&] { return first.source->gate->entered.load(); }));
    EXPECT_EQ(kDirectRing / 2, ring.ReadAvailable());
    ASSERT_TRUE(streams.RetirePreparedSlot(&ring, token));
    EXPECT_NE(harken::StreamSlotState::Free, ring.state.load(std::memory_order_acquire));
    first.source->gate->release.store(true);
    ASSERT_TRUE(WaitUntil([&] { return ring.state.load(std::memory_order_acquire) == harken::StreamSlotState::Free; }));
    std::uint64_t newToken = 0;
    ASSERT_NO_FATAL_FAILURE(next.Activate(streams, newToken));
    EXPECT_NE(token, newToken);
    const float* planes[harken::kMaxChannels]{};
    ASSERT_EQ(kDirectRing, ring.ContiguousRead(planes));
    EXPECT_EQ(0, std::memcmp(planes[0], next.samples.data(), kDirectRing * sizeof(float)));
}

TEST(StreamRegister, DirectMonoRefillReturnsToWindowForUnalignedLoop) {
    harken::EngineConfig config{};
    config.maxStreams = 1;
    config.streamRingFrames = kDirectRing;
    harken::StreamManager streams(config);
    MonoRingFixture input(5 * kDirectRing);
    const unsigned end = 4 * kDirectRing + 37;
    const unsigned start = 13;
    harken::StreamManager::StreamFacts facts{};
    ASSERT_EQ(VN_OK, streams.ResolvePackSource(input.range, &facts));
    ASSERT_TRUE(streams.PrepareSlotWorkingSet(0, 1));
    std::uint64_t token = 0;
    ASSERT_EQ(VN_OK, streams.ActivateSlot(0, facts.fileIndex, 0, start, end, 2, &token));
    auto& ring = *streams.RingOf(0);
    ring.AdvanceRead(kDirectRing / 2);
    ASSERT_TRUE(WaitUntil([&] { return ring.ReadAvailable() == kDirectRing; }));
    EXPECT_EQ(0u, streams.ReadWindowBytes());
    for (unsigned pass = 0; pass < 2; ++pass) {
        const auto limit = pass == 0 ? end : static_cast<unsigned>(input.samples.size());
        for (unsigned pos = pass == 0 ? kDirectRing / 2 : start; pos < limit;) {
            streams.SyncServe();
            const float* planes[harken::kMaxChannels]{};
            const auto n = std::min(ring.ContiguousRead(planes), limit - pos);
            ASSERT_GT(n, 0u);
            ASSERT_EQ(0, std::memcmp(planes[0], input.samples.data() + pos, n * sizeof(float)));
            ring.AdvanceRead(n);
            pos += n;
        }
    }
    EXPECT_EQ(harken::StreamTerminalReason::NaturalEnd, ring.TerminalReason());
}

TEST(StreamRegister, ExternalStereoRoundtripKeepsPlanes) {
    constexpr unsigned chunk = HK_RUNTIME_MEDIA_PCM_CHUNK_FRAMES;
    constexpr unsigned frames = 3 * chunk + 13;
    const auto samples = ServiceSamples(2 * frames, 17);
    StreamSpec spec;
    spec.channelCount = 2;
    auto source = std::make_shared<ControlledSource>();
    source->bytes = harkentest::BuildRuntimeMediaBytes(spec, samples);
    std::shared_ptr<const harken::PackMediaRange> range;
    ASSERT_EQ(VN_OK, harkentest::OpenRuntimeMediaRange(source, range));
    harken::EngineConfig config{};
    config.maxStreams = 1;
    config.streamRingFrames = 2 * chunk;
    harken::StreamManager streams(config);
    harken::StreamManager::StreamFacts current{};
    ASSERT_EQ(VN_OK, streams.ResolvePackSource(range, &current));
    const float* channels[] = {samples.data(), samples.data() + frames};
    ASSERT_TRUE(streams.PrepareSlotWorkingSet(0, 2));
    std::uint64_t token = 0;
    constexpr unsigned start = chunk - 7;
    ASSERT_EQ(VN_OK, streams.ActivateSlot(0, current.fileIndex, start, 0, frames, 1, &token));
    auto& ring = *streams.RingOf(0);
    for (unsigned frame = start; frame < frames;) {
        streams.SyncServe();
        const float* planes[harken::kMaxChannels]{};
        const auto n = ring.ContiguousRead(planes);
        ASSERT_GT(n, 0u);
        ASSERT_LE(frame + n, frames);
        for (unsigned ch = 0; ch < 2; ++ch)
            ASSERT_EQ(0, std::memcmp(planes[ch], channels[ch] + frame, n * sizeof(float)));
        ring.AdvanceRead(n);
        frame += n;
    }
    streams.SyncServe();
    EXPECT_EQ(harken::StreamTerminalReason::NaturalEnd, ring.TerminalReason());
    ASSERT_TRUE(streams.RetirePreparedSlot(&ring, token));
    streams.SyncServe();
}

TEST(StreamRegister, PlanarPackReadAheadPreservesChannelsAndVerifiedPrefixOnTruncation) {
    constexpr std::uint32_t chunk = 4096;
    constexpr std::uint32_t total = 4 * chunk + 13;
    for (auto channels : {2u, harken::kMaxChannels}) {
        for (bool truncate : {false, true}) {
            SCOPED_TRACE(::testing::Message() << channels << " channels, truncated=" << truncate);
            auto input = std::make_shared<ControlledSource>();
            const auto samples = ServiceSamples(total * channels, 0);
            input->bytes.resize(samples.size() * sizeof(float));
            std::memcpy(input->bytes.data(), samples.data(), input->bytes.size());
            auto range = std::make_shared<harken::PackMediaRange>();
            range->source = input;
            range->frameCount = total;
            range->channelCount = channels;
            range->sampleRate = kRate;
            range->chunkFrames = chunk;
            std::vector<float> staged(channels * chunk);
            for (unsigned i = 0; i < harken::PackMediaChunkCount(total, chunk); ++i) {
                ASSERT_EQ(harken::StreamReadStatus::Ok, harken::ReadPlanarMediaChunk(
                    *input, 0, total, channels, chunk, i, staged.data(), {}));
                range->chunkChecksums.push_back(harken::PackPcmChunkFingerprint(staged.data(), staged.size()));
            }
            // Only the final channel is shortened. The first three complete chunks remain valid.
            if (truncate) input->bytes.resize((total * (channels - 1) + 3 * chunk + 7) * sizeof(float));
            input->reads.store(0);
            harken::EngineConfig config{};
            config.maxStreams = 1;
            config.streamRingFrames = 2 * chunk;
            harken::StreamManager streams(config);
            harken::StreamManager::StreamFacts facts{};
            ASSERT_EQ(VN_OK, streams.ResolvePackSource(range, &facts));
            ASSERT_TRUE(streams.PrepareSlotWorkingSet(0, channels));
            std::uint64_t token = 0;
            ASSERT_EQ(VN_OK, streams.ActivateSlot(0, facts.fileIndex, 0, 0, total, 1, &token));
            auto& ring = *streams.RingOf(0);
            const unsigned verified = truncate ? 3 * chunk : total;
            for (unsigned frame = 0; frame < verified;) {
                streams.SyncServe();
                const float* planes[harken::kMaxChannels]{};
                const auto n = ring.ContiguousRead(planes);
                ASSERT_GT(n, 0u);
                ASSERT_LE(frame + n, verified);
                for (unsigned ch = 0; ch < channels; ++ch)
                    ASSERT_EQ(0, std::memcmp(planes[ch], samples.data() + ch * total + frame, n * sizeof(float)));
                ring.AdvanceRead(n);
                frame += n;
            }
            streams.SyncServe();
            EXPECT_EQ(truncate ? harken::StreamTerminalReason::IntegrityAbort :
                                 harken::StreamTerminalReason::NaturalEnd, ring.TerminalReason());
            if (!truncate) EXPECT_LT(input->reads.load(), channels * harken::PackMediaChunkCount(total, chunk));
            ASSERT_TRUE(streams.RetirePreparedSlot(&ring, token));
            streams.SyncServe();
            EXPECT_EQ(0u, streams.ReadWindowBytes());
        }
    }
}

TEST(StreamRegister, OptionalReadAheadNeverRequiresFutureBytesOrRetriesCancellation) {
    enum class Behavior { Short, Reject, PartialError, Zero, Cancel, RequiredFailure };
    class OptionalSource final : public ControlledSource {
    public:
        Behavior behavior = Behavior::Short;
        std::uint64_t payload = 0;
        mutable std::atomic<unsigned> payloadCalls{0};
        harken::StreamReadResult ReadAt(std::uint64_t offset, void* destination, std::size_t count,
                                       harken::StreamReadCancellation cancellation) const override {
            if (offset >= payload) {
                payloadCalls.fetch_add(1);
                if (behavior == Behavior::Cancel) return {harken::StreamReadStatus::Cancelled, 0};
                if (count > 64 * sizeof(float) || behavior == Behavior::RequiredFailure) {
                    if (behavior == Behavior::Reject || behavior == Behavior::RequiredFailure) return {};
                    if (behavior == Behavior::PartialError) {
                        std::memset(destination, 0xff, 64 * sizeof(float));
                        return {harken::StreamReadStatus::IoError, 64 * sizeof(float)};
                    }
                    if (behavior == Behavior::Zero) return {harken::StreamReadStatus::Ok, 0};
                }
                if (behavior == Behavior::Short && offset != payload) return {};
                count = std::min(count, 64 * sizeof(float));
            }
            return ControlledSource::ReadAt(offset, destination, count, cancellation);
        }
    };
    for (auto behavior : {Behavior::Short, Behavior::Reject, Behavior::PartialError,
                          Behavior::Zero, Behavior::Cancel, Behavior::RequiredFailure}) {
        SCOPED_TRACE(static_cast<unsigned>(behavior));
        harken::EngineConfig config{};
        config.maxStreams = 1;
        config.streamRingFrames = 64;
        harken::StreamManager streams(config);
        auto source = std::make_shared<OptionalSource>();
        auto samples = ServiceSamples(4096, 0);
        const auto range = PcmRange(samples, 64, source);
        source->behavior = behavior;
        harken::StreamManager::StreamFacts facts;
        ASSERT_EQ(VN_OK, streams.ResolvePackSource(range, &facts));
        ASSERT_TRUE(streams.PrepareSlotWorkingSet(0, 1));
        std::uint64_t token;
        ASSERT_EQ(VN_OK, streams.ActivateSlot(0, facts.fileIndex, 0, 0, facts.frameCount, 1, &token));
        EXPECT_EQ(behavior == Behavior::Cancel ? 1u : 2u,
                  source->payloadCalls.load());
        if (behavior == Behavior::Cancel || behavior == Behavior::RequiredFailure) {
            EXPECT_EQ(0u, streams.RingOf(0)->ReadAvailable());
            EXPECT_EQ(harken::StreamTerminalReason::IntegrityAbort, streams.RingOf(0)->TerminalReason());
        } else {
            std::size_t position = 0;
            ExpectAndConsume(*streams.RingOf(0), samples, position, 64);
        }
        EXPECT_TRUE(streams.RetirePreparedSlot(streams.RingOf(0), token));
        streams.SyncServe();
    }
}

TEST(StreamRegister, ReadAtUses64BitOffsetsAndRejectsPrematureZero) {
    struct SparseSource : harken::StreamByteSource {
        std::uint64_t ByteCount() const noexcept override { return (1ull << 33) + 16; }
        harken::StreamReadResult ReadAt(std::uint64_t offset, void* destination, std::size_t count,
                                       harken::StreamReadCancellation) const override {
            if (offset < (1ull << 33)) return {harken::StreamReadStatus::Ok, 0};
            count = std::min<std::size_t>(count, 3);
            std::memset(destination, 0x5a, count);
            return {harken::StreamReadStatus::Ok, count};
        }
    } source;
    std::array<std::uint8_t, 16> output{};
    EXPECT_EQ(harken::StreamReadStatus::Ok, harken::ReadStreamBytes(source, 1ull << 33,
        output.data(), output.size(), {}));
    EXPECT_TRUE(std::all_of(output.begin(), output.end(), [](auto value) { return value == 0x5a; }));
    EXPECT_EQ(harken::StreamReadStatus::IoError, harken::ReadStreamBytes(source, 0,
        output.data(), output.size(), {}));
    EXPECT_EQ(harken::StreamReadStatus::IoError, harken::ReadStreamBytes(source, UINT64_MAX,
        output.data(), output.size(), {}));
}

TEST(StreamRegister, FileSourceRetainsOpenedIdentityAndReadsSparse64BitRange) {
    const auto path = TempPath("stream_source_sparse.bin");
    const auto retained = TempPath("stream_source_sparse_retained.bin");
    constexpr std::uint64_t offset = (1ull << 32) + 17;
    {
#ifdef _WIN32
        const auto wide = std::filesystem::path(path).wstring();
        const auto handle = CreateFileW(wide.c_str(), GENERIC_WRITE, 0, nullptr,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        ASSERT_NE(INVALID_HANDLE_VALUE, handle);
        DWORD returned = 0;
        const auto sparse = DeviceIoControl(handle, FSCTL_SET_SPARSE, nullptr, 0,
            nullptr, 0, &returned, nullptr);
        CloseHandle(handle);
        ASSERT_TRUE(sparse);
        std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
#else
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
#endif
        file.seekp(static_cast<std::streamoff>(offset));
        file.put('A');
        ASSERT_TRUE(file.good());
    }
    auto opened = harken::OpenStreamByteSource(path.c_str());
    ASSERT_TRUE(opened);
    EXPECT_EQ(offset + 1, opened->ByteCount());
    std::error_code error;
    std::filesystem::remove(retained, error);
    std::filesystem::rename(path, retained);
    { std::ofstream file(path, std::ios::binary | std::ios::trunc); file.put('B'); }
    char sample = 0;
    EXPECT_EQ(harken::StreamReadStatus::Ok,
        harken::ReadStreamBytes(*opened, offset, &sample, 1, {}));
    EXPECT_EQ('A', sample);
    auto fresh = harken::OpenStreamByteSource(path.c_str());
    ASSERT_TRUE(fresh);
    EXPECT_EQ(harken::StreamReadStatus::Ok,
        harken::ReadStreamBytes(*fresh, 0, &sample, 1, {}));
    EXPECT_EQ('B', sample);
    fresh.reset();
    opened.reset();
    std::filesystem::remove(path);
    std::filesystem::remove(retained);
}

TEST(StreamRegister, ReplacementWaitsForPrebufferAndTransfersOwnershipOnce) {
    using Manager = harken::StreamManager;
    using State = Manager::PreparationState;
    using Access = harken::detail::StreamManagerTestAccess;
    harken::EngineConfig config{};
    config.maxStreams = 2;
    config.streamRingFrames = 16;
    Manager streams(config);
    streams.SetThrottled(true);
    const auto samples = ServiceSamples(64, 0);
    const auto range = PcmRange(samples, 8);
    Manager::StreamFacts facts{};
    ASSERT_EQ(VN_OK, streams.ResolvePackSource(range, &facts));
    auto request = ReplacementAt(facts, 3);
    request.prebufferTargetFrames = 12;
    request.pendingSlotReservations = 2;
    Manager::PreparedToken token{};
    EXPECT_EQ(VN_BACKPRESSURE, streams.BeginReplacement(request, &token));
    EXPECT_EQ(2u, streams.FreeSlotCount());
    request.pendingSlotReservations = 1;
    ASSERT_EQ(VN_OK, streams.BeginReplacement(request, &token));
    EXPECT_EQ(State::Preparing, streams.QueryReplacement(token));
    Manager::PreparedToken refused{};
    EXPECT_EQ(VN_BACKPRESSURE, streams.BeginReplacement(request, &refused));
    Manager::PreparedStream taken{};
    EXPECT_EQ(VN_BACKPRESSURE, streams.TakeReplacement(token, &taken));
    EXPECT_EQ(nullptr, taken.ring);
    streams.SetMaxServeFramesForTest(4);
    streams.SyncServe();
    Access::ServeSlots(streams);
    EXPECT_EQ(State::Preparing, streams.QueryReplacement(token));
    Access::ServeSlots(streams);
    EXPECT_EQ(State::Preparing, streams.QueryReplacement(token));
    Access::ServeSlots(streams);
    ASSERT_EQ(State::Ready, streams.QueryReplacement(token));
    EXPECT_EQ(State::Ready, streams.QueryReplacement(token));
    ASSERT_EQ(VN_OK, streams.TakeReplacement(token, &taken));
    EXPECT_EQ(State::Invalid, streams.QueryReplacement(token));
    EXPECT_FALSE(streams.CancelReplacement(token));
    Manager::PreparedStream duplicate{};
    EXPECT_EQ(VN_STALE_HANDLE, streams.TakeReplacement(token, &duplicate));
    std::size_t position = 3;
    ExpectAndConsume(*taken.ring, samples, position, 12);

    ASSERT_TRUE(streams.RetirePreparedSlot(taken.ring, taken.ringToken));
    streams.SyncServe();

    request = ReplacementAt(facts);
    ASSERT_EQ(VN_OK, streams.BeginReplacement(request, &token));
    EXPECT_EQ(State::Preparing, streams.QueryReplacement(token))
        << "zero requested prebuffer does not make an empty source ready";
    Access::ServeSlots(streams);
    EXPECT_EQ(State::Ready, streams.QueryReplacement(token));
    EXPECT_TRUE(streams.CancelReplacement(token));
    EXPECT_EQ(State::Cancelled, streams.QueryReplacement(token));
    EXPECT_FALSE(streams.CancelReplacement(token));
    streams.SyncServe();

}

TEST(StreamRegister, PrivateTransferKeepsMediaPendingAndRejectsOldOwnershipAfterReuse) {
    using Manager = harken::StreamManager;
    using State = Manager::PreparationState;
    using Access = harken::detail::StreamManagerTestAccess;
    harken::EngineConfig config{};
    config.maxStreams = 1;
    config.streamRingFrames = 16;
    Manager streams(config);
    streams.SetThrottled(true);
    const auto samples = ServiceSamples(64, 0);
    const auto range = PcmRange(samples, 8);
    Manager::StreamFacts facts{};
    ASSERT_EQ(VN_OK, streams.ResolvePackSource(range, &facts));
    auto request = ReplacementAt(facts, 3);
    request.prebufferTargetFrames = 12;
    Manager::PreparedToken token{};
    ASSERT_EQ(VN_OK, streams.BeginReplacement(request, &token));
    Manager::PreparedStream owned{};
    EXPECT_EQ(VN_BACKPRESSURE, streams.TakeReplacement(token, &owned));
    ASSERT_EQ(VN_OK, streams.TransferReplacement(token, &owned));
    EXPECT_EQ(State::Invalid, streams.QueryReplacement(token));
    EXPECT_FALSE(streams.CancelReplacement(token));
    Manager::PreparedStream duplicate{};
    EXPECT_EQ(VN_STALE_HANDLE, streams.TransferReplacement(token, &duplicate));
    EXPECT_EQ(State::Preparing, streams.PromoteTransferredStream(owned));

    streams.SetMaxServeFramesForTest(4);
    streams.SyncServe();
    Access::ServeSlots(streams);
    EXPECT_EQ(State::Preparing, streams.PromoteTransferredStream(owned));
    Access::ServeSlots(streams);
    EXPECT_EQ(State::Preparing, streams.PromoteTransferredStream(owned));
    Access::ServeSlots(streams);
    ASSERT_EQ(State::Ready, streams.PromoteTransferredStream(owned));
    EXPECT_EQ(State::Ready, streams.PromoteTransferredStream(owned));
    std::size_t position = 3;
    ExpectAndConsume(*owned.ring, samples, position, 12);
    ASSERT_TRUE(streams.RetirePreparedSlot(owned.ring, owned.ringToken));
    streams.SyncServe();
    Manager::PreparedToken next{};
    ASSERT_EQ(VN_OK, streams.BeginReplacement(request, &next));
    Manager::PreparedStream replacement{};
    ASSERT_EQ(VN_OK, streams.TransferReplacement(next, &replacement));
    EXPECT_EQ(owned.slot, replacement.slot);
    EXPECT_NE(owned.ringToken, replacement.ringToken);
    EXPECT_EQ(State::Invalid, streams.PromoteTransferredStream(owned));
    EXPECT_FALSE(streams.RetirePreparedSlot(owned.ring, owned.ringToken));
    EXPECT_EQ(State::Preparing, streams.PromoteTransferredStream(replacement));
    ASSERT_TRUE(streams.RetirePreparedSlot(replacement.ring, replacement.ringToken));
    streams.SyncServe();

}

TEST(StreamRegister, ReplacementPreservesSourcePositionLoopCountAndOutro) {
    using Manager = harken::StreamManager;
    using Access = harken::detail::StreamManagerTestAccess;
    harken::EngineConfig config{};
    config.maxStreams = 1;
    config.streamRingFrames = 64;
    Manager streams(config);
    streams.SetThrottled(true);
    const auto samples = ServiceSamples(11, 0);
    const auto range = PcmRange(samples, 4);
    Manager::StreamFacts facts{};
    ASSERT_EQ(VN_OK, streams.ResolvePackSource(range, &facts));
    for (const auto count : {1u, 3u, 0u}) {
        SCOPED_TRACE(count);
        auto request = ReplacementAt(facts, 3);
        request.loopStartFrame = 2;
        request.loopEndFrame = 7;
        request.loopCount = count;
        request.prebufferTargetFrames = 1000;
        Manager::PreparedToken token{};
        ASSERT_EQ(VN_OK, streams.BeginReplacement(request, &token));
        streams.SyncServe();
        Access::ServeSlots(streams);
        ASSERT_EQ(Manager::PreparationState::Ready, streams.QueryReplacement(token));
        Manager::PreparedStream taken{};
        ASSERT_EQ(VN_OK, streams.TakeReplacement(token, &taken));
        std::vector<float> expected;
        std::uint64_t frame = 3;
        auto remaining = count;
        while (expected.size() < taken.ring->capacity) {
            const bool loop = remaining == 0 || remaining > 1;
            if (frame == (loop ? 7u : samples.size())) {
                if (!loop) break;
                frame = 2;
                if (remaining != 0) --remaining;
            }
            expected.push_back(samples[frame++]);
        }
        EXPECT_EQ(count == 0 ? harken::StreamTerminalReason::None
                             : harken::StreamTerminalReason::NaturalEnd,
                  taken.ring->TerminalReason());
        std::size_t consumed = 0;
        ExpectAndConsume(*taken.ring, expected, consumed,
                         static_cast<std::uint32_t>(expected.size()));
        ASSERT_TRUE(streams.RetirePreparedSlot(taken.ring, taken.ringToken));
        streams.SyncServe();
    }
    auto request = ReplacementAt(facts, 9);
    request.loopStartFrame = 2;
    request.loopEndFrame = 7;
    request.loopCount = 2;
    Manager::PreparedToken token{};
    EXPECT_EQ(VN_INVALID_ARG, streams.BeginReplacement(request, &token));
    request.loopCount = 0;
    request.targetFrame = facts.frameCount;
    EXPECT_EQ(VN_INVALID_ARG, streams.BeginReplacement(request, &token));
    request.loopCount = 1;
    request.targetFrame = facts.frameCount + 1;
    EXPECT_EQ(VN_INVALID_ARG, streams.BeginReplacement(request, &token));
    request.targetFrame = 9;
    ASSERT_EQ(VN_OK, streams.BeginReplacement(request, &token));
    streams.SyncServe();
    Access::ServeSlots(streams);
    Manager::PreparedStream taken{};
    ASSERT_EQ(VN_OK, streams.TakeReplacement(token, &taken));
    std::size_t position = 9;
    ExpectAndConsume(*taken.ring, samples, position, 2);
    ASSERT_TRUE(streams.RetirePreparedSlot(taken.ring, taken.ringToken));
    streams.SyncServe();
    request.targetFrame = facts.frameCount;
    ASSERT_EQ(VN_OK, streams.BeginReplacement(request, &token));
    streams.SyncServe();
    Access::ServeSlots(streams);
    EXPECT_EQ(Manager::PreparationState::Ready, streams.QueryReplacement(token));
    EXPECT_TRUE(streams.CancelReplacement(token));
    streams.SyncServe();

}

TEST(StreamRegister, ReplacementPinsRetiringSourceAndRejectsSourceAndRingReuse) {
    using Manager = harken::StreamManager;
    harken::EngineConfig config{};
    config.maxStreams = 2;
    config.streamRingFrames = 64;
    Manager streams(config);
    const auto samples = ServiceSamples(1024, 0);
    auto range = PcmRange(samples, 64);
    Manager::StreamFacts original{}, current{};
    ASSERT_EQ(VN_OK, streams.ResolvePackSource(range, &original));
    auto request = ReplacementAt(original);
    Manager::PreparedToken first{}, retiring{}, reused{};
    ASSERT_EQ(VN_OK, streams.BeginReplacement(request, &first));
    auto other = PcmRange(samples, 64);
    ASSERT_EQ(VN_OK, streams.ResolvePackSource(other, &current));
    std::weak_ptr<const harken::PackMediaRange> previous = range;
    range.reset();
    EXPECT_EQ(original.contentRevision, current.contentRevision);
    EXPECT_NE(original.sourceGeneration, current.sourceGeneration);
    ASSERT_EQ(VN_OK, streams.BeginReplacement(request, &retiring));
    EXPECT_FALSE(previous.expired());
    ASSERT_TRUE(streams.CancelReplacement(first));
    streams.SyncServe();
    EXPECT_FALSE(previous.expired());
    ASSERT_TRUE(streams.CancelReplacement(retiring));
    streams.SyncServe();
    ASSERT_TRUE(WaitUntil([&] { return previous.expired(); }));
    auto next = PcmRange(samples, 64);
    ASSERT_EQ(VN_OK, streams.ResolvePackSource(next, &current));
    ASSERT_EQ(original.fileIndex, current.fileIndex);
    ASSERT_EQ(original.contentRevision, current.contentRevision);
    EXPECT_EQ(VN_STALE_HANDLE, streams.BeginReplacement(request, &reused));
    request = ReplacementAt(current);
    // Even a wrapped ring generation cannot revive a preparation owner.
    streams.RingOf(first.slot)->generation.store(UINT32_MAX, std::memory_order_relaxed);
    ASSERT_EQ(VN_OK, streams.BeginReplacement(request, &reused));
    EXPECT_EQ(first.slot, reused.slot);
    EXPECT_NE(first.generation, reused.generation);
    EXPECT_EQ(Manager::PreparationState::Invalid, streams.QueryReplacement(first));
    EXPECT_FALSE(streams.CancelReplacement(first));
    EXPECT_EQ(Manager::PreparationState::Preparing, streams.QueryReplacement(reused));
    EXPECT_TRUE(streams.CancelReplacement(reused));
    streams.SyncServe();
}

TEST(StreamRegister, ReplacementIntegrityFailureWinsOverBufferedFrames) {
    using Manager = harken::StreamManager;
    using Access = harken::detail::StreamManagerTestAccess;
    harken::EngineConfig config{};
    config.maxStreams = 1;
    config.streamRingFrames = 64;
    Manager streams(config);
    streams.SetThrottled(true);
    auto source = std::make_shared<ControlledSource>();
    const auto range = PcmRange(ServiceSamples(64, 0), 8, source);
    source->bytes[8 * sizeof(float)] ^= 1;
    Manager::StreamFacts facts{};
    ASSERT_EQ(VN_OK, streams.ResolvePackSource(range, &facts));
    auto request = ReplacementAt(facts);
    request.prebufferTargetFrames = 1;
    Manager::PreparedToken token{};
    ASSERT_EQ(VN_OK, streams.BeginReplacement(request, &token));
    streams.SyncServe();
    Access::ServeSlots(streams);
    EXPECT_EQ(8u, streams.RingOf(token.slot)->ReadAvailable());
    EXPECT_EQ(Manager::PreparationState::Failed, streams.QueryReplacement(token));
    Manager::PreparedStream taken{};
    EXPECT_EQ(VN_DEVICE_ERROR, streams.TakeReplacement(token, &taken));
    EXPECT_TRUE(streams.CancelReplacement(token));
    streams.SyncServe();

}

TEST(StreamRegister, ReplacementPrivateFailureRollsBackSourcePin) {
    using Manager = harken::StreamManager;
    using Access = harken::detail::StreamManagerTestAccess;
    harken::EngineConfig config{};
    config.maxStreams = 1;
    config.streamRingFrames = 1024;
    Manager streams(config);
    const auto samples = ServiceSamples(1024, 0);
    const auto range = PcmRange(samples, 64);
    Manager::StreamFacts facts{};
    ASSERT_EQ(VN_OK, streams.ResolvePackSource(range, &facts));
    Access::SetCommitPageLimit(streams, 0);
    Manager::PreparedToken token{};
    EXPECT_EQ(VN_BACKPRESSURE, streams.BeginReplacement(ReplacementAt(facts), &token));
    EXPECT_EQ(Manager::PreparationState::Invalid, streams.QueryReplacement(token));
    EXPECT_EQ(1u, streams.FreeSlotCount());
    Access::ExhaustSourceGenerations(streams);
    Manager::StreamFacts unchanged{};
    EXPECT_EQ(VN_BACKPRESSURE, streams.ResolvePackSource(PcmRange(samples, 64), &unchanged));
    ASSERT_EQ(VN_OK, streams.ResolvePackSource(range, &unchanged));
    EXPECT_EQ(facts.sourceGeneration, unchanged.sourceGeneration);
}

TEST(StreamRegister, ContinuousConsumptionDoesNotStarveAnotherStream) {
    auto config = MakeNullConfig(2, 64, kRate);
    config.maxStreams = 2;
    config.streamRingFrames = 8;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& streams = session.Engine()->streams;
    using Access = harken::detail::StreamManagerTestAccess;
    streams.SetThrottled(true);
    std::uint32_t files[2]{};
    std::uint64_t tokens[2]{};
    const std::array inputs{std::make_shared<ObservedSource>(), std::make_shared<ObservedSource>()};
    for (std::uint32_t i = 0; i < 2; ++i) {
        const auto range = PcmRange({0.25f, 0.25f}, 1, inputs[i]);
        harken::StreamManager::StreamFacts facts;
        ASSERT_EQ(VN_OK, streams.ResolvePackSource(range, &facts));
        files[i] = facts.fileIndex;
        ASSERT_TRUE(streams.PrepareSlotWorkingSet(i, 1));
        ASSERT_EQ(VN_OK, streams.ActivateSlot(i, files[i], 0, 0, 2, 0, &tokens[i]));
    }
    streams.SyncServe();

    std::atomic<std::uint32_t> firstReads{0};
    std::uint32_t firstReadsWhenSecondServed = UINT32_MAX;
    {
        ReadObserver first(inputs[0], [&] {
            if (firstReads.fetch_add(1) + 1 < 64) {
                auto* ring = streams.RingOf(0);
                ring->AdvanceRead(ring->ReadAvailable());
            }
        }, nullptr, false, sizeof(float));
        ReadObserver second(inputs[1], [&] {
            if (firstReadsWhenSecondServed == UINT32_MAX)
                firstReadsWhenSecondServed = firstReads.load();
        }, nullptr, false, sizeof(float));
        Access::ServeSlots(streams);
    }
    EXPECT_LT(firstReadsWhenSecondServed, 64u);
    for (std::uint32_t i = 0; i < 2; ++i) {
        auto* ring = streams.RingOf(i);
        const float* planes[harken::kMaxChannels]{};
        ASSERT_GT(ring->ContiguousRead(planes), 0u);
        EXPECT_EQ(0.25f, planes[0][0]);
        ASSERT_TRUE(streams.RetirePreparedSlot(ring, tokens[i]));
    }
    streams.SyncServe();
    EXPECT_EQ(2u, streams.FreeSlotCount());
    EXPECT_EQ(0u, streams.PendingRequestCountForTest());
}

TEST(StreamRegister, AdjacentStreamServicePreservesSamplesAcrossTailAndLoop) {
    using Access = harken::detail::StreamManagerTestAccess;
    for (bool sharedFile : {false, true}) {
        SCOPED_TRACE(sharedFile);
        auto config = MakeNullConfig(3, 64, kRate);
        config.maxStreams = 3;
        config.streamRingFrames = 128;
        config.prebufferMs = 1;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto& streams = session.Engine()->streams;
        streams.SetThrottled(true);
        streams.SyncServe();
        const unsigned assetCount = sharedFile ? 2 : 3;
        const unsigned lengths[] = {sharedFile ? 253u : 237u,
                                    sharedFile ? 229u : 251u, 229u};
        std::array<std::vector<float>, 3> sources;
        std::array<std::shared_ptr<harken::PackMediaRange>, 3> ranges;
        std::uint32_t files[3]{};
        std::uint64_t tokens[3]{};
        for (unsigned asset = 0; asset < assetCount; ++asset) {
            sources[asset] = ServiceSamples(lengths[asset], asset * 256);
            ranges[asset] = PcmRange(sources[asset], asset == 1 ? 32 : 16);
            harken::StreamManager::StreamFacts facts;
            ASSERT_EQ(VN_OK, streams.ResolvePackSource(ranges[asset], &facts));
            files[asset] = facts.fileIndex;
        }
        std::array<std::vector<float>, 3> expected;
        for (unsigned slot = 0; slot < 3; ++slot) {
            const unsigned asset = sharedFile ? (slot == 2 ? 1 : 0) : slot;
            const unsigned start = sharedFile && slot == 1 ? 32 : 0;
            const bool loop = sharedFile && slot < 2;
            const auto& source = sources[asset];
            if (loop) {
                expected[slot].insert(expected[slot].end(), source.begin() + start,
                                      source.begin() + 176);
                expected[slot].insert(expected[slot].end(), source.begin() + 48,
                                      source.end());
            } else {
                expected[slot].assign(source.begin() + start, source.end());
            }
            ASSERT_TRUE(streams.PrepareSlotWorkingSet(slot, 1));
            ASSERT_EQ(VN_OK, streams.ActivateSlot(slot, files[asset], start,
                loop ? 48 : 0, loop ? 176 : source.size(), loop ? 2 : 1, &tokens[slot]));
        }
        Access::ServeSlots(streams);
        for (unsigned slot = 0; slot < 3; ++slot)
            ASSERT_EQ(128u, streams.RingOf(slot)->ReadAvailable());
        std::size_t positions[3]{};
        for (unsigned round = 0; round < 16; ++round) {
            bool remaining = false;
            for (unsigned slot = 0; slot < 3; ++slot) {
                if (positions[slot] == expected[slot].size()) continue;
                remaining = true;
                auto& ring = *streams.RingOf(slot);
                const auto count = std::min(64u, ring.ReadAvailable());
                ASSERT_GT(count, 0u);
                ExpectAndConsume(ring, expected[slot], positions[slot], count);
                ASSERT_FALSE(::testing::Test::HasFatalFailure());
            }
            if (!remaining) break;
            Access::ServeSlots(streams);
        }
        for (unsigned slot = 0; slot < 3; ++slot) {
            EXPECT_EQ(expected[slot].size(), positions[slot]);
            EXPECT_EQ(0u, streams.RingOf(slot)->ReadAvailable());
            EXPECT_EQ(harken::StreamTerminalReason::NaturalEnd,
                      streams.RingOf(slot)->TerminalReason());
            ASSERT_TRUE(streams.RetirePreparedSlot(streams.RingOf(slot), tokens[slot]));
        }
        streams.SyncServe();
    }
}

TEST(StreamRegister, AdjacentStreamIntegrityFailureDoesNotStopHealthyNeighbor) {
    using Access = harken::detail::StreamManagerTestAccess;
    enum class Fault { ShortRead, Checksum, NonFinite };
    for (unsigned badSlot : {0u, 1u})
    for (const auto fault : {Fault::ShortRead, Fault::Checksum, Fault::NonFinite}) {
        SCOPED_TRACE(badSlot);
        SCOPED_TRACE(static_cast<unsigned>(fault));
        auto config = MakeNullConfig(2, 64, kRate);
        config.maxStreams = 2;
        config.streamRingFrames = 128;
        config.prebufferMs = 1;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto& streams = session.Engine()->streams;
        streams.SetThrottled(true);
        streams.SyncServe();
        std::array<std::vector<float>, 2> sources;
        std::uint32_t files[2]{};
        std::uint64_t tokens[2]{};
        const auto observed = std::make_shared<ObservedSource>();
        for (unsigned slot = 0; slot < 2; ++slot) {
            const unsigned chunkFrames = slot == 0 ? 16 : 32;
            sources[slot] = ServiceSamples(512, slot * 512);
            const auto input = slot == badSlot ? observed : std::make_shared<ControlledSource>();
            const auto range = PcmRange(sources[slot], chunkFrames, input);
            if (slot == badSlot && fault == Fault::Checksum) input->bytes[128 * sizeof(float)] ^= 1;
            if (slot == badSlot && fault == Fault::NonFinite) {
                const float nonfinite = std::numeric_limits<float>::quiet_NaN();
                std::memcpy(input->bytes.data() + 128 * sizeof(float), &nonfinite, sizeof(float));
                auto changed = sources[slot];
                changed[128] = nonfinite;
                range->chunkChecksums[128 / chunkFrames] = harken::PackPcmChunkFingerprint(changed.data() + 128, chunkFrames);
            }
            harken::StreamManager::StreamFacts facts;
            ASSERT_EQ(VN_OK, streams.ResolvePackSource(range, &facts));
            files[slot] = facts.fileIndex;
            ASSERT_TRUE(streams.PrepareSlotWorkingSet(slot, 1));
            ASSERT_EQ(VN_OK, streams.ActivateSlot(slot, files[slot], 0, 0, 512, 1, &tokens[slot]));
        }
        bool failReads = false;
        unsigned reads = 0;
        ReadObserver observer(observed, [&] { ++reads; }, &failReads,
                              false, fault == Fault::ShortRead ? (badSlot == 0 ? 16 : 32) * sizeof(float) : SIZE_MAX);
        Access::ServeSlots(streams);
        std::size_t positions[2]{};
        for (unsigned slot = 0; slot < 2; ++slot) {
            ASSERT_EQ(128u, streams.RingOf(slot)->ReadAvailable());
            ExpectAndConsume(*streams.RingOf(slot), sources[slot], positions[slot], 64);
            ASSERT_FALSE(::testing::Test::HasFatalFailure());
        }
        // Cached invalid bytes must fail without retrying the provider.
        reads = 0;
        failReads = true;
        Access::ServeSlots(streams);
        for (unsigned slot = 0; slot < 2; ++slot) {
            auto& ring = *streams.RingOf(slot);
            const bool bad = slot == badSlot;
            EXPECT_EQ(bad ? harken::StreamTerminalReason::IntegrityAbort
                          : harken::StreamTerminalReason::None, ring.TerminalReason());
            EXPECT_EQ(bad ? 128u : 192u, ring.writeIndex.load(std::memory_order_acquire));
            ExpectAndConsume(ring, sources[slot], positions[slot], bad ? 64 : 128);
            ASSERT_FALSE(::testing::Test::HasFatalFailure());
        }
        Access::ServeSlots(streams);
        if (fault != Fault::ShortRead) EXPECT_EQ(0u, reads);
        EXPECT_EQ(0u, streams.RingOf(badSlot)->ReadAvailable());
        const unsigned healthy = 1 - badSlot;
        ExpectAndConsume(*streams.RingOf(healthy), sources[healthy], positions[healthy], 128);
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
        for (unsigned slot = 0; slot < 2; ++slot)
            ASSERT_TRUE(streams.RetirePreparedSlot(streams.RingOf(slot), tokens[slot]));
        streams.SyncServe();
    }
}

TEST(StreamRegister, StreamReadExceptionFailsServeAndRetriesVerifiedData) {
    using Access = harken::detail::StreamManagerTestAccess;
    auto config = MakeNullConfig(2, 64, kRate);
    config.maxStreams = 2;
    config.streamRingFrames = 128;
    config.prebufferMs = 1;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& streams = session.Engine()->streams;
    streams.SetThrottled(true);
    streams.SyncServe();
    std::array<std::vector<float>, 2> sources;
    std::uint32_t files[2]{};
    std::uint64_t tokens[2]{};
    const auto observed = std::make_shared<ObservedSource>();
    for (unsigned slot = 0; slot < 2; ++slot) {
        sources[slot] = ServiceSamples(512, slot * 512);
        const auto input = slot == 1 ? observed : std::make_shared<ControlledSource>();
        const auto range = PcmRange(sources[slot], slot == 0 ? 16 : 32, input);
        harken::StreamManager::StreamFacts facts;
        ASSERT_EQ(VN_OK, streams.ResolvePackSource(range, &facts));
        files[slot] = facts.fileIndex;
        ASSERT_TRUE(streams.PrepareSlotWorkingSet(slot, 1));
        ASSERT_EQ(VN_OK, streams.ActivateSlot(slot, files[slot], 0, 0, 512, 1, &tokens[slot]));
    }
    bool throwReads = false;
    ReadObserver observer(observed, [&] {
        if (throwReads) throw std::ios_base::failure("injected read failure");
    }, nullptr, true, 32 * sizeof(float));
    Access::ServeSlots(streams);
    std::size_t positions[2]{};
    for (unsigned slot = 0; slot < 2; ++slot) {
        ASSERT_EQ(128u, streams.RingOf(slot)->ReadAvailable());
        ExpectAndConsume(*streams.RingOf(slot), sources[slot], positions[slot], 64);
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
    }
    {
        // The source overwrites private read bytes before this failure escapes.
        throwReads = true;
        streams.SyncServe();
        // Every attempted read fails until quiescence, including an automatic
        // pass that may run before this explicit request reaches the worker.
        streams.SetThrottled(false);
        EXPECT_EQ(VN_BAD_STREAM_FILE, Access::ServeAndWait(streams));
        streams.SetThrottled(true);
        streams.SyncServe();
        EXPECT_EQ(harken::StreamWorkerState::Ready, streams.WorkerState());
        for (unsigned slot = 0; slot < 2; ++slot) {
            EXPECT_EQ(harken::StreamTerminalReason::None, streams.RingOf(slot)->TerminalReason());
            EXPECT_TRUE(Access::StagedDataMatchesVerifiedChunk(streams, slot));
        }
        EXPECT_EQ(128u, streams.RingOf(1)->writeIndex.load(std::memory_order_acquire));
    }
    throwReads = false;
    Access::ServeSlots(streams);
    for (unsigned slot = 0; slot < 2; ++slot) {
        ExpectAndConsume(*streams.RingOf(slot), sources[slot], positions[slot], 128);
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
    }
    Access::ServeSlots(streams);
    for (unsigned slot = 0; slot < 2; ++slot) {
        ExpectAndConsume(*streams.RingOf(slot), sources[slot], positions[slot], 128);
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
        EXPECT_EQ(320u, positions[slot]);
        ASSERT_TRUE(streams.RetirePreparedSlot(streams.RingOf(slot), tokens[slot]));
    }
    streams.SyncServe();
}

TEST(StreamRegister, ConsumptionDuringReadKeepsServiceBudgetBounded) {
    using Access = harken::detail::StreamManagerTestAccess;
    auto config = MakeNullConfig(2, 64, kRate);
    config.maxStreams = 2;
    config.streamRingFrames = 128;
    config.prebufferMs = 1;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& streams = session.Engine()->streams;
    streams.SetThrottled(true);
    streams.SyncServe();
    std::array<std::vector<float>, 2> sources;
    std::uint32_t files[2]{};
    std::uint64_t tokens[2]{};
    const auto observed = std::make_shared<ObservedSource>();
    for (unsigned slot = 0; slot < 2; ++slot) {
        sources[slot] = ServiceSamples(512, slot * 512);
        const auto input = slot == 0 ? observed : std::make_shared<ControlledSource>();
        const auto range = PcmRange(sources[slot], slot == 0 ? 16 : 32, input);
        harken::StreamManager::StreamFacts facts;
        ASSERT_EQ(VN_OK, streams.ResolvePackSource(range, &facts));
        files[slot] = facts.fileIndex;
        ASSERT_TRUE(streams.PrepareSlotWorkingSet(slot, 1));
        ASSERT_EQ(VN_OK, streams.ActivateSlot(slot, files[slot], 0, 0, 512, 1, &tokens[slot]));
    }
    std::size_t positions[2]{};
    bool consumeOnRead = false;
    ReadObserver observer(observed, [&] {
        if (consumeOnRead) {
            auto& ring = *streams.RingOf(0);
            ExpectAndConsume(ring, sources[0], positions[0], ring.ReadAvailable());
        }
    }, nullptr, false, 16 * sizeof(float));
    Access::ServeSlots(streams);
    std::uint64_t beforeWrite[2]{};
    std::uint32_t budgets[2]{};
    for (unsigned slot = 0; slot < 2; ++slot) {
        auto& ring = *streams.RingOf(slot);
        ASSERT_EQ(128u, ring.ReadAvailable());
        ExpectAndConsume(ring, sources[slot], positions[slot], 64);
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
        beforeWrite[slot] = ring.writeIndex.load(std::memory_order_acquire);
        budgets[slot] = ring.WriteAvailable();
    }
    consumeOnRead = true;
    Access::ServeSlots(streams);
    consumeOnRead = false;
    ASSERT_FALSE(::testing::Test::HasFatalFailure());
    for (unsigned slot = 0; slot < 2; ++slot) {
        auto& ring = *streams.RingOf(slot);
        const auto published = ring.writeIndex.load(std::memory_order_acquire) - beforeWrite[slot];
        EXPECT_GT(published, 0u);
        EXPECT_LE(published, budgets[slot]);
        EXPECT_EQ(harken::StreamTerminalReason::None, ring.TerminalReason());
        ExpectAndConsume(ring, sources[slot], positions[slot], ring.ReadAvailable());
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
        EXPECT_EQ(beforeWrite[slot] + published, positions[slot]);
        ASSERT_TRUE(streams.RetirePreparedSlot(streams.RingOf(slot), tokens[slot]));
    }
    streams.SyncServe();
}

TEST(StreamRegister, VorbisSeekUsesPacketRingWithoutCommittingPcmPlanes) {
    EngineSession session(MakeNullConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    using Access = harken::detail::StreamManagerTestAccess;
    Access::SetCommitPageLimit(engine.streams, 0);
    const auto fixture = harken::test::MakeVorbisFixture(1, false, 0, 0, 4096, true, 173);
    const auto path = TempPath("vorbis-seek-packet-ring.media");
    WriteFileBytes(path, fixture.media);
    auto range = std::make_shared<harken::PackMediaRange>();
    range->source = harken::OpenStreamByteSource(path.c_str());
    range->sampleRate = 48000;
    range->channelCount = 1;
    range->frameCount = fixture.reference.size();
    harken::PCMRegistry::PreparedPackSamples samples;
    ASSERT_EQ(VN_OK, engine.registry.PrepareStreamVorbis(harkentest::ObjectId(7031), range, fixture.media.size(),
        harken::Fnv1a64(fixture.media.data(), fixture.media.size()), SIZE_MAX, &samples));
    harken::StreamManager::StreamFacts facts{};
    ASSERT_EQ(VN_OK, engine.streams.ResolvePackSource(range, &facts));

    constexpr std::uint64_t target = 117;
    std::uint32_t slot = UINT32_MAX;
    std::uint64_t token = 0;
    harken::StreamRing* ring = nullptr;
    ASSERT_EQ(VN_OK, engine.streams.PrepareSeekSlot(facts.fileIndex, facts.contentRevision,
        target, 1, &slot, &ring, &token));
    ASSERT_NE(nullptr, ring->packetDecoder);
    harken::PCMView view;
    ASSERT_EQ(harken::StreamDecodeResult::Ready, ring->packetDecoder->ReadStream(*ring, 16, 0, view));
    ASSERT_EQ(16u, view.frames);
    for (unsigned n = 0; n < view.frames; ++n)
        EXPECT_NEAR(fixture.reference[target + n], view.ReadSample(0, n), 0.0002f);
    EXPECT_EQ(0u, Access::CommittedBytes(engine.streams));
    EXPECT_TRUE(engine.streams.RetirePreparedSlot(ring, token));
}

TEST(StreamRegister, PendingReferencePreservesWideBackingThroughNarrowStartsAndRollback) {
    auto config = MakeNullConfig(4, 256, kRate);
    config.maxStreams = 4;
    config.streamRingFrames = 1024;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& streams = session.Engine()->streams;
    using RingAccess = harken::detail::StreamManagerTestAccess;
    const auto wideRange = PcmRange(std::vector<float>(8192, 0.25f), 256, std::make_shared<ControlledSource>(), 2);
    auto monoSource = std::make_shared<ControlledSource>();
    monoSource->maxRead = 256 * sizeof(float);
    const auto monoRange = PcmRange(ServiceSamples(4096, 0), 256, monoSource);
    harken::StreamManager::StreamFacts wide{}, mono{};
    ASSERT_EQ(VN_OK, streams.ResolvePackSource(wideRange, &wide));
    ASSERT_EQ(VN_OK, streams.ResolvePackSource(monoRange, &mono));
    ASSERT_TRUE(streams.AcquirePendingRef(wide.fileIndex));
    std::array<std::uint64_t, 2> monoTokens{};
    for (std::uint32_t slot = 0; slot < 2; ++slot) {
        ASSERT_TRUE(streams.PrepareSlotWorkingSet(slot, 1));
        ASSERT_EQ(VN_OK, streams.ActivateSlot(slot, mono.fileIndex, 0, 0, 4096, 1, &monoTokens[slot]));
    }
    const auto bytes = RingAccess::CommittedBytes(streams);
    RingAccess::SetCommitPageLimit(streams, 0);
    for (std::uint32_t retry = 0; retry < 8; ++retry) {
        std::uint32_t slot = UINT32_MAX;
        ASSERT_TRUE(streams.PeekPreparedFreeSlot(2, &slot));
        EXPECT_EQ(2u, slot);
        std::uint64_t token = 0;
        ASSERT_EQ(VN_OK, streams.ActivateSlot(slot, wide.fileIndex, 0, 0, 4096, 1, &token));
        ASSERT_TRUE(streams.RetirePreparedSlot(streams.RingOf(slot), token));
        EXPECT_EQ(bytes, RingAccess::CommittedBytes(streams));
    }
    std::uint32_t rollbackSlot = UINT32_MAX;
    ASSERT_TRUE(streams.PeekPreparedFreeSlot(2, &rollbackSlot));
    ASSERT_EQ(2u, rollbackSlot);
    std::uint64_t rollbackToken = 0;
    ASSERT_EQ(VN_OK, streams.ActivateSlot(rollbackSlot, wide.fileIndex, 0, 0, 4096, 1, &rollbackToken));
    monoSource->gate->offset.store(1024 * sizeof(float));
    ReleaseReadGate release{*monoSource->gate};
    streams.RingOf(0)->AdvanceRead(1024);
    ASSERT_TRUE(WaitUntil([&] { return monoSource->gate->entered.load(); }));
    harken::SetStreamWorkerStallReleaseForTests(false);
    const auto stalls = harken::StreamWorkerStallEntriesForTests();
    harken::SetStreamRequestFaultForTests(harken::StreamRequestFault::WorkerStall);
    const bool stalled = WaitUntil([&] { return harken::StreamWorkerStallEntriesForTests() > stalls; });
    if (!stalled) {
        harken::SetStreamRequestFaultForTests(harken::StreamRequestFault::None);
        harken::SetStreamWorkerStallReleaseForTests(true);
    }
    ASSERT_TRUE(stalled);
    EXPECT_TRUE(streams.RetirePreparedSlot(streams.RingOf(rollbackSlot), rollbackToken));
    std::atomic<bool> reaped{false};
    bool available = false;
    std::uint32_t readySlot = UINT32_MAX;
    std::thread peek([&] {
        available = streams.PeekPreparedFreeSlot(2, &readySlot);
        reaped.store(true, std::memory_order_release);
    });
    const bool queued = WaitUntil([&] { return streams.PendingRequestCountForTest() != 0; });
    harken::SetStreamRequestFaultForTests(harken::StreamRequestFault::None);
    harken::SetStreamWorkerStallReleaseForTests(true);
    const bool independent = WaitUntil([&] { return reaped.load(std::memory_order_acquire); });
    if (!independent) monoSource->gate->release.store(true);
    peek.join();
    EXPECT_TRUE(queued);
    EXPECT_TRUE(independent);
    EXPECT_TRUE(available);
    EXPECT_EQ(2u, readySlot);
    monoSource->gate->release.store(true);
    ASSERT_TRUE(streams.RetirePreparedSlot(streams.RingOf(0), monoTokens[0]));
    ASSERT_TRUE(WaitUntil([&] {
        streams.SyncServe();
        return streams.RingOf(0)->state.load() == harken::StreamSlotState::Free;
    }));
    ASSERT_EQ(harken::StreamSlotState::Active, streams.RingOf(1)->state.load());
    ASSERT_TRUE(streams.PeekPreparedFreeSlot(2, &readySlot));
    ASSERT_EQ(0u, readySlot);
    std::uint64_t reusedToken = 0;
    ASSERT_EQ(VN_OK, streams.ActivateSlot(readySlot, wide.fileIndex, 0, 0, 4096, 1, &reusedToken));
    EXPECT_EQ(bytes, RingAccess::CommittedBytes(streams));
    ASSERT_TRUE(streams.RetirePreparedSlot(streams.RingOf(readySlot), reusedToken));
    streams.ReleasePendingRef(wide.fileIndex);
    streams.SyncServe();

}

} // namespace

TEST(StreamRegister, StreamObservationsMeasureProviderCallsCacheFailuresAndReuse) {
    using Manager = harken::StreamManager;
    class ObservedSource final : public ControlledSource {
    public:
        unsigned failure = 0;
        mutable std::atomic<std::uint64_t> lastOffset{0}, lastRequest{0}, lastBytes{0}, totalBytes{0};
        harken::StreamReadResult ReadAt(std::uint64_t offset, void* data, std::size_t count,
            harken::StreamReadCancellation cancel) const override {
            lastOffset = offset; lastRequest = count; lastBytes = 0;
            if (failure == 2) { ++reads; return {}; }
            if (failure == 4) { ++reads; throw std::runtime_error("provider failed"); }
            const auto result = ControlledSource::ReadAt(offset, data, count, cancel);
            lastBytes = result.bytes; totalBytes += result.bytes;
            return result;
        }
    };
    for (const unsigned failure : {0u, 2u, 3u, 4u}) {
        SCOPED_TRACE(failure);
        auto config = harkentest::MakeNullConfig(1, 64, 48000);
        config.maxStreams = 1;
        config.streamRingFrames = 64;
        config.prebufferMs = 1;
        harkentest::EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto& streams = session.Engine()->streams;
        streams.SetThrottled(true);
        auto source = std::make_shared<ObservedSource>();
        const auto range = PcmRange(ServiceSamples(8192, 0), 64, source);
        source->maxRead = failure == 0 ? SIZE_MAX : 17;
        Manager::StreamFacts facts{};
        ASSERT_EQ(VN_OK, streams.ResolvePackSource(range, &facts));
        source->reads = 0; source->totalBytes = 0; source->failure = failure;
        if (failure == 3) {
            source->bytes.front() ^= 1;
        }
        ASSERT_TRUE(streams.PrepareSlotWorkingSet(0, 1));
        std::uint64_t token = 0;
        streams.SetThrottled(false);
        EXPECT_EQ(failure == 4 ? VN_BAD_STREAM_FILE : VN_OK,
            streams.ActivateSlot(0, facts.fileIndex, 0, 0, facts.frameCount, 1, &token));
        streams.SyncServe();
        streams.SetThrottled(true);
        streams.SyncServe();
        // Late subscribers receive the completed job and whole-generation
        // totals, including provider work performed while no session existed.
        const auto monitor = harkentest::monitor::OpenIdentityEvents(4);
        streams.PublishPlaybackObservations();
        auto rows = harkentest::monitor::ReadExecutionEvents<VnMonitorStreamFactV1>(monitor);
        ASSERT_FALSE(rows.empty());
        const auto fact = rows.back().fact;
        EXPECT_EQ(token, fact.ringToken);
        EXPECT_EQ(facts.sourceGeneration, fact.sourceGeneration);
        EXPECT_EQ(source->reads.load(), fact.totalReadCalls);
        EXPECT_EQ(source->totalBytes.load(), fact.totalReadBytes);
        EXPECT_EQ(source->lastOffset.load(), fact.readOffset);
        EXPECT_EQ(source->lastRequest.load(), fact.readRequestedBytes);
        EXPECT_EQ(source->lastBytes.load(), fact.lastReadBytes);
        EXPECT_GT(fact.readCalls, 0u);
        EXPECT_GE(fact.readEndNs - fact.readBeginNs, fact.readCostNs);
        EXPECT_EQ(failure ? failure : 1u, fact.readStatus);
        EXPECT_EQ(0u, fact.audioBlock);
        Manager::PlaybackObservation state{};
        ASSERT_TRUE(streams.CapturePlayback(token, &state));
        EXPECT_EQ(failure == 4 ? Manager::PreparationState::Preparing :
            failure ? Manager::PreparationState::Failed : Manager::PreparationState::Ready, state.state);
        if (!failure) {
            auto* ring = streams.RingOf(0);
            const auto before = fact.totalReadCalls;
            ring->readIndex.store(ring->writeIndex.load(), std::memory_order_release);
            streams.SetThrottled(false);
            streams.SyncServe();
            streams.SetThrottled(true);
            streams.PublishPlaybackObservations();
            rows = harkentest::monitor::ReadExecutionEvents<VnMonitorStreamFactV1>(monitor);
            ASSERT_FALSE(rows.empty());
            EXPECT_GT(rows.back().fact.readSequence, fact.readSequence);
            EXPECT_EQ(0u, rows.back().fact.readCalls);
            EXPECT_EQ(0u, rows.back().fact.readCostNs);
            EXPECT_EQ(0u, rows.back().fact.readStatus);
            EXPECT_EQ(before, rows.back().fact.totalReadCalls);
            ASSERT_TRUE(ring->MarkEndOfData(harken::StreamTerminalReason::ProducerFailure));
            ASSERT_TRUE(streams.CapturePlayback(token, &state));
            EXPECT_EQ(Manager::PreparationState::Failed, state.state);
            EXPECT_EQ(harken::StreamTerminalReason::ProducerFailure, state.terminal);
        }
        ASSERT_TRUE(streams.RetirePreparedSlot(streams.RingOf(0), token));
        streams.SyncServe();
        EXPECT_FALSE(streams.CapturePlayback(token, &state));
        if (!failure) {
            std::uint64_t replacement = 0;
            ASSERT_EQ(VN_OK, streams.ActivateSlot(0, facts.fileIndex, 0, 0, facts.frameCount, 1, &replacement));
            EXPECT_NE(token, replacement);
            EXPECT_FALSE(streams.CapturePlayback(token, &state));
            ASSERT_TRUE(streams.CapturePlayback(replacement, &state));
            streams.PublishPlaybackObservations();
            rows = harkentest::monitor::ReadExecutionEvents<VnMonitorStreamFactV1>(monitor);
            ASSERT_FALSE(rows.empty());
            EXPECT_EQ(replacement, rows.back().fact.ringToken);
            EXPECT_EQ(0u, rows.back().fact.totalReadCalls);
            EXPECT_EQ(0u, rows.back().fact.readSequence);
            ASSERT_TRUE(streams.RetirePreparedSlot(streams.RingOf(0), replacement));
            streams.SyncServe();
        }
        EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(monitor));
    }
}
