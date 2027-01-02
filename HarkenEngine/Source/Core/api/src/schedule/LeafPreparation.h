#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../action/ImmediatePlan.h"
#include "../container/TraversalPlan.h"
#include "../playback/ChildHandoff.h"
#include "../playback/FrontierOwnership.h"
#include "../playback/PreparationContracts.h"
#include "../playback/VoiceInstallPlan.h"
#include "MaterializedSchedule.h"

namespace harken_api {

using PreparedScheduleLeafStart = harken::EnginePreparedScheduleLeafStart;

using PreparedScheduleLeaves =
    std::array<PreparedScheduleLeafStart, harken::kMaxKnownScheduleLeaves>;

struct ReleaseServicePreparation {
    void operator()(bool* inUse) const noexcept { *inUse = false; }
};

using ServicePreparationLease = std::unique_ptr<bool, ReleaseServicePreparation>;

ServicePreparationLease BorrowServicePreparation(harken::Engine& engine) noexcept;

using VariableControlRetargetTreeScratch =
    harken::VariableControlRetargetTreeScratch;

struct VariableControlRetargetDecisionGuard {
    harken::Engine* engine = nullptr;
    harken::DecisionToken* decision = nullptr;
    VariableControlRetargetTreeScratch* tree = nullptr;
    ~VariableControlRetargetDecisionGuard() noexcept {
        if (engine != nullptr && tree != nullptr) {
            for (std::uint32_t index = tree->selectionPlayCount;
                 index-- > 0;) {
                if (tree->selectionPlays[index].Valid()) {
                    (void)engine->selectionMemory.CancelPreparedPlay(
                        &tree->selectionPlays[index]);
                }
            }
            tree->selectionPlayCount = 0;
            if (tree->queueSuccessor.Valid()) {
                (void)engine->playableInstances.CancelPrepared(
                    &tree->queueSuccessor);
            }
        }
        if (engine != nullptr && decision != nullptr && decision->Valid()) {
            (void)engine->decisions.Cancel(*decision);
            (void)engine->decisions.ReclaimCancelled(*decision);
            *decision = {};
        }
    }
    void Release() noexcept {
        engine = nullptr;
        decision = nullptr;
        tree = nullptr;
    }
};

struct VariableControlRetargetTreeResetGuard {
    VariableControlRetargetTreeScratch* tree = nullptr;
    ~VariableControlRetargetTreeResetGuard() noexcept {
        if (tree != nullptr) tree->Reset();
    }
};

harken::PlayableStartStatus BuildScheduleLeafStart(
    harken::Engine& engine, const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& root,
    const MaterializedScheduleLeaf& materialized,
    PreparedScheduleLeafStart* out, bool allowRegisteredStream = false,
    harken::CapturedTimelineVoiceInstall* preparedCapture = nullptr) noexcept;

harken::PlayableStartStatus BuildScheduleLeafStart(
    harken::Engine& engine, const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& root,
    const MaterializedScheduleLeaf& materialized,
    const harken::PackPartitionLease& packLease,
    PreparedScheduleLeafStart* out, bool allowRegisteredStream = false,
    harken::CapturedTimelineVoiceInstall* preparedCapture = nullptr) noexcept;

struct PreparedVariableControlLeafBinding {
    struct Member {
        harken::EnginePlayableServiceRow* owner = nullptr;
        std::uint32_t ordinal = 0;
        bool discrete = false;
    };
    std::array<Member, harken::kSelectionPathNodeCapacity> members{};
    std::uint32_t memberCount = 0;
    std::array<harken::VariableWeightControlBinding, harken::kSelectionPathNodeCapacity> weights{};
    std::uint32_t weightCount = 0;
};

bool BindVariableControlLeafMembers(harken::Engine& engine, harken::EnginePlayableServiceRow& control,
    const PreparedVariableControlLeafBinding& binding, const MaterializedScheduleLeaf& source,
    const TimelineVoiceInstallResult& installed, std::size_t logicalSlot) noexcept;

bool ResolveVariableControlLeafBinding(harken::Engine& engine,
    const std::vector<harken::EngineFrontierWorkItem>& policies, std::uint32_t policyCount,
    std::uint32_t childPolicy, std::uint64_t onset,
    PreparedVariableControlLeafBinding* out,
    const harken::PackPlaybackView* preparingPack = nullptr) noexcept;

harken::PlayableStartStatus BuildScheduleLeafStart(
    harken::Engine& engine,
    const harken::PlayableWorldViewV1& world,
    const harken::PlayableRefV1& root,
    const MaterializedScheduleLeaf& materialized,
    PreparedScheduleLeafStart* out, bool allowRegisteredStream,
    harken::CapturedTimelineVoiceInstall* preparedCapture) noexcept;

harken::PlayableStartStatus BuildScheduleLeafStart(
    harken::Engine& engine,
    const harken::PackPlaybackView& world,
    const harken::PlayableRefV1& root,
    const MaterializedScheduleLeaf& materialized,
    const harken::PackPartitionLease& packLease,
    PreparedScheduleLeafStart* out, bool allowRegisteredStream,
    harken::CapturedTimelineVoiceInstall* preparedCapture) noexcept;

struct ScheduleLeafStartBorrow {
    explicit ScheduleLeafStartBorrow(const PreparedScheduleLeafStart& leaf) noexcept
        : startOffsetFrames(leaf.startOffsetFrames), endOffsetFrames(leaf.endOffsetFrames),
          hasVariableWeight(leaf.hasVariableWeight), voice(nullptr, &leaf.voice) {}

