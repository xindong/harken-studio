#include "harken/core/MusicAudio.h"
#include "harken/core/LogicAllocCheckpoint.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <new>
#include <vector>

namespace harken::music {
namespace {

using Frame = std::uint64_t;
constexpr Frame none = kNoMusicFrame;
constexpr Frame claimed = none - 1;
constexpr Frame blocked = none - 2;
constexpr Frame disarmed = none - 3;
constexpr Frame held = none - 4;

Frame Add(Frame value, Frame delta) noexcept {
    return value > none - delta ? none : value + delta;
}

Frame Subtract(Frame value, Frame delta) noexcept {
    return value < delta ? 0 : value - delta;
}

// Only the serial mixer writes a receipt. Do not expose partial worker
// results if a render batch is carried over to the next device callback.
void Stamp(std::atomic<Frame>& field, Frame value) noexcept {
    if (value != none && field.load(std::memory_order_relaxed) == none)
        field.store(value, std::memory_order_release);
}

bool Unit(double x) noexcept { return x >= 0.0 && x <= 1.0; }
bool ValidCurve(const MusicGainSegment& g) noexcept {
    if (g.beginFrame >= g.endFrame || !Unit(g.phaseBegin) || !Unit(g.phaseEnd) ||
        !std::isfinite(g.from) || !std::isfinite(g.to)) return false;
    if (g.points.empty()) return true;
    if (g.points.front().x != 0.0 || g.points.back().x != 1.0) return false;
    const MusicGainPoint* previous = nullptr;
    for (const auto& p : g.points) {
        if (!Unit(p.x) || !std::isfinite(p.gain) || !std::isfinite(p.inGain) ||
            !std::isfinite(p.outGain)) return false;
        if (previous && !(previous->x < p.x && previous->x <= previous->outX &&
                          previous->outX <= p.x && previous->x <= p.inX && p.inX <= p.x)) return false;
        previous = &p;
    }
    return true;
}

double Cubic(double a, double b, double c, double d, double t) noexcept {
    const double s = 1.0 - t;
    return s * s * (s * a + 3.0 * t * b) + t * t * (3.0 * s * c + t * d);
}

// One curve can span multiple elastic segments and an inherited prefix.
// Measure its reversible time once from the original logical origin.
Frame ReversibleElapsed(const MusicGainSegment& head, Frame end, Frame at) noexcept {
    return at < head.beginFrame ? 0 : Add(head.elapsedBefore, std::min(at, end) - head.beginFrame);
}

double Phase(const MusicGainSegment& g, Frame logical) noexcept {
    const auto duration = g.endFrame - g.beginFrame;
    const double progress = logical < g.beginFrame ? 0.0 :
        logical >= g.endFrame ? 1.0 :
        static_cast<double>(logical - g.beginFrame) / static_cast<double>(duration);
    return std::lerp(g.phaseBegin, g.phaseEnd, progress);
}

float LevelAtPhase(const MusicGainSegment& g, double phase) noexcept {
    if (g.points.empty()) return static_cast<float>(std::lerp(g.from, g.to, phase));
    const auto right = std::lower_bound(g.points.begin(), g.points.end(), phase,
        [](const MusicGainPoint& p, double x) { return p.x < x; });
    if (right == g.points.begin() || right->x == phase) return static_cast<float>(right->gain);
    const auto& b = *right;
    const auto& a = *(right - 1);
    double low = 0, high = 1;
    for (int i = 0; i != 24; ++i) {
        const double t = (low + high) * 0.5;
        if (Cubic(a.x, a.outX, b.inX, b.x, t) < phase) low = t;
        else high = t;
    }
    return static_cast<float>(Cubic(a.gain, a.outGain, b.inGain, b.gain, (low + high) * 0.5));
}

// Scratch for the one mixer owner. Storage is prepared on the control side.
struct Quantum {
    MusicAudioOperation* op{};
    Frame stopAt{none};
    Frame firstGainCut{none};
    Frame first{}, last{}, offset{};
    Frame end{none}, undo{none}, target{none}, source{none}, sync{none};
    Frame stopped{none}, cancelled{none}, fault{none};
    Frame replaceAt{none};
    bool halted{}, recovered{}, retiringTarget{}, holdingTarget{};
    MusicAudioFault faultType{};
};

} // namespace

VnResult MusicTransport::FreezeAt(Frame frame) noexcept {
    if (frame == none) return VN_INVALID_ARG;
    if (request_.load() != none || queuedAt_.load() != none) return VN_IN_USE;
    Frame expected = none;
    return !Frozen() && request_.compare_exchange_strong(expected, frame)
        ? VN_OK : VN_IN_USE;
}

VnResult MusicTransport::ResumeAt(Frame frame) noexcept {
    if (frame == none) return VN_INVALID_ARG;
    if (request_.load() != none || queuedAt_.load() != none) return VN_IN_USE;
    Frame expected = none;
    return Frozen() && request_.compare_exchange_strong(expected, frame)
        ? VN_OK : VN_IN_USE;
}

MusicTransport::Clock MusicTransport::ReadClock() const noexcept {
    // The control reader can retry. The serial mixer never waits for a reader.
    for (;;) {
        const auto before = clockVersion_.load();
        if (before & 1) continue;
        const auto frozen = frozenAt_.load();
        const Clock clock{frozen, offset_.load(), changed_.load(), frozen == none ? none : queuedAt_.load()};
        if (clockVersion_.load() == before) return clock;
    }
}

bool MusicTransport::Frozen() const noexcept { return ReadClock().frozenAt != none; }
Frame MusicTransport::LastChangeFrame() const noexcept { return ReadClock().changed; }

Frame MusicTransport::ToMixFrame(Frame logical) const noexcept {
    const auto clock = ReadClock();
    const auto mix = Add(logical, clock.offset);
    if (mix < clock.frozenAt) return mix;
    // The control thread must arm a near successor before the mixer
    // reaches a committed resume. The render clock itself stays frozen.
    return Add(clock.resumeAt, mix - clock.frozenAt);
}

Frame MusicTransport::ToLogicalFrame(Frame mix) const noexcept {
    const auto clock = ReadClock();
    if (clock.resumeAt != none && mix >= clock.resumeAt)
        return Add(Subtract(clock.frozenAt, clock.offset), mix - clock.resumeAt);
    return Subtract(std::min(mix, clock.frozenAt), clock.offset);
}

void MusicTransport::Advance(Frame first, std::uint32_t frames, Frame batch) noexcept {
    if (block_ == first) return;
    block_ = first;
    blockOffset_ = offset_.load();
    const auto frozen = frozenAt_.load();
    activeEnd_ = Add(first, frames);
    activeBegin_ = frozen == none ? first : activeEnd_;
    const auto direct = request_.load();
    const bool queued = direct == none;
    const Frame at = std::max(queued ? queuedAt_.load() : direct, first);
    if (at >= activeEnd_ || (queued && queuedBatch_.load() > batch)) return;
    // Publish a new mapping only on a transport edge. An odd version covers
    // the interval where the resumed offset and the old freeze point coexist.
    const auto version = clockVersion_.load(std::memory_order_relaxed);
    clockVersion_.store(version + 1);
    if (frozen == none) {
        activeEnd_ = at;
        frozenAt_.store(at);
    } else {
        activeBegin_ = at;
        blockOffset_ += at - frozen;
        offset_.store(blockOffset_);
        frozenAt_.store(none);
    }
    changed_.store(at);
    (queued ? queuedAt_ : request_).store(none);
    clockVersion_.store(version + 2);
}

VnResult MusicAudioOperation::Prepare(const MusicAudioDesc& desc) noexcept {
    if (!Reusable()) return VN_IN_USE;
    for (const auto& b : desc.bindings) {
        if (b.beginFrame > b.endFrame) return VN_INVALID_ARG;
        const MusicGainSegment* prev = nullptr;
        for (const auto& g : b.gains) {
            if (!ValidCurve(g)) return VN_INVALID_ARG;
            if (prev && (prev->curveId > g.curveId ||
                (prev->curveId == g.curveId && (prev->endFrame > g.beginFrame ||
                 prev->reversible != g.reversible)))) return VN_INVALID_ARG;
            prev = &g;
        }
    }
    desc_ = desc;
    gate_.store(none);
    stop_.store(none);
    source_.store(none);
    target_.store(none);
    sync_.store(none);
    stopped_.store(none);
    cancelled_.store(none);
    fault_.store(none);
    cancelledLogical_ = none;
    replaceAt_.store(none);
    recovered_.store(false);
    prepared_ = true;
    return VN_OK;
}

bool MusicAudioOperation::Reusable() const noexcept { return !published_ && pins_ == 0; }

VnResult MusicAudioOperation::DisarmTarget(const MusicPlaybackKey& key) noexcept {
    if (!prepared_ || key != desc_.key) return VN_STALE_HANDLE;
    Frame expected = none;
    return gate_.compare_exchange_strong(expected, disarmed) || expected == disarmed ? VN_OK : VN_IN_USE;
}

VnResult MusicAudioOperation::HoldTarget(const MusicPlaybackKey& key) noexcept {
    if (!prepared_ || key != desc_.key) return VN_STALE_HANDLE;
    Frame expected = none;
    return gate_.compare_exchange_strong(expected, held) ? VN_OK : VN_IN_USE;
}

void MusicAudioOperation::ReleaseTargetHold() noexcept {
    Frame expected = held;
    gate_.compare_exchange_strong(expected, none);
}

bool MusicAudioOperation::TargetHeld() const noexcept { return gate_.load() == held; }

VnResult MusicAudioOperation::RequestCancel(const MusicPlaybackKey& key, Frame frame, bool replace) noexcept {
    if (!prepared_ || key != desc_.key) return VN_STALE_HANDLE;
    if (frame >= held) return VN_INVALID_ARG;
    Frame expected = gate_.load();
    // A second decision during a reversal can take over at a later
    // sample without changing the already published withdrawal frame.
    if (replace && expected < held && frame >= expected) {
        replaceAt_.store(std::min(frame, replaceAt_.load()));
        return VN_OK;
    }
    if (frame > desc_.targetFrame || (expected != none && expected != disarmed)) return VN_IN_USE;
    replaceAt_.store(replace ? frame : none);
    return gate_.compare_exchange_strong(expected, frame) ? VN_OK : VN_IN_USE;
}

VnResult MusicAudioOperation::Cancel(const MusicPlaybackKey& key, Frame frame) noexcept {
    return RequestCancel(key, frame, false);
}

VnResult MusicAudioOperation::CancelAndReplace(const MusicPlaybackKey& key, Frame frame) noexcept {
    return RequestCancel(key, frame, true);
}

VnResult MusicAudioOperation::Stop(const MusicPlaybackKey& key, Frame frame) noexcept {
    if (!prepared_ || key != desc_.key) return VN_STALE_HANDLE;
    if (frame == none) return VN_INVALID_ARG;
    stop_.store(std::min(frame, stop_.load()));
    return VN_OK;
}

MusicAudioReceipt MusicAudioOperation::Receipt() const noexcept {
    // EndQuantum publishes a failed start before its invalidation.
    MusicAudioReceipt receipt{desc_.key, source_.load(), target_.load(), sync_.load(), stopped_.load(),
                              cancelled_.load(), fault_.load(std::memory_order_acquire), gate_.load() == claimed};
    if (receipt.faultFrame != none) receipt.fault = faultType_;
    return receipt;
}

// Snapshot copies share only the incoming voice's one-time timing
// decision. The audio thread is the sole reader and writer of the result.
struct SourceHandoff {
    Frame requested{}, first{none};
    MusicGainSegment ramp{};
    Frame prefix{};
    float level{}, from{}, to{}, initial{};

