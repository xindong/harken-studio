#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "ChildHandoff.h"

namespace harken_api {

harken::EngineActionPlayScratch* FindFrontierAttempt(harken::Engine& engine,
    harken::EngineFrontierAttemptToken token) noexcept;

bool ValidatePreparedAuthorityOwner(void* opaque) noexcept;

bool CommitPreparedAuthorityOwner(void* opaque, std::uint64_t) noexcept;

bool CancelPreparedAuthorityOwner(void* opaque) noexcept;

bool SameCanonicalQueueState(const harken::EffectiveQueueState& a,
    const harken::EffectiveQueueState& b) noexcept;

harken::EngineActionPlayScratch* FindFrontierAttempt(harken::Engine& engine,
    harken::EngineFrontierAttemptToken token) noexcept;

bool ValidateFrontierQueueCurrentOwner(void* opaque) noexcept;

bool CommitFrontierQueueCurrentOwner(void* opaque, std::uint64_t ticket) noexcept;

bool CancelFrontierQueueBindings(void* opaque) noexcept;

bool ValidateFrontierQueueBindings(void* opaque) noexcept;

bool CommitFrontierQueueBindings(void* opaque, std::uint64_t) noexcept;

bool CancelFrontierQueueCurrentOwner(void* opaque) noexcept;

bool HasMusicScheduleAncestor(harken::Engine& engine, const harken::EnginePlayableServiceRow& row) noexcept;

enum class NativeEntryRetentionStatus : std::uint8_t { Ready, Waiting, Failed };

bool IsInitialQueueRootForest(harken::Engine&, const harken::EngineActionPlayScratch&) noexcept;

bool CollectVariableScheduleInitialArms(harken::Engine& engine,
    harken::EngineActionPlayScratch& parent) noexcept;

using InitialSourceAdmission = harken::EngineActionPlayScratch::InitialSourceAdmission;

harken::EnginePlayableServiceReference PlayableServiceReference(
    const harken::EnginePlayableServiceRow&) noexcept;

bool FreezeInitialQueuePrograms(harken::Engine&, harken::EnginePlayableServiceRow&) noexcept;

InitialSourceAdmission* FindInitialSourceAdmission(
    harken::EngineActionPlayScratch& scratch,
    const harken::EnginePlayableServiceReference& service) noexcept;

bool IsInitialQueueRootForest(harken::Engine& engine,
    const harken::EngineActionPlayScratch& root) noexcept;

harken::EngineActionPlayScratch* ScheduleSourceNativeForestOwner(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept;

harken::EngineActionPlayScratch* ResolveInitialNativeQueueForest(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept;

bool ReserveInitialSourceAdmission(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::EnginePlayableServiceRow& service,
    std::uint64_t entryFrame,
    InitialSourceAdmission::Kind kind = InitialSourceAdmission::Kind::QueueEntry) noexcept;

harken::EngineActionPlayScratch* InitialNativePlacementOwner(harken::Engine& engine,
    const harken::EngineActionPlayScratch& scratch) noexcept;

bool ResolveInitialSourceAdmission(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch, harken::EnginePlayableServiceRow& resource,
    harken::ParentAudioGroupRef* group, std::uint16_t* member, bool* routed) noexcept;

bool ValidatePreparedDirectSelectionOwner(void* opaque) noexcept;

bool CommitPreparedDirectSelectionOwner(void* opaque, std::uint64_t) noexcept;

bool CancelPreparedDirectSelectionOwner(void* opaque) noexcept;

bool ResolveInitialSourceAdmission(harken::Engine&, harken::EngineActionPlayScratch&,
    harken::EnginePlayableServiceRow&, harken::ParentAudioGroupRef*, std::uint16_t*, bool*) noexcept;

template <typename Context>
bool RegisterFrontierPreparedOwner(harken::EngineActionPlayScratch& scratch, Context* context,
    harken::PlayableTreeExecutor::OwnerValidateFn validate,
    harken::PlayableTreeExecutor::OwnerCommitFn commit,
    harken::PlayableTreeExecutor::OwnerCancelFn cancel) noexcept {
    using Scratch = harken::EngineActionPlayScratch;
    using Kind = harken::FrontierOwnerKind;
    using Commit = harken::FrontierOwnerCommitPhase;
    using Cancel = harken::FrontierOwnerCancelPhase;
    Kind kind{};
    Commit commitPhase{};
    Cancel cancelPhase{};
    if constexpr (std::is_same_v<Context, harken::EngineFrontierServiceOwnerContext>) {
        kind = Kind::Service; commitPhase = Commit::Mode; cancelPhase = Cancel::Mode;
    } else if constexpr (std::is_same_v<Context, harken::EngineFrontierQueueCurrentOwnerContext>) {
        kind = Kind::Occurrence; commitPhase = Commit::Completion; cancelPhase = Cancel::Completion;
    } else if constexpr (std::is_same_v<Context, harken::EngineFrontierQueueInitialDecisionContext>) {
        kind = Kind::Decision; commitPhase = Commit::Resource; cancelPhase = Cancel::InitialDecision;
    } else if constexpr (std::is_same_v<Context, harken::EngineFrontierQueueEntryDecisionOwnerContext>) {
        kind = Kind::Decision; commitPhase = Commit::Resource; cancelPhase = Cancel::Exposure;
    } else if constexpr (std::is_same_v<Context, harken::EngineFrontierQueueBindingOwnerContext>) {
        kind = Kind::Timeline; commitPhase = Commit::Resource; cancelPhase = Cancel::Exposure;
    } else if constexpr (std::is_same_v<Context, harken::EngineFrontierQueueOwnerContext>) {
        kind = Kind::Mode; commitPhase = Commit::Mode; cancelPhase = Cancel::Mode;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedSelectionOwnerContext>) {
        kind = Kind::Selection; commitPhase = Commit::Selection; cancelPhase = Cancel::Selection;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedPendingSelectionOwnerContext>) {
        kind = Kind::Selection; commitPhase = Commit::Selection; cancelPhase = Cancel::Selection;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedDirectSelectionOwnerContext>) {
        kind = Kind::Selection; commitPhase = Commit::Selection; cancelPhase = Cancel::Selection;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedDecisionOwnerContext>) {
        kind = Kind::Decision; commitPhase = Commit::Decision; cancelPhase = Cancel::Mode;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedOccurrenceOwnerContext>) {
        kind = Kind::Occurrence; commitPhase = Commit::Completion; cancelPhase = Cancel::Completion;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedCompositeOwnerContext>) {
        kind = Kind::Composite; commitPhase = Commit::Completion; cancelPhase = Cancel::Completion;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedTimelineVoiceOwnerContext>) {
        kind = Kind::Voice; commitPhase = Commit::Voice; cancelPhase = Cancel::Voice;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedActionResourceOwnerContext>) {
        kind = Kind::Timeline; commitPhase = Commit::Resource; cancelPhase = Cancel::Exposure;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedVariableControlExposureOwnerContext>) {
        kind = Kind::Group; commitPhase = Commit::Resource; cancelPhase = Cancel::FrontierBinding;
    } else if constexpr (std::is_same_v<Context, Scratch::PreparedDirectExposureOwnerContext>) {
        kind = Kind::Timeline; commitPhase = Commit::Resource; cancelPhase = Cancel::Exposure;
    } else if constexpr (std::is_same_v<Context, harken::EngineQueueFutureAttemptOwnerContext> ||
                         std::is_same_v<Context, harken::EngineScheduleChildAttemptOwnerContext>) {
        kind = Kind::Timeline; commitPhase = Commit::Resource; cancelPhase = Cancel::Exposure;
    } else {
        static_assert(std::is_same_v<Context, Scratch::PreparedQueueInstanceOwnerContext> ||
            std::is_same_v<Context, Scratch::PreparedVariableControlOwnerContext>);
        kind = Kind::Mode; commitPhase = Commit::Mode; cancelPhase = Cancel::Mode;
    }
    auto& storage = scratch.storage;
    auto& ledger = storage.ownerLedger;
    // Prepare only the next actual owner for lightweight attempts. Ledger
    // entries do not own the stable callback contexts and are not borrowed.
    if (!ledger.PrepareNextOwner(storage.generation)) return false;
    if (!scratch.frontierOwnerBatchRegistered) {
        if (!scratch.playableTreeExecutor.EnablePreparedOwnerRollbackRetention() ||
            !scratch.playableTreeExecutor.AdoptPreparedOwnerToken(&storage.ownerBatch,
                harken::EngineFrontierOwnerBatch::Validate,
                harken::EngineFrontierOwnerBatch::Commit,
                harken::EngineFrontierOwnerBatch::Cancel)) return false;
        scratch.frontierOwnerBatchRegistered = true;
        scratch.authorityOwnerContext.dependencies = &ledger;
    }
    const harken::FrontierOwnerRef identity = [&]() noexcept {
        if constexpr (std::is_same_v<Context, harken::EngineQueueFutureAttemptOwnerContext> ||
                      std::is_same_v<Context, harken::EngineScheduleChildAttemptOwnerContext>) {
            return harken::FrontierOwnerRef{kind, context->child.slot,
                                           context->child.generation};
        }
        return harken::FrontierOwnerRef{kind, ledger.NextContextSlot(kind),
                                       storage.generation};
    }();
    return ledger.Add(storage.generation, identity, context,
        commitPhase, cancelPhase, validate, commit, cancel);
}

harken::EngineActionPlayScratch* ResolveSelectionProducer(harken::Engine& engine,
    harken::EngineActionPlayScratch& scratch) noexcept;

} // namespace harken_api
