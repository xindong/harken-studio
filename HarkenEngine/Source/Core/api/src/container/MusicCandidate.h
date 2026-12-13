#pragma once

#include "../playback/VoiceInstallPlan.h"
#include "../playback/PreparedTimelineStarts.h"
#include "../schedule/NativeTransition.h"
#include "CompositeSelection.h"
#include "../playback/StopCommands.h"
#include "../playback/PlaybackRetirement.h"
#include "../action/ActionStop.h"

#include "MusicTransition.h"

namespace harken {
struct EngineNativeQueueMusicCandidate {
    explicit EngineNativeQueueMusicCandidate(Engine& owner) noexcept
        : engine(owner), starts(owner, storage) { native.engine = &owner; }
    Engine& engine;
    EnginePlayableServiceRow* row = nullptr;
    EnginePlayableServiceReference sourceService{};
    EngineSourceExit* predecessor = nullptr;
    EngineTimelineStartScratch storage;
    harken_api::NativeScheduleTransitionPreparation native;
    std::unique_ptr<EngineSourceExit> exit;
    harken_api::PreparedTimelineStarts starts;
    DecisionToken decision{};
    TransitionInstanceToken transition{};
    ArmGroupToken armGroup{};
    OccurrenceToken currentOccurrence{}, successorOccurrence{};
    ConditionalQueuePrepareRequest request{};
    std::vector<TimelineArmToken> arms;
    CurveLUT sourceCurve{}, targetCurve{};
    PreparedGroupToken pages{};
    std::uint64_t signalBoundary = 0;
    std::uint32_t signalOrdinal = 0;
    EffectiveQueueState next{};
    struct WithdrawnTarget {
        PreparedPlayableStopCommands stop;
        EnginePlayableServiceReference service{};
        OccurrenceToken occurrence{};
        std::uint64_t version = 0;
        EngineSourceExit* incoming = nullptr;
    };
    std::vector<WithdrawnTarget> oldTargets;
    std::uint64_t sequence = 0, targetFrame = 0, effectiveResetFrame = 0;
    bool acquiredCurrent = false, currentCommitted = false, successorCommitted = false;
    bool successorHasContinuation = false, adopted = false, privatelyCommitted = false;
    bool replacement = false;

    bool PrepareStorage(std::uint32_t leaves, std::uint32_t commands) noexcept {
        const auto transactions = leaves + 2u;
        if (!storage.transactions.Reserve(transactions) || !storage.transactions.ConstructThrough(transactions) ||
            !storage.extraCommands.Reserve(commands) || !storage.extraCommands.ConstructThrough(commands)) return false;
        try { arms.resize(leaves); } catch (const std::bad_alloc&) { harken::detail::RecordCurrentLogicAllocFailure(harken::detail::LogicAllocSite::EngineStorage); return false; }
        return true;
    }
    bool CommitPrivate() noexcept {
        if (privatelyCommitted) return true;
        if (!CommitNativeScheduleTransition(native, sequence) || !starts.PrepareCommit(sequence) ||
            !CanPublishNativeScheduleTransition(native)) return false;
        privatelyCommitted = true;
        return true;
    }
    bool Cancel() noexcept {
        if (adopted) return true;
        if (native.published) return false;
        starts.Cancel();
        if (native.scratch != nullptr) return false;
        const auto release = [&](OccurrenceToken& token, bool committed) noexcept {
            if (token.generation == 0) return true;
            const bool done = committed ? harken_api::TryReleaseOccurrenceAfterFence(engine, token, engine.mixer.BlocksRendered())
                : engine.timelineOccurrences.CancelPreparedAcquire(token);
            if (done) token = {};
            return done;
        };
        if (!release(successorOccurrence, successorCommitted) ||
            (acquiredCurrent && !release(currentOccurrence, currentCommitted))) return false;
        if (decision.Valid()) {
            if (!harken_api::TransferDecisionRetirement(engine, decision, true)) return false;
            decision = {};
        }
        if (transition.Valid()) {
            if (!engine.transitionInstances.CancelBeforePublication(transition)) return false;
            transition = {};
        }
        if (exit != nullptr && ((exit->queueChain.sourceReader.Valid() &&
             !exit->queueChain.sourceReader.Release(engine.mixer.BlocksRendered())) ||
            (exit->sourceAdmissionReader.Valid() && !exit->sourceAdmissionReader.Release(engine.mixer.BlocksRendered())))) {
            auto* source = row == nullptr ? nullptr : harken_api::FindNativeQueueMusicChild(*row, sourceService);
            if (source == nullptr || source->sourceExits.size() >= source->sourceExits.capacity()) return false;
            exit->queueFollowingFiling.reset();
            source->sourceExits.push_back(std::move(exit));
            engine.SetPlayableServiceSourceExits(*row, true);
        }
        return true;
    }
    ~EngineNativeQueueMusicCandidate() { if (!Cancel()) engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE); }
};
} // namespace harken
