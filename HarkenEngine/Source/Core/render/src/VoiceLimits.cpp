#include "harken/render/VoiceLimits.h"

#include "harken/render/Voice.h"

#include <algorithm>
#include <bit>
#include <cassert>
#include <limits>
#include <tuple>

namespace harken {

VnResult VoiceLimitProgram::Prepare(const VoiceLimitImage& platform,
    std::span<const VoiceLimitImage* const> owners, std::uint32_t renderCapacity,
    std::uint32_t sourceCapacity, detail::PackDecodeCharge& budget,
    std::unique_ptr<VoiceLimitProgram>& result, std::span<const VoiceLimitBinding> bindings) {
    if (platform.global > renderCapacity) return VN_NO_VOICE;
    struct Source {
        const VoiceLimitImage* owner;
        const VoiceLimitSound* sound;
    };
    std::uint64_t nodes = 0, sounds = 0, links = 0;
    for (const auto* owner : owners) {
        if (owner->platform != platform.platform) return VN_BAD_PACK;
        nodes += owner->nodes.size();
        sounds += owner->sounds.size();
        links += owner->links.size();
    }
    if (std::max({nodes, sounds, links}) > UINT32_MAX) return VN_PACK_RESIDENT_CAPACITY;
    budget.Add(sizeof(VoiceLimitProgram));
    auto program = std::make_unique<VoiceLimitProgram>();
    auto& image = program->image_;
    image.platform = platform.platform;
    image.global = platform.global;
    std::vector<Source> ordered;
    detail::PackDecodeCharge scratch(budget.Budget());
    detail::DecodeReserve(ordered, static_cast<std::size_t>(sounds), scratch);
    detail::DecodeReserve(image.nodes, static_cast<std::size_t>(nodes), budget);
    detail::DecodeReserve(image.sounds, static_cast<std::size_t>(sounds), budget);
    detail::DecodeReserve(image.links, static_cast<std::size_t>(links), budget);
    for (const auto* owner : owners) {
        image.nodes.insert(image.nodes.end(), owner->nodes.begin(), owner->nodes.end());
        for (const auto& sound : owner->sounds) ordered.push_back({owner, &sound});
    }
    std::sort(image.nodes.begin(), image.nodes.end(),
        [](const auto& a, const auto& b) { return a.id < b.id; });
    image.nodes.erase(std::unique(image.nodes.begin(), image.nodes.end()), image.nodes.end());
    for (std::size_t i = 1; i < image.nodes.size(); ++i)
        if (image.nodes[i].id == image.nodes[i - 1].id) return VN_BAD_PACK;
    std::sort(ordered.begin(), ordered.end(),
        [](const Source& a, const Source& b) { return a.sound->id < b.sound->id; });

    std::uint32_t emitterDepth = 0;
    for (auto [owner, sound] : ordered) {
        const bool duplicate = !image.sounds.empty() && image.sounds.back().id == sound->id;
        if (!duplicate) image.sounds.push_back({sound->id,
            static_cast<std::uint32_t>(image.links.size()), sound->count});
        const auto& chain = image.sounds.back();
        if (sound->count != chain.count) return VN_BAD_PACK;
        std::uint32_t depth = 0;
        for (std::uint32_t i = 0; i < sound->count; ++i) {
            const auto& node = owner->nodes[owner->links[sound->first + i]];
            const auto at = std::lower_bound(image.nodes.begin(), image.nodes.end(), node.id,
                [](const auto& row, VnObjectId id) { return row.id < id; });
            const auto index = static_cast<std::uint32_t>(at - image.nodes.begin());
            if (!duplicate) image.links.push_back(index);
            else if (image.links[chain.first + i] != index) return VN_BAD_PACK;
            if (node.scope == HK_PACK_VOICE_LIMIT_PER_EMITTER) ++depth;
        }
        emitterDepth = std::max(depth, emitterDepth);
    }
    // Resolve a superset of the active generations off the audio thread.
    // Admissions, cancellations and slot reuse between Prepare and Commit
    // are reconciled once per slot with a full generation check in Chain.
    if (bindings.size() > sourceCapacity) return VN_PACK_RESIDENT_CAPACITY;
    detail::DecodeResize(program->resolved_, sourceCapacity, budget);
    for (const auto& binding : bindings)
        if (binding.instance) (void)program->Chain(binding.instance, binding.sound);
    detail::DecodeResize(program->shared_, image.nodes.size(), budget);
    if (emitterDepth) {
        // One key per participating (node, emitter) at most, including
        // rejected attempts. No matrix of all nodes times all emitters.
        const auto pairs = std::uint64_t{sourceCapacity} * emitterDepth;
        if (pairs > UINT32_MAX / 2) return VN_PACK_RESIDENT_CAPACITY;
        const auto size = std::bit_ceil(2 * pairs);
        if (size > SIZE_MAX / sizeof(EmitterCounter)) return VN_PACK_RESIDENT_CAPACITY;
        detail::DecodeResize(program->perEmitter_, static_cast<std::size_t>(size), budget);
    }
    result = std::move(program);
    return VN_OK;
}

std::uint64_t VoiceLimitProgram::IndexBytes() const noexcept {
    return sizeof(*this) + image_.links.capacity() * sizeof(std::uint32_t) +
        image_.nodes.capacity() * sizeof(VoiceLimitNode) +
        image_.sounds.capacity() * sizeof(VoiceLimitSound) +
        resolved_.capacity() * sizeof(Resolved) +
        shared_.capacity() * sizeof(Counter) + perEmitter_.capacity() * sizeof(EmitterCounter);
}

std::span<const std::uint32_t> VoiceLimitProgram::Chain(
    VnVoiceHandle instance, VnSoundId id) noexcept {
    auto& binding = resolved_[static_cast<std::uint32_t>(instance)];
    if (binding.instance != instance || !binding.sound || binding.sound->id != id) {
        const auto it = std::lower_bound(image_.sounds.begin(), image_.sounds.end(), id,
            [](const auto& row, VnSoundId value) { return row.id < value; });
        binding = {instance, it == image_.sounds.end() || it->id != id ? nullptr : &*it};
    }
    if (!binding.sound) return {};
    return std::span(image_.links).subspan(binding.sound->first, binding.sound->count);
}

VoiceLimitProgram::Counter& VoiceLimitProgram::Group(
    std::uint32_t node, VnEmitterHandle emitter) noexcept {
    if (!image_.nodes[node].scope) {
        auto& counter = shared_[node];
        if (counter.pass != pass_) counter = {pass_};
        return counter;
    }
    const auto mask = perEmitter_.size() - 1;
    const auto key = (emitter ^ (emitter >> 32)) + std::uint64_t{node} * UINT64_C(0x9e3779b97f4a7c15);
    auto index = static_cast<std::size_t>(key ^ (key >> 29)) & mask;
    for (;;) {
        auto& entry = perEmitter_[index];
        if (entry.counter.pass != pass_) entry = {{pass_}, emitter, node};
        if (entry.node == node && entry.emitter == emitter) return entry.counter;
        index = (index + 1) & mask;
    }
}

VoiceLimits::~VoiceLimits() {
    Reclaim();
    if (auto* unused = pending_.load(std::memory_order_relaxed); unused != &clear_) delete unused;
    delete active_;
}

bool VoiceLimits::Reserve(std::uint32_t sources) noexcept {
    // Four full default bursts between drains. This queue is advisory:
    // even allocation failure cannot disable ordinary playback.
    eventCapacity_ = std::max(1024u, 2 * sources);
    events_.reset(new (std::nothrow) VnVoiceLimitEventV1[eventCapacity_]);
    return bindings_.Reserve(sources) && rows_.Reserve(sources) && expires_.Reserve(sources);
}

bool VoiceLimits::PrepareRows(std::uint32_t count) noexcept {
    return bindings_.ConstructThrough(count) && rows_.ConstructThrough(count) && expires_.ConstructThrough(count);
}

void VoiceLimits::Reclaim() noexcept {
    auto* old = retired_.exchange(nullptr, std::memory_order_acquire);
    while (old) {
        auto* next = old->previous_;
        delete old;
        old = next;
    }
}

void VoiceLimits::Publish(std::unique_ptr<VoiceLimitProgram> program) noexcept {
    enabled_ = program != nullptr;
    auto* unused = pending_.exchange(enabled_ ? program.release() : &clear_, std::memory_order_acq_rel);
    if (unused != &clear_) delete unused;
    Reclaim();
}

void VoiceLimits::BeginBlock() noexcept {
    if (!pending_.load(std::memory_order_acquire)) return;
    auto* next = pending_.exchange(nullptr, std::memory_order_acquire);
    auto* previous = active_;
    active_ = next == &clear_ ? nullptr : next;
    if (previous) {
        auto* head = retired_.load(std::memory_order_relaxed);
        do { previous->previous_ = head; }
        while (!retired_.compare_exchange_weak(head, previous, std::memory_order_release,
                                               std::memory_order_relaxed));
    }
}

VnResult VoiceLimits::Drain(VnVoiceLimitEventV1* events, std::uint32_t capacity,
                           std::uint32_t* count, std::uint64_t* dropped) noexcept {
    if ((!events && capacity) || !count || !dropped) return VN_INVALID_ARG;
    const auto begin = read_.load(std::memory_order_relaxed);
    const auto end = written_.load(std::memory_order_acquire);
    *count = static_cast<std::uint32_t>(std::min<std::uint64_t>(end - begin, capacity));
    for (std::uint32_t i = 0; i < *count; ++i)
        events[i] = events_[(begin + i) % eventCapacity_];
    read_.store(begin + *count, std::memory_order_release);
    *dropped = dropped_.load(std::memory_order_relaxed);
    return VN_OK;
}

void VoiceLimits::Report(const Row& row, std::uint32_t index, std::uint64_t block,
                         std::uint32_t offset, std::uint32_t behavior) noexcept {
    const auto next = written_.load(std::memory_order_relaxed);
    if (!events_ || next - read_.load(std::memory_order_acquire) >= eventCapacity_) {
        dropped_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const auto& identity = row.voice->authoredVoice;
    const auto& image = active_->image_;
    const auto* node = index == UINT32_MAX ? nullptr : &image.nodes[index];
    events_[next % eventCapacity_] = {
        identity.sound, node ? node->id : image.platform, identity.emitter, row.instance,
        row.order, block, offset, behavior, node ? node->scope : VN_VOICE_LIMIT_SCOPE_PLATFORM,
        node ? node->maximum : image.global};
    written_.store(next + 1, std::memory_order_release);
}

void VoiceLimits::Count(Row& row, bool include) noexcept {
    if (row.counted == include) return;
    row.counted = include;
    auto adjust = [include](std::uint32_t& count) {
        if (include) ++count;
        else { assert(count != 0); --count; }
    };
    adjust(counted_);
    for (auto node : row.chain)
        adjust(active_->Group(node, row.voice->authoredVoice.emitter).count);
}

bool VoiceLimits::Select(Row& candidate) noexcept {
    const auto& image = active_->image_;
    const auto emitter = candidate.voice->authoredVoice.emitter;
    auto* append = &candidate.firstVictim;
    for (auto index : candidate.chain) {
        const auto& rule = image.nodes[index];
        auto& group = active_->Group(index, emitter);
        if (group.count < rule.maximum) continue;
        if (rule.behavior == HK_PACK_VOICE_LIMIT_REJECT_NEW) {
            candidate.cause = index;
            return false;
        }
        // The rows are in actual onset order. Removing one member updates
        // every group it belongs to, never another emitter's group. Keep
        // the cursor before provisional removals until this attempt commits.
        auto cursor = group.oldest;
        while (group.count >= rule.maximum) {
            assert(cursor < size_);
            auto& other = rows_[cursor];
            const auto& identity = other.voice->authoredVoice;
            if (other.counted && (!rule.scope || identity.emitter == emitter) &&
                std::find(other.chain.begin(), other.chain.end(), index) != other.chain.end()) {
                Count(other, false);
                other.voice->authoredVoice.selected = true;
                other.cause = index;
                *append = cursor;
                append = &other.nextVictim;
            } else if (group.oldest == cursor && (!identity.selected || other.stop != UINT32_MAX)) {
                ++group.oldest;
            }
            ++cursor;
        }
    }
    return !image.global || counted_ < image.global;
}

void VoiceLimits::Plan(Preflight preflight, void* context) noexcept {
    auto rows = Rows();
    if (rows.empty()) return;
    // All materialization paths use the same tie break. A previous epoch's
    // members always precede starts, regardless of slot reuse or job order.
    const auto earlier = [](const Row& a, const Row& b) {
        const auto& x = a.voice->authoredVoice;
        const auto& y = b.voice->authoredVoice;
        if (x.order || y.order) return !y.order || (x.order && x.order < y.order);
        return std::tie(a.offset, x.trigger, x.step, x.expansion) <
               std::tie(b.offset, y.trigger, y.step, y.expansion);
    };
    if (!std::is_sorted(rows.begin(), rows.end(), earlier))
        std::sort(rows.begin(), rows.end(), earlier);
    if (active_) ++active_->pass_;
    counted_ = available_ = 0;
    std::uint32_t endings = 0;
    std::uint32_t pendingRender = 0;
    auto nextOrder = lastOrder_;
    // Re-key the active generations only when there are actual entrants.
    // This transient index never outlives its rule book or reads the
    // control-side observation table. No hot change itself can stop sound.
    for (std::uint32_t i = 0; i < size_; ++i) {
        auto& row = rows[i];
        const auto& identity = row.voice->authoredVoice;
        if (active_) row.chain = active_->Chain(row.instance, identity.sound);
        if (row.end != UINT32_MAX) expires_[endings++] = {row.end, i};
        row.order = identity.order;
        if (row.order) Count(row, true);
        else if (row.reservesRender) ++pendingRender;
    }
    if (endings > 1) std::sort(expires_.data(), expires_.data() + endings,
        [](auto a, auto b) { return a.offset < b.offset; });
    std::uint32_t expiry = 0;
    for (auto& row : rows) {
        if (row.order) continue;
        while (expiry < endings && expires_[expiry].offset <= row.offset) {
            auto& finished = rows[expires_[expiry++].row];
            if (finished.releasesRender && finished.stop == UINT32_MAX) {
                auto* seat = finished.renderReturn;
                if (seat) seat->ended = true;
                // Charged exits participate in the same ordering as live
                // pressure origins. Only an unclaimed end is a plain vacancy.
                if (!seat || seat->state == RenderReturn::Unclaimed) ++available_;
            }
            Count(finished, false);
        }
        // A veto also releases the claim at this cut. Keep the physical
        // origin until earlier pending starts have had their turn.
        if (auto* seat = row.renderReturn; seat && seat->state == RenderReturn::Held)
            seat->state = RenderReturn::Released;
        // Protect a promised seat up to its own cut. A veto or resource
        // failure releases it for later rows without entering a rule pool.
        if (row.reservesRender) --pendingRender;
        row.order = ++nextOrder;
        if (active_ && !Select(row)) row.decision = Decision::Reject;
        else if (!preflight(context, row, pendingRender)) row.decision = Decision::ResourceFailure;
        else {
            row.decision = Decision::Start;
            Count(row, true);
        }
        for (auto i = row.firstVictim; i != UINT32_MAX;) {
            auto& old = rows[i];
            i = old.nextVictim;
            if (row.decision == Decision::Start) {
                // Keep this render reserved for the overlap. Another leaf
                // in this block may already hold a tentative pressure claim
                // on the same incumbent, even after its quota was returned.
                old.stop = row.offset;
            } else {
                old.voice->authoredVoice.selected = false;
                Count(old, true);
                old.nextVictim = old.cause = UINT32_MAX;
            }
        }
        if (row.decision != Decision::Start) row.firstVictim = UINT32_MAX;
    }
    for (const auto& row : rows)
        if (row.stop != UINT32_MAX) row.voice->authoredVoice.selected = false;
}

void VoiceLimits::Commit(std::uint64_t block) noexcept {
    for (const auto& row : Rows()) {
        auto& identity = row.voice->authoredVoice;
        if (row.decision != Decision::Existing) lastOrder_ = row.order;
        if (row.decision == Decision::Reject)
            Report(row, row.cause, block, row.offset, VN_VOICE_LIMIT_REJECT_NEW);
        if (row.decision == Decision::Start) {
            identity.order = row.order;
            for (auto i = row.firstVictim; i != UINT32_MAX; i = rows_[i].nextVictim)
                Report(rows_[i], rows_[i].cause, block, row.offset, VN_VOICE_LIMIT_STOP_OLDEST);
        }
        if (row.end != UINT32_MAX || row.stop != UINT32_MAX ||
            row.decision == Decision::Reject || row.decision == Decision::ResourceFailure)
            identity.retired = true;
    }
}

} // namespace harken
