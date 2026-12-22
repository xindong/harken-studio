#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../action/ActionSelection.h"
#include "../action/ImmediatePlan.h"
#include "../playback/ChildHandoff.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/PreparationContracts.h"
#include "../playback/ServicePreparation.h"
#include "../playback/VoiceInstallPlan.h"
#include "../schedule/LeafPreparation.h"
#include "../schedule/MaterializedSchedule.h"
#include "FrontierPath.h"
#include "TraversalPlan.h"
#include "VariableSelection.h"

namespace harken_api {

harken::QueueInstanceToken QueuePreparationInstance(const harken::EngineActionPlayScratch& scratch) noexcept;

bool PrepareQueueConditionalWithOriginal(
    harken::Engine& engine, harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& row,
    const harken::ConditionalQueuePrepareRequest& request) noexcept;

// Borrow the actual entry issuer; preparation cores do not own its lifetime.
struct ScheduleQueuePreparation {
    harken::Engine* engine = nullptr;
    harken::EngineActionPlayScratch* attempt = nullptr;
    harken::EnginePlayableServiceRow* parent = nullptr;
    VnActionFiringHandle root = 0;
    std::uint64_t entryFrame = 0;
    VnResult* result = nullptr;
    bool* capacityRefused = nullptr;
    const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr;
};

class QueuePreparationEntry {
public:
    explicit QueuePreparationEntry(ScheduleQueuePreparation& schedule) noexcept : schedule_(&schedule) {}
    explicit QueuePreparationEntry(ImmediateActionPlan& plan) noexcept : initial_(&plan) {}
    QueuePreparationEntry(harken::Engine& engine, harken::EngineActionPlayScratch& parent,
        const harken::EngineImmediateEntryAttempt& attempt, VnResult& result,
        bool& programCapacityRefused) noexcept : replacementEngine_(&engine), replacement_(&parent),
        replacementAttempt_(&attempt), replacementResult_(&result),
        replacementProgramCapacityRefused_(&programCapacityRefused) {}
    harken::Engine* EnginePtr() const noexcept { return schedule_ != nullptr ? schedule_->engine : initial_ != nullptr ? initial_->engine : replacementEngine_; }
    const harken::EngineActionPlayScratch* PrivateScheduleOwner() const noexcept {
        return schedule_ != nullptr ? schedule_->privateScheduleOwner : nullptr;
    }
    VnActionFiringHandle RootHandle() const noexcept {
        return schedule_ != nullptr ? schedule_->root : initial_ != nullptr ? initial_->rootHandle : replacementAttempt_->root;
    }
    std::uint64_t EntryFrame() const noexcept {
        return schedule_ != nullptr ? schedule_->entryFrame : initial_ != nullptr ? initial_->admittedImmediateFrame : replacement_->pendingVariableReplacementAnchorFrame;
    }
    VnResult& Result() noexcept { return schedule_ != nullptr ? *schedule_->result : initial_ != nullptr ? initial_->result : *replacementResult_; }
    void MarkProgramCapacityRefused() noexcept {
        if (schedule_ != nullptr) *schedule_->capacityRefused = true;
        else if (initial_ != nullptr) initial_->queueProgramCapacityRefused = true;
        else *replacementProgramCapacityRefused_ = true;
    }

