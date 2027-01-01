#include "MusicPlanService.h"
#include "MusicActionHistory.h"
#include "MusicOperation.h"
#include "MusicJournal.h"
#include "QueueContinuation.h"
#include "PreparationContext.h"
#include "../control/Audibility.h"
#include "../control/VoiceControl.h"
#include "../TimelineControl.h"
#include "../schedule/TimelineWorker.h"
#include "../playback/StreamPreparation.h"
#include "harken/abi/TimelineStopContract.h"
#include "harken/media/PackMediaRange.h"
#include "harken/core/detail/MusicPath.h"
#include "harken/core/detail/MusicSelectionRecovery.h"
#include "harken/core/MusicTime.h"
#include "harken/core/ResamplerAdvance.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <tuple>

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

using MusicSource = harken::EngineMusicSource;
using MusicTree = harken::EngineMusicTree;

mu::Service PlanningWindow(const MusicTree& tree, U64 now, U64 through, U64 work = mu::forever) noexcept {
    // Allow a forecast as wide as the largest render table, even with a
    // smaller device quota. Pending, silent and serial items are not voices.
    constexpr U64 endpoints = harken::VoiceCapacityModel::kMaxRenderVoices;
    // Charge expanded occurrences, not nesting. Keep one full authored path
    // in addition to a Segment, Track, Container and Sound per endpoint.
    const auto depth = std::max(tree.root.demand.maxSelectionSteps, tree.original.root.demand.maxSelectionSteps);
    const auto instances = SaturatingAdd(SaturatingAdd(depth, 1), 4 * endpoints);
    return {now, through, work, instances, endpoints, VN_PACK_RESIDENT_CAPACITY};
}

const MusicSource* SourceFor(const MusicTree& tree, U64 token) noexcept {
    if (!token) return nullptr;
    if (tree.lease.resourceClosureToken == token) return &tree;
    if (tree.original.lease.resourceClosureToken == token) return &tree.original;
    for (const auto& version : tree.versions)
        if (version->source.lease.resourceClosureToken == token) return &version->source;
    return nullptr;
}

mu::MusicPathSources Sources(const MusicTree& tree) noexcept {
    return {&tree, [](const void* self, U64 token) noexcept -> const harken::PackPlaybackView* {
        const auto* owner = SourceFor(*static_cast<const MusicTree*>(self), token);
        return owner ? &owner->view : nullptr;
    }};
}

VnResult ResolvePath(harken::Engine& engine, const MusicTree& tree, const MusicSource& score,
    mu::RowsView<mu::MusicPathStep> path, harken::ResolvedPlayablePropertyCutStorageV1& cut) noexcept {
    harken::ResolvedPlayablePropertyCutConfigV1 config{};
    const auto rows = mu::MusicPathRows(score.view, score.root.handle->self, path, Sources(tree));
    if (!rows) return VN_BAD_PACK;
    if (rows > UINT32_MAX) return VN_BACKPRESSURE;
    config.maxPathRows = static_cast<U32>(rows);
    config.maxEffectNodes = std::max(1u, engine.config.fxSlotsPerVoice);
    config.maxEffectEdges = config.maxEffectNodes;
    config.maxEffectParams = config.maxEffectNodes * harken::kMaxEffectParamCount;
    if (!cut.Reset(config)) return VN_OUT_OF_MEMORY;
    const auto status = cut.ResolveMusic(score.view, score.root.handle->self, path, Sources(tree));
    using Status = harken::ResolvedPlayablePropertyCutStatusV1;
    return status == Status::Ok ? VN_OK : status == Status::Capacity ? VN_BACKPRESSURE : VN_BAD_PACK;
}

// The cut contains one definition per step, optional occurrence rows,
// then the Sound. Inline ancestors use the root owner's snapshot.
VnResult MusicBindings(const MusicTree& tree, const MusicSource& score,
    mu::RowsView<mu::MusicPathStep> path, const harken::ResolvedPlayablePropertyCutViewV1& cut,
    std::vector<const harken::PackVoiceBinding*>& bindings) {
    auto depth = path.size();
    const auto* owner = &score;
    for (auto i = cut.pathCount; i; --i) {
        const auto& row = cut.path[i - 1];
        const harken::PackVoiceBinding* first = nullptr;
        const auto count = owner->view.ResolveVoiceBindings(row.stableId, &first, 1);
        if (count) {
            if (!first) return VN_BAD_PACK;
            if (count == 1 && first->bindingId == VnObjectId{}) return VN_OK;
            bindings.resize(count);
            return owner->view.ResolveVoiceBindings(row.stableId, bindings.data(), count) == count
                ? VN_OK : VN_BAD_PACK;
        }
        if (depth && row.rowKind == harken::ResolvedPlayablePathRowKindV1::Definition) {
            const auto token = path[--depth].ownerClosureToken;
            owner = token ? SourceFor(tree, token) : &score;
            if (!owner) return VN_STALE_HANDLE;
        }
    }
    return VN_OK;
}

void EnqueueMusicWrite(void* context, const harken::VariableScopeKey& scope, VnVariableId variable,
    U64 received, U64 due, harken::LogicCommitSequence sequence, U32 ordinal) noexcept;

// A single read cut spans every choice, including variable-bound source rates.
// Capture lazily so a static Track never consumes a variable service slot.
struct MusicInputs {
    harken::Engine& engine;
    harken::EngineMusicTree& tree;
    const ContainerPreparationContext* action;
    U64 frame;
    mutable ScopedActionVariableReadCut variables;
    bool retryable = false;

    struct Access {
        const MusicInputs& inputs;
        const MusicSource& score;
    };
    Access primary{*this, tree};
    mutable std::vector<std::unique_ptr<Access>> retained;

    MusicInputs(harken::Engine& e, harken::EngineMusicTree& t, U64 at,
        const ContainerPreparationContext* entry = nullptr) noexcept
        : engine(e), tree(t), action(entry), frame(at), variables{e.variables} {}

    bool Capture() const noexcept {
        if (variables.ref.Valid()) return true;
        auto& service = engine.variables;
        if (!action) {
            const U64 sequence = engine.logicCommits.Current();
            // A late write still selects by its requested order. The source
            // and its successor take pitch from the same writable page.
            const auto page = retryable ? std::max(frame, service.EarliestReadCutFrame(engine)) : frame;
            return service.CaptureReadCut(tree.plan.origin.identity.emitter, page,
                std::max<U64>(sequence, 1), UINT32_MAX, &variables.ref);
        }
        const auto& a = *action;
        const U32 ordinal = a.entry.executionOrdinal;
        if (a.claimedResetOrder.Valid())
            return service.CaptureReadCut(a.emitter, frame, a.claimedResetOrder.Sequence(), ordinal, &variables.ref);
        if (a.deferredParentFiring)
            return service.CaptureActionReadCut(engine, a.emitter, frame, a.deferredChildIdentity, ordinal, &variables.ref);
        // Deferred materialization runs after the original Post's ticket
        // has expired. Read at the accepted order checked by admission.
        if (a.materializingDeferred && !a.originalSingleIssue.Valid() && !a.deferredChildIdentity.HasPreparation() &&
            a.preparedDeferredSequence && a.preparedDeferredSequence == a.materializationSequence &&
            a.preparedDeferredRoot == a.propertyRoot.stableId)
            return service.CaptureReadCut(a.emitter, frame, a.preparedDeferredSequence, ordinal, &variables.ref);
        return service.CaptureActionReadCut(a.emitter, frame, a.originalSingleIssue, ordinal, &variables.ref);
    }
    VnResult Observe(VnVariableId variable) const noexcept {
        if (std::find(tree.inputs.begin(), tree.inputs.end(), variable) == tree.inputs.end()) {
            try {
                tree.inputs.push_back(variable);
                if (tree.writes.capacity() == 0)
                    tree.writes.reserve(engine.timelinePool.PageCount() + 1ull);
                // A delayed write can predate this root, seek or newly selected
                // branch. The initial cut covers only orders already due.
                engine.variables.VisitFutureWrites(variable, frame, &tree, EnqueueMusicWrite);
            } catch (...) {
                harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
                return VN_OUT_OF_MEMORY;
            }
        }
        return VN_OK;
    }
    VnResult Read(VnVariableId variable, float& value) const noexcept {
        if (const auto rc = Observe(variable); rc != VN_OK) return rc;
        if (retryable) {
            for (const auto& [id, snapshot] : tree.retryValues) if (variable == id) {
                value = snapshot;
                return VN_OK;
            }
            // A late control tick can move a variable's audio page past its
            // requested frame. Live decisions use the accepted order at that
            // frame, excluding later requests even if their pages are ready.
            if (!engine.variables.ScheduledValue(tree.plan.origin.identity.emitter, variable, frame, &value))
                return VN_UNKNOWN_ID;
            try {
                tree.retryValues.emplace_back(variable, value);
            } catch (...) {
                harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
                return VN_OUT_OF_MEMORY;
            }
            return VN_OK;
        }
        if (!Capture()) return VN_BACKPRESSURE;
        switch (engine.variables.ReadCutReader(variables.ref).Read(variable, &value)) {
        case harken::VariableReadCutValueStatus::Value:
            if (action) action->ApplyDeferredVariables(&variable, 1, &value);
            return VN_OK;
        case harken::VariableReadCutValueStatus::Missing: return VN_UNKNOWN_ID;
        default: return VN_BACKPRESSURE;
        }
    }
    VnResult InitialPitch(const MusicSource& score, mu::RowsView<mu::MusicPathStep> path,
        const harken::ResolvedPlayablePropertyCutViewV1& cut,
        harken::KnownCompletionFactsV1& source) const try {
        source.pitchRatio = static_cast<float>(std::exp2(static_cast<double>(cut.pitchCents) / 1200.0));
        if (!std::isfinite(source.pitchRatio) || source.pitchRatio <= 0) return VN_BAD_PACK;
        source.pitchFixed = true;
        std::vector<const harken::PackVoiceBinding*> bindings;
        const auto status = MusicBindings(tree, score, path, cut, bindings);
        if (status != VN_OK || bindings.empty()) return status;
        tree.hasVoiceBindings = true;
        return ResolvePitch(bindings, source);
    } catch (...) {
        harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_OUT_OF_MEMORY;
    }
    VnResult ResolvePitch(const std::vector<const harken::PackVoiceBinding*>& bindings,
                          harken::KnownCompletionFactsV1& source) const {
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
        source.endMutationPossible = std::any_of(pitch.begin(), pitch.end(), [](const auto& binding) {
            const auto& curve = binding.curve;
            const auto y = curve.points[0].y;
            for (U32 i = 1; i < curve.pointCount; ++i) {
                const auto& handles = curve.handles[i - 1];
                if (curve.points[i].y != y || handles.h1y != y || handles.h2y != y) return true;
            }
            return false;
        });
        source.pitchFixed = !source.endMutationPossible;
        if (source.endMutationPossible) for (const auto& binding : pitch) {
            if (const auto rc = Observe(binding.variableId); rc != VN_OK) return rc;
        }
        return VN_OK;
    }

    mutable bool awaitingLocation = false;
    mutable harken::EngineMusicLocation* blocked = nullptr;

    void DiscardOtherOpens() const noexcept {
        std::erase_if(tree.locations, [&](const auto& item) {
            return item->pending && item.get() != blocked;
        });
    }

    VnResult ExternalSource(const MusicSource& score,
        const std::shared_ptr<const harken::PackMediaRange>& range,
        VnObjectId sound, mu::SoundFacts& out) const noexcept try {
        auto& locations = tree.locations;
        const auto found = std::find_if(locations.begin(), locations.end(), [&](const auto& item) {
            return item->token == out.resourceClosureToken && item->sound == sound && item->locator == range;
        });
        auto& item = found != locations.end() ? **found :
            *locations.emplace_back(std::make_unique<harken::EngineMusicLocation>());
        if (!item.lease) {
            item.token = out.resourceClosureToken;
            item.sound = sound;
            item.locator = range;
            // Action admission uses the worker's durable retry identity. Live
            // branches and seeks instead hold a cancellable, tree-owned job.
            const auto status = action ?
                harken::detail::ResolveScheduledStream(engine, score.lease, range, &item.facts, &item.lease) :
                engine.streams.ResolvePackSource(range, &item.facts, &item.lease, &item.pending, &awaitingLocation);
            if (status != VN_OK) {
                blocked = &item;
                if (status != VN_BACKPRESSURE) item.pending.reset();
                return status;
            }
            item.pending.reset();
        }
        const auto& facts = item.facts;
        out.source.pcmFrameCount = facts.frameCount;
        out.source.loopStartFrame = facts.loopStartFrame;
        out.source.loopEndFrame = facts.loopEndFrame ? facts.loopEndFrame : facts.frameCount;
        out.source.sourceRate = facts.sampleRate;
        out.contentRevision = facts.contentRevision;
        out.sourceGeneration = facts.sourceGeneration;
        return VN_OK;
    } catch (...) {
        harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::StreamStorage);
        return VN_OUT_OF_MEMORY;
    }

    VnResult Sound(const MusicSource& score, const harken::PlayableRefV1& ref, mu::RowsView<mu::MusicPathStep> path,
        mu::SoundFacts& out) const noexcept {
        harken::ResolvedPlayablePropertyCutStorageV1 storage;
        const auto status = ResolvePath(engine, tree, score, path, storage);
        if (status != VN_OK) return status;
        const auto& cut = storage.View();
        if (ref.kind != harken::PlayableKindV1::Sound || cut.leaf.stableId != ref.stableId ||
            cut.leaf.expectedProgramSemanticFingerprint != ref.expectedProgramSemanticFingerprint ||
            cut.leaf.contentRevision != ref.contentRevision) return VN_BAD_PACK;
        harken::PCMRegistry::PackReference reference;
        bool explicitMedia = false;
        const auto token = score.lease.resourceClosureToken;
        if (engine.packs.LookupExactClosureReference(token, ref.stableId, engine.registry,
                &reference, nullptr, nullptr, &explicitMedia) != VN_OK) return VN_BAD_PACK;
        out = {};
        out.resourceClosureToken = token;
        auto& source = out.source;
        source.mixRate = engine.config.mixRate.SampleRate();
        source.loopCount = cut.loopCount;
        if (const auto range = reference.Range()) {
            if (range->external) {
                const auto resolved = ExternalSource(score, range, ref.stableId, out);
                if (resolved != VN_OK) return resolved;
            } else {
                source.pcmFrameCount = range->frameCount;
                source.loopStartFrame = range->loop.startFrame;
                source.loopEndFrame = range->loop.endFrame ? range->loop.endFrame : range->frameCount;
                source.sourceRate = range->sampleRate;
                out.contentRevision = range->contentRevision;
            }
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
        return InitialPitch(score, path, cut, source);
    }

    VnResult Latest(const MusicSource& previousOwner, const harken::PlayableRefV1& previous,
        harken::PlayableRefV1& current, mu::ResolvedNode& node) const noexcept {
        using Property = harken::playableproperties::ContentPropertyKindV1;
        const auto kind = static_cast<Property>(1u + static_cast<U32>(previous.kind));
        const auto id = previous.stableId;
        const auto old = previousOwner.view.ResolveProgramSource(kind, id);
        const auto live = tree.view.ResolveProgramSource(kind, id);
        const auto* property = tree.view.ResolveProperty(kind, id);
        if (!property || !old.ownerStableId || old.ownerStableId != live.ownerStableId)
            return VN_STALE_HANDLE;
        current = {previous.kind, 0, id, property->programSemanticFingerprint, property->contentRevision,
                   property->routeStableId, property->compatibilityFingerprint};
        node = {};
        if (current.kind == harken::PlayableKindV1::Sound) return VN_OK;
        return mu::ResolveMusicNode(tree.view, current, &node);
    }

    VnResult Borrow(U64 token, mu::ReadContext& out) const noexcept try {
        if (token == tree.lease.resourceClosureToken) {
            out = Reader();
            return VN_OK;
        }
        for (const auto& access : retained) {
            if (access->score.lease.resourceClosureToken != token) continue;
            out = Reader(access.get());
            return VN_OK;
        }
        const auto* score = SourceFor(tree, token);
        if (!score) return VN_STALE_HANDLE;
        auto& access = retained.emplace_back(std::make_unique<Access>(Access{*this, *score}));
        out = Reader(access.get());
        return VN_OK;
    } catch (...) {
        harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
        return VN_OUT_OF_MEMORY;
    }

    mu::ReadContext Reader(const Access* alternate = nullptr) const noexcept {
        const auto& access = alternate ? *alternate : primary;
        mu::ReadContext reader{};
        reader.context = &access;
        reader.mixRate = engine.config.mixRate.SampleRate();
        reader.resourceClosureToken = access.score.lease.resourceClosureToken;
        reader.contentRevision = access.score.lease.contentRevision;
        reader.ruleRevision = access.score.lease.partitionRevision;
        reader.resolve = [](const void* self, const harken::PlayableRefV1& ref, mu::ResolvedNode& node) noexcept {
            return mu::ResolveMusicNode(static_cast<const Access*>(self)->score.view, ref, &node);
        };
        reader.variable = [](const void* self, VnVariableId id, float& value) noexcept {
            return static_cast<const Access*>(self)->inputs.Read(id, value);
        };
        reader.sound = [](const void* self, const harken::PlayableRefV1& ref,
                mu::RowsView<mu::MusicPathStep> path, mu::SoundFacts& facts) noexcept {
            const auto& access = *static_cast<const Access*>(self);
            return access.inputs.Sound(access.score, ref, path, facts);
        };
        reader.queueLoop = [](const void* self, const harken::PlayableRefV1& ref,
                mu::RowsView<mu::MusicPathStep> path, mu::Count& count) noexcept {
            const auto& access = *static_cast<const Access*>(self);
            const auto& view = access.score.view;
            mu::ResolvedNode node;
            const auto status = mu::ResolveMusicNode(view, ref, &node);
            return status != VN_OK ? status : mu::ResolveQueueLoop(view, node,
                path.empty() ? nullptr : &path.back(), count, Sources(access.inputs.tree));
        };
        if (tree.versions.empty()) return reader;
        reader.forClosure = [](const void* self, U64 token, mu::ReadContext& out) noexcept {
            return static_cast<const Access*>(self)->inputs.Borrow(token, out);
        };
        // An explicitly retained subtree must stay entirely on its borrowed
        // reader. Only the current reader may request a revision upgrade.
        if (alternate) return reader;
        reader.latest = [](const void* self, const harken::PlayableRefV1& previous,
                harken::PlayableRefV1& current, mu::ResolvedNode& node) noexcept {
            const auto& inputs = static_cast<const Access*>(self)->inputs;
            return inputs.Latest(inputs.tree.original, previous, current, node);
        };
        reader.latestFrom = [](const void* self, U64 token, const harken::PlayableRefV1& previous,
                harken::PlayableRefV1& current, mu::ResolvedNode& node) noexcept -> VnResult {
            const auto& inputs = static_cast<const Access*>(self)->inputs;
            const auto* prior = SourceFor(inputs.tree, token);
            return prior ? inputs.Latest(*prior, previous, current, node) : VN_STALE_HANDLE;
        };
        return reader;
    }
};

// Admission and installation must agree about how long a voice can
// own its decoder. A pitch forecast is not a release guarantee.
U64 BindingEnd(const mu::PlannedLeaf& leaf) noexcept {
    const auto& source = leaf.need.source;
    return source.endMutationPossible && source.loopCount ? leaf.hardEnd : leaf.originalLast;
}

VnResult MakeMusicRecord(harken::Engine& engine, harken::EngineMusicTree& tree,
    const mu::PlannedLeaf& planned, harken::EngineScheduleAggregateChild& child, bool pending) {
    const auto& need = planned.need;
    if (tree.nextOrdinal == UINT32_MAX) return VN_BACKPRESSURE;
    const auto* source = SourceFor(tree, need.resourceClosureToken);
    if (!source || need.required.first < tree.base || need.required.first >= need.required.last)
        return VN_BAD_PACK;
    auto leaf = std::make_unique<harken::EngineMusicLeaf>();
    leaf->lease = source->lease;
    leaf->view = source->view;
    const auto status = ResolvePath(engine, tree, *source, planned.path, leaf->cut);
    if (status != VN_OK) return status;
    const auto bindings = MusicBindings(tree, *source, planned.path, leaf->cut.View(), leaf->bindings);
    if (bindings != VN_OK) return bindings;
    child.content = leaf->cut.View().leaf;
    if (child.content.stableId != need.leaf.sound || child.content.kind != harken::PlayableKindV1::Sound)
        return VN_BAD_PACK;
    child.musicLeaf = leaf.get();
    child.pendingEntry = pending;
    child.startOffsetFrames = need.required.first - tree.base;
    // A hardware-frame deadline would keep running while this transport is frozen.
    child.endOffsetFrames = mu::forever;
    child.stableLeafOrdinal = tree.nextOrdinal++;
    child.properties.propertyRoot = source->root.handle->self;
    leaf->child = &child;
    leaf->planned = planned;
    leaf->transport = &tree.transport;
    leaf->binding.beginFrame = need.required.first;
    leaf->receipt.followPitch = need.source.endMutationPossible;
    leaf->binding.endFrame = BindingEnd(planned);
    leaf->binding.receipt = &leaf->receipt;
    tree.leaves.push_back(std::move(leaf));
    return VN_OK;
}

void EnqueueMusicWrite(void* context, const harken::VariableScopeKey& scope, VnVariableId variable,
    U64 received, U64 due, harken::LogicCommitSequence sequence, U32 ordinal) noexcept {
    auto& tree = *static_cast<harken::EngineMusicTree*>(context);
    const auto emitter = scope.scope == harken::VariableScopeV1::Global ? VnEmitterHandle{} :
        (static_cast<U64>(scope.emitterGeneration) << 32) | scope.emitterSlot;
    const auto& id = tree.plan.origin.identity;
    if (tree.cancelled || tree.failed || (emitter && id.emitter != emitter) ||
        (id.commitSequence == sequence && ordinal < id.executionOrdinal && due <= tree.base) ||
        std::find(tree.inputs.begin(), tree.inputs.end(), variable) == tree.inputs.end()) return;
    harken::EngineMusicWrite write{variable, emitter, received, due, sequence, ordinal};
    write.logicalReceived = tree.transport.ToLogicalFrame(received);
    if (tree.plan.paused) write.logicalReceived = std::min(write.logicalReceived, tree.pauseAt);
    if (tree.controlState == VN_MUSIC_ACTION_RESUMING && due <= tree.controlAt)
        write.logicalDue = tree.pauseAt;
    // A control transaction is observed as one cut. Multiple writes for
    // the same output boundary determine the final value together.
    const auto found = std::find_if(tree.writes.begin(), tree.writes.end(),
        [due](const auto& previous) { return previous.due == due; });
    if (found != tree.writes.end()) {
        if (std::tie(sequence, ordinal) >= std::tie(found->sequence, found->ordinal)) *found = write;
        ++tree.coalesced;
    } else if (tree.writes.size() < tree.writes.capacity()) {
        tree.writes.push_back(write);
    } else {
        // The variable service retains the values. Read the whole cut on
        // wake even if more scheduled orders arrived than writable pages.
        if (!tree.refresh || due < tree.refresh->due) tree.refresh = write;
        ++tree.coalesced;
    }
}

void NoteMusicWrite(void* context, const harken::VariableScopeKey& scope, VnVariableId variable,
    U64 received, U64 due, harken::LogicCommitSequence sequence, U32 ordinal) noexcept {
    auto& engine = *static_cast<harken::Engine*>(context);
    if (!engine.musicSession) return;
    for (const auto& owned : engine.musicSession->trees)
        EnqueueMusicWrite(owned.get(), scope, variable, received, due, sequence, ordinal);
}

void DiscardUnpublishedTrees(harken::EngineMusicSession& session) noexcept {
    std::erase_if(session.trees, [&](auto& tree) {
        if (tree.use_count() != 1 || tree->activated) return false;
        ReleaseMusicHistory(*tree, session.history);
        return true;
    });
}
} // namespace

// Deferred preparation can commit the first streamed Start exactly at the
// exclusive publication cutoff. Include only that occupied page, subject to
// the same deferred, aggregate and arm blockers as the original request.
U64 IncludeCommittedMusicStart(const harken::Engine& engine, U64 through) noexcept {
    const auto& pool = engine.timelinePool;
    if (!engine.musicSession || through >= pool.WindowEndFrame()) return through;
    for (const auto& tree : engine.musicSession->trees) {
        if (!tree->activated || tree->cancelled || tree->failed || tree->plan.paused ||
            !tree->root.demand.hasStreams || tree->base != through) continue;
        return pool.LastCommittedPageEnd(through, SaturatingAdd(through, pool.QuantumFrames()));
    }
    return through;
}