    void Begin(const MusicAudioBinding& binding, Frame writable, float restored) noexcept {
        first = writable;
        if (binding.gains.empty() || first <= binding.gains.front().beginFrame) return;
        // Elastic fades can have a second segment after Sync. Keep the
        // next authored endpoint and all later segments in place.
        for (const auto& gain : binding.gains) {
            if (gain.curveId != binding.gains.front().curveId) break;
            if (gain.endFrame <= first) continue;
            ramp = gain;
            ramp.beginFrame = first;
            prefix = ReversibleElapsed(binding.gains.front(), gain.endFrame, first);
            initial = LevelAtPhase(binding.gains.front(), 0);
            level = restored;
            from = LevelAtPhase(ramp, ramp.phaseBegin);
            to = LevelAtPhase(ramp, ramp.phaseEnd);
            break;
        }
    }

    // After retracing the audible ramp, rewind the prefix from the level
    // actually restored by the previous snapshot. Keep virtual time unsigned
    // even when the inherited part would begin before logical frame zero.
    float PrefixGain(Frame elapsed) const noexcept {
        if (!elapsed) return initial;
        const double left = static_cast<double>(elapsed) / prefix;
        const double progress = from != initial
            ? (LevelAtPhase(ramp, ramp.phaseBegin * left) - initial) / (from - initial)
            : left;
        return static_cast<float>(std::lerp(initial, level, progress));
    }

