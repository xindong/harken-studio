#include "harken/media/MusicMedia.h"

#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/media/PackMediaRange.h"
#include "harken/media/VorbisDecoder.h"

#include <algorithm>
#include <new>

namespace harken::music {
namespace {

using Frame = std::uint64_t;
thread_local MusicInstallScope* currentScope{};

MusicMediaProof Initial(const MusicMediaRequest& r) noexcept {
    MusicMediaProof p{};
    p.key = r.key;
    p.leaf = r.leaf;
    p.resourceClosureToken = r.resourceClosureToken;
    p.contentRevision = r.contentRevision;
    p.sourceGeneration = r.sourceGeneration;
    p.decodeEpoch = r.decodeEpoch;
    p.firstSource = r.sourceStartFrame;
    p.firstFrame = p.coveredThroughExclusive = r.firstFrame;
    p.sourcePhase = r.sourcePhase;
    return p;
}

bool Same(const MusicMediaProof& a, const MusicMediaProof& b) noexcept {
    return a.key == b.key && a.leaf == b.leaf && a.resourceClosureToken == b.resourceClosureToken &&
        a.contentRevision == b.contentRevision && a.sourceGeneration == b.sourceGeneration &&
        a.decodeEpoch == b.decodeEpoch && a.firstSource == b.firstSource && a.firstFrame == b.firstFrame &&
        a.sourcePhase.high == b.sourcePhase.high && a.sourcePhase.low == b.sourcePhase.low &&
        a.contiguousSourceFrames == b.contiguousSourceFrames && a.coveredThroughExclusive == b.coveredThroughExclusive &&
        a.fileIndex == b.fileIndex && a.ringToken == b.ringToken && a.preparationGeneration == b.preparationGeneration &&
        a.decodedSourceFrames == b.decodedSourceFrames && a.crossesLoop == b.crossesLoop && a.decoded == b.decoded &&
        a.state == b.state && a.result == b.result && a.terminal == b.terminal;
}

// All lengths are unfolded source samples. The final pass plays the release
// after loopEnd, exactly as the stream producer and PCM reader do.
struct Window {
    Frame extent{}, loopEnd{}, frames{};
    SourcePhaseStep step{};
    const MusicMediaRequest& r;

    bool Init(Frame sourceFrames) noexcept {
        loopEnd = r.loopEndFrame ? r.loopEndFrame : sourceFrames;
        if (r.sourceStartFrame >= sourceFrames || r.loopStartFrame > loopEnd ||
            loopEnd > sourceFrames || r.firstFrame >= r.requiredThroughExclusive ||
            (r.loopCount != 1 && (r.loopStartFrame == loopEnd || r.sourceStartFrame >= loopEnd)) ||
            !DecodeSourcePhaseStep(r.sourcePerOutput, &step)) return false;
        extent = sourceFrames - r.sourceStartFrame;
        if (r.loopCount != 1) {
            const auto length = loopEnd - r.loopStartFrame;
            const auto wraps = r.loopCount - 1u;
            if (!r.loopCount || wraps > (UINT64_MAX - extent) / length) extent = UINT64_MAX;
            else extent += length * wraps;
        }
        return Required(r.requiredThroughExclusive - r.firstFrame, frames);
    }

    bool Required(Frame outputs, Frame& needed) const noexcept {
        if (!outputs) { needed = 0; return true; }
        const auto last = JumpSourcePhase(step, r.sourcePhase, outputs - 1);
        if (last >= extent) return false;
        const auto lookahead = std::min<Frame>(r.lookaheadFrames, extent - last - 1);
        needed = std::max(last + 1 + lookahead,
            std::min(extent, JumpSourcePhase(step, r.sourcePhase, outputs)));
        return true;
    }

