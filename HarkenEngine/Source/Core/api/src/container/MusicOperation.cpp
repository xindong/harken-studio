#include "MusicOperation.h"

#include <algorithm>
#include <cmath>

namespace harken_api {
namespace {
namespace mu = harken::music;
using mu::U64;
using mu::I64;

double PhaseAt(const mu::GainWindow& gain, I64 frame) noexcept {
    const bool anchored = gain.originalLast > gain.originalFirst;
    const double first = anchored ? gain.originalFirst : gain.first;
    const double last = anchored ? gain.originalLast : gain.last;
    if (last <= first) return 1.0;
    double at = static_cast<double>(frame);
    if (anchored && gain.first > gain.originalFirst && frame < gain.sync && gain.sync > gain.first) {
        const double end = std::min(gain.sync, gain.originalLast);
        at = first + (end - first) * ((at - gain.first) / (static_cast<double>(gain.sync) - gain.first));
    }
    return std::clamp((at - first) / (last - first), 0.0, 1.0);
}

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
        segment.phaseBegin = PhaseAt(gain, a);
        segment.phaseEnd = PhaseAt(gain, b);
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

Op& Operation(Tree& tree, const mu::Attempt& attempt, Purpose purpose, U64 at) {
    for (auto& op : tree.operations) {
        if (op->attempt == attempt && op->purpose == purpose && op->anchor == at &&
            !op->retired && !op->cancelled) return *op;
    }
    auto& op = *tree.operations.emplace_back(std::make_unique<Op>());
    op.attempt = attempt;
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
        const auto* change = Transition(plan, gain.owner);
        const bool source = change && gain.kind == mu::GainKind::FadeOut;
        const bool region = gain.kind == mu::GainKind::Region;
        if (role == mu::MusicVoiceRole::Source && (!source || change->attempt != op.attempt)) continue;
        if (role == mu::MusicVoiceRole::Target && (source || region || gain.kind == mu::GainKind::Restore)) continue;
        if (role == mu::MusicVoiceRole::Gain && !region) continue;
        const auto result = AppendMusicGain(op, index, gain, curveId++, source);
        if (result != VN_OK) return result;
    }
    return VN_OK;
}

U64 LockFrame(const mu::Change& change) noexcept {
    return change.lock == mu::forever ? change.sync : change.lock;
}

VnResult StageTransition(Tree& tree, const mu::Change& change, U64 now) {
    const auto lock = LockFrame(change);
    if (lock < now || change.stage == mu::ChangeStage::Cancelled || change.stage == mu::ChangeStage::Complete ||
        std::min(change.firstExecution, lock) >= tree.through) return VN_OK;
    auto& op = Operation(tree, change.attempt, Purpose::Transition, lock);
    if (op.published) return VN_OK;
    op.desc.sourceFrame = change.firstExecution;
    op.desc.syncFrame = change.sync;
    op.desc.hardEndFrame = change.hardEnd;
    for (const auto& planned : tree.plan.leaves) {
        auto* leaf = FindMember(tree, planned);
        if (!leaf || !leaf->binding.render) continue;
        const auto& need = planned.need;
        if (change.source && DescendsFrom(tree.plan, need.instance, change.source)) {
            if (need.required.first >= change.sourceEnd || leaf->child->resourcesReleased) continue;
            const auto status = AddBinding(op, *leaf, planned, mu::MusicVoiceRole::Source,
                change.sourceEnd, tree.plan);
            if (status != VN_OK) return status;
        }
    }
    return VN_OK;
}

VnResult StageEntry(Tree& tree, const mu::PlannedLeaf& planned, U64 now) {
    auto* leaf = FindMember(tree, planned);
    if (!leaf || leaf->installed || !leaf->binding.render) return VN_OK;
    const auto& need = planned.need;
    if (need.required.first < now) return VN_BACKPRESSURE;
    const auto* change = Transition(tree.plan, need.attempt.op);
    const bool atLock = change && change->attempt == need.attempt && LockFrame(*change) == need.required.first;
    auto& op = Operation(tree, need.attempt, atLock ? Purpose::Transition : Purpose::Entry, need.required.first);
    if (op.published) return VN_STALE_HANDLE;
    const auto status = AddBinding(op, *leaf, planned, mu::MusicVoiceRole::Target, leaf->binding.endFrame, tree.plan);
    if (status != VN_OK) return status;
    const auto region = [](const auto& g) { return g.kind == mu::GainKind::Region; };
    if (std::any_of(planned.gains.begin(), planned.gains.end(), region)) {
        auto& gain = Operation(tree, need.attempt, Purpose::Region, need.required.first);
        if (gain.published) return VN_STALE_HANDLE;
        return AddBinding(gain, *leaf, planned, mu::MusicVoiceRole::Gain, mu::forever, tree.plan);
    }
    return VN_OK;
}

void AttachEvent(Tree& tree, const mu::Event& event, U64 now) {
    if (event.frame < now || event.frame == mu::forever) return;
    const auto* change = Transition(tree.plan, event.attempt.op);
    const bool associated = change && change->attempt == event.attempt &&
        std::min(change->firstExecution, LockFrame(*change)) < tree.through;
    if (event.frame >= tree.through && !associated) return;
    for (const auto& op : tree.operations) {
        if (op->cancelled || op->retired) continue;
        if (std::any_of(op->events.begin(), op->events.end(),
                [&](const auto& known) { return SameEvent(event, known); })) return;
    }
    const bool start = event.kind == mu::EventKind::Start;
    const bool useTransition = associated && ((event.kind == mu::EventKind::Sync && event.frame == change->sync) ||
        (event.kind == mu::EventKind::Fade && event.frame == change->firstExecution) ||
        (start && event.frame == LockFrame(*change)));
    const auto purpose = useTransition ? Purpose::Transition : start ? Purpose::Entry : Purpose::Clock;
    auto& op = Operation(tree, event.attempt, purpose, useTransition ? LockFrame(*change) : event.frame);
    op.events.push_back(event);
    op.acknowledged.push_back(false);
}
} // namespace

