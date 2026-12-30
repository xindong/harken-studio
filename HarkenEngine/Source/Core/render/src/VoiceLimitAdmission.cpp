#include "harken/render/VoicePool.h"
#include "harken/render/VoiceTimelineEligibility.h"

#include <algorithm>

namespace harken {
namespace {

// For a Queue's known finite leaf use the same per-generation clock as
// its handoff proof. A stalled, stale or unpredictable source contributes
// no credit. The logical end and the end of an insert tail are distinct.
std::uint32_t KnownEnd(const VoiceRenderContext& voice, std::uint64_t block,
                       std::uint32_t frames) noexcept {
    const auto total = voice.authoredVoice.predictedFrames;
    if (!total || !voice.completionProgress || voice.musicView.Valid()) return UINT32_MAX;
    CompletionProgressSnapshot snapshot{};
    if (!CaptureCompletionProgressExact(*voice.completionProgress, voice.completionOccurrence,
            voice.completionRenderGeneration, &snapshot) ||
        snapshot.completedThroughBlockSequence != block || snapshot.progressExhausted ||
        snapshot.playbackFactsRevision != voice.playbackFactsRevision ||
        snapshot.logicalOutputFramesProduced >= total) return UINT32_MAX;
    const auto left = total - snapshot.logicalOutputFramesProduced;
    return left < frames ? static_cast<std::uint32_t>(left) : UINT32_MAX;
}

// Only proved exits are observable before the fold. Decoder EOF and the
// start of a DSP tail are observed on the next block at the latest.
std::uint32_t RetirementOffset(const VoiceRenderContext& voice, std::uint64_t begin,
                               std::uint32_t frames) noexcept {
    if (voice.phase != SourcePhase::Active || voice.fading || voice.authoredRootStopApplied)
        return 0;
    const auto& span = voice.timelineEvents;
    auto frame = std::min(voice.authoredSourceDeadlineFrame, voice.authoredRootStopFrame);
    if (voice.timelineStopPending) frame = std::min(frame, voice.timelineStopFrame);
    for (std::uint32_t i = 0; i < span.eventCount; ++i) {
        const auto& event = span.events[i];
        if (event.offset >= frames || !TimelineEventGuardEligible(span, i)) continue;
        if (event.Kind() == TimelineEventKind::Stop ||
            (event.Kind() == TimelineEventKind::Envelope && event.authoredFadeOutCandidate &&
             event.envelopeDirection == TimelineEnvelopeDirection::FadeOut))
            frame = std::min(frame, begin + event.offset);
    }
    if (voice.musicView.Valid()) {
        auto first = begin;
        auto end = begin + frames;
        bool terminal = false;
        voice.musicView.Window(first, end, terminal);
        if (terminal) frame = std::min(frame, end);
    }
    return frame >= begin + frames ? UINT32_MAX :
        static_cast<std::uint32_t>(frame <= begin ? 0 : frame - begin);
}

} // namespace

void VoicePool::PlanVoiceLimits(std::uint32_t frames, std::uint64_t block) noexcept {
    m_limits.Reset();
    m_plannedOccupied = 0;
    const auto begin = block * frames;
    bool hasStart = false;
    for (std::uint32_t i = 0; i < m_slots.size(); ++i) {
        auto& slot = m_slots[i];
        if (!IsAudioRenderingState(slot.state.load(std::memory_order_relaxed))) continue;
        auto& voice = slot.render;
        auto& identity = voice.authoredVoice;
        const auto instance = (std::uint64_t{slot.generation.load(std::memory_order_relaxed)} << 32) | i;
        if (slot.clockOnly.load(std::memory_order_relaxed)) continue;
        if (!Managed()) voice.plannedRender = true;
        if (IsNull(identity.sound) || identity.retired || identity.order) {
            // A returning member shares its requested seat with the current
            // owner. Count that seat once even when both have a hard-limit row.
            const bool sharedReturn = voice.dynamicVoice && voice.plannedSeat != UINT32_MAX &&
                m_renderSeats[voice.plannedSeat].plan.old;
            if (!voice.virtualized || (voice.plannedRender && !sharedReturn) ||
                (voice.elapsedVirtual && !voice.dynamicVoice)) ++m_plannedOccupied;
            if (IsNull(identity.sound) || identity.retired) continue;
            voice.musicView = m_music.View(instance);
            const auto exit = RetirementOffset(voice, begin, frames);
            if (exit == 0) {
                identity.retired = true;
                continue;
            }
            if (NeedsRenderPreflight()) {
                const auto known = KnownEnd(voice, block, frames);
                VoiceLimits::Row row{&voice, instance, 0, std::min(exit, known), voice.plannedSeat};
                row.releasesRender = known != UINT32_MAX && known < exit && !voice.virtualized &&
                    voice.plannedRender && CanEndWithoutTail(voice);
                if (row.releasesRender) {
                    m_yieldBudget.hasExits = true;
                    for (auto& seat : m_renderSeats) {
                        if (seat.plan.old == &voice) {
                            row.releasesRender = false;
                            break;
                        }
                        if (seat.current.load(std::memory_order_relaxed) == instance)
                            row.renderReturn = &seat.plan.renderReturn;
                    }
                }
                m_limits.Append(row);
            }
            if (exit != UINT32_MAX) identity.retired = true;
            continue;
        }

        // A quiet-born source never joined any pool. A prepared stream
        // return becomes eligible only after its cursor proof succeeded.
        const bool transfer = voice.plannedSeat != UINT32_MAX;
        // A pending owner may need to move to an earlier origin after a
        // cancellation. Only audio-owned, exact-generation holds participate.
        RenderSeat* origin = nullptr;
        bool vacated = false;
        if (voice.yieldSource) {
            auto& seat = m_renderSeats[voice.yieldSeat];
            const auto& owner = m_slots[static_cast<std::uint32_t>(voice.yieldSource)];
            vacated = !IsAlive(voice.yieldSource) || owner.clockOnly.load(std::memory_order_acquire);
            if (!vacated && seat.heldFor.load(std::memory_order_acquire) == instance &&
                seat.current.load(std::memory_order_acquire) == voice.yieldSource &&
                seat.requested.load(std::memory_order_acquire) == voice.yieldSource) origin = &seat;
        }
        // A live incumbent already accounts for its seat. If it retires
        // early, the funded start still owns the vacancy. An unfunded
        // provisional row must never reserve one by itself.
        const bool gated = voice.timelineGated && voice.phase == SourcePhase::Active &&
            !voice.authoredRootStopApplied;
        const bool vacantClaim = gated && vacated && voice.startSeat == VoiceStartSeat::Provisional;
        if (vacantClaim) {
            // Keep only the original rank and handle on the claimant's
            // private row. Never read or write a reused incumbent seat.
            voice.yieldSeat = slot.renderSeat.load(std::memory_order_relaxed);
            origin = &m_renderSeats[voice.yieldSeat];
        }
        const bool reserved = gated && voice.startSeat == VoiceStartSeat::Granted;
        const bool waiting = gated && voice.startSeat == VoiceStartSeat::Provisional &&
            (!voice.yieldSource || origin);
        const bool ready = voice.plannedRender || (m_limits.Configured() && transfer);
        if (!ready && !reserved && !waiting) {
            if (voice.elapsedVirtual && !voice.dynamicVoice) ++m_plannedOccupied;
            continue;
        }
        voice.musicView = m_music.View(instance);
        const auto offset = ready ? FirstRenderableOffset(voice, frames) : frames;
        const auto exit = RetirementOffset(voice, begin, frames);
        const bool survives = exit > (offset < frames ? offset : 0);
        if (vacantClaim && survives) {
            auto& plan = origin->plan;
            plan.vacated = voice.yieldSource;
            plan.pressureOrder = voice.yieldOrder;
            plan.renderReturn.ended = true;
            m_yieldBudget.hasExits = true;
            ++m_plannedOccupied;
        }
        if (waiting && offset && survives) {
            if (origin && offset >= frames) {
                origin->plan.claimant = instance;
                origin->plan.renderReturn.state = VoiceLimits::RenderReturn::Held;
            }
            voice.pendingStartOffset = offset < frames ? offset : UINT32_MAX;
            // Job generation storage is idle until admission commits.
            m_jobGenerations[m_yieldBudget.waiting++] = i;
        }
        if (offset >= frames) {
            if ((!ready && voice.elapsedVirtual && !voice.dynamicVoice) || (reserved && exit)) ++m_plannedOccupied;
            if (NeedsRenderPreflight() && voice.timelineGated) voice.plannedRender = false;
            continue;
        }
        if (exit <= offset) continue;
        VoiceLimits::Row row{&voice, instance, offset, exit, voice.plannedSeat};
        if (origin) {
            origin->plan.claimant = instance;
            origin->plan.renderReturn.state = VoiceLimits::RenderReturn::Held;
            row.renderReturn = &origin->plan.renderReturn;
            ++m_yieldBudget.due;
        }
        row.reservesRender = reserved;
        m_limits.Append(row);
        hasStart = true;
    }
    if ((hasStart || m_yieldBudget.due) && m_yieldBudget.waiting > 1) {
        std::sort(m_jobGenerations.begin(), m_jobGenerations.begin() + m_yieldBudget.waiting,
            [this](auto a, auto b) {
                return m_slots[a].render.authoredVoice.expansion < m_slots[b].render.authoredVoice.expansion;
            });
    }
    if (!hasStart) {
        m_limits.Reset();
        return;
    }

    m_limits.Plan([](void* context, const VoiceLimits::Row& row, std::uint32_t pending) noexcept {
        return static_cast<VoicePool*>(context)->CheckVoiceResources(row, pending);
    }, this);

    // Erase vetoed transfers before routing and scratch calculation.
    // Neither the requested/current exchange nor the fade is visible yet.
    for (const auto& row : m_limits.Rows()) {
        const auto vetoed = row.decision == VoiceLimits::Decision::Reject ||
            row.decision == VoiceLimits::Decision::ResourceFailure;
        const auto silentStop = row.stop != UINT32_MAX && row.voice->virtualized &&
            row.decision == VoiceLimits::Decision::Existing;
        if (!vetoed && !silentStop) {
            if (row.stop != UINT32_MAX && row.voice->dynamicVoice && !row.voice->virtualized) {
                const auto exit = m_slots[static_cast<std::uint32_t>(row.instance)].dynamicExitSeat;
                if (exit != UINT32_MAX) {
                    // The victim must render its fade. An existing member's
                    // return can retry this seat after the tail completes.
                    auto& grant = m_renderSeats[exit].plan;
                    if (grant.startGranted && grant.offset < row.stop) continue;
                    if (grant.next) grant.next->plannedRender = false;
                    row.voice->plannedRender = true;
                    grant = {};
                }
            }
            continue;
        }
        row.voice->plannedRender = false;
        if (row.seat != UINT32_MAX) {
            auto& grant = m_renderSeats[row.seat].plan;
            // A later start may already have inherited this denied offer.
            if (grant.next && grant.next != row.voice) continue;
            if (grant.old) grant.old->plannedRender = true;
            // A veto cancels the render operation, not a vacancy that
            // still has to be passed to its next owner on commit.
            grant.request = 0;
            grant.old = grant.next = nullptr;
            grant.offset = UINT32_MAX;
        }
    }
}

// No jobs have been dispatched and no deferred batch can be in flight
// during admission. Reuse the job index buffer to order the manager's
// eligible seats once, only when a start really needs a pressure handoff.
void VoicePool::PreparePressureChoices() noexcept {
    m_pressureCount = m_nextPressureChoice = 0;
    for (std::uint32_t i = 0; i < m_renderSeats.size(); ++i) {
        auto& seat = m_renderSeats[i];
        if (seat.plan.vacated) {
            m_jobSlots[m_pressureCount++] = i;
            continue;
        }
        const auto source = seat.current.load(std::memory_order_acquire);
        if (!source || seat.plan.offset != UINT32_MAX ||
            seat.requested.load(std::memory_order_acquire) != source) continue;
        const auto& slot = m_slots[static_cast<std::uint32_t>(source)];
        if (slot.pressurePermit.load(std::memory_order_acquire) != source) continue;
        const auto hold = seat.heldFor.load(std::memory_order_acquire);
        if (hold && hold != seat.plan.claimant) continue;
        seat.plan.pressureOrder = hold ? seat.heldOrder.load(std::memory_order_relaxed)
                                       : slot.pressureOrder.load(std::memory_order_relaxed);
        m_jobSlots[m_pressureCount++] = i;
    }
    SortPressureOrigins({m_jobSlots.begin(), m_pressureCount}, true);
}

void VoicePool::SortPressureOrigins(std::span<std::uint32_t> choices, bool preserveGrants) noexcept {
    if (choices.size() < 2) return;
    const auto earlier = [this, preserveGrants](auto a, auto b) {
        const auto& x = m_renderSeats[a];
        const auto& y = m_renderSeats[b];
        // Order funded origins by their original manager decisions.
        // Uncharged alternatives are a fallback, ranked by current policy.
        // A failed preparation must not promote one over a reserved seat.
        if (preserveGrants && bool(x.plan.claimant) != bool(y.plan.claimant))
            return x.plan.claimant != 0;
        if (x.plan.pressureOrder != y.plan.pressureOrder)
            return x.plan.pressureOrder < y.plan.pressureOrder;
        return static_cast<std::uint32_t>(x.PressureSource()) <
               static_cast<std::uint32_t>(y.PressureSource());
    };
    if (!std::is_sorted(choices.begin(), choices.end(), earlier))
        std::sort(choices.begin(), choices.end(), earlier);
}

// Once the original incumbent cannot yield, a later reservation is no
// reason to prefer its source over an unclaimed, quieter alternative.
// Rank only live fallbacks. The grant order and vacancies stay intact.
std::span<std::uint32_t> VoicePool::RankLiveAlternatives(std::uint32_t first) noexcept {
    // Each sounding source owns one seat and cannot also be a waiting
    // start. The unused tail of the waiter list therefore fits this view.
    auto* const begin = m_jobGenerations.begin() + m_yieldBudget.waiting;
    auto* end = begin;
    for (auto j = first; j < m_pressureCount; ++j) {
        const auto index = m_jobSlots[j];
        auto& seat = m_renderSeats[index];
        const auto& returned = seat.plan.renderReturn;
        if (seat.plan.yielding || returned.ended || returned.state == VoiceLimits::RenderReturn::Consumed)
            continue;
        const auto source = seat.current.load(std::memory_order_acquire);
        if (!source) continue;
        const auto& slot = m_slots[static_cast<std::uint32_t>(source)];
        if (!IsAudioRenderingState(slot.state.load(std::memory_order_acquire)) ||
            slot.generation.load(std::memory_order_relaxed) != source >> 32) continue;
        const auto& identity = slot.render.authoredVoice;
        if (!IsNull(identity.sound) && !identity.order) continue;
        if (end == m_jobGenerations.end()) return {};
        seat.plan.pressureOrder = slot.pressureOrder.load(std::memory_order_acquire);
        *end++ = index;
    }
    std::span<std::uint32_t> choices{begin, end};
    SortPressureOrigins(choices, false);
    return choices;
}

// A cancelled or denied start can leave a vacancy ahead of a delayed
// request. Honor publication order even when the later row sounds first.
// A waiter moving to that seat returns its pressure credit exactly once.
std::uint32_t VoicePool::ReserveEarlierStarts(const VoiceLimits::Row& row, std::uint32_t spare) noexcept {
    // A free seat can coexist with several returning Queue claims.
    // Count seats awarded at earlier cuts first. Reassigning a claim
    // ahead of the recipient must not give the same vacancy away twice.
    std::uint32_t earlierCount = 0, reserved = 0;
    for (; earlierCount < m_yieldBudget.waiting; ++earlierCount) {
        const auto& earlier = m_slots[m_jobGenerations[earlierCount]].render;
        if (earlier.authoredVoice.expansion >= row.voice->authoredVoice.expansion) break;
        if (earlier.pendingStartOffset > row.offset && earlier.startSeat == VoiceStartSeat::InheritOnCommit)
            ++reserved;
    }

    // ReleaseSurplusExits ordered the remaining claims for this cut.
    // After a veto the next waiter may be backed by a different origin.
    auto origin = m_nextPressureChoice;
    const bool rematch = m_yieldBudget.hasExits && m_pressureCount != UINT32_MAX;
    for (std::uint32_t i = 0; i < earlierCount && reserved < spare; ++i) {
        auto& earlier = m_slots[m_jobGenerations[i]].render;
        if (earlier.pendingStartOffset <= row.offset || earlier.startSeat == VoiceStartSeat::InheritOnCommit)
            continue;
        if (rematch && earlier.mayUseYield) {
            bool backedByExit = false;
            while (origin < m_pressureCount) {
                const auto& plan = m_renderSeats[m_jobSlots[origin++]].plan;
                if (!plan.claimant || plan.yielding ||
                    plan.renderReturn.state == VoiceLimits::RenderReturn::Consumed) continue;
                backedByExit = plan.renderReturn.ended;
                break;
            }
            if (backedByExit) continue;
        } else if (earlier.yieldSource) {
            const auto& returned = m_renderSeats[earlier.yieldSeat].plan.renderReturn;
            if (returned.ended && returned.state == VoiceLimits::RenderReturn::Held) continue;
        }
        ++reserved;
        earlier.startSeat = VoiceStartSeat::InheritOnCommit;
        if (earlier.yieldSource) {
            auto& proof = m_renderSeats[earlier.yieldSeat].plan.renderReturn;
            if (proof.state == VoiceLimits::RenderReturn::Held)
                proof.state = VoiceLimits::RenderReturn::Released;
            ++m_yieldBudget.available;
            // A start due later in this block already contributed to due.
            if (earlier.pendingStartOffset == UINT32_MAX) ++m_yieldBudget.due;
        }
    }
    return reserved;
}

// A veto can leave more charged origins than there are requests. Only
// the first N in manager order would have been charged without that veto.
// Beyond that prefix an actual end is an ordinary vacancy. Reassign it
// in publication order before considering a live handoff.
void VoicePool::ReleaseSurplusExits(const VoiceLimits::Row& row) noexcept {
    if (!m_yieldBudget.hasExits || !m_yieldBudget.due) return;
    if (m_pressureCount == UINT32_MAX) PreparePressureChoices();
    const auto rows = m_limits.Rows();
    std::uint32_t needed = 0;
    const auto needsOrigin = [](const VoiceRenderContext& voice) {
        return voice.mayUseYield && voice.startSeat == VoiceStartSeat::Provisional;
    };
    for (auto* it = &row; it != rows.data() + rows.size(); ++it)
        if (needsOrigin(*it->voice)) ++needed;
    for (std::uint32_t i = 0; i < m_yieldBudget.waiting; ++i) {
        const auto& voice = m_slots[m_jobGenerations[i]].render;
        if (voice.pendingStartOffset == UINT32_MAX && needsOrigin(voice)) ++needed;
    }
    for (std::uint32_t i = m_nextPressureChoice; i < m_pressureCount; ++i) {
        auto& plan = m_renderSeats[m_jobSlots[i]].plan;
        auto& proof = plan.renderReturn;
        if (!plan.claimant || plan.yielding || proof.state == VoiceLimits::RenderReturn::Consumed) continue;
        if (needed) --needed;
        else if (proof.ended) {
            --m_plannedOccupied;
            proof.state = VoiceLimits::RenderReturn::Consumed;
        }
    }
}

// Each granted start reserved one virtual place. It may need a different
// incumbent once the authored victims and their overlapping fades are known.
bool VoicePool::PlanPressureYield(const VoiceLimits::Row& row) noexcept {
    using Return = VoiceLimits::RenderReturn;
    if (!m_yieldBudget.due) return false;
    auto* winner = row.seat == UINT32_MAX ? nullptr : &m_renderSeats[row.seat].plan;
    const bool canYield = row.voice->mayUseYield && winner && winner->next == row.voice &&
        !winner->old && winner->request == row.instance;

    // A veto leaves its budget available. Never spend a future reservation.
    const auto rows = m_limits.Rows();
    auto& budget = m_yieldBudget;
    while (budget.nextRow < rows.size() && &rows[budget.nextRow] <= &row) {
        const auto& offer = rows[budget.nextRow++];
        const auto& claim = *offer.voice;
        if (!claim.authoredVoice.order && claim.yieldSource && claim.startSeat != VoiceStartSeat::InheritOnCommit &&
            m_renderSeats[claim.yieldSeat].plan.claimant == offer.instance) ++budget.available;
    }
    if (!budget.available) return false;
    // Protect earlier deferred starts by publication rank. An unfunded
    // waiter can inherit only a surplus left by an earlier offer.
    const bool funded = row.voice->yieldSource &&
        m_renderSeats[row.voice->yieldSeat].plan.claimant == row.instance;
    auto spare = budget.available;
    std::uint32_t reserved = 0;
    for (std::uint32_t i = 0; i < budget.waiting; ++i) {
        const auto& earlier = m_slots[m_jobGenerations[i]].render;
        if (earlier.authoredVoice.expansion >= row.voice->authoredVoice.expansion) break;
        if (!earlier.mayUseYield || earlier.startSeat == VoiceStartSeat::InheritOnCommit ||
            earlier.pendingStartOffset <= row.offset) continue;
        if (!earlier.yieldSource) {
            if (spare == 1) {
                if (!funded) return false;
                continue;
            }
            --spare;
        }
        ++reserved;
    }
    if (m_pressureCount == UINT32_MAX) PreparePressureChoices();
    bool triedPrimary = false;
    bool ranked = false;
    std::span<std::uint32_t> alternatives;
    for (auto i = m_nextPressureChoice; i < m_pressureCount; ++i) {
        auto& origin = m_renderSeats[m_jobSlots[i]];
        auto& returned = origin.plan.renderReturn;
        if (origin.plan.yielding || returned.state == Return::Consumed ||
            (returned.ended && returned.state == Return::Unclaimed)) {
            if (i == m_nextPressureChoice) ++m_nextPressureChoice;
            continue;
        }
        if (reserved && origin.plan.claimant) {
            --reserved;
            continue;
        }
        if (returned.ended) {
            // A future holder can move to an earlier protected origin.
            // Only a proved vacancy is usable without a live handoff.
            if (returned.state == Return::Held) {
                const auto& holder = m_slots[static_cast<std::uint32_t>(origin.plan.claimant)].render;
                if (holder.pendingStartOffset <= row.offset ||
                    holder.authoredVoice.expansion >= row.voice->authoredVoice.expansion) continue;
            }
            returned.state = Return::Consumed;
            return true;
        }
        if (!canYield) continue;
        // Keep the first grant in publication order. Only a fallback that
        // includes other grants needs a fresh ranking. A later claimant
        // may still be undecided, or may have been vetoed at this cut.
        if (triedPrimary && !ranked && origin.plan.claimant) {
            alternatives = RankLiveAlternatives(i);
            ranked = true;
        }
        triedPrimary = true;
        if (ranked && alternatives.empty()) continue;
        auto& seat = ranked ? m_renderSeats[alternatives.front()] : origin;
        if (ranked) alternatives = alternatives.subspan(1);
        const auto source = seat.current.load(std::memory_order_relaxed);
        auto& slot = m_slots[static_cast<std::uint32_t>(source)];
        if (!IsAudioRenderingState(slot.state.load(std::memory_order_acquire)) ||
            slot.generation.load(std::memory_order_relaxed) != source >> 32 ||
            slot.elapsed.load(std::memory_order_acquire) != Elapsed::Live ||
            slot.clockOnly.load(std::memory_order_relaxed)) continue;
        auto& old = slot.render;
        if (old.phase != SourcePhase::Active || old.fading || old.virtualized ||
            old.authoredVoice.selected || old.authoredVoice.retired || !old.plannedRender) continue;
        VoiceLimits::Row* ending = nullptr;
        if (old.authoredVoice.predictedFrames) {
            for (auto& member : rows)
                if (member.instance == source && member.releasesRender) ending = &member;
            if (ending && ending->end <= row.offset) continue;
        }
        auto permit = source;
        if (!slot.pressurePermit.compare_exchange_strong(permit, UINT64_MAX, std::memory_order_acq_rel))
            continue;
        const auto hold = seat.heldFor.load(std::memory_order_acquire);
        if ((hold && hold != seat.plan.claimant) ||
            seat.requested.load(std::memory_order_acquire) != source) {
            slot.pressurePermit.store(source, std::memory_order_release);
            continue;
        }
        --budget.available;
        seat.plan.yielding = source;
        if (ending) ending->releasesRender = false;
        winner->old = &old;
        winner->offset = row.offset;
        old.plannedRender = row.offset != 0;
        return true;
    }
    return false;
}

void VoicePool::FinishPressureYields(bool commit) noexcept {
    auto unused = m_yieldBudget.due;
    const auto count = m_pressureCount == UINT32_MAX ? 0 : m_pressureCount;
    for (std::uint32_t i = 0; i < count; ++i) {
        auto& seat = m_renderSeats[m_jobSlots[i]];
        const auto source = seat.plan.yielding;
        if (!source) continue;
        if (commit) {
            --unused;
            seat.current.store(0, std::memory_order_release);
            auto expected = source;
            seat.requested.compare_exchange_strong(expected, 0, std::memory_order_acq_rel);
        }
        auto& slot = m_slots[static_cast<std::uint32_t>(source)];
        slot.pressurePermit.store(commit ? 0 : source, std::memory_order_release);
    }
    m_pressureCount = UINT32_MAX;
    if (commit && m_yieldBudget.due) SettlePressureClaims(unused);
    for (std::uint32_t i = 0; i < m_yieldBudget.waiting; ++i) {
        auto& voice = m_slots[m_jobGenerations[i]].render;
        if (voice.startSeat != VoiceStartSeat::InheritOnCommit) continue;
        voice.startSeat = commit ? VoiceStartSeat::Granted : VoiceStartSeat::Provisional;
        if (commit) {
            voice.yieldSource = 0;
            voice.yieldSeat = UINT32_MAX;
        }
    }
}

// A failed start can leave a hole before a whole run of deferred starts.
// Pair the surviving charged origins in manager order with their owners in
// publication order. Transfer each hold directly, with no uncharged window.
void VoicePool::SettlePressureClaims(std::uint32_t unused) noexcept {
    const auto waiting = m_yieldBudget.waiting;
    std::uint32_t count = 0;
    for (auto& seat : m_renderSeats) {
        auto claim = seat.plan.claimant;
        if (!claim) continue;
        if (seat.plan.vacated) {
            if (waiting && seat.plan.renderReturn.state != VoiceLimits::RenderReturn::Consumed)
                m_jobSlots[count++] = static_cast<std::uint32_t>(&seat - m_renderSeats.data());
            continue;
        }
        const auto source = seat.current.load(std::memory_order_acquire);
        if (waiting && !seat.plan.yielding && source &&
            seat.plan.renderReturn.state != VoiceLimits::RenderReturn::Consumed &&
            seat.requested.load(std::memory_order_acquire) == source && IsAlive(source)) {
            seat.plan.pressureOrder = seat.heldOrder.load(std::memory_order_relaxed);
            m_jobSlots[count++] = static_cast<std::uint32_t>(&seat - m_renderSeats.data());
        } else {
            seat.heldFor.compare_exchange_strong(claim, 0, std::memory_order_acq_rel);
        }
    }
    SortPressureOrigins({m_jobSlots.begin(), count}, true);
    std::uint32_t next = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto origin = m_jobSlots[i];
        auto& seat = m_renderSeats[origin];
        auto claim = seat.plan.claimant;
        // Already funded waiters keep their place. Only a genuine surplus
        // may fund an additional waiter, even if an alternate yielded.
        while (next < waiting) {
            const auto& voice = m_slots[m_jobGenerations[next]].render;
            if (voice.pendingStartOffset == UINT32_MAX && voice.mayUseYield &&
                voice.startSeat == VoiceStartSeat::Provisional && (voice.yieldSource || unused)) break;
            ++next;
        }
        VnVoiceHandle successor = 0;
        if (next < waiting) {
            const auto index = m_jobGenerations[next];
            const std::uint64_t generation = m_slots[index].generation.load(std::memory_order_relaxed);
            successor = (generation << 32) | index;
        }
        if (!seat.plan.vacated &&
            !seat.heldFor.compare_exchange_strong(claim, successor, std::memory_order_acq_rel)) continue;
        if (successor) {
            auto& slot = m_slots[m_jobGenerations[next++]];
            auto& voice = slot.render;
            if (!voice.yieldSource) --unused;
            voice.yieldSource = seat.PressureSource();
            voice.yieldOrder = seat.plan.pressureOrder;
            voice.yieldSeat = seat.plan.vacated ? slot.renderSeat.load(std::memory_order_relaxed) : origin;
        }
    }
}

