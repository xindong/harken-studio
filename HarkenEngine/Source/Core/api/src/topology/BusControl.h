#pragma once

#include "../TopologySlotPlan.h"
#include "harken/param/EffectParamTargetStore.h"
#include "harken/render/BusTree.h"

namespace harken {

// Logic-side claims have the lifetime of a bus generation, not its DSP work row.
// BusTree owns the active references and the parameter store owns revisions.
class BusControl {
public:
    BusControl(BusTree& buses, EffectParamTargetStore& targets) noexcept;
    void GrowDefinitions(std::size_t count);
    void GrowOwners(std::size_t count);

    const auto& Owners() const noexcept { return m_owners; }
    const auto& Holders() const noexcept { return m_holders; }
    const auto& OwnerIds() const noexcept { return m_ownerIds; }
    const auto& Cookies() const noexcept { return m_cookies; }
    bool MatchesOwner(std::uint32_t index, const BusTopologyOwnerRecord& owner,
                      const PreviewMasterHolderV1& holder) const noexcept;
    bool PublishOwner(std::uint32_t index, const BusTopologyOwnerRecord& expected,
                      const PreviewMasterHolderV1& expectedHolder, const BusTopologyOwnerRecord& owner,
                      const PreviewMasterHolderV1& holder) noexcept;
    void Assign(BusSlotRef bus, std::uint64_t ownerId, VnPackHandle cookie) noexcept;

    struct Retirement {
        BusSlotRef bus;
        std::uint64_t revision;
        std::uint64_t ownerId;
        VnPackHandle cookie;
    };
    bool PrepareRetirements(std::size_t additions) noexcept;
    const Retirement* Retiring(std::uint32_t index) const noexcept;
    bool CanRetire(BusSlotRef bus, std::uint64_t revision) const noexcept;
    void Retire(BusSlotRef bus, std::uint64_t revision) noexcept;
    bool IsRetiring(BusSlotRef bus) const noexcept;
    std::uint32_t Drain(Engine& engine) noexcept;
    bool ResetSlot(std::uint32_t index, std::uint32_t previous, std::uint32_t next) noexcept;

    const BusEffectSettings& Effects() const noexcept { return m_effects; }
    bool PrepareEffects(std::span<const BusEffectSettings::Write> writes) noexcept {
        return m_effects.Prepare(writes);
    }
    void PublishEffect(BusSlotRef bus, std::uint32_t slot, BusEffectSettings::Setting setting,
                       EffectInstanceRef ref) noexcept;
    void ClearEffects(BusSlotRef bus) noexcept;
    bool Bypass(std::uint32_t index, std::uint32_t slot) const noexcept {
        return (m_bypass[index] & (1u << slot)) != 0;
    }
    void SetBypass(BusSlotRef bus, std::uint32_t slot, bool bypass) noexcept;

private:
    static std::uint32_t ReadRevision(const void* context, BusSlotRef bus,
                                      std::uint32_t slot, std::uint32_t type) noexcept;
    bool Matches(const Retirement& row) const noexcept;
    void ResetEffects(BusSlotRef bus) noexcept;

    BusTree& m_buses;
    EffectParamTargetStore& m_targets;
    std::vector<VnPackHandle> m_cookies;
    std::vector<std::uint64_t> m_ownerIds;
    std::vector<Retirement> m_retirements;
    std::vector<BusTopologyOwnerRecord> m_owners;
    std::vector<PreviewMasterHolderV1> m_holders;
    BusEffectSettings m_effects;
    std::vector<std::uint8_t> m_bypass;
};

} // namespace harken
