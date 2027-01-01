#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../control/CommandBatch.h"

namespace harken_api {

// Solo selects both the path to the root and the subtree of each soloed bus.
template <class Parent, class Soloed>
bool OnSoloPath(std::uint32_t bus, std::uint32_t count, Parent parent, Soloed soloed) {
    for (auto cursor = bus;;) {
        if (soloed(cursor)) return true;
        const auto up = parent(cursor);
        if (up == cursor) break;
        cursor = up;
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        if (!soloed(i)) continue;
        for (auto cursor = i;;) {
            const auto up = parent(cursor);
            if (up == cursor) break;
            if (up == bus) return true;
            cursor = up;
        }
    }
    return false;
}

// Borrow the prospective tree only until commit. A reused index has no
// predecessor settings, and canonical neutral rows explicitly reset them.
class CandidateBusAudibility {
public:
    CandidateBusAudibility(const harken::Engine& engine, std::uint32_t count,
                           const std::uint8_t* alive, const std::uint32_t* generations,
                           const std::uint32_t* parents, const std::uint8_t* neutral = nullptr)
        : engine_(engine), count_(count), alive_(alive), generations_(generations),
          parents_(parents), neutral_(neutral) {
        if (engine_.busSoloActiveCount != 0) {
            for (std::uint32_t i = 0; i < count_; ++i)
                if (Soloed(i)) ++soloCount_;
        }
    }

    std::uint32_t SoloCount() const { return soloCount_; }

    bool Audible(std::uint32_t bus) const {
        if (Inherits(bus) && engine_.busMuted[bus]) return false;
        return soloCount_ == 0 || OnSoloPath(bus, count_,
            [this](std::uint32_t i) { return parents_[i]; },
            [this](std::uint32_t i) { return Soloed(i); });
    }

    bool Retained(std::uint32_t bus) const {
        return alive_[bus] && engine_.buses.LogicRefMatches({bus, generations_[bus]});
    }

    std::uint32_t ClaimedChange() const {
        for (std::uint32_t i = 0; i < count_; ++i) {
            if (Retained(i) && engine_.busTargets.ForeignClaim(i, harken::kBusTargetBusVolume) &&
                Audible(i) != harken::detail::BusEffectivelyAudible(engine_, i)) return i;
        }
        return harken::kInvalidBusIndex;
    }

    // A change in audibility affects the wire gain only. Preserve any
    // projected authored/binding value and never rewrite a sibling's base.
    void Stamp(harken::Engine& engine, std::uint32_t plan) const {
        auto* apply = engine.topologyPlans.BusVolumeApplyData(plan);
        auto* mix = engine.topologyPlans.PreparedBusVolumeDbData(plan);
        auto* ramp = engine.topologyPlans.PreparedBusVolumeRampMsData(plan);
        for (std::uint32_t i = 0; i < count_; ++i) {
            if (!alive_[i]) continue;
            const bool audible = Audible(i);
            if ((apply[i] & harken::kApplyBusVolume) == 0) {
                const bool before = !Retained(i) || harken::detail::BusEffectivelyAudible(engine_, i);
                if (before == audible) continue;
                apply[i] |= harken::kApplyBusVolume;
                if (audible) mix[i] = engine_.busTargets.Reduce(i, harken::kBusTargetBusVolume);
                ramp[i] = 0;
            }
            if (!audible) mix[i] = kBusMuteFloorDb;
        }
    }

private:
    bool Inherits(std::uint32_t i) const {
        return (!neutral_ || !neutral_[i]) && Retained(i);
    }
    bool Soloed(std::uint32_t i) const {
        return Inherits(i) && engine_.busSoloed[i];
    }

    const harken::Engine& engine_;
    std::uint32_t count_;
    const std::uint8_t* alive_;
    const std::uint32_t* generations_;
    const std::uint32_t* parents_;
    const std::uint8_t* neutral_;
    std::uint32_t soloCount_ = 0;
};

} // namespace harken_api
