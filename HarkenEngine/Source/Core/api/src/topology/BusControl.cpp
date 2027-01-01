#include "BusControl.h"
#include "../Engine.h"

#include <algorithm>
#include <cassert>

namespace harken {

BusControl::BusControl(BusTree& buses, EffectParamTargetStore& targets) noexcept
    : m_buses(buses), m_targets(targets) {
    m_buses.AttachEffectRevisionReader(this, ReadRevision);
    m_buses.AttachDormantEffects({this,
        [](void* context, std::span<const BusDormantCapture* const> captures, std::uint64_t publication) noexcept {
            auto& self = *static_cast<BusControl*>(context);
            return self.m_effects.CommitDormant(captures, publication, context, ReadRevision);
        },
        [](const void* context, BusTree::Bus& row) noexcept {
            return static_cast<const BusControl*>(context)->m_effects.RestoreDormant(row, context, ReadRevision);
        },
        [](const void* context, BusSlotRef bus) noexcept {
            return static_cast<const BusControl*>(context)->m_effects.DormantReceipt(bus, context, ReadRevision);
        },
        [](void* context, BusSlotRef bus) noexcept {
            auto& self = *static_cast<BusControl*>(context);
            if (self.m_buses.LogicRefMatches(bus)) self.m_effects.ConsumeDormant(bus.index);
        }});
}

std::uint32_t BusControl::ReadRevision(const void* context, BusSlotRef bus,
                                       std::uint32_t slot, std::uint32_t type) noexcept {
    const auto& self = *static_cast<const BusControl*>(context);
    if (!self.m_buses.LogicRefMatches(bus)) return 0;
    return self.m_targets.InstalledSlotRevision(EffectParamTargetStore::Scope::Bus,
        bus.index, bus.generation, slot, type);
}

void BusControl::GrowDefinitions(std::size_t count) {
    m_cookies.reserve(count);
    m_ownerIds.reserve(count);
    m_bypass.reserve(count);
    m_cookies.resize(count);
    m_ownerIds.resize(count);
    m_bypass.resize(count);
}

void BusControl::GrowOwners(std::size_t count) {
    if (count <= m_owners.size()) return;
    detail::CheckedGrow(m_owners, count, detail::LogicAllocSite::BusOwnerStorage);
    m_owners.reserve(count);
    detail::CheckedGrow(m_holders, count, detail::LogicAllocSite::BusOwnerStorage);
    m_holders.reserve(count);
    m_owners.resize(count);
    m_holders.resize(count);
}

bool BusControl::MatchesOwner(std::uint32_t index, const BusTopologyOwnerRecord& owner,
                              const PreviewMasterHolderV1& holder) const noexcept {
    return index < m_owners.size() && m_owners[index] == owner && m_holders[index] == holder;
}

bool BusControl::PublishOwner(std::uint32_t index, const BusTopologyOwnerRecord& expected,
                              const PreviewMasterHolderV1& expectedHolder, const BusTopologyOwnerRecord& owner,
                              const PreviewMasterHolderV1& holder) noexcept {
    if (!MatchesOwner(index, expected, expectedHolder)) return false;
    m_owners[index] = owner;
    m_holders[index] = holder;
    return true;
}

void BusControl::Assign(BusSlotRef bus, std::uint64_t ownerId, VnPackHandle cookie) noexcept {
    if (!m_buses.LogicRefMatches(bus)) return;
    m_ownerIds[bus.index] = ownerId;
    m_cookies[bus.index] = cookie;
}

bool BusControl::PrepareRetirements(std::size_t additions) noexcept {
    if (additions > m_retirements.max_size() - m_retirements.size()) return false;
    try {
        detail::CheckedGrow(m_retirements, m_retirements.size() + additions, detail::LogicAllocSite::BusOwnerStorage);
        m_retirements.reserve(m_retirements.size() + additions);
        return true;
    } catch (...) {
        detail::RecordCurrentLogicAllocFailure(detail::LogicAllocSite::EngineStorage);
        return false;
    }
}

const BusControl::Retirement* BusControl::Retiring(std::uint32_t index) const noexcept {
    const auto it = std::find_if(m_retirements.begin(), m_retirements.end(),
        [index](const auto& row) { return row.bus.index == index; });
    return it == m_retirements.end() ? nullptr : &*it;
}

bool BusControl::CanRetire(BusSlotRef bus, std::uint64_t revision) const noexcept {
    return bus.index != 0 && m_buses.LogicRefMatches(bus) && revision > m_buses.InstalledGraphRevision() &&
        m_buses.RetirementRevisionAt(bus.index) == 0 && !Retiring(bus.index);
}

void BusControl::Retire(BusSlotRef bus, std::uint64_t revision) noexcept {
    if (!CanRetire(bus, revision)) return;
    // The entire batch was reserved before any mutation.
    if (m_retirements.size() == m_retirements.capacity()) std::terminate();
    if (!m_buses.HoldRetiredSlot(bus, revision)) return;
    m_retirements.push_back({bus, revision, m_ownerIds[bus.index], m_cookies[bus.index]});
}

bool BusControl::Matches(const Retirement& row) const noexcept {
    const auto index = row.bus.index;
    return !m_buses.AliveAt(index) && m_buses.GenerationAt(index) == row.bus.generation &&
        m_buses.RetirementRevisionAt(index) == row.revision &&
        m_ownerIds[index] == row.ownerId && m_cookies[index] == row.cookie;
}

bool BusControl::IsRetiring(BusSlotRef bus) const noexcept {
    const auto* row = Retiring(bus.index);
    return row && row->bus == bus && Matches(*row);
}

std::uint32_t BusControl::Drain(Engine& engine) noexcept {
    const auto installed = m_buses.InstalledGraphRevision();
    const auto before = m_retirements.size();
    std::erase_if(m_retirements, [&](const Retirement& row) {
        if (installed < row.revision || !Matches(row) || HasTopologyBusConsumersV1(engine, row.bus) ||
            !m_buses.ReleaseRetiredSlot(row.bus, row.revision)) return false;
        m_cookies[row.bus.index] = 0;
        m_ownerIds[row.bus.index] = 0;
        return true;
    });
    if (m_retirements.empty()) decltype(m_retirements){}.swap(m_retirements);
    return static_cast<std::uint32_t>(before - m_retirements.size());
}

bool BusControl::ResetSlot(std::uint32_t index, std::uint32_t previous, std::uint32_t next) noexcept {
    if (index == 0 || !next || index >= m_cookies.size() ||
        m_buses.GenerationAt(index) != previous || m_buses.NextGenerationForSlot(index) != next)
        return false;
    // Only an atomic replacement may encounter a live predecessor. Validate both
    // generations before touching it. NextGenerationForSlot excludes held removals.
    if (m_buses.AliveAt(index)) m_buses.MarkLogicDead(index);
    ResetEffects({index, previous});
    m_cookies[index] = 0;
    m_ownerIds[index] = 0;
    return true;
}

void BusControl::ResetEffects(BusSlotRef bus) noexcept {
    if (bus.Valid()) {
        m_targets.ClearObject(EffectParamTargetStore::Scope::Bus, bus.index, bus.generation);
        m_buses.SetLogicEffects(bus, {});
    }
    m_effects.ClearBus(bus.index);
    m_bypass[bus.index] = 0;
}

void BusControl::ClearEffects(BusSlotRef bus) noexcept {
    if (m_buses.LogicRefMatches(bus) || IsRetiring(bus)) ResetEffects(bus);
}

void BusControl::PublishEffect(BusSlotRef bus, std::uint32_t slot, BusEffectSettings::Setting setting,
                               EffectInstanceRef ref) noexcept {
    if (!m_buses.LogicRefMatches(bus)) return;
    m_effects.Set(bus.index, slot, setting);
    auto refs = m_buses.LogicEffects(bus);
    refs[slot] = ref;
    m_buses.SetLogicEffects(bus, refs);
}

void BusControl::SetBypass(BusSlotRef bus, std::uint32_t slot, bool bypass) noexcept {
    if (!m_buses.LogicRefMatches(bus)) return;
    const auto mask = static_cast<std::uint8_t>(1u << slot);
    auto& bits = m_bypass[bus.index];
    bits = bypass ? bits | mask : bits & ~mask;
}

} // namespace harken