    ScheduleLeafStartBorrow(const MaterializedScheduleLeaf& leaf,
        const harken::CapturedTimelineVoiceInstall& captured) noexcept
        : ScheduleLeafStartBorrow(leaf.startOffsetFrames, leaf.endOffsetFrames, false, captured) {}

    ScheduleLeafStartBorrow(std::uint64_t startOffset, std::uint64_t endOffset,
        bool variableWeight, const harken::CapturedTimelineVoiceInstall& captured) noexcept
        : startOffsetFrames(startOffset), endOffsetFrames(endOffset),
          hasVariableWeight(variableWeight), voice(&captured, nullptr) {}

    std::uint64_t startOffsetFrames = 0;
    std::uint64_t endOffsetFrames = UINT64_MAX;
    bool hasVariableWeight = false;
    RetainedTimelineVoiceInstallBorrow voice;
};

template<class BorrowLeaf, class EffectsFor>
harken::PlayableStartStatus PreflightScheduleLeafStartsImpl(
    harken::Engine& engine, const BorrowLeaf& borrowLeaf, const EffectsFor& effectsFor,
    std::uint32_t leafCount,
    std::uint64_t baseStartFrame,
    std::uint32_t leafCapacity,
    bool useImmediateLane) noexcept {
    if (leafCapacity == 0) {
        leafCapacity = engine.config.maxKnownScheduleLeaves;
    }
    if (leafCount == 0 ||
        leafCount > 2u * harken::kMaxKnownScheduleLeaves ||
        leafCount > leafCapacity ||
        leafCount > engine.ledger.AvailableEntryCount() ||
        leafCount > engine.voices.AvailableSlotCount() ||
        !engine.timelineArms.PrepareAvailable(leafCount)) {
        return harken::PlayableStartStatus::Capacity;
    }
    std::uint32_t commandCount = 0;
    std::uint32_t currentFrameCount = 0;
    std::uint32_t futureFrameCount = 0;
    std::array<std::uint64_t, 2u * harken::kMaxKnownScheduleLeaves>
        transactionFrames{};
    bool initialTransportEligible = leafCount == 1u;
    for (std::uint32_t index = 0; index < leafCount; ++index) {
        const auto leaf = borrowLeaf(index);
        if (leaf.startOffsetFrames > UINT64_MAX - baseStartFrame ||
            leaf.startOffsetFrames > INT64_MAX) {
            return harken::PlayableStartStatus::CapabilityUnavailable;
        }
        if (leaf.endOffsetFrames != UINT64_MAX &&
            leaf.endOffsetFrames > UINT64_MAX - baseStartFrame) {
            return harken::PlayableStartStatus::CapabilityUnavailable;
        }
        const std::uint64_t frame =
            baseStartFrame + leaf.startOffsetFrames;
        if (frame < engine.timelinePool.WindowEndFrame()) {
            transactionFrames[currentFrameCount++] = frame;
        } else {
            ++futureFrameCount;
        }
        if (leaf.voice.Status() != VN_OK) return harken::PlayableStartStatus::InvalidInput;
        const VnResult physical =
            PreflightTimelineVoiceStart(engine, leaf.voice.Input());
        if (physical != VN_OK) {
            return physical == VN_NO_VOICE
                       ? harken::PlayableStartStatus::Capacity
                       : physical == VN_BACKPRESSURE
                             ? harken::PlayableStartStatus::Backpressure
                             : harken::PlayableStartStatus::InvalidInput;
        }
        std::uint32_t demand = 0;
        if (TimelineVoiceStartCommandBudget(leaf.voice.Input(), &demand) != VN_OK) {
            return harken::PlayableStartStatus::InvalidInput;
        }
        demand += static_cast<std::uint32_t>(leaf.hasVariableWeight);
        initialTransportEligible = initialTransportEligible && !leaf.hasVariableWeight &&
            InitialSourceInputEligible(leaf.voice.Input());
        if (demand > UINT32_MAX - commandCount) {
            return harken::PlayableStartStatus::Capacity;
        }
        commandCount += demand;
    }

    if (!useImmediateLane && !engine.timelineDeferred.PrepareAvailable(futureFrameCount))
        return harken::PlayableStartStatus::OutOfMemory;
    if ((!useImmediateLane && currentFrameCount != 0 &&
         engine.timelinePool.PreflightSingleEventTransactionBatch(
             transactionFrames.data(), currentFrameCount,
             engine.timelinePool.PublishCutoffFrame()) !=
             harken::ReserveRefusal::None) ||
        !AtomicBatchFitsCapacities(engine, commandCount) ||
        (!(initialTransportEligible && engine.commands.HasInitialSourceRoom()) &&
         !AdmitCommandBatch(engine, commandCount))) {
        return harken::PlayableStartStatus::Backpressure;
    }
    for (std::uint32_t index = 0; index < leafCount; ++index) {
        const auto effects = effectsFor(index);
        for (std::size_t effect = 0; effect < effects.size(); ++effect) {
            const std::uint32_t type = effects[effect].type;
            std::uint32_t demand = 0;
            for (std::uint32_t priorLeaf = 0;
                 priorLeaf <= index; ++priorLeaf) {
                const auto allPriorEffects = effectsFor(priorLeaf);
                const auto priorEffects = allPriorEffects.first(
                    priorLeaf == index ? effect + 1u : allPriorEffects.size());
                for (const auto& priorEffect : priorEffects) {
                    if (priorEffect.type == type) {
                        ++demand;
                    }
                }
            }
            if (!engine.effectBank.EnsureAvailable(type, demand)) {
                return harken::PlayableStartStatus::Backpressure;
            }
        }
    }
    return harken::PlayableStartStatus::Accepted;
}

harken::EngineActionPlayScratch* FindFrontierAttempt(
    harken::Engine& engine, harken::EngineFrontierAttemptToken token) noexcept;

bool CancelDirectFrontierAttempt(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

bool CancelPreparedVariableControlInitial(harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch, const ImmediateActionPlan* plan = nullptr,
    ImmediateActionReleaseWait* wait = nullptr) noexcept;

struct UnpublishedFrontierAttemptScope {
    harken::Engine& engine;
    harken::EngineActionPlayScratch& scratch;
    const std::uint64_t generation = scratch.storage.generation;
    ~UnpublishedFrontierAttemptScope() {
        // An early handoff can free this slot and reuse it before scope exit.
        using Phase = harken::EngineFrontierAttemptPhase;
        const auto phase = scratch.storage.phase;
        if (scratch.storage.generation != generation || phase == Phase::Free ||
            phase == Phase::Quarantined || phase == Phase::Published || phase == Phase::PublishedStopping ||
            phase == Phase::PublishedGroupReclaim || phase == Phase::CancelPending) return;
        (void)(scratch.variableControl
            ? CancelPreparedVariableControlInitial(engine, &scratch, nullptr)
            : CancelDirectFrontierAttempt(engine, scratch));
    }
};

bool CancelPreparedVariableControlInitial(
    harken::Engine& engine,
    harken::EngineActionPlayScratch* scratch,
    const ImmediateActionPlan* plan,
    ImmediateActionReleaseWait* wait) noexcept;

template <typename WorldView>
bool PrepareVariableControlChildFrontier(harken::Engine& engine, const WorldView& world,
    const harken::PlayableStartRequest& request, const harken::ContainerProgramViewV3& controlProgram,
    harken::EngineActionPlayScratch& scratch,
    harken::EnginePlayableServiceRow& row, const MaterializedScheduleLeaf& pathLeaf,
    harken::PlayableInstanceHandle leaf, std::uint64_t ticket, std::uint64_t startFrame) noexcept;

template <typename WorldView>
bool ResolveVariableControlOuterPropertyRoot(const WorldView& world,
    const harken::EngineActionPlayScratch& scratch, harken::PlayableRefV1& cursor) noexcept {
    cursor = {};
    cursor.kind = harken::PlayableKindV1::Container;
    cursor.stableId = scratch.variableControlOuterRootMetadata.definitionStableId;
    cursor.expectedProgramSemanticFingerprint = scratch.variableControlOuterRootMetadata.programSemanticFingerprint;
    const auto* rootProperty = [&]() -> const harken::PlayablePropertyProgramViewV1* {
        if constexpr (std::is_same_v<WorldView, harken::PackPlaybackView>) {
            return world.ResolveProperty(harken::playableproperties::ContentPropertyKindV1::Container,
                cursor.stableId);
        } else {
            for (std::uint32_t index = 0; index < world.propertyCount; ++index) {
                const auto& property = world.properties[index];
                if (property.stableId == cursor.stableId &&
                    property.programSemanticFingerprint == cursor.expectedProgramSemanticFingerprint &&
                    property.contentPropertyKind == harken::playableproperties::ContentPropertyKindV1::Container)
                    return &property;
            }
            return nullptr;
        }
    }();
    if (rootProperty == nullptr || rootProperty->programSemanticFingerprint != cursor.expectedProgramSemanticFingerprint) return false;
    cursor.contentRevision = rootProperty->contentRevision;
    cursor.routeStableId = rootProperty->routeStableId;
    cursor.compatibilityFingerprint = rootProperty->compatibilityFingerprint;
    return true;
}

} // namespace harken_api
