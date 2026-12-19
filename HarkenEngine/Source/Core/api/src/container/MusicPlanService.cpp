#include "MusicPlanService.h"
#include "MusicRuntime.h"
#include "PreparationContext.h"
#include "../control/VoiceControl.h"
#include "harken/media/PackMediaRange.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace harken_api {
namespace {
namespace mu = harken::music;
using mu::U32;
using mu::U64;

U64 SaturatingAdd(U64 frame, U64 delta) noexcept {
    return delta > mu::forever - frame ? mu::forever : frame + delta;
}

// Budget the next publication lead and one complete host service interval.
// The lookahead is expressed in output frames and never changes the Entry.
U64 PreparationThrough(const harken::Engine& engine, U64 first) noexcept {
    const U64 blocks = SaturatingAdd(engine.timelinePool.PublishLeadQuanta(),
        SaturatingAdd(1, std::max<U64>(engine.controlUpdateQuanta, 1)));
    return blocks > mu::forever / engine.config.blockFrames ? mu::forever :
        SaturatingAdd(first, blocks * engine.config.blockFrames);
}

VnResult ResolvePath(harken::Engine& engine, const harken::EngineMusicTree& tree,
    mu::RowsView<mu::MusicPathStep> path, harken::ResolvedPlayablePropertyCutStorageV1& cut) noexcept {
    harken::ResolvedPlayablePropertyCutConfigV1 config{};
    const auto rows = tree.root.demand.maxFullRows;
    if (rows > UINT32_MAX) return VN_BACKPRESSURE;
    config.maxPathRows = static_cast<U32>(std::max<U64>(1, rows));
    config.maxEffectNodes = std::max(1u, engine.config.fxSlotsPerVoice);
    config.maxEffectEdges = config.maxEffectNodes;
    config.maxEffectParams = config.maxEffectNodes * harken::kMaxEffectParamCount;
    if (!cut.Reset(config)) return VN_OUT_OF_MEMORY;
    const auto status = cut.ResolveMusic(tree.view, tree.root.handle->self, path);
    using Status = harken::ResolvedPlayablePropertyCutStatusV1;
    return status == Status::Ok ? VN_OK : status == Status::Capacity ? VN_BACKPRESSURE : VN_BAD_PACK;
}

// A single read cut spans every choice, including variable-bound source rates.
// Capture lazily so a static Track never consumes a variable service slot.
struct MusicInputs {
    harken::Engine& engine;
    const harken::EngineMusicTree& tree;
    const ContainerPreparationContext* action;
    U64 frame;
    mutable ScopedActionVariableReadCut variables;

    MusicInputs(harken::Engine& e, const harken::EngineMusicTree& t, U64 at,
        const ContainerPreparationContext* entry = nullptr) noexcept
        : engine(e), tree(t), action(entry), frame(at), variables{e.variables} {}