    void Update(Frame available, MusicMediaProof& proof) const noexcept {
        proof.contiguousSourceFrames = std::min(available, extent);
        Frame low = 0, high = r.requiredThroughExclusive - r.firstFrame;
        if (available >= frames) low = high;
        while (low < high) {
            const auto middle = high - (high - low) / 2;
            Frame span = 0;
            if (Required(middle, span) && span <= available) low = middle;
            else high = middle - 1;
        }
        proof.coveredThroughExclusive = r.firstFrame + low;
        proof.crossesLoop = r.loopCount != 1 && std::min(available, frames) > loopEnd - r.sourceStartFrame;
    }
};

} // namespace

VnResult BoundMusicMediaWindow(MusicMediaRequest& request, Frame sourceFrames,
                               std::uint32_t sourceCapacity, std::uint32_t minimumOutputFrames) noexcept {
    if (!sourceCapacity || !minimumOutputFrames || request.requiredThroughExclusive <= request.firstFrame)
        return VN_INVALID_ARG;
    auto candidate = request;
    // Runtime PlayStream uses the linear kernel, even above unity rate.
    candidate.lookaheadFrames = std::max(1u, candidate.lookaheadFrames);
    const Frame requested = request.requiredThroughExclusive - request.firstFrame;
    Frame low = std::min<Frame>(requested, minimumOutputFrames);
    Frame high = requested;
    candidate.requiredThroughExclusive = candidate.firstFrame + low;
    Window window{.r = candidate};
    if (!window.Init(sourceFrames)) return VN_INVALID_ARG;
    if (window.frames > sourceCapacity) return VN_NO_STREAM;
    while (low < high) {
        const auto middle = high - (high - low) / 2;
        Frame needed = 0;
        if (window.Required(middle, needed) && needed <= sourceCapacity) low = middle;
        else high = middle - 1;
    }
    Frame preferred{};
    if (!window.Required(low, preferred)) return VN_INVALID_ARG;
    candidate.preferredPrebufferFrames = static_cast<std::uint32_t>(preferred);
    request = candidate;
    return VN_OK;
}

VnResult CheckResidentMusicWindow(const MusicMediaRequest& request, Frame sourceFrames,
                                  MusicMediaProof& proof) noexcept {
    proof = Initial(request);
    Window window{.r = request};
    if (!window.Init(sourceFrames)) {
        proof.state = MusicMediaState::Fault;
        return proof.result = VN_INVALID_ARG;
    }
    window.Update(window.frames, proof);
    proof.decoded = true;
    proof.decodedSourceFrames = window.frames;
    proof.state = MusicMediaState::Covered;
    return VN_OK;
}

VnResult PrimeMusicStreamPacket(StreamRing& ring, std::uint32_t& decodedFrames) noexcept {
    decodedFrames = 0;
    if (!ring.ReadAvailable()) return ring.SourceEnded() ? VN_BAD_STREAM_FILE : VN_BACKPRESSURE;
    auto* decoder = dynamic_cast<VorbisStatePool::State*>(ring.packetDecoder);
    if (!decoder) return VN_BAD_STREAM_FILE;
    VorbisWorkspace workspace;
    if (!workspace.Initialize()) return VN_OUT_OF_MEMORY;
    const auto result = decoder->PrimeStream(ring, workspace, decodedFrames);
    if (result == StreamDecodeResult::Ready && decodedFrames) return VN_OK;
    return result == StreamDecodeResult::Dry && !ring.SourceEnded() ? VN_BACKPRESSURE : VN_BAD_STREAM_FILE;
}

MusicMediaReservation::MusicMediaReservation() noexcept = default;
MusicMediaReservation::~MusicMediaReservation() { Retire(); }

void MusicMediaReservation::Drop() noexcept {
    if (open_) open_->cancelled.store(true, std::memory_order_release);
    if (streams_ && token_.generation) (void)streams_->CancelReplacement(token_);
    token_ = {};
    open_.reset();
    lease_.reset();
    range_.reset();
    prefix_.reset();
    streams_ = nullptr;
}

void MusicMediaReservation::Cancel() noexcept {
    Drop();
    if (proof_.state != MusicMediaState::Taken && proof_.state != MusicMediaState::Empty) {
        proof_.state = MusicMediaState::Cancelled;
        proof_.result = VN_STALE_HANDLE;
    }
}

void MusicMediaReservation::Retire() noexcept {
    Drop();
    proof_ = {};
    request_ = {};
    facts_ = {};
}

bool MusicMediaReservation::MatchesRange(const std::shared_ptr<const PackMediaRange>& range) const noexcept {
    return range && range == range_ && lease_ && request_.sourceGeneration &&
        facts_.sourceGeneration == request_.sourceGeneration &&
        facts_.contentRevision == request_.contentRevision && lease_->contentRevision == facts_.contentRevision;
}

VnResult MusicMediaReservation::Prepare(StreamManager& streams, const MusicMediaRequest& request,
    const std::shared_ptr<const PackMediaRange>& range, MusicMediaProof& proof) noexcept {
    if (proof_.state != MusicMediaState::Empty) return VN_IN_USE;
    request_ = request;
    proof_ = Initial(request);
    // An external locator identifies a resource, not its opened metadata.
    // Poll checks the requested revision and generation against the actual
    // reader, including when the planner has already pinned its lease.
    const bool stale = range && (!range->external || range->contentRevision) &&
        range->contentRevision != request.contentRevision;
    if (!range || stale || request.firstFrame >= request.requiredThroughExclusive) {
        proof_.state = MusicMediaState::Fault;
        proof_.result = stale ? VN_PACK_STALE_REVISION : VN_INVALID_ARG;
        proof = proof_;
        return proof.result;
    }
    streams_ = &streams;
    range_ = range;
    proof_.state = MusicMediaState::Opening;
    return Poll(request.key, proof);
}

VnResult MusicMediaReservation::Poll(const MusicPlaybackKey& key, MusicMediaProof& proof) noexcept {
    return Poll(key, proof, request_.pendingSlotReservations);
}

VnResult MusicMediaReservation::Poll(const MusicPlaybackKey& key, MusicMediaProof& proof,
    std::uint32_t pendingSlots) noexcept {
    if (key != request_.key || proof_.state == MusicMediaState::Empty ||
        proof_.state == MusicMediaState::Cancelled || proof_.state == MusicMediaState::Taken)
        return VN_STALE_HANDLE;
    const auto finish = [&](MusicMediaState state, VnResult result) {
        proof_.state = state;
        proof_.result = result;
        proof = proof_;
        if (state == MusicMediaState::Fault) Drop();
        return result;
    };
    const auto fail = [&](VnResult result) { return finish(MusicMediaState::Fault, result); };
    if (proof_.state == MusicMediaState::Fault) {
        proof = proof_;
        return proof.result;
    }
    try {
        if (!lease_) {
            bool waiting = false;
            const auto result = streams_->ResolvePackSource(range_, &facts_, &lease_, &open_, &waiting);
            if (result == VN_BACKPRESSURE)
                return finish(waiting ? MusicMediaState::Opening : MusicMediaState::Capacity, result);
            if (result != VN_OK) return fail(result);
            if (!lease_) lease_ = range_;
            if (open_) open_->cancelled.store(true, std::memory_order_release);
            open_.reset();
            if (facts_.contentRevision != request_.contentRevision) return fail(VN_PACK_STALE_REVISION);
            if (!facts_.sourceGeneration || (request_.sourceGeneration &&
                request_.sourceGeneration != facts_.sourceGeneration)) return fail(VN_STALE_HANDLE);
            proof_.fileIndex = facts_.fileIndex;
            proof_.sourceGeneration = request_.sourceGeneration = facts_.sourceGeneration;
            if (!request_.loopEndFrame) request_.loopEndFrame = facts_.frameCount;
        }
        Window window{.r = request_};
        if (!window.Init(facts_.frameCount)) return fail(VN_INVALID_ARG);
        if (window.frames > streams_->RingFrames()) return fail(VN_NO_STREAM);
        if (!token_.generation) {
            request_.pendingSlotReservations = pendingSlots;
            const auto target = std::max(static_cast<std::uint32_t>(window.frames),
                                         request_.preferredPrebufferFrames);
            const StreamManager::ReplacementRequest start{
                facts_.fileIndex, facts_.sourceGeneration, facts_.contentRevision,
                request_.sourceStartFrame, request_.loopStartFrame, request_.loopEndFrame,
                request_.loopCount, target, request_.pendingSlotReservations};
            const auto result = streams_->BeginReplacement(start, &token_, prefix_.get());
            if (result == VN_OK) prefix_.reset();
            if (result == VN_BACKPRESSURE) return finish(MusicMediaState::Capacity, result);
            if (result != VN_OK) return fail(result);
        }
        auto* ring = streams_->RingOf(token_.slot);
        if (!ring) return fail(VN_STALE_HANDLE);
        const auto ringToken = StreamManager::RingToken(token_.slot, ring->generation.load());
        StreamManager::PlaybackObservation obs{};
        if (!streams_->CapturePlayback(ringToken, &obs) ||
            obs.preparationGeneration != token_.generation ||
            obs.contentRevision != request_.contentRevision ||
            obs.sourceGeneration != request_.sourceGeneration) return fail(VN_STALE_HANDLE);
        proof_.ringToken = ringToken;
        proof_.preparationGeneration = token_.generation;
        proof_.terminal = obs.terminal;
        if (obs.state == StreamManager::PreparationState::Failed) return fail(obs.result);
        if (obs.state != StreamManager::PreparationState::Ready &&
            obs.state != StreamManager::PreparationState::Preparing) return fail(VN_STALE_HANDLE);
        window.Update(obs.bufferedFrames, proof_);
        if (!ring->packetDecoder) proof_.decodedSourceFrames = obs.bufferedFrames;
        else if (obs.bufferedFrames && !proof_.decodedSourceFrames) {
            // Decode the actual first audible packet with the exact private
            // decoder that the render will inherit, preserving its PCM cursor.
            std::uint32_t prefix{};
            const auto result = PrimeMusicStreamPacket(*ring, prefix);
            if (result != VN_OK && result != VN_BACKPRESSURE) return fail(result);
            proof_.decodedSourceFrames = prefix;
        }
        proof_.decoded = proof_.decodedSourceFrames != 0;
        if (proof_.coveredThroughExclusive < request_.requiredThroughExclusive || !proof_.decoded) {
            if (obs.terminal == StreamTerminalReason::NaturalEnd) return fail(VN_BAD_STREAM_FILE);
            if (obs.prebufferTargetFrames < window.frames) return fail(VN_NO_STREAM);
            return finish(MusicMediaState::Buffering, VN_BACKPRESSURE);
        }
        // Keep filling the requested cushion until the producer reports a
        // real limit. It cannot excuse a short first block above.
        if (obs.state != StreamManager::PreparationState::Ready)
            return finish(MusicMediaState::Buffering, VN_BACKPRESSURE);
        return finish(MusicMediaState::Covered, VN_OK);
    } catch (const std::bad_alloc&) {
        detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::StreamStorage);
        return fail(VN_OUT_OF_MEMORY);
    }
}