// Skip the permanently spent prefix in admission order. A future, still
// undecided start never lends its seat. No control-side claim changes here.
std::uint32_t VoicePool::FindReleasedDynamicSeat(const VoiceLimits::Row& row) noexcept {
    const auto rows = m_limits.Rows();
    auto& next = m_yieldBudget.nextDynamicOffer;
    for (auto i = next; i < rows.size() && &rows[i] < &row; ++i) {
        const auto& offer = rows[i];
        if (offer.voice->dynamicVoice && offer.seat != UINT32_MAX &&
            (offer.decision == VoiceLimits::Decision::Reject ||
             offer.decision == VoiceLimits::Decision::ResourceFailure)) {
            const auto& plan = m_renderSeats[offer.seat].plan;
            if (plan.next == offer.voice && !plan.terminal && !(plan.old && plan.old->fading)) {
                // A tentative victim can become eligible again if this
                // borrower fails. Keep this offer until a grant consumes it.
                if (plan.old && plan.old->authoredVoice.selected) continue;
                return offer.seat;
            }
        }
        if (next == i) ++next;
    }
    return UINT32_MAX;
}

bool VoicePool::CheckVoiceResources(const VoiceLimits::Row& row, std::uint32_t pendingRender) noexcept {
    if (!NeedsRenderPreflight()) return true;
    // Retire common vacancies before considering this candidate. Its
    // failure cannot roll back the actual end of an unrelated voice.
    m_plannedOccupied -= m_limits.TakeUnclaimedExits();
    ReleaseSurplusExits(row);
    bool handoff = false;
    auto seat = row.seat;
    if (seat != UINT32_MAX) {
        const auto& grant = m_renderSeats[row.seat].plan;
        if (grant.old) {
            // Yield preserves the incumbent's original membership. A
            // selected victim, however, needs its own overlapping fade.
            if (m_limits.Configured() &&
                (grant.terminal || grant.old->authoredVoice.selected || grant.old->fading)) {
                if (!row.voice->dynamicVoice) return false;
                seat = FindReleasedDynamicSeat(row);
                if (seat == UINT32_MAX) return false;
            }
            handoff = m_renderSeats[seat].plan.old != nullptr;
        }
    }
    // A quiet voice owns a return reservation but has no audible tail.
    // Only a successful replacement can consume it. A pressure waiter
    // without a reservation never contributes a spare seat.
    auto occupied = m_plannedOccupied;
    const auto rows = m_limits.Rows();
    for (auto i = row.firstVictim; i != UINT32_MAX; i = rows[i].nextVictim) {
        const auto& victim = rows[i];
        if (victim.decision != VoiceLimits::Decision::Existing) continue;
        if (!victim.voice->virtualized) {
            if (victim.voice->dynamicVoice) {
                const auto exit = m_slots[static_cast<std::uint32_t>(victim.instance)].dynamicExitSeat;
                if (exit != UINT32_MAX) {
                    const auto& plan = m_renderSeats[exit].plan;
                    if (plan.startGranted && plan.offset >= row.offset) return false;
                }
            }
            continue;
        }
        if (victim.voice->dynamicVoice) {
            if (victim.voice->plannedRender && victim.seat != UINT32_MAX &&
                !m_renderSeats[victim.seat].plan.old) --occupied;
        } else if (victim.voice->elapsedVirtual || victim.voice->plannedRender) --occupied;
    }
    if (!handoff) {
        // Do not distribute a quiet victim's seat until this row commits.
        const auto used = m_plannedOccupied + pendingRender;
        if (!row.reservesRender && used < m_renderCapacity)
            pendingRender += ReserveEarlierStarts(row, m_renderCapacity - used);
        if (occupied + pendingRender < m_renderCapacity) ++occupied;
        else if (!PlanPressureYield(row)) return false;
    }
    if (seat != row.seat) {
        auto& origin = m_renderSeats[row.seat];
        auto& target = m_renderSeats[seat].plan;
        auto* incumbent = target.old;
        origin.plan.old->plannedRender = true;
        const auto current = origin.current.load(std::memory_order_relaxed);
        m_slots[static_cast<std::uint32_t>(current)].dynamicExitSeat = UINT32_MAX;
        target = origin.plan;
        origin.plan = {};
        target.old = incumbent;
        if (incumbent) incumbent->plannedRender = target.offset != 0;
    }
    if (handoff && row.voice->dynamicVoice) m_renderSeats[seat].plan.startGranted = true;
    m_plannedOccupied = occupied;
    return true;
}

