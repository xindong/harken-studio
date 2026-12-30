#pragma once

#include "harken/core/StableRowStorage.h"
#include "harken/media/VoiceLimitImage.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace harken {

struct VoiceRenderContext;

// Updated on the serialized preparation path. A binding may still refer
// to a scheduled or retired generation, never to mutable audio state.
struct VoiceLimitBinding {
    VnVoiceHandle instance{};
    VnSoundId sound{};
};

class VoiceLimitProgram {
public:
    // No retained Pack or Studio pointers. Each publication is a complete
    // platform view. Shared nodes and Sound chains must agree across owners.
    static VnResult Prepare(const VoiceLimitImage& platform,
        std::span<const VoiceLimitImage* const> owners, std::uint32_t renderCapacity,
        std::uint32_t sourceCapacity, detail::PackDecodeCharge& budget,
        std::unique_ptr<VoiceLimitProgram>& result,
        std::span<const VoiceLimitBinding> bindings);

    std::uint64_t IndexBytes() const noexcept;

private:
    friend class VoiceLimits;
    struct Counter {
        std::uint64_t pass{};
        std::uint32_t count{};
        std::uint32_t oldest{};
    };
    struct EmitterCounter {
        Counter counter;
        VnEmitterHandle emitter{};
        std::uint32_t node{};
    };

    struct Resolved {
        VnVoiceHandle instance{};
        const VoiceLimitSound* sound{};
    };
    std::span<const std::uint32_t> Chain(VnVoiceHandle instance, VnSoundId sound) noexcept;
    Counter& Group(std::uint32_t node, VnEmitterHandle emitter) noexcept;

    VoiceLimitImage image_;
    std::vector<Resolved> resolved_;
    std::vector<Counter> shared_;
    std::vector<EmitterCounter> perEmitter_;
    std::uint64_t pass_{};
    VoiceLimitProgram* previous_{};
};

class VoiceLimits {
public:
    enum class Decision : std::uint8_t { Existing, Start, Reject, ResourceFailure };
    // The ending Queue member and its pressure claimant share this
    // block-local proof. Their business limits still use separate cuts.
    struct RenderReturn {
        // A charged origin keeps its rank even when its holder is vetoed.
        enum State : std::uint8_t { Unclaimed, Held, Released, Consumed };
        State state = Unclaimed;
        bool ended{};
    };
    struct Row {
        VoiceRenderContext* voice{};
        VnVoiceHandle instance{};
        std::uint32_t offset{};
        std::uint32_t end = UINT32_MAX;
        std::uint32_t seat = UINT32_MAX;
        std::uint32_t stop = UINT32_MAX;
        std::uint32_t cause = UINT32_MAX;
        std::uint32_t firstVictim = UINT32_MAX;
        std::uint32_t nextVictim = UINT32_MAX;
        std::uint64_t order{};
        std::span<const std::uint32_t> chain;
        Decision decision = Decision::Existing;
        bool counted{};
        bool releasesRender{};
        bool reservesRender{};
        RenderReturn* renderReturn{};
    };

    VoiceLimits() = default;
    ~VoiceLimits();
    VoiceLimits(const VoiceLimits&) = delete;
    VoiceLimits& operator=(const VoiceLimits&) = delete;

    // Logic thread. A cancelled Prepare owns no reader-visible state.
    bool Reserve(std::uint32_t sources) noexcept;
    bool PrepareRows(std::uint32_t count) noexcept;
    void Publish(std::unique_ptr<VoiceLimitProgram> program) noexcept;
    bool Enabled() const noexcept { return enabled_.load(std::memory_order_acquire); }
    std::uint64_t Bind(VnVoiceHandle instance, VnSoundId sound) noexcept {
        bindings_[static_cast<std::uint32_t>(instance)] = {instance, sound};
        return ++expansion_;
    }
    std::span<const VoiceLimitBinding> Bindings() const noexcept {
        return {bindings_.data(), bindings_.size()};
    }
    VnResult Drain(VnVoiceLimitEventV1* events, std::uint32_t capacity,
                   std::uint32_t* count, std::uint64_t* dropped) noexcept;

    // Single audio coordinator, before any render jobs are dispatched.
    void BeginBlock() noexcept;
    bool Configured() const noexcept { return active_ != nullptr; }
    void Reset() noexcept { size_ = 0; }
    void Append(const Row& row) noexcept { rows_[size_++] = row; }
    std::span<Row> Rows() noexcept { return {rows_.data(), size_}; }
    using Preflight = bool (*)(void*, const Row&, std::uint32_t pendingRender) noexcept;
    void Plan(Preflight preflight, void* context) noexcept;
    void Commit(std::uint64_t block) noexcept;
    std::uint32_t TakeUnclaimedExits() noexcept {
        const auto exits = available_;
        available_ = 0;
        return exits;
    }

private:
    struct Expiration {
        std::uint32_t offset{};
        std::uint32_t row{};
    };

    void Count(Row& row, bool include) noexcept;
    bool Select(Row& candidate) noexcept;
    void Report(const Row& row, std::uint32_t node, std::uint64_t block,
                std::uint32_t offset, std::uint32_t behavior) noexcept;
    void Reclaim() noexcept;

    // The producer may coalesce unobserved revisions. Audio never waits
    // for the producer or destroys a program. A null publication still
    // needs an explicit change token, distinct from an empty mailbox.
    VoiceLimitProgram clear_;
    std::atomic<VoiceLimitProgram*> pending_{};
    std::atomic<VoiceLimitProgram*> retired_{};
    VoiceLimitProgram* active_{};
    std::atomic<bool> enabled_{};
    std::uint64_t expansion_{};
    std::uint64_t lastOrder_{};
    std::uint32_t size_{};
    std::uint32_t counted_{};
    std::uint32_t available_{};
    StableRowStorage<VoiceLimitBinding> bindings_;
    StableRowStorage<Row> rows_;
    StableRowStorage<Expiration> expires_;

    std::unique_ptr<VnVoiceLimitEventV1[]> events_;
    std::uint32_t eventCapacity_{};
    std::atomic<std::uint64_t> read_{};
    std::atomic<std::uint64_t> written_{};
    std::atomic<std::uint64_t> dropped_{};
};

} // namespace harken