    bool PrepareDecision(harken::EngineActionPlayScratch& scratch,
        harken::EnginePlayableServiceRow& row, std::uint16_t slices) noexcept;
    bool PrepareConditional(harken::EngineActionPlayScratch& scratch,
        harken::EnginePlayableServiceRow& row,
        const harken::ConditionalQueuePrepareRequest& request) noexcept {
        if (schedule_ != nullptr) return MatchesSchedule(scratch, row) && !row.queueTimingPending &&
            PrepareQueueConditionalWithOriginal(*EnginePtr(), scratch, row, request);
        if (initial_ != nullptr) return PrepareQueueConditionalWithOriginal(*EnginePtr(), scratch, row, request);
        auto* queue = ReplacementQueue(scratch, row);
        const auto token = QueuePreparationInstance(scratch);
        if (queue == nullptr || !row.queueTimingPending || token.slot != queue->prepared.Token().slot ||
            token.generation != queue->prepared.Token().generation) return false;
        return replacementEngine_->PrepareOriginalQueueConditional(token, request, &scratch.queueConditional);
    }
    bool ValidateCurrentComposite(const harken::EngineActionPlayScratch& scratch,
        const harken::EnginePlayableServiceRow& row, bool* sameOnset) noexcept;
    bool MatchesDirectDelayedCurrent(harken::EngineActionPlayScratch& scratch,
        const harken::EnginePlayableServiceRow& row) noexcept;
    bool ReleasePrefix(harken::EngineActionPlayScratch* scratch) noexcept {
        return ReleaseImmediateActionPlay(*EnginePtr(), scratch, initial_);
    }
    bool PrepareCurrent(harken::EngineActionPlayScratch& parent,
        harken::EngineFrontierQueueOwnerContext& queue, bool signalOnly) noexcept;
    bool PrepareAncestorWeights(const harken::EngineActionPlayScratch& scratch,
        const harken::EnginePlayableServiceRow& row, VnVoiceHandle render) noexcept;
private:
    harken::EngineFrontierQueueOwnerContext* ReplacementQueue(
        const harken::EngineActionPlayScratch& scratch, const harken::EnginePlayableServiceRow& row) noexcept;
    bool MatchesSchedule(const harken::EngineActionPlayScratch& scratch,
        const harken::EnginePlayableServiceRow& row) const noexcept {
        if (schedule_ == nullptr || schedule_->engine == nullptr || schedule_->attempt == nullptr ||
            !row.InvocationValid() || scratch.storage.generation == 0) return false;
        if (schedule_->parent == nullptr) {
            const auto& root = *schedule_->attempt;
            if (!root.directExecution || root.row == nullptr || !root.row->InvocationValid() ||
                row.invocation != root.row->invocation || row.invocationGeneration != root.row->invocationGeneration ||
                (!schedule_->engine->HasOriginalWorldNoPackPreparation(root.storage) &&
                 !(root.packLeaseOwned && root.storage.originalPackLease.Valid() &&
                   schedule_->engine->packComposition.ValidateLease(root.packLease) == VN_OK))) return false;
        } else if (!schedule_->parent->InvocationValid() || row.invocation != schedule_->parent->invocation ||
            row.invocationGeneration != schedule_->parent->invocationGeneration) return false;
        if (schedule_->attempt != &scratch) {
            if (!scratch.queueFutureExecution ||
                FindFrontierAttempt(*schedule_->engine, scratch.queueFutureParent) != schedule_->attempt) return false;
            const auto slot = schedule_->engine->actionPlayScratch.IndexOf(scratch);
            bool owned = false;
            for (std::uint32_t index = 0; index < schedule_->attempt->queueFutureAttemptCount; ++index) {
                const auto token = schedule_->attempt->storage.queueFutureAttempts[index];
                owned |= token.slot == slot && token.generation == scratch.storage.generation;
            }
            if (!owned) return false;
        }
        const auto* current = &row;
        for (std::uint32_t depth = 0; depth < harken::kSelectionPathNodeCapacity; ++depth) {
            if (current == schedule_->parent || (schedule_->parent == nullptr &&
                (current == schedule_->attempt->row || (schedule_->attempt->variableControlOuterRoot.Valid() &&
                 current->ownerInstance == schedule_->attempt->variableControlOuterRoot.Handle() &&
                 current->ownerEpoch == schedule_->attempt->variableControlOuterRoot.ScheduleEpoch())))) return true;
            current = schedule_->engine->ResolvePlayableService(current->parentService);
            if (current == nullptr) return false;
        }
        return false;
    }
    ScheduleQueuePreparation* schedule_ = nullptr;
    ImmediateActionPlan* initial_ = nullptr;
    harken::Engine* replacementEngine_ = nullptr;
    harken::EngineActionPlayScratch* replacement_ = nullptr;
    const harken::EngineImmediateEntryAttempt* replacementAttempt_ = nullptr;
    VnResult* replacementResult_ = nullptr;
    bool* replacementProgramCapacityRefused_ = nullptr;
};

bool ResolveImmediateQueueDirectSoundLeaf(
    harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch,
    const harken::EnginePlayableServiceRow& row,
    const harken::PlayableWorldViewV1& world,
    const harken::ContainerChildProgramViewV2& selected,
    bool actualChild,
    MaterializedScheduleLeaf& leaf) noexcept;

class PreparedImmediateQueueSuccessorSelection {
public:
    explicit PreparedImmediateQueueSuccessorSelection(harken::Engine& engine) noexcept
        : projection(engine), engine_(&engine) {}
    PreparedImmediateQueueSuccessorSelection(const PreparedImmediateQueueSuccessorSelection&) = delete;
    PreparedImmediateQueueSuccessorSelection& operator=(const PreparedImmediateQueueSuccessorSelection&) = delete;