    float Gain(Frame when) const noexcept {
        const auto phase = Phase(ramp, when);
        const auto progress = from != to ? (LevelAtPhase(ramp, phase) - from) / (to - from)
            : static_cast<double>(Subtract(when, first)) / (ramp.endFrame - first);
        return static_cast<float>(std::lerp(level, to, progress));
    }
};

struct MusicVoicePart {
    const MusicAudioBinding* binding{};
    Quantum* q{};
    mutable Frame rendered{none}, nonzero{none}, fault{none};
    mutable MusicPitchCursor pitch{};
    std::shared_ptr<SourceHandoff> handoff;
    const MusicVoicePart* recovery{};
    Frame takeover{none};
    float CurveGain(Frame logical, Frame replaceAt, float result = 1.f) const noexcept;
};

struct MusicAudioQueue::Snapshot {
    std::atomic<bool> inUse{false};
    std::atomic<Frame> transportBatch{0};
    std::vector<Quantum> quanta;
    std::vector<MusicVoicePart> parts;
    std::vector<MusicAudioOperation*> removed;
    std::unique_ptr<Snapshot> retired;

    std::span<MusicVoicePart> PartsFor(VnVoiceHandle render) noexcept;
    MusicVoiceView View(VnVoiceHandle render) noexcept {
        const auto range = PartsFor(render);
        return {range.data(), static_cast<std::uint32_t>(range.size())};
    }
};

MusicAudioQueue::MusicAudioQueue() noexcept = default;

MusicAudioQueue::~MusicAudioQueue() {
    assert(claimedThrough_.load() != none && !current_);
    if (ticket_) Cancel(*ticket_);
    Collect();
}

void MusicAudioQueue::Collect() noexcept {
    // Only pointer acquisition needs the global guard. A slow batch pins
    // its one snapshot; later unpublished-to-audio pages retire immediately.
    if (claimedThrough_.load() == none) return;
    auto* link = &retired_;
    while (*link) {
        if ((*link)->inUse.load()) {
            link = &(*link)->retired;
            continue;
        }
        auto old = std::move(*link);
        *link = std::move(old->retired);
        for (const auto& q : old->quanta) --q.op->pins_;
    }
}

VnResult MusicAudioQueue::Publish(MusicAudioOperation& op) noexcept {
    MusicAudioOperation* operations[] = {&op};
    return Publish(operations);
}

VnResult MusicAudioQueue::Publish(std::span<MusicAudioOperation* const> operations) noexcept {
    MusicAudioPublication ticket;
    const auto result = PreparePublish(operations, ticket);
    if (result == VN_OK) Commit(std::move(ticket));
    return result;
}

VnResult MusicAudioQueue::Retire(MusicAudioOperation& op) noexcept {
    MusicAudioOperation* remove[]{ &op };
    MusicAudioPublication ticket;
    const auto result = PreparePublish({}, ticket, {}, remove);
    if (result == VN_OK) Commit(std::move(ticket));
    return result;
}

MusicAudioPublication::~MusicAudioPublication() {
    if (owner_) owner_->Cancel(*this);
}

bool MusicAudioQueue::IsCurrent(const MusicAudioPublication& ticket) const noexcept {
    return ticket_ == &ticket && ticket.owner_ == this;
}

void MusicAudioQueue::Cancel(MusicAudioPublication& ticket) noexcept {
    if (!IsCurrent(ticket)) return;
    for (const auto& q : pending_->quanta) --q.op->pins_;
    pending_.reset();
    ticket.owner_ = nullptr;
    ticket_ = nullptr;
}

void MusicAudioQueue::Commit(MusicAudioPublication&& ticket) noexcept {
    assert(IsCurrent(ticket));
    if (!IsCurrent(ticket)) return;
    for (auto* op : pending_->removed) op->published_ = op->prepared_ = false;
    pending_->removed.clear();
    for (const auto& q : pending_->quanta) q.op->published_ = true;
    published_.store(pending_.get());
    if (owned_) {
        owned_->retired = std::move(retired_);
        retired_ = std::move(owned_);
    }
    owned_ = std::move(pending_);
    ticket.owner_ = nullptr;
    ticket_ = nullptr;
    Collect();
}

VnResult MusicAudioQueue::PreparePublish(std::span<MusicAudioOperation* const> add,
    MusicAudioPublication& ticket, std::span<const MusicAudioStop> stops,
    std::span<MusicAudioOperation* const> remove,
    std::span<const MusicAudioTakeover> takeovers) noexcept {
    if (ticket_ || ticket.owner_) return VN_IN_USE;
    if (add.empty() && stops.empty() && remove.empty()) return VN_INVALID_ARG;
    Collect();
    try {
        detail::LogicAllocCheckpoint(detail::LogicAllocSite::EngineStorage);
        auto next = std::make_unique<Snapshot>();
        next->quanta.reserve((owned_ ? owned_->quanta.size() : 0) + add.size());
        if (owned_) {
            next->transportBatch.store(owned_->transportBatch.load());
            for (const auto& q : owned_->quanta) {
                if (std::find(remove.begin(), remove.end(), q.op) != remove.end())
                    next->removed.push_back(q.op);
                else next->quanta.push_back({q.op, q.stopAt, q.firstGainCut});
            }
        }
        if (next->removed.size() != remove.size()) return VN_STALE_HANDLE;
        for (const auto& stop : stops) {
            if (!stop.op || stop.mixFrame == none) return VN_INVALID_ARG;
            const auto hit = std::find_if(next->quanta.begin(), next->quanta.end(),
                [&](const auto& q) { return q.op == stop.op; });
            if (hit == next->quanta.end() || hit->op->desc_.key != stop.key) return VN_STALE_HANDLE;
            hit->stopAt = std::min(hit->stopAt, stop.mixFrame);
        }
        for (auto* op : add) {
            if (!op || !op->prepared_ || op->published_) return VN_INVALID_ARG;
            for (const auto& q : next->quanta)
                if (q.op == op || q.op->desc_.key == op->desc_.key) return VN_IN_USE;
            next->quanta.push_back({op});
        }
        for (auto& q : next->quanta) {
            for (const auto& b : q.op->desc_.bindings) {
                if (!b.render || next->parts.size() == UINT32_MAX) return VN_INVALID_ARG;
                next->parts.push_back({&b, &q});
            }
        }
        std::stable_sort(next->parts.begin(), next->parts.end(), [](const auto& a, const auto& b) {
            return a.binding->render < b.binding->render;
        });
        for (std::size_t i = 1; i < next->parts.size(); ++i) {
            const auto& previous = next->parts[i - 1];
            const auto& current = next->parts[i];
            if (previous.binding->render == current.binding->render &&
                previous.q->op->desc_.transport != current.q->op->desc_.transport)
                return VN_INVALID_ARG;
        }
        for (const auto& cut : takeovers) {
            const auto old = std::find_if(next->quanta.begin(), next->quanta.end(),
                [&](const auto& q) { return q.op == cut.previous; });
            if (old == next->quanta.end() || !cut.incoming || !old->op->published_ ||
                std::find(add.begin(), add.end(), cut.incoming) == add.end() ||
                old->op->desc_.key != cut.previousKey || cut.incoming->desc_.key != cut.incomingKey)
                return VN_STALE_HANDLE;
            const auto& from = old->op->desc_;
            const auto& to = cut.incoming->desc_;
            if (from.transport != to.transport || cut.frame == none ||
                from.key.session != to.key.session || from.key.world != to.key.world ||
                from.key.firing != to.key.firing || from.key.ownerSlot != to.key.ownerSlot ||
                from.key.treeGeneration != to.key.treeGeneration ||
                from.key.cancellationEpoch != to.key.cancellationEpoch ||
                from.key.transportEpoch != to.key.transportEpoch ||
                from.key.ownerGeneration != to.key.ownerGeneration ||
                to.sourceFrame > cut.frame || to.hardEndFrame <= cut.frame) return VN_INVALID_ARG;
            const bool separate = from.targetFrame == none && from.sourceFrame == none;
            const auto role = separate ? MusicVoiceRole::Gain : MusicVoiceRole::Source;
            bool matched = false;
            for (const auto& b : to.bindings) {
                if (b.role != MusicVoiceRole::Source || b.beginFrame > cut.frame || b.endFrame < cut.frame) continue;
                for (auto& part : next->PartsFor(b.render)) {
                    if (part.q->op != cut.previous || part.binding->role != role) continue;
                    part.takeover = std::min(part.takeover, cut.frame);
                    matched = true;
                }
            }
            if (!matched) return VN_INVALID_ARG;
            if (separate) old->firstGainCut = std::min(old->firstGainCut, cut.frame);
        }
        // A sibling publication can precede the first render. Carry the
        // timing record forward, but resolve every pointer in the new view.
        for (auto& part : next->parts) {
            if (part.binding->role == MusicVoiceRole::Target) continue;
            const auto render = part.binding->render;
            const auto siblings = next->View(render);
            const auto recovery = [&](const MusicAudioOperation* previous) -> const MusicVoicePart* {
                for (std::uint32_t i = 0; i < siblings.count; ++i) {
                    const auto& other = siblings.parts[i];
                    const auto role = other.q->firstGainCut != none ? MusicVoiceRole::Gain : MusicVoiceRole::Source;
                    if (other.q->op == previous && other.binding->role == role) return &other;
                }
                return nullptr;
            };
            if (part.q->op->published_) {
                const auto prior = owned_->View(render);
                for (std::uint32_t i = 0; i < prior.count; ++i) {
                    const auto& original = prior.parts[i];
                    if (original.q->op != part.q->op || original.binding != part.binding) continue;
                    part.takeover = std::min(part.takeover, original.takeover);
                    part.handoff = original.handoff;
                    if (original.recovery) part.recovery = recovery(original.recovery->q->op);
                    break;
                }
                continue;
            }
            if (part.binding->role != MusicVoiceRole::Source) continue;
            for (const auto& cut : takeovers) {
                if (cut.incoming != part.q->op || part.binding->beginFrame > cut.frame ||
                    part.binding->endFrame < cut.frame) continue;
                const auto* previous = recovery(cut.previous);
                if (!previous) continue;
                part.handoff = std::make_shared<SourceHandoff>();
                part.handoff->requested = cut.frame;
                part.recovery = previous;
                break;
            }
        }
        for (const auto& q : next->quanta) ++q.op->pins_;
        pending_ = std::move(next);
        ticket.owner_ = this;
        ticket_ = &ticket;
        return VN_OK;
    } catch (const std::bad_alloc&) {
        detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::EngineStorage);
        return VN_OUT_OF_MEMORY;
    }
}

