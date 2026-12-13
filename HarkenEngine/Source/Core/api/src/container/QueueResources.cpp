#include <harken/Harken.h>
#if HARKEN_ENGINE_DEV
#include <harken/HarkenDevelopment.h>
#endif

#include "../Engine.h"
#include "../playback/ChildHandoff.h"
#include "../container/RandomSequencePlayback.h"
#include "../BusBindingSourceStamp.h"
#include "../CallbackByteSource.h"
#include "../EngineNativeBackingEnvelope.h"
#include <map>
#include <optional>
#include "../RealDeviceInitStage.h"
#include "../ActionAdmission.h"
#include "../PackVariablePublication.h"
#include "../MonitorSeam.h"
#include "../MonitorRequestObservation.h"
#include "../RemoteSeam.h"
#include "../PlayableRuntime.h"
#include "../TopologySlotPlan.h"
#include "../HarkenApiInternal.h"
#include "../TimelineCapacityOverrideForTest.h"
#include "../PrivateVcPageCohortFaultForTest.h"
#include "harken/core/ClockKernel.h"
#include "harken/core/CurrentWorldArtifact.h"
#include "harken/core/CurrentWorldCodec.h"
#include "harken/core/detail/CurrentWorldValidation.h"
#include "harken/core/LogicAllocCheckpoint.h"
#include "harken/core/AllocGuard.h"
#include "harken/core/MediaContentRevision.h"
#include "harken/core/PcmRegistration.h"
#include "harken/core/PlayablePropertyCut.h"
#include "harken/core/TimelineRuntimeInstall.h"
#include "harken/core/VariableControlGrid.h"
#include "harken/abi/TimelineStopContract.h"
#include "harken/core/MonitorLifecycleSink.h"
#include "harken/core/Utf8Path.h"
#include "harken/core/MonitorLifecycleSink.h"
#include "harken/media/PackFormat.h"
#include "harken/media/PackLogicImage.h"
#include "harken/media/ExternalMediaRoot.h"
#include "../ResidentPackDirectory.h"
#include "../TraceRuntimeMediaSource.h"
#include "harken/media/CanonicalAttenuationFingerprint.h"
#include "harken/core/PackComposition.h"
#include "harken/core/PlayablePropertyRuntime.h"
#include "harken/BusDefinitionFingerprintValue.h"
#include "harken/render/DynamicRoute.h"
#include "harken/render/BusActivityPlan.h"
#include "harken/core/ResamplerAdvance.h"
#include "harken/core/PackReadinessContract.h"
#include "harken/render/BuiltinEffects.h"
#include "harken/render/EffectRegistry.h"
#include "harken/dsp/GainRamp.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include "harken/core/StreamServiceWake.h"
#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>
#include <map>

#include "../action/ActionStop.h"
#include "../action/EntryOwnership.h"
#include "QueuePlayback.h"
#include "QueueResources.h"
#include "../playback/PlaybackCancellation.h"
#include "../playback/PlaybackPreparation.h"
#include "../playback/PlaybackRetirement.h"
#include "../playback/PlaybackTypes.h"