    bool Capture() const noexcept {
        if (variables.ref.Valid()) return true;
        auto& service = engine.variables;
        if (!action) {
            const U64 sequence = engine.logicCommits.Current();
            return service.CaptureReadCut(tree.plan.origin.identity.emitter, frame,
                std::max<U64>(sequence, 1), UINT32_MAX, &variables.ref);
        }
        const auto& a = *action;
        const U32 ordinal = a.entry.executionOrdinal;
        if (a.claimedResetOrder.Valid())
            return service.CaptureReadCut(a.emitter, frame, a.claimedResetOrder.Sequence(), ordinal, &variables.ref);
        if (a.deferredParentFiring)
            return service.CaptureActionReadCut(engine, a.emitter, frame, a.deferredChildIdentity, ordinal, &variables.ref);
        return service.CaptureActionReadCut(a.emitter, frame, a.originalSingleIssue, ordinal, &variables.ref);
    }
    VnResult Read(VnVariableId variable, float& value) const noexcept {
        if (!Capture()) return VN_BACKPRESSURE;
        switch (engine.variables.ReadCutReader(variables.ref).Read(variable, &value)) {
        case harken::VariableReadCutValueStatus::Value: return VN_OK;
        case harken::VariableReadCutValueStatus::Missing: return VN_UNKNOWN_ID;
        default: return VN_BACKPRESSURE;
        }
    }
    VnResult InitialPitch(const harken::ResolvedPlayablePropertyCutViewV1& cut,
        harken::KnownCompletionFactsV1& source) const try {
        source.pitchRatio = static_cast<float>(std::exp2(static_cast<double>(cut.pitchCents) / 1200.0));
        if (!std::isfinite(source.pitchRatio) || source.pitchRatio <= 0) return VN_BAD_PACK;
        source.pitchFixed = true;
        const auto count = tree.view.CollectCutVoiceBindings(cut.path, cut.pathCount, nullptr, 0);
        if (count == 0) return VN_OK;
        std::vector<const harken::PackVoiceBinding*> bindings(count);
        if (tree.view.CollectCutVoiceBindings(cut.path, cut.pathCount, bindings.data(), count) != count)
            return VN_BAD_PACK;
        std::vector<harken::TimelineVoiceBindingInstall> pitch;
        for (const auto* input : bindings) {
            if (!input) return VN_BAD_PACK;
            if (input->descriptor.targetId != harken::kTargetVoicePitch) continue;
            auto& output = pitch.emplace_back();
            output.objectId = input->objectId;
            output.bindingId = input->bindingId;
            output.curve = input->curve;
            output.revision = input->revision;
            output.transitionMs = input->descriptor.transitionMs;
            output.targetId = input->descriptor.targetId;
            output.variableId = input->descriptor.variableId;
        }
        if (pitch.empty()) return VN_OK;
        float cents = 0;
        bool changed = false;
        if (!Capture() || !engine.params.TryResolveInitialPitch(source.pitchRatio, pitch,
                engine.variables.ReadCutReader(variables.ref), &cents, &changed)) return VN_BACKPRESSURE;
        const auto ratio = changed ? WireRatioFromCents(cents) : static_cast<double>(source.pitchRatio);
        source.resolvedSourceRatio = ratio * (static_cast<double>(source.sourceRate) / source.mixRate);
        source.endMutationPossible = true;
        return VN_OK;
    } catch (...) {
        harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_OUT_OF_MEMORY;
    }

    VnResult Sound(const harken::PlayableRefV1& ref, mu::RowsView<mu::MusicPathStep> path,
        mu::SoundFacts& out) const noexcept {
        harken::ResolvedPlayablePropertyCutStorageV1 storage;
        const auto status = ResolvePath(engine, tree, path, storage);
        if (status != VN_OK) return status;
        const auto& cut = storage.View();
        if (ref.kind != harken::PlayableKindV1::Sound || cut.leaf.stableId != ref.stableId ||
            cut.leaf.expectedProgramSemanticFingerprint != ref.expectedProgramSemanticFingerprint ||
            cut.leaf.contentRevision != ref.contentRevision) return VN_BAD_PACK;
        harken::PCMRegistry::PackReference reference;
        bool explicitMedia = false;
        const auto token = tree.lease.resourceClosureToken;
        if (engine.packs.LookupExactClosureReference(token, ref.stableId, engine.registry,
                &reference, nullptr, nullptr, &explicitMedia) != VN_OK) return VN_BAD_PACK;
        out = {};
        out.resourceClosureToken = token;
        auto& source = out.source;
        source.mixRate = engine.config.mixRate.SampleRate();
        source.loopCount = cut.loopCount;
        if (const auto range = reference.Range()) {
            // Range metadata is immutable and available without opening a file.
            source.pcmFrameCount = range->frameCount;
            source.loopStartFrame = range->loop.startFrame;
            source.loopEndFrame = range->loop.endFrame ? range->loop.endFrame : range->frameCount;
            source.sourceRate = range->sampleRate;
            out.contentRevision = range->contentRevision;
            out.decodeEpoch = tree.plan.origin.identity.transport;
        } else {
            const auto media = reference.View();
            if (!media.Valid()) return VN_BAD_PACK;
            source.residentExactMedia = true;
            source.pcmFrameCount = media.frames;
            source.loopStartFrame = media.loop.startFrame;
            source.loopEndFrame = media.LoopEndFrame();
            source.sourceRate = media.sampleRate;
            out.contentRevision = media.contentRevision;
        }
        if ((!explicitMedia && ref.contentRevision != out.contentRevision) ||
            !source.sourceRate || !source.pcmFrameCount) return VN_BAD_PACK;
        return InitialPitch(cut, source);
    }

