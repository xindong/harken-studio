// Vn_RegisterStreamFile / Vn_UnregisterStreamFile validation: the
// streaming thread performs the open and the header/TOC/checksum-table
// verification during the (blocking) call, so every refusal here is
// observable synchronously and must leave no trace behind. Also covers
// the cross-namespace exclusivity with Vn_RegisterPCM — one VnSoundId
// names one asset, resident or streamed, never both.
#include <harken/HarkenDevelopment.h>
#include "AllocationProbe.h"
#include "Common/ObjectIdTestSupport.h"
#include "Common/StreamBuilder.h"
#include "Common/VorbisFixture.h"
#include "Common/TestUtil.h"
#include "Common/MonitorExecutionTestSupport.h"

#include "harken/media/ExternalMediaFile.h"
#include "harken/media/PackFormatV2.h"
#include "harken/media/SmfPlayback.h"
#include "harken/media/StreamManager.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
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
    static std::shared_ptr<const StreamByteSource>& Input(StreamManager& manager, std::uint32_t file) {
        return manager.m_files[file]->source;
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
        const auto bytes = hkPackStreamFileChunkBytes(file.chunkFrames, file.toc.channelCount);
        return source.stagedChunk < file.Checksums().size() &&
            source.window.selectedOffset + bytes <= source.window.storage.size() * sizeof(float) &&
            Fnv1a64(source.window.Selected(), static_cast<std::size_t>(bytes)) ==
                file.Checksums()[source.stagedChunk];
    }
};
} // namespace harken::detail