VnResult MusicAudioQueue::ScheduleTransport(std::span<MusicTransport* const> transports,
    bool pause, Frame mixFrame) noexcept {
    if (transports.empty() || mixFrame == none) return VN_INVALID_ARG;
    if (ticket_) return VN_IN_USE;
    if (!owned_) return VN_STALE_HANDLE;
    for (std::size_t i = 0; i < transports.size(); ++i) {
        auto* t = transports[i];
        if (!t) return VN_INVALID_ARG;
        for (std::size_t j = 0; j < i; ++j)
            if (transports[j] == t) return VN_INVALID_ARG;
        if (std::none_of(owned_->quanta.begin(), owned_->quanta.end(),
            [t](const auto& q) { return q.op->desc_.transport == t; })) return VN_STALE_HANDLE;
        if (t->request_.load() != none || t->queuedAt_.load() != none || t->Frozen() == pause)
            return VN_IN_USE;
    }

    // Keep staged commands invisible to every previously claimed quantum.
    // The mixer samples the published even number once, never per root.
    auto& batch = owned_->transportBatch;
    const auto before = batch.load();
    if (before > none - 2) return VN_BACKPRESSURE;
    for (auto* t : transports) {
        t->queuedBatch_.store(before + 2);
        t->queuedAt_.store(mixFrame);
    }
    // The odd number covers the gap between checking the last claimed
    // quantum and committing. A competing mixer can reject the whole batch
    // in one atomic operation and keep rendering the previous clocks.
    auto staging = before + 1;
    batch.store(staging);
    if (claimedThrough_.load() <= mixFrame &&
        batch.compare_exchange_strong(staging, before + 2)) return VN_OK;
    batch.store(before);
    for (auto* t : transports) t->queuedAt_.store(none);
    return VN_BACKPRESSURE;
}