    bool Resolve(harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
        harken::EnginePlayableServiceRow& row,
        const harken::ContainerProgramViewV3& program,
        const harken::EffectiveQueueState& current,
        const harken::EffectiveQueueState& initialNext, bool actualChild, VnResult& result,
        const harken::EngineActionPlayScratch* privateScheduleOwner = nullptr) noexcept {
        if (&engine != engine_ || scratch == nullptr || scratch->row == nullptr ||
            selected != nullptr || preparation || !row.InvocationValid()) return false;
        packQueue = scratch->packLeaseOwned || scratch->packLeaseBorrowed;
        const bool useCurrent = row.Invocation().actionFiring != 0 ||
            row.queueWorldUsesCurrentAuthority;
        world =
            packQueue ? harken::PlayableWorldViewV1{}
                      : useCurrent ? engine.variables.CurrentPlayableWorld() : row.QueueWorld();
        queueWorldGeneration =
            packQueue ? scratch->packLease.compositeGeneration : world.generation;
        const auto authority = packQueue
            ? harken::PlayableExecutionAuthority::Pack(scratch->packPlaybackView)
            : useCurrent ? harken::PlayableExecutionAuthority::Current(world)
                : harken::PlayableExecutionAuthority::Frozen(world);

        next = initialNext;
        if (!projection.Resolve(world, packQueue ? &scratch->packPlaybackView : nullptr,
                queueWorldGeneration, row, program, row.QueueRandomSeed(), current, &next)) return false;
        nextState = next;
        const bool randomQueue =
            program.mode == harken::ContainerModeV1::RandomQueue;
        if (!ResolveSharedQueueFrontier(
                engine, program, row.QueueRandomSeed(), randomQueue, &nextState,
                &resetAfterNext, &afterNext, &selected, &afterNextStatus)) {
            return false;
        }
        successorHasContinuation =
            afterNextStatus == harken::QueueSequenceStepStatus::Successor;
        if (selected == nullptr ||
            !ResolveSharedContainerChild(
                authority, program, nextState.currentChildOrdinal, &selected)) {
            return false;
        }
        if (actualChild) scratch->variableControlNestedQueueSuccessorOrdinal = nextState.currentChildOrdinal;
        preparation = BorrowServicePreparation(engine);
        if (!preparation) {
            result = VN_BACKPRESSURE;
            return false;
        }
        const auto selectedKind = selected->playable.kind;
        const auto timingHintKind = selected->timingHint.kind;
        if (selectedKind == harken::PlayableKindV1::Sound &&
            (timingHintKind == harken::ChildTimingHintKindV2::InlineSound ||
             timingHintKind == harken::ChildTimingHintKindV2::Unknown)) {
            if (scratch->queueFutureCanonicalCurrent != nullptr) {
                const auto& canonical = *scratch->queueFutureCanonicalCurrent;
                const harken::PlayableProgramKey actual{harken::PlayableKindV1::Sound, selected->playable.stableId,
                    world.generation, selected->playable.expectedProgramSemanticFingerprint};
                if (!harken::SamePlayableProgramKey(actual, canonical.canonicalTargetProgram)) return false;
                const auto* canonicalService = engine.ResolvePlayableService(canonical.service);
                if (canonical.engine != &engine || canonicalService != &row ||
                    !canonicalService->QueueRuntimeViews().canonicalInitialQueueTargetVoice.Valid()) return false;
                capturedTarget = &canonicalService->QueueRuntimeViews().canonicalInitialQueueTargetVoice;
                materialized.leaves[0].leaf = selected->playable;
            } else if (!ResolveImmediateQueueDirectSoundLeaf(engine, *scratch, row, world,
                    *selected, actualChild, materialized.leaves[0])) return false;
            materialized.leafCount = 1;
            materialized.leaves[0].stableLeafOrdinal =
                selected->stableChildOrdinal;
            leafCount = 1;
        } else if (((selectedKind == harken::PlayableKindV1::Track ||
                     selectedKind == harken::PlayableKindV1::Segment) &&
                    timingHintKind ==
                        harken::ChildTimingHintKindV2::ScheduleReference) ||
                   (selectedKind == harken::PlayableKindV1::Container &&
                    timingHintKind == harken::ChildTimingHintKindV2::Unknown)) {
            std::uint64_t scheduleFingerprint = 0;
            const ScheduleMaterializeStatus status =
                packQueue
                    ? MaterializeContainerChildSchedule(
                          scratch->packPlaybackView, program,
                          selected->stableChildOrdinal,
                          engine.config.mixRate.SampleRate(),
                          engine.config.maxKnownScheduleLeaves,
                          harken::WorldCapacitySummaryV1{}
                              .maxTrackSegmentScheduleDepth,
                          &materialized)
                    : MaterializeContainerChildSchedule(
                          world, program, selected->stableChildOrdinal,
                          engine.config.mixRate.SampleRate(), &materialized);
            bool fingerprintOk = true;
            if (selectedKind == harken::PlayableKindV1::Track ||
                selectedKind == harken::PlayableKindV1::Segment) {
                fingerprintOk =
                    packQueue
                        ? ResolveScheduleFingerprint(scratch->packPlaybackView,
                                                     selected->playable,
                                                     &scheduleFingerprint)
                        : ResolveScheduleFingerprint(world, selected->playable,
                                                     &scheduleFingerprint);
                fingerprintOk = fingerprintOk &&
                    SameScheduleKey(selected->timingHint.payload.schedule,
                                    selected->playable, scheduleFingerprint);
            }
            dynamicSchedule = status == ScheduleMaterializeStatus::Dynamic;
            if (!fingerprintOk || (!dynamicSchedule &&
                ((status != ScheduleMaterializeStatus::Ok &&
                  status != ScheduleMaterializeStatus::ZeroWork) ||
                 (materialized.leafCount == 0 && !materialized.hasZeroWorkCompletion) ||
                 materialized.leafCount > harken::kMaxKnownScheduleLeaves))) return false;
            if (!dynamicSchedule) {
                if (actualChild && !PrefixNestedQueueSchedule(row, materialized)) return false;
                leafCount = materialized.leafCount;
            }
        } else {
            return false;
        }

        sourceContinuationShape = !dynamicSchedule && CanContinueSameProgramQueueSource(materialized);

        // Clip offsets remain relative to this successor's actual entry.
        // Prune before any voice/member/owner census or immutable capture.
        if (!dynamicSchedule) {
            const auto clipStatus = BoundScheduleToNaturalClip(engine, row,
                row.QueuePayload().queueCompletionFrame, materialized, privateScheduleOwner);
            if (clipStatus == harken::NaturalClipStartStatus::Invalid) return false;
            naturalClipEnded = clipStatus == harken::NaturalClipStartStatus::Ended;
            if (naturalClipEnded) {
                materialized.leafCount = 0;
                materialized.hasZeroWorkCompletion = false;
            }
            leafCount = materialized.leafCount;
        }

        scratch_ = scratch;
        row_ = &row;
        program_ = &program;
        service_ = PlayableServiceReference(row);
        root_ = row.rootInstance;
        invocation_ = row.invocation;
        queue_ = row.queueInstance;
        current_ = current;
        initialNext_ = initialNext;
        return true;
    }