namespace {

using harkentest::BuildStreamBytes;
using harkentest::EngineSession;
using harkentest::MakeNullConfig;
using harkentest::StreamSpec;
using harkentest::WriteFileBytes;

constexpr std::uint32_t kRate = 48000;

struct StreamRequestFaultGuard {
    explicit StreamRequestFaultGuard(harken::StreamRequestFault fault) {
        harken::SetStreamRequestFaultForTests(fault);
    }
    ~StreamRequestFaultGuard() {
        harken::SetStreamRequestFaultForTests(
            harken::StreamRequestFault::None);
    }
    StreamRequestFaultGuard(const StreamRequestFaultGuard&) = delete;
    StreamRequestFaultGuard& operator=(const StreamRequestFaultGuard&) =
        delete;
};

std::string TempPath(const std::string& name) {
    return std::string(HARKEN_TEMP_DIR "/") + name;
}

// Recomputes the header's tocChecksum from the (possibly patched) TOC
// entry and chunk-checksum table, so a test can alter a validated TOC
// field and prove the refusal comes from field validation rather than
// from the checksum tripping first.
void FixTocChecksum(std::vector<std::uint8_t>* bytes) {
    harken::StreamHeader header;
    ASSERT_TRUE(harken::ParseStreamHeader(bytes->data(), &header));
    const harken::StreamTocEntry entry = harken::ParseStreamTocEntry(
        bytes->data() + header.tocOffset);
    std::uint64_t checksum =
        harken::Fnv1a64(bytes->data() + header.tocOffset,
                       HK_PACK_STREAM_FILE_TOC_ENTRY_BYTES);
    checksum = harken::Fnv1a64(
        bytes->data() + static_cast<std::size_t>(entry.chunkChecksumOffset),
        static_cast<std::size_t>(entry.chunkCount) *
            HK_PACK_STREAM_FILE_CHUNK_CHECKSUM_BYTES,
        checksum);
    header.tocChecksum = checksum;
    harken::SerializeStreamHeader(header, bytes->data());
}

std::vector<std::uint8_t> MakeValidImage(VnObjectId soundId,
                                         std::size_t frames = 1000) {
    StreamSpec spec;
    spec.soundId = soundId;
    spec.sampleRate = kRate;
    spec.channelCount = 1;
    spec.chunkFrames = 256;
    const std::vector<float> tone =
        harkentest::MakeSine(frames, 500.0, kRate, 0.5f);
    return BuildStreamBytes(spec, tone);
}

class ReadObserver final {
    class Source final : public harken::StreamByteSource {
    public:
        std::shared_ptr<const harken::StreamByteSource> original;
        std::function<void()> callback;
        const bool* failReads = nullptr;
        std::size_t maxRead = SIZE_MAX;
        bool afterRead = false;
        std::uint64_t ByteCount() const noexcept override { return original->ByteCount(); }
        harken::StreamReadResult ReadAt(std::uint64_t offset, void* data, std::size_t size,
                                       harken::StreamReadCancellation cancel) const override {
            if (!afterRead) callback();
            if (failReads && *failReads) return {};
            const auto result = original->ReadAt(offset, data, std::min(size, maxRead), cancel);
            if (afterRead) callback();
            return result;
        }
    };
public:
    ReadObserver(std::shared_ptr<const harken::StreamByteSource>& input,
                 std::function<void()> callback, const bool* failReads = nullptr,
                 bool afterRead = false, std::size_t maxRead = SIZE_MAX)
        : input_(input), original_(input) {
        auto observed = std::make_shared<Source>();
        observed->original = original_;
        observed->callback = std::move(callback);
        observed->failReads = failReads;
        observed->maxRead = maxRead;
        observed->afterRead = afterRead;
        input_ = std::move(observed);
    }
    ~ReadObserver() { Restore(); }
    void Restore() {
        if (!restored_) { input_ = original_; restored_ = true; }
    }
private:
    std::shared_ptr<const harken::StreamByteSource>& input_;
    std::shared_ptr<const harken::StreamByteSource> original_;
    bool restored_ = false;
};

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

struct NativeSourceState {
    std::vector<std::uint8_t> bytes;
    ReadGate gate;
    std::atomic<unsigned> reads{0}, releases{0};
    bool cooperate = true;
    std::size_t maxRead = SIZE_MAX;
    std::thread::id releaseThread;
    static std::int32_t Read(void* context, std::uint64_t offset, void* destination,
        std::uint32_t count, std::uint32_t* outRead, const VnReadCancellationViewV1* cancel) {
        auto& self = *static_cast<NativeSourceState*>(context);
        self.reads.fetch_add(1);
        *outRead = 0;
        if (offset == self.gate.offset.load()) {
            self.gate.entered.store(true);
            while (!self.gate.release.load()) {
                if (self.cooperate && cancel->isCancelled(cancel->context)) return VN_BYTE_READ_CANCELLED;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        if (cancel->isCancelled(cancel->context)) return VN_BYTE_READ_CANCELLED;
        if (offset > self.bytes.size() || count > self.bytes.size() - offset) return VN_BYTE_READ_IO_ERROR;
        *outRead = static_cast<std::uint32_t>(std::min<std::size_t>(count, self.maxRead));
        std::memcpy(destination, self.bytes.data() + offset, *outRead);
        return VN_BYTE_READ_OK;
    }
    static void Release(void* context) {
        auto& self = *static_cast<NativeSourceState*>(context);
        self.releaseThread = std::this_thread::get_id();
        self.releases.fetch_add(1, std::memory_order_release);
    }
    VnByteSourceDescV1 Descriptor() {
        return {sizeof(VnByteSourceDescV1), 0, bytes.size(), this, &Read, &Release};
    }
};

TEST(StreamRegister, TwoFrameRingWakesRefillOnFirstConsumedFrame) {
    harken::StreamServiceWake wake;
    harken::StreamRing ring;
    ring.capacity = 2;
    ring.serviceWake = &wake;
    ring.PublishWrite(2);
    harken::StreamRefillWakeBatch block;
    ring.AdvanceRead(1);
    EXPECT_TRUE(wake.Wait(std::chrono::milliseconds(0)));
}

TEST(StreamRegister, BufferedRingsPublishReadsBeforeTheirSharedBlockWake) {
    harken::StreamServiceWake wake;
    harken::StreamRing rings[2];
    {
        harken::StreamRefillWakeBatch block;
        for (auto& ring : rings) {
            ring.capacity = 64;
            ring.serviceWake = &wake;
            ring.PublishWrite(64);
            ring.AdvanceRead(16);
            EXPECT_EQ(48u, ring.ReadAvailable());
        }
        EXPECT_FALSE(wake.Wait(std::chrono::milliseconds(0)));
    }
    EXPECT_TRUE(wake.Wait(std::chrono::milliseconds(0)));
    EXPECT_FALSE(wake.Wait(std::chrono::milliseconds(0)));
}

TEST(StreamRegister, RepeatedReadsWakeBeforeAnAlreadyBufferedRingRunsDry) {
    harken::StreamServiceWake wake;
    harken::StreamRing ring;
    ring.capacity = 64;
    ring.serviceWake = &wake;
    ring.PublishWrite(64);
    harken::StreamRefillWakeBatch block;
    ring.AdvanceRead(16);
    ring.AdvanceRead(16);
    EXPECT_FALSE(wake.Wait(std::chrono::milliseconds(0)));
    ring.AdvanceRead(16);
    EXPECT_EQ(16u, ring.ReadAvailable());
    EXPECT_TRUE(wake.Wait(std::chrono::milliseconds(0)));
}

TEST(StreamRegister, PublicSourceAdmissionCancelAndNamespaceStayResponsive) {
    NativeSourceState blocked, refused;
    const auto id = harkentest::ObjectId(17330);
    blocked.bytes = MakeValidImage(id);
    refused.bytes = blocked.bytes;
    blocked.gate.offset.store(0);
    blocked.cooperate = false;
    EngineSession session(MakeNullConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ReleaseReadGate release{blocked.gate};
    const auto healthyId = harkentest::ObjectId(17331);
    const auto path = TempPath("stream_sdk_source.stream");
    WriteFileBytes(path, MakeValidImage(healthyId));
    VnStreamSourceRequest healthy = 0;
    ASSERT_EQ(VN_OK, Vn_BeginStreamFile(healthyId, VN_STREAM_SOURCE_REGISTER, path.c_str(), &healthy));
    VnStreamSourceInfoV1 info{sizeof(info)};
    ASSERT_TRUE(WaitUntil([&] { return Vn_QueryStreamSource(healthy, &info) == VN_OK && info.state == VN_STREAM_SOURCE_READY; }));
    ASSERT_EQ(VN_OK, Vn_CommitStreamSource(healthy));
    VnPlayDesc play = harkentest::MakePlayDesc(healthyId);
    VnVoiceHandle voice = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &voice));
    auto desc = blocked.Descriptor();
    VnStreamSourceRequest pending = 0;
    ASSERT_EQ(VN_OK, Vn_BeginStreamSource(id, VN_STREAM_SOURCE_REGISTER, &desc, &pending));
    ASSERT_TRUE(WaitUntil([&] { return blocked.gate.entered.load(); }));
    EXPECT_EQ(VN_OK, Vn_Update());
    session.Engine()->nullBackend.Pump(1);
    EXPECT_EQ(VN_BACKPRESSURE, Vn_CommitStreamSource(pending));
    auto other = refused.Descriptor();
    VnStreamSourceRequest rejected = 99;
    EXPECT_EQ(VN_IN_USE, Vn_BeginStreamSource(id, VN_STREAM_SOURCE_REGISTER, &other, &rejected));
    EXPECT_EQ(0u, rejected);
    EXPECT_EQ(0u, refused.reads.load());
    EXPECT_EQ(0u, refused.releases.load());
    const std::vector<float> tone(64, 0.25f);
    auto pcm = harkentest::MonoDesc(tone, kRate);
    EXPECT_EQ(VN_IN_USE, Vn_RegisterPCM(id, &pcm));
    EXPECT_EQ(VN_OK, Vn_CancelStreamSource(pending));
    EXPECT_EQ(VN_STALE_HANDLE, Vn_QueryStreamSource(pending, &info));
    EXPECT_EQ(VN_STALE_HANDLE, Vn_CancelStreamSource(pending));
    EXPECT_EQ(VN_STALE_HANDLE, Vn_CommitStreamSource(pending));
    EXPECT_EQ(0u, blocked.releases.load());
    EXPECT_EQ(VN_OK, Vn_RegisterPCM(id, &pcm));
    blocked.gate.release.store(true);
    ASSERT_TRUE(WaitUntil([&] { return blocked.releases.load(std::memory_order_acquire) == 1; }));
    EXPECT_NE(std::this_thread::get_id(), blocked.releaseThread);
    other.flags = 1;
    rejected = 99;
    EXPECT_EQ(VN_INVALID_ARG, Vn_BeginStreamSource(harkentest::ObjectId(17332), 0, &other, &rejected));
    EXPECT_EQ(0u, rejected);
    EXPECT_EQ(0u, refused.reads.load());
    EXPECT_EQ(0u, refused.releases.load());
}

TEST(StreamRegister, PublicReadyFailureAndReplacementKeepIndependentOwnership) {
    NativeSourceState first, second, failed, stale;
    const auto a = harkentest::ObjectId(17333), b = harkentest::ObjectId(17334);
    first.bytes = MakeValidImage(a); first.maxRead = 7;
    second.bytes = MakeValidImage(b);
    failed.bytes = {0, 1, 2, 3};
    stale.bytes = first.bytes;
    EngineSession session(MakeNullConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto d1 = first.Descriptor(), d2 = second.Descriptor(), bad = failed.Descriptor();
    VnStreamSourceRequest one = 0, two = 0, replacement = 0;
    ASSERT_EQ(VN_OK, Vn_BeginStreamSource(a, 0, &d1, &one));
    ASSERT_EQ(VN_OK, Vn_BeginStreamSource(b, 0, &d2, &two));
    VnStreamSourceInfoV1 i1{sizeof(i1)}, i2{sizeof(i2)};
    ASSERT_TRUE(WaitUntil([&] { return Vn_QueryStreamSource(one, &i1) == VN_OK &&
        Vn_QueryStreamSource(two, &i2) == VN_OK && i1.state == VN_STREAM_SOURCE_READY && i2.state == VN_STREAM_SOURCE_READY; }));
    ASSERT_EQ(VN_OK, Vn_CommitStreamSource(one));
    EXPECT_EQ(VN_STALE_HANDLE, Vn_CommitStreamSource(one));
    ASSERT_EQ(VN_OK, Vn_BeginStreamSource(a, VN_STREAM_SOURCE_REPLACE, &bad, &replacement));
    ASSERT_TRUE(WaitUntil([&] { return Vn_QueryStreamSource(replacement, &i1) == VN_OK && i1.state == VN_STREAM_SOURCE_FAILED; }));
    EXPECT_EQ(VN_BAD_STREAM_FILE, Vn_CommitStreamSource(replacement));
    EXPECT_EQ(0u, failed.releases.load());
    harken::StreamManager::StreamFacts facts;
    EXPECT_TRUE(session.Engine()->streams.FindFile(a, &facts));
    EXPECT_EQ(1000u, facts.frameCount);
    EXPECT_EQ(VN_OK, Vn_CancelStreamSource(replacement));
    EXPECT_EQ(VN_OK, Vn_CancelStreamSource(two));
    ASSERT_TRUE(WaitUntil([&] { return failed.releases.load() == 1 && second.releases.load() == 1; }));
    EXPECT_EQ(0u, first.releases.load());
    auto staleDesc = stale.Descriptor();
    ASSERT_EQ(VN_OK, Vn_BeginStreamSource(a, VN_STREAM_SOURCE_REPLACE, &staleDesc, &replacement));
    ASSERT_TRUE(WaitUntil([&] { return Vn_QueryStreamSource(replacement, &i1) == VN_OK && i1.state == VN_STREAM_SOURCE_READY; }));
    EXPECT_EQ(VN_OK, Vn_UnregisterStreamFile(a));
    ASSERT_TRUE(WaitUntil([&] { return first.releases.load() == 1; }));
    EXPECT_EQ(VN_STALE_HANDLE, Vn_CommitStreamSource(replacement));
    EXPECT_EQ(VN_OK, Vn_QueryStreamSource(replacement, &i1));
    EXPECT_EQ(VN_STREAM_SOURCE_FAILED, i1.state);
    EXPECT_EQ(VN_STALE_HANDLE, i1.result);
    EXPECT_EQ(0u, stale.releases.load());
    EXPECT_EQ(VN_OK, Vn_CancelStreamSource(replacement));
    ASSERT_TRUE(WaitUntil([&] { return stale.releases.load() == 1; }));
}

TEST(StreamRegister, PublicFailedWorkerAndTermDiscardWithoutTokenReuse) {
    NativeSourceState old, current;
    const auto id = harkentest::ObjectId(17335);
    old.bytes = MakeValidImage(id); current.bytes = old.bytes;
    VnStreamSourceRequest oldToken = 0;
    {
        EngineSession session(MakeNullConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        auto desc = old.Descriptor();
        old.gate.offset.store(0);
        ReleaseReadGate release{old.gate};
        ASSERT_EQ(VN_OK, Vn_BeginStreamSource(id, 0, &desc, &oldToken));
        ASSERT_TRUE(WaitUntil([&] { return old.gate.entered.load(); }));
        harken::SetStreamRequestFaultForTests(harken::StreamRequestFault::WorkerLoop);
        const bool failed = WaitUntil([&] { return session.Engine()->streams.WorkerState() == harken::StreamWorkerState::Failed; });
        harken::SetStreamRequestFaultForTests(harken::StreamRequestFault::None);
        ASSERT_TRUE(failed);
        VnStreamSourceInfoV1 info{sizeof(info)};
        EXPECT_EQ(VN_OK, Vn_QueryStreamSource(oldToken, &info));
        EXPECT_EQ(VN_STREAM_SOURCE_FAILED, info.state);
        EXPECT_EQ(VN_DEVICE_ERROR, info.result);
        EXPECT_EQ(VN_OK, Vn_CancelStreamSource(oldToken));
        EXPECT_EQ(VN_STALE_HANDLE, Vn_QueryStreamSource(oldToken, &info));
    }
    EXPECT_EQ(1u, old.releases.load());
    {
        EngineSession session(MakeNullConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        auto desc = current.Descriptor();
        current.gate.offset.store(0);
        ReleaseReadGate release{current.gate};
        VnStreamSourceRequest token = 0;
        ASSERT_EQ(VN_OK, Vn_BeginStreamSource(id, 0, &desc, &token));
        EXPECT_NE(oldToken, token);
        EXPECT_EQ(VN_STALE_HANDLE, Vn_CancelStreamSource(oldToken));
        ASSERT_TRUE(WaitUntil([&] { return current.gate.entered.load(); }));
        // Term owns the accepted request even when the caller never cancels.
        EXPECT_EQ(VN_OK, Vn_Term());
        EXPECT_EQ(1u, current.releases.load());
    }
}

TEST(StreamRegister, SourceShortReadsAndIndependentReadyResults) {
    using Manager = harken::StreamManager;
    harken::EngineConfig config{};
    config.maxStreams = 2;
    config.streamRingFrames = 64;
    Manager streams(config);
    auto first = std::make_shared<ControlledSource>();
    auto second = std::make_shared<ControlledSource>();
    const auto id = harkentest::ObjectId(17300);
    first->bytes = MakeValidImage(id);
    first->maxRead = 3;
    second->bytes = MakeValidImage(harkentest::ObjectId(17301));
    Manager::SourceToken a, b, refused;
    ASSERT_EQ(VN_OK, streams.BeginSource(id, first, false, 0, &a));
    EXPECT_EQ(VN_IN_USE, streams.BeginSource(id, first, false, 0, &refused));
    ASSERT_EQ(VN_OK, streams.BeginSource(harkentest::ObjectId(17301), second, false, 0, &b));
    ASSERT_TRUE(WaitUntil([&] { return streams.QuerySource(a) == Manager::PreparationState::Ready &&
        streams.QuerySource(b) == Manager::PreparationState::Ready; }));
    const auto thirdId = harkentest::ObjectId(17302);
    const auto path = TempPath("stream_source_while_ready.stream");
    WriteFileBytes(path, MakeValidImage(thirdId));
    ASSERT_EQ(VN_OK, streams.RegisterFile(thirdId, path.c_str()));
    Manager::StreamFacts facts;
    ASSERT_EQ(VN_OK, streams.TakeSource(a, &facts));
    EXPECT_EQ(VN_STALE_HANDLE, streams.TakeSource(a));
    EXPECT_EQ(Manager::PreparationState::Invalid, streams.QuerySource(a));
    EXPECT_TRUE(streams.CancelSource(b));
    EXPECT_TRUE(WaitUntil([&] { return streams.QuerySource(b) == Manager::PreparationState::Invalid; }));
    EXPECT_FALSE(streams.HasPendingSource(harkentest::ObjectId(17301)));
    EXPECT_TRUE(streams.PrepareSlotWorkingSet(0, 1));
    std::uint64_t ringToken;
    ASSERT_EQ(VN_OK, streams.ActivateSlot(0, facts.fileIndex, 0, 0, facts.frameCount, 1, &ringToken));
    EXPECT_EQ(64u, streams.RingOf(0)->ReadAvailable());
    EXPECT_TRUE(streams.RetirePreparedSlot(streams.RingOf(0), ringToken));
    streams.SyncServe();
    EXPECT_EQ(VN_OK, streams.UnregisterFile(id));
}

TEST(StreamRegister, SourceReadAndReleaseDoNotBlockRegisteredSlotActivation) {
    using Manager = harken::StreamManager;
    class ReleaseSource final : public ControlledSource {
    public:
        std::shared_ptr<ReadGate> releaseGate;
        ~ReleaseSource() override {
            if (!releaseGate) return;
            releaseGate->entered.store(true, std::memory_order_release);
            while (!releaseGate->release.load(std::memory_order_acquire))
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    for (const bool blockRelease : {false, true}) {
        SCOPED_TRACE(blockRelease);
        harken::EngineConfig config{};
        config.maxStreams = 2;
        config.streamRingFrames = 64;
        Manager streams(config);
        auto healthy = std::make_shared<ControlledSource>();
        StreamSpec spec;
        spec.soundId = harkentest::ObjectId(17336);
        spec.chunkFrames = 16;
        healthy->maxRead = 16 * sizeof(float);
        const auto samples = ServiceSamples(4096, 0);
        healthy->bytes = BuildStreamBytes(spec, samples);
        Manager::SourceToken ready;
        ASSERT_EQ(VN_OK, streams.BeginSource(spec.soundId, healthy, false, 0, &ready));
        ASSERT_TRUE(WaitUntil([&] { return streams.QuerySource(ready) == Manager::PreparationState::Ready; }));
        Manager::StreamFacts facts;
        ASSERT_EQ(VN_OK, streams.TakeSource(ready, &facts));
        std::uint64_t tokens[2]{};
        ASSERT_TRUE(streams.PrepareSlotWorkingSet(0, 1));
        ASSERT_EQ(VN_OK, streams.ActivateSlot(0, facts.fileIndex, 0, 0, 4096, 1, &tokens[0]));

        auto blocked = std::make_shared<ReleaseSource>();
        const auto blockedId = harkentest::ObjectId(17337);
        blocked->bytes = MakeValidImage(blockedId);
        auto gate = blockRelease ? std::make_shared<ReadGate>() : blocked->gate;
        auto destroyed = blocked->destroyed;
        ReleaseReadGate release{*gate};
        if (blockRelease) blocked->releaseGate = gate;
        else gate->offset.store(0, std::memory_order_release);
        Manager::SourceToken pending;
        ASSERT_EQ(VN_OK, streams.BeginSource(blockedId, blocked, false, 0, &pending));
        if (blockRelease) {
            ASSERT_TRUE(WaitUntil([&] { return streams.QuerySource(pending) == Manager::PreparationState::Ready; }));
            ASSERT_EQ(VN_OK, streams.TakeSource(pending));
            blocked.reset();
            ASSERT_EQ(VN_OK, streams.UnregisterFile(blockedId));
        } else blocked.reset();
        ASSERT_TRUE(WaitUntil([&] { return gate->entered.load(std::memory_order_acquire); }));
        EXPECT_EQ(0u, destroyed->load());

        ASSERT_TRUE(streams.PrepareSlotWorkingSet(1, 1));
        std::atomic<bool> activated{false};
        VnResult result = VN_DEVICE_ERROR;
        std::thread caller([&] {
            result = streams.ActivateSlot(1, facts.fileIndex, 1024, 0, 4096, 1, &tokens[1]);
            activated.store(true, std::memory_order_release);
        });
        streams.RingOf(0)->AdvanceRead(64);
        const bool refill = WaitUntil([&] { return streams.RingOf(0)->ReadAvailable() == 64; });
        const bool independent = WaitUntil([&] { return activated.load(std::memory_order_acquire); });
        // Release the deliberately blocked callback before joining on failure.
        if (!independent) gate->release.store(true, std::memory_order_release);
        caller.join();
        EXPECT_TRUE(refill);
        EXPECT_TRUE(independent);
        ASSERT_EQ(VN_OK, result);
        std::size_t position = 1024;
        ExpectAndConsume(*streams.RingOf(1), samples, position, 64);
        if (!blockRelease) EXPECT_TRUE(streams.CancelSource(pending));
        gate->release.store(true, std::memory_order_release);
        EXPECT_TRUE(WaitUntil([&] { return destroyed->load() == 1; }));
        for (unsigned i = 0; i < 2; ++i)
            EXPECT_TRUE(streams.RetirePreparedSlot(streams.RingOf(i), tokens[i]));
        // An in-flight refill releases its file reference when both retired slots detach.
        ASSERT_TRUE(WaitUntil([&] {
            streams.SyncServe();
            return streams.RingOf(0)->state.load(std::memory_order_acquire) == harken::StreamSlotState::Free &&
                streams.RingOf(1)->state.load(std::memory_order_acquire) == harken::StreamSlotState::Free;
        }));
        EXPECT_EQ(VN_OK, streams.UnregisterFile(spec.soundId));
    }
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
        harkentest::StreamSpec spec;
        spec.soundId = harkentest::ObjectId(18000 + index);
        spec.chunkFrames = 128;
        spec.loopable = true; spec.loopStartFrame = 128; spec.loopEndFrame = 512;
        const float value = 0.0001f * (index + 1);
        expectedMix += value;
        auto source = std::make_shared<ControlledSource>();
        source->bytes = BuildStreamBytes(spec, std::vector<float>(1024, value));
        harken::StreamManager::SourceToken prepared;
        ASSERT_EQ(VN_OK, streams.BeginSource(spec.soundId, source, false, 0, &prepared));
        ASSERT_TRUE(WaitUntil([&] {
            return streams.QuerySource(prepared) == harken::StreamManager::PreparationState::Ready;
        }));
        harken::StreamManager::StreamFacts facts;
        ASSERT_EQ(VN_OK, streams.TakeSource(prepared, &facts));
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
    for (unsigned index = 0; index < 64; ++index)
        EXPECT_EQ(VN_OK, streams.UnregisterFile(harkentest::ObjectId(18000 + index)));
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


TEST(StreamRegister, SlowSameSourceActiveReadDoesNotBlockHealthyInstanceOrReleaseEarly) {
    using Manager = harken::StreamManager;
    for (const bool failWorker : {false, true}) {
    SCOPED_TRACE(failWorker);
    harken::EngineConfig config{};
    config.maxStreams = 3;
    config.streamRingFrames = 64;
    Manager streams(config);
    auto source = std::make_shared<ControlledSource>();
    StreamSpec spec;
    spec.soundId = harkentest::ObjectId(17303);
    spec.chunkFrames = 16;
    source->maxRead = 16 * sizeof(float);
    const auto samples = ServiceSamples(4096, 0);
    source->bytes = BuildStreamBytes(spec, samples);
    const auto toc = harken::ParseStreamTocEntry(source->bytes.data() + HK_PACK_STREAM_FILE_HEADER_BYTES);
    Manager::SourceToken prepared;
    ASSERT_EQ(VN_OK, streams.BeginSource(spec.soundId, source, false, 0, &prepared));
    ASSERT_TRUE(WaitUntil([&] { return streams.QuerySource(prepared) == Manager::PreparationState::Ready; }));
    Manager::StreamFacts facts;
    ASSERT_EQ(VN_OK, streams.TakeSource(prepared, &facts));
    std::uint64_t tokens[3]{};
    for (unsigned i = 0; i < 2; ++i) {
        ASSERT_TRUE(streams.PrepareSlotWorkingSet(i, 1));
        ASSERT_EQ(VN_OK, streams.ActivateSlot(i, facts.fileIndex, i * 1024, 0, 4096, 1, &tokens[i]));
    }
    source->gate->offset.store(toc.payloadOffset + 1088 * sizeof(float));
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
    EXPECT_EQ(failWorker ? VN_DEVICE_ERROR : VN_IN_USE, streams.UnregisterFile(spec.soundId));
    source->gate->release.store(true);
    ASSERT_TRUE(WaitUntil([&] { streams.ReclaimAfterWorkerFailure(); return streams.FreeSlotCount() == 3; }));
    if (!failWorker) EXPECT_EQ(VN_OK, streams.UnregisterFile(spec.soundId));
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
        StreamSpec spec;
        spec.soundId = harkentest::ObjectId(17320 + i);
        spec.chunkFrames = 64;
        samples[i] = ServiceSamples(totalFrames, i * 16384);
        sources[i]->bytes = BuildStreamBytes(spec, samples[i]);
        Manager::SourceToken sourceToken;
        ASSERT_EQ(VN_OK, streams.BeginSource(spec.soundId, sources[i], false, 0, &sourceToken));
        ASSERT_TRUE(WaitUntil([&] { return streams.QuerySource(sourceToken) == Manager::PreparationState::Ready; }));
        ASSERT_EQ(VN_OK, streams.TakeSource(sourceToken, &facts[i]));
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
    StreamSpec spec;
    spec.soundId = harkentest::ObjectId(17320);
    spec.chunkFrames = 64;
    auto changed = ServiceSamples(totalFrames, 32768);
    replacement->bytes = BuildStreamBytes(spec, changed);
    Manager::SourceToken sourceToken;
    ASSERT_EQ(VN_OK, streams.BeginSource(spec.soundId, replacement, true, facts[0].sourceGeneration, &sourceToken));
    ASSERT_TRUE(WaitUntil([&] { return streams.QuerySource(sourceToken) == Manager::PreparationState::Ready; }));
    ASSERT_EQ(VN_OK, streams.TakeSource(sourceToken, &facts[0]));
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

void CheckDirectMonoRefill(bool smf) {
    for (bool corrupt : {false, true}) {
        SCOPED_TRACE(corrupt);
        harken::EngineConfig config{};
        config.maxStreams = 1;
        config.streamRingFrames = kDirectRing;
        harken::StreamManager streams(config);
        MonoRingFixture input(2 * kDirectRing);
        // The second chunk of the direct half is bad; its preceding chunk is playable.
        std::shared_ptr<const harken::PackMediaRange> playbackRange;
        if (smf) {
            const auto bytes = input.samples.size() * sizeof(float);
            const harken::SmfInfo info{kRate, 1, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, input.samples.size()};
            ASSERT_EQ(VN_OK, harken::BuildSmfMedia(info,
                {reinterpret_cast<const std::uint8_t*>(input.samples.data()), bytes}, input.source->bytes));
            harken::SmfMedia media;
            ASSERT_EQ(VN_OK, harken::OpenSmfMedia(input.source, 0, input.source->ByteCount(), SIZE_MAX, media));
            ASSERT_EQ(VN_OK, harken::PrepareSmfRange(nullptr, media, SIZE_MAX, playbackRange));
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

TEST(StreamRegister, SmfMonoRefillPublishesOnlyVerifiedSamplesAndReleasesPreparationWindow) {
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

TEST(StreamRegister, ExternalStereoRoundtripKeepsPlanesAndRejectsDamagedReplacement) {
    constexpr unsigned chunk = harken::kPackMediaRangeChunkFrames;
    constexpr unsigned frames = 3 * chunk + 13;
    const auto id = harkentest::ObjectId(17347);
    const auto samples = ServiceSamples(2 * frames, 17);
    constexpr auto offset = harken::kExternalMediaHeaderBytes;
    const auto size = samples.size() * sizeof(float);
    std::vector<std::uint8_t> bytes(offset + size);
    std::memcpy(bytes.data(), harken::kExternalMediaMagic, 8);
    std::memcpy(bytes.data() + offset, samples.data(), size);
    harken::PackTocEntry entry{id, kRate, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR,
        frames, offset, size, harken::Fnv1a64(bytes.data() + offset, size)};
    harken::SerializePackRow<HkPackMedia>(entry, bytes.data() + 8);
    harken::StoreLE64(bytes.data() + 88, harken::Fnv1a64(bytes.data(), 88));
    const auto valid = TempPath("stream_stereo_planes.vcm");
    WriteFileBytes(valid, bytes);
    harken::EngineConfig config{};
    config.maxStreams = 1;
    config.streamRingFrames = 2 * chunk;
    harken::StreamManager streams(config);
    ASSERT_EQ(VN_OK, streams.RegisterFile(id, valid.c_str()));
    harken::StreamManager::StreamFacts facts{};
    ASSERT_TRUE(streams.FindFile(id, &facts));
    const float* channels[] = {samples.data(), samples.data() + frames};
    std::uint64_t revision = 0;
    ASSERT_TRUE(harken::ComputeMediaPcmContentRevisionV1(kRate, 2, frames, channels, 1, &revision));
    EXPECT_EQ(revision, facts.contentRevision);

    const auto damaged = TempPath("stream_stereo_damaged.vcm");
    bytes.back() ^= 1;
    WriteFileBytes(damaged, bytes);
    EXPECT_EQ(VN_BAD_STREAM_FILE, streams.ReplaceFile(id, damaged.c_str()));
    harken::StreamManager::StreamFacts current{};
    ASSERT_TRUE(streams.FindFile(id, &current));
    EXPECT_EQ(facts.sourceGeneration, current.sourceGeneration);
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
    EXPECT_EQ(VN_OK, streams.UnregisterFile(id));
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
        StreamSpec spec;
        spec.soundId = harkentest::ObjectId(17322);
        spec.chunkFrames = 64;
        auto samples = ServiceSamples(4096, 0);
        source->bytes = BuildStreamBytes(spec, samples);
        source->payload = harken::ParseStreamTocEntry(source->bytes.data() + HK_PACK_STREAM_FILE_HEADER_BYTES).payloadOffset;
        source->behavior = behavior;
        harken::StreamManager::SourceToken sourceToken;
        ASSERT_EQ(VN_OK, streams.BeginSource(spec.soundId, source, false, 0, &sourceToken));
        ASSERT_TRUE(WaitUntil([&] { return streams.QuerySource(sourceToken) == harken::StreamManager::PreparationState::Ready; }));
        harken::StreamManager::StreamFacts facts;
        ASSERT_EQ(VN_OK, streams.TakeSource(sourceToken, &facts));
        ASSERT_TRUE(streams.PrepareSlotWorkingSet(0, 1));
        std::uint64_t token;
        ASSERT_EQ(VN_OK, streams.ActivateSlot(0, facts.fileIndex, 0, 0, facts.frameCount, 1, &token));
        EXPECT_EQ(behavior == Behavior::Short || behavior == Behavior::Cancel ? 1u : 2u,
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

TEST(StreamRegister, CancelledSourceValidationRetainsLeaseUntilReadReturns) {
    using Manager = harken::StreamManager;
    harken::EngineConfig config{};
    config.maxStreams = 1;
    config.streamRingFrames = 64;
    Manager streams(config);
    const auto healthyId = harkentest::ObjectId(17305);
    const auto healthyPath = TempPath("stream_source_metadata_neighbor.stream");
    WriteFileBytes(healthyPath, MakeValidImage(healthyId));
    ASSERT_EQ(VN_OK, streams.RegisterFile(healthyId, healthyPath.c_str()));
    Manager::StreamFacts healthy;
    ASSERT_TRUE(streams.FindFile(healthyId, &healthy));
    ASSERT_TRUE(streams.PrepareSlotWorkingSet(0, 1));
    std::uint64_t ringToken;
    ASSERT_EQ(VN_OK, streams.ActivateSlot(0, healthy.fileIndex, 0, 0, healthy.frameCount, 1, &ringToken));
    auto source = std::make_shared<ControlledSource>();
    const auto id = harkentest::ObjectId(17304);
    source->bytes = MakeValidImage(id);
    auto gate = source->gate;
    auto destroyed = source->destroyed;
    gate->offset.store(0);
    ReleaseReadGate release{*gate};
    Manager::SourceToken token;
    ASSERT_EQ(VN_OK, streams.BeginSource(id, source, false, 0, &token));
    source.reset();
    ASSERT_TRUE(WaitUntil([&] { return gate->entered.load(); }));
    streams.RingOf(0)->AdvanceRead(64);
    EXPECT_TRUE(WaitUntil([&] { return streams.RingOf(0)->ReadAvailable() == 64; }));
    EXPECT_TRUE(streams.CancelSource(token));
    EXPECT_FALSE(streams.CancelSource(token));
    EXPECT_EQ(Manager::PreparationState::Cancelled, streams.QuerySource(token));
    EXPECT_EQ(VN_STALE_HANDLE, streams.TakeSource(token));
    EXPECT_EQ(0u, destroyed->load());
    gate->release.store(true);
    ASSERT_TRUE(WaitUntil([&] { return destroyed->load() == 1; }));
    EXPECT_EQ(Manager::PreparationState::Invalid, streams.QuerySource(token));
    EXPECT_FALSE(streams.HasPendingSource(id));
    EXPECT_TRUE(streams.RetirePreparedSlot(streams.RingOf(0), ringToken));
    streams.SyncServe();
    EXPECT_EQ(VN_OK, streams.UnregisterFile(healthyId));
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

TEST(StreamRegister, SourceFailureAndTermBalanceOwnershipAndNeverReuseRequestIdentity) {
    using Manager = harken::StreamManager;
    harken::EngineConfig config{};
    config.maxStreams = 1;
    config.streamRingFrames = 64;
    const auto id = harkentest::ObjectId(17306);
    Manager::SourceToken cancelled;
    auto source = std::make_shared<ControlledSource>();
    source->bytes = MakeValidImage(id);
    source->maxRead = 0;
    auto destroyed = source->destroyed;
    {
        Manager streams(config);
        Manager::SourceToken failed;
        ASSERT_EQ(VN_OK, streams.BeginSource(id, source, false, 0, &failed));
        source.reset();
        ASSERT_TRUE(WaitUntil([&] { return streams.QuerySource(failed) == Manager::PreparationState::Failed; }));
        VnResult error = VN_OK;
        EXPECT_EQ(Manager::PreparationState::Failed, streams.QuerySource(failed, &error));
        EXPECT_EQ(VN_BAD_STREAM_FILE, error);
        EXPECT_EQ(0u, destroyed->load());
        EXPECT_TRUE(streams.CancelSource(failed));
        ASSERT_TRUE(WaitUntil([&] { return destroyed->load() == 1; }));
        source = std::make_shared<ControlledSource>();
        source->bytes = MakeValidImage(id);
        source->cooperate = true;
        source->gate->offset.store(0);
        destroyed = source->destroyed;
        auto gate = source->gate;
        ASSERT_EQ(VN_OK, streams.BeginSource(id, source, false, 0, &cancelled));
        source.reset();
        ASSERT_TRUE(WaitUntil([&] { return gate->entered.load(); }));
        // Term must request cancellation and join before releasing the source.
    }
    EXPECT_EQ(1u, destroyed->load());
    Manager streams(config);
    source = std::make_shared<ControlledSource>();
    source->bytes = MakeValidImage(id);
    Manager::SourceToken current;
    ASSERT_EQ(VN_OK, streams.BeginSource(id, source, false, 0, &current));
    EXPECT_NE(cancelled.value, current.value);
    EXPECT_EQ(Manager::PreparationState::Invalid, streams.QuerySource(cancelled));
    EXPECT_FALSE(streams.CancelSource(cancelled));
    EXPECT_TRUE(streams.CancelSource(current));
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
    StreamSpec spec;
    spec.soundId = harkentest::ObjectId(17200);
    spec.chunkFrames = 8;
    const auto samples = ServiceSamples(64, 0);
    const auto path = TempPath("stream_replacement_ready.stream");
    WriteFileBytes(path, BuildStreamBytes(spec, samples));
    ASSERT_EQ(VN_OK, streams.RegisterFile(spec.soundId, path.c_str()));
    Manager::StreamFacts facts{};
    ASSERT_TRUE(streams.FindFile(spec.soundId, &facts));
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
    EXPECT_EQ(VN_IN_USE, streams.UnregisterFile(spec.soundId));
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
    EXPECT_EQ(VN_OK, streams.UnregisterFile(spec.soundId));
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
    StreamSpec spec;
    spec.soundId = harkentest::ObjectId(17208);
    spec.chunkFrames = 8;
    const auto samples = ServiceSamples(64, 0);
    const auto path = TempPath("stream_private_transfer.stream");
    WriteFileBytes(path, BuildStreamBytes(spec, samples));
    ASSERT_EQ(VN_OK, streams.RegisterFile(spec.soundId, path.c_str()));
    Manager::StreamFacts facts{};
    ASSERT_TRUE(streams.FindFile(spec.soundId, &facts));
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
    EXPECT_EQ(VN_IN_USE, streams.UnregisterFile(spec.soundId));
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
    EXPECT_EQ(VN_OK, streams.UnregisterFile(spec.soundId));
}

TEST(StreamRegister, ReplacementPreservesSourcePositionLoopCountAndOutro) {
    using Manager = harken::StreamManager;
    using Access = harken::detail::StreamManagerTestAccess;
    harken::EngineConfig config{};
    config.maxStreams = 1;
    config.streamRingFrames = 64;
    Manager streams(config);
    streams.SetThrottled(true);
    StreamSpec spec;
    spec.soundId = harkentest::ObjectId(17201);
    spec.chunkFrames = 4;
    const auto samples = ServiceSamples(11, 0);
    const auto path = TempPath("stream_replacement_loops.stream");
    WriteFileBytes(path, BuildStreamBytes(spec, samples));
    ASSERT_EQ(VN_OK, streams.RegisterFile(spec.soundId, path.c_str()));
    Manager::StreamFacts facts{};
    ASSERT_TRUE(streams.FindFile(spec.soundId, &facts));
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
    EXPECT_EQ(VN_OK, streams.UnregisterFile(spec.soundId));
}

TEST(StreamRegister, ReplacementPinsRetiringSourceAndRejectsSourceAndRingReuse) {
    using Manager = harken::StreamManager;
    harken::EngineConfig config{};
    config.maxStreams = 2;
    config.streamRingFrames = 64;
    Manager streams(config);
    streams.SetThrottled(true);
    const auto id = harkentest::ObjectId(17202);
    const auto path = TempPath("stream_replacement_generations.stream");
    WriteFileBytes(path, MakeValidImage(id));
    ASSERT_EQ(VN_OK, streams.RegisterFile(id, path.c_str()));
    Manager::StreamFacts original{}, current{};
    ASSERT_TRUE(streams.FindFile(id, &original));
    auto request = ReplacementAt(original);
    Manager::PreparedToken first{}, retiring{}, reused{};
    ASSERT_EQ(VN_OK, streams.BeginReplacement(request, &first));
    ASSERT_EQ(VN_OK, streams.ReplaceFile(id, path.c_str()));
    ASSERT_TRUE(streams.FindFile(id, &current));
    EXPECT_EQ(original.contentRevision, current.contentRevision);
    EXPECT_NE(original.sourceGeneration, current.sourceGeneration);
    ASSERT_EQ(VN_OK, streams.BeginReplacement(request, &retiring));
    EXPECT_EQ(1u, streams.RetiringFileCount());
    ASSERT_TRUE(streams.CancelReplacement(first));
    streams.SyncServe();
    EXPECT_EQ(1u, streams.RetiringFileCount());
    ASSERT_TRUE(streams.CancelReplacement(retiring));
    streams.SyncServe();
    EXPECT_EQ(0u, streams.RetiringFileCount());
    ASSERT_EQ(VN_OK, streams.UnregisterFile(id));
    ASSERT_EQ(VN_OK, streams.RegisterFile(id, path.c_str()));
    ASSERT_TRUE(streams.FindFile(id, &current));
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
    EXPECT_EQ(VN_OK, streams.UnregisterFile(id));
}

TEST(StreamRegister, ReplacementIntegrityFailureWinsOverBufferedFrames) {
    using Manager = harken::StreamManager;
    using Access = harken::detail::StreamManagerTestAccess;
    harken::EngineConfig config{};
    config.maxStreams = 1;
    config.streamRingFrames = 64;
    Manager streams(config);
    streams.SetThrottled(true);
    StreamSpec spec;
    spec.soundId = harkentest::ObjectId(17203);
    spec.chunkFrames = 8;
    auto bytes = BuildStreamBytes(spec, ServiceSamples(64, 0));
    const auto toc = harken::ParseStreamTocEntry(bytes.data() + HK_PACK_STREAM_FILE_HEADER_BYTES);
    bytes[static_cast<std::size_t>(toc.payloadOffset + hkPackStreamFileChunkBytes(8, 1))] ^= 1u;
    const auto path = TempPath("stream_replacement_bad_chunk.stream");
    WriteFileBytes(path, bytes);
    ASSERT_EQ(VN_OK, streams.RegisterFile(spec.soundId, path.c_str()));
    Manager::StreamFacts facts{};
    ASSERT_TRUE(streams.FindFile(spec.soundId, &facts));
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
    EXPECT_EQ(VN_OK, streams.UnregisterFile(spec.soundId));
}

TEST(StreamRegister, ReplacementPrivateFailureRollsBackSourcePin) {
    using Manager = harken::StreamManager;
    using Access = harken::detail::StreamManagerTestAccess;
    harken::EngineConfig config{};
    config.maxStreams = 1;
    config.streamRingFrames = 1024;
    Manager streams(config);
    const auto id = harkentest::ObjectId(17204);
    const auto path = TempPath("stream_replacement_capacity.stream");
    WriteFileBytes(path, MakeValidImage(id));
    ASSERT_EQ(VN_OK, streams.RegisterFile(id, path.c_str()));
    Manager::StreamFacts facts{};
    ASSERT_TRUE(streams.FindFile(id, &facts));
    Access::SetCommitPageLimit(streams, 0);
    Manager::PreparedToken token{};
    EXPECT_EQ(VN_BACKPRESSURE, streams.BeginReplacement(ReplacementAt(facts), &token));
    EXPECT_EQ(Manager::PreparationState::Invalid, streams.QueryReplacement(token));
    EXPECT_EQ(1u, streams.FreeSlotCount());
    Access::ExhaustSourceGenerations(streams);
    EXPECT_EQ(VN_BACKPRESSURE, streams.ReplaceFile(id, path.c_str()));
    Manager::StreamFacts unchanged{};
    ASSERT_TRUE(streams.FindFile(id, &unchanged));
    EXPECT_EQ(facts.sourceGeneration, unchanged.sourceGeneration);
    EXPECT_EQ(VN_OK, streams.UnregisterFile(id));
    EXPECT_EQ(VN_BACKPRESSURE, streams.RegisterFile(id, path.c_str()));
    EXPECT_FALSE(streams.FindFile(id, &unchanged));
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
    for (std::uint32_t i = 0; i < 2; ++i) {
        StreamSpec spec;
        spec.soundId = harkentest::ObjectId(7090 + i);
        spec.sampleRate = kRate;
        spec.channelCount = 1;
        spec.chunkFrames = 1;
        const auto path = TempPath("stream_service_fairness_" + std::to_string(i) + ".stream");
        WriteFileBytes(path, BuildStreamBytes(spec, {0.25f, 0.25f}));
        ASSERT_EQ(VN_OK, streams.RegisterFile(spec.soundId, path.c_str()));
        harken::StreamManager::StreamFacts facts;
        ASSERT_TRUE(streams.FindFile(spec.soundId, &facts));
        files[i] = facts.fileIndex;
        ASSERT_TRUE(streams.PrepareSlotWorkingSet(i, 1));
        ASSERT_EQ(VN_OK, streams.ActivateSlot(i, files[i], 0, 0, 2, 0, &tokens[i]));
    }
    streams.SyncServe();

    std::atomic<std::uint32_t> firstReads{0};
    std::uint32_t firstReadsWhenSecondServed = UINT32_MAX;
    {
        ReadObserver first(Access::Input(streams, files[0]), [&] {
            if (firstReads.fetch_add(1) + 1 < 64) {
                auto* ring = streams.RingOf(0);
                ring->AdvanceRead(ring->ReadAvailable());
            }
        }, nullptr, false, sizeof(float));
        ReadObserver second(Access::Input(streams, files[1]), [&] {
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
    for (std::uint32_t i = 0; i < 2; ++i)
        EXPECT_EQ(VN_OK, streams.UnregisterFile(harkentest::ObjectId(7090 + i)));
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
        std::uint32_t files[3]{};
        std::uint64_t tokens[3]{};
        for (unsigned asset = 0; asset < assetCount; ++asset) {
            StreamSpec spec;
            spec.soundId = harkentest::ObjectId(17090 + asset);
            spec.chunkFrames = asset == 1 ? 32 : 16;
            spec.loopable = sharedFile && asset == 0;
            spec.loopStartFrame = spec.loopable ? 48 : 0;
            spec.loopEndFrame = spec.loopable ? 176 : 0;
            sources[asset] = ServiceSamples(lengths[asset], asset * 256);
            const auto path = TempPath("stream_service_samples_" +
                std::to_string(sharedFile) + "_" + std::to_string(asset) + ".stream");
            WriteFileBytes(path, BuildStreamBytes(spec, sources[asset]));
            ASSERT_EQ(VN_OK, streams.RegisterFile(spec.soundId, path.c_str()));
            harken::StreamManager::StreamFacts facts;
            ASSERT_TRUE(streams.FindFile(spec.soundId, &facts));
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
        for (unsigned asset = 0; asset < assetCount; ++asset)
            EXPECT_EQ(VN_OK, streams.UnregisterFile(harkentest::ObjectId(17090 + asset)));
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
        for (unsigned slot = 0; slot < 2; ++slot) {
            StreamSpec spec;
            spec.soundId = harkentest::ObjectId(17100 + slot);
            spec.chunkFrames = slot == 0 ? 16 : 32;
            sources[slot] = ServiceSamples(512, slot * 512);
            auto bytes = BuildStreamBytes(spec, sources[slot]);
            if (slot == badSlot && fault != Fault::ShortRead) {
                const auto toc = harken::ParseStreamTocEntry(bytes.data() + HK_PACK_STREAM_FILE_HEADER_BYTES);
                const auto chunkIndex = 128 / spec.chunkFrames;
                const auto chunkBytes = hkPackStreamFileChunkBytes(spec.chunkFrames, 1);
                auto* chunk = bytes.data() + hkPackStreamFileChunkOffset(
                    toc.payloadOffset, chunkIndex, chunkBytes);
                if (fault == Fault::Checksum) {
                    chunk[0] ^= 1u;
                } else {
                    const std::uint32_t nonfinite = 0x7fc12345u;
                    std::memcpy(chunk, &nonfinite, sizeof(nonfinite));
                    harken::StoreLE64(bytes.data() + toc.chunkChecksumOffset +
                        chunkIndex * HK_PACK_STREAM_FILE_CHUNK_CHECKSUM_BYTES,
                        harken::Fnv1a64(chunk, static_cast<std::size_t>(chunkBytes)));
                    FixTocChecksum(&bytes);
                    ASSERT_FALSE(::testing::Test::HasFatalFailure());
                }
            }
            const auto path = TempPath("stream_service_fault_" + std::to_string(slot) + ".stream");
            WriteFileBytes(path, bytes);
            ASSERT_EQ(VN_OK, streams.RegisterFile(spec.soundId, path.c_str()));
            harken::StreamManager::StreamFacts facts;
            ASSERT_TRUE(streams.FindFile(spec.soundId, &facts));
            files[slot] = facts.fileIndex;
            ASSERT_TRUE(streams.PrepareSlotWorkingSet(slot, 1));
            ASSERT_EQ(VN_OK, streams.ActivateSlot(slot, files[slot], 0, 0, 512, 1, &tokens[slot]));
        }
        bool failReads = false;
        unsigned reads = 0;
        ReadObserver observer(Access::Input(streams, files[badSlot]), [&] { ++reads; }, &failReads,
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
        observer.Restore();
        for (unsigned slot = 0; slot < 2; ++slot)
            EXPECT_EQ(VN_OK, streams.UnregisterFile(harkentest::ObjectId(17100 + slot)));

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
    for (unsigned slot = 0; slot < 2; ++slot) {
        StreamSpec spec;
        spec.soundId = harkentest::ObjectId(17110 + slot);
        spec.chunkFrames = slot == 0 ? 16 : 32;
        sources[slot] = ServiceSamples(512, slot * 512);
        const auto path = TempPath("stream_service_throw_" + std::to_string(slot) + ".stream");
        WriteFileBytes(path, BuildStreamBytes(spec, sources[slot]));
        ASSERT_EQ(VN_OK, streams.RegisterFile(spec.soundId, path.c_str()));
        harken::StreamManager::StreamFacts facts;
        ASSERT_TRUE(streams.FindFile(spec.soundId, &facts));
        files[slot] = facts.fileIndex;
        ASSERT_TRUE(streams.PrepareSlotWorkingSet(slot, 1));
        ASSERT_EQ(VN_OK, streams.ActivateSlot(slot, files[slot], 0, 0, 512, 1, &tokens[slot]));
    }
    bool throwReads = false;
    ReadObserver observer(Access::Input(streams, files[1]), [&] {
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
    observer.Restore();
    for (unsigned slot = 0; slot < 2; ++slot)
        EXPECT_EQ(VN_OK, streams.UnregisterFile(harkentest::ObjectId(17110 + slot)));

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
    for (unsigned slot = 0; slot < 2; ++slot) {
        StreamSpec spec;
        spec.soundId = harkentest::ObjectId(17120 + slot);
        spec.chunkFrames = slot == 0 ? 16 : 32;
        sources[slot] = ServiceSamples(512, slot * 512);
        const auto path = TempPath("stream_service_budget_" + std::to_string(slot) + ".stream");
        WriteFileBytes(path, BuildStreamBytes(spec, sources[slot]));
        ASSERT_EQ(VN_OK, streams.RegisterFile(spec.soundId, path.c_str()));
        harken::StreamManager::StreamFacts facts;
        ASSERT_TRUE(streams.FindFile(spec.soundId, &facts));
        files[slot] = facts.fileIndex;
        ASSERT_TRUE(streams.PrepareSlotWorkingSet(slot, 1));
        ASSERT_EQ(VN_OK, streams.ActivateSlot(slot, files[slot], 0, 0, 512, 1, &tokens[slot]));
    }
    std::size_t positions[2]{};
    bool consumeOnRead = false;
    ReadObserver observer(Access::Input(streams, files[0]), [&] {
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
    observer.Restore();
    for (unsigned slot = 0; slot < 2; ++slot)
        EXPECT_EQ(VN_OK, streams.UnregisterFile(harkentest::ObjectId(17120 + slot)));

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

TEST(StreamRegister, RegisterExposesTocFactsThroughFindFile) {
    EngineSession session(MakeNullConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& streams = session.Engine()->streams;
    using RingAccess = harken::detail::StreamManagerTestAccess;
    EXPECT_EQ(0u, RingAccess::CommittedBytes(streams));

    StreamSpec spec;
    spec.soundId = harkentest::ObjectId(7001);
    spec.sampleRate = 44100;
    spec.channelCount = 2;
    spec.chunkFrames = 128;
    spec.loopable = true;
    spec.loopStartFrame = 100;
    spec.loopEndFrame = 700;
    std::vector<float> planar(800 * 2);
    const std::vector<float> tone =
        harkentest::MakeSine(800, 500.0, 44100.0, 0.5f);
    for (std::size_t n = 0; n < 800; ++n) {
        planar[n] = tone[n];
        planar[800 + n] = -tone[n];
    }
    const std::string path = TempPath("stream_reg_facts.stream");
    WriteFileBytes(path, BuildStreamBytes(spec, planar));

    harken::StreamManager::StreamFacts facts;
    RingAccess::SetCommitPageLimit(streams, 1);
    ASSERT_EQ(VN_OK, Vn_RegisterStreamFile(spec.soundId, path.c_str()));
    EXPECT_EQ(0u, RingAccess::CommittedBytes(streams));
    auto play = harkentest::MakePlayDesc(spec.soundId);
    VnVoiceHandle voice = 0;
    const auto freeSlots = streams.FreeSlotCount();
    RingAccess::SetSlotCommitPageLimit(streams, 0);
    const auto headBefore = session.Engine()->commands.PublishedHead();
    EXPECT_EQ(VN_NO_STREAM, harkentest::PlayRaw(&play, &voice));
    EXPECT_EQ(0u, voice);
    EXPECT_EQ(headBefore, session.Engine()->commands.PublishedHead());
    EXPECT_EQ(freeSlots, streams.FreeSlotCount());
    EXPECT_EQ(0u, RingAccess::CommittedBytes(streams));
    EXPECT_EQ(0u, session.Engine()->voices.ActiveCount());
    RingAccess::SetSlotCommitPageLimit(streams, SIZE_MAX);
    EXPECT_EQ(VN_NO_STREAM, harkentest::PlayRaw(&play, &voice));
    EXPECT_EQ(headBefore, session.Engine()->commands.PublishedHead());
    EXPECT_EQ(0u, voice);
    EXPECT_EQ(freeSlots, streams.FreeSlotCount());
    EXPECT_EQ(0u, session.Engine()->voices.ActiveCount());
    EXPECT_GT(RingAccess::CommittedBytes(streams), 0u);
    RingAccess::SetCommitPageLimit(streams, SIZE_MAX);
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &voice));

    ASSERT_TRUE(session.Engine()->streams.FindFile(harkentest::ObjectId(7001), &facts));
    EXPECT_EQ(44100u, facts.sampleRate);
    EXPECT_EQ(2u, facts.channelCount);
    EXPECT_EQ(800u, facts.frameCount);
    EXPECT_EQ(HK_PACK_MEDIA_FLAG_LOOPABLE, facts.flags);
    EXPECT_EQ(100u, facts.loopStartFrame);
    EXPECT_EQ(700u, facts.loopEndFrame);
    EXPECT_NE(0u, facts.contentRevision);

    const auto originalRevision = facts.contentRevision;
    spec.channelCount = 3;
    planar.resize(800 * 3, 0.125f);
    const auto widerPath = TempPath("stream_reg_wider.stream");
    WriteFileBytes(widerPath, BuildStreamBytes(spec, planar));
    const auto ringBytes = RingAccess::CommittedBytes(streams);
    RingAccess::SetCommitPageLimit(streams, 0);
    ASSERT_EQ(VN_OK, Vn_ReplaceStreamFile(spec.soundId, widerPath.c_str()));
    ASSERT_TRUE(streams.FindFile(spec.soundId, &facts));
    EXPECT_EQ(3u, facts.channelCount);
    EXPECT_NE(originalRevision, facts.contentRevision);
    EXPECT_EQ(ringBytes, RingAccess::CommittedBytes(streams));
}

TEST(StreamRegister, PendingReferencePreservesWideBackingThroughNarrowStartsAndRollback) {
    auto config = MakeNullConfig(4, 256, kRate);
    config.maxStreams = 4;
    config.streamRingFrames = 1024;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& streams = session.Engine()->streams;
    using RingAccess = harken::detail::StreamManagerTestAccess;
    StreamSpec spec;
    spec.soundId = harkentest::ObjectId(7011);
    spec.sampleRate = kRate;
    spec.channelCount = 2;
    spec.chunkFrames = 256;
    const auto widePath = TempPath("stream_pending_wide.stream");
    WriteFileBytes(widePath, BuildStreamBytes(spec, std::vector<float>(8192, 0.25f)));
    auto monoSource = std::make_shared<ControlledSource>();
    monoSource->bytes = MakeValidImage(harkentest::ObjectId(7012), 4096);
    monoSource->maxRead = 256 * sizeof(float);
    const auto monoToc = harken::ParseStreamTocEntry(monoSource->bytes.data() + HK_PACK_STREAM_FILE_HEADER_BYTES);
    ASSERT_EQ(VN_OK, streams.RegisterFile(spec.soundId, widePath.c_str()));
    harken::StreamManager::SourceToken prepared;
    ASSERT_EQ(VN_OK, streams.BeginSource(harkentest::ObjectId(7012), monoSource, false, 0, &prepared));
    ASSERT_TRUE(WaitUntil([&] { return streams.QuerySource(prepared) == harken::StreamManager::PreparationState::Ready; }));
    ASSERT_EQ(VN_OK, streams.TakeSource(prepared));
    harken::StreamManager::StreamFacts wide{}, mono{};
    ASSERT_TRUE(streams.FindFile(spec.soundId, &wide));
    ASSERT_TRUE(streams.FindFile(harkentest::ObjectId(7012), &mono));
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
    monoSource->gate->offset.store(monoToc.payloadOffset + 1024 * sizeof(float));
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
    EXPECT_EQ(VN_OK, streams.UnregisterFile(spec.soundId));
}

TEST(StreamRegister, ContentRevisionUsesSemanticHeaderAndChunkChecksums) {
    EngineSession session(MakeNullConfig());
    ASSERT_EQ(VN_OK, session.InitResult());

    StreamSpec spec;
    spec.soundId = harkentest::ObjectId(7201);
    spec.sampleRate = 44100;
    spec.channelCount = 1;
    spec.chunkFrames = 128;
    std::vector<float> samples =
        harkentest::MakeSine(600, 500.0, 44100.0, 0.5f);

    const std::string firstPath =
        TempPath("stream_content_revision_first.stream");
    WriteFileBytes(firstPath, BuildStreamBytes(spec, samples));
    ASSERT_EQ(VN_OK, Vn_RegisterStreamFile(spec.soundId, firstPath.c_str()));
    harken::StreamManager::StreamFacts first;
    ASSERT_TRUE(session.Engine()->streams.FindFile(spec.soundId, &first));
    ASSERT_NE(0u, first.contentRevision);

    spec.soundId = harkentest::ObjectId(7202);
    const std::string samePath =
        TempPath("stream_content_revision_same.stream");
    WriteFileBytes(samePath, BuildStreamBytes(spec, samples));
    ASSERT_EQ(VN_OK, Vn_RegisterStreamFile(spec.soundId, samePath.c_str()));
    harken::StreamManager::StreamFacts same;
    ASSERT_TRUE(session.Engine()->streams.FindFile(spec.soundId, &same));
    EXPECT_EQ(first.contentRevision, same.contentRevision);

    spec.soundId = harkentest::ObjectId(7203);
    samples[257] += 0.001f;
    const std::string changedPath =
        TempPath("stream_content_revision_changed.stream");
    WriteFileBytes(changedPath, BuildStreamBytes(spec, samples));
    ASSERT_EQ(VN_OK,
              Vn_RegisterStreamFile(spec.soundId, changedPath.c_str()));
    harken::StreamManager::StreamFacts changed;
    ASSERT_TRUE(session.Engine()->streams.FindFile(spec.soundId, &changed));
    EXPECT_NE(first.contentRevision, changed.contentRevision);

    spec.soundId = harkentest::ObjectId(7204);
    spec.chunkFrames = 256;
    const std::string rechunkedPath =
        TempPath("stream_content_revision_rechunked.stream");
    WriteFileBytes(rechunkedPath, BuildStreamBytes(spec, samples));
    ASSERT_EQ(VN_OK,
              Vn_RegisterStreamFile(spec.soundId, rechunkedPath.c_str()));
    harken::StreamManager::StreamFacts rechunked;
    ASSERT_TRUE(session.Engine()->streams.FindFile(spec.soundId, &rechunked));
    EXPECT_NE(changed.contentRevision, rechunked.contentRevision);
}

TEST(StreamRegister, LoopReplacementChangesRevisionAndPreservesPinnedGeneration) {
    EngineSession session(MakeNullConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& streams = session.Engine()->streams;
    StreamSpec spec;
    spec.soundId = harkentest::ObjectId(7205);
    spec.sampleRate = kRate;
    spec.channelCount = 1;
    spec.chunkFrames = 128;
    const auto samples = harkentest::MakeSine(600, 500.0, kRate, 0.5f);
    const auto firstPath = TempPath("stream_loop_revision_first.stream");
    WriteFileBytes(firstPath, BuildStreamBytes(spec, samples));
    ASSERT_EQ(VN_OK, Vn_RegisterStreamFile(spec.soundId, firstPath.c_str()));
    harken::StreamManager::StreamFacts original{};
    ASSERT_TRUE(streams.FindFile(spec.soundId, &original));
    ASSERT_TRUE(streams.AcquirePendingRef(original.fileIndex));

    spec.loopable = true;
    spec.loopStartFrame = 128;
    spec.loopEndFrame = 512;
    const auto replacementPath = TempPath("stream_loop_revision_next.stream");
    WriteFileBytes(replacementPath, BuildStreamBytes(spec, samples));
    ASSERT_EQ(VN_OK, Vn_ReplaceStreamFile(spec.soundId, replacementPath.c_str()));
    harken::StreamManager::StreamFacts current{}, pinned{};
    ASSERT_TRUE(streams.FindFile(spec.soundId, &current));
    EXPECT_NE(original.contentRevision, current.contentRevision);
    ASSERT_TRUE(streams.FactsForFileIndex(original.fileIndex, &pinned));
    EXPECT_EQ(original.contentRevision, pinned.contentRevision);
    EXPECT_EQ(original.flags, pinned.flags);
    EXPECT_EQ(original.loopStartFrame, pinned.loopStartFrame);
    EXPECT_EQ(original.loopEndFrame, pinned.loopEndFrame);
    streams.ReleasePendingRef(original.fileIndex);
    streams.SyncServe();
    EXPECT_EQ(0u, streams.RetiringFileCount());

    auto previousRevision = current.contentRevision;
    for (const auto region : {std::pair{192u, 512u}, std::pair{192u, 576u},
                              std::pair{0u, 600u}, std::pair{0u, 0u}}) {
        spec.loopStartFrame = region.first;
        spec.loopEndFrame = region.second;
        const auto path = TempPath("stream_loop_revision_" +
            std::to_string(region.first) + "_" + std::to_string(region.second) + ".stream");
        WriteFileBytes(path, BuildStreamBytes(spec, samples));
        ASSERT_EQ(VN_OK, Vn_ReplaceStreamFile(spec.soundId, path.c_str()));
        ASSERT_TRUE(streams.FindFile(spec.soundId, &current));
        if (region.second == 0) EXPECT_EQ(previousRevision, current.contentRevision);
        else EXPECT_NE(previousRevision, current.contentRevision);
        previousRevision = current.contentRevision;
        streams.SyncServe();
    }
    EXPECT_EQ(VN_BAD_STREAM_FILE,
              Vn_ReplaceStreamFile(spec.soundId, "missing_loop_revision.stream"));
    ASSERT_TRUE(streams.FindFile(spec.soundId, &current));
    EXPECT_EQ(previousRevision, current.contentRevision);
    EXPECT_EQ(VN_OK, Vn_UnregisterStreamFile(spec.soundId));
    EXPECT_EQ(0u, streams.RetiringFileCount());
}

TEST(StreamRegister, EnqueueFailureReturnsBadFileAndCanRetry) {
    EngineSession session(MakeNullConfig());
    ASSERT_EQ(VN_OK, session.InitResult());

    const std::string path = TempPath("stream_reg_enqueue_fault.stream");
    WriteFileBytes(path, MakeValidImage(harkentest::ObjectId(7001)));

    {
        StreamRequestFaultGuard fault(harken::StreamRequestFault::Enqueue);
        EXPECT_EQ(VN_BAD_STREAM_FILE,
                  Vn_RegisterStreamFile(harkentest::ObjectId(7001), path.c_str()));
    }

    harken::StreamManager::StreamFacts facts;
    EXPECT_FALSE(session.Engine()->streams.FindFile(harkentest::ObjectId(7001), &facts));
    EXPECT_EQ(VN_OK, Vn_RegisterStreamFile(harkentest::ObjectId(7001), path.c_str()));
    EXPECT_EQ(VN_OK, Vn_UnregisterStreamFile(harkentest::ObjectId(7001)));
}

TEST(StreamRegister, ChunkFramesAcceptanceMatchesSharedCeiling) {
    EngineSession session(MakeNullConfig());
    ASSERT_EQ(VN_OK, session.InitResult());

    const std::vector<float> oneFrame = {0.25f};
    StreamSpec spec;
    spec.soundId = harkentest::ObjectId(7010);
    spec.sampleRate = kRate;
    spec.channelCount = 1;
    spec.chunkFrames = HK_PACK_STREAM_FILE_MAX_CHUNK_FRAMES;
    const std::string acceptedPath =
        TempPath("stream_reg_chunk_ceiling.stream");
    WriteFileBytes(acceptedPath, BuildStreamBytes(spec, oneFrame));
    EXPECT_EQ(VN_OK,
              Vn_RegisterStreamFile(spec.soundId, acceptedPath.c_str()));

    spec.soundId = harkentest::ObjectId(7011);
    spec.chunkFrames = HK_PACK_STREAM_FILE_MAX_CHUNK_FRAMES + 1;
    const std::string refusedPath =
        TempPath("stream_reg_chunk_over_ceiling.stream");
    WriteFileBytes(refusedPath, BuildStreamBytes(spec, oneFrame));
    EXPECT_EQ(VN_BAD_STREAM_FILE,
              Vn_RegisterStreamFile(spec.soundId, refusedPath.c_str()));
}

TEST(StreamRegister, ArgumentAndLifecycleRefusals) {
    // No engine: shape checks cannot even run.
    EXPECT_EQ(VN_NOT_INITIALIZED,
              Vn_RegisterStreamFile(harkentest::ObjectId(7002), "irrelevant"));
    EXPECT_EQ(VN_NOT_INITIALIZED, Vn_UnregisterStreamFile(harkentest::ObjectId(7002)));

    EngineSession session(MakeNullConfig());
    ASSERT_EQ(VN_OK, session.InitResult());

    EXPECT_EQ(VN_INVALID_ARG, Vn_RegisterStreamFile(harkentest::ObjectId(7002), nullptr));

    // A missing file is a bad stream file, not a bad argument.
    const std::string missing = TempPath("stream_reg_missing.stream");
    std::filesystem::remove(missing);
    EXPECT_EQ(VN_BAD_STREAM_FILE,
              Vn_RegisterStreamFile(harkentest::ObjectId(7002), missing.c_str()));

    // Unregistering an id that names no stream.
    EXPECT_EQ(VN_UNKNOWN_ID, Vn_UnregisterStreamFile(harkentest::ObjectId(7002)));
}

TEST(StreamRegister, CorruptContainersRefusedWithoutSideEffects) {
    EngineSession session(MakeNullConfig());
    ASSERT_EQ(VN_OK, session.InitResult());

    const std::vector<std::uint8_t> valid = MakeValidImage(harkentest::ObjectId(7003));
    const std::string path = TempPath("stream_reg_corrupt.stream");

    struct Corruption {
        const char* name;
        void (*mutate)(std::vector<std::uint8_t>*);
    };
    const Corruption corruptions[] = {
        {"wrong magic",
         [](std::vector<std::uint8_t>* b) { (*b)[0] = 'X'; }},
        {"unknown format version",
         [](std::vector<std::uint8_t>* b) {
             harken::StoreLE32(b->data() + 4, 999);
         }},
        {"entry count not one",
         [](std::vector<std::uint8_t>* b) {
             harken::StoreLE32(b->data() + 20, 2);
         }},
        {"TOC entry byte flipped (tocChecksum mismatch)",
         [](std::vector<std::uint8_t>* b) {
             (*b)[HK_PACK_STREAM_FILE_HEADER_BYTES + 16] ^= 0x01;
         }},
        {"chunk-checksum table byte flipped (tocChecksum mismatch)",
         [](std::vector<std::uint8_t>* b) {
             (*b)[HK_PACK_STREAM_FILE_HEADER_BYTES +
                  HK_PACK_STREAM_FILE_TOC_ENTRY_BYTES] ^= 0x01;
         }},
        {"file truncated mid-payload",
         [](std::vector<std::uint8_t>* b) { b->resize(b->size() / 2); }},
        {"chunk count off by one (validated field, checksum refit)",
         [](std::vector<std::uint8_t>* b) {
             harken::StreamTocEntry entry = harken::ParseStreamTocEntry(
                 b->data() + HK_PACK_STREAM_FILE_HEADER_BYTES);
             entry.chunkCount += 1;
             harken::SerializeStreamTocEntry(
                 entry, b->data() + HK_PACK_STREAM_FILE_HEADER_BYTES);
             FixTocChecksum(b);
         }},
        {"loop fields on a non-loopable entry (checksum refit)",
         [](std::vector<std::uint8_t>* b) {
             harken::StreamTocEntry entry = harken::ParseStreamTocEntry(
                 b->data() + HK_PACK_STREAM_FILE_HEADER_BYTES);
             entry.loopStartFrame = 10;
             entry.loopEndFrame = 20;
             harken::SerializeStreamTocEntry(
                 entry, b->data() + HK_PACK_STREAM_FILE_HEADER_BYTES);
             FixTocChecksum(b);
         }},
    };

    for (const Corruption& corruption : corruptions) {
        std::vector<std::uint8_t> bytes = valid;
        corruption.mutate(&bytes);
        WriteFileBytes(path, bytes);
        EXPECT_EQ(VN_BAD_STREAM_FILE,
                  Vn_RegisterStreamFile(harkentest::ObjectId(7003), path.c_str()))
            << corruption.name;
        harken::StreamManager::StreamFacts facts;
        EXPECT_FALSE(session.Engine()->streams.FindFile(harkentest::ObjectId(7003), &facts))
            << corruption.name << ": refusal must leave no registration";
    }

    // The untouched image proves the fixture itself is valid — the
    // refusals above measured the corruption, not the builder.
    WriteFileBytes(path, valid);
    EXPECT_EQ(VN_OK, Vn_RegisterStreamFile(harkentest::ObjectId(7003), path.c_str()));
}

TEST(StreamRegister, TocSoundIdMustMatchRegisteredId) {
    EngineSession session(MakeNullConfig());
    ASSERT_EQ(VN_OK, session.InitResult());

    // The file's TOC names the id it was compiled for; registering it
    // under a different id is a packaging error and must refuse instead
    // of silently serving the wrong content at playback.
    const std::string path = TempPath("stream_reg_id_mismatch.stream");
    WriteFileBytes(path, MakeValidImage(harkentest::ObjectId(7006)));

    EXPECT_EQ(VN_BAD_STREAM_FILE, Vn_RegisterStreamFile(harkentest::ObjectId(7007), path.c_str()));
    harken::StreamManager::StreamFacts facts;
    EXPECT_FALSE(session.Engine()->streams.FindFile(harkentest::ObjectId(7007), &facts));

    // The identical file under its own id registers normally, proving the
    // refusal measured the mismatch and not the fixture.
    EXPECT_EQ(VN_OK, Vn_RegisterStreamFile(harkentest::ObjectId(7006), path.c_str()));
}

TEST(StreamRegister, SoundIdNamespaceIsSharedWithPCM) {
    EngineSession session(MakeNullConfig());
    ASSERT_EQ(VN_OK, session.InitResult());

    const std::string path = TempPath("stream_reg_shared.stream");
    WriteFileBytes(path, MakeValidImage(harkentest::ObjectId(7004)));

    ASSERT_EQ(VN_OK, Vn_RegisterStreamFile(harkentest::ObjectId(7004), path.c_str()));
    // Same id again as a stream: taken.
    EXPECT_EQ(VN_IN_USE, Vn_RegisterStreamFile(harkentest::ObjectId(7004), path.c_str()));
    // Same id as resident PCM: also taken — one namespace.
    const std::vector<float> tone = harkentest::MakeSine(64, 500.0, kRate,
                                                        0.5f);
    VnPCMDesc desc = harkentest::MonoDesc(tone, kRate);
    EXPECT_EQ(VN_IN_USE, Vn_RegisterPCM(harkentest::ObjectId(7004), &desc));

    // And the mirror image: a PCM-registered id refuses stream
    // registration.
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(7005), &desc));
    EXPECT_EQ(VN_IN_USE, Vn_RegisterStreamFile(harkentest::ObjectId(7005), path.c_str()));

    // Unregistration frees the name for either namespace.
    ASSERT_EQ(VN_OK, Vn_UnregisterStreamFile(harkentest::ObjectId(7004)));
    harken::StreamManager::StreamFacts facts;
    EXPECT_FALSE(session.Engine()->streams.FindFile(harkentest::ObjectId(7004), &facts));
    EXPECT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(7004), &desc));
}

// Illegal UTF-8 in the path is refused end to end, never undefined
// behavior: the streaming thread converts the path during the blocking
// register, so a byte sequence that is not valid UTF-8 must surface as
// VN_BAD_STREAM_FILE rather than escaping the conversion — the thread must
// not terminate and PostAndWait must not hang. Each literal terminates its
// hex escape at the quote so the following ASCII is a separate token.
constexpr const char* kIllegalUtf8Paths[] = {
    "\xFF\xFE\x80" "stream",  // bytes that are never UTF-8 lead bytes
    "\x80" "orphan",          // an isolated continuation byte, no lead
    "\xC0\xAF" "overlong",    // overlong two-byte encoding of '/'
};

TEST(StreamRegister, IllegalUtf8PathRefusedAndStreamThreadSurvives) {
    EngineSession session(MakeNullConfig());
    ASSERT_EQ(VN_OK, session.InitResult());

    for (const char* illegal : kIllegalUtf8Paths) {
        EXPECT_EQ(VN_BAD_STREAM_FILE,
                  Vn_RegisterStreamFile(harkentest::ObjectId(7101), illegal)) << illegal;
        harken::StreamManager::StreamFacts facts;
        EXPECT_FALSE(session.Engine()->streams.FindFile(harkentest::ObjectId(7101), &facts))
            << illegal << ": refusal must leave no registration";
    }

    // Proof the streaming thread outlived every refusal and PostAndWait was
    // signalled each time: a well-formed file still registers on the same
    // session and the update pump completes.
    const std::string path = TempPath("stream_reg_after_illegal.stream");
    WriteFileBytes(path, MakeValidImage(harkentest::ObjectId(7101)));
    EXPECT_EQ(VN_OK, Vn_RegisterStreamFile(harkentest::ObjectId(7101), path.c_str()));
    EXPECT_EQ(VN_OK, Vn_Update());
}

TEST(StreamRegister, IllegalUtf8ReplacePathRefusedOldFileKept) {
    EngineSession session(MakeNullConfig());
    ASSERT_EQ(VN_OK, session.InitResult());

    const std::string path = TempPath("stream_reg_replace_base.stream");
    WriteFileBytes(path, MakeValidImage(harkentest::ObjectId(7102)));
    ASSERT_EQ(VN_OK, Vn_RegisterStreamFile(harkentest::ObjectId(7102), path.c_str()));

    // An illegal-UTF-8 replacement path is a bad stream file with the old
    // registration untouched, never an escaping conversion.
    EXPECT_EQ(VN_BAD_STREAM_FILE,
              Vn_ReplaceStreamFile(harkentest::ObjectId(7102), kIllegalUtf8Paths[0]));

    // The original file is still registered and serving its own facts.
    harken::StreamManager::StreamFacts facts;
    ASSERT_TRUE(session.Engine()->streams.FindFile(harkentest::ObjectId(7102), &facts));
    EXPECT_EQ(1000u, facts.frameCount);
    EXPECT_EQ(kRate, facts.sampleRate);
}

// A well-formed multibyte UTF-8 path registers end to end. The UTF-8 funnel
// wrapped around the streaming thread's open must accept legal non-ASCII, not
// reject everything past 7-bit — the mirror of the refusals above, proving
// they measured ill-formed bytes rather than the mere presence of multibyte
// ones. The filename carries Chinese plus an emoji. The file is created
// through a path decoded from the same UTF-8 bytes the API is handed, so the
// test's write and the engine's UTF-8 -> native transcode resolve to one file;
// a narrow WriteFileBytes would decode those bytes in the ANSI codepage on
// Windows and name a different file. The hex escapes seal at the quote so the
// ASCII tail is a separate token.
TEST(StreamRegister, LegalUtf8PathRegistersEndToEnd) {
    EngineSession session(MakeNullConfig());
    ASSERT_EQ(VN_OK, session.InitResult());

    // The filename contains two CJK code points and a musical-note emoji.
    const std::string utf8Path = TempPath(
        "stream_reg_" "\xE6\xB5\x8B\xE8\xAF\x95" "\xF0\x9F\x8E\xB5" ".stream");
    const std::filesystem::path filePath(
        reinterpret_cast<const char8_t*>(utf8Path.c_str()));

    std::filesystem::create_directories(filePath.parent_path());
    {
        const std::vector<std::uint8_t> image = MakeValidImage(harkentest::ObjectId(7103));
        std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(out.good()) << "cannot create UTF-8-named stream file";
        out.write(reinterpret_cast<const char*>(image.data()),
                  static_cast<std::streamsize>(image.size()));
        ASSERT_TRUE(out.good());
    }

    EXPECT_EQ(VN_OK, Vn_RegisterStreamFile(harkentest::ObjectId(7103), utf8Path.c_str()));
    harken::StreamManager::StreamFacts facts;
    EXPECT_TRUE(session.Engine()->streams.FindFile(harkentest::ObjectId(7103), &facts));

    // Leave nothing behind: drop the registration, then the file.
    EXPECT_EQ(VN_OK, Vn_UnregisterStreamFile(harkentest::ObjectId(7103)));
    std::error_code ec;
    std::filesystem::remove(filePath, ec);
}

} // namespace


TEST(StreamRegister, StereoSmfObservationsCountPhysicalProviderShortReads) {
    using namespace harken;
    const unsigned frames = HK_SMF_PCM_CHUNK_FRAMES;
    const auto samples = ServiceSamples(2 * frames, 0);
    for (bool corrupt : {false, true}) {
        SCOPED_TRACE(corrupt);
        EngineSession session(MakeNullConfig(1, 64, kRate));
        ASSERT_EQ(VN_OK, session.InitResult());
        auto& streams = session.Engine()->streams;
        auto source = std::make_shared<ControlledSource>();
        const SmfInfo info{kRate, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, frames};
        ASSERT_EQ(VN_OK, BuildSmfMedia(info, {reinterpret_cast<const std::uint8_t*>(samples.data()),
            samples.size() * sizeof(float)}, source->bytes));
        SmfMedia media;
        ASSERT_EQ(VN_OK, OpenSmfMedia(source, 0, source->ByteCount(), SIZE_MAX, media));
        std::shared_ptr<const PackMediaRange> range;
        ASSERT_EQ(VN_OK, PrepareSmfRange(nullptr, media, SIZE_MAX, range));
        StreamManager::StreamFacts facts{};
        ASSERT_EQ(VN_OK, streams.ResolvePackSource(range, &facts));
        ASSERT_TRUE(streams.PrepareSlotWorkingSet(0, 2));
        source->maxRead = 1024;
        source->reads = 0;
        if (corrupt) source->bytes.back() ^= 1;

        std::uint64_t token = 0;
        ASSERT_EQ(VN_OK, streams.ActivateSlot(0, facts.fileIndex, 0, 0, frames, 1, &token));
        const auto monitor = harkentest::monitor::OpenIdentityEvents(4);
        streams.PublishPlaybackObservations();
        const auto rows = harkentest::monitor::ReadExecutionEvents<VnMonitorStreamFactV1>(monitor);
        ASSERT_FALSE(rows.empty());
        const auto& fact = rows.back().fact;
        EXPECT_EQ(token, fact.ringToken);
        EXPECT_GT(source->reads.load(), 1u);
        EXPECT_EQ(source->reads.load(), fact.totalReadCalls);
        EXPECT_EQ(media.payload->ByteCount(), fact.totalReadBytes);
        EXPECT_EQ(source->ByteCount() - source->maxRead, fact.readOffset);
        EXPECT_GE(fact.readEndNs, fact.readBeginNs + fact.readCostNs);
        EXPECT_EQ(corrupt ? 3u : 1u, fact.readStatus);
        EXPECT_EQ(corrupt ? VN_BAD_STREAM_FILE : VN_OK, fact.result);
        EXPECT_TRUE(streams.RetirePreparedSlot(streams.RingOf(0), token));
        EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(monitor));
    }
}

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
        StreamSpec spec;
        spec.soundId = harkentest::ObjectId(17901);
        spec.chunkFrames = 64;
        source->bytes = BuildStreamBytes(spec, ServiceSamples(8192, 0));
        source->maxRead = failure == 0 ? SIZE_MAX : 17;
        Manager::SourceToken request;
        ASSERT_EQ(VN_OK, streams.BeginSource(spec.soundId, source, false, 0, &request));
        ASSERT_TRUE(WaitUntil([&] { return streams.QuerySource(request) == Manager::PreparationState::Ready; }));
        Manager::StreamFacts facts{};
        ASSERT_EQ(VN_OK, streams.TakeSource(request, &facts));
        source->reads = 0; source->totalBytes = 0; source->failure = failure;
        if (failure == 3) {
            const auto toc = harken::ParseStreamTocEntry(source->bytes.data() + HK_PACK_STREAM_FILE_HEADER_BYTES);
            source->bytes[static_cast<std::size_t>(toc.payloadOffset)] ^= 1;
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