void MusicAudioQueue::BeginQuantum(Frame first, std::uint32_t frames, CheckStart check, void* context) noexcept {
    assert(claimedThrough_.load() != none && !current_);
    const Frame last = Add(first, frames);
    claimedThrough_.store(none);
    current_ = published_.load();
    Frame batch = 0;
    if (current_) {
        current_->inUse.store(true);
        auto& transportBatch = current_->transportBatch;
        batch = transportBatch.load();
        if (batch & 1) batch = transportBatch.fetch_and(~Frame{1}) & ~Frame{1};
    }
    claimedThrough_.store(std::min(last, none - 1));
    if (!current_) return;
    for (auto& q : current_->quanta) {
        auto& op = *q.op;
        const auto& d = op.desc_;
        q.offset = 0;
        q.first = first;
        q.last = last;
        if (auto* t = d.transport) {
            t->Advance(first, frames, batch);
            q.offset = t->blockOffset_;
            q.first = t->activeBegin_;
            q.last = t->activeEnd_;
        }
        const auto hard = Add(d.hardEndFrame, q.offset);
        q.end = std::min({op.stopped_.load(), op.stop_.load(), q.stopAt});
        if (q.first < q.last && hard < q.last) q.end = std::min(q.end, hard);
        q.stopped = q.end < last ? std::max(q.end, first) : none;
        q.target = Add(d.targetFrame, q.offset);
        q.source = q.sync = q.cancelled = q.fault = none;
        q.replaceAt = none;
        q.halted = q.recovered = false;
        q.faultType = MusicAudioFault::None;
        q.undo = op.cancelledLogical_;
    }

    // Resolve ancestor cuts for every render before claiming any operation.
    // All simultaneous target members must still name live, prepared voices.
    auto& parts = current_->parts;
    for (std::size_t i = 0; i < parts.size();) {
        auto j = i;
        Frame cut = none;
        const auto render = parts[i].binding->render;
        for (; j < parts.size() && parts[j].binding->render == render; ++j) {
            auto& p = parts[j];
            p.rendered = p.nonzero = p.fault = none;
            p.pitch.after = 0;
            cut = std::min(cut, p.q->end);
            if (p.binding->role == MusicVoiceRole::Target)
                cut = std::min(cut, Add(p.binding->endFrame, p.q->offset));
        }
        for (; i < j; ++i) {
            const auto& p = parts[i];
            auto& q = *p.q;
            if (p.binding->role != MusicVoiceRole::Target || q.target >= q.last ||
                q.first == q.last || q.op->gate_.load() == claimed) continue;
            const auto start = std::max(q.target, Add(p.binding->beginFrame, q.offset));
            if (start >= q.last) continue;
            if (cut <= start) q.halted = true;
            else if (check) q.faultType = std::max(q.faultType, check(context, render, start));
        }
    }
    // A control stop can arrive while a live target's readiness is being
    // sampled. Re-read the physical cut before any group is claimed.
    bool changed = false;
    for (auto& q : current_->quanta) {
        const auto stop = q.op->stop_.load();
        if (stop >= q.end) continue;
        q.end = stop;
        q.stopped = q.end < last ? std::max(q.end, first) : none;
        changed = true;
    }
    if (changed) for (std::size_t i = 0; i < parts.size();) {
        auto j = i;
        Frame cut = none;
        const auto render = parts[i].binding->render;
        for (; j < parts.size() && parts[j].binding->render == render; ++j)
            cut = std::min(cut, parts[j].q->end);
        for (; i < j; ++i) {
            const auto& p = parts[i];
            if (p.binding->role != MusicVoiceRole::Target) continue;
            const auto start = std::max(p.q->target, Add(p.binding->beginFrame, p.q->offset));
            if (start < p.q->last && cut <= start) p.q->halted = true;
        }
    }
    for (auto& q : current_->quanta) {
        auto& op = *q.op;
        const auto& d = op.desc_;
        const auto due = q.target;
        q.target = none;
        auto gate = op.gate_.load();
        if (q.first < q.last && due < q.last) {
            // The only intermediate state on the way to a terminal gate
            // is DisarmTarget winning between the load and the first CAS.
            for (unsigned turn = 0; turn < 2 && (gate == none || gate == disarmed); ++turn) {
                const bool cut = gate == disarmed || q.halted || due >= q.end;
                if (due < q.first) q.faultType = MusicAudioFault::Deadline;
                const bool fail = !cut && q.faultType != MusicAudioFault::None;
                const auto next = cut || fail ? blocked : claimed;
                if (!op.gate_.compare_exchange_strong(gate, next)) continue;
                gate = next;
                if (next == claimed) q.target = due;
                else {
                    op.cancelledLogical_ = Subtract(std::max(due, q.first), q.offset);
                    q.cancelled = std::max(due, q.first);
                    if (fail) q.fault = q.cancelled;
                }
                break;
            }
        }
        q.retiringTarget = gate == disarmed;
        // A replacement may already be published while this quantum
        // still owns the previous descriptor. Neither gate may fire here.
        q.holdingTarget = gate == held;
        if (q.holdingTarget) continue;
        if (gate < held && q.first < q.last && Add(gate, q.offset) < q.last) {
            if (op.cancelledLogical_ == none) {
                q.cancelled = std::max(q.first, Add(gate, q.offset));
                op.cancelledLogical_ = Subtract(q.cancelled, q.offset);
            }
            // Explicit single-operation CancelAndReplace has no incoming
            // descriptor. Tree handoffs use only the snapshot cutoff.
            q.replaceAt = op.replaceAt_.load();
        }
        // A separately installed gain has no target gate. End only the
        // envelope, never the source voice shared with the next operation.
        if (q.first < q.last && Add(q.firstGainCut, q.offset) < q.last) {
            q.cancelled = std::max(q.first, Add(q.firstGainCut, q.offset));
            q.recovered = true;
        }
        q.undo = op.cancelledLogical_;
        if (q.undo != none) q.recovered = q.first < q.last && Add(q.undo, q.offset) <= q.last;
        const auto until = std::min({q.last, q.end, Add(q.undo, q.offset)});
        if (q.first < until) {
            const auto source = Add(d.sourceFrame, q.offset);
            const auto sync = Add(d.syncFrame, q.offset);
            if (source < until) q.source = std::max(q.first, source);
            if (sync < until) q.sync = std::max(q.first, sync);
        }
    }
    // Sample the previous envelope only after every gate has resolved for
    // this block. A handoff and its predecessor's reversal can start together.
    for (const auto& p : parts) {
        auto& q = *p.q;
        const auto& b = *p.binding;
        if (auto* h = p.handoff.get(); h && h->first == none && q.first < q.last &&
            Add(h->requested, q.offset) < q.last) {
            const auto first = std::max(h->requested, Subtract(q.first, q.offset));
            h->Begin(b, first, p.recovery ? p.recovery->CurveGain(first, none) : 1.f);
        }

        // A shared operation retires only after its last binding has finished.
        if (!q.recovered) continue;
        // A cut exactly at the block end still needs its predecessor on the next pull.
        if (Add(p.takeover, q.offset) < q.last) continue;
        if (b.role == MusicVoiceRole::Gain && q.undo == none) {
            q.recovered = Add(b.endFrame, q.offset) <= q.last;
        } else if (b.role == MusicVoiceRole::Source && q.undo != none) {
            if (Add(q.replaceAt, q.offset) <= q.last) continue;
            for (std::size_t i = 0; i < b.gains.size();) {
                const auto& head = b.gains[i++];
                while (i < b.gains.size() && b.gains[i].curveId == head.curveId) ++i;
                if (!head.reversible) continue;
                const auto elapsed = ReversibleElapsed(head, b.gains[i - 1].endFrame, q.undo);
                if (Add(Add(q.undo, elapsed), q.offset) > q.last) {
                    q.recovered = false;
                    break;
                }
            }
        }
    }
}