    bool ValidateLeaves() const noexcept {
        if (!preparation || scratch_ == nullptr || row_ == nullptr || program_ == nullptr)
            return false;
        if (capturedTarget != nullptr) return capturedTarget->Valid();
        for (std::uint32_t index = 0; index < leafCount; ++index) {
            PreparedScheduleLeafStart leaf{};
            if (BuildLeaf(index, &leaf) != harken::PlayableStartStatus::Accepted) return false;
        }
        return true;
    }

    bool CaptureSources(VnResult& result) const noexcept {
        if (!preparation || scratch_ == nullptr || row_ == nullptr || program_ == nullptr)
            return false;
        if (!engine_->PrepareNativeVoiceSide(*scratch_, true, leafCount)) {
            result = VN_BACKPRESSURE;
            return false;
        }
        for (std::uint32_t index = 0; index < leafCount; ++index) {
            harken::EngineActionPlayScratch::NativeVoiceSide::CapturedInput* captured = nullptr;
            if (capturedTarget != nullptr) {
                if (!capturedTarget->Valid()) return false;
                auto input = capturedTarget->Input();
                auto facts = *input.facts;
                const auto& leaf = materialized.leaves[index];
                const auto duration = leaf.endOffsetFrames == UINT64_MAX ? UINT64_MAX :
                    leaf.endOffsetFrames - leaf.startOffsetFrames;
                facts.authoredDurationFrames = std::min(facts.authoredDurationFrames, duration);
                if (facts.authoredDurationFrames == input.facts->authoredDurationFrames) {
                    if (PrepareNativeVoiceCapture(*engine_, *scratch_, true, index, *capturedTarget,
                            &captured) != harken::PlayableStartStatus::Accepted) return false;
                } else {
                    // Preserve the canonical read/property snapshot; only the
                    // new private Source's authored boundary changes.
                    input.facts = &facts;
                    if (PrepareNativeVoiceCapture(*engine_, *scratch_, true, index, input,
                            &captured) != harken::PlayableStartStatus::Accepted) return false;
                }
            } else {
                PreparedScheduleLeafStart leaf{};
                if (BuildLeaf(index, &leaf) != harken::PlayableStartStatus::Accepted ||
                    PrepareNativeVoiceCapture(*engine_, *scratch_, true, index, leaf.voice, &captured) !=
                        harken::PlayableStartStatus::Accepted) return false;
            }
        }
        return true;
    }