VnResult MusicMediaReservation::Retarget(const MusicMediaRequest& next, MusicMediaProof& proof) noexcept {
    const auto& prior = request_;
    auto key = prior.key;
    key.sequence = next.key.sequence;
    key.attempt = next.key.attempt;
    // A new operation restarts at attempt one. With the same operation,
    // only a newly allocated leaf may supersede this proof.
    if (!prior.key.sequence || !next.key.attempt || next.key != key ||
        next.key.sequence < prior.key.sequence ||
        (next.key.sequence == prior.key.sequence &&
            (next.leaf <= prior.leaf || next.key.attempt < prior.key.attempt)) ||
        (prior.decodeEpoch == prior.key.attempt && next.decodeEpoch != next.key.attempt))
        return VN_STALE_HANDLE;
    return MoveCoverage(next, proof);
}

VnResult MusicMediaReservation::Rebase(const MusicMediaRequest& next, MusicMediaProof& proof) noexcept {
    const auto& prior = request_;
    auto key = prior.key;
    key.attempt = next.key.attempt;
    // Replanning a handoff can assign a fresh leaf ordinal. The stable sound,
    // stream generation and content closure must still identify the same input.
    if (next.key != key || next.key.attempt < prior.key.attempt ||
        (next.leaf != prior.leaf && next.key.attempt == prior.key.attempt)) return VN_STALE_HANDLE;
    return MoveCoverage(next, proof);
}