    mu::ReadContext Reader() const noexcept {
        mu::ReadContext reader{};
        reader.context = this;
        reader.mixRate = engine.config.mixRate.SampleRate();
        reader.resourceClosureToken = tree.lease.resourceClosureToken;
        reader.contentRevision = tree.lease.contentRevision;
        reader.ruleRevision = tree.lease.partitionRevision;
        reader.resolve = [](const void* self, const harken::PlayableRefV1& ref, mu::ResolvedNode& node) noexcept {
            return mu::ResolveMusicNode(static_cast<const MusicInputs*>(self)->tree.view, ref, &node);
        };
        reader.variable = [](const void* self, VnVariableId id, float& value) noexcept {
            return static_cast<const MusicInputs*>(self)->Read(id, value);
        };
        reader.sound = [](const void* self, const harken::PlayableRefV1& ref,
                mu::RowsView<mu::MusicPathStep> path, mu::SoundFacts& facts) noexcept {
            return static_cast<const MusicInputs*>(self)->Sound(ref, path, facts);
        };
        reader.queueLoop = [](const void* self, const harken::PlayableRefV1& ref,
                mu::RowsView<mu::MusicPathStep> path, mu::Count& count) noexcept {
            const auto& view = static_cast<const MusicInputs*>(self)->tree.view;
            mu::ResolvedNode node;
            const auto status = mu::ResolveMusicNode(view, ref, &node);
            return status != VN_OK ? status : mu::ResolveQueueLoop(view, node, path.empty() ? nullptr : &path.back(), count);
        };
        return reader;
    }
};

VnResult MakeMusicRecord(harken::Engine& engine, harken::EngineMusicTree& tree,
    const mu::PlannedLeaf& planned, harken::EngineScheduleAggregateChild& child, bool pending) {
    const auto& need = planned.need;
    if (tree.nextOrdinal == UINT32_MAX) return VN_BACKPRESSURE;
    if (need.resourceClosureToken != tree.lease.resourceClosureToken || need.required.first < tree.base ||
        need.required.first >= need.required.last) return VN_BAD_PACK;
    auto leaf = std::make_unique<harken::EngineMusicLeaf>();
    const auto status = ResolvePath(engine, tree, planned.path, leaf->cut);
    if (status != VN_OK) return status;
    child.content = leaf->cut.View().leaf;
    if (child.content.stableId != need.leaf.sound || child.content.kind != harken::PlayableKindV1::Sound)
        return VN_BAD_PACK;
    child.musicLeaf = leaf.get();
    child.pendingEntry = pending;
    child.startOffsetFrames = need.required.first - tree.base;
    child.endOffsetFrames = need.required.last == mu::forever ? mu::forever : need.required.last - tree.base;
    child.stableLeafOrdinal = tree.nextOrdinal++;
    child.properties.propertyRoot = tree.root.handle->self;
    leaf->child = &child;
    leaf->planned = planned;
    leaf->binding.beginFrame = need.required.first;
    leaf->binding.endFrame = need.required.last;
    leaf->binding.receipt = &leaf->receipt;
    tree.leaves.push_back(std::move(leaf));
    return VN_OK;
}

void DiscardUnpublishedTrees(harken::EngineMusicSession& session) noexcept {
    std::erase_if(session.trees, [&](auto& tree) {
        if (tree.use_count() != 1 || !tree->operations.empty()) return false;
        if (tree->selectionsReserved)
            for (const auto& ticket : tree->plan.selections) mu::AbandonSelections(ticket.attempt, session.history);
        return true;
    });
}
} // namespace

