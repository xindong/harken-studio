#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../playback/ChildHandoff.h"
#include "../playback/VoiceInstallPlan.h"
#include "LeafPreparation.h"

namespace harken_api {

enum class PendingScheduleEntryStatus : std::uint8_t { Published, Waiting, Failed, Prepared };

enum class QueueChildObservation { Playback, ArrangementBoundary };

enum class VariableRetargetPrepareStatus : std::uint8_t {
    NoChange = 0,
    Prepared = 1,
    Retry = 2,
    Fatal = 3,
    Capacity = 4,
    FatalCapacity,
    FatalGenerationExhausted,
};

struct NativeScheduleTransitionPreparation {
    harken::Engine* engine = nullptr;
    harken::EnginePlayableServiceRow* parent = nullptr;
    harken::EngineActionPlayScratch* scratch = nullptr;
    harken::EngineFrontierAttemptToken attempt{};
    harken::LogicCommitCoordinator::PreparedIssue issue;
    harken::LogicCommitCoordinator::PreparedIssue* borrowedIssue = nullptr;
    const harken::ActionFiringTable::PreparedChildIdentity* borrowedChild = nullptr;
    harken::ActionDeferredRecordTable::ClaimedResetOrder borrowedReset;
    harken::ActionFiringHandle deferredParent = 0;
    std::uint32_t* selectionEventCursor = nullptr;
    std::uint32_t readExecutionOrdinal = 0;
    harken::LogicCommitCoordinator::PreparedIssue& Issue() noexcept {
        return borrowedIssue != nullptr ? *borrowedIssue : issue;
    }
    bool Borrowed() const noexcept { return borrowedIssue != nullptr || borrowedChild != nullptr || borrowedReset.Valid(); }
    harken::LogicCommitSequence Sequence() noexcept {
        return borrowedReset.Valid() ? borrowedReset.Sequence() :
            borrowedChild != nullptr ? borrowedChild->Sequence() : Issue().Sequence();
    }
    bool HasPreparationAuthority() noexcept {
        return engine != nullptr && (borrowedReset.Valid() || (borrowedChild != nullptr
            ? engine->actionFirings.IsPreparedChildActive(*borrowedChild)
            : engine->logicCommits.IsOriginalPreparedIssueFor(Issue())));
    }
    harken::TransitionInstanceToken* transition = nullptr;
    VariableControlRetargetDecisionGuard* decisionGuard = nullptr;
    harken::Engine::NativeBackingReturnPlan backing;
    std::array<harken::EnginePlayableMemberReference, harken::kMaxKnownScheduleLeaves> members{};
    std::optional<std::array<TimelineVoiceInstallResult, harken::kMaxKnownScheduleLeaves>> installed;
    std::array<harken::TransactionOccurrenceRef, harken::kMaxKnownScheduleLeaves> occurrences{};
    std::vector<harken::CommandRecord> preparedCommands;
    std::uint32_t count = 0;
    std::uint32_t commands = 0;
    bool published = false;
    bool publicationPrepared = false;
    bool cancellationDelegated = false;
    bool Cancel() noexcept;
    ~NativeScheduleTransitionPreparation();
};

bool CancelNativeScheduleTransition(NativeScheduleTransitionPreparation& native) noexcept;

void DelegateNativeScheduleTransitionCancellation(NativeScheduleTransitionPreparation& native) noexcept;

bool NativeScheduleTransitionCancellationComplete(const NativeScheduleTransitionPreparation& native) noexcept;

void RefreshPlayableChildObservation(
    const harken::Engine& engine,
    harken::EnginePlayableServiceRow& row) noexcept;

struct PlayableChildObservationRefreshGuard {
    const harken::Engine& engine;
    harken::EnginePlayableServiceRow& row;
    bool enabled = false;

    ~PlayableChildObservationRefreshGuard() {
        if (enabled &&
            row.phase != harken::EnginePlayableStartPhase::Free) {
            RefreshPlayableChildObservation(engine, row);
        }
    }
};

} // namespace harken_api
