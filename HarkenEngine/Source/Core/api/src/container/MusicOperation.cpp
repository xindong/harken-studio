#include "MusicOperation.h"

#include "harken/abi/TimelineStopContract.h"

#include <algorithm>
#include <cmath>

namespace harken_api {
namespace {
namespace mu = harken::music;
using mu::U64;
using mu::I64;


VnResult CopyShape(harken::EngineMusicOperation& operation, const mu::GainWindow& gain,
    std::span<const mu::MusicGainPoint>& points) {
    if (gain.curve == mu::absent) return VN_OK;
    if (!gain.program || gain.curve >= gain.program->curves.size()) return VN_BAD_PACK;
    const auto& shape = gain.program->curves[gain.curve];
    if (shape.points.count < 2 || shape.handles.count != shape.points.count - 1 ||
        !shape.points.Fits(gain.program->points.size()) || !shape.handles.Fits(gain.program->handles.size()))
        return VN_BAD_PACK;
    auto& owned = operation.points.emplace_back(shape.points.count);
    for (std::size_t i = 0; i < owned.size(); ++i) {
        const auto& p = gain.program->points[shape.points.first + i];
        auto& out = owned[i];
        out = {p.x, p.y, p.x, p.y, p.x, p.y};
        if (!i) continue;
        const auto& h = gain.program->handles[shape.handles.first + i - 1];
        owned[i - 1].outX = h.h1x;
        owned[i - 1].outGain = h.h1y;
        out.inX = h.h2x;
        out.inGain = h.h2y;
    }
    points = owned;
    return VN_OK;
}
} // namespace

VnResult AppendMusicGain(harken::EngineMusicOperation& operation, std::size_t binding,
    const mu::GainWindow& gain, std::uint32_t curveId, bool reversible) {
    if (binding >= operation.gains.size()) return VN_INVALID_ARG;
    auto& segments = operation.gains[binding];
    mu::MusicGainSegment segment{};
    segment.curveId = curveId;
    segment.reversible = reversible;
    if (reversible) segment.elapsedBefore = gain.elapsedBefore;
    segment.from = gain.from;
    segment.to = gain.to;
    if (gain.kind == mu::GainKind::Constant || gain.last <= 0 || gain.last <= gain.first) {
        // A zero-length edge steps exactly at its boundary.
        segment.to = gain.kind == mu::GainKind::Constant ? gain.from : gain.to;
        if (gain.last <= 0 || gain.kind == mu::GainKind::Constant) segment.from = segment.to;
        segment.endFrame = static_cast<U64>(std::max<I64>(gain.first, 1));
        segment.beginFrame = segment.endFrame - 1;
        segments.push_back(segment);
        return VN_OK;
    }
    const auto shape = CopyShape(operation, gain, segment.points);
    if (shape != VN_OK) return shape;
    const I64 start = std::max<I64>(gain.first, 0);
    const auto append = [&](I64 a, I64 b) {
        segment.beginFrame = static_cast<U64>(a);
        segment.endFrame = static_cast<U64>(b);
        segment.phaseBegin = mu::GainPhase(gain, segment.beginFrame);
        segment.phaseEnd = mu::GainPhase(gain, segment.endFrame);
        segments.push_back(segment);
    };
    // A late elastic start compresses only the part preceding Sync.
    if (start < gain.sync && gain.sync < gain.last && gain.first > gain.originalFirst &&
        gain.originalLast > gain.originalFirst) {
        append(start, gain.sync);
        append(gain.sync, gain.last);
    } else append(start, gain.last);
    return VN_OK;
}

namespace {
using Purpose = harken::EngineMusicPurpose;
using Op = harken::EngineMusicOperation;
using Tree = harken::EngineMusicTree;
using Leaf = harken::EngineMusicLeaf;

bool SameEvent(const mu::Event& a, const mu::Event& b) noexcept {
    return a.kind == b.kind && a.attempt == b.attempt && a.instance == b.instance &&
        a.leaf == b.leaf && a.frame == b.frame;
}

const mu::Change* Transition(const mu::TreePlan& plan, const mu::OperationKey& owner) noexcept {
    for (const auto& c : plan.changes)
        if (c.attempt.op == owner && c.stage != mu::ChangeStage::Cancelled) return &c;
    return nullptr;
}

bool DescendsFrom(const mu::TreePlan& plan, mu::InstanceId id, mu::InstanceId ancestor) noexcept {
    for (std::size_t i = 0; id && i < plan.instances.size(); ++i) {
        if (id == ancestor) return true;
        const auto node = std::find_if(plan.instances.begin(), plan.instances.end(),
            [id](const auto& instance) { return instance.id == id; });
        if (node == plan.instances.end()) break;
        id = node->parent;
    }
    return false;
}

Leaf* FindMember(Tree& tree, const mu::PlannedLeaf& planned) noexcept {
    const auto& need = planned.need;
    for (auto& leaf : tree.leaves) {
        const auto& original = leaf->planned.need;
        if (!leaf->withdrawn && original.leaf.id == need.leaf.id && original.instance == need.instance &&
            original.attempt == need.attempt) return leaf.get();
    }
    return nullptr;
}

// A container Clip can be reselected independently of another Clip
// starting on the same frame of the same Segment.
mu::InstanceId EntryClip(const mu::TreePlan& plan, mu::InstanceId id) noexcept {
    mu::InstanceId child = 0;
    while (id) {
        const auto it = std::lower_bound(plan.instances.begin(), plan.instances.end(), id,
            [](const auto& item, auto key) { return item.id < key; });
        if (it == plan.instances.end() || it->id != id) break;
        if (it->ref.kind == harken::PlayableKindV1::Track) return child;
        child = it->ref.kind == harken::PlayableKindV1::Container ? id : 0;
        id = it->parent;
    }
    return 0;
}

Op& Operation(Tree& tree, const mu::Attempt& attempt, Purpose purpose, U64 at, mu::InstanceId instance = 0) {
    const auto clip = purpose == Purpose::Entry ? EntryClip(tree.plan, instance) : 0;
    for (auto& op : tree.operations) {
        if (op->attempt == attempt && op->purpose == purpose && op->anchor == at && op->entryClip == clip &&
            !op->retired && !op->cancelled &&
            (purpose != Purpose::SourceContinuation || !op->published)) return *op;
    }
    auto& op = *tree.operations.emplace_back(std::make_unique<Op>());
    op.attempt = attempt;
    op.entryClip = clip;
    op.purpose = purpose;
    op.anchor = at;
    auto& d = op.desc;
    d.targetFrame = at;
    d.transport = &tree.transport;
    const auto& id = tree.plan.origin.identity;
    auto& key = d.key;
    key.session = tree.lease.leaseToken;
    key.world = id.world;
    key.treeGeneration = id.root;
    key.cancellationEpoch = id.transport;
    key.firing = id.firing;
    key.ownerSlot = id.executionOrdinal;
    key.ownerGeneration = attempt.op.owner;
    key.sequence = tree.nextOperation++;
    key.transportEpoch = attempt.transport;
    key.attempt = attempt.attempt;
    key.contentRevision = attempt.contentRevision;
    key.ruleRevision = attempt.ruleRevision;
    return op;
}

VnResult AddBinding(Op& op, Leaf& leaf, const mu::PlannedLeaf& planned, mu::MusicVoiceRole role,
    U64 end, const mu::TreePlan& plan) {
    const auto index = op.bindings.size();
    op.members.push_back(&leaf);
    auto& binding = op.bindings.emplace_back(leaf.binding);
    binding.role = role;
    binding.endFrame = end;
    if (role != mu::MusicVoiceRole::Target) {
        binding.receipt = nullptr;
        binding.beginFrame = std::min(binding.beginFrame, end);
    }
    op.gains.emplace_back();
    std::uint32_t curveId = 0;
    for (const auto& gain : planned.gains) {
        const auto* change = gain.transition ? Transition(plan, gain.owner) : nullptr;
        const bool source = change && gain.kind == mu::GainKind::FadeOut;
        const bool region = gain.kind == mu::GainKind::Region;
        if (role == mu::MusicVoiceRole::Source && (!source || change->attempt != op.attempt)) continue;
        // Existing renders rewind on their cancelled source binding. A
        // newly installed pass instead starts on the planner's reverse curve.
        if (role == mu::MusicVoiceRole::Target && (source || region || gain.kind == mu::GainKind::Restore)) continue;
        if (role == mu::MusicVoiceRole::Gain && !region) continue;
        const auto result = AppendMusicGain(op, index, gain, curveId++, source);
        if (result != VN_OK) return result;
    }
    // A clipped pickup can be nearly instantaneous. Use the remaining
    // samples only, leaving the authored gain at and after Sync untouched.
    const auto* transition = Transition(plan, op.attempt.op);
    if (!transition || transition->attempt != op.attempt || !transition->rule.rule ||
        transition->timingReason != mu::Reason::Elastic || transition->lock >= transition->sync)
        return VN_OK;
    const auto& rule = *transition->rule.rule;
    const auto remaining = transition->sync - transition->lock;
    const auto declick = (static_cast<U64>(planned.need.source.mixRate) *
        harken::kTimelineStopDeclickMs + 999) / 1000;
    if (remaining > declick) return VN_OK;
    const bool attack = role == mu::MusicVoiceRole::Target && !rule.fadeIn.enabled &&
        binding.beginFrame == transition->lock;
    const bool release = role == mu::MusicVoiceRole::Source && !rule.fadeOut.enabled &&
        binding.endFrame == transition->sync && binding.beginFrame <= transition->lock;
    if (attack || release) {
        mu::MusicGainSegment ramp;
        ramp.curveId = curveId;
        ramp.beginFrame = transition->lock;
        ramp.endFrame = transition->sync;
        ramp.from = attack ? 0.f : 1.f;
        ramp.to = attack ? 1.f : 0.f;
        ramp.reversible = release;
        op.gains[index].push_back(ramp);
    }
    return VN_OK;
}

U64 LockFrame(const mu::Change& change) noexcept {
    return change.lock == mu::forever ? change.sync : change.lock;
}

bool RetainedTarget(const mu::TreePlan& plan, const mu::Change& change) noexcept {
    if (!change.target) return true;
    for (const auto& instance : plan.instances)
        if (instance.id == change.target) return instance.window.first < instance.window.last;
    return false;
}

// An earlier transition may already fade the same source. It goes on up to
// the first frame that the new one can surely own.
VnResult TakeOverFade(Tree& tree, Op& next, U64 writable) noexcept {
    const auto at = std::min(writable, next.anchor);
    for (auto& op : tree.operations) {
        if (op->cancelled || op->retired || !op->published || op->attempt != next.attempt ||
            op->purpose != Purpose::SourceContinuation) continue;
        if (const auto rc = op->audio.CancelAndReplace(op->desc.key, at); rc != VN_OK) return rc;
        op->cancelled = true;
        next.desc.sourceFrame = std::max(next.desc.sourceFrame, at);
    }
    return VN_OK;
}

VnResult StageTransition(Tree& tree, const mu::Change& change, U64 now, U64 writable, bool ready = true) {
    const auto lock = LockFrame(change);
    if (change.stage == mu::ChangeStage::Cancelled || change.stage == mu::ChangeStage::Complete) return VN_OK;
    for (const auto& prior : tree.operations)
        if (prior->withdrawnFromCurrentPlan && prior->purpose == Purpose::Transition &&
            prior->attempt == change.attempt && prior->anchor == lock) return VN_OK;
    Op* group = nullptr;
    if (ready && !change.targetReleased && lock >= now && RetainedTarget(tree.plan, change)) {
        auto& op = Operation(tree, change.attempt, Purpose::Transition, lock);
        if (!op.published) {
            if (op.desc.sourceFrame == mu::forever) {
                op.desc.sourceFrame = change.firstExecution;
                if (const auto rc = TakeOverFade(tree, op, writable); rc != VN_OK) return rc;
            }
            op.desc.syncFrame = change.sync;
            op.desc.hardEndFrame = change.hardEnd;
            group = &op;
        }
    }
    if (!change.source || change.sourceEnd <= now) return VN_OK;
    for (const auto& planned : tree.plan.leaves) {
        auto* leaf = FindMember(tree, planned);
        if (!leaf || !leaf->binding.render || (!group && leaf->installed)) continue;
        const auto& need = planned.need;
        if (!DescendsFrom(tree.plan, need.instance, change.source)) continue;
        const auto cut = std::min(mu::SourceCut(tree.plan, change, need.instance), planned.originalLast);
        if (need.required.first >= cut || leaf->child->resourcesReleased) continue;
        // A looping source may install another pass after its transition
        // has already been published. Carry the original curve coordinates
        // and cutoff without publishing another target or sync receipt.
        auto& source = group ? *group : Operation(tree, change.attempt, Purpose::SourceContinuation,
                                                std::max(lock, need.required.first));
        if (!group) source.desc.sourceFrame = change.firstExecution;
        source.desc.hardEndFrame = change.hardEnd;
        const auto status = AddBinding(source, *leaf, planned, mu::MusicVoiceRole::Source, cut, tree.plan);
        if (status != VN_OK) return status;
    }
    return VN_OK;
}

VnResult StageRecovery(Tree& tree, Leaf& leaf, const mu::GainWindow& gain) {
    auto attempt = leaf.planned.need.attempt;
    attempt.op = gain.owner;
    auto& recovery = Operation(tree, attempt, Purpose::Recovery, tree.nextOperation);
    recovery.desc.targetFrame = mu::forever;
    recovery.members.push_back(&leaf);
    auto& binding = recovery.bindings.emplace_back(leaf.binding);
    binding.role = mu::MusicVoiceRole::Gain;
    binding.receipt = nullptr;
    if (gain.first > 0) binding.beginFrame = std::max(binding.beginFrame, static_cast<U64>(gain.first));
    binding.endFrame = static_cast<U64>(gain.last);
    recovery.gains.emplace_back();
    return AppendMusicGain(recovery, 0, gain, 0, false);
}

// Reusing an unheard target replaces its whole operation. Keep the
// source envelope through the planned withdrawal, including earlier
// prefixes when several edits share a publication window.
VnResult CarrySourceFade(Tree& tree, Op& next, const Op& previous, U64 now) {
    const auto withdrawal = std::find_if(tree.plan.events.begin(), tree.plan.events.end(), [&](const auto& e) {
        return e.kind == mu::EventKind::Withdraw && e.attempt == previous.attempt;
    });
    if (withdrawal == tree.plan.events.end()) return VN_OK;
    for (std::size_t i = 0; i < previous.members.size(); ++i) {
        auto binding = previous.bindings[i];
        if (binding.role == mu::MusicVoiceRole::Target || binding.gains.empty()) continue;
        auto& leaf = *previous.members[i];
        if (leaf.withdrawn || leaf.child->resourcesReleased) continue;
        if (binding.role == mu::MusicVoiceRole::Source) {
            binding.beginFrame = std::max(binding.beginFrame, previous.desc.sourceFrame);
            for (const auto& planned : tree.plan.leaves) {
                if (planned.need.instance != leaf.planned.need.instance ||
                    planned.need.leaf.id != leaf.planned.need.leaf.id) continue;
                for (const auto& gain : planned.gains) {
                    if (gain.kind != mu::GainKind::Restore || gain.owner != previous.attempt.op ||
                        gain.first != static_cast<I64>(withdrawal->frame) || gain.last <= static_cast<I64>(now)) continue;
                    if (const auto rc = StageRecovery(tree, leaf, gain); rc != VN_OK) return rc;
                }
            }
        }
        binding.role = mu::MusicVoiceRole::Gain;
        binding.endFrame = std::min(binding.endFrame, withdrawal->frame);
        if (binding.endFrame <= std::max(binding.beginFrame, now)) continue;
        next.members.push_back(&leaf);
        next.bindings.push_back(binding);
        // The previous operation owns its curve points until retirement.
        auto& gains = next.gains.emplace_back(binding.gains.begin(), binding.gains.end());
        for (auto& gain : gains) if (!gain.points.empty())
            gain.points = next.points.emplace_back(gain.points.begin(), gain.points.end());
    }
    return VN_OK;
}

// An early Queue fade can already own the sync before the target clip
// enters the planning window. Keep that publication immutable and give
// the later voice and its Start receipt the same independent entry.
Op& TargetOperation(Tree& tree, const mu::Attempt& attempt, U64 at, mu::InstanceId instance, bool atLock) {
    if (atLock) {
        auto& transition = Operation(tree, attempt, Purpose::Transition, at);
        if (!transition.published) return transition;
    }
    return Operation(tree, attempt, Purpose::Entry, at, instance);
}

VnResult StageEntry(Tree& tree, const mu::PlannedLeaf& planned, U64 now, U64 writable, bool included) {
    auto* leaf = FindMember(tree, planned);
    if (!leaf || leaf->installed || !leaf->binding.render) return VN_OK;
    const auto& need = planned.need;
    const auto* change = Transition(tree.plan, need.attempt.op);
    const bool atLock = change && change->attempt == need.attempt && LockFrame(*change) == need.required.first;
    Op* previous = nullptr;
    if (atLock) {
        for (const auto& old : tree.operations) {
            if (old->retired || !old->published || !old->cancelled || old->attempt.op != need.attempt.op) continue;
            if (std::find(old->members.begin(), old->members.end(), leaf) != old->members.end())
                previous = old.get();
        }
    }
    // Replace both sides of a held gate in one snapshot even when the
    // new sync lies outside the window for admitting new voices.
    if (!included) {
        if (!previous) return VN_OK;
        const auto status = StageTransition(tree, *change, now, writable);
        if (status != VN_OK) return status;
    }
    if (need.required.first < now) return VN_BACKPRESSURE;
    auto& op = TargetOperation(tree, need.attempt, need.required.first, need.instance, atLock);
    if (op.published) return VN_STALE_HANDLE;
    if (previous) {
        op.replaces = previous;
        if (const auto rc = CarrySourceFade(tree, op, *previous, now); rc != VN_OK) return rc;
    }
    const auto status = AddBinding(op, *leaf, planned, mu::MusicVoiceRole::Target, leaf->binding.endFrame, tree.plan);
    if (status != VN_OK) return status;
    // A clip first installed during a reversal has no original Source
    // binding to rewind. Its reversal must remain independently replaceable.
    for (const auto& gain : planned.gains) {
        if (gain.kind != mu::GainKind::Restore || gain.last <= 0 ||
            static_cast<U64>(gain.last) <= need.required.first) continue;
        if (const auto rc = StageRecovery(tree, *leaf, gain); rc != VN_OK) return rc;
    }
    return VN_OK;
}

bool SameRegion(const mu::GainWindow& a, const mu::GainWindow& b) noexcept {
    return a.owner == b.owner && a.first == b.first && a.last == b.last &&
        a.from == b.from && a.to == b.to;
}

// Region weights change independently of the target voice and its playback
// cursor. Replace only the gain contribution, preserving every pending edge
// up to the new envelope's exact start.
VnResult StageRegion(Tree& tree, const mu::PlannedLeaf& planned, U64 now) {
    const auto region = [](const auto& g) { return g.kind == mu::GainKind::Region; };
    if (std::none_of(planned.gains.begin(), planned.gains.end(), region)) return VN_OK;
    auto* leaf = FindMember(tree, planned);
    if (!leaf || !leaf->binding.render || leaf->child->resourcesReleased) return VN_OK;
    Op* previous = nullptr;
    for (auto& op : tree.operations) {
        if (op->purpose == Purpose::Region && op->published && !op->cancelled && !op->retired &&
            op->members.front() == leaf) {
            previous = op.get();
            break;
        }
    }
    std::vector<mu::GainWindow> current;
    for (const auto& gain : planned.gains) if (region(gain)) current.push_back(gain);
    if (previous && std::equal(previous->regions.begin(), previous->regions.end(),
                               current.begin(), current.end(), SameRegion)) return VN_OK;
    auto& next = Operation(tree, planned.need.attempt, Purpose::Region, tree.nextOperation);
    next.desc.targetFrame = mu::forever;
    next.replaces = previous;
    next.regions = std::move(current);
    const auto status = AddBinding(next, *leaf, planned, mu::MusicVoiceRole::Gain, mu::forever, tree.plan);
    if (status != VN_OK || !previous) return status;
    auto& segments = next.gains.front();
    std::vector<mu::MusicGainSegment> merged;
    for (const auto& segment : segments) {
        const auto id = segment.curveId;
        if (id >= previous->regions.size() || next.regions[id].owner != previous->regions[id].owner)
            return VN_STALE_HANDLE;
        const bool unchanged = SameRegion(next.regions[id], previous->regions[id]);
        for (auto part : previous->gains.front()) {
            if (part.curveId != id || part.endFrame <= now ||
                (!unchanged && part.beginFrame >= segment.beginFrame)) continue;
            if (!unchanged && part.endFrame > segment.beginFrame) {
                const double fraction = static_cast<double>(segment.beginFrame - part.beginFrame) /
                    static_cast<double>(part.endFrame - part.beginFrame);
                part.phaseEnd = std::lerp(part.phaseBegin, part.phaseEnd, fraction);
                part.endFrame = segment.beginFrame;
            }
            if (!part.points.empty()) return VN_BAD_PACK;
            merged.push_back(part);
        }
        if (!unchanged || merged.empty() || merged.back().curveId != id)
            merged.push_back(segment);
    }
    segments = std::move(merged);
    return VN_OK;
}

void AttachEvent(Tree& tree, const mu::Event& event, U64 now, U64 through, const std::vector<mu::Attempt>& waiting) {
    if (event.frame < now || event.frame == mu::forever) return;
    // Withdrawal and restoration are plan records. The replacement gates
    // and recovery gain bindings already implement their audio effects.
    // A delayed read must not arm an empty clock at the original edit frame.
    if (event.kind == mu::EventKind::Withdraw || event.kind == mu::EventKind::Restore) return;
    // A silent moment passes on its own. The mixer has nothing to start.
    if (event.kind == mu::EventKind::Start && std::any_of(tree.plan.instances.begin(), tree.plan.instances.end(),
            [&](const auto& i) { return i.silent && i.id == event.instance; })) return;
    const auto* change = Transition(tree.plan, event.attempt.op);
    bool associated = change && change->attempt == event.attempt &&
        std::min(change->firstExecution, LockFrame(*change)) < through &&
        std::find(waiting.begin(), waiting.end(), event.attempt) == waiting.end();
    for (const auto& op : tree.operations) {
        // A partial withdrawal leaves the old plan visible until the
        // competing claim joins. Do not recreate one of its removed events.
        if (op->retired || (op->cancelled && !op->withdrawnFromCurrentPlan)) continue;
        if (!op->cancelled && op->replaces && change && op->attempt == event.attempt && change->attempt == event.attempt)
            associated = true;
        if (std::any_of(op->events.begin(), op->events.end(),
                [&](const auto& known) { return SameEvent(event, known); })) return;
    }
    const bool start = event.kind == mu::EventKind::Start;
    const bool useTransition = associated && ((event.kind == mu::EventKind::Sync && event.frame == change->sync) ||
        (event.kind == mu::EventKind::Fade && event.frame == change->firstExecution) ||
        (start && event.frame == LockFrame(*change)));
    // The outer source may have abandoned a queued pickup while retaining
    // the old sync event for a possible withdrawal. Never recreate that entry.
    if (useTransition && (LockFrame(*change) < now || !RetainedTarget(tree.plan, *change))) return;
    if (event.frame >= through && !useTransition) return;
    auto& op = start ? TargetOperation(tree, event.attempt, event.frame, event.instance, useTransition)
                     : Operation(tree, event.attempt, useTransition ? Purpose::Transition : Purpose::Clock,
                                 useTransition ? LockFrame(*change) : event.frame, event.instance);
    if (event.kind == mu::EventKind::HardStop && !op.published) {
        for (const auto& member : tree.leaves) {
            const auto& need = member->planned.need;
            if (member->withdrawn || !member->binding.render || member->child->resourcesReleased ||
                member->binding.endFrame <= event.frame || need.required.first >= event.frame ||
                !DescendsFrom(tree.plan, need.instance, event.instance) ||
                std::find(op.members.begin(), op.members.end(), member.get()) != op.members.end()) continue;
            op.members.push_back(member.get());
            auto& binding = op.bindings.emplace_back(member->binding);
            binding.role = mu::MusicVoiceRole::Source;
            binding.receipt = nullptr;
            binding.endFrame = event.frame;
            op.gains.emplace_back();
        }
    }
    op.events.push_back(event);
    op.acknowledged.push_back(false);
}
} // namespace

void StopMusicOperation(Op& op, U64 frame, U64 fadeLimit) noexcept {
    if (fadeLimit > frame && !op.bindings.empty()) {
        // Compete with BeginQuantum's target claim. EndQuantum publishes
        // firstRendered too late to distinguish an in-flight start from a future one.
        const bool claimed = op.audio.DisarmTarget(op.desc.key) == VN_IN_USE && op.audio.Receipt().locked;
        // A source or gain also gates a voice started by another operation.
        // Its own entry will prevent an unclaimed voice from starting.
        if (claimed || std::any_of(op.bindings.begin(), op.bindings.end(), [](const auto& binding) {
                return binding.role != mu::MusicVoiceRole::Target;
            })) frame = fadeLimit;
    }
    if (frame != mu::forever) (void)op.audio.Stop(op.desc.key, frame);
}

bool MusicLeafIncluded(const mu::TreePlan& plan, const mu::PlannedLeaf& leaf, U64 through) noexcept {
    if (leaf.need.required.first < through) return true;
    const auto* change = Transition(plan, leaf.need.attempt.op);
    return change && change->attempt == leaf.need.attempt && change->firstExecution < through &&
        leaf.need.required.first == LockFrame(*change);
}

VnResult StageMusicOperations(Tree& tree, U64 now, U64 writable, std::vector<mu::MusicAudioOperation*>& pending) {
    // Keep one clock even when the selected branch contains no physical leaves.
    // A silent Match must still observe pause and resume on the audio thread.
    if (!tree.activated) {
        mu::Attempt clock{};
        clock.op.root = tree.plan.origin.identity.root;
        clock.transport = tree.plan.origin.identity.transport;
        Operation(tree, clock, Purpose::Clock, mu::forever);
    }
    // A replacement for an already armed future Play may still be waiting
    // for its schedule child. Never publish its logical Start in an empty
    // operation which a later render binding can no longer join.
    auto through = std::min(tree.through, tree.failureAt);
    // An earlier attempt may already fade the source. It goes on until the
    // voices are there, and must not hold back what happens inside of it.
    std::vector<mu::Attempt> waiting;
    const auto waits = [&](const mu::Attempt& attempt) {
        return std::find(waiting.begin(), waiting.end(), attempt) != waiting.end();
    };
    for (const auto& leaf : tree.leaves) {
        if (leaf->installed || leaf->binding.render || leaf->withdrawn ||
            !leaf->child || !leaf->child->pendingEntry) continue;
        const auto& need = leaf->planned.need;
        through = std::min(through, need.required.first);
        const auto* change = Transition(tree.plan, need.attempt.op);
        if (!change || change->attempt != need.attempt || LockFrame(*change) != need.required.first) continue;
        if (change->firstExecution >= now) through = std::min(through, change->firstExecution);
        else if (!waits(change->attempt)) waiting.push_back(change->attempt);
    }
    for (const auto& change : tree.plan.changes) {
        if (std::min(change.firstExecution, LockFrame(change)) >= through) continue;
        const auto status = StageTransition(tree, change, now, writable, !waits(change.attempt));
        if (status != VN_OK) return status;
    }
    for (const auto& leaf : tree.plan.leaves) {
        const bool included = MusicLeafIncluded(tree.plan, leaf, through) && !waits(leaf.need.attempt);
        auto status = StageEntry(tree, leaf, now, writable, included);
        if (status == VN_OK && included) status = StageRegion(tree, leaf, now);
        if (status != VN_OK) return status;
    }
    for (const auto& event : tree.plan.events) AttachEvent(tree, event, now, through, waiting);
    // A fixed child may fail partway through an already playing sibling.
    // Published bindings are immutable. Give those renders a shared logical
    // cut, and bound any remaining prefix entries in this same publication.
    if (tree.failureAt != mu::forever) {
        mu::Attempt clock{};
        clock.op.root = tree.plan.origin.identity.root;
        clock.transport = tree.plan.origin.identity.transport;
        auto& cut = Operation(tree, clock, Purpose::Clock, tree.failureAt);
        if (!cut.published) {
            for (const auto& leaf : tree.leaves) {
                if (leaf->withdrawn || !leaf->binding.render ||
                    leaf->child->resourcesReleased || leaf->binding.endFrame <= tree.failureAt) continue;
                if (!leaf->installed && leaf->planned.need.required.first < tree.failureAt) continue;
                cut.members.push_back(leaf.get());
                auto& binding = cut.bindings.emplace_back();
                binding.render = leaf->binding.render;
                binding.role = leaf->installed ? mu::MusicVoiceRole::Source : mu::MusicVoiceRole::Target;
                binding.endFrame = tree.failureAt;
                cut.gains.emplace_back();
            }
        }
    }
    for (const auto& op : tree.operations) {
        if (op->published || op->cancelled || op->retired) continue;
        op->desc.hardEndFrame = std::min(op->desc.hardEndFrame, tree.failureAt);
        for (std::size_t i = 0; i < op->bindings.size(); ++i) op->bindings[i].gains = op->gains[i];
        op->desc.bindings = op->bindings;
        if (op->desc.key.sequence == 0) return VN_BACKPRESSURE;
        const auto status = op->audio.Prepare(op->desc);
        if (status != VN_OK) return status;
        pending.push_back(&op->audio);
    }
    return VN_OK;
}

VnResult ReserveMusicHistory(const mu::TreePlan& plan, mu::SelectionHistory& history) {
    return mu::ReserveSelections(plan, history);
}

// A failed or closing tree can still own an unacknowledged physical Start.
// Open gates can also win after this sample, so retain their exact rows.
std::vector<mu::detail::PublishedStart> PublishedMusicStarts(harken::EngineMusicSession& session) {
    std::vector<mu::detail::PublishedStart> starts;
    for (const auto& owner : session.trees) {
        if (!owner->activated) continue;
        // Silent starts have reservations but never own an audio operation.
        // Their plan events remain stable until the receipt pass completes.
        for (const auto& instance : owner->plan.instances) {
            if (!instance.silent || instance.actualStart != mu::forever || owner->plan.paused) continue;
            const auto at = owner->transport.ToMixFrame(instance.window.first);
            if (owner->replacedAt && at >= owner->replacedAt) continue;
            const auto& events = owner->plan.events;
            const auto start = std::find_if(events.begin(), events.end(), [&](const auto& event) {
                return event.kind == mu::EventKind::Start && !event.leaf && event.instance == instance.id &&
                    event.attempt == instance.attempt && event.frame == instance.window.first;
            });
            if (start != events.end()) starts.push_back({&owner->plan, &*start, false});
        }
        for (const auto& op : owner->operations) {
            if (!op->published || op->cancelled || op->retired || op->targetDisarmed) continue;
            const auto receipt = op->audio.Receipt();
            if (receipt.key != op->desc.key || (!receipt.locked &&
                (receipt.invalidated != mu::forever || receipt.stopped != mu::forever))) continue;
            for (std::size_t i = 0; i < op->events.size(); ++i) {
                const auto& event = op->events[i];
                if (!op->acknowledged[i] && event.kind == mu::EventKind::Start && !event.leaf)
                    starts.push_back({&owner->plan, &event, receipt.locked});
            }
        }
    }
    return starts;
}

bool HasPendingMusicDraw(const mu::Event& event, const mu::SelectionHistory& history) noexcept {
    return event.kind == mu::EventKind::Start && !event.leaf &&
        std::any_of(history.pending.begin(), history.pending.end(),
            [&](const auto& draw) { return MatchesMusicDraw(event, draw); });
}

bool HasPendingMusicStart(Tree& tree, const mu::SelectionHistory& history, bool closing) noexcept {
    bool pending = false;
    for (const auto& op : tree.operations) {
        if (!op->published || op->retired || (op->cancelled && !op->withdrawnFromCurrentPlan)) continue;
        // A successful Cancel or Disarm already owns the gate. Its reservation
        // may still need repair even after the service has detached.
        bool checked = op->withdrawnFromCurrentPlan;
        for (std::size_t i = 0; i < op->events.size(); ++i) {
            const auto& event = op->events[i];
            if (op->acknowledged[i] || event.kind != mu::EventKind::Start || event.leaf) continue;
            if (!checked) {
                // Race the target CAS only once. An unclaimed gate can already
                // be blocked while its invalidation is awaiting EndQuantum.
                if (closing && op->audio.DisarmTarget(op->desc.key) == VN_OK) op->targetDisarmed = true;
                const auto receipt = op->audio.Receipt();
                if (receipt.key != op->desc.key) break;
                if (receipt.locked) {
                    if (!tree.replacedAt || receipt.targetStarted < tree.replacedAt || receipt.targetStarted == mu::forever)
                        pending = true;
                    break;
                }
                checked = true;
            }
            // Releasing this ticket directly could also erase a later claim
            // on another root. Let the receipt pass withdraw it by instance.
            if ((closing || tree.cancelled || op->withdrawnFromCurrentPlan) && HasPendingMusicDraw(event, history)) {
                pending = true;
                break;
            }
        }
    }
    return pending;
}

void ReleaseMusicHistory(Tree& tree, mu::SelectionHistory& history) noexcept {
    if (!tree.selectionsReserved) return;
    for (const auto& ticket : tree.plan.selections)
        mu::AbandonSelection({mu::EventKind::Start, ticket.attempt, ticket.instance, 0, ticket.start}, history);
    tree.selectionsReserved = false;
}

} // namespace harken_api