static bool SameCursor(const MusicMediaRequest& prior, const MusicMediaRequest& next, Frame frames) noexcept {
    return next.leaf && next.sound != VnObjectId{} && next.sound == prior.sound &&
        next.resourceClosureToken == prior.resourceClosureToken && next.contentRevision == prior.contentRevision &&
        (!next.sourceGeneration || next.sourceGeneration == prior.sourceGeneration) &&
        (next.decodeEpoch == prior.decodeEpoch ||
         (prior.decodeEpoch == prior.key.attempt && next.decodeEpoch == next.key.attempt)) &&
        next.sourceStartFrame == prior.sourceStartFrame && next.sourcePhase.low == prior.sourcePhase.low &&
        next.sourcePhase.high == prior.sourcePhase.high && next.loopStartFrame == prior.loopStartFrame &&
        next.loopCount == prior.loopCount && (next.loopEndFrame ? next.loopEndFrame : frames) == prior.loopEndFrame &&
        next.lookaheadFrames == prior.lookaheadFrames;
}

std::unique_ptr<MusicMediaReservation> MusicMediaReservation::SaveUnheard(
    const MusicMediaRequest& next, MusicMediaProof& proof) const {
    if (!streams_ || !proof_.ringToken || prefix_ ||
        (proof_.state != MusicMediaState::Taken && proof_.state != MusicMediaState::Covered &&
         proof_.state != MusicMediaState::Buffering)) return {};
    const StreamManager::ReplacementRequest source{
        facts_.fileIndex, facts_.sourceGeneration, facts_.contentRevision, request_.sourceStartFrame,
        request_.loopStartFrame, request_.loopEndFrame, request_.loopCount};
    // The producer may have finished since the last Poll. Sample before
    // copying so this is a lower bound on the saved, unread frame count.
    auto contiguous = proof_.contiguousSourceFrames;
    StreamManager::PlaybackObservation observed{};
    if (proof_.state == MusicMediaState::Buffering &&
        streams_->CapturePlayback(proof_.ringToken, &observed) &&
        observed.preparationGeneration == proof_.preparationGeneration &&
        observed.sourceGeneration == facts_.sourceGeneration && observed.contentRevision == facts_.contentRevision)
        contiguous = observed.bufferedFrames;
    auto prefix = streams_->SaveUnheardPrefix(proof_.ringToken, source);
    if (!prefix) return {};
    auto saved = std::make_unique<MusicMediaReservation>();
    saved->streams_ = streams_;
    saved->range_ = range_;
    saved->lease_ = lease_;
    saved->facts_ = facts_;
    saved->request_ = request_;
    saved->prefix_ = std::move(prefix);
    saved->proof_ = Initial(request_);
    saved->proof_.fileIndex = facts_.fileIndex;
    // A completed read needs no second prefetch interval. Coverage and
    // decoder readiness still have to be proved again on the new ring.
    saved->proof_.contiguousSourceFrames = contiguous;
    saved->proof_.state = MusicMediaState::Buffering;
    if (!saved->Retime(next, proof)) return {};
    return saved;
}