std::span<MusicVoicePart> MusicAudioQueue::Snapshot::PartsFor(VnVoiceHandle render) noexcept {
    const auto first = std::lower_bound(parts.begin(), parts.end(), render,
        [](const auto& part, VnVoiceHandle h) { return part.binding->render < h; });
    if (first == parts.end() || first->binding->render != render) return {};
    const auto last = std::upper_bound(first, parts.end(), render,
        [](VnVoiceHandle h, const auto& part) { return h < part.binding->render; });
    return {first, last};
}

bool MusicAudioQueue::TargetClaimed(VnVoiceHandle render) const noexcept {
    // Read only immutable binding identities and the atomic claim. The
    // mixer can still be writing quantum scratch in this snapshot.
    if (!owned_) return false;
    const auto view = owned_->View(render);
    for (std::uint32_t i = 0; i < view.count; ++i) {
        const auto& part = view.parts[i];
        if (part.binding->role == MusicVoiceRole::Target && part.q->op->gate_.load() == claimed) return true;
    }
    return false;
}

MusicVoiceView MusicAudioQueue::View(VnVoiceHandle render) const noexcept {
    return current_ ? current_->View(render) : MusicVoiceView{};
}

void MusicVoiceView::Window(Frame& begin, Frame& end, bool& terminal, bool* natural) const noexcept {
    Frame cut = none;
    Frame complete = none;
    const auto physicalEnd = end;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto& b = *parts[i].binding;
        const auto& q = *parts[i].q;
        begin = std::max(begin, q.first);
        end = std::min(end, q.last);
        cut = std::min(cut, q.end);
        if (q.holdingTarget) {
            if (b.role == MusicVoiceRole::Target) begin = std::max(begin, q.last);
            continue;
        }
        if (b.role == MusicVoiceRole::Target) {
            begin = std::max({begin, Add(b.beginFrame, q.offset), Add(q.op->desc_.targetFrame, q.offset)});
            cut = std::min(cut, q.retiringTarget ? q.first : Add(q.undo, q.offset));
        }
        const auto limit = Add(b.endFrame, q.offset);
        if (q.first < q.last && limit <= q.last) {
            if (b.role == MusicVoiceRole::Target) complete = std::min(complete, limit);
            // An exit on a quantum boundary remains reversible until its
            // target is claimed at the start of the next quantum.
            if (b.role == MusicVoiceRole::Source && q.undo > b.endFrame &&
                (limit < q.last || q.op->gate_.load() == claimed)) cut = std::min(cut, limit);
        }
    }
    if (natural) *natural = complete <= physicalEnd && complete < cut;
    cut = std::min(cut, complete);
    terminal = cut <= physicalEnd;
    end = std::min(end, cut);
    begin = std::min(begin, end);
}