VnResult PrepareMusicTree(ContainerPreparationContext& context,
    const harken::music::ResolvedNode& node, harken::EngineActionPlayScratch& scratch) noexcept try {
    auto& engine = *context.engine;
    if (!scratch.packLeaseOwned || !node || context.startFrame == mu::forever) return VN_BAD_PACK;
    if (!engine.musicSession) engine.musicSession = std::make_shared<harken::EngineMusicSession>();
    auto& session = *engine.musicSession;
    DiscardUnpublishedTrees(session);
    if (!session.nextTree) return VN_BACKPRESSURE;
    auto aggregate = std::make_unique<harken::EngineScheduleAggregateState>();
    aggregate->musicTree = std::make_unique<harken::EngineMusicTreeState>();
    auto& tree = aggregate->musicTree->tree;
    tree = std::make_shared<harken::EngineMusicTree>();
    tree->view = scratch.packPlaybackView;
    tree->lease = scratch.packLease;
    tree->root = node;
    tree->base = context.startFrame;
    tree->through = PreparationThrough(engine, tree->base);
    mu::Locate request{};
    request.root = context.root;
    request.service = {tree->base, tree->through};
    request.hardEnd = context.endFrame;
    auto& id = request.identity;
    id.project = tree->view.ProjectId();
    id.world = tree->lease.compositeGeneration;
    id.emitter = context.emitter;
    id.callerSeed = context.callerSeed;
    id.firing = context.actionFiring;
    id.root = session.nextTree++;
    id.commitSequence = context.materializationSequence ? context.materializationSequence :
        context.originalSingleIssue.Valid() ? context.originalSingleIssue.Sequence() : context.deferredChildIdentity.Sequence();
    id.executionOrdinal = context.entry.executionOrdinal;
    tree->plan.origin = request;
    MusicInputs inputs{engine, *tree, context.ReadFrame(context.startFrame), &context};
    mu::TreePlan planned;
    const auto status = mu::LocateAt(inputs.Reader(), request, session.history, planned);
    if (status != VN_OK) return status;
    tree->plan = std::move(planned);
    // Forecasts beyond the service interval own neither a voice nor a draw.
    auto& children = aggregate->children;
    children.reserve(tree->plan.leaves.size());
    for (const auto& leaf : tree->plan.leaves) {
        if (leaf.need.required.first >= tree->through || leaf.need.required.last <= tree->base) continue;
        const bool pending = leaf.need.required.first > tree->base &&
            leaf.need.required.first >= engine.timelinePool.WindowEndFrame();
        const auto created = MakeMusicRecord(engine, *tree, leaf, children.emplace_back(), pending);
        if (created != VN_OK) return created;
    }
    session.trees.push_back(tree);
    const auto reserved = mu::ReserveSelections(tree->plan, session.history);
    if (reserved != VN_OK) {
        session.trees.pop_back();
        return reserved;
    }
    tree->selectionsReserved = true;
    scratch.storage.scheduleAggregatePlan = std::move(aggregate);
    return VN_OK;
} catch (...) {
    harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
    return VN_OUT_OF_MEMORY;
}

const harken::ResolvedPlayablePropertyCutStorageV1* PreparedMusicPath(
    const harken::EngineMusicLeaf& leaf, const harken::PlayableRefV1& sound) noexcept {
    const auto& expected = leaf.cut.View().leaf;
    return sound.kind == expected.kind && sound.stableId == expected.stableId &&
        sound.contentRevision == expected.contentRevision &&
        sound.expectedProgramSemanticFingerprint == expected.expectedProgramSemanticFingerprint &&
        sound.routeStableId == expected.routeStableId &&
        sound.compatibilityFingerprint == expected.compatibilityFingerprint ? &leaf.cut : nullptr;
}

const harken::KnownCompletionFactsV1& PreparedMusicSource(const harken::EngineMusicLeaf& leaf) noexcept {
    return leaf.planned.need.source;
}

void BindMusicInstallation(harken::EngineMusicLeaf& leaf, harken::TimelineSemanticTarget& target,
    std::optional<harken::music::MusicInstallScope>& scope) noexcept {
    for (const auto& step : leaf.planned.path) {
        if (step.occurrenceOrdinal != mu::absent) target.occurrenceOrdinal = step.occurrenceOrdinal;
        if (step.clipId != VnObjectId{}) {
            target.trackId = step.ownerId;
            target.clipId = step.clipId;
        }
    }
    scope.emplace(leaf.media.get(), leaf.media ? &leaf.proof : nullptr, &leaf.binding);
}

} // namespace harken_api