bool MusicMediaReservation::Retime(const MusicMediaRequest& next, MusicMediaProof& proof) noexcept {
    auto key = request_.key;
    key.attempt = next.key.attempt;
    if ((!prefix_ && (!token_.generation || (proof_.state != MusicMediaState::Buffering &&
        proof_.state != MusicMediaState::Covered))) ||
        next.key != key || next.key.attempt < request_.key.attempt ||
        !SameCursor(request_, next, facts_.frameCount)) return false;
    Window window{.r = next};
    if (!window.Init(facts_.frameCount)) return false;
    StreamManager::PlaybackObservation current{};
    if (!prefix_ && (!streams_->CapturePlayback(proof_.ringToken, &current) ||
        current.preparationGeneration != token_.generation || current.sourceGeneration != request_.sourceGeneration ||
        current.contentRevision != request_.contentRevision ||
        (current.state != StreamManager::PreparationState::Preparing &&
         current.state != StreamManager::PreparationState::Ready) ||
        std::max(window.frames, Frame{next.preferredPrebufferFrames}) >
            std::max(current.bufferedFrames, current.prebufferTargetFrames))) return false;

    request_ = next;
    request_.sourceGeneration = facts_.sourceGeneration;
    request_.loopEndFrame = window.loopEnd;
    proof_.key = next.key;
    proof_.leaf = next.leaf;
    proof_.decodeEpoch = next.decodeEpoch;
    proof_.firstFrame = proof_.coveredThroughExclusive = next.firstFrame;
    proof_.state = MusicMediaState::Buffering;
    proof_.result = VN_BACKPRESSURE;
    proof = proof_;
    return true;
}