float MusicVoicePart::CurveGain(Frame logical, Frame replaceAt, float result) const noexcept {
    const auto& b = *binding;
    const auto& quantum = *q;
    if (b.role == MusicVoiceRole::Gain && (logical < b.beginFrame || logical >= b.endFrame ||
        logical >= quantum.undo || logical >= replaceAt)) return result;
    for (std::size_t j = 0; j < b.gains.size();) {
        const auto& head = b.gains[j];
        const bool undo = head.reversible && logical >= quantum.undo;
        const auto first = j++;
        while (j < b.gains.size() && b.gains[j].curveId == head.curveId) ++j;
        if (undo && logical >= replaceAt) continue;
        const auto end = b.gains[j - 1].endFrame;
        const auto when = undo ? Subtract(std::min(quantum.undo, end), logical - quantum.undo) : logical;
        if (handoff && handoff->ramp.endFrame && handoff->ramp.curveId == head.curveId) {
            if (undo && when < handoff->first) {
                const auto elapsed = ReversibleElapsed(head, end, quantum.undo);
                result *= handoff->PrefixGain(Subtract(elapsed, logical - quantum.undo));
                continue;
            }
            if (when < handoff->ramp.endFrame) {
                result *= handoff->Gain(when);
                continue;
            }
        }
        if (undo && head.elapsedBefore) {
            // The first part of this curve belonged to a prior operation.
            // Reverse through it even if its virtual start predates frame zero.
            const auto elapsed = ReversibleElapsed(head, end, quantum.undo);
            const double left = elapsed ? static_cast<double>(Subtract(elapsed, logical - quantum.undo)) / elapsed : 0;
            result *= LevelAtPhase(head, Phase(head, quantum.undo) * left);
            continue;
        }
        auto k = first;
        while (k + 1 < j && b.gains[k + 1].beginFrame <= when) ++k;
        result *= LevelAtPhase(b.gains[k], Phase(b.gains[k], when));
    }
    return result;
}

