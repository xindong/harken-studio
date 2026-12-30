#include "harken/media/MusicMedia.h"
#include "harken/media/DeferredStreamBatch.h"
#include "harken/media/ExternalMediaRoot.h"
#include "harken/core/EngineConfig.h"
#include "harken/media/PackFormat.h"
#include "harken/media/PackFormatV2.h"
#include "harken/media/PackMediaRange.h"
#include "harken/media/RuntimeMediaPlayback.h"
#include "harken/media/VorbisDecoder.h"
#include "Common/VorbisFixture.h"

#include <gtest/gtest.h>
#include <chrono>
#include <cstring>
#include <thread>

namespace harken::music {
namespace {

using namespace std::chrono_literals;

struct Bytes final : StreamByteSource {
    std::vector<std::uint8_t> data;
    const std::thread::id owner = std::this_thread::get_id();
    mutable std::atomic<unsigned> ownerReads{0}, allReads{0};
    std::atomic<bool> stall{false};
    std::uint64_t stallFrom{};
    mutable std::atomic<bool> stalled{false};
    std::uint64_t ByteCount() const noexcept override { return data.size(); }
    StreamReadResult ReadAt(std::uint64_t at, void* out, std::size_t count, StreamReadCancellation c) const override {
        if (std::this_thread::get_id() == owner) ++ownerReads;
        ++allReads;
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (at >= stallFrom && stall.load() && !c.IsCancelled() && std::chrono::steady_clock::now() < deadline) {
            stalled = true;
            std::this_thread::sleep_for(1ms);
        }
        if (c.IsCancelled()) return {StreamReadStatus::Cancelled, 0};
        if (at > data.size() || count > data.size() - at) return {};
        std::memcpy(out, data.data() + at, count);
        return {StreamReadStatus::Ok, count};
    }
};

EngineConfig Config(std::uint32_t capacity = 1024) {
    EngineConfig config{};
    config.maxStreams = 1;
    config.streamRingFrames = capacity;
    config.maxPackDecodeStagingBytes = 16u * 1024 * 1024;
    return config;
}

std::shared_ptr<const PackMediaRange> Open(const std::shared_ptr<Bytes>& file, VorbisCodec* codec = nullptr) {
    RuntimeMedia media;
    EXPECT_EQ(VN_OK, OpenRuntimeMedia(file, 0, file->ByteCount(), SIZE_MAX, media));
    std::shared_ptr<const PackMediaRange> range;
    EXPECT_EQ(VN_OK, PrepareRuntimeMediaRange(codec, media, SIZE_MAX, range, true));
    file->ownerReads = 0;
    file->allReads = 0;
    return range;
}

std::shared_ptr<const PackMediaRange> Pcm(const std::shared_ptr<Bytes>& file) {
    std::vector<float> samples(4096);
    for (unsigned i = 0; i < samples.size(); ++i) samples[i] = static_cast<float>(i) / 4096;
    RuntimeMediaInfo info{48000, 1, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, samples.size(), 13, 32};
    EXPECT_EQ(VN_OK, BuildRuntimeMedia(info,
        {reinterpret_cast<const std::uint8_t*>(samples.data()), samples.size() * sizeof(float)}, file->data));
    return Open(file);
}

MusicMediaRequest Request(const PackMediaRange& range) {
    MusicMediaRequest request;
    request.key.sequence = 7;
    request.key.attempt = 3;
    request.decodeEpoch = 3;
    request.contentRevision = range.contentRevision;
    request.leaf = 17;
    request.sound = {12, 44};
    request.resourceClosureToken = 51;
    request.firstFrame = 321;
    request.requiredThroughExclusive = 385;
    request.loopStartFrame = range.loop.startFrame;
    request.loopEndFrame = range.loop.endFrame;
    request.loopCount = 2;
    request.sourceStartFrame = request.loopEndFrame - 4;
    return request;
}

template <typename F>
bool Until(F&& probe) {
    const auto deadline = std::chrono::steady_clock::now() + 4s;
    do {
        if (probe()) return true;
        std::this_thread::sleep_for(1ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

VnResult Await(MusicMediaReservation& reservation, MusicMediaProof& proof) {
    VnResult result = VN_BACKPRESSURE;
    Until([&] {
        result = reservation.Poll(reservation.Request().key, proof);
        return result != VN_BACKPRESSURE;
    });
    return result;
}

bool Reclaimed(StreamManager& streams) {
    return Until([&] { streams.SyncServe(); return streams.FreeSlotCount() == 1; });
}

TEST(MusicMedia, SourceWindowUsesFractionalPhaseLoopReleaseAndOnlyRealLookahead) {
    MusicMediaRequest request;
    request.firstFrame = 37;
    request.sourceStartFrame = 98;
    request.sourcePhase.high = 1ull << 63;
    request.sourcePerOutput = 0.5;
    request.requiredThroughExclusive = 40;
    request.lookaheadFrames = 12;
    MusicMediaProof proof;
    ASSERT_EQ(VN_OK, CheckResidentMusicWindow(request, 100, proof));
    EXPECT_EQ(40u, proof.coveredThroughExclusive);
    EXPECT_EQ(2u, proof.contiguousSourceFrames);
    ++request.requiredThroughExclusive;
    EXPECT_EQ(VN_INVALID_ARG, CheckResidentMusicWindow(request, 100, proof));

    request.sourceStartFrame = 90;
    request.loopStartFrame = 80;
    request.loopEndFrame = 92;
    request.loopCount = 2;
    request.sourcePhase = {};
    request.sourcePerOutput = 1;
    request.requiredThroughExclusive = 37 + 22;
    ASSERT_EQ(VN_OK, CheckResidentMusicWindow(request, 100, proof));
    EXPECT_EQ(22u, proof.contiguousSourceFrames);
    EXPECT_TRUE(proof.crossesLoop);
    ++request.requiredThroughExclusive;
    EXPECT_EQ(VN_INVALID_ARG, CheckResidentMusicWindow(request, 100, proof));
    request.loopCount = 0;
    EXPECT_EQ(VN_OK, CheckResidentMusicWindow(request, 100, proof));
    EXPECT_EQ(35u, proof.contiguousSourceFrames);
}

TEST(MusicMedia, OptionalLookaheadShrinksAtTheTrueSourceRateWithoutTruncatingTheFirstQuantum) {
    MusicMediaRequest request;
    request.sourcePerOutput = 1.5;
    request.sourcePhase.high = 1ull << 63;
    request.firstFrame = 300;
    request.requiredThroughExclusive = 300 + 2048;
    ASSERT_EQ(VN_NO_STREAM, BoundMusicMediaWindow(request, 8192, 96, 64));
    EXPECT_EQ(2348u, request.requiredThroughExclusive);
    ASSERT_EQ(VN_OK, BoundMusicMediaWindow(request, 8192, 97, 64));
    EXPECT_EQ(364u, request.requiredThroughExclusive);
    EXPECT_EQ(1u, request.lookaheadFrames);
    request.sourceStartFrame = 8190;
    request.requiredThroughExclusive = 301;
    EXPECT_EQ(VN_OK, BoundMusicMediaWindow(request, 8192, 2, 64));
    EXPECT_EQ(301u, request.requiredThroughExclusive);
}

TEST(MusicMedia, FirstBlockCoverageAccountsForSpeedPhaseCapacityAndShortClips) {
    auto config = Config(4096);
    config.blockFrames = 512;
    config.prebufferMs = 1;
    MusicAudioBinding binding{1, MusicVoiceRole::Target, 250, 2300};
    MusicInstallScope fast(nullptr, nullptr, &binding, 16.0);
    StreamManager::ReplacementRequest request{};
    request.loopCount = 1;
    request.loopEndFrame = 96000;
    request.prebufferTargetFrames = 48;
    const StreamManager small(config);
    std::uint32_t first{};
    EXPECT_EQ(VN_NO_STREAM, fast.InitialBuffer(request, {}, 96000, config, small, first));
    EXPECT_EQ(48u, request.prebufferTargetFrames);
    config.streamRingFrames = 4097;
    const StreamManager rounded(config);
    ASSERT_EQ(8192u, rounded.RingFrames());
    ASSERT_EQ(VN_OK, fast.InitialBuffer(request, {}, 96000, config, rounded, first));
    EXPECT_EQ(8192u, first);
    EXPECT_EQ(8192u, request.prebufferTargetFrames);

    MusicInstallScope fractional(nullptr, nullptr, &binding, 1.5);
    ExactSourcePhase phase{};
    phase.high = UINT64_C(1) << 63;
    config.prebufferMs = 25;
    ASSERT_EQ(VN_OK, fractional.InitialBuffer(request, phase, 96000, config, rounded, first));
    EXPECT_EQ(769u, first);
    EXPECT_GT(request.prebufferTargetFrames, first);
    binding.endFrame = binding.beginFrame + 1;
    request.targetFrame = 95999;
    ASSERT_EQ(VN_OK, fractional.InitialBuffer(request, phase, 96000, config, rounded, first));
    EXPECT_EQ(1u, first);
    EXPECT_EQ(1u, request.prebufferTargetFrames);
}

TEST(MusicMedia, ExternalLocatorInheritsThePlannersOpenedGenerationWithoutReopeningIt) {
    const auto file = std::make_shared<Bytes>();
    const auto pcm = Pcm(file);
    ASSERT_TRUE(pcm);
    std::atomic<unsigned> opens{0};
    auto root = ExternalMediaRoot::FromResolver(
        [&](VnObjectId, const char*, std::shared_ptr<const StreamByteSource>* out) -> VnResult {
            if (out) {
                ++opens;
                *out = file;
            }
            return VN_OK;
        });
    auto request = Request(*pcm);
    std::shared_ptr<const PackMediaRange> locator, other, pinned;
    ASSERT_EQ(VN_OK, root->Locate(request.sound, "", locator));
    ASSERT_EQ(VN_OK, root->Locate({13, 44}, "", other));
    ASSERT_NE(nullptr, locator);
    EXPECT_EQ(0u, locator->frameCount);
    EXPECT_EQ(0u, locator->contentRevision);
    StreamManager streams(Config());
    StreamManager::StreamFacts facts{};
    std::shared_ptr<StreamManager::SourceOpen> job;
    VnResult status = VN_BACKPRESSURE;
    ASSERT_TRUE(Until([&] {
        status = streams.ResolvePackSource(locator, &facts, &pinned, &job);
        return status != VN_BACKPRESSURE;
    }));
    ASSERT_EQ(VN_OK, status);
    job.reset();
    ASSERT_NE(nullptr, pinned);
    ASSERT_EQ(pcm->contentRevision, facts.contentRevision);
    ASSERT_NE(0u, facts.sourceGeneration);
    request.sourceGeneration = facts.sourceGeneration;

    MusicMediaReservation selected;
    MusicMediaProof proof;
    status = selected.Prepare(streams, request, locator, proof);
    ASSERT_TRUE(status == VN_OK || status == VN_BACKPRESSURE) << status;
    ASSERT_EQ(VN_OK, Await(selected, proof));
    EXPECT_EQ(facts.fileIndex, proof.fileIndex);
    EXPECT_EQ(facts.sourceGeneration, proof.sourceGeneration);
    EXPECT_EQ(pinned, selected.Lease());
    EXPECT_TRUE(selected.MatchesRange(locator));
    EXPECT_FALSE(selected.MatchesRange(other));
    EXPECT_FALSE(selected.MatchesRange(pinned));
    pinned.reset();
    EXPECT_EQ(1u, opens.load());
    EXPECT_EQ(0u, file->ownerReads.load());

    auto stale = request;
    ++stale.contentRevision;
    MusicMediaReservation wrongRevision, wrongGeneration;
    EXPECT_EQ(VN_PACK_STALE_REVISION, wrongRevision.Prepare(streams, stale, locator, proof));
    stale = request;
    ++stale.sourceGeneration;
    EXPECT_EQ(VN_STALE_HANDLE, wrongGeneration.Prepare(streams, stale, locator, proof));
    EXPECT_EQ(1u, opens.load());
    // Even bit-identical files with the same sound ID cannot cross a resolver
    // replacement using a generation belonging to the old closure.
    auto replacement = ExternalMediaRoot::FromResolver(
        [&](VnObjectId, const char*, std::shared_ptr<const StreamByteSource>* out) -> VnResult {
            if (out) {
                ++opens;
                *out = file;
            }
            return VN_OK;
        });
    std::shared_ptr<const PackMediaRange> changed;
    ASSERT_EQ(VN_OK, replacement->Locate(request.sound, "", changed));
    ASSERT_NE(locator, changed);
    EXPECT_FALSE(selected.MatchesRange(changed));
    auto cross = request;
    ++cross.resourceClosureToken;
    MusicMediaReservation wrongClosure;
    ASSERT_EQ(VN_BACKPRESSURE, wrongClosure.Prepare(streams, cross, changed, proof));
    ASSERT_EQ(VN_STALE_HANDLE, Await(wrongClosure, proof));
    EXPECT_EQ(2u, opens.load());
    EXPECT_EQ(0u, file->ownerReads.load());
    EXPECT_TRUE(selected.MatchesRange(locator));
    selected.Cancel();
    EXPECT_FALSE(selected.MatchesRange(locator));
    EXPECT_TRUE(Reclaimed(streams));
}

TEST(MusicMedia, PrivateLoanIsTakenOnceAtExactGenerationLoopAndPhase) {
    StreamManager streams(Config());
    const auto file = std::make_shared<Bytes>();
    const auto range = Pcm(file);
    ASSERT_TRUE(range);
    auto r = Request(*range);
    r.sourcePhase.high = 1ull << 62;
    MusicMediaReservation loan;
    MusicMediaProof proof;
    const auto result = loan.Prepare(streams, r, range, proof);
    ASSERT_TRUE(result == VN_BACKPRESSURE || result == VN_OK);
    ASSERT_EQ(VN_OK, Await(loan, proof));
    EXPECT_TRUE(loan.MatchesRange(range));
    EXPECT_EQ(0u, file->ownerReads.load());
    EXPECT_NE(0u, proof.sourceGeneration);
    EXPECT_EQ(proof.sourceGeneration, loan.Request().sourceGeneration);
    EXPECT_EQ(r.requiredThroughExclusive, proof.coveredThroughExclusive);
    EXPECT_TRUE(proof.crossesLoop);
    EXPECT_TRUE(proof.decoded);
    EXPECT_EQ(0u, streams.FreeSlotCount());
    StreamManager::PreparedStream stream{};
    auto stale = proof;
    stale.decodeEpoch++;
    EXPECT_EQ(VN_STALE_HANDLE, loan.Take(stale, stream));
    stale = proof;
    stale.ringToken++;
    EXPECT_EQ(VN_STALE_HANDLE, loan.Take(stale, stream));
    stale = proof;
    stale.resourceClosureToken++;
    EXPECT_EQ(VN_STALE_HANDLE, loan.Take(stale, stream));
    const auto before = file->allReads.load();
    MusicAudioBinding binding;
    const StreamManager::ReplacementRequest install{proof.fileIndex, proof.sourceGeneration, proof.contentRevision,
        proof.firstSource, r.loopStartFrame, r.loopEndFrame, r.loopCount};
    {
        MusicInstallScope refused(&loan, &proof, &binding);
        EXPECT_EQ(VN_STALE_HANDLE, refused.Commit(55));
        ASSERT_EQ(VN_OK, refused.Borrow(streams, install, r.sourcePhase, stream));
        ASSERT_TRUE(MusicInstallScope::Borrowed(stream.ring));
        EXPECT_EQ(proof.ringToken, stream.ringToken);
        // No seat. The next attempt must see the same prefix without a re-read.
    }
    EXPECT_EQ(0u, binding.render);
    EXPECT_FALSE(MusicInstallScope::Borrowed(stream.ring));
    const auto* original = stream.ring;
    {
        MusicInstallScope scope(&loan, &proof, &binding);
        EXPECT_EQ(&scope, MusicInstallScope::Current());
        EXPECT_EQ(VN_STALE_HANDLE, scope.Borrow(streams, install, {}, stream));
        ASSERT_EQ(VN_OK, scope.Borrow(streams, install, r.sourcePhase, stream));
        EXPECT_EQ(original, stream.ring);
        ASSERT_EQ(VN_OK, scope.Commit(55));
        EXPECT_FALSE(MusicInstallScope::Borrowed(stream.ring));
        EXPECT_EQ(VN_STALE_HANDLE, scope.Commit(99));
        EXPECT_EQ(55u, binding.render);
        StreamManager::PreparedStream duplicate;
        EXPECT_EQ(VN_STALE_HANDLE, scope.Borrow(streams, install, r.sourcePhase, duplicate));
    }
    EXPECT_EQ(nullptr, MusicInstallScope::Current());
    EXPECT_EQ(before, file->allReads.load());
    EXPECT_EQ(proof.ringToken, stream.ringToken);
    ASSERT_NE(nullptr, stream.ring);
    loan.Retire();
    EXPECT_EQ(0u, streams.FreeSlotCount());
    const float* planes[kMaxChannels]{};
    ASSERT_GE(stream.ring->ContiguousRead(planes), 64u);
    for (unsigned i = 0; i < 64; ++i)
        EXPECT_FLOAT_EQ(static_cast<float>(i < 4 ? 28 + i : 13 + i - 4) / 4096, planes[0][i]);
    EXPECT_TRUE(streams.RetirePreparedSlot(stream.ring, stream.ringToken));
    EXPECT_TRUE(Reclaimed(streams));
}

TEST(MusicMedia, RebaseKeepsTheExactDecodedLoanAndInvalidatesOnlyTheOldAttempt) {
    StreamManager streams(Config());
    const auto file = std::make_shared<Bytes>();
    const auto range = Pcm(file);
    ASSERT_TRUE(range);
    auto old = Request(*range);
    old.sourcePhase = {71, 9};
    MusicMediaReservation loan;
    MusicMediaProof proof;
    const auto begun = loan.Prepare(streams, old, range, proof);
    ASSERT_TRUE(begun == VN_OK || begun == VN_BACKPRESSURE);
    ASSERT_EQ(VN_OK, Await(loan, proof));
    const auto first = proof;
    const auto reads = file->allReads.load();
    auto next = old;
    next.firstFrame += 8192;
    next.requiredThroughExclusive += 8192;
    ++next.key.attempt;
    ++next.decodeEpoch;
    ++next.leaf;
    const auto reject = [&](auto modify) {
        auto candidate = next;
        modify(candidate);
        EXPECT_EQ(VN_STALE_HANDLE, loan.Rebase(candidate, proof));
        EXPECT_EQ(old.key, loan.Request().key);
        EXPECT_EQ(old.firstFrame, loan.Request().firstFrame);
        EXPECT_EQ(old.key, proof.key);
        EXPECT_EQ(first.preparationGeneration, proof.preparationGeneration);
        EXPECT_EQ(first.ringToken, proof.ringToken);
    };
    reject([](auto& r) { ++r.key.sequence; });
    reject([](auto& r) { ++r.key.transportEpoch; });
    reject([](auto& r) { ++r.key.cancellationEpoch; });
    reject([](auto& r) { --r.key.attempt; });
    reject([](auto& r) { ++r.sound.low; });
    reject([](auto& r) { ++r.resourceClosureToken; });
    reject([](auto& r) { ++r.contentRevision; });
    reject([&](auto& r) { r.sourceGeneration = first.sourceGeneration + 1; });
    reject([](auto& r) { ++r.decodeEpoch; });
    reject([](auto& r) { ++r.sourceStartFrame; });
    reject([](auto& r) { ++r.sourcePhase.high; });
    reject([](auto& r) { ++r.sourcePhase.low; });
    reject([](auto& r) { ++r.loopStartFrame; });
    reject([](auto& r) { ++r.loopEndFrame; });
    reject([](auto& r) { ++r.loopCount; });
    reject([](auto& r) { r.sourcePerOutput = .5; });
    reject([](auto& r) { ++r.lookaheadFrames; });
    reject([](auto& r) { r.preferredPrebufferFrames = UINT32_MAX; });
    reject([](auto& r) { ++r.requiredThroughExclusive; });
    reject([](auto& r) { r.requiredThroughExclusive = r.firstFrame; });
    reject([](auto& r) { r.firstFrame = 0; r.requiredThroughExclusive = 8; });
    // An unrelated start reserved the last nominal slot while we waited.
    // This handoff already owns its private ring and needs no second slot.
    ++next.pendingSlotReservations;
    ASSERT_EQ(VN_OK, loan.Rebase(next, proof));
    EXPECT_EQ(next.key, proof.key);
    EXPECT_EQ(next.leaf, proof.leaf);
    EXPECT_EQ(next.decodeEpoch, proof.decodeEpoch);
    EXPECT_EQ(next.firstFrame, proof.firstFrame);
    EXPECT_EQ(next.requiredThroughExclusive, proof.coveredThroughExclusive);
    EXPECT_EQ(first.sourceGeneration, loan.Request().sourceGeneration);
    EXPECT_EQ(first.ringToken, proof.ringToken);
    EXPECT_EQ(first.preparationGeneration, proof.preparationGeneration);
    EXPECT_EQ(first.decodedSourceFrames, proof.decodedSourceFrames);
    EXPECT_EQ(reads, file->allReads.load());
    StreamManager::PreparedStream stream;
    EXPECT_EQ(VN_STALE_HANDLE, loan.Take(first, stream));
    EXPECT_EQ(VN_STALE_HANDLE, loan.Rebase(old, proof));
    ASSERT_EQ(VN_OK, loan.Take(proof, stream));
    ASSERT_EQ(proof.ringToken, stream.ringToken);
    EXPECT_EQ(VN_STALE_HANDLE, loan.Rebase(next, proof));
    EXPECT_TRUE(streams.RetirePreparedSlot(stream.ring, stream.ringToken));
    EXPECT_TRUE(Reclaimed(streams));
}

TEST(MusicMedia, RetargetAfterQueueAdvanceKeepsOnlyTheExactPrivateCoverage) {
    StreamManager streams(Config());
    const auto file = std::make_shared<Bytes>();
    const auto range = Pcm(file);
    ASSERT_TRUE(range);
    auto old = Request(*range);
    old.key = {5, 7, 41, 9, 11, 12, 22, 91, 42, 3, 23, 24};
    old.sourcePhase = {31, 9};
    MusicMediaReservation loan;
    MusicMediaProof proof;
    const auto begun = loan.Prepare(streams, old, range, proof);
    ASSERT_TRUE(begun == VN_OK || begun == VN_BACKPRESSURE);
    ASSERT_EQ(VN_OK, Await(loan, proof));
    const auto first = proof;
    auto next = old;
    next.firstFrame += 48000;
    next.requiredThroughExclusive += 48000;
    ++next.key.sequence;
    next.key.attempt = next.decodeEpoch = 1;
    ++next.leaf;
    const auto reject = [&](auto modify) {
        auto candidate = next;
        modify(candidate);
        EXPECT_EQ(VN_STALE_HANDLE, loan.Retarget(candidate, proof));
        EXPECT_EQ(first.key, loan.Request().key);
        EXPECT_EQ(first.firstFrame, loan.Request().firstFrame);
        EXPECT_EQ(first.key, proof.key);
        EXPECT_EQ(first.leaf, proof.leaf);
        EXPECT_EQ(first.ringToken, proof.ringToken);
    };
    reject([](auto& r) { ++r.key.session; });
    reject([](auto& r) { ++r.key.world; });
    reject([](auto& r) { ++r.key.treeGeneration; });
    reject([](auto& r) { ++r.key.cancellationEpoch; });
    reject([](auto& r) { ++r.key.firing; });
    reject([](auto& r) { ++r.key.ownerSlot; });
    reject([](auto& r) { ++r.key.ownerGeneration; });
    reject([](auto& r) { ++r.key.transportEpoch; });
    reject([](auto& r) { ++r.key.contentRevision; });
    reject([](auto& r) { ++r.key.ruleRevision; });
    reject([](auto& r) { r.key.sequence -= 2; });
    reject([](auto& r) { r.key.attempt = r.decodeEpoch = 0; });
    reject([](auto& r) { --r.key.sequence; });
    reject([](auto& r) { r.leaf = 0; });
    reject([](auto& r) { ++r.sound.high; });
    reject([](auto& r) { ++r.resourceClosureToken; });
    reject([](auto& r) { ++r.contentRevision; });
    reject([&](auto& r) { r.sourceGeneration = first.sourceGeneration + 1; });
    reject([&](auto& r) { r.decodeEpoch = old.decodeEpoch; });
    reject([](auto& r) { ++r.sourceStartFrame; });
    reject([](auto& r) { ++r.sourcePhase.low; });
    reject([](auto& r) { ++r.sourcePhase.high; });
    reject([](auto& r) { r.sourcePerOutput = 1.5; });
    reject([](auto& r) { ++r.loopStartFrame; });
    reject([](auto& r) { ++r.loopEndFrame; });
    reject([](auto& r) { ++r.loopCount; });
    reject([](auto& r) { r.preferredPrebufferFrames = UINT32_MAX; });
    reject([](auto& r) { ++r.requiredThroughExclusive; });

    EXPECT_EQ(VN_STALE_HANDLE, loan.Rebase(next, proof));
    ASSERT_EQ(VN_OK, loan.Retarget(next, proof));
    const auto second = proof;
    EXPECT_EQ(next.key, second.key);
    EXPECT_EQ(next.leaf, second.leaf);
    EXPECT_EQ(first.sourceGeneration, second.sourceGeneration);
    EXPECT_EQ(first.decodedSourceFrames, second.decodedSourceFrames);
    EXPECT_EQ(first.ringToken, second.ringToken);
    EXPECT_EQ(first.preparationGeneration, second.preparationGeneration);
    EXPECT_EQ(VN_STALE_HANDLE, loan.Poll(first.key, proof));
    EXPECT_EQ(VN_STALE_HANDLE, loan.Retarget(next, proof));
    auto previous = next;
    --previous.leaf;
    EXPECT_EQ(VN_STALE_HANDLE, loan.Retarget(previous, proof));
    ++next.leaf;
    ASSERT_EQ(VN_OK, loan.Retarget(next, proof));
    EXPECT_EQ(next.leaf, proof.leaf);
    EXPECT_EQ(first.ringToken, proof.ringToken);
    StreamManager::PreparedStream stream;
    EXPECT_EQ(VN_STALE_HANDLE, loan.Take(first, stream));
    EXPECT_EQ(VN_STALE_HANDLE, loan.Take(second, stream));
    ASSERT_EQ(VN_OK, loan.Take(proof, stream));
    ++next.key.sequence;
    EXPECT_EQ(VN_STALE_HANDLE, loan.Retarget(next, proof));
    EXPECT_TRUE(streams.RetirePreparedSlot(stream.ring, stream.ringToken));
    EXPECT_TRUE(Reclaimed(streams));
}

TEST(MusicMedia, RetimeReprovesAnUnconsumedReadWithoutChangingItsRing) {
    StreamManager streams(Config());
    const auto file = std::make_shared<Bytes>();
    const auto range = Pcm(file);
    ASSERT_TRUE(range);
    auto request = Request(*range);
    MusicMediaReservation loan;
    MusicMediaProof proof;
    file->stall = true;
    ASSERT_EQ(VN_BACKPRESSURE, loan.Prepare(streams, request, range, proof));
    ASSERT_TRUE(Until([&] { return file->allReads.load() != 0; }));
    const auto first = proof;
    auto next = request;
    next.firstFrame += 8192;
    next.requiredThroughExclusive += 8192;
    next.sourcePerOutput = .5;
    ++next.key.attempt;
    ++next.decodeEpoch;
    ++next.leaf;
    const auto retained = loan.Retime(next, proof);
    file->stall = false;
    ASSERT_TRUE(retained);
    EXPECT_EQ(VN_STALE_HANDLE, loan.Poll(request.key, proof));
    ASSERT_EQ(VN_OK, Await(loan, proof));
    EXPECT_EQ(first.ringToken, proof.ringToken);
    EXPECT_EQ(first.preparationGeneration, proof.preparationGeneration);
    const auto ready = proof;
    const auto reads = file->allReads.load();
    auto invalid = next;
    ++invalid.sourceStartFrame;
    EXPECT_FALSE(loan.Retime(invalid, proof));
    invalid = next;
    ++invalid.key.transportEpoch;
    EXPECT_FALSE(loan.Retime(invalid, proof));
    invalid = next;
    invalid.preferredPrebufferFrames = UINT32_MAX;
    EXPECT_FALSE(loan.Retime(invalid, proof));
    EXPECT_EQ(ready.key, proof.key);
    request.key.attempt = next.key.attempt + 1;
    request.decodeEpoch = request.key.attempt;
    request.leaf = next.leaf + 1;
    ASSERT_TRUE(loan.Retime(request, proof));
    StreamManager::PreparedStream stream;
    EXPECT_EQ(VN_STALE_HANDLE, loan.Take(ready, stream));
    EXPECT_EQ(VN_STALE_HANDLE, loan.Take(proof, stream));
    ASSERT_EQ(VN_OK, Await(loan, proof));
    EXPECT_EQ(request.requiredThroughExclusive, proof.coveredThroughExclusive);
    EXPECT_EQ(first.ringToken, proof.ringToken);
    EXPECT_EQ(reads, file->allReads.load());
    loan.Cancel();
    EXPECT_FALSE(loan.Retime(next, proof));
    EXPECT_TRUE(Reclaimed(streams));
}

TEST(MusicMedia, SlowReadCancellationCannotTransferIntoReusedSlot) {
    StreamManager streams(Config());
    const auto file = std::make_shared<Bytes>();
    const auto range = Pcm(file);
    ASSERT_TRUE(range);
    auto r = Request(*range);
    MusicMediaReservation loan;
    MusicMediaProof proof;
    file->stall = true;
    ASSERT_EQ(VN_BACKPRESSURE, loan.Prepare(streams, r, range, proof));
    EXPECT_EQ(MusicMediaState::Buffering, proof.state);
    ASSERT_TRUE(Until([&] { return file->allReads.load() != 0; }));
    const auto previous = proof;
    auto retarget = r;
    ++retarget.key.sequence;
    EXPECT_EQ(VN_STALE_HANDLE, loan.Retarget(retarget, proof));
    loan.Cancel();
    EXPECT_EQ(VN_STALE_HANDLE, loan.Retarget(retarget, proof));
    file->stall = false;
    EXPECT_EQ(VN_STALE_HANDLE, loan.Poll(r.key, proof));
    ASSERT_TRUE(Reclaimed(streams));
    loan.Retire();
    r.key.attempt++;
    const auto result = loan.Prepare(streams, r, range, proof);
    ASSERT_TRUE(result == VN_BACKPRESSURE || result == VN_OK);
    ASSERT_EQ(VN_OK, Await(loan, proof));
    EXPECT_NE(previous.preparationGeneration, proof.preparationGeneration);
    EXPECT_NE(previous.ringToken, proof.ringToken);
    StreamManager::PreparedStream stream;
    EXPECT_EQ(VN_STALE_HANDLE, loan.Take(previous, stream));
    EXPECT_EQ(0u, file->ownerReads.load());
    loan.Cancel();
    EXPECT_TRUE(Reclaimed(streams));
}

TEST(MusicMedia, NeverPromotesClippedCapacityOrCorruptData) {
    StreamManager streams(Config(128));
    const auto file = std::make_shared<Bytes>();
    const auto range = Pcm(file);
    ASSERT_TRUE(range);
    auto r = Request(*range);
    MusicMediaReservation loan;
    MusicMediaProof proof;
    r.requiredThroughExclusive = r.firstFrame + 129;
    ASSERT_EQ(VN_NO_STREAM, loan.Prepare(streams, r, range, proof));
    EXPECT_EQ(MusicMediaState::Fault, proof.state);
    ASSERT_TRUE(Reclaimed(streams));
    loan.Retire();
    r.requiredThroughExclusive = r.firstFrame + 16;
    file->data.back() ^= 8;
    const auto result = loan.Prepare(streams, r, range, proof);
    ASSERT_TRUE(result == VN_BACKPRESSURE || result == VN_BAD_STREAM_FILE);
    EXPECT_EQ(VN_BAD_STREAM_FILE, Await(loan, proof));
    EXPECT_EQ(MusicMediaState::Fault, proof.state);
    EXPECT_TRUE(Reclaimed(streams));
}

TEST(MusicMedia, ReadyFirstBlockDoesNotSkipAnOutstandingRequestedRead) {
    StreamManager streams(Config(8192));
    const auto file = std::make_shared<Bytes>();
    std::vector<float> samples(2 * 16384, .125f);
    const RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, samples.size() / 2};
    ASSERT_EQ(VN_OK, BuildRuntimeMedia(info, {reinterpret_cast<const std::uint8_t*>(samples.data()),
        samples.size() * sizeof(float)}, file->data));
    const auto range = Open(file);
    ASSERT_TRUE(range);
    const auto chunk = LoadLE32(file->data.data() + offsetof(HkRuntimeMediaHeader, pcmChunkFrames));
    const auto payload = LoadLE64(file->data.data() + offsetof(HkRuntimeMediaHeader, payloadOffset));
    ASSERT_GT(chunk, 512u);
    ASSERT_LT(chunk, streams.RingFrames());
    file->stallFrom = payload + chunk * 2 * sizeof(float);
    file->stall = true;

    auto request = Request(*range);
    request.loopCount = 1;
    request.sourceStartFrame = 0;
    request.requiredThroughExclusive = request.firstFrame + chunk + 512;
    ASSERT_EQ(VN_OK, BoundMusicMediaWindow(request, range->frameCount, streams.RingFrames(), 512));
    ASSERT_EQ(request.firstFrame + 512, request.requiredThroughExclusive);
    ASSERT_GT(request.preferredPrebufferFrames, chunk);
    MusicMediaReservation loan;
    MusicMediaProof proof;
    ASSERT_EQ(VN_BACKPRESSURE, loan.Prepare(streams, request, range, proof));
    ASSERT_TRUE(Until([&] { return file->stalled.load(); }));
    EXPECT_EQ(VN_BACKPRESSURE, loan.Poll(request.key, proof));
    EXPECT_EQ(request.requiredThroughExclusive, proof.coveredThroughExclusive);
    EXPECT_EQ(MusicMediaState::Buffering, proof.state);
    EXPECT_LT(proof.contiguousSourceFrames, request.preferredPrebufferFrames);
    file->stall = false;
    ASSERT_EQ(VN_OK, Await(loan, proof));
    EXPECT_GE(proof.contiguousSourceFrames, request.preferredPrebufferFrames);
    loan.Cancel();
    EXPECT_TRUE(Reclaimed(streams));
}

TEST(MusicMedia, WholeVorbisPacketsCanLimitTheCushionButNeverTheFirstBlock) {
    const auto fixture = test::MakeVorbisFixture(1, false, 0, 0, HK_PACK_VORBIS_SEEK_GRAIN, true, 173);
    VorbisCodec codec(1);
    StreamManager streams(Config(4096), &codec);
    auto file = std::make_shared<Bytes>();
    const RuntimeMediaInfo info{48000, 1, HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT, fixture.reference.size()};
    ASSERT_EQ(VN_OK, BuildRuntimeMedia(info, fixture.media, file->data));
    const auto range = Open(file, &codec);
    ASSERT_TRUE(range);
    for (const auto speed : {1, 16}) {
        SCOPED_TRACE(speed);
        auto request = Request(*range);
        request.sourceStartFrame = 117;
        request.loopCount = 1;
        request.sourcePerOutput = speed;
        request.requiredThroughExclusive = request.firstFrame + 4800;
        ASSERT_EQ(VN_OK, BoundMusicMediaWindow(request, range->frameCount, streams.RingFrames(), 256));
        ASSERT_EQ(4096u, request.preferredPrebufferFrames);
        ASSERT_EQ(request.firstFrame + 256, request.requiredThroughExclusive);
        MusicMediaReservation loan;
        MusicMediaProof proof;
        auto result = loan.Prepare(streams, request, range, proof);
        if (result == VN_BACKPRESSURE) result = Await(loan, proof);
        ASSERT_GT(proof.contiguousSourceFrames, 256u);
        ASSERT_LT(proof.contiguousSourceFrames, request.preferredPrebufferFrames);
        if (speed == 16) {
            EXPECT_EQ(VN_NO_STREAM, result);
            EXPECT_EQ(MusicMediaState::Fault, proof.state);
            EXPECT_LT(proof.coveredThroughExclusive, request.requiredThroughExclusive);
        } else {
            ASSERT_EQ(VN_OK, result);
            ASSERT_TRUE(proof.decoded);
            ASSERT_EQ(request.requiredThroughExclusive, proof.coveredThroughExclusive);
            auto next = request;
            ++next.key.sequence;
            ++next.leaf;
            next.firstFrame += 8192;
            next.requiredThroughExclusive += 8192;
            ASSERT_EQ(VN_OK, loan.Retarget(next, proof));
            StreamManager::PreparedStream stream;
            ASSERT_EQ(VN_OK, loan.Take(proof, stream));
            PCMView view{};
            ASSERT_EQ(StreamDecodeResult::Ready, stream.ring->packetDecoder->ReadStream(*stream.ring, 16, 0, view));
            ASSERT_EQ(16u, view.frames);
            for (unsigned i = 0; i < view.frames; ++i)
                EXPECT_NEAR(fixture.reference[117 + i], view.ReadSample(0, i), 0.0002f);
            EXPECT_TRUE(streams.RetirePreparedSlot(stream.ring, stream.ringToken));
        }
        ASSERT_TRUE(Reclaimed(streams));
    }
    EXPECT_EQ(0u, file->ownerReads.load());
}

TEST(MusicMedia, InitialDeferredBatchPrimesOnlyMusicAndKeepsTheSameRingOnRetry) {
    const auto fixture = test::MakeVorbisFixture(1, false, 0, 0, HK_PACK_VORBIS_SEEK_GRAIN, true, 173);
    VorbisCodec codec(1);
    StreamManager streams(Config(4096), &codec);
    auto file = std::make_shared<Bytes>();
    const RuntimeMediaInfo info{48000, 1, HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT, fixture.reference.size(), 0, 0};
    ASSERT_EQ(VN_OK, BuildRuntimeMedia(info, fixture.media, file->data));
    const auto range = Open(file, &codec);
    ASSERT_TRUE(range);
    StreamManager::StreamFacts facts;
    std::shared_ptr<StreamManager::SourceOpen> job;
    std::shared_ptr<const PackMediaRange> lease;
    VnResult result = VN_BACKPRESSURE;
    ASSERT_TRUE(Until([&] {
        result = streams.ResolvePackSource(range, &facts, &lease, &job);
        return result != VN_BACKPRESSURE;
    }));
    ASSERT_EQ(VN_OK, result);
    constexpr auto first = 117;
    const StreamManager::ReplacementRequest request{facts.fileIndex, facts.sourceGeneration, facts.contentRevision,
        first, 0, facts.frameCount, 1, 512};
    for (const bool prime : {false, true}) {
        SCOPED_TRACE(prime);
        const auto firstBlock = prime ? request.prebufferTargetFrames : 0u;
        DeferredStreamBatch batch(streams);
        StreamManager::PreparedStream stream, retry;
        {
            DeferredStreamBatch::Scope scope(&batch);
            ASSERT_EQ(VN_OK, batch.Borrow(request, &stream, firstBlock));
            ASSERT_TRUE(Until([&] { return (result = batch.Readiness()) != VN_BACKPRESSURE; }));
            ASSERT_EQ(VN_OK, result);
        }
        ASSERT_NE(nullptr, stream.ring);
        auto& ring = *stream.ring;
        ASSERT_NE(nullptr, ring.packetDecoder);
        ASSERT_TRUE(batch.HasReadiness());
        EXPECT_FALSE(batch.Waiting());
        const auto packet = ring.packetRead.load();
        EXPECT_EQ(prime, packet != 0);
        EXPECT_EQ(0u, ring.readIndex.load());
        {
            DeferredStreamBatch::Scope scope(&batch);
            ASSERT_EQ(VN_OK, batch.Borrow(request, &retry, firstBlock));
            ASSERT_EQ(VN_OK, batch.Readiness());
            EXPECT_EQ(stream.ringToken, retry.ringToken);
            EXPECT_EQ(packet, ring.packetRead.load());
        }
        batch.TransferToVoices();
        EXPECT_FALSE(batch.HasReadiness());
        PCMView view{};
        ASSERT_EQ(StreamDecodeResult::Ready, ring.packetDecoder->ReadStream(ring, 16, 0, view));
        ASSERT_EQ(16u, view.frames);
        for (unsigned i = 0; i < view.frames; ++i)
            EXPECT_NEAR(fixture.reference[first + i], view.ReadSample(0, i), 0.0002f);
        EXPECT_TRUE(streams.RetirePreparedSlot(stream.ring, stream.ringToken));
        ASSERT_TRUE(Reclaimed(streams));
    }
    // This seek leaves less than one packet of spare ring space. The
    // optional cushion can shrink, but 256 outputs at 16x require all 4096.
    auto full = request;
    full.prebufferTargetFrames = streams.RingFrames();
    for (const auto required : {0u, 512u, 4096u}) {
        SCOPED_TRACE(required);
        {
            DeferredStreamBatch batch(streams);
            DeferredStreamBatch::Scope scope(&batch);
            StreamManager::PreparedStream stream;
            ASSERT_EQ(VN_OK, batch.Borrow(full, &stream, required));
            ASSERT_TRUE(Until([&] { return (result = batch.Readiness()) != VN_BACKPRESSURE; }));
            ASSERT_GE(stream.ring->ReadAvailable(), 512u);
            ASSERT_LT(stream.ring->ReadAvailable(), full.prebufferTargetFrames);
            EXPECT_EQ(required == 4096 ? VN_NO_STREAM : VN_OK, result);
            ASSERT_TRUE(batch.HasReadiness());
            EXPECT_EQ(result, batch.Readiness());
            batch.Reselect();
            EXPECT_FALSE(batch.HasReadiness());
        }
        ASSERT_TRUE(Reclaimed(streams));
    }
    EXPECT_EQ(0u, file->ownerReads.load());
}

void CheckVorbisLoopStart(bool postponed) {
    const auto fixture = test::MakeVorbisFixture(1, false, 8001, 10037,
        HK_PACK_VORBIS_SEEK_GRAIN, true, 31);
    VorbisCodec codec(1);
    StreamManager streams(Config(4096), &codec);
    auto file = std::make_shared<Bytes>();
    RuntimeMediaInfo info{48000, 1, HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT, fixture.reference.size(), 8001, 10037};
    ASSERT_EQ(VN_OK, BuildRuntimeMedia(info, fixture.media, file->data));
    const auto range = Open(file, &codec);
    ASSERT_TRUE(range);
    const auto r = Request(*range);
    MusicMediaReservation loan;
    MusicMediaProof proof;
    ASSERT_EQ(VN_BACKPRESSURE, loan.Prepare(streams, r, range, proof));
    EXPECT_EQ(MusicMediaState::Opening, proof.state);
    auto next = r;
    ++next.key.attempt;
    ++next.decodeEpoch;
    ++next.leaf;
    next.firstFrame += 4096;
    next.requiredThroughExclusive += 4096;
    EXPECT_EQ(VN_STALE_HANDLE, loan.Rebase(next, proof));
    ASSERT_EQ(VN_OK, Await(loan, proof));
    EXPECT_EQ(0u, file->ownerReads.load());
    EXPECT_TRUE(proof.decoded);
    EXPECT_TRUE(proof.crossesLoop);
    EXPECT_EQ(4u, proof.decodedSourceFrames);
    EXPECT_GE(proof.contiguousSourceFrames, 64u);
    const auto token = proof.ringToken;
    ASSERT_EQ(VN_OK, loan.Rebase(next, proof));
    EXPECT_EQ(token, proof.ringToken);
    EXPECT_EQ(4u, proof.decodedSourceFrames);
    std::unique_ptr<MusicMediaReservation> saved;
    if (postponed) {
        ++next.key.attempt;
        ++next.decodeEpoch;
        next.firstFrame += 4096;
        next.requiredThroughExclusive += 4096;
        saved = loan.SaveUnheard(next, proof);
        ASSERT_TRUE(saved);
        loan.Cancel();
        ASSERT_TRUE(Reclaimed(streams));
        ASSERT_EQ(VN_OK, Await(*saved, proof));
        EXPECT_NE(token, proof.ringToken);
    }
    StreamManager::PreparedStream prepared;
    ASSERT_EQ(VN_OK, (saved ? *saved : loan).Take(proof, prepared));
    ASSERT_TRUE(prepared.ring);
    auto& ring = *prepared.ring;
    ASSERT_TRUE(ring.packetDecoder);
    EXPECT_EQ(0u, ring.readIndex.load());
    std::uint32_t count = 0;
    while (count < 64) {
        PCMView view{};
        ASSERT_EQ(StreamDecodeResult::Ready, ring.packetDecoder->ReadStream(ring, 64 - count, 0, view));
        ASSERT_GT(view.frames, 0u);
        for (unsigned i = 0; i < view.frames; ++i) {
            const auto k = i + count;
            const auto index = k < 4 ? r.sourceStartFrame + k : r.loopStartFrame + k - 4;
            EXPECT_NEAR(fixture.reference[index], view.ReadSample(0, i), 0.0002f);
        }
        count += static_cast<std::uint32_t>(view.frames);
        ring.AdvanceRead(static_cast<std::uint32_t>(view.frames));
    }
    ASSERT_TRUE(streams.RetirePreparedSlot(prepared.ring, prepared.ringToken));
    EXPECT_TRUE(Reclaimed(streams));
    codec.states.Collect();
    EXPECT_EQ(0u, codec.states.ActiveBytes());
}

TEST(MusicMedia, ColdVorbisPrimePreservesFirstSampleAndLoopForTheRealDecoder) {
    CheckVorbisLoopStart(false);
}

TEST(MusicMedia, PostponedVorbisRestoresLoopAndPrimesANewDecoder) {
    CheckVorbisLoopStart(true);
}

} // namespace
} // namespace harken::music