VnResult MusicMediaReservation::MoveCoverage(const MusicMediaRequest& next, MusicMediaProof& proof) noexcept {
    const auto& prior = request_;
    if (proof_.state != MusicMediaState::Covered || !streams_ || !proof_.decoded ||
        !proof_.decodedSourceFrames || !SameCursor(prior, next, facts_.frameCount) ||
        next.sourcePerOutput != prior.sourcePerOutput ||
        (next.preferredPrebufferFrames > prior.preferredPrebufferFrames &&
            next.preferredPrebufferFrames > proof_.contiguousSourceFrames) ||
        next.firstFrame < prior.firstFrame || next.requiredThroughExclusive <= next.firstFrame ||
        next.requiredThroughExclusive - next.firstFrame > proof_.coveredThroughExclusive - proof_.firstFrame)
        return VN_STALE_HANDLE;

    Window window{.r = next};
    StreamManager::PlaybackObservation observed{};
    if (!window.Init(facts_.frameCount) || window.frames > proof_.contiguousSourceFrames ||
        streams_->QueryReplacement(token_) != StreamManager::PreparationState::Ready ||
        !streams_->CapturePlayback(proof_.ringToken, &observed) ||
        observed.state != StreamManager::PreparationState::Ready ||
        observed.preparationGeneration != proof_.preparationGeneration ||
        observed.sourceGeneration != proof_.sourceGeneration || observed.contentRevision != proof_.contentRevision ||
        observed.bufferedFrames < window.frames) return VN_STALE_HANDLE;

    request_ = next;
    request_.sourceGeneration = proof_.sourceGeneration;
    request_.loopEndFrame = window.loopEnd;
    proof_.key = next.key;
    proof_.leaf = next.leaf;
    proof_.decodeEpoch = next.decodeEpoch;
    proof_.firstFrame = next.firstFrame;
    window.Update(proof_.contiguousSourceFrames, proof_);
    proof = proof_;
    return VN_OK;
}

VnResult MusicMediaReservation::Take(const MusicMediaProof& proof,
                                     StreamManager::PreparedStream& out) noexcept {
    out = {};
    if (proof_.state != MusicMediaState::Covered || !Same(proof_, proof) || !streams_)
        return VN_STALE_HANDLE;
    const auto status = streams_->TakeReplacement(token_, &out);
    if (status == VN_OK) {
        token_ = {};
        proof_.state = MusicMediaState::Taken;
    }
    return status;
}

MusicInstallScope::MusicInstallScope(MusicMediaReservation* reservation, const MusicMediaProof* proof,
                                     MusicAudioBinding* binding, double sourcePerOutput, Frame mixEnd) noexcept
    : previous_(currentScope), reservation_(reservation), proof_(proof), binding_(binding),
      sourcePerOutput_(reservation ? reservation->Request().sourcePerOutput : sourcePerOutput),
      mixEnd_(mixEnd) {
    currentScope = this;
}
MusicInstallScope::~MusicInstallScope() { currentScope = previous_; }
MusicInstallScope* MusicInstallScope::Current() noexcept { return currentScope; }