    bool Matches(const harken::Engine& engine, harken::EngineActionPlayScratch* scratch,
        const harken::EnginePlayableServiceRow& row,
        const harken::ContainerProgramViewV3& program,
        const harken::EffectiveQueueState& current,
        const harken::EffectiveQueueState& initialNext) const noexcept {
        return &engine == engine_ && scratch == scratch_ && &row == row_ &&
            &program == program_ && preparation && selected != nullptr &&
            row.identity == service_.token && row.ownerInstance == service_.owner &&
            row.ownerEpoch == service_.epoch &&
            row.invocationGeneration == service_.invocationGeneration &&
            row.rootInstance == root_ && row.invocation == invocation_ &&
            row.queueInstance.slot == queue_.slot && row.queueInstance.generation == queue_.generation &&
            SameCanonicalQueueState(current, current_) &&
            SameCanonicalQueueState(initialNext, initialNext_);
    }

    bool RebindToFuture(harken::Engine& engine, harken::EngineActionPlayScratch& parent,
        harken::EngineActionPlayScratch& future, harken::EnginePlayableServiceRow& row,
        const harken::ContainerProgramViewV3& program,
        const harken::EffectiveQueueState& current,
        const harken::EffectiveQueueState& initialNext) noexcept {
        if (!Matches(engine, &parent, row, program, current, initialNext) ||
            parent.row != &row || future.row != &row ||
            future.queueFuturePreparedQueue != &parent.queueInstance ||
            engine.NativeBackingParentFor(future) != &parent ||
            capturedTarget != nullptr || future.queueFutureCanonicalCurrent != nullptr ||
            parent.queueSuccessorVoiceStartCount != 0 || future.queueSuccessorVoiceStartCount != 0)
            return false;
        // Retain the selected state and projection; only the Future's capture owner changes.
        if (selected->playable.kind == harken::PlayableKindV1::Sound) {
            if (leafCount != 1u || !ResolveImmediateQueueDirectSoundLeaf(engine, future, row,
                    world, *selected, true, materialized.leaves[0])) return false;
        } else if (!PrefixNestedQueueSchedule(row, materialized)) return false;
        future.variableControlNestedQueueSuccessorOrdinal = nextState.currentChildOrdinal;
        scratch_ = &future;
        return true;
    }

