#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../playback/VoiceInstallPlan.h"

namespace harken_api {

// --- bus audibility (mute/solo) ---
//
// Mute and solo are logic-side audibility state composed at the bus-volume
// publish point: every published bus gain funnels through WireBusVolumeDb,
// which substitutes a silence floor while the bus is effectively inaudible.
// The BusTargetStore combine slots are never touched, so the authored volume
// base and Variable contributions survive a mute/solo round trip untouched
// and the changed-only reference keeps tracking the composed value.

// Finite for the dB->linear conversion, but far below the float denormal
// range, so the applied gain converts to exact linear zero.
inline constexpr float kBusMuteFloorDb = -960.0f;

// Admission bounds the scratch; Prepare reserves and freezes the actual run
// before any irreversible Voice commit. Publish consumes that exact proof.
// Helper-emitted records share this writer and never expose a partial prefix.
class AdmittedCommandWriter {
public:
    AdmittedCommandWriter(harken::Engine& engine, std::uint32_t limit,
                          harken::PlayLedBatchKind batchKind,
                          std::uint64_t armToken = 0)
        : engine_(engine), limit_(limit), batchKind_(batchKind),
          armToken_(armToken) {
        assert(limit_ > 0);
        assert(limit_ <= engine_.playLedBatchScratch.size());
        assert(batchKind_ != harken::PlayLedBatchKind::None);
    }

    ~AdmittedCommandWriter() {
        proof_.Release();
        engine_.commands.CancelReservedBatch(&reservation_);
    }

    bool Push(harken::CommandRecord command) {
        if (proof_.Valid() || count_ >= limit_) {
            overflowed_ = true;
            return false;
        }
        if (count_ == 0) {
            assert(command.opcode == harken::kOpcodePlay);
            command.payload.play.batch = {};
            command.payload.play.batch.batchVersion =
                harken::kPlayLedBatchVersion;
            command.payload.play.batch.batchKind = batchKind_;
            command.payload.play.batch.armToken = armToken_;
        }
        engine_.playLedBatchScratch[count_++] = command;
        return true;
    }

    std::uint32_t Count() const noexcept { return count_; }
    bool Overflowed() const noexcept { return overflowed_; }

    VnResult Prepare() noexcept {
        if (count_ == 0 || count_ > limit_ || overflowed_ || proof_.Valid())
            return VN_INVALID_CONFIG;
        engine_.playLedBatchScratch[0].payload.play.batch.batchCommandCount = count_;
        if (!engine_.commands.ReserveBatch(count_, &reservation_)) return VN_BACKPRESSURE;
        if (!engine_.commands.ProvePreparedBatch(&reservation_,
                engine_.playLedBatchScratch.data(), count_, &proof_)) {
            engine_.commands.CancelReservedBatch(&reservation_);
            return VN_DEVICE_ERROR;
        }
        if (!harken::PrepareBusActivityWake(engine_, reservation_,
                {engine_.playLedBatchScratch.data(), count_}, proof_)) {
            proof_.Release();
            return VN_DEVICE_ERROR;
        }
        return VN_OK;
    }

    void Publish() noexcept {
        assert(proof_.Valid());
        const auto published = engine_.commands.ConsumePreparedBatch(std::move(proof_));
        assert(published.Count() == count_);
        (void)published;
        count_ = 0;
    }

private:
    harken::Engine& engine_;
    harken::CommandQueue::BatchReservation reservation_{};
    harken::CommandQueue::PreparedBatchProof proof_;
    std::uint32_t limit_ = 0;
    std::uint32_t count_ = 0;
    bool overflowed_ = false;
    harken::PlayLedBatchKind batchKind_ = harken::PlayLedBatchKind::None;
    std::uint64_t armToken_ = 0;
};

// Commits a VoiceManager DirectVirtual decision for a deferred PCM start
// instead of compiling a render Play. The caller owns all capacity and
// audibility selection.
// The render slot it would have taken stays free. The ledger entry
// transitions PendingStart -> Parked (public handle preserved), a ParkRecord is
// built from the staged values (so a later return reconstructs the voice at its
// virtual offset), and only VN_NOTIFY_VOICE_PARKED is emitted; the play was
// already counted as a start when the raw-Voice seam accepted it. The caller
// has already gated on a resident PCM source. Logic thread only.
enum class DirectParkPendingResult : std::uint8_t {
    Parked,
    Retry,
    CompletionGuarded,
};

// What one attempt at landing a pending start achieved. The deferred pass
// ignores it — every non-terminal outcome simply retries at the next update —
// while the staged-install commit reports it to a caller that cannot retry
// mid-install and must know whether the start is now owned by the engine.
enum class PendingStartOutcome : std::uint8_t {
    NotDue,       // the onset gate has not passed; nothing was attempted
    BankBlocked,  // a Variable bank cut still owns a required dependency
    Started,      // the admitted command run was emitted; the voice is live
    StealArmed,   // a victim's stop is armed; the start lands once it releases
    Parked,       // admitted as a virtual voice
    Ended,        // the record terminated itself; its handle is now stale
    NoRender,     // no Render slot could be admitted
    NoStream,     // no stream slot could be claimed
    QueueFull,    // the command queue could not currently take the whole batch
    BatchTooLarge,// the batch exceeds a fixed queue or per-quantum capacity
    Unavailable,  // a slot observed free was taken before the claim landed
    CompletionGuarded, // a pinned completion owner forbids this onset mutation
    DeviceError,  // a logic-side store refused the prepared state
    InvalidInput, // initial volume cannot convert; the start is refused
    UnknownProfile, // a captured attenuation identity no longer resolves
};

} // namespace harken_api