float MusicVoiceView::Gain(Frame mix) const noexcept {
    float result = 1.0f;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto& b = *parts[i].binding;
        const auto& q = *parts[i].q;
        if (q.holdingTarget && b.role == MusicVoiceRole::Target) continue;
        const Frame logical = Subtract(mix, q.offset);
        if (b.role == MusicVoiceRole::Source && (logical < b.beginFrame ||
            (q.op->desc_.sourceFrame != none && logical < q.op->desc_.sourceFrame))) continue;
        if (parts[i].handoff && logical < parts[i].handoff->requested) continue;
        result = parts[i].CurveGain(logical, std::min(parts[i].takeover, q.replaceAt), result);
    }
    return result;
}

void MusicVoiceView::Observe(Frame firstFrame, Frame firstNonzero, bool failed) const noexcept {
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto& part = parts[i];
        if (failed) part.fault = std::min(part.fault, firstFrame);
        else {
            part.rendered = std::min(part.rendered, firstFrame);
            part.nonzero = std::min(part.nonzero, firstNonzero);
        }
    }
}

void MusicVoiceView::ObservePitch(MusicPitchCursor cursor) const noexcept {
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto& part = parts[i];
        const auto* receipt = part.binding->receipt;
        if (!receipt || !receipt->followPitch) continue;
        part.pitch = cursor;
        part.pitch.after = Subtract(cursor.after, part.q->offset);
    }
}

void MusicLeafReceipt::PublishPitch(const MusicPitchCursor& cursor) noexcept {
    const auto previous = revision.load(std::memory_order_relaxed);
    revision.store(previous + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    after.store(cursor.after, std::memory_order_relaxed);
    consumed.store(cursor.consumed, std::memory_order_relaxed);
    phaseHigh.store(cursor.phaseHigh, std::memory_order_relaxed);
    phaseLow.store(cursor.phaseLow, std::memory_order_relaxed);
    ratio.store(cursor.ratio, std::memory_order_relaxed);
    target.store(cursor.target, std::memory_order_relaxed);
    step.store(cursor.step, std::memory_order_relaxed);
    ramp.store(cursor.ramp, std::memory_order_relaxed);
    revision.store(previous + 2, std::memory_order_release);
}

bool MusicLeafReceipt::ReadPitch(MusicPitchCursor& cursor) const noexcept {
    const auto before = revision.load(std::memory_order_acquire);
    if (!before || (before & 1)) return false;
    cursor = {after.load(std::memory_order_relaxed), consumed.load(std::memory_order_relaxed),
              phaseHigh.load(std::memory_order_relaxed), phaseLow.load(std::memory_order_relaxed),
              ratio.load(std::memory_order_relaxed), target.load(std::memory_order_relaxed),
              step.load(std::memory_order_relaxed), ramp.load(std::memory_order_relaxed)};
    std::atomic_thread_fence(std::memory_order_acquire);
    return before == revision.load(std::memory_order_relaxed);
}

void MusicAudioQueue::EndQuantum() noexcept {
    if (current_) {
        for (const auto& p : current_->parts) {
            if (auto* r = p.binding->receipt) {
                Stamp(r->firstRendered, p.rendered);
                Stamp(r->firstNonzero, p.nonzero);
                Stamp(r->faultFrame, p.fault);
                if (p.pitch.after && p.fault == none) r->PublishPitch(p.pitch);
            }
            if (p.fault != none && p.fault <= p.q->fault) {
                p.q->fault = p.fault;
                p.q->faultType = MusicAudioFault::Unavailable;
            }
        }
        for (const auto& q : current_->quanta) {
            auto& op = *q.op;
            Stamp(op.source_, q.source);
            if (q.fault != none && op.fault_.load(std::memory_order_relaxed) == none) {
                op.faultType_ = q.faultType;
                op.fault_.store(q.fault, std::memory_order_release);
            }
            Stamp(op.cancelled_, q.cancelled);
            Stamp(op.stopped_, q.stopped);
            Stamp(op.target_, q.target);
            Stamp(op.sync_, q.sync);
            if (q.recovered || q.stopped != none) op.recovered_.store(true);
        }
        current_->inUse.store(false);
    }
    // Only this mixer advances claimedThrough_. Publish the completed
    // interval after all leaf and operation receipts, including silent starts.
    completedThrough_.store(claimedThrough_.load(std::memory_order_relaxed), std::memory_order_release);
    current_ = nullptr;
}

} // namespace harken::music