    bool naturalClipEnded = false;
    bool sourceContinuationShape = false;
    bool dynamicSchedule = false;
    PreparedQueueProjection projection;
    ServicePreparationLease preparation{};
    harken::PlayableWorldViewV1 world{};
    std::uint64_t queueWorldGeneration = 0;
    bool packQueue = false;
    harken::EffectiveQueueState next{};
    harken::EffectiveQueueState nextState{};
    harken::EffectiveQueueState afterNext{};
    harken::EffectiveQueueState resetAfterNext{};
    const harken::ContainerChildProgramViewV2* selected = nullptr;
    harken::QueueSequenceStepStatus afterNextStatus = harken::QueueSequenceStepStatus::Invalid;
    bool successorHasContinuation = false;
    MaterializedScheduleSet materialized{};
    std::uint32_t leafCount = 0;
    const harken::CapturedTimelineVoiceInstall* capturedTarget = nullptr;

private:
    harken::PlayableStartStatus BuildLeaf(std::uint32_t index,
        PreparedScheduleLeafStart* out) const noexcept {
        if (index >= leafCount || out == nullptr) return harken::PlayableStartStatus::InvalidInput;
        const auto status = packQueue
            ? BuildScheduleLeafStart(*engine_, scratch_->packPlaybackView, row_->root,
                materialized.leaves[index], scratch_->packLease, out, true)
            : BuildScheduleLeafStart(*engine_, world, row_->root, materialized.leaves[index], out, true);
        if (status != harken::PlayableStartStatus::Accepted) return status;
        out->voice.target.programSemanticFingerprint = program_->programSemanticFingerprint;
        out->voice.target.subjectId = out->leaf.stableId;
        out->voice.target.occurrenceOrdinal = out->occurrenceOrdinal;
        return status;
    }