namespace harken_api {

QueueUnplacedCreditStatus ReserveQueueUnplacedCredit(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    const harken::EngineQueueProgramBank* bank,
    std::uint32_t transactionCount,
    const std::uint64_t* groupFrames,
    std::uint32_t groupCount) noexcept {
    if (row.QueuePayload().queueUnplacedCredit.Valid() || !row.queueTimingPending ||
        groupFrames == nullptr || groupCount == 0 ||
        groupCount > row.QueuePayload().queueUnplacedGroupFrames.size() ||
        (transactionCount != 0 &&
         (bank == nullptr || bank->published ||
          bank->programCount != transactionCount)))
        return QueueUnplacedCreditStatus::Invalid;
    std::uint32_t eventCount = 0;
    std::uint32_t batchCount = 0;
    for (std::uint32_t program = 0; program < transactionCount; ++program) {
        const auto& schedule = bank->schedules[program];
        if (schedule.events == nullptr || schedule.eventCount == 0 ||
            schedule.eventCount > UINT32_MAX - eventCount)
            return QueueUnplacedCreditStatus::Invalid;
        for (std::uint32_t event = 0; event < schedule.eventCount; ++event) {
            const auto offset = schedule.events[event].frameOffsetFromEntry;
            if (offset < 0 ||
                static_cast<std::uint64_t>(offset) >
                    UINT64_MAX - schedule.entryAnchorFrame)
                return QueueUnplacedCreditStatus::Invalid;
            const auto frame = schedule.entryAnchorFrame +
                static_cast<std::uint64_t>(offset);
            bool priorFrame = false;
            for (std::uint32_t earlierProgram = 0;
                 earlierProgram <= program && !priorFrame; ++earlierProgram) {
                const auto& earlier = bank->schedules[earlierProgram];
                const auto limit = earlierProgram == program
                    ? event : earlier.eventCount;
                for (std::uint32_t earlierEvent = 0;
                     earlierEvent < limit; ++earlierEvent) {
                    const auto earlierOffset =
                        earlier.events[earlierEvent].frameOffsetFromEntry;
                    if (earlierOffset >= 0 &&
                        static_cast<std::uint64_t>(earlierOffset) <=
                            UINT64_MAX - earlier.entryAnchorFrame &&
                        earlier.entryAnchorFrame +
                                static_cast<std::uint64_t>(earlierOffset) == frame) {
                        priorFrame = true;
                        break;
                    }
                }
            }
            if (!priorFrame) ++batchCount;
        }
        eventCount += schedule.eventCount;
    }
    harken::UnplacedBatchCreditRequest demand{};
    demand.transactions = transactionCount;
    demand.preparedClaims = transactionCount == 0 ? 0 : 1;
    demand.events = eventCount;
    demand.frameBatches = batchCount;
    demand.groupHeaders = groupCount;
    if (!engine.timelinePool.ReserveUnplacedBatchCredit(
            demand, &row.QueuePayload().queueUnplacedCredit))
        return QueueUnplacedCreditStatus::Capacity;
    row.QueuePayload().queueUnplacedDemand = demand;
    row.QueuePayload().queueUnplacedDemandCredit = row.QueuePayload().queueUnplacedCredit;
    row.QueuePayload().queueUnplacedTransactionCount = transactionCount;
    row.QueuePayload().queueUnplacedGroupCount = groupCount;
    std::copy_n(groupFrames, groupCount,
                row.QueuePayload().queueUnplacedGroupFrames.begin());
    return QueueUnplacedCreditStatus::Reserved;
}

bool BindQueueSourcePrograms(harken::EnginePlayableServiceRow& row,
    harken::EngineQueueProgramBank& bank, std::uint32_t firstProgram,
    std::uint32_t firstEvent, std::uint32_t programCount,
    std::uint32_t eventCount) noexcept {
    if (!bank.occupied || programCount > harken::kMaxKnownScheduleLeaves ||
        eventCount > 2u * programCount || firstProgram > bank.schedules.size() ||
        programCount > bank.schedules.size() - firstProgram || firstEvent > bank.events.size() ||
        eventCount > bank.events.size() - firstEvent) return false;
    row.QueueRuntimeViews().queueSourcePayloads = std::span{bank.payloads}.subspan(firstEvent, eventCount);
    row.QueueRuntimeViews().queueSourceEvents = std::span{bank.events}.subspan(firstEvent, eventCount);
    row.QueueRuntimeViews().queueSourceRuntimePrograms = std::span{bank.runtimes}.subspan(firstProgram, programCount);
    row.QueueRuntimeViews().queueSourceSchedules = std::span{bank.schedules}.subspan(firstProgram, programCount);
    return true;
}

bool PrepareQueueSourcePrograms(harken::EnginePlayableServiceRow& row,
    harken::EngineQueueProgramBank& bank, std::uint32_t firstProgram,
    std::uint32_t firstEvent, std::uint32_t programCount,
    std::uint32_t eventCount) noexcept {
    if (bank.published || !BindQueueSourcePrograms(
            row, bank, firstProgram, firstEvent, programCount, eventCount)) return false;
    std::fill(row.QueueRuntimeViews().queueSourcePayloads.begin(), row.QueueRuntimeViews().queueSourcePayloads.end(), harken::TimelineEventPayload{});
    std::fill(row.QueueRuntimeViews().queueSourceEvents.begin(), row.QueueRuntimeViews().queueSourceEvents.end(), harken::EventTemplate{});
    std::fill(row.QueueRuntimeViews().queueSourceRuntimePrograms.begin(), row.QueueRuntimeViews().queueSourceRuntimePrograms.end(), harken::TimelineProgramView{});
    std::fill(row.QueueRuntimeViews().queueSourceSchedules.begin(), row.QueueRuntimeViews().queueSourceSchedules.end(), harken::ProgramView{});
    return true;
}

harken::ProgramView* FreezeQueueProgram(
    harken::Engine& engine, harken::EngineQueueProgramBank& bank, harken::ProgramView& source) noexcept {
    const auto* runtime = source.runtimeProgram.program;
    if (bank.published || runtime == nullptr || runtime->payloads == nullptr ||
        source.events == nullptr || source.eventCount == 0 ||
        source.eventCount != runtime->payloadCount ||
        bank.programCount == bank.schedules.size() ||
        source.eventCount > bank.events.size() - bank.eventCount) return nullptr;
    const auto arm = source.armToken.Valid() ? source.armToken : source.events[0].armToken;
    const auto render = (static_cast<std::uint64_t>(arm.renderGeneration) << 32) | arm.renderSlot;
    harken::EngineTimelineVoiceInstallIdentity installation{};
    if (!arm.Valid() || !engine.CaptureTimelineVoiceInstallIdentity(render, &installation)) return nullptr;
    bank.releaseObservers[bank.programCount] = installation.releaseObserver;
    const auto base = bank.eventCount;
    // Programs already built in their final range need only bind their readers.
    if (source.events != bank.events.data() + base)
        std::copy_n(source.events, source.eventCount, bank.events.begin() + base);
    if (runtime->payloads != bank.payloads.data() + base)
        std::copy_n(runtime->payloads, runtime->payloadCount, bank.payloads.begin() + base);
    for (std::size_t index = 0; index < source.eventCount; ++index) {
        auto& payload = bank.payloads[base + index];
        if (payload.envelopeCurve == nullptr) continue;
        std::uint32_t curve = 0;
        while (curve < bank.curveCount && bank.originalCurves[curve] != payload.envelopeCurve) ++curve;
        if (curve == bank.curveCount) {
            if (curve == bank.curves.size()) return nullptr;
            bank.originalCurves[curve] = payload.envelopeCurve;
            bank.curves[curve] = *payload.envelopeCurve;
            ++bank.curveCount;
        }
        payload.envelopeCurve = &bank.curves[curve];
    }
    auto& frozenRuntime = bank.runtimes[bank.programCount];
    frozenRuntime = *runtime;
    frozenRuntime.payloads = bank.payloads.data() + base;
    frozenRuntime.readFence = &bank.readFence;
    auto& frozen = bank.schedules[bank.programCount++];
    frozen = source;
    frozen.events = bank.events.data() + base;
    frozen.runtimeProgram.program = &frozenRuntime;
    bank.eventCount += static_cast<std::uint32_t>(source.eventCount);
    source = frozen;
    return &frozen;
}

bool FreezeQueueAggregate(harken::EngineQueueProgramBank& bank, harken::ProgramView& mirror,
                          std::uint32_t first, std::uint32_t count) noexcept {
    if (count == 0 || first >= bank.programCount || count > bank.programCount - first ||
        bank.aggregateCount == bank.aggregateSchedules.size()) return false;
    const auto& head = bank.schedules[first];
    auto& runtime = bank.aggregateRuntimes[bank.aggregateCount];
    runtime = *head.runtimeProgram.program;
    runtime.payloadCount = 0;
    auto& aggregate = bank.aggregateSchedules[bank.aggregateCount++];
    aggregate = mirror;
    aggregate.events = head.events;
    aggregate.eventCount = 0;
    for (std::uint32_t index = 0; index < count; ++index) {
        aggregate.eventCount += bank.schedules[first + index].eventCount;
        runtime.payloadCount += bank.runtimes[first + index].payloadCount;
    }
    aggregate.runtimeProgram = {runtime.generation, &runtime};
    mirror.events = aggregate.events;
    mirror.runtimeProgram = count == 1 ? head.runtimeProgram : aggregate.runtimeProgram;
    return true;
}

bool BindQueueSuccessorPrograms(harken::EngineQueueFutureFilingLayout& future,
    harken::EngineQueueProgramBank& bank, std::uint32_t first, std::uint32_t count) noexcept {
    const harken::EngineQueueProgramRange range{first, count};
    if (range.Resolve(&bank).size() != count) return false;
    future.queueSuccessorPrograms = range;
    return true;
}

harken::ProgramView* ResolveQueueSuccessorProgram(
    const harken::EngineQueueFutureFilingLayout& future, std::size_t index) noexcept {
    const auto programs = future.queueSuccessorPrograms.Resolve(future.queueSuccessorProgramBank);
    return index < programs.size() ? &programs[index] : nullptr;
}

harken::ProgramView* ResolveQueueCurrentProgram(
    const harken::EnginePlayableServiceRow& row, std::size_t index) noexcept {
    if (!row.HasFeatureArrays()) return nullptr;
    const auto programs = row.QueuePayload().queueCurrentPrograms.Resolve(row.QueuePayload().queueCurrentProgramBank);
    return index < programs.size() ? &programs[index] : nullptr;
}

bool StampQueueProgramBank(harken::EngineQueueProgramBank& bank,
    harken::LogicCommitSequence sequence) noexcept {
    if (bank.published || bank.programCount > bank.schedules.size() ||
        bank.eventCount > bank.events.size() ||
        bank.aggregateCount > bank.aggregateSchedules.size()) return false;
    for (std::uint32_t index = 0; index < bank.eventCount; ++index)
        bank.events[index].logicCommitSequence = sequence;
    for (std::uint32_t index = 0; index < bank.programCount; ++index)
        bank.schedules[index].transactionId = sequence;
    for (std::uint32_t index = 0; index < bank.aggregateCount; ++index)
        bank.aggregateSchedules[index].transactionId = sequence;
    return true;
}

bool StampQueueSuccessorPrograms(const harken::EngineQueueFutureFilingLayout& future,
    std::uint32_t targetCount, harken::LogicCommitSequence sequence) noexcept {
    auto* bank = future.queueSuccessorProgramBank;
    if (bank == nullptr) return targetCount == 0;
    return future.queueSuccessorPrograms.Resolve(bank).size() == targetCount &&
        StampQueueProgramBank(*bank, sequence);
}

bool CanonicalQueueBankHasReaders(const harken::Engine& engine,
    const harken::EngineQueueProgramBank& bank) noexcept {
    if (!bank.occupied || bank.programCount > bank.schedules.size() ||
        bank.aggregateCount > bank.aggregateSchedules.size() ||
        !bank.readFence.ReadCompleted(engine.mixer.BlocksRendered())) return true;
    for (std::uint32_t index = 0; index < bank.programCount; ++index) {
        const auto& schedule = bank.schedules[index];
        if (engine.timelinePool.HasProgramReference(schedule.runtimeProgram) ||
            engine.immediateActionLane.HasProgramReference(schedule.runtimeProgram) ||
            engine.timelinePlanner.HasProgramReference(schedule.runtimeProgram)) return true;
        const auto& runtime = bank.runtimes[index];
        for (std::uint32_t event = 0; event < runtime.payloadCount; ++event)
            if ((runtime.payloads[event].kind == harken::TimelineEventKind::Start ||
                 (bank.readFence.WasRead() && runtime.payloads[event].envelopeCurve != nullptr)) &&
                !engine.voices.ReleaseObserved(bank.releaseObservers[index])) return true;
    }
    for (std::uint32_t index = 0; index < bank.aggregateCount; ++index) {
        const auto program = bank.aggregateSchedules[index].runtimeProgram;
        if (engine.timelinePool.HasProgramReference(program) ||
            engine.immediateActionLane.HasProgramReference(program) ||
            engine.timelinePlanner.HasProgramReference(program)) return true;
    }
    return false;
}

bool HasOrdinaryRetirementOwner(harken::Engine& engine,
    harken::PlayableInstanceHandle instance, std::uint64_t epoch) noexcept {
    for (std::uint32_t cursor = 0; const auto* service = engine.NextOccupiedPlayableService(&cursor);)
        if (service->ownerInstance == instance && service->ownerEpoch == epoch &&
            IsOrdinaryContainerStart(*service)) return true;
    return false;
}

void ServiceQueueProgramBanks(harken::Engine& engine) noexcept {
    engine.queueInstances.CollectRetiredConditionalReads();
    engine.originalSourceSubmissions.CollectContinuationPublications();
    if (engine.queueProgramBanks.ConstructedCount() == 0) {
        (void)engine.queueScheduleStorage.CollectUnused();
        return;
    }
    for (auto& bank : engine.queueProgramBanks) bank.heldByOwner = false;
    for (const auto& row : engine.playableServices) {
        for (auto* bank = row.HasFeatureArrays() ? row.PreparedLoopSound().bank : nullptr;
             bank != nullptr; bank = bank->followingLoopSound.bank)
            bank->heldByOwner = true;
        if (row.HasFeatureArrays() && row.QueuePayload().queueCurrentProgramBank != nullptr)
            row.QueuePayload().queueCurrentProgramBank->heldByOwner = true;
        for (auto* head : {row.HasFeatureArrays() ? row.QueueFiling().queueSuccessorProgramBank : nullptr,
                           row.HasFeatureArrays() ? row.QueuePayload().queueRetiringChain : nullptr})
            for (auto* future = head; future != nullptr; future = future->chain.following)
                future->heldByOwner = true;
    }
    for (const auto& scratch : engine.actionQueueReplacementScratch) {
        if (scratch.programBank != nullptr) scratch.programBank->heldByOwner = true;
    }
    for (std::uint32_t slot = 0, count = engine.decisions.ConstructedRowCount();
         slot < count; ++slot) {
        const auto& record = engine.decisionRetirements[slot];
        if (record.decision.Valid() && record.programBank != nullptr)
            record.programBank->heldByOwner = true;
    }
    if (engine.ordinaryRetiringSourceCount != 0) {
        for (const auto& source : engine.ordinaryRetiringSources)
            if (source.committed && source.queueCurrent != nullptr && source.queueCurrent->bank != nullptr)
                source.queueCurrent->bank->heldByOwner = true;
    }
    for (auto& bank : engine.queueProgramBanks) {
        if (bank.chain.retiringPredecessor.generation != 0 &&
            (bank.chain.retiringPredecessorOwner.kind == harken::CompletionOwnerKind::None ||
             engine.timelineOccurrences.CompletionOwnerReleaseFencePassed(
                 bank.chain.retiringPredecessor, engine.mixer.BlocksRendered())) &&
            TryReleaseOccurrenceAfterFence(engine, bank.chain.retiringPredecessor, engine.mixer.BlocksRendered()))
            bank.chain.retiringPredecessorOwner = {};
        if (bank.chain.original.Valid() && engine.QueueConditionalEnded(bank.chain.original))
            bank.chain.original.Release();
        if (!bank.chain.original.Valid() && bank.chain.sourceReader.Valid())
            (void)bank.chain.sourceReader.Release(engine.mixer.BlocksRendered());
        if (!bank.published) {
            if (bank.chain.privateCleanupPending && !bank.chain.sourceReader.Valid())
                (void)ResetQueueProgramBank(engine, bank);
            continue;
        }
        bank.continuationLane.Collect(engine.mixer.BlocksRendered());
        bool retiring = false;
        if (bank.supersededRoot != 0) {
            const auto root = engine.playableInstances.Classify(bank.supersededRoot);
            if (root.live) {
                if (root.scheduleEpoch != bank.supersededEpoch) {
                    engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                    continue;
                }
                if (!HasOrdinaryRetirementOwner(engine, bank.supersededRoot, bank.supersededEpoch))
                    (void)RetirePlayableInstanceTree(engine, bank.supersededRoot,
                        harken::PlayableTerminalKind::ReplacementReset);
                retiring = engine.playableInstances.Classify(bank.supersededRoot).live;
            }
            for (const auto token : bank.members) {
                auto* member = engine.FindPlayableMember(token);
                if (member == nullptr || !member->retirePrimary || !member->primaryOwned) continue;
                auto* owner = member->service.slot < engine.playableServices.size()
                    ? &engine.playableServices[member->service.slot] : nullptr;
                if (member->completion.resourcesRetired && !member->completion.source.Valid() &&
                    !engine.playableInstances.HasSourceRetirementHold(member->completion.leafInstance) &&
                    engine.voices.ReleaseObserved(member->release) && owner != nullptr &&
                    owner->identity == member->service &&
                    engine.playablePartitions.Owns(owner->partition, owner->identity) &&
                    (!IsOrdinaryContainerStart(*owner) || owner->ordinaryFinalSourceTransferred)) {
                    const auto base = engine.playableStorage.MemberBase(owner->partition.slot);
                    if (member->physicalSlot < base || !engine.ReleasePlayableMember(
                            *owner, member->physicalSlot - base)) {
                        engine.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                        retiring = true;
                    }
                } else retiring = true;
            }
        }
        bool retained = retiring || bank.heldByOwner || bank.continuationLane.Active() || bank.chain.sourceReader.Valid() ||
            bank.chain.retiringPredecessor.generation != 0 || engine.OriginalQueueBankHasExternalOwners(bank);
        for (std::uint32_t index = 0; index < bank.programCount && !retained; ++index) {
            const auto& schedule = bank.schedules[index];
            retained = engine.timelinePool.HasProgramReference(schedule.runtimeProgram) ||
                engine.immediateActionLane.HasProgramReference(schedule.runtimeProgram) ||
                engine.timelinePlanner.HasProgramReference(schedule.runtimeProgram);
            const auto& runtime = bank.runtimes[index];
            for (std::uint32_t event = 0; event < runtime.payloadCount && !retained; ++event) {
                if (runtime.payloads[event].kind == harken::TimelineEventKind::Start ||
                    (bank.readFence.WasRead() && runtime.payloads[event].envelopeCurve != nullptr)) {
                    retained = !engine.voices.ReleaseObserved(bank.releaseObservers[index]);
                }
            }
            for (std::size_t event = 0; event < schedule.eventCount && !retained; ++event) {
                harken::ArmState state{};
                const auto arm = schedule.events[event].armToken.Valid()
                    ? schedule.events[event].armToken : schedule.armToken;
                retained = arm.Valid() && engine.timelineArms.State(arm, &state) &&
                    state != harken::ArmState::Tombstoned;
            }
        }
        for (std::uint32_t index = 0; index < bank.aggregateCount && !retained; ++index) {
            const auto reference = bank.aggregateSchedules[index].runtimeProgram;
            retained = engine.timelinePool.HasProgramReference(reference) ||
                engine.immediateActionLane.HasProgramReference(reference) ||
                engine.timelinePlanner.HasProgramReference(reference);
        }
        for (const auto group : bank.groups) {
            harken::ArmGroupSnapshot snapshot{};
            retained = (group.Valid() && engine.armGroups.Capture(group, &snapshot)) || retained;
        }
        harken::TransitionInstanceSnapshot transition{};
        retained = (bank.transition.Valid() &&
            engine.transitionInstances.Capture(bank.transition, &transition)) || retained;
        if (!retained && bank.readFence.ReadCompleted(engine.mixer.BlocksRendered())) {
            const bool reset = ResetQueueProgramBank(engine, bank);
            assert(reset);
            (void)reset;
        }
    }
    (void)engine.queueScheduleStorage.CollectUnused();
}

bool AppendQueueLaneProgram(const harken::ProgramView& program,
    std::span<harken::ImmediateLaneEvent> events, std::uint32_t& count) noexcept {
    if (count > events.size() || program.eventCount > events.size() - count ||
        (program.eventCount != 0 && program.events == nullptr)) return false;
    for (std::uint32_t index = 0; index < program.eventCount; ++index) {
        const auto& source = program.events[index];
        if (source.frameOffsetFromEntry < 0 ||
            static_cast<std::uint64_t>(source.frameOffsetFromEntry) > UINT64_MAX - program.entryAnchorFrame ||
            source.frontier.Present()) return false;
        auto& event = events[count++];
        event = {};
        event.timeDomain = harken::ImmediateLaneTimeDomain::FixedAbsoluteFrame;
        event.fixedFrame = program.entryAnchorFrame + source.frameOffsetFromEntry;
        event.event.executeFrame = event.fixedFrame;
        event.event.logicCommitSequence = source.logicCommitSequence;
        event.event.executionOrdinal = source.executionOrdinal;
        event.event.eventIndex = source.eventIndex;
        event.event.transactionOrdinal = source.transactionOrdinal;
        event.event.subeventPhase = source.subeventPhase;
        event.event.rowSequence = count;
        event.event.payload = source.payload;
        event.event.authoredFadeOutCandidate = source.authoredFadeOutCandidate;
        event.event.transactionId = program.transactionId;
        event.event.program = program.runtimeProgram;
        event.event.armToken = source.armToken.Valid() ? source.armToken : program.armToken;
        event.event.frozenTxnValid = true;
        event.event.ownerInstanceHandle = program.ownerInstance;
        event.event.ownerInstanceScheduleEpoch = program.ownerInstanceScheduleEpoch;
    }
    return true;
}

bool SameQueueStopArmGroup(harken::ArmGroupToken left,
                          harken::ArmGroupToken right) noexcept {
    return left.Valid() && right.Valid() &&
        left.slot == right.slot && left.generation == right.generation;
}

bool CaptureQueueStopRetirementIdentity(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    QueueStopRetirementIdentity& identity) noexcept {
    if (HasRetainedImmediateRetryCleanup(engine, row)) return false;
    const auto sameGroup = SameQueueStopArmGroup;
    if (row.HasFeatureArrays() && row.QueuePayload().privateInitialQueueCurrent != nullptr) return false;
    const auto initialDecision = row.initialQueueEntryDecision;
    const bool canonicalInitial = row.HasFeatureArrays() && SameCanonicalDecision(initialDecision, row.QueuePayload().canonicalInitialQueueDecision) &&
        initialDecision.Valid();
    harken::ArmGroupToken initialGroup{};
    bool initialCommitted = false;
    bool initialTransferred = false;
    if (row.HasFeatureArrays() && row.QueuePayload().initialQueueEntryAttemptGeneration != 0 &&
        initialDecision.Valid()) {
        if (initialDecision.slot >= engine.decisionRetirements.size())
            return false;
        const auto& retirement = engine.decisionRetirements[
            initialDecision.slot];
        if (retirement.decision.Valid()) {
            if (retirement.decision.slot != initialDecision.slot ||
                retirement.decision.generation != initialDecision.generation)
                return false;
            initialTransferred = true;
            initialGroup = retirement.group;
            initialCommitted = !retirement.cancelled;
        } else {
            harken::DecisionCommittedSnapshot committed{};
            if (engine.decisions.CaptureCommitted(initialDecision,
                    &committed)) {
                initialCommitted = true;
                initialGroup = committed.armGroup;
                const bool fromLane = sameGroup(initialGroup,
                    row.QueuePayload().queueInitialLaneArmGroup);
                const bool fromQueue = (row.HasFeatureArrays() && sameGroup(initialGroup,
                    row.QueueFiling().queueArmGroup)) || sameGroup(initialGroup, row.QueuePayload().queueArrivalArmGroup);
                if (!initialGroup.Valid() || fromLane == fromQueue ||
                    (row.queueFirstContinuationLane != fromLane))
                    return false;
            } else if (engine.decisions.IsOpen(initialDecision) ||
                       engine.decisions.IsCancelled(initialDecision)) {
                for (const auto candidate : {row.QueuePayload().queueInitialLaneArmGroup,
                                             row.HasFeatureArrays() ? row.QueueFiling().queueArmGroup : harken::ArmGroupToken{},
                                             row.QueuePayload().queueArrivalArmGroup}) {
                    if (!candidate.Valid()) continue;
                    harken::ArmGroupSnapshot group{};
                    if (!engine.armGroups.Capture(candidate, &group))
                        return false;
                    if (group.parent.slot != initialDecision.slot ||
                        group.parent.generation != initialDecision.generation)
                        continue;
                    if (initialGroup.Valid() && !sameGroup(initialGroup, candidate)) return false;
                    initialGroup = candidate;
                }
                if (!initialGroup.Valid()) return false;
            } else {
                return false;
            }
        }
        if (initialGroup.Valid() && !initialTransferred) {
            harken::ArmGroupSnapshot group{};
            if (!engine.armGroups.Capture(initialGroup, &group) ||
                group.parent.slot != initialDecision.slot ||
                group.parent.generation != initialDecision.generation)
                return false;
        }
    }
    identity = {initialDecision, initialGroup, canonicalInitial,
        initialCommitted, initialTransferred};
    return true;
}

// Detached futures retain their real bank and every native fence until disposal.
void DetachQueueFollowingChain(harken::EnginePlayableServiceRow& row) noexcept {
    auto* head = row.QueueFiling().queueSuccessorProgramBank;
    if (head == nullptr || head->chain.following == nullptr) return;
    auto* suffix = std::exchange(head->chain.following, nullptr);
    // The first detached node owns this same decision as its actual Start.
    row.queueSuccessorDecision = {};
    row.QueuePayload().queueSuccessorTicket = 0;
    auto* tail = suffix;
    while (tail->chain.following != nullptr) tail = tail->chain.following;
    tail->chain.following = row.QueuePayload().queueRetiringChain;
    row.QueuePayload().queueRetiringChain = suffix;
}

bool ServiceRetiringQueueChain(harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    std::uint64_t observed) noexcept {
    auto** link = &row.QueuePayload().queueRetiringChain;
    while (*link != nullptr) {
        auto& bank = **link;
        auto& future = bank.chain;
        if (future.original.Valid() && engine.QueueConditionalEnded(future.original)) future.original.Release();
        if (!future.original.Valid()) (void)future.sourceReader.Release(observed);
        RequestPlayableArmCancellation(engine, future.arm);
        if (harken::IsBoundKnownCompletionPredicate(future.completion) &&
            ClearQueueCompletionOwner(engine, future.render, future.completion)) {
            future.completion = {};
            future.owner = {};
        }
        if (future.decision.Valid() && !future.retirementTransferred) {
            harken::DecisionCommittedSnapshot decision{};
            const bool committed = engine.decisions.CaptureCommitted(future.decision, &decision);
            if (committed) (void)engine.decisions.Invalidate(future.decision);
            else if (engine.decisions.IsOpen(future.decision)) (void)engine.decisions.Cancel(future.decision);
            bank.continuationLane.Collect(observed);
            (void)engine.armGroups.BeginRetire(future.group);
            harken::TimelineArmObservation arm{};
            if (engine.timelineArms.Observe(future.arm, &arm)) RecordDecisionMemberTombstone(engine, future.arm, arm);
            future.retirementTransferred = TransferDecisionRetirement(engine, future.decision,
                !committed, future.group, {}, &bank);
        }
        // A later node may own this decision; only the terminal open reservation
        // belongs here. Committed decisions are retired by their own bank above.
        const bool followingOwnsDecision = future.following != nullptr &&
            SameCanonicalDecision(future.successorDecision, future.following->chain.decision);
        if (!followingOwnsDecision && future.successorDecision.Valid() && engine.decisions.IsOpen(future.successorDecision))
            (void)TransferDecisionRetirement(engine, future.successorDecision, true);
        bank.continuationLane.Collect(observed);
        harken::TimelineArmObservation member{};
        if (engine.timelineArms.Observe(future.arm, &member))
            RecordDecisionMemberTombstone(engine, future.arm, member);
        if (engine.voices.ReleaseObserved(bank.releaseObservers[0]))
            (void)DropTimelineArm(engine, future.arm, observed);
        if (!harken::IsBoundKnownCompletionPredicate(future.completion))
            (void)TryReleaseOccurrenceAfterFence(engine, future.occurrence, observed);
        harken::ArmGroupSnapshot group{};
        harken::ArmState arm{};
        const bool finished = !future.original.Valid() && !future.sourceReader.Valid() && !bank.continuationLane.Active() &&
            !engine.decisions.Contains(future.decision) &&
            !engine.armGroups.Capture(future.group, &group) &&
            !engine.timelineArms.State(future.arm, &arm) && future.occurrence.generation == 0 &&
            engine.voices.ReleaseObserved(bank.releaseObservers[0]);
        if (finished) {
            *link = future.following;
            future.following = nullptr;
        } else link = &future.following;
    }
    return row.QueuePayload().queueRetiringChain == nullptr;
}

bool ReleaseQueueStopNativeOccupancy(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    std::uint64_t observedAudioSequence) noexcept {
    if (row.HasFeatureArrays() && row.QueuePayload().nativeTransitionPending) return false;
    const auto* privateAttempt = FindImmediateEntryAttempt(
        engine, row.PendingImmediateCohortRoot());
    if (privateAttempt != nullptr &&
        privateAttempt->privateCleanupPhase !=
            harken::InitialQueuePrivateCleanupPhase::None &&
        privateAttempt->privateCleanupPhase !=
            harken::InitialQueuePrivateCleanupPhase::Finished) return false;
    if (!ReconcileQueueFrontier(engine, row, observedAudioSequence, true)) return false;
    if (DropLiveScheduleGroupMemberArms(engine, observedAudioSequence, true, &row,
            true, harken::AudioSliceInvalidateReason::Cancel, true) !=
        QueueCancellationLeaseStatus::Clear) return false;
    if (GuardQueueCancellationSlices(
            engine, row, harken::AudioSliceInvalidateReason::Cancel, true) !=
        QueueCancellationLeaseStatus::Clear) return false;
    if (row.HasFeatureArrays()) row.QueueDeferredSource() = {};
    const auto clearSingleCompletion =
        [&](VnVoiceHandle render, harken::KnownCompletionPredicateV1& completion) {
            if (completion.owner.kind != harken::CompletionOwnerKind::SingleQueue) {
                return true;
            }
            // The original occurrence may already have moved to retiring storage.
            if (!ClearQueueCompletionOwner(
                    engine, render, completion)) return false;
            completion = {};
            return true;
        };
    if ((row.HasFeatureArrays() && !clearSingleCompletion(row.renderHandle, row.QueuePayload().queueCurrentCompletion)) ||
        (row.HasFeatureArrays() && !clearSingleCompletion(row.QueuePayload().queueSuccessorRenderHandle,
                               row.QueueFiling().queueSuccessorCompletion))) return false;
    if (row.queueInstance.Valid() && row.HasFeatureArrays() && row.QueueFiling().queueConditional.Valid()) {
        harken::QueueInstanceSnapshot queue{};
        if (!engine.queueInstances.Capture(row.queueInstance, &queue)) return false;
        if (queue.pendingVersion != 0 &&
            !engine.queueInstances.RetireConditionalForAbort(
                row.queueInstance, row.QueueFiling().queueConditional, row.QueueFiling().queueDecision)) return false;
        row.QueueFiling().queueConditional = {};
    }
    if (row.HasFeatureArrays()) {
        DetachQueueFollowingChain(row);
        if (!ServiceRetiringQueueChain(engine, row, observedAudioSequence)) return false;
    }
    if (row.parentService.Valid() && row.queueMode) {
        const auto base = StorageBasesForRow(engine, row).member;
        for (std::uint32_t index = 0; index < engine.playableStorage.memberStride; ++index) {
            const auto& member = engine.ReadPlayableMember(base + index).completion;
            const auto* source = engine.sourceTerminals.Resolve(member.source);
            if (source != nullptr && engine.ResolveSourceResourceOwner(source->resourceOwner) == &row &&
                !engine.voices.ReleaseObserved(source->release)) {
                // Published voice commands still need this arm identity to acknowledge cancellation.
                return false;
            }
        }
    }
    return true;
}

bool QueueArrivalGroupParentMatches(
    const harken::EnginePlayableServiceRow& row,
    harken::DecisionToken parent) noexcept {
    return parent.Valid() &&
        (SameCanonicalDecision(parent, row.queueArrivalDecision) ||
        (row.HasFeatureArrays() && row.QueuePayload().initialQueueEntryAttemptGeneration != 0 &&
         !row.queueFirstContinuationLane &&
         SameCanonicalDecision(parent, row.initialQueueEntryDecision)));
}

bool ReleaseQueueStopPhysicalArms(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    std::uint64_t observedAudioSequence) noexcept {
    // A published, naturally ended music Sound has already retained its exact
    // Source receipts. The coordinator can reclaim unrelated arms once after
    // this service pass instead of rescanning every live owner for each Sound.
    const auto canShareFinalReclaim = [&]() noexcept {
        if (row.root.kind != harken::PlayableKindV1::Sound || row.leaf.kind != harken::PlayableKindV1::Sound ||
            row.scheduleLeafCount != 0 || row.HasFeatureArrays() || row.queueMode ||
            row.ordinaryLifecycleOwned || row.variableControlInstance.Valid() ||
            row.controlReason != harken::PlayableControlReason::Natural ||
            row.initialQueueEntryDecision.Valid() || row.nativeEntryDependency != nullptr ||
            !engine.playablePartitions.Published(row.partition, row.identity)) return false;
        const auto* parent = engine.ResolvePlayableService(row.parentService);
        if (parent == nullptr || parent->root.kind != harken::PlayableKindV1::Segment ||
            parent->parentService.Valid() || parent->scheduleAggregate == nullptr ||
            !parent->scheduleAggregate->committed || parent->scheduleAggregate->music == nullptr ||
            parent->queueMode || parent->ordinaryLifecycleOwned || parent->variableControlInstance.Valid() ||
            parent->controlLifecycle != harken::PlayableControlLifecycle::Active) return false;
        const auto* record = engine.FindPlayableMember(row, 0);
        if (record == nullptr || record->dynamic != 0 || record->render != row.renderHandle ||
            !harken::Engine::SameOriginalSingleArm(record->arm, row.arm)) return false;
        const auto& retained = record->completion;
        if (!retained.resourcesRetired || retained.source.Valid() ||
            retained.sourceRender != record->render ||
            !harken::Engine::SameOriginalSingleArm(retained.sourceStartArm, record->arm) ||
            retained.sourceStartedBlockSequence == 0 || retained.sourceActualStartFrame == UINT64_MAX ||
            retained.sourceArmTombstoneSequence == 0) return false;
        harken::TimelineArmObservation observed{};
        if (!engine.timelineArms.Observe(row.arm, &observed)) return true;
        return !observed.parentGroup.Valid() && observed.memberIndex == UINT16_MAX &&
            observed.state == harken::ArmState::Tombstoned &&
            observed.startedBlockSequence == retained.sourceStartedBlockSequence &&
            observed.actualStartFrame == retained.sourceActualStartFrame &&
            observed.tombstoneAudioSequence == retained.sourceArmTombstoneSequence;
    }();
    (void)engine.timelinePlanner.CompleteRollingAbort(row.arm);

    const auto dropArm = [&](harken::TimelineArmToken token) {
        DropTimelineArm(engine, token, observedAudioSequence);
    };
    const auto dropStoredArms =
        [&](std::uint32_t base, std::uint32_t count) {
            const auto capacity = engine.PlayableMemberCount();
            if (count == 0 ||
                static_cast<std::size_t>(base) + count > capacity) {
                return;
            }
            for (std::uint32_t index = 0; index < count; ++index) {
                dropArm(engine.ReadLogicalPlayableMember(base + index).arm);
            }
        };
    dropArm(row.arm);
    dropStoredArms(row.scheduleStorageBase,
                   row.scheduleLeafCount);
    if (row.HasFeatureArrays()) {
        dropStoredArms(row.QueuePayload().queueCurrentScheduleBase,
                       row.QueuePayload().queueCurrentScheduleLeafCount);
        if (!row.queueArrivalUsesSuccessorStorage)
            dropStoredArms(row.QueuePayload().queueArrivalScheduleBase, row.QueuePayload().queueArrivalScheduleLeafCount);
        dropArm(row.QueuePayload().queueArrivalArm);
        dropArm(row.QueuePayload().queueArrivalSourceArm);
        if (row.QueuePayload().queueArrivalTransitionGroupArmCount != 0 && !row.queueArrivalCleanupStarted) {
            harken::ArmGroupSnapshot group{};
            if (!engine.armGroups.Capture(row.QueuePayload().queueArrivalArmGroup, &group) ||
                group.memberCount != row.QueuePayload().queueArrivalTransitionGroupArmCount ||
                !QueueArrivalGroupParentMatches(row, group.parent)) return false;
            for (std::uint16_t index = 0; index < group.memberCount; ++index) {
                harken::ArmGroupMemberSnapshot member{};
                if (!engine.armGroups.CaptureMember(row.QueuePayload().queueArrivalArmGroup, index, &member)) return false;
                dropArm(member.token);
            }
        }
        dropArm(row.QueuePayload().queueSourceArm);
    }
    if (row.HasFeatureArrays()) {
        dropArm(row.QueueFiling().queueSuccessorArm);
        for (std::uint32_t index = 0;
             index < row.QueueFiling().queueTransitionGroupArmCount; ++index) {
            dropArm(row.QueueFiling().queueTransitionGroupArms[index]);
        }
    }
    if (DropLiveScheduleGroupMemberArms(engine, observedAudioSequence, true, &row) !=
        QueueCancellationLeaseStatus::Clear) return false;
    const bool otherLive = std::any_of(
        engine.playableServices.begin(), engine.playableServices.end(),
        [&](const harken::EnginePlayableServiceRow& candidate) {
            return &candidate != &row &&
                   candidate.phase != harken::EnginePlayableStartPhase::Free;
        });
    if (!otherLive) {
        if (DropLiveScheduleGroupMemberArms(engine, observedAudioSequence, false,
                                      nullptr) != QueueCancellationLeaseStatus::Clear) return false;
        engine.timelinePool.DropPreparedOccupancy();
    }
    if (!canShareFinalReclaim) {
        if (!ObserveActiveArrivalsBeforeArmReclaim(engine)) return false;
        (void)engine.timelineArms.ReclaimTombstoned(observedAudioSequence);
    }
    if ((!row.ordinaryLifecycleOwned || !row.parentService.Valid() || !row.queueAbortRequested) &&
        !ClearQueueSuccessorInstallationAfterNativeEnd(engine, row, observedAudioSequence)) return false;
    return true;
}

bool TransferQueueStopDecisions(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    const QueueStopRetirementIdentity& identity,
    std::uint64_t observedAudioSequence) noexcept {
    const auto initialDecision = identity.initialDecision;
    const auto initialGroup = identity.initialGroup;
    const bool canonicalInitial = identity.canonicalInitial;
    const bool initialCommitted = identity.initialCommitted;
    const bool initialTransferred = identity.initialTransferred;
    const auto sameGroup = SameQueueStopArmGroup;
    const auto retireTransition =
        [&](harken::TransitionInstanceToken& token) {
            if (!token.Valid()) {
                return;
            }
            harken::TransitionInstanceSnapshot snapshot{};
            if (engine.transitionInstances.Capture(token, &snapshot) &&
                snapshot.state ==
                    harken::TransitionAudibleGateState::Replaceable) {
                (void)engine.transitionInstances.InvalidateReady(token);
            }
            (void)engine.transitionInstances.BeginRetire(
                token, observedAudioSequence);
            if (engine.transitionInstances.Reclaim(token, observedAudioSequence)) token = {};
        };
    if (row.HasFeatureArrays() && (!canonicalInitial || !SameCanonicalDecision(row.queueArrivalDecision, initialDecision)))
        retireTransition(row.QueuePayload().queueArrivalTransition);
    if (row.HasFeatureArrays() &&
        (!canonicalInitial || !SameCanonicalDecision(row.QueueFiling().queueDecision, initialDecision)))
        retireTransition(row.QueueFiling().queueTransition);

    const auto reclaimGroup = [&](harken::ArmGroupToken& group) {
        if (!group.Valid()) {
            return;
        }
        (void)engine.armGroups.BeginRetire(group);
        if (engine.armGroups.Reclaim(group, observedAudioSequence)) group = {};
    };
    if (row.HasFeatureArrays() && !sameGroup(row.QueuePayload().queueArrivalArmGroup, initialGroup)) {
        const bool hadArrivalGroup = row.QueuePayload().queueArrivalArmGroup.Valid();
        reclaimGroup(row.QueuePayload().queueArrivalArmGroup);
        if (hadArrivalGroup && !row.QueuePayload().queueArrivalArmGroup.Valid()) {
            row.QueuePayload().queueArrivalTransitionGroupArmCount = 0;
            row.QueuePayload().queueArrivalSourceControlArmCount = 0;
        }
    }
    if (row.HasFeatureArrays() && !sameGroup(row.QueueFiling().queueArmGroup, initialGroup))
        reclaimGroup(row.QueueFiling().queueArmGroup);

    if (row.HasFeatureArrays() && row.QueuePayload().initialQueueEntryAttemptGeneration != 0 &&
        row.initialQueueEntryDecision.Valid() &&
        initialGroup.Valid() && !initialTransferred) {
        harken::ArmGroupSnapshot group{};
        if (!engine.armGroups.Capture(initialGroup, &group) ||
            group.parent.slot != row.initialQueueEntryDecision.slot ||
            group.parent.generation != row.initialQueueEntryDecision.generation)
            return false;
        if (group.state == harken::ArmGroupState::Ready ||
            group.state == harken::ArmGroupState::AwaitingAcks) {
            if (!engine.armGroups.BeginRetire(initialGroup))
                return false;
        } else if (group.state != harken::ArmGroupState::Retiring) {
            return false;
        }
    }

    const auto dropDecision = [&](harken::DecisionToken& token, bool cancelled,
                                  harken::ArmGroupToken group = {},
                                  harken::TransitionInstanceToken transition = {}) {
        if (!token.Valid()) {
            return true;
        }
        if (!TransferDecisionRetirement(engine, token, cancelled, group, transition)) {
            return false;
        }
        token = {};
        return true;
    };
    if (canonicalInitial) {
        if (!TransferCanonicalQueueRetirement(engine, row, initialDecision, initialGroup))
            return false;
    } else if (row.HasFeatureArrays() && row.QueuePayload().initialQueueEntryAttemptGeneration != 0 &&
        !dropDecision(row.initialQueueEntryDecision, !initialCommitted, initialGroup)) return false;
    if (row.HasFeatureArrays() && sameGroup(row.QueuePayload().queueArrivalArmGroup, initialGroup)) {
        row.QueuePayload().queueArrivalArmGroup = {};
        row.QueuePayload().queueArrivalTransitionGroupArmCount = 0;
        row.QueuePayload().queueArrivalSourceControlArmCount = 0;
    }
    if (!dropDecision(row.queueArrivalDecision,
            row.queueArrivalDecisionCancelled, row.HasFeatureArrays() ? row.QueuePayload().queueArrivalArmGroup : harken::ArmGroupToken{},
            row.HasFeatureArrays() ? row.QueuePayload().queueArrivalTransition : harken::TransitionInstanceToken{})) return false;
    if (row.HasFeatureArrays() && sameGroup(row.QueuePayload().queueInitialLaneArmGroup, initialGroup))
        row.QueuePayload().queueInitialLaneArmGroup = {};
    if (row.HasFeatureArrays()) {
        if (sameGroup(row.QueueFiling().queueArmGroup, initialGroup))
            row.QueueFiling().queueArmGroup = {};
        if (row.QueueFiling().queueDecision.Valid() && row.QueueFiling().queueArmGroup.Valid()) {
            harken::ArmGroupSnapshot group{};
            if (!engine.armGroups.Capture(row.QueueFiling().queueArmGroup, &group) ||
                group.parent.slot != row.QueueFiling().queueDecision.slot ||
                group.parent.generation != row.QueueFiling().queueDecision.generation)
                return false;
        }
        if (!dropDecision(row.QueueFiling().queueDecision, !row.QueueFiling().queueDecisionCommitted,
                          row.QueueFiling().queueArmGroup, row.QueueFiling().queueTransition)) return false;
    }
    if (!dropDecision(row.queueSuccessorDecision, true)) return false;

    return true;
}

bool ReleaseQueueStopFactories(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    std::uint64_t observedAudioSequence) noexcept {
    if (row.ordinaryLifecycleOwned && row.parentService.Valid() && row.queueAbortRequested &&
        !ClearQueueSuccessorInstallationAfterNativeEnd(engine, row, observedAudioSequence)) return false;
    if (row.HasFeatureArrays() && row.ordinaryLifecycleOwned && row.parentService.Valid() &&
        row.queueAbortRequested && row.QueueFiling().queueSuccessorScheduleLeafCount > 1) {
        // The successor bank still owns these occurrences after its voices and readers have retired.
        auto& future = row.QueueFiling();
        if (future.queueSuccessorCompositeOwner.Valid()) {
            if (!engine.compositeCompletionOwners.Release(
                    future.queueSuccessorCompositeOwner, engine.timelineOccurrences,
                    observedAudioSequence)) return false;
            future.queueSuccessorCompositeOwner = {};
        }
        for (std::uint32_t index = 0; index < future.queueSuccessorScheduleLeafCount; ++index) {
            auto* member = engine.FindQueueSuccessorMember(row, index);
            if (member == nullptr || !TryReleaseOccurrenceAfterFence(
                    engine, member->occurrence, observedAudioSequence)) return false;
            member->nativeCompletion = {};
        }
    }
    if (row.queueInstance.Valid()) {
        if (!engine.ReleaseOriginalQueue(row.queueInstance)) return false;
        row.queueInstance = {};
    }
    if (row.queueParentInstance.Valid()) {
        if (!engine.ReleaseOriginalQueue(row.queueParentInstance)) return false;
        row.queueParentInstance = {};
    }
    if (row.HasFeatureArrays()) row.QueueFiling().queueConditional = {};
    if (row.HasFeatureArrays()) row.QueuePayload().queuePreparedPages = {};
    row.queueContinuationPrepared = false;
    if (row.HasFeatureArrays()) row.QueueFiling().queueDecisionCommitted = false;

    if (row.HasFeatureArrays()) {
        (void)TryReleaseOccurrenceAfterFence(
            engine, row.QueuePayload().queueRetiringOccurrence, observedAudioSequence);
        (void)TryReleaseOccurrenceAfterFence(
            engine, row.QueuePayload().queueAbortedSuccessorOccurrence, observedAudioSequence);
        (void)TryReleaseOccurrenceAfterFence(
            engine, row.QueuePayload().queueCurrentOccurrence, observedAudioSequence);
        if (row.HasFeatureArrays()) {
            (void)TryReleaseOccurrenceAfterFence(
                engine, row.QueueFiling().queueSuccessorOccurrence, observedAudioSequence);
        }
    }

    if (row.HasFeatureArrays()) {
        row.QueuePayload().queueArrivalArm = {};
        row.QueuePayload().queueArrivalSourceArm = {};
        row.QueuePayload().queueArrivalSourceControlArmCount = 0;
        row.QueuePayload().queueArrivalTransitionGroupArmCount = 0;
        row.QueuePayload().queueArrivalTransition = {};
        row.QueuePayload().queueArrivalScheduleBase = 0;
        row.QueuePayload().queueArrivalScheduleLeafCount = 0;
    }
    row.queueArrivalUsesSuccessorStorage = false;
    row.queueArrivalCleanupStarted = false;
    row.queueArrivalDecisionCancelled = false;
    if (row.HasFeatureArrays()) row.QueuePayload().queueSourceArm = {};
    if (row.HasFeatureArrays()) {
        row.QueueFiling().queueSuccessorArm = {};
        row.QueueFiling().queueTransition = {};
        row.QueueFiling().queueTransitionGroupArms.Clear();
        row.QueueFiling().queueSourceControlArmCount = 0;
        row.QueueFiling().queueTransitionGroupArmCount = 0;
    }
    row.ClearQueueSourcePrograms();
    if (row.HasFeatureArrays()) row.QueuePayload().queueSuccessorRenderHandle = 0;
    row.queueCleanupStarted = true;
    return true;
}

bool ReleaseQueueStopOccupancy(
    harken::Engine& engine,
    harken::EnginePlayableServiceRow& row,
    std::uint64_t observedAudioSequence) noexcept {
    QueueStopRetirementIdentity identity{};
    return CaptureQueueStopRetirementIdentity(engine, row, identity) &&
        ReleaseQueueStopNativeOccupancy(engine, row, observedAudioSequence) &&
        ReleaseQueueStopPhysicalArms(engine, row, observedAudioSequence) &&
        TransferQueueStopDecisions(engine, row, identity, observedAudioSequence) &&
        ReleaseQueueStopFactories(engine, row, observedAudioSequence);
}

bool IsPlayableDescendant(const harken::Engine& engine,
                          harken::PlayableInstanceHandle node,
                          harken::PlayableInstanceHandle ancestor) noexcept {
    for (std::uint32_t step = 0;
         node != 0 && step < engine.playableInstances.Capacity(); ++step) {
        if (node == ancestor) return true;
        const auto view = engine.playableInstances.Classify(node);
        if (!view.live) return false;
        node = view.parent;
    }
    return false;
}

bool ReserveQueueDecision(
    harken::Engine& engine, harken::EnginePlayableServiceRow& row,
    harken::DecisionToken* outDecision,
    harken::LogicCommitSequence* outTicket,
    harken::TransitionInstanceToken transition,
    std::uint16_t sliceCount,
    harken::LogicCommitSequence forcedTicket) noexcept {
    if (outDecision == nullptr || outTicket == nullptr || sliceCount == 0) {
        return false;
    }
    harken::LogicCommitSequence ticket = forcedTicket;
    if (ticket == 0 &&
        engine.logicCommits.TryIssue(&ticket) !=
            harken::LogicCommitCoordinator::IssueStatus::Issued) {
        return false;
    }
    const harken::PlayableInstanceView instance =
        engine.playableInstances.Classify(row.rootInstance);
    if (!instance.live) return false;
    harken::DecisionReserveRequest request{};
    request.ticket.sequence = ticket;
    request.world = row.Invocation().worldGeneration;
    request.transport = engine.timelinePool.Epoch();
    request.expectedContinuationGeneration = instance.scheduleEpoch;
    request.sliceCount = sliceCount;
    request.transitionGate = transition;
    harken::DecisionToken decision{};
    if (!engine.decisions.Reserve(request, &decision)) return false;
    *outDecision = decision;
    *outTicket = ticket;
    return true;
}

} // namespace harken_api
