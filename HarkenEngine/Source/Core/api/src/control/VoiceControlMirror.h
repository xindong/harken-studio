#pragma once

#include "VoiceState.h"
#include "harken/core/StableRowStorage.h"

namespace harken {

// Accepted control values only. The pool owns the instances and the ledger
// owns render generations. Nothing here is read by the audio thread.
class VoiceControlMirror {
public:
    using Params = std::array<float, kMaxEffectParamCount>;
    struct Config {
        bool bypass = false;
        Params params{};
    };
    struct Chain {
        std::array<EffectInstanceRef, kMaxFxSlotsPerVoice> refs{};
        std::array<Config, kMaxFxSlotsPerVoice> config{};

        void Install(std::uint32_t slot, EffectInstanceRef ref, const Params& values) noexcept;
        void Clear(std::uint32_t slot) noexcept;
    };

    explicit VoiceControlMirror(const VoiceLedger& ledger) noexcept : m_ledger(ledger) {}
    bool Reserve(std::uint32_t count) noexcept { return m_rows.Reserve(count); }
    bool Prepare(std::uint32_t count) noexcept { return m_rows.ConstructThrough(count); }
    std::uint32_t Size() const noexcept { return m_rows.size(); }
    std::size_t RequestedBytes() const noexcept { return m_rows.RequestedBytes(); }
    const Chain& Effects(std::uint32_t row) const noexcept { return m_rows[row].effects; }
    const VoiceSendConfigs& Sends(std::uint32_t row) const noexcept { return m_rows[row].sends; }
    std::uint64_t ActiveSends() const noexcept { return m_activeSends; }
    bool HasEffects(std::uint32_t row) const noexcept;

    void PublishStart(VnVoiceHandle render, const Chain& effects, const VoiceSendConfigs& sends) noexcept;
    void PublishStart(VnVoiceHandle render,
        const std::array<PendingStartRecord::StagedEffect, kMaxFxSlotsPerVoice>& effects,
        const std::array<bool, kMaxFxSlotsPerVoice>& bypass, const VoiceSendConfigs& sends) noexcept;
    void Capture(std::uint32_t row, std::uint32_t slots, const EffectPoolBank& bank, ParkRecord& record) const;
    void PublishReturn(VnVoiceHandle render, const ParkRecord& record) noexcept;

    void ReplaceChain(VnVoiceHandle render, const Chain& chain) noexcept;
    void Install(VnVoiceHandle render, std::uint32_t slot, EffectInstanceRef ref, const Params& values) noexcept;
    void Clear(VnVoiceHandle render, std::uint32_t slot) noexcept;
    void SetBypass(VnVoiceHandle render, std::uint32_t slot, bool bypass) noexcept;
    void SetParameter(VnVoiceHandle render, std::uint32_t slot, std::uint32_t param, float value) noexcept;
    void SetSends(VnVoiceHandle render, const VoiceSendConfigs& sends) noexcept;
    void ReleaseFreeSends(const VoicePool& pool) noexcept;
    void PruneSends(std::uint32_t row, VnVoiceHandle owner, const VoiceSendConfigs& sends) noexcept;

private:
    struct Row {
        Chain effects;
        VoiceSendConfigs sends;
    };
    Row* Current(VnVoiceHandle render) noexcept;
    void ReplaceSends(Row& row, const VoiceSendConfigs& sends) noexcept;

    const VoiceLedger& m_ledger;
    StableRowStorage<Row> m_rows;
    std::uint64_t m_activeSends = 0;
};

} // namespace harken
