#include "MusicPlanService.h"
#include "MusicOperation.h"
#include "MusicJournal.h"
#include "QueueContinuation.h"

#include <algorithm>
#include <tuple>

namespace harken_api {
namespace {
namespace mu = harken::music;
using Tree = harken::EngineMusicTree;
using mu::U64;
using Row = harken::EnginePlayableServiceRow;

U64 MixFrame(const harken::Engine& engine) noexcept {
    return engine.mixer.BlocksRendered() * engine.config.blockFrames;
}

void Refresh(Tree& tree, U64 frame) noexcept {
    if (tree.failed) {
        tree.controlState = VN_MUSIC_ACTION_FAILED;
        tree.controlResult = VN_DEVICE_ERROR;
    } else if (tree.controlAt != mu::forever && frame > tree.controlAt) {
        const bool changing = tree.controlState == VN_MUSIC_ACTION_PAUSING ||
                              tree.controlState == VN_MUSIC_ACTION_RESUMING;
        if (changing && tree.transport.LastChangeFrame() != tree.controlAt) return;
        if (tree.transport.Frozen() && tree.plan.paused)
            tree.controlState = VN_MUSIC_ACTION_PAUSED;
        else if (!tree.transport.Frozen() && !tree.plan.paused)
            tree.controlState = VN_MUSIC_ACTION_PLAYING;
    }
}

VnResult ChangePause(harken::Engine& engine, const std::vector<Tree*>& trees, bool pause) {
    std::vector<mu::TreePlan> plans(trees.size());
    std::vector<mu::MusicTransport*> clocks;
    clocks.reserve(trees.size());
    U64 at = QueueEarliestContinuationFrame(engine);
    for (auto* tree : trees) {
        if (tree->controlState != (pause ? VN_MUSIC_ACTION_PLAYING : VN_MUSIC_ACTION_PAUSED) ||
            tree->plan.paused == pause || tree->transport.Frozen() == pause) return VN_IN_USE;
        at = std::max(at, tree->base);
        clocks.push_back(&tree->transport);
    }
    if (at > INT64_MAX) return VN_BACKPRESSURE;
    for (std::size_t i = 0; i < trees.size(); ++i) {
        auto& tree = *trees[i];
        // Only the transport moves relative to hardware. The tree and the
        // audio descriptors share the same unshifted logical frame axis.
        const auto result = pause ? mu::Pause(tree.plan, tree.transport.ToLogicalFrame(at), plans[i])
                                  : mu::Resume(tree.plan, tree.pauseAt, plans[i]);
        if (result != VN_OK) return result;
        if (!pause) {
            if (at < tree.pauseAt) return VN_INVALID_ARG;
            const auto rebased = mu::RebaseSelectionClock(plans[i], at - tree.pauseAt);
            if (rebased != VN_OK) return rebased;
        }
    }
    const auto scheduled = engine.voices.MusicAudio().ScheduleTransport(clocks, pause, at);
    if (scheduled != VN_OK) return scheduled;
    for (std::size_t i = 0; i < trees.size(); ++i) {
        auto& tree = *trees[i];
        if (pause) {
            tree.pauseAt = tree.transport.ToLogicalFrame(at);
            tree.pausedMixFrame = at;
        } else {
            // Seal deadlines passed during this pause before a new offset
            // can change their mapping. Later orders remain in mix time.
            const auto stamp = [&](auto& write) {
                if (write.logicalDue != mu::forever || write.due > at) return;
                write.logicalDue = tree.pauseAt - std::min(tree.pauseAt,
                    tree.pausedMixFrame - std::min(tree.pausedMixFrame, write.due));
            };
            for (auto& write : tree.writes) stamp(write);
            if (tree.refresh) stamp(*tree.refresh);
        }
        tree.plan = std::move(plans[i]);
        tree.controlAt = at;
        tree.controlResult = VN_OK;
        tree.controlState = pause ? VN_MUSIC_ACTION_PAUSING : VN_MUSIC_ACTION_RESUMING;
    }
    return VN_OK;
}

VnResult SeekAll(harken::Engine& engine, harken::MusicSeekAction& action, bool& waiting) noexcept try {
    waiting = false;
    auto& session = *engine.musicSession;
    const auto at = QueueEarliestContinuationFrame(engine);
    if (at > INT64_MAX) return VN_BACKPRESSURE;
    auto history = session.history;
    std::vector<Row*> rows;
    std::vector<Tree*> trees;
    std::vector<mu::MusicAudioStop> stops;
    rows.reserve(action.roots.size());
    trees.reserve(action.roots.size());
    for (auto& root : action.roots) {
        auto old = root.old.lock();
        if (!old || !old->activated || old->failed || old->cancelled) return VN_STALE_HANDLE;
        auto* row = engine.ResolvePlayableService(old->service);
        if (!row) return VN_STALE_HANDLE;
        rows.push_back(row);
        // Draws scheduled before the atomic replacement can still start.
        // Keep them in the projection until the mixer confirms the start.
        const auto cutoff = old->plan.paused ? U64{0} : at;
        for (const auto& ticket : old->plan.selections)
            mu::AbandonSelections(ticket.attempt, history, cutoff);
    }
    for (auto& root : action.roots) {
        const auto result = PrepareMusicSeek(engine, *root.old.lock(), root, history, action.position, at, waiting);
        if (result != VN_OK) return result;
    }
    if (waiting) return VN_OK;
    session.trees.reserve(session.trees.size() + action.roots.size());
    for (std::size_t i = 0; i < action.roots.size(); ++i) {
        auto& root = action.roots[i];
        auto old = root.old.lock();
        auto& state = *rows[i]->scheduleAggregate->musicTree;
        const auto result = MaterializeMusicSeek(engine, root, *rows[i], old->plan.paused);
        if (result != VN_OK) return result;
        state.batches.reserve(state.batches.size() + 1);
        trees.push_back(root.fresh.get());
        auto& next = *root.fresh;
        next.retiring.reserve(old->retiring.size() + 1);
        for (auto& op : old->operations) {
            if (op->published && !op->retired) stops.push_back({&op->audio, op->desc.key, at});
        }
    }
    // Keep records at their final addresses for parent/child ownership proofs.
    for (std::size_t i = 0; i < rows.size(); ++i)
        rows[i]->scheduleAggregate->musicTree->batches.push_back(std::move(action.roots[i].batch));
    const auto published = PublishMusicReplacement(engine, trees, stops, at);
    if (published != VN_OK) {
        for (auto* row : rows) {
            auto& children = row->scheduleAggregate->musicTree->batches.back()->children;
            for (auto& child : children) {
                child.musicLeaf = nullptr;
                child.replacedBeforeOnset = true;
                child.reason = harken::PlayableControlReason::StopRequested;
            }
        }
        return published;
    }
    session.history = std::move(history);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        auto& state = *rows[i]->scheduleAggregate->musicTree;
        auto& old = *state.tree;
        old.cancelled = true;
        old.replacedAt = old.plan.paused ? 0 : at;
        if (!old.replacedAt) old.selectionsReserved = false;
        music_log::End(session, old, at, music_log::Cause::Seek);
        old.waiting.clear();
        old.proposal.reset();
        old.sourceWork.reset();
        old.buffered.clear();
        old.locations.clear();
        old.locating.clear();
        old.pendingRevision.reset();
        for (auto& leaf : old.leaves) {
            leaf->withdrawn = true;
            if (leaf->child) {
                leaf->child->replacedBeforeOnset = true;
                if (leaf->child->pendingEntry) leaf->child->reason = harken::PlayableControlReason::StopRequested;
            }
        }
        auto& next = *trees[i];
        for (auto& prior : old.retiring) next.retiring.push_back(std::move(prior));
        old.retiring.clear();
        next.retiring.push_back(std::move(state.tree));
        state.tree = action.roots[i].fresh;
        session.trees.push_back(state.tree);
        next.retryValues.clear();
        next.selectionsReserved = true;
        next.controlAt = at;
        next.controlState = VN_MUSIC_ACTION_SEEKING;
        ActivateMusicTree(next);
        music_log::Adopted(session, next, next.plan, MixFrame(engine));
    }
    return VN_OK;
} catch (...) {
    harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
    return VN_OUT_OF_MEMORY;
}

void Describe(const Tree& tree, U64 frame, VnMusicActionStatusV1& out) noexcept {
    out.state = tree.controlState;
    out.result = tree.controlResult;
    out.effectiveMixFrame = tree.controlAt;
    out.transportGeneration = tree.plan.origin.identity.transport;
    const auto clock = tree.transport.ToLogicalFrame(frame);
    out.positionFrame = static_cast<U64>(std::max<mu::I64>(0, tree.plan.origin.position));
    if (clock > tree.base) out.positionFrame += clock - tree.base;
}
} // namespace

