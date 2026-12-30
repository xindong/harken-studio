#include "harken/core/VoiceManager.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

namespace harken {

namespace {

double OrderedAudibility(double value) {
    return std::isfinite(value)
               ? value
               : -(std::numeric_limits<double>::infinity)();
}

} // namespace

// A stable key remains comparable when a later collection omits candidates
// held by other claims. Fold the sign of a finite IEEE-754 value to sort
// negative and positive dB together, with the two zeroes tied as in Decide.
std::uint64_t VoiceManager::PressureOrder(const LiveCandidate& candidate,
                                          std::uint32_t policy) noexcept {
    if (policy != 1) return candidate.startOrder;
    const double db = candidate.audibilityDb;
    const auto bits = std::bit_cast<std::uint64_t>(db == 0.0 ? 0.0 : db);
    constexpr auto sign = std::uint64_t{1} << 63;
    return bits & sign ? ~bits : bits ^ sign;
}

VoiceManager::VoiceManager(std::uint32_t renderCapacity, std::uint32_t logicalCapacity,
                           std::uint32_t initialRender)
    : m_virtualCapacity(logicalCapacity - std::min(renderCapacity, logicalCapacity)) {
    if (!m_claims.Reserve(logicalCapacity) || !m_candidates.Reserve(logicalCapacity) ||
        !m_requests.Reserve(logicalCapacity) ||
        !PrepareRenderSlots(std::min(initialRender, renderCapacity)))
        throw detail::LogicPreparationFailure{};
}

bool VoiceManager::PrepareRenderSlots(std::uint32_t count) noexcept {
    return m_claims.ConstructThrough(count) && m_candidates.ConstructThrough(count) &&
        m_requests.ConstructThrough(count + std::min(m_virtualCapacity, m_requests.Capacity() - count));
}

VoiceManager::Decision VoiceManager::Decide(
    const RenderRequest& request, bool parkingEnabled,
    bool virtualCapacityAvailable, double parkThresholdDb,
    std::uint32_t stealPolicy, const FreeRender& freeRender,
    const LiveCandidate* candidates, std::uint32_t candidateCount) const {
    Decision decision;
    const bool finiteRequest = std::isfinite(request.audibilityDb);
    if (request.kind != RequestKind::ParkedReturn && request.kind != RequestKind::Rebalance &&
        request.residency == Residency::ApproximateParkingAllowed &&
        parkingEnabled && virtualCapacityAvailable && finiteRequest &&
        request.audibilityDb < parkThresholdDb) {
        decision.kind = DecisionKind::DirectVirtual;
        return decision;
    }
    if (freeRender.available) {
        decision.kind = DecisionKind::UseFreeRender;
        decision.renderSlot = freeRender.slot;
        decision.renderGeneration = freeRender.generation;
        return decision;
    }
    if (!finiteRequest || stealPolicy == 0 || candidates == nullptr) {
        return decision;
    }

    const bool residentRequest = request.kind == RequestKind::PlayableStart ||
        request.kind == RequestKind::Rebalance;
    const auto mayYield = [=](const LiveCandidate& voice) {
        return voice.canYield || (residentRequest && voice.directTransfer);
    };
    const LiveCandidate* victim = nullptr;
    for (std::uint32_t i = 0; i < candidateCount; ++i) {
        const LiveCandidate& candidate = candidates[i];
        if (candidate.renderHandle == 0 ||
            candidate.protection == Protection::Protected ||
            candidate.priority > request.priority ||
            !std::isfinite(candidate.audibilityDb)) {
            continue;
        }
        // Raw-to-raw reservations reuse a source row. Other requests can
        // keep the source identity and hand off just its rendering budget.
        if (residentRequest && !candidate.internal && !candidate.directTransfer &&
            !candidate.directReplace) continue;
        if (!request.canWaitForFade && !(parkingEnabled && mayYield(candidate))) continue;
        // A returning pressure victim must win on its merits. In particular,
        // "oldest" cannot make two equal voices trade places on every update.
        if (request.kind == RequestKind::Rebalance &&
            (!mayYield(candidate) ||
             (candidate.priority == request.priority &&
              (stealPolicy != 1 || candidate.audibilityDb >= request.audibilityDb)))) {
            continue;
        }
        if (mayYield(candidate) && parkingEnabled && !virtualCapacityAvailable) continue;
        if (victim == nullptr) {
            victim = &candidate;
            continue;
        }
        if (request.kind == RequestKind::Rebalance && candidate.priority != victim->priority) {
            if (candidate.priority < victim->priority) victim = &candidate;
            continue;
        }
        const auto a = PressureOrder(candidate, stealPolicy);
        const auto b = PressureOrder(*victim, stealPolicy);
        if (a < b || (a == b && static_cast<std::uint32_t>(candidate.renderHandle) <
                               static_cast<std::uint32_t>(victim->renderHandle))) victim = &candidate;
    }
    if (victim != nullptr) {
        decision.kind = mayYield(*victim) && parkingEnabled && virtualCapacityAvailable
            ? DecisionKind::YieldRender
            : residentRequest || victim->internal ? DecisionKind::ReplaceRender : DecisionKind::Steal;
        decision.victimRenderHandle = victim->renderHandle;
    }
    return decision;
}

bool VoiceManager::RequestBefore(const RenderRequest& lhs,
                                 const RenderRequest& rhs) {
    if (lhs.priority != rhs.priority) {
        return lhs.priority > rhs.priority;
    }
    const double lhsAudibility = OrderedAudibility(lhs.audibilityDb);
    const double rhsAudibility = OrderedAudibility(rhs.audibilityDb);
    if (lhsAudibility != rhsAudibility) {
        return lhsAudibility > rhsAudibility;
    }
    return lhs.publicHandle < rhs.publicHandle;
}

bool VoiceManager::ParkCandidateBefore(const LiveCandidate& lhs,
                                       const LiveCandidate& rhs) {
    if (lhs.priority != rhs.priority) {
        return lhs.priority < rhs.priority;
    }
    const double lhsAudibility = OrderedAudibility(lhs.audibilityDb);
    const double rhsAudibility = OrderedAudibility(rhs.audibilityDb);
    if (lhsAudibility != rhsAudibility) {
        return lhsAudibility < rhsAudibility;
    }
    return static_cast<std::uint32_t>(lhs.renderHandle) <
           static_cast<std::uint32_t>(rhs.renderHandle);
}

void VoiceManager::ClearRequests() {
    m_requestCount = 0;
}

bool VoiceManager::AddRequest(const RenderRequest& request) {
    if (m_requestCount == m_requests.size()) {
        return false;
    }
    m_requests[m_requestCount++] = request;
    return true;
}

void VoiceManager::SortRequests() {
    std::sort(m_requests.begin(), m_requests.begin() + m_requestCount, RequestBefore);
}

void VoiceManager::ClearCandidates() {
    collected_ = false;
    m_candidateCount = 0;
}

bool VoiceManager::AddCandidate(const LiveCandidate& candidate) {
    if (m_candidateCount == m_candidates.size()) {
        return false;
    }
    m_candidates[m_candidateCount++] = candidate;
    return true;
}

void VoiceManager::ProtectCandidate(VnVoiceHandle source) noexcept {
    for (std::uint32_t i = 0; i < m_candidateCount; ++i) {
        if (m_candidates[i].renderHandle == source) {
            m_candidates[i].protection = Protection::Protected;
            return;
        }
    }
}

void VoiceManager::SortParkCandidates() {
    std::sort(m_candidates.begin(), m_candidates.begin() + m_candidateCount, ParkCandidateBefore);
}

bool VoiceManager::PublishClaim(VnVoiceHandle victimRenderHandle,
                                VnVoiceHandle publicClaimant) {
    if (victimRenderHandle == 0 || publicClaimant == 0) {
        return false;
    }
    const std::uint32_t slot =
        static_cast<std::uint32_t>(victimRenderHandle);
    if (slot >= m_claims.size() || m_claims[slot].active) {
        return false;
    }
    for (const Claim& claim : m_claims) {
        if (claim.active && claim.publicClaimant == publicClaimant) {
            return false;
        }
    }
    Claim& claim = m_claims[slot];
    claim.active = true;
    claim.victimRenderHandle = victimRenderHandle;
    claim.publicClaimant = publicClaimant;
    return true;
}

bool VoiceManager::ClaimFor(
    VnVoiceHandle publicClaimant,
    VnVoiceHandle* outVictimRenderHandle) const {
    for (const Claim& claim : m_claims) {
        if (claim.active && claim.publicClaimant == publicClaimant) {
            if (outVictimRenderHandle != nullptr) {
                *outVictimRenderHandle = claim.victimRenderHandle;
            }
            return true;
        }
    }
    return false;
}

bool VoiceManager::IsSlotClaimed(std::uint32_t renderSlot) const {
    return renderSlot < m_claims.size() && m_claims[renderSlot].active;
}

bool VoiceManager::IsClaimReady(VnVoiceHandle publicClaimant,
                                std::uint32_t freeGeneration,
                                bool victimStillLive) const {
    VnVoiceHandle victim = 0;
    return !victimStillLive && ClaimFor(publicClaimant, &victim) &&
           freeGeneration == SuccessorGeneration(victim);
}

void VoiceManager::ReleaseClaim(VnVoiceHandle publicClaimant) {
    for (Claim& claim : m_claims) {
        if (claim.active && claim.publicClaimant == publicClaimant) {
            claim = Claim{};
            return;
        }
    }
}

std::uint32_t VoiceManager::SuccessorGeneration(
    VnVoiceHandle renderHandle) {
    std::uint32_t next = static_cast<std::uint32_t>(renderHandle >> 32) + 1u;
    return next == 0 ? 1u : next;
}

} // namespace harken