// A cold Action can materialize after the normal child service pass. Both
// timeline and variable publication must leave its first page writable until
// the installed voices have been acknowledged and filed by the logic thread.
std::uint64_t LimitMusicStartPublication(const harken::Engine& engine, U64 through) noexcept {
    if (!engine.musicSession) return through;
    const auto cutoff = engine.timelinePool.PublishCutoffFrame();
    if (through <= cutoff) return through;
    const auto quantum = engine.timelinePool.QuantumFrames();
    const auto writable = FirstWritableMusicFrame(engine);
    for (const auto& tree : engine.musicSession->trees) {
        if (!tree->activated || tree->cancelled || tree->failed) continue;
        // A live write can still cover its original pickup on the next
        // preparation pass. Keep that page open only until the mixer owns it.
        const auto* pending = tree->proposal.get();
        if (pending && pending->write && !pending->rejected && !tree->plan.paused) {
            for (const auto& item : pending->media) {
                if (!item.reservation || item.preflight || item.pollingFor) continue;
                const auto first = tree->transport.ToMixFrame(item.need.required.first);
                if (first >= writable && first < through)
                    through = first - first % quantum;
            }
        }
        if (tree->base < cutoff || tree->base >= through) continue;
        for (const auto& leaf : tree->leaves) {
            if (!leaf->child || leaf->withdrawn) continue;
            const auto& ref = leaf->child->service;
            if (!ref.Valid() || ref.token.slot >= engine.playableServices.size()) continue;
            const auto& row = engine.playableServices[ref.token.slot];
            if (row.phase != harken::EnginePlayableStartPhase::AwaitingArmAck ||
                row.startFrame < cutoff || row.startFrame >= through || row.identity != ref.token ||
                row.ownerInstance != ref.owner || row.ownerEpoch != ref.epoch || row.quarantined ||
                row.invocationGeneration != ref.invocationGeneration || !row.InvocationValid() ||
                !engine.playablePartitions.Owns(row.partition, ref.token)) continue;
            const auto* arm = engine.timelineArms.Resolve(row.arm);
            if (arm && !arm->parentGroup.Valid() && !arm->finalSourcePublicationIssued)
                through = row.startFrame - row.startFrame % quantum;
        }
    }
    return through;
}

// The publication lead forecasts new work. A known music cut can still
// use an unpublished page beyond the quantum currently owned by the mixer.
std::uint64_t FirstWritableMusicFrame(const harken::Engine& engine) noexcept {
    const U64 block = engine.config.blockFrames;
    const auto rendered = engine.mixer.BlocksRendered();
    if (!block || rendered >= mu::forever / block) return mu::forever;
    return std::max(engine.timelinePool.PublishCutoffFrame(), (rendered + 1) * block);
}

// A speculative install can wait for unpublished pages to drain. Once
// earlier reservations have returned, covered media can still use a later
// page without moving the entry, fade lock, binding or source cursor.
U64 RetryMusicInstallFrame(const harken::Engine& engine,
    const harken::EnginePlayableServiceRow& parent, const harken::EngineScheduleAggregateChild& child,
    U64 start) noexcept {
    const auto writable = FirstWritableMusicFrame(engine);
    // Blocking publication on the next page while the consumer is behind
    // can renew the same lag on every host pull. Leave the full lead open
    // when the actual decision allows it. Admission rechecks reachability.
    const auto& pool = engine.timelinePool;
    const auto frontier = pool.ConsumerFrontier().load(std::memory_order_acquire);
    const auto rendered = engine.mixer.BlocksRendered();
    const auto retry = pool.PublishedEmptyPrefixEnd(frontier, rendered) < rendered ?
        std::max(writable, QueueEarliestContinuationFrame(engine)) : writable;
    const auto* leaf = child.musicLeaf;
    if (start >= retry || writable == mu::forever || !leaf || leaf->child != &child ||
        leaf->installed || leaf->withdrawn || leaf->binding.render || leaf->admissionResult != VN_OK ||
        leaf->proof.state != mu::MusicMediaState::Covered ||
        !parent.scheduleAggregate || !parent.scheduleAggregate->musicTree) return start;
    const auto& tree = *parent.scheduleAggregate->musicTree->tree;
    const auto& need = leaf->planned.need;
    mu::MediaDeadline deadline;
    if (mu::CheckMediaDeadline(tree.plan, need.attempt, deadline, need.leaf.id) != VN_OK ||
        deadline.liveTarget || deadline.canDefer) return start;
    const auto decision = tree.transport.ToMixFrame(deadline.decisionBy);
    if (decision == mu::forever || writable > decision) return start;
    return retry <= decision ? retry : std::max(start, writable);
}

bool MusicHoldsAllVoicesThrough(const harken::Engine& engine, U64 frame) noexcept {
    if (!engine.musicSession || engine.config.automaticRenderVoices) return false;
    const auto capacity = engine.voices.RenderCapacity();
    std::uint32_t held = 0;
    for (const auto& tree : engine.musicSession->trees) {
        if (!tree->activated || tree->cancelled || tree->failed) continue;
        for (const auto& leaf : tree->leaves) {
            if (!leaf->installed || leaf->withdrawn || leaf->receipt.followPitch ||
                !engine.voices.HasRender(leaf->binding.render)) continue;
            const auto end = std::min(leaf->planned.originalLast, leaf->planned.hardEnd);
            if (tree->transport.ToMixFrame(end) > frame && ++held == capacity) return true;
        }
    }
    return false;
}

harken::EngineMusicSession& EnsureMusicSession(harken::Engine& engine) {
    if (!engine.musicSession) {
        engine.musicSession = std::make_shared<harken::EngineMusicSession>();
        engine.variables.ObserveAcceptedWrites(&engine, NoteMusicWrite);
    }
    return *engine.musicSession;
}

// Only lend a displaced start's capacity if this voice can finish before
// the handoff needs its slot back. A variable or infinite end cannot prove it.
namespace {
bool SameLeaf(const mu::Need& a, const mu::Need& b) noexcept;

// The last sample releases a voice at the end of its render block. A new
// decoder then needs a service interval before its first writable page.
U64 StreamReadyAfter(const harken::Engine& engine, U64 end) noexcept {
    const U64 block = engine.config.blockFrames;
    const auto interval = std::max<U64>(1, engine.controlUpdateQuanta);
    const auto lead = std::max<U64>(engine.timelinePool.PublishLeadQuanta(), interval + 1);
    const auto released = end / block + (end % block != 0);
    const auto ready = SaturatingAdd(released, lead + interval);
    return ready > mu::forever / block ? mu::forever : ready * block;
}

// A Queue already knows its next handoff before the read window opens.
// Use the accepted plan, never a speculative draw or a second reservation.
struct UpcomingClaim {
    U64 frame = mu::forever;
    U32 count = 0;

    void Add(U64 at) noexcept {
        if (at < frame) *this = {at, 0};
        if (at == frame && at != mu::forever) ++count;
    }
};

struct HandoffClaims {
    UpcomingClaim voices, streams;
};

HandoffClaims NextHandoffClaims(const MusicTree& tree, bool holdSeats) noexcept {
    HandoffClaims next;
    if (tree.plan.paused || (!holdSeats && !tree.root.demand.hasStreams)) return next;
    for (const auto& leaf : tree.plan.leaves) {
        const auto& need = leaf.need;
        if (need.required.first >= need.required.last ||
            MusicLeafIncluded(tree.plan, leaf, tree.through)) continue;
        const auto frame = tree.transport.ToMixFrame(need.required.first);
        if (need.source.residentExactMedia) {
            if (holdSeats) next.voices.Add(frame);
            continue;
        }
        if (frame > next.streams.frame && (!holdSeats || frame > next.voices.frame)) continue;
        const auto reserved = [&](const auto& items, bool buffered) {
            return std::any_of(items.begin(), items.end(), [&](const auto& item) {
                return item.reservation && SameLeaf(item.need, need) &&
                    (item.proof.ringToken || (buffered && item.reservation->HasSavedPrefix()));
            });
        };
        if (reserved(tree.buffered, true)) continue;
        // A read owns its ring before the voice is installed. The next
        // unclaimed ring and the next render seat can be due on different cuts.
        if (holdSeats) next.voices.Add(frame);
        if ((tree.proposal && reserved(tree.proposal->media, false)) ||
            (tree.sourceWork && reserved(tree.sourceWork->media, false))) continue;
        next.streams.Add(frame);
    }
    return next;
}

struct TimedMusicClaims {
    U32 voices, streams;
    U64 first;
};

bool InClaimScope(const MusicTree& tree, std::span<MusicTree* const> staged) noexcept {
    return !tree.cancelled && !tree.failed &&
        (tree.activated || std::find(staged.begin(), staged.end(), &tree) != staged.end());
}

template<class EndFrame>
TimedMusicClaims CollectPostponedClaims(const harken::Engine& engine, const MusicTree* caller,
    U64 voices, StreamSlotUse stream, EndFrame endFrame, const mu::MusicInstallScope* installing,
    bool holdSeats = false, std::span<MusicTree* const> staged = {}) noexcept {
    std::optional<U64> release, streamReady;
    U32 voiceClaims = 0, streamClaims = 0;
    U64 firstClaim = mu::forever;
    for (const auto& owner : engine.musicSession->trees) {
        if (owner.get() == caller || !InClaimScope(*owner, staged)) continue;
        if (stream != StreamSlotUse::None && engine.config.maxStreams &&
            (!caller || owner->plan.origin.identity.root < caller->plan.origin.identity.root)) {
            const auto next = NextHandoffClaims(*owner, holdSeats);
            if (next.voices.count) {
                firstClaim = std::min(firstClaim, next.voices.frame);
                voiceClaims += next.voices.count;
            }
            if (next.streams.count) {
                if (!streamReady) streamReady = StreamReadyAfter(engine, endFrame());
                if (*streamReady > next.streams.frame) {
                    firstClaim = std::min(firstClaim, next.streams.frame);
                    streamClaims += next.streams.count;
                }
            }
        }
        // Delaying a replaceable resident binding does not release the
        // committed voice to another action. The installing leaf owns it.
        if (voices && !engine.config.automaticRenderVoices && !owner->inputs.empty()) {
            for (const auto& leaf : owner->leaves) {
                if (!leaf->pendingVoice || leaf->withdrawn || leaf->installed || leaf->binding.render ||
                    !leaf->child || !leaf->child->pendingEntry ||
                    (installing && installing->Binds(leaf->binding))) continue;
                ++voiceClaims;
                firstClaim = std::min(firstClaim, owner->transport.ToMixFrame(leaf->planned.need.required.first));
            }
        }
        for (const auto& saved : owner->buffered) {
            if (!saved.reservation || (saved.proof.state != mu::MusicMediaState::Buffering &&
                saved.proof.state != mu::MusicMediaState::Covered)) continue;
            // A withheld source and its replacement cannot sound together.
            if (mu::HeldSourceNeed(owner->plan, saved.need)) continue;
            if (!release) release = PreparationThrough(engine, endFrame());
            const auto handoff = owner->transport.ToMixFrame(saved.need.required.first);
            if (handoff == mu::forever || *release < handoff) continue;
            firstClaim = std::min(firstClaim, handoff);
            // An in-flight read still owns its stream slot, but has no voice.
            ++voiceClaims;
            if (saved.reservation->HasSavedPrefix()) ++streamClaims;
        }
    }
    return {voiceClaims, streamClaims, firstClaim};
}

MusicCapacityClaims KnownMusicExits(const harken::Engine& engine, U64 firstClaim,
    std::span<MusicTree* const> staged = {}) noexcept {
    MusicCapacityClaims exits;
    // A serial predecessor may still be sounding during preparation.
    // Only credit real voices with a fixed, uncut end before the claim.
    for (const auto& active : engine.musicSession->trees) {
        if (!InClaimScope(*active, staged)) continue;
        for (const auto& leaf : active->leaves) {
            // Staged leaves already have their exact render binding. The
            // installed bit is published only when the batch commits.
            if ((active->activated && !leaf->installed) || leaf->withdrawn || leaf->receipt.followPitch ||
                !engine.voices.HasRender(leaf->binding.render)) continue;
            const auto end = active->transport.ToMixFrame(leaf->planned.originalLast);
            if (PreparationThrough(engine, end) >= firstClaim) continue;
            ++exits.voices;
            if (!leaf->planned.need.source.residentExactMedia) ++exits.streams;
        }
    }
    return exits;
}

template<class EndFrame>
VnResult CheckPostponedCapacity(const harken::Engine& engine, const MusicTree* caller,
    U64 voices, StreamSlotUse stream, EndFrame endFrame, const mu::MusicInstallScope* installing = nullptr) noexcept {
    const auto [voiceClaims, streamClaims, firstClaim] =
        CollectPostponedClaims(engine, caller, voices, stream, endFrame, installing);
    if (!voiceClaims && !streamClaims) return VN_OK;
    const U64 neededVoices = voices && voiceClaims && !engine.config.automaticRenderVoices ? voices + voiceClaims : 0;
    const U64 neededStreams = stream != StreamSlotUse::None && streamClaims && engine.config.maxStreams ?
        U64{streamClaims} + engine.pendingStreamReservations + (stream == StreamSlotUse::Acquire) : 0;
    U64 availableVoices = neededVoices ? AvailableUnclaimedRenders(engine) : 0;
    U64 availableStreams = neededStreams ? engine.streams.FreeSlotCount() : 0;
    if (availableVoices < neededVoices || availableStreams < neededStreams) {
        const auto exits = KnownMusicExits(engine, firstClaim);
        availableVoices += exits.voices;
        availableStreams += exits.streams;
        if (availableVoices < neededVoices) return VN_NO_VOICE;
        if (availableStreams < neededStreams) return VN_NO_STREAM;
    }
    return VN_OK;
}
} // namespace

MusicCapacityClaims OutstandingMusicClaims(const harken::Engine& engine,
    std::span<harken::EngineMusicTree* const> staged) noexcept {
    if (!engine.musicSession || engine.musicSession->trees.empty()) return {};
    const auto [voices, streams, first] = CollectPostponedClaims(
        engine, nullptr, 1, StreamSlotUse::Acquire, [] { return mu::forever; }, nullptr, true, staged);
    if (!voices && !streams) return {};
    const auto exits = KnownMusicExits(engine, first, staged);
    return {voices - std::min(voices, exits.voices), streams - std::min(streams, exits.streams)};
}

VnResult CheckPostponedMusicCapacity(const harken::Engine& engine,
    const harken::KnownCompletionFactsV1& incoming, U64 start, StreamSlotUse stream,
    const mu::MusicInstallScope* music) noexcept {
    return CheckPostponedCapacity(engine, nullptr, 1, stream, [&] {
        // A music binding can start later than its physical installation
        // and end before the source. The tree owns both times.
        if (music) return music->MixEnd();
        auto duration = incoming.authoredDurationFrames;
        if (incoming.pitchFixed && incoming.loopCount && incoming.mixRate) {
            harken::ResamplerAdvanceState state{};
            state.sourceIntegerFrame = state.sourceStartFrame = incoming.sourceStartFrame;
            state.pcmFrameCount = incoming.pcmFrameCount;
            state.loopStartFrame = incoming.loopStartFrame;
            state.loopEndFrame = incoming.loopEndFrame;
            state.loopsRemaining = incoming.loopCount;
            state.sourcePhase = incoming.sourcePhase;
            state.currentRatio = state.targetRatio = incoming.pitchRatio *
                (static_cast<double>(incoming.sourceRate) / incoming.mixRate);
            harken::ResamplerBoundaryResult end;
            if (harken::ResolveResamplerBoundary(state, harken::ResamplerBoundaryKind::NaturalEnd,
                    0, &end) && end.available) duration = std::min(duration, end.outputFrame);
        }
        return SaturatingAdd(start, duration);
    }, music);
}