VnResult MusicInstallScope::InitialBuffer(StreamManager::ReplacementRequest& request, ExactSourcePhase phase,
                                         Frame sourceFrames, const EngineConfig& config,
                                         const StreamManager& streams, std::uint32_t& firstBlockFrames) const noexcept {
    if (reservation_ || !binding_ || binding_->endFrame <= binding_->beginFrame) return VN_INVALID_ARG;
    // The startup loan comes from the Action batch. Give it the same exact
    // output coverage as a later handoff, before any voice can be promoted.
    MusicMediaRequest initial{};
    initial.sourceStartFrame = request.targetFrame;
    initial.loopStartFrame = request.loopStartFrame;
    initial.loopEndFrame = request.loopEndFrame;
    initial.loopCount = request.loopCount;
    initial.sourcePhase = phase;
    initial.sourcePerOutput = sourcePerOutput_;
    const Frame configured = (static_cast<Frame>(config.prebufferMs) * config.mixRate.SampleRate() + 999) / 1000;
    initial.requiredThroughExclusive = std::min(binding_->endFrame - binding_->beginFrame,
                                              std::max<Frame>(config.blockFrames, configured));
    const auto status = BoundMusicMediaWindow(initial, sourceFrames, streams.RingFrames(), config.blockFrames);
    if (status != VN_OK) return status;
    Window window{.r = initial};
    if (!window.Init(sourceFrames)) return VN_INVALID_ARG;
    firstBlockFrames = static_cast<std::uint32_t>(window.frames);
    request.prebufferTargetFrames = initial.preferredPrebufferFrames;
    return VN_OK;
}

VnResult MusicInstallScope::Borrow(StreamManager& streams, const StreamManager::ReplacementRequest& request,
                                    ExactSourcePhase phase, StreamManager::PreparedStream& out) noexcept {
    out = {};
    if (currentScope != this || !reservation_ || !proof_ || borrowed_.ring || bound_ ||
        reservation_->streams_ != &streams || reservation_->proof_.state != MusicMediaState::Covered ||
        !Same(reservation_->proof_, *proof_)) return VN_STALE_HANDLE;
    const auto& r = reservation_->Request();
    if (request.fileIndex != reservation_->Facts().fileIndex || request.sourceGeneration != r.sourceGeneration ||
        request.contentRevision != r.contentRevision || request.targetFrame != r.sourceStartFrame ||
        request.loopCount != r.loopCount || request.loopStartFrame != r.loopStartFrame ||
        request.loopEndFrame != r.loopEndFrame ||
        phase.low != r.sourcePhase.low || phase.high != r.sourcePhase.high) return VN_STALE_HANDLE;
    const auto status = streams.BorrowReadyReplacement(reservation_->token_, &borrowed_);
    if (status == VN_OK) out = borrowed_;
    return status;
}

bool MusicInstallScope::Borrowed(const StreamRing* ring) noexcept {
    return currentScope && ring && currentScope->borrowed_.ring == ring &&
        ring->generation.load(std::memory_order_acquire) == (currentScope->borrowed_.ringToken >> 32);
}

VnResult MusicInstallScope::Commit(VnVoiceHandle render) noexcept {
    if (currentScope != this || !render || bound_) return VN_STALE_HANDLE;
    if (reservation_) {
        if (!borrowed_.ring || borrowed_.ringToken != proof_->ringToken ||
            reservation_->token_.generation != proof_->preparationGeneration) return VN_STALE_HANDLE;
        StreamManager::PreparedStream owned;
        const auto status = reservation_->Take(*proof_, owned);
        if (status != VN_OK) return status;
        borrowed_ = {};
    }
    if (binding_) binding_->render = render;
    bound_ = true;
    return VN_OK;
}

} // namespace harken::music