void ServiceMusicControls(harken::Engine& engine) noexcept {
    auto& session = *engine.musicSession;
    const auto frame = MixFrame(engine);
    for (auto& tree : session.trees) if (tree->activated && !tree->cancelled) Refresh(*tree, frame);
    std::erase_if(session.seeks, [&](auto& request) {
        bool waiting = false;
        const auto result = SeekAll(engine, *request, waiting);
        if (result == VN_OK) return !waiting;
        for (auto& root : request->roots) if (auto old = root.old.lock()) {
            old->controlState = old->plan.paused ? VN_MUSIC_ACTION_PAUSED : VN_MUSIC_ACTION_PLAYING;
            old->controlAt = frame;
            old->controlResult = result;
        }
        return true;
    });
}

VnResult ControlMusicAction(harken::Engine& engine, const VnMusicActionControlV1& desc,
    VnMusicActionStatusV1& status) noexcept try {
    harken::ActionFiringSnapshot firing{};
    if (!engine.actionFirings.Capture(desc.firing, &firing)) return VN_STALE_HANDLE;
    if (firing.parent || firing.state != harken::ActionFiringState::Active) return VN_IN_USE;
    if (!engine.musicSession) return VN_CAPABILITY_UNAVAILABLE;
    auto& session = *engine.musicSession;
    if (desc.command != VN_MUSIC_ACTION_QUERY) ObserveMusicAudio(engine);
    std::vector<Tree*> trees;
    const auto frame = MixFrame(engine);
    for (auto& tree : session.trees) {
        if (!tree->activated || tree->cancelled ||
            !engine.actionFirings.BelongsToTree(desc.firing, tree->plan.origin.identity.firing)) continue;
        auto* row = engine.ResolvePlayableService(tree->service);
        if (!row || !row->scheduleAggregate || !row->scheduleAggregate->musicTree ||
            row->scheduleAggregate->musicTree->tree.get() != tree.get()) continue;
        Refresh(*tree, frame);
        if (desc.command != VN_MUSIC_ACTION_QUERY &&
            tree->controlState != VN_MUSIC_ACTION_PLAYING && tree->controlState != VN_MUSIC_ACTION_PAUSED)
            return VN_IN_USE;
        trees.push_back(tree.get());
    }
    if (trees.empty()) return VN_CAPABILITY_UNAVAILABLE;
    std::sort(trees.begin(), trees.end(), [](const auto* a, const auto* b) {
        const auto& l = a->plan.origin.identity;
        const auto& r = b->plan.origin.identity;
        return std::tie(l.commitSequence, l.executionOrdinal, l.root) < std::tie(r.commitSequence, r.executionOrdinal, r.root);
    });
    if (desc.command == VN_MUSIC_ACTION_PAUSE || desc.command == VN_MUSIC_ACTION_RESUME) {
        const auto result = ChangePause(engine, trees, desc.command == VN_MUSIC_ACTION_PAUSE);
        if (result != VN_OK) return result;
    } else if (desc.command == VN_MUSIC_ACTION_SEEK) {
        auto request = std::make_unique<harken::MusicSeekAction>();
        request->firing = desc.firing;
        request->position = desc.positionFrame;
        session.seeks.reserve(session.seeks.size() + 1);
        for (auto* tree : trees) {
            auto& root = request->roots.emplace_back();
            root.old = engine.ResolvePlayableService(tree->service)->scheduleAggregate->musicTree->tree;
            root.fresh = std::make_shared<Tree>();
        }
        bool waiting = false;
        const auto result = SeekAll(engine, *request, waiting);
        if (result != VN_OK) return result;
        if (waiting) {
            for (auto* tree : trees) {
                tree->controlState = VN_MUSIC_ACTION_SEEKING;
                tree->controlResult = VN_OK;
                tree->controlAt = mu::forever;
            }
            session.seeks.push_back(std::move(request));
        } else trees.front() = request->roots.front().fresh.get();
    }
    status.firing = desc.firing;
    status.rootCount = static_cast<std::uint32_t>(trees.size());
    status.mixRate = engine.config.mixRate.SampleRate();
    Describe(*trees.front(), frame, status);
    return VN_OK;
} catch (...) {
    harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
    return VN_OUT_OF_MEMORY;
}
} // namespace harken_api