bool MusicLeafIncluded(const mu::TreePlan& plan, const mu::PlannedLeaf& leaf, U64 through) noexcept {
    if (leaf.need.required.first < through) return true;
    const auto* change = Transition(plan, leaf.need.attempt.op);
    return change && change->attempt == leaf.need.attempt && change->firstExecution < through &&
        leaf.need.required.first == LockFrame(*change);
}

VnResult StageMusicOperations(Tree& tree, U64 now, std::vector<mu::MusicAudioOperation*>& pending) {
    for (const auto& change : tree.plan.changes) {
        const auto status = StageTransition(tree, change, now);
        if (status != VN_OK) return status;
    }
    for (const auto& leaf : tree.plan.leaves) {
        const auto status = StageEntry(tree, leaf, now);
        if (status != VN_OK) return status;
    }
    for (const auto& event : tree.plan.events) AttachEvent(tree, event, now);
    for (const auto& op : tree.operations) {
        if (op->published || op->cancelled || op->retired) continue;
        for (std::size_t i = 0; i < op->bindings.size(); ++i) op->bindings[i].gains = op->gains[i];
        op->desc.bindings = op->bindings;
        if (op->desc.key.sequence == 0) return VN_BACKPRESSURE;
        const auto status = op->audio.Prepare(op->desc);
        if (status != VN_OK) return status;
        pending.push_back(&op->audio);
    }
    return VN_OK;
}

VnResult ReserveMusicHistory(const mu::TreePlan& plan, U64 through, mu::SelectionHistory& history) {
    if (plan.selections.empty()) return VN_OK;
    if (std::all_of(plan.selections.begin(), plan.selections.end(),
            [through](const auto& t) { return t.start < through; })) return mu::ReserveSelections(plan, history);
    mu::TreePlan ready;
    for (const auto& ticket : plan.selections) {
        if (ticket.start >= through) continue;
        const auto instance = std::find_if(plan.instances.begin(), plan.instances.end(), [&](const auto& i) {
            return i.id == ticket.instance && i.attempt == ticket.attempt;
        });
        if (instance == plan.instances.end()) return VN_STALE_HANDLE;
        ready.instances.push_back(*instance);
        ready.selections.push_back(ticket);
    }
    return mu::ReserveSelections(ready, history);
}

void ReleaseMusicHistory(Tree& tree, mu::SelectionHistory& history) noexcept {
    if (!tree.selectionsReserved) return;
    for (const auto& ticket : tree.plan.selections) mu::AbandonSelections(ticket.attempt, history);
    tree.selectionsReserved = false;
}

} // namespace harken_api
