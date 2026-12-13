#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"

namespace harken_api {

// The combined bus graph of {live engine state + this pack's buses and
// sends}, on provisional dense indices: existing buses keep theirs, pack
// bus i sits at busCount() + i. Only the SHAPE matters here (staging
// cycle and control-loop checks); apply re-resolves real indices and the
// plan republish re-sorts real state.
struct CombinedBusGraph {
    const harken::Engine* engine = nullptr;
    const harken::PackLogicImage* image = nullptr;
    std::uint32_t existing = 0;
    std::uint32_t total = 0;
    // Replace-staging overrides: when addSends is non-null it supplies
    // the prospective edges INSTEAD of image->busSends, and removeSends
    // names live edges the revision deletes (skipped from the existing
    // adjacency). The load path leaves both null. Kept buses resolve to
    // their live dense index through IndexOf's live-first order, so the
    // provisional slots their image entries occupy are isolated source
    // nodes that never affect reachability or acyclicity.
    const std::vector<harken::PackBusSendEntry>* addSends = nullptr;
    const std::vector<harken::PackBusSendEntry>* removeSends = nullptr;
    VnPackHandle replaceDynamicRouteOwner = 0;

    std::uint32_t IndexOf(VnBusId id) const {
        const std::uint32_t live = engine->buses.FindIndex(id);
        if (live != harken::kInvalidBusIndex) {
            return live;
        }
        for (std::size_t i = 0; i < image->buses.size(); ++i) {
            if (image->buses[i].busId == id) {
                return existing + static_cast<std::uint32_t>(i);
            }
        }
        return harken::kInvalidBusIndex;
    }

    // Parent of a combined node (itself for the master).
    std::uint32_t ParentOf(std::uint32_t node) const {
        if (node < existing) {
            return engine->buses.ParentOf(node);
        }
        return IndexOf(image->buses[node - existing].parentBusId);
    }

    template <typename Fn>
    void ForEachSendTarget(std::uint32_t from, Fn&& fn) const {
        if (from < existing) {
            for (const auto& edge : engine->busSends.From(from)) {
                const auto to = edge.target;
                if (removeSends != nullptr) {
                    bool removed = false;
                    for (const harken::PackBusSendEntry& gone : *removeSends) {
                        if (IndexOf(gone.fromBusId) == from &&
                            IndexOf(gone.toBusId) == to) {
                            removed = true;
                            break;
                        }
                    }
                    if (removed) {
                        continue;
                    }
                }
                fn(to);
            }
            engine->dynamicRoutes.ForEachDefinition(
                [&](const harken::DynamicRouteDefinition& route) {
                    if (replaceDynamicRouteOwner != 0 &&
                        route.ownerCookie == replaceDynamicRouteOwner) {
                        return;
                    }
                    if (route.sourceKind == VN_DYNAMIC_SOURCE_BUS &&
                        route.sourceIndex == from) {
                        fn(route.targetBusIndex);
                    }
                });
        }
        const std::vector<harken::PackBusSendEntry>& prospective =
            addSends != nullptr ? *addSends : image->busSends;
        for (const harken::PackBusSendEntry& send : prospective) {
            const std::uint32_t f = IndexOf(send.fromBusId);
            if (f == from) {
                const std::uint32_t to = IndexOf(send.toBusId);
                if (to != harken::kInvalidBusIndex) {
                    fn(to);
                }
            }
        }
        for (const harken::PackEffectDynamicRouteEntry& route :
             image->dynamicRoutes) {
            const std::uint32_t source = IndexOf(route.sourceId);
            if (source == from) {
                const std::uint32_t target =
                    IndexOf(route.targetBusId);
                if (target != harken::kInvalidBusIndex) {
                    fn(target);
                }
            }
        }
    }
};

} // namespace harken_api
