#pragma once

#include "MusicRuntime.h"

#include <algorithm>

namespace harken_api::music_log {
using namespace harken::music;
using Session = harken::EngineMusicSession;
using Tree = harken::EngineMusicTree;

// The development consumer reads value snapshots. It never holds a pointer
// to a mutable plan, playback lease or render-thread operation.
enum class Event { Prepared, Started, Synced, Complete, Cancelled, Waiting, Failed, Fade };
enum class Cause : U32 { Plan = 0, Stop = 16, Seek, MediaFailure };

#if HARKEN_ENGINE_DEV
static_assert(static_cast<U32>(Event::Fade) == VN_MUSIC_TRANSITION_FADE);
static_assert(static_cast<U32>(Cause::Seek) == VN_MUSIC_REASON_SOUGHT);
static_assert(static_cast<U32>(Reason::HardEnd) == VN_MUSIC_REASON_HARD_END);
static_assert(static_cast<U32>(ExitAt::ExitPoint) == VN_MUSIC_EXIT_EXIT_POINT);
static_assert(static_cast<U32>(EnterAt::SamePosition) == VN_MUSIC_ENTER_SAME_POSITION);

inline Id Object(const TreePlan& plan, InstanceId id, const RuleHandle& rule, Endpoint end) noexcept {
    if (id) {
        for (const auto& i : plan.instances) if (i.id == id) return i.ref.stableId;
    }
    if (end.kind == EndpointKind::Child && rule.owner && rule.program) {
        if (const auto* child = FindChild(*rule.program, *rule.owner, end.childOrdinal))
            return child->target.stableId;
    }
    return {};
}
#endif

inline void Record(Session& session, const Tree& tree, const TreePlan& plan, const Change& c,
                   Event event, U64 observed, Cause cause = Cause::Plan, VnResult result = VN_OK,
                   const Need* failed = nullptr, U64 started = forever) noexcept {
#if HARKEN_ENGINE_DEV
    auto& log = session.journal;
    if (log.records.empty() || log.last == forever) return;
    // A transition is no longer pending at Sync, even if its source tail
    // is still playing or it had no source to send an End receipt.
    if (event == Event::Cancelled && (c.actualSync != forever || tree.failedAttempt == c.attempt)) return;
    MusicAudioReceipt applied{};
    for (const auto& op : tree.operations) {
        if (op->attempt != c.attempt || op->purpose != harken::EngineMusicPurpose::Transition) continue;
        applied = op->audio.Receipt();
        break;
    }
    // Stop or Seek can reach the journal before the next control pass
    // acknowledges a Sync already published by the audio thread.
    if (event == Event::Cancelled && applied.synced != forever) return;
    auto& r = log.records[log.last % log.records.size()];
    r = {};
    r.structSize = sizeof(r);
    r.sequence = ++log.last;
    // A rolling source can still be finding its exit. There is no target
    // schedule yet and no evidence of a late media read.
    const bool awaitingExit = event == Event::Prepared && !c.target && c.sync == forever &&
        c.lock == forever && c.firstExecution == forever;
    r.stage = static_cast<U32>(awaitingExit ? Event::Waiting : event);
    const auto& id = plan.origin.identity;
    r.firing = id.firing;
    r.executionOrdinal = id.executionOrdinal;
    r.root = id.root;
    r.transportGeneration = id.transport;
    r.ownerInstance = c.attempt.op.owner;
    r.transition = c.attempt.op.sequence;
    r.attempt = c.attempt.attempt;
    r.contentRevision = c.attempt.contentRevision;
    r.ruleRevision = c.attempt.ruleRevision;
    r.ownerId = Object(plan, r.ownerInstance, {}, {});
    r.sourceId = Object(plan, c.source, c.rule, c.from);
    r.targetId = Object(plan, c.target, c.rule, c.to);
    r.sourceInstance = c.source;
    r.targetInstance = c.target;
    r.sourceOrdinal = c.from.childOrdinal;
    r.targetOrdinal = c.to.childOrdinal;
    r.ruleOrdinal = c.rule.ordinal;
    r.requestedExit = static_cast<U32>(c.requestedExit);
    r.actualExit = static_cast<U32>(c.actualExit);
    r.requestedEnter = static_cast<U32>(c.requestedEnter);
    r.actualEnter = static_cast<U32>(c.actualEnter);
    r.exitReason = static_cast<U32>(c.exitReason);
    r.enterReason = static_cast<U32>(c.enterReason);
    r.timingReason = cause == Cause::Plan ? static_cast<U32>(c.timingReason) : static_cast<U32>(cause);
    if (event == Event::Waiting) r.timingReason = VN_MUSIC_REASON_LATE_MEDIA;
    if (event == Event::Cancelled && r.timingReason == VN_MUSIC_REASON_NONE)
        r.timingReason = VN_MUSIC_REASON_SUPERSEDED;
    r.result = result;
    const auto toMix = [&](U64 logical) { return tree.transport.ToMixFrame(logical); };
    const auto stamp = [&](U64 known, U64 logical) { return known == forever ? toMix(logical) : known; };
    r.receivedFrame = stamp(c.physical.received, c.received);
    r.dueFrame = stamp(c.physical.due, c.due);
    r.decisionFrame = stamp(c.physical.decided, c.decided);
    r.immutableThroughExclusive = stamp(c.physical.immutable, c.immutableThroughExclusive);
    r.firstExecutionFrame = toMix(c.firstExecution);
    r.lockFrame = toMix(c.lock);
    r.syncFrame = toMix(c.sync);
    r.sourceEndFrame = toMix(c.sourceEnd);
    r.hardEndFrame = toMix(c.hardEnd);
    r.actualFadeFrame = applied.sourceApplied;
    r.actualStartFrame = applied.targetStarted;
    r.actualSyncFrame = applied.synced;
    r.observedFrame = observed;
    r.beforeEntry = c.targetPosition < 0;
    const auto position = static_cast<U64>(c.targetPosition);
    r.targetPositionFrame = r.beforeEntry ? U64{0} - position : position;
    if (event == Event::Started) r.actualStartFrame = observed;
    if (event == Event::Synced) r.actualSyncFrame = observed;
    if (event == Event::Fade) r.actualFadeFrame = observed;
    if (failed) {
        // An operation can cover a whole Track. Identify the physical leaf
        // which actually missed its deadline, even after the Sync is retired.
        r.targetId = failed->leaf.sound;
        r.targetInstance = failed->instance;
        r.actualStartFrame = started;
    }
#endif
}

inline void LeafFailure(Session& session, Tree& tree, const TreePlan& plan, const Need& need,
                        U64 frame, VnResult result, Cause cause, U64 started = forever) noexcept {
#if HARKEN_ENGINE_DEV
    if (tree.failed || tree.failureAt != forever) tree.failedAttempt = need.attempt;
    for (const auto& change : plan.changes) {
        if (change.attempt != need.attempt || change.stage == ChangeStage::Cancelled) continue;
        Record(session, tree, plan, change, Event::Failed, frame, cause, result, &need, started);
        return;
    }
    Change leaf{};
    leaf.attempt = need.attempt;
    leaf.target = need.instance;
    leaf.firstExecution = leaf.lock = leaf.sync = need.required.first;
    leaf.hardEnd = need.required.last;
    Record(session, tree, plan, leaf, Event::Failed, frame, cause, result, &need, started);
#endif
}

inline void Adopted(Session& session, const Tree& tree, const TreePlan& next, U64 frame,
                    const TreePlan* previous = nullptr, RowsView<Attempt> refused = {}) noexcept {
#if HARKEN_ENGINE_DEV
    const auto failed = [&](const Attempt& attempt) {
        return std::find(refused.begin(), refused.end(), attempt) != refused.end();
    };
    const auto find = [](const TreePlan& plan, const Attempt& a) -> const Change* {
        for (const auto& change : plan.changes) if (change.attempt == a) return &change;
        return nullptr;
    };
    if (previous) for (const auto& old : previous->changes) {
        if (old.stage != ChangeStage::Prepared || failed(old.attempt) || find(next, old.attempt)) continue;
        Record(session, tree, *previous, old, Event::Cancelled, frame);
    }
    for (const auto& change : next.changes) {
        if (change.stage == ChangeStage::Cancelled && failed(change.attempt)) continue;
        const auto* old = previous ? find(*previous, change.attempt) : nullptr;
        if (old && old->stage == change.stage && old->sync == change.sync &&
            old->lock == change.lock && old->firstExecution == change.firstExecution) continue;
        Record(session, tree, next, change, static_cast<Event>(change.stage), frame);
    }
#endif
}

inline void OperationFailure(harken::Engine& engine, Tree& tree, const Attempt& attempt,
                             const MusicAudioReceipt& receipt) noexcept {
#if HARKEN_ENGINE_DEV
    // Stop can invalidate the target voice between service passes. Only
    // classify a rejected start here. Leaf faults are reported separately.
    harken::ActionFiringSnapshot firing{};
    if (receipt.invalidated == receipt.faultFrame &&
        engine.actionFirings.Capture(tree.plan.origin.identity.firing, &firing) &&
        (firing.state == harken::ActionFiringState::Stopping ||
         firing.outcome == harken::ActionFiringOutcome::Cancelled)) return;
    tree.failedAttempt = attempt;
    const auto it = std::find_if(tree.plan.changes.begin(), tree.plan.changes.end(),
        [&](const auto& change) { return change.attempt == attempt; });
    Change fallback{};
    fallback.attempt = attempt;
    Record(*engine.musicSession, tree, tree.plan, it == tree.plan.changes.end() ? fallback : *it,
           Event::Failed, receipt.faultFrame,
           receipt.fault == MusicAudioFault::Deadline ? Cause::Plan : Cause::MediaFailure, receipt.Result());
#endif
}

inline void End(Session& session, const Tree& tree, U64 frame, Cause cause, bool reachedSeekCut = false) noexcept {
#if HARKEN_ENGINE_DEV
    for (const auto& change : tree.plan.changes) {
        if (change.stage == ChangeStage::Complete || change.stage == ChangeStage::Cancelled) continue;
        // The old tree can still reach Sync before a future Seek cut. Let
        // its last receipts settle before deciding which changes it lost.
        const bool beforeCut = cause == Cause::Seek && tree.replacedAt &&
            tree.transport.ToMixFrame(change.sync) < tree.replacedAt;
        if (beforeCut != reachedSeekCut) continue;
        Record(session, tree, tree.plan, change, Event::Cancelled, frame, cause);
    }
    if (reachedSeekCut) return;
    for (const auto& change : tree.waiting) {
        const auto& plan = tree.proposal ? tree.proposal->plan : tree.plan;
        Record(session, tree, plan, change, Event::Cancelled, frame, cause);
    }
#endif
}

inline void Applied(Session& session, const Tree& tree, const harken::music::Event& e, U64 frame) noexcept {
#if HARKEN_ENGINE_DEV
    for (const auto& c : tree.plan.changes) {
        if (e.attempt != c.attempt || c.stage == ChangeStage::Cancelled) continue;
        if (e.kind == EventKind::Sync && e.instance == c.attempt.op.owner)
            Record(session, tree, tree.plan, c, Event::Synced, frame);
        else if (e.kind == EventKind::Fade && e.frame == c.firstExecution)
            Record(session, tree, tree.plan, c, Event::Fade, frame);
        else if (e.kind == EventKind::Start && !e.leaf && e.instance == c.target)
            Record(session, tree, tree.plan, c, Event::Started, frame);
        else if (e.kind == EventKind::End && e.instance == c.source)
            Record(session, tree, tree.plan, c, Event::Complete, frame);
    }
#endif
}
} // namespace harken_api::music_log
