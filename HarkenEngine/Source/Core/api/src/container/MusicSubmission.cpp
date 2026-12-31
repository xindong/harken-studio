#include "MusicPlanService.h"
#include "MusicActionHistory.h"
#include "MusicOperation.h"
#include "MusicJournal.h"
#include "QueueContinuation.h"
#include "../playback/ServicePreparation.h"
#include "../action/ActionAdmissionPlan.h"
#include "../action/ImmediatePlan.h"

#include <algorithm>
#include <tuple>

namespace harken_api {
namespace mu = harken::music;

struct InitialMusicAudio {
    mu::MusicAudioPublication publication;
    std::vector<harken::EngineMusicTree*> trees;
    std::vector<mu::MusicAudioOperation*> pending;
};

namespace {

void Activated(harken::EngineMusicTree& tree) noexcept {
    tree.activated = true;
    tree.selectionsReserved = true;
    for (auto& op : tree.operations) {
        if (op->retired || op->cancelled || op->published) continue;
        if (op->replaces) {
            op->replaces->retired = true;
            op->replaces = nullptr;
        }
        op->published = true;
        for (std::size_t i = 0; i < op->bindings.size(); ++i) {
            if (op->bindings[i].role == mu::MusicVoiceRole::Target) op->members[i]->installed = true;
            if (op->bindings[i].role == mu::MusicVoiceRole::Source || op->desc.hardEndFrame != mu::forever)
                op->members[i]->scheduledExit = true;
        }
    }
}

struct ObservedEvent {
    harken::EngineMusicTree* tree{};
    mu::Event event{};
    mu::U64 mixFrame = 0;
    // None for a silent moment, which never reaches the mixer.
    harken::EngineMusicOperation* operation{};
    std::size_t index = 0;
    // The reservation keeps the order of draws made at the same frame.
    const mu::SelectionTicket* Draw() const noexcept {
        if (event.kind != mu::EventKind::Start || event.leaf) return nullptr;
        for (const auto& ticket : tree->plan.selections)
            if (ticket.instance == event.instance) return &ticket;
        return nullptr;
    }
    auto Order() const noexcept {
        const auto& id = tree->plan.origin.identity;
        const auto* draw = Draw();
        return std::tuple{mixFrame, event.kind, id.commitSequence, id.executionOrdinal, id.root,
            draw ? UINT32_MAX - draw->depth : 0u, draw ? draw->within : 0u,
            event.instance, event.leaf, event.attempt.op.sequence};
    }
};

mu::U64 AppliedFrame(const harken::EngineMusicOperation& op, const mu::Event& event,
    const mu::MusicAudioReceipt& receipt) noexcept {
    if (op.purpose == harken::EngineMusicPurpose::Transition) {
        if (event.kind == mu::EventKind::Sync) return receipt.synced;
        if (event.kind == mu::EventKind::Fade) return receipt.sourceApplied;
    }
    if (event.kind == mu::EventKind::Start && event.leaf) {
        for (std::size_t i = 0; i < op.members.size(); ++i) {
            const auto& member = *op.members[i];
            if (op.bindings[i].role == mu::MusicVoiceRole::Target &&
                member.planned.need.leaf.id == event.leaf)
                return member.receipt.firstRendered.load(std::memory_order_acquire);
        }
        return mu::forever;
    }
    return receipt.targetStarted;
}

void ApplyResetsBefore(mu::SelectionHistory& history, mu::U64 frame, mu::U64 sequence, mu::U32 ordinal) {
    const auto limit = std::tuple{frame, sequence, ordinal};
    auto& pending = history.pendingResets;
    for (std::size_t i = 0; i < pending.size();) {
        const auto reset = pending[i];
        if (std::tie(reset.mixFrame, reset.commitSequence, reset.executionOrdinal) >= limit) break;
        // A waiting receipt on this key must not delay independent scopes.
        if (mu::ApplySelectionReset(reset, history) != VN_OK) ++i;
    }
}

void CollectReceipts(harken::Engine& engine, mu::U64 rendered) {
    auto& session = *engine.musicSession;
    std::vector<ObservedEvent> events;
    for (auto& tree : session.trees) {
        if (!tree->activated || (tree->cancelled && !tree->replacedAt) || tree->failed) continue;
        mu::MusicAudioReceipt firstFault{};
        const harken::EngineMusicOperation* failed = nullptr;
        for (auto& op : tree->operations) {
            if (!op->published || op->cancelled || op->retired) continue;
            const auto receipt = op->audio.Receipt();
            if (receipt.faultFrame < firstFault.faultFrame ||
                (receipt.faultFrame == firstFault.faultFrame && receipt.fault > firstFault.fault)) {
                firstFault = receipt;
                failed = op.get();
            }
            for (std::size_t j = 0; j < op->events.size(); ++j) {
                if (op->acknowledged[j]) continue;
                // Draws are committed in order. Take the quantum being
                // rendered as a whole on a later pass, not in parts.
                const auto at = AppliedFrame(*op, op->events[j], receipt);
                if (at >= rendered || (tree->replacedAt && at >= tree->replacedAt)) continue;
                events.push_back({tree.get(), op->events[j], at, op.get(), j});
            }
        }
        // Nothing sounds at a silent moment. It has passed once the mixer has.
        for (const auto& i : tree->plan.instances) {
            if (!i.silent || i.actualStart != mu::forever || tree->plan.paused) continue;
            const auto at = tree->transport.ToMixFrame(i.window.first);
            if (at >= rendered || (tree->replacedAt && at >= tree->replacedAt)) continue;
            events.push_back({tree.get(), {mu::EventKind::Start, i.attempt, i.id, 0, i.window.first}, at});
        }
        if (!failed) continue;
        tree->Fail(firstFault.Result());
        bool identified = false;
        for (const auto& leaf : tree->leaves) {
            const auto at = leaf->receipt.faultFrame.load(std::memory_order_acquire);
            if (at == mu::forever) continue;
            music_log::LeafFailure(session, *tree, tree->plan, leaf->planned.need, at,
                VN_DEVICE_ERROR, music_log::Cause::MediaFailure, leaf->receipt.firstRendered.load(std::memory_order_acquire));
            identified |= at == firstFault.faultFrame;
        }
        if (!identified)
            music_log::OperationFailure(engine, *tree, failed->attempt, firstFault);
    }
    // Service slots can be recycled. Their order must not be the tie-breaker
    // for two starts sharing a sequence or random history.
    std::sort(events.begin(), events.end(), [](const auto& a, const auto& b) { return a.Order() < b.Order(); });
    for (const auto& e : events) {
        const auto& event = e.event;
        // A later resume may already have shifted the transport. This event
        // owns its original logical coordinate and its separate mix receipt.
        const auto logical = event.frame;
        if (event.kind == mu::EventKind::Start && !event.leaf) {
            const auto& id = e.tree->plan.origin.identity;
            ApplyResetsBefore(session.history, e.mixFrame, id.commitSequence, id.executionOrdinal);
        }
        const auto result = mu::ApplyReceipt(e.tree->plan, {event, logical}, session.history);
        if (result == VN_OUT_OF_MEMORY) return;
        if (result == VN_BACKPRESSURE) continue;
        if (result != VN_OK) {
            const auto matches = [&](const auto& current) {
                return current.attempt == event.attempt && current.instance == event.instance &&
                    current.leaf == event.leaf && current.kind == event.kind && current.frame == event.frame;
            };
            if (result != VN_STALE_HANDLE ||
                std::any_of(e.tree->plan.events.begin(), e.tree->plan.events.end(), matches))
                e.tree->Fail(VN_DEVICE_ERROR);
        }
        if (result == VN_OK) {
            music_log::Applied(session, *e.tree, event, e.mixFrame);
            const auto missed = mu::MissedWrite(e.tree->plan, event);
            if (missed || mu::NeedsUnlockRefresh(e.tree->plan, event)) {
                // Writes which arrived under the parent's lock already live
                // in variable history. Re-read the surviving path once at Sync.
                const auto& id = e.tree->plan.origin.identity;
                const auto at = std::max(logical, missed);
                const auto due = std::max(e.mixFrame, e.tree->transport.ToMixFrame(at));
                auto& refresh = e.tree->refresh;
                if (!refresh || (missed ? refresh->due < due : refresh->due > due))
                    refresh = harken::EngineMusicWrite{{}, 0, due, due, id.commitSequence,
                        id.executionOrdinal, at, at};
            }
            // An async continuation can outlive the start of its own source.
            // Writes are replanned, but plain extensions keep their snapshot.
            if (e.tree->proposal && e.tree->proposal->write) {
                if (event.kind == mu::EventKind::Start || event.kind == mu::EventKind::Sync)
                    e.tree->proposal->sourceAdvanced = true;
            } else if (e.tree->proposal) {
                mu::ReflectReceipt(e.tree->proposal->plan, {event, logical});
            }
            if (e.tree->sourceWork)
                mu::ReflectReceipt(e.tree->sourceWork->plan, {event, logical});
        }
        if (e.operation) e.operation->acknowledged[e.index] = true;
    }
    // Tickets which cross a real pause no longer have a physical start.
    // They are projected again when the new transport offset is known.
    for (auto& tree : session.trees) {
        if (tree->replacedAt && rendered >= tree->replacedAt) {
            music_log::End(session, *tree, tree->replacedAt, music_log::Cause::Seek, true);
            ReleaseMusicHistory(*tree, session.history);
            tree->replacedAt = 0;
        }
        if (tree->plan.paused && tree->transport.Frozen() && tree->selectionsReserved)
            ReleaseMusicHistory(*tree, session.history);
    }
    ApplyResetsBefore(session.history, rendered, 0, 0);
}

bool Complete(const harken::EngineMusicOperation& op) noexcept {
    const auto receipt = op.audio.Receipt();
    if (!op.cancelled && receipt.invalidated == mu::forever) {
        if (receipt.stopped == mu::forever &&
            ((op.purpose != harken::EngineMusicPurpose::Region &&
              op.purpose != harken::EngineMusicPurpose::Recovery && receipt.targetStarted == mu::forever) ||
                std::find(op.acknowledged.begin(), op.acknowledged.end(), false) != op.acknowledged.end())) return false;
        for (auto* leaf : op.members)
            if (leaf->child && !leaf->child->resourcesReleased) return false;
    } else {
        if (receipt.invalidated == mu::forever && receipt.stopped == mu::forever) return false;
        if (!op.audio.RecoveryComplete() && receipt.stopped == mu::forever) return false;
        for (std::size_t i = 0; i < op.members.size(); ++i) {
            if (op.bindings[i].role == mu::MusicVoiceRole::Target && op.members[i]->child &&
                !op.members[i]->child->resourcesReleased) return false;
        }
    }
    return true;
}

bool HasParent(harken::Engine& engine, const harken::EngineMusicTree& tree) noexcept {
    if (!tree.service.Valid()) return false;
    const auto* row = engine.ResolvePlayableService(tree.service);
    return row && row->scheduleAggregate && row->scheduleAggregate->musicTree;
}

bool LeafUsesScore(const mu::PlannedLeaf& leaf, mu::U64 token) noexcept {
    if (leaf.need.resourceClosureToken == token) return true;
    for (const auto& step : leaf.path) if (step.ownerClosureToken == token) return true;
    for (const auto& gain : leaf.gains) if (gain.resourceClosureToken == token) return true;
    return false;
}

bool UsesScore(const mu::TreePlan& plan, const harken::EngineMusicSource& score) noexcept {
    const auto token = score.lease.resourceClosureToken;
    for (const auto& instance : plan.instances)
        if (instance.resourceClosureToken == token) return true;
    for (const auto& change : plan.changes)
        if (change.rule.resourceClosureToken == token) return true;
    for (const auto& leaf : plan.leaves)
        if (LeafUsesScore(leaf, token)) return true;
    return false;
}

void ReclaimLeaves(harken::EngineMusicTree& tree, mu::U64 frame) {
    const auto now = tree.transport.ToLogicalFrame(frame);
    std::erase_if(tree.leaves, [&](auto& leaf) {
        auto* child = leaf->child;
        if (!child || !child->logicalComplete || !child->resourcesReleased ||
            child->pendingEntry || !child->naturalClipDeadline.Empty() ||
            !child->sourceExits.empty() || !child->QueueCompletionReleased()) return false;
        if (!tree.cancelled && !leaf->withdrawn && !leaf->scheduledExit &&
            leaf->planned.need.required.last > now) return false;
        for (const auto& op : tree.operations) {
            const auto& members = op->members;
            if (std::find(members.begin(), members.end(), leaf.get()) != members.end()) return false;
        }
        child->musicLeaf = nullptr;
        return true;
    });
    std::erase_if(tree.retiring, [](const auto& old) {
        return old->leaves.empty() && old->operations.empty();
    });
    if (!tree.retryWrite && !tree.sourceWork && !tree.proposal) {
        std::erase_if(tree.locations, [&](const auto& item) {
            if (item->pending) return false;
            return std::none_of(tree.plan.leaves.begin(), tree.plan.leaves.end(), [&](const auto& leaf) {
                return leaf.need.leaf.sound == item->sound && leaf.need.resourceClosureToken == item->token &&
                    leaf.need.required.last > now;
            });
        });
    }
    if (tree.versions.size() <= 1) return;
    std::erase_if(tree.versions, [&](const auto& version) {
        const auto& score = version->source;
        if (std::any_of(tree.waiting.begin(), tree.waiting.end(), [&](const auto& change) {
                return change.rule.resourceClosureToken == score.lease.resourceClosureToken;
            }) ||
            tree.lease.leaseToken == score.lease.leaseToken || UsesScore(tree.plan, score) ||
            (tree.proposal && UsesScore(tree.proposal->plan, score)) ||
            (tree.sourceWork && UsesScore(tree.sourceWork->plan, score))) return false;
        return std::none_of(tree.leaves.begin(), tree.leaves.end(),
            [&](const auto& leaf) { return LeafUsesScore(leaf->planned, score.lease.resourceClosureToken); });
    });
}

void PruneSelectionHistory(harken::Engine& engine) noexcept {
    auto& session = *engine.musicSession;
    const auto& packs = engine.packComposition;
    const auto world = packs.CompositeGeneration();
    if (!session.historyDirty && session.historyWorld == world &&
        session.historyLeaseRevision == packs.RetiredLeaseRevision()) return;
    session.historyDirty = false;
    session.historyWorld = world;
    session.historyLeaseRevision = packs.RetiredLeaseRevision();

    auto& history = session.history;
    auto checkedWorld = world;
    bool retained = true;
    const auto expired = [&](const auto& row) {
        const auto& key = row.key;
        const bool detached = key.scope && !engine.emitters.IsLive(key.scope);
        if (!detached) {
            if (key.world == world) return false;
            // A delayed action may still enter the old world without a tree.
            if (key.world != checkedWorld) {
                checkedWorld = key.world;
                retained = packs.HasRetainedGeneration(key.world);
            }
            if (retained) return false;
        }
        // Destruction cancels deferred actions but lets attached music finish.
        // Keep its exact generation through seeks, future draws and receipts.
        for (const auto& tree : session.trees) {
            const auto& id = tree->plan.origin.identity;
            if (id.world == key.world && (!key.scope || id.emitter == key.scope)) return false;
        }
        for (const auto& ticket : history.pending) if (ticket.proposed.key == key) return false;
        for (const auto& reset : history.pendingResets) if (reset.key == key) return false;
        return true;
    };
    std::erase_if(history.committed, expired);
    std::erase_if(history.revisions, expired);
}

void RetireFinished(harken::Engine& engine) {
    auto& queue = engine.voices.MusicAudio();
    auto& session = *engine.musicSession;
    std::vector<mu::MusicAudioOperation*> remove;
    std::vector<harken::EngineMusicOperation*> retired;
    for (const auto& tree : session.trees) {
        const bool orphan = tree.use_count() == 1 || !HasParent(engine, *tree);
        if (orphan) ReleaseMusicHistory(*tree, session.history);
        for (const auto& op : tree->operations) {
            if (!op->published || op->retired || (!orphan && !Complete(*op))) continue;
            remove.push_back(&op->audio);
            retired.push_back(op.get());
        }
    }
    if (!remove.empty()) {
        mu::MusicAudioPublication ticket;
        if (queue.PreparePublish({}, ticket, {}, remove) != VN_OK) return;
        queue.Commit(std::move(ticket));
        for (auto* op : retired) op->retired = true;
    }
    queue.Collect();
    std::erase_if(session.trees, [&](auto& tree) {
        const bool orphan = tree.use_count() == 1;
        std::erase_if(tree->operations, [&](const auto& op) {
            return (orphan || op->retired) && op->audio.Reusable();
        });
        if (!orphan && HasParent(engine, *tree))
            ReclaimLeaves(*tree, engine.mixer.BlocksRendered() * engine.config.blockFrames);
        if (!orphan || !tree->operations.empty()) return false;
        const auto& id = tree->plan.origin.identity;
        if (id.world != engine.packComposition.CompositeGeneration() ||
            (id.emitter && !engine.emitters.IsLive(id.emitter))) session.historyDirty = true;
        return true;
    });
    std::erase_if(session.versions, [&](auto& version) {
        return version.use_count() == 1 && mu::ReleaseMusicRevision(engine, version->pin) == VN_OK;
    });
}

} // namespace

void ActivateMusicTree(harken::EngineMusicTree& tree) noexcept { Activated(tree); }

VnResult ReserveInitialMusicAudio(ImmediateActionPlan& plan) noexcept try {
    if (!plan.engine || !plan.engine->musicSession) return VN_OK;
    for (std::uint32_t index = 0; index < plan.preparedPlayCount; ++index) {
        auto* scratch = FindImmediateActionPlay(plan, index);
        if (!scratch || !scratch->row || !scratch->row->scheduleAggregate ||
            !scratch->row->scheduleAggregate->musicTree) continue;
        if (!plan.initialMusic) plan.initialMusic = std::make_shared<InitialMusicAudio>();
        auto& batch = *plan.initialMusic;
        auto& tree = *scratch->row->scheduleAggregate->musicTree->tree;
        tree.service = PlayableServiceReference(*scratch->row);
        batch.trees.push_back(&tree);
        const auto result = StageMusicOperations(tree, tree.base, tree.base, batch.pending);
        if (result != VN_OK) return result;
    }
    if (!plan.initialMusic) return VN_OK;
    // All sibling plays are now prepared. A virtual voice can yield its seat
    // later but never its logical slot. Refuse the batch before any prefix plays.
    if (plan.engine->config.dynamicVoiceScheduling) {
        const auto held = OutstandingMusicClaims(*plan.engine, plan.initialMusic->trees);
        if (held.voices && plan.engine->voices.AvailableSlotCount() < held.voices) return VN_NO_VOICE;
    }
    if (plan.initialMusic->pending.empty()) return VN_OK;
    return plan.engine->voices.MusicAudio().PreparePublish(plan.initialMusic->pending, plan.initialMusic->publication);
} catch (...) {
    harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
    return VN_OUT_OF_MEMORY;
}

void CommitInitialMusicAudio(ImmediateActionPlan& plan) noexcept {
    CommitMusicHistory(plan);
    if (!plan.initialMusic) return;
    auto& batch = *plan.initialMusic;
    auto& queue = plan.engine->voices.MusicAudio();
    if (!batch.pending.empty()) {
        if (!queue.IsCurrent(batch.publication)) {
            plan.engine->RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return;
        }
        queue.Commit(std::move(batch.publication));
    }
    for (auto* tree : batch.trees) {
        Activated(*tree);
        music_log::Adopted(*plan.engine->musicSession, *tree, tree->plan,
            plan.engine->mixer.BlocksRendered() * plan.engine->config.blockFrames);
    }
    plan.initialMusic.reset();
}

void ObserveMusicAudio(harken::Engine& engine) noexcept try {
    if (!engine.musicSession) return;
    const auto resets = engine.musicSession->history.pendingResets.size();
    CollectReceipts(engine, engine.mixer.BlocksRendered() * engine.config.blockFrames);
    if (resets != engine.musicSession->history.pendingResets.size()) engine.musicSession->historyDirty = true;
    ServiceMusicControls(engine);
    RetireFinished(engine);
    PruneSelectionHistory(engine);
} catch (...) {
    // Both snapshots and unread acknowledgements remain owned until a retry.
    harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
}

VnResult PublishMusicTree(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t frame) noexcept try {
    auto& tree = *row.scheduleAggregate->musicTree->tree;
    if (tree.failed) return tree.failureResult;
    if (!tree.activated || tree.cancelled || tree.plan.paused || !tree.needsAudio) return VN_OK;
    tree.needsAudio = false;
    for (const auto& leaf : tree.leaves)
        if (!leaf->withdrawn && !leaf->installed && leaf->child && leaf->child->pendingEntry)
            tree.needsAudio = true;
    std::vector<mu::MusicAudioOperation*> pending;
    const auto result = StageMusicOperations(tree, tree.transport.ToLogicalFrame(frame),
        tree.transport.ToLogicalFrame(QueueEarliestContinuationFrame(engine)), pending);
    if (result != VN_OK || pending.empty()) return result;
    std::vector<mu::MusicAudioOperation*> remove;
    for (auto& op : tree.operations)
        if (!op->published && op->replaces) remove.push_back(&op->replaces->audio);
    auto& queue = engine.voices.MusicAudio();
    mu::MusicAudioPublication ticket;
    const auto published = queue.PreparePublish(pending, ticket, {}, remove);
    if (published != VN_OK) return published;
    queue.Commit(std::move(ticket));
    Activated(tree);
    return VN_OK;
} catch (...) {
    harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
    return VN_OUT_OF_MEMORY;
}

} // namespace harken_api