VnResult PrepareMusicTree(ContainerPreparationContext& context,
    const harken::music::ResolvedNode& node, harken::EngineActionPlayScratch& scratch) noexcept try {
    auto& engine = *context.engine;
    if (!scratch.packLeaseOwned || !node || context.startFrame == mu::forever) return VN_BAD_PACK;
    auto& session = EnsureMusicSession(engine);
#if HARKEN_ENGINE_DEV
    // Journal capacity affects diagnostic retention only, never admission.
    if (session.journal.records.empty()) session.journal.records.resize(1024);
#endif
    DiscardUnpublishedTrees(session);
    if (!session.nextTree) return VN_BACKPRESSURE;
    auto aggregate = std::make_unique<harken::EngineScheduleAggregateState>();
    aggregate->musicTree = std::make_unique<harken::EngineMusicTreeState>();
    auto& tree = aggregate->musicTree->tree;
    harken::DeferredMusicClock clock;
    if (!session.deferredClocks.empty()) {
        harken::ActionFiringSnapshot firing{};
        const auto owner = context.deferredParentFiring ? context.deferredParentFiring : context.actionFiring;
        if (engine.actionFirings.Capture(owner, &firing)) {
            const auto found = session.deferredClocks.find(firing.root);
            if (found != session.deferredClocks.end()) clock = found->second;
        }
    }
    tree = std::make_shared<harken::EngineMusicTree>(clock);
    tree->view = scratch.packPlaybackView;
    tree->lease = scratch.packLease;
    tree->root = node;
    tree->original = *tree;
    tree->observedGeneration = tree->lease.compositeGeneration;
    tree->base = context.startFrame;
    tree->through = PreparationThrough(engine, tree->base);
    mu::Locate request{};
    request.root = context.root;
    request.service = PlanningWindow(*tree, tree->base, tree->through);
    request.hardEnd = context.endFrame;
    auto& id = request.identity;
    id.project = tree->view.ProjectId();
    id.world = tree->lease.compositeGeneration;
    id.emitter = context.emitter;
    id.callerSeed = context.callerSeed;
    id.firing = context.actionFiring;
    id.mixOffset = clock.offset;
    if (clock.generation > 1) id.transport = clock.generation;
    id.root = session.nextTree++;
    id.commitSequence = context.materializationSequence ? context.materializationSequence :
        context.originalSingleIssue.Valid() ? context.originalSingleIssue.Sequence() : context.deferredChildIdentity.Sequence();
    id.executionOrdinal = context.entry.executionOrdinal;
    tree->plan.origin = request;
    MusicInputs inputs{engine, *tree, context.ReadFrame(context.startFrame), &context};
    mu::TreePlan planned;
    auto* action = context.actionQueueInitialization.plan;
    if (!action) return VN_BAD_PACK;
    const auto& history = action->musicHistory ? *action->musicHistory : session.history;
    const bool inherit = clock.generation > 1;
    if ((inherit || action->startPosition) && context.root.kind != harken::PlayableKindV1::Container) {
        // Do not open media from the skipped prefix just to measure the timeline.
        const auto rc = mu::TimelineBounds(node, inputs.Reader().mixRate, tree->contentStart, tree->contentEnd);
        if (rc != VN_OK) return rc;
    } else {
        const auto status = mu::LocateAt(inputs.Reader(), request, history, planned);
        if (status != VN_OK) return status;
        // Direct placement resolves the actual first section, including a
        // Container's entrance rules. A deferred Play inherits the public cursor.
        if (!planned.instances.empty())
            tree->contentStart = std::min<mu::I64>(0, static_cast<mu::I64>(tree->base) - planned.instances.front().entry);
        if (!planned.instances.empty() && planned.instances.front().window.last != mu::forever) {
            const auto& root = planned.instances.front();
            tree->contentEnd = static_cast<mu::I64>(root.window.last - tree->base) + tree->contentStart;
        }
    }
    if (inherit || action->startPosition) {
        request.mode = mu::StartMode::Position;
        request.position = inherit ? std::max(clock.position, tree->contentStart) : *action->startPosition;
        if (request.position < tree->contentStart || request.position >= tree->contentEnd) return VN_INVALID_ARG;
        if (const auto rc = mu::LocateAt(inputs.Reader(), request, history, planned); rc != VN_OK) return rc;
    }
    if (clock.frozenAt != mu::forever) {
        tree->pausedMixFrame = clock.frozenAt;
        tree->pauseAt = tree->transport.ToLogicalFrame(clock.frozenAt);
        const auto paused = mu::Pause(planned, std::max(tree->pauseAt, tree->base), tree->plan);
        if (paused != VN_OK) return paused;
        tree->controlState = VN_MUSIC_ACTION_PAUSED;
    } else {
        tree->plan = std::move(planned);
    }
    tree->nextService = tree->base;
    // Forecasts beyond the service interval own neither a voice nor a draw.
    auto& children = aggregate->children;
    const auto starters = std::count_if(tree->plan.leaves.begin(), tree->plan.leaves.end(), [&](const auto& leaf) {
        return leaf.need.required.last > tree->base && MusicLeafIncluded(tree->plan, leaf, tree->through);
    });
    if (static_cast<U64>(starters) > engine.voices.Capacity()) return VN_NO_VOICE;
    children.reserve(static_cast<std::size_t>(starters));
    for (const auto& leaf : tree->plan.leaves) {
        if (!MusicLeafIncluded(tree->plan, leaf, tree->through) || leaf.need.required.last <= tree->base) continue;
        // Arm the render in the same transaction that publishes its logical
        // onset. The audio binding gates both mixing and source advancement.
        const auto created = MakeMusicRecord(engine, *tree, leaf, children.emplace_back(), false);
        children.back().startOffsetFrames = 0;
        if (created != VN_OK) return created;
    }
    session.trees.push_back(tree);
    // A frozen root has no physical start. Resume will reproject its
    // choices in mix order, just like the roots frozen after publication.
    if (!tree->plan.paused && !tree->plan.selections.empty() && !action->musicHistory)
        action->musicHistory = std::make_shared<mu::SelectionHistory>(session.history);
    const auto reserved = !tree->plan.paused && action->musicHistory
        ? ReserveMusicHistory(tree->plan, *action->musicHistory) : VN_OK;
    if (reserved != VN_OK) {
        session.trees.pop_back();
        return reserved;
    }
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

void BindMusicInstallation(harken::EngineMusicLeaf& leaf, harken::TimelineSemanticTarget& target,
    std::optional<harken::music::MusicInstallScope>& scope) noexcept {
    for (const auto& step : leaf.planned.path) {
        if (step.occurrenceOrdinal != mu::absent) target.occurrenceOrdinal = step.occurrenceOrdinal;
        if (step.clipId != VnObjectId{}) {
            target.trackId = step.ownerId;
            target.clipId = step.clipId;
        }
    }
    scope.emplace(leaf.media.get(), leaf.media ? &leaf.proof : nullptr, &leaf.binding,
        leaf.planned.need.source.resolvedSourceRatio, leaf.transport->ToMixFrame(leaf.binding.endFrame));
}

namespace {
using Tree = harken::EngineMusicTree;
using Proposal = harken::EngineMusicProposal;
using Leaf = harken::EngineMusicLeaf;

bool SameLeaf(const mu::Need& a, const mu::Need& b) noexcept {
    return a.leaf.id == b.leaf.id && a.attempt == b.attempt &&
        a.instance == b.instance && a.resourceClosureToken == b.resourceClosureToken;
}

bool SameMedia(const mu::Need& a, const mu::Need& b) noexcept {
    const auto& l = a.source;
    const auto& r = b.source;
    return SameLeaf(a, b) && a.leaf == b.leaf &&
        a.contentRevision == b.contentRevision && a.sourceGeneration == b.sourceGeneration &&
        a.decodeEpoch == b.decodeEpoch && l.sourceStartFrame == r.sourceStartFrame &&
        l.sourcePhase.low == r.sourcePhase.low && l.sourcePhase.high == r.sourcePhase.high &&
        l.resolvedSourceRatio == r.resolvedSourceRatio && l.loopCount == r.loopCount &&
        l.loopStartFrame == r.loopStartFrame && l.loopEndFrame == r.loopEndFrame &&
        l.pcmFrameCount == r.pcmFrameCount && l.residentExactMedia == r.residentExactMedia;
}

bool HasExactWindow(const mu::TreePlan& plan, const mu::Need& need) noexcept {
    return std::any_of(plan.leaves.begin(), plan.leaves.end(), [&](const auto& leaf) {
        return SameMedia(need, leaf.need) && need.required == leaf.need.required;
    });
}

Leaf* CurrentLeaf(Tree& tree, const mu::Need& need) noexcept {
    for (auto& active : tree.leaves)
        if (!active->withdrawn && SameLeaf(active->planned.need, need)) return active.get();
    return nullptr;
}

mu::MusicMediaRequest MediaRequest(harken::Engine& engine, const Tree& tree, const mu::Need& need) noexcept {
    const auto& id = tree.plan.origin.identity;
    const auto& source = need.source;
    mu::MusicMediaRequest request{};
    const auto* owner = SourceFor(tree, need.resourceClosureToken);
    request.key = {owner ? owner->lease.leaseToken : 0, id.world, id.root, id.transport, id.firing,
        id.executionOrdinal, need.attempt.op.owner, need.attempt.op.sequence, need.attempt.transport,
        need.attempt.attempt, need.attempt.contentRevision, need.attempt.ruleRevision};
    request.leaf = need.leaf.id;
    request.sound = need.leaf.sound;
    request.resourceClosureToken = need.resourceClosureToken;
    request.contentRevision = need.contentRevision;
    request.sourceGeneration = need.sourceGeneration;
    request.decodeEpoch = need.attempt.attempt;
    request.sourceStartFrame = source.sourceStartFrame;
    request.sourcePhase = source.sourcePhase;
    request.loopStartFrame = source.loopStartFrame;
    request.loopEndFrame = source.loopEndFrame;
    request.loopCount = source.loopCount;
    request.sourcePerOutput = source.resolvedSourceRatio;
    request.firstFrame = need.required.first;
    const U64 configured = (static_cast<U64>(engine.config.prebufferMs) * source.mixRate + 999u) / 1000u;
    const auto span = std::max<U64>(engine.config.blockFrames, configured);
    request.requiredThroughExclusive = std::min(need.required.last, SaturatingAdd(request.firstFrame, span));
    request.lookaheadFrames = 1;
    request.pendingSlotReservations = engine.pendingStreamReservations;
    return request;
}

bool UnderInstance(const mu::TreePlan& plan, mu::InstanceId node, mu::InstanceId ancestor) noexcept {
    while (node) {
        if (node == ancestor) return true;
        const auto it = std::lower_bound(plan.instances.begin(), plan.instances.end(), node,
            [](const auto& item, auto id) { return item.id < id; });
        if (it == plan.instances.end() || it->id != node) break;
        node = it->parent;
    }
    return false;
}

// A terminal refusal ends one attempted choice. Keep the source running
// and read its released path at the decision cut, not at the failed request.
void RefuseChoice(harken::Engine& engine, Tree& tree, const mu::Change& change, U64 now) {
    const auto owner = change.attempt.op.owner;
    const auto same = [&](const auto& refusal) { return refusal.owner == owner; };
    if (std::any_of(tree.refusals.begin(), tree.refusals.end(), same)) return;
    tree.refusals.push_back({owner, change.inputs});
    if (!change.source || std::none_of(change.locked.begin(), change.locked.end(),
            [&](const auto id) { return UnderInstance(tree.plan, id, change.source); })) return;
    // The control side runs ahead of the mixer. Reading the rendered
    // frame can resurrect an older choice which is already withdrawn.
    const auto mix = std::max(tree.transport.ToMixFrame(now), QueueEarliestContinuationFrame(engine));
    const auto due = tree.transport.ToLogicalFrame(mix);
    if (!tree.refresh || tree.refresh->due > mix)
        tree.refresh = harken::EngineMusicWrite{{}, 0, mix, mix, engine.logicCommits.Current(), UINT32_MAX, due, due};
}

// The source may contain listeners which share none of the refused
// target's variables. Their writes must not restart a failed decoder.
VnResult FilterRefusals(Tree& tree, const MusicInputs& inputs, std::vector<mu::InstanceId>& refused) {
    for (auto it = tree.refusals.begin(); it != tree.refusals.end();) {
        bool keep = std::any_of(tree.plan.instances.begin(), tree.plan.instances.end(),
            [&](const auto& instance) { return instance.id == it->owner; });
        for (const auto& axis : it->inputs) {
            if (!keep) break;
            float value;
            const auto result = inputs.Read(axis.variable, value);
            if (result != VN_OK) return result;
            keep = value == axis.value;
        }
        if (keep) {
            refused.push_back(it->owner);
            ++it;
        } else it = tree.refusals.erase(it);
    }
    return VN_OK;
}

// Retiring an unstarted live target leaves the current score in force.
// For a fixed entry, let the already published prefix reach the seam first.
VnResult RejectMedia(harken::Engine& engine, Tree& tree, Proposal& proposed,
    const mu::Need& need, const mu::MediaDeadline& deadline, U64 now, VnResult result,
    music_log::Cause cause = music_log::Cause::MediaFailure) {
    std::erase_if(tree.waiting, [&](const auto& c) { return c.attempt.op == need.attempt.op; });
    if (!deadline.liveTarget) {
        if (deadline.decisionBy < tree.failureAt) {
            tree.failureAt = deadline.decisionBy;
            tree.failureResult = result;
            tree.needsAudio = true;
        }
    } else {
        for (const auto& change : proposed.plan.changes) {
            if (change.stage == mu::ChangeStage::Prepared && change.attempt.op.owner == deadline.owner) {
                RefuseChoice(engine, tree, change, now);
                break;
            }
        }
    }
    music_log::LeafFailure(*engine.musicSession, tree, proposed.plan, need,
                           tree.transport.ToMixFrame(now), result, cause);
    proposed.rejectedOwner = deadline.owner;
    proposed.rejected = true;
    return VN_OK;
}

VnResult RejectWindow(harken::Engine& engine, Tree& tree, Proposal& proposal,
    const mu::Need& need, U64 now, VnResult status) {
    mu::MediaDeadline deadline;
    if (tree.activated && mu::CheckMediaDeadline(proposal.plan, need.attempt, deadline, need.leaf.id) == VN_OK)
        return RejectMedia(engine, tree, proposal, need, deadline, now, status);
    return status;
}

using Listeners = std::vector<mu::InstanceId>;

bool Includes(mu::RowsView<mu::InstanceId> ids, mu::InstanceId id) noexcept {
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

void Remember(Listeners& ids, mu::InstanceId id) {
    if (!Includes(ids, id)) ids.push_back(id);
}

bool HasOperation(const mu::TreePlan& plan, const mu::OperationKey& key) noexcept {
    return std::any_of(plan.changes.begin(), plan.changes.end(), [&](const auto& change) {
        return change.attempt.op == key && change.stage != mu::ChangeStage::Cancelled;
    });
}

void RememberWait(harken::Engine& engine, Tree& tree, const mu::TreePlan& plan,
                  const mu::Change& change, U64 now, bool authoritative) {
    const auto& key = change.attempt.op;
    if (std::any_of(tree.plan.changes.begin(), tree.plan.changes.end(), [&](const auto& active) {
        return active.attempt == change.attempt && active.stage != mu::ChangeStage::Cancelled;
    })) return;
    for (auto& old : tree.waiting) {
        if (old.attempt.op != key) continue;
        // Probing an independent subset can run for several ticks. It must
        // continue polling the same attempt until it is actually committed.
        if (authoritative && old.attempt != change.attempt) old = change;
        return;
    }
    tree.waiting.push_back(change);
    tree.plan.nextSequence = std::max({tree.plan.nextSequence, plan.nextSequence,
                                       SaturatingAdd(key.sequence, 1)});
    music_log::Record(*engine.musicSession, tree, plan, change, music_log::Event::Waiting,
                      tree.transport.ToMixFrame(now));
}

void ReportWait(harken::Engine& engine, Tree& tree, const Proposal& proposed, const mu::Need& need, U64 now) {
    if (!proposed.write) return;
    for (const auto& change : proposed.plan.changes) {
        if (change.stage != mu::ChangeStage::Prepared || change.attempt != need.attempt) continue;
        RememberWait(engine, tree, proposed.plan, change, now, tree.proposal.get() == &proposed);
        return;
    }
}

bool NoStreamSlot(const harken::Engine& engine, const harken::EngineMusicPrebuffer& item) noexcept {
    return item.proof.state == mu::MusicMediaState::Capacity && item.reservation && item.reservation->Lease() &&
        engine.streams.FreeOrRetiringSlotCount() <= engine.pendingStreamReservations;
}

bool HeldRead(const mu::TreePlan& plan, const mu::Need& prior, mu::InstanceId owner = 0) noexcept {
    const auto* need = mu::HeldSourceNeed(plan, prior, owner);
    return need && need->required == prior.required && SameMedia(*need, prior);
}

// A cut can reuse its own withdrawn target or the decoder of a suppressed
// successor once the first read has been detached. Other listeners still
// need their own slots.
bool ReleasingTarget(const Tree& tree, const mu::TreePlan& plan, mu::InstanceId owner, bool stream) {
    if (stream && owner && std::any_of(tree.buffered.begin(), tree.buffered.end(), [&](const auto& item) {
        return item.reservation && item.proof.state == mu::MusicMediaState::Buffering &&
            item.proof.ringToken && HeldRead(plan, item.need, owner);
    })) return true;
    return std::any_of(tree.leaves.begin(), tree.leaves.end(), [&](const auto& leaf) {
        const auto& need = leaf->planned.need;
        if (need.attempt.op.owner != owner || (stream && need.source.residentExactMedia) ||
            !leaf->child || leaf->child->resourcesReleased) return false;
        if (leaf->withdrawn) return true;
        if (!std::any_of(tree.plan.changes.begin(), tree.plan.changes.end(), [&](const auto& c) {
            return c.stage == mu::ChangeStage::Prepared && c.attempt == need.attempt;
        })) return false;
        return std::none_of(plan.leaves.begin(), plan.leaves.end(),
            [&](const auto& item) { return SameLeaf(item.need, need); });
    });
}

// Start the target's streaming reads with the variable cut. Waiting until
// a distant beat enters the render window loses the association with its
// write and makes an independent sibling wait for the same decoder.
bool AnticipateStream(const Proposal& proposal, const mu::Need& need) noexcept {
    if (!proposal.write || need.source.residentExactMedia) return false;
    mu::MediaDeadline scope;
    return mu::CheckMediaDeadline(proposal.plan, need.attempt, scope, need.leaf.id) == VN_OK &&
        scope.liveTarget;
}

bool PitchSeam(const mu::TreePlan& plan, const mu::Need& need, mu::RowsView<mu::PitchBoundary> pitch,
    U64 earliest) noexcept {
    return std::any_of(pitch.begin(), pitch.end(), [&](const auto& boundary) {
        const auto seam = need.required.first;
        if ((boundary.end != seam && boundary.cycleExit != seam) ||
            seam < std::min(earliest, boundary.writableFrom)) return false;
        return std::any_of(plan.changes.begin(), plan.changes.end(), [&](const auto& change) {
            return change.stage == mu::ChangeStage::Prepared && change.sync == seam &&
                UnderInstance(plan, boundary.instance, change.source) && UnderInstance(plan, need.instance, change.target);
        });
    });
}

// A fixed Queue can move several already prepared rows together. Follow
// only consecutive, unstarted cuts of that same Queue. This establishes
// media reuse, never the shorter publication lead of the first seam.
bool FollowsPitchSeam(const mu::TreePlan& plan, const mu::Need& need,
                      mu::RowsView<mu::PitchBoundary> pitch) noexcept {
    if (pitch.empty()) return false;
    const auto owner = need.attempt.op.owner;
    const auto queue = std::find_if(plan.instances.begin(), plan.instances.end(),
        [&](const auto& instance) { return instance.id == owner; });
    if (queue == plan.instances.end() || !queue->schedulesRows) return false;
    auto target = need.instance;
    auto before = need.required.first;
    for (auto it = plan.changes.rbegin(); it != plan.changes.rend(); ++it) {
        if (it->attempt.op.owner != owner || it->stage != mu::ChangeStage::Prepared ||
            it->target != target) continue;
        if (!it->source || it->lock != it->sync) return false;
        if (target == need.instance) {
            if (it->attempt != need.attempt || it->sync != before) return false;
        } else if (it->sync >= before) return false;
        else if (std::any_of(pitch.begin(), pitch.end(), [&](const auto& boundary) {
            return it->sync == boundary.end && UnderInstance(plan, boundary.instance, it->source);
        })) return true;
        target = it->source;
        before = it->sync;
    }
    return false;
}

enum class PitchMove { None, Direct, Following };

PitchMove PitchMovement(const mu::TreePlan& plan, const mu::Need& need,
                        mu::RowsView<mu::PitchBoundary> pitch, U64 earliest) noexcept {
    if (PitchSeam(plan, need, pitch, earliest)) return PitchMove::Direct;
    return FollowsPitchSeam(plan, need, pitch) ? PitchMove::Following : PitchMove::None;
}

bool CoversPitchChange(harken::Engine& engine, Tree& tree, const Leaf& target, const mu::Need& next) noexcept {
    if (next.source.residentExactMedia) return true;
    auto request = MediaRequest(engine, tree, next);
    if (mu::BoundMusicMediaWindow(request, next.source.pcmFrameCount,
            engine.streams.RingFrames(), engine.config.blockFrames) != VN_OK) return false;
    harken::StreamManager::PlaybackObservation current{};
    const auto& proof = target.proof;
    return proof.decoded && engine.streams.CapturePlayback(proof.ringToken, &current) &&
        current.preparationGeneration == proof.preparationGeneration &&
        current.sourceGeneration == proof.sourceGeneration && current.contentRevision == proof.contentRevision &&
        current.state == harken::StreamManager::PreparationState::Ready &&
        current.bufferedFrames >= request.preferredPrebufferFrames;
}

bool HasOnlyEntryFade(const mu::PlannedLeaf& leaf) noexcept {
    return std::all_of(leaf.gains.begin(), leaf.gains.end(), [&](const auto& gain) {
        // A later handoff owns its own source fade. It is not part of this entry.
        if (gain.kind == mu::GainKind::FadeOut && gain.transition && gain.owner != leaf.need.attempt.op) return true;
        return gain.kind == mu::GainKind::FadeIn && gain.transition &&
            gain.owner == leaf.need.attempt.op && gain.first >= gain.sync;
    });
}

// Before the first sample the decoder still owns the original cursor. A
// binding can change the output duration without changing that cursor.
Leaf* ReusablePitchTarget(harken::Engine& engine, Tree& tree, const mu::TreePlan& plan,
                          const mu::PlannedLeaf& planned, PitchMove move,
                          harken::EngineMusicOperation** previous = nullptr) noexcept {
    const auto& next = planned.need;
    if (next.rejoinOwner || !HasOnlyEntryFade(planned)) return nullptr;
    if (move == PitchMove::None && !next.source.endMutationPossible) return nullptr;
    if (std::none_of(plan.changes.begin(), plan.changes.end(), [&](const auto& change) {
        return change.attempt == next.attempt && change.target == next.instance &&
            change.sync == next.required.first && change.stage == mu::ChangeStage::Prepared &&
            (change.lock == mu::forever || change.lock == change.sync);
    })) return nullptr;
    for (auto& op : tree.operations) {
        if (!op->published || op->cancelled || op->retired || op->purpose != harken::EngineMusicPurpose::Transition ||
            op->attempt.op != next.attempt.op || op->attempt.transport != next.attempt.transport ||
            op->attempt.contentRevision != next.attempt.contentRevision || op->attempt.ruleRevision != next.attempt.ruleRevision ||
            op->attempt.attempt >= next.attempt.attempt || op->desc.syncFrame != op->anchor ||
            op->audio.Receipt().locked) continue;
        Leaf* target = nullptr;
        bool followsPitch = false;
        for (std::size_t i = 0; i < op->members.size(); ++i) {
            auto* member = op->members[i];
            if (op->bindings[i].role == mu::MusicVoiceRole::Source)
                followsPitch |= member->receipt.followPitch;
            if (op->bindings[i].role != mu::MusicVoiceRole::Target) continue;
            if (target) return nullptr;
            target = member;
        }
        if (!target || !target->installed || target->withdrawn || !target->binding.render ||
            !target->child || target->child->resourcesReleased ||
            target->receipt.firstRendered.load() != mu::forever ||
            !HasOnlyEntryFade(target->planned)) continue;
        const auto install = SaturatingAdd(tree.base, target->child->startOffsetFrames);
        const auto onset = tree.transport.ToMixFrame(next.required.first);
        if (install > onset) continue;
        const auto& old = target->planned.need;
        const bool rateChanged = old.source.resolvedSourceRatio != next.source.resolvedSourceRatio;
        if (rateChanged) {
            if (!target->receipt.followPitch || !next.source.endMutationPossible || install == onset) continue;
        } else if (move == PitchMove::None || (move == PitchMove::Direct && !followsPitch) ||
                   op->anchor == next.required.first ||
                   old.required.last - old.required.first != next.required.last - next.required.first) continue;
        auto adjusted = old;
        adjusted.source.resolvedSourceRatio = next.source.resolvedSourceRatio;
        adjusted.attempt = next.attempt;
        adjusted.instance = next.instance;
        adjusted.leaf.id = next.leaf.id;
        if (old.attempt != op->attempt || old.required.first != op->anchor || !SameMedia(adjusted, next) ||
            !std::equal(planned.path.begin(), planned.path.end(), target->planned.path.begin(),
                target->planned.path.end(), [](const auto& a, const auto& b) {
                    return a.ownerKind == b.ownerKind && a.ownerId == b.ownerId &&
                        a.childOrdinal == b.childOrdinal && a.occurrenceOrdinal == b.occurrenceOrdinal &&
                        a.clipId == b.clipId && a.ownerClosureToken == b.ownerClosureToken;
                })) continue;
        if (!CoversPitchChange(engine, tree, *target, next)) continue;
        if (previous) *previous = op.get();
        return target;
    }
    return nullptr;
}

bool NeedsBindingLead(const Tree& tree) noexcept {
    return !tree.root.demand.hasStreams && tree.hasVoiceBindings;
}

// A complete saved read needs only the handoff lead. Keep the full
// prefetch window if any sibling still has to fetch its source.
void LimitCachedLookahead(const harken::Engine& engine, Tree& tree, Proposal& proposed,
    U64 now, U64 earliest) {
    if (tree.buffered.empty() || !proposed.media.empty()) return;
    const auto interval = engine.config.blockFrames * std::max<U64>(engine.controlUpdateQuanta, 1);
    const auto lead = SaturatingAdd(interval * 2, std::max<U64>(earliest - now, engine.config.blockFrames));
    const auto boundary = std::max(PreparationThrough(engine, now), SaturatingAdd(earliest, lead));
    if (boundary >= proposed.through) return;
    U64 first = proposed.through;
    for (const auto& leaf : proposed.plan.leaves) {
        const auto& need = leaf.need;
        if (need.source.residentExactMedia || need.required.first >= proposed.through ||
            MusicLeafIncluded(proposed.plan, leaf, boundary) || CurrentLeaf(tree, need)) continue;
        const auto saved = std::find_if(tree.buffered.begin(), tree.buffered.end(), [&](const auto& held) {
            return held.reservation && held.reservation->HasSavedPrefix() &&
                held.proof.contiguousSourceFrames >= held.reservation->Request().preferredPrebufferFrames &&
                SameMedia(held.need, need) && held.need.required == need.required;
        });
        if (saved == tree.buffered.end() || AnticipateStream(proposed, need)) return;
        first = std::min(first, need.required.first);
    }
    if (first == proposed.through) return;
    proposed.through = proposed.plan.origin.service.through = first;
    proposed.plan.nextBoundary = std::min(proposed.plan.nextBoundary, first);
}

// Only a proved read may use the last writable page. A fixed handoff
// keeps its original decision, a movable one must still have a source.
bool CanReplanCoveredLive(const mu::TreePlan& plan, const mu::MediaDeadline& deadline,
    U64 writable, U64 forecast) noexcept {
    if (!deadline.liveTarget || !deadline.canDefer || deadline.sourceLimit > forecast) return false;
    if (writable != deadline.sourceLimit) return writable < deadline.sourceLimit;
    return std::any_of(plan.changes.begin(), plan.changes.end(), [&](const auto& change) {
        return change.stage == mu::ChangeStage::Prepared && change.attempt.op.owner == deadline.owner &&
            change.CanSlideToSourceEnd();
    });
}

// Trimming a pickup moves its decoder cursor just like Same Position.
// Only the original, still reachable sync permits this shorter entrance.
bool ElasticPickup(const mu::Change& change, U64 earliest) noexcept {
    return change.rule.rule && change.rule.rule->whenLate == mu::Late::StayOnTime &&
        change.actualExit != mu::ExitAt::Immediate && change.sync != mu::forever &&
        change.lock < change.sync && earliest <= change.sync;
}

// A write can select another row or clip which has not been read yet. The
// score that plays keeps what it had prepared there until this one is ready.
bool Reselects(const mu::TreePlan& current, const mu::TreePlan& next) noexcept {
    return std::any_of(current.instances.begin(), current.instances.end(), [&](const auto& i) {
        return i.actualStart == mu::forever && i.window.first >= next.origin.service.now &&
            i.window.first < i.window.last && std::none_of(next.instances.begin(), next.instances.end(),
                [&](const auto& other) { return other.id == i.id; });
    });
}

VnResult ProveWindow(harken::Engine& engine, Tree& tree, Proposal& proposed, U64 now,
    U64 earliest, bool& waiting, bool* reapplyWrite, Listeners* blocked) {
    const auto& pitch = proposed.pitchBoundaries;
    waiting = false;
    proposed.deferred = false;
    LimitCachedLookahead(engine, tree, proposed, now, earliest);
    U64 newVoices = 0;
    const bool hasReplannedReads = std::any_of(proposed.media.begin(), proposed.media.end(),
        [](const auto& item) { return item.pollingFor != 0; });
    std::vector<const mu::MusicMediaReservation*> stagedForWrite;
    Listeners polled;
    std::optional<U64> available;
    for (const auto& leaf : proposed.plan.leaves) {
        const auto& need = leaf.need;
        if (CurrentLeaf(tree, need) || need.required.first >= need.required.last) continue;
        // A completed prefix may have retired its leaf and decoder while
        // another start in the same proposal was waiting for capacity.
        if (proposed.hasPrefix && need.required.last <= now &&
            MusicLeafIncluded(proposed.plan, leaf, tree.through)) continue;
        const bool opening = MusicLeafIncluded(proposed.plan, leaf, proposed.through);
        if (!opening && !AnticipateStream(proposed, need)) continue;
        if (hasReplannedReads || !proposed.listeners.empty()) {
            mu::MediaDeadline scope;
            const bool known = mu::CheckMediaDeadline(proposed.plan, need.attempt, scope, need.leaf.id) == VN_OK;
            if (!proposed.listeners.empty() && (!known || !Includes(proposed.listeners, scope.owner))) continue;
            if (hasReplannedReads && known && scope.liveTarget && scope.owner) {
                if (Includes(polled, scope.owner)) continue;
                for (auto& held : proposed.media) {
                    if (held.pollingFor != scope.owner) continue;
                    Remember(polled, scope.owner);
                    if (!held.reservation) return VN_BAD_PACK;
                    auto status = held.proof.state == mu::MusicMediaState::Covered ? VN_OK :
                        held.reservation->Poll(held.reservation->Request().key, held.proof, engine.pendingStreamReservations);
                    if (status == VN_BACKPRESSURE && NoStreamSlot(engine, held) &&
                        !ReleasingTarget(tree, proposed.plan, scope.owner, true))
                        status = VN_NO_STREAM;
                    if (earliest > std::max(scope.sourceLimit, scope.rejoinThrough)) status = VN_DEVICE_ERROR;
                    if (status != VN_OK && status != VN_BACKPRESSURE)
                        return RejectMedia(engine, tree, proposed, held.need, scope, now, status);
                    if (status == VN_BACKPRESSURE) {
                        if (blocked) Remember(*blocked, scope.owner);
                        waiting = true;
                    }
                }
                if (Includes(polled, scope.owner)) continue;
            }
        }
        if (need.required.last <= now && std::none_of(proposed.media.begin(), proposed.media.end(),
            [&](const auto& item) { return SameLeaf(item.need, need); })) continue;
        if (opening && ReusablePitchTarget(engine, tree, proposed.plan, leaf,
                PitchMovement(proposed.plan, need, pitch, earliest)) &&
            need.required.first >= tree.transport.ToLogicalFrame(engine.variables.EarliestReadCutFrame(engine))) continue;
        // A source remains live until its target has actually started.
        // Reject this listener before adopting a cut without the necessary voice slots.
        if (opening && tree.activated && need.required.last > now) {
            if (!available) available = AvailableUnclaimedRenders(engine);
            if (++newVoices > *available) {
                mu::MediaDeadline scope;
                const bool known = mu::CheckMediaDeadline(proposed.plan, need.attempt, scope, need.leaf.id) == VN_OK;
                // A burst can bring several serial starts into one forecast.
                // Keep the earlier starts, then retry the next fixed resident
                // cut when its predecessor can return the voice.
                if (known) {
                    auto boundary = std::max(scope.decisionBy, SaturatingAdd(earliest, engine.config.blockFrames));
                    if (scope.liveTarget || tree.root.demand.hasStreams || NeedsBindingLead(tree))
                        boundary = std::max(boundary, PreparationThrough(engine, now));
                    if (boundary < proposed.through && !MusicLeafIncluded(proposed.plan, leaf, boundary)) {
                        proposed.through = proposed.plan.origin.service.through = boundary;
                        proposed.plan.nextBoundary = std::min(proposed.plan.nextBoundary, boundary);
                        continue;
                    }
                }
                // An armed choice is still audible if the replacement cannot
                // acquire its own voice. Refuse the change before withdrawal.
                if (known && !scope.liveTarget && proposed.write && need.source.residentExactMedia &&
                    std::any_of(tree.leaves.begin(), tree.leaves.end(), [&](const auto& old) {
                        const auto& prior = old->planned.need;
                        return old->installed && !old->withdrawn && prior.attempt.op == need.attempt.op &&
                            prior.attempt != need.attempt && prior.required.first >= now;
                    })) {
                    music_log::LeafFailure(*engine.musicSession, tree, proposed.plan, need,
                        tree.transport.ToMixFrame(now), VN_NO_VOICE, music_log::Cause::Plan);
                    proposed.rejected = true;
                    return VN_OK;
                }
                if (known && scope.liveTarget) {
                    if (!ReleasingTarget(tree, proposed.plan, scope.owner, false) || earliest > scope.sourceLimit)
                        return RejectMedia(engine, tree, proposed, need, scope, now, VN_NO_VOICE);
                    if (blocked) Remember(*blocked, scope.owner);
                    waiting = true;
                    proposed.deferred |= need.required.first <= earliest;
                    continue;
                }
            }
        }
        auto request = MediaRequest(engine, tree, need);
        if (!need.source.residentExactMedia) {
            const auto bound = mu::BoundMusicMediaWindow(request, need.source.pcmFrameCount,
                engine.streams.RingFrames(), engine.config.blockFrames);
            if (bound != VN_OK) return RejectWindow(engine, tree, proposed, need, now, bound);
        }
        auto item = std::find_if(proposed.media.begin(), proposed.media.end(),
            [&](const auto& existing) { return SameMedia(existing.need, need); });
        if (!need.source.residentExactMedia && item == proposed.media.end()) {
            const auto staged = std::find_if(tree.buffered.begin(), tree.buffered.end(), [&](const auto& held) {
                return SameMedia(held.need, need) && held.reservation &&
                    held.reservation->Request().firstFrame == request.firstFrame &&
                    held.reservation->Request().requiredThroughExclusive >= request.requiredThroughExclusive;
            });
            if (staged != tree.buffered.end()) {
                if (!opening) continue;
                // Do not reclaim a suppressed successor's decoder while its
                // replacement waits for a slot. The source keeps priority
                // once it actually needs to prepare that successor.
                if (&proposed == tree.sourceWork.get() && tree.proposal && engine.config.maxStreams &&
                    need.required.first > PreparationThrough(engine, now) &&
                    engine.streams.FreeOrRetiringSlotCount() <= engine.pendingStreamReservations + 1 &&
                    HeldRead(tree.proposal->plan, staged->need)) {
                    waiting = true;
                    continue;
                }
                // A speculative write can still block on another listener.
                // The current score owns its proven reads until that write
                // is ready, including on the first tick of an opening Clip.
                if (proposed.write && staged->proof.state == mu::MusicMediaState::Covered) {
                    stagedForWrite.push_back(staged->reservation.get());
                    continue;
                }
                proposed.media.push_back(std::move(*staged));
                tree.buffered.erase(staged);
                item = std::prev(proposed.media.end());
            }
        }
        // A successor acquires its private decoder here, before publication.
        // Apply the same admission rule as an immediate play, without charging
        // an already owned decoder or the current tree's own reservation.
        const bool wantsStream = !need.source.residentExactMedia &&
            (item == proposed.media.end() || !item->proof.ringToken);
        if (engine.musicSession->trees.size() > 1 &&
            ((!engine.config.automaticRenderVoices && opening) || (engine.config.maxStreams && wantsStream))) {
            const auto admission = CheckPostponedCapacity(engine, &tree, opening ? newVoices : 0,
                wantsStream ? StreamSlotUse::Acquire : StreamSlotUse::None,
                [&] { return tree.transport.ToMixFrame(BindingEnd(leaf)); });
            if (admission != VN_OK) {
                mu::MediaDeadline scope;
                if (mu::CheckMediaDeadline(proposed.plan, need.attempt, scope, need.leaf.id) != VN_OK)
                    return admission;
                if (scope.liveTarget || earliest > scope.sourceLimit)
                    return RejectMedia(engine, tree, proposed, need, scope, now, admission);
                ReportWait(engine, tree, proposed, need, now);
                waiting = true;
                proposed.deferred |= need.required.first <= earliest;
                continue;
            }
        }
        // A deferred Play may return the last slot later in this same pass.
        // Subscribe before trying to acquire it so retirement cannot race us.
        if (wantsStream && engine.config.maxStreams &&
            engine.streams.FreeSlotCount() <= engine.pendingStreamReservations) {
            auto* worker = harken::detail::ActionTimelineWorker::CurrentService();
            if (worker && worker->CanResumePreparation()) worker->WatchPreparation();
        }
        const auto slot = static_cast<std::size_t>(item - proposed.media.begin());
        VnResult status = VN_OK;
        if (item != proposed.media.end()) {
            if (need.source.residentExactMedia) {
                status = mu::CheckResidentMusicWindow(request, need.source.pcmFrameCount, item->proof);
            } else {
                if (!item->reservation) return VN_BAD_PACK;
                if (item->proof.state != mu::MusicMediaState::Covered)
                    status = item->reservation->Poll(item->reservation->Request().key, item->proof, engine.pendingStreamReservations);
                if (status == VN_OK && !item->preflight && item->need.required != need.required)
                    status = item->reservation->Rebase(request, item->proof);
            }
            if (status == VN_OK) item->need = need;
        } else {
            auto& entry = proposed.media.emplace_back();
            entry.need = need;
            if (need.source.residentExactMedia) {
                status = mu::CheckResidentMusicWindow(request, need.source.pcmFrameCount, entry.proof);
            } else {
                harken::PCMRegistry::PackReference reference;
                if (engine.packs.LookupExactClosureReference(need.resourceClosureToken,
                        need.leaf.sound, engine.registry, &reference) != VN_OK || !reference.Range())
                    return VN_BAD_PACK;
                entry.reservation = std::make_unique<mu::MusicMediaReservation>();
                entry.readAt = earliest;
                entry.retryAt = proposed.retryAt;
                status = entry.reservation->Prepare(engine.streams, request, reference.Range(), entry.proof);
            }
        }
        if (tree.activated && (status != VN_OK || earliest > need.required.first)) {
            // Only a covered target of this exact pitch-adjusted handoff
            // can use the shorter lead. A blocked decoder still waits.
            if (status == VN_OK && PitchSeam(proposed.plan, need, pitch, earliest) &&
                tree.transport.ToMixFrame(need.required.first) >= engine.variables.EarliestReadCutFrame(engine))
                continue;
            mu::MediaDeadline deadline;
            const auto checked = mu::CheckMediaDeadline(proposed.plan, need.attempt, deadline, need.leaf.id);
            if (checked == VN_OK) {
                if (status == VN_OK && !proposed.media[slot].preflight &&
                    proposed.media[slot].proof.state == mu::MusicMediaState::Covered) {
                    const auto writable = tree.transport.ToLogicalFrame(FirstWritableMusicFrame(engine));
                    if (deadline.decisionBy >= writable) continue;
                    if (reapplyWrite && proposed.write && CanReplanCoveredLive(proposed.plan, deadline, writable, earliest)) {
                        *reapplyWrite = true;
                        continue;
                    }
                }
                if (deadline.liveTarget && status == VN_BACKPRESSURE) {
                    const auto& entry = proposed.media[slot];
                    if (NoStreamSlot(engine, entry) && !ReleasingTarget(tree, proposed.plan, deadline.owner, true))
                        return RejectMedia(engine, tree, proposed, need, deadline, now, VN_NO_STREAM);
                }
                if (status != VN_OK && status != VN_BACKPRESSURE)
                    return RejectMedia(engine, tree, proposed, need, deadline, now, status);
                // An outer reversal can take another read into its own
                // suppressed pickup. Keep ordinary Queue deadlines fixed.
                const auto lastRead = proposed.write ? deadline.rejoinThrough : 0;
                if (earliest > std::max(deadline.sourceLimit, lastRead)) {
                    if (deadline.liveTarget)
                        return RejectMedia(engine, tree, proposed, need, deadline, now, VN_DEVICE_ERROR);
                    if (proposed.write && &proposed == tree.proposal.get() && Reselects(tree.plan, proposed.plan)) {
                        // It is too late for this seam. Apply the write
                        // once the prepared row has started.
                        if (reapplyWrite && need.required.first <= now) *reapplyWrite = true;
                        else {
                            if (blocked) Remember(*blocked, 0);
                            waiting = true;
                        }
                        continue;
                    }
                    // The fixed prefix is allowed to finish. Report the resource
                    // still blocking this entry at its last possible admission.
                    const auto failure = opening && available && newVoices > *available ? VN_NO_VOICE :
                        status == VN_BACKPRESSURE && NoStreamSlot(engine, proposed.media[slot]) ? VN_NO_STREAM :
                        VN_BACKPRESSURE;
                    const auto cause = failure == VN_BACKPRESSURE && status == VN_OK ?
                        music_log::Cause::Plan : music_log::Cause::MediaFailure;
                    return RejectMedia(engine, tree, proposed, need, deadline, now, failure, cause);
                }
                if (reapplyWrite && earliest > deadline.firstRequired) {
                    const bool moving = deadline.liveTarget && std::any_of(proposed.plan.changes.begin(),
                        proposed.plan.changes.end(), [&](const auto& change) {
                            return change.attempt.op.owner == deadline.owner &&
                                change.stage == mu::ChangeStage::Prepared &&
                                (change.actualEnter == mu::EnterAt::SamePosition || ElasticPickup(change, earliest));
                        });
                    *reapplyWrite |= deadline.reapplyWrite || moving;
                }
                proposed.deferred |= earliest > deadline.firstRequired;
            }
            if (blocked && status == VN_BACKPRESSURE) Remember(*blocked, deadline.owner);
        }
        if (status == VN_BACKPRESSURE) {
            ReportWait(engine, tree, proposed, need, now);
            waiting = true;
            proposed.deferred |= need.required.first <= earliest;
            continue;
        }
        if (status != VN_OK) return status;
    }
    if (!waiting && !stagedForWrite.empty()) {
        for (auto& item : tree.buffered) {
            if (std::find(stagedForWrite.begin(), stagedForWrite.end(), item.reservation.get()) != stagedForWrite.end())
                proposed.media.push_back(std::move(item));
        }
        std::erase_if(tree.buffered, [](const auto& held) { return !held.reservation; });
    }
    return VN_OK;
}

VnResult ProveMedia(harken::Engine& engine, Tree& tree, Proposal& proposed, U64 now,
    U64 earliest, bool& waiting, bool* reapplyWrite = nullptr, Listeners* blocked = nullptr) {
    for (;;) {
        const auto status = ProveWindow(engine, tree, proposed, now, earliest, waiting, reapplyWrite, blocked);
        if (status != VN_OK || !proposed.rejected || !proposed.rejectedOwner) return status;
        // Restore just the refused switch. The same variable cut can have
        // more untested targets and readers that are still in flight.
        const auto pending = std::find_if(proposed.plan.changes.begin(), proposed.plan.changes.end(),
            [&](const auto& c) {
                return c.attempt.op.owner == proposed.rejectedOwner && c.stage == mu::ChangeStage::Prepared;
            });
        if (pending == proposed.plan.changes.end()) return VN_OK;
        proposed.refused.push_back(pending->attempt);
        MusicInputs inputs(engine, tree, tree.transport.ToMixFrame(earliest));
        const auto restored = mu::WithdrawUnstarted(inputs.Reader(), proposed.plan, pending->attempt, earliest,
            engine.musicSession->history, proposed.plan);
        if (restored != VN_OK) return restored;
        proposed.rejected = false;
        proposed.rejectedOwner = 0;
        if (blocked) blocked->clear();
        std::erase_if(proposed.media, [&](const auto& entry) {
            if (entry.pollingFor)
                return std::none_of(proposed.plan.changes.begin(), proposed.plan.changes.end(),
                    [&](const auto& c) {
                        return c.stage == mu::ChangeStage::Prepared && c.attempt.op.owner == entry.pollingFor;
                    });
            return std::none_of(proposed.plan.leaves.begin(), proposed.plan.leaves.end(),
                [&](const auto& leaf) { return SameMedia(entry.need, leaf.need); });
        });
    }
}

VnResult MoveLateEntry(harken::Engine& engine, Tree& tree, Proposal& proposed, U64 now, U64 earliest) {
    const auto late = std::find_if(proposed.media.begin(), proposed.media.end(),
        [&](const auto& entry) {
            return entry.need.required.first < earliest && !CurrentLeaf(tree, entry.need);
        });
    if (late == proposed.media.end()) {
        proposed.deferred = false;
        return VN_OK;
    }
    const auto attempt = late->need.attempt;
    MusicInputs inputs(engine, tree, tree.transport.ToMixFrame(earliest));
    mu::TreePlan shifted;
    const auto status = mu::DeferUntil(inputs.Reader(), proposed.plan, attempt, earliest,
        PlanningWindow(tree, now, proposed.through), engine.musicSession->history, shifted);
    if (status == VN_CAPABILITY_UNAVAILABLE) {
        mu::MediaDeadline deadline;
        if (mu::CheckMediaDeadline(proposed.plan, attempt, deadline, late->need.leaf.id) == VN_OK)
            return RejectMedia(engine, tree, proposed, late->need, deadline, now, status);
    }
    if (status != VN_OK) return status;
    proposed.plan = std::move(shifted);
    // The planner can replace the target subtree, including its leaf numbers.
    // Reuse only a proven decoder for the very same sound and handoff.
    auto previous = std::move(proposed.media);
    proposed.media.clear();
    for (const auto& leaf : proposed.plan.leaves) {
        const auto& need = leaf.need;
        if (need.source.residentExactMedia || CurrentLeaf(tree, need)) continue;
        auto request = MediaRequest(engine, tree, need);
        const auto bound = mu::BoundMusicMediaWindow(request, need.source.pcmFrameCount,
            engine.streams.RingFrames(), engine.config.blockFrames);
        if (bound != VN_OK) return RejectWindow(engine, tree, proposed, need, now, bound);
        for (auto& entry : previous) {
            if (!entry.reservation || entry.need.leaf.sound != need.leaf.sound ||
                entry.need.attempt.op != need.attempt.op ||
                entry.reservation->Rebase(request, entry.proof) != VN_OK) continue;
            entry.need = need;
            proposed.media.push_back(std::move(entry));
            break;
        }
    }
    proposed.deferred = false;
    return VN_OK;
}

bool ContainsAttempt(const mu::TreePlan& plan, const mu::Attempt& attempt) noexcept {
    if (!attempt.op.sequence && !attempt.op.owner) return true;
    for (const auto& instance : plan.instances)
        if (instance.attempt == attempt && instance.window.first < instance.window.last) return true;
    // A reversible outer cut keeps the inner Queue change for a possible
    // rejoin. Its empty target must not keep a published start or draw alive.
    // Only a transition to None needs no surviving target instance.
    for (const auto& change : plan.changes)
        if (change.attempt == attempt && !change.target && !change.targetReleased &&
            change.stage != mu::ChangeStage::Cancelled) return true;
    return false;
}

// A plan can nominate a new fade, but the old recovery still belongs to
// every published snapshot until the matching source binding is installed.
void FindTakeover(const mu::TreePlan& next, const harken::EngineMusicOperation& old, U64 at,
    std::vector<harken::EngineMusicTakeover>& cuts) {
    for (const auto& leaf : next.leaves) {
        if (std::none_of(old.members.begin(), old.members.end(),
                [&](const auto* member) { return SameLeaf(member->planned.need, leaf.need); })) continue;
        for (const auto& gain : leaf.gains) {
            if (gain.kind != mu::GainKind::FadeOut || gain.owner.root != old.attempt.op.root ||
                gain.owner.owner != old.attempt.op.owner) continue;
            const bool replacing = gain.transition && gain.first <= static_cast<mu::I64>(at) &&
                gain.last >= static_cast<mu::I64>(at);
            const bool rejoining = gain.replacedSequence && gain.replacedSequence == old.attempt.op.sequence &&
                gain.first >= static_cast<mu::I64>(at);
            if (!replacing && !rejoining) continue;
            for (const auto& change : next.changes) {
                if (change.attempt.op != gain.owner || change.attempt == old.attempt ||
                    change.stage == mu::ChangeStage::Cancelled || change.targetReleased) continue;
                cuts.push_back({old.desc.key, change.attempt, rejoining ? static_cast<U64>(gain.first) : at});
                return;
            }
        }
    }
}

using Claim = harken::EngineMusicClaim;
using MusicOp = harken::EngineMusicOperation;

VnResult WithdrawalConflict(Tree& tree, MusicOp& op, VnResult status, bool* held) noexcept {
    if (status != VN_IN_USE) return status;
    const auto receipt = op.audio.Receipt();
    const auto& key = receipt.key;
    const auto& id = tree.plan.origin.identity;
    if (key != op.desc.key || op.desc.transport != &tree.transport || key.treeGeneration != id.root ||
        op.attempt.op.root != id.root || key.firing != id.firing || key.ownerSlot != id.executionOrdinal ||
        key.cancellationEpoch != id.transport || key.ownerGeneration != op.attempt.op.owner ||
        key.transportEpoch != op.attempt.transport || key.attempt != op.attempt.attempt ||
        key.contentRevision != op.attempt.contentRevision || key.ruleRevision != op.attempt.ruleRevision)
        return VN_STALE_HANDLE;
    if (!receipt.locked || op.claimObserved) {
        if (!op.audio.TargetHeld()) return status;
        if (!held) return VN_BACKPRESSURE;
        *held = true;
        return status;
    }
    auto& claim = tree.claim.emplace();
    claim.key = key;
    claim.attempt = op.attempt;
    return status;
}

struct Withdrawal {
    MusicOp* op;
    U64 at;
    bool disarm;
    mu::Change* change = nullptr;
};

struct RetimedTarget {
    Leaf* leaf;
    harken::EngineMusicOperation* previous;
    mu::PlannedLeaf planned;
};

VnResult WithdrawSuperseded(Tree& tree, const mu::TreePlan& next, U64 now,
    const std::vector<RetimedTarget>& retimed, std::vector<harken::EngineMusicTakeover>& cuts, bool* held) {
    const auto superseded = [&](const Leaf* leaf) {
        return leaf->planned.need.required.first >= now &&
            std::none_of(retimed.begin(), retimed.end(), [&](const auto& r) { return r.leaf == leaf; }) &&
            std::none_of(next.leaves.begin(), next.leaves.end(),
                [&](const auto& l) { return SameLeaf(leaf->planned.need, l.need); });
    };
    const auto retain = [&](const harken::EngineMusicOperation& op) {
        if (op.anchor >= now && op.entryClip && std::none_of(next.instances.begin(), next.instances.end(),
            [&](const auto& i) { return i.id == op.entryClip; })) return false;
        // The planner retires [first, last) at last. The mixer still needs
        // the published source cut at that frame, even without its instance.
        const bool dueStop = op.anchor == now && op.purpose == harken::EngineMusicPurpose::Clock &&
            !op.members.empty() && std::any_of(op.events.begin(), op.events.end(),
                [](const auto& event) { return event.kind == mu::EventKind::HardStop; });
        return op.anchor < now || dueStop || ContainsAttempt(next, op.attempt);
    };
    std::vector<Withdrawal> work;
    for (auto& op : tree.operations) {
        if (op->retired || !op->published) continue;
        const bool recovery = op->purpose == harken::EngineMusicPurpose::Recovery;
        if (recovery || op->cancelled) {
            if (!op->audio.RecoveryComplete() && !(recovery && op->cancelled))
                FindTakeover(next, *op, now, cuts);
            continue;
        }
        if (retain(*op) ||
            std::any_of(retimed.begin(), retimed.end(), [&](const auto& r) { return r.previous == op.get(); })) continue;
        const auto receipt = op->audio.Receipt();
        if (receipt.key != op->desc.key) return VN_STALE_HANDLE;
        if (receipt.locked || op->audio.TargetHeld()) return WithdrawalConflict(tree, *op, VN_IN_USE, held);
        if ((op->purpose == harken::EngineMusicPurpose::Transition ||
             op->purpose == harken::EngineMusicPurpose::SourceContinuation) &&
            std::any_of(next.changes.begin(), next.changes.end(), [&](const auto& held) {
                return held.targetReleased && held.attempt == op->attempt && held.stage == mu::ChangeStage::Prepared;
            })) {
            if (!op->targetDisarmed) work.push_back({op.get(), now, true});
            continue;
        }
        U64 at = now;
        for (const auto& event : next.events) {
            if (event.attempt == op->attempt && event.kind == mu::EventKind::Withdraw) {
                at = std::clamp(event.frame, now, op->anchor);
                break;
            }
        }
        // Before the first execution there is no source fade to unwind.
        // Cancel this unused transition now so an unheard target returns
        // its decoder in time for the restored source's next fixed entry.
        if (op->purpose == harken::EngineMusicPurpose::Transition &&
            at <= op->desc.sourceFrame && at <= op->desc.targetFrame) at = now;
        FindTakeover(next, *op, at, cuts);
        mu::Change* change = nullptr;
        if (op->purpose == harken::EngineMusicPurpose::Transition) {
            const auto current = std::find_if(tree.plan.changes.begin(), tree.plan.changes.end(),
                [&](const auto& item) { return item.attempt == op->attempt; });
            if (current != tree.plan.changes.end()) change = &*current;
        }
        work.push_back({op.get(), at, false, change});
    }
    // No allocations between the first gate change and recording the last
    // outcome. A later failed CAS cannot roll back a successful withdrawal.
    for (const auto& [op, at, disarm, change] : work) {
        const auto result = disarm ? op->audio.DisarmTarget(op->desc.key) : op->audio.Cancel(op->desc.key, at);
        if (result != VN_OK) return WithdrawalConflict(tree, *op, result, held);
        op->withdrawnFromCurrentPlan = true;
        if (disarm) op->targetDisarmed = true;
        else {
            op->cancelled = true;
            if (change) change->committedWithdrawal = at;
        }
#if HARKEN_ENGINE_DEV && defined(HARKEN_TEST_CORE_INJECTION)
        if (tree.afterWithdrawalForTest) tree.afterWithdrawalForTest(tree, *op);
#endif
        if (disarm) continue;
        // A later claim does not undo an earlier successful cancellation.
        // Its unheard target can already report Stop during the wait.
        for (std::size_t i = 0; i < op->members.size() && i < op->bindings.size(); ++i) {
            auto* leaf = op->members[i];
            if (leaf->child && op->bindings[i].role == mu::MusicVoiceRole::Target && superseded(leaf))
                leaf->child->replacedBeforeOnset = true;
        }
        // A frozen logical clock cannot retire a cancelled voice. A
        // nested Queue can own the target through a transition instead
        // of an entry. Only stop wholly displaced, unheard targets.
        if (tree.transport.Frozen() && !op->members.empty() &&
            std::all_of(op->bindings.begin(), op->bindings.end(),
                [](const auto& b) { return b.role == mu::MusicVoiceRole::Target; }) &&
            std::all_of(op->members.begin(), op->members.end(), superseded))
            (void)op->audio.Stop(op->desc.key, tree.pausedMixFrame);
    }
    for (auto& leaf : tree.leaves) {
        if (leaf->withdrawn || !superseded(leaf.get())) continue;
        leaf->withdrawn = true;
        auto& child = *leaf->child;
        child.replacedBeforeOnset = true;
        if (child.pendingEntry) child.reason = harken::PlayableControlReason::StopRequested;
    }
    return VN_OK;
}

// The read may be polled by this listener across a replan. Installing it
// still requires proving the exact new source position and media window.
bool SameListenerInput(const mu::Need& prior, const mu::Need& need) noexcept {
    return prior.attempt.op == need.attempt.op && prior.leaf.sound == need.leaf.sound &&
        prior.leaf.clipId == need.leaf.clipId && prior.leaf.occurrenceOrdinal == need.leaf.occurrenceOrdinal &&
        prior.resourceClosureToken == need.resourceClosureToken && prior.contentRevision == need.contentRevision &&
        prior.sourceGeneration == need.sourceGeneration && prior.decodeEpoch == need.decodeEpoch;
}

// Keep only the unread prefix, never a voice, selection or published start.
// Returning to the source must prove the decoder window again.
void SaveHeldRead(harken::Engine& engine, Tree& tree, const mu::TreePlan& plan,
    const mu::Need& prior, const mu::MusicMediaReservation& media,
    std::vector<harken::EngineMusicPrebuffer>& saved) {
    const auto* held = mu::HeldSourceNeed(plan, prior);
    if (!held || !SameListenerInput(prior, *held)) return;
    const auto& need = *held;
    if (std::any_of(saved.begin(), saved.end(), [&](const auto& item) {
        return item.reservation && SameMedia(item.need, need) && item.need.required == need.required;
    })) return;
    auto request = MediaRequest(engine, tree, need);
    if (mu::BoundMusicMediaWindow(request, need.source.pcmFrameCount,
            engine.streams.RingFrames(), engine.config.blockFrames) != VN_OK) return;
    harken::EngineMusicPrebuffer item{.need = need};
    item.reservation = media.SaveUnheard(request, item.proof);
    if (item.reservation) saved.push_back(std::move(item));
}

bool RetargetHeldRead(harken::Engine& engine, Tree& tree, const mu::TreePlan& plan,
    harken::EngineMusicPrebuffer& entry) noexcept {
    if (!entry.reservation || entry.preflight || entry.pollingFor) return false;
    const auto* held = mu::HeldSourceNeed(plan, entry.need);
    if (!held || !SameListenerInput(entry.need, *held)) return false;
    if (SameMedia(entry.need, *held) && entry.need.required == held->required) return true;
    auto request = MediaRequest(engine, tree, *held);
    if (mu::BoundMusicMediaWindow(request, held->source.pcmFrameCount,
            engine.streams.RingFrames(), engine.config.blockFrames) != VN_OK ||
        !entry.reservation->Retime(request, entry.proof)) return false;
    entry.need = *held;
    return true;
}

void SnapshotHeldProposal(harken::Engine& engine, Tree& tree, const mu::TreePlan& plan,
    const Proposal* prior, std::vector<harken::EngineMusicPrebuffer>& saved) {
    if (!prior || &prior->plan == &plan) return;
    for (const auto& entry : prior->media)
        if (entry.reservation && !entry.preflight && !entry.pollingFor)
            SaveHeldRead(engine, tree, plan, entry.need, *entry.reservation, saved);
}

// Already detached prefixes and unfinished reads cannot be snapshotted.
// Transfer private ownership only after the old proposal is retired.
void TransferHeldReads(harken::Engine& engine, Tree& tree, const mu::TreePlan& plan, Proposal* prior) {
    if (!prior || &prior->plan == &plan) return;
    for (auto& entry : prior->media) {
        if (!entry.reservation || (!entry.reservation->HasSavedPrefix() &&
            entry.proof.state != mu::MusicMediaState::Buffering)) continue;
        if (!RetargetHeldRead(engine, tree, plan, entry)) continue;
        if (std::none_of(tree.buffered.begin(), tree.buffered.end(), [&](const auto& item) {
            return item.reservation && SameMedia(item.need, entry.need);
        })) tree.buffered.push_back(std::move(entry));
    }
}

// A replacement can need the only decoder held by its predecessor.
// These reservations have no voice and no published start to revoke.
void ReleaseSupersededBuffers(Tree& tree, const mu::TreePlan& plan) {
    std::erase_if(tree.buffered, [&](const auto& held) {
        if (HeldRead(plan, held.need)) return false;
        return std::none_of(plan.leaves.begin(), plan.leaves.end(), [&](const auto& leaf) {
            return SameMedia(held.need, leaf.need) && held.need.required.first == leaf.need.required.first;
        });
    });
}

U64 InstallFrame(harken::Engine& engine, const Tree& tree, const Leaf& leaf) noexcept {
    const auto full = QueueEarliestContinuationFrame(engine);
    if (!NeedsBindingLead(tree)) return full;
    // Speculative voices can arm on the rolling page. A pending variable
    // must have a publishable page before its value can seed the voice.
    for (const auto* binding : leaf.bindings) {
        float value{};
        U64 requested{};
        if (engine.variables.ScheduledValue(tree.plan.origin.identity.emitter,
                binding->descriptor.variableId, full, &value, nullptr, &requested) && requested)
            return std::max(full, engine.variables.EarliestReadCutFrame(engine));
    }
    return std::max(engine.timelinePool.PublishCutoffFrame(),
                    RollingPlayablePublicationFrame(engine, engine.mixer.BlocksRendered(), mu::forever));
}

// A pause releases reservations even for a covered prefix. Project the
// private plan before proving media: a new choice can replace a whole Clip.
VnResult ProjectProposalClock(harken::Engine& engine, Tree& tree, Proposal& proposal, U64 earliest) {
    const auto offset = tree.ProjectedMixOffset();
    auto& plan = proposal.plan;
    if (plan.origin.identity.mixOffset == offset && tree.selectionsReserved) return VN_OK;
    const auto& history = engine.musicSession->history;
    const auto rebased = mu::RebaseSelectionClock(plan, offset);
    if (rebased != VN_OK || !mu::SelectionNeedsRefresh(plan, history)) return rebased;
    MusicInputs inputs(engine, tree, tree.transport.ToMixFrame(earliest));
    mu::TreePlan projected;
    // Reprojection precedes media proof and must finish in this call, even
    // when the plan came from a time-sliced seek.
    auto service = plan.origin.service;
    service.work = mu::forever;
    const auto refreshed = mu::RefreshSelections(inputs.Reader(), plan, service, history, projected);
    if (refreshed != VN_OK) return refreshed;
    if (projected.moreWork) return VN_BACKPRESSURE;
    // A released reservation gets a new revision. Keep the published
    // bindings only if replay produced exactly the same ordered draws.
    if (std::equal(plan.selections.begin(), plan.selections.end(), projected.selections.begin(),
                   projected.selections.end(), [](const auto& a, const auto& b) {
        return a.start == b.start && a.row == b.row && a.proposed == b.proposed;
    })) {
        for (std::size_t i = 0; i < plan.selections.size(); ++i)
            plan.selections[i].revision = projected.selections[i].revision;
        // An unmounted successor has no ticket yet. Its fade deadline
        // can move even when every existing draw stayed the same.
        if (!mu::SelectionNeedsRefresh(plan, history)) return VN_OK;
    }
    std::erase_if(proposal.media, [&](const auto& entry) {
        return !entry.pollingFor && std::none_of(projected.leaves.begin(), projected.leaves.end(),
            [&](const auto& leaf) { return SameMedia(entry.need, leaf.need); });
    });
    plan = std::move(projected);
    return VN_OK;
}

// Undoes the registrations of an adoption that is refused or throws. The new
// leaves point into the batch, so this has to be destroyed before the batch.
struct AdoptionRollback {
    Tree& tree;
    const std::vector<RetimedTarget>& retimed;
    const std::size_t firstNew = tree.leaves.size();
    const std::uint32_t ordinal = tree.nextOrdinal;
    std::size_t held = 0;
    bool armed = true;

    ~AdoptionRollback() {
        if (!armed) return;
        while (held) retimed[--held].previous->audio.ReleaseTargetHold();
        tree.leaves.erase(tree.leaves.begin() + firstNew, tree.leaves.end());
        tree.nextOrdinal = ordinal;
    }
};

VnResult AdoptProposal(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
                       Tree& tree, Proposal& candidate, U64 now, bool* held = nullptr) {
    const auto& pitch = candidate.pitchBoundaries;
    auto& state = *row.scheduleAggregate->musicTree;
    auto& session = *engine.musicSession;
    // During resume the released prefix has stale tickets. ReflectReceipt
    // already copied its actual starts into the refreshed continuation.
    if (candidate.hasPrefix && tree.selectionsReserved) {
        // Copy first. A failed copy must not leave a mixed plan behind.
        auto current = tree.plan;
        current.origin.service.through = candidate.through;
        candidate.plan = std::move(current);
    }
    if (candidate.plan.origin.identity.mixOffset != tree.ProjectedMixOffset()) return VN_STALE_HANDLE;
    auto batch = std::make_unique<harken::EngineMusicScheduleBatch>();
    batch->children.reserve(candidate.media.size());
    state.batches.reserve(state.batches.size() + 1);
    tree.leaves.reserve(tree.leaves.size() + candidate.media.size());
    const bool fixedWindow = !candidate.write && &candidate == tree.proposal.get();
    if (candidate.write || fixedWindow) tree.buffered.reserve(tree.buffered.size() + candidate.media.size());
    std::vector<RetimedTarget> retimed;
    AdoptionRollback rollback{tree, retimed};
    std::vector<harken::EngineMusicPrebuffer> postponed;
    for (const auto& planned : candidate.plan.leaves) {
        const auto& need = planned.need;
        if (need.required.last <= now || CurrentLeaf(tree, need)) continue;
        const bool opening = MusicLeafIncluded(candidate.plan, planned, candidate.through);
        // The read window admits new work. Moving the same armed stream
        // does not allocate a voice or submit a new timeline start.
        if (!opening && pitch.empty()) continue;
        auto item = std::find_if(candidate.media.begin(), candidate.media.end(),
            [&](const auto& prepared) { return SameLeaf(prepared.need, need); });
        if (!opening || item == candidate.media.end()) {
            const auto move = PitchMovement(candidate.plan, need, pitch, 0);
            if (!opening && move == PitchMove::None) continue;
            if (move == PitchMove::None && !need.source.endMutationPossible) return VN_BACKPRESSURE;
            harken::EngineMusicOperation* previous = nullptr;
            auto* target = ReusablePitchTarget(engine, tree, candidate.plan, planned, move, &previous);
            if (!opening && !target) continue;
            if (!opening && need.source.residentExactMedia && previous->desc.sourceFrame >= now) continue;
            if (!opening && !need.source.residentExactMedia &&
                (engine.config.maxStreams || !engine.config.automaticRenderVoices)) {
                auto request = MediaRequest(engine, tree, need);
                if (target->media && mu::BoundMusicMediaWindow(request, need.source.pcmFrameCount,
                        engine.streams.RingFrames(), engine.config.blockFrames) == VN_OK) {
                    harken::EngineMusicPrebuffer saved{.need = need};
                    saved.reservation = target->media->SaveUnheard(request, saved.proof);
                    if (saved.reservation) postponed.push_back(std::move(saved));
                }
                continue;
            }
            if (!target || std::any_of(retimed.begin(), retimed.end(),
                    [&](const auto& held) { return held.leaf == target; })) return VN_STALE_HANDLE;
            retimed.push_back({target, previous, planned});
            continue;
        }
        if (item->preflight || item->proof.state != mu::MusicMediaState::Covered) return VN_BACKPRESSURE;
        auto& child = batch->children.emplace_back();
        const auto created = MakeMusicRecord(engine, tree, planned, child, true);
        if (created != VN_OK) return created;
        const auto mix = tree.transport.ToMixFrame(need.required.first);
        if (mix < row.startFrame || mix == mu::forever) return VN_INVALID_ARG;
        // Keep fixed choices replaceable until their first audible decision,
        // including an outgoing fade that precedes the target's first sample.
        auto install = InstallFrame(engine, tree, *child.musicLeaf);
        if (mix > install && !tree.inputs.empty() && !tree.root.demand.hasStreams && !tree.hasVoiceBindings) {
            mu::MediaDeadline deadline;
            if (mu::CheckMediaDeadline(candidate.plan, need.attempt, deadline, need.leaf.id) == VN_OK &&
                !deadline.liveTarget) {
                const auto decision = tree.transport.ToMixFrame(deadline.decisionBy);
                child.musicLeaf->pendingVoice = decision > install;
                install = std::max(install, decision);
            }
        }
        child.startOffsetFrames = std::clamp(install, row.startFrame, mix) - row.startFrame;
        child.musicLeaf->proof = item->proof;
    }
    auto history = session.history;
    if (tree.plan.origin.identity.transport != candidate.plan.origin.identity.transport)
        ReleaseMusicHistory(tree, history);
    if (tree.root.demand.hasStreams) {
        for (const auto& leaf : tree.leaves)
            if (!leaf->withdrawn && leaf->media && leaf->planned.need.required.first >= now &&
                leaf->receipt.firstRendered.load() == mu::forever)
                SaveHeldRead(engine, tree, candidate.plan, leaf->planned.need, *leaf->media, postponed);
        SnapshotHeldProposal(engine, tree, candidate.plan, tree.sourceWork.get(), postponed);
    }
    const auto pendingReads = tree.sourceWork && &candidate != tree.sourceWork.get()
        ? tree.sourceWork->media.size() : 0;
    if (!postponed.empty() || pendingReads)
        tree.buffered.reserve(tree.buffered.size() + candidate.media.size() + postponed.size() + pendingReads);
    auto status = ReserveMusicHistory(candidate.plan, history);
    for (auto& target : retimed) {
        if (status != VN_OK) break;
        status = target.previous->audio.HoldTarget(target.previous->desc.key);
        if (status == VN_OK) ++rollback.held;
        else status = WithdrawalConflict(tree, *target.previous, status, held);
    }
    std::vector<harken::EngineMusicTakeover> cuts;
    if (status == VN_OK) status = WithdrawSuperseded(tree, candidate.plan, now, retimed, cuts, held);
    if (status != VN_OK) {
        // Only published, unstarted instance entries actually withdrawn
        // in this plan may relinquish a ticket. Other owners still play.
        // The mixer claims each entry separately. An open published gate
        // may still win before the next service, even in this same quantum.
        // Collect outside the CAS loop, without retaining any media.
        std::vector<mu::detail::PublishedStart> starts;
        if (!session.history.pending.empty() && std::any_of(tree.operations.begin(), tree.operations.end(),
            [](const auto& op) { return op->withdrawnFromCurrentPlan; })) {
            starts = PublishedMusicStarts(session);
        }
        for (const auto& op : tree.operations) {
            if (!op->withdrawnFromCurrentPlan) continue;
            for (std::size_t i = 0; i < op->events.size(); ++i) {
                if (op->acknowledged[i]) continue;
                const auto result = mu::detail::WithdrawSelection(op->events[i], session.history, starts);
                if (result != VN_OK) {
                    tree.claim.reset();
                    return result;
                }
            }
        }
        return status;
    }
    tree.takeovers = std::move(cuts);
    for (auto& op : tree.operations) op->withdrawnFromCurrentPlan = false;
    rollback.armed = false;
    for (auto& [leaf, previous, planned] : retimed) {
        previous->cancelled = true;
        leaf->planned = std::move(planned);
        leaf->binding.beginFrame = leaf->planned.need.required.first;
        leaf->binding.endFrame = BindingEnd(leaf->planned);
        leaf->installed = false;
    }
    for (auto& child : batch->children) {
        auto& leaf = *child.musicLeaf;
        const auto item = std::find_if(candidate.media.begin(), candidate.media.end(),
            [&](const auto& prepared) { return SameLeaf(prepared.need, leaf.planned.need); });
        leaf.media = std::move(item->reservation);
    }
    // A voice shortage can shorten the window after a read starts.
    // Preserve that exact read for the next pass. A temporary prefix
    // cannot take ownership from the proposal that is still waiting.
    ReleaseSupersededBuffers(tree, candidate.plan);
    for (auto& saved : postponed) tree.buffered.push_back(std::move(saved));
    TransferHeldReads(engine, tree, candidate.plan, tree.sourceWork.get());
    if (candidate.write || fixedWindow) {
        for (auto& item : candidate.media) {
            if (!item.reservation || item.preflight || item.pollingFor ||
                item.need.required.first < candidate.through) continue;
            const bool covered = item.proof.state == mu::MusicMediaState::Covered;
            const bool retained = fixedWindow && (covered || item.proof.state == mu::MusicMediaState::Buffering) &&
                std::any_of(candidate.plan.leaves.begin(), candidate.plan.leaves.end(), [&](const auto& leaf) {
                    return SameMedia(item.need, leaf.need) && item.need.required == leaf.need.required;
                });
            if (retained || (covered && AnticipateStream(candidate, item.need)))
                tree.buffered.push_back(std::move(item));
        }
    }
    if (!batch->children.empty()) state.batches.push_back(std::move(batch));
    session.history = std::move(history);
    tree.selectionsReserved = true;
    music_log::Adopted(session, tree, candidate.plan, tree.transport.ToMixFrame(now), &tree.plan, candidate.refused);
    std::erase_if(tree.waiting, [&](const auto& c) {
        return std::any_of(candidate.plan.changes.begin(), candidate.plan.changes.end(), [&](const auto& installed) {
            return installed.attempt.op == c.attempt.op && installed.attempt.attempt >= c.attempt.attempt &&
                installed.stage != mu::ChangeStage::Cancelled;
        });
    });
    candidate.plan.nextSequence = std::max(tree.plan.nextSequence, candidate.plan.nextSequence);
    tree.plan = std::move(candidate.plan);
    tree.through = candidate.through;
    tree.needsAudio = true;
    return VN_OK;
}

bool WritesPitch(harken::Engine& engine, const Tree& tree, const harken::EngineMusicWrite& write,
                 const harken::EngineMusicLeaf& leaf, bool unplacedOnly = false) noexcept {
    for (const auto* binding : leaf.bindings) {
        if (binding->descriptor.targetId != harken::kTargetVoicePitch) continue;
        const auto id = binding->descriptor.variableId;
        if (!unplacedOnly && id == write.variable) return true;
        U64 requested{};
        float value{};
        bool unplaced{};
        if ((write.due || id == write.variable) &&
            engine.variables.ScheduledValue(tree.plan.origin.identity.emitter, id, write.due,
                                            &value, nullptr, &requested, &unplaced) &&
            requested == write.due && (!unplacedOnly || unplaced)) return true;
    }
    return false;
}

// Only a game update publishes variable pages to playing voices. A worker
// can keep preparing the score, but it cannot forecast the new pitch from
// an accepted write alone. Keep all writes in the same cut together, even
// when another variable was the last write coalesced at that boundary.
bool PendingPitchPage(harken::Engine& engine, const Tree& tree, const harken::EngineMusicWrite& write) noexcept {
    if (write.variable == VnVariableId{}) return false;
    // A command frontier can defer placement even during a game update.
    // Keep the write queued until the slice owns a page for the renderer.
    const bool unplacedOnly = !harken::detail::OnTimelineWorker();
    for (const auto& leaf : tree.leaves) {
        if (!leaf->receipt.followPitch || !leaf->installed || leaf->withdrawn) continue;
        if (WritesPitch(engine, tree, write, *leaf, unplacedOnly)) return true;
    }
    return false;
}

bool NextWrite(Tree& tree, U64 limit, harken::EngineMusicWrite& result) noexcept {
    bool found = false;
    const auto earlier = [](const auto& a, const auto& b) {
        return std::tie(a.due, a.sequence, a.ordinal) < std::tie(b.due, b.sequence, b.ordinal);
    };
    for (const auto& write : tree.writes)
        if (write.due <= limit && (!found || earlier(write, result))) {
            result = write;
            found = true;
        }
    if (tree.refresh && tree.refresh->due <= limit && (!found || earlier(*tree.refresh, result))) {
        result = *tree.refresh;
        found = true;
    }
    // Commands that became due while frozen share one logical boundary.
    // Read the last complete variable cut without replaying intermediate states.
    if (found && result.logicalDue != mu::forever) {
        const auto combine = [&](const auto& pending) {
            if (pending.due <= limit && pending.logicalDue == result.logicalDue && earlier(result, pending))
                result = pending;
        };
        for (const auto& pending : tree.writes) combine(pending);
        if (tree.refresh) combine(*tree.refresh);
    }
    return found;
}

void ConsumeWrite(Tree& tree, const harken::EngineMusicWrite& write) noexcept {
    const auto consumed = [&](const auto& pending) {
        return pending.due == write.due || (write.logicalDue != mu::forever &&
            pending.logicalDue == write.logicalDue && pending.due < write.due);
    };
    std::erase_if(tree.writes, consumed);
    if (tree.refresh && consumed(*tree.refresh)) tree.refresh.reset();
}

void RejectLookup(harken::Engine& engine, Tree& tree, const mu::Change& change,
                  VnObjectId sound, U64 now, VnResult result) {
    RefuseChoice(engine, tree, change, now);
    mu::Need need{};
    need.leaf.sound = sound;
    const auto key = change.attempt.op;
    const bool media = sound != VnObjectId{};
    music_log::Record(*engine.musicSession, tree, tree.plan, change, music_log::Event::Failed,
        tree.transport.ToMixFrame(now), media ? music_log::Cause::MediaFailure : music_log::Cause::Plan,
        result, media ? &need : nullptr);
    tree.plan.nextSequence = std::max(tree.plan.nextSequence, SaturatingAdd(key.sequence, 1));
    std::erase_if(tree.waiting, [&](const auto& old) { return old.attempt.op == key; });
}

void ReleaseObsoleteLookups(Tree& tree) noexcept {
    std::erase_if(tree.locations, [&](const auto& item) {
        return item->pending && std::none_of(tree.locating.begin(), tree.locating.end(), [&](const auto& job) {
            return item->token == job.token && item->sound == job.sound;
        });
    });
}

bool LookupReady(harken::Engine& engine, Tree& tree, U64 now, U64 earliest) {
    bool ready = false;
    std::erase_if(tree.locating, [&](const auto& job) {
        const auto change = std::find_if(tree.waiting.begin(), tree.waiting.end(),
            [&](const auto& c) { return c.attempt.op == job.key; });
        if (change == tree.waiting.end()) return true;
        if (earliest > std::min(change->sourceEnd, change->hardEnd)) {
            RejectLookup(engine, tree, *change, job.sound, now, VN_DEVICE_ERROR);
            return true;
        }
        const auto location = std::find_if(tree.locations.begin(), tree.locations.end(), [&](const auto& item) {
            return item->token == job.token && item->sound == job.sound;
        });
        ready |= location == tree.locations.end() || !(*location)->pending ||
            (*location)->pending->complete.load(std::memory_order_acquire) ||
            engine.streams.WorkerState() != harken::StreamWorkerState::Ready;
        return false;
    });
    ReleaseObsoleteLookups(tree);
    if (tree.locating.empty() && !tree.proposal) {
        tree.retryWrite.reset();
        tree.retryValues.clear();
    }
    return ready;
}

VnResult FollowMusicRevision(harken::Engine& engine, Tree& tree, U64 now, U64 earliest, U64 through) {
    const auto* published = engine.packComposition.Published();
    if (!published || published->compositeGeneration == tree.observedGeneration) return VN_OK;
    auto& session = *engine.musicSession;
    const auto generation = published->compositeGeneration;
    if (tree.pendingRevision && tree.pendingRevision->source.lease.compositeGeneration != generation) {
        const auto token = tree.pendingRevision->source.lease.resourceClosureToken;
        std::erase_if(tree.locations, [&](const auto& item) { return item->token == token; });
        tree.pendingRevision.reset();
    }
    const auto& authority = tree.original.lease;
    const auto& root = tree.original.root.handle->self;
    mu::MusicRevision revision{};
    const auto canFollow = mu::QueryMusicRevision(engine, authority, root.kind, root.stableId, revision);
    // A removal or an unrelated replacement cannot transfer an old firing
    // to a different definition owner. Keep its original authority alive.
    if (canFollow != VN_OK || (revision.partitionRevision == tree.lease.partitionRevision &&
        revision.contentRevision == tree.lease.contentRevision &&
        revision.resourceRevision == tree.lease.resourceRevision &&
        revision.programFingerprint == tree.root.handle.semanticFingerprint)) {
        tree.observedGeneration = generation;
        return VN_OK;
    }
    auto proposal = std::make_unique<Proposal>();
    proposal->through = through;
    tree.versions.reserve(tree.versions.size() + 1);
    auto version = tree.pendingRevision;
    if (!version) {
        version = std::make_shared<harken::EngineMusicVersion>();
        session.versions.reserve(session.versions.size() + 1);
        const auto acquired = mu::AcquireMusicRevision(engine, authority, root.kind, root.stableId, version->pin);
        if (acquired != VN_OK) return acquired;
        session.versions.push_back(version);
        auto& source = version->source;
        source.lease = version->pin.lease;
        source.view = version->pin.view;
        const auto resolved = mu::ResolveMusicNode(source.view, version->pin.ref, &source.root);
        if (resolved != VN_OK) return resolved;
    }
    const auto& source = version->source;
    tree.versions.push_back(version);
    const harken::EngineMusicSource previous = tree;
    static_cast<harken::EngineMusicSource&>(tree) = source;
    MusicInputs inputs(engine, tree, tree.transport.ToMixFrame(earliest));
    const auto& before = tree.proposal ? tree.proposal->plan : tree.plan;
    const auto result = mu::ReconcileRevision(inputs.Reader(), before, PlanningWindow(tree, now, through),
                                              session.history, proposal->plan);
    tree.pendingRevision.reset();
    if (result != VN_OK) {
        static_cast<harken::EngineMusicSource&>(tree) = previous;
        tree.versions.pop_back();
        if (result == VN_BACKPRESSURE && inputs.blocked) {
            tree.pendingRevision = version;
            // A replacement reader may share a worker with the old blocked
            // request. Give back only the obsolete private reservations.
            if (tree.proposal) std::erase_if(tree.proposal->media, [&](const auto& entry) {
                return entry.need.resourceClosureToken != source.lease.resourceClosureToken &&
                    entry.need.leaf.sound == inputs.blocked->sound;
            });
            inputs.DiscardOtherOpens();
        }
        if (result == VN_STALE_HANDLE || result == VN_PACK_INCOMPATIBLE) {
            tree.observedGeneration = generation;
            return VN_OK;
        }
        return result;
    }
    if (tree.proposal) {
        proposal->media = std::move(tree.proposal->media);
        proposal->deferred = tree.proposal->deferred;
        proposal->write = tree.proposal->write;
        proposal->sourceAdvanced = tree.proposal->sourceAdvanced;
        proposal->listeners = tree.proposal->listeners;
        proposal->pitchBoundaries = std::move(tree.proposal->pitchBoundaries);
        std::erase_if(proposal->media, [&](const auto& entry) {
            return std::none_of(proposal->plan.leaves.begin(), proposal->plan.leaves.end(),
                [&](const auto& leaf) { return SameMedia(entry.need, leaf.need); });
        });
    }
    tree.refusals.clear();
    tree.proposal = std::move(proposal);
    tree.observedGeneration = generation;
    return VN_OK;
}

bool LiveListener(const mu::Instance& instance) noexcept {
    if (instance.ref.kind != harken::PlayableKindV1::Container || !instance.node) return false;
    const auto& config = instance.node.program->containers[instance.node.handle->detail];
    return config.response == mu::Response::Live &&
        (config.mode == mu::Mode::Match || config.mode == mu::Mode::Blend);
}

bool HasPendingSwitch(const mu::TreePlan& plan) noexcept {
    return std::any_of(plan.instances.begin(), plan.instances.end(), [&](const auto& owner) {
        return LiveListener(owner) && std::any_of(plan.changes.begin(), plan.changes.end(), [&](const auto& change) {
            return change.stage == mu::ChangeStage::Prepared && change.attempt.op.owner == owner.id;
        });
    });
}

bool Related(const mu::TreePlan& plan, mu::InstanceId a, mu::InstanceId b) noexcept {
    return UnderInstance(plan, a, b) || UnderInstance(plan, b, a);
}

// A write can coincide with an in-flight fixed Queue read. Only a pitch
// projection is allowed to move the read to a different time.
void RetainFixedReads(harken::Engine& engine, Tree& tree, const Proposal& next,
    mu::RowsView<mu::PitchBoundary> pitch) {
    if (!tree.root.demand.hasStreams || (!tree.proposal && tree.buffered.empty())) return;
    for (const auto& leaf : next.plan.leaves) {
        const auto& need = leaf.need;
        if (need.source.residentExactMedia || need.rejoinOwner || CurrentLeaf(tree, need)) continue;
        mu::MediaDeadline scope;
        if (mu::CheckMediaDeadline(next.plan, need.attempt, scope, need.leaf.id) != VN_OK || scope.liveTarget)
            continue;
        auto request = MediaRequest(engine, tree, need);
        if (mu::BoundMusicMediaWindow(request, need.source.pcmFrameCount,
                engine.streams.RingFrames(), engine.config.blockFrames) != VN_OK) continue;
        const auto retain = [&](auto& item) {
            if (!item.reservation || item.preflight || item.pollingFor || !SameListenerInput(item.need, need))
                return false;
            if (SameMedia(item.need, need) && item.need.required == need.required) return true;
            if (!need.source.endMutationPossible && PitchMovement(next.plan, need, pitch, 0) == PitchMove::None)
                return false;
            if (engine.config.maxStreams && !MusicLeafIncluded(next.plan, leaf, next.through)) {
                if (auto saved = item.reservation->SaveUnheard(request, item.proof)) {
                    item.reservation = std::move(saved);
                    item.need = need;
                    return true;
                }
            }
            if (!item.reservation->Retime(request, item.proof)) return false;
            item.need = need;
            return true;
        };
        if (std::any_of(tree.buffered.begin(), tree.buffered.end(), retain) || !tree.proposal) continue;
        auto& media = tree.proposal->media;
        const auto found = std::find_if(media.begin(), media.end(), retain);
        if (found != media.end()) {
            tree.buffered.push_back(std::move(*found));
        } else if (tree.sourceWork && !HasPendingSwitch(next.plan) && tree.locating.empty()) {
            // A cancelled Live write and its source may both be waiting
            // for the same decoder. Restore a single owner for fixed reads.
            auto& source = tree.sourceWork->media;
            const auto staged = std::find_if(source.begin(), source.end(), retain);
            if (staged != source.end()) {
                tree.buffered.push_back(std::move(*staged));
                source.erase(staged);
            }
        }
    }
}

// A later variable cut may affect a different listener. Reuse physical
// work for an unchanged target but never promote an old proof directly.
void ReconcileWaiting(harken::Engine& engine, Tree& tree, Proposal& next, U64 now) {
    std::erase_if(tree.waiting, [&](const auto& c) {
        if (HasOperation(next.plan, c.attempt.op) ||
            std::any_of(tree.locating.begin(), tree.locating.end(),
                [&](const auto& lookup) { return lookup.key == c.attempt.op; })) return false;
        const auto& plan = tree.proposal ? tree.proposal->plan : tree.plan;
        music_log::Record(*engine.musicSession, tree, plan, c, music_log::Event::Cancelled,
                          tree.transport.ToMixFrame(now));
        return true;
    });
    if (!tree.proposal || tree.waiting.empty()) return;
    for (const auto& leaf : next.plan.leaves) {
        const auto& need = leaf.need;
        if (need.source.residentExactMedia || CurrentLeaf(tree, need)) continue;
        for (auto& old : tree.proposal->media) {
            if (!old.reservation || !SameListenerInput(old.need, need)) continue;
            auto& entry = next.media.emplace_back(std::move(old));
            entry.need = need;
            entry.pollingFor = 0;
            entry.preflight = true;
            next.sourceAdvanced = true;
            break;
        }
    }
}

VnResult ApplyWithdrawal(harken::Engine& engine, harken::EnginePlayableServiceRow& row, Tree& tree,
    const mu::Attempt& attempt, U64 now, U64 earliest, mu::Withdrawal scope, Proposal* replacement) {
    Proposal restored;
    MusicInputs inputs(engine, tree, tree.transport.ToMixFrame(earliest));
    const auto result = mu::WithdrawUnstarted(inputs.Reader(), tree.plan, attempt, earliest,
        engine.musicSession->history, restored.plan, scope);
    if (result != VN_OK) return result;
    restored.through = std::min(tree.through, earliest);
    const auto adopted = AdoptProposal(engine, row, tree, restored, now);
    if (tree.claim) {
        tree.claim->entry = Claim::Entry::Withdrawal;
        tree.claim->withdrawing = attempt;
        tree.claim->scope = scope;
        if (replacement) tree.claim->write = replacement->write;
    } else if (adopted == VN_OK) {
        tree.sourceWork.reset();
        if (replacement) replacement->sourceAdvanced = true;
    }
    return adopted;
}

// Retire the old choice even when the replacement still needs I/O.
// Continuing the previous plan here would start a superseded target at
// its old beat. Restore only this listener, keeping all unrelated cuts.
VnResult WithdrawForReplacement(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    Tree& tree, const mu::Change& next, U64 now, U64 earliest, bool mayWait, Proposal* replacement = nullptr) {
    const auto prior = std::find_if(tree.plan.changes.begin(), tree.plan.changes.end(), [&](const auto& old) {
        return old.stage == mu::ChangeStage::Prepared && old.attempt.op.owner == next.attempt.op.owner &&
            old.attempt != next.attempt;
    });
    if (prior == tree.plan.changes.end()) return VN_OK;
    // Changing an inner choice preserves the parent's transition and its
    // already running fade until that handoff can no longer meet the beat.
    const bool keepFade = mayWait && prior->attempt.op == next.attempt.op && prior->sync == next.sync &&
        prior->firstExecution < earliest && earliest < prior->lock &&
        std::any_of(tree.operations.begin(), tree.operations.end(), [&](const auto& op) {
            return op->attempt == prior->attempt && op->published && !op->retired && !op->cancelled &&
                op->purpose == harken::EngineMusicPurpose::Transition;
        });
    if (keepFade && prior->targetReleased) return VN_OK;
    const auto scope = keepFade ? mu::Withdrawal::UnheardTarget : mu::Withdrawal::EntireChange;
    return ApplyWithdrawal(engine, row, tree, prior->attempt, now, earliest, scope, replacement);
}

bool AdvancePitch(mu::MusicPitchCursor& cursor, U64 at) {
    if (cursor.after > at) return false;
    harken::SourcePhaseStep step;
    harken::ExactSourcePhase phase{cursor.phaseHigh, cursor.phaseLow};
    // A second write can interrupt a ramp. Advance only to the new
    // property page, including the previous ramp's exact final step.
    while (cursor.after < at && cursor.ramp) {
        cursor.ratio += cursor.step;
        if (!--cursor.ramp) cursor.ratio = cursor.target;
        if (!harken::DecodeSourcePhaseStep(cursor.ratio, &step)) return false;
        cursor.consumed = SaturatingAdd(cursor.consumed, harken::StepSourcePhase(step, &phase));
        ++cursor.after;
    }
    U64 consumed{};
    if (!harken::DecodeSourcePhaseStep(cursor.ratio, &step) ||
        !harken::TryJumpSourcePhase(step, phase, at - cursor.after, &consumed, &phase)) return false;
    cursor.consumed = SaturatingAdd(cursor.consumed, consumed);
    cursor.phaseHigh = phase.high;
    cursor.phaseLow = phase.low;
    cursor.after = at;
    return true;
}

harken::ResamplerAdvanceState PitchState(const mu::MusicPitchCursor& cursor) {
    harken::ResamplerAdvanceState state{};
    state.sourcePhase = {cursor.phaseHigh, cursor.phaseLow};
    state.currentRatio = cursor.ratio;
    state.targetRatio = cursor.target;
    state.rampStep = cursor.step;
    state.rampRemaining = cursor.ramp;
    state.absoluteStartFrame = cursor.after;
    return state;
}

// The last wrap is an output frame. Dividing the current source phase
// by the current rate loses time played at older rates (including ramps).
U64 LastWrap(const harken::KnownCompletionFactsV1& s, const mu::MusicPitchCursor& from,
             const mu::MusicPitchCursor& to, U64 entry) {
    const auto first = s.loopEndFrame - s.sourceStartFrame;
    if (s.loopCount == 1 || to.consumed < first) return entry;
    const auto span = s.loopEndFrame - s.loopStartFrame;
    auto pass = (to.consumed - first) / span;
    if (s.loopCount) pass = std::min<U64>(pass, s.loopCount - 2);
    const auto wrap = first + pass * span;
    if (wrap <= from.consumed) return entry;
    // Solve just the crossed distance, even if several passes fit in a block.
    auto state = PitchState(from);
    state.pcmFrameCount = wrap - from.consumed;
    state.loopsRemaining = 1;
    harken::ResamplerBoundaryResult result;
    if (harken::ResolveResamplerBoundary(state, harken::ResamplerBoundaryKind::NaturalEnd, 0, &result) &&
        result.available && result.outputFrame <= to.after) return result.outputFrame;
    return entry;
}

// A write is visible to the score before the voice's property page can
// render. Project the old phase up to that page, then use the same ramp
// convention as the resampler. A rendered cursor supersedes the forecast.
bool ProjectPitch(MusicInputs& inputs, harken::EngineMusicLeaf& leaf, U64 due, U64 at, mu::MusicPitchCursor& cursor) {
    auto source = leaf.planned.need.source;
    if (inputs.ResolvePitch(leaf.bindings, source) != VN_OK || source.resolvedSourceRatio == cursor.target)
        return false;
    if (!AdvancePitch(cursor, at)) return false;
    cursor.target = source.resolvedSourceRatio;
    U64 rampMs = 0;
    for (const auto* input : leaf.bindings) {
        if (input->descriptor.targetId != harken::kTargetVoicePitch || !input->descriptor.transitionMs) continue;
        const auto emitter = inputs.tree.plan.origin.identity.emitter;
        const auto id = input->descriptor.variableId;
        float before{}, after{};
        // Binding changes are ordered by the requested frame, even when
        // the actual ramp begins on a later writable page.
        if (due && inputs.engine.variables.ScheduledValue(emitter, id, due - 1, &before) &&
            inputs.engine.variables.ScheduledValue(emitter, id, due, &after) &&
            input->curve.Eval(before) == input->curve.Eval(after)) continue;
        rampMs = std::max<U64>(rampMs, input->descriptor.transitionMs);
    }
    cursor.ramp = static_cast<U32>(std::min<U64>(UINT32_MAX, (rampMs * source.mixRate + 999) / 1000));
    if (cursor.ramp) cursor.step = (cursor.target - cursor.ratio) / cursor.ramp;
    else cursor.ratio = cursor.target;
    return true;
}

U64 NaturalPitchEnd(harken::ResamplerAdvanceState state, U64 previous, U64 horizon) {
    harken::ResamplerBoundaryResult result;
    // Bound ramp stepping by the writable lookahead. For a distant
    // seam, a fastest-rate lower bound is enough to defer the work.
    const bool distantRamp = state.rampRemaining && state.absoluteStartFrame < horizon &&
                             state.rampRemaining > horizon - state.absoluteStartFrame;
    if (distantRamp) {
        const auto frames = horizon - state.absoluteStartFrame;
        const auto distance = state.pcmFrameCount - state.sourceIntegerFrame +
            (state.loopsRemaining - 1ull) * (state.loopEndFrame - state.loopStartFrame);
        harken::SourcePhaseStep fastest;
        if (previous > horizon &&
            harken::DecodeSourcePhaseStep(std::max(state.currentRatio, state.targetRatio), &fastest) &&
            harken::JumpSourcePhase(fastest, state.sourcePhase, frames) < distance) return mu::forever;
        // Keep the exact step through the horizon. Discard later results.
        state.rampRemaining = static_cast<U32>(frames + 1);
        state.targetRatio = state.currentRatio + state.rampStep * state.rampRemaining;
    }
    if (state.sourceIntegerFrame == state.pcmFrameCount) result = {true, state.absoluteStartFrame};
    else if (!harken::ResolveResamplerBoundary(state, harken::ResamplerBoundaryKind::NaturalEnd,
                                              0, &result) || !result.available) return mu::forever;
    // A completed quantum is immutable. A late successor may only
    // start on the first still writable frame, never before it.
    if (distantRamp && result.outputFrame > horizon) {
        if (previous > horizon) return mu::forever;
        result.outputFrame = SaturatingAdd(horizon, 1);
    }
    return result.outputFrame;
}

void CollectPitchBoundaries(harken::Engine& engine, Tree& tree, U64 earliest,
                            const harken::EngineMusicWrite* write, std::vector<mu::PitchBoundary>& boundaries) {
    // A late host update can leave the pitch page ahead of the mixer
    // but earlier than the queue's normal preparation lead.
    const auto page = write ? std::max(write->due, engine.variables.EarliestReadCutFrame(engine)) : 0;
    MusicInputs inputs{engine, tree, page};
    for (const auto& leaf : tree.leaves) {
        if (!leaf->receipt.followPitch || leaf->withdrawn || !leaf->installed) continue;
        mu::MusicPitchCursor cursor;
        if (!leaf->receipt.ReadPitch(cursor)) continue;
        const auto& need = leaf->planned.need;
        const auto instance = std::find_if(tree.plan.instances.begin(), tree.plan.instances.end(),
            [&](const auto& i) { return i.id == need.instance && i.attempt == need.attempt; });
        if (instance == tree.plan.instances.end() || instance->actualStart == mu::forever) continue;
        const bool infinite = need.source.loopCount == 0;
        const bool pitchWrite = !infinite && write && write->variable != VnVariableId{} &&
            WritesPitch(engine, tree, *write, *leaf);
        const auto cut = pitchWrite ? std::min(earliest, tree.transport.ToLogicalFrame(page)) : earliest;
        if (instance->exit <= cut || instance->hardEnd <= cut) continue;
        const auto& s = need.source;
        const bool looped = s.loopCount != 1;
        // Reconcile actual progress with the previous parameter page
        // before projecting a second write. No history grows per loop.
        auto& saved = leaf->projectedPitch;
        if (!saved.after) saved = {instance->actualStart, 0, s.sourcePhase.high, s.sourcePhase.low,
                                  s.resolvedSourceRatio, s.resolvedSourceRatio};
        if (cursor.after > saved.after) {
            if (looped) {
                leaf->cycleEntry = LastWrap(s, saved, cursor, leaf->cycleEntry);
                saved = cursor;
            }
        } else {
            if (!write) continue;
            cursor = saved;
        }
        if (infinite && !write) continue;
        const bool projected = write && write->variable != VnVariableId{} &&
            ProjectPitch(inputs, *leaf, write->due, tree.transport.ToLogicalFrame(page), cursor);
        mu::PitchBoundary boundary{instance->id, instance->exit};
        // Only Live ancestors consume pass timing. A Queue only needs
        // the bounded natural-end forecast, even on a long pitch ramp.
        const bool livePass = looped && write &&
            std::any_of(tree.plan.instances.begin(), tree.plan.instances.end(), [&](const auto& owner) {
                return LiveListener(owner) && UnderInstance(tree.plan, instance->id, owner.id);
            });
        if (livePass) {
            // A point exactly on a wrap still belongs to the outgoing pass.
            const auto before = earliest ? earliest - 1 : 0;
            auto probe = cursor.after > before ? saved : cursor;
            auto entry = LastWrap(s, saved, probe, leaf->cycleEntry);
            const auto start = probe;
            if (AdvancePitch(probe, before)) entry = LastWrap(s, start, probe, entry);
            boundary.cycleEntry = entry;
            if (cursor.after == earliest && LastWrap(s, saved, cursor, entry) == earliest)
                boundary.cycleExit = earliest;
        }
        if (projected) {
            if (looped) leaf->cycleEntry = LastWrap(s, saved, cursor, leaf->cycleEntry);
            saved = cursor;
        }
        auto state = PitchState(cursor);
        state.pcmFrameCount = s.pcmFrameCount;
        state.loopStartFrame = s.loopStartFrame;
        state.loopEndFrame = s.loopEndFrame;
        state.sourceStartFrame = s.sourceStartFrame;
        state.loopInfinite = infinite;
        harken::SetResamplerConsumedPosition(&state, s.sourceStartFrame, s.loopCount, cursor.consumed);
        harken::ResamplerBoundaryResult result;
        if (livePass && boundary.cycleExit == mu::forever &&
            harken::ResolveResamplerBoundary(state, harken::ResamplerBoundaryKind::CurrentLoopEnd,
                                             earliest ? earliest - 1 : 0, &result) && result.available)
            boundary.cycleExit = result.outputFrame;
        if (!infinite) {
            const auto end = NaturalPitchEnd(state, instance->exit, PreparationThrough(engine, earliest));
            if (end != mu::forever) {
                // Keep the projected page even when it equals today's lead.
                // A decoder retry can move that lead past the old seam.
                if (pitchWrite && projected) boundary.writableFrom = cursor.after;
                const auto first = std::min(earliest, boundary.writableFrom);
                if (instance->exit > first && instance->hardEnd > first) boundary.end = std::max(first, end);
                if (!looped) boundary.cycleExit = boundary.end;
            }
        }
        if (boundary.end != instance->exit || (looped && boundary.cycleExit != mu::forever))
            boundaries.push_back(boundary);
    }
}

VnResult PlanNext(harken::Engine& engine, harken::EnginePlayableServiceRow& row, Tree& tree, U64 now, U64 earliest,
    U64 through, const harken::EngineMusicWrite* write, U64 mediaReadyAt = 0,
    mu::RowsView<mu::InstanceId> listeners = {}, std::vector<mu::PitchBoundary>&& pitch = {}) {
    auto pending = std::make_unique<Proposal>();
    mu::Change unavailable;
    pending->through = through;
    const auto& history = engine.musicSession->history;
    const auto service = PlanningWindow(tree, now, through);
    const U64 readAt = write ? write->due : tree.transport.ToMixFrame(earliest);
    MusicInputs inputs{engine, tree, readAt};
    VnResult result;
    if (write) {
        // A published page may advance between two asynchronous metadata
        // reads. Preserve the values already consulted by this exact order.
        auto& retry = tree.retryWrite;
        if (!retry || std::tie(retry->due, retry->sequence, retry->ordinal) !=
                      std::tie(write->due, write->sequence, write->ordinal)) {
            tree.retryValues.clear();
            retry = *write;
        }
        inputs.retryable = true;
        pending->write = *write;
        pending->retryAt = mediaReadyAt;
        mu::Motive motive;
        motive.service = service;
        motive.received = write->logicalReceived == mu::forever ?
            tree.transport.ToLogicalFrame(write->received) : write->logicalReceived;
        motive.due = write->logicalDue == mu::forever ?
            tree.transport.ToLogicalFrame(write->due) : write->logicalDue;
        motive.immutableThroughExclusive = earliest;
        if (!tree.root.demand.hasStreams && !tree.hasVoiceBindings) {
            motive.fixedWritableMixFrame = FirstWritableMusicFrame(engine);
            motive.fixedWritableFrom = tree.transport.ToLogicalFrame(motive.fixedWritableMixFrame);
        }
        motive.physical = {write->received, write->due, tree.transport.ToMixFrame(now),
                           tree.transport.ToMixFrame(earliest)};
        motive.sequence = write->sequence;
        motive.ordinal = write->ordinal;
        motive.mediaReadyAt = mediaReadyAt;
        motive.listeners = listeners;
        motive.pitchBoundaries = pitch;
        auto reader = inputs.Reader();
        reader.unavailableTarget = &unavailable;
        Listeners independent;
        Listeners refused;
        if (const auto rc = FilterRefusals(tree, inputs, refused); rc != VN_OK) return rc;
        motive.refused = refused;
        std::vector<harken::EngineMusicLookup> locating;
        for (;;) {
            inputs.blocked = nullptr;
            unavailable = {};
            motive.waiting = tree.waiting;
            result = mu::Reconcile(reader, tree.plan, motive, history, pending->plan);
            // Resolving a newly selected target can reveal its first voice binding.
            // Rebuild the private plan with the parameter publication lead.
            if (tree.hasVoiceBindings && motive.fixedWritableFrom != mu::forever) {
                motive.fixedWritableFrom = motive.fixedWritableMixFrame = mu::forever;
                if (result == VN_OK) continue;
            }
            const bool unfit = result == VN_PACK_RESIDENT_CAPACITY;
            if ((!inputs.blocked && !unfit) || !unavailable.attempt.op.owner || !listeners.empty()) break;

            // An unprepared or oversized target cannot invalidate its
            // sounding source or a disjoint listener on this variable cut.
            const bool mayWait = result == VN_BACKPRESSURE &&
                earliest <= std::min(unavailable.sourceEnd, unavailable.hardEnd);
            const auto retired = WithdrawForReplacement(engine, row, tree, unavailable, now, earliest, mayWait);
            if (tree.claim) {
                tree.claim->entry = Claim::Entry::Lookup;
                tree.claim->write = *write;
                tree.claim->pitch = std::move(pitch);
                // Earlier siblings may already have registered a wait.
                // The locations own the reads. Do not prune this pass.
                for (const auto& job : locating)
                    if (std::none_of(tree.locating.begin(), tree.locating.end(), [&](const auto& other) {
                            return job.key == other.key && job.token == other.token && job.sound == other.sound;
                        })) tree.locating.push_back(job);
                return retired;
            }
            if (retired != VN_OK) return retired;
            const auto& key = unavailable.attempt.op;
            const auto sound = inputs.blocked ? inputs.blocked->sound : VnObjectId{};
            if (mayWait) {
                RememberWait(engine, tree, tree.plan, unavailable, now, true);
                locating.push_back({key, sound, inputs.blocked->token});
            } else {
                RejectLookup(engine, tree, unavailable, sound, now,
                             result == VN_BACKPRESSURE ? VN_DEVICE_ERROR : result);
            }
            if (independent.empty()) {
                for (const auto& i : tree.plan.instances)
                    if (LiveListener(i)) independent.push_back(i.id);
            }
            const auto removed = std::erase_if(independent, [&](auto id) {
                // Only the listeners on the selected path wait for the outer
                // clock. Unrelated stems inside the source can still change.
                return UnderInstance(tree.plan, key.owner, id) ||
                    (mayWait && Includes(unavailable.locked, id));
            });
            if (independent.empty() || !removed) {
                tree.locating = std::move(locating);
                ReleaseObsoleteLookups(tree);
                ReconcileWaiting(engine, tree, *pending, now);
                tree.proposal.reset();
                ConsumeWrite(tree, *write);
                if (tree.locating.empty()) {
                    tree.retryWrite.reset();
                    tree.retryValues.clear();
                }
                return VN_BACKPRESSURE;
            }
            motive.listeners = independent;
        }
        if (result == VN_OK && listeners.empty()) {
            tree.locating = std::move(locating);
            ReleaseObsoleteLookups(tree);
        }
    } else if (mu::SelectionNeedsRefresh(tree.plan, history, service.through)) {
        // A pickup can forecast a draw beyond the prior service window.
        // Revalidate it against intervening draws as it enters this window.
        result = mu::RefreshSelections(inputs.Reader(), tree.plan, service, history, pending->plan);
    } else {
        result = mu::Advance(inputs.Reader(), tree.plan, service, history, pending->plan);
    }
    if (result != VN_OK && result != VN_BACKPRESSURE && write) {
        tree.retryWrite.reset();
        tree.retryValues.clear();
    }
    if (result != VN_OK) return result;
    if (write && listeners.empty()) {
        for (auto& entry : tree.buffered) RetargetHeldRead(engine, tree, pending->plan, entry);
        const auto retiring = [&](Proposal* prior) {
            SnapshotHeldProposal(engine, tree, pending->plan, prior, tree.buffered);
            TransferHeldReads(engine, tree, pending->plan, prior);
        };
        retiring(tree.proposal.get());
        if (!pitch.empty()) retiring(tree.sourceWork.get());
        RetainFixedReads(engine, tree, *pending, pitch);
        if (tree.proposal && tree.proposal->write &&
            std::tie(write->due, write->sequence, write->ordinal) ==
                std::tie(tree.proposal->write->due, tree.proposal->write->sequence, tree.proposal->write->ordinal)) {
            for (auto& item : tree.proposal->media) {
                if (!item.reservation || item.need.source.residentExactMedia) continue;
                if (HasExactWindow(pending->plan, item.need)) pending->media.push_back(std::move(item));
            }
        }
        ReconcileWaiting(engine, tree, *pending, now);
        ReleaseSupersededBuffers(tree, pending->plan);
    }
    if (!pitch.empty() && listeners.empty()) {
        tree.sourceWork.reset();
        if (tree.locating.empty() && !HasPendingSwitch(tree.plan) && !HasPendingSwitch(pending->plan))
            pending->write.reset();
    }
    // Transfer only on success. A blocked header still owes the current
    // source the pitch projection computed for this update.
    pending->pitchBoundaries = std::move(pitch);
    tree.proposal = std::move(pending);
    return VN_OK;
}

// Lends the pending reads and pitch boundaries to a covered prefix. The reads
// always return. The boundaries stay with the prefix only once it is adopted.
struct ProposalLoan {
    Proposal& owner;
    Proposal& prefix;
    bool pitchConsumed = false;

    ProposalLoan(Proposal& from, Proposal& to) noexcept : owner(from), prefix(to) {
        prefix.media.swap(owner.media);
        prefix.pitchBoundaries.swap(owner.pitchBoundaries);
    }
    ~ProposalLoan() {
        owner.media.swap(prefix.media);
        if (!pitchConsumed) owner.pitchBoundaries.swap(prefix.pitchBoundaries);
    }
};

// Two fixed Clips may have independent starts inside a single device
// quantum. Only the frames at or after the earliest blocked decision wait.
// MusicLeafIncluded also keeps every synchronized pickup in its own group.
VnResult PublishCoveredPrefix(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    Tree& tree, Proposal& proposal, U64 now, U64 earliest) {
    if (proposal.write) return VN_OK;
    const auto covered = [&](const mu::PlannedLeaf& leaf) {
        const auto item = std::find_if(proposal.media.begin(), proposal.media.end(),
            [&](const auto& entry) { return SameLeaf(leaf.need, entry.need); });
        if (item != proposal.media.end())
            return !item->preflight && item->proof.state == mu::MusicMediaState::Covered;
        return leaf.need.required.first >= tree.transport.ToLogicalFrame(engine.variables.EarliestReadCutFrame(engine)) &&
            ReusablePitchTarget(engine, tree, proposal.plan, leaf,
                PitchMovement(proposal.plan, leaf.need, proposal.pitchBoundaries, earliest)) != nullptr;
    };
    auto boundary = std::min(proposal.through, tree.failureAt);
    // Admission may wait before allocating a media entry. Such a start
    // still bounds the prefix, just like a decoder waiting for bytes.
    for (const auto& leaf : proposal.plan.leaves) {
        const auto& need = leaf.need;
        if (CurrentLeaf(tree, need) || need.required.last <= now ||
            !MusicLeafIncluded(proposal.plan, leaf, proposal.through)) continue;
        if (covered(leaf)) continue;
        mu::MediaDeadline deadline;
        if (mu::CheckMediaDeadline(proposal.plan, need.attempt, deadline, need.leaf.id) != VN_OK ||
            deadline.liveTarget) return VN_OK;
        boundary = std::min(boundary, deadline.decisionBy);
    }
    if (boundary <= now || boundary >= proposal.through) return VN_OK;
    bool ready = false;
    for (const auto& leaf : proposal.plan.leaves) {
        if (CurrentLeaf(tree, leaf.need) || leaf.need.required.last <= now ||
            !MusicLeafIncluded(proposal.plan, leaf, boundary)) continue;
        if (!covered(leaf)) return VN_OK;
        ready = true;
    }
    if (!ready) return VN_OK;
    Proposal prefix;
    prefix.plan = proposal.hasPrefix && tree.selectionsReserved ? tree.plan : proposal.plan;
    prefix.through = boundary;
    prefix.plan.origin.service.through = boundary;
    prefix.plan.nextBoundary = std::min(prefix.plan.nextBoundary, boundary);
    const auto status = [&] {
        ProposalLoan loan{proposal, prefix};
        const auto adopted = AdoptProposal(engine, row, tree, prefix, now);
        loan.pitchConsumed = adopted == VN_OK;
        return adopted;
    }();
    if (status == VN_OK) proposal.hasPrefix = true;
    if (tree.claim) tree.claim->entry = Claim::Entry::Prefix;
    return status == VN_BACKPRESSURE ? VN_OK : status;
}

// A failed fixed Clip terminates this tree at its decision frame. Earlier
// independent starts still own their samples, even if the failing window
// could not be allocated and never appeared in the reservation list.
VnResult FinishFixedPrefix(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    Tree& tree, U64 now, U64 earliest) {
    if (now >= tree.failureAt) return tree.failureResult;
    auto& pending = tree.sourceWork && tree.sourceWork->rejected ? tree.sourceWork : tree.proposal;
    if (!pending || !pending->rejected || pending->write) return VN_OK;
    auto& proposal = *pending;
    const auto through = proposal.through;
    const auto limit = tree.failureAt;
    if (limit >= through) return VN_OK;
    proposal.through = limit;
    bool waiting = false;
    auto status = ProveMedia(engine, tree, proposal, now, earliest, waiting);
    proposal.through = through;
    if (status != VN_OK) return status;
    status = PublishCoveredPrefix(engine, row, tree, proposal, now, earliest);
    if (tree.claim) return VN_OK;
    if (!waiting && tree.failureAt == limit && status == VN_OK && proposal.hasPrefix) pending.reset();
    return status;
}

// A waiting target has no authority over the audible branch. Continue the
// latter with its own decoder reservations and receipts until the target
// can be projected onto the latest source instance.
VnResult ContinueSource(harken::Engine& engine, harken::EnginePlayableServiceRow& row, Tree& tree,
    U64 now, U64 earliest, U64 through, std::vector<mu::PitchBoundary> pitch = {}) {
    // Header reads may span several services without a media proposal.
    // At the last writable boundary, restore the source just as for PCM.
    for (;;) {
        const auto expired = std::find_if(tree.plan.changes.begin(), tree.plan.changes.end(), [&](const auto& c) {
            return c.stage == mu::ChangeStage::Prepared && c.targetReleased &&
                (c.lock <= earliest || std::any_of(tree.refusals.begin(), tree.refusals.end(),
                    [&](const auto& refusal) { return refusal.owner == c.attempt.op.owner; }));
        });
        if (expired == tree.plan.changes.end()) break;
        const auto adopted = ApplyWithdrawal(engine, row, tree, expired->attempt, now, earliest,
            mu::Withdrawal::EntireChange, tree.proposal.get());
        if (tree.claim || adopted == VN_BACKPRESSURE) return VN_OK;
        if (adopted != VN_OK) return adopted;
    }
    auto& work = tree.sourceWork;
    if (!work || !pitch.empty() || work->sourceAdvanced) {
        if (pitch.empty() && work) pitch = work->pitchBoundaries;
        if (pitch.empty() && tree.proposal) pitch = tree.proposal->pitchBoundaries;
        const bool project = !pitch.empty();
        if (!work && !project && (through <= tree.through || (tree.plan.nextBoundary >= through && !tree.plan.moreWork)))
            return VN_OK;
        auto prefix = std::make_unique<Proposal>();
        prefix->through = through;
        MusicInputs inputs{engine, tree, tree.transport.ToMixFrame(earliest)};
        // The pitch page already affects the mixer. Rebuild the sounding
        // branch without committing the listener whose read is pending.
        prefix->pitchBoundaries = std::move(pitch);
        mu::Motive clock;
        clock.service = PlanningWindow(tree, now, through);
        clock.immutableThroughExclusive = earliest;
        clock.pitchBoundaries = prefix->pitchBoundaries;
        const auto& history = engine.musicSession->history;
        const auto advanced = project ?
            mu::AdvanceSource(inputs.Reader(), tree.plan, clock, history, prefix->plan) :
            mu::Advance(inputs.Reader(), tree.plan, clock.service, history, prefix->plan);
        if (advanced == VN_BACKPRESSURE) return VN_OK;
        if (advanced != VN_OK) return advanced;
        if (work) {
            prefix->media = std::move(work->media);
            std::erase_if(prefix->media, [&](const auto& item) {
                return !HasExactWindow(prefix->plan, item.need);
            });
        }
        work = std::move(prefix);
    }
    bool waiting = false;
    auto result = ProveMedia(engine, tree, *work, now, earliest, waiting);
    if (result != VN_OK) return result;
    if (waiting && !work->rejected) {
        result = PublishCoveredPrefix(engine, row, tree, *work, now, earliest);
        if (tree.claim) return VN_OK;
        if (work->hasPrefix && tree.proposal) tree.proposal->sourceAdvanced = true;
        return result;
    }
    if (work->rejected) {
        if (tree.failureAt != mu::forever) return FinishFixedPrefix(engine, row, tree, now, earliest);
        work.reset();
        return VN_OK;
    }
    result = AdoptProposal(engine, row, tree, *work, now);
    if (tree.claim) {
        tree.claim->entry = Claim::Entry::Source;
        return VN_OK;
    }
    if (result == VN_BACKPRESSURE) return VN_OK;
    work.reset();
    if (result == VN_OK && tree.proposal) {
        tree.proposal->sourceAdvanced = true;
        tree.proposal->pitchBoundaries.clear();
    }
    return result;
}

// Replaying a write after source advancement must preserve a covered
// decision on an unpublished page. New reads keep the full scheduling lead.
U64 CoveredDecisionFrame(const harken::Engine& engine, const Tree& tree, const Proposal& request,
    U64 earliest, mu::RowsView<mu::InstanceId> listeners) noexcept {
    const auto writable = tree.transport.ToLogicalFrame(FirstWritableMusicFrame(engine));
    for (const auto& item : request.media) {
        if (item.preflight || item.proof.state != mu::MusicMediaState::Covered ||
            item.need.required.first > earliest) continue;
        mu::MediaDeadline scope;
        if (mu::CheckMediaDeadline(request.plan, item.need.attempt, scope, item.need.leaf.id) == VN_OK &&
            scope.liveTarget && (scope.decisionBy >= writable || CanReplanCoveredLive(request.plan, scope, writable, earliest)) &&
            (listeners.empty() || Includes(listeners, scope.owner)))
            return writable;
    }
    return earliest;
}

U64 NextDecodeFrame(const harken::Engine& engine, const Proposal& request, U64 earliest,
    mu::RowsView<mu::InstanceId> listeners) {
    const auto interval = engine.config.blockFrames * std::max<U64>(engine.controlUpdateQuanta, 1);
    U64 lead = 0, limit = mu::forever;
    for (const auto& item : request.media) {
        if (!item.reservation || (!item.preflight && item.need.required.first >= earliest)) continue;
        const auto owner = item.pollingFor ? item.pollingFor :
            item.need.rejoinOwner ? item.need.rejoinOwner : item.need.attempt.op.owner;
        if (!listeners.empty() && !Includes(listeners, owner)) continue;
        if (!item.need.rejoinOwner) {
            const auto change = std::find_if(request.plan.changes.begin(), request.plan.changes.end(),
                [&](const auto& ch) {
                    return ch.stage == mu::ChangeStage::Prepared &&
                        (item.pollingFor ? owner == ch.attempt.op.owner : item.need.attempt == ch.attempt);
                });
            if (change == request.plan.changes.end()) continue;
            if (ElasticPickup(*change, earliest)) limit = std::min(limit, change->sync);
            else if (change->actualEnter != mu::EnterAt::SamePosition) continue;
        }

        // An unchanged write can reuse a still-writable read. Rebuild
        // at its original alignment, not the first sample of a later Clip.
        if (item.preflight && item.reservation->Request().firstFrame >= earliest) {
            if (item.retryAt > earliest) lead = std::max(lead, item.retryAt - earliest);
            continue;
        }
        // A forecast must not skip past the finite source and turn
        // SamePosition into a fresh start from silence.
        mu::MediaDeadline scope;
        if (!item.need.rejoinOwner &&
            mu::CheckMediaDeadline(request.plan, item.need.attempt, scope, item.need.leaf.id) == VN_OK &&
            scope.liveTarget && scope.sourceLimit != mu::forever)
            limit = std::min(limit, std::max(earliest, scope.sourceLimit ? scope.sourceLimit - 1 : 0));

        // Only learn from retries. A first read can spend whole beats
        // waiting for a grid or an unrelated source to become available.
        const auto budget = item.retryAt > item.readAt ? item.retryAt - item.readAt : interval;
        const auto elapsed = earliest - std::min(earliest, item.readAt);
        const auto measured = SaturatingAdd(std::max(interval, elapsed), interval);
        lead = std::max(lead, std::min(measured, SaturatingAdd(budget, budget)));
    }
    return std::min(limit, SaturatingAdd(earliest, lead));
}

VnResult ReuseStreams(harken::Engine& engine, Tree& tree, Proposal& refreshed,
    Proposal& prior, U64 now) {
    for (const auto& leaf : refreshed.plan.leaves) {
        const auto& need = leaf.need;
        if (need.source.residentExactMedia || CurrentLeaf(tree, need) ||
            (!MusicLeafIncluded(refreshed.plan, leaf, refreshed.through) && !AnticipateStream(refreshed, need))) continue;
        auto request = MediaRequest(engine, tree, need);
        const auto bound = mu::BoundMusicMediaWindow(request, need.source.pcmFrameCount,
            engine.streams.RingFrames(), engine.config.blockFrames);
        if (bound != VN_OK) return RejectWindow(engine, tree, refreshed, need, now, bound);
        if (std::any_of(refreshed.media.begin(), refreshed.media.end(),
            [&](const auto& item) { return SameMedia(item.need, need); })) continue;
        for (auto& item : prior.media) {
            if (!item.reservation || item.proof.state != mu::MusicMediaState::Covered ||
                item.need.leaf.sound != need.leaf.sound ||
                item.need.resourceClosureToken != need.resourceClosureToken ||
                item.need.attempt.op.owner != need.attempt.op.owner) continue;
            const auto status = item.reservation->Rebase(request, item.proof);
            if (status != VN_OK && item.reservation->Retarget(request, item.proof) != VN_OK) {
                // A faster source can bring the same cut forward. Its old
                // proof cannot move backwards, but a matching unread decoder
                // can be polled again for the earlier window.
                if (need.attempt.op != item.need.attempt.op ||
                    request.firstFrame >= item.reservation->Request().firstFrame ||
                    !item.reservation->Retime(request, item.proof)) continue;
            }
            auto& reused = refreshed.media.emplace_back(std::move(item));
            reused.need = need;
            reused.pollingFor = 0;
            reused.preflight = false;
            break;
        }
    }
    return VN_OK;
}

VnResult RefreshReadyTarget(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    Tree& tree, U64 now, U64 earliest, U64 through) {
    auto& proposal = *tree.proposal;
    if (!proposal.refused.empty()) {
        // Reapplying the entire variable write would retry a sibling which
        // already received a terminal failure on this same write.
        if (proposal.listeners.empty()) {
            for (const auto& instance : tree.plan.instances)
                if (LiveListener(instance)) proposal.listeners.push_back(instance.id);
        }
        for (const auto& attempt : proposal.refused)
            std::erase_if(proposal.listeners, [&](auto id) { return Related(tree.plan, id, attempt.op.owner); });
        if (proposal.listeners.empty()) {
            proposal.rejected = true;
            return VN_OK;
        }
    }
    earliest = CoveredDecisionFrame(engine, tree, proposal, earliest, proposal.listeners);
    const auto ready = NextDecodeFrame(engine, proposal, earliest, proposal.listeners);
    const auto write = *tree.proposal->write;
    auto prior = std::move(tree.proposal);
    const auto result = PlanNext(engine, row, tree, now, earliest, through, &write, ready, prior->listeners,
                                 std::move(prior->pitchBoundaries));
    if (result != VN_OK) {
        tree.proposal = std::move(prior);
        return result;
    }
    auto& refreshed = *tree.proposal;
    refreshed.refused = std::move(prior->refused);
    refreshed.split = prior->split;
    for (auto& change : refreshed.plan.changes) {
        if (change.stage != mu::ChangeStage::Prepared || change.received != write.logicalReceived) continue;
        if (change.timingReason == mu::Reason::None) change.timingReason = mu::Reason::LateMedia;
    }
    return ReuseStreams(engine, tree, refreshed, *prior, now);
}

// Listeners which move on their own leave the rows and clips of the same
// write behind. Apply it once more when the last of them is done.
void ReapplySplitWrite(Tree& tree, const harken::EngineMusicWrite& write) noexcept {
    if (tree.refresh) return;
    tree.refresh = write;
    tree.refresh->variable = {};
}

// A transition is atomic at its owning listener. A new Segment with four
// stems is one target. Two existing Match listeners in a Segment can each
// move as soon as their own target is covered.
VnResult PublishIndependent(harken::Engine& engine, harken::EnginePlayableServiceRow& row, Tree& tree,
    U64 now, U64 earliest, U64 through, const Listeners& blocked, bool& waiting) {
    auto& pending = *tree.proposal;
    if (!pending.write || !tree.activated || Includes(blocked, 0) ||
        (pending.rejected && !pending.rejectedOwner)) return VN_OK;
    Listeners ready;
    const auto consider = [&](mu::InstanceId owner) {
        if (!owner || owner == pending.rejectedOwner || Includes(blocked, owner) ||
            (!pending.listeners.empty() && !Includes(pending.listeners, owner))) return;
        const auto found = std::find_if(tree.plan.instances.begin(), tree.plan.instances.end(),
            [owner](const auto& i) { return i.id == owner; });
        if (found == tree.plan.instances.end() || !LiveListener(*found)) return;
        if (pending.rejectedOwner && Related(tree.plan, owner, pending.rejectedOwner)) return;
        for (auto other : blocked) if (Related(tree.plan, owner, other)) return;
        Remember(ready, owner);
    };
    for (const auto& change : pending.plan.changes) {
        if (change.stage == mu::ChangeStage::Prepared && !ContainsAttempt(tree.plan, change.attempt))
            consider(change.attempt.op.owner);
    }
    // A reversal has no incoming target or proof. It must still withdraw
    // its previously prepared audio before that earlier decision locks.
    for (const auto& prior : tree.plan.changes) {
        if (prior.stage == mu::ChangeStage::Prepared && !HasOperation(pending.plan, prior.attempt.op))
            consider(prior.attempt.op.owner);
    }
    for (const auto& item : pending.media) {
        if (item.proof.state != mu::MusicMediaState::Covered) continue;
        mu::MediaDeadline scope;
        if (mu::CheckMediaDeadline(pending.plan, item.need.attempt, scope, item.need.leaf.id) == VN_OK)
            consider(scope.owner);
    }
    if (ready.empty()) return VN_OK;
    auto prior = std::move(tree.proposal);
    const auto write = *prior->write;
    earliest = CoveredDecisionFrame(engine, tree, *prior, earliest, ready);
    auto at = prior->independentAt;
    if (!at || at < earliest) {
        at = NextDecodeFrame(engine, *prior, earliest, ready);
        if (at == earliest && !prior->sourceAdvanced) at = 0;
    }
    auto status = PlanNext(engine, row, tree, now, earliest, through, &write, at, ready);
    if (status != VN_OK) {
        tree.proposal = std::move(prior);
        return status;
    }
    auto candidate = std::move(tree.proposal);
    tree.proposal = std::move(prior);
    candidate->media = std::move(pending.independentMedia);
    std::erase_if(candidate->media, [&](const auto& entry) {
        return !HasExactWindow(candidate->plan, entry.need);
    });
    status = ReuseStreams(engine, tree, *candidate, pending, now);
    if (status != VN_OK || candidate->rejected) return status;
    // Replanning SamePosition may change the input sample. Retire just
    // the superseded private reads before reserving their replacements.
    // Waiting siblings and the currently audible sources keep their slots.
    std::erase_if(pending.media, [&](const auto& item) {
        if (item.need.source.residentExactMedia) return false;
        if (item.pollingFor) return Includes(ready, item.pollingFor);
        mu::MediaDeadline scope;
        return mu::CheckMediaDeadline(pending.plan, item.need.attempt, scope, item.need.leaf.id) == VN_OK &&
            scope.liveTarget && Includes(ready, scope.owner);
    });
    bool stillWaiting = false;
    status = ProveMedia(engine, tree, *candidate, now, earliest, stillWaiting);
    if (status != VN_OK || candidate->rejected) return status;
    if (stillWaiting) {
        if (pending.rejected && blocked.empty()) {
            // A failed decoder must not discard its sibling's first read.
            candidate->listeners = std::move(ready);
            candidate->split = true;
            pending = std::move(*candidate);
            waiting = true;
            return VN_OK;
        }
        // Hold the real input and the owning listener separately. A
        // newly selected Clip may have no matching leaf in the old plan.
        std::erase_if(candidate->media, [&](auto& item) {
            if (!item.reservation) return false;
            mu::MediaDeadline scope;
            if (mu::CheckMediaDeadline(candidate->plan, item.need.attempt, scope, item.need.leaf.id) != VN_OK ||
                !scope.liveTarget || !Includes(ready, scope.owner)) return false;
            auto& held = pending.media.emplace_back(std::move(item));
            held.pollingFor = scope.owner;
            held.preflight = true;
            pending.sourceAdvanced = true;
            return true;
        });
        pending.independentAt = at;
        pending.independentMedia = std::move(candidate->media);
        return VN_OK;
    }
    pending.independentAt = 0;
    pending.independentMedia.clear();
    status = AdoptProposal(engine, row, tree, *candidate, now);
    if (tree.claim) {
        tree.claim->entry = Claim::Entry::Independent;
        tree.claim->write = pending.write;
        pending.independentAt = at;
        pending.independentMedia = std::move(candidate->media);
        return status;
    }
    if (status != VN_OK) return status;
    tree.sourceWork.reset();
    // Retain original I/O until it resolves, then re-evaluate just those
    // owners at the current clock using the original variable snapshot.
    pending.listeners = blocked;
    pending.sourceAdvanced = true;
    pending.rejected = blocked.empty();
    pending.rejectedOwner = 0;
    pending.split = true;
    waiting = !blocked.empty();
    return VN_OK;
}

void StopTreeAudio(Tree& tree, U64 frame, U64 fadeLimit) noexcept {
    if (tree.audioStopIssued || !tree.activated) return;
    tree.audioStopIssued = true;
    // A paused transport has no more samples to advance a voice ramp.
    if (tree.plan.paused) fadeLimit = std::min(fadeLimit, std::max(frame, tree.pausedMixFrame));
    for (const auto& op : tree.operations)
        if (op->published && !op->retired) StopMusicOperation(*op, frame, fadeLimit);
}

// ObserveMusicAudio must collect the completed block's Sync receipts
// before the service closes the journal and releases selection history.
void CancelTree(harken::Engine& engine, Tree& tree, U64 frame) noexcept {
    if (tree.cancelled) return;
    music_log::End(*engine.musicSession, tree, frame, music_log::Cause::Stop);
    tree.waiting.clear();
    tree.locating.clear();
    tree.cancelled = true;
    tree.claim.reset();
    tree.takeovers.clear();
    tree.refresh.reset();
    tree.retryWrite.reset();
    tree.retryValues.clear();
    tree.buffered.clear();
    tree.locations.clear();
    tree.pendingRevision.reset();
    tree.sourceWork.reset();
    tree.proposal.reset();
    // A Stop scheduled on the timeline has just been applied. Leave its voices the short fade it gave them.
    const auto fade = (U64{engine.config.mixRate.SampleRate()} * harken::kTimelineStopDeclickMs + 999) / 1000;
    StopTreeAudio(tree, frame, SaturatingAdd(frame, fade));
    for (auto& leaf : tree.leaves)
        if (!leaf->installed && leaf->media) leaf->media->Cancel();
    tree.startDeferred = HasPendingMusicStart(tree, engine.musicSession->history, true);
    if (!tree.startDeferred) ReleaseMusicHistory(tree, engine.musicSession->history);
}

} // namespace

void StopMusicTree(harken::Engine& engine, harken::EnginePlayableServiceRow& row, bool fade) noexcept {
    if (!row.scheduleAggregate || !row.scheduleAggregate->musicTree) return;
    const auto frame = engine.mixer.BlocksRendered() * engine.config.blockFrames;
    // Only the mixer knows when it consumed Stop. Do not race its fade
    // with a second deadline based on the last control-side block count.
    if (auto& tree = row.scheduleAggregate->musicTree->tree) StopTreeAudio(*tree, frame, fade ? mu::forever : frame);
}

VnResult AdvanceMusicTree(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t frame, bool cancelling) noexcept try {
    auto& tree = *row.scheduleAggregate->musicTree->tree;
    if (cancelling) {
        CancelTree(engine, tree, frame);
        return VN_OK;
    }
    if (tree.failed) return tree.failureResult;
    if (!tree.activated || tree.cancelled) return VN_OK;
    const auto observed = tree.transport.ToLogicalFrame(frame);
    if (tree.failureAt != mu::forever && observed >= tree.failureAt) return tree.failureResult;
    if (tree.startDeferred) return VN_OK;
    if (tree.plan.paused || (tree.transport.Frozen() && tree.controlState != VN_MUSIC_ACTION_RESUMING)) return VN_OK;
    std::vector<mu::PitchBoundary> pitch;
    if (tree.claim) {
        const auto& claim = *tree.claim;
        const auto found = std::find_if(tree.operations.begin(), tree.operations.end(), [&](const auto& op) {
            return op->desc.key == claim.key && op->attempt == claim.attempt && !op->retired;
        });
        if (found == tree.operations.end() || (*found)->audio.Receipt().key != claim.key) return VN_STALE_HANDLE;
        const auto& op = **found;
        if (!op.claimObserved) return VN_OK;
        // The audio receipt can arrive before the mixer's public block
        // counter passes the entry. Replan only beyond the taken prefix.
        if (op.entryClip && observed <= op.anchor) return VN_OK;
        // CollectReceipts may have had to defer a history write. The
        // target receipt alone cannot advance an unacknowledged instance.
        for (std::size_t i = 0; i < op.events.size(); ++i) {
            const auto& event = op.events[i];
            if (!op.acknowledged[i] && event.kind == mu::EventKind::Start && !event.leaf) return VN_OK;
        }
        if (claim.entry == Claim::Entry::Lookup || claim.entry == Claim::Entry::Proposal) {
            if (claim.write) tree.refresh = claim.write;
            pitch = std::move(tree.claim->pitch);
        } else if (claim.entry == Claim::Entry::Source && tree.sourceWork) {
            // Rebuild against the newly acknowledged source and current
            // clock. Keep the old reads until their windows can be matched.
            tree.sourceWork->sourceAdvanced = true;
        }
        tree.claim.reset();
    }
    const auto now = std::max(tree.plan.origin.service.now, observed);
    const auto physical = QueueEarliestContinuationFrame(engine);
    const auto earliest = std::max(now, tree.transport.ToLogicalFrame(physical));
    for (auto* pending : {tree.proposal.get(), tree.sourceWork.get()}) {
        if (!pending) continue;
        const auto result = ProjectProposalClock(engine, tree, *pending, earliest);
        if (result == VN_BACKPRESSURE) return VN_OK;
        if (result != VN_OK) return result;
    }
    if (tree.failureAt != mu::forever) return FinishFixedPrefix(engine, row, tree, observed, earliest);
    // A stream needs a request tick and a completion tick before the last
    // writable page. Do not start the read at the publication deadline.
    const auto interval = engine.config.blockFrames * std::max<U64>(engine.controlUpdateQuanta, 1);
    const auto buffer = (static_cast<U64>(engine.config.prebufferMs) * engine.config.mixRate.SampleRate() + 999) / 1000;
    const auto ioLead = std::max<U64>(earliest - now, engine.config.blockFrames);
    // The next two pulls can each span the publication lead. Bound the
    // read window from below without adding that lead to an already
    // sufficient buffer and occupying a stream before an earlier Play.
    const auto pull = U64{engine.timelinePool.PublishLeadQuanta()} * engine.config.blockFrames;
    const auto lookahead = tree.root.demand.hasStreams ?
        std::max(SaturatingAdd(pull, pull),
                 SaturatingAdd(SaturatingAdd(interval, interval), SaturatingAdd(ioLead, buffer))) :
        NeedsBindingLead(tree) ? std::max(harken::detail::HandoffReserve(engine),
                                        SaturatingAdd(ioLead, std::max(ioLead, interval))) : engine.config.blockFrames;
    const auto through = std::max(PreparationThrough(engine, now), SaturatingAdd(earliest, lookahead));
    // The first read may have been in flight when the handoff moved.
    // Release its slot as soon as the producer has a prefix to keep.
    if (engine.config.maxStreams) {
        for (auto& item : tree.buffered) {
            if (!item.reservation || item.proof.state != mu::MusicMediaState::Buffering ||
                !item.proof.ringToken) continue;
            if (item.need.required.first < through && !HeldRead(tree.plan, item.need) &&
                (!tree.proposal || !HeldRead(tree.proposal->plan, item.need))) continue;
            const auto& request = item.reservation->Request();
            if (auto saved = item.reservation->SaveUnheard(request, item.proof)) {
                item.reservation = std::move(saved);
            } else if (engine.streams.QueryReplacement({static_cast<U32>(item.proof.ringToken),
                    item.proof.preparationGeneration}) == harken::StreamManager::PreparationState::Failed) {
                // Poll owns the fault and drops its failed slot immediately.
                (void)item.reservation->Poll(request.key, item.proof, engine.pendingStreamReservations);
            }
        }
    }
    if (observed >= tree.base && !tree.plan.instances.empty() &&
        tree.plan.instances.front().actualStart != mu::forever)
        row.lastAppliedBlockSequence = std::max(row.lastAppliedBlockSequence, frame / engine.config.blockFrames);
    if (tree.controlState == VN_MUSIC_ACTION_SEEKING && tree.controlAt == mu::forever)
        return ContinueSource(engine, row, tree, now, earliest, through);
    harken::EngineMusicWrite write;
    const auto generation = tree.observedGeneration;
    const auto followed = FollowMusicRevision(engine, tree, now, earliest, through);
    if (followed == VN_BACKPRESSURE)
        return ContinueSource(engine, row, tree, now, earliest, through);
    if (followed != VN_OK) return followed;
    const bool revised = generation != tree.observedGeneration && tree.proposal;
    const bool due = NextWrite(tree, physical, write);
    const bool pendingPitch = due && PendingPitchPage(engine, tree, write);
    bool changed = due && !pendingPitch;
    const bool retry = !changed && !tree.locating.empty() && LookupReady(engine, tree, now, earliest) &&
                       tree.retryWrite;
    if (!changed && !retry && !tree.locating.empty() && !tree.proposal)
        return ContinueSource(engine, row, tree, now, earliest, through);
    if (retry) {
        write = *tree.retryWrite;
        changed = true;
    } else if (revised) {
        changed = false;
    }

    // The install cut can already see a new pitch while the playing
    // source still awaits its page. Recheck an unheard stream's rate
    // without projecting or consuming the source write.
    const bool refreshStream = pendingPitch && !changed && !revised && tree.proposal && !tree.proposal->write &&
        std::any_of(tree.proposal->media.begin(), tree.proposal->media.end(), [](const auto& media) {
            return media.reservation && !media.preflight && !media.pollingFor && media.need.source.endMutationPossible;
        });
    if (refreshStream) {
        write = {{}, 0, frame, physical, engine.logicCommits.Current(), UINT32_MAX};
        changed = true;
    }
    if (pitch.empty() && (changed || !tree.proposal))
        CollectPitchBoundaries(engine, tree, earliest, changed ? &write : nullptr, pitch);
    if (!pitch.empty() && !changed) {
        write = {{}, 0, frame, physical, engine.logicCommits.Current(), UINT32_MAX};
        changed = true;
    }
    if (changed || !tree.proposal) {
        if (!changed && (through <= tree.through ||
            (tree.plan.nextBoundary >= through && !tree.plan.moreWork)) &&
            !mu::SelectionNeedsRefresh(tree.plan, engine.musicSession->history)) return VN_OK;
        const auto status = PlanNext(engine, row, tree, now, earliest, through, changed ? &write : nullptr,
                                     retry ? earliest : 0, {}, std::move(pitch));
        if (status == VN_BACKPRESSURE)
            return changed ? ContinueSource(engine, row, tree, now, earliest, through, std::move(pitch)) : VN_OK;
        if (status != VN_OK) return tree.claim ? VN_OK : status;
        if (changed && !refreshStream) ConsumeWrite(tree, write);
    }
    auto& pending = *tree.proposal;
    // A live read can outlast its proposal window. Admit its voice on
    // this pass if the cursor is still writable, including exact equality.
    if (pending.write && pending.through < through && std::any_of(pending.media.begin(), pending.media.end(),
        [&](const auto& item) {
            return item.reservation && item.need.required.first >= pending.through &&
                item.need.required.first >= earliest && item.need.required.first < through;
        })) pending.through = pending.plan.origin.service.through = through;
    bool waiting = false;
    bool reapplyWrite = pending.sourceAdvanced;
    Listeners blocked;
    auto status = ProveMedia(engine, tree, pending, now, earliest, waiting, &reapplyWrite,
                             pending.write ? &blocked : nullptr);
    if (status != VN_OK) return status;
    // A no-op write or pure reversal can leave just a fixed Queue read.
    // Keep one owner and allow earlier, covered rows to publish immediately.
    if (waiting && pending.write && !pending.rejected && !Reselects(tree.plan, pending.plan) &&
        tree.locating.empty() && tree.waiting.empty() && !HasPendingSwitch(pending.plan) &&
        blocked.size() == 1 && blocked.front() == 0 &&
        std::none_of(pending.plan.leaves.begin(), pending.plan.leaves.end(),
            [](const auto& leaf) { return leaf.need.rejoinOwner != 0; })) {
        tree.sourceWork.reset();
        pending.write.reset();
    }
    if ((waiting || pending.rejected) && pending.write) {
        for (const auto& change : pending.plan.changes) {
            if (change.stage != mu::ChangeStage::Prepared || !Includes(blocked, change.attempt.op.owner)) continue;
            status = WithdrawForReplacement(engine, row, tree, change, now, earliest, true, &pending);
            if (status == VN_BACKPRESSURE) return VN_OK;
            if (status != VN_OK) return tree.claim ? VN_OK : status;
            RememberWait(engine, tree, pending.plan, change, now, true);
        }
        status = PublishIndependent(engine, row, tree, now, earliest, through, blocked, waiting);
        if (status == VN_BACKPRESSURE) return ContinueSource(engine, row, tree, now, earliest, through);
        if (status != VN_OK) return tree.claim ? VN_OK : status;
    }
    if (!waiting && !pending.rejected && reapplyWrite && pending.write) {
        status = RefreshReadyTarget(engine, row, tree, now, earliest, through);
        if (status == VN_BACKPRESSURE) return ContinueSource(engine, row, tree, now, earliest, through);
        if (status != VN_OK) return tree.claim ? VN_OK : status;
        if (!tree.proposal->rejected) status = ProveMedia(engine, tree, *tree.proposal, now, earliest, waiting);
        if (status != VN_OK) return status;
    }
    auto& proposal = *tree.proposal;
    if (proposal.deferred && !waiting && !proposal.rejected) {
        proposal.through = through;
        status = MoveLateEntry(engine, tree, proposal, now, earliest);
        if (status != VN_OK) return status;
        if (!proposal.rejected) status = ProveMedia(engine, tree, proposal, now, earliest, waiting);
        if (status != VN_OK) return status;
    }
    if (proposal.rejected) {
        if (tree.failureAt != mu::forever) return FinishFixedPrefix(engine, row, tree, observed, earliest);
        if (proposal.write && proposal.split) ReapplySplitWrite(tree, *proposal.write);
        tree.proposal.reset();
        if (tree.locating.empty()) {
            tree.retryWrite.reset();
            tree.retryValues.clear();
        }
        return ContinueSource(engine, row, tree, now, earliest, through);
    }
    if (waiting) {
        if (proposal.write) return ContinueSource(engine, row, tree, now, earliest, through);
        status = PublishCoveredPrefix(engine, row, tree, proposal, now, earliest);
        return tree.claim ? VN_OK : status;
    }
    bool held = false;
    status = AdoptProposal(engine, row, tree, proposal, now, &held);
    if (tree.claim || held) {
        const auto retry = proposal.write.value_or(harken::EngineMusicWrite{{}, 0, frame, physical,
            engine.logicCommits.Current(), UINT32_MAX});
        if (tree.claim) {
            tree.claim->write = retry;
            tree.claim->pitch = std::move(proposal.pitchBoundaries);
        } else {
            tree.refresh = retry;
        }
        // Outstanding reads must survive the retry. PlanNext reconciles
        // their exact windows when the receipt has advanced the source.
        if (!tree.root.demand.hasStreams) {
            tree.proposal.reset();
            tree.sourceWork.reset();
        }
        return VN_OK;
    }
    if (status == VN_BACKPRESSURE) return VN_OK;
    if (status == VN_OK) {
        if (proposal.write && proposal.split) ReapplySplitWrite(tree, *proposal.write);
        tree.proposal.reset();
        tree.sourceWork.reset();
        if (tree.locating.empty()) {
            tree.retryWrite.reset();
            tree.retryValues.clear();
        }
    }
    return status;
} catch (...) {
    harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage);
    return VN_OUT_OF_MEMORY;
}

std::optional<std::uint64_t> MusicSegmentBoundary(const harken::EnginePlayableServiceRow& row,
    std::uint32_t rate, harken::ActionQuantizeTimingV1 timing, std::uint64_t after) noexcept {
    using Timing = harken::ActionQuantizeTimingV1;
    const auto& tree = row.scheduleAggregate->musicTree->tree;
    if (!tree || tree->cancelled || tree->failed || tree->plan.instances.empty()) return {};
    const auto& root = tree->plan.instances.front();
    const auto offset = tree->ProjectedMixOffset();
    // A seek may project the grid origin before a delayed root actually
    // enters. Its first playable frame is eligible if it is itself on-grid.
    const auto first = root.window.first;
    const auto logical = std::max(after - std::min(after, offset), first ? first - 1 : 0);
    if (root.ref.kind != harken::PlayableKindV1::Segment || logical >= root.exit || logical > INT64_MAX)
        return {};

    // V22 stores only the effective Exit marker. Entry is the grid origin,
    // including when a pickup or a seek puts it away from the service start.
    U64 boundary = root.exit;
    if (timing == Timing::NextBeat || timing == Timing::NextBar) {
        const auto& s = root.node.program->segments[root.node.handle->detail];
        mu::Instant next{};
        if (!mu::NextGrid(s.clock, s.ticks.exit, {root.entry}, rate, static_cast<mu::I64>(logical),
                          timing == Timing::NextBar, next) || next.frame < 0) return {};
        boundary = static_cast<U64>(next.frame);
    } else if (timing != Timing::NextMarker && timing != Timing::ExitMarker) {
        return {};
    }
    if (boundary > root.hardEnd || boundary > root.window.last || boundary >= tree->failureAt) return {};
    const auto frame = SaturatingAdd(boundary, offset);
    if (frame == mu::forever || frame <= after || (tree->plan.paused && frame >= tree->pausedMixFrame))
        return {};
    return frame;
}

bool MusicExitExpected(const harken::EngineMusicLeaf& leaf) noexcept {
    return leaf.withdrawn || leaf.scheduledExit;
}

// Paused trees also need writable pages for a resume, but do not have
// a physical deadline until the transport starts moving again.
static std::optional<U64> NextMusicDecision(const harken::Engine& engine) noexcept {
    std::optional<U64> next;
    for (const auto& tree : engine.musicSession->trees) {
        if (!tree->activated || tree->cancelled || tree->failed) continue;
        const auto boundary = tree->plan.paused ? mu::forever : tree->transport.ToMixFrame(tree->plan.nextBoundary);
        next = std::min(next.value_or(mu::forever), boundary);
    }
    return next;
}

bool EarlierMusicNeedsCapacity(const harken::Engine& engine, U64 frame, U32 voices, bool needsStream) noexcept {
    if (!engine.musicSession) return false;
    const bool lastVoices = voices && !engine.config.automaticRenderVoices &&
        AvailableUnclaimedRenders(engine) <= voices;
    const bool lastStream = needsStream && engine.config.maxStreams &&
        engine.streams.FreeSlotCount() <= U64{engine.pendingStreamReservations} + 1;
    if (!lastVoices && !lastStream) return false;
    for (const auto& tree : engine.musicSession->trees) {
        if (!tree->activated || tree->cancelled || tree->failed || tree->plan.paused) continue;
        if ((lastVoices || tree->root.demand.hasStreams) &&
            tree->transport.ToMixFrame(tree->plan.nextBoundary) < frame) return true;
    }
    return false;
}

// A Queue may request its start only once. Keep the withheld request
// with the music session, never with individual playback rows. Recheck
// actual committed pages and all timeline blockers on every pass.
U64 MusicPublicationCutoff(harken::Engine& engine, U64 observed, U64 requested) noexcept {
    if (!engine.musicSession) return requested;
    auto& session = *engine.musicSession;
    auto& pending = session.pendingPublicationThrough;
    const auto decision = NextMusicDecision(engine);
    if (!decision) {
        pending = 0;
        return requested;
    }
    const auto& pool = engine.timelinePool;
    const auto frame = RollingPlayablePublicationFrame(engine, observed, mu::forever);
    const auto rolling = SaturatingAdd(frame, pool.QuantumFrames());
    if (session.publicationEpoch != pool.Epoch() || pending <= std::max(rolling, pool.PublishCutoffFrame())) {
        session.publicationEpoch = pool.Epoch();
        pending = 0;
    }
    const auto arm = SaturatingAdd(pool.WindowStartFrame(), harken::detail::HandoffArmLead(engine));
    const auto through = std::min(arm, *decision);
    const auto floor = requested <= through ? requested : std::min(rolling, requested);
    if (requested > floor) pending = std::max(pending, requested);
    return pool.LastCommittedPageEnd(floor, std::min(pending, through));
}

bool MusicTreeFinished(harken::EnginePlayableServiceRow& row, std::uint64_t frame) noexcept {
    const auto& tree = *row.scheduleAggregate->musicTree->tree;
    if (!tree.activated || tree.plan.paused || tree.plan.moreWork || tree.proposal || !tree.locating.empty() || tree.transport.Frozen() ||
        tree.failureAt != mu::forever)
        return false;
    if (tree.plan.instances.empty()) return true;
    const auto& root = tree.plan.instances.front();
    const auto now = tree.transport.ToLogicalFrame(frame);
    // The last draws can have nothing to play. They still count once the
    // mixer has passed them.
    if (std::any_of(tree.plan.selections.begin(), tree.plan.selections.end(), [&](const auto& t) {
            return t.start <= now && std::any_of(tree.plan.instances.begin(), tree.plan.instances.end(),
                [&](const auto& i) { return i.id == t.instance && i.silent && i.actualStart == mu::forever; });
        })) return false;
    // A rolling queue has an unknown end, and a denied or replaced leaf can retire
    // before the next item enters the publication window. Such a gap cannot finish
    // the tree while the planner still has a boundary to service.
    if (root.end == mu::EndKind::Unknown && row.childLiveCount == 0 && !tree.leaves.empty())
        return tree.plan.nextBoundary == mu::forever;
    return now >= root.window.last;
}

VnResult PrepareMusicSeek(harken::Engine& engine, Tree& old, harken::MusicSeekRoot& root,
    mu::SelectionHistory& history, mu::I64 position, U64 at, bool& waiting) {
    auto* row = engine.ResolvePlayableService(old.service);
    if (!row || !row->scheduleAggregate || !row->scheduleAggregate->musicTree ||
        row->scheduleAggregate->musicTree->tree.get() != &old || old.cancelled || old.failed ||
        row->phase == harken::EnginePlayableStartPhase::Cancelling || at < row->startFrame)
        return VN_STALE_HANDLE;
    auto& tree = *root.fresh;
    if (tree.observedGeneration != old.observedGeneration) {
        root.progress = {};
        tree.retryValues.clear();
    }
    tree.service = old.service;
    tree.view = old.view;
    tree.lease = old.lease;
    tree.root = old.root;
    tree.original = old.original;
    tree.versions = old.versions;
    tree.observedGeneration = old.observedGeneration;
    tree.base = at;
    tree.through = PreparationThrough(engine, at);
    tree.nextOrdinal = old.nextOrdinal;
    if (old.plan.origin.identity.transport == mu::forever) return VN_INVALID_ARG;
    const bool container = tree.root.handle->self.kind == harken::PlayableKindV1::Container;
    if (!container) {
        const auto rc = mu::TimelineBounds(tree.root, engine.config.mixRate.SampleRate(),
                                           tree.contentStart, tree.contentEnd);
        if (rc != VN_OK) return rc;
        position = std::max(position, tree.contentStart);
        if (position >= tree.contentEnd) return VN_INVALID_ARG;
    }
    tree.plan.origin = old.plan.origin;
    auto& origin = tree.plan.origin;
    ++origin.identity.transport;
    origin.identity.mixOffset = 0;
    origin.mode = mu::StartMode::Position;
    origin.position = position;
    // Allow a control pass one layout step per frame of publication lead.
    // A long random queue can yield without imposing any depth or time limit.
    const U64 work = static_cast<U64>(engine.config.blockFrames) *
        std::max<U64>(1, engine.timelinePool.PublishLeadQuanta());
    origin.service = PlanningWindow(tree, at, tree.through, work);
    for (const auto& [id, prior] : tree.retryValues) {
        float current;
        if (!engine.variables.ScheduledValue(origin.identity.emitter, id, at, &current)) return VN_UNKNOWN_ID;
        if (current != prior) {
            root.progress = {};
            tree.retryValues.clear();
            break;
        }
    }
    MusicInputs inputs(engine, tree, at);
    inputs.retryable = true;
    auto& proposed = root.proposed;
    proposed.through = tree.through;
    // SeekAll has already removed the old generation's uncommitted draws
    // from the private history. Keep the last unfinished cursor until every
    // sibling and reader is ready, so only the final slice needs rebasing.
    auto result = root.progress.moreWork ?
        mu::Advance(inputs.Reader(), root.progress, origin.service, history, proposed.plan) :
        mu::LocateAt(inputs.Reader(), origin, history, proposed.plan);
    inputs.DiscardOtherOpens();
    if (result == VN_BACKPRESSURE && inputs.awaitingLocation) {
        waiting = true;
        return VN_OK;
    }
    if (result != VN_OK) return result;
    if (proposed.plan.moreWork) {
        root.progress = std::move(proposed.plan);
        waiting = true;
        return VN_OK;
    }
    // A container can gain or lose rows after Play. The completed layout
    // maps the requested position to the cut, including intentional rests.
    if (container && (proposed.plan.instances.empty() || !proposed.plan.instances.front().window.Contains(at)))
        return VN_INVALID_ARG;
    result = ReserveMusicHistory(proposed.plan, history);
    if (result != VN_OK) return result;
    // A pending decoder keeps its original request until its receipt arrives.
    // Re-resolve the variable cut before accepting it for the new generation.
    std::erase_if(proposed.media, [&](const auto& entry) {
        return std::none_of(proposed.plan.leaves.begin(), proposed.plan.leaves.end(),
            [&](const auto& leaf) { return SameMedia(entry.need, leaf.need); });
    });
    bool busy = false;
    result = ProveMedia(engine, tree, proposed, at, at, busy);
    if (result != VN_OK) return result;
    // The old generation keeps every ring until the whole seek commits.
    // Once the reader is open, waiting on a missing slot can therefore
    // wait on this seek itself. Header and payload I/O remain retryable.
    if (busy) {
        for (const auto& item : proposed.media) if (NoStreamSlot(engine, item)) return VN_NO_STREAM;
    }
    waiting |= busy;
    if (!busy) {
        // The private tree was not subscribed while its readers were opening.
        // Recollect future orders at the exact cut selected for publication.
        tree.writes.clear();
        tree.refresh.reset();
        for (const auto& variable : tree.inputs)
            engine.variables.VisitFutureWrites(variable, at, &tree, EnqueueMusicWrite);
    }
    return VN_OK;
}

VnResult MaterializeMusicSeek(harken::Engine& engine, harken::MusicSeekRoot& root,
    harken::EnginePlayableServiceRow& row, U64 at, bool paused) {
    auto& tree = *root.fresh;
    auto& proposed = root.proposed;
    tree.plan = std::move(proposed.plan);
    if (paused) {
        mu::TreePlan frozen;
        const auto status = mu::Pause(tree.plan, tree.base, frozen);
        if (status != VN_OK) return status;
        tree.plan = std::move(frozen);
        if (tree.transport.FreezeAt(at) != VN_OK) return VN_IN_USE;
        tree.pauseAt = at;
        tree.pausedMixFrame = at;
    }
    auto& batch = root.batch;
    batch = std::make_unique<harken::EngineMusicScheduleBatch>();
    batch->children.reserve(proposed.media.size());
    tree.leaves.reserve(proposed.media.size());
    for (const auto& planned : tree.plan.leaves) {
        const auto& need = planned.need;
        if (need.required.last <= tree.base || !MusicLeafIncluded(tree.plan, planned, tree.through)) continue;
        auto item = std::find_if(proposed.media.begin(), proposed.media.end(),
            [&](const auto& entry) { return SameMedia(entry.need, need); });
        if (item == proposed.media.end() || item->proof.state != mu::MusicMediaState::Covered)
            return VN_BACKPRESSURE;
        auto& child = batch->children.emplace_back();
        const auto created = MakeMusicRecord(engine, tree, planned, child, true);
        if (created != VN_OK) return created;
        // Arm as soon as the parent permits. The music clock gates the
        // first sample even when a pause moved it outside this window.
        child.startOffsetFrames = std::max(at, row.startFrame) - row.startFrame;
        child.musicLeaf->proof = item->proof;
        child.musicLeaf->media = std::move(item->reservation);
    }
    return VN_OK;
}

} // namespace harken_api