    harken::Engine* engine_ = nullptr;
    harken::EngineActionPlayScratch* scratch_ = nullptr;
    harken::EnginePlayableServiceRow* row_ = nullptr;
    const harken::ContainerProgramViewV3* program_ = nullptr;
    harken::EnginePlayableServiceReference service_{};
    harken::PlayableInstanceHandle root_ = 0;
    harken::EnginePlayableStartRow* invocation_ = nullptr;
    harken::QueueInstanceToken queue_{};
    harken::EffectiveQueueState current_{};
    harken::EffectiveQueueState initialNext_{};
};

bool PrepareQueueContinuation(
    QueuePreparationEntry& entry,
    harken::EngineActionPlayScratch* scratch,
    const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& current,
    const harken::EffectiveQueueState& initialNext,
    harken::EnginePlayableServiceRow* actualQueue = nullptr,
    PreparedImmediateQueueSuccessorSelection* retainedSelection = nullptr) noexcept;

bool PrepareImmediateActionQueueContinuation(
    ImmediateActionPlan& plan,
    harken::EngineActionPlayScratch* scratch,
    const harken::ContainerProgramViewV3& program,
    const harken::EffectiveQueueState& current,
    const harken::EffectiveQueueState& initialNext,
    harken::EnginePlayableServiceRow* actualQueue = nullptr,
    PreparedImmediateQueueSuccessorSelection* retainedSelection = nullptr) noexcept;

struct QueueFutureCurrentView {
    harken::DecisionToken decision{};
    harken::EngineFrontierQueueCurrentOwnerContext* canonical = nullptr;
    harken::OccurrenceToken occurrence{};
    harken::CompletionOwnerRef owner{};
    harken::CompositeCompletionOwnerToken composite{};
};

bool PrepareOwnedQueueFuture(QueuePreparationEntry& entry, harken::EngineActionPlayScratch& parent,
    harken::EnginePlayableServiceRow& queue, harken::PreparedQueueInstanceV1& preparedQueue,
    const harken::ContainerProgramViewV3& program, const harken::EffectiveQueueState& initial,
    const harken::EffectiveQueueState& next, const QueueFutureCurrentView& current,
    PreparedImmediateQueueSuccessorSelection* selection = nullptr) noexcept;

bool SameCanonicalQueueState(const harken::EffectiveQueueState& a,
    const harken::EffectiveQueueState& b) noexcept;

template <typename PrepareRoot>
bool PrepareContainerQueueCompositeTree(
    harken::Engine& engine, const harken::PlayableWorldViewV1& currentWorld,
    const harken::PlayableRootMetadata& metadata, const harken::MonitorRequestContext& request,
    const harken::MonitorEmitterOrigin& origin, const PrepareRoot& prepareRoot,
    harken::EngineActionPlayScratch* scratch,
    const harken::PlayableRefV1& root,
    const std::uint32_t* selectedOrdinals, std::uint32_t selectionCount,
    const MaterializedScheduleSet& materialized,
    harken::PlayableExecutionAuthorityKind worldAuthority = harken::PlayableExecutionAuthorityKind::CurrentWorld) noexcept {
    if (scratch == nullptr ||
        selectedOrdinals == nullptr || selectionCount == 0 ||
        selectionCount >= harken::kSelectionPathNodeCapacity) {
        return false;
    }
    const harken::PlayableWorldViewV1 world =
        (scratch->packLeaseOwned || scratch->packLeaseBorrowed) ? harken::PlayableWorldViewV1{}
                                : currentWorld;
    const auto loopLimit = [&](VnObjectId stableId) noexcept {
        return (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
                   ? ReadPlayableLoopCount(scratch->packPlaybackView, stableId)
                                        : ReadPlayableLoopCount(world, stableId);
    };
    if (!prepareRoot(harken::PlayableKind::Container, request, origin, *scratch)) {
        return false;
    }
    if (!scratch->playableTreeExecutor.SetPreparedRootMetadata(
            engine.playableInstances, metadata)) {
        scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        return false;
    }
    auto finalKind = harken::PlayableKind::Container;
    const auto authority = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
        ? harken::PlayableExecutionAuthority::Pack(scratch->packPlaybackView)
        : worldAuthority == harken::PlayableExecutionAuthorityKind::FrozenWorld
            ? harken::PlayableExecutionAuthority::Frozen(world) : harken::PlayableExecutionAuthority::Current(world);
    const bool frontierPrepared = (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
        ? PrepareSharedPlayableFrontier(
              engine, scratch->playableTreeExecutor, authority,
              scratch->packPlaybackView, root, selectedOrdinals,
              selectionCount, scratch->instance.Handle(),
              scratch->instance.ScheduleEpoch(), loopLimit, nullptr,
              &finalKind)
        : PrepareSharedPlayableFrontier(
              engine, scratch->playableTreeExecutor, authority, world, root,
              selectedOrdinals, selectionCount, scratch->instance.Handle(),
              scratch->instance.ScheduleEpoch(), loopLimit, nullptr,
              &finalKind);
    if (!frontierPrepared) {
        scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        return false;
    }
    if (finalKind != harken::PlayableKind::Track &&
        finalKind != harken::PlayableKind::Segment) {
        scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        return false;
    }
    // The action root is an adopted external reservation and is therefore not
    // included in the executor's private reservation count. A direct
    // Container -> Track/Segment frontier legitimately has one private child.
    if (scratch->playableTreeExecutor.InstanceReservationCount() == 0u) {
        scratch->playableTreeExecutor.Cancel(engine.playableInstances);
        return false;
    }
    const auto parent = scratch->playableTreeExecutor.PreparedInstanceHandle(
        scratch->playableTreeExecutor.InstanceReservationCount() - 1u);
    for (std::uint32_t index = 0; index < materialized.leafCount; ++index) {
        if (!scratch->playableTreeExecutor.PrepareInstance(
                engine.playableInstances, harken::PlayableKind::Sound, parent)) {
            scratch->playableTreeExecutor.Cancel(engine.playableInstances);
            return false;
        }
        const auto instance = scratch->playableTreeExecutor.PreparedInstanceHandle(
            scratch->playableTreeExecutor.InstanceReservationCount() - 1u);
        ObservePreparedContent(engine, scratch->playableTreeExecutor, instance, (scratch->packLeaseOwned || scratch->packLeaseBorrowed)
            ? MonitorContentFor(scratch->packPlaybackView, materialized.leaves[index].leaf)
            : MonitorContentFor(world, materialized.leaves[index].leaf));
    }
    return ValidatePlayableExecution(scratch);
}

bool PrepareImmediateActionNestedQueueCompositeTree(
    ImmediateActionPlan& plan, std::uint32_t plannedStepIndex,
    harken::EngineActionPlayScratch* scratch,
    const harken::PlayableRefV1& root,
    const std::uint32_t* selectedOrdinals, std::uint32_t selectionCount,
    const MaterializedScheduleSet& materialized) noexcept;

bool EarlierVariableWritesUseInitialVcLane(const ImmediateActionPlan& plan,
    std::uint32_t playIndex, const harken::ContainerProgramViewV3& program,
    const SharedVariableControlDecisionPlan& selected) noexcept;

bool PromoteInitialVariableControlQueuesToLane(
    ImmediateActionPlan& plan, harken::EngineActionPlayScratch& scratch,
    VnActionFiringHandle firing) noexcept;

} // namespace harken_api
