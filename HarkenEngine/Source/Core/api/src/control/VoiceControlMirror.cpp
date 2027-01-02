#include "VoiceControlMirror.h"

#include <algorithm>

namespace harken {

void VoiceControlMirror::Chain::Install(std::uint32_t slot, EffectInstanceRef ref,
                                        const Params& values) noexcept {
    refs[slot] = ref;
    config[slot].params = values;
}

void VoiceControlMirror::Chain::Clear(std::uint32_t slot) noexcept {
    // Bypass belongs to the slot, even when the slot is empty.
    Install(slot, {}, {});
}

VoiceControlMirror::Row* VoiceControlMirror::Current(VnVoiceHandle render) noexcept {
    const auto row = static_cast<std::uint32_t>(render);
    if (!render || row >= Size() || m_ledger.CurrentRenderHandle(row) != render) return nullptr;
    return &m_rows[row];
}

bool VoiceControlMirror::HasEffects(std::uint32_t row) const noexcept {
    const auto& refs = Effects(row).refs;
    return std::any_of(refs.begin(), refs.end(), [](const auto& ref) { return ref.type != kEffectTypeNone; });
}

void VoiceControlMirror::ReplaceSends(Row& row, const VoiceSendConfigs& sends) noexcept {
    m_activeSends -= row.sends.size();
    row.sends = sends;
    m_activeSends += row.sends.size();
}

void VoiceControlMirror::PublishStart(VnVoiceHandle render, const Chain& effects,
                                      const VoiceSendConfigs& sends) noexcept {
    if (auto* row = Current(render)) {
        row->effects = effects;
        ReplaceSends(*row, sends);
    }
}

void VoiceControlMirror::PublishStart(VnVoiceHandle render,
    const std::array<PendingStartRecord::StagedEffect, kMaxFxSlotsPerVoice>& effects,
    const std::array<bool, kMaxFxSlotsPerVoice>& bypass, const VoiceSendConfigs& sends) noexcept {
    Chain chain;
    for (std::uint32_t i = 0; i < effects.size(); ++i) {
        chain.config[i].bypass = bypass[i];
        if (const auto& fx = effects[i]; fx.set)
            chain.Install(i, {fx.type, fx.poolIndex, fx.poolGeneration}, fx.params);
    }
    PublishStart(render, chain, sends);
}

void VoiceControlMirror::Capture(std::uint32_t row, std::uint32_t slots,
    const EffectPoolBank& bank, ParkRecord& record) const {
    // The caller reserved capture space before surrendering the render slot.
    const auto& chain = Effects(row);
    record.effects.clear();
    for (std::uint32_t i = 0; i < slots; ++i) {
        record.effectBypass[i] = chain.config[i].bypass;
        const auto& ref = chain.refs[i];
        if (ref.type != kEffectTypeNone)
            record.effects.push_back({bank.ObjectIdentity(ref), i, ref.type, chain.config[i].params});
    }
    record.voiceSends = Sends(row);
}

void VoiceControlMirror::PublishReturn(VnVoiceHandle render, const ParkRecord& record) noexcept {
    // Publish only after ReturnPark has bound this exact prepared generation.
    auto* row = Current(render);
    if (!row || record.returnPreparedRenderHandle != render || !record.returnEffectsPrepared) return;
    row->effects = {};
    for (std::uint32_t i = 0; i < record.effectBypass.size(); ++i)
        row->effects.config[i].bypass = record.effectBypass[i];
    for (std::uint32_t i = 0; i < record.returnEffectCount; ++i) {
        const auto& fx = record.effects[i];
        row->effects.Install(fx.slot, record.returnEffectRefs[i], fx.params);
    }
    ReplaceSends(*row, record.voiceSends);
}

void VoiceControlMirror::ReplaceChain(VnVoiceHandle render, const Chain& chain) noexcept {
    if (auto* row = Current(render)) row->effects = chain;
}

void VoiceControlMirror::Install(VnVoiceHandle render, std::uint32_t slot,
                                  EffectInstanceRef ref, const Params& values) noexcept {
    if (auto* row = Current(render)) row->effects.Install(slot, ref, values);
}

void VoiceControlMirror::Clear(VnVoiceHandle render, std::uint32_t slot) noexcept {
    if (auto* row = Current(render)) row->effects.Clear(slot);
}

void VoiceControlMirror::SetBypass(VnVoiceHandle render, std::uint32_t slot, bool bypass) noexcept {
    if (auto* row = Current(render)) row->effects.config[slot].bypass = bypass;
}

void VoiceControlMirror::SetParameter(VnVoiceHandle render, std::uint32_t slot,
                                      std::uint32_t param, float value) noexcept {
    if (auto* row = Current(render)) row->effects.config[slot].params[param] = value;
}

void VoiceControlMirror::SetSends(VnVoiceHandle render, const VoiceSendConfigs& sends) noexcept {
    if (auto* row = Current(render)) ReplaceSends(*row, sends);
}

void VoiceControlMirror::ReleaseFreeSends(const VoicePool& pool) noexcept {
    if (!m_activeSends) return;
    for (std::uint32_t i = 0; i < Size(); ++i) {
        std::uint32_t generation = 0;
        if (!Sends(i).empty() && pool.FreeSlotGeneration(i, &generation)) ReplaceSends(m_rows[i], {});
    }
}

void VoiceControlMirror::PruneSends(std::uint32_t row, VnVoiceHandle owner,
                                     const VoiceSendConfigs& sends) noexcept {
    if (row < Size() && m_ledger.CurrentRenderHandle(row) == owner)
        ReplaceSends(m_rows[row], sends);
}

} // namespace harken