// A finite Queue item still owns its timing proof until the original
// seam. Keep the existing timeline and fractional source clock, but no
// decoder, stream, DSP work, return request, or physical render seat.
void VoicePool::KeepNominalClock(Slot& slot) noexcept {
    auto& voice = slot.render;
    voice.plannedRender = false;
    voice.waitingForRender = false;
    voice.fading = false;
    voice.virtualized = true;
    voice.elapsedVirtual = false;
    voice.returnFramesLeft = UINT64_MAX;
    if (voice.mediaDecoder) {
        voice.mediaDecoder->Retire();
        voice.mediaDecoder = nullptr;
    }
    if (voice.streamRing) {
        voice.streamRing->Retire();
        voice.streamRing = nullptr;
        voice.streamRingToken = 0;
        slot.streamRingToken.store(0, std::memory_order_release);
        voice.streamPressureWait = true;
    }
    slot.clockOnly.store(true, std::memory_order_release);
}

void VoicePool::CommitVoiceLimits(NotificationQueue& notifications, std::uint64_t block) noexcept {
    FinishPressureYields(true);
    m_limits.Commit(block);
    for (const auto& row : m_limits.Rows()) {
        auto& voice = *row.voice;
        const bool failed = row.decision == VoiceLimits::Decision::ResourceFailure;
        const bool denied = row.decision == VoiceLimits::Decision::Reject;
        if (!denied && !failed && row.stop == UINT32_MAX) continue;
        if (!denied && !failed && voice.dynamicVoice && voice.renderUntil < row.stop) {
            // An earlier grant already ended this source's audible prefix.
            // Its virtual suffix still owns the exact later retirement cut.
            voice.authoredVoice.limited = true;
            voice.authoredSourceDeadlineFrame = std::min(voice.authoredSourceDeadlineFrame,
                block * m_blockFrames + row.stop);
            continue;
        }
        if (!denied && !failed && !voice.virtualized) {
            // The cascade applies the ramp relative to the first rendered
            // frame, not the start of the containing block.
            voice.fading = true;
            voice.fadeTotalFrames = std::max(1u, m_sampleRate / 200u);
            voice.fadeDoneFrames = 0;
            voice.fadeStartOffsetInBlock = row.stop - row.offset;
            voice.authoredVoice.limited = true;
            if (voice.dynamicVoice) {
                auto& slot = m_slots[static_cast<std::uint32_t>(row.instance)];
                slot.dynamic.store(DynamicState::Tail, std::memory_order_release);
                // A prepared return lost its opportunity, not its stream.
                // Re-rank it after cancellation without spending its deadline.
                auto& seat = m_renderSeats[slot.renderSeat.load(std::memory_order_acquire)];
                if (seat.current.load(std::memory_order_relaxed) == row.instance)
                    CancelDynamicRequest(seat, seat.requested.load(std::memory_order_acquire), row.instance);
            }
            continue;
        }
        auto index = static_cast<std::uint32_t>(row.instance);
        auto& slot = m_slots[index];
        if (voice.dynamicVoice && row.seat != UINT32_MAX) {
            // Withdrawing the public request before scratch admission would
            // strand a queued source if the whole render batch rolls back.
            auto& seat = m_renderSeats[row.seat];
            auto requested = row.instance;
            seat.requested.compare_exchange_strong(requested,
                seat.current.load(std::memory_order_relaxed), std::memory_order_acq_rel);
        }
        voice.authoredVoice.limited = !failed;
        if (!failed && voice.authoredVoice.keepClock) {
            KeepNominalClock(slot);
            continue;
        }
        voice.phase = SourcePhase::Done;
        voice.lastResult = {0, SourcePhase::Done};
        voice.stagedSourceTerminal = voice.stagedPlaybackEnd =
            failed ? SourceTerminalKind::Capacity : SourceTerminalKind::Natural;
        voice.stagedSourceTerminalOffset = voice.stagedPlaybackEndOffset =
            denied || failed ? row.offset : row.stop;
        voice.logicalSourceOutputFramesThisBlock = 0;
        voice.starvedThisBlock = false;
        voice.renderUntil = UINT32_MAX;
        m_dynamicRoutes.InvalidateVoiceTap(voice.dynamicSourceIdentity);
        (void)StageCompletionProgress(slot, block, 0);
        PublishSourceTerminal(slot, block);
        HandleVoiceLifecycle(index, slot, voice.lastResult, notifications, block);
    }
    m_limits.Reset();
}

} // namespace harken
